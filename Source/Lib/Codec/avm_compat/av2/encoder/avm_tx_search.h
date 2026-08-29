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

#ifndef AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_
#define AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_

#include "av2/common/av2_common_int.h"
#include "av2/common/blockd.h"
#include "av2/encoder/block.h"

typedef struct ModeDecisionContext ModeDecisionContext;

#ifdef __cplusplus
extern "C" {
#endif

void search_tx_type(ModeDecisionContext* md_ctx, const AV2_COMMON* const cm, MACROBLOCK* const x, int plane,
                    PLANE_TYPE plane_type, int block, TX_SIZE tx_size, int blk_row, int blk_col, BLOCK_SIZE plane_bsize,
                    const ENTROPY_CONTEXT* a, const ENTROPY_CONTEXT* l, int use_trellis);

// Transform-RD measurement (SVT port of avm's av2_txfm_rd_in_plane): sums
// transform-based distortion (16*SSE) and coefficient rate over a plane's
// transform blocks for the prediction currently in xd->plane[plane].dst, without
// committing recon or mutating neighbor arrays. Handles both the luma
// tx-partition branch and the chroma foreach branch. current_rd > ref_best_rd
// short-circuits (returns dist=INT64_MAX, rate=INT_MAX) as in avm; pass
// ref_best_rd=INT64_MAX to disable pruning. Pass use_trellis to match the coded
// pipeline (0 for chroma in the current bring-up). First use: the chroma CfL
// alpha search. NOTE: the caller must pre-place the prediction in pd->dst (SVT's
// intra facade is Codec-layer and not called from here).
void av2_txfm_rd_in_plane(ModeDecisionContext* md_ctx, const AV2_COMMON* const cm, MACROBLOCK* const x, int plane,
                          BLOCK_SIZE plane_bsize, int64_t ref_best_rd, int64_t current_rd, int use_trellis,
                          int64_t* out_dist, int* out_rate);

#ifdef __cplusplus
}
#endif

#endif // AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_
