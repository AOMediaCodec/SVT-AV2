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

// NEON high bit-depth single-reference convolutions, same output as the C
// versions: avm_highbd_convolve8_{horiz,vert}_c() and
// av2_highbd_convolve_{x,y,2d}_sr_c(). 8-tap kernels only (other tap counts and
// widths that are not a multiple of 4 go to C); zero outer taps are skipped.
// Pixels are read as int16, which holds every value up to 12 bits.
#include <arm_neon.h>
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "config/av2_rtcd.h"
#include "avm/avm_integer.h"
#include "avm_dsp/avm_filter.h"

// Same clamp as clip_pixel_highbd().
static INLINE uint16_t highbd_max_pixel(int bd) {
    return bd == 10 ? 1023 : (bd == 12 ? 4095 : 255);
}

// Taps an 8-tap kernel actually uses, centered: 8, 6 (1..6), 4 (2..5) or 2 (3..4).
static INLINE int kernel_taps(const int16_t* k) {
    if (k[0] | k[7]) {
        return 8;
    }
    if (k[1] | k[6]) {
        return 6;
    }
    if (k[2] | k[5]) {
        return 4;
    }
    return 2;
}

static AVM_FORCE_INLINE void load_kernel(const int16_t* kernel, int16x8_t f[SUBPEL_TAPS]) {
    for (int k = 0; k < SUBPEL_TAPS; ++k) {
        f[k] = vdupq_n_s16(kernel[k]);
    }
}

// init + sum over k < taps of s[k] * f[k], 8 lanes.
static AVM_FORCE_INLINE void mla_8(const int16x8_t* s, const int16x8_t* f, const int taps, const int32x4_t init,
                                   int32x4_t* lo, int32x4_t* hi) {
    int32x4_t a0 = init;
    int32x4_t a1 = init;
    for (int k = 0; k < taps; ++k) {
        a0 = vmlal_s16(a0, vget_low_s16(s[k]), vget_low_s16(f[k]));
        a1 = vmlal_high_s16(a1, s[k], f[k]);
    }
    *lo = a0;
    *hi = a1;
}

// init + sum over k < taps of s[k] * f[k], 4 lanes.
static AVM_FORCE_INLINE int32x4_t mla_4(const int16x4_t* s, const int16x8_t* f, const int taps, const int32x4_t init) {
    int32x4_t a = init;
    for (int k = 0; k < taps; ++k) {
        a = vmlal_s16(a, s[k], vget_low_s16(f[k]));
    }
    return a;
}

// Truncating (a >> shift) narrowed to int16, as the C int16_t store; neg_shift
// holds -shift.
static AVM_FORCE_INLINE int16x4_t shrn_s32(const int32x4_t a, const int32x4_t neg_shift) {
    return vmovn_s32(vshlq_s32(a, neg_shift));
}

// Truncating (a >> shift) saturated to [0, 65535]; neg_shift holds -shift.
static AVM_FORCE_INLINE uint16x4_t qshrun_s32(const int32x4_t a, const int32x4_t neg_shift) {
    return vqmovun_s32(vshlq_s32(a, neg_shift));
}

// dst = min(sat_u16((init + sum) >> FILTER_BITS), max_val), with the sum over
// the used taps of a row. src points at the pixel under kernel tap 0.
static AVM_FORCE_INLINE void convolve_horiz_neon(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                                 ptrdiff_t dst_stride, int w, int h, const int16_t* kernel,
                                                 const int taps, const int32_t init, const uint16_t max_val) {
    const int        k0  = (SUBPEL_TAPS - taps) / 2;
    const int32x4_t  rnd = vdupq_n_s32(init);
    const uint16x8_t max = vdupq_n_u16(max_val);
    int16x8_t        f[SUBPEL_TAPS];
    load_kernel(kernel, f);

    src += k0;
    do {
        const int16_t* s = (const int16_t*)src;
        int            x = 0;
        for (; x <= w - 8; x += 8) {
            int16x8_t v[SUBPEL_TAPS];
            int32x4_t lo, hi;
            for (int k = 0; k < taps; ++k) {
                v[k] = vld1q_s16(s + x + k);
            }
            mla_8(v, f + k0, taps, rnd, &lo, &hi);
            const uint16x8_t d = vcombine_u16(vqshrun_n_s32(lo, FILTER_BITS), vqshrun_n_s32(hi, FILTER_BITS));
            vst1q_u16(dst + x, vminq_u16(d, max));
        }
        if (x < w) {
            int16x4_t v[SUBPEL_TAPS];
            for (int k = 0; k < taps; ++k) {
                v[k] = vld1_s16(s + x + k);
            }
            const int32x4_t acc = mla_4(v, f + k0, taps, rnd);
            vst1_u16(dst + x, vmin_u16(vqshrun_n_s32(acc, FILTER_BITS), vget_low_u16(max)));
        }
        src += src_stride;
        dst += dst_stride;
    } while (--h != 0);
}

// First pass of the 2D filter: im = (int16_t)((init + sum) >> round_0).
static AVM_FORCE_INLINE void convolve_2d_horiz_neon(const uint16_t* src, ptrdiff_t src_stride, int16_t* im,
                                                    int im_stride, int w, int h, const int16_t* kernel, const int taps,
                                                    const int32_t init, const int round_0) {
    const int       k0  = (SUBPEL_TAPS - taps) / 2;
    const int32x4_t rnd = vdupq_n_s32(init);
    const int32x4_t sh  = vdupq_n_s32(-round_0);
    int16x8_t       f[SUBPEL_TAPS];
    load_kernel(kernel, f);

    src += k0;
    do {
        const int16_t* s = (const int16_t*)src;
        int            x = 0;
        for (; x <= w - 8; x += 8) {
            int16x8_t v[SUBPEL_TAPS];
            int32x4_t lo, hi;
            for (int k = 0; k < taps; ++k) {
                v[k] = vld1q_s16(s + x + k);
            }
            mla_8(v, f + k0, taps, rnd, &lo, &hi);
            vst1q_s16(im + x, vcombine_s16(shrn_s32(lo, sh), shrn_s32(hi, sh)));
        }
        if (x < w) {
            int16x4_t v[SUBPEL_TAPS];
            for (int k = 0; k < taps; ++k) {
                v[k] = vld1_s16(s + x + k);
            }
            vst1_s16(im + x, shrn_s32(mla_4(v, f + k0, taps, rnd), sh));
        }
        src += src_stride;
        im += im_stride;
    } while (--h != 0);
}

// dst = min(sat_u16((init + sum) >> shift), max_val), with the sum over the
// used taps of a column. src points at the row under the first used tap. Each
// column strip keeps a window of rows in registers and outputs 4 rows per step.
static AVM_FORCE_INLINE void convolve_vert_neon(const int16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                                ptrdiff_t dst_stride, int w, int h, const int16_t* kernel,
                                                const int taps, const int32_t init, const int shift,
                                                const uint16_t max_val) {
    const int        k0  = (SUBPEL_TAPS - taps) / 2;
    const int32x4_t  rnd = vdupq_n_s32(init);
    const int32x4_t  sh  = vdupq_n_s32(-shift);
    const uint16x8_t max = vdupq_n_u16(max_val);
    int16x8_t        f[SUBPEL_TAPS];
    load_kernel(kernel, f);

    int x = 0;
    for (; x <= w - 8; x += 8) {
        const int16_t* s = src + x;
        uint16_t*      d = dst + x;
        int16x8_t      r[SUBPEL_TAPS + 3];
        for (int k = 0; k < taps - 1; ++k) {
            r[k] = vld1q_s16(s + k * src_stride);
        }
        s += (taps - 1) * src_stride;
        int y = h;
        for (; y >= 4; y -= 4) {
            for (int i = 0; i < 4; ++i) {
                r[taps - 1 + i] = vld1q_s16(s + i * src_stride);
            }
            for (int i = 0; i < 4; ++i) {
                int32x4_t lo, hi;
                mla_8(r + i, f + k0, taps, rnd, &lo, &hi);
                const uint16x8_t o = vcombine_u16(qshrun_s32(lo, sh), qshrun_s32(hi, sh));
                vst1q_u16(d + i * dst_stride, vminq_u16(o, max));
            }
            for (int k = 0; k < taps - 1; ++k) {
                r[k] = r[k + 4];
            }
            s += 4 * src_stride;
            d += 4 * dst_stride;
        }
        for (; y > 0; --y) {
            int32x4_t lo, hi;
            r[taps - 1] = vld1q_s16(s);
            mla_8(r, f + k0, taps, rnd, &lo, &hi);
            const uint16x8_t o = vcombine_u16(qshrun_s32(lo, sh), qshrun_s32(hi, sh));
            vst1q_u16(d, vminq_u16(o, max));
            for (int k = 0; k < taps - 1; ++k) {
                r[k] = r[k + 1];
            }
            s += src_stride;
            d += dst_stride;
        }
    }
    if (x < w) {
        const int16_t* s = src + x;
        uint16_t*      d = dst + x;
        int16x4_t      r[SUBPEL_TAPS + 3];
        for (int k = 0; k < taps - 1; ++k) {
            r[k] = vld1_s16(s + k * src_stride);
        }
        s += (taps - 1) * src_stride;
        int y = h;
        for (; y >= 4; y -= 4) {
            for (int i = 0; i < 4; ++i) {
                r[taps - 1 + i] = vld1_s16(s + i * src_stride);
            }
            for (int i = 0; i < 4; ++i) {
                const int32x4_t acc = mla_4(r + i, f + k0, taps, rnd);
                vst1_u16(d + i * dst_stride, vmin_u16(qshrun_s32(acc, sh), vget_low_u16(max)));
            }
            for (int k = 0; k < taps - 1; ++k) {
                r[k] = r[k + 4];
            }
            s += 4 * src_stride;
            d += 4 * dst_stride;
        }
        for (; y > 0; --y) {
            r[taps - 1]         = vld1_s16(s);
            const int32x4_t acc = mla_4(r, f + k0, taps, rnd);
            vst1_u16(d, vmin_u16(qshrun_s32(acc, sh), vget_low_u16(max)));
            for (int k = 0; k < taps - 1; ++k) {
                r[k] = r[k + 1];
            }
            s += src_stride;
            d += dst_stride;
        }
    }
}

// src points at the pixel under kernel tap 0.
static void highbd_convolve_horiz(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride, int w,
                                  int h, const int16_t* kernel, int32_t init, uint16_t max_val) {
    switch (kernel_taps(kernel)) {
    case 8:
        convolve_horiz_neon(src, src_stride, dst, dst_stride, w, h, kernel, 8, init, max_val);
        break;
    case 6:
        convolve_horiz_neon(src, src_stride, dst, dst_stride, w, h, kernel, 6, init, max_val);
        break;
    case 4:
        convolve_horiz_neon(src, src_stride, dst, dst_stride, w, h, kernel, 4, init, max_val);
        break;
    default:
        convolve_horiz_neon(src, src_stride, dst, dst_stride, w, h, kernel, 2, init, max_val);
        break;
    }
}

// src points at the pixel under kernel tap 0.
static void highbd_convolve_2d_horiz(const uint16_t* src, ptrdiff_t src_stride, int16_t* im, int im_stride, int w,
                                     int h, const int16_t* kernel, int32_t init, int round_0) {
    switch (kernel_taps(kernel)) {
    case 8:
        convolve_2d_horiz_neon(src, src_stride, im, im_stride, w, h, kernel, 8, init, round_0);
        break;
    case 6:
        convolve_2d_horiz_neon(src, src_stride, im, im_stride, w, h, kernel, 6, init, round_0);
        break;
    case 4:
        convolve_2d_horiz_neon(src, src_stride, im, im_stride, w, h, kernel, 4, init, round_0);
        break;
    default:
        convolve_2d_horiz_neon(src, src_stride, im, im_stride, w, h, kernel, 2, init, round_0);
        break;
    }
}

// src points at the row under the first used tap of the kernel.
static void highbd_convolve_vert(const int16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride, int w,
                                 int h, const int16_t* kernel, int taps, int32_t init, int shift, uint16_t max_val) {
    switch (taps) {
    case 8:
        convolve_vert_neon(src, src_stride, dst, dst_stride, w, h, kernel, 8, init, shift, max_val);
        break;
    case 6:
        convolve_vert_neon(src, src_stride, dst, dst_stride, w, h, kernel, 6, init, shift, max_val);
        break;
    case 4:
        convolve_vert_neon(src, src_stride, dst, dst_stride, w, h, kernel, 4, init, shift, max_val);
        break;
    default:
        convolve_vert_neon(src, src_stride, dst, dst_stride, w, h, kernel, 2, init, shift, max_val);
        break;
    }
}

// 1D vertical filter; src points at the row under kernel tap 0.
static void highbd_convolve_vert_1d(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                    int w, int h, const int16_t* kernel, int bd) {
    const int taps = kernel_taps(kernel);
    const int k0   = (SUBPEL_TAPS - taps) / 2;
    highbd_convolve_vert((const int16_t*)src + k0 * src_stride,
                         src_stride,
                         dst,
                         dst_stride,
                         w,
                         h,
                         kernel,
                         taps,
                         1 << (FILTER_BITS - 1),
                         FILTER_BITS,
                         highbd_max_pixel(bd));
}

// The C versions take the kernel table from the filter address (tables are
// 256-byte aligned) and the subpel phase from its offset in the table.
static INLINE const int16_t* convolve8_kernel(const int16_t* filter, int* full_pel) {
    const InterpKernel* const filters = (const InterpKernel*)(((intptr_t)filter) & ~((intptr_t)0xFF));
    const int                 q4      = (int)((const InterpKernel*)(intptr_t)filter - filters);
    *full_pel                         = q4 >> SUBPEL_BITS;
    return filters[q4 & SUBPEL_MASK];
}

void avm_highbd_convolve8_horiz_neon(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                     const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                     int w, int h, int bd) {
    if (x_step_q4 != 16 || (w & 3) || h <= 0) {
        avm_highbd_convolve8_horiz_c(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
        return;
    }
    int                  full_pel;
    const int16_t* const kernel = convolve8_kernel(filter_x, &full_pel);
    src += full_pel - (SUBPEL_TAPS / 2 - 1);
    highbd_convolve_horiz(src, src_stride, dst, dst_stride, w, h, kernel, 1 << (FILTER_BITS - 1), highbd_max_pixel(bd));
}

void avm_highbd_convolve8_vert_neon(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                    const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                    int w, int h, int bd) {
    if (y_step_q4 != 16 || (w & 3) || h <= 0) {
        avm_highbd_convolve8_vert_c(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
        return;
    }
    int                  full_pel;
    const int16_t* const kernel = convolve8_kernel(filter_y, &full_pel);
    src += (full_pel - (SUBPEL_TAPS / 2 - 1)) * src_stride;
    highbd_convolve_vert_1d(src, src_stride, dst, dst_stride, w, h, kernel, bd);
}

void av2_highbd_convolve_x_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                   ConvolveParams* conv_params, int bd) {
    if (filter_params_x->taps != SUBPEL_TAPS || (w & 3) || h <= 0) {
        av2_highbd_convolve_x_sr_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_x, subpel_x_qn, conv_params, bd);
        return;
    }
    const int16_t* x_filter = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    const int      round_0  = conv_params->round_0;
    const int      bits     = FILTER_BITS - round_0;
    assert(bits >= 0);
    // ROUND(ROUND(sum, round_0), bits) as one shift by FILTER_BITS.
    const int32_t init = ((1 << round_0) >> 1) + (((1 << bits) >> 1) << round_0);
    highbd_convolve_horiz(
        src - (SUBPEL_TAPS / 2 - 1), src_stride, dst, dst_stride, w, h, x_filter, init, highbd_max_pixel(bd));
}

void av2_highbd_convolve_y_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd) {
    if (filter_params_y->taps != SUBPEL_TAPS || (w & 3) || h <= 0) {
        av2_highbd_convolve_y_sr_c(src, src_stride, dst, dst_stride, w, h, filter_params_y, subpel_y_qn, bd);
        return;
    }
    const int16_t* y_filter = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);
    highbd_convolve_vert_1d(src - (SUBPEL_TAPS / 2 - 1) * src_stride, src_stride, dst, dst_stride, w, h, y_filter, bd);
}

void av2_highbd_convolve_2d_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x,
                                    const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                    const int subpel_y_qn, ConvolveParams* conv_params, int bd) {
    if (filter_params_x->taps != SUBPEL_TAPS || filter_params_y->taps != SUBPEL_TAPS || (w & 3) || h <= 0) {
        av2_highbd_convolve_2d_sr_c(src,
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
    assert(w <= MAX_SB_SIZE && h <= MAX_SB_SIZE);
    DECLARE_ALIGNED(16, int16_t, im_block[(MAX_SB_SIZE + SUBPEL_TAPS - 1) * MAX_SB_SIZE]);
    const int16_t* x_filter    = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    const int16_t* y_filter    = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);
    const int      y_taps      = kernel_taps(y_filter);
    const int      y_k0        = (SUBPEL_TAPS - y_taps) / 2;
    const int      im_h        = h + y_taps - 1;
    const int      round_0     = conv_params->round_0;
    const int      round_1     = conv_params->round_1;
    const int      bits        = 2 * FILTER_BITS - round_0 - round_1;
    const int      offset_bits = bd + 2 * FILTER_BITS - round_0;
    assert(bits >= 0);

    // Only the rows under the used vertical taps are filtered horizontally.
    const uint16_t* src_h  = src - (SUBPEL_TAPS / 2 - 1 - y_k0) * src_stride - (SUBPEL_TAPS / 2 - 1);
    const int32_t   h_init = (1 << (bd + FILTER_BITS - 1)) + ((1 << round_0) >> 1);
    highbd_convolve_2d_horiz(src_h, src_stride, im_block, w, w, im_h, x_filter, h_init, round_0);

    // ROUND(ROUND(sum, round_1) - offset, bits) as one shift by round_1 + bits,
    // with the offset folded into the accumulator start.
    const int32_t v_init = ((1 << round_1) >> 1) - (1 << (offset_bits - 1)) + (((1 << bits) >> 1) << round_1);
    highbd_convolve_vert(
        im_block, w, dst, dst_stride, w, h, y_filter, y_taps, v_init, round_1 + bits, highbd_max_pixel(bd));
}
