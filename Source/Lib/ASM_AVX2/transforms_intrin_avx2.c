/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include "definitions.h"

#include <emmintrin.h>
#include <immintrin.h>
#include "motion_estimation.h"

static INLINE __m128i compute_sum(__m256i* in, __m256i* prev_in) {
    const __m256i zero    = _mm256_setzero_si256();
    const __m256i round_2 = _mm256_set1_epi16(2);
    __m256i       prev_in_lo, in_lo, sum_;

    prev_in_lo = _mm256_unpacklo_epi8(*prev_in, zero);
    *prev_in   = _mm256_unpackhi_epi8(*prev_in, zero);
    in_lo      = _mm256_unpacklo_epi8(*in, zero);
    *in        = _mm256_unpackhi_epi8(*in, zero);

    sum_ = _mm256_add_epi16(_mm256_hadd_epi16(prev_in_lo, *prev_in), _mm256_hadd_epi16(in_lo, *in));
    sum_ = _mm256_add_epi16(sum_, round_2);
    sum_ = _mm256_srli_epi16(sum_, 2);

    return _mm_packus_epi16(_mm256_castsi256_si128(sum_), _mm256_extracti128_si256(sum_, 0x1));
}

void svt_aom_downsample_2d_avx2(uint8_t* input_samples, // input parameter, input samples Ptr
                                uint32_t input_stride, // input parameter, input stride
                                uint32_t input_area_width, // input parameter, input area width
                                uint32_t input_area_height, // input parameter, input area height
                                uint8_t* decim_samples, // output parameter, decimated samples Ptr
                                uint32_t decim_stride, // input parameter, output stride
                                uint32_t decim_step) // input parameter, decimation amount in pixels
{
    uint32_t input_stripe_stride = input_stride * decim_step;
    uint32_t decim_horizontal_index;
    uint8_t* in_ptr        = input_samples;
    uint8_t* out_ptr       = decim_samples;
    uint32_t width_align32 = input_area_width - (input_area_width % 32);

    __m256i in, prev_in;
    __m128i sum_epu8;
    DECLARE_ALIGNED(16, uint8_t, tmp_buf[16]);

    if (decim_step == 2) {
        in_ptr += input_stride;
        for (uint32_t vert_idx = 1; vert_idx < input_area_height; vert_idx += 2) {
            uint8_t* prev_in_line  = in_ptr - input_stride;
            decim_horizontal_index = 0;
            for (uint32_t horiz_idx = 1; horiz_idx < width_align32; horiz_idx += 32) {
                prev_in  = _mm256_loadu_si256((__m256i*)(prev_in_line + horiz_idx - 1));
                in       = _mm256_loadu_si256((__m256i*)(in_ptr + horiz_idx - 1));
                sum_epu8 = compute_sum(&in, &prev_in);
                _mm_storeu_si128((__m128i*)(out_ptr + decim_horizontal_index), sum_epu8);
                decim_horizontal_index += 16;
            }
            //complement when input_area_width is not multiple of 32
            if (width_align32 < input_area_width) {
                prev_in   = _mm256_loadu_si256((__m256i*)(prev_in_line + width_align32));
                in        = _mm256_loadu_si256((__m256i*)(in_ptr + width_align32));
                sum_epu8  = compute_sum(&in, &prev_in);
                int count = (input_area_width - width_align32) >> 1;
                _mm_storeu_si128((__m128i*)(tmp_buf), sum_epu8);
                memcpy(out_ptr + decim_horizontal_index, tmp_buf, count * sizeof(uint8_t));
            }
            in_ptr += input_stripe_stride;
            out_ptr += decim_stride;
        }
    } else if (decim_step == 4) {
        const __m128i mask = _mm_set_epi64x(0x0F0D0B0907050301, 0x0E0C0A0806040200);
        in_ptr += 2 * input_stride;
        for (uint32_t vertical_index = 2; vertical_index < input_area_height; vertical_index += 4) {
            uint8_t* prev_in_line  = in_ptr - input_stride;
            decim_horizontal_index = 0;
            for (uint32_t horiz_idx = 2; horiz_idx < width_align32; horiz_idx += 32) {
                prev_in  = _mm256_loadu_si256((__m256i*)(prev_in_line + horiz_idx - 1));
                in       = _mm256_loadu_si256((__m256i*)(in_ptr + horiz_idx - 1));
                sum_epu8 = compute_sum(&in, &prev_in);
                sum_epu8 = _mm_shuffle_epi8(sum_epu8, mask);
                _mm_storel_epi64((__m128i*)(out_ptr + decim_horizontal_index), sum_epu8);
                decim_horizontal_index += 8;
            }
            //complement when input_area_width is not multiple of 32
            if (width_align32 < input_area_width) {
                prev_in   = _mm256_loadu_si256((__m256i*)(prev_in_line + width_align32 + 1));
                in        = _mm256_loadu_si256((__m256i*)(in_ptr + width_align32 + 1));
                sum_epu8  = compute_sum(&in, &prev_in);
                sum_epu8  = _mm_shuffle_epi8(sum_epu8, mask);
                int count = (input_area_width - width_align32) >> 2;
                _mm_storeu_si128((__m128i*)(tmp_buf), sum_epu8);
                memcpy(out_ptr + decim_horizontal_index, tmp_buf, count * sizeof(uint8_t));
            }
            in_ptr += input_stripe_stride;
            out_ptr += decim_stride;
        }
    } else {
        svt_aom_downsample_2d_c(
            input_samples, input_stride, input_area_width, input_area_height, decim_samples, decim_stride, decim_step);
    }
}
