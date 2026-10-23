/*
 * Copyright(c) 2026 Intel Corporation
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

// AVX2 versions of the 8-bit AV2 smooth and rectangular DC intra predictors of avm_dsp/intrapred.c. They produce
// the same samples as the C versions.

#include <immintrin.h>
#include <string.h>

#include "common_dsp_rtcd.h"

#include "av2/common/warp_motion2.h"
#include "recon_intra.h"

#define BLEND_WEIGHT_MAX 32
#define BLEND_WEIGHT_MAX_LOG2 5

static INLINE int log2_dim(int n) {
    // n is a power of two in [4, 64]
    return n == 4 ? 2 : n == 8 ? 3 : n == 16 ? 4 : n == 32 ? 5 : 6;
}

// Weight of the reference sample at distance i (row or column) from it: BLEND_WEIGHT_MAX halved every
// (1 << scale) / 2 samples, as in the C smooth predictors.
static INLINE int16_t smooth_ref_weight(int i, int scale) {
    const int idx = (i << 1) >> scale;
    return (int16_t)(BLEND_WEIGHT_MAX >> AVMMIN(6, idx));
}

// The smooth predictors in 16-bit lanes. With 8-bit samples every intermediate fits: |ref - base| * distance is at
// most 255 * 63 and |ref - pred| * weight at most 255 * 32. The C divide_round() of a negative value is an arithmetic
// shift, as _mm256_sra_epi16().
//   predv = bl + divide_round((above[c] - bl) * (bh - 1 - r), log2(bh)), then blended towards above[c] by s_top(r)
//   predh = tr + divide_round((left[r] - tr) * (bw - 1 - c), log2(bw)), then blended towards left[r] by s_left(c)
// SMOOTH averages predv and predh, SMOOTH_V keeps predv, SMOOTH_H keeps predh.
enum { SMOOTH_BOTH, SMOOTH_VERT, SMOOTH_HORZ };

static INLINE __m256i smooth_blend(__m256i pred, __m256i ref, __m256i weight) {
    const __m256i rnd = _mm256_set1_epi16(1 << BLEND_WEIGHT_MAX_LOG2);
    const __m256i d   = _mm256_mullo_epi16(_mm256_sub_epi16(ref, pred), weight);
    return _mm256_add_epi16(pred,
                            _mm256_sra_epi16(_mm256_add_epi16(d, rnd), _mm_cvtsi32_si128(BLEND_WEIGHT_MAX_LOG2 + 1)));
}

static INLINE __m128i smooth_blend_128(__m128i pred, __m128i ref, __m128i weight) {
    const __m128i rnd = _mm_set1_epi16(1 << BLEND_WEIGHT_MAX_LOG2);
    const __m128i d   = _mm_mullo_epi16(_mm_sub_epi16(ref, pred), weight);
    return _mm_add_epi16(pred, _mm_sra_epi16(_mm_add_epi16(d, rnd), _mm_cvtsi32_si128(BLEND_WEIGHT_MAX_LOG2 + 1)));
}

// Blocks 4 or 8 wide: one row in the 8 lanes of a 128-bit register
static INLINE void smooth_predictor_narrow(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                           const uint8_t* left, int mode) {
    const int     scale  = ROUND_POWER_OF_TWO((log2_dim(bh) - 2 + log2_dim(bw) - 2), 2);
    const __m128i sh_h   = _mm_cvtsi32_si128(log2_dim(bh));
    const __m128i sh_w   = _mm_cvtsi32_si128(log2_dim(bw));
    const __m128i rnd_h  = _mm_set1_epi16((int16_t)(1 << (log2_dim(bh) - 1)));
    const __m128i rnd_w  = _mm_set1_epi16((int16_t)(1 << (log2_dim(bw) - 1)));
    const __m128i bl     = _mm_set1_epi16(left[bh]);
    const __m128i tr     = _mm_set1_epi16(above[bw]);
    const __m128i top    = bw == 4 ? _mm_cvtepu8_epi16(_mm_cvtsi32_si128(*(const int*)above))
                                   : _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i*)above));
    const __m128i top_bl = _mm_sub_epi16(top, bl);
    // Per-column weights and distances, only used by the horizontal part
    DECLARE_ALIGNED(16, int16_t, s_left_buf[8]) = {0};
    DECLARE_ALIGNED(16, int16_t, dist_w_buf[8]) = {0};
    if (mode != SMOOTH_VERT) {
        for (int c = 0; c < bw; ++c) {
            s_left_buf[c] = smooth_ref_weight(c, scale);
            dist_w_buf[c] = (int16_t)(bw - 1 - c);
        }
    }
    const __m128i s_left = _mm_load_si128((const __m128i*)s_left_buf);
    const __m128i dist_w = _mm_load_si128((const __m128i*)dist_w_buf);

    for (int r = 0; r < bh; ++r) {
        __m128i out;
        __m128i predv = _mm_setzero_si128();
        __m128i predh = _mm_setzero_si128();
        if (mode != SMOOTH_HORZ) {
            const __m128i d = _mm_mullo_epi16(top_bl, _mm_set1_epi16((int16_t)(bh - 1 - r)));
            predv           = _mm_add_epi16(bl, _mm_sra_epi16(_mm_add_epi16(d, rnd_h), sh_h));
            predv           = smooth_blend_128(predv, top, _mm_set1_epi16(smooth_ref_weight(r, scale)));
        }
        if (mode != SMOOTH_VERT) {
            const __m128i l = _mm_set1_epi16(left[r]);
            const __m128i d = _mm_mullo_epi16(_mm_sub_epi16(l, tr), dist_w);
            predh           = _mm_add_epi16(tr, _mm_sra_epi16(_mm_add_epi16(d, rnd_w), sh_w));
            predh           = smooth_blend_128(predh, l, s_left);
        }
        if (mode == SMOOTH_BOTH) {
            out = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(predv, predh), _mm_set1_epi16(1)), 1);
        } else {
            out = mode == SMOOTH_VERT ? predv : predh;
        }
        out = _mm_packus_epi16(out, out);
        if (bw == 4) {
            *(int*)dst = _mm_cvtsi128_si32(out);
        } else {
            _mm_storel_epi64((__m128i*)dst, out);
        }
        dst += stride;
    }
}

// Blocks 16 to 64 wide: 16 columns per 256-bit register
static INLINE void smooth_predictor_wide(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                         const uint8_t* left, int mode) {
    const int     scale = ROUND_POWER_OF_TWO((log2_dim(bh) - 2 + log2_dim(bw) - 2), 2);
    const int     n_vec = bw >> 4;
    const __m128i sh_h  = _mm_cvtsi32_si128(log2_dim(bh));
    const __m128i sh_w  = _mm_cvtsi32_si128(log2_dim(bw));
    const __m256i rnd_h = _mm256_set1_epi16((int16_t)(1 << (log2_dim(bh) - 1)));
    const __m256i rnd_w = _mm256_set1_epi16((int16_t)(1 << (log2_dim(bw) - 1)));
    const __m256i bl    = _mm256_set1_epi16(left[bh]);
    const __m256i tr    = _mm256_set1_epi16(above[bw]);
    __m256i       top[4], top_bl[4], s_left[4], dist_w[4];
    // Per-column weights and distances, only used by the horizontal part
    DECLARE_ALIGNED(32, int16_t, s_left_buf[64]);
    DECLARE_ALIGNED(32, int16_t, dist_w_buf[64]);
    if (mode != SMOOTH_VERT) {
        for (int c = 0; c < bw; ++c) {
            s_left_buf[c] = smooth_ref_weight(c, scale);
            dist_w_buf[c] = (int16_t)(bw - 1 - c);
        }
    }
    for (int v = 0; v < n_vec; ++v) {
        top[v]    = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)(above + 16 * v)));
        top_bl[v] = _mm256_sub_epi16(top[v], bl);
        s_left[v] = mode != SMOOTH_VERT ? _mm256_load_si256((const __m256i*)(s_left_buf + 16 * v))
                                        : _mm256_setzero_si256();
        dist_w[v] = mode != SMOOTH_VERT ? _mm256_load_si256((const __m256i*)(dist_w_buf + 16 * v))
                                        : _mm256_setzero_si256();
    }

    for (int r = 0; r < bh; ++r) {
        const __m256i dist_h = _mm256_set1_epi16((int16_t)(bh - 1 - r));
        const __m256i s_top  = _mm256_set1_epi16(smooth_ref_weight(r, scale));
        const __m256i l      = _mm256_set1_epi16(left[r]);
        const __m256i l_tr   = _mm256_sub_epi16(l, tr);
        for (int v = 0; v < n_vec; ++v) {
            __m256i out;
            __m256i predv = _mm256_setzero_si256();
            __m256i predh = _mm256_setzero_si256();
            if (mode != SMOOTH_HORZ) {
                const __m256i d = _mm256_mullo_epi16(top_bl[v], dist_h);
                predv           = _mm256_add_epi16(bl, _mm256_sra_epi16(_mm256_add_epi16(d, rnd_h), sh_h));
                predv           = smooth_blend(predv, top[v], s_top);
            }
            if (mode != SMOOTH_VERT) {
                const __m256i d = _mm256_mullo_epi16(l_tr, dist_w[v]);
                predh           = _mm256_add_epi16(tr, _mm256_sra_epi16(_mm256_add_epi16(d, rnd_w), sh_w));
                predh           = smooth_blend(predh, l, s_left[v]);
            }
            if (mode == SMOOTH_BOTH) {
                out = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(predv, predh), _mm256_set1_epi16(1)), 1);
            } else {
                out = mode == SMOOTH_VERT ? predv : predh;
            }
            const __m128i packed = _mm_packus_epi16(_mm256_castsi256_si128(out), _mm256_extracti128_si256(out, 1));
            _mm_storeu_si128((__m128i*)(dst + 16 * v), packed);
        }
        dst += stride;
    }
}

static INLINE void smooth_predictor_avx2(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                         const uint8_t* left, int mode) {
    if (bw <= 8) {
        smooth_predictor_narrow(dst, stride, bw, bh, above, left, mode);
    } else {
        smooth_predictor_wide(dst, stride, bw, bh, above, left, mode);
    }
}

#define SMOOTH_PRED_AVX2(width, height)                                              \
    void avm_smooth_predictor_##width##x##height##_avx2(                             \
        uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left) { \
        smooth_predictor_avx2(dst, stride, width, height, above, left, SMOOTH_BOTH); \
    }                                                                                \
    void avm_smooth_v_predictor_##width##x##height##_avx2(                           \
        uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left) { \
        smooth_predictor_avx2(dst, stride, width, height, above, left, SMOOTH_VERT); \
    }                                                                                \
    void avm_smooth_h_predictor_##width##x##height##_avx2(                           \
        uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left) { \
        smooth_predictor_avx2(dst, stride, width, height, above, left, SMOOTH_HORZ); \
    }

/* clang-format off */
SMOOTH_PRED_AVX2(4, 4)
SMOOTH_PRED_AVX2(8, 8)
SMOOTH_PRED_AVX2(16, 16)
SMOOTH_PRED_AVX2(32, 32)
SMOOTH_PRED_AVX2(64, 64)
SMOOTH_PRED_AVX2(4, 8)
SMOOTH_PRED_AVX2(8, 4)
SMOOTH_PRED_AVX2(8, 16)
SMOOTH_PRED_AVX2(16, 8)
SMOOTH_PRED_AVX2(16, 32)
SMOOTH_PRED_AVX2(32, 16)
SMOOTH_PRED_AVX2(32, 64)
SMOOTH_PRED_AVX2(64, 32)
SMOOTH_PRED_AVX2(4, 16)
SMOOTH_PRED_AVX2(16, 4)
SMOOTH_PRED_AVX2(8, 32)
SMOOTH_PRED_AVX2(32, 8)
SMOOTH_PRED_AVX2(16, 64)
SMOOTH_PRED_AVX2(64, 16)
SMOOTH_PRED_AVX2(4, 32)
SMOOTH_PRED_AVX2(32, 4)
SMOOTH_PRED_AVX2(8, 64)
SMOOTH_PRED_AVX2(64, 8)
SMOOTH_PRED_AVX2(4, 64)
SMOOTH_PRED_AVX2(64, 4)
/* clang-format on */
#undef SMOOTH_PRED_AVX2

// Sum of n (4 to 64) 8-bit samples
static INLINE int sum_u8(const uint8_t* p, int n) {
    if (n <= 16) {
        const __m128i v = n == 4 ? _mm_cvtsi32_si128(*(const int*)p)
            : n == 8             ? _mm_loadl_epi64((const __m128i*)p)
                                 : _mm_loadu_si128((const __m128i*)p);
        const __m128i s = _mm_sad_epu8(v, _mm_setzero_si128());
        return _mm_cvtsi128_si32(s) + _mm_extract_epi16(s, 4);
    }
    __m256i s = _mm256_sad_epu8(_mm256_loadu_si256((const __m256i*)p), _mm256_setzero_si256());
    if (n == 64) {
        s = _mm256_add_epi64(s, _mm256_sad_epu8(_mm256_loadu_si256((const __m256i*)(p + 32)), _mm256_setzero_si256()));
    }
    const __m128i s128 = _mm_add_epi64(_mm256_castsi256_si128(s), _mm256_extracti128_si256(s, 1));
    return _mm_cvtsi128_si32(_mm_add_epi64(s128, _mm_srli_si128(s128, 8)));
}

// AV2 rectangular DC: the sum of the neighbours divided by bw + bh with resolve_divisor_32(), as dc_predictor_rect()
static INLINE void dc_predictor_rect_avx2(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                          const uint8_t* left) {
    const int      sum         = sum_u8(above, bw) + sum_u8(left, bh);
    int16_t        shift       = 0;
    const uint16_t scale       = resolve_divisor_32(bw + bh, &shift);
    const uint16_t rounding    = 1 << shift >> 1;
    const int      expected_dc = clip_pixel((sum * scale + rounding) >> shift);
    const __m256i  dc          = _mm256_set1_epi8((char)expected_dc);

    for (int r = 0; r < bh; ++r) {
        if (bw == 4) {
            *(int*)dst = _mm_cvtsi128_si32(_mm256_castsi256_si128(dc));
        } else if (bw == 8) {
            _mm_storel_epi64((__m128i*)dst, _mm256_castsi256_si128(dc));
        } else if (bw == 16) {
            _mm_storeu_si128((__m128i*)dst, _mm256_castsi256_si128(dc));
        } else {
            _mm256_storeu_si256((__m256i*)dst, dc);
            if (bw == 64) {
                _mm256_storeu_si256((__m256i*)(dst + 32), dc);
            }
        }
        dst += stride;
    }
}

#define DC_RECT_PRED_AVX2(width, height)                                             \
    void avm_dc_predictor_##width##x##height##_avx2(                                 \
        uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left) { \
        dc_predictor_rect_avx2(dst, stride, width, height, above, left);             \
    }

/* clang-format off */
DC_RECT_PRED_AVX2(4, 8)
DC_RECT_PRED_AVX2(8, 4)
DC_RECT_PRED_AVX2(4, 16)
DC_RECT_PRED_AVX2(16, 4)
DC_RECT_PRED_AVX2(8, 16)
DC_RECT_PRED_AVX2(16, 8)
DC_RECT_PRED_AVX2(8, 32)
DC_RECT_PRED_AVX2(32, 8)
DC_RECT_PRED_AVX2(16, 32)
DC_RECT_PRED_AVX2(32, 16)
DC_RECT_PRED_AVX2(16, 64)
DC_RECT_PRED_AVX2(64, 16)
DC_RECT_PRED_AVX2(32, 64)
DC_RECT_PRED_AVX2(64, 32)
DC_RECT_PRED_AVX2(4, 32)
DC_RECT_PRED_AVX2(32, 4)
DC_RECT_PRED_AVX2(8, 64)
DC_RECT_PRED_AVX2(64, 8)
DC_RECT_PRED_AVX2(4, 64)
DC_RECT_PRED_AVX2(64, 4)
/* clang-format on */
#undef DC_RECT_PRED_AVX2

// IDIF directional predictors. Along a row (z1, z2 from above) or a column (z3, z2 from left) all the samples use the
// same 4-tap filter, so a line of 16 samples is one filter over 19 consecutive reference samples. A 4-tap sum of 8-bit
// samples does not fit in 16 bits (up to 255 * 131), so it is accumulated in 32 bits.

// Taps (f0, f1) and (f2, f3) of av2_dr_interp_filter[shift], packed as int16 pairs for _mm256_madd_epi16()
DECLARE_ALIGNED(32, static const int32_t, dr_coef01[32]) = {
    (int32_t)0x00800000, (int32_t)0x007ffffe, (int32_t)0x007dfffd, (int32_t)0x007bfffb, (int32_t)0x0079fffa,
    (int32_t)0x0076fff9, (int32_t)0x0074fff7, (int32_t)0x0070fff7, (int32_t)0x006dfff6, (int32_t)0x006afff5,
    (int32_t)0x0066fff5, (int32_t)0x0062fff4, (int32_t)0x005efff4, (int32_t)0x005afff4, (int32_t)0x0055fff4,
    (int32_t)0x0051fff4, (int32_t)0x004cfff4, (int32_t)0x0047fff4, (int32_t)0x0042fff5, (int32_t)0x003dfff5,
    (int32_t)0x0038fff6, (int32_t)0x0034fff6, (int32_t)0x002efff7, (int32_t)0x0029fff8, (int32_t)0x0025fff8,
    (int32_t)0x0020fff9, (int32_t)0x001bfffa, (int32_t)0x0016fffb, (int32_t)0x0011fffc, (int32_t)0x000dfffd,
    (int32_t)0x0008fffe, (int32_t)0x0004ffff};
DECLARE_ALIGNED(32, static const int32_t, dr_coef23[32]) = {
    (int32_t)0x00000000, (int32_t)0xffff0004, (int32_t)0xfffe0008, (int32_t)0xfffd000d, (int32_t)0xfffc0011,
    (int32_t)0xfffb0016, (int32_t)0xfffa001b, (int32_t)0xfff90020, (int32_t)0xfff80025, (int32_t)0xfff80029,
    (int32_t)0xfff7002e, (int32_t)0xfff60034, (int32_t)0xfff60038, (int32_t)0xfff5003d, (int32_t)0xfff50042,
    (int32_t)0xfff40047, (int32_t)0xfff4004c, (int32_t)0xfff40051, (int32_t)0xfff40055, (int32_t)0xfff4005a,
    (int32_t)0xfff4005e, (int32_t)0xfff40062, (int32_t)0xfff50066, (int32_t)0xfff5006a, (int32_t)0xfff6006d,
    (int32_t)0xfff70070, (int32_t)0xfff70074, (int32_t)0xfff90076, (int32_t)0xfffa0079, (int32_t)0xfffb007b,
    (int32_t)0xfffd007d, (int32_t)0xfffe007f};

static INLINE void dr_filter_coeffs(int shift, __m256i* c01, __m256i* c23) {
    *c01 = _mm256_set1_epi32(dr_coef01[shift]);
    *c23 = _mm256_set1_epi32(dr_coef23[shift]);
}

// out[j] = (f0 * p[j] + f1 * p[j + 1] + f2 * p[j + 2] + f3 * p[j + 3] + 64) >> 7 for j in [0, 16), as int16
static INLINE __m256i dr_filter16(const uint8_t* p, __m256i c01, __m256i c23) {
    const __m256i s0  = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)p));
    const __m256i s1  = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)(p + 1)));
    const __m256i s2  = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)(p + 2)));
    const __m256i s3  = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)(p + 3)));
    const __m256i rnd = _mm256_set1_epi32(1 << (POWER_DR_INTERP_FILTER - 1));
    __m256i       lo  = _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(s0, s1), c01),
                                         _mm256_madd_epi16(_mm256_unpacklo_epi16(s2, s3), c23));
    __m256i       hi  = _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(s0, s1), c01),
                                         _mm256_madd_epi16(_mm256_unpackhi_epi16(s2, s3), c23));
    lo                = _mm256_srai_epi32(_mm256_add_epi32(lo, rnd), POWER_DR_INTERP_FILTER);
    hi                = _mm256_srai_epi32(_mm256_add_epi32(hi, rnd), POWER_DR_INTERP_FILTER);
    // The unpacks and the pack work per 128-bit lane, so the samples come back in order
    return _mm256_packs_epi32(lo, hi);
}

// The 16 int16 lanes of v, clipped to 8 bits
static INLINE __m128i pack_u8(__m256i v) {
    return _mm_packus_epi16(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
}

// Store the first n (4, 8 or 16) bytes of v
static INLINE void store_n(uint8_t* dst, __m128i v, int n) {
    if (n == 4) {
        *(int*)dst = _mm_cvtsi128_si32(v);
    } else if (n == 8) {
        _mm_storel_epi64((__m128i*)dst, v);
    } else {
        _mm_storeu_si128((__m128i*)dst, v);
    }
}

// One line of n samples predicted from ref with the clamp of z1 / z3: sample j is the filter at ref[base + j] while
// base + j <= max_base, ref[max_base] after
static INLINE void dr_line_clamped(uint8_t* dst, int n, const uint8_t* ref, int base, int shift, int max_base) {
    const __m256i lane    = _mm256_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m128i max_px8 = _mm_set1_epi8((char)ref[max_base]);
    __m256i       c01, c23;
    dr_filter_coeffs(shift, &c01, &c23);
    for (int j0 = 0; j0 < n; j0 += 16) {
        const int len = AVMMIN(n, 16);
        if (base + j0 > max_base) {
            store_n(dst + j0, max_px8, len);
            continue;
        }
        __m256i v = dr_filter16(ref + base + j0 - 1, c01, c23);
        v         = _mm256_blendv_epi8(v,
                                       _mm256_set1_epi16(ref[max_base]),
                                       _mm256_cmpgt_epi16(lane, _mm256_set1_epi16((int16_t)(max_base - base - j0))));
        store_n(dst + j0, pack_u8(v), len);
    }
}

// Lines shorter than 16 samples share a register: four lines of 4 or two lines of 8, each with its own base, filter
// and clamp (as dr_line_clamped()). A line whose base is past max_base is fully clamped, so it reads ref[max_base].

// Taps of the lines a (low 128 bits) and b (high 128 bits)
static INLINE __m256i dr_line_pair_coeffs(const int32_t* coef, int shift_a, int shift_b) {
    return _mm256_setr_m128i(_mm_set1_epi32(coef[shift_a]), _mm_set1_epi32(coef[shift_b]));
}

static INLINE __m256i dr_filter_lines(__m256i w, const uint8_t* shuf, __m256i c01_lo, __m256i c23_lo, __m256i c01_hi,
                                      __m256i c23_hi) {
    // s_t: the zero-extended samples p[j + t] of each line
    const __m256i s0  = _mm256_shuffle_epi8(w, _mm256_load_si256((const __m256i*)shuf));
    const __m256i s1  = _mm256_shuffle_epi8(w, _mm256_load_si256((const __m256i*)(shuf + 32)));
    const __m256i s2  = _mm256_shuffle_epi8(w, _mm256_load_si256((const __m256i*)(shuf + 64)));
    const __m256i s3  = _mm256_shuffle_epi8(w, _mm256_load_si256((const __m256i*)(shuf + 96)));
    const __m256i rnd = _mm256_set1_epi32(1 << (POWER_DR_INTERP_FILTER - 1));
    __m256i       lo  = _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(s0, s1), c01_lo),
                                         _mm256_madd_epi16(_mm256_unpacklo_epi16(s2, s3), c23_lo));
    __m256i       hi  = _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(s0, s1), c01_hi),
                                         _mm256_madd_epi16(_mm256_unpackhi_epi16(s2, s3), c23_hi));
    lo                = _mm256_srai_epi32(_mm256_add_epi32(lo, rnd), POWER_DR_INTERP_FILTER);
    hi                = _mm256_srai_epi32(_mm256_add_epi32(hi, rnd), POWER_DR_INTERP_FILTER);
    return _mm256_packs_epi32(lo, hi);
}

// Byte shuffles giving p[j + t], zero-extended to 16 bits, for t = 0..3: from the 8-byte windows of 2 lines per
// 128-bit lane (4 samples per line), or from the 16-byte window of 1 line per 128-bit lane (8 samples)
#define Z 0x80
DECLARE_ALIGNED(32, static const uint8_t, dr_shuf_4x4[4][32]) = {
    {0, Z, 1, Z, 2, Z, 3, Z, 8, Z, 9, Z, 10, Z, 11, Z, 0, Z, 1, Z, 2, Z, 3, Z, 8, Z, 9, Z, 10, Z, 11, Z},
    {1, Z, 2, Z, 3, Z, 4, Z, 9, Z, 10, Z, 11, Z, 12, Z, 1, Z, 2, Z, 3, Z, 4, Z, 9, Z, 10, Z, 11, Z, 12, Z},
    {2, Z, 3, Z, 4, Z, 5, Z, 10, Z, 11, Z, 12, Z, 13, Z, 2, Z, 3, Z, 4, Z, 5, Z, 10, Z, 11, Z, 12, Z, 13, Z},
    {3, Z, 4, Z, 5, Z, 6, Z, 11, Z, 12, Z, 13, Z, 14, Z, 3, Z, 4, Z, 5, Z, 6, Z, 11, Z, 12, Z, 13, Z, 14, Z}};
DECLARE_ALIGNED(32, static const uint8_t, dr_shuf_2x8[4][32]) = {
    {0, Z, 1, Z, 2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 0, Z, 1, Z, 2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z},
    {1, Z, 2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z, 1, Z, 2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z},
    {2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z, 9, Z, 2, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z, 9, Z},
    {3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z, 9, Z, 10, Z, 3, Z, 4, Z, 5, Z, 6, Z, 7, Z, 8, Z, 9, Z, 10, Z}};
#undef Z

// Lines 0..3 of 4 samples (base[0..3], shift[0..3]), as 16 bytes: line 0, 1, 2, 3
static INLINE __m128i dr_4lines4(const uint8_t* ref, const int* base, const int* shift, int max_base, __m256i max_px) {
    const __m256i lane = _mm256_setr_epi16(0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3);
    // Lines 0, 1 in the low 128 bits, 2, 3 in the high ones
    const __m256i w = _mm256_setr_m128i(
        _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)(ref + AVMMIN(base[0], max_base) - 1)),
                           _mm_loadl_epi64((const __m128i*)(ref + AVMMIN(base[1], max_base) - 1))),
        _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)(ref + AVMMIN(base[2], max_base) - 1)),
                           _mm_loadl_epi64((const __m128i*)(ref + AVMMIN(base[3], max_base) - 1))));
    // The low unpacks hold lines 0, 2, the high ones lines 1, 3
    __m256i v = dr_filter_lines(w,
                                &dr_shuf_4x4[0][0],
                                dr_line_pair_coeffs(dr_coef01, shift[0], shift[2]),
                                dr_line_pair_coeffs(dr_coef23, shift[0], shift[2]),
                                dr_line_pair_coeffs(dr_coef01, shift[1], shift[3]),
                                dr_line_pair_coeffs(dr_coef23, shift[1], shift[3]));
    // Clamp limit of each line, repeated over its 4 lanes
    const __m128i lim = _mm_packs_epi32(_mm_sub_epi32(_mm_set1_epi32(max_base), _mm_loadu_si128((const __m128i*)base)),
                                        _mm_setzero_si128());
    const __m128i lim16 = _mm_unpacklo_epi16(lim, lim);
    const __m256i limit = _mm256_setr_m128i(_mm_unpacklo_epi32(lim16, lim16), _mm_unpackhi_epi32(lim16, lim16));
    v                   = _mm256_blendv_epi8(v, max_px, _mm256_cmpgt_epi16(lane, limit));
    return pack_u8(v);
}

// Lines 0, 1 of 8 samples (base[0..1], shift[0..1]), as 16 bytes: line 0, 1
static INLINE __m128i dr_2lines8(const uint8_t* ref, const int* base, const int* shift, int max_base, __m256i max_px) {
    const __m256i lane  = _mm256_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i w     = _mm256_setr_m128i(_mm_loadu_si128((const __m128i*)(ref + AVMMIN(base[0], max_base) - 1)),
                                            _mm_loadu_si128((const __m128i*)(ref + AVMMIN(base[1], max_base) - 1)));
    const __m256i c01   = dr_line_pair_coeffs(dr_coef01, shift[0], shift[1]);
    const __m256i c23   = dr_line_pair_coeffs(dr_coef23, shift[0], shift[1]);
    __m256i       v     = dr_filter_lines(w, &dr_shuf_2x8[0][0], c01, c23, c01, c23);
    const __m256i limit = _mm256_setr_m128i(_mm_set1_epi16((int16_t)(max_base - base[0])),
                                            _mm_set1_epi16((int16_t)(max_base - base[1])));
    v                   = _mm256_blendv_epi8(v, max_px, _mm256_cmpgt_epi16(lane, limit));
    return pack_u8(v);
}

// Lines of n (4 or 8) samples, n_lines of them (a multiple of 16 / n), line i at dst + i * dst_stride
static INLINE void dr_short_lines_clamped(uint8_t* dst, ptrdiff_t dst_stride, int n, int n_lines, const uint8_t* ref,
                                          const int* base, const int* shift, int max_base) {
    const __m256i max_px = _mm256_set1_epi16(ref[max_base]);
    if (n == 4) {
        for (int i = 0; i < n_lines; i += 4) {
            const __m128i out                   = dr_4lines4(ref, base + i, shift + i, max_base, max_px);
            *(int*)(dst + i * dst_stride)       = _mm_cvtsi128_si32(out);
            *(int*)(dst + (i + 1) * dst_stride) = _mm_extract_epi32(out, 1);
            *(int*)(dst + (i + 2) * dst_stride) = _mm_extract_epi32(out, 2);
            *(int*)(dst + (i + 3) * dst_stride) = _mm_extract_epi32(out, 3);
        }
    } else {
        assert(n == 8);
        for (int i = 0; i < n_lines; i += 2) {
            const __m128i out = dr_2lines8(ref, base + i, shift + i, max_base, max_px);
            _mm_storel_epi64((__m128i*)(dst + i * dst_stride), out);
            _mm_storel_epi64((__m128i*)(dst + (i + 1) * dst_stride), _mm_srli_si128(out, 8));
        }
    }
}

// Transpose of an 8x8 block of bytes
static INLINE void transpose_u8_8x8(const uint8_t* src, ptrdiff_t src_stride, uint8_t* dst, ptrdiff_t dst_stride) {
    __m128i r[8];
    for (int i = 0; i < 8; ++i) {
        r[i] = _mm_loadl_epi64((const __m128i*)(src + i * src_stride));
    }
    const __m128i a0   = _mm_unpacklo_epi8(r[0], r[1]);
    const __m128i a1   = _mm_unpacklo_epi8(r[2], r[3]);
    const __m128i a2   = _mm_unpacklo_epi8(r[4], r[5]);
    const __m128i a3   = _mm_unpacklo_epi8(r[6], r[7]);
    const __m128i b0   = _mm_unpacklo_epi16(a0, a1);
    const __m128i b1   = _mm_unpackhi_epi16(a0, a1);
    const __m128i b2   = _mm_unpacklo_epi16(a2, a3);
    const __m128i b3   = _mm_unpackhi_epi16(a2, a3);
    const __m128i c[4] = {
        _mm_unpacklo_epi32(b0, b2), _mm_unpackhi_epi32(b0, b2), _mm_unpacklo_epi32(b1, b3), _mm_unpackhi_epi32(b1, b3)};
    for (int i = 0; i < 4; ++i) {
        _mm_storel_epi64((__m128i*)(dst + (2 * i) * dst_stride), c[i]);
        _mm_storel_epi64((__m128i*)(dst + (2 * i + 1) * dst_stride), _mm_srli_si128(c[i], 8));
    }
}

// Transpose of a 4x4 block of bytes
static INLINE void transpose_u8_4x4(const uint8_t* src, ptrdiff_t src_stride, uint8_t* dst, ptrdiff_t dst_stride) {
    const __m128i a0              = _mm_unpacklo_epi8(_mm_cvtsi32_si128(*(const int*)src),
                                                      _mm_cvtsi32_si128(*(const int*)(src + src_stride)));
    const __m128i a1              = _mm_unpacklo_epi8(_mm_cvtsi32_si128(*(const int*)(src + 2 * src_stride)),
                                                      _mm_cvtsi32_si128(*(const int*)(src + 3 * src_stride)));
    const __m128i b               = _mm_unpacklo_epi16(a0, a1);
    *(int*)dst                    = _mm_cvtsi128_si32(b);
    *(int*)(dst + dst_stride)     = _mm_cvtsi128_si32(_mm_srli_si128(b, 4));
    *(int*)(dst + 2 * dst_stride) = _mm_cvtsi128_si32(_mm_srli_si128(b, 8));
    *(int*)(dst + 3 * dst_stride) = _mm_cvtsi128_si32(_mm_srli_si128(b, 12));
}

// dst (w rows of h bytes) = transpose of src (h rows of w bytes); w and h are multiples of 4
static INLINE void transpose_u8(const uint8_t* src, ptrdiff_t src_stride, uint8_t* dst, ptrdiff_t dst_stride, int h,
                                int w) {
    if (!(h & 7) && !(w & 7)) {
        for (int i = 0; i < h; i += 8) {
            for (int j = 0; j < w; j += 8) {
                transpose_u8_8x8(src + i * src_stride + j, src_stride, dst + j * dst_stride + i, dst_stride);
            }
        }
    } else {
        for (int i = 0; i < h; i += 4) {
            for (int j = 0; j < w; j += 4) {
                transpose_u8_4x4(src + i * src_stride + j, src_stride, dst + j * dst_stride + i, dst_stride);
            }
        }
    }
}

// Zone 1: 0 < angle < 90, the rows from above
void av2_dr_prediction_z1_idif_avx2(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                    const uint8_t* left, int dx, int dy, int mrl_index) {
    (void)left;
    (void)dy;
    assert(dy == 1);
    assert(dx > 0);
    const int max_base_x = (bw + bh) - 1 + (mrl_index << 1);

    if (bw < 16) {
        int base[64], shift[64];
        for (int r = 0; r < bh; ++r) {
            const int x = dx * (1 + mrl_index + r);
            base[r]     = x >> 6;
            shift[r]    = (x & 0x3F) >> 1;
        }
        dr_short_lines_clamped(dst, stride, bw, bh, above, base, shift, max_base_x);
        return;
    }
    int x = dx * (1 + mrl_index);
    for (int r = 0; r < bh; ++r, dst += stride, x += dx) {
        const int base = x >> 6;
        if (base > max_base_x) {
            for (int i = r; i < bh; ++i, dst += stride) {
                memset(dst, above[max_base_x], bw);
            }
            return;
        }
        dr_line_clamped(dst, bw, above, base, (x & 0x3F) >> 1, max_base_x);
    }
}

// Zone 3: 180 < angle < 270, the columns from left: computed as rows, then transposed
void av2_dr_prediction_z3_idif_avx2(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                    const uint8_t* left, int dx, int dy, int mrl_index) {
    (void)above;
    (void)dx;
    assert(dx == 1);
    assert(dy > 0);
    const int max_base_y = (bw + bh) - 1 + (mrl_index << 1);
    // Row c is column c of the prediction
    DECLARE_ALIGNED(32, uint8_t, cols[64 * 64]);

    if (bh < 16) {
        int base[64], shift[64];
        for (int c = 0; c < bw; ++c) {
            const int y = dy * (1 + mrl_index + c);
            base[c]     = y >> 6;
            shift[c]    = (y & 0x3F) >> 1;
        }
        if (bh == 4) {
            // 4 columns of 4 samples per register, transposed in it
            const __m256i max_px  = _mm256_set1_epi16(left[max_base_y]);
            const __m128i to_rows = _mm_setr_epi8(0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15);
            for (int c = 0; c < bw; c += 4) {
                const __m128i rows        = _mm_shuffle_epi8(dr_4lines4(left, base + c, shift + c, max_base_y, max_px),
                                                             to_rows);
                *(int*)(dst + c)          = _mm_cvtsi128_si32(rows);
                *(int*)(dst + stride + c) = _mm_extract_epi32(rows, 1);
                *(int*)(dst + 2 * stride + c) = _mm_extract_epi32(rows, 2);
                *(int*)(dst + 3 * stride + c) = _mm_extract_epi32(rows, 3);
            }
            return;
        }
        dr_short_lines_clamped(cols, 64, bh, bw, left, base, shift, max_base_y);
    } else {
        int y = dy * (1 + mrl_index);
        for (int c = 0; c < bw; ++c, y += dy) {
            dr_line_clamped(cols + c * 64, bh, left, y >> 6, (y & 0x3F) >> 1, max_base_y);
        }
    }
    transpose_u8(cols, 64, dst, stride, bw, bh);
}

// Zone 2: 90 < angle < 180. Sample (r, c) is predicted from above when c >= c_thr(r) = min_base_x - (x0(r) >> 6) with
// x0(r) = -(r + 1 + mrl_index) * dx, from left otherwise. c_thr(r) grows with r. In a row the samples from above
// share one filter, as do the samples from left in a column: the samples from left are computed column by column,
// transposed, then blended in each row with the samples from above. Only the 16-sample chunks holding samples used
// are computed, so the reference reads stay within 21 samples before index 0.
void av2_dr_prediction_z2_idif_avx2(uint8_t* dst, ptrdiff_t stride, int bw, int bh, const uint8_t* above,
                                    const uint8_t* left, int dx, int dy, int mrl_index) {
    assert(dx > 0);
    assert(dy > 0);
    const int min_base_x = -1 - mrl_index;
    const int min_base_y = -1 - mrl_index;
#define Z2_C_THR(r) AVMMAX(0, AVMMIN(bw, min_base_x - ((-((r) + 1 + mrl_index) * dx) >> 6)))
    const int n_left_cols = Z2_C_THR(bh - 1);
    DECLARE_ALIGNED(32, uint8_t, from_left[64 * 64]);

    if (n_left_cols > 0) {
        // Row c is column c of the samples from left; the transpose works on multiples of 4
        DECLARE_ALIGNED(32, uint8_t, cols[64 * 64]);
        const int n_cols = (n_left_cols + 3) & ~3;
        for (int c = 0; c < n_cols; ++c) {
            const int y0     = -(c + 1 + mrl_index) * dy;
            const int base_y = y0 >> 6;
            __m256i   c01, c23;
            dr_filter_coeffs((y0 & 0x3F) >> 1, &c01, &c23);
            for (int r0 = 0; r0 < bh; r0 += 16) {
                const int len = AVMMIN(bh, 16);
                // Sample (r, c) is from left when c < c_thr(r): the last row of the chunk is the most likely
                if (c < n_left_cols && c < Z2_C_THR(AVMMIN(r0 + 15, bh - 1))) {
                    assert(base_y + AVMMIN(r0 + 15, bh - 1) >= min_base_y);
                    store_n(cols + c * 64 + r0, pack_u8(dr_filter16(left + base_y + r0 - 1, c01, c23)), len);
                } else {
                    store_n(cols + c * 64 + r0, _mm_setzero_si128(), len);
                }
            }
        }
        transpose_u8(cols, 64, from_left, 64, n_cols, bh);
    }
    (void)min_base_y;

    for (int r = 0; r < bh; ++r, dst += stride) {
        const int x0    = -(r + 1 + mrl_index) * dx;
        const int base  = x0 >> 6;
        const int c_thr = Z2_C_THR(r);
        __m256i   c01, c23;
        dr_filter_coeffs((x0 & 0x3F) >> 1, &c01, &c23);
        for (int c0 = 0; c0 < bw; c0 += 16) {
            const int len = AVMMIN(bw, 16);
            __m128i   v;
            if (c0 + len <= c_thr) {
                v = _mm_loadu_si128((const __m128i*)(from_left + r * 64 + c0));
            } else {
                v = pack_u8(dr_filter16(above + base + c0 - 1, c01, c23));
                if (c0 < c_thr) {
                    const __m128i from_l = _mm_loadu_si128((const __m128i*)(from_left + r * 64 + c0));
                    const __m128i lane   = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
                    v = _mm_blendv_epi8(v, from_l, _mm_cmplt_epi8(lane, _mm_set1_epi8((char)(c_thr - c0))));
                }
            }
            store_n(dst + c0, v, len);
        }
    }
#undef Z2_C_THR
}
