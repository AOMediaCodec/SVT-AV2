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

#include <stdbool.h>
#include "avm_dsp/txfm_common.h"
#include "common_dsp_rtcd.h"
#include "av2/common/av2_common_int.h"
#include "av2/common/blockd.h"
#include "av2/common/convolve2.h"
#include "av2/common/filter.h"

struct WienernsGatherTaps;

#ifdef __cplusplus
extern "C" {
#endif

uint32_t    avm_highbd_8_mse16x16_sse2(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                       uint32_t* sse);
RTCD_EXTERN uint32_t (*avm_highbd_8_mse16x16)(const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride,
                                              uint32_t* sse);

void av2_wienerns_stats_batch_c(int64_t* A, const int16_t* feat, int feat_stride, int n, int dim);
void av2_wienerns_stats_batch_sse4_1(int64_t* A, const int16_t* feat, int feat_stride, int n, int dim);
void av2_wienerns_stats_batch_avx2(int64_t* A, const int16_t* feat, int feat_stride, int n, int dim);
RTCD_EXTERN void (*av2_wienerns_stats_batch)(int64_t* A, const int16_t* feat, int feat_stride, int n, int dim);

void av2_wienerns_gather_features_1x16_c(int16_t* feat, int feat_stride, const uint16_t* dgd, const uint16_t* luma,
                                         const struct WienernsGatherTaps* taps);
void av2_wienerns_gather_features_1x16_avx2(int16_t* feat, int feat_stride, const uint16_t* dgd, const uint16_t* luma,
                                            const struct WienernsGatherTaps* taps);
RTCD_EXTERN void (*av2_wienerns_gather_features_1x16)(int16_t* feat, int feat_stride, const uint16_t* dgd,
                                                      const uint16_t* luma, const struct WienernsGatherTaps* taps);

// Data-driven intra prediction (DIP)
void av2_dip_matrix_multiplication_c(const uint16_t* A, const uint16_t* B, uint16_t* C, int bd);
void av2_dip_matrix_multiplication_avx2(const uint16_t* A, const uint16_t* B, uint16_t* C, int bd);
void av2_dip_matrix_multiplication_avx512(const uint16_t* A, const uint16_t* B, uint16_t* C, int bd);
RTCD_EXTERN void (*av2_dip_matrix_multiplication)(const uint16_t* A, const uint16_t* B, uint16_t* C, int bd);

void resample_output_c(uint16_t* dst, int dst_stride, const uint16_t* above_row, const uint16_t* left_col,
                       uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
void resample_output_avx2(uint16_t* dst, int dst_stride, const uint16_t* above_row, const uint16_t* left_col,
                          uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
void resample_output_avx512(uint16_t* dst, int dst_stride, const uint16_t* above_row, const uint16_t* left_col,
                            uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
RTCD_EXTERN void (*resample_output)(uint16_t* dst, int dst_stride, const uint16_t* above_row, const uint16_t* left_col,
                                    uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
void resample_output_lbd_c(uint8_t* dst, int dst_stride, const uint8_t* above_row, const uint8_t* left_col,
                           uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
void resample_output_lbd_avx2(uint8_t* dst, int dst_stride, const uint8_t* above_row, const uint8_t* left_col,
                              uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);
RTCD_EXTERN void (*resample_output_lbd)(uint8_t* dst, int dst_stride, const uint8_t* above_row, const uint8_t* left_col,
                                        uint16_t* ml_output, int bw_log2, int bh_log2, int transpose);

void av2_build_compound_diffwtd_mask_highbd_c(uint8_t* mask, DIFFWTD_MASK_TYPE mask_type, const uint16_t* src0,
                                              int src0_stride, const uint16_t* src1, int src1_stride, int h, int w,
                                              int bd);
#define av2_build_compound_diffwtd_mask_highbd av2_build_compound_diffwtd_mask_highbd_c

void av2_highbd_convolve_2d_scale_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x,
                                    const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                    const int x_step_qn, const int subpel_y_qn, const int y_step_qn,
                                    ConvolveParams* conv_params, int bd);
#define av2_highbd_convolve_2d_scale av2_highbd_convolve_2d_scale_c

void av2_fwd_cross_chroma_tx_block_c(tran_low_t* coeff_c1, tran_low_t* coeff_c2, TX_SIZE tx_size, CctxType cctx_type,
                                     int bd);
void av2_fwd_cross_chroma_tx_block_avx2(tran_low_t* coeff_c1, tran_low_t* coeff_c2, TX_SIZE tx_size, CctxType cctx_type,
                                        int bd);
RTCD_EXTERN void (*av2_fwd_cross_chroma_tx_block)(tran_low_t* coeff_c1, tran_low_t* coeff_c2, TX_SIZE tx_size,
                                                  CctxType cctx_type, int bd);

void av2_inv_cross_chroma_tx_block_c(tran_low_t* dqcoeff_c1, tran_low_t* dqcoeff_c2, TX_SIZE tx_size,
                                     CctxType cctx_type, const int bd);
void av2_inv_cross_chroma_tx_block_avx2(tran_low_t* dqcoeff_c1, tran_low_t* dqcoeff_c2, TX_SIZE tx_size,
                                        CctxType cctx_type, const int bd);
RTCD_EXTERN void (*av2_inv_cross_chroma_tx_block)(tran_low_t* dqcoeff_c1, tran_low_t* dqcoeff_c2, TX_SIZE tx_size,
                                                  CctxType cctx_type, const int bd);

int64_t av2_highbd_block_error_c(const tran_low_t* coeff, const tran_low_t* dqcoeff, intptr_t block_size, int64_t* ssz,
                                 int bd);
int64_t     av2_highbd_block_error_sse2(const tran_low_t* coeff, const tran_low_t* dqcoeff, intptr_t block_size,
                                        int64_t* ssz, int bd);
int64_t     av2_highbd_block_error_avx2(const tran_low_t* coeff, const tran_low_t* dqcoeff, intptr_t block_size,
                                        int64_t* ssz, int bd);
RTCD_EXTERN int64_t (*av2_highbd_block_error)(const tran_low_t* coeff, const tran_low_t* dqcoeff, intptr_t block_size,
                                              int64_t* ssz, int bd);

uint64_t av2_tx_cache_hash_c(const int16_t* residual, int stride, int tx_w, int tx_h, int qindex, int txb_skip_ctx,
                             int dc_sign_ctx);
uint64_t av2_tx_cache_hash_sse4_2(const int16_t* residual, int stride, int tx_w, int tx_h, int qindex, int txb_skip_ctx,
                                  int dc_sign_ctx);
RTCD_EXTERN uint64_t (*av2_tx_cache_hash)(const int16_t* residual, int stride, int tx_w, int tx_h, int qindex,
                                          int txb_skip_ctx, int dc_sign_ctx);

void av2_build_compound_diffwtd_mask_d16_c(uint8_t* mask, DIFFWTD_MASK_TYPE mask_type, const CONV_BUF_TYPE* src0,
                                           int src0_stride, const CONV_BUF_TYPE* src1, int src1_stride, int h, int w,
                                           ConvolveParams* conv_params, int bd);
void av2_build_compound_diffwtd_mask_d16_sse4_1(uint8_t* mask, DIFFWTD_MASK_TYPE mask_type, const CONV_BUF_TYPE* src0,
                                                int src0_stride, const CONV_BUF_TYPE* src1, int src1_stride, int h,
                                                int w, ConvolveParams* conv_params, int bd);
void av2_build_compound_diffwtd_mask_d16_avx2(uint8_t* mask, DIFFWTD_MASK_TYPE mask_type, const CONV_BUF_TYPE* src0,
                                              int src0_stride, const CONV_BUF_TYPE* src1, int src1_stride, int h, int w,
                                              ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_build_compound_diffwtd_mask_d16)(uint8_t* mask, DIFFWTD_MASK_TYPE mask_type,
                                                        const CONV_BUF_TYPE* src0, int src0_stride,
                                                        const CONV_BUF_TYPE* src1, int src1_stride, int h, int w,
                                                        ConvolveParams* conv_params, int bd);

void av2_highbd_convolve_2d_sr_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                 const InterpFilterParams* filter_params_x, const InterpFilterParams* filter_params_y,
                                 const int subpel_x_qn, const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_2d_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x,
                                    const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                    const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_2d_sr_ssse3(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_2d_sr_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x,
                                    const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                    const int subpel_y_qn, ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_convolve_2d_sr)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                              int h, const InterpFilterParams* filter_params_x,
                                              const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                              const int subpel_y_qn, ConvolveParams* conv_params, int bd);

void av2_highbd_cwp_convolve_2d_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                  const InterpFilterParams* filter_params_x, const InterpFilterParams* filter_params_y,
                                  const int subpel_x_qn, const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                       const InterpFilterParams* filter_params_x,
                                       const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                       const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_sve2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_cwp_convolve_2d)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                               int w, int h, const InterpFilterParams* filter_params_x,
                                               const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                               const int subpel_y_qn, ConvolveParams* conv_params, int bd);

void av2_highbd_cwp_convolve_2d_copy_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                       ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_copy_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                            int h, ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_2d_copy_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                          int h, ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_cwp_convolve_2d_copy)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                    int w, int h, ConvolveParams* conv_params, int bd);

void av2_highbd_cwp_convolve_x_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                 const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                 ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_x_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                      const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                      ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_x_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                    ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_x_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                    ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_x_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                   ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_cwp_convolve_x)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                              int h, const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                              ConvolveParams* conv_params, int bd);

void av2_highbd_cwp_convolve_y_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                 const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                 ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_y_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                      const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                      ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_y_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                    ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_y_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                    ConvolveParams* conv_params, int bd);
void av2_highbd_cwp_convolve_y_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                   ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_cwp_convolve_y)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                              int h, const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                              ConvolveParams* conv_params, int bd);

void av2_make_bawp_block_c(uint16_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift, int bw, int bh,
                           int bd);
void av2_make_bawp_block_avx2(uint16_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift, int bw, int bh,
                              int bd);
RTCD_EXTERN void (*av2_make_bawp_block)(uint16_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift, int bw,
                                        int bh, int bd);
void av2_make_bawp_block_lbd_c(uint8_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift, int bw, int bh);
void av2_make_bawp_block_lbd_avx2(uint8_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift, int bw, int bh);
RTCD_EXTERN void (*av2_make_bawp_block_lbd)(uint8_t* dst, int dst_stride, int16_t alpha, int32_t beta, int shift,
                                            int bw, int bh);

void av2_highbd_convolve_x_sr_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_x_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                   ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_x_sr_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                  const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                  ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_x_sr_ssse3(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                    ConvolveParams* conv_params, int bd);
void av2_highbd_convolve_x_sr_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                   ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_convolve_x_sr)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                             int h, const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                             ConvolveParams* conv_params, int bd);

void av2_highbd_convolve_y_sr_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
void av2_highbd_convolve_y_sr_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
void av2_highbd_convolve_y_sr_ssse3(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
void av2_highbd_convolve_y_sr_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
RTCD_EXTERN void (*av2_highbd_convolve_y_sr)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                             int h, const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                             int bd);

void avm_highbd_convolve8_horiz_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                  const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4, int w,
                                  int h, int bd);
void avm_highbd_convolve8_horiz_avx2(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                     const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                     int w, int h, int bd);
void avm_highbd_convolve8_horiz_avx512(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                       const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                       int w, int h, int bd);
RTCD_EXTERN void (*avm_highbd_convolve8_horiz)(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                               ptrdiff_t dst_stride, const int16_t* filter_x, int x_step_q4,
                                               const int16_t* filter_y, int y_step_q4, int w, int h, int bd);

void avm_highbd_convolve8_vert_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                 const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4, int w,
                                 int h, int bd);
void avm_highbd_convolve8_vert_avx2(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                    const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                    int w, int h, int bd);
void avm_highbd_convolve8_vert_avx512(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                      const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                      int w, int h, int bd);
RTCD_EXTERN void (*avm_highbd_convolve8_vert)(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                              ptrdiff_t dst_stride, const int16_t* filter_x, int x_step_q4,
                                              const int16_t* filter_y, int y_step_q4, int w, int h, int bd);

void avm_highbd_convolve_copy_c(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride, int w,
                                int h);
void avm_highbd_convolve_copy_sse2(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                   int w, int h);
void avm_highbd_convolve_copy_avx2(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                   int w, int h);
RTCD_EXTERN void (*avm_highbd_convolve_copy)(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                             ptrdiff_t dst_stride, int w, int h);

void avm_highbd_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                 const struct mv* const mv, uint16_t* comp_pred, int width, int height, int subpel_x_q3,
                                 int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd, int subpel_search,
                                 int is_scaled_ref);
void avm_highbd_upsampled_pred_sse2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                    const struct mv* const mv, uint16_t* comp_pred, int width, int height,
                                    int subpel_x_q3, int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd,
                                    int subpel_search, int is_scaled_ref);
RTCD_EXTERN void (*avm_highbd_upsampled_pred)(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                              int mi_col, const struct mv* const mv, uint16_t* comp_pred, int width,
                                              int height, int subpel_x_q3, int subpel_y_q3, const uint16_t* ref,
                                              int ref_stride, int bd, int subpel_search, int is_scaled_ref);
// 8-bit version of avm_highbd_upsampled_pred(), with the same samples at bd = 8
void avm_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                          const struct mv* const mv, uint8_t* comp_pred, int width, int height, int subpel_x_q3,
                          int subpel_y_q3, const uint8_t* ref, int ref_stride, int bd, int subpel_search,
                          int is_scaled_ref);
void avm_upsampled_pred_sse2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                             const struct mv* const mv, uint8_t* comp_pred, int width, int height, int subpel_x_q3,
                             int subpel_y_q3, const uint8_t* ref, int ref_stride, int bd, int subpel_search,
                             int is_scaled_ref);
RTCD_EXTERN void (*avm_upsampled_pred)(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                       const struct mv* const mv, uint8_t* comp_pred, int width, int height,
                                       int subpel_x_q3, int subpel_y_q3, const uint8_t* ref, int ref_stride, int bd,
                                       int subpel_search, int is_scaled_ref);

void avm_highbd_blend_a64_d16_mask_c(uint16_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                     uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                     const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw, int subh,
                                     ConvolveParams* conv_params, const int bd);
void avm_highbd_blend_a64_d16_mask_sse4_1(uint16_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                          uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                          const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw, int subh,
                                          ConvolveParams* conv_params, const int bd);
void avm_highbd_blend_a64_d16_mask_avx2(uint16_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                        uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                        const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw, int subh,
                                        ConvolveParams* conv_params, const int bd);
RTCD_EXTERN void (*avm_highbd_blend_a64_d16_mask)(uint16_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0,
                                                  uint32_t src0_stride, const CONV_BUF_TYPE* src1, uint32_t src1_stride,
                                                  const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw,
                                                  int subh, ConvolveParams* conv_params, const int bd);
// 8-bit version of avm_highbd_blend_a64_d16_mask(), with the same samples at bd = 8 (svt_aom_lowbd_blend_a64_d16_mask)
void avm_blend_a64_d16_mask_lbd(uint8_t* dst, uint32_t dst_stride, const CONV_BUF_TYPE* src0, uint32_t src0_stride,
                                const CONV_BUF_TYPE* src1, uint32_t src1_stride, const uint8_t* mask,
                                uint32_t mask_stride, int w, int h, int subw, int subh, ConvolveParams* conv_params);

void avm_highbd_blend_a64_mask_c(uint16_t* dst, uint32_t dst_stride, const uint16_t* src0, uint32_t src0_stride,
                                 const uint16_t* src1, uint32_t src1_stride, const uint8_t* mask, uint32_t mask_stride,
                                 int w, int h, int subw, int subh, int bd);
void avm_highbd_blend_a64_mask_sse4_1(uint16_t* dst, uint32_t dst_stride, const uint16_t* src0, uint32_t src0_stride,
                                      const uint16_t* src1, uint32_t src1_stride, const uint8_t* mask,
                                      uint32_t mask_stride, int w, int h, int subw, int subh, int bd);
RTCD_EXTERN void (*avm_highbd_blend_a64_mask)(uint16_t* dst, uint32_t dst_stride, const uint16_t* src0,
                                              uint32_t src0_stride, const uint16_t* src1, uint32_t src1_stride,
                                              const uint8_t* mask, uint32_t mask_stride, int w, int h, int subw,
                                              int subh, int bd);

// 8-bit version of avm_highbd_blend_a64_mask(), with the same samples at bd = 8
void avm_blend_a64_mask_lbd_c(uint8_t* dst, uint32_t dst_stride, const uint8_t* src0, uint32_t src0_stride,
                              const uint8_t* src1, uint32_t src1_stride, const uint8_t* mask, uint32_t mask_stride,
                              int w, int h, int subw, int subh);
void avm_blend_a64_mask_lbd_sse4_1(uint8_t* dst, uint32_t dst_stride, const uint8_t* src0, uint32_t src0_stride,
                                   const uint8_t* src1, uint32_t src1_stride, const uint8_t* mask, uint32_t mask_stride,
                                   int w, int h, int subw, int subh);
RTCD_EXTERN void (*avm_blend_a64_mask_lbd)(uint8_t* dst, uint32_t dst_stride, const uint8_t* src0, uint32_t src0_stride,
                                           const uint8_t* src1, uint32_t src1_stride, const uint8_t* mask,
                                           uint32_t mask_stride, int w, int h, int subw, int subh);

void avm_highbd_cwp_upsampled_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                const struct mv* const mv, uint16_t* comp_pred, const uint16_t* pred, int width,
                                int height, int subpel_x_q3, int subpel_y_q3, const uint16_t* ref, int ref_stride,
                                int bd, const struct cwp_params* cwp_param, int subpel_search, int is_scaled_ref);
void avm_highbd_comp_avg_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                          int mi_col, const struct mv* const mv, uint16_t* comp_pred,
                                          const uint16_t* pred, int width, int height, int subpel_x_q3, int subpel_y_q3,
                                          const uint16_t* ref, int ref_stride, int bd, int subpel_search,
                                          int is_scaled_ref);
void avm_highbd_comp_avg_upsampled_pred_sse2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                             int mi_col, const struct mv* const mv, uint16_t* comp_pred,
                                             const uint16_t* pred, int width, int height, int subpel_x_q3,
                                             int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd,
                                             int subpel_search, int is_scaled_ref);
void avm_highbd_comp_avg_upsampled_pred_avx2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                             int mi_col, const struct mv* const mv, uint16_t* comp_pred,
                                             const uint16_t* pred, int width, int height, int subpel_x_q3,
                                             int subpel_y_q3, const uint16_t* ref, int ref_stride, int bd,
                                             int subpel_search, int is_scaled_ref);
RTCD_EXTERN void (*avm_highbd_comp_avg_upsampled_pred)(struct macroblockd* xd, const struct AV2Common* const cm,
                                                       int mi_row, int mi_col, const struct mv* const mv,
                                                       uint16_t* comp_pred, const uint16_t* pred, int width, int height,
                                                       int subpel_x_q3, int subpel_y_q3, const uint16_t* ref,
                                                       int ref_stride, int bd, int subpel_search, int is_scaled_ref);

void avm_highbd_comp_mask_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                           int mi_col, const struct mv* const mv, uint16_t* comp_pred,
                                           const uint16_t* pred, int width, int height, int subpel_x_q3,
                                           int subpel_y_q3, const uint16_t* ref, int ref_stride, const uint8_t* mask,
                                           int mask_stride, int invert_mask, int bd, int subpel_search,
                                           int is_scaled_ref);
#define avm_highbd_comp_mask_upsampled_pred avm_highbd_comp_mask_upsampled_pred_c

// 8-bit versions of avm_highbd_comp_avg_upsampled_pred() and avm_highbd_comp_mask_upsampled_pred(), with the same
// samples at bd = 8
void avm_comp_avg_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                   const struct mv* const mv, uint8_t* comp_pred, const uint8_t* pred, int width,
                                   int height, int subpel_x_q3, int subpel_y_q3, const uint8_t* ref, int ref_stride,
                                   int bd, int subpel_search, int is_scaled_ref);
void avm_comp_avg_upsampled_pred_sse2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                      const struct mv* const mv, uint8_t* comp_pred, const uint8_t* pred, int width,
                                      int height, int subpel_x_q3, int subpel_y_q3, const uint8_t* ref, int ref_stride,
                                      int bd, int subpel_search, int is_scaled_ref);
void avm_comp_avg_upsampled_pred_avx2(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                      const struct mv* const mv, uint8_t* comp_pred, const uint8_t* pred, int width,
                                      int height, int subpel_x_q3, int subpel_y_q3, const uint8_t* ref, int ref_stride,
                                      int bd, int subpel_search, int is_scaled_ref);
RTCD_EXTERN void (*avm_comp_avg_upsampled_pred)(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row,
                                                int mi_col, const struct mv* const mv, uint8_t* comp_pred,
                                                const uint8_t* pred, int width, int height, int subpel_x_q3,
                                                int subpel_y_q3, const uint8_t* ref, int ref_stride, int bd,
                                                int subpel_search, int is_scaled_ref);

void avm_comp_mask_upsampled_pred_c(struct macroblockd* xd, const struct AV2Common* const cm, int mi_row, int mi_col,
                                    const struct mv* const mv, uint8_t* comp_pred, const uint8_t* pred, int width,
                                    int height, int subpel_x_q3, int subpel_y_q3, const uint8_t* ref, int ref_stride,
                                    const uint8_t* mask, int mask_stride, int invert_mask, int bd, int subpel_search,
                                    int is_scaled_ref);
#define avm_comp_mask_upsampled_pred avm_comp_mask_upsampled_pred_c

unsigned int avm_highbd_sad8x8_sse2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x8)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                              int ref_stride);

unsigned int avm_highbd_sad8x16_sse2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x16)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);

unsigned int avm_highbd_sad16x8_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x8)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);

unsigned int avm_highbd_sad16x16_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x16)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad32x32)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x4)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x32)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x64)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad32x4)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad32x8)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad32x16)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad32x64)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x4)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                              int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x32)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x64)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad4x4)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                              int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad4x8)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                              int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad4x16)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad4x32)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad64x8)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                               int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad64x16)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad64x32)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad64x64)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad64x128)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                 int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad128x64)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                 int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad128x128)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad128x256)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad256x128)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad256x256)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);
RTCD_EXTERN void (*avm_highbd_sad16x4x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad16x8x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad16x16x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad16x32x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad16x64x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad32x4x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad32x8x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad32x16x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad32x32x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad32x64x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad64x8x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad64x16x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad64x32x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad64x64x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                           int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad64x128x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                            int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad8x4x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                         int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad8x8x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                         int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad8x16x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad8x32x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad8x64x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad128x64x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                            int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad128x128x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                             int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad128x256x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                             int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad256x128x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                             int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad256x256x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                             int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad4x4x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                         int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad4x8x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                         int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad4x16x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
RTCD_EXTERN void (*avm_highbd_sad4x32x4d)(const uint16_t* src_ptr, int src_stride, const uint16_t* const ref_ptr[],
                                          int ref_stride, uint32_t* sad_array);
uint32_t    av2_get_crc32c_value_c(void* crc_calculator, uint8_t* p, size_t len);
uint32_t    av2_get_crc32c_value_sse4_2(void* crc_calculator, uint8_t* p, size_t len);
RTCD_EXTERN uint32_t (*av2_get_crc32c_value)(void* crc_calculator, uint8_t* p, size_t len);
uint32_t    av2_get_crc32c_rev_value_c(void* crc_calculator, uint8_t* p, size_t len);
uint32_t    av2_get_crc32c_rev_value_sse4_2(void* crc_calculator, uint8_t* p, size_t len);
RTCD_EXTERN uint32_t (*av2_get_crc32c_rev_value)(void* crc_calculator, uint8_t* p, size_t len);

unsigned int avm_highbd_sad12x12_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad12x12)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);

unsigned int avm_highbd_sad20x12_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad20x12)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);

unsigned int avm_highbd_sad12x20_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad12x20)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);

unsigned int avm_highbd_sad20x20_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr, int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad20x20)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                int ref_stride);

unsigned int avm_highbd_sad8x8_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                       int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x8_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                 int ref_stride);

unsigned int avm_highbd_sad16x8_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                        int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x8_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);

unsigned int avm_highbd_sad8x16_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                        int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad8x16_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                  int ref_stride);

unsigned int avm_highbd_sad16x16_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                         int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad16x16_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                   int ref_stride);

unsigned int avm_highbd_sad12x12_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                         int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad12x12_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                   int ref_stride);

unsigned int avm_highbd_sad20x12_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                         int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad20x12_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                   int ref_stride);

unsigned int avm_highbd_sad12x20_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                         int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad12x20_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                   int ref_stride);

unsigned int avm_highbd_sad20x20_ds_avx2(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                         int ref_stride);
RTCD_EXTERN unsigned int (*avm_highbd_sad20x20_ds)(const uint16_t* src_ptr, int src_stride, const uint16_t* ref_ptr,
                                                   int ref_stride);
// 8-bit version of the avm_highbd_sad<W>x<H>_ds() kernels (the refinemv search SAD, every other row)
unsigned int avm_sad_ds_lbd_c(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width, int height);
unsigned int avm_sad_ds_lbd_avx2(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width, int height);
RTCD_EXTERN unsigned int (*avm_sad_ds_lbd)(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width,
                                           int height);
void avm_refinemv_sad24_lbd_c(const uint8_t* ref0, const uint8_t* ref1, int stride, int width, int height,
                              uint32_t* sad);
void avm_refinemv_sad24_lbd_avx2(const uint8_t* ref0, const uint8_t* ref1, int stride, int width, int height,
                                 uint32_t* sad);
RTCD_EXTERN void (*avm_refinemv_sad24_lbd)(const uint8_t* ref0, const uint8_t* ref1, int stride, int width, int height,
                                           uint32_t* sad);
void avm_refinemv_sad24_highbd_c(const uint16_t* ref0, const uint16_t* ref1, int stride, int width, int height,
                                 uint32_t* sad);
void avm_refinemv_sad24_highbd_avx2(const uint16_t* ref0, const uint16_t* ref1, int stride, int width, int height,
                                    uint32_t* sad);
RTCD_EXTERN void (*avm_refinemv_sad24_highbd)(const uint16_t* ref0, const uint16_t* ref1, int stride, int width,
                                              int height, uint32_t* sad);

uint64_t    avm_sum_squares_2d_i16_sse2(const int16_t* src, int src_stride, int width, int height);
uint64_t    avm_sum_squares_2d_i16_avx2(const int16_t* src, int src_stride, int width, int height);
RTCD_EXTERN uint64_t (*avm_sum_squares_2d_i16)(const int16_t* src, int src_stride, int width, int height);

uint64_t    avm_sum_squares_i32_avx2(const int32_t* src, int32_t n);
RTCD_EXTERN uint64_t (*avm_sum_squares_i32)(const int32_t* src, int32_t n);

uint64_t    avm_sum_sse_2d_i16_sse2(const int16_t* src, int src_stride, int width, int height, int* sum);
uint64_t    avm_sum_sse_2d_i16_avx2(const int16_t* src, int src_stride, int width, int height, int* sum);
RTCD_EXTERN uint64_t (*avm_sum_sse_2d_i16)(const int16_t* src, int src_stride, int width, int height, int* sum);

void avm_highbd_quantize_b_c(int use_tcq_deadzone_boost, const tran_low_t* coeff_ptr, intptr_t n_coeffs,
                             const int32_t* zbin_ptr, const int32_t* round_ptr, const int32_t* quant_ptr,
                             const int32_t* quant_shift_ptr, tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr,
                             const int32_t* dequant_ptr, uint16_t* eob_ptr, const int16_t* scan, const int16_t* iscan,
                             const int log_scale);
void avm_highbd_quantize_b_sse2(int use_tcq_deadzone_boost, const tran_low_t* coeff_ptr, intptr_t n_coeffs,
                                const int32_t* zbin_ptr, const int32_t* round_ptr, const int32_t* quant_ptr,
                                const int32_t* quant_shift_ptr, tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr,
                                const int32_t* dequant_ptr, uint16_t* eob_ptr, const int16_t* scan,
                                const int16_t* iscan, const int log_scale);
void avm_highbd_quantize_b_avx2(int use_tcq_deadzone_boost, const tran_low_t* coeff_ptr, intptr_t n_coeffs,
                                const int32_t* zbin_ptr, const int32_t* round_ptr, const int32_t* quant_ptr,
                                const int32_t* quant_shift_ptr, tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr,
                                const int32_t* dequant_ptr, uint16_t* eob_ptr, const int16_t* scan,
                                const int16_t* iscan, const int log_scale);
RTCD_EXTERN void (*avm_highbd_quantize_b)(int use_tcq_deadzone_boost, const tran_low_t* coeff_ptr, intptr_t n_coeffs,
                                          const int32_t* zbin_ptr, const int32_t* round_ptr, const int32_t* quant_ptr,
                                          const int32_t* quant_shift_ptr, tran_low_t* qcoeff_ptr,
                                          tran_low_t* dqcoeff_ptr, const int32_t* dequant_ptr, uint16_t* eob_ptr,
                                          const int16_t* scan, const int16_t* iscan, const int log_scale);

void refinemv_highbd_pad_mc_border_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int x0, int y0,
                                     int b_w, int b_h, const ReferenceArea* ref_area);
void refinemv_highbd_pad_mc_border_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int x0,
                                        int y0, int b_w, int b_h, const ReferenceArea* ref_area);
RTCD_EXTERN void (*refinemv_highbd_pad_mc_border)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                  int x0, int y0, int b_w, int b_h, const ReferenceArea* ref_area);

void refinemv_pad_mc_border_lbd_c(const uint8_t* src, int src_stride, uint8_t* dst, int dst_stride, int x0, int y0,
                                  int b_w, int b_h, const ReferenceArea* ref_area);
void refinemv_pad_mc_border_lbd_avx2(const uint8_t* src, int src_stride, uint8_t* dst, int dst_stride, int x0, int y0,
                                     int b_w, int b_h, const ReferenceArea* ref_area);
RTCD_EXTERN void (*refinemv_pad_mc_border_lbd)(const uint8_t* src, int src_stride, uint8_t* dst, int dst_stride, int x0,
                                               int y0, int b_w, int b_h, const ReferenceArea* ref_area);

void av2_bicubic_grad_interpolation_highbd_c(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                             const int stride, const int blk_width, const int blk_height);
void av2_bicubic_grad_interpolation_highbd_sse4_1(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                  const int stride, const int blk_width, const int blk_height);
void av2_bicubic_grad_interpolation_highbd_avx2(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                const int stride, const int blk_width, const int blk_height);
void av2_bicubic_grad_interpolation_highbd_avx512(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                  const int stride, const int blk_width, const int blk_height);
RTCD_EXTERN void (*av2_bicubic_grad_interpolation_highbd)(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                          const int stride, const int blk_width, const int blk_height);

int av2_opfl_mv_refinement_nxn_c(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy, int gstride,
                                 int bw, int bh, int n, int d0, int d1, int grad_prec_bits, int mv_prec_bits, int mi_x,
                                 int mi_y, int mi_cols, int mi_rows, int is_decode, int* vx0, int* vy0, int* vx1,
                                 int* vy1);
int av2_opfl_mv_refinement_nxn_sse4_1(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                      int gstride, int bw, int bh, int n, int d0, int d1, int grad_prec_bits,
                                      int mv_prec_bits, int mi_x, int mi_y, int mi_cols, int mi_rows, int is_decode,
                                      int* vx0, int* vy0, int* vx1, int* vy1);
int av2_opfl_mv_refinement_nxn_avx2(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                    int gstride, int bw, int bh, int n, int d0, int d1, int grad_prec_bits,
                                    int mv_prec_bits, int mi_x, int mi_y, int mi_cols, int mi_rows, int is_decode,
                                    int* vx0, int* vy0, int* vx1, int* vy1);
int av2_opfl_mv_refinement_nxn_avx512(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                      int gstride, int bw, int bh, int n, int d0, int d1, int grad_prec_bits,
                                      int mv_prec_bits, int mi_x, int mi_y, int mi_cols, int mi_rows, int is_decode,
                                      int* vx0, int* vy0, int* vx1, int* vy1);
RTCD_EXTERN int (*av2_opfl_mv_refinement_nxn)(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                              int gstride, int bw, int bh, int n, int d0, int d1, int grad_prec_bits,
                                              int mv_prec_bits, int mi_x, int mi_y, int mi_cols, int mi_rows,
                                              int is_decode, int* vx0, int* vy0, int* vx1, int* vy1);

void av2_opfl_mv_refinement_8x8_c(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy, int gstride,
                                  int d0, int d1, int grad_prec_bits, int mv_prec_bits, int* vx0, int* vy0, int* vx1,
                                  int* vy1);
void av2_opfl_mv_refinement_8x8_sse4_1(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                       int gstride, int d0, int d1, int grad_prec_bits, int mv_prec_bits, int* vx0,
                                       int* vy0, int* vx1, int* vy1);
RTCD_EXTERN void (*av2_opfl_mv_refinement_8x8)(const int16_t* pdiff, int pstride, const int16_t* gx, const int16_t* gy,
                                               int gstride, int d0, int d1, int grad_prec_bits, int mv_prec_bits,
                                               int* vx0, int* vy0, int* vx1, int* vy1);

void av2_copy_pred_array_highbd_c(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                  int16_t* dst2, int bw, int bh, int d0, int d1, int bd, int centered);
void av2_copy_pred_array_highbd_sse4_1(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                       int16_t* dst2, int bw, int bh, int d0, int d1, int bd, int centered);
void av2_copy_pred_array_highbd_avx2(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                     int16_t* dst2, int bw, int bh, int d0, int d1, int bd, int centered);
void av2_copy_pred_array_highbd_avx512(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                       int16_t* dst2, int bw, int bh, int d0, int d1, int bd, int centered);
RTCD_EXTERN void (*av2_copy_pred_array_highbd)(const uint16_t* src1, const uint16_t* src2, int src_stride,
                                               int16_t* dst1, int16_t* dst2, int bw, int bh, int d0, int d1, int bd,
                                               int centered);
// 8-bit version of av2_copy_pred_array_highbd(), with the same values at bd = 8
void av2_copy_pred_array_lbd_c(const uint8_t* src1, const uint8_t* src2, int src_stride, int16_t* dst1, int16_t* dst2,
                               int bw, int bh, int d0, int d1, int centered);
void av2_copy_pred_array_lbd_avx2(const uint8_t* src1, const uint8_t* src2, int src_stride, int16_t* dst1,
                                  int16_t* dst2, int bw, int bh, int d0, int d1, int centered);
RTCD_EXTERN void (*av2_copy_pred_array_lbd)(const uint8_t* src1, const uint8_t* src2, int src_stride, int16_t* dst1,
                                            int16_t* dst2, int bw, int bh, int d0, int d1, int centered);

void av2_avg_pooling_pdiff_gradients_c(int16_t* pdiff, const int pstride, int16_t* gx, int16_t* gy, const int gstride,
                                       const int bw, const int bh, const int n);
#define av2_avg_pooling_pdiff_gradients av2_avg_pooling_pdiff_gradients_c

void av2_interp_cubic_rate_dist_c(const double* p1, const double* p2, double x, double rate_dist_f[2]);
void av2_interp_cubic_rate_dist_sse2(const double* p1, const double* p2, double x, double rate_dist_f[2]);
RTCD_EXTERN void (*av2_interp_cubic_rate_dist)(const double* p1, const double* p2, double x, double rate_dist_f[2]);

// CfL function-pointer typedefs (in avm these live in the av2_rtcd_defs.pl
// prologue and land in the generated config/av2_rtcd.h).
typedef void (*av2_cfl_subsample_hbd_fn)(const uint16_t* input, int input_stride, uint16_t* output_q3);
typedef void (*av2_cfl_predict_hbd_fn)(const int16_t* pred_buf_q3, uint16_t* dst, int dst_stride, int alpha_q3, int bd);

av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_c(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_ssse3(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_avx2(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_neon(TX_SIZE tx_size);
RTCD_EXTERN              av2_cfl_subsample_hbd_fn (*av2_cfl_get_luma_subsampling_420_hbd)(TX_SIZE tx_size);

av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_121_c(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_121_avx2(TX_SIZE tx_size);
RTCD_EXTERN              av2_cfl_subsample_hbd_fn (*av2_cfl_get_luma_subsampling_420_hbd_121)(TX_SIZE tx_size);

av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_colocated_c(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_420_hbd_colocated_avx2(TX_SIZE tx_size);
RTCD_EXTERN              av2_cfl_subsample_hbd_fn (*av2_cfl_get_luma_subsampling_420_hbd_colocated)(TX_SIZE tx_size);

av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_422_hbd_c(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_422_hbd_ssse3(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_422_hbd_avx2(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_422_hbd_neon(TX_SIZE tx_size);
RTCD_EXTERN              av2_cfl_subsample_hbd_fn (*av2_cfl_get_luma_subsampling_422_hbd)(TX_SIZE tx_size);

av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_444_hbd_c(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_444_hbd_ssse3(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_444_hbd_avx2(TX_SIZE tx_size);
av2_cfl_subsample_hbd_fn av2_cfl_get_luma_subsampling_444_hbd_neon(TX_SIZE tx_size);
RTCD_EXTERN              av2_cfl_subsample_hbd_fn (*av2_cfl_get_luma_subsampling_444_hbd)(TX_SIZE tx_size);

av2_cfl_predict_hbd_fn av2_cfl_get_predict_hbd_fn_c(TX_SIZE tx_size);
av2_cfl_predict_hbd_fn av2_cfl_get_predict_hbd_fn_ssse3(TX_SIZE tx_size);
av2_cfl_predict_hbd_fn av2_cfl_get_predict_hbd_fn_avx2(TX_SIZE tx_size);
av2_cfl_predict_hbd_fn av2_cfl_get_predict_hbd_fn_neon(TX_SIZE tx_size);
RTCD_EXTERN            av2_cfl_predict_hbd_fn (*av2_cfl_get_predict_hbd_fn)(TX_SIZE tx_size);

struct macroblockd;
void av2_mhccp_implicit_fetch_neighbor_luma_420_c(const uint16_t* input, int input_stride, int above_lines,
                                                  int left_lines, int is_top_sb_boundary, int ref_width, int ref_height,
                                                  int sub_y, uint8_t cfl_ds_filter_index, int width, int height,
                                                  uint16_t* output_q3, int output_stride);
void av2_mhccp_implicit_fetch_neighbor_luma_420_avx2(const uint16_t* input, int input_stride, int above_lines,
                                                     int left_lines, int is_top_sb_boundary, int ref_width,
                                                     int ref_height, int sub_y, uint8_t cfl_ds_filter_index, int width,
                                                     int height, uint16_t* output_q3, int output_stride);
RTCD_EXTERN void (*av2_mhccp_implicit_fetch_neighbor_luma_420)(const uint16_t* input, int input_stride, int above_lines,
                                                               int left_lines, int is_top_sb_boundary, int ref_width,
                                                               int ref_height, int sub_y, uint8_t cfl_ds_filter_index,
                                                               int width, int height, uint16_t* output_q3,
                                                               int output_stride);

void av2_mhccp_implicit_fetch_neighbor_chroma_c(const uint16_t* input, int input_stride, TX_SIZE tx_size,
                                                int above_lines, int left_lines, int is_top_sb_boundary, int ref_width,
                                                int ref_height, uint16_t* output_q3);
void av2_mhccp_implicit_fetch_neighbor_chroma_avx2(const uint16_t* input, int input_stride, TX_SIZE tx_size,
                                                   int above_lines, int left_lines, int is_top_sb_boundary,
                                                   int ref_width, int ref_height, uint16_t* output_q3);
RTCD_EXTERN void (*av2_mhccp_implicit_fetch_neighbor_chroma)(const uint16_t* input, int input_stride, TX_SIZE tx_size,
                                                             int above_lines, int left_lines, int is_top_sb_boundary,
                                                             int ref_width, int ref_height, uint16_t* output_q3);

void av2_mhccp_derive_multi_param_hv_c(struct macroblockd* const xd, int plane, int above_lines, int left_lines,
                                       int ref_width, int ref_height, int dir, int is_top_sb_boundary);
void av2_mhccp_derive_multi_param_hv_avx2(struct macroblockd* const xd, int plane, int above_lines, int left_lines,
                                          int ref_width, int ref_height, int dir, int is_top_sb_boundary);
RTCD_EXTERN void (*av2_mhccp_derive_multi_param_hv)(struct macroblockd* const xd, int plane, int above_lines,
                                                    int left_lines, int ref_width, int ref_height, int dir,
                                                    int is_top_sb_boundary);

void mhccp_predict_hv_hbd_c(const uint16_t* input, uint16_t* dst, bool have_top, bool have_left, int dst_stride,
                            int32_t* alpha_q3, int bit_depth, int width, int height, int dir);
void mhccp_predict_hv_hbd_avx2(const uint16_t* input, uint16_t* dst, bool have_top, bool have_left, int dst_stride,
                               int32_t* alpha_q3, int bit_depth, int width, int height, int dir);
RTCD_EXTERN void (*mhccp_predict_hv_hbd)(const uint16_t* input, uint16_t* dst, bool have_top, bool have_left,
                                         int dst_stride, int32_t* alpha_q3, int bit_depth, int width, int height,
                                         int dir);

// 8-bit CfL / MHCCP kernels (cfl.h, recon_intra.h)
void cfl_luma_subsampling_420_lbd_c(const uint8_t* input, int input_stride, uint16_t* output_q3, int width, int height);
void cfl_luma_subsampling_420_lbd_avx2(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                       int height);
RTCD_EXTERN void (*cfl_luma_subsampling_420_lbd)(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                                 int height);
void cfl_luma_subsampling_420_lbd_121_c(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                        int height);
void cfl_luma_subsampling_420_lbd_121_avx2(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                           int height);
RTCD_EXTERN void (*cfl_luma_subsampling_420_lbd_121)(const uint8_t* input, int input_stride, uint16_t* output_q3,
                                                     int width, int height);
void cfl_luma_subsampling_420_lbd_colocated_c(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                              int height);
void cfl_luma_subsampling_420_lbd_colocated_avx2(const uint8_t* input, int input_stride, uint16_t* output_q3, int width,
                                                 int height);
RTCD_EXTERN void (*cfl_luma_subsampling_420_lbd_colocated)(const uint8_t* input, int input_stride, uint16_t* output_q3,
                                                           int width, int height);
void av2_cfl_predict_lbd_c(const int16_t* ac_buf_q3, uint8_t* dst, int dst_stride, int alpha_q3, int width, int height);
void av2_cfl_predict_lbd_avx2(const int16_t* ac_buf_q3, uint8_t* dst, int dst_stride, int alpha_q3, int width,
                              int height);
RTCD_EXTERN void (*av2_cfl_predict_lbd)(const int16_t* ac_buf_q3, uint8_t* dst, int dst_stride, int alpha_q3, int width,
                                        int height);
void mhccp_predict_hv_lbd_c(const uint16_t* input, uint8_t* dst, bool have_top, bool have_left, int dst_stride,
                            int32_t* alpha_q3, int width, int height, int dir);
void mhccp_predict_hv_lbd_avx2(const uint16_t* input, uint8_t* dst, bool have_top, bool have_left, int dst_stride,
                               int32_t* alpha_q3, int width, int height, int dir);
RTCD_EXTERN void (*mhccp_predict_hv_lbd)(const uint16_t* input, uint8_t* dst, bool have_top, bool have_left,
                                         int dst_stride, int32_t* alpha_q3, int width, int height, int dir);
void av2_mhccp_implicit_fetch_neighbor_luma_420_lbd_c(const uint8_t* input, int input_stride, int above_lines,
                                                      int left_lines, int is_top_sb_boundary, int ref_width,
                                                      int ref_height, int sub_y, uint8_t cfl_ds_filter_index, int width,
                                                      int height, uint16_t* output_q3, int output_stride);
void av2_mhccp_implicit_fetch_neighbor_luma_420_lbd_avx2(const uint8_t* input, int input_stride, int above_lines,
                                                         int left_lines, int is_top_sb_boundary, int ref_width,
                                                         int ref_height, int sub_y, uint8_t cfl_ds_filter_index,
                                                         int width, int height, uint16_t* output_q3, int output_stride);
RTCD_EXTERN void (*av2_mhccp_implicit_fetch_neighbor_luma_420_lbd)(const uint8_t* input, int input_stride,
                                                                   int above_lines, int left_lines,
                                                                   int is_top_sb_boundary, int ref_width,
                                                                   int ref_height, int sub_y,
                                                                   uint8_t cfl_ds_filter_index, int width, int height,
                                                                   uint16_t* output_q3, int output_stride);
void av2_mhccp_implicit_fetch_neighbor_chroma_lbd_c(const uint8_t* input, int input_stride, TX_SIZE tx_size,
                                                    int above_lines, int left_lines, int is_top_sb_boundary,
                                                    int ref_width, int ref_height, uint16_t* output_q3);
void av2_mhccp_implicit_fetch_neighbor_chroma_lbd_avx2(const uint8_t* input, int input_stride, TX_SIZE tx_size,
                                                       int above_lines, int left_lines, int is_top_sb_boundary,
                                                       int ref_width, int ref_height, uint16_t* output_q3);
RTCD_EXTERN void (*av2_mhccp_implicit_fetch_neighbor_chroma_lbd)(const uint8_t* input, int input_stride,
                                                                 TX_SIZE tx_size, int above_lines, int left_lines,
                                                                 int is_top_sb_boundary, int ref_width, int ref_height,
                                                                 uint16_t* output_q3);

void av2_lossless_fwd_idtx_c(const int16_t* src_diff, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
void av2_lossless_fwd_idtx_avx2(const int16_t* src_diff, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
RTCD_EXTERN void (*av2_lossless_fwd_idtx)(const int16_t* src_diff, tran_low_t* coeff, int diff_stride,
                                          TxfmParam* txfm_param);

void fwd_txfm_c(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
void fwd_txfm_avx2(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
void fwd_txfm_avx512(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
RTCD_EXTERN void (*fwd_txfm)(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);

void fwd_stxfm_c(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx, const int size,
                 const int bd);
void fwd_stxfm_sse4_1(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx,
                      const int size, const int bd);
void fwd_stxfm_avx2(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx, const int size,
                    const int bd);
RTCD_EXTERN void (*fwd_stxfm)(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx,
                              const int size, const int bd);

void av2_highbd_inv_txfm_add_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
void av2_highbd_inv_txfm_add_sse4_1(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
void av2_highbd_inv_txfm_add_avx2(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
RTCD_EXTERN void (*av2_highbd_inv_txfm_add)(const tran_low_t* input, uint16_t* dest, int stride,
                                            const TxfmParam* txfm_param);

void av2_highbd_inv_txfm_add_horz_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
#define av2_highbd_inv_txfm_add_horz av2_highbd_inv_txfm_add_horz_c

void av2_highbd_inv_txfm_add_vert_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
#define av2_highbd_inv_txfm_add_vert av2_highbd_inv_txfm_add_vert_c

void av2_highbd_iwht4x4_16_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_add av2_highbd_iwht4x4_16_add_c

void av2_highbd_iwht4x4_16_horz_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_horz_add av2_highbd_iwht4x4_16_horz_add_c

void av2_highbd_iwht4x4_16_vert_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_16_vert_add av2_highbd_iwht4x4_16_vert_add_c

void av2_highbd_iwht4x4_1_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_add av2_highbd_iwht4x4_1_add_c

void av2_highbd_iwht4x4_1_horz_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_horz_add av2_highbd_iwht4x4_1_horz_add_c

void av2_highbd_iwht4x4_1_vert_add_c(const tran_low_t* input, uint16_t* dest, int dest_stride, int bd);
#define av2_highbd_iwht4x4_1_vert_add av2_highbd_iwht4x4_1_vert_add_c

void av2_lossless_inv_idtx_add_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
void av2_lossless_inv_idtx_add_avx2(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
RTCD_EXTERN void (*av2_lossless_inv_idtx_add)(const tran_low_t* input, uint16_t* dest, int stride,
                                              const TxfmParam* txfm_param);

void av2_lossless_inv_idtx_add_lbd_c(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void av2_lossless_inv_idtx_add_lbd_avx2(const tran_low_t* input, uint8_t* dest, int stride,
                                        const TxfmParam* txfm_param);
RTCD_EXTERN void (*av2_lossless_inv_idtx_add_lbd)(const tran_low_t* input, uint8_t* dest, int stride,
                                                  const TxfmParam* txfm_param);

void av2_lossless_inv_idtx_add_horz_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
#define av2_lossless_inv_idtx_add_horz av2_lossless_inv_idtx_add_horz_c

void av2_lossless_inv_idtx_add_vert_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
#define av2_lossless_inv_idtx_add_vert av2_lossless_inv_idtx_add_vert_c

void inv_stxfm_c(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx, const int size,
                 const int bd);
void inv_stxfm_sse4_1(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx,
                      const int size, const int bd);
void inv_stxfm_avx2(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx, const int size,
                    const int bd);
RTCD_EXTERN void (*inv_stxfm)(tran_low_t* src, tran_low_t* dst, const PREDICTION_MODE mode, const uint8_t stx_idx,
                              const int size, const int bd);

void inv_txfm_c(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
void inv_txfm_avx2(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);
RTCD_EXTERN void (*inv_txfm)(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param);

void inv_txfm_lbd_c(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
void inv_txfm_lbd_avx2(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);
RTCD_EXTERN void (*inv_txfm_lbd)(const tran_low_t* input, uint8_t* dest, int stride, const TxfmParam* txfm_param);

void av2_convolve_symmetric_highbd_c(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                     const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                     int block_row_begin, int block_row_end, int block_col_begin, int block_col_end);
void av2_convolve_symmetric_highbd_avx2(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                        const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                        int block_row_begin, int block_row_end, int block_col_begin, int block_col_end);
RTCD_EXTERN void (*av2_convolve_symmetric_highbd)(const uint16_t* dgd, int stride,
                                                  const NonsepFilterConfig* filter_config, const int16_t* filter,
                                                  uint16_t* dst, int dst_stride, int bit_depth, int block_row_begin,
                                                  int block_row_end, int block_col_begin, int block_col_end);

void av2_convolve_symmetric_subtract_center_highbd_c(const uint16_t* dgd, int stride,
                                                     const NonsepFilterConfig* filter_config, const int16_t* filter,
                                                     uint16_t* dst, int dst_stride, int bit_depth, int block_row_begin,
                                                     int block_row_end, int block_col_begin, int block_col_end);
void av2_convolve_symmetric_subtract_center_highbd_avx2(const uint16_t* dgd, int stride,
                                                        const NonsepFilterConfig* filter_config, const int16_t* filter,
                                                        uint16_t* dst, int dst_stride, int bit_depth,
                                                        int block_row_begin, int block_row_end, int block_col_begin,
                                                        int block_col_end);
RTCD_EXTERN void (*av2_convolve_symmetric_subtract_center_highbd)(const uint16_t* dgd, int stride,
                                                                  const NonsepFilterConfig* filter_config,
                                                                  const int16_t* filter, uint16_t* dst, int dst_stride,
                                                                  int bit_depth, int block_row_begin, int block_row_end,
                                                                  int block_col_begin, int block_col_end);

void av2_convolve_symmetric_blk8x8_highbd_c(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                            const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                            int block_row_begin, int block_row_end, int block_col_begin,
                                            int block_col_end);
void av2_convolve_symmetric_blk8x8_highbd_avx2(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                               const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                               int block_row_begin, int block_row_end, int block_col_begin,
                                               int block_col_end);
RTCD_EXTERN void (*av2_convolve_symmetric_blk8x8_highbd)(const uint16_t* dgd, int stride,
                                                         const NonsepFilterConfig* filter_config, const int16_t* filter,
                                                         uint16_t* dst, int dst_stride, int bit_depth,
                                                         int block_row_begin, int block_row_end, int block_col_begin,
                                                         int block_col_end);

void av2_convolve_mixedsymmetric_highbd_c(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                          const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                          int block_row_begin, int block_row_end, int block_col_begin,
                                          int block_col_end);
void av2_convolve_mixedsymmetric_highbd_avx2(const uint16_t* dgd, int stride, const NonsepFilterConfig* filter_config,
                                             const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                             int block_row_begin, int block_row_end, int block_col_begin,
                                             int block_col_end);
RTCD_EXTERN void (*av2_convolve_mixedsymmetric_highbd)(const uint16_t* dgd, int stride,
                                                       const NonsepFilterConfig* filter_config, const int16_t* filter,
                                                       uint16_t* dst, int dst_stride, int bit_depth,
                                                       int block_row_begin, int block_row_end, int block_col_begin,
                                                       int block_col_end);

void av2_convolve_symmetric_dual_highbd_c(const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual,
                                          int dgd_dual_stride, const NonsepFilterConfig* filter_config,
                                          const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                          int block_row_begin, int block_row_end, int block_col_begin,
                                          int block_col_end);
void av2_convolve_symmetric_dual_highbd_avx2(const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual,
                                             int dgd_dual_stride, const NonsepFilterConfig* filter_config,
                                             const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
                                             int block_row_begin, int block_row_end, int block_col_begin,
                                             int block_col_end);
RTCD_EXTERN void (*av2_convolve_symmetric_dual_highbd)(const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual,
                                                       int dgd_dual_stride, const NonsepFilterConfig* filter_config,
                                                       const int16_t* filter, uint16_t* dst, int dst_stride,
                                                       int bit_depth, int block_row_begin, int block_row_end,
                                                       int block_col_begin, int block_col_end);

void av2_convolve_symmetric_dual_subtract_center_highbd_c(const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual,
                                                          int dgd_dual_stride, const NonsepFilterConfig* filter_config,
                                                          const int16_t* filter, uint16_t* dst, int dst_stride,
                                                          int bit_depth, int block_row_begin, int block_row_end,
                                                          int block_col_begin, int block_col_end);
void av2_convolve_symmetric_dual_subtract_center_highbd_avx2(const uint16_t* dgd, int dgd_stride,
                                                             const uint16_t* dgd_dual, int dgd_dual_stride,
                                                             const NonsepFilterConfig* filter_config,
                                                             const int16_t* filter, uint16_t* dst, int dst_stride,
                                                             int bit_depth, int block_row_begin, int block_row_end,
                                                             int block_col_begin, int block_col_end);
RTCD_EXTERN void (*av2_convolve_symmetric_dual_subtract_center_highbd)(
    const uint16_t* dgd, int dgd_stride, const uint16_t* dgd_dual, int dgd_dual_stride,
    const NonsepFilterConfig* filter_config, const int16_t* filter, uint16_t* dst, int dst_stride, int bit_depth,
    int block_row_begin, int block_row_end, int block_col_begin, int block_col_end);

void fill_directional_feature_buffers_highbd_c(int* feature_sum_bufs[], int16_t* feature_line_bufs[], int row,
                                               int buffer_row, const uint16_t* dgd, int dgd_stride, int width,
                                               int feature_lead, int feature_lag);
void fill_directional_feature_buffers_highbd_avx2(int* feature_sum_bufs[], int16_t* feature_line_bufs[], int row,
                                                  int buffer_row, const uint16_t* dgd, int dgd_stride, int width,
                                                  int feature_lead, int feature_lag);
RTCD_EXTERN void (*fill_directional_feature_buffers_highbd)(int* feature_sum_bufs[], int16_t* feature_line_bufs[],
                                                            int row, int buffer_row, const uint16_t* dgd,
                                                            int dgd_stride, int width, int feature_lead,
                                                            int feature_lag);

void av2_fill_directional_feature_accumulators_c(
    int  dir_feature_accum[NUM_PC_WIENER_FEATURES][PC_WIENER_FEATURE_ACC_SIZE],
    int* feature_sum_bufs[NUM_PC_WIENER_FEATURES], int width, int col_offset, int feature_lead, int feature_lag);
void av2_fill_directional_feature_accumulators_avx2(
    int  dir_feature_accum[NUM_PC_WIENER_FEATURES][PC_WIENER_FEATURE_ACC_SIZE],
    int* feature_sum_bufs[NUM_PC_WIENER_FEATURES], int width, int col_offset, int feature_lead, int feature_lag);
RTCD_EXTERN void (*av2_fill_directional_feature_accumulators)(
    int  dir_feature_accum[NUM_PC_WIENER_FEATURES][PC_WIENER_FEATURE_ACC_SIZE],
    int* feature_sum_bufs[NUM_PC_WIENER_FEATURES], int width, int col_offset, int feature_lead, int feature_lag);

void av2_fill_tskip_feature_accumulator_c(int16_t tskip_feature_accum[PC_WIENER_FEATURE_ACC_SIZE],
                                          int8_t* tskip_sum_buf, int width, int col_offset, int tskip_lead,
                                          int tskip_lag);
void av2_fill_tskip_feature_accumulator_avx2(int16_t tskip_feature_accum[PC_WIENER_FEATURE_ACC_SIZE],
                                             int8_t* tskip_sum_buf, int width, int col_offset, int tskip_lead,
                                             int tskip_lag);
RTCD_EXTERN void (*av2_fill_tskip_feature_accumulator)(int16_t tskip_feature_accum[PC_WIENER_FEATURE_ACC_SIZE],
                                                       int8_t* tskip_sum_buf, int width, int col_offset, int tskip_lead,
                                                       int tskip_lag);

void av2_fill_tskip_sum_buffer_c(int row, const uint8_t* tskip, int tskip_stride, int8_t* tx_skip_sum_buffer, int width,
                                 int height, int tskip_lead, int tskip_lag, bool use_strict_bounds);
void av2_fill_tskip_sum_buffer_avx2(int row, const uint8_t* tskip, int tskip_stride, int8_t* tx_skip_sum_buffer,
                                    int width, int height, int tskip_lead, int tskip_lag, bool use_strict_bounds);
RTCD_EXTERN void (*av2_fill_tskip_sum_buffer)(int row, const uint8_t* tskip, int tskip_stride,
                                              int8_t* tx_skip_sum_buffer, int width, int height, int tskip_lead,
                                              int tskip_lag, bool use_strict_bounds);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_CONFIG_AV2_RTCD_H_
