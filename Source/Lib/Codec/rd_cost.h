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
int      svt_aom_calc_masked_type_cost(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                                       const ModeCosts* mode_costs);
uint64_t svt_av2_cost_coeffs_txb(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                 ModeDecisionCandidateBuffer* cand_bf, const TranLow* const qcoeff, uint16_t eob,
                                 PlaneType plane_type, TxSize transform_size, TxType transform_type,
                                 int16_t txb_skip_ctx, int16_t dc_sign_ctx, bool reduced_transform_set_flag,
                                 PictureControlSet* pcs);
void     svt_aom_coding_loop_context_generation(PictureControlSet* pcs, ModeDecisionContext* ctx);

void svt_aom_init_partition_costs(const MACROBLOCKD* xd, const PC_TREE* pc_tree, TREE_TYPE tree_type,
                                  const ModeCosts* const mode_costs, int allowed_part_count,
                                  bool partition_allowed[ALL_PARTITION_TYPES], int partition_cost[ALL_PARTITION_TYPES]);

uint64_t svt_aom_get_intra_uv_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        ModeDecisionCandidateBuffer* cand_bf, bool use_accurate_cfl);
int      intra_uv_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs);
int      inter_uv_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs);
void     svt_av2_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf);

// Sets the multiplier to convert mv cost to l2 error during motion search.
static INLINE void av2_set_error_per_bit(MvCosts* mv_costs, int rdmult) {
    mv_costs->errorperbit = AVMMAX(rdmult >> RD_EPB_SHIFT, 1);
}

void svt_aom_full_cost(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, uint64_t lambda,
                       uint64_t pred_dist);

int get_drl_cost(ModeDecisionContext* ctx, int max_drl_bits, const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs);
int get_mv_diff_cost(const AV2_COMMON* const cm, MACROBLOCKD* const xd, const MB_MODE_INFO* mbmi,
                     const MvCosts* mv_costs);

// MVD sign derivation (enable_mvd_sign_derive): state of the coded MVDs
typedef struct MvdSignState {
    int num_nonzero; // number of non-zero coded MVD components
    int last_ref; // ref list of the last non-zero component (-1: none)
    int last_comp; // 0: row, 1: col (-1: none)
    int last_sign; // 1: negative
    int sum_parity; // parity of sum(|mvd component| >> precision_shift)
    int out_of_range; // a component exceeds MV_MAX
} MvdSignState;

// Returns the number of MVDs coded for mbmi (and their ref MVs), indexed by ref list
// Returns 0 for modes without a coded MVD.
int svt_av2_get_coded_mvds(const AV2_COMMON* const cm, MACROBLOCKD* const xd, const MB_MODE_INFO* mbmi, MV ref_mvs[2],
                           MV mvds[2], int* start_idx);
// Populates the struct MvdSignState with the state of the coded MVDs
void svt_av2_get_mvd_sign_state(const MV mvds[2], int start_idx, int num_mvd, MvSubpelPrecision precision,
                                MvdSignState* s);
// Returns true when MVD sign may be derived (or derivation does not
// apply because there are fewer non-zero components than the threshold).
bool svt_av2_mvd_sign_is_derivable(const MvdSignState* s, int th_for_num_nonzero);

MV_JOINT_TYPE svt_av2_get_mv_joint(const Mv* mv);
int32_t       svt_av2_mv_bit_cost(const Mv* mv, const Mv* ref, const int32_t* mvjcost, const int32_t* const mvcost[2],
                                  int32_t weight);
int32_t       svt_av2_mv_bit_cost_light(const Mv* mv, const Mv* ref);

// Transform end of block bit estimation
int get_eob_cost(int eob, const LvMapEobCost* txb_eob_costs, const LvMapCoeffCost* txb_costs, TxClass tx_class);

#ifdef __cplusplus
}
#endif
#endif //rd_cost_h
