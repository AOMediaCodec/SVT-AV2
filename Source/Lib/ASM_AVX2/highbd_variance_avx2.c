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

VAR_FN(256, 256, 16, 16);
VAR_FN(256, 128, 16, 15);
VAR_FN(128, 256, 16, 15);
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
VAR_FN(8, 64, 8, 9);
VAR_FN(64, 8, 8, 9);

#undef VAR_FN

/* avm's per-size variance set (avm_dsp/x86/highbd_variance_avx2.c). The kernels above are fixed at
 * one tile size each, which cannot serve the AV2 block shapes with a dimension of 4 (32x4, 4x32,
 * ...), so avm's row-count-parameterized kernels are brought over alongside them. They are kept
 * separate rather than replacing the fixed-size pair so the svt_aom_highbd_10_variance* set, and
 * hence AV1 motion search, stays bit-for-bit unchanged.
 *
 * 4x4 is absent: the width-4 kernel consumes 8 rows per iteration. avm covers 4x4 with SSE4_1; SVT
 * dispatches it to its SSE2 4x4 kernel instead (see aom_dsp_rtcd.c). */
typedef void (*AvmHighVarianceFn)(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                  uint32_t* sse, int* sum, int n);

static void avm_highbd_calc8xNvar_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                       uint32_t* sse, int* sum, int n) {
    __m256i v_sum_d = _mm256_setzero_si256();
    __m256i v_sse_d = _mm256_setzero_si256();
    for (int i = 0; i < n; i += 2) {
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

// v_sum_d accumulates raw differences in int16 lanes, so n * max|diff| must stay under 32767:
// 16 rows of 10-bit content reach 16368. avm notes the same kernel overflows for 12-bit input.
static void avm_highbd_calc16xNvar_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                        uint32_t* sse, int* sum, int n) {
    __m256i       v_sum_d = _mm256_setzero_si256();
    __m256i       v_sse_d = _mm256_setzero_si256();
    const __m256i one     = _mm256_set1_epi16(1);
    for (int i = 0; i < n; ++i) {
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

// Transposes eight rows of four samples into full 256-bit lanes, so h must be a multiple of 8.
static void avm_highbd_calc4xNvar_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, int h,
                                       uint32_t* sse, int* sum) {
    __m256i       v_sum_d = _mm256_setzero_si256();
    __m256i       v_sse_d = _mm256_setzero_si256();
    const __m256i one     = _mm256_set1_epi16(1);
    for (int j = 0; j < h; j += 8) {
        const __m128i a0 = _mm_loadl_epi64((__m128i const*)(src + 0 * src_stride));
        const __m128i a1 = _mm_loadl_epi64((__m128i const*)(src + 1 * src_stride));
        const __m128i a2 = _mm_loadl_epi64((__m128i const*)(src + 2 * src_stride));
        const __m128i a3 = _mm_loadl_epi64((__m128i const*)(src + 3 * src_stride));
        const __m128i a4 = _mm_loadl_epi64((__m128i const*)(src + 4 * src_stride));
        const __m128i a5 = _mm_loadl_epi64((__m128i const*)(src + 5 * src_stride));
        const __m128i a6 = _mm_loadl_epi64((__m128i const*)(src + 6 * src_stride));
        const __m128i a7 = _mm_loadl_epi64((__m128i const*)(src + 7 * src_stride));

        const __m128i b0 = _mm_loadl_epi64((__m128i const*)(ref + 0 * ref_stride));
        const __m128i b1 = _mm_loadl_epi64((__m128i const*)(ref + 1 * ref_stride));
        const __m128i b2 = _mm_loadl_epi64((__m128i const*)(ref + 2 * ref_stride));
        const __m128i b3 = _mm_loadl_epi64((__m128i const*)(ref + 3 * ref_stride));
        const __m128i b4 = _mm_loadl_epi64((__m128i const*)(ref + 4 * ref_stride));
        const __m128i b5 = _mm_loadl_epi64((__m128i const*)(ref + 5 * ref_stride));
        const __m128i b6 = _mm_loadl_epi64((__m128i const*)(ref + 6 * ref_stride));
        const __m128i b7 = _mm_loadl_epi64((__m128i const*)(ref + 7 * ref_stride));

        const __m128i u0 = _mm_unpacklo_epi16(a0, a1);
        const __m128i u1 = _mm_unpacklo_epi16(a2, a3);
        const __m128i u2 = _mm_unpacklo_epi16(a4, a5);
        const __m128i u3 = _mm_unpacklo_epi16(a6, a7);

        const __m128i u4 = _mm_unpacklo_epi16(b0, b1);
        const __m128i u5 = _mm_unpacklo_epi16(b2, b3);
        const __m128i u6 = _mm_unpacklo_epi16(b4, b5);
        const __m128i u7 = _mm_unpacklo_epi16(b6, b7);

        const __m256i x1 = _mm256_insertf128_si256(_mm256_castsi128_si256(u0), u1, 0x1);
        const __m256i x2 = _mm256_insertf128_si256(_mm256_castsi128_si256(u2), u3, 0x1);
        const __m256i y1 = _mm256_insertf128_si256(_mm256_castsi128_si256(u4), u5, 0x1);
        const __m256i y2 = _mm256_insertf128_si256(_mm256_castsi128_si256(u6), u7, 0x1);

        const __m256i v_diff1 = _mm256_sub_epi16(x1, y1);
        const __m256i v_diff2 = _mm256_sub_epi16(x2, y2);

        const __m256i v_sqrdiff1 = _mm256_madd_epi16(v_diff1, v_diff1);
        const __m256i v_sqrdiff2 = _mm256_madd_epi16(v_diff2, v_diff2);

        v_sum_d = _mm256_add_epi16(v_sum_d, _mm256_add_epi16(v_diff1, v_diff2));
        v_sse_d = _mm256_add_epi32(v_sse_d, _mm256_add_epi32(v_sqrdiff1, v_sqrdiff2));

        src += 8 * src_stride;
        ref += 8 * ref_stride;
    }
    const __m256i v_sum0 = _mm256_madd_epi16(v_sum_d, one);
    const __m256i v_d_l  = _mm256_unpacklo_epi32(v_sum0, v_sse_d);
    const __m256i v_d_h  = _mm256_unpackhi_epi32(v_sum0, v_sse_d);
    const __m256i v_d_lh = _mm256_add_epi32(v_d_l, v_d_h);
    const __m128i v_d0_d = _mm256_castsi256_si128(v_d_lh);
    const __m128i v_d1_d = _mm256_extracti128_si256(v_d_lh, 1);
    __m128i       v_d    = _mm_add_epi32(v_d0_d, v_d1_d);
    v_d                  = _mm_add_epi32(v_d, _mm_srli_si128(v_d, 8));
    *sum                 = _mm_extract_epi32(v_d, 0);
    *sse                 = _mm_extract_epi32(v_d, 1);
}

static void avm_highbd_variance_avx2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, int w,
                                     int h, uint64_t* sse, int64_t* sum, AvmHighVarianceFn var_fn, int block_size) {
    uint64_t  sse_long = 0;
    int64_t   sum_long = 0;
    const int tmp_h    = h < block_size ? h : block_size;
    for (int i = 0; i < h; i += tmp_h) {
        for (int j = 0; j < w; j += block_size) {
            uint32_t sse0;
            int      sum0;
            var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j, ref_stride, &sse0, &sum0, tmp_h);
            sse_long += sse0;
            sum_long += sum0;
        }
    }
    *sum = sum_long;
    *sse = sse_long;
}

/* avm normalizes sum*sum with a hand-written `>> log2(W*H)` per row; this uses `/ (w * h)` like the
 * C reference. Identical results (sum*sum is never negative), one fewer per-size constant to get
 * wrong. */
#define AVM_VAR_FN_WD4(h)                                                                          \
    uint32_t avm_highbd_8_variance4x##h##_avx2(                                                    \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int sum;                                                                                   \
        avm_highbd_calc4xNvar_avx2(src, src_stride, ref, ref_stride, h, sse, &sum);                \
        const int64_t var = (int64_t)(*sse) - (((int64_t)sum * sum) / (4 * h));                    \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }                                                                                              \
    uint32_t avm_highbd_10_variance4x##h##_avx2(                                                   \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int sum;                                                                                   \
        avm_highbd_calc4xNvar_avx2(src, src_stride, ref, ref_stride, h, sse, &sum);                \
        sum               = (int)ROUND_POWER_OF_TWO(sum, 2);                                       \
        *sse              = (uint32_t)ROUND_POWER_OF_TWO(*sse, 4);                                 \
        const int64_t var = (int64_t)(*sse) - (((int64_t)sum * sum) / (4 * h));                    \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }

#define AVM_VAR_FN(w, h, block_size)                                                               \
    uint32_t avm_highbd_8_variance##w##x##h##_avx2(                                                \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        uint64_t sse_long;                                                                         \
        int64_t  sum_long;                                                                         \
        avm_highbd_variance_avx2(src,                                                              \
                                 src_stride,                                                       \
                                 ref,                                                              \
                                 ref_stride,                                                       \
                                 w,                                                                \
                                 h,                                                                \
                                 &sse_long,                                                        \
                                 &sum_long,                                                        \
                                 avm_highbd_calc##block_size##xNvar_avx2,                          \
                                 block_size);                                                      \
        *sse              = (uint32_t)sse_long;                                                    \
        const int     sum = (int)sum_long;                                                         \
        const int64_t var = (int64_t)(*sse) - (((int64_t)sum * sum) / (w * h));                    \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }                                                                                              \
                                                                                                   \
    uint32_t avm_highbd_10_variance##w##x##h##_avx2(                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        uint64_t sse_long;                                                                         \
        int64_t  sum_long;                                                                         \
        avm_highbd_variance_avx2(src,                                                              \
                                 src_stride,                                                       \
                                 ref,                                                              \
                                 ref_stride,                                                       \
                                 w,                                                                \
                                 h,                                                                \
                                 &sse_long,                                                        \
                                 &sum_long,                                                        \
                                 avm_highbd_calc##block_size##xNvar_avx2,                          \
                                 block_size);                                                      \
        *sse              = (uint32_t)ROUND_POWER_OF_TWO(sse_long, 4);                             \
        const int     sum = (int)ROUND_POWER_OF_TWO(sum_long, 2);                                  \
        const int64_t var = (int64_t)(*sse) - (((int64_t)sum * sum) / (w * h));                    \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }

AVM_VAR_FN_WD4(8)
AVM_VAR_FN_WD4(16)
AVM_VAR_FN_WD4(32)

AVM_VAR_FN(8, 4, 8)
AVM_VAR_FN(8, 8, 8)
AVM_VAR_FN(8, 16, 8)
AVM_VAR_FN(8, 32, 8)
AVM_VAR_FN(8, 64, 8)
AVM_VAR_FN(16, 4, 16)
AVM_VAR_FN(16, 8, 16)
AVM_VAR_FN(16, 16, 16)
AVM_VAR_FN(16, 32, 16)
AVM_VAR_FN(16, 64, 16)
AVM_VAR_FN(32, 4, 16)
AVM_VAR_FN(32, 8, 16)
AVM_VAR_FN(32, 16, 16)
AVM_VAR_FN(32, 32, 16)
AVM_VAR_FN(32, 64, 16)
AVM_VAR_FN(64, 8, 16)
AVM_VAR_FN(64, 16, 16)
AVM_VAR_FN(64, 32, 16)
AVM_VAR_FN(64, 64, 16)
AVM_VAR_FN(64, 128, 16)
AVM_VAR_FN(128, 64, 16)
AVM_VAR_FN(128, 128, 16)
AVM_VAR_FN(128, 256, 16)
AVM_VAR_FN(256, 128, 16)
AVM_VAR_FN(256, 256, 16)

#undef AVM_VAR_FN
#undef AVM_VAR_FN_WD4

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
