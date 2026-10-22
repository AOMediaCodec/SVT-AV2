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

#ifndef AVM_AV2_ENCODER_PICKCCSO_H_
#define AVM_AV2_ENCODER_PICKCCSO_H_

#define CCSO_MAX_ITERATIONS 15

#include "av2/common/ccso.h"
//#include "av2/encoder/speed_features.h"

#define CCSO_CLASS_STATS_ENTRIES (CCSO_INPUT_INTERVAL * CCSO_INPUT_INTERVAL * CCSO_BAND_NUM)

// Embedded (persistent) on PictureControlSet; ccso_ctx_reset() clears the fields above
// class_err_slab every call, the rest are grown on demand and freed once by svt_ccso_ctx_free.
typedef struct {
    uint8_t final_band_log2;
    int8_t  best_filter_offset[CCSO_NUM_COMPONENTS][CCSO_BAND_NUM * 16];
    int8_t  final_filter_offset[CCSO_NUM_COMPONENTS][CCSO_BAND_NUM * 16];
    bool    best_filter_enabled[CCSO_NUM_COMPONENTS];
    bool    final_filter_enabled[CCSO_NUM_COMPONENTS];
    uint8_t final_ext_filter_support[CCSO_NUM_COMPONENTS];
    int     final_reuse_ccso[CCSO_NUM_COMPONENTS];
    int     final_sb_reuse_ccso[CCSO_NUM_COMPONENTS];
    uint8_t final_scale_idx[CCSO_NUM_COMPONENTS];
    uint8_t final_quant_idx[CCSO_NUM_COMPONENTS];
    uint8_t final_ccso_bo_only[CCSO_NUM_COMPONENTS];

    int      chroma_error[CCSO_BAND_NUM * 16];
    int      chroma_count[CCSO_BAND_NUM * 16];
    int*     total_class_err[CCSO_INPUT_INTERVAL][CCSO_INPUT_INTERVAL][CCSO_BAND_NUM];
    int*     total_class_cnt[CCSO_INPUT_INTERVAL][CCSO_INPUT_INTERVAL][CCSO_BAND_NUM];
    int*     total_class_err_bo[CCSO_BAND_NUM];
    int*     total_class_cnt_bo[CCSO_BAND_NUM];
    int      ccso_stride;
    int      ccso_stride_ext;
    uint64_t unfiltered_dist_frame;
    uint64_t filtered_dist_frame;
    int*     reuse_total_class_err[CCSO_INPUT_INTERVAL][CCSO_INPUT_INTERVAL][CCSO_BAND_NUM];
    int*     reuse_total_class_cnt[CCSO_INPUT_INTERVAL][CCSO_INPUT_INTERVAL][CCSO_BAND_NUM];

    int*      class_err_slab; // backs total_class_err
    int*      class_cnt_slab; // backs total_class_cnt
    int*      class_err_bo_slab; // backs total_class_err_bo
    int*      class_cnt_bo_slab; // backs total_class_cnt_bo
    int*      reuse_class_err_slab; // backs reuse_total_class_err
    int*      reuse_class_cnt_slab; // backs reuse_total_class_cnt
    int*      bo_fine_class_err; // BO error at CCSO_BAND_NUM bands, per block
    int*      bo_fine_class_cnt; // BO count at CCSO_BAND_NUM bands, per block
    uint64_t* unfiltered_dist_block;
    uint64_t* training_dist_block;
    bool*     filter_control;
    bool*     best_filter_control;
    bool*     final_filter_control;
    uint16_t* temp_rec_uv_buf;
    uint8_t*  src_cls0;
    uint8_t*  src_cls1;
    int       alloc_sb_count;
    int       alloc_reuse_sb_count;
    size_t    alloc_luma_size;
} CcsoCtx;

#ifdef __cplusplus
extern "C" {
#endif

void ccso_search(AV2_COMMON* cm, MACROBLOCKD* xd, YV12_BUFFER_CONFIG* frame, CcsoInfo* cur_frame_ccso_info, int rdmult,
                 const uint16_t* ext_rec_y, uint16_t* rec_uv[3], uint16_t* org_uv[3], bool error_resilient_frame_seen
#if CONFIG_ENTROPY_STATS
                 ,
                 ThreadData* td
#endif
                 ,
                 const uint8_t ccso_early_termination, const bool ccso_luma_bypass, const bool ccso_param_reuse,
                 const bool ccso_reuse_bo_class_stats, const int ccso_max_band_candidates, CcsoCtx* ctx);

void svt_ccso_ctx_free(CcsoCtx* ctx);

#ifdef __cplusplus
} // extern "C"
#endif
#endif // AVM_AV2_ENCODER_PICKCCSO_H_
