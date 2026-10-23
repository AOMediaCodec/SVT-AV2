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

#include "common_dsp_rtcd.h"

#include "av2/common/warp_motion2.h"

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
