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

#include <assert.h>

#include "../common/cost.h"
#include "../common/entropy.h"
#include "../common/entropymode.h"
#include "../common/entropymv.h"
#include "../../avm_dsp/avm_dsp_common.h"
#include "../../avm_ports/bitops.h"
#include "encodemv.h"
#include "rd.h"

// avm has additional TxSetType values not present in SVT-AV2.
// Define them locally with the avm enum ordering for cost tables.
#define AVM_EXT_TX_SET_DCTONLY           0
#define AVM_EXT_TX_SET_DCT_IDTX         1
#define AVM_EXT_TX_SET_LONG_SIDE_64     2
#define AVM_EXT_TX_SET_LONG_SIDE_32     3
#define AVM_EXT_TX_SET_DTT4_IDTX        4
#define AVM_EXT_TX_SET_DTT4_IDTX_1DDCT  5
#define AVM_EXT_TX_SET_DTT9_IDTX_1DDCT  6
#define AVM_EXT_TX_SET_ALL16            7
#define AVM_EXT_NEW_TX_SET              8
#define AVM_EXT_TX_SET_DCT_IDTX_IDDCT  9
#define AVM_EXT_TX_SET_TYPES            10

static const int av2_ext_tx_inv[AVM_EXT_TX_SET_TYPES][TX_TYPES] = {
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 1, 2, 4, 5, 10, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 9, 0, 1, 2, 4, 5, 10, 11, 12, 13, 14, 15, 0, 0, 0, 0 },
    { 9, 0, 3, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 9, 0, 10, 11, 3, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 9, 10, 11, 0, 1, 2, 4, 5, 3, 6, 7, 8, 0, 0, 0, 0 },
    { 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 4, 5, 3, 6, 7, 8 },
    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 10, 11, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
};

static const int use_intra_ext_tx_for_txsize[EXT_TX_SETS_INTRA]
                                                [EXT_TX_SIZES] = { { 1, 1, 1,
                                                                     1 },  // unused
                                                                   { 1, 1, 1, 0 },
                                                                   { 1, 1, 1, 1 } };

static const int use_inter_ext_tx_for_txsize[EXT_TX_SETS_INTER]
                                                [EXT_TX_SIZES] = {
                                                  { 1, 1, 1, 1 },  // unused
                                                  { 1, 1, 0, 0 },
                                                  { 0, 0, 1, 0 },
                                                  { 0, 1, 1, 1 },
                                                };

static const int av2_ext_tx_set_idx_to_type[2][AVMMAX(EXT_TX_SETS_INTRA,
                                                      EXT_TX_SETS_INTER)] = {
    {
        // Intra
        AVM_EXT_TX_SET_DCTONLY,
        AVM_EXT_NEW_TX_SET,
    },
    {
        // Inter
        AVM_EXT_TX_SET_DCTONLY,
        AVM_EXT_TX_SET_ALL16,
        AVM_EXT_TX_SET_DTT9_IDTX_1DDCT,
        AVM_EXT_TX_SET_DCT_IDTX,
        AVM_EXT_TX_SET_DCT_IDTX_IDDCT,
    },
};

// Get the low range part of a coeff (from trellis_quant.h)
static INLINE int get_low_range(int abs_qc, int lf) {
    int base_levels = lf ? 6 : 4;
    int parity = abs_qc & 1;
#if ((COEFF_BASE_RANGE & 1) == 1)
    int br_max = COEFF_BASE_RANGE + base_levels - 1 - parity;
    int low = AVMMIN(abs_qc, br_max);
    low -= base_levels - 1;
#else
    int abs2 = abs_qc & ~1;
    int low = AVMMIN(abs2, COEFF_BASE_RANGE + base_levels - 2) + parity;
    low -= base_levels - 1;
#endif
    return low;
}

void av2_fill_mode_rates(AV2_COMMON* const cm, ModeCosts* mode_costs,
    FRAME_CONTEXT* fc) {
    int i, j;
    for (i = 0; i < INTER_SDP_BSIZE_GROUP; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->region_type_cost[i],
            fc->region_type_cdf[i], REGION_TYPES, NULL);
    }
    for (int plane_index = 0; plane_index < PARTITION_STRUCTURE_NUM;
        plane_index++) {
        for (i = 0; i < PARTITION_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->do_split_cost[plane_index][i],
                fc->do_split_cdf[plane_index][i], 2, NULL);
        }
    }
    for (int plane_index = 0; plane_index < PARTITION_STRUCTURE_NUM;
        plane_index++) {
        for (i = 0; i < SQUARE_SPLIT_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->do_square_split_cost[plane_index][i],
                fc->do_square_split_cdf[plane_index][i], 2,
                NULL);
        }
    }
    for (int plane_index = 0; plane_index < PARTITION_STRUCTURE_NUM;
        plane_index++) {
        for (i = 0; i < PARTITION_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->rect_type_cost[plane_index][i],
                fc->rect_type_cdf[plane_index][i], 2, NULL);
        }
    }
    for (int plane_index = 0; plane_index < PARTITION_STRUCTURE_NUM;
        plane_index++) {
        for (RECT_PART_TYPE rect_type = 0; rect_type < NUM_RECT_CONTEXTS;
            rect_type++) {
            for (i = 0; i < PARTITION_CONTEXTS; ++i) {
                av2_cost_tokens_from_cdf(
                    mode_costs->do_ext_partition_cost[plane_index][rect_type][i],
                    fc->do_ext_partition_cdf[plane_index][rect_type][i], 2, NULL);
                av2_cost_tokens_from_cdf(
                    mode_costs
                    ->do_uneven_4way_partition_cost[plane_index][rect_type][i],
                    fc->do_uneven_4way_partition_cdf[plane_index][rect_type][i], 2,
                    NULL);
            }
        }
    }

    if (cm->current_frame.skip_mode_info.skip_mode_flag) {
        for (i = 0; i < SKIP_MODE_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->skip_mode_cost[i],
                fc->skip_mode_cdfs[i], 2, NULL);
        }
    }

    for (i = 0; i < SKIP_CONTEXTS; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->skip_txfm_cost[i],
            fc->skip_txfm_cdfs[i], 2, NULL);
    }

    for (i = 0; i < MRL_INDEX_CONTEXTS; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->mrl_index_cost[i],
            fc->mrl_index_cdf[i], MRL_LINE_NUMBER, NULL);
        av2_cost_tokens_from_cdf(mode_costs->multi_line_mrl_cost[i],
            fc->multi_line_mrl_cdf[i], 2, NULL);
    }
    av2_cost_tokens_from_cdf(mode_costs->dpcm_cost, fc->dpcm_cdf, 2, NULL);

    av2_cost_tokens_from_cdf(mode_costs->dpcm_vert_horz_cost,
        fc->dpcm_vert_horz_cdf, 2, NULL);

    av2_cost_tokens_from_cdf(mode_costs->dpcm_uv_cost, fc->dpcm_uv_cdf, 2, NULL);

    av2_cost_tokens_from_cdf(mode_costs->dpcm_uv_vert_horz_cost,
        fc->dpcm_uv_vert_horz_cdf, 2, NULL);

    for (i = 0; i < FSC_MODE_CONTEXTS; ++i) {
        for (j = 0; j < FSC_BSIZE_CONTEXTS; ++j) {
            av2_cost_tokens_from_cdf(mode_costs->fsc_cost[i][j],
                fc->fsc_mode_cdf[i][j], FSC_MODES, NULL);
        }
    }
    av2_cost_tokens_from_cdf(mode_costs->cfl_mhccp_cost, fc->cfl_mhccp_cdf,
        CFL_MHCCP_SWITCH_NUM, NULL);
    av2_cost_tokens_from_cdf(mode_costs->cfl_index_cost, fc->cfl_index_cdf,
        CFL_TYPE_COUNT - 1, NULL);
    av2_cost_tokens_from_cdf(mode_costs->y_primary_flag_cost, fc->y_mode_set_cdf,
        INTRA_MODE_SETS, NULL);
    for (i = 0; i < Y_MODE_CONTEXTS; ++i) {
        // y mode costs
        av2_cost_tokens_from_cdf(mode_costs->y_mode_idx_costs[i],
            fc->y_mode_idx_cdf[i], LUMA_INTRA_MODE_INDEX_COUNT,
            NULL);
        av2_cost_tokens_from_cdf(mode_costs->y_mode_idx_offset_costs[i],
            fc->y_mode_idx_offset_cdf[i],
            LUMA_INTRA_MODE_OFFSET_COUNT, NULL);
    }

    for (j = 0; j < UV_MODE_CONTEXTS; ++j)
        av2_cost_tokens_from_cdf(mode_costs->intra_uv_mode_cost[j],
            fc->uv_mode_cdf[j], CHROMA_INTRA_MODE_INDEX_COUNT,
            NULL);
    for (i = 0; i < CFL_CONTEXTS; ++i)
        av2_cost_tokens_from_cdf(mode_costs->cfl_mode_cost[i], fc->cfl_cdf[i], 2,
            NULL);
    for (i = 0; i < DIP_CTXS; i++) {
        av2_cost_tokens_from_cdf(mode_costs->intra_dip_cost[i],
            fc->intra_dip_cdf[i], 2, NULL);
    }
    av2_cost_tokens_from_cdf(mode_costs->intra_dip_mode_cost,
        fc->intra_dip_mode_n6_cdf, 6, NULL);

    for (i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i)
        av2_cost_tokens_from_cdf(mode_costs->switchable_interp_costs[i],
            fc->switchable_interp_cdf[i], SWITCHABLE_FILTERS,
            NULL);

    av2_cost_tokens_from_cdf(mode_costs->palette_y_size_cost,
        fc->palette_y_size_cdf, PALETTE_SIZES, NULL);
    av2_cost_tokens_from_cdf(mode_costs->palette_uv_size_cost,
        fc->palette_uv_size_cdf, PALETTE_SIZES, NULL);
    av2_cost_tokens_from_cdf(mode_costs->palette_y_mode_cost,
        fc->palette_y_mode_cdf, 2, NULL);
    av2_cost_tokens_from_cdf(mode_costs->palette_uv_mode_cost,
        fc->palette_uv_mode_cdf, 2, NULL);

    for (i = 0; i < PALETTE_SIZES; ++i) {
        for (j = 0; j < PALETTE_COLOR_INDEX_CONTEXTS; ++j) {
            av2_cost_tokens_from_cdf(mode_costs->palette_y_color_cost[i][j],
                fc->palette_y_color_index_cdf[i][j],
                PALETTE_COLORS, NULL);
        }
    }

    for (i = 0; i < PALETTE_ROW_FLAG_CONTEXTS; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->palette_y_row_flag_cost[i],
            fc->identity_row_cdf_y[i], 3, NULL);
        av2_cost_tokens_from_cdf(mode_costs->palette_uv_row_flag_cost[i],
            fc->identity_row_cdf_uv[i], 3, NULL);
    }
    int sign_cost[CFL_JOINT_SIGNS];
    av2_cost_tokens_from_cdf(sign_cost, fc->cfl_sign_cdf, CFL_JOINT_SIGNS, NULL);
    for (int joint_sign = 0; joint_sign < CFL_JOINT_SIGNS; joint_sign++) {
        int* cost_u = mode_costs->cfl_cost[joint_sign][CFL_PRED_U];
        int* cost_v = mode_costs->cfl_cost[joint_sign][CFL_PRED_V];
        if (CFL_SIGN_U(joint_sign) == CFL_SIGN_ZERO) {
            memset(cost_u, 0, CFL_ALPHABET_SIZE * sizeof(*cost_u));
        }
        else {
            const avm_cdf_prob* cdf_u = fc->cfl_alpha_cdf[CFL_CONTEXT_U(joint_sign)];
            av2_cost_tokens_from_cdf(cost_u, cdf_u, CFL_ALPHABET_SIZE, NULL);
        }
        if (CFL_SIGN_V(joint_sign) == CFL_SIGN_ZERO) {
            memset(cost_v, 0, CFL_ALPHABET_SIZE * sizeof(*cost_v));
        }
        else {
            const avm_cdf_prob* cdf_v = fc->cfl_alpha_cdf[CFL_CONTEXT_V(joint_sign)];
            av2_cost_tokens_from_cdf(cost_v, cdf_v, CFL_ALPHABET_SIZE, NULL);
        }
        for (int u = 0; u < CFL_ALPHABET_SIZE; u++)
            cost_u[u] += sign_cost[joint_sign];
    }
    for (int dir = 0; dir < MHCCP_CONTEXT_GROUP_SIZE; dir++) {
        av2_cost_tokens_from_cdf(mode_costs->filter_dir_cost[dir],
            fc->filter_dir_cdf[dir], MHCCP_MODE_NUM, NULL);
    }

    for (int k = 0; k < 2; ++k) {
        // 0: intra, 1: inter
        for (i = 0; i < 2; ++i) {
            // Group index from block size to tx partition context mapping
            for (j = 0; j < TXFM_SPLIT_GROUP; ++j) {
                av2_cost_tokens_from_cdf(mode_costs->txfm_do_partition_cost[k][i][j],
                    fc->txfm_do_partition_cdf[k][i][j], 2, NULL);
            }
            for (j = 0; j < TX_PARTITION_TYPE_NUM_VERT_AND_HORZ; ++j) {
                av2_cost_tokens_from_cdf(
                    mode_costs->txfm_4way_partition_type_cost[k][i][j],
                    fc->txfm_4way_partition_type_cdf[k][i][j], TX_PARTITION_TYPE_NUM,
                    NULL);
            }
            for (j = 0; j < TX_PARTITION_TYPE_NUM_VERT_OR_HORZ - 1; ++j) {
                av2_cost_tokens_from_cdf(
                    mode_costs->txfm_2or3_way_partition_type_cost[k][i][j],
                    fc->txfm_2or3_way_partition_type_cdf[k][i][j], 2, NULL);
            }
        }
    }

    for (i = 0; i < BLOCK_SIZE_GROUPS; ++i) {
        for (j = 0; j < 2; ++j) {
            av2_cost_tokens_from_cdf(mode_costs->lossless_tx_size_cost[i][j],
                fc->lossless_tx_size_cdf[i][j], 2, NULL);
        }
    }
    av2_cost_tokens_from_cdf(mode_costs->lossless_inter_tx_type_cost,
        fc->lossless_inter_tx_type_cdf, 2, NULL);

    for (i = 0; i < 2; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->tx_ext_32_costs[i],
            fc->tx_ext_32_cdf[i], 2, NULL);
    }

    for (i = TX_4X4; i < EXT_TX_SIZES; ++i) {
        for (int k = 0; k < EOB_TX_CTXS; ++k) {
            av2_cost_tokens_from_cdf(mode_costs->inter_ext_tx_short_side_costs[k][i],
                fc->inter_ext_tx_short_side_cdf[k][i], 4, NULL);
        }
    }

    for (i = TX_4X4; i < EXT_TX_SIZES; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->intra_ext_tx_short_side_costs[i],
            fc->intra_ext_tx_short_side_cdf[i], 4, NULL);
    }

    for (i = TX_4X4; i < EXT_TX_SIZES; ++i) {
        int s;
        int k;
        for (k = 0; k < EOB_TX_CTXS; ++k) {
            for (s = 0; s < 2; ++s) {
                av2_cost_tokens_from_cdf(mode_costs->inter_tx_type_set_cost[s][k][i],
                    fc->inter_tx_type_set[s][k][i], 2, NULL);
            }
        }
    }
    for (int k = 0; k < EOB_TX_CTXS; ++k) {
        for (int s = 0; s < 2; ++s) {
            av2_cost_tokens_from_cdf(mode_costs->inter_tx_type_idx_cost[s][k],
                fc->inter_tx_type_idx[s][k],
                INTER_TX_TYPE_INDEX_COUNT, NULL);
        }
        av2_cost_tokens_from_cdf(mode_costs->inter_tx_type_offset_1_cost[k],
            fc->inter_tx_type_offset_1[k],
            INTER_TX_TYPE_OFFSET1_COUNT, NULL);
        av2_cost_tokens_from_cdf(mode_costs->inter_tx_type_offset_2_cost[k],
            fc->inter_tx_type_offset_2[k],
            INTER_TX_TYPE_OFFSET2_COUNT, NULL);
    }

    for (i = TX_4X4; i < EXT_TX_SIZES; ++i) {
        int s;

        int k;
        for (k = 0; k < EOB_TX_CTXS; ++k) {
            for (s = 1; s < EXT_TX_SETS_INTER; ++s) {
                if (cm->features.reduced_tx_set_used ||
                    use_inter_ext_tx_for_txsize[s][i]) {
                    av2_cost_tokens_from_cdf(
                        mode_costs->inter_tx_type_costs[s][k][i],
                        fc->inter_ext_tx_cdf[s][k][i], TX_TYPES,
                        av2_ext_tx_inv[av2_ext_tx_set_idx_to_type[1][s]]);
                }
            }
        }

        for (s = 1; s < EXT_TX_SETS_INTRA; ++s) {
            if (use_intra_ext_tx_for_txsize[s][i]) {
                av2_cost_tokens_from_cdf(mode_costs->intra_tx_type_costs[s][i],
                    fc->intra_ext_tx_cdf[s][i], TX_TYPES, NULL);
            }
        }
    }
    for (i = 0; i < INTRABC_CONTEXTS; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->intrabc_cost[i], fc->intrabc_cdf[i], 2,
            NULL);
    }
    av2_cost_tokens_from_cdf(mode_costs->intrabc_mode_cost, fc->intrabc_mode_cdf,
        2, NULL);
    for (i = 0; i < NUM_BV_PRECISION_CONTEXTS; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->intrabc_bv_precision_cost[i],
            fc->intrabc_bv_precision_cdf[i],
            NUM_ALLOWED_BV_PRECISIONS, NULL);
    }

    for (i = 0; i < 3; ++i) {
        av2_cost_tokens_from_cdf(mode_costs->morph_pred_cost[i],
            fc->morph_pred_cdf[i], 2, NULL);
    }
    for (j = 0; j < 2; ++j) {
        for (i = 0; i < TX_SIZES; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->stx_flag_cost[j][i],
                fc->stx_cdf[j][i], STX_TYPES, NULL);
        }
    }
    av2_cost_tokens_from_cdf(mode_costs->most_probable_stx_set_flag_cost,
        fc->most_probable_stx_set_cdf, IST_SET_SIZE, NULL);
    av2_cost_tokens_from_cdf(
        mode_costs->most_probable_stx_set_flag_cost_ADST_ADST,
        fc->most_probable_stx_set_cdf_ADST_ADST, IST_REDUCED_SET_SIZE, NULL);

    av2_cost_tokens_from_cdf(mode_costs->cctx_type_cost, fc->cctx_type_cdf,
        CCTX_TYPES, NULL);

    if (!av2_frame_is_intra_only(cm)) {
        for (i = 0; i < COMP_INTER_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->comp_inter_cost[i],
                fc->comp_inter_cdf[i], 2, NULL);
        }

        for (i = 0; i < TIP_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->tip_cost[i], fc->tip_cdf[i], 2,
                NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->tip_mode_cost, fc->tip_pred_mode_cdf,
            TIP_PRED_MODES, NULL);

        for (i = 0; i < REF_CONTEXTS; ++i) {
            for (j = 0; j < INTER_REFS_PER_FRAME - 1; ++j) {
                av2_cost_tokens_from_cdf(mode_costs->single_ref_cost[i][j],
                    fc->single_ref_cdf[i][j], 2, NULL);
            }
        }

        for (i = 0; i < REF_CONTEXTS; ++i) {
            for (j = 0; j < INTER_REFS_PER_FRAME - 1; ++j) {
                av2_cost_tokens_from_cdf(mode_costs->comp_ref0_cost[i][j],
                    fc->comp_ref0_cdf[i][j], 2, NULL);
            }
        }
        for (i = 0; i < REF_CONTEXTS; ++i) {
            for (j = 0; j < COMPREF_BIT_TYPES; j++) {
                for (int k = 0; k < INTER_REFS_PER_FRAME - 1; ++k) {
                    av2_cost_tokens_from_cdf(mode_costs->comp_ref1_cost[i][j][k],
                        fc->comp_ref1_cdf[i][j][k], 2, NULL);
                }
            }
        }

        for (i = 0; i < INTRA_INTER_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->intra_inter_cost[i],
                fc->intra_inter_cdf[i], 2, NULL);
        }

        for (i = 0; i < INTER_MODE_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->inter_single_mode_cost[i],
                fc->inter_single_mode_cdf[i], INTER_SINGLE_MODES,
                NULL);
        }

        for (j = 0; j < NUM_AMVD_MODES; ++j) {
            for (i = 0; i < AMVD_MODE_CONTEXTS; ++i) {
                av2_cost_tokens_from_cdf(mode_costs->amvd_mode_cost[j][i],
                    fc->amvd_mode_cdf[j][i], 2, NULL);
            }
        }

        for (i = 0; i < WARPMV_MODE_CONTEXT; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->inter_warp_mode_cost[i],
                fc->inter_warp_mode_cdf[i], 2, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->is_warpmv_or_warp_newmv_cost,
            fc->is_warpmv_or_warp_newmv_cdf, 2, NULL);

        for (i = 0; i < DRL_MODE_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->drl_mode_cost[0][i],
                fc->drl_cdf[0][i], 2, NULL);
            av2_cost_tokens_from_cdf(mode_costs->drl_mode_cost[1][i],
                fc->drl_cdf[1][i], 2, NULL);
            av2_cost_tokens_from_cdf(mode_costs->drl_mode_cost[2][i],
                fc->drl_cdf[2][i], 2, NULL);
        }

        for (i = 0; i < 3; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->skip_drl_mode_cost[i],
                fc->skip_drl_cdf[i], 2, NULL);
            av2_cost_tokens_from_cdf(mode_costs->tip_drl_mode_cost[i],
                fc->tip_drl_cdf[i], 2, NULL);
        }

        for (i = 0; i < OPFL_MODE_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->use_optflow_cost[i],
                fc->use_optflow_cdf[i], 2, NULL);
        }

        for (j = 0; j < NUM_MV_PREC_MPP_CONTEXT; ++j) {
            av2_cost_tokens_from_cdf(mode_costs->pb_block_mv_mpp_flag_costs[j],
                fc->pb_mv_mpp_flag_cdf[j], 2, NULL);
        }
        for (i = MV_PRECISION_HALF_PEL; i < NUM_MV_PRECISIONS; ++i) {
            for (j = 0; j < MV_PREC_DOWN_CONTEXTS; ++j)
                av2_cost_tokens_from_cdf(
                    mode_costs
                    ->pb_block_mv_precision_costs[j][i - MV_PRECISION_HALF_PEL],
                    fc->pb_mv_precision_cdf[j][i - MV_PRECISION_HALF_PEL],
                    FLEX_MV_COSTS_SIZE, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->jmvd_scale_mode_cost,
            fc->jmvd_scale_mode_cdf,
            JOINT_NEWMV_SCALE_FACTOR_CNT, NULL);
        av2_cost_tokens_from_cdf(mode_costs->jmvd_amvd_scale_mode_cost,
            fc->jmvd_amvd_scale_mode_cdf,
            JOINT_AMVD_SCALE_FACTOR_CNT, NULL);

        for (i = 0; i < NUM_CTX_IS_JOINT; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->inter_compound_mode_is_joint_cost[i],
                fc->inter_compound_mode_is_joint_cdf[i],
                NUM_OPTIONS_IS_JOINT, NULL);
        }
        for (i = 0; i < NUM_CTX_NON_JOINT_TYPE; ++i) {
            av2_cost_tokens_from_cdf(
                mode_costs->inter_compound_mode_non_joint_type_cost[i],
                fc->inter_compound_mode_non_joint_type_cdf[i],
                NUM_OPTIONS_NON_JOINT_TYPE, NULL);
        }

        for (i = 0; i < INTER_MODE_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(
                mode_costs->inter_compound_mode_same_refs_cost[i],
                fc->inter_compound_mode_same_refs_cdf[i],
                INTER_COMPOUND_SAME_REFS_TYPES, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->compound_type_cost,
            fc->compound_type_cdf, MASKED_COMPOUND_TYPES,
            NULL);

        av2_cost_tokens_from_cdf(mode_costs->wedge_quad_cost, fc->wedge_quad_cdf,
            WEDGE_QUADS, NULL);
        for (i = 0; i < WEDGE_QUADS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->wedge_angle_cost[i],
                fc->wedge_angle_cdf[i], QUAD_WEDGE_ANGLES, NULL);
        }
        av2_cost_tokens_from_cdf(mode_costs->wedge_dist_cost, fc->wedge_dist_cdf,
            NUM_WEDGE_DIST, NULL);
        av2_cost_tokens_from_cdf(mode_costs->wedge_dist_cost2, fc->wedge_dist_cdf2,
            NUM_WEDGE_DIST, NULL);

        for (i = 0; i < BLOCK_SIZE_GROUPS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->interintra_cost[i],
                fc->interintra_cdf[i], 2, NULL);
            av2_cost_tokens_from_cdf(mode_costs->interintra_mode_cost[i],
                fc->interintra_mode_cdf[i], INTERINTRA_MODES,
                NULL);
            av2_cost_tokens_from_cdf(mode_costs->warp_interintra_cost[i],
                fc->warp_interintra_cdf[i], 2, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->wedge_interintra_cost,
            fc->wedge_interintra_cdf, 2, NULL);

        for (i = 0; i < NUM_REFINEMV_CTX; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->refinemv_flag_cost[i],
                fc->refinemv_flag_cdf[i], REFINEMV_NUM_MODES,
                NULL);
        }

        for (i = 0; i < WARP_CAUSAL_MODE_CTX; i++) {
            av2_cost_tokens_from_cdf(mode_costs->warp_causal_cost[i],
                fc->warp_causal_cdf[i], 2, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->warpmv_with_mvd_flag_cost,
            fc->warpmv_with_mvd_flag_cdf, 2, NULL);

        for (i = BLOCK_8X8; i < BLOCK_SIZES_ALL; i++) {
            av2_cost_tokens_from_cdf(mode_costs->warp_precision_idx_cost[i],
                fc->warp_precision_idx_cdf[i],
                NUM_WARP_PRECISION_MODES, NULL);
        }

        for (i = 0; i < 3; i++) {
            for (j = 0; j < WARP_REF_CONTEXTS; j++) {
                av2_cost_tokens_from_cdf(mode_costs->warp_ref_idx_cost[i][j],
                    fc->warp_ref_idx_cdf[i][j], 2, NULL);
            }
        }

        for (i = 0; i < 2; i++) {
            av2_cost_tokens_from_cdf(mode_costs->warp_delta_param_cost[i],
                fc->warp_delta_param_cdf[i],
                WARP_DELTA_NUMSYMBOLS_LOW, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->warp_param_sign_cost,
            fc->warp_param_sign_cdf, 2, NULL);
        for (i = 0; i < 2; i++) {
            av2_cost_tokens_from_cdf(mode_costs->warp_delta_param_high_cost[i],
                fc->warp_delta_param_high_cdf[i],
                WARP_DELTA_NUMSYMBOLS_HIGH, NULL);
        }

        for (i = 0; i < WARP_EXTEND_CTX; i++) {
            av2_cost_tokens_from_cdf(mode_costs->warp_extend_cost[i],
                fc->warp_extend_cdf[i], 2, NULL);
        }

        av2_cost_tokens_from_cdf(mode_costs->bawp_flg_cost[0], fc->bawp_cdf[0], 2,
            NULL);
        av2_cost_tokens_from_cdf(mode_costs->bawp_flg_cost[1], fc->bawp_cdf[1], 2,
            NULL);
        for (i = 0; i < BAWP_SCALES_CTX_COUNT; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->explicit_bawp_cost[i],
                fc->explicit_bawp_cdf[i], 2, NULL);
        }
        av2_cost_tokens_from_cdf(mode_costs->explicit_bawp_scale_cost,
            fc->explicit_bawp_scale_cdf,
            EXPLICIT_BAWP_SCALE_CNT, NULL);

        for (i = 0; i < COMP_GROUP_IDX_CONTEXTS; ++i) {
            av2_cost_tokens_from_cdf(mode_costs->comp_group_idx_cost[i],
                fc->comp_group_idx_cdf[i], 2, NULL);
        }
        for (j = 0; j < MAX_CWP_CONTEXTS; j++) {
            for (i = 0; i < MAX_CWP_NUM - 1; ++i) {
                av2_cost_tokens_from_cdf(mode_costs->cwp_idx_cost[j][i],
                    fc->cwp_idx_cdf[j][i], 2, NULL);
            }
        }
    }
}

void av2_fill_lr_rates(ModeCosts* mode_costs, FRAME_CONTEXT* fc) {
    for (int c = 0; c < MAX_LR_FLEX_SWITCHABLE_BITS; ++c)
        for (int p = 0; p < MAX_MB_PLANE; ++p)
            av2_cost_tokens_from_cdf(mode_costs->switchable_flex_restore_cost[c][p],
                fc->switchable_flex_restore_cdf[c][p], 2, NULL);
    av2_cost_tokens_from_cdf(mode_costs->wienerns_restore_cost,
        fc->wienerns_restore_cdf, 2, NULL);
    for (int c = 0; c < 2; ++c)
        av2_cost_tokens_from_cdf(mode_costs->wienerns_length_cost[c],
            fc->wienerns_length_cdf[c], 2, NULL);
    av2_cost_tokens_from_cdf(mode_costs->wienerns_uv_sym_cost,
        fc->wienerns_uv_sym_cdf, 2, NULL);
    for (int c = 0; c < WIENERNS_4PART_CTX_MAX; ++c)
        av2_cost_tokens_from_cdf(mode_costs->wienerns_4part_cost[c],
            fc->wienerns_4part_cdf[c], 4, NULL);
    av2_cost_tokens_from_cdf(mode_costs->pc_wiener_restore_cost,
        fc->pc_wiener_restore_cdf, 2, NULL);
    // Bit cost for parameter to designate whether unit coeffs are merged.
    mode_costs->merged_param_cost[0] = av2_cost_literal(1);
    mode_costs->merged_param_cost[1] = av2_cost_literal(1);
}

void av2_fill_coeff_costs(CoeffCosts *coeff_costs, FRAME_CONTEXT *fc,
                          const int num_planes) {
    // Look-up table to retrieve data from precomputed cost array
    static const uint8_t trel_abslev[15][4] = {
        { 2, 1, 1, 2 },  // qIdx=1
        { 2, 3, 1, 2 },  // qidx=2
        { 2, 3, 3, 2 },  // qidx=3
        { 2, 3, 3, 4 },  // qidx=4
        { 4, 3, 3, 4 },  // qidx=5
        { 4, 5, 3, 4 },  // qidx=6
        { 4, 5, 5, 4 },  // qidx=7
        { 4, 5, 5, 6 },  // qidx=8
        { 6, 5, 5, 6 },  // qidx=9
        { 6, 7, 5, 6 },  // qidx=10
        { 6, 7, 7, 6 },  // qidx=11
        { 6, 7, 7, 8 },  // qidx=12
        { 8, 7, 7, 8 },  // qidx=13
        { 8, 9, 7, 8 },  // qidx=14
        { 8, 9, 9, 8 },  // qidx=15
    };
    const int nplanes = AVMMIN(num_planes, PLANE_TYPES);
    for (int eob_multi_size = 0; eob_multi_size < 7; ++eob_multi_size) {
        for (int plane = 0; plane < nplanes; ++plane) {
            LV_MAP_EOB_COST *pcost =
                &coeff_costs->eob_costs[eob_multi_size][plane];
            {
                for (int is_inter = 0; is_inter < 2; is_inter++) {
                    int pl_ctx = get_eob_plane_ctx(plane, is_inter);
                    int nsymb = 0;
                    // pcdf init'd to NULL to silence compiler warning
                    avm_cdf_prob* pcdf = NULL;
                    switch (eob_multi_size) {
                    case 0:
                        pcdf = fc->eob_flag_cdf16[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 6;
                        break;
                    case 1:
                        pcdf = fc->eob_flag_cdf32[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 5;
                        break;
                    case 2:
                        pcdf = fc->eob_flag_cdf64[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 4;
                        break;
                    case 3:
                        pcdf = fc->eob_flag_cdf128[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 3;
                        break;
                    case 4:
                        pcdf = fc->eob_flag_cdf256[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 3;
                        break;
                    case 5:
                        pcdf = fc->eob_flag_cdf512[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 3;
                        break;
                    case 6:
                        pcdf = fc->eob_flag_cdf1024[pl_ctx];
                        nsymb = EOB_MAX_SYMS - 3;
                        break;
                    default: assert(0 && "Invalid eob_multi_size");
                    }
                    av2_cost_tokens_from_cdf(pcost->eob_cost[is_inter], pcdf,
                                             nsymb, NULL);
                }
            }
        }
    }
    for (int tx_size = 0; tx_size < TX_SIZES; ++tx_size) {
        for (int plane = 0; plane < nplanes; ++plane) {
            LV_MAP_COEFF_COST *pcost =
                &coeff_costs->coeff_costs[tx_size][plane];

            for (int ctx = 0; ctx < TXB_SKIP_CONTEXTS; ++ctx) {
                av2_cost_tokens_from_cdf(pcost->txb_skip_cost[0][ctx],
                                         fc->txb_skip_cdf[0][tx_size][ctx], 2,
                                         NULL);
                av2_cost_tokens_from_cdf(pcost->txb_skip_cost[1][ctx],
                                         fc->txb_skip_cdf[1][tx_size][ctx], 2,
                                         NULL);
            }

            for (int ctx = 0; ctx < V_TXB_SKIP_CONTEXTS; ++ctx)
                av2_cost_tokens_from_cdf(pcost->v_txb_skip_cost[ctx],
                                         fc->v_txb_skip_cdf[ctx], 2, NULL);
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx)
                av2_cost_tokens_from_cdf(pcost->base_lf_eob_cost_uv[ctx],
                                         fc->coeff_base_lf_eob_uv_cdf[ctx],
                                         LF_BASE_SYMBOLS - 1, NULL);
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx)
                av2_cost_tokens_from_cdf(pcost->base_eob_cost_uv[ctx],
                                         fc->coeff_base_eob_uv_cdf[ctx], 3,
                                         NULL);
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx)
                av2_cost_tokens_from_cdf(
                    pcost->base_eob_cost[ctx],
                    fc->coeff_base_eob_cdf[tx_size][ctx], 3, NULL);

            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx)
                av2_cost_tokens_from_cdf(
                    pcost->base_lf_eob_cost[ctx],
                    fc->coeff_base_lf_eob_cdf[tx_size][ctx],
                    LF_BASE_SYMBOLS - 1, NULL);
            for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS; ++ctx) {
                for (int q_i = 0; q_i < TCQ_CTXS; q_i++) {
                    av2_cost_tokens_from_cdf(
                        pcost->base_lf_cost[ctx][q_i],
                        fc->coeff_base_lf_cdf[tx_size][ctx][q_i],
                        LF_BASE_SYMBOLS, NULL);
                }
            }
            for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS_UV; ++ctx) {
                av2_cost_tokens_from_cdf(pcost->base_lf_cost_uv[ctx],
                                         fc->coeff_base_lf_uv_cdf[ctx],
                                         LF_BASE_SYMBOLS, NULL);
            }
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS; ++ctx) {
                for (int q_i = 0; q_i < TCQ_CTXS; q_i++) {
                    av2_cost_tokens_from_cdf(
                        pcost->base_cost[ctx][q_i],
                        fc->coeff_base_cdf[tx_size][ctx][q_i], 4, NULL);
                }
            }
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_UV; ++ctx) {
                av2_cost_tokens_from_cdf(pcost->base_cost_uv[ctx],
                                         fc->coeff_base_uv_cdf[ctx], 4, NULL);
            }
            // Rearrange costs into base_cost_zero[] array for quicker access.
            for (int q_i = 0; q_i < TCQ_CTXS; q_i++) {
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS; ++ctx) {
                    pcost->base_cost_zero[q_i][ctx] =
                        pcost->base_cost[ctx][q_i][0];
                }
            }
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_UV; ++ctx) {
                pcost->base_cost_uv_zero[ctx] = pcost->base_cost_uv[ctx][0];
            }

            // Rearrange costs into base_lf_cost_zero[] array for quicker access.
            for (int q_i = 0; q_i < TCQ_CTXS; q_i++) {
                for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS; ++ctx) {
                    pcost->base_lf_cost_zero[q_i][ctx] =
                        pcost->base_lf_cost[ctx][q_i][0];
                }
            }
            for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS_UV; ++ctx) {
                pcost->base_lf_cost_uv_zero[ctx] =
                    pcost->base_lf_cost_uv[ctx][0];
            }

            // Precompute some base_costs for trellis, interleaved for quick access.
            for (int idx = 0; idx < 5; idx++) {
                int a0 = AVMMIN(trel_abslev[idx][0], 3);
                int a1 = AVMMIN(trel_abslev[idx][1], 3);
                int a2 = AVMMIN(trel_abslev[idx][2], 3);
                int a3 = AVMMIN(trel_abslev[idx][3], 3);
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS; ++ctx) {
                    // Q0, absLev 0 / 2
                    pcost->base_cost_low_tbl[idx][ctx][0][0] =
                        pcost->base_cost[ctx][0][a0] + av2_cost_literal(1);
                    pcost->base_cost_low_tbl[idx][ctx][0][1] =
                        pcost->base_cost[ctx][0][a2] + av2_cost_literal(1);
                    // Q1, absLev 1 / 3
                    pcost->base_cost_low_tbl[idx][ctx][1][0] =
                        pcost->base_cost[ctx][1][a1] + av2_cost_literal(1);
                    pcost->base_cost_low_tbl[idx][ctx][1][1] =
                        pcost->base_cost[ctx][1][a3] + av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx) {
                    // EOB coeff, absLev 0 / 2
                    pcost->base_eob_cost_tbl[idx][ctx][0] =
                        pcost->base_eob_cost[ctx][a0 - 1] + av2_cost_literal(1);
                    pcost->base_eob_cost_tbl[idx][ctx][1] =
                        pcost->base_eob_cost[ctx][a2 - 1] + av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_UV; ++ctx) {
                    // UV coeffs, absLev 0 / 2
                    pcost->base_cost_uv_low_tbl[idx][ctx][0] =
                        pcost->base_cost_uv[ctx][a0] + av2_cost_literal(1);
                    pcost->base_cost_uv_low_tbl[idx][ctx][1] =
                        pcost->base_cost_uv[ctx][a2] + av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx) {
                    // UV EOB coeff, absLev 0 / 2
                    pcost->base_eob_cost_uv_tbl[idx][ctx][0] =
                        pcost->base_eob_cost_uv[ctx][a0 - 1] +
                        av2_cost_literal(1);
                    pcost->base_eob_cost_uv_tbl[idx][ctx][1] =
                        pcost->base_eob_cost_uv[ctx][a2 - 1] +
                        av2_cost_literal(1);
                }
            }
            for (int idx = 0; idx < 9; idx++) {
                int max = LF_BASE_SYMBOLS - 1;
                int a0 = AVMMIN(trel_abslev[idx][0], max);
                int a1 = AVMMIN(trel_abslev[idx][1], max);
                int a2 = AVMMIN(trel_abslev[idx][2], max);
                int a3 = AVMMIN(trel_abslev[idx][3], max);
                for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS; ++ctx) {
                    // Q0, absLev 0 / 2
                    pcost->base_lf_cost_low_tbl[idx][ctx][0][0] =
                        pcost->base_lf_cost[ctx][0][a0] + av2_cost_literal(1);
                    pcost->base_lf_cost_low_tbl[idx][ctx][0][1] =
                        pcost->base_lf_cost[ctx][0][a2] + av2_cost_literal(1);
                    // Q1, absLev 1 / 3
                    pcost->base_lf_cost_low_tbl[idx][ctx][1][0] =
                        pcost->base_lf_cost[ctx][1][a1] + av2_cost_literal(1);
                    pcost->base_lf_cost_low_tbl[idx][ctx][1][1] =
                        pcost->base_lf_cost[ctx][1][a3] + av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx) {
                    // EOB coeff, absLev 0 / 2
                    pcost->base_lf_eob_cost_tbl[idx][ctx][0] =
                        pcost->base_lf_eob_cost[ctx][a0 - 1] +
                        av2_cost_literal(1);
                    pcost->base_lf_eob_cost_tbl[idx][ctx][1] =
                        pcost->base_lf_eob_cost[ctx][a2 - 1] +
                        av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < LF_SIG_COEF_CONTEXTS_UV; ++ctx) {
                    // LF UV Coeffs, absLev 0 / 2
                    pcost->base_lf_cost_uv_low_tbl[idx][ctx][0] =
                        pcost->base_lf_cost_uv[ctx][a0] + av2_cost_literal(1);
                    pcost->base_lf_cost_uv_low_tbl[idx][ctx][1] =
                        pcost->base_lf_cost_uv[ctx][a2] + av2_cost_literal(1);
                }
                for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_EOB; ++ctx) {
                    // UV EOB coeff, absLev 0 / 2
                    pcost->base_lf_eob_cost_uv_tbl[idx][ctx][0] =
                        pcost->base_lf_eob_cost_uv[ctx][a0 - 1] +
                        av2_cost_literal(1);
                    pcost->base_lf_eob_cost_uv_tbl[idx][ctx][1] =
                        pcost->base_lf_eob_cost_uv[ctx][a2 - 1] +
                        av2_cost_literal(1);
                }
            }
            for (int ctx = 0; ctx < SIG_COEF_CONTEXTS_BOB; ++ctx)
                av2_cost_tokens_from_cdf(
                    pcost->base_bob_cost[ctx],
                    fc->coeff_base_bob_cdf[AVMMIN(tx_size, TX_16X16)][ctx], 3,
                    NULL);
            for (int ctx = 0; ctx < EOB_COEF_CONTEXTS; ++ctx)
                av2_cost_tokens_from_cdf(pcost->eob_extra_cost[ctx],
                                         fc->eob_extra_cdf, 2, NULL);
            for (int gr = 0; gr < DC_SIGN_GROUPS; ++gr) {
                for (int ctx = 0; ctx < DC_SIGN_CONTEXTS; ++ctx) {
                    if (plane == PLANE_TYPE_Y) {
                        av2_cost_tokens_from_cdf(
                            pcost->dc_sign_cost[gr][ctx],
                            fc->dc_sign_cdf[plane][gr][ctx], 2, NULL);
                    } else {
                        pcost->dc_sign_cost[gr][ctx][0] = av2_cost_literal(1);
                        pcost->dc_sign_cost[gr][ctx][1] = av2_cost_literal(1);
                    }
                }
            }
            if (plane == PLANE_TYPE_UV) {
                for (int ii = 0; ii < CROSS_COMPONENT_CONTEXTS; ++ii)
                    for (int ctx = 0; ctx < DC_SIGN_CONTEXTS; ++ctx) {
                        pcost->v_dc_sign_cost[ii][ctx][0] =
                            av2_cost_literal(1);
                        pcost->v_dc_sign_cost[ii][ctx][1] =
                            av2_cost_literal(1);
                    }
            }

            for (int ctx = 0; ctx < LEVEL_CONTEXTS_UV; ++ctx) {
                int br_rate_cctx[BR_CDF_SIZE];
                int prev_cost_cctx = 0;
                int ii, jj;
                av2_cost_tokens_from_cdf(br_rate_cctx,
                                         fc->coeff_br_uv_cdf[ctx], BR_CDF_SIZE,
                                         NULL);
                for (ii = 0; ii < COEFF_BASE_RANGE;
                     ii += BR_CDF_SIZE - 1) {
                    for (jj = 0; jj < BR_CDF_SIZE - 1; jj++) {
                        pcost->lps_cost_uv[ctx][ii + jj] =
                            prev_cost_cctx + br_rate_cctx[jj];
                    }
                    prev_cost_cctx += br_rate_cctx[jj];
                }
                pcost->lps_cost_uv[ctx][ii] = prev_cost_cctx;
            }
            for (int ctx = 0; ctx < LEVEL_CONTEXTS_UV; ++ctx) {
                pcost->lps_cost_uv[ctx][0 + COEFF_BASE_RANGE + 1] =
                    pcost->lps_cost_uv[ctx][0];
                for (int ii = 1; ii <= COEFF_BASE_RANGE; ++ii) {
                    pcost->lps_cost_uv[ctx][ii + COEFF_BASE_RANGE + 1] =
                        pcost->lps_cost_uv[ctx][ii] -
                        pcost->lps_cost_uv[ctx][ii - 1];
                }
            }

            for (int ctx = 0; ctx < LF_LEVEL_CONTEXTS; ++ctx) {
                int br_lf_rate[BR_CDF_SIZE];
                int prev_cost_lf = 0;
                int ii, jj;
                av2_cost_tokens_from_cdf(br_lf_rate,
                                         fc->coeff_br_lf_cdf[ctx], BR_CDF_SIZE,
                                         NULL);
                for (ii = 0; ii < COEFF_BASE_RANGE;
                     ii += BR_CDF_SIZE - 1) {
                    for (jj = 0; jj < BR_CDF_SIZE - 1; jj++) {
                        pcost->lps_lf_cost[ctx][ii + jj] =
                            prev_cost_lf + br_lf_rate[jj];
                    }
                    prev_cost_lf += br_lf_rate[jj];
                }
                pcost->lps_lf_cost[ctx][ii] = prev_cost_lf;
            }
            for (int ctx = 0; ctx < LF_LEVEL_CONTEXTS; ++ctx) {
                pcost->lps_lf_cost[ctx][0 + COEFF_BASE_RANGE + 1] =
                    pcost->lps_lf_cost[ctx][0];
                for (int ii = 1; ii <= COEFF_BASE_RANGE; ++ii) {
                    pcost->lps_lf_cost[ctx][ii + COEFF_BASE_RANGE + 1] =
                        pcost->lps_lf_cost[ctx][ii] -
                        pcost->lps_lf_cost[ctx][ii - 1];
                }
            }
            for (int ctx = 0; ctx < LEVEL_CONTEXTS; ++ctx) {
                int br_rate[BR_CDF_SIZE];
                int prev_cost = 0;
                int ii, jj;
                av2_cost_tokens_from_cdf(br_rate, fc->coeff_br_cdf[ctx],
                                         BR_CDF_SIZE, NULL);
                for (ii = 0; ii < COEFF_BASE_RANGE;
                     ii += BR_CDF_SIZE - 1) {
                    for (jj = 0; jj < BR_CDF_SIZE - 1; jj++) {
                        pcost->lps_cost[ctx][ii + jj] =
                            prev_cost + br_rate[jj];
                    }
                    prev_cost += br_rate[jj];
                }
                pcost->lps_cost[ctx][ii] = prev_cost;
            }
            for (int ctx = 0; ctx < LEVEL_CONTEXTS; ++ctx) {
                pcost->lps_cost[ctx][0 + COEFF_BASE_RANGE + 1] =
                    pcost->lps_cost[ctx][0];
                for (int ii = 1; ii <= COEFF_BASE_RANGE; ++ii) {
                    pcost->lps_cost[ctx][ii + COEFF_BASE_RANGE + 1] =
                        pcost->lps_cost[ctx][ii] -
                        pcost->lps_cost[ctx][ii - 1];
                }
            }
            // Precalc mid costs for default region.
            for (int idx = 0; idx < 5 + 2 * COEFF_BASE_RANGE; idx++) {
                int a0 = get_low_range(trel_abslev[idx][0], 0);
                int a1 = get_low_range(trel_abslev[idx][1], 0);
                int a2 = get_low_range(trel_abslev[idx][2], 0);
                int a3 = get_low_range(trel_abslev[idx][3], 0);
                for (int ctx = 0; ctx < LEVEL_CONTEXTS; ++ctx) {
                    // Q0, absLev 0 / 2
                    pcost->mid_cost_tbl[idx][ctx][0][0] =
                        a0 < 0 ? 0 : pcost->lps_cost[ctx][a0];
                    pcost->mid_cost_tbl[idx][ctx][0][1] =
                        a2 < 0 ? 0 : pcost->lps_cost[ctx][a2];
                    // Q1, absLev 1 / 3
                    pcost->mid_cost_tbl[idx][ctx][1][0] =
                        a1 < 0 ? 0 : pcost->lps_cost[ctx][a1];
                    pcost->mid_cost_tbl[idx][ctx][1][1] =
                        a3 < 0 ? 0 : pcost->lps_cost[ctx][a3];
                }
            }
            // Precalc mid costs for LF region.
            for (int idx = 0; idx < 9 + 2 * COEFF_BASE_RANGE; idx++) {
                int a0 = get_low_range(trel_abslev[idx][0], 1);
                int a1 = get_low_range(trel_abslev[idx][1], 1);
                int a2 = get_low_range(trel_abslev[idx][2], 1);
                int a3 = get_low_range(trel_abslev[idx][3], 1);
                for (int ctx = 0; ctx < LF_LEVEL_CONTEXTS; ++ctx) {
                    // Q0, absLev 0 / 2
                    pcost->mid_lf_cost_tbl[idx][ctx][0][0] =
                        a0 < 0 ? 0 : pcost->lps_lf_cost[ctx][a0];
                    pcost->mid_lf_cost_tbl[idx][ctx][0][1] =
                        a2 < 0 ? 0 : pcost->lps_lf_cost[ctx][a2];
                    // Q1, absLev 1 / 3
                    pcost->mid_lf_cost_tbl[idx][ctx][1][0] =
                        a1 < 0 ? 0 : pcost->lps_lf_cost[ctx][a1];
                    pcost->mid_lf_cost_tbl[idx][ctx][1][1] =
                        a3 < 0 ? 0 : pcost->lps_lf_cost[ctx][a3];
                }
            }
        }
    }

    for (int tx_size = 0; tx_size < TX_SIZES; ++tx_size) {
        int plane = PLANE_TYPE_Y;
        int tx_size_ctx = AVMMIN(tx_size, TX_16X16);
        LV_MAP_COEFF_COST *pcost =
            &coeff_costs->coeff_costs[tx_size][plane];
        for (int ctx = 0; ctx < IDTX_SIG_COEF_CONTEXTS; ++ctx)
            av2_cost_tokens_from_cdf(
                pcost->idtx_base_cost[ctx],
                fc->coeff_base_cdf_idtx[tx_size_ctx][ctx], 4, NULL);
        for (int ctx = 0; ctx < IDTX_SIG_COEF_CONTEXTS; ++ctx) {
            pcost->idtx_base_cost[ctx][4] = 0;
            pcost->idtx_base_cost[ctx][5] = pcost->idtx_base_cost[ctx][1] +
                                            av2_cost_literal(1) -
                                            pcost->idtx_base_cost[ctx][0];
            pcost->idtx_base_cost[ctx][6] =
                pcost->idtx_base_cost[ctx][2] - pcost->idtx_base_cost[ctx][1];
            pcost->idtx_base_cost[ctx][7] =
                pcost->idtx_base_cost[ctx][3] - pcost->idtx_base_cost[ctx][2];
        }
        for (int ctx = 0; ctx < IDTX_SIGN_CONTEXTS; ++ctx)
            av2_cost_tokens_from_cdf(pcost->idtx_sign_cost[ctx],
                                     fc->idtx_sign_cdf[tx_size_ctx][ctx], 2,
                                     NULL);
        for (int ctx = 0; ctx < IDTX_LEVEL_CONTEXTS; ++ctx) {
            int br_rate_skip[BR_CDF_SIZE];
            int prev_cost_skip = 0;
            int ii, jj;
            av2_cost_tokens_from_cdf(
                br_rate_skip, fc->coeff_br_cdf_idtx[tx_size_ctx][ctx],
                BR_CDF_SIZE, NULL);
            for (ii = 0; ii < COEFF_BASE_RANGE; ii += BR_CDF_SIZE - 1) {
                for (jj = 0; jj < BR_CDF_SIZE - 1; jj++) {
                    pcost->lps_cost_skip[ctx][ii + jj] =
                        prev_cost_skip + br_rate_skip[jj];
                }
                prev_cost_skip += br_rate_skip[jj];
            }
            pcost->lps_cost_skip[ctx][ii] = prev_cost_skip;
        }
        for (int ctx = 0; ctx < IDTX_LEVEL_CONTEXTS; ++ctx) {
            pcost->lps_cost_skip[ctx][0 + COEFF_BASE_RANGE + 1] =
                pcost->lps_cost_skip[ctx][0];
            for (int ii = 1; ii <= COEFF_BASE_RANGE; ++ii) {
                pcost->lps_cost_skip[ctx][ii + COEFF_BASE_RANGE + 1] =
                    pcost->lps_cost_skip[ctx][ii] -
                    pcost->lps_cost_skip[ctx][ii - 1];
            }
        }
    }

    {
        const int tx_size = TX_4X4;
        const int plane_type = 0;
        LV_MAP_COEFF_COST *pcost =
            &coeff_costs->coeff_costs[tx_size][plane_type];
        for (int ctx = 0; ctx < COEFF_BASE_PH_CONTEXTS; ++ctx) {
            av2_cost_tokens_from_cdf(pcost->base_ph_cost[ctx],
                                     fc->coeff_base_ph_cdf[ctx],
                                     NUM_BASE_LEVELS + 2, NULL);
        }
    }
}

void av2_fill_dv_costs(IntraBCMvCosts *dv_costs, const FRAME_CONTEXT *fc,
                       MvCosts *mv_costs) {
    for (MvSubpelPrecision pb_mv_precision = 0;
         pb_mv_precision < NUM_MV_PRECISIONS; pb_mv_precision++) {
        av2_build_vq_nmv_cost_table(NULL, &fc->ndvc, pb_mv_precision, dv_costs, 1);
        // Copy values from the dv_costs to the mv_costs
        mv_costs->dv_joint_shell_cost[pb_mv_precision] =
            &dv_costs->dv_joint_shell_cost[pb_mv_precision][0];
        for (int i = 0; i < (MAX_COL_TRUNCATED_UNARY_VAL + 1); i++) {
            for (int j = 0; j < (MAX_COL_TRUNCATED_UNARY_VAL + 1); j++) {
                mv_costs->dv_col_mv_greater_flags_costs[pb_mv_precision][i][j] =
                    dv_costs->dv_col_mv_greater_flags_costs[pb_mv_precision][i][j];
            }
        }

        for (int i = 0; i < NUM_CTX_COL_MV_INDEX; i++) {
            for (int j = 0; j < 2; j++) {
                mv_costs->dv_col_mv_index_cost[pb_mv_precision][i][j] =
                    dv_costs->dv_col_mv_index_cost[pb_mv_precision][i][j];
            }
        }

        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 2; j++) {
                mv_costs->dv_sign_cost[pb_mv_precision][i][j] =
                    dv_costs->dv_sign_cost[pb_mv_precision][i][j];
            }
        }
    }
}

void av2_fill_mv_costs(const FRAME_CONTEXT *fc, int integer_mv,
                       MvSubpelPrecision fr_mv_precision, MvCosts *mv_costs) {
    int mb_precision_set = fr_mv_precision < MV_PRECISION_HALF_PEL
                               ? 0
                               : MV_PRECISION_ONE_EIGHTH_PEL - fr_mv_precision;
    const PRECISION_SET *precision_def =
        &av2_mv_precision_sets[mb_precision_set];
    for (int precision_dx = precision_def->num_precisions - 1;
         precision_dx >= 0; precision_dx--) {
        MvSubpelPrecision pb_mv_prec = precision_def->precision[precision_dx];

        av2_build_vq_nmv_cost_table(mv_costs, &fc->nmvc, pb_mv_prec, NULL, 0);
        (void)integer_mv;
    }
    av2_build_vq_amvd_nmv_cost_table(mv_costs, &fc->nmvc);
    (void)fr_mv_precision;
}

