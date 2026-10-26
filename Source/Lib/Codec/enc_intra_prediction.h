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

// Whether the luma TX of this block has more than one TX unit: either TXS split it, or it's a block
// larger than 64 (which always has multiple 64x64 TX units with no signaled partition).
static INLINE bool has_tx_part(const MACROBLOCKD* xd) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    return mbmi->tx_partition_type[0] != TX_PARTITION_NONE ||
        coding_block_disallows_tx_partitioning(mbmi->sb_type[PLANE_TYPE_Y]);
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
void         svt_av2_copy_interintra_neighbors_lbd(struct ModeDecisionContext* ctx, const struct AV2Common* cm,
                                                   MACROBLOCKD* xd);

void svt_aom_intra_win_stage_luma(struct ModeDecisionContext* ctx);
void svt_aom_intra_win_stage_luma_lbd(struct ModeDecisionContext* ctx);

#ifdef __cplusplus
}
#endif
#endif // enc_intra_prediction_h
