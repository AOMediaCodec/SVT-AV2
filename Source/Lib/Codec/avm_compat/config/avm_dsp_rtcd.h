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

void avm_highbd_subtract_block_c(int rows, int cols, int16_t* diff, ptrdiff_t diff_stride, const uint16_t* src,
                                 ptrdiff_t src_stride, const uint16_t* pred, ptrdiff_t pred_stride, int bd);

void avm_highbd_blend_a64_d16_mask_c(uint16_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                     uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                     const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw, int subh,
                                     ConvolveParams* conv_params, const int bd);

// void avm_highbd_blend_a64_mask_c(uint16_t* dst, uint32_t dst_stride, const uint16_t* src0, uint32_t src0_stride,
//                                  const uint16_t* src1, uint32_t src1_stride, const uint8_t* mask, uint32_t mask_stride,
//                                  int w, int h, int subw, int subh, int bd);
// #define avm_highbd_blend_a64_mask avm_highbd_blend_a64_mask_c

unsigned int avm_highbd_sad8x8_c(const uint16_t *src, int src_stride,
                                 const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad16x8_c(const uint16_t *src, int src_stride,
                                  const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad8x16_c(const uint16_t *src, int src_stride,
                                  const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad16x16_c(const uint16_t *src, int src_stride,
                                   const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad12x12_c(const uint16_t *src, int src_stride,
                                   const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad20x12_c(const uint16_t *src, int src_stride,
                                   const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad12x20_c(const uint16_t *src, int src_stride,
                                   const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad20x20_c(const uint16_t *src, int src_stride,
                                   const uint16_t *ref, int ref_stride);

unsigned int avm_highbd_sad8x8_ds_c(const uint16_t *src, int src_stride,
                                    const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad16x8_ds_c(const uint16_t *src, int src_stride,
                                     const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad8x16_ds_c(const uint16_t *src, int src_stride,
                                     const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad16x16_ds_c(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad12x12_ds_c(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad20x12_ds_c(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad12x20_ds_c(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);
unsigned int avm_highbd_sad20x20_ds_c(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);

#define avm_highbd_sad8x8 avm_highbd_sad8x8_c
#define avm_highbd_sad16x8 avm_highbd_sad16x8_c
#define avm_highbd_sad8x16 avm_highbd_sad8x16_c
#define avm_highbd_sad16x16 avm_highbd_sad16x16_c
#define avm_highbd_sad12x12 avm_highbd_sad12x12_c
#define avm_highbd_sad20x12 avm_highbd_sad20x12_c
#define avm_highbd_sad12x20 avm_highbd_sad12x20_c
#define avm_highbd_sad20x20 avm_highbd_sad20x20_c

#define avm_highbd_sad8x8_ds avm_highbd_sad8x8_ds_c
#define avm_highbd_sad16x8_ds avm_highbd_sad16x8_ds_c
#define avm_highbd_sad8x16_ds avm_highbd_sad8x16_ds_c
#define avm_highbd_sad16x16_ds avm_highbd_sad16x16_ds_c
#define avm_highbd_sad12x12_ds avm_highbd_sad12x12_ds_c
#define avm_highbd_sad20x12_ds avm_highbd_sad20x12_ds_c
#define avm_highbd_sad12x20_ds avm_highbd_sad12x20_ds_c
#define avm_highbd_sad20x20_ds avm_highbd_sad20x20_ds_c
#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_CONFIG_AVM_DSP_RTCD_H_
