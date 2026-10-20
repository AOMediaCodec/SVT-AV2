/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

// NEON compound (CWP) convolutions for high bit depth, same output as the C
// versions in convolve2.c. Blocks are processed in 8-wide column strips; a
// 4-wide strip packs two rows into one vector. Zero outer taps are skipped.
// When the filter sum range allows it (8-bit input), the 1-D filters and the
// horizontal pass of the 2-D filter run in wrapping 16-bit arithmetic, which
// is exact because the biased result is known to lie in [0, 65535].
#include <arm_neon.h>
#include <assert.h>

#include "config/av2_rtcd.h"
#include "av2/common/convolve2.h"
#include "av2/common/filter.h"

typedef struct {
    int        mode; // 0: store to conv_params->dst, 1: average, 2: weighted average
    uint16x8_t avg_sub; // round_offset minus the final rounding constant
    int16x8_t  avg_shift; // -round_bits
    uint16x8_t max_pixel;
    int32_t    fwd;
    int32_t    bck;
    int32x4_t  wtd_init;
    int32x4_t  wtd_shift;
} CwpOut;

static INLINE int cwp_round_offset(const ConvolveParams* cp, int bd) {
    const int offset_bits = bd + 2 * FILTER_BITS - cp->round_0;
    return (1 << (offset_bits - cp->round_1)) + (1 << (offset_bits - cp->round_1 - 1));
}

static INLINE void cwp_out_init(CwpOut* o, const ConvolveParams* cp, int bd) {
    const int round_offset = cwp_round_offset(cp, bd);
    const int round_bits   = 2 * FILTER_BITS - cp->round_0 - cp->round_1;
    const int half         = (1 << round_bits) >> 1;
    assert(round_bits >= 0 && round_offset >= half && round_offset - half <= 0xffff);
    o->mode      = !cp->do_average ? 0 : (is_uneven_wtd_comp_avg(cp) ? 2 : 1);
    o->avg_sub   = vdupq_n_u16((uint16_t)(round_offset - half));
    o->avg_shift = vdupq_n_s16(-round_bits);
    o->max_pixel = vdupq_n_u16(bd == 10 ? 1023 : (bd == 12 ? 4095 : 255));
    o->fwd       = cp->fwd_offset;
    o->bck       = cp->bck_offset;
    // ((d * fwd + r * bck) >> 4) - round_offset + half, then >> round_bits,
    // merged into one shift.
    o->wtd_init  = vdupq_n_s32((half - round_offset) * (1 << DIST_PRECISION_BITS));
    o->wtd_shift = vdupq_n_s32(-(round_bits + DIST_PRECISION_BITS));
}

// Loads 8 pixels: one row, or 4 pixels from each of two rows when w4 is set.
static AVM_FORCE_INLINE uint16x8_t cwp_load(const uint16_t* p, ptrdiff_t stride, const int w4) {
    if (w4) {
        return vcombine_u16(vld1_u16(p), vld1_u16(p + stride));
    }
    return vld1q_u16(p);
}

static AVM_FORCE_INLINE void cwp_store(uint16_t* p, ptrdiff_t stride, uint16x8_t v, const int w4) {
    if (w4) {
        vst1_u16(p, vget_low_u16(v));
        vst1_u16(p + stride, vget_high_u16(v));
    } else {
        vst1q_u16(p, v);
    }
}

// Stores res to the conv buffer (mode 0) or writes the average of res and the
// conv buffer to dst. mode is o->mode, passed separately so that callers can
// make it a constant.
static AVM_FORCE_INLINE void cwp_write(uint16x8_t res, CONV_BUF_TYPE* d16, int d16_stride, uint16_t* dst,
                                       int dst_stride, const CwpOut* o, const int mode, const int w4) {
    if (mode == 0) {
        cwp_store(d16, d16_stride, res, w4);
        return;
    }
    const uint16x8_t d = cwp_load(d16, d16_stride, w4);
    uint16x8_t       out;
    if (mode == 1) {
        // max(x - round_offset + half, 0) >> round_bits, then the upper clip;
        // a negative value would clip to 0 anyway.
        out = vqsubq_u16(vhaddq_u16(d, res), o->avg_sub);
        out = vminq_u16(vshlq_u16(out, o->avg_shift), o->max_pixel);
    } else {
        int32x4_t lo = vmlaq_n_s32(o->wtd_init, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(d))), o->fwd);
        int32x4_t hi = vmlaq_n_s32(o->wtd_init, vreinterpretq_s32_u32(vmovl_high_u16(d)), o->fwd);
        lo           = vmlaq_n_s32(lo, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(res))), o->bck);
        hi           = vmlaq_n_s32(hi, vreinterpretq_s32_u32(vmovl_high_u16(res)), o->bck);
        lo           = vshlq_s32(lo, o->wtd_shift);
        hi           = vshlq_s32(hi, o->wtd_shift);
        out          = vminq_u16(vcombine_u16(vqmovun_s32(lo), vqmovun_s32(hi)), o->max_pixel);
    }
    cwp_store(dst, dst_stride, out, w4);
}

// Number of taps that need computing; a 2-tap kernel runs as 4-tap.
static INLINE int cwp_taps(const int16_t* f) {
    if (f[0] | f[7]) {
        return 8;
    }
    if (f[1] | f[6]) {
        return 6;
    }
    return 4;
}

// Whether c + sum(f[k] * p[k]) stays in [0, 65535] for all p[k] in [0, max].
static INLINE int cwp_fits_u16(int16x8_t f, int max, int c) {
    const int16x8_t zero = vdupq_n_s16(0);
    const int       pos  = vaddvq_s16(vmaxq_s16(f, zero));
    const int       neg  = vaddvq_s16(vminq_s16(f, zero));
    return c >= 0 && neg * max + c >= 0 && pos * max + c <= 0xffff;
}

// w[k] = 8 samples at p + k * step (two rows of 4 when w4 is set), for the
// taps in use.
static AVM_FORCE_INLINE void cwp_load_taps(int16x8_t* w, const uint16_t* p, ptrdiff_t step, ptrdiff_t stride,
                                           const int taps, const int w4) {
#define CWP_LD(k) w[k] = vreinterpretq_s16_u16(cwp_load(p + (k) * step, stride, w4))
    if (taps == 8) {
        CWP_LD(0);
        CWP_LD(7);
    }
    if (taps >= 6) {
        CWP_LD(1);
        CWP_LD(6);
    }
    CWP_LD(2);
    CWP_LD(3);
    CWP_LD(4);
    CWP_LD(5);
#undef CWP_LD
}

static AVM_FORCE_INLINE void cwp_conv32(const int16x8_t* w, int16x8_t f, const int taps, int32x4_t* lo_p,
                                        int32x4_t* hi_p) {
    int32x4_t lo = *lo_p, hi = *hi_p;
#define CWP_MAC(k)                                          \
    do {                                                    \
        lo = vmlal_laneq_s16(lo, vget_low_s16(w[k]), f, k); \
        hi = vmlal_high_laneq_s16(hi, w[k], f, k);          \
    } while (0)
    if (taps == 8) {
        CWP_MAC(0);
        CWP_MAC(7);
    }
    if (taps >= 6) {
        CWP_MAC(1);
        CWP_MAC(6);
    }
    CWP_MAC(2);
    CWP_MAC(3);
    CWP_MAC(4);
    CWP_MAC(5);
#undef CWP_MAC
    *lo_p = lo;
    *hi_p = hi;
}

static AVM_FORCE_INLINE int16x8_t cwp_conv16(const int16x8_t* w, int16x8_t f, const int taps, int16x8_t acc) {
    if (taps == 8) {
        acc = vmlaq_laneq_s16(acc, w[0], f, 0);
        acc = vmlaq_laneq_s16(acc, w[7], f, 7);
    }
    if (taps >= 6) {
        acc = vmlaq_laneq_s16(acc, w[1], f, 1);
        acc = vmlaq_laneq_s16(acc, w[6], f, 6);
    }
    acc = vmlaq_laneq_s16(acc, w[2], f, 2);
    acc = vmlaq_laneq_s16(acc, w[3], f, 3);
    acc = vmlaq_laneq_s16(acc, w[4], f, 4);
    acc = vmlaq_laneq_s16(acc, w[5], f, 5);
    return acc;
}

// (x >> n) truncated to 16 bits. A non-zero sh_c is n as a constant, which
// allows the shift-narrow instruction; otherwise shift holds -n.
static AVM_FORCE_INLINE int16x8_t cwp_shrn(int32x4_t lo, int32x4_t hi, int32x4_t shift, const int sh_c) {
    switch (sh_c) {
    case 3:
        return vshrn_high_n_s32(vshrn_n_s32(lo, 3), hi, 3);
    case 5:
        return vshrn_high_n_s32(vshrn_n_s32(lo, 5), hi, 5);
    case 7:
        return vshrn_high_n_s32(vshrn_n_s32(lo, 7), hi, 7);
    default:
        return vcombine_s16(vmovn_s32(vshlq_s32(lo, shift)), vmovn_s32(vshlq_s32(hi, shift)));
    }
}

// Shift amount as a constant for cwp_shrn(), or 0 if it is not one of them.
static INLINE int cwp_shift_const(int n) {
    return (n == 3 || n == 5 || n == 7) ? n : 0;
}

// 1-D filter result: res = (((sum + rnd) >> sh) << ls) + round_offset.
typedef struct {
    int16x8_t  f;
    int        taps;
    int        narrow; // wrapping 16-bit accumulation
    int        sh_c; // constant form of sh for cwp_shrn(), when ls == 0
    int16x8_t  init16;
    int16x8_t  shift16;
    uint16x8_t add16;
    int32x4_t  init32;
    int32x4_t  shift32;
    int32x4_t  lshift32;
    int32x4_t  add32;
    int        ls;
} Cwp1d;

static INLINE void cwp_1d_init(Cwp1d* p, const int16_t* filter, int sh, int ls, int round_offset, int bd) {
    const int rnd = (1 << sh) >> 1;
    const int max = (1 << bd) - 1;
    p->f          = vld1q_s16(filter);
    p->taps       = cwp_taps(filter);
    const int neg = vaddvq_s16(vminq_s16(p->f, vdupq_n_s16(0)));
    // Bias m * 2^sh keeps the 16-bit sum non-negative; it is taken out again
    // after the shift.
    const int m = (-neg * max + (1 << sh) - 1) >> sh;
    const int c = rnd + m * (1 << sh);
    p->narrow   = ls == 0 && cwp_fits_u16(p->f, max, c);
    p->sh_c     = ls == 0 ? cwp_shift_const(sh) : 0;
    p->init16   = vreinterpretq_s16_u16(vdupq_n_u16((uint16_t)c));
    p->shift16  = vdupq_n_s16(-sh);
    p->add16    = vdupq_n_u16((uint16_t)(round_offset - m));
    p->init32   = vdupq_n_s32(rnd + ((round_offset >> ls) << sh));
    p->shift32  = vdupq_n_s32(-sh);
    p->lshift32 = vdupq_n_s32(ls);
    p->add32    = vdupq_n_s32(round_offset & ((1 << ls) - 1));
    p->ls       = ls;
}

// kind: 1 = 16-bit, 3/5 = 32-bit with that constant shift, 0 = 32-bit generic.
static AVM_FORCE_INLINE uint16x8_t cwp_1d(const int16x8_t* w, const Cwp1d* p, const int taps, const int kind) {
    if (kind == 1) {
        const int16x8_t acc = cwp_conv16(w, p->f, taps, p->init16);
        return vaddq_u16(vshlq_u16(vreinterpretq_u16_s16(acc), p->shift16), p->add16);
    }
    int32x4_t lo = p->init32, hi = p->init32;
    cwp_conv32(w, p->f, taps, &lo, &hi);
    if (kind) {
        return vreinterpretq_u16_s16(cwp_shrn(lo, hi, p->shift32, kind));
    }
    lo = vshlq_s32(lo, p->shift32);
    hi = vshlq_s32(hi, p->shift32);
    if (p->ls) {
        lo = vaddq_s32(vshlq_s32(lo, p->lshift32), p->add32);
        hi = vaddq_s32(vshlq_s32(hi, p->lshift32), p->add32);
    }
    return vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(lo)), vmovn_u32(vreinterpretq_u32_s32(hi)));
}

// One strip of a 1-D filter: 8 wide, or 4 wide with two rows per vector (w4).
// p points at tap 0 of the first output; consecutive taps are step apart.
static AVM_FORCE_INLINE void cwp_1d_strip(const uint16_t* p, int src_stride, ptrdiff_t step, CONV_BUF_TYPE* d16,
                                          int d16_stride, uint16_t* dst, int dst_stride, int h, const Cwp1d* c,
                                          const CwpOut* o, const int taps, const int kind, const int w4) {
    const int rows = w4 ? 2 : 1;
    for (int i = 0; i < h; i += rows) {
        int16x8_t w[8];
        cwp_load_taps(w, p + i * src_stride, step, src_stride, taps, w4);
        const uint16x8_t res = cwp_1d(w, c, taps, kind);
        cwp_write(res, d16 + i * d16_stride, d16_stride, dst + i * dst_stride, dst_stride, o, o->mode, w4);
    }
}

static AVM_FORCE_INLINE void cwp_1d_strip_k(const uint16_t* p, int src_stride, ptrdiff_t step, CONV_BUF_TYPE* d16,
                                            int d16_stride, uint16_t* dst, int dst_stride, int h, const Cwp1d* c,
                                            const CwpOut* o, const int taps, const int w4) {
#define CWP_STRIP(k) cwp_1d_strip(p, src_stride, step, d16, d16_stride, dst, dst_stride, h, c, o, taps, k, w4)
    if (c->narrow) {
        CWP_STRIP(1);
    } else if (c->sh_c == 3) {
        CWP_STRIP(3);
    } else if (c->sh_c == 5) {
        CWP_STRIP(5);
    } else {
        CWP_STRIP(0);
    }
#undef CWP_STRIP
}

static AVM_FORCE_INLINE void cwp_1d_strip_t(const uint16_t* p, int src_stride, ptrdiff_t step, CONV_BUF_TYPE* d16,
                                            int d16_stride, uint16_t* dst, int dst_stride, int h, const Cwp1d* c,
                                            const CwpOut* o, const int w4) {
    if (c->taps == 8) {
        cwp_1d_strip_k(p, src_stride, step, d16, d16_stride, dst, dst_stride, h, c, o, 8, w4);
    } else if (c->taps == 6) {
        cwp_1d_strip_k(p, src_stride, step, d16, d16_stride, dst, dst_stride, h, c, o, 6, w4);
    } else {
        cwp_1d_strip_k(p, src_stride, step, d16, d16_stride, dst, dst_stride, h, c, o, 4, w4);
    }
}

static AVM_FORCE_INLINE void cwp_1d_block(const uint16_t* p, int src_stride, ptrdiff_t step, CONV_BUF_TYPE* d16,
                                          int d16_stride, uint16_t* dst, int dst_stride, int w, int h, const Cwp1d* c,
                                          const CwpOut* o) {
    int j = 0;
    for (; j + 8 <= w; j += 8) {
        cwp_1d_strip_t(p + j, src_stride, step, d16 + j, d16_stride, dst + j, dst_stride, h, c, o, 0);
    }
    if (j < w) {
        cwp_1d_strip_t(p + j, src_stride, step, d16 + j, d16_stride, dst + j, dst_stride, h, c, o, 1);
    }
}

void av2_highbd_cwp_convolve_x_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                    ConvolveParams* conv_params, int bd) {
    if (filter_params_x->taps != SUBPEL_TAPS || (w & 3) || (h & 1)) {
        av2_highbd_cwp_convolve_x_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_x, subpel_x_qn, conv_params, bd);
        return;
    }
    const int16_t* filter = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    const int      bits   = FILTER_BITS - conv_params->round_1;
    assert(bits >= 0);
    CwpOut o;
    Cwp1d  c;
    cwp_out_init(&o, conv_params, bd);
    cwp_1d_init(&c, filter, conv_params->round_0, bits, cwp_round_offset(conv_params, bd), bd);
    cwp_1d_block(src - (SUBPEL_TAPS / 2 - 1),
                 src_stride,
                 1,
                 conv_params->dst,
                 conv_params->dst_stride,
                 dst,
                 dst_stride,
                 w,
                 h,
                 &c,
                 &o);
}

void av2_highbd_cwp_convolve_y_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                    ConvolveParams* conv_params, int bd) {
    if (filter_params_y->taps != SUBPEL_TAPS || (w & 3) || (h & 1)) {
        av2_highbd_cwp_convolve_y_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_y, subpel_y_qn, conv_params, bd);
        return;
    }
    const int16_t* filter = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);
    const int      bits   = FILTER_BITS - conv_params->round_0;
    const int      r1     = conv_params->round_1;
    assert(bits >= 0);
    CwpOut o;
    Cwp1d  c;
    cwp_out_init(&o, conv_params, bd);
    // ROUND_POWER_OF_TWO(sum << bits, r1) == ROUND_POWER_OF_TWO(sum, r1 - bits)
    cwp_1d_init(
        &c, filter, r1 > bits ? r1 - bits : 0, r1 > bits ? 0 : bits - r1, cwp_round_offset(conv_params, bd), bd);
    cwp_1d_block(src - (SUBPEL_TAPS / 2 - 1) * src_stride,
                 src_stride,
                 src_stride,
                 conv_params->dst,
                 conv_params->dst_stride,
                 dst,
                 dst_stride,
                 w,
                 h,
                 &c,
                 &o);
}

static AVM_FORCE_INLINE void cwp_copy_strip(const uint16_t* src, int src_stride, CONV_BUF_TYPE* d16, int d16_stride,
                                            uint16_t* dst, int dst_stride, int h, int16x8_t shift, uint16x8_t offset,
                                            const CwpOut* o, const int mode, const int w4) {
    const int rows = w4 ? 2 : 1;
    for (int i = 0; i < h; i += rows) {
        const uint16x8_t s   = cwp_load(src + i * src_stride, src_stride, w4);
        const uint16x8_t res = vaddq_u16(vshlq_u16(s, shift), offset);
        cwp_write(res, d16 + i * d16_stride, d16_stride, dst + i * dst_stride, dst_stride, o, mode, w4);
    }
}

static AVM_FORCE_INLINE void cwp_copy_strip_m(const uint16_t* src, int src_stride, CONV_BUF_TYPE* d16, int d16_stride,
                                              uint16_t* dst, int dst_stride, int h, int16x8_t shift, uint16x8_t offset,
                                              const CwpOut* o, const int w4) {
    if (o->mode == 0) {
        cwp_copy_strip(src, src_stride, d16, d16_stride, dst, dst_stride, h, shift, offset, o, 0, w4);
    } else if (o->mode == 1) {
        cwp_copy_strip(src, src_stride, d16, d16_stride, dst, dst_stride, h, shift, offset, o, 1, w4);
    } else {
        cwp_copy_strip(src, src_stride, d16, d16_stride, dst, dst_stride, h, shift, offset, o, 2, w4);
    }
}

void av2_highbd_cwp_convolve_2d_copy_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                          int h, ConvolveParams* conv_params, int bd) {
    if ((w & 3) || (h & 1)) {
        av2_highbd_cwp_convolve_2d_copy_c(src, src_stride, dst, dst_stride, w, h, conv_params, bd);
        return;
    }
    const int bits = 2 * FILTER_BITS - conv_params->round_0 - conv_params->round_1;
    assert(bits >= 0);
    CwpOut o;
    cwp_out_init(&o, conv_params, bd);
    // Same wrapping 16-bit arithmetic as the CONV_BUF_TYPE math of the C code.
    const int16x8_t  shift      = vdupq_n_s16(bits);
    const uint16x8_t offset     = vdupq_n_u16((uint16_t)cwp_round_offset(conv_params, bd));
    CONV_BUF_TYPE*   d16        = conv_params->dst;
    const int        d16_stride = conv_params->dst_stride;
    int              j          = 0;
    for (; j + 8 <= w; j += 8) {
        cwp_copy_strip_m(src + j, src_stride, d16 + j, d16_stride, dst + j, dst_stride, h, shift, offset, &o, 0);
    }
    if (j < w) {
        cwp_copy_strip_m(src + j, src_stride, d16 + j, d16_stride, dst + j, dst_stride, h, shift, offset, &o, 1);
    }
}

typedef struct {
    int16x8_t fx;
    int16x8_t fy;
    int       taps_x;
    int       taps_y;
    int       h_kind; // as in cwp_1d(): 1 = 16-bit, 3/5 = constant shift, 0 = generic
    int       v_sh_c; // constant form of round_1 for cwp_shrn(), or 0
    int16x8_t h_init16;
    int16x8_t h_shift16;
    int32x4_t h_init32;
    int32x4_t h_shift32;
    int32x4_t v_init;
    int32x4_t v_shift;
} Cwp2d;

// 8 horizontal outputs (one row, or two rows of 4) of the 2-D filter, as the
// int16 intermediate values of the C code.
static AVM_FORCE_INLINE int16x8_t cwp_2d_h(const uint16_t* p, ptrdiff_t stride, const Cwp2d* c, const int taps,
                                           const int kind, const int w4) {
    int16x8_t w[8];
    cwp_load_taps(w, p, 1, stride, taps, w4);
    if (kind == 1) {
        const int16x8_t acc = cwp_conv16(w, c->fx, taps, c->h_init16);
        return vreinterpretq_s16_u16(vshlq_u16(vreinterpretq_u16_s16(acc), c->h_shift16));
    }
    int32x4_t lo = c->h_init32, hi = c->h_init32;
    cwp_conv32(w, c->fx, taps, &lo, &hi);
    return cwp_shrn(lo, hi, c->h_shift32, kind);
}

static AVM_FORCE_INLINE void cwp_2d_h_strip(const uint16_t* p, int src_stride, int16_t* im, int rows, const Cwp2d* c,
                                            const int taps, const int kind, const int w4) {
    const int step = w4 ? 2 : 1;
    int       r    = 0;
    for (; r + step <= rows; r += step) {
        vst1q_s16(im + r * (w4 ? 4 : 8), cwp_2d_h(p + r * src_stride, src_stride, c, taps, kind, w4));
    }
    if (w4 && r < rows) {
        // Odd row count: the last row fills both halves, only one is kept.
        vst1_s16(im + r * 4, vget_low_s16(cwp_2d_h(p + r * src_stride, 0, c, taps, kind, w4)));
    }
}

static AVM_FORCE_INLINE void cwp_2d_h_strip_k(const uint16_t* p, int src_stride, int16_t* im, int rows, const Cwp2d* c,
                                              const int taps, const int w4) {
    switch (c->h_kind) {
    case 1:
        cwp_2d_h_strip(p, src_stride, im, rows, c, taps, 1, w4);
        break;
    case 3:
        cwp_2d_h_strip(p, src_stride, im, rows, c, taps, 3, w4);
        break;
    case 5:
        cwp_2d_h_strip(p, src_stride, im, rows, c, taps, 5, w4);
        break;
    default:
        cwp_2d_h_strip(p, src_stride, im, rows, c, taps, 0, w4);
        break;
    }
}

static AVM_FORCE_INLINE void cwp_2d_v_strip(const int16_t* im, CONV_BUF_TYPE* d16, int d16_stride, uint16_t* dst,
                                            int dst_stride, int h, const Cwp2d* c, const CwpOut* o, const int taps,
                                            const int sh_c, const int w4) {
    const int im_stride = w4 ? 4 : 8;
    const int rows      = w4 ? 2 : 1;
    const int skip      = (8 - taps) / 2;
    for (int i = 0; i < h; i += rows) {
        // im row 0 holds the first row used by tap `skip` of output row 0.
        const int16_t* p = im + i * im_stride;
        int16x8_t      w[8];
#define CWP_LD_IM(k) w[k] = vld1q_s16(p + ((k) - skip) * im_stride)
        if (taps == 8) {
            CWP_LD_IM(0);
            CWP_LD_IM(7);
        }
        if (taps >= 6) {
            CWP_LD_IM(1);
            CWP_LD_IM(6);
        }
        CWP_LD_IM(2);
        CWP_LD_IM(3);
        CWP_LD_IM(4);
        CWP_LD_IM(5);
#undef CWP_LD_IM
        int32x4_t lo = c->v_init, hi = c->v_init;
        cwp_conv32(w, c->fy, taps, &lo, &hi);
        cwp_write(vreinterpretq_u16_s16(cwp_shrn(lo, hi, c->v_shift, sh_c)),
                  d16 + i * d16_stride,
                  d16_stride,
                  dst + i * dst_stride,
                  dst_stride,
                  o,
                  o->mode,
                  w4);
    }
}

static AVM_FORCE_INLINE void cwp_2d_v_strip_k(const int16_t* im, CONV_BUF_TYPE* d16, int d16_stride, uint16_t* dst,
                                              int dst_stride, int h, const Cwp2d* c, const CwpOut* o, const int taps,
                                              const int w4) {
    if (c->v_sh_c == 7) {
        cwp_2d_v_strip(im, d16, d16_stride, dst, dst_stride, h, c, o, taps, 7, w4);
    } else {
        cwp_2d_v_strip(im, d16, d16_stride, dst, dst_stride, h, c, o, taps, 0, w4);
    }
}

static AVM_FORCE_INLINE void cwp_2d_strip(const uint16_t* p, int src_stride, int16_t* im, CONV_BUF_TYPE* d16,
                                          int d16_stride, uint16_t* dst, int dst_stride, int h, const Cwp2d* c,
                                          const CwpOut* o, const int w4) {
    const int im_h = h + c->taps_y - 1;
    if (c->taps_x == 8) {
        cwp_2d_h_strip_k(p, src_stride, im, im_h, c, 8, w4);
    } else if (c->taps_x == 6) {
        cwp_2d_h_strip_k(p, src_stride, im, im_h, c, 6, w4);
    } else {
        cwp_2d_h_strip_k(p, src_stride, im, im_h, c, 4, w4);
    }
    if (c->taps_y == 8) {
        cwp_2d_v_strip_k(im, d16, d16_stride, dst, dst_stride, h, c, o, 8, w4);
    } else if (c->taps_y == 6) {
        cwp_2d_v_strip_k(im, d16, d16_stride, dst, dst_stride, h, c, o, 6, w4);
    } else {
        cwp_2d_v_strip_k(im, d16, d16_stride, dst, dst_stride, h, c, o, 4, w4);
    }
}

void av2_highbd_cwp_convolve_2d_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd) {
    if (filter_params_x->taps != SUBPEL_TAPS || filter_params_y->taps != SUBPEL_TAPS || (w & 3) || (h & 1)) {
        av2_highbd_cwp_convolve_2d_c(src,
                                     src_stride,
                                     dst,
                                     dst_stride,
                                     w,
                                     h,
                                     filter_params_x,
                                     filter_params_y,
                                     subpel_x_qn,
                                     subpel_y_qn,
                                     conv_params,
                                     bd);
        return;
    }
    DECLARE_ALIGNED(16, int16_t, im[(MAX_SB_SIZE + MAX_FILTER_TAP - 1) * 8]);
    const int16_t* x_filter = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    const int16_t* y_filter = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);
    const int      r0       = conv_params->round_0;
    const int      r1       = conv_params->round_1;
    const int      h_init   = (1 << (bd + FILTER_BITS - 1)) + ((1 << r0) >> 1);
    assert(2 * FILTER_BITS - r0 - r1 >= 0);
    Cwp2d c;
    c.fx        = vld1q_s16(x_filter);
    c.fy        = vld1q_s16(y_filter);
    c.taps_x    = cwp_taps(x_filter);
    c.taps_y    = cwp_taps(y_filter);
    c.h_kind    = cwp_fits_u16(c.fx, (1 << bd) - 1, h_init) ? 1 : (r0 == 3 || r0 == 5 ? r0 : 0);
    c.v_sh_c    = r1 == 7 ? 7 : 0;
    c.h_init16  = vreinterpretq_s16_u16(vdupq_n_u16((uint16_t)h_init));
    c.h_shift16 = vdupq_n_s16(-r0);
    c.h_init32  = vdupq_n_s32(h_init);
    c.h_shift32 = vdupq_n_s32(-r0);
    c.v_init    = vdupq_n_s32((1 << (bd + 2 * FILTER_BITS - r0)) + ((1 << r1) >> 1));
    c.v_shift   = vdupq_n_s32(-r1);
    CwpOut o;
    cwp_out_init(&o, conv_params, bd);

    // First source row read is the one under tap (8 - taps_y) / 2 of output
    // row 0.
    const int       skip_y     = (8 - c.taps_y) / 2;
    const uint16_t* src_h      = src - (SUBPEL_TAPS / 2 - 1 - skip_y) * src_stride - (SUBPEL_TAPS / 2 - 1);
    CONV_BUF_TYPE*  d16        = conv_params->dst;
    const int       d16_stride = conv_params->dst_stride;
    int             j          = 0;
    for (; j + 8 <= w; j += 8) {
        cwp_2d_strip(src_h + j, src_stride, im, d16 + j, d16_stride, dst + j, dst_stride, h, &c, &o, 0);
    }
    if (j < w) {
        cwp_2d_strip(src_h + j, src_stride, im, d16 + j, d16_stride, dst + j, dst_stride, h, &c, &o, 1);
    }
}
