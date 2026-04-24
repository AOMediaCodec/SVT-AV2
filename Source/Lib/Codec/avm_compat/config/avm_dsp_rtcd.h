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

#ifndef AVM_CONFIG_AVM_DSP_RTCD_H_
#define AVM_CONFIG_AVM_DSP_RTCD_H_

#include "avm_dsp/txfm_common.h"
#include "av2/common/enums.h"
#include "../../../aom_dsp_rtcd.h"

#ifdef __cplusplus
extern "C" {
#endif

void av2_lossless_fwd_idtx_c(const int16_t *src_diff, tran_low_t *coeff,
                             int diff_stride, TxfmParam *txfm_param);
#define av2_lossless_fwd_idtx av2_lossless_fwd_idtx_c

void fwd_txfm_c(const int16_t *resi, tran_low_t *coeff, int diff_stride,
                TxfmParam *txfm_param);
#define fwd_txfm fwd_txfm_c

void fwd_stxfm_c(tran_low_t *src, tran_low_t *dst, const PREDICTION_MODE mode,
                 const uint8_t stx_idx, const int size, const int bd);
#define fwd_stxfm fwd_stxfm_c

#define av2_highbd_fwht4x4 svt_av2_fwht4x4

void av2_highbd_quantize_fp_c(const tran_low_t *coeff_ptr, intptr_t count,
                              const int32_t *zbin_ptr,
                              const int32_t *round_ptr,
                              const int32_t *quant_ptr,
                              const int32_t *quant_shift_ptr,
                              tran_low_t *qcoeff_ptr,
                              tran_low_t *dqcoeff_ptr,
                              const int32_t *dequant_ptr,
                              uint16_t *eob_ptr, const int16_t *scan,
                              const int16_t *iscan, int log_scale);
#define av2_highbd_quantize_fp av2_highbd_quantize_fp_c

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AVM_CONFIG_AVM_DSP_RTCD_H_