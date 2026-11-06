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
#ifndef AV1_COMMON_X86_AV1_TXFM_COMMON_AVX2_H_
#define AV1_COMMON_X86_AV1_TXFM_COMMON_AVX2_H_

#include <immintrin.h>
#include <stdint.h>
#include "inv_transforms.h"
#include "synonyms_avx2.h"

#ifdef __cplusplus
extern "C" {
#endif

// Reverse the 8 16 bit words in __m128i
static INLINE __m128i mm_reverse_epi16(const __m128i x) {
    const __m128i a = _mm_shufflelo_epi16(x, 0x1b);
    const __m128i b = _mm_shufflehi_epi16(a, 0x1b);
    return _mm_shuffle_epi32(b, 0x4e);
}

static INLINE void av1_round_shift_array_32_avx2(__m256i* input, __m256i* output, const int32_t size,
                                                 const int32_t bit) {
    int32_t i;
    if (bit > 0) {
        const __m256i round = _mm256_set1_epi32(1 << (bit - 1));
        __m256i       r0;
        for (i = 0; i < size; i++) {
            r0        = _mm256_add_epi32(input[i], round);
            output[i] = _mm256_srai_epi32(r0, bit);
        }
    } else {
        for (i = 0; i < size; i++) {
            output[i] = _mm256_slli_epi32(input[i], -bit);
        }
    }
}

static INLINE void av1_round_shift_rect_array_32_avx2(__m256i* input, __m256i* output, const int32_t size,
                                                      const int32_t bit, const int32_t val) {
    const __m256i sqrt2  = _mm256_set1_epi32(val);
    const __m256i round2 = _mm256_set1_epi32(1 << (new_sqrt2_bits - 1));
    int32_t       i;
    if (bit > 0) {
        const __m256i round1 = _mm256_set1_epi32(1 << (bit - 1));
        __m256i       r0, r1, r2, r3;
        for (i = 0; i < size; i++) {
            r0        = _mm256_add_epi32(input[i], round1);
            r1        = _mm256_srai_epi32(r0, bit);
            r2        = _mm256_mullo_epi32(sqrt2, r1);
            r3        = _mm256_add_epi32(r2, round2);
            output[i] = _mm256_srai_epi32(r3, new_sqrt2_bits);
        }
    } else {
        __m256i r0, r1, r2;
        for (i = 0; i < size; i++) {
            r0        = _mm256_slli_epi32(input[i], -bit);
            r1        = _mm256_mullo_epi32(sqrt2, r0);
            r2        = _mm256_add_epi32(r1, round2);
            output[i] = _mm256_srai_epi32(r2, new_sqrt2_bits);
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif // AV1_COMMON_X86_AV1_TXFM_COMMON_AVX2_H_
