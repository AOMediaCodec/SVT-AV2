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

// clang-format off

#ifndef AVM_AV2_ENCODER_COMPOUND_TYPE_H_
#define AVM_AV2_ENCODER_COMPOUND_TYPE_H_

// #include "avm_compat/av2/encoder/encoder.h"
// #include "avm_compat/av2/encoder/interp_search.h"
#include "avm_compat/av2/encoder/block.h"

#ifdef __cplusplus
extern "C" {
#endif

// // Structure to store the compound type related stats for best compound type
// typedef struct {
//   INTERINTER_COMPOUND_DATA best_compound_data;
//   int64_t comp_best_model_rd;
//   int best_compmode_interinter_cost;
//   // Index for the weighting factor of compound weighted prediction
//   int8_t cwp_idx;
// } BEST_COMP_TYPE_STATS;

// #define IGNORE_MODE -1
// // Searches for the best inter-intra mode. Returns IGNORE_MODE if no good mode
// // is found, 0 otherwise.
// int av2_handle_inter_intra_mode(const AV2_COMP *const cpi, MACROBLOCK *const x,
//                                 BLOCK_SIZE bsize, MB_MODE_INFO *mbmi,
//                                 HandleInterModeArgs *args, int64_t ref_best_rd,
//                                 int *rate_mv, int *tmp_rate2,
//                                 const BUFFER_SET *orig_dst);

// int av2_compound_type_rd(const AV2_COMP *const cpi, MACROBLOCK *x,
//                          BLOCK_SIZE bsize, int_mv *cur_mv, int mode_search_mask,
//                          int masked_compound_used, const BUFFER_SET *orig_dst,
//                          const BUFFER_SET *tmp_dst,
//                          const CompoundTypeRdBuffers *buffers, int *rate_mv,
//                          int64_t *rd, RD_STATS *rd_stats, int64_t ref_best_rd,
//                          int64_t ref_skip_rd, int *is_luma_interp_done,
//                          int64_t rd_thresh);


//void svt_avm_model_rd_masked_compound(const MACROBLOCK *const x, const BLOCK_SIZE bsize, int64_t sse, int num_samples,
//                                      int *rate, int64_t *dist);


int64_t pick_interinter_wedge(MACROBLOCK *const x, const BLOCK_SIZE bsize, const void *const p0,
                              const void *const p1, const int16_t *const residual1, const int16_t *const diff10,
                              uint64_t *best_sse, int fast_wedge_sign, const uint8_t *src8, int src8_stride);

int64_t pick_interinter_seg(MACROBLOCK *const x, const BLOCK_SIZE bsize, const void *const p0, const void *const p1,
                            const int16_t *const residual1, const int16_t *const diff10, uint64_t *best_sse,
                            int use_8bit);


void get_inter_predictor_masked_compound_y(MACROBLOCK *x, const BLOCK_SIZE bsize, uint16_t *pred0, uint16_t *pred1,
                                           int16_t *residual1, int16_t *diff10, int stride);

typedef struct SvtInterIntraPick {
    int64_t         rd;
    INTERINTRA_MODE mode;
    int8_t          wedge_index;
    int8_t          wedge_boundary_index;
} SvtInterIntraPick;

void svt_av2_pick_interintra(const AV2_COMMON* const cm, MACROBLOCK* const x, BLOCK_SIZE bsize,
                             const uint16_t* inter_pred, uint16_t* const intra_pred[INTERINTRA_MODES],
                             INTERINTRA_MODE max_ii_mode, bool test_wedge, bool wedge_test_best_reg_ii_only,
                             SvtInterIntraPick* smooth, SvtInterIntraPick* wedge, int64_t ii_off_cost, int skip_wedge_search_th);
// 8-bit version of svt_av2_pick_interintra(), with the same decisions at bd = 8: src8 is the 8-bit source block, the
// blends go to blend (bw x bh)
void svt_av2_pick_interintra_lbd(const AV2_COMMON* const cm, MACROBLOCK* const x, BLOCK_SIZE bsize,
                                 const uint8_t* src8, int src8_stride, const uint8_t* inter_pred,
                                 uint8_t* const intra_pred[INTERINTRA_MODES], uint8_t* blend,
                                 INTERINTRA_MODE max_ii_mode, bool test_wedge, bool wedge_test_best_reg_ii_only,
                                 SvtInterIntraPick* smooth, SvtInterIntraPick* wedge, int64_t ii_off_cost,
                                 int skip_wedge_search_th);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AVM_AV2_ENCODER_COMPOUND_TYPE_H_

// clang-format on
