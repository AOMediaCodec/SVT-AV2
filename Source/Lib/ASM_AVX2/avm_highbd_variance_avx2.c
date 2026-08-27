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
// 16-bit MSE helper used by CDEF's RD search, AVX2 kernel.

#include <assert.h>
#include <immintrin.h>

#include "synonyms.h"
#include "config/avm_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "avm_compat/av2/common/blockd.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/encoder/reconinter_enc.h"

static uint64_t avm_mse_4xh_16bit_highbd_avx2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64_t      sum = 0;
    __m128i       reg0_4x16, reg1_4x16, reg2_4x16, reg3_4x16;
    __m256i       src0_8x16, src1_8x16, src_16x16;
    __m256i       dst0_8x16, dst1_8x16, dst_16x16;
    __m256i       res0_4x64, res1_4x64, res2_4x64, res3_4x64;
    __m256i       sub_result;
    const __m256i zeros         = _mm256_broadcastsi128_si256(_mm_setzero_si128());
    __m256i       square_result = _mm256_broadcastsi128_si256(_mm_setzero_si128());
    for (int i = 0; i < h; i += 4) {
        reg0_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 0) * dstride]));
        reg1_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 1) * dstride]));
        reg2_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 2) * dstride]));
        reg3_4x16 = _mm_loadl_epi64((__m128i const*)(&dst[(i + 3) * dstride]));
        dst0_8x16 = _mm256_castsi128_si256(_mm_unpacklo_epi64(reg0_4x16, reg1_4x16));
        dst1_8x16 = _mm256_castsi128_si256(_mm_unpacklo_epi64(reg2_4x16, reg3_4x16));
        dst_16x16 = _mm256_permute2x128_si256(dst0_8x16, dst1_8x16, 0x20);

        reg0_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 0) * sstride]));
        reg1_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 1) * sstride]));
        reg2_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 2) * sstride]));
        reg3_4x16 = _mm_loadl_epi64((__m128i const*)(&src[(i + 3) * sstride]));
        src0_8x16 = _mm256_castsi128_si256(_mm_unpacklo_epi64(reg0_4x16, reg1_4x16));
        src1_8x16 = _mm256_castsi128_si256(_mm_unpacklo_epi64(reg2_4x16, reg3_4x16));
        src_16x16 = _mm256_permute2x128_si256(src0_8x16, src1_8x16, 0x20);

        sub_result = _mm256_abs_epi16(_mm256_sub_epi16(src_16x16, dst_16x16));

        src_16x16 = _mm256_unpacklo_epi16(sub_result, zeros);
        dst_16x16 = _mm256_unpackhi_epi16(sub_result, zeros);

        src_16x16 = _mm256_madd_epi16(src_16x16, src_16x16);
        dst_16x16 = _mm256_madd_epi16(dst_16x16, dst_16x16);

        res0_4x64 = _mm256_unpacklo_epi32(src_16x16, zeros);
        res1_4x64 = _mm256_unpackhi_epi32(src_16x16, zeros);
        res2_4x64 = _mm256_unpacklo_epi32(dst_16x16, zeros);
        res3_4x64 = _mm256_unpackhi_epi32(dst_16x16, zeros);

        square_result = _mm256_add_epi64(
            square_result,
            _mm256_add_epi64(_mm256_add_epi64(_mm256_add_epi64(res0_4x64, res1_4x64), res2_4x64), res3_4x64));
    }
    const __m128i sum_2x64 = _mm_add_epi64(_mm256_castsi256_si128(square_result),
                                           _mm256_extracti128_si256(square_result, 1));
    const __m128i sum_1x64 = _mm_add_epi64(sum_2x64, _mm_srli_si128(sum_2x64, 8));
    xx_storel_64(&sum, sum_1x64);
    return sum;
}

static uint64_t avm_mse_8xh_16bit_highbd_avx2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64_t      sum = 0;
    __m256i       src0_8x16, src1_8x16, src_16x16;
    __m256i       dst0_8x16, dst1_8x16, dst_16x16;
    __m256i       res0_4x64, res1_4x64, res2_4x64, res3_4x64;
    __m256i       sub_result;
    const __m256i zeros         = _mm256_broadcastsi128_si256(_mm_setzero_si128());
    __m256i       square_result = _mm256_broadcastsi128_si256(_mm_setzero_si128());

    for (int i = 0; i < h; i += 2) {
        dst0_8x16 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)&dst[i * dstride]));
        dst1_8x16 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)&dst[(i + 1) * dstride]));
        dst_16x16 = _mm256_permute2x128_si256(dst0_8x16, dst1_8x16, 0x20);

        src0_8x16 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)&src[i * sstride]));
        src1_8x16 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)&src[(i + 1) * sstride]));
        src_16x16 = _mm256_permute2x128_si256(src0_8x16, src1_8x16, 0x20);

        sub_result = _mm256_abs_epi16(_mm256_sub_epi16(src_16x16, dst_16x16));

        src_16x16 = _mm256_unpacklo_epi16(sub_result, zeros);
        dst_16x16 = _mm256_unpackhi_epi16(sub_result, zeros);

        src_16x16 = _mm256_madd_epi16(src_16x16, src_16x16);
        dst_16x16 = _mm256_madd_epi16(dst_16x16, dst_16x16);

        res0_4x64 = _mm256_unpacklo_epi32(src_16x16, zeros);
        res1_4x64 = _mm256_unpackhi_epi32(src_16x16, zeros);
        res2_4x64 = _mm256_unpacklo_epi32(dst_16x16, zeros);
        res3_4x64 = _mm256_unpackhi_epi32(dst_16x16, zeros);

        square_result = _mm256_add_epi64(
            square_result,
            _mm256_add_epi64(_mm256_add_epi64(_mm256_add_epi64(res0_4x64, res1_4x64), res2_4x64), res3_4x64));
    }

    const __m128i sum_2x64 = _mm_add_epi64(_mm256_castsi256_si128(square_result),
                                           _mm256_extracti128_si256(square_result, 1));
    const __m128i sum_1x64 = _mm_add_epi64(sum_2x64, _mm_srli_si128(sum_2x64, 8));
    xx_storel_64(&sum, sum_1x64);
    return sum;
}

/* Sum of squared differences between a highbd dst/src block, w in {4,8} and h in {4,8}. */
uint64_t avm_mse_wxh_16bit_highbd_avx2(uint16_t* dst, int dstride, uint16_t* src, int sstride, int w, int h) {
    assert((w == 8 || w == 4) && (h == 8 || h == 4) && "w=8/4 and h=8/4 must satisfy");
    switch (w) {
    case 4:
        return avm_mse_4xh_16bit_highbd_avx2(dst, dstride, src, sstride, h);
    case 8:
        return avm_mse_8xh_16bit_highbd_avx2(dst, dstride, src, sstride, h);
    default:
        assert(0 && "unsupported width");
        return 0;
    }
}

static AVM_FORCE_INLINE void highbd_comp_avg_pred_64(const uint16_t* src, uint16_t* dst) {
    __m256i pred0[4], pred1[4];
    pred0[0] = _mm256_loadu_si256((const __m256i*)(src + 0 * 16));
    pred0[1] = _mm256_loadu_si256((const __m256i*)(src + 1 * 16));
    pred0[2] = _mm256_loadu_si256((const __m256i*)(src + 2 * 16));
    pred0[3] = _mm256_loadu_si256((const __m256i*)(src + 3 * 16));

    pred1[0] = _mm256_loadu_si256((const __m256i*)(dst + 0 * 16));
    pred1[1] = _mm256_loadu_si256((const __m256i*)(dst + 1 * 16));
    pred1[2] = _mm256_loadu_si256((const __m256i*)(dst + 2 * 16));
    pred1[3] = _mm256_loadu_si256((const __m256i*)(dst + 3 * 16));

    _mm256_storeu_si256((__m256i*)(dst + 0 * 16), _mm256_avg_epu16(pred0[0], pred1[0]));
    _mm256_storeu_si256((__m256i*)(dst + 1 * 16), _mm256_avg_epu16(pred0[1], pred1[1]));
    _mm256_storeu_si256((__m256i*)(dst + 2 * 16), _mm256_avg_epu16(pred0[2], pred1[2]));
    _mm256_storeu_si256((__m256i*)(dst + 3 * 16), _mm256_avg_epu16(pred0[3], pred1[3]));
}

static AVM_FORCE_INLINE void highbd_comp_avg_pred_128(const uint16_t* src, uint16_t* dst) {
    __m256i pred0[8], pred1[8];
    pred0[0] = _mm256_loadu_si256((const __m256i*)(src + 0 * 16));
    pred0[1] = _mm256_loadu_si256((const __m256i*)(src + 1 * 16));
    pred0[2] = _mm256_loadu_si256((const __m256i*)(src + 2 * 16));
    pred0[3] = _mm256_loadu_si256((const __m256i*)(src + 3 * 16));
    pred0[4] = _mm256_loadu_si256((const __m256i*)(src + 4 * 16));
    pred0[5] = _mm256_loadu_si256((const __m256i*)(src + 5 * 16));
    pred0[6] = _mm256_loadu_si256((const __m256i*)(src + 6 * 16));
    pred0[7] = _mm256_loadu_si256((const __m256i*)(src + 7 * 16));

    pred1[0] = _mm256_loadu_si256((const __m256i*)(dst + 0 * 16));
    pred1[1] = _mm256_loadu_si256((const __m256i*)(dst + 1 * 16));
    pred1[2] = _mm256_loadu_si256((const __m256i*)(dst + 2 * 16));
    pred1[3] = _mm256_loadu_si256((const __m256i*)(dst + 3 * 16));
    pred1[4] = _mm256_loadu_si256((const __m256i*)(dst + 4 * 16));
    pred1[5] = _mm256_loadu_si256((const __m256i*)(dst + 5 * 16));
    pred1[6] = _mm256_loadu_si256((const __m256i*)(dst + 6 * 16));
    pred1[7] = _mm256_loadu_si256((const __m256i*)(dst + 7 * 16));

    _mm256_storeu_si256((__m256i*)(dst + 0 * 16), _mm256_avg_epu16(pred0[0], pred1[0]));
    _mm256_storeu_si256((__m256i*)(dst + 1 * 16), _mm256_avg_epu16(pred0[1], pred1[1]));
    _mm256_storeu_si256((__m256i*)(dst + 2 * 16), _mm256_avg_epu16(pred0[2], pred1[2]));
    _mm256_storeu_si256((__m256i*)(dst + 3 * 16), _mm256_avg_epu16(pred0[3], pred1[3]));
    _mm256_storeu_si256((__m256i*)(dst + 4 * 16), _mm256_avg_epu16(pred0[4], pred1[4]));
    _mm256_storeu_si256((__m256i*)(dst + 5 * 16), _mm256_avg_epu16(pred0[5], pred1[5]));
    _mm256_storeu_si256((__m256i*)(dst + 6 * 16), _mm256_avg_epu16(pred0[6], pred1[6]));
    _mm256_storeu_si256((__m256i*)(dst + 7 * 16), _mm256_avg_epu16(pred0[7], pred1[7]));
}

static AVM_FORCE_INLINE void highbd_comp_avg_pred_avx2(uint16_t* comp_pred, const uint16_t* pred, int width,
                                                       int height) {
    assert(!(width * height & 15));
    int h = height;
    if (width == 4) {
        do {
            const __m256i pred0 = _mm256_loadu_si256((const __m256i*)comp_pred);
            const __m256i pred1 = _mm256_loadu_si256((const __m256i*)pred);
            _mm256_storeu_si256((__m256i*)comp_pred, _mm256_avg_epu16(pred0, pred1));
            comp_pred += 16;
            pred += 16;
            h -= 4;
        } while (h);
    } else if (width == 8) {
        do {
            __m256i pred0[2], pred1[2];
            pred0[0] = _mm256_loadu_si256((const __m256i*)comp_pred);
            pred0[1] = _mm256_loadu_si256((const __m256i*)(comp_pred + 16));
            pred1[0] = _mm256_loadu_si256((const __m256i*)pred);
            pred1[1] = _mm256_loadu_si256((const __m256i*)(pred + 16));
            _mm256_storeu_si256((__m256i*)comp_pred, _mm256_avg_epu16(pred0[0], pred1[0]));
            _mm256_storeu_si256((__m256i*)(comp_pred + 16), _mm256_avg_epu16(pred0[1], pred1[1]));
            comp_pred += 32;
            pred += 32;
            h -= 4;
        } while (h);
    } else if (width == 16) {
        do {
            __m256i pred0[2], pred1[2];
            pred0[0] = _mm256_loadu_si256((const __m256i*)comp_pred);
            pred0[1] = _mm256_loadu_si256((const __m256i*)(comp_pred + 16));
            pred1[0] = _mm256_loadu_si256((const __m256i*)pred);
            pred1[1] = _mm256_loadu_si256((const __m256i*)(pred + 16));
            _mm256_storeu_si256((__m256i*)comp_pred, _mm256_avg_epu16(pred0[0], pred1[0]));
            _mm256_storeu_si256((__m256i*)(comp_pred + 16), _mm256_avg_epu16(pred0[1], pred1[1]));
            comp_pred += 32;
            pred += 32;
            h -= 2;
        } while (h);
    } else if (width == 32) {
        do {
            __m256i pred0[4], pred1[4];
            pred0[0] = _mm256_loadu_si256((const __m256i*)comp_pred);
            pred0[1] = _mm256_loadu_si256((const __m256i*)(comp_pred + 16));
            pred0[2] = _mm256_loadu_si256((const __m256i*)(comp_pred + 32));
            pred0[3] = _mm256_loadu_si256((const __m256i*)(comp_pred + 48));
            pred1[0] = _mm256_loadu_si256((const __m256i*)pred);
            pred1[1] = _mm256_loadu_si256((const __m256i*)(pred + 16));
            pred1[2] = _mm256_loadu_si256((const __m256i*)(pred + 32));
            pred1[3] = _mm256_loadu_si256((const __m256i*)(pred + 48));
            _mm256_storeu_si256((__m256i*)comp_pred, _mm256_avg_epu16(pred0[0], pred1[0]));
            _mm256_storeu_si256((__m256i*)(comp_pred + 16), _mm256_avg_epu16(pred0[1], pred1[1]));
            _mm256_storeu_si256((__m256i*)(comp_pred + 32), _mm256_avg_epu16(pred0[2], pred1[2]));
            _mm256_storeu_si256((__m256i*)(comp_pred + 48), _mm256_avg_epu16(pred0[3], pred1[3]));
            comp_pred += 64;
            pred += 64;
            h -= 2;
        } while (h);
    } else if (width == 64) {
        do {
            highbd_comp_avg_pred_64(pred, comp_pred);
            comp_pred += 64;
            pred += 64;
            highbd_comp_avg_pred_64(pred, comp_pred);
            comp_pred += 64;
            pred += 64;
            h -= 2;
        } while (h);
    } else if (width == 128) {
        do {
            highbd_comp_avg_pred_128(pred, comp_pred);
            comp_pred += 128;
            pred += 128;
            highbd_comp_avg_pred_128(pred, comp_pred);
            comp_pred += 128;
            pred += 128;
            h -= 2;
        } while (h);
    } else if (width == 256) {
        do {
            highbd_comp_avg_pred_128(pred, comp_pred);
            highbd_comp_avg_pred_128(pred + 128, comp_pred + 128);
            comp_pred += 256;
            pred += 256;
            highbd_comp_avg_pred_128(pred, comp_pred);
            highbd_comp_avg_pred_128(pred + 128, comp_pred + 128);
            comp_pred += 256;
            pred += 256;
            h -= 2;
        } while (h);
    }
}

void avm_highbd_comp_avg_upsampled_pred_avx2(MACROBLOCKD* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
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
    highbd_comp_avg_pred_avx2(comp_pred16, pred, width, height);
}
