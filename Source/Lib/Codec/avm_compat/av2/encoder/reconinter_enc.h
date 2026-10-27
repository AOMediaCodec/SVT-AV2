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

#ifndef AVM_AV2_ENCODER_RECONINTER_ENC_H_
#define AVM_AV2_ENCODER_RECONINTER_ENC_H_

#include "avm/avm_integer.h"
#include "av2/common/av2_common_int.h"
#include "av2/common/blockd.h"
// #include "av2/common/convolve.h"
// #include "av2/common/filter.h"
#include "av2/common/reconinter.h"
// #include "av2/common/warped_motion.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clang-format off */
//
// Build single or compound reference inter predictors for all planes.
// Can build inter-intra predictors, masked predictors etc as well.
void av2_enc_build_inter_predictor(const AV2_COMMON *cm, MACROBLOCKD *xd,
                                   int mi_row, int mi_col,
                                   const BUFFER_SET *ctx, BLOCK_SIZE bsize,
                                   int plane_from, int plane_to);
// 8-bit version of av2_enc_build_inter_predictor() for the blocks av2_inter_lbd_supported() accepts, with the same
// samples at bd = 8: the prediction goes to dst (xd->plane[].dst of the 16-bit version), from the 8-bit references
// pre_lbd[plane][ref]; ctx holds the BAWP recon neighbours like the 16-bit ctx
void av2_enc_build_inter_predictor_lbd(const AV2_COMMON *cm, MACROBLOCKD *xd, int mi_row, int mi_col,
                                       const BufferSetLbd *ctx, const BufferSetLbd *dst, BLOCK_SIZE bsize,
                                       int plane_from, int plane_to,
                                       const struct buf_2d_lbd pre_lbd[MAX_MB_PLANE][2]);
// 8-bit version of av2_enc_calc_subpel_params() for unscaled references
void av2_enc_calc_subpel_params_lbd(const MV *const src_mv, InterPredParams *const inter_pred_params,
                                    MACROBLOCKD *xd, int mi_x, int mi_y, int ref, int use_optflow_refinement,
                                    const struct buf_2d_lbd *pre_lbd, const uint8_t **pre,
                                    SubpelParams *subpel_params, int *src_stride);
//
// void enc_build_inter_predictors(const AV2_COMMON *cm, MACROBLOCKD *xd,
//                                 int plane, MB_MODE_INFO *mi,
//                                 const BUFFER_SET *ctx,
//                                 int build_for_refine_mv_only, int bw, int bh,
//                                 int mi_x, int mi_y);
//
// Build one inter predictor. It is called for building predictor for single
// reference case, or just the 1st or 2nd reference in compound reference case.
// Can build both regular and masked predictors.
void av2_enc_build_one_inter_predictor(uint16_t *dst, int dst_stride,
                                       const MV *src_mv,
                                       InterPredParams *inter_pred_params);

void av2_build_inter_predictor_single_buf_y(MACROBLOCKD *xd, BLOCK_SIZE bsize,
                                            int ref, uint16_t *ext_dst,
                                            int ext_dst_stride);
// 8-bit versions of the two above, for the blocks av2_inter_lbd_supported() accepts: pre_lbd is the 8-bit view of the
// reference
void av2_enc_build_one_inter_predictor_lbd(uint8_t *dst, int dst_stride, const MV *src_mv,
                                           InterPredParams *inter_pred_params, const struct buf_2d_lbd *pre_lbd);
void av2_build_inter_predictor_single_buf_y_lbd(MACROBLOCKD *xd, BLOCK_SIZE bsize, int ref, uint8_t *ext_dst,
                                                int ext_dst_stride, const struct buf_2d_lbd *pre_lbd);
//
// void av2_build_wedge_inter_predictor_from_buf_y(
//     MACROBLOCKD *xd, BLOCK_SIZE bsize, uint16_t *ext_dst0, int ext_dst_stride0,
//     uint16_t *ext_dst1, int ext_dst_stride1);
//
/* clang-format on */
#ifdef __cplusplus
} // extern "C"
#endif
//
#endif // AVM_AV2_ENCODER_RECONINTER_ENC_H_
