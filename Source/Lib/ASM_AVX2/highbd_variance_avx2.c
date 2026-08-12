/*
 * Copyright (c) 2018, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#include "definitions.h"
#include <immintrin.h> // AVX2

#include "aom_dsp_rtcd.h"

typedef void (*HighVarianceFn)(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse,
                               int* sum);

static void aom_highbd_calc8x8var_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                       uint32_t* sse, int* sum) {
    __m256i v_sum_d = _mm256_setzero_si256();
    __m256i v_sse_d = _mm256_setzero_si256();
    for (int i = 0; i < 8; i += 2) {
        const __m128i v_p_a0    = _mm_loadu_si128((const __m128i*)src);
        const __m128i v_p_a1    = _mm_loadu_si128((const __m128i*)(src + src_stride));
        const __m128i v_p_b0    = _mm_loadu_si128((const __m128i*)ref);
        const __m128i v_p_b1    = _mm_loadu_si128((const __m128i*)(ref + ref_stride));
        __m256i       v_p_a     = _mm256_castsi128_si256(v_p_a0);
        __m256i       v_p_b     = _mm256_castsi128_si256(v_p_b0);
        v_p_a                   = _mm256_inserti128_si256(v_p_a, v_p_a1, 1);
        v_p_b                   = _mm256_inserti128_si256(v_p_b, v_p_b1, 1);
        const __m256i v_diff    = _mm256_sub_epi16(v_p_a, v_p_b);
        const __m256i v_sqrdiff = _mm256_madd_epi16(v_diff, v_diff);
        v_sum_d                 = _mm256_add_epi16(v_sum_d, v_diff);
        v_sse_d                 = _mm256_add_epi32(v_sse_d, v_sqrdiff);
        src += src_stride * 2;
        ref += ref_stride * 2;
    }
    __m256i       v_sum00 = _mm256_cvtepi16_epi32(_mm256_castsi256_si128(v_sum_d));
    __m256i       v_sum01 = _mm256_cvtepi16_epi32(_mm256_extracti128_si256(v_sum_d, 1));
    __m256i       v_sum0  = _mm256_add_epi32(v_sum00, v_sum01);
    __m256i       v_d_l   = _mm256_unpacklo_epi32(v_sum0, v_sse_d);
    __m256i       v_d_h   = _mm256_unpackhi_epi32(v_sum0, v_sse_d);
    __m256i       v_d_lh  = _mm256_add_epi32(v_d_l, v_d_h);
    const __m128i v_d0_d  = _mm256_castsi256_si128(v_d_lh);
    const __m128i v_d1_d  = _mm256_extracti128_si256(v_d_lh, 1);
    __m128i       v_d     = _mm_add_epi32(v_d0_d, v_d1_d);
    v_d                   = _mm_add_epi32(v_d, _mm_srli_si128(v_d, 8));
    *sum                  = _mm_extract_epi32(v_d, 0);
    *sse                  = _mm_extract_epi32(v_d, 1);
}

static void aom_highbd_calc16x16var_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                         uint32_t* sse, int* sum) {
    __m256i       v_sum_d = _mm256_setzero_si256();
    __m256i       v_sse_d = _mm256_setzero_si256();
    const __m256i one     = _mm256_set1_epi16(1);
    for (int i = 0; i < 16; ++i) {
        const __m256i v_p_a     = _mm256_loadu_si256((const __m256i*)src);
        const __m256i v_p_b     = _mm256_loadu_si256((const __m256i*)ref);
        const __m256i v_diff    = _mm256_sub_epi16(v_p_a, v_p_b);
        const __m256i v_sqrdiff = _mm256_madd_epi16(v_diff, v_diff);
        v_sum_d                 = _mm256_add_epi16(v_sum_d, v_diff);
        v_sse_d                 = _mm256_add_epi32(v_sse_d, v_sqrdiff);
        src += src_stride;
        ref += ref_stride;
    }
    __m256i       v_sum0 = _mm256_madd_epi16(v_sum_d, one);
    __m256i       v_d_l  = _mm256_unpacklo_epi32(v_sum0, v_sse_d);
    __m256i       v_d_h  = _mm256_unpackhi_epi32(v_sum0, v_sse_d);
    __m256i       v_d_lh = _mm256_add_epi32(v_d_l, v_d_h);
    const __m128i v_d0_d = _mm256_castsi256_si128(v_d_lh);
    const __m128i v_d1_d = _mm256_extracti128_si256(v_d_lh, 1);
    __m128i       v_d    = _mm_add_epi32(v_d0_d, v_d1_d);
    v_d                  = _mm_add_epi32(v_d, _mm_srli_si128(v_d, 8));
    *sum                 = _mm_extract_epi32(v_d, 0);
    *sse                 = _mm_extract_epi32(v_d, 1);
}

static void highbd_10_variance_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, int w,
                                    int h, uint32_t* sse, int* sum, HighVarianceFn var_fn, int block_size) {
    int      i, j;
    uint64_t sse_long = 0;
    int32_t  sum_long = 0;

    for (i = 0; i < h; i += block_size) {
        for (j = 0; j < w; j += block_size) {
            unsigned int sse0;
            int          sum0;
            var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j, ref_stride, &sse0, &sum0);
            sse_long += sse0;
            sum_long += sum0;
        }
    }
    *sum = ROUND_POWER_OF_TWO(sum_long, 2);
    *sse = (uint32_t)ROUND_POWER_OF_TWO(sse_long, 4);
}

#define VAR_FN(w, h, block_size, shift)                                                            \
    uint32_t svt_aom_highbd_10_variance##w##x##h##_avx2(                                           \
        const uint8_t* src8, int src_stride, const uint8_t* ref8, int ref_stride, uint32_t* sse) { \
        int       sum;                                                                             \
        int64_t   var;                                                                             \
        uint16_t* src = CONVERT_TO_SHORTPTR(src8);                                                 \
        uint16_t* ref = CONVERT_TO_SHORTPTR(ref8);                                                 \
        highbd_10_variance_avx2(src,                                                               \
                                src_stride,                                                        \
                                ref,                                                               \
                                ref_stride,                                                        \
                                w,                                                                 \
                                h,                                                                 \
                                sse,                                                               \
                                &sum,                                                              \
                                aom_highbd_calc##block_size##x##block_size##var_avx2,              \
                                block_size);                                                       \
        var = (int64_t)(*sse) - (((int64_t)sum * sum) >> shift);                                   \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }

VAR_FN(128, 128, 16, 14);
VAR_FN(128, 64, 16, 13);
VAR_FN(64, 128, 16, 13);
VAR_FN(64, 64, 16, 12);
VAR_FN(64, 32, 16, 11);
VAR_FN(32, 64, 16, 11);
VAR_FN(32, 32, 16, 10);
VAR_FN(32, 16, 16, 9);
VAR_FN(16, 32, 16, 9);
VAR_FN(16, 16, 16, 8);
VAR_FN(16, 8, 8, 7);
VAR_FN(8, 16, 8, 7);
VAR_FN(8, 8, 8, 6);
VAR_FN(8, 32, 8, 8);
VAR_FN(32, 8, 8, 8);
VAR_FN(16, 64, 16, 10);
VAR_FN(64, 16, 16, 10);

#undef VAR_FN

uint32_t svt_aom_variance_highbd_avx2(const uint16_t* a, int a_stride, const uint16_t* b, int b_stride, int w, int h,
                                      uint32_t* sse) {
    // w must be 4, 8, or an exact multiple of 16: the w>=16 loop below steps j by 16 and assumes it
    // divides w evenly, so e.g. w == 24 would read/write garbage in the last 8 columns.
    // Each branch processes multiple rows per iteration, so h must be a multiple of that row count:
    // w == 8 processes 2 rows/iteration, w == 4 processes 4 rows/iteration.
    const int size_supported = (w >= 16 && (w % 16) == 0) || (w == 8 && (h % 2) == 0) || (w == 4 && (h % 4) == 0);
    if (!size_supported) {
        return svt_aom_variance_highbd_c(a, a_stride, b, b_stride, w, h, sse);
    }

    const __m256i one     = _mm256_set1_epi16(1);
    __m256i       v_sse_d = _mm256_setzero_si256();
    __m256i       v_sum_d = _mm256_setzero_si256();

    if (w >= 16) {
        for (int i = 0; i < h; i++) {
            for (int j = 0; j < w; j += 16) {
                const __m256i v_a    = _mm256_loadu_si256((const __m256i*)(a + j));
                const __m256i v_b    = _mm256_loadu_si256((const __m256i*)(b + j));
                const __m256i v_diff = _mm256_sub_epi16(v_a, v_b);
                v_sse_d              = _mm256_add_epi32(v_sse_d, _mm256_madd_epi16(v_diff, v_diff));
                v_sum_d              = _mm256_add_epi32(v_sum_d, _mm256_madd_epi16(v_diff, one));
            }
            a += a_stride;
            b += b_stride;
        }
    } else if (w == 8) {
        for (int i = 0; i < h; i += 2) {
            const __m128i a0     = _mm_loadu_si128((const __m128i*)a);
            const __m128i a1     = _mm_loadu_si128((const __m128i*)(a + a_stride));
            const __m128i b0     = _mm_loadu_si128((const __m128i*)b);
            const __m128i b1     = _mm_loadu_si128((const __m128i*)(b + b_stride));
            __m256i       v_a    = _mm256_inserti128_si256(_mm256_castsi128_si256(a0), a1, 1);
            __m256i       v_b    = _mm256_inserti128_si256(_mm256_castsi128_si256(b0), b1, 1);
            const __m256i v_diff = _mm256_sub_epi16(v_a, v_b);
            v_sse_d              = _mm256_add_epi32(v_sse_d, _mm256_madd_epi16(v_diff, v_diff));
            v_sum_d              = _mm256_add_epi32(v_sum_d, _mm256_madd_epi16(v_diff, one));
            a += a_stride * 2;
            b += b_stride * 2;
        }
    } else {
        // w == 4: pack 4 rows (4 pixels each) per iteration instead of 2, filling the full 256-bit
        // register and feeding the same v_sse_d/v_sum_d accumulators as the branches above.
        for (int i = 0; i < h; i += 4) {
            const __m128i a01    = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)a),
                                                      _mm_loadl_epi64((const __m128i*)(a + a_stride)));
            const __m128i a23    = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)(a + 2 * a_stride)),
                                                      _mm_loadl_epi64((const __m128i*)(a + 3 * a_stride)));
            const __m128i b01    = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)b),
                                                      _mm_loadl_epi64((const __m128i*)(b + b_stride)));
            const __m128i b23    = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)(b + 2 * b_stride)),
                                                      _mm_loadl_epi64((const __m128i*)(b + 3 * b_stride)));
            const __m256i v_a    = _mm256_inserti128_si256(_mm256_castsi128_si256(a01), a23, 1);
            const __m256i v_b    = _mm256_inserti128_si256(_mm256_castsi128_si256(b01), b23, 1);
            const __m256i v_diff = _mm256_sub_epi16(v_a, v_b);
            v_sse_d              = _mm256_add_epi32(v_sse_d, _mm256_madd_epi16(v_diff, v_diff));
            v_sum_d              = _mm256_add_epi32(v_sum_d, _mm256_madd_epi16(v_diff, one));
            a += a_stride * 4;
            b += b_stride * 4;
        }
    }

    __m256i v_sum0   = _mm256_add_epi32(v_sum_d, _mm256_srli_si256(v_sum_d, 8));
    __m256i v_sse0   = _mm256_add_epi32(v_sse_d, _mm256_srli_si256(v_sse_d, 8));
    v_sum0           = _mm256_add_epi32(v_sum0, _mm256_srli_si256(v_sum0, 4));
    v_sse0           = _mm256_add_epi32(v_sse0, _mm256_srli_si256(v_sse0, 4));
    int      sum_lo  = _mm256_extract_epi32(v_sum0, 0);
    int      sum_hi  = _mm256_extract_epi32(v_sum0, 4);
    uint32_t sse_lo  = (uint32_t)_mm256_extract_epi32(v_sse0, 0);
    uint32_t sse_hi  = (uint32_t)_mm256_extract_epi32(v_sse0, 4);
    int      sum_val = sum_lo + sum_hi;
    *sse             = sse_lo + sse_hi;
    return *sse - (uint32_t)(((int64_t)sum_val * sum_val) / (w * h));
}
