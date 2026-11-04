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

#ifndef AVM_AV2_COMMON_IDCT_H_
#define AVM_AV2_COMMON_IDCT_H_

#include "config/avm_config.h"
#include "config/av2_rtcd.h"

#include "av2/common/blockd.h"
#include "av2/common/common.h"
#include "av2/common/enums.h"
#include "avm_dsp/txfm_common.h"

#ifdef __cplusplus
extern "C" {
#endif

void inv_txfm_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);

#define MAX_TX_SCALE 1
int av2_get_tx_scale(const TX_SIZE tx_size);

void av2_inverse_transform_block(const MACROBLOCKD* xd, const tran_low_t* dqcoeff, int plane, TX_TYPE tx_type,
                                 TX_SIZE tx_size, uint16_t* dst, int stride, int eob, int use_ddt, int reduced_tx_set);
// av2_inverse_transform_block() into xd->plane[plane].dst at the 4x4 unit (blk_row, blk_col), in the sample format
// of the TX path (the 8-bit views in 8-bit encodes)
void av2_inverse_transform_block_px(const MACROBLOCKD* xd, const tran_low_t* dqcoeff, int plane, TX_TYPE tx_type,
                                    TX_SIZE tx_size, int blk_row, int blk_col, int eob, int use_ddt,
                                    int reduced_tx_set);
void av2_highbd_iwht4x4_add(const tran_low_t* input, uint16_t* dest, int stride, int eob, int bd);

void av2_highbd_iwht4x4_horz_add(const tran_low_t* input, uint16_t* dest, int stride, int eob, int bd);

void av2_highbd_iwht4x4_vert_add(const tran_low_t* input, uint16_t* dest, int stride, int eob, int bd);

// 8-bit versions (8-bit destination, bd = 8) of the above and of the lossless inverse transforms they use
void av2_inverse_transform_block_lbd(const MACROBLOCKD* xd, const tran_low_t* dqcoeff, int plane, TX_TYPE tx_type,
                                     TX_SIZE tx_size, uint8_t* dst, int stride, int eob, int use_ddt,
                                     int reduced_tx_set);
void av2_inv_txfm_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_inv_txfm_add_horz_lbd(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_inv_txfm_add_vert_lbd(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_inv_txfm_add_4x4_horz_lbd(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_inv_txfm_add_4x4_vert_lbd(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_iwht4x4_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int eob, int bd);
void av2_iwht4x4_horz_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int eob, int bd);
void av2_iwht4x4_vert_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int eob, int bd);
void av2_iwht4x4_16_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int bd);
void av2_iwht4x4_16_vert_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int bd);
void av2_iwht4x4_16_horz_add_lbd(const tran_low_t* input, uint8_t* dest, int stride, int bd);
void av2_iwht4x4_1_add_lbd(const tran_low_t* in, uint8_t* dest, int dest_stride, int bd);
void av2_iwht4x4_1_vert_add_lbd(const tran_low_t* in, uint8_t* dest, int dest_stride, int bd);
void av2_iwht4x4_1_horz_add_lbd(const tran_low_t* in, uint8_t* dest, int dest_stride, int bd);
void av2_lossless_inv_idtx_add_horz_lbd(const tran_low_t* input, uint8_t* dest, int stride,
                                        const TxfmParam* txfm_param);
void av2_lossless_inv_idtx_add_vert_lbd(const tran_low_t* input, uint8_t* dest, int stride,
                                        const TxfmParam* txfm_param);

void av2_inv_stxfm(tran_low_t* coeff, TxfmParam* txfm_param);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_COMMON_IDCT_H_
