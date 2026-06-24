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

#include <assert.h>

int  svt_aom_get_palette_bsize_ctx(BlockSize bsize);
int  svt_aom_get_palette_mode_ctx(const MacroBlockD* xd);
int  svt_aom_write_uniform_cost(int n, int v);
int  svt_get_palette_cache_y(const MacroBlockD* const xd, uint16_t* cache);
int  svt_av2_palette_color_cost_y(const PaletteModeInfo* const pmi, uint16_t* color_cache, const int palette_size,
                                  int n_cache, int bit_depth);
int  svt_av2_cost_color_map(ModeDecisionCandidate* cand, MdRateEstimationContext* rate_table,

                            BlkStruct* blk_ptr, int plane, BlockSize bsize, COLOR_MAP_TYPE type);
void svt_aom_get_block_dimensions(BlockSize bsize, int plane, const MacroBlockD* xd, int* width, int* height,
                                  int* rows_within_bounds, int* cols_within_bounds);
int  svt_aom_allow_palette(int allow_screen_content_tools, BlockSize bsize);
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
    MACROBLOCK* const       x     = ctx->blk_ptr->av2x;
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

uint64_t svt_aom_intra_fast_cost(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                 uint64_t lambda, uint64_t luma_distortion) {
    // redo cost function with AV2 costs
    UNUSED(pcs);
    UNUSED(ctx);
    UNUSED(cand_bf);
    UNUSED(lambda);
    UNUSED(luma_distortion);
    // return 1 b/c cost can't be 0
    cand_bf->fast_luma_rate   = 1;
    cand_bf->fast_chroma_rate = 1;
    cand_bf->luma_fast_dist   = 1;
    *(cand_bf->fast_cost)     = luma_distortion; //just to vary the modes for now
    return luma_distortion;
}

// This function encodes the reference frame
uint64_t estimate_ref_frame_type_bits(ModeDecisionContext* ctx, BlkStruct* blk_ptr, uint8_t ref_frame_type,
                                      bool is_compound) {
    UNUSED(ctx);
    UNUSED(blk_ptr);
    UNUSED(ref_frame_type);
    UNUSED(is_compound);
    // return 1 b/c cost can't be 0
    return 1;
}

uint64_t svt_aom_inter_fast_cost(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                 uint64_t lambda, uint64_t luma_distortion) {
    // redo cost function with AV2 costs
    UNUSED(pcs);
    UNUSED(ctx);
    UNUSED(cand_bf);
    UNUSED(lambda);
    UNUSED(luma_distortion);
    // return 1 b/c cost can't be 0
    cand_bf->fast_luma_rate   = 1;
    cand_bf->fast_chroma_rate = 1;
    cand_bf->luma_fast_dist   = 1;
    *(cand_bf->fast_cost)     = 1;
    return 1;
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
void svt_aom_full_cost(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                       uint64_t lambda, uint64_t y_distortion[DIST_TOTAL][DIST_CALC_TOTAL],
                       uint64_t cb_distortion[DIST_TOTAL][DIST_CALC_TOTAL],
                       uint64_t cr_distortion[DIST_TOTAL][DIST_CALC_TOTAL], uint64_t* y_coeff_bits,
                       uint64_t* cb_coeff_bits, uint64_t* cr_coeff_bits) {
    const uint8_t skip_coeff_ctx        = ctx->skip_coeff_ctx;
    const bool    update_full_cost_ssim = ctx->tune_ssim_level > SSIM_LVL_0 ? true : false;

    // Get the TX size rate for skip and non-skip block. Need both to make non-skip decision
    uint64_t non_skip_tx_size_bits = 0, skip_tx_size_bits = 0;
    if (!ctx->shut_fast_rate && pcs->ppcs->frm_hdr.tx_mode == TX_MODE_SELECT) {
        if (cand_bf->block_has_coeff) {
            non_skip_tx_size_bits = svt_aom_get_tx_size_bits(
                cand_bf, ctx, pcs, cand_bf->cand->block_mi.tx_depth, /*cand_bf->block_has_coeff*/ 1);
        }

        skip_tx_size_bits = svt_aom_get_tx_size_bits(
            cand_bf, ctx, pcs, cand_bf->cand->block_mi.tx_depth, /*cand_bf->block_has_coeff*/ 0);
    }

    assert(IMPLIES(is_inter_mode(cand_bf->cand->block_mi.mode), skip_tx_size_bits == 0));

    // Decide if block should be signalled as skip (send no coeffs)
    if (!svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) && ctx->blk_skip_decision &&
        cand_bf->block_has_coeff && is_inter_mode(cand_bf->cand->block_mi.mode)) {
        const uint64_t non_skip_cost = RDCOST(
            lambda,
            (*y_coeff_bits + *cb_coeff_bits + *cr_coeff_bits + non_skip_tx_size_bits +
             (uint64_t)ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_coeff_ctx][0]),
            (y_distortion[DIST_SSD][0] + cb_distortion[DIST_SSD][0] + cr_distortion[DIST_SSD][0]));

        const uint64_t skip_cost = RDCOST(
            lambda,
            ((uint64_t)ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_coeff_ctx][1]) + skip_tx_size_bits,
            (y_distortion[DIST_SSD][1] + cb_distortion[DIST_SSD][1] + cr_distortion[DIST_SSD][1]));

        // Update signals to correspond to skip_mode values (no coeffs, etc.)
        if (skip_cost < non_skip_cost) {
            y_distortion[DIST_SSD][0]  = y_distortion[DIST_SSD][1];
            cb_distortion[DIST_SSD][0] = cb_distortion[DIST_SSD][1];
            cr_distortion[DIST_SSD][0] = cr_distortion[DIST_SSD][1];

            y_distortion[DIST_SSIM][0]  = y_distortion[DIST_SSIM][1];
            cb_distortion[DIST_SSIM][0] = cb_distortion[DIST_SSIM][1];
            cr_distortion[DIST_SSIM][0] = cr_distortion[DIST_SSIM][1];
            cand_bf->block_has_coeff    = 0;
            cand_bf->y_has_coeff        = 0;
            cand_bf->u_has_coeff        = 0;
            cand_bf->v_has_coeff        = 0;
            cand_bf->cnt_nz_coeff       = 0;

            // For inter modes, signalling skip means no TX depth is used and the TX type will be DCT_DCT
            cand_bf->cand->block_mi.tx_depth = 0;
            cand_bf->cand->transform_type_uv = DCT_DCT;
            memset(cand_bf->cand->transform_type, DCT_DCT, 16 * sizeof(cand_bf->cand->transform_type[0]));
            memset(&cand_bf->quant_dc, 0, sizeof(QuantDcData));
            memset(&cand_bf->eob, 0, sizeof(EobData));
        }
    }

    uint64_t coeff_rate = 0;
    if (cand_bf->block_has_coeff) {
        coeff_rate = (*y_coeff_bits + *cb_coeff_bits + *cr_coeff_bits + non_skip_tx_size_bits +
                      (uint64_t)ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_coeff_ctx][0]);
    } else {
        coeff_rate = ctx->md_rate_est_ctx->mode_costs.skip_txfm_cost[skip_coeff_ctx][1] + skip_tx_size_bits;
    }

    uint64_t mode_rate            = cand_bf->fast_luma_rate + cand_bf->fast_chroma_rate + coeff_rate;
    uint64_t mode_distortion      = y_distortion[DIST_SSD][0] + cb_distortion[DIST_SSD][0] + cr_distortion[DIST_SSD][0];
    uint64_t mode_ssim_distortion = update_full_cost_ssim
        ? y_distortion[DIST_SSIM][0] + cb_distortion[DIST_SSIM][0] + cr_distortion[DIST_SSIM][0]
        : 0;
    uint64_t mode_cost            = RDCOST(lambda, mode_rate, mode_distortion);

    // If skip_mode is allowed for this candidate, check cost of skip mode compared to regular cost
    if (cand_bf->cand->skip_mode_allowed == true) {
        const uint8_t skip_mode_ctx = ctx->skip_mode_ctx;

        // Skip mode cost
        const uint64_t skip_mode_rate       = ctx->md_rate_est_ctx->mode_costs.skip_mode_cost[skip_mode_ctx][1];
        const uint64_t skip_mode_distortion = y_distortion[DIST_SSD][1] + cb_distortion[DIST_SSD][1] +
            cr_distortion[DIST_SSD][1];
        const uint64_t skip_mode_ssim_distortion = update_full_cost_ssim
            ? y_distortion[DIST_SSIM][1] + cb_distortion[DIST_SSIM][1] + cr_distortion[DIST_SSIM][1]
            : 0;
        const uint64_t skip_mode_cost            = RDCOST(lambda, skip_mode_rate, skip_mode_distortion);

        cand_bf->cand->block_mi.skip_mode = false;
        if (skip_mode_cost <= mode_cost) {
            // Update candidate cost
            mode_cost                         = skip_mode_cost;
            mode_rate                         = skip_mode_rate;
            mode_distortion                   = skip_mode_distortion;
            mode_ssim_distortion              = skip_mode_ssim_distortion;
            cand_bf->cand->block_mi.skip_mode = true;

            // Update signals to correspond to skip_mode values (no coeffs, etc.)
            cand_bf->block_has_coeff         = 0;
            cand_bf->y_has_coeff             = 0;
            cand_bf->u_has_coeff             = 0;
            cand_bf->v_has_coeff             = 0;
            cand_bf->cnt_nz_coeff            = 0;
            cand_bf->cand->block_mi.tx_depth = 0;
            memset(cand_bf->cand->transform_type, DCT_DCT, 16 * sizeof(cand_bf->cand->transform_type[0]));
            cand_bf->cand->transform_type_uv = DCT_DCT;
            memset(&cand_bf->quant_dc, 0, sizeof(QuantDcData));
            memset(&cand_bf->eob, 0, sizeof(EobData));
        }
    }

    // Assign full cost
    // the max was added because when updating to AV2 many of the costs were forced to 0.
    // It can be removed later.
    *(cand_bf->full_cost) = MAX(1, mode_cost);
    cand_bf->total_rate   = MAX(1, mode_rate);
    cand_bf->full_dist    = (uint32_t)mode_distortion;
    if (update_full_cost_ssim) {
        assert(ctx->pd_pass == PD_PASS_1);
        assert(ctx->md_stage == MD_STAGE_3);
        *(cand_bf->full_cost_ssim) = RDCOST(lambda, mode_rate, mode_ssim_distortion);
    }
    return;
}

/************************************************************
 * Coding Loop Context Generation
 ************************************************************/
void svt_aom_coding_loop_context_generation(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    BlkStruct*   blk_ptr = ctx->blk_ptr;
    MacroBlockD* xd      = blk_ptr->av1xd;
    if (!ctx->shut_fast_rate) {
        if (pcs->slice_type == I_SLICE) {
            svt_aom_get_kf_y_mode_ctx(xd, &ctx->intra_luma_top_ctx, &ctx->intra_luma_left_ctx);
        }
        ctx->is_inter_ctx  = svt_av2_get_intra_inter_context(xd);
        ctx->skip_mode_ctx = av1_get_skip_mode_context(xd);
    }
    // Collect Neighbor ref cout
    if (pcs->slice_type != I_SLICE || pcs->ppcs->frm_hdr.allow_intrabc) {
        svt_aom_collect_neighbors_ref_counts_new(blk_ptr->av1xd);
    }

    // Skip Coeff Context
    ctx->skip_coeff_ctx = ctx->rate_est_ctrls.update_skip_coeff_ctx ? av1_get_skip_context(xd) : 0;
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

/*
 * av1_partition_rate_cost function is used to generate the rate of signaling the
 * partition type for a given block.
 */
int64_t svt_aom_partition_rate_cost(PictureParentControlSet* ppcs, const BlockSize bsize, const int mi_row,
                                    const int mi_col, MdRateEstimationContext* md_rate_est_ctx, PartitionType p,
                                    const PartitionContextType left_ctx, const PartitionContextType above_ctx) {
    // TODO: Update partition cost
    UNUSED(ppcs);
    UNUSED(bsize);
    UNUSED(mi_row);
    UNUSED(mi_col);
    UNUSED(md_rate_est_ctx);
    UNUSED(p);
    UNUSED(left_ctx);
    UNUSED(above_ctx);
    // cost shouldn't be 0
    return 1;
}
