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

// NEON high bit-depth directional intra predictors (zones 1-3, two-tap
// interpolation), same output as av2_highbd_dr_prediction_z{1,2,3}_c() for
// samples below 2^15. a + ((b - a) * s + 16) >> 5 is computed with SQRDMULH
// against s << 10. Zone 1 runs along rows of the above edge. Zone 3 runs along
// columns of the left edge and transposes 8x8 (or 4-wide/4-high) tiles in
// registers. Zone 2 combines a row pass over the above edge with a transposed
// column pass over the left edge, per tile.
#include <arm_neon.h>

#include "common_dsp_rtcd.h"
#include "definitions.h"
#include "transpose_neon.h"
#include "av2/common/enums.h"

// These kernels may read up to 11 edge samples before index 0 (8 when mrl_index is 0) and up to 4 past the
// range the C reads. The encoder's neighbor buffers cover this, and the output does not depend on those samples.

#define DR_MAX_SIZE 64
// Edge copy: up to 2 * DR_MAX_SIZE + 6 samples, then the last one repeated
// for a full row or column read past it.
#define DR_REF_LEN (3 * DR_MAX_SIZE + 32)

static inline uint16x8_t dr_interp_8(const uint16_t* p, const int16x8_t mul) {
    const int16x8_t a = vreinterpretq_s16_u16(vld1q_u16(p));
    const int16x8_t b = vreinterpretq_s16_u16(vld1q_u16(p + 1));
    return vreinterpretq_u16_s16(vaddq_s16(a, vqrdmulhq_s16(vsubq_s16(b, a), mul)));
}

static inline uint16x4_t dr_interp_4(const uint16_t* p, const int16x4_t mul) {
    const int16x4_t a = vreinterpret_s16_u16(vld1_u16(p));
    const int16x4_t b = vreinterpret_s16_u16(vld1_u16(p + 1));
    return vreinterpret_u16_s16(vadd_s16(a, vqrdmulh_s16(vsub_s16(b, a), mul)));
}

static inline int16_t dr_mul(const int pos) {
    return (int16_t)(((pos & 0x3F) >> 1) << 10);
}

// Copies edge[0..max_base] and repeats edge[max_base] for n more samples.
static inline void dr_pad_edge(uint16_t* ref, const uint16_t* edge, const int max_base, const int n) {
    int i = 0;
    for (; i + 8 <= max_base + 1; i += 8) {
        vst1q_u16(ref + i, vld1q_u16(edge + i));
    }
    for (; i <= max_base; i++) {
        ref[i] = edge[i];
    }
    const uint16x8_t v = vdupq_n_u16(edge[max_base]);
    for (i = max_base + 1; i < max_base + 1 + n; i += 8) {
        vst1q_u16(ref + i, v);
    }
}

// Transposes 4x4 blocks in both halves of a0..a3.
static inline void dr_transpose_4x4x2(uint16x8_t* a0, uint16x8_t* a1, uint16x8_t* a2, uint16x8_t* a3) {
    const uint32x4_t t0 = vreinterpretq_u32_u16(vtrn1q_u16(*a0, *a1));
    const uint32x4_t t1 = vreinterpretq_u32_u16(vtrn2q_u16(*a0, *a1));
    const uint32x4_t t2 = vreinterpretq_u32_u16(vtrn1q_u16(*a2, *a3));
    const uint32x4_t t3 = vreinterpretq_u32_u16(vtrn2q_u16(*a2, *a3));
    *a0                 = vreinterpretq_u16_u32(vtrn1q_u32(t0, t2));
    *a1                 = vreinterpretq_u16_u32(vtrn1q_u32(t1, t3));
    *a2                 = vreinterpretq_u16_u32(vtrn2q_u32(t0, t2));
    *a3                 = vreinterpretq_u16_u32(vtrn2q_u32(t1, t3));
}

// On input v[g] holds rows 0..h-1 of column g (g < w); on output v[r] holds
// columns 0..w-1 of row r (r < h). w and h are 4 or 8.
static inline void dr_transpose_tile(uint16x8_t* v, const int w, const int h) {
    if (w == 8 && h == 8) {
        transpose_elems_inplace_u16_8x8(&v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    } else if (w == 8) {
        uint16x8_t q0 = vcombine_u16(vget_low_u16(v[0]), vget_low_u16(v[4]));
        uint16x8_t q1 = vcombine_u16(vget_low_u16(v[1]), vget_low_u16(v[5]));
        uint16x8_t q2 = vcombine_u16(vget_low_u16(v[2]), vget_low_u16(v[6]));
        uint16x8_t q3 = vcombine_u16(vget_low_u16(v[3]), vget_low_u16(v[7]));
        dr_transpose_4x4x2(&q0, &q1, &q2, &q3);
        v[0] = q0;
        v[1] = q1;
        v[2] = q2;
        v[3] = q3;
    } else if (h == 8) {
        dr_transpose_4x4x2(&v[0], &v[1], &v[2], &v[3]);
        v[4] = vcombine_u16(vget_high_u16(v[0]), vget_high_u16(v[0]));
        v[5] = vcombine_u16(vget_high_u16(v[1]), vget_high_u16(v[1]));
        v[6] = vcombine_u16(vget_high_u16(v[2]), vget_high_u16(v[2]));
        v[7] = vcombine_u16(vget_high_u16(v[3]), vget_high_u16(v[3]));
    } else {
        uint16x4_t a0 = vget_low_u16(v[0]), a1 = vget_low_u16(v[1]), a2 = vget_low_u16(v[2]), a3 = vget_low_u16(v[3]);
        transpose_elems_inplace_u16_4x4(&a0, &a1, &a2, &a3);
        v[0] = vcombine_u16(a0, a0);
        v[1] = vcombine_u16(a1, a1);
        v[2] = vcombine_u16(a2, a2);
        v[3] = vcombine_u16(a3, a3);
    }
}

static inline void dr_store(uint16_t* dst, const uint16x8_t v, const int w) {
    if (w == 8) {
        vst1q_u16(dst, v);
    } else {
        vst1_u16(dst, vget_low_u16(v));
    }
}

static inline int dr_size_supported(const int bw, const int bh, const int mrl_index) {
    return (bw == 4 || !(bw & 7)) && (bh == 4 || !(bh & 7)) && bw >= 4 && bh >= 4 && bw <= DR_MAX_SIZE &&
        bh <= DR_MAX_SIZE && mrl_index >= 0 && mrl_index < MRL_LINE_NUMBER;
}

// Zone 1: 0 < angle < 90.
void av2_highbd_dr_prediction_z1_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                      const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    if (!dr_size_supported(bw, bh, mrl_index)) {
        av2_highbd_dr_prediction_z1_c(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index);
        return;
    }
    const int max_base_x = (bw + bh) - 1 + (mrl_index << 1);
    DECLARE_ALIGNED(16, uint16_t, ref[DR_REF_LEN]);
    // Rows that read past above[max_base_x] use a padded copy.
    const uint16_t* src = above;
    if ((((bh + mrl_index) * dx) >> 6) + bw > max_base_x) {
        dr_pad_edge(ref, above, max_base_x, bw + 8);
        src = ref;
    }

    int x = dx * (1 + mrl_index);
    for (int r = 0; r < bh; ++r, dst += stride, x += dx) {
        const int base = x >> 6;
        if (base >= max_base_x) {
            const uint16x8_t v = vdupq_n_u16(above[max_base_x]);
            for (; r < bh; ++r, dst += stride) {
                for (int c = 0; c < bw; c += 8) {
                    dr_store(dst + c, v, AOMMIN(bw, 8));
                }
            }
            return;
        }
        if (bw == 4) {
            vst1_u16(dst, dr_interp_4(src + base, vdup_n_s16(dr_mul(x))));
        } else {
            const int16x8_t mul = vdupq_n_s16(dr_mul(x));
            for (int c = 0; c < bw; c += 8) {
                vst1q_u16(dst + c, dr_interp_8(src + base + c, mul));
            }
        }
    }
}

static inline void dr_z3_tiles(uint16_t* dst, const ptrdiff_t stride, const int bw, const int bh, const uint16_t* src,
                               const int dy, const int mrl_index, const int max_base_y, const int tw, const int th) {
    for (int c0 = 0; c0 < bw; c0 += tw) {
        int       base[8];
        int16x8_t mul[8];
        for (int g = 0; g < tw; g++) {
            const int y = dy * (c0 + g + 1 + mrl_index);
            base[g]     = AOMMIN(y >> 6, max_base_y);
            mul[g]      = vdupq_n_s16(dr_mul(y));
        }
        for (int r0 = 0; r0 < bh; r0 += th) {
            uint16x8_t v[8];
            for (int g = 0; g < tw; g++) {
                v[g] = dr_interp_8(src + base[g] + r0, mul[g]);
            }
            dr_transpose_tile(v, tw, th);
            for (int r = 0; r < th; r++) {
                dr_store(dst + (r0 + r) * stride + c0, v[r], tw);
            }
        }
    }
}

// Zone 3: 180 < angle < 270.
void av2_highbd_dr_prediction_z3_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                      const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    if (!dr_size_supported(bw, bh, mrl_index)) {
        av2_highbd_dr_prediction_z3_c(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index);
        return;
    }
    const int max_base_y = (bw + bh - 1) + (mrl_index << 1);
    DECLARE_ALIGNED(16, uint16_t, ref[DR_REF_LEN]);
    // Columns that read past left[max_base_y] use a padded copy; their base is
    // clamped to max_base_y, where every sample equals left[max_base_y].
    const uint16_t* src = left;
    if ((((bw + mrl_index) * dy) >> 6) + bh > max_base_y) {
        dr_pad_edge(ref, left, max_base_y, bh + 8);
        src = ref;
    }
    if (bw == 4) {
        if (bh == 4) {
            dr_z3_tiles(dst, stride, bw, bh, src, dy, mrl_index, max_base_y, 4, 4);
        } else {
            dr_z3_tiles(dst, stride, bw, bh, src, dy, mrl_index, max_base_y, 4, 8);
        }
    } else {
        if (bh == 4) {
            dr_z3_tiles(dst, stride, bw, bh, src, dy, mrl_index, max_base_y, 8, 4);
        } else {
            dr_z3_tiles(dst, stride, bw, bh, src, dy, mrl_index, max_base_y, 8, 8);
        }
    }
}

// Pixel (r, c) is interpolated from above at x = 64 * c - (r + 1 + mrl) * dx
// when x >> 6 >= -1 - mrl, otherwise from left at y = 64 * r - (c + 1 + mrl) *
// dy. Along a row the above position advances one sample per column with a
// fixed shift; along a column the left position advances one sample per row
// with a fixed shift. Columns below split[r] use left, and split grows with r.
static inline void dr_z2_tiles(uint16_t* dst, const ptrdiff_t stride, const int bw, const int bh, const uint16_t* above,
                               const uint16_t* left, const int dx, const int dy, const int mrl_index, const int tw,
                               const int th) {
    const int        min_base = -1 - mrl_index;
    const uint16x8_t lane     = vcombine_u16(vcreate_u16(0x0003000200010000ULL), vcreate_u16(0x0007000600050004ULL));
    for (int r0 = 0; r0 < bh; r0 += th) {
        int     bx[8], split[8];
        int16_t mulx[8];
        for (int r = 0; r < th; r++) {
            const int x = -((r0 + r + 1 + mrl_index) * dx);
            bx[r]       = x >> 6;
            split[r]    = AOMMIN(bw, AOMMAX(0, min_base - bx[r]));
            mulx[r]     = dr_mul(x);
        }
        for (int c0 = 0; c0 < bw; c0 += tw) {
            uint16_t*  d = dst + r0 * stride + c0;
            uint16x8_t v[8];
            if (split[th - 1] <= c0) {
                // Above only.
                for (int r = 0; r < th; r++, d += stride) {
                    if (tw == 4) {
                        vst1_u16(d, dr_interp_4(above + c0 + bx[r], vdup_n_s16(mulx[r])));
                    } else {
                        vst1q_u16(d, dr_interp_8(above + c0 + bx[r], vdupq_n_s16(mulx[r])));
                    }
                }
                continue;
            }
            for (int g = 0; g < tw; g++) {
                const int y  = -((c0 + g + 1 + mrl_index) * dy);
                const int by = y >> 6;
                // Rows with r + by < min_base use above; skip columns where all do.
                if (r0 + th - 1 + by < min_base) {
                    v[g] = vdupq_n_u16(0);
                } else {
                    v[g] = dr_interp_8(left + r0 + by, vdupq_n_s16(dr_mul(y)));
                }
            }
            dr_transpose_tile(v, tw, th);
            for (int r = 0; r < th; r++, d += stride) {
                if (split[r] >= c0 + tw) {
                    dr_store(d, v[r], tw);
                    continue;
                }
                // Lanes below split read at most tw - 1 samples before above[min_base].
                const uint16x8_t m = vcltq_u16(lane, vdupq_n_u16((uint16_t)AOMMAX(split[r] - c0, 0)));
                if (tw == 4) {
                    const uint16x4_t a = dr_interp_4(above + c0 + bx[r], vdup_n_s16(mulx[r]));
                    vst1_u16(d, vbsl_u16(vget_low_u16(m), vget_low_u16(v[r]), a));
                } else {
                    const uint16x8_t a = dr_interp_8(above + c0 + bx[r], vdupq_n_s16(mulx[r]));
                    vst1q_u16(d, vbslq_u16(m, v[r], a));
                }
            }
        }
    }
}

// Zone 2: 90 < angle < 180.
void av2_highbd_dr_prediction_z2_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                      const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    if (!dr_size_supported(bw, bh, mrl_index)) {
        av2_highbd_dr_prediction_z2_c(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index);
        return;
    }
    if (bw == 4) {
        if (bh == 4) {
            dr_z2_tiles(dst, stride, bw, bh, above, left, dx, dy, mrl_index, 4, 4);
        } else {
            dr_z2_tiles(dst, stride, bw, bh, above, left, dx, dy, mrl_index, 4, 8);
        }
    } else {
        if (bh == 4) {
            dr_z2_tiles(dst, stride, bw, bh, above, left, dx, dy, mrl_index, 8, 4);
        } else {
            dr_z2_tiles(dst, stride, bw, bh, above, left, dx, dy, mrl_index, 8, 8);
        }
    }
}
