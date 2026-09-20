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
#include "config/av2_rtcd.h"
#include "avm_compat/av2/common/blockd.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/encoder/reconinter_enc.h"

typedef uint32_t (*high_variance_fn_t)(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                       uint32_t* sse, int* sum);

uint32_t avm_highbd_calc8x8var_sse2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                    uint32_t* sse, int* sum);

uint32_t avm_highbd_calc16x16var_sse2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                      uint32_t* sse, int* sum);

static void highbd_8_variance_sse2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, int w,
                                   int h, uint32_t* sse, int* sum, high_variance_fn_t var_fn, int block_size) {
    int i, j;

    *sse = 0;
    *sum = 0;

    for (i = 0; i < h; i += block_size) {
        for (j = 0; j < w; j += block_size) {
            unsigned int sse0;
            int          sum0;
            var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j, ref_stride, &sse0, &sum0);
            *sse += sse0;
            *sum += sum0;
        }
    }
}

#if 0 // parked: the 10/12-bit variance helpers and the VAR_FN block SVT does not dispatch
static void highbd_10_variance_sse2(const uint16_t *src, int src_stride,
                                    const uint16_t *ref, int ref_stride, int w,
                                    int h, uint32_t *sse, int *sum,
                                    high_variance_fn_t var_fn, int block_size) {
  int i, j;
  uint64_t sse_long = 0;
  int32_t sum_long = 0;

  for (i = 0; i < h; i += block_size) {
    for (j = 0; j < w; j += block_size) {
      unsigned int sse0;
      int sum0;
      var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j,
             ref_stride, &sse0, &sum0);
      sse_long += sse0;
      sum_long += sum0;
    }
  }
  *sum = ROUND_POWER_OF_TWO(sum_long, 2);
  *sse = (uint32_t)ROUND_POWER_OF_TWO(sse_long, 4);
}

static void highbd_12_variance_sse2(const uint16_t *src, int src_stride,
                                    const uint16_t *ref, int ref_stride, int w,
                                    int h, uint32_t *sse, int *sum,
                                    high_variance_fn_t var_fn, int block_size) {
  int i, j;
  uint64_t sse_long = 0;
  int32_t sum_long = 0;

  for (i = 0; i < h; i += block_size) {
    for (j = 0; j < w; j += block_size) {
      unsigned int sse0;
      int sum0;
      var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j,
             ref_stride, &sse0, &sum0);
      sse_long += sse0;
      sum_long += sum0;
    }
  }
  *sum = ROUND_POWER_OF_TWO(sum_long, 4);
  *sse = (uint32_t)ROUND_POWER_OF_TWO(sse_long, 8);
}

#define HIGH_GET_VAR(S)                                                                                      \
    void avm_highbd_get##S##x##S##var_sse2(                                                                  \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse, int* sum) { \
        avm_highbd_calc##S##x##S##var_sse2(src, src_stride, ref, ref_stride, sse, sum);                      \
    }                                                                                                        \
                                                                                                             \
    void avm_highbd_10_get##S##x##S##var_sse2(                                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse, int* sum) { \
        avm_highbd_calc##S##x##S##var_sse2(src, src_stride, ref, ref_stride, sse, sum);                      \
        *sum = ROUND_POWER_OF_TWO(*sum, 2);                                                                  \
        *sse = ROUND_POWER_OF_TWO(*sse, 4);                                                                  \
    }                                                                                                        \
                                                                                                             \
    void avm_highbd_12_get##S##x##S##var_sse2(                                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse, int* sum) { \
        avm_highbd_calc##S##x##S##var_sse2(src, src_stride, ref, ref_stride, sse, sum);                      \
        *sum = ROUND_POWER_OF_TWO(*sum, 4);                                                                  \
        *sse = ROUND_POWER_OF_TWO(*sse, 8);                                                                  \
    }

HIGH_GET_VAR(16);
HIGH_GET_VAR(8);

#undef HIGH_GET_VAR

#define VAR_FN(w, h, block_size, shift)                                                            \
    uint32_t avm_highbd_8_variance##w##x##h##_sse2(                                                \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int sum;                                                                                   \
        highbd_8_variance_sse2(src,                                                                \
                               src_stride,                                                         \
                               ref,                                                                \
                               ref_stride,                                                         \
                               w,                                                                  \
                               h,                                                                  \
                               sse,                                                                \
                               &sum,                                                               \
                               avm_highbd_calc##block_size##x##block_size##var_sse2,               \
                               block_size);                                                        \
        return *sse - (uint32_t)(((int64_t)sum * sum) >> shift);                                   \
    }                                                                                              \
                                                                                                   \
    uint32_t avm_highbd_10_variance##w##x##h##_sse2(                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int     sum;                                                                               \
        int64_t var;                                                                               \
        highbd_10_variance_sse2(src,                                                               \
                                src_stride,                                                        \
                                ref,                                                               \
                                ref_stride,                                                        \
                                w,                                                                 \
                                h,                                                                 \
                                sse,                                                               \
                                &sum,                                                              \
                                avm_highbd_calc##block_size##x##block_size##var_sse2,              \
                                block_size);                                                       \
        var = (int64_t)(*sse) - (((int64_t)sum * sum) >> shift);                                   \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }                                                                                              \
                                                                                                   \
    uint32_t avm_highbd_12_variance##w##x##h##_sse2(                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int     sum;                                                                               \
        int64_t var;                                                                               \
        highbd_12_variance_sse2(src,                                                               \
                                src_stride,                                                        \
                                ref,                                                               \
                                ref_stride,                                                        \
                                w,                                                                 \
                                h,                                                                 \
                                sse,                                                               \
                                &sum,                                                              \
                                avm_highbd_calc##block_size##x##block_size##var_sse2,              \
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
VAR_FN(8, 64, 8, 9);
VAR_FN(64, 8, 8, 9);

#undef VAR_FN
#endif

unsigned int avm_highbd_8_mse16x16_sse2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                        unsigned int* sse) {
    int sum;
    highbd_8_variance_sse2(src, src_stride, ref, ref_stride, 16, 16, sse, &sum, avm_highbd_calc16x16var_sse2, 16);
    return *sse;
}

#if 0 // parked: the MSE variants SVT does not dispatch
unsigned int avm_highbd_10_mse16x16_sse2(const uint16_t *src, int src_stride,
                                         const uint16_t *ref, int ref_stride,
                                         unsigned int *sse) {
  int sum;
  highbd_10_variance_sse2(src, src_stride, ref, ref_stride, 16, 16, sse, &sum,
                          avm_highbd_calc16x16var_sse2, 16);
  return *sse;
}

unsigned int avm_highbd_12_mse16x16_sse2(const uint16_t *src, int src_stride,
                                         const uint16_t *ref, int ref_stride,
                                         unsigned int *sse) {
  int sum;
  highbd_12_variance_sse2(src, src_stride, ref, ref_stride, 16, 16, sse, &sum,
                          avm_highbd_calc16x16var_sse2, 16);
  return *sse;
}

unsigned int avm_highbd_8_mse8x8_sse2(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride,
                                      unsigned int *sse) {
  int sum;
  highbd_8_variance_sse2(src, src_stride, ref, ref_stride, 8, 8, sse, &sum,
                         avm_highbd_calc8x8var_sse2, 8);
  return *sse;
}

unsigned int avm_highbd_10_mse8x8_sse2(const uint16_t *src, int src_stride,
                                       const uint16_t *ref, int ref_stride,
                                       unsigned int *sse) {
  int sum;
  highbd_10_variance_sse2(src, src_stride, ref, ref_stride, 8, 8, sse, &sum,
                          avm_highbd_calc8x8var_sse2, 8);
  return *sse;
}

unsigned int avm_highbd_12_mse8x8_sse2(const uint16_t *src, int src_stride,
                                       const uint16_t *ref, int ref_stride,
                                       unsigned int *sse) {
  int sum;
  highbd_12_variance_sse2(src, src_stride, ref, ref_stride, 8, 8, sse, &sum,
                          avm_highbd_calc8x8var_sse2, 8);
  return *sse;
}
#endif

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

void avm_highbd_upsampled_pred_sse2(MACROBLOCKD* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                    const MV* const mv, uint16_t* comp_pred, int width, int height, int subpel_x_q3,
                                    int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd, int subpel_search,
                                    int is_scaled_ref) {
    // expect xd == NULL only in tests
    if (xd != NULL) {
        const MB_MODE_INFO*               mi         = xd->mi[0];
        const int                         ref_num    = 0;
        const int                         is_intrabc = is_intrabc_block(mi, xd->tree_type);
        const struct scale_factors* const sf = (is_intrabc || is_scaled_ref) ? &cm->sf_identity
                                                                             : xd->block_ref_scale_factors[ref_num];

        const int is_scaled = av2_is_scaled(sf);

        if (is_scaled) {
            int                                   plane   = 0;
            const int                             mi_x    = mi_col * MI_SIZE;
            const int                             mi_y    = mi_row * MI_SIZE;
            const struct macroblockd_plane* const pd      = &xd->plane[plane];
            const struct buf_2d* const            dst_buf = &pd->dst;
            const struct buf_2d* const            pre_buf = is_intrabc ? dst_buf : &pd->pre[ref_num];

            InterPredParams inter_pred_params;
            inter_pred_params.conv_params = get_conv_params(0, plane, xd->bd);
            const InterpFilter filters    = EIGHTTAP_REGULAR;
            av2_init_inter_params(&inter_pred_params,
                                  width,
                                  height,
                                  mi_y >> pd->subsampling_y,
                                  mi_x >> pd->subsampling_x,
                                  pd->subsampling_x,
                                  pd->subsampling_y,
                                  xd->bd,
                                  is_intrabc,
                                  sf,
                                  pre_buf,
                                  filters);
            av2_enc_build_one_inter_predictor(comp_pred, width, mv, &inter_pred_params);
            return;
        }
    }

    const InterpFilterParams* filter      = av2_get_filter(subpel_search);
    int                       filter_taps = (subpel_search <= USE_4_TAPS) ? 4 : SUBPEL_TAPS;
    if (!subpel_x_q3 && !subpel_y_q3) {
        avm_highbd_convolve_copy(ref, ref_stride, comp_pred, width, width, height);
    } else if (!subpel_y_q3) {
        const int16_t* const kernel = av2_get_interp_filter_subpel_kernel(filter, subpel_x_q3 << 1);
        avm_highbd_convolve8_horiz(ref, ref_stride, comp_pred, width, kernel, 16, NULL, -1, width, height, bd);
    } else if (!subpel_x_q3) {
        const int16_t* const kernel = av2_get_interp_filter_subpel_kernel(filter, subpel_y_q3 << 1);
        avm_highbd_convolve8_vert(ref, ref_stride, comp_pred, width, NULL, -1, kernel, 16, width, height, bd);
    } else {
        uint16_t*            temp      = comp_pred;
        const int16_t* const kernel_x  = av2_get_interp_filter_subpel_kernel(filter, subpel_x_q3 << 1);
        const int16_t* const kernel_y  = av2_get_interp_filter_subpel_kernel(filter, subpel_y_q3 << 1);
        const uint16_t*      ref_start = ref - ref_stride * ((filter_taps >> 1) - 1);
        uint16_t* temp_start_horiz     = (subpel_search <= USE_4_TAPS) ? temp + (filter_taps >> 1) * MAX_SB_SIZE : temp;
        uint16_t* temp_start_vert      = temp + MAX_SB_SIZE * ((filter->taps >> 1) - 1);
        const int intermediate_height  = (((height - 1) * 8 + subpel_y_q3) >> 3) + filter_taps;
        assert(intermediate_height <= (MAX_SB_SIZE * 2 + 16) + 16);
        avm_highbd_convolve8_horiz(ref_start,
                                   ref_stride,
                                   (temp_start_horiz),
                                   MAX_SB_SIZE,
                                   kernel_x,
                                   16,
                                   NULL,
                                   -1,
                                   width,
                                   intermediate_height,
                                   bd);
        avm_highbd_convolve8_vert(
            (temp_start_vert), MAX_SB_SIZE, comp_pred, width, NULL, -1, kernel_y, 16, width, height, bd);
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
