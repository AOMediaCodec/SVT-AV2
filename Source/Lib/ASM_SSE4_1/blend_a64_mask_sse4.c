/*
 * Copyright(c) 2019 Intel Corporation
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#include <assert.h>
#include <smmintrin.h>
#include "definitions.h"
#include "blend_sse4.h"
#include "common_dsp_rtcd.h"

//////////////////////////////////////////////////////////////////////////////
// No sub-sampling
//////////////////////////////////////////////////////////////////////////////

//////////////////////////////////////////////////////////////////////////////
// Horizontal sub-sampling
//////////////////////////////////////////////////////////////////////////////

//////////////////////////////////////////////////////////////////////////////
// Vertical sub-sampling
//////////////////////////////////////////////////////////////////////////////

//////////////////////////////////////////////////////////////////////////////
// Horizontal and Vertical sub-sampling
//////////////////////////////////////////////////////////////////////////////

//////////////////////////////////////////////////////////////////////////////
// Dispatch
//////////////////////////////////////////////////////////////////////////////

/*Horizontal related blend functions*/

// To start out, just dispatch to the function using the 2D mask and
// pass mask stride as 0. This can be improved upon if necessary.

static INLINE void blend_a64_d16_mask_w16_sse41(uint8_t* dst, const CONV_BUF_TYPE* src0, const CONV_BUF_TYPE* src1,
                                                const __m128i* m0, const __m128i* m1, const __m128i* v_round_offset,
                                                const __m128i* v_maxval, int shift) {
    const __m128i max_minus_m0 = _mm_sub_epi16(*v_maxval, *m0);
    const __m128i max_minus_m1 = _mm_sub_epi16(*v_maxval, *m1);
    const __m128i s0_0         = xx_loadu_128(src0);
    const __m128i s0_1         = xx_loadu_128(src0 + 8);
    const __m128i s1_0         = xx_loadu_128(src1);
    const __m128i s1_1         = xx_loadu_128(src1 + 8);
    __m128i       res0_lo      = _mm_madd_epi16(_mm_unpacklo_epi16(s0_0, s1_0), _mm_unpacklo_epi16(*m0, max_minus_m0));
    __m128i       res0_hi      = _mm_madd_epi16(_mm_unpackhi_epi16(s0_0, s1_0), _mm_unpackhi_epi16(*m0, max_minus_m0));
    __m128i       res1_lo      = _mm_madd_epi16(_mm_unpacklo_epi16(s0_1, s1_1), _mm_unpacklo_epi16(*m1, max_minus_m1));
    __m128i       res1_hi      = _mm_madd_epi16(_mm_unpackhi_epi16(s0_1, s1_1), _mm_unpackhi_epi16(*m1, max_minus_m1));
    res0_lo                    = _mm_srai_epi32(_mm_sub_epi32(res0_lo, *v_round_offset), shift);
    res0_hi                    = _mm_srai_epi32(_mm_sub_epi32(res0_hi, *v_round_offset), shift);
    res1_lo                    = _mm_srai_epi32(_mm_sub_epi32(res1_lo, *v_round_offset), shift);
    res1_hi                    = _mm_srai_epi32(_mm_sub_epi32(res1_hi, *v_round_offset), shift);
    const __m128i res0         = _mm_packs_epi32(res0_lo, res0_hi);
    const __m128i res1         = _mm_packs_epi32(res1_lo, res1_hi);
    const __m128i res          = _mm_packus_epi16(res0, res1);

    _mm_storeu_si128((__m128i*)(dst), res);
}

static INLINE void lowbd_blend_a64_d16_mask_subw0_subh0_w16_sse4_1(uint8_t* dst, uint32_t dst_stride,
                                                                   const CONV_BUF_TYPE* src0, uint32_t src0_stride,
                                                                   const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                                                   const uint8_t* mask, uint32_t mask_stride, int h,
                                                                   int w, const __m128i* round_offset, int shift) {
    const __m128i v_maxval = _mm_set1_epi16(AOM_BLEND_A64_MAX_ALPHA);
    for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; j += 16) {
            const __m128i m  = xx_loadu_128(mask + j);
            const __m128i m0 = _mm_cvtepu8_epi16(m);
            const __m128i m1 = _mm_cvtepu8_epi16(_mm_srli_si128(m, 8));

            blend_a64_d16_mask_w16_sse41(dst + j, src0 + j, src1 + j, &m0, &m1, round_offset, &v_maxval, shift);
        }
        mask += mask_stride;
        dst += dst_stride;
        src0 += src0_stride;
        src1 += src1_stride;
    }
}

static INLINE void lowbd_blend_a64_d16_mask_subw1_subh1_w16_sse4_1(uint8_t* dst, uint32_t dst_stride,
                                                                   const CONV_BUF_TYPE* src0, uint32_t src0_stride,
                                                                   const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                                                   const uint8_t* mask, uint32_t mask_stride, int h,
                                                                   int w, const __m128i* round_offset, int shift) {
    const __m128i v_maxval = _mm_set1_epi16(AOM_BLEND_A64_MAX_ALPHA);
    const __m128i one_b    = _mm_set1_epi8(1);
    const __m128i two_w    = _mm_set1_epi16(2);
    for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; j += 16) {
            const __m128i m_i00 = xx_loadu_128(mask + 2 * j);
            const __m128i m_i01 = xx_loadu_128(mask + 2 * j + 16);
            const __m128i m_i10 = xx_loadu_128(mask + mask_stride + 2 * j);
            const __m128i m_i11 = xx_loadu_128(mask + mask_stride + 2 * j + 16);

            const __m128i m0_ac   = _mm_adds_epu8(m_i00, m_i10);
            const __m128i m1_ac   = _mm_adds_epu8(m_i01, m_i11);
            const __m128i m0_acbd = _mm_maddubs_epi16(m0_ac, one_b);
            const __m128i m1_acbd = _mm_maddubs_epi16(m1_ac, one_b);
            const __m128i m0      = _mm_srli_epi16(_mm_add_epi16(m0_acbd, two_w), 2);
            const __m128i m1      = _mm_srli_epi16(_mm_add_epi16(m1_acbd, two_w), 2);

            blend_a64_d16_mask_w16_sse41(dst + j, src0 + j, src1 + j, &m0, &m1, round_offset, &v_maxval, shift);
        }
        mask += mask_stride << 1;
        dst += dst_stride;
        src0 += src0_stride;
        src1 += src1_stride;
    }
}

static INLINE void lowbd_blend_a64_d16_mask_subw1_subh0_w16_sse4_1(uint8_t* dst, uint32_t dst_stride,
                                                                   const CONV_BUF_TYPE* src0, uint32_t src0_stride,
                                                                   const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                                                   const uint8_t* mask, uint32_t mask_stride, int h,
                                                                   int w, const __m128i* round_offset, int shift) {
    const __m128i v_maxval = _mm_set1_epi16(AOM_BLEND_A64_MAX_ALPHA);
    const __m128i one_b    = _mm_set1_epi8(1);
    const __m128i zeros    = _mm_setzero_si128();
    for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; j += 16) {
            const __m128i m_i00 = xx_loadu_128(mask + 2 * j);
            const __m128i m_i01 = xx_loadu_128(mask + 2 * j + 16);
            const __m128i m0_ac = _mm_maddubs_epi16(m_i00, one_b);
            const __m128i m1_ac = _mm_maddubs_epi16(m_i01, one_b);
            const __m128i m0    = _mm_avg_epu16(m0_ac, zeros);
            const __m128i m1    = _mm_avg_epu16(m1_ac, zeros);

            blend_a64_d16_mask_w16_sse41(dst + j, src0 + j, src1 + j, &m0, &m1, round_offset, &v_maxval, shift);
        }
        mask += mask_stride;
        dst += dst_stride;
        src0 += src0_stride;
        src1 += src1_stride;
    }
}

static INLINE void lowbd_blend_a64_d16_mask_subw0_subh1_w16_sse4_1(uint8_t* dst, uint32_t dst_stride,
                                                                   const CONV_BUF_TYPE* src0, uint32_t src0_stride,
                                                                   const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                                                   const uint8_t* mask, uint32_t mask_stride, int h,
                                                                   int w, const __m128i* round_offset, int shift) {
    const __m128i v_maxval = _mm_set1_epi16(AOM_BLEND_A64_MAX_ALPHA);
    const __m128i zeros    = _mm_setzero_si128();
    for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; j += 16) {
            const __m128i m_i00 = xx_loadu_128(mask + j);
            const __m128i m_i10 = xx_loadu_128(mask + mask_stride + j);

            const __m128i m_ac = _mm_avg_epu8(_mm_adds_epu8(m_i00, m_i10), zeros);
            const __m128i m0   = _mm_cvtepu8_epi16(m_ac);
            const __m128i m1   = _mm_cvtepu8_epi16(_mm_srli_si128(m_ac, 8));

            blend_a64_d16_mask_w16_sse41(dst + j, src0 + j, src1 + j, &m0, &m1, round_offset, &v_maxval, shift);
        }
        mask += mask_stride << 1;
        dst += dst_stride;
        src0 += src0_stride;
        src1 += src1_stride;
    }
}

void svt_aom_lowbd_blend_a64_d16_mask_sse4_1(uint8_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                             uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                             const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw,
                                             int subh, ConvolveParams* conv_params) {
    const int bd         = 8;
    const int round_bits = 2 * FILTER_BITS - conv_params->round_0 - conv_params->round_1;

    const int round_offset = ((1 << (round_bits + bd)) + (1 << (round_bits + bd - 1)) - (1 << (round_bits - 1)))
        << AOM_BLEND_A64_ROUND_BITS;

    const int shift = round_bits + AOM_BLEND_A64_ROUND_BITS;
    assert(IMPLIES((void*)src0 == dst, src0_stride == dst_stride));
    assert(IMPLIES((void*)src1 == dst, src1_stride == dst_stride));

    assert(h >= 4);
    assert(w >= 4);
    assert(IS_POWER_OF_TWO(h));
    assert(IS_POWER_OF_TWO(w));

    const __m128i v_round_offset = _mm_set1_epi32(round_offset);

    if (subw == 0 && subh == 0) {
        switch (w) {
        case 4:
            aom_lowbd_blend_a64_d16_mask_subw0_subh0_w4_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        case 8:
            aom_lowbd_blend_a64_d16_mask_subw0_subh0_w8_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        default:
            lowbd_blend_a64_d16_mask_subw0_subh0_w16_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, w, &v_round_offset, shift);
            break;
        }

    } else if (subw == 1 && subh == 1) {
        switch (w) {
        case 4:
            aom_lowbd_blend_a64_d16_mask_subw1_subh1_w4_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        case 8:
            aom_lowbd_blend_a64_d16_mask_subw1_subh1_w8_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        default:
            lowbd_blend_a64_d16_mask_subw1_subh1_w16_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, w, &v_round_offset, shift);
            break;
        }
    } else if (subw == 1 && subh == 0) {
        switch (w) {
        case 4:
            aom_lowbd_blend_a64_d16_mask_subw1_subh0_w4_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        case 8:
            aom_lowbd_blend_a64_d16_mask_subw1_subh0_w8_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        default:
            lowbd_blend_a64_d16_mask_subw1_subh0_w16_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, w, &v_round_offset, shift);
            break;
        }
    } else {
        switch (w) {
        case 4:
            aom_lowbd_blend_a64_d16_mask_subw0_subh1_w4_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        case 8:
            aom_lowbd_blend_a64_d16_mask_subw0_subh1_w8_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, &v_round_offset, shift);
            break;
        default:
            lowbd_blend_a64_d16_mask_subw0_subh1_w16_sse4_1(
                dst, dst_stride, src0, src0_stride, src1, src1_stride, mask, mask_stride, h, w, &v_round_offset, shift);
            break;
        }
    }
}
