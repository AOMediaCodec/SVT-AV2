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

void avm_highbd_blend_a64_mask_c(uint16_t* dst, uint32_t dst_stride, const uint16_t* src0, uint32_t src0_stride,
                                 const uint16_t* src1, uint32_t src1_stride, const uint8_t* mask, uint32_t mask_stride,
                                 int w, int h, int subw, int subh, int bd);
// #define avm_highbd_blend_a64_mask avm_highbd_blend_a64_mask_c

uint32_t avm_highbd_8_mse16x16_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                 uint32_t* sse);

uint64_t avm_sum_squares_2d_i16_c(const int16_t* src, int src_stride, int width, int height);

uint64_t avm_sum_squares_i32_c(const int32_t* src, int32_t n);

uint64_t avm_sum_sse_2d_i16_c(const int16_t* src, int src_stride, int width, int height, int* sum);

unsigned int avm_highbd_sad8x8_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad16x8_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad8x16_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad16x16_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad12x12_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad20x12_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad12x20_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad20x20_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);

unsigned int avm_highbd_sad8x8_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad16x8_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad8x16_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad16x16_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad12x12_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad20x12_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad12x20_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);
unsigned int avm_highbd_sad20x20_ds_c(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride);

// clang-format off
/* Variance: rtcd-dispatched, C in avm_dsp/variance.c and SIMD in the ASM_* trees. AVM also
 * generates a 12-bit set; SVT validates encoder_bit_depth to 8 or 10 (enc_settings.c), so the
 * 12-bit declarations are parked below rather than dispatched. */
uint32_t avm_highbd_8_variance64x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance64x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance64x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance64x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance16x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance16x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance16x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance32x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance32x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance32x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance8x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance8x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance8x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance16x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance16x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance16x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance4x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance4x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance4x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance32x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance32x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance32x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance16x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance16x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance16x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance64x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance64x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance64x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance32x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance32x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance32x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance32x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance32x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance32x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance64x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance64x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance64x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance16x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance16x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance16x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance16x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance16x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance16x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance16x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance8x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance8x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance8x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance8x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance8x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance8x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance8x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance8x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance8x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance4x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance4x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance4x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance4x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance4x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance4x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance128x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance128x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance128x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance128x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance128x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance128x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance64x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance64x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance64x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance64x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance64x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance64x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance64x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance8x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance8x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance8x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance8x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance32x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance32x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance32x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance32x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance4x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance4x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance4x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance4x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance128x256_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x256_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance128x256_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance128x256_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance128x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance256x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance256x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance256x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_8_variance256x256_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x256_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_8_variance256x256_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_8_variance256x256_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_8_variance256x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);

uint32_t avm_highbd_10_variance64x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance64x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance64x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance64x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance16x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance16x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance16x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance32x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance32x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance32x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance8x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance8x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance8x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance16x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance16x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance16x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance4x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance4x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance4x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance32x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance32x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance32x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance16x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance16x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance16x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance64x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance64x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance64x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance32x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance32x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance32x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance32x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance32x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance32x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance64x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance64x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance64x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance16x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance16x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance16x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance16x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance16x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance16x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance16x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance8x16_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x16_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance8x16_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x16_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance8x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance8x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance8x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance8x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance8x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance8x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance8x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance4x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance4x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance4x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance4x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance4x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance4x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance128x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance128x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance128x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance128x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance128x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance128x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance64x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance64x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance64x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance64x8_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x8_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance64x8_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance64x8_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance64x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance8x64_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x64_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance8x64_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance8x64_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance8x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance32x4_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x4_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance32x4_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance32x4_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance32x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance4x32_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x32_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance4x32_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance4x32_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance4x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance128x256_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x256_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance128x256_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance128x256_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance128x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance256x128_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x128_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance256x128_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x128_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance256x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#ifdef ARCH_X86_64
uint32_t avm_highbd_10_variance256x256_sse2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x256_avx2(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#elif defined ARCH_AARCH64
uint32_t avm_highbd_10_variance256x256_neon(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_10_variance256x256_sve(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif
RTCD_EXTERN uint32_t (*avm_highbd_10_variance256x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);

#if 0 // parked: AVM's 12-bit variance set; see avm_dsp/variance.c for the matching C functions
uint32_t avm_highbd_12_variance64x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance64x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance16x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance16x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance32x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance32x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance8x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance8x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance16x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance16x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance4x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance4x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance32x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance32x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance16x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance16x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance64x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance64x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance32x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance32x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance32x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance32x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance64x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance64x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance16x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance16x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance16x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance16x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance8x16_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance8x16)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance8x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance8x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance8x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance8x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance4x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance4x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance4x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance4x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance128x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance128x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance128x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance128x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance64x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance64x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance64x8_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance64x8)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance8x64_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance8x64)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance32x4_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance32x4)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance4x32_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance4x32)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance128x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance128x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance256x128_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance256x128)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
uint32_t avm_highbd_12_variance256x256_c(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
RTCD_EXTERN uint32_t (*avm_highbd_12_variance256x256)(const uint16_t *src_ptr, int source_stride, const uint16_t *ref_ptr, int ref_stride, uint32_t *sse);
#endif

unsigned int avm_highbd_masked_sad64x16_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad64x16_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x16_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad64x16)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x64_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad16x64_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x64_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad16x64)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x8_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad32x8_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x8_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad32x8)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x32_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad8x32_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x32_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad8x32)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x4_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad16x4_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x4_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad16x4)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x16_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad4x16_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x16_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad4x16)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x16_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad32x16_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x16_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad32x16)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x32_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad16x32_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x32_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad16x32)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x32_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad64x32_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x32_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad64x32)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x64_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad32x64_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x64_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad32x64)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x32_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad32x32_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x32_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad32x32)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x64_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad64x64_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x64_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad64x64)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x16_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad16x16_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x16_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad16x16)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x8_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad16x8_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad16x8_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad16x8)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x16_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad8x16_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x16_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad8x16)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x8_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad8x8_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x8_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad8x8)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x4_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad8x4_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x4_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad8x4)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x8_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad4x8_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x8_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad4x8)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x4_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad4x4_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x4_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad4x4)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad128x128_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad128x128_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad128x128_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad128x128)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad128x64_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad128x64_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad128x64_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad128x64)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x128_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad64x128_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x128_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad64x128)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x8_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad64x8_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad64x8_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad64x8)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x64_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad8x64_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad8x64_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad8x64)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x4_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad32x4_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad32x4_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad32x4)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x32_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad4x32_ssse3(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad4x32_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad4x32)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad128x256_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad128x256_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad128x256)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad256x128_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad256x128_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad256x128)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_masked_sad256x256_c(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_highbd_masked_sad256x256_avx2(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_masked_sad256x256)(const uint16_t *src8, int src_stride, const uint16_t *ref8, int ref_stride, const uint16_t *second_pred8, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_highbd_8_masked_sub_pixel_variance64x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance64x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance64x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance16x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance16x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance16x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance32x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance32x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance32x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance8x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance8x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance8x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance16x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance16x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance16x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance4x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance4x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance4x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance32x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance32x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance32x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance16x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance16x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance16x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance64x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance64x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance64x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance32x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance32x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance32x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance32x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance32x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance32x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance64x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance64x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance64x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance16x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance16x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance16x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance16x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance16x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance16x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance8x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance8x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance8x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance8x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance8x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance8x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance8x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance8x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance8x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance4x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance4x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance4x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance4x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance4x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance4x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance128x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance128x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance128x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance128x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance128x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance128x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance64x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance64x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance64x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance64x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance64x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance64x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance8x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance8x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance8x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance32x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance32x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance32x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance4x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance4x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance4x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance128x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance128x256_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance128x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance256x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance256x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance256x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_8_masked_sub_pixel_variance256x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_8_masked_sub_pixel_variance256x256_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_8_masked_sub_pixel_variance256x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance64x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance64x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance64x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance16x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance16x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance16x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance32x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance32x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance32x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance8x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance8x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance8x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance16x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance16x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance16x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance4x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance4x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance4x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance32x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance32x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance32x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance16x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance16x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance16x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance64x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance64x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance64x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance32x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance32x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance32x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance32x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance32x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance32x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance64x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance64x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance64x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance16x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance16x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance16x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance16x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance16x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance16x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance8x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance8x16_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance8x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance8x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance8x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance8x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance8x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance8x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance8x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance4x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance4x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance4x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance4x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance4x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance4x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance128x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance128x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance128x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance128x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance128x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance128x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance64x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance64x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance64x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance64x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance64x8_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance64x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance8x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance8x64_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance8x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance32x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance32x4_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance32x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance4x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance4x32_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance4x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance128x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance128x256_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance128x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance256x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance256x128_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance256x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_10_masked_sub_pixel_variance256x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_highbd_10_masked_sub_pixel_variance256x256_ssse3(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_highbd_10_masked_sub_pixel_variance256x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
void avm_highbd_comp_mask_pred_c(uint16_t *comp_pred, const uint16_t *pred8, int width, int height, const uint16_t *ref8, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
#ifdef ARCH_X86_64
void avm_highbd_comp_mask_pred_sse2(uint16_t *comp_pred, const uint16_t *pred8, int width, int height, const uint16_t *ref8, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
void avm_highbd_comp_mask_pred_avx2(uint16_t *comp_pred, const uint16_t *pred8, int width, int height, const uint16_t *ref8, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
#endif
RTCD_EXTERN void (*avm_highbd_comp_mask_pred)(uint16_t *comp_pred, const uint16_t *pred8, int width, int height, const uint16_t *ref8, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);

// The 8-bit masked SAD and masked sub-pixel variance kernels of the 8-bit motion search
unsigned int avm_masked_sad64x16_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad64x16_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x16_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad64x16)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x64_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad16x64_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x64_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad16x64)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x8_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad32x8_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x8_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad32x8)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x32_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad8x32_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x32_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad8x32)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x4_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad16x4_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x4_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad16x4)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x16_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad4x16_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x16_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad4x16)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x16_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad32x16_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x16_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad32x16)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x32_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad16x32_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x32_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad16x32)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x32_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad64x32_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x32_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad64x32)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x64_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad32x64_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x64_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad32x64)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x32_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad32x32_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x32_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad32x32)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x64_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad64x64_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x64_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad64x64)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x16_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad16x16_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x16_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad16x16)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x8_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad16x8_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad16x8_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad16x8)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x16_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad8x16_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x16_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad8x16)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x8_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad8x8_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x8_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad8x8)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x4_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad8x4_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x4_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad8x4)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x8_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad4x8_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x8_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad4x8)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x4_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad4x4_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x4_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad4x4)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad128x128_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad128x128_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad128x128_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad128x128)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad128x64_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad128x64_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad128x64_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad128x64)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x128_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad64x128_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x128_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad64x128)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x8_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad64x8_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad64x8_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad64x8)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x64_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad8x64_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad8x64_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad8x64)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x4_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad32x4_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad32x4_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad32x4)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x32_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad4x32_ssse3(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad4x32_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad4x32)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad128x256_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad128x256_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad128x256)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad256x128_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad256x128_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad256x128)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sad256x256_c(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#ifdef ARCH_X86_64
unsigned int avm_masked_sad256x256_avx2(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sad256x256)(const uint8_t *src, int src_stride, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask);
unsigned int avm_masked_sub_pixel_variance64x16_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance64x16_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance64x16)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance16x64_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance16x64_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance16x64)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance32x8_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance32x8_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance32x8)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance8x32_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance8x32_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance8x32)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance16x4_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance16x4_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance16x4)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance4x16_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance4x16_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance4x16)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance32x16_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance32x16_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance32x16)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance16x32_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance16x32_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance16x32)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance64x32_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance64x32_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance64x32)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance32x64_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance32x64_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance32x64)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance32x32_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance32x32_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance32x32)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance64x64_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance64x64_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance64x64)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance16x16_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance16x16_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance16x16)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance16x8_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance16x8_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance16x8)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance8x16_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance8x16_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance8x16)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance8x8_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance8x8_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance8x8)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance8x4_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance8x4_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance8x4)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance4x8_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance4x8_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance4x8)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance4x4_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance4x4_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance4x4)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance128x128_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance128x128_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance128x128)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance128x64_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance128x64_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance128x64)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance64x128_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance64x128_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance64x128)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance64x8_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance64x8_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance64x8)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance8x64_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance8x64_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance8x64)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance32x4_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance32x4_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance32x4)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance4x32_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance4x32_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance4x32)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance128x256_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance128x256_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance128x256)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance256x128_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance256x128_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance256x128)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_masked_sub_pixel_variance256x256_c(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#ifdef ARCH_X86_64
unsigned int avm_masked_sub_pixel_variance256x256_ssse3(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif
RTCD_EXTERN unsigned int (*avm_masked_sub_pixel_variance256x256)(const uint8_t *src, int src_stride, int xoffset, int yoffset, const uint8_t *ref, int ref_stride, const uint8_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
void avm_comp_mask_pred_c(uint8_t *comp_pred, const uint8_t *pred, int width, int height, const uint8_t *ref, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
#ifdef ARCH_X86_64
void avm_comp_mask_pred_ssse3(uint8_t *comp_pred, const uint8_t *pred, int width, int height, const uint8_t *ref, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
void avm_comp_mask_pred_avx2(uint8_t *comp_pred, const uint8_t *pred, int width, int height, const uint8_t *ref, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);
#endif
RTCD_EXTERN void (*avm_comp_mask_pred)(uint8_t *comp_pred, const uint8_t *pred, int width, int height, const uint8_t *ref, int ref_stride, const uint8_t *mask, int mask_stride, int invert_mask);

#if 0
unsigned int avm_highbd_12_masked_sub_pixel_variance64x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance64x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance16x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance16x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance32x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance32x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance8x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance8x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance16x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance16x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance4x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance4x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance32x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance32x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance16x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance16x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance64x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance64x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance32x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance32x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance32x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance32x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance64x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance64x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance16x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance16x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance16x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance16x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance8x16_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance8x16)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance8x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance8x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance8x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance8x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance4x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance4x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance4x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance4x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance128x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance128x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance128x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance128x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance64x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance64x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance64x8_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance64x8)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance8x64_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance8x64)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance32x4_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance32x4)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance4x32_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance4x32)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance128x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance128x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance256x128_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance256x128)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
unsigned int avm_highbd_12_masked_sub_pixel_variance256x256_c(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
RTCD_EXTERN unsigned int (*avm_highbd_12_masked_sub_pixel_variance256x256)(const uint16_t *src, int src_stride, int xoffset, int yoffset, const uint16_t *ref, int ref_stride, const uint16_t *second_pred, const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
#endif

/* SAD: not rtcd-dispatched. avm_highbd_sad<W>x<H>_c in avm_dsp/sad.c is a thin per-size call
 * into SVT's sad_16b_kernel, which does its own rtcd dispatch across SSE2/AVX2/AVX512/Neon/SVE,
 * so aliasing the dispatched name to _c costs nothing. AVM's own per-size SAD kernels are
 * vendored but parked (see avm_dsp/sad.c, ASM_SSE2/avm_highbd_sad_sse2.asm and
 * ASM_AVX2/avm_sad_highbd_avx2.c); AVM has no Neon SAD at all, which is why SVT's kernel is the
 * leaf here.
 *
 * 8x8, 8x16, 16x8 and 16x16 are not aliased: TIP already declares dispatched pointers for them in
 * av2_rtcd.h and sets them in common_dsp_rtcd.c. */
unsigned int avm_highbd_sad64x16_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x16_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x16_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x64_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x64_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x8_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x8_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x8_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x32_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x32_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x4_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x4_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x16_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x16_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x16_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x16_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x16_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x32_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad16x32_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x32_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x32_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x32_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x64_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x64_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x64_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x32_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x32_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x32_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x64_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x64_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x64_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x4_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x4_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x8_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x8_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x4_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x4_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x128_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x128_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x64_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x64_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x128_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x128_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x8_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x8_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad64x8_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x64_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad8x64_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x4_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x4_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad32x4_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x32_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad4x32_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x256_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad128x256_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad256x128_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad256x128_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad256x256_c(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);
unsigned int avm_highbd_sad256x256_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *ref_ptr, int ref_stride);

void avm_highbd_sad64x16x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x16x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x16x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x64x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x64x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x64x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x8x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x8x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x8x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x32x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x32x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x32x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x4x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x4x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x4x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x16x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x16x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x16x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x16x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x16x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x32x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x32x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x32x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x32x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x32x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x32x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x64x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x64x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x64x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x32x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x32x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x32x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x64x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x64x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x64x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x16x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x16x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x16x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x8x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x8x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad16x8x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x16x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x16x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x16x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x8x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x8x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x8x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x4x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x4x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x4x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x8x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x8x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x4x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x4x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x128x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x128x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x64x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x64x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x128x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x128x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x8x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x8x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad64x8x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x64x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x64x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad8x64x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x4x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x4x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad32x4x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x32x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad4x32x4d_sse2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x256x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad128x256x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad256x128x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad256x128x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad256x256x4d_c(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
void avm_highbd_sad256x256x4d_avx2(const uint16_t *src_ptr, int src_stride, const uint16_t *const ref_ptr[], int ref_stride, uint32_t *sad_array);
// clang-format on

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_CONFIG_AVM_DSP_RTCD_H_
