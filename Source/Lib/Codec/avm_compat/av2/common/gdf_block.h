/*
 * Copyright (c) 2025, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef AVM_AV2_COMMON_GDF_BLOCK_H
#define AVM_AV2_COMMON_GDF_BLOCK_H
// clang-format off
#include "av2/common/odintrin.h"
#include "av2/common/gdf.h"

#define GDF_OPTS_INP_TOT (GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM)

#define GDF_BLOCK_PADDED ((GDF_OPTS_INP_TOT + 2) * 4 + GDF_TEST_BLK_SIZE * 2)

#define GDF_TRAIN_GRD_SHIFT 4

#define GDF_TRAIN_INP_PREC 0
#define GDF_TRAIN_REFDST_NUM 5
#define GDF_TRAIN_QP_NUM 6
#define GDF_TRAIN_CLS_NUM 4
#define GDF_TRAIN_PAR_SCALE_LOG2 5
#define GDF_NET_INP_REC_NUM 18
#define GDF_NET_INP_GRD_NUM 4
#define GDF_NET_LUT_IDX_NUM 3
#define GDF_NET_LUT_IDX_INTRA_MAX 16
#define GDF_NET_LUT_IDX_INTER_MAX 10

extern const int gdf_guided_sample_coordinates_fwd[GDF_NET_INP_REC_NUM][2];
extern const int gdf_guided_sample_coordinates_bwd[GDF_NET_INP_REC_NUM][2];
extern const int
    gdf_guided_sample_vertical_masks[GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM];
extern const int gdf_guided_sample_horizontal_masks[GDF_NET_INP_REC_NUM +
                                                    GDF_NET_INP_GRD_NUM];
extern const int
    gdf_guided_sample_mixed_masks[GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM];
extern const int16_t
    gdf_intra_alpha_table[GDF_TRAIN_QP_NUM]
                         [GDF_TRAIN_CLS_NUM *
                          (GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM)];
extern const int16_t
    gdf_inter_alpha_table[GDF_TRAIN_REFDST_NUM][GDF_TRAIN_QP_NUM]
                         [GDF_TRAIN_CLS_NUM *
                          (GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM)];
extern const int16_t
    gdf_intra_weight_table[GDF_TRAIN_QP_NUM]
                          [GDF_TRAIN_CLS_NUM *
                           (GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM) *
                           GDF_NET_LUT_IDX_NUM];
extern const int16_t
    gdf_inter_weight_table[GDF_TRAIN_REFDST_NUM][GDF_TRAIN_QP_NUM]
                          [GDF_TRAIN_CLS_NUM *
                           (GDF_NET_INP_REC_NUM + GDF_NET_INP_GRD_NUM) *
                           GDF_NET_LUT_IDX_NUM];
extern const int32_t
    gdf_intra_bias_table[GDF_TRAIN_QP_NUM]
                        [GDF_TRAIN_CLS_NUM * GDF_NET_LUT_IDX_NUM];
extern const int32_t
    gdf_inter_bias_table[GDF_TRAIN_REFDST_NUM][GDF_TRAIN_QP_NUM]
                        [GDF_TRAIN_CLS_NUM * GDF_NET_LUT_IDX_NUM];
extern const int8_t gdf_intra_error_table[GDF_TRAIN_QP_NUM]
                                         [GDF_NET_LUT_IDX_INTRA_MAX *
                                          GDF_NET_LUT_IDX_INTRA_MAX *
                                          GDF_NET_LUT_IDX_INTRA_MAX];
extern const int8_t gdf_inter_error_table[GDF_TRAIN_REFDST_NUM]
                                         [GDF_TRAIN_QP_NUM]
                                         [GDF_NET_LUT_IDX_INTER_MAX *
                                          GDF_NET_LUT_IDX_INTER_MAX *
                                          GDF_NET_LUT_IDX_INTER_MAX];

void gdf_set_lap_and_cls_unit_c(const int i_min, const int i_max,
                                const int j_min, const int j_max,
                                const uint16_t *rec_pnt, const int rec_stride,
                                const int bit_depth, uint16_t *const *gdf_lap_y,
                                const int gdf_lap_y_stride, uint32_t *gdf_cls_y,
                                const int gdf_cls_y_stride);
void gdf_inference_unit_c(const int i_min, const int i_max, const int j_min,
                          const int j_max, const int qp_idx,
                          const uint16_t *rec_pnt, const int rec_stride,
                          uint16_t *const *gdf_lap_pnt,
                          const int gdf_lap_stride, const uint32_t *gdf_cls_pnt,
                          const int gdf_cls_stride, int16_t *err_pnt,
                          const int err_stride, const int pxl_shift,
                          const int ref_dst_idx);
void gdf_compensation_unit_c(uint16_t *rec_pnt, const int rec_stride,
                             int16_t *err_pnt, const int err_stride,
                             const int err_shift, const int scale,
                             const int pxl_max, const int blk_height,
                             const int blk_width);
#define gdf_set_lap_and_cls_unit gdf_set_lap_and_cls_unit_c
#define gdf_inference_unit gdf_inference_unit_c
#define gdf_compensation_unit gdf_compensation_unit_c

#endif  // AVM_AV2_COMMON_GDF_BLOCK_H
