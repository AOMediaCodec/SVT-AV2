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

#include <immintrin.h>

#include "definitions.h"
#include "common_dsp_rtcd.h"

uint64_t av2_cwp_sse_from_residuals_avx2(const int16_t* r1, const int16_t* d, const int8_t* m, int N) {
    const __m256i k_min = _mm256_set1_epi32(INT16_MIN);
    const __m256i k_max = _mm256_set1_epi32(INT16_MAX);
    __m256i       acc   = _mm256_setzero_si256();
    int           i     = 0;

    for (; i <= N - 8; i += 8) {
        const __m256i r32 = _mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i*)(r1 + i)));
        const __m256i d32 = _mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i*)(d + i)));
        const __m256i m32 = _mm256_cvtepi8_epi32(_mm_loadl_epi64((const __m128i*)(m + i)));

        __m256i t = _mm256_add_epi32(_mm256_slli_epi32(r32, WEDGE_WEIGHT_BITS), _mm256_mullo_epi32(m32, d32));
        t         = _mm256_min_epi32(_mm256_max_epi32(t, k_min), k_max);

        const __m256i sq = _mm256_mullo_epi32(t, t);

        acc = _mm256_add_epi64(acc, _mm256_cvtepu32_epi64(_mm256_castsi256_si128(sq)));
        acc = _mm256_add_epi64(acc, _mm256_cvtepu32_epi64(_mm256_extracti128_si256(sq, 1)));
    }

    uint64_t lanes[4];
    _mm256_storeu_si256((__m256i*)lanes, acc);
    uint64_t csse = lanes[0] + lanes[1] + lanes[2] + lanes[3];

    for (; i < N; ++i) {
        int32_t t = (1 << WEDGE_WEIGHT_BITS) * r1[i] + m[i] * d[i];
        t         = t < INT16_MIN ? INT16_MIN : (t > INT16_MAX ? INT16_MAX : t);
        csse += (uint64_t)(t * t);
    }

    return ROUND_POWER_OF_TWO(csse, 2 * WEDGE_WEIGHT_BITS);
}
