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

#ifndef rd_cost_h
#define rd_cost_h

/***************************************
 * Includes
 ***************************************/
#include "md_process.h"
#include "enc_intra_prediction.h"
#include "enc_inter_prediction.h"
#include "transforms.h"
#include "enc_dec_process.h"
#include "entropy_coding.h"
#include "avm_compat/av2/encoder/rd.h"

#ifdef __cplusplus
extern "C" {
#endif
uint64_t svt_av2_cost_coeffs_txb(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                 ModeDecisionCandidateBuffer* cand_bf, const TranLow* const qcoeff, uint16_t eob,
                                 PlaneType plane_type, TxSize transform_size, TxType transform_type,
                                 int16_t txb_skip_ctx, int16_t dc_sign_ctx, bool reduced_transform_set_flag,
                                 PictureControlSet* pcs);
void     svt_aom_coding_loop_context_generation(PictureControlSet* pcs, ModeDecisionContext* ctx);

void svt_aom_init_partition_costs(const AV2_COMMON* const cm, const MACROBLOCKD* xd, const PC_TREE* pc_tree,
                                  TREE_TYPE tree_type, REGION_TYPE parent_region_type,
                                  const ModeCosts* const mode_costs, int partition_cost[ALL_PARTITION_TYPES]);

uint64_t svt_aom_get_intra_uv_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        ModeDecisionCandidateBuffer* cand_bf, bool use_accurate_cfl);
int      intra_uv_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs);
void     svt_av2_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf);

// Sets the multiplier to convert mv cost to l2 error during motion search.
static INLINE void av2_set_error_per_bit(MvCosts *mv_costs, int rdmult) {
    mv_costs->errorperbit = AVMMAX(rdmult >> RD_EPB_SHIFT, 1);
}
void     svt_aom_full_cost(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, uint64_t lambda,
                           uint64_t pred_dist);
uint64_t svt_aom_tx_size_bits(PictureControlSet* pcs, uint8_t segment_id, MdRateEstimationContext* md_rate_est_ctx,
                              MacroBlockD* xd, const MbModeInfo* mbmi, TxSize tx_size, TxMode tx_mode, BlockSize bsize,
                              uint8_t skip, FRAME_CONTEXT* ec_ctx, uint8_t allow_update_cdf);

uint64_t svt_aom_get_tx_size_bits(ModeDecisionCandidateBuffer* candidateBuffer, ModeDecisionContext* ctx,
                                  PictureControlSet* pcs, uint8_t tx_depth, bool block_has_coeff);

int get_drl_cost(ModeDecisionContext* ctx, int max_drl_bits, const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs);

MV_JOINT_TYPE svt_av2_get_mv_joint(const Mv* mv);
int32_t       svt_av2_mv_bit_cost(const Mv* mv, const Mv* ref, const int32_t* mvjcost, const int32_t* const mvcost[2],
                                  int32_t weight);
int32_t       svt_av2_mv_bit_cost_light(const Mv* mv, const Mv* ref);

// The MD version of this function omits the skip_mode check. If IFS is selected, skip_mode will be disabled.
static INLINE int32_t av1_is_interp_needed_md(BlockModeInfo* block_mi, PictureControlSet* pcs, BlockSize bsize) {
    /*Disable check on skip_mode_allowed (i.e. skip_mode).  If IFS is selected, skip_mode will be
     * disabled.*/
    if (block_mi->motion_mode == SV1_WARPED_CAUSAL) {
        return 0;
    }

    if (svt_aom_is_nontrans_global_motion(block_mi, bsize, pcs->ppcs)) {
        return 0;
    }

    return 1;
}

// Transform end of block bit estimation
int get_eob_cost(int eob, const LvMapEobCost* txb_eob_costs, const LvMapCoeffCost* txb_costs, TxClass tx_class);

#ifdef __cplusplus
}
#endif
#endif //rd_cost_h
