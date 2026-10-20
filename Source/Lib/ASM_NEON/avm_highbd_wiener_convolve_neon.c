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
// Non-separable Wiener loop restoration, NEON kernels: origin-symmetric
// convolution with an optional second (cross-plane) input.

#include <arm_neon.h>
#include <assert.h>

#include "config/av2_rtcd.h"

#define MAX_SYM_TAPS 24

typedef struct WienerTaps {
    const int (*config)[3];
    const int (*config2)[3];
    const int16_t* filter;
    // Symmetric tap pairs of the first input and taps of the second input,
    // excluding the center taps.
    int     num_taps;
    int     num_taps2;
    int32_t center;
    int32_t center2;
    int     prec_bits;
    // Tap offsets and values, filled by fill_tap_tables() for blocks that are
    // processed in several parts.
    int     offs[MAX_SYM_TAPS];
    int16_t taps[MAX_SYM_TAPS];
    int     offs2[MAX_SYM_TAPS];
    int16_t taps2[MAX_SYM_TAPS];
} WienerTaps;

// Tap k of the first (symmetric pairs) and second filter. With direct set
// (a compile-time constant) they are read from the configuration, otherwise
// from the tables.
static AVM_FORCE_INLINE int tap_offset(const WienerTaps* t, int k, int stride, const int direct) {
    return direct ? t->config[2 * k][NONSEP_ROW_ID] * stride + t->config[2 * k][NONSEP_COL_ID] : t->offs[k];
}

static AVM_FORCE_INLINE int16_t tap_value(const WienerTaps* t, int k, const int direct) {
    return direct ? t->filter[t->config[2 * k][NONSEP_BUF_POS]] : t->taps[k];
}

static AVM_FORCE_INLINE int tap_offset2(const WienerTaps* t, int k, int stride2, const int direct) {
    return direct ? t->config2[k][NONSEP_ROW_ID] * stride2 + t->config2[k][NONSEP_COL_ID] : t->offs2[k];
}

static AVM_FORCE_INLINE int16_t tap_value2(const WienerTaps* t, int k, const int direct) {
    return direct ? t->filter[t->config2[k][NONSEP_BUF_POS]] : t->taps2[k];
}

// ROUND_POWER_OF_TWO_SIGNED followed by a clamp to [0, max]. A negative value
// rounds to a non-positive one either way and clamps to 0, so a plain
// rounding shift suffices.
static INLINE uint16x4_t round_clip_s32(int32x4_t v, int32x4_t neg_bits, uint16x4_t max) {
    return vmin_u16(vqmovun_s32(vrshlq_s32(v, neg_bits)), max);
}

static INLINE int32x4_t widen_mul_lo(uint16x8_t x, int32_t m) {
    return vmulq_n_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(x))), m);
}

static INLINE int32x4_t widen_mul_hi(uint16x8_t x, int32_t m) {
    return vmulq_n_s32(vreinterpretq_s32_u32(vmovl_high_u16(x)), m);
}

// Filters an 8-wide block of h rows (h is a compile-time constant). The taps
// form the outer loop so that the accumulators of the whole block stay in
// registers.
static AVM_FORCE_INLINE void convolve_w8(const uint16_t* s, int stride, const uint16_t* s2, int stride2, uint16_t* d,
                                         int dst_stride, const WienerTaps* t, const int has_dual, const int direct,
                                         const int h, int32x4_t neg_bits, uint16x4_t max) {
    int32x4_t acc[8][2];
    for (int r = 0; r < h; ++r) {
        const uint16x8_t x = vld1q_u16(s + r * stride);
        acc[r][0]          = widen_mul_lo(x, t->center);
        acc[r][1]          = widen_mul_hi(x, t->center);
    }
    for (int k = 0; k < t->num_taps; ++k) {
        const int       o = tap_offset(t, k, stride, direct);
        const uint16_t* a = s - o;
        const uint16_t* b = s + o;
        const int16x8_t f = vdupq_n_s16(tap_value(t, k, direct));
        for (int r = 0; r < h; ++r) {
            const int16x8_t sum = vaddq_s16(vreinterpretq_s16_u16(vld1q_u16(a + r * stride)),
                                            vreinterpretq_s16_u16(vld1q_u16(b + r * stride)));
            acc[r][0]           = vmlal_s16(acc[r][0], vget_low_s16(sum), vget_low_s16(f));
            acc[r][1]           = vmlal_high_s16(acc[r][1], sum, f);
        }
    }
    if (has_dual) {
        for (int r = 0; r < h; ++r) {
            const uint16x8_t x = vld1q_u16(s2 + r * stride2);
            acc[r][0]          = vaddq_s32(acc[r][0], widen_mul_lo(x, t->center2));
            acc[r][1]          = vaddq_s32(acc[r][1], widen_mul_hi(x, t->center2));
        }
        for (int k = 0; k < t->num_taps2; ++k) {
            const uint16_t* a = s2 + tap_offset2(t, k, stride2, direct);
            const int16x8_t f = vdupq_n_s16(tap_value2(t, k, direct));
            for (int r = 0; r < h; ++r) {
                const int16x8_t x = vreinterpretq_s16_u16(vld1q_u16(a + r * stride2));
                acc[r][0]         = vmlal_s16(acc[r][0], vget_low_s16(x), vget_low_s16(f));
                acc[r][1]         = vmlal_high_s16(acc[r][1], x, f);
            }
        }
    }
    for (int r = 0; r < h; ++r) {
        vst1q_u16(d + r * dst_stride,
                  vcombine_u16(round_clip_s32(acc[r][0], neg_bits, max), round_clip_s32(acc[r][1], neg_bits, max)));
    }
}

// 4-wide version of convolve_w8().
static AVM_FORCE_INLINE void convolve_w4(const uint16_t* s, int stride, const uint16_t* s2, int stride2, uint16_t* d,
                                         int dst_stride, const WienerTaps* t, const int has_dual, const int direct,
                                         const int h, int32x4_t neg_bits, uint16x4_t max) {
    int32x4_t acc[4];
    for (int r = 0; r < h; ++r) {
        acc[r] = vmulq_n_s32(vreinterpretq_s32_u32(vmovl_u16(vld1_u16(s + r * stride))), t->center);
    }
    for (int k = 0; k < t->num_taps; ++k) {
        const int       o = tap_offset(t, k, stride, direct);
        const uint16_t* a = s - o;
        const uint16_t* b = s + o;
        const int16x4_t f = vdup_n_s16(tap_value(t, k, direct));
        for (int r = 0; r < h; ++r) {
            const int16x4_t sum = vadd_s16(vreinterpret_s16_u16(vld1_u16(a + r * stride)),
                                           vreinterpret_s16_u16(vld1_u16(b + r * stride)));
            acc[r]              = vmlal_s16(acc[r], sum, f);
        }
    }
    if (has_dual) {
        for (int r = 0; r < h; ++r) {
            acc[r] = vmlaq_n_s32(acc[r], vreinterpretq_s32_u32(vmovl_u16(vld1_u16(s2 + r * stride2))), t->center2);
        }
        for (int k = 0; k < t->num_taps2; ++k) {
            const uint16_t* a = s2 + tap_offset2(t, k, stride2, direct);
            const int16x4_t f = vdup_n_s16(tap_value2(t, k, direct));
            for (int r = 0; r < h; ++r) {
                acc[r] = vmlal_s16(acc[r], vreinterpret_s16_u16(vld1_u16(a + r * stride2)), f);
            }
        }
    }
    for (int r = 0; r < h; ++r) {
        vst1_u16(d + r * dst_stride, round_clip_s32(acc[r], neg_bits, max));
    }
}

static INLINE uint16_t convolve_pixel(const uint16_t* p, const uint16_t* q, const WienerTaps* t, const int has_dual,
                                      int max) {
    int32_t tmp = t->center * p[0];
    for (int k = 0; k < t->num_taps; ++k) {
        tmp += (int32_t)t->taps[k] * (int16_t)(p[-t->offs[k]] + p[t->offs[k]]);
    }
    if (has_dual) {
        tmp += t->center2 * q[0];
        for (int k = 0; k < t->num_taps2; ++k) {
            tmp += (int32_t)t->taps2[k] * (int16_t)q[t->offs2[k]];
        }
    }
    tmp = ROUND_POWER_OF_TWO_SIGNED(tmp, t->prec_bits);
    return (uint16_t)(tmp < 0 ? 0 : tmp > max ? max : tmp);
}

static INLINE void fill_tap_tables(WienerTaps* t, int stride, int stride2) {
    for (int k = 0; k < t->num_taps; ++k) {
        t->offs[k] = tap_offset(t, k, stride, 1);
        t->taps[k] = tap_value(t, k, 1);
    }
    for (int k = 0; k < t->num_taps2; ++k) {
        t->offs2[k] = tap_offset2(t, k, stride2, 1);
        t->taps2[k] = tap_value2(t, k, 1);
    }
}

// Filters a rows x cols block; s and s2 point at its top-left position in
// the first and second input (s2 is not read when has_dual is 0).
static AVM_FORCE_INLINE void convolve_block(const uint16_t* s, int stride, const uint16_t* s2, int stride2, uint16_t* d,
                                            int dst_stride, int rows, int cols, WienerTaps* t, const int has_dual,
                                            int bit_depth) {
    const int        max      = bit_depth == 10 ? 1023 : bit_depth == 12 ? 4095 : 255;
    const int32x4_t  neg_bits = vdupq_n_s32(-t->prec_bits);
    const uint16x4_t max4     = vdup_n_u16(max);

    // Single 4x4 (multi-class and cross-plane filtering) and 8x8 (single-class
    // filtering) blocks read the taps from the configuration.
    if (rows == 4 && cols == 4) {
        convolve_w4(s, stride, s2, stride2, d, dst_stride, t, has_dual, 1, 4, neg_bits, max4);
        return;
    }
    if (rows == 8 && cols == 8) {
        convolve_w8(s, stride, s2, stride2, d, dst_stride, t, has_dual, 1, 8, neg_bits, max4);
        return;
    }

    fill_tap_tables(t, stride, stride2);
    int r = 0;
    for (; r + 4 <= rows; r += 4) {
        const uint16_t* sr  = s + r * stride;
        const uint16_t* s2r = s2 + r * stride2;
        uint16_t*       dr  = d + r * dst_stride;
        int             c   = 0;
        for (; c + 8 <= cols; c += 8) {
            convolve_w8(sr + c, stride, s2r + c, stride2, dr + c, dst_stride, t, has_dual, 0, 4, neg_bits, max4);
        }
        if (c + 4 <= cols) {
            convolve_w4(sr + c, stride, s2r + c, stride2, dr + c, dst_stride, t, has_dual, 0, 4, neg_bits, max4);
            c += 4;
        }
        for (; c < cols; ++c) {
            for (int i = 0; i < 4; ++i) {
                dr[i * dst_stride + c] = convolve_pixel(sr + i * stride + c, s2r + i * stride2 + c, t, has_dual, max);
            }
        }
    }
    for (; r < rows; ++r) {
        const uint16_t* sr  = s + r * stride;
        const uint16_t* s2r = s2 + r * stride2;
        uint16_t*       dr  = d + r * dst_stride;
        int             c   = 0;
        for (; c + 8 <= cols; c += 8) {
            convolve_w8(sr + c, stride, s2r + c, stride2, dr + c, dst_stride, t, has_dual, 0, 1, neg_bits, max4);
        }
        if (c + 4 <= cols) {
            convolve_w4(sr + c, stride, s2r + c, stride2, dr + c, dst_stride, t, has_dual, 0, 1, neg_bits, max4);
            c += 4;
        }
        for (; c < cols; ++c) {
            dr[c] = convolve_pixel(sr + c, s2r + c, t, has_dual, max);
        }
    }
}

// Returns 0 for configurations the kernels do not handle (left to C).
static INLINE int init_taps(const NonsepFilterConfig* filter_config, const int16_t* filter, int has_dual,
                            WienerTaps* t) {
    t->config    = filter_config->config;
    t->config2   = filter_config->config2;
    t->filter    = filter;
    t->num_taps  = filter_config->num_pixels / 2;
    t->num_taps2 = has_dual ? filter_config->num_pixels2 & ~1 : 0;
    t->prec_bits = filter_config->prec_bits;
    // The center tap of the first filter is unconstrained if the
    // configuration has an odd number of pixels. The second filter has a
    // center tap if it has an odd number of pixels, with the (0, 0) offset as
    // the last entry.
    t->center = 1 << filter_config->prec_bits;
    if (filter_config->num_pixels % 2) {
        t->center += filter[filter_config->config[filter_config->num_pixels - 1][NONSEP_BUF_POS]];
    }
    t->center2 = 0;
    if (has_dual && filter_config->num_pixels2 % 2) {
        t->center2 = filter[filter_config->config2[filter_config->num_pixels2 - 1][NONSEP_BUF_POS]];
    }
    return t->num_taps <= MAX_SYM_TAPS && t->num_taps2 <= MAX_SYM_TAPS;
}

void av2_convolve_symmetric_highbd_neon(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                        const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                        int block_row_begin, int block_row_end, int block_col_begin,
                                        int block_col_end) {
    assert(!filter_config->subtract_center);
    WienerTaps t;
    if (!init_taps(filter_config, filter, 0, &t)) {
        av2_convolve_symmetric_highbd_c(dgd,
                                        stride,
                                        filter_config,
                                        filter,
                                        dst,
                                        dst_stride,
                                        bit_depth,
                                        block_row_begin,
                                        block_row_end,
                                        block_col_begin,
                                        block_col_end);
        return;
    }
    const uint16_t* src = dgd + block_row_begin * stride + block_col_begin;
    convolve_block(src,
                   stride,
                   src,
                   stride,
                   dst + block_row_begin * dst_stride + block_col_begin,
                   dst_stride,
                   block_row_end - block_row_begin,
                   block_col_end - block_col_begin,
                   &t,
                   0,
                   bit_depth);
}

void av2_convolve_symmetric_blk8x8_highbd_neon(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                               const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                               int block_row_begin, int block_row_end, int block_col_begin,
                                               int block_col_end) {
    av2_convolve_symmetric_highbd_neon(dgd,
                                       stride,
                                       filter_config,
                                       filter,
                                       dst,
                                       dst_stride,
                                       bit_depth,
                                       block_row_begin,
                                       block_row_end,
                                       block_col_begin,
                                       block_col_end);
}

void av2_convolve_symmetric_dual_highbd_neon(const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual,
                                             int dgd_dual_stride, const NonsepFilterConfig* filter_config,
                                             const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                             int block_row_begin, int block_row_end, int block_col_begin,
                                             int block_col_end) {
    assert(!filter_config->subtract_center);
    WienerTaps t;
    if (!init_taps(filter_config, filter, 1, &t)) {
        av2_convolve_symmetric_dual_highbd_c(dgd,
                                             dgd_stride,
                                             dgd_dual,
                                             dgd_dual_stride,
                                             filter_config,
                                             filter,
                                             dst,
                                             dst_stride,
                                             bit_depth,
                                             block_row_begin,
                                             block_row_end,
                                             block_col_begin,
                                             block_col_end);
        return;
    }
    convolve_block(dgd + block_row_begin * dgd_stride + block_col_begin,
                   dgd_stride,
                   dgd_dual + block_row_begin * dgd_dual_stride + block_col_begin,
                   dgd_dual_stride,
                   dst + block_row_begin * dst_stride + block_col_begin,
                   dst_stride,
                   block_row_end - block_row_begin,
                   block_col_end - block_col_begin,
                   &t,
                   1,
                   bit_depth);
}
