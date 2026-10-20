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

// NEON high bit depth directional intra prediction with the 4-tap
// interpolation filter (zones 1, 2 and 3), same output as
// av2_highbd_dr_prediction_z{1,2,3}_idif_c(). Zone 1 works on rows. Zone 3
// filters columns and transposes them in 8x8 (or 4-wide/4-high) tiles. Zone 2
// takes the above edge row-wise and the left edge column-wise, and selects
// between them per pixel.

#include <arm_neon.h>
#include <assert.h>

#include "common_dsp_rtcd.h"
#include "definitions.h"
#include "recon_intra.h"

// Left margin of the zone 2 edge copies. Lanes that read it are replaced by
// the other edge.
#define Z2_EDGE_PAD 16

DECLARE_ALIGNED(16, static const uint16_t, lane_index[8]) = {0, 1, 2, 3, 4, 5, 6, 7};

// out[i] = clip(round(f[0] * src[i] + f[1] * src[i + 1] + f[2] * src[i + 2] +
// f[3] * src[i + 3])), i = 0..7.
// Bit depth 8: taps 1 and 2 are >= 0 and taps 0 and 3 are <= 0, so both sums
// fit in 16 bits. Their difference saturates at 0, which is where a negative
// sum is clipped anyway.
static AVM_FORCE_INLINE uint16x8_t filter8_lbd(const uint16_t* src, int16x4_t f, uint16x8_t max_val) {
    const uint16x4_t fa  = vreinterpret_u16_s16(vabs_s16(f));
    const uint16x8_t s0  = vld1q_u16(src + 0);
    const uint16x8_t s1  = vld1q_u16(src + 1);
    const uint16x8_t s2  = vld1q_u16(src + 2);
    const uint16x8_t s3  = vld1q_u16(src + 3);
    uint16x8_t       pos = vmulq_lane_u16(s1, fa, 1);
    pos                  = vmlaq_lane_u16(pos, s2, fa, 2);
    uint16x8_t neg       = vmulq_lane_u16(s0, fa, 0);
    neg                  = vmlaq_lane_u16(neg, s3, fa, 3);
    return vminq_u16(vrshrq_n_u16(vqsubq_u16(pos, neg), POWER_DR_INTERP_FILTER), max_val);
}

static AVM_FORCE_INLINE uint16x8_t filter8_hbd(const uint16_t* src, int16x4_t f, uint16x8_t max_val) {
    const int16x8_t s0 = vreinterpretq_s16_u16(vld1q_u16(src + 0));
    const int16x8_t s1 = vreinterpretq_s16_u16(vld1q_u16(src + 1));
    const int16x8_t s2 = vreinterpretq_s16_u16(vld1q_u16(src + 2));
    const int16x8_t s3 = vreinterpretq_s16_u16(vld1q_u16(src + 3));

    int32x4_t lo = vmull_lane_s16(vget_low_s16(s0), f, 0);
    lo           = vmlal_lane_s16(lo, vget_low_s16(s1), f, 1);
    lo           = vmlal_lane_s16(lo, vget_low_s16(s2), f, 2);
    lo           = vmlal_lane_s16(lo, vget_low_s16(s3), f, 3);
    int32x4_t hi = vmull_lane_s16(vget_high_s16(s0), f, 0);
    hi           = vmlal_lane_s16(hi, vget_high_s16(s1), f, 1);
    hi           = vmlal_lane_s16(hi, vget_high_s16(s2), f, 2);
    hi           = vmlal_lane_s16(hi, vget_high_s16(s3), f, 3);

    const uint16x8_t res = vcombine_u16(vqrshrun_n_s32(lo, POWER_DR_INTERP_FILTER),
                                        vqrshrun_n_s32(hi, POWER_DR_INTERP_FILTER));
    return vminq_u16(res, max_val);
}

static AVM_FORCE_INLINE uint16x4_t filter4_lbd(const uint16_t* src, int16x4_t f, uint16x4_t max_val) {
    const uint16x4_t fa  = vreinterpret_u16_s16(vabs_s16(f));
    const uint16x4_t s0  = vld1_u16(src + 0);
    const uint16x4_t s1  = vld1_u16(src + 1);
    const uint16x4_t s2  = vld1_u16(src + 2);
    const uint16x4_t s3  = vld1_u16(src + 3);
    uint16x4_t       pos = vmul_lane_u16(s1, fa, 1);
    pos                  = vmla_lane_u16(pos, s2, fa, 2);
    uint16x4_t neg       = vmul_lane_u16(s0, fa, 0);
    neg                  = vmla_lane_u16(neg, s3, fa, 3);
    return vmin_u16(vrshr_n_u16(vqsub_u16(pos, neg), POWER_DR_INTERP_FILTER), max_val);
}

static AVM_FORCE_INLINE uint16x4_t filter4_hbd(const uint16_t* src, int16x4_t f, uint16x4_t max_val) {
    int32x4_t acc = vmull_lane_s16(vreinterpret_s16_u16(vld1_u16(src + 0)), f, 0);
    acc           = vmlal_lane_s16(acc, vreinterpret_s16_u16(vld1_u16(src + 1)), f, 1);
    acc           = vmlal_lane_s16(acc, vreinterpret_s16_u16(vld1_u16(src + 2)), f, 2);
    acc           = vmlal_lane_s16(acc, vreinterpret_s16_u16(vld1_u16(src + 3)), f, 3);
    return vmin_u16(vqrshrun_n_s32(acc, POWER_DR_INTERP_FILTER), max_val);
}

// w (4 or 8) filtered outputs. For w == 4 both halves of the result hold them.
static AVM_FORCE_INLINE uint16x8_t filter_w(const uint16_t* src, int16x4_t f, uint16x8_t max_val, int w, int lbd) {
    if (w == 4) {
        const uint16x4_t v = lbd ? filter4_lbd(src, f, vget_low_u16(max_val))
                                 : filter4_hbd(src, f, vget_low_u16(max_val));
        return vcombine_u16(v, v);
    }
    return lbd ? filter8_lbd(src, f, max_val) : filter8_hbd(src, f, max_val);
}

static AVM_FORCE_INLINE void store_w(uint16_t* dst, uint16x8_t v, int w) {
    if (w == 4) {
        vst1_u16(dst, vget_low_u16(v));
    } else {
        vst1q_u16(dst, v);
    }
}

static AVM_FORCE_INLINE int16x4_t load_filter(int shift) {
    return vld1_s16(av2_dr_interp_filter[shift]);
}

// Transposes tw (4 or 8) column vectors of th (4 or 8) samples into th row
// vectors of tw samples. 4-sample vectors use the low half.
static AVM_FORCE_INLINE void transpose_tile(const uint16x8_t* col, uint16x8_t* row, int tw, int th) {
    if (tw == 8 && th == 8) {
        const uint16x8_t t0 = vtrn1q_u16(col[0], col[1]);
        const uint16x8_t t1 = vtrn2q_u16(col[0], col[1]);
        const uint16x8_t t2 = vtrn1q_u16(col[2], col[3]);
        const uint16x8_t t3 = vtrn2q_u16(col[2], col[3]);
        const uint16x8_t t4 = vtrn1q_u16(col[4], col[5]);
        const uint16x8_t t5 = vtrn2q_u16(col[4], col[5]);
        const uint16x8_t t6 = vtrn1q_u16(col[6], col[7]);
        const uint16x8_t t7 = vtrn2q_u16(col[6], col[7]);
        // Rows 0|4, 2|6, 1|5 and 3|7 of columns 0-3, then of columns 4-7.
        const uint32x4_t u0 = vtrn1q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2));
        const uint32x4_t u1 = vtrn2q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2));
        const uint32x4_t u2 = vtrn1q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3));
        const uint32x4_t u3 = vtrn2q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3));
        const uint32x4_t u4 = vtrn1q_u32(vreinterpretq_u32_u16(t4), vreinterpretq_u32_u16(t6));
        const uint32x4_t u5 = vtrn2q_u32(vreinterpretq_u32_u16(t4), vreinterpretq_u32_u16(t6));
        const uint32x4_t u6 = vtrn1q_u32(vreinterpretq_u32_u16(t5), vreinterpretq_u32_u16(t7));
        const uint32x4_t u7 = vtrn2q_u32(vreinterpretq_u32_u16(t5), vreinterpretq_u32_u16(t7));

        row[0] = vreinterpretq_u16_u64(vtrn1q_u64(vreinterpretq_u64_u32(u0), vreinterpretq_u64_u32(u4)));
        row[4] = vreinterpretq_u16_u64(vtrn2q_u64(vreinterpretq_u64_u32(u0), vreinterpretq_u64_u32(u4)));
        row[2] = vreinterpretq_u16_u64(vtrn1q_u64(vreinterpretq_u64_u32(u1), vreinterpretq_u64_u32(u5)));
        row[6] = vreinterpretq_u16_u64(vtrn2q_u64(vreinterpretq_u64_u32(u1), vreinterpretq_u64_u32(u5)));
        row[1] = vreinterpretq_u16_u64(vtrn1q_u64(vreinterpretq_u64_u32(u2), vreinterpretq_u64_u32(u6)));
        row[5] = vreinterpretq_u16_u64(vtrn2q_u64(vreinterpretq_u64_u32(u2), vreinterpretq_u64_u32(u6)));
        row[3] = vreinterpretq_u16_u64(vtrn1q_u64(vreinterpretq_u64_u32(u3), vreinterpretq_u64_u32(u7)));
        row[7] = vreinterpretq_u16_u64(vtrn2q_u64(vreinterpretq_u64_u32(u3), vreinterpretq_u64_u32(u7)));
    } else if (tw == 4 && th == 8) {
        const uint16x8_t t0 = vtrn1q_u16(col[0], col[1]);
        const uint16x8_t t1 = vtrn2q_u16(col[0], col[1]);
        const uint16x8_t t2 = vtrn1q_u16(col[2], col[3]);
        const uint16x8_t t3 = vtrn2q_u16(col[2], col[3]);
        // Rows 0|4, 2|6, 1|5 and 3|7.
        const uint16x8_t u0 = vreinterpretq_u16_u32(vtrn1q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2)));
        const uint16x8_t u1 = vreinterpretq_u16_u32(vtrn2q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2)));
        const uint16x8_t u2 = vreinterpretq_u16_u32(vtrn1q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3)));
        const uint16x8_t u3 = vreinterpretq_u16_u32(vtrn2q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3)));

        row[0] = u0;
        row[1] = u2;
        row[2] = u1;
        row[3] = u3;
        row[4] = vcombine_u16(vget_high_u16(u0), vget_high_u16(u0));
        row[5] = vcombine_u16(vget_high_u16(u2), vget_high_u16(u2));
        row[6] = vcombine_u16(vget_high_u16(u1), vget_high_u16(u1));
        row[7] = vcombine_u16(vget_high_u16(u3), vget_high_u16(u3));
    } else if (tw == 8 && th == 4) {
        const uint16x8_t q0 = vcombine_u16(vget_low_u16(col[0]), vget_low_u16(col[4]));
        const uint16x8_t q1 = vcombine_u16(vget_low_u16(col[1]), vget_low_u16(col[5]));
        const uint16x8_t q2 = vcombine_u16(vget_low_u16(col[2]), vget_low_u16(col[6]));
        const uint16x8_t q3 = vcombine_u16(vget_low_u16(col[3]), vget_low_u16(col[7]));
        const uint16x8_t t0 = vtrn1q_u16(q0, q1);
        const uint16x8_t t1 = vtrn2q_u16(q0, q1);
        const uint16x8_t t2 = vtrn1q_u16(q2, q3);
        const uint16x8_t t3 = vtrn2q_u16(q2, q3);

        row[0] = vreinterpretq_u16_u32(vtrn1q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2)));
        row[1] = vreinterpretq_u16_u32(vtrn1q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3)));
        row[2] = vreinterpretq_u16_u32(vtrn2q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t2)));
        row[3] = vreinterpretq_u16_u32(vtrn2q_u32(vreinterpretq_u32_u16(t1), vreinterpretq_u32_u16(t3)));
    } else {
        const uint16x8_t q0 = vcombine_u16(vget_low_u16(col[0]), vget_low_u16(col[2]));
        const uint16x8_t q1 = vcombine_u16(vget_low_u16(col[1]), vget_low_u16(col[3]));
        const uint16x8_t t0 = vtrn1q_u16(q0, q1);
        const uint16x8_t t1 = vtrn2q_u16(q0, q1);
        // Rows 0|1 and 2|3.
        const uint16x8_t r01 = vreinterpretq_u16_u32(vuzp1q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t1)));
        const uint16x8_t r23 = vreinterpretq_u16_u32(vuzp2q_u32(vreinterpretq_u32_u16(t0), vreinterpretq_u32_u16(t1)));

        row[0] = r01;
        row[1] = vcombine_u16(vget_high_u16(r01), vget_high_u16(r01));
        row[2] = r23;
        row[3] = vcombine_u16(vget_high_u16(r23), vget_high_u16(r23));
    }
}

// Zones 1 and 3 read ref[-1 .. max_base + 2]. Vectors that cross max_base
// read this copy of ref[max_base - 8 .. max_base + 2] instead; it is followed by
// copies of ref[max_base] (max_base >= 7, so max_base - 8 >= -1).
static AVM_FORCE_INLINE void build_edge_tail(uint16_t* tail, const uint16_t* ref, int max_base) {
    const uint16x8_t fill = vdupq_n_u16(ref[max_base]);
    vst1q_u16(tail + 8, fill);
    vst1q_u16(tail + 16, fill);
    vst1q_u16(tail, vld1q_u16(ref + max_base - 8));
    tail[9]  = ref[max_base + 1];
    tail[10] = ref[max_base + 2];
}

// w outputs along the edge starting at ref index p. Outputs past max_base take
// ref[max_base].
static AVM_FORCE_INLINE uint16x8_t z13_vector(const uint16_t* ref, const uint16_t* tail, int p, int max_base,
                                              int16x4_t f, uint16x8_t max_val, uint16x8_t fill, int w, int lbd) {
    if (p + w - 1 <= max_base) {
        return filter_w(ref + p - 1, f, max_val, w, lbd);
    }
    if (p > max_base) {
        return fill;
    }
    const uint16x8_t v    = filter_w(tail + p - 1 - (max_base - 8), f, max_val, w, lbd);
    const uint16x8_t keep = vcleq_u16(vld1q_u16(lane_index), vdupq_n_u16(max_base - p));
    return vbslq_u16(keep, v, fill);
}

static AVM_FORCE_INLINE void highbd_dr_z1_idif(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                               int dx, int bd, int mrl_index, int w, int lbd) {
    const int        max_base_x = (bw + bh) - 1 + (mrl_index << 1);
    const uint16x8_t max_val    = vdupq_n_u16((1 << bd) - 1);
    const uint16x8_t fill       = vdupq_n_u16(above[max_base_x]);
    uint16_t         tail[24];
    // Only rows that cross max_base_x read the tail; the last row has the
    // largest base.
    if (((dx * (bh + mrl_index)) >> 6) + bw - 1 > max_base_x) {
        build_edge_tail(tail, above, max_base_x);
    }

    int x = dx * (1 + mrl_index);
    for (int r = 0; r < bh; ++r, dst += stride, x += dx) {
        const int base = x >> 6;
        if (base > max_base_x) {
            for (; r < bh; ++r, dst += stride) {
                for (int c = 0; c < bw; c += w) {
                    store_w(dst + c, fill, w);
                }
            }
            return;
        }
        const int16x4_t f = load_filter((x & 0x3F) >> 1);
        for (int c = 0; c < bw; c += w) {
            store_w(dst + c, z13_vector(above, tail, base + c, max_base_x, f, max_val, fill, w, lbd), w);
        }
    }
}

static AVM_FORCE_INLINE void highbd_dr_z3_idif(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* left,
                                               int dy, int bd, int mrl_index, int tw, int th, int lbd) {
    const int        max_base_y = (bw + bh) - 1 + (mrl_index << 1);
    const uint16x8_t max_val    = vdupq_n_u16((1 << bd) - 1);
    const uint16x8_t fill       = vdupq_n_u16(left[max_base_y]);
    uint16_t         tail[24];
    if (((dy * (bw + mrl_index)) >> 6) + bh - 1 > max_base_y) {
        build_edge_tail(tail, left, max_base_y);
    }

    for (int c0 = 0; c0 < bw; c0 += tw) {
        int       base[8];
        int16x4_t f[8];
        for (int j = 0; j < tw; ++j) {
            const int y = dy * (1 + mrl_index + c0 + j);
            base[j]     = y >> 6;
            f[j]        = load_filter((y & 0x3F) >> 1);
        }
        for (int r0 = 0; r0 < bh; r0 += th) {
            uint16x8_t col[8], row[8];
            for (int j = 0; j < tw; ++j) {
                col[j] = z13_vector(left, tail, base[j] + r0, max_base_y, f[j], max_val, fill, th, lbd);
            }
            transpose_tile(col, row, tw, th);
            for (int i = 0; i < th; ++i) {
                store_w(dst + (r0 + i) * stride + c0, row[i], tw);
            }
        }
    }
}

// Copies the n (>= 7) edge samples starting at index min_base - 1 to
// buf[Z2_EDGE_PAD + min_base - 1], after zeroing the margin. Loads stay within
// the n source samples.
static AVM_FORCE_INLINE void copy_z2_edge(uint16_t* buf, const uint16_t* src, int n, int min_base) {
    uint16_t* d = buf + Z2_EDGE_PAD + min_base - 1;
    vst1q_u16(buf, vdupq_n_u16(0));
    vst1q_u16(buf + 8, vdupq_n_u16(0));
    if (n < 8) {
        vst1_u16(d, vld1_u16(src));
        vst1_u16(d + n - 4, vld1_u16(src + n - 4));
        return;
    }
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        vst1q_u16(d + i, vld1q_u16(src + i));
    }
    if (i < n) {
        vst1q_u16(d + n - 8, vld1q_u16(src + n - 8));
    }
}

static AVM_FORCE_INLINE void highbd_dr_z2_idif(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                               const uint16_t* left, int dx, int dy, int bd, int mrl_index, int tw,
                                               int th, int lbd) {
    const int        min_base = -1 - mrl_index;
    const uint16x8_t max_val  = vdupq_n_u16((1 << bd) - 1);
    const int16x8_t  lane     = vreinterpretq_s16_u16(vld1q_u16(lane_index));

    // Row r: above index and filter of column 0. Columns c >= split[r] use the
    // above edge, the others the left edge.
    int     base_x[MAX_TX_SIZE], split[MAX_TX_SIZE];
    uint8_t shift_x[MAX_TX_SIZE];
    for (int r = 0; r < bh; ++r) {
        const int x = -(r + 1 + mrl_index) * dx;
        base_x[r]   = x >> 6;
        shift_x[r]  = (x & 0x3F) >> 1;
        split[r]    = min_base - base_x[r];
    }
    // Column c: left index and filter of row 0.
    int     base_y[MAX_TX_SIZE];
    uint8_t shift_y[MAX_TX_SIZE];
    for (int c = 0; c < bw; ++c) {
        const int y = -(c + 1 + mrl_index) * dy;
        base_y[c]   = y >> 6;
        shift_y[c]  = (y & 0x3F) >> 1;
    }

    // The C code reads above[min_base - 1 .. bw] and left[min_base - 1 .. bh].
    DECLARE_ALIGNED(16, uint16_t, above_buf[Z2_EDGE_PAD + MAX_TX_SIZE + 8]);
    DECLARE_ALIGNED(16, uint16_t, left_buf[Z2_EDGE_PAD + MAX_TX_SIZE + 8]);
    if (split[0] < bw) {
        copy_z2_edge(above_buf, above + min_base - 1, bw - min_base + 2, min_base);
    }
    if (split[bh - 1] > 0) {
        copy_z2_edge(left_buf, left + min_base - 1, bh - min_base + 2, min_base);
    }
    const uint16_t* a = above_buf + Z2_EDGE_PAD;
    const uint16_t* l = left_buf + Z2_EDGE_PAD;

    for (int r0 = 0; r0 < bh; r0 += th) {
        for (int c0 = 0; c0 < bw; c0 += tw) {
            uint16_t* d = dst + r0 * stride + c0;
            // split[] is non-decreasing.
            if (split[r0 + th - 1] <= c0) {
                for (int i = 0; i < th; ++i) {
                    const int r = r0 + i;
                    store_w(d + i * stride,
                            filter_w(a + base_x[r] + c0 - 1, load_filter(shift_x[r]), max_val, tw, lbd),
                            tw);
                }
                continue;
            }

            uint16x8_t col[8], row[8];
            for (int j = 0; j < tw; ++j) {
                const int c = c0 + j;
                int       s = base_y[c] + r0 - 1;
                // No lane of such a vector takes the left edge.
                if (s < -Z2_EDGE_PAD) {
                    s = -Z2_EDGE_PAD;
                }
                col[j] = filter_w(l + s, load_filter(shift_y[c]), max_val, th, lbd);
            }
            transpose_tile(col, row, tw, th);

            for (int i = 0; i < th; ++i) {
                const int  r = r0 + i;
                uint16x8_t v = row[i];
                if (split[r] < c0 + tw) {
                    const uint16x8_t above_v = filter_w(
                        a + base_x[r] + c0 - 1, load_filter(shift_x[r]), max_val, tw, lbd);
                    const uint16x8_t use_above = vcgeq_s16(vaddq_s16(lane, vdupq_n_s16(c0)), vdupq_n_s16(split[r]));
                    v                          = vbslq_u16(use_above, above_v, v);
                }
                store_w(d + i * stride, v, tw);
            }
        }
    }
}

void av2_highbd_dr_prediction_z1_idif_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                           const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    (void)left;
    (void)dy;
    assert(dy == 1);
    assert(dx > 0);
    if (bd <= 8) {
        if (bw == 4) {
            highbd_dr_z1_idif(dst, stride, bw, bh, above, dx, bd, mrl_index, 4, 1);
        } else {
            highbd_dr_z1_idif(dst, stride, bw, bh, above, dx, bd, mrl_index, 8, 1);
        }
    } else {
        if (bw == 4) {
            highbd_dr_z1_idif(dst, stride, bw, bh, above, dx, bd, mrl_index, 4, 0);
        } else {
            highbd_dr_z1_idif(dst, stride, bw, bh, above, dx, bd, mrl_index, 8, 0);
        }
    }
}

void av2_highbd_dr_prediction_z2_idif_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                           const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    assert(dx > 0);
    assert(dy > 0);
    if (bd <= 8) {
        if (bw == 4) {
            if (bh == 4) {
                highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 4, 4, 1);
            } else {
                highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 4, 8, 1);
            }
        } else if (bh == 4) {
            highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 8, 4, 1);
        } else {
            highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 8, 8, 1);
        }
    } else {
        if (bw == 4) {
            if (bh == 4) {
                highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 4, 4, 0);
            } else {
                highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 4, 8, 0);
            }
        } else if (bh == 4) {
            highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 8, 4, 0);
        } else {
            highbd_dr_z2_idif(dst, stride, bw, bh, above, left, dx, dy, bd, mrl_index, 8, 8, 0);
        }
    }
}

void av2_highbd_dr_prediction_z3_idif_neon(uint16_t* dst, ptrdiff_t stride, int bw, int bh, const uint16_t* above,
                                           const uint16_t* left, int dx, int dy, int bd, int mrl_index) {
    (void)above;
    (void)dx;
    assert(dx == 1);
    assert(dy > 0);
    if (bd <= 8) {
        if (bw == 4) {
            if (bh == 4) {
                highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 4, 4, 1);
            } else {
                highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 4, 8, 1);
            }
        } else if (bh == 4) {
            highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 8, 4, 1);
        } else {
            highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 8, 8, 1);
        }
    } else {
        if (bw == 4) {
            if (bh == 4) {
                highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 4, 4, 0);
            } else {
                highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 4, 8, 0);
            }
        } else if (bh == 4) {
            highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 8, 4, 0);
        } else {
            highbd_dr_z3_idif(dst, stride, bw, bh, left, dy, bd, mrl_index, 8, 8, 0);
        }
    }
}
