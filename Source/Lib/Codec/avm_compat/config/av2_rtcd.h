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
#include "av2/common/convolve2.h"

#ifdef __cplusplus
extern "C" {
#endif

void av2_highbd_convolve_2d_sr_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                 const InterpFilterParams* filter_params_x, const InterpFilterParams* filter_params_y,
                                 const int subpel_x_qn, const int subpel_y_qn, ConvolveParams* conv_params, int bd);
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

void av2_highbd_dist_wtd_convolve_2d_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                       const InterpFilterParams* filter_params_x,
                                       const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                       const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_2d_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                            int h, const InterpFilterParams* filter_params_x,
                                            const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                            const int subpel_y_qn, ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_2d_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                          int h, const InterpFilterParams* filter_params_x,
                                          const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                          const int subpel_y_qn, ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_dist_wtd_convolve_2d)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                    int w, int h, const InterpFilterParams* filter_params_x,
                                                    const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                                    const int subpel_y_qn, ConvolveParams* conv_params, int bd);

void av2_highbd_dist_wtd_convolve_2d_copy_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                            int h, ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_2d_copy_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                 int w, int h, ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_2d_copy_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                               int w, int h, ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_dist_wtd_convolve_2d_copy)(const uint16_t* src, int src_stride, uint16_t* dst,
                                                         int dst_stride, int w, int h, ConvolveParams* conv_params,
                                                         int bd);

void av2_highbd_dist_wtd_convolve_x_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                      const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                      ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_x_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                           int h, const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                           ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_x_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                         int h, const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                         ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_dist_wtd_convolve_x)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                   int w, int h, const InterpFilterParams* filter_params_x,
                                                   const int subpel_x_qn, ConvolveParams* conv_params, int bd);

void av2_highbd_dist_wtd_convolve_y_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                      const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                      ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_y_sse4_1(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                           int h, const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                           ConvolveParams* conv_params, int bd);
void av2_highbd_dist_wtd_convolve_y_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                         int h, const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                         ConvolveParams* conv_params, int bd);
RTCD_EXTERN void (*av2_highbd_dist_wtd_convolve_y)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                   int w, int h, const InterpFilterParams* filter_params_y,
                                                   const int subpel_y_qn, ConvolveParams* conv_params, int bd);

void av2_highbd_convolve_x_sr_c(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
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
void av2_highbd_convolve_y_sr_ssse3(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                    const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
void av2_highbd_convolve_y_sr_avx2(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn, int bd);
RTCD_EXTERN void (*av2_highbd_convolve_y_sr)(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w,
                                             int h, const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                             int bd);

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

void av2_lossless_fwd_idtx_c(const int16_t* src_diff, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
void av2_lossless_fwd_idtx_avx2(const int16_t* src_diff, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
RTCD_EXTERN void (*av2_lossless_fwd_idtx)(const int16_t* src_diff, tran_low_t* coeff, int diff_stride,
                                          TxfmParam* txfm_param);

void fwd_txfm_c(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
void fwd_txfm_avx2(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param);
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

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_CONFIG_AV2_RTCD_H_
