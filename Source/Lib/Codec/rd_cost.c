/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

/***************************************
* Includes
***************************************/
#include "rd_cost.h"
#include "common_utils.h"
#include "avm_compat/av2/common/cost.h" // av2_cost_literal
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "enc_inter_prediction.h"
#include "full_loop.h"
#include "entropy_coding.h"
#include "avm_compat/av2/common/entropymode.h"
#include "svt_av2_debug_macros.h"
#if USE_AV2_COEFF_COST
#include "avm_compat/av2/encoder/encodetxb.h"
#include "avm_compat/av2/common/txb_common.h"
#endif
#include "avm_compat/av2/common/pred_common.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/common.h"
#include "avm_compat/av2/encoder/palette2.h"
#include "avm_compat/av2/encoder/tokenize.h"
#include "avm_compat/av2/common/intra_dip.h"
#include "avm_compat/av2/encoder/mcomp2.h"
#include "avm_compat/av2/common/cfl.h"
#include "recon_intra.h"

#include <assert.h>

int  svt_aom_allow_intrabc(const FrameHeader* frm_hdr, SliceType slice_type);

MV_JOINT_TYPE svt_av2_get_mv_joint(const Mv* mv) {
    if (mv->y == 0) {
        return mv->x == 0 ? MV_JOINT_ZERO : MV_JOINT_HNZVZ;
    } else {
        return mv->x == 0 ? MV_JOINT_HZVNZ : MV_JOINT_HNZVNZ;
    }
}

static int32_t mv_cost(const Mv* mv, const int32_t* joint_cost, const int32_t* const comp_cost[2]) {
    int32_t jn_c = svt_av2_get_mv_joint(mv);
    int32_t res  = joint_cost[jn_c] + comp_cost[0][CLIP3(MV_LOW, MV_UPP, (const int32_t)mv->y)] +
        comp_cost[1][CLIP3(MV_LOW, MV_UPP, (const int32_t)mv->x)];
    return res;
}

int32_t svt_av2_mv_bit_cost_light(const Mv* mv, const Mv* ref) {
    const uint32_t factor     = 50;
    const uint32_t absmvdiffx = ABS(mv->x - ref->x);
    const uint32_t absmvdiffy = ABS(mv->y - ref->y);
    const uint32_t mv_rate    = 1296 + (factor * (absmvdiffx + absmvdiffy));
    return mv_rate;
}

int32_t svt_av2_mv_bit_cost(const Mv* mv, const Mv* ref, const int32_t* mvjcost, const int32_t* const mvcost[2],
                            int32_t weight) {
    // Restrict the size of the MV diff to be within the max AV1 range.  If the MV diff
    // is outside this range, the diff will index beyond the cost array, causing a seg fault.
    // Both the MVs and the MV diffs should be within the allowable range for accessing the MV cost
    // infrastructure.
    const int32_t x         = MIN(MAX(mv->x - ref->x, MV_LOW), MV_UPP);
    const int32_t y         = MIN(MAX(mv->y - ref->y, MV_LOW), MV_UPP);
    Mv            temp_diff = {{x, y}};

    return ROUND_POWER_OF_TWO(mv_cost(&temp_diff, mvjcost, mvcost) * weight, 7);
}

/////////////////////////////COEFFICIENT CALCULATION //////////////////////////////////////////////

void svt_av2_txb_init_levels_c(const TranLow* const coeff, const int32_t width, const int32_t height,
                               uint8_t* const levels) {
    const int32_t stride = width + SV1_TX_PAD_HOR;
    uint8_t*      ls     = levels;

    memset(levels - SV1_TX_PAD_TOP * stride, 0, sizeof(*levels) * SV1_TX_PAD_TOP * stride);
    memset(levels + stride * height, 0, sizeof(*levels) * (SV1_TX_PAD_BOTTOM * stride + SV1_TX_PAD_END));

    for (int32_t i = 0; i < height; i++) {
        for (int32_t j = 0; j < width; j++) {
            *ls++ = (uint8_t)clamp(abs(coeff[i * width + j]), 0, INT8_MAX);
        }
        for (int32_t j = 0; j < SV1_TX_PAD_HOR; j++) {
            *ls++ = 0;
        }
    }
}

// Transform end of block bit estimation
int get_eob_cost(int eob, const LvMapEobCost* txb_eob_costs, const LvMapCoeffCost* txb_costs, TxClass tx_class) {
    int       eob_extra;
    const int eob_pt        = SV1_get_eob_pos_token(eob, &eob_extra);
    const int eob_multi_ctx = (tx_class == TX_CLASS_2D) ? 0 : 1;
    int       eob_cost      = txb_eob_costs->eob_cost[eob_multi_ctx][eob_pt - 1];

    const int eob_offset_bits = svt_aom_eob_offset_bits[eob_pt];
    if (eob_offset_bits > 0) {
        const int eob_ctx   = eob_pt - 3;
        const int eob_shift = eob_offset_bits - 1;
        const int bit       = (eob_extra & (1 << eob_shift)) ? 1 : 0;
        eob_cost += txb_costs->eob_extra_cost[eob_ctx][bit];
        if (eob_offset_bits > 1) {
            eob_cost += av2_cost_literal(eob_offset_bits - 1);
        }
    }
    return eob_cost;
}

#if USE_AV2_COEFF_COST
// Map the SVT (qcoeff, eob, contexts) into the avm MACROBLOCK view and call the avm
// rate-cost. Used by both the eob==0 (txb-skip) and eob>0 coeff-cost paths below.
// plane index follows the avm convention: PLANE_TYPE_Y->AVM_PLANE_Y, PLANE_TYPE_UV->AVM_PLANE_U
// (Cr is currently costed as U; the validation gate is luma-only).
static uint64_t av2_coeff_cost_marshal(ModeDecisionContext* ctx, PictureControlSet* pcs, const TranLow* const qcoeff,
                                       uint16_t eob, PlaneType plane_type, TxSize transform_size, TxType transform_type,
                                       int16_t txb_skip_ctx, int16_t dc_sign_ctx, bool reduced_transform_set_flag) {
    const AV2_COMMON* const cm    = pcs->ppcs->av2_cm;
    MACROBLOCK* const       x     = ctx->av2x;
    const int               plane = (plane_type == PLANE_TYPE_Y) ? AVM_PLANE_Y : AVM_PLANE_U;

    // The avm cost reads the level/eob/mode rate tables from x; SVT keeps them in the
    // populated md rate-estimation context. Point x at the same tables.
    x->coeff_costs = ctx->md_rate_est_ctx->coeff_costs;
    x->mode_costs  = ctx->md_rate_est_ctx->mode_costs;

    // The avm cost reads coeffs/eob from x->plane[plane] (block 0 => BLOCK_OFFSET 0).
    uint16_t eob_scratch   = eob;
    uint16_t bob_scratch   = 0;
    x->plane[plane].qcoeff = (tran_low_t*)qcoeff;
    x->plane[plane].eobs   = &eob_scratch;
    x->plane[plane].bobs   = &bob_scratch;

    const TXB_CTX txb_ctx = {.txb_skip_ctx = txb_skip_ctx, .dc_sign_ctx = dc_sign_ctx};

    return (uint64_t)av2_cost_coeffs_txb(cm,
                                         x,
                                         plane,
                                         /*block=*/0,
                                         transform_size,
                                         transform_type,
                                         CCTX_NONE,
                                         &txb_ctx,
                                         reduced_transform_set_flag ? 1 : 0);
}
#endif

static INLINE int32_t av1_cost_skip_txb(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                        TxSize transform_size, PlaneType plane_type, int16_t txb_skip_ctx,
                                        PictureControlSet* pcs) {
#if USE_AV2_COEFF_COST
    // eob==0: the avm cost handles the txb-skip symbol (and cctx) internally for eob==0.
    UNUSED(allow_update_cdf);
    UNUSED(ec_ctx);
    return (int32_t)av2_coeff_cost_marshal(
        ctx, pcs, NULL, /*eob=*/0, plane_type, transform_size, DCT_DCT, txb_skip_ctx, /*dc_sign_ctx=*/0, false);
#else
    // TODO: Update cost
    UNUSED(ctx);
    UNUSED(allow_update_cdf);
    UNUSED(ec_ctx);
    UNUSED(transform_size);
    UNUSED(plane_type);
    UNUSED(txb_skip_ctx);
    UNUSED(pcs);
    // return 1 b/c cost can't be 0
    return 1;
#endif
}

// Note: don't call this function when eob is 0.
uint64_t svt_av2_cost_coeffs_txb(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                 ModeDecisionCandidateBuffer* cand_bf, const TranLow* const qcoeff, uint16_t eob,
                                 PlaneType plane_type, TxSize transform_size, TxType transform_type,
                                 int16_t txb_skip_ctx, int16_t dc_sign_ctx, bool reduced_transform_set_flag,
                                 PictureControlSet* pcs)

{
#if USE_AV2_COEFF_COST
    UNUSED(allow_update_cdf);
    UNUSED(ec_ctx);
    UNUSED(cand_bf);
    return av2_coeff_cost_marshal(ctx,
                                  pcs,
                                  qcoeff,
                                  eob,
                                  plane_type,
                                  transform_size,
                                  transform_type,
                                  txb_skip_ctx,
                                  dc_sign_ctx,
                                  reduced_transform_set_flag);
#else
    // TODO: Update coeff costs after adding new quantization/coding
    UNUSED(ctx);
    UNUSED(allow_update_cdf);
    UNUSED(ec_ctx);
    UNUSED(cand_bf);
    UNUSED(qcoeff);
    UNUSED(eob);
    UNUSED(plane_type);
    UNUSED(transform_size);
    UNUSED(transform_type);
    UNUSED(txb_skip_ctx);
    UNUSED(dc_sign_ctx);
    UNUSED(reduced_transform_set_flag);
    UNUSED(pcs);
    // return 1 b/c cost can't be 0
    return 1;
#endif
}

uint64_t svt_aom_get_intra_uv_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        ModeDecisionCandidateBuffer* cand_bf, bool use_accurate_cfl) {
    // TODO: Update chroma fast rate
    UNUSED(pcs);
    UNUSED(ctx);
    UNUSED(cand_bf);
    UNUSED(use_accurate_cfl);
    // return 1 b/c cost can't be 0
    return 1;
}

static AVM_INLINE void estimate_ref_frame_costs(const AV2_COMMON* cm, const MACROBLOCKD* xd,
                                                const ModeCosts* mode_costs, unsigned int* ref_costs_single,
                                                unsigned int (*ref_costs_comp)[MAX_COMPOUND_REF_INDEX]) {
    // Get rate cost for single refs
    const int n_refs = cm->ref_frames_info.num_total_refs;
    for (int i = 0; i < n_refs; i++) {
        if (cm->bru.enabled && i == cm->bru.update_ref_idx) {
            ref_costs_single[i] = INT_MAX; // set bru ref cost max to prevent
            // inter pred from bru ref frames
            continue;
        }
        for (int j = 0; j <= AVMMIN(i, n_refs - 2); j++) {
            if (cm->bru.enabled && j == cm->bru.update_ref_idx) {
                continue;
            }
            avm_cdf_prob ctx = av2_get_ref_pred_context(xd, j, n_refs);
            const int    bit = i == j;
            ref_costs_single[i] += mode_costs->single_ref_cost[ctx][j][bit];
        }
    }

    for (int i = n_refs; i < INTER_REFS_PER_FRAME; i++) {
        ref_costs_single[i] = INT_MAX;
    }

    // If compound is allowed, get rate cost for compound refs
    if (cm->current_frame.reference_mode != SINGLE_REFERENCE) {
        for (int i = 0; i < MAX_COMPOUND_REF_INDEX; i++) {
            for (int j = 0; j < MAX_COMPOUND_REF_INDEX; j++) {
                ref_costs_comp[i][j] = INT_MAX;
            }
        }

        int use_same_ref_comp = cm->ref_frames_info.num_same_ref_compound > 0;
        for (int i = 0; i < n_refs + use_same_ref_comp - 1; i++) {
            if (i >= RANKED_REF0_TO_PRUNE) {
                break;
            }
            if (cm->bru.enabled && i == cm->bru.update_ref_idx) {
                continue;
            }
            if (i == n_refs - 1 && i >= cm->ref_frames_info.num_same_ref_compound) {
                break;
            }
            int prev_cost =
                0; // base_cost; // in libavm, they include intra_inter and tip_mode cost in base_cost, we compute it separately.
            for (int j = 0; j < n_refs; j++) {
                int implicit_ref0_bit = j >= RANKED_REF0_TO_PRUNE - 1 ||
                    (i == j && i < cm->ref_frames_info.num_same_ref_compound &&
                     i + 1 >= cm->ref_frames_info.num_same_ref_compound && i >= n_refs - 2);
                int implicit_ref0_ref1_bits = j >= n_refs - 2 && j >= cm->ref_frames_info.num_same_ref_compound;
                if (j <= i) {
                    if (cm->bru.enabled && j == cm->bru.update_ref_idx) {
                        continue;
                    }
                    // Keep track of the cost to encode the first reference
                    avm_cdf_prob ctx = av2_get_ref_pred_context(xd, j, n_refs);
                    const int    bit = i == j;
                    if (!implicit_ref0_bit && !implicit_ref0_ref1_bits) {
                        prev_cost += mode_costs->comp_ref0_cost[ctx][j][bit];
                    }
                }
                if (j > i || (j == i && i < cm->ref_frames_info.num_same_ref_compound)) {
                    // Assign the cost of signaling both references
                    ref_costs_comp[i][j] = prev_cost;
                    if (j < n_refs - 1) {
                        if (cm->bru.enabled && j == cm->bru.update_ref_idx) {
                            ref_costs_comp[i][j] = INT_MAX;
                            ref_costs_comp[j][i] = INT_MAX;
                            continue;
                        }
                        avm_cdf_prob ctx      = av2_get_ref_pred_context(xd, j, n_refs);
                        const int    bit_type = av2_get_compound_ref_bit_type(&cm->ref_frames_info, i, j);
                        if (cm->bru.enabled && (i == cm->bru.update_ref_idx || j == cm->bru.update_ref_idx)) {
                            continue;
                        }
                        ref_costs_comp[i][j] += mode_costs->comp_ref1_cost[ctx][bit_type][j][1];
                        // Maintain the cost of sending a 0 bit for the 2nd reference to
                        // be used in the next iteration.
                        prev_cost += mode_costs->comp_ref1_cost[ctx][bit_type][j][0];
                    }
                }
            }
        }
    }
}

// corresponds to read_intrabc_info in section 5.20.5.4 of the spec
static int get_intrabc_info_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs,
                                 const IntraBCMvCosts* dv_costs) {
    int rate = 0;
    rate += mode_costs->intrabc_mode_cost[mbmi->intrabc_mode];
    rate += av2_get_intrabc_drl_idx_cost(cm->features.max_bvp_drl_bits + 1, mbmi->intrabc_drl_idx);

    if (is_intraBC_bv_precision_active(cm, mbmi->intrabc_mode)) {
        int index = av2_intraBc_precision_to_index[mbmi->pb_mv_precision];
        assert(index < av2_intraBc_precision_sets.num_precisions);
        rate += mode_costs->intrabc_bv_precision_cost[0][index];
    }

    if (!mbmi->intrabc_mode) {
        const int_mv default_dv_ref = mbmi->ref_bv;
        MV           dv             = mbmi->mv[0].as_mv;
        rate += av2_intrabc_mv_bit_cost(
            &dv, &default_dv_ref.as_mv, dv_costs, MV_COST_WEIGHT_SUB, mbmi->pb_mv_precision);
    }

    if (av2_allow_intrabc_morph_pred(cm)) {
        const int morph_pred_ctx = get_morph_pred_ctx(xd);
        rate += mode_costs->morph_pred_cost[morph_pred_ctx][mbmi->morph_pred];
    }
    return rate;
}

// corresponds to read_intra_uv_mode in section 5.20.5.6 of the spec (get_uv_mode_cost in libavm)
// also include read_cfl_alphas in section 5.20.7.32 of the spec (see av2_rd_pick_intra_sbuv_mode in libavm)
int intra_uv_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    int rate = 0;

    // CFL is not known when setting the fast rate in MDS0, so the rate should be that of CFL not used.
    // CFL rate cost should be updated in MDS3.
    if (is_cfl_allowed(cm->seq_params.enable_cfl_intra, xd) || is_mhccp_allowed(cm, xd)) {
        const int cfl_ctx = get_cfl_ctx(xd);
        if (mbmi->uv_mode == UV_CFL_PRED) {
            rate += mode_costs->cfl_mode_cost[cfl_ctx][1];

            // Get CFL params rate
            if (is_mhccp_allowed(cm, xd)) {
                if (cm->seq_params.enable_cfl_intra) {
                    rate += mode_costs->cfl_mhccp_cost[mbmi->cfl_idx == CFL_MULTI_PARAM];
                }
                if (mbmi->cfl_idx != CFL_MULTI_PARAM) {
                    assert(cm->seq_params.enable_cfl_intra);
                    rate += mode_costs->cfl_index_cost[mbmi->cfl_idx];
                }
            } else if (cm->seq_params.enable_cfl_intra) {
                rate += mode_costs->cfl_index_cost[mbmi->cfl_idx];
            }
            if (mbmi->cfl_idx == CFL_MULTI_PARAM) {
                const BLOCK_SIZE mh_bsize      = mbmi->sb_type[xd->tree_type == CHROMA_PART];
                const uint8_t    mh_size_group = size_group_lookup[mh_bsize];
                rate += mode_costs->filter_dir_cost[mh_size_group][mbmi->mh_dir];
            }
            if (mbmi->cfl_idx == 0) {
                assert(mbmi->cfl_alpha_signs < CFL_JOINT_SIGNS);
                assert(CFL_IDX_U(mbmi->cfl_alpha_idx) < CFL_ALPHABET_SIZE);
                assert(CFL_IDX_V(mbmi->cfl_alpha_idx) < CFL_ALPHABET_SIZE);
                rate += mode_costs->cfl_cost[mbmi->cfl_alpha_signs][CFL_PRED_U][CFL_IDX_U(mbmi->cfl_alpha_idx)] +
                    mode_costs->cfl_cost[mbmi->cfl_alpha_signs][CFL_PRED_V][CFL_IDX_V(mbmi->cfl_alpha_idx)];
            }
            return rate;
        }

        // If CFL allowed but not selected, add rate of signalling CFL off
        rate += mode_costs->cfl_mode_cost[cfl_ctx][0];
    }
    const int uv_context   = av2_is_directional_mode(mbmi->mode) ? 1 : 0;
    int       mode_set_low = AVMMIN(mbmi->uv_mode_idx, CHROMA_INTRA_MODE_INDEX_COUNT - 1);
    rate += mode_costs->intra_uv_mode_cost[uv_context][mode_set_low];
    if (mode_set_low == (CHROMA_INTRA_MODE_INDEX_COUNT - 1)) {
        rate += av2_cost_literal(3);
    }

    return rate;
}

// corresponds to read_intra_y_mode in section 5.20.5.5 of the spec
static int intra_y_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    UNUSED(cm);
    int rate = 0;
    // Assume not lossless, therefore dpcm is not used
    const int context        = get_y_mode_idx_ctx(xd);
    int       mode_set_index = mbmi->y_mode_idx < FIRST_MODE_COUNT ? 0 : 1;
    mode_set_index += ((mbmi->y_mode_idx - FIRST_MODE_COUNT) / SECOND_MODE_COUNT);
    rate += mode_costs->y_primary_flag_cost[mode_set_index];
    if (mbmi->y_mode_idx < FIRST_MODE_COUNT) {
        int mode_set_low = AVMMIN(mbmi->y_mode_idx, LUMA_INTRA_MODE_INDEX_COUNT - 1);
        rate += mode_costs->y_mode_idx_costs[context][mode_set_low];
        if (mode_set_low == (LUMA_INTRA_MODE_INDEX_COUNT - 1)) {
            rate += mode_costs->y_mode_idx_offset_costs[context][mbmi->y_mode_idx - mode_set_low];
        }
    } else {
        rate += av2_cost_literal(4);
    }

    // Update FSC rate later

    // MRLS rate
    int mrl_ctx = get_mrl_index_ctx(xd->neighbors[0], xd->neighbors[1]);
    rate += (av2_is_directional_mode(mbmi->mode) && cm->seq_params.enable_mrls)
        ? mode_costs->mrl_index_cost[mrl_ctx][mbmi->mrl_index]
        : 0;
    if (av2_is_directional_mode(mbmi->mode) && cm->seq_params.enable_mrls && mbmi->mrl_index) {
        int multi_line_mrl_ctx = get_multi_line_mrl_index_ctx(xd->neighbors[0], xd->neighbors[1]);
        rate += mode_costs->multi_line_mrl_cost[multi_line_mrl_ctx][mbmi->multi_line_mrl];
    }

    return rate;
}

// dip_mode_info from section 5.20.7.9 in spec
static int get_dip_mode_cost(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    int              rate          = 0;
    const BLOCK_SIZE bsize         = mbmi->sb_type[xd->tree_type == CHROMA_PART];
    const int        use_intra_dip = mbmi->use_intra_dip;
    if (av2_intra_dip_allowed(cm, mbmi)) {
        int ctx = get_intra_dip_ctx(xd->neighbors[0], xd->neighbors[1], bsize);
        rate += mode_costs->intra_dip_cost[ctx][use_intra_dip];
        if (use_intra_dip) {
            int n_modes       = av2_intra_dip_modes(bsize);
            int has_transpose = av2_intra_dip_has_transpose(bsize);
            if (has_transpose) {
                rate += av2_cost_literal(1); // transpose bit
            }
            if (n_modes > 1) {
                rate += mode_costs->intra_dip_mode_cost[mbmi->intra_dip_mode & 15];
            }
        }
    }
    return rate;
}

static AVM_INLINE int write_uniform_cost(int n, int v) {
    const int l = get_unsigned_bits(n);
    const int m = (1 << l) - n;
    if (l == 0)
        return 0;
    if (v < m)
        return av2_cost_literal(l - 1);
    else
        return av2_cost_literal(l);
}

int svt_av2_palette_y_rate(AV2_COMMON* cm, MACROBLOCK* x, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                           BLOCK_SIZE bsize, const ModeCosts* mode_costs) {
    const int use_palette = mbmi->palette_mode_info.palette_size[0] > 0;
    const int try_palette = av2_allow_palette(
        PLANE_TYPE_Y, cm->features.allow_screen_content_tools, mbmi->sb_type[PLANE_TYPE_Y]);
    if (!try_palette || mbmi->mode != DC_PRED) {
        return 0;
    }
    int rate = mode_costs->palette_y_mode_cost[use_palette];
    if (use_palette) {
        const uint8_t* const color_map = xd->plane[0].color_index_map;
        int                  block_width, block_height, rows, cols;
        av2_get_block_dimensions(bsize, 0, xd, &block_width, &block_height, &rows, &cols);
        const int plt_size = mbmi->palette_mode_info.palette_size[0];
        int       cost = mode_costs->palette_y_size_cost[plt_size - PALETTE_MIN_SIZE] +
            write_uniform_cost(plt_size, color_map[0]);
        uint16_t  color_cache[2 * PALETTE_MAX_SIZE];
        const int n_cache = av2_get_palette_cache(xd, 0, color_cache);
        cost += av2_palette_color_cost_y(&mbmi->palette_mode_info, color_cache, n_cache, cm->seq_params.bit_depth);
        const PALETTE_MODE_INFO saved_pmi = xd->mi[0]->palette_mode_info;
        xd->mi[0]->palette_mode_info      = mbmi->palette_mode_info;
        cost += av2_cost_color_map(x, 0, bsize, mbmi->tx_size, PALETTE_MAP);
        xd->mi[0]->palette_mode_info = saved_pmi;
        rate += cost;
    }
    return rate;
}

// intra_frame_mode_info from section 5.20.5.3 in spec
int intra_frame_mode_info_rate(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, AV2_COMMON* cm,
                               MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    int              rate        = 0;
    const BLOCK_SIZE bsize       = mbmi->sb_type[xd->tree_type == CHROMA_PART];
    const int        use_intrabc = mbmi->use_intrabc[PLANE_TYPE_Y];
    if (av2_allow_intrabc(cm, xd, bsize) && xd->tree_type != CHROMA_PART) {
        const int intrabc_ctx = get_intrabc_ctx(xd);
        rate += mode_costs->intrabc_cost[intrabc_ctx][use_intrabc];
    }

    if (use_intrabc) {
        const IntraBCMvCosts* dv_costs = &ctx->md_rate_est_ctx->dv_costs;
        get_intrabc_info_rate(cm, xd, mbmi, mode_costs, dv_costs);
    } else {
        // read_intra_y_mode()
        if (xd->tree_type != CHROMA_PART) {
            rate += intra_y_mode_rate(cm, xd, mbmi, mode_costs);
        }

        if (!cm->seq_params.monochrome && xd->is_chroma_ref && xd->tree_type != LUMA_PART) {
            cand_bf->fast_chroma_rate = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
            rate += (int)cand_bf->fast_chroma_rate;
        }

        if (xd->tree_type != CHROMA_PART) {
            rate += svt_av2_palette_y_rate(cm, ctx->av2x, xd, mbmi, bsize, mode_costs);
        }

        // Intra dip cost
        if (xd->tree_type != CHROMA_PART) {
            rate += get_dip_mode_cost(cm, xd, mbmi, mode_costs);
        }
    }

    return rate;
}

// read_is_inter from section 5.20.7.3 in spec
static int is_inter_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    int rate     = 0;
    int is_inter = 0;
    if (mbmi->region_type == INTRA_REGION || xd->mi[0]->sb_type[PLANE_TYPE_Y] == BLOCK_4X4) {
        is_inter = 0;
    } else if (mbmi->skip_mode ||
               //av2_enable_segfeature(&cm->seg, mbmi->segment_id, SEG_LVL_GLOBALMV) ||
               (mbmi->tree_type == SHARED_PART && mbmi->region_type == MIXED_INTER_INTRA_REGION &&
                mbmi->chroma_ref_info.offset_started)) {
        is_inter = 1;
    } else {
        int       intra_inter_ctx = av2_get_intra_inter_context(xd);
        const int is_intrabc      = is_intrabc_block(mbmi, xd->tree_type);
        is_inter                  = is_inter_block(mbmi, xd->tree_type) && !is_intrabc;
        rate += mode_costs->intra_inter_cost[intra_inter_ctx][is_inter];
    }

    if (!is_inter && av2_allow_intrabc(cm, xd, mbmi->sb_type[xd->tree_type == CHROMA_PART]) &&
        xd->tree_type != CHROMA_PART) {
        const int use_intrabc = is_intrabc_block(mbmi, xd->tree_type);
        assert(IMPLIES(xd->tree_type == CHROMA_PART, use_intrabc == 0));
        const int intrabc_ctx = get_intrabc_ctx(xd);
        rate += mode_costs->intrabc_cost[intrabc_ctx][use_intrabc];
    }

    return rate;
}

// read_ref_frames from section 5.20.7.10 in spec
static int get_ref_frame_rate(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                              const ModeCosts* mode_costs) {
    int rate = 0;
    if (mbmi->skip_mode) {
        return rate;
    }
    if (is_tip_allowed(cm, xd)) {
        const int is_tip  = is_tip_ref_frame(mbmi->ref_frame[0]);
        const int tip_ctx = get_tip_ctx(xd);
        rate += mode_costs->tip_cost[tip_ctx][is_tip];
        if (is_tip) {
            return rate;
        }
    }

    if (cm->current_frame.reference_mode == REFERENCE_MODE_SELECT && is_comp_ref_allowed(mbmi->sb_type[PLANE_TYPE_Y])) {
        const int* comp_inter_cost = mode_costs->comp_inter_cost[av2_get_reference_mode_context(cm, xd)];
        const int  comp_pred       = is_inter_ref_frame(mbmi->ref_frame[1]);
        rate += comp_inter_cost[comp_pred];
    }

    // ref frame costs are precomputed in estimate_ref_frame_costs. Only need once per block.
    if (!ctx->ref_costs_initialized) {
        memset(ctx->ref_costs_single, 0, sizeof(ctx->ref_costs_single));
        memset(ctx->ref_costs_comp, 0, sizeof(ctx->ref_costs_comp));
        av2_collect_neighbors_ref_counts(xd);
        estimate_ref_frame_costs(cm, xd, mode_costs, ctx->ref_costs_single, ctx->ref_costs_comp);
        ctx->ref_costs_initialized = 1;
    }
    if (is_inter_ref_frame(mbmi->ref_frame[1])) {
        rate += ctx->ref_costs_comp[mbmi->ref_frame[0]][mbmi->ref_frame[1]];
    } else {
        rate += ctx->ref_costs_single[mbmi->ref_frame[0]];
    }

    return rate;
}

static int cost_prediction_mode(const ModeCosts* const mode_costs, PREDICTION_MODE mode, const AV2_COMMON* cm,
                                const MB_MODE_INFO* const mbmi, const MACROBLOCKD* xd, int16_t mode_context) {
    if (mbmi->skip_mode /*TODO: Add SEG_LVL_SKIP check*/) {
        return 0;
    }
    int amvd_index     = amvd_mode_to_index(mbmi->mode);
    int amvd_ctx       = get_amvd_context(xd);
    int amvd_mode_cost = allow_amvd_mode(mbmi->mode) ? mode_costs->amvd_mode_cost[amvd_index][amvd_ctx][mbmi->use_amvd]
                                                     : 0;

    if (is_inter_compound_mode(mode)) {
        int       use_optical_flow_cost = 0;
        const int comp_mode_idx         = opfl_get_comp_idx(mode);
        if (cm->features.opfl_refine_type == REFINE_SWITCHABLE && opfl_allowed_cur_refs_bsize(cm, xd, mbmi)) {
            const int use_optical_flow = mode >= NEAR_NEARMV_OPTFLOW;
            const int opfl_ctx         = get_optflow_context(comp_idx_to_opfl_mode[comp_mode_idx]);
            use_optical_flow_cost += mode_costs->use_optflow_cost[opfl_ctx][use_optical_flow];
        }

        if (is_new_nearmv_pred_mode_disallowed(mbmi)) {
            const int signal_mode_idx = comp_mode_idx_to_mode_signal_idx[comp_mode_idx];
            return use_optical_flow_cost +
                mode_costs->inter_compound_mode_same_refs_cost[mode_context][signal_mode_idx];
        } else {
            const bool is_joint = (comp_mode_idx == INTER_COMPOUND_OFFSET(JOINT_NEWMV));
            int        cost_by_inter_by_joint =
                mode_costs
                    ->inter_compound_mode_is_joint_cost[get_inter_compound_mode_is_joint_context(cm, mbmi)][is_joint];

            if (!is_joint) {
                cost_by_inter_by_joint +=
                    mode_costs->inter_compound_mode_non_joint_type_cost[mode_context][comp_mode_idx];
            }
            return use_optical_flow_cost + amvd_mode_cost + cost_by_inter_by_joint;
        }
    }

    assert(is_inter_mode(mode));

    if (is_tip_ref_frame(mbmi->ref_frame[0])) {
        const int tip_pred_index = tip_pred_mode_to_index[mode - SINGLE_INTER_MODE_START];
        return mode_costs->tip_mode_cost[tip_pred_index];
    }

    int warp_mode_cost = 0;
    if (is_warpmv_mode_allowed(cm, mbmi, mbmi->sb_type[PLANE_TYPE_Y])) {
        const int16_t    iswarpmvmode_ctx        = inter_warpmv_mode_ctx(cm, xd, mbmi);
        const BLOCK_SIZE bsize                   = mbmi->sb_type[xd->tree_type == CHROMA_PART];
        const int        is_warpmv_or_warp_newmv = (mode == WARPMV || mode == WARP_NEWMV);
        warp_mode_cost = mode_costs->inter_warp_mode_cost[iswarpmvmode_ctx][is_warpmv_or_warp_newmv];
        if (is_warpmv_or_warp_newmv) {
            if (is_warp_newmv_allowed(cm, xd, mbmi, bsize)) {
                warp_mode_cost += mode_costs->is_warpmv_or_warp_newmv_cost[mode == WARPMV];
            }
            return warp_mode_cost;
        }
    }

    int bawp_rate = 0;
    if (cm->features.enable_bawp && av2_allow_bawp(cm, mbmi, xd->mi_row, xd->mi_col)) {
        bawp_rate += mode_costs->bawp_flg_cost[0][mbmi->bawp_flag[0] > 0];
        const int ctx_index = (mbmi->mode == NEARMV) ? 0 : ((mbmi->mode == NEWMV && mbmi->use_amvd) ? 1 : 2);
        if (mbmi->bawp_flag[0] > 0 && av2_allow_explicit_bawp(mbmi)) {
            bawp_rate += mode_costs->explicit_bawp_cost[ctx_index][mbmi->bawp_flag[0] > 1];
        }
        if (mbmi->bawp_flag[0] > 1) {
            bawp_rate += mode_costs->explicit_bawp_scale_cost[mbmi->bawp_flag[0] - 2];
        }
    }
    if (!cm->seq_params.monochrome && xd->is_chroma_ref && mbmi->bawp_flag[0]) {
        bawp_rate += mode_costs->bawp_flg_cost[1][mbmi->bawp_flag[1] == 1];
    }

    const int16_t ismode_ctx = inter_single_mode_ctx(mode_context);
    return (mode_costs->inter_single_mode_cost[ismode_ctx][mode - SINGLE_INTER_MODE_START] + amvd_mode_cost +
            warp_mode_cost + bawp_rate);
}

// TODO: enable when warp delta is added
// Compute the cost of a single warp-delta parameter.
int cost_warp_delta_param(int index, int coded_value, const ModeCosts* mode_costs, int max_coded_index) {
    assert(2 <= index && index <= 5);
    int index_type          = (index == 2 || index == 5) ? 0 : 1;
    int coded_value_low_max = (WARP_DELTA_NUMSYMBOLS_LOW - 1);
    int cost = mode_costs->warp_delta_param_cost[index_type][coded_value >= coded_value_low_max ? coded_value_low_max
                                                                                                : coded_value];

    if (max_coded_index >= WARP_DELTA_NUMSYMBOLS_LOW && coded_value >= coded_value_low_max) {
        cost += mode_costs->warp_delta_param_high_cost[index_type][coded_value - 7];
    }

    return cost;
}

int av2_cost_warp_delta(const AV2_COMMON* cm, const MACROBLOCKD* xd, const MB_MODE_INFO* mbmi,
                        //const MB_MODE_INFO_EXT* mbmi_ext,
                        const ModeCosts* mode_costs) {
    (void)xd;
    assert(allow_warp_parameter_signaling(cm, mbmi));
    const WarpedMotionParams* params = &mbmi->wm_params[0];
    WarpedMotionParams        base_params;

    av2_get_warp_base_params(cm, mbmi, &base_params, NULL, xd->warp_param_stack[av2_ref_frame_type(mbmi->ref_frame)]);

    // The RDO stage should not give us a model which is not warpable.
    // Such models can still be signalled, but are effectively useless
    // as we'll just fall back to translational motion
    assert(!params->invalid);

    int step_size       = 0;
    int max_coded_index = 0;
    get_warp_model_steps(mbmi, &step_size, &max_coded_index);

    int rate = 0;

    rate += mode_costs->warp_precision_idx_cost[mbmi->sb_type[xd->tree_type == CHROMA_PART]][mbmi->warp_precision_idx];

    for (uint8_t index = 2; index < (mbmi->six_param_warp_model_flag ? 6 : 4); index++) {
        int32_t value       = params->wmmat[index] - base_params.wmmat[index];
        int     coded_value = (value / step_size);
        rate += cost_warp_delta_param(index, abs(coded_value), mode_costs, max_coded_index);
        if (coded_value) {
            rate += mode_costs->warp_param_sign_cost[coded_value < 0];
        }
    }

    return rate;
}

// Find the bit cost of signaling the warp_ref_idx
static INLINE int get_warp_ref_idx_cost(const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    if (mbmi->max_num_warp_candidates <= 1) {
        assert(mbmi->warp_ref_idx == 0);
        return 0;
    }

    int cost         = 0;
    int max_idx_bits = mbmi->max_num_warp_candidates - 1;
    for (int bit_idx = 0; bit_idx < max_idx_bits; ++bit_idx) {
        int warp_ctx  = 0;
        int bit_ctx   = bit_idx < 2 ? bit_idx : 2;
        int codec_bit = (mbmi->warp_ref_idx != bit_idx);
        cost += mode_costs->warp_ref_idx_cost[bit_ctx][warp_ctx][codec_bit];
        if (mbmi->warp_ref_idx == bit_idx) {
            break;
        }
    }
    return cost;
}

static int get_wedge_cost(const BLOCK_SIZE bsize, const int8_t wedge_index, const ModeCosts* mode_costs) {
    (void)bsize;
    assert(wedge_index >= 0 && wedge_index < MAX_WEDGE_TYPES);
    const int wedge_angle         = wedge_index_2_angle[wedge_index];
    const int wedge_dist          = wedge_index_2_dist[wedge_index];
    const int wedge_quad          = (wedge_angle / QUAD_WEDGE_ANGLES);
    const int wedge_angle_in_quad = (wedge_angle % QUAD_WEDGE_ANGLES);
    int       wedge_cost          = mode_costs->wedge_quad_cost[wedge_quad];
    wedge_cost += mode_costs->wedge_angle_cost[wedge_quad][wedge_angle_in_quad];
    if ((wedge_angle >= H_WEDGE_ANGLES) || (wedge_angle == WEDGE_90 || wedge_angle == WEDGE_0)) {
        assert(wedge_dist != 0);
        wedge_cost += mode_costs->wedge_dist_cost2[wedge_dist - 1];
    } else {
        wedge_cost += mode_costs->wedge_dist_cost[wedge_dist];
    }
    return wedge_cost;
}

// read_motion_mode from section 5.20.7.14 in spec
static int get_motion_mode_rate(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                                const ModeCosts* mode_costs) {
    int rate = 0;

    int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL /*not used*/, mbmi);

    const BLOCK_SIZE bsize                          = mbmi->sb_type[xd->tree_type == CHROMA_PART];
    MOTION_MODE      motion_mode                    = mbmi->motion_mode;
    bool             continue_motion_mode_signaling = (mbmi->mode != WARPMV && mbmi->mode != WARP_NEWMV);

    if (continue_motion_mode_signaling && allowed_motion_modes & (1 << INTERINTRA)) {
        rate += mode_costs->interintra_cost[size_group_lookup[bsize]][motion_mode == INTERINTRA];
        if (motion_mode == INTERINTRA) {
            // Note(rachelbarker): Costs for other interintra-related
            // signaling are already accounted for by
            // `av2_handle_inter_intra_mode`
            rate += mode_costs->interintra_mode_cost[size_group_lookup[bsize]][mbmi->interintra_mode];
            if (av2_is_wedge_used(bsize)) {
                rate += mode_costs->wedge_interintra_cost[mbmi->use_wedge_interintra];
                if (mbmi->use_wedge_interintra) {
                    rate += get_wedge_cost(bsize, mbmi->interintra_wedge_index, mode_costs);
                }
            }
            continue_motion_mode_signaling = false;
        }
    }

    if (continue_motion_mode_signaling && allowed_motion_modes & (1 << WARP_CAUSAL)) {
        const int ctx = av2_get_warp_causal_ctx(xd);
        rate += mode_costs->warp_causal_cost[ctx][motion_mode == WARP_CAUSAL];
    }

    if (is_warp_newmv_allowed(cm, xd, mbmi, bsize) && mbmi->mode == WARP_NEWMV) {
        continue_motion_mode_signaling = (allowed_motion_modes & (1 << WARP_CAUSAL)) ||
            (allowed_motion_modes & (1 << WARP_DELTA));

        if (continue_motion_mode_signaling && (allowed_motion_modes & (1 << WARP_EXTEND))) {
            const int ctx = av2_get_warp_extend_ctx(xd);
            rate += mode_costs->warp_extend_cost[ctx][motion_mode == WARP_EXTEND];
            if (motion_mode == WARP_EXTEND) {
                continue_motion_mode_signaling = false;
            }
        }

        if (continue_motion_mode_signaling && (allowed_motion_modes & (1 << WARP_DELTA)) &&
            (allowed_motion_modes & (1 << WARP_CAUSAL))) {
            const int ctx = av2_get_warp_causal_ctx(xd);
            rate += mode_costs->warp_causal_cost[ctx][motion_mode == WARP_CAUSAL];
        }
    }

    if (mbmi->mode == WARPMV) {
        assert(motion_mode == WARP_DELTA);
        if (allow_warpmv_with_mvd_coding(cm, mbmi)) {
            rate += mode_costs->warpmv_with_mvd_flag_cost[mbmi->warpmv_with_mvd_flag];
        }
    }

    if (motion_mode == WARP_DELTA) {
        rate += get_warp_ref_idx_cost(mbmi, mode_costs);

        if (allow_warp_parameter_signaling(cm, mbmi)) {
            rate += av2_cost_warp_delta(cm, xd, mbmi, /*mbmi_ext,*/ mode_costs);
        }

        // The following line is commented out to remove a spurious
        // static analysis warning. Uncomment when adding a new motion
        // mode continue_motion_mode_signaling = false;
    }

    if (allow_warp_inter_intra(mbmi)) {
        rate += mode_costs->warp_interintra_cost[size_group_lookup[bsize]][mbmi->warp_inter_intra];
        if (mbmi->warp_inter_intra) {
            rate += mode_costs->interintra_mode_cost[size_group_lookup[bsize]][mbmi->interintra_mode];
            if (av2_is_wedge_used(bsize)) {
                rate += mode_costs->wedge_interintra_cost[mbmi->use_wedge_interintra];
                if (mbmi->use_wedge_interintra) {
                    rate += get_wedge_cost(bsize, mbmi->interintra_wedge_index, mode_costs);
                }
            }
        }
    }

    return rate;
}

// Returns MVD scaling cost for joint MVD coding mode.
static INLINE int get_jmvd_scale_mode_cost(const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    if (!is_joint_mvd_coding_mode(mbmi->mode)) {
        return 0;
    }

    int jmvd_scale_mode_cost = is_joint_amvd_coding_mode(mbmi->mode, mbmi->use_amvd)
        ? mode_costs->jmvd_amvd_scale_mode_cost[mbmi->jmvd_scale_mode]
        : mode_costs->jmvd_scale_mode_cost[mbmi->jmvd_scale_mode];

    return jmvd_scale_mode_cost;
}

static INLINE int get_skip_drl_cost(int max_drl_bits, const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    assert(get_ref_mv_idx(mbmi, 0) < max_drl_bits + 1);
    assert(mbmi->skip_mode || is_tip_ref_frame(mbmi->ref_frame[0]));
    if (!have_drl_index(mbmi->mode)) {
        return 0;
    }
    int       cost       = 0;
    const int ref_mv_idx = get_ref_mv_idx(mbmi, 0);
    for (int idx = 0; idx < max_drl_bits; ++idx) {
        if (!is_tip_ref_frame(mbmi->ref_frame[0])) {
            cost += mode_costs->skip_drl_mode_cost[AVMMIN(idx, 2)][ref_mv_idx != idx];
        } else {
            cost += mode_costs->tip_drl_mode_cost[AVMMIN(idx, 2)][ref_mv_idx != idx];
        }
        if (ref_mv_idx == idx) {
            return cost;
        }
    }

    return cost;
}

// Computes the bit cost of writing the DRL index with max_drl_bits possible
// values. It will also guarantee a DRL cost of zero if the mode does not need
// a DRL index.
// Also see related function write_drl_idx() for more info.
int get_drl_cost(ModeDecisionContext* ctx, int max_drl_bits, const MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    if (is_tip_ref_frame(mbmi->ref_frame[0]) || mbmi->skip_mode) {
        return get_skip_drl_cost(max_drl_bits, mbmi, mode_costs);
    }

    assert(get_ref_mv_idx(mbmi, 0) < max_drl_bits + 1);
    assert(get_ref_mv_idx(mbmi, 1) < max_drl_bits + 1);
    if (!have_drl_index(mbmi->mode)) {
        return 0;
    }
    int16_t mode_ctx_pristine = av2_mode_context_pristine(ctx->mode_context, mbmi->ref_frame);
    int     cost              = 0;
    for (int ref_idx = 0; ref_idx < 1 + has_second_drl(mbmi); ref_idx++) {
        for (int idx = 0; idx < max_drl_bits; ++idx) {
            int drl_ctx    = av2_drl_ctx(mode_ctx_pristine);
            int ref_mv_idx = get_ref_mv_idx(mbmi, ref_idx);
            if (ref_idx && mbmi->ref_frame[0] == mbmi->ref_frame[1] && mbmi->mode == NEAR_NEARMV &&
                idx <= mbmi->ref_mv_idx[0]) {
                continue;
            }
            switch (idx) {
            case 0:
                cost += mode_costs->drl_mode_cost[0][drl_ctx][ref_mv_idx != idx];
                break;
            case 1:
                cost += mode_costs->drl_mode_cost[1][drl_ctx][ref_mv_idx != idx];
                break;
            default:
                cost += mode_costs->drl_mode_cost[2][drl_ctx][ref_mv_idx != idx];
                break;
            }
            if (ref_mv_idx == idx) {
                break;
            }
        }
    }
    return cost;
}

static int cost_mv_precision(const ModeCosts* const mode_costs, MvSubpelPrecision max_mv_precision,
                             MvSubpelPrecision pb_mv_precision, const int down_ctx,
                             MvSubpelPrecision most_probable_pb_mv_precision, const int mpp_flag_context,
                             const MB_MODE_INFO* mbmi) {
    int       flex_mv_cost = 0;
    const int mpp_flag     = (pb_mv_precision == most_probable_pb_mv_precision);
    flex_mv_cost += (mode_costs->pb_block_mv_mpp_flag_costs[mpp_flag_context][mpp_flag]);

    if (!mpp_flag) {
        int down = av2_get_pb_mv_precision_index(mbmi);
        assert(down >= 0);

        flex_mv_cost +=
            (mode_costs->pb_block_mv_precision_costs[down_ctx][max_mv_precision - MV_PRECISION_HALF_PEL][down]);
    }

    return flex_mv_cost;
}

static INLINE int get_interinter_compound_mask_rate(const MB_MODE_INFO* const mbmi, const ModeCosts* mode_costs) {
    const COMPOUND_TYPE compound_type = mbmi->interinter_comp.type;
    // This function will be called only for COMPOUND_WEDGE and COMPOUND_DIFFWTD
    if (compound_type == COMPOUND_WEDGE) {
        return av2_is_wedge_used(mbmi->sb_type[PLANE_TYPE_Y]) ? av2_cost_literal(1) +
                get_wedge_cost(mbmi->sb_type[PLANE_TYPE_Y], mbmi->interinter_comp.wedge_index, mode_costs)
                                                              : 0;
    } else {
        assert(compound_type == COMPOUND_DIFFWTD);
        return av2_cost_literal(1);
    }
}

// Calculates the cost for compound type mask
static INLINE int calc_masked_type_cost(AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                                        const ModeCosts* mode_costs) {
    int       rate               = 0;
    const int comp_group_idx_ctx = get_comp_group_idx_context(cm, xd);

    // Compound group index of average is 0
    // Compound group index of wedge and diffwtd is 1
    rate += mode_costs->comp_group_idx_cost[comp_group_idx_ctx][mbmi->comp_group_idx];

    if (mbmi->interinter_comp.type == COMPOUND_AVERAGE) {
        assert(mbmi->comp_group_idx == 0);
        return rate;
    }

    assert(mbmi->comp_group_idx == 1);
    assert(mbmi->interinter_comp.type == COMPOUND_WEDGE || mbmi->interinter_comp.type == COMPOUND_DIFFWTD);
    // Compute the cost to signal compound index/type
    rate += mode_costs->compound_type_cost[mbmi->interinter_comp.type - COMPOUND_WEDGE];

    rate += get_interinter_compound_mask_rate(mbmi, mode_costs);

    return rate;
}

// inter_block_mode_info from section 5.20.7.6 in spec
static int get_inter_block_mode_info_rate(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                          AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                                          const ModeCosts* mode_costs) {
    int              rate  = 0;
    const BLOCK_SIZE bsize = mbmi->sb_type[PLANE_TYPE_Y];

    rate += get_ref_frame_rate(ctx, cm, xd, mbmi, mode_costs);

    int16_t mode_ctx = av2_mode_context_analyzer(ctx->mode_context, mbmi->ref_frame);
    rate += cost_prediction_mode(mode_costs, mbmi->mode, cm, mbmi, xd, mode_ctx);

    rate += get_motion_mode_rate(cm, xd, mbmi, mode_costs);

    rate += get_jmvd_scale_mode_cost(mbmi, mode_costs);

    rate += get_drl_cost(ctx, cm->features.max_drl_bits, mbmi, mode_costs);

    // MV precision signaling cost
    if (is_pb_mv_precision_active(cm, mbmi, bsize)) {
        const int down_ctx         = av2_get_pb_mv_precision_down_context(cm, xd);
        const int mpp_flag_context = av2_get_mpp_flag_context(cm, xd);
        rate += cost_mv_precision(mode_costs,
                                  mbmi->max_mv_precision,
                                  mbmi->pb_mv_precision,
                                  down_ctx,
                                  mbmi->most_probable_pb_mv_precision,
                                  mpp_flag_context,
                                  mbmi);
    }

    // MV diff costs
    const MvCosts* mv_costs           = &ctx->md_rate_est_ctx->mv_costs;
    int            is_adaptive_mvd    = enable_adaptive_mvd_resolution(cm, mbmi);
    const int      jmvd_base_ref_list = get_joint_mvd_base_ref_list(cm, mbmi);
    if ((mbmi->mode == WARPMV && mbmi->warpmv_with_mvd_flag) || have_newmv_in_each_reference(mbmi->mode) ||
        mbmi->mode == NEW_NEARMV || mbmi->mode == NEW_NEARMV_OPTFLOW ||
        (is_joint_mvd_coding_mode(mbmi->mode) && jmvd_base_ref_list == 0)) {
        int_mv ref_mv = cand_bf->cand->av2_pred_mv[0];
        rate += av2_mv_bit_cost(
            &mbmi->mv[0].as_mv, &ref_mv.as_mv, mbmi->pb_mv_precision, mv_costs, MV_COST_WEIGHT, is_adaptive_mvd);
    }
    if ((have_newmv_in_each_reference(mbmi->mode) && has_second_ref(mbmi)) || mbmi->mode == NEAR_NEWMV ||
        mbmi->mode == NEAR_NEWMV_OPTFLOW || (is_joint_mvd_coding_mode(mbmi->mode) && jmvd_base_ref_list == 1)) {
        int_mv ref_mv = cand_bf->cand->av2_pred_mv[1];
        rate += av2_mv_bit_cost(
            &mbmi->mv[1].as_mv, &ref_mv.as_mv, mbmi->pb_mv_precision, mv_costs, MV_COST_WEIGHT, is_adaptive_mvd);
    }

    // refine MV rate
    if (switchable_refinemv_flag(cm, mbmi)) {
        rate += mode_costs->refinemv_flag_cost[av2_get_refinemv_context(cm, xd, bsize)][mbmi->refinemv_flag];
    }

    // compound type rate
    const int is_compound          = has_second_ref(mbmi);
    const int masked_compound_used = (is_compound && !is_thin_4xn_nx4_block(bsize)) && !mbmi->skip_mode &&
        is_any_masked_compound_used(bsize) && cm->seq_params.enable_masked_compound &&
        !is_joint_mvd_coding_mode(mbmi->mode) && (!mbmi->refinemv_flag || !switchable_refinemv_flag(cm, mbmi)) &&
        !opfl_allowed_cur_pred_mode(cm, xd, mbmi);
    if (masked_compound_used) {
        rate += calc_masked_type_cost(cm, xd, mbmi, mode_costs);
    }

    if (cm->features.enable_cwp && is_cwp_allowed(mbmi) && !mbmi->skip_mode) {
        rate += av2_get_cwp_idx_cost(mbmi->cwp_idx, cm, mbmi, mode_costs);
    }

    return rate;
}

// inter_block_mode_info from section 5.20.7.5 in spec
static int get_intra_block_mode_info_rate(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                          AV2_COMMON* cm, MACROBLOCKD* const xd, MB_MODE_INFO* mbmi,
                                          const ModeCosts* mode_costs) {
    int rate = 0;

    // read_intra_y_mode()
    if (xd->tree_type != CHROMA_PART) {
        rate += intra_y_mode_rate(cm, xd, mbmi, mode_costs);
    }

    if (!cm->seq_params.monochrome && xd->is_chroma_ref && xd->tree_type != LUMA_PART) {
        cand_bf->fast_chroma_rate = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
        rate += (int)cand_bf->fast_chroma_rate;
    }

    if (xd->tree_type != CHROMA_PART) {
        rate += svt_av2_palette_y_rate(
            cm, ctx->av2x, xd, mbmi, mbmi->sb_type[xd->tree_type == CHROMA_PART], mode_costs);
    }

    // Intra dip cost
    if (xd->tree_type != CHROMA_PART) {
        rate += get_dip_mode_cost(cm, xd, mbmi, mode_costs);
    }

    return rate;
}

// inter_frame_mode_info from section 5.20.7.1 in spec
static int inter_frame_mode_info_rate(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, AV2_COMMON* cm,
                                      MACROBLOCKD* const xd, MB_MODE_INFO* mbmi, const ModeCosts* mode_costs) {
    int rate = 0;

    // TODO: always using mode_costs->skip_mode_cost[skip_mode_ctx][0] as the rate
    // inexplicably gave a 0.5% BD-rate gain. To debug/retest later.
    if (is_skip_mode_allowed(cm, xd)) {
        // read_skip_mode()
        const int skip_mode_ctx = av2_get_skip_mode_context(xd);
        rate += mode_costs->skip_mode_cost[skip_mode_ctx][mbmi->skip_mode];
    }

    // read_is_inter()
    rate += is_inter_rate(cm, xd, mbmi, mode_costs);

    const int is_intrabc = is_intrabc_block(mbmi, xd->tree_type);
    const int is_inter   = is_inter_block(mbmi, xd->tree_type) && !is_intrabc;
    if (is_intrabc) {
        const IntraBCMvCosts* dv_costs = &ctx->md_rate_est_ctx->dv_costs;
        rate += get_intrabc_info_rate(cm, xd, mbmi, mode_costs, dv_costs);
    } else if (is_inter) {
        rate += get_inter_block_mode_info_rate(ctx, cand_bf, cm, xd, mbmi, mode_costs);
    } else {
        rate += get_intra_block_mode_info_rate(ctx, cand_bf, cm, xd, mbmi, mode_costs);
    }

    return rate;
}

// Updates the rates in cand_bf->fast_luma_rate/fast_chroma_rate.  The total rate is the sum of those buffers.
void svt_av2_fast_rate(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf) {
    AV2_COMMON*        cm         = pcs->ppcs->av2_cm;
    MB_MODE_INFO*      mbmi       = &cand_bf->cand->mbmi;
    MACROBLOCK* const  x          = ctx->av2x;
    MACROBLOCKD* const xd         = &x->e_mbd;
    const ModeCosts*   mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    cand_bf->fast_luma_rate       = 0;
    cand_bf->fast_chroma_rate     = 0;

    int rate = 0;
    if (frame_is_intra_only(cm)) {
        // intra_frame_mode_info from section 5.20.5.3 in spec
        rate += intra_frame_mode_info_rate(ctx, cand_bf, cm, xd, mbmi, mode_costs);
    } else {
        // inter_frame_mode_info from section 5.20.7.1 in spec
        rate += inter_frame_mode_info_rate(ctx, cand_bf, cm, xd, mbmi, mode_costs);
    }
    // The chroma rate is updated explicitly in the functions, so luma rate is all the rate that isn't
    // the chroma rate.
    cand_bf->fast_luma_rate = rate - cand_bf->fast_chroma_rate;
}

SvtErrorType svt_aom_txb_estimate_coeff_bits(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                             PictureControlSet* pcs, ModeDecisionCandidateBuffer* cand_bf,
                                             uint32_t txb_origin_index, uint32_t txb_chroma_origin_index,
                                             PictureBufferDesc* coeff_buffer_sb, uint32_t y_eob, uint32_t cb_eob,
                                             uint32_t cr_eob, uint64_t* y_txb_coeff_bits, uint64_t* cb_txb_coeff_bits,
                                             uint64_t* cr_txb_coeff_bits, TxSize txsize, TxSize txsize_uv,
                                             TxType tx_type, TxType tx_type_uv, COMPONENT_TYPE component_type) {
    SvtErrorType return_error = SVT_ErrorNone;

    FrameHeader* frm_hdr = &pcs->ppcs->frm_hdr;

    int32_t* coeff_buffer;
    int16_t  luma_txb_skip_context = ctx->luma_txb_skip_context;
    int16_t  luma_dc_sign_context  = ctx->luma_dc_sign_context;
    int16_t  cb_txb_skip_context   = ctx->cb_txb_skip_context;
    int16_t  cb_dc_sign_context    = ctx->cb_dc_sign_context;
    int16_t  cr_txb_skip_context   = ctx->cr_txb_skip_context;
    int16_t  cr_dc_sign_context    = ctx->cr_dc_sign_context;

    bool reduced_transform_set_flag = frm_hdr->reduced_tx_set ? true : false;

    //Estimate the rate of the transform type and coefficient for Luma

    if (component_type == COMPONENT_LUMA || component_type == COMPONENT_ALL) {
        if (y_eob) {
            coeff_buffer = (int32_t*)&coeff_buffer_sb->y_buffer[txb_origin_index * sizeof(int32_t)];

            *y_txb_coeff_bits = svt_av2_cost_coeffs_txb(ctx,
                                                        allow_update_cdf,
                                                        ec_ctx,
                                                        cand_bf,
                                                        coeff_buffer,
                                                        (uint16_t)y_eob,
                                                        PLANE_TYPE_Y,
                                                        txsize,
                                                        tx_type,
                                                        luma_txb_skip_context,
                                                        luma_dc_sign_context,
                                                        reduced_transform_set_flag,
                                                        pcs);
        } else {
            *y_txb_coeff_bits = av1_cost_skip_txb(
                ctx, allow_update_cdf, ec_ctx, txsize, PLANE_TYPE_Y, luma_txb_skip_context, pcs);
        }
    }
    // Estimate the rate of the transform type and coefficient for chroma Cb

    if (component_type == COMPONENT_CHROMA_CB || component_type == COMPONENT_CHROMA ||
        component_type == COMPONENT_ALL) {
        if (cb_eob) {
            coeff_buffer = (int32_t*)&coeff_buffer_sb->u_buffer[txb_chroma_origin_index * sizeof(int32_t)];

            *cb_txb_coeff_bits = svt_av2_cost_coeffs_txb(ctx,
                                                         allow_update_cdf,
                                                         ec_ctx,
                                                         cand_bf,
                                                         coeff_buffer,
                                                         (uint16_t)cb_eob,
                                                         PLANE_TYPE_UV,
                                                         txsize_uv,
                                                         tx_type_uv,
                                                         cb_txb_skip_context,
                                                         cb_dc_sign_context,
                                                         reduced_transform_set_flag,
                                                         pcs);
        } else {
            *cb_txb_coeff_bits = av1_cost_skip_txb(
                ctx, allow_update_cdf, ec_ctx, txsize_uv, PLANE_TYPE_UV, cb_txb_skip_context, pcs);
        }
    }

    if (component_type == COMPONENT_CHROMA_CR || component_type == COMPONENT_CHROMA ||
        component_type == COMPONENT_ALL) {
        //Estimate the rate of the transform type and coefficient for chroma Cr
        if (cr_eob) {
            coeff_buffer = (int32_t*)&coeff_buffer_sb->v_buffer[txb_chroma_origin_index * sizeof(int32_t)];

            *cr_txb_coeff_bits = svt_av2_cost_coeffs_txb(ctx,
                                                         allow_update_cdf,
                                                         ec_ctx,
                                                         cand_bf,
                                                         coeff_buffer,
                                                         (uint16_t)cr_eob,
                                                         PLANE_TYPE_UV,
                                                         txsize_uv,
                                                         tx_type_uv,
                                                         cr_txb_skip_context,
                                                         cr_dc_sign_context,
                                                         reduced_transform_set_flag,
                                                         pcs);
        } else {
            *cr_txb_coeff_bits = av1_cost_skip_txb(
                ctx, allow_update_cdf, ec_ctx, txsize_uv, PLANE_TYPE_UV, cr_txb_skip_context, pcs);
        }
    }

    return return_error;
}

/*********************************************************************************
 * svt_aom_av1_full_cost function is used to estimate the cost of a candidate mode
 * for full mode decision module.
 **********************************************************************************/
void svt_aom_full_cost(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, uint64_t lambda,
                       uint64_t pred_dist) {
    // TODO: Add TXS rate

    MACROBLOCK* const  x             = ctx->av2x;
    MACROBLOCKD* const xd            = &x->e_mbd;
    MB_MODE_INFO*      mbmi          = &cand_bf->cand->mbmi;
    const int          skip_txfm_ctx = av2_get_skip_txfm_context(xd);
    int64_t            recon_dist    = (int64_t)cand_bf->full_dist << 4;
    int                coeff_rate    = x->svt_rdoq_rate[0] + x->svt_rdoq_rate[1] + x->svt_rdoq_rate[2];
    if (is_inter_block(mbmi, xd->tree_type)) {
        // Decide if block should be signalled as skip_txfm (send no coeffs)
        if (!xd->lossless[mbmi->segment_id] && ctx->blk_skip_decision) {
            const uint64_t non_skip_cost = RDCOST(
                lambda, (coeff_rate + ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_txfm_ctx][0]), recon_dist);

            const uint64_t skip_cost = RDCOST(
                lambda, ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_txfm_ctx][1], pred_dist << 4);

            // Update signals to correspond to skip_txfm values (no coeffs, etc.)
            if (skip_cost < non_skip_cost) {
                coeff_rate                                    = 0;
                recon_dist                                    = pred_dist << 4;
                cand_bf->block_has_coeff                      = 0;
                cand_bf->y_has_coeff                          = 0;
                cand_bf->u_has_coeff                          = 0;
                cand_bf->v_has_coeff                          = 0;
                cand_bf->cnt_nz_coeff                         = 0;
                mbmi->skip_txfm[xd->tree_type == CHROMA_PART] = 1;

                // For inter modes, signalling skip means no TX depth is used and the TX type will be DCT_DCT
                cand_bf->cand->block_mi.tx_depth = 0;
                cand_bf->cand->transform_type_uv = DCT_DCT;
                memset(cand_bf->cand->transform_type, DCT_DCT, 16 * sizeof(cand_bf->cand->transform_type[0]));
                memset(&cand_bf->quant_dc, 0, sizeof(QuantDcData));
                memset(&cand_bf->eob, 0, sizeof(EobData));
            }
        }

        // Add the rate for signalling skip_txfm. This is always signaled for inter blocks (and never for intra blocks).
        coeff_rate += ctx->md_rate_est_ctx->mode_costs
                          .skip_txfm_cost[skip_txfm_ctx][mbmi->skip_txfm[xd->tree_type == CHROMA_PART]];
    }

    uint64_t mode_rate       = cand_bf->fast_luma_rate + cand_bf->fast_chroma_rate + coeff_rate;
    uint64_t mode_distortion = recon_dist;
    uint64_t mode_cost       = RDCOST(lambda, mode_rate, mode_distortion);

    // Assign full cost
    *(cand_bf->full_cost) = mode_cost;
    cand_bf->total_rate   = mode_rate;
    cand_bf->full_dist    = mode_distortion;
    return;
}

/************************************************************
 * Coding Loop Context Generation
 ************************************************************/
void svt_aom_coding_loop_context_generation(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    BlkStruct*   blk_ptr = ctx->blk_ptr;
    // Collect Neighbor ref cout
    if (pcs->slice_type != I_SLICE || pcs->ppcs->frm_hdr.allow_intrabc) {
        svt_aom_collect_neighbors_ref_counts_new(blk_ptr->av1xd);
    }
}

static INLINE int SV1_block_signals_txsize(BlockSize bsize) {
    return bsize > SV1_BLOCK_4X4;
}

static INLINE int SV1_get_vartx_max_txsize(/*const MbModeInfo *xd,*/ BlockSize bsize, int plane) {
    /* if (xd->lossless[xd->mi[0]->segment_id]) return SV1_TX_4X4;*/
    const TxSize max_txsize = blocksize_to_txsize[bsize];
    if (plane == 0) {
        return max_txsize; // luma
    }
    return av1_get_adjusted_tx_size(max_txsize); // chroma
}

static INLINE int SV1_max_block_wide(const MacroBlockD* xd, BlockSize bsize, int plane) {
    int max_blocks_wide = SV1_block_size_wide[bsize];

    if (xd->mb_to_right_edge < 0) {
        max_blocks_wide += gcc_right_shift(xd->mb_to_right_edge, 3 + !!plane);
    }

    // Scale the width in the transform block unit.
    return max_blocks_wide >> SV1_tx_size_wide_log2[0];
}

static INLINE int SV1_max_block_high(const MacroBlockD* xd, BlockSize bsize, int plane) {
    int max_blocks_high = SV1_block_size_high[bsize];

    if (xd->mb_to_bottom_edge < 0) {
        max_blocks_high += gcc_right_shift(xd->mb_to_bottom_edge, 3 + !!plane);
    }

    // Scale the height in the transform block unit.
    return max_blocks_high >> SV1_tx_size_high_log2[0];
}

static INLINE void txfm_partition_update(TXFM_CONTEXT* above_ctx, TXFM_CONTEXT* left_ctx, TxSize tx_size,
                                         TxSize txb_size) {
    BlockSize bsize = txsize_to_bsize[txb_size];
    assert(bsize < SV1_BLOCK_SIZES_ALL);
    int     bh  = SV1_mi_size_high[bsize];
    int     bw  = SV1_mi_size_wide[bsize];
    uint8_t txw = SV1_tx_size_wide[tx_size];
    uint8_t txh = SV1_tx_size_high[tx_size];
    int     i;
    for (i = 0; i < bh; ++i) {
        left_ctx[i] = txh;
    }
    for (i = 0; i < bw; ++i) {
        above_ctx[i] = txw;
    }
}

static uint64_t cost_tx_size_vartx(MacroBlockD* xd, const MbModeInfo* mbmi, TxSize tx_size, int depth, int blk_row,
                                   int blk_col, MdRateEstimationContext* md_rate_est_ctx, FRAME_CONTEXT* ec_ctx,
                                   uint8_t allow_update_cdf) {
    uint64_t  bits            = 0;
    const int max_blocks_high = SV1_max_block_high(xd, mbmi->bsize, 0);
    const int max_blocks_wide = SV1_max_block_wide(xd, mbmi->bsize, 0);

    if (blk_row >= max_blocks_high || blk_col >= max_blocks_wide) {
        return bits;
    }

    if (depth == MAX_VARTX_DEPTH) {
        txfm_partition_update(xd->above_txfm_context + blk_col, xd->left_txfm_context + blk_row, tx_size, tx_size);

        return bits;
    }

    const int write_txfm_partition = (tx_size == tx_depth_to_tx_size[mbmi->block_mi.tx_depth][mbmi->bsize]);
    if (write_txfm_partition) {
        // TODO: Update TX size cost; TXS signaling is significantly different in AV2
        txfm_partition_update(xd->above_txfm_context + blk_col, xd->left_txfm_context + blk_row, tx_size, tx_size);

    } else {
        assert(tx_size < SV1_TX_SIZES_ALL);
        const TxSize sub_txs = svt_sub_tx_size_map[tx_size];
        const int    bsw     = svt_tx_size_wide_unit[sub_txs];
        const int    bsh     = svt_tx_size_high_unit[sub_txs];

        // TODO: Update TX size cost; TXS signaling is significantly different in AV2

        if (sub_txs == SV1_TX_4X4) {
            txfm_partition_update(xd->above_txfm_context + blk_col, xd->left_txfm_context + blk_row, sub_txs, tx_size);

            return bits;
        }

        assert(bsw > 0 && bsh > 0);
        for (int row = 0; row < svt_tx_size_high_unit[tx_size]; row += bsh) {
            for (int col = 0; col < svt_tx_size_wide_unit[tx_size]; col += bsw) {
                int offsetr = blk_row + row;
                int offsetc = blk_col + col;
                bits += cost_tx_size_vartx(
                    xd, mbmi, sub_txs, depth + 1, offsetr, offsetc, md_rate_est_ctx, ec_ctx, allow_update_cdf);
            }
        }
    }
    return bits;
}

static INLINE void set_txfm_ctx(TXFM_CONTEXT* txfm_ctx, uint8_t txs, int len) {
    int i;
    for (i = 0; i < len; ++i) {
        txfm_ctx[i] = txs;
    }
}

static INLINE void set_txfm_ctxs(TxSize tx_size, int n8_w, int n8_h, int skip, const MacroBlockD* xd) {
    uint8_t bw = SV1_tx_size_wide[tx_size];
    uint8_t bh = SV1_tx_size_high[tx_size];

    if (skip) {
        bw = n8_w * MI_SIZE;
        bh = n8_h * MI_SIZE;
    }

    set_txfm_ctx(xd->above_txfm_context, bw, n8_w);
    set_txfm_ctx(xd->left_txfm_context, bh, n8_h);
}

static uint64_t cost_selected_tx_size(const MacroBlockD* xd, MdRateEstimationContext* md_rate_est_ctx, TxSize tx_size,
                                      FRAME_CONTEXT* ec_ctx, uint8_t allow_update_cdf) {
    // TODO: Update TX size cost; TXS signaling is significantly different in AV2
    UNUSED(xd);
    UNUSED(md_rate_est_ctx);
    UNUSED(tx_size);
    UNUSED(ec_ctx);
    UNUSED(allow_update_cdf);
    // cost shouldn't be 0
    return 1;
}

/* Get the TXS rate and update the txfm context.  If allow_update_cdf is true, the TX size CDFs will
be updated. */
uint64_t svt_aom_tx_size_bits(PictureControlSet* pcs, uint8_t segment_id, MdRateEstimationContext* md_rate_est_ctx,
                              MacroBlockD* xd, const MbModeInfo* mbmi, TxSize tx_size, TxMode tx_mode, BlockSize bsize,
                              uint8_t skip, FRAME_CONTEXT* ec_ctx, uint8_t allow_update_cdf) {
    uint64_t bits        = 0;
    int      is_inter_tx = SV1_is_inter_block(&mbmi->block_mi);
    if (tx_mode == TX_MODE_SELECT && SV1_block_signals_txsize(bsize) && !(is_inter_tx && skip) &&
        !svt_av2_is_lossless_segment(pcs, segment_id)) {
        if (is_inter_tx) { // This implies skip flag is 0.
            const TxSize max_tx_size = SV1_get_vartx_max_txsize(/*xd,*/ bsize, 0);
            const int    txbh        = svt_tx_size_high_unit[max_tx_size];
            const int    txbw        = svt_tx_size_wide_unit[max_tx_size];
            const int    width       = SV1_block_size_wide[bsize] >> SV1_tx_size_wide_log2[0];
            const int    height      = SV1_block_size_high[bsize] >> SV1_tx_size_high_log2[0];
            int          idx, idy;
            for (idy = 0; idy < height; idy += txbh) {
                for (idx = 0; idx < width; idx += txbw) {
                    bits += cost_tx_size_vartx(
                        xd, mbmi, max_tx_size, 0, idy, idx, md_rate_est_ctx, ec_ctx, allow_update_cdf);
                }
            }
        } else {
            bits += cost_selected_tx_size(xd, md_rate_est_ctx, tx_size, ec_ctx, allow_update_cdf);
            set_txfm_ctxs(tx_size, xd->n8_w, xd->n8_h, 0, xd);
        }
    } else {
        set_txfm_ctxs(tx_size, xd->n8_w, xd->n8_h, skip && SV1_is_inter_block(&mbmi->block_mi), xd);
    }

    return bits;
}

/* Get the TXS rate.  A dummy txfm context array will be used, so context updates will not be saved for
future blocks. */
uint64_t svt_aom_get_tx_size_bits(ModeDecisionCandidateBuffer* candidateBuffer, ModeDecisionContext* ctx,
                                  PictureControlSet* pcs, uint8_t tx_depth, bool block_has_coeff) {
    NeighborArrayUnit* txfm_context_array      = ctx->txfm_context_array;
    uint32_t           txfm_context_left_index = get_neighbor_array_unit_left_index(txfm_context_array, ctx->blk_org_y);
    uint32_t           txfm_context_above_index = get_neighbor_array_unit_top_index(txfm_context_array, ctx->blk_org_x);

    TxMode       tx_mode = pcs->ppcs->frm_hdr.tx_mode;
    MacroBlockD* xd      = ctx->blk_ptr->av1xd;
    BlockSize    bsize   = ctx->blk_geom->bsize;
    const TxSize tx_size = tx_depth_to_tx_size[tx_depth][bsize];
    MbModeInfo*  mbmi    = xd->mi[0];

    svt_memcpy(ctx->above_txfm_context,
               &(txfm_context_array->top_array[txfm_context_above_index]),
               (ctx->blk_geom->bwidth >> MI_SIZE_LOG2) * sizeof(TXFM_CONTEXT));
    svt_memcpy(ctx->left_txfm_context,
               &(txfm_context_array->left_array[txfm_context_left_index]),
               (ctx->blk_geom->bheight >> MI_SIZE_LOG2) * sizeof(TXFM_CONTEXT));

    xd->above_txfm_context      = ctx->above_txfm_context;
    xd->left_txfm_context       = ctx->left_txfm_context;
    mbmi->bsize                 = ctx->blk_geom->bsize;
    mbmi->block_mi.use_intrabc  = candidateBuffer->cand->block_mi.use_intrabc;
    mbmi->block_mi.ref_frame[0] = candidateBuffer->cand->block_mi.ref_frame[0];
    mbmi->block_mi.tx_depth     = tx_depth;

    const uint64_t bits = svt_aom_tx_size_bits(pcs,
                                               ctx->blk_ptr->segment_id,
                                               ctx->md_rate_est_ctx,
                                               xd,
                                               mbmi,
                                               tx_size,
                                               tx_mode,
                                               bsize,
                                               !block_has_coeff,
                                               NULL,
                                               0);
    return bits;
}

/*clang-format off*/
/*
 * Computes the rate of signalling each partition type for the given block. Returns the rates in partition_cost.
 * Invalid partitions will have a rate of 0. Function is a copy of init_partition_costs in libavm.
 * Neighbour array are under xd->above_partition_context/left_partition_context.
 *
 * TODO: Pass ptree_luma after adding SDP.
 */
void svt_aom_init_partition_costs(const AV2_COMMON* const cm, const MACROBLOCKD* xd, const PC_TREE* pc_tree,
                                  TREE_TYPE tree_type, REGION_TYPE parent_region_type,
                                  const ModeCosts* const mode_costs, int partition_cost[ALL_PARTITION_TYPES]) {
    const BLOCK_SIZE bsize  = pc_tree->bsize;
    const int        mi_row = pc_tree->mi_row;
    const int        mi_col = pc_tree->mi_col;
    const int        ssx    = cm->seq_params.subsampling_x;
    const int        ssy    = cm->seq_params.subsampling_y;

    memset(partition_cost, 0, ALL_PARTITION_TYPES * sizeof(*partition_cost));

    PARTITION_TYPE derived_partition = av2_get_normative_forced_partition_type(
        &cm->mi_params, tree_type, ssx, ssy, mi_row, mi_col, bsize, /*ptree_luma*/ NULL);

    bool partition_allowed[ALL_PARTITION_TYPES];
    init_allowed_partitions_for_signaling(partition_allowed,
                                          cm,
                                          tree_type,
                                          parent_region_type,
                                          mi_row,
                                          mi_col,
                                          ssx,
                                          ssy,
                                          bsize,
                                          &pc_tree->chroma_ref_info);
    if (derived_partition != PARTITION_INVALID && partition_allowed[derived_partition]) {
        return; // keep signaling costs zero.
    }
    derived_partition = only_allowed_partition(partition_allowed);
    if (derived_partition != PARTITION_INVALID) {
        return; // keep signaling costs zero.
    }

    // Partitioning is allowed: compute costs for each partition type.
    const int plane_index = (tree_type == CHROMA_PART);

    for (PARTITION_TYPE part = 0; part < ALL_PARTITION_TYPES; part++) {
        if (!partition_allowed[part]) {
            continue; // keep signaling costs zero (unused).
        }
        const bool do_split = part != PARTITION_NONE;
        bool       implied_do_split;
        if (is_do_split_implied(partition_allowed, &implied_do_split)) {
            assert(do_split == implied_do_split);
        } else {
            const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, SPLIT_CTX_MODE);
            partition_cost[part] += mode_costs->do_split_cost[plane_index][ctx][do_split];
        }
        if (!do_split) {
            continue;
        }
        const bool do_square_split = part == PARTITION_SPLIT;
        if (partition_allowed[PARTITION_SPLIT]) {
            const int square_split_ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, SQUARE_SPLIT_CTX_MODE);
            partition_cost[part] += mode_costs->do_square_split_cost[plane_index][square_split_ctx][do_square_split];
        }
        if (do_square_split) {
            continue;
        }
        RECT_PART_TYPE rect_type = rect_type_implied_by_bsize(bsize, tree_type);
        if (rect_type == RECT_INVALID) {
            rect_type = only_allowed_rect_type(partition_allowed);
        }
        if (rect_type == RECT_INVALID) {
            rect_type               = get_rect_part_type(part);
            const int rect_type_ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, RECT_TYPE_CTX_MODE);
            partition_cost[part] += mode_costs->rect_type_cost[plane_index][rect_type_ctx][rect_type];
        } else if (rect_type != get_rect_part_type(part)) {
            partition_cost[part] = 0; // unused
            continue;
        }
        const int rect_type_context = 0;
        bool      do_ext_partition  = (part >= PARTITION_HORZ_3);
        bool      implied_do_ext;
        if (is_do_ext_partition_implied(partition_allowed, rect_type, &implied_do_ext)) {
            if (do_ext_partition != implied_do_ext) {
                partition_cost[part] = 0; // unused
                continue;
            }
        } else {
            const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, rect_type, EXT_PART_CTX_MODE);
            partition_cost[part] +=
                mode_costs->do_ext_partition_cost[plane_index][rect_type_context][ctx][do_ext_partition];
        }
        if (do_ext_partition) {
            const bool do_uneven_4way_partition = (part >= PARTITION_HORZ_4A);
            bool       implied_do_uneven_4way;
            if (is_do_uneven_4way_partition_implied(partition_allowed, rect_type, &implied_do_uneven_4way)) {
                if (do_uneven_4way_partition != implied_do_uneven_4way) {
                    partition_cost[part] = 0; // unused
                    continue;
                }
            } else {
                const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, rect_type, FOUR_WAY_CTX_MODE);
                partition_cost[part] += mode_costs->do_uneven_4way_partition_cost[plane_index][rect_type_context][ctx]
                                                                                 [do_uneven_4way_partition];
            }
            if (do_uneven_4way_partition) {
                partition_cost[part] += av2_cost_literal(1);
            }
        }
    }
}
