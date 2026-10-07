/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef enc_intra_prediction_h
#define enc_intra_prediction_h

#include <stdint.h>
#include "me_process.h"
#include "md_process.h"
#include "mode_decision.h"
#include "intra_prediction.h"

#ifdef __cplusplus
extern "C" {
#endif

// Read one sample from a recon plane that is 8-bit or 16-bit depending on the MD bit depth.
// 16-bit picture buffers keep their strides in samples but expose a byte-typed pointer.
static INLINE uint16_t recon_sample(const uint8_t* plane, uint32_t stride, uint32_t x, uint32_t y, bool hbd) {
    return hbd ? ((const uint16_t*)plane)[(size_t)y * stride + x] : plane[(size_t)y * stride + x];
}

SvtErrorType svt_av2_intra_prediction(uint8_t hbd_md, struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                      ModeDecisionCandidateBuffer* cand_bf);
struct AV2Common;
void         copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd);
void         svt2_build_av2_intra_prediction(struct ModeDecisionContext* ctx, struct AV2Common* cm, MACROBLOCKD* xd,
                                             ModeDecisionCandidateBuffer* cand_bf);
void svt_av2_copy_recon_neighbors(struct ModeDecisionContext* ctx, int plane, int blk_org_x, int blk_org_y, int bwidth,
                                  int bheight, uint16_t* top_neigh_array, uint16_t* left_neigh_array);
void svt_av2_copy_interintra_neighbors(struct ModeDecisionContext* ctx, const struct AV2Common* cm, MACROBLOCKD* xd);

static INLINE bool intra_with_txs_part(const MACROBLOCKD* xd) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    return !is_inter_block(mbmi, xd->tree_type) && mbmi->tx_partition_type[0] != TX_PARTITION_NONE;
}

// Fills the border of the luma window with the neighbours of the current block. Called at the start of the block, which
// must be up to 64x64
void svt_aom_intra_win_stage_luma(struct ModeDecisionContext* ctx);

#ifdef __cplusplus
}
#endif
#endif // enc_intra_prediction_h
