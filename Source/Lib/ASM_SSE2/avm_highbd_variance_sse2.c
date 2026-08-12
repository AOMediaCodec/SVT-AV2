/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */
// 16-bit MSE helper used by CDEF's RD search, SSE2 kernel.

#include <assert.h>
#include <emmintrin.h>

#include "synonyms.h"
#include "config/avm_dsp_rtcd.h"
#include "avm_compat/av2/common/blockd.h"

static uint64_t avm_mse_4xh_16bit_highbd_sse2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64_t      sum = 0;
    __m128i       reg0_4x16, reg1_4x16;
    __m128i       src_8x16;
    __m128i       dst_8x16;
    __m128i       res0_4x32, res1_4x32, res0_4x64, res1_4x64, res2_4x64, res3_4x64;
    __m128i       sub_result_8x16;
    const __m128i zeros         = _mm_setzero_si128();
    __m128i       square_result = _mm_setzero_si128();
    for (int i = 0; i < h; i += 2) {
        reg0_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 0) * dstride]));
        reg1_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 1) * dstride]));
        dst_8x16  = _mm_unpacklo_epi64(reg0_4x16, reg1_4x16);

        reg0_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 0) * sstride]));
        reg1_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 1) * sstride]));
        src_8x16  = _mm_unpacklo_epi64(reg0_4x16, reg1_4x16);

        sub_result_8x16 = _mm_sub_epi16(src_8x16, dst_8x16);

        res0_4x32 = _mm_unpacklo_epi16(sub_result_8x16, zeros);
        res1_4x32 = _mm_unpackhi_epi16(sub_result_8x16, zeros);

        res0_4x32 = _mm_madd_epi16(res0_4x32, res0_4x32);
        res1_4x32 = _mm_madd_epi16(res1_4x32, res1_4x32);

        res0_4x64 = _mm_unpacklo_epi32(res0_4x32, zeros);
        res1_4x64 = _mm_unpackhi_epi32(res0_4x32, zeros);
        res2_4x64 = _mm_unpacklo_epi32(res1_4x32, zeros);
        res3_4x64 = _mm_unpackhi_epi32(res1_4x32, zeros);

        square_result = _mm_add_epi64(
            square_result, _mm_add_epi64(_mm_add_epi64(_mm_add_epi64(res0_4x64, res1_4x64), res2_4x64), res3_4x64));
    }

    const __m128i sum_1x64 = _mm_add_epi64(square_result, _mm_srli_si128(square_result, 8));
    xx_storel_64(&sum, sum_1x64);
    return sum;
}

static uint64_t avm_mse_8xh_16bit_highbd_sse2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64_t      sum = 0;
    __m128i       src_8x16;
    __m128i       dst_8x16;
    __m128i       res0_4x32, res1_4x32, res0_4x64, res1_4x64, res2_4x64, res3_4x64;
    __m128i       sub_result_8x16;
    const __m128i zeros         = _mm_setzero_si128();
    __m128i       square_result = _mm_setzero_si128();

    for (int i = 0; i < h; i++) {
        dst_8x16 = _mm_loadu_si128((__m128i*)&dst[i * dstride]);
        src_8x16 = _mm_loadu_si128((__m128i*)&src[i * sstride]);

        sub_result_8x16 = _mm_sub_epi16(src_8x16, dst_8x16);

        res0_4x32 = _mm_unpacklo_epi16(sub_result_8x16, zeros);
        res1_4x32 = _mm_unpackhi_epi16(sub_result_8x16, zeros);

        res0_4x32 = _mm_madd_epi16(res0_4x32, res0_4x32);
        res1_4x32 = _mm_madd_epi16(res1_4x32, res1_4x32);

        res0_4x64 = _mm_unpacklo_epi32(res0_4x32, zeros);
        res1_4x64 = _mm_unpackhi_epi32(res0_4x32, zeros);
        res2_4x64 = _mm_unpacklo_epi32(res1_4x32, zeros);
        res3_4x64 = _mm_unpackhi_epi32(res1_4x32, zeros);

        square_result = _mm_add_epi64(
            square_result, _mm_add_epi64(_mm_add_epi64(_mm_add_epi64(res0_4x64, res1_4x64), res2_4x64), res3_4x64));
    }

    const __m128i sum_1x64 = _mm_add_epi64(square_result, _mm_srli_si128(square_result, 8));
    xx_storel_64(&sum, sum_1x64);
    return sum;
}

/* Sum of squared differences between a highbd dst/src block, w in {4,8} and h in {4,8}. */
uint64_t avm_mse_wxh_16bit_highbd_sse2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int w, int h) {
    assert((w == 8 || w == 4) && (h == 8 || h == 4) && "w=8/4 and h=8/4 must satisfy");
    switch (w) {
    case 4:
        return avm_mse_4xh_16bit_highbd_sse2(dst, dstride, src, sstride, h);
    case 8:
        return avm_mse_8xh_16bit_highbd_sse2(dst, dstride, src, sstride, h);
    default:
        assert(0 && "unsupported width");
        return 0;
    }
}

void avm_highbd_comp_avg_upsampled_pred_sse2(MACROBLOCKD* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                             const MV* const mv, uint16_t* comp_pred16, const uint16_t* pred, int width,
                                             int height, int subpel_x_q3, int subpel_y_q3, const uint16_t* ref,
                                             int ref_stride, int bd, int subpel_search, int is_scaled_ref) {
    avm_highbd_upsampled_pred(xd,
                              cm,
                              mi_row,
                              mi_col,
                              mv,
                              comp_pred16,
                              width,
                              height,
                              subpel_x_q3,
                              subpel_y_q3,
                              ref,
                              ref_stride,
                              bd,
                              subpel_search,
                              is_scaled_ref);
    /*The total number of pixels must be a multiple of 8 (e.g., 4x4).*/
    assert(!(width * height & 7));
    int n = width * height >> 3;
    for (int i = 0; i < n; i++) {
        __m128i s0 = _mm_loadu_si128((const __m128i*)comp_pred16);
        __m128i p0 = _mm_loadu_si128((const __m128i*)pred);
        _mm_storeu_si128((__m128i*)comp_pred16, _mm_avg_epu16(s0, p0));
        comp_pred16 += 8;
        pred += 8;
    }
}
