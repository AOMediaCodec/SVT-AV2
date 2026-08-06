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
#include "aom_dsp_rtcd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define av2_highbd_fwht4x4 svt_av2_fwht4x4

void avm_highbd_convolve8_horiz_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                  const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4, int w,
                                  int h, int bd);

void avm_highbd_convolve8_vert_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                 const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4, int w,
                                 int h, int bd);

void avm_highbd_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                 const struct mv* const mv, uint16_t* comp_pred, int width, int height, int subpel_x_q3,
                                 int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd, int subpel_search,
                                 int is_scaled_ref);
#define avm_highbd_upsampled_pred avm_highbd_upsampled_pred_c

void avm_highbd_convolve_copy_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride, int w,
                                int h);
#define avm_highbd_convolve_copy avm_highbd_convolve_copy_c

uint64_t avm_sum_squares_2d_i16_c(const int16_t* src, int stride, int width, int height);
#define avm_sum_squares_2d_i16 avm_sum_squares_2d_i16_c

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_CONFIG_AVM_DSP_RTCD_H_
