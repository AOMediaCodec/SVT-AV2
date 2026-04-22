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

#ifndef AVM_CONFIG_AV2_RTCD_H_
#define AVM_CONFIG_AV2_RTCD_H_

#include "avm_dsp/txfm_common.h"

#ifdef __cplusplus
extern "C" {
#endif

void av2_highbd_inv_txfm_add_c(const tran_low_t *input, uint16_t *dest,
                               int stride, const TxfmParam *txfm_param);
#define av2_highbd_inv_txfm_add av2_highbd_inv_txfm_add_c

void av2_highbd_inv_txfm_add_horz_c(const tran_low_t *input, uint16_t *dest,
                                    int stride, const TxfmParam *txfm_param);
#define av2_highbd_inv_txfm_add_horz av2_highbd_inv_txfm_add_horz_c

void av2_highbd_inv_txfm_add_vert_c(const tran_low_t *input, uint16_t *dest,
                                    int stride, const TxfmParam *txfm_param);
#define av2_highbd_inv_txfm_add_vert av2_highbd_inv_txfm_add_vert_c

void av2_highbd_iwht4x4_16_add_c(const tran_low_t *input, uint16_t *dest,
                                 int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_add av2_highbd_iwht4x4_16_add_c

void av2_highbd_iwht4x4_16_horz_add_c(const tran_low_t *input, uint16_t *dest,
                                      int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_horz_add av2_highbd_iwht4x4_16_horz_add_c

void av2_highbd_iwht4x4_16_vert_add_c(const tran_low_t *input, uint16_t *dest,
                                      int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_vert_add av2_highbd_iwht4x4_16_vert_add_c

void av2_highbd_iwht4x4_1_add_c(const tran_low_t *input, uint16_t *dest,
                                int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_add av2_highbd_iwht4x4_1_add_c

void av2_highbd_iwht4x4_1_horz_add_c(const tran_low_t *input, uint16_t *dest,
                                     int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_horz_add av2_highbd_iwht4x4_1_horz_add_c

void av2_highbd_iwht4x4_1_vert_add_c(const tran_low_t *input, uint16_t *dest,
                                     int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_vert_add av2_highbd_iwht4x4_1_vert_add_c

void av2_lossless_inv_idtx_add_c(const tran_low_t *input, uint16_t *dest,
                                 int stride, const TxfmParam *txfm_param);
#define av2_lossless_inv_idtx_add av2_lossless_inv_idtx_add_c

void av2_lossless_inv_idtx_add_horz_c(const tran_low_t *input, uint16_t *dest,
                                      int stride, const TxfmParam *txfm_param);
#define av2_lossless_inv_idtx_add_horz av2_lossless_inv_idtx_add_horz_c

void av2_lossless_inv_idtx_add_vert_c(const tran_low_t *input, uint16_t *dest,
                                      int stride, const TxfmParam *txfm_param);
#define av2_lossless_inv_idtx_add_vert av2_lossless_inv_idtx_add_vert_c

void inv_stxfm_c(tran_low_t *src, tran_low_t *dst, const PREDICTION_MODE mode,
                 const uint8_t stx_idx, const int size, const int bd);
#define inv_stxfm inv_stxfm_c

void inv_txfm_c(const tran_low_t *input, uint16_t *dest, int stride,
                const TxfmParam *txfm_param);
#define inv_txfm inv_txfm_c

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AVM_CONFIG_AV2_RTCD_H_
