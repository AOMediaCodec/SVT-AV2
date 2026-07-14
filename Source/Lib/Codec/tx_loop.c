/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "coding_loop.h"
#include "rd_cost.h"
#include "sequence_control_set.h"
#include "tx_loop.h"
#include "aom_dsp_rtcd.h" // svt_av2_compute_cul_level

#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/av2_quantize.h"
#include "avm_compat/av2/encoder/encodemb.h" // RUN_TYPE, TRELLIS_OPT_TYPE, dry-run/trellis enums
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/common/txb_common.h" // get_txb_ctx + ENTROPY_CONTEXT (vendored)

static const PredictionFunc product_prediction_fun_table[2] = {svt_av2_intra_prediction,
                                                               svt_aom_inter_pu_prediction_av1};

void av2_encode_intra_block_plane(const AV2_COMMON* cm, MACROBLOCK* x, BLOCK_SIZE bsize, int plane, RUN_TYPE dry_run,
                                  TRELLIS_OPT_TYPE enable_optimize_b);

#if 0 // for debugging
static void dump_16bit_block_to_file(const char* prefix,
                                     uint32_t    dump_idx,
                                     const uint16_t* y,
                                     int         y_stride,
                                     const uint16_t* u,
                                     int         u_stride,
                                     const uint16_t* v,
                                     int         v_stride,
                                     int         y_w,
                                     int         y_h,
                                     int         uv_w,
                                     int         uv_h) {
    char file_name[160];
    snprintf(file_name, sizeof(file_name), "%s_%06u_%dx%d.yuv", prefix, dump_idx, y_w, y_h);

    FILE* f = fopen(file_name, "wb");
    if (!f) {
        return;
    }

    uint8_t* y8 = (uint8_t*)malloc((size_t)y_w * y_h);
    uint8_t* u8 = (uint8_t*)malloc((size_t)uv_w * uv_h);
    uint8_t* v8 = (uint8_t*)malloc((size_t)uv_w * uv_h);
    if (!y8 || !u8 || !v8) {
        free(y8);
        free(u8);
        free(v8);
        fclose(f);
        return;
    }

    svt_convert_16bit_to_8bit((uint16_t*)y, y_stride, y8, y_w, y_w, y_h);
    svt_convert_16bit_to_8bit((uint16_t*)u, u_stride, u8, uv_w, uv_w, uv_h);
    svt_convert_16bit_to_8bit((uint16_t*)v, v_stride, v8, uv_w, uv_w, uv_h);

    fwrite(y8, 1, (size_t)y_w * y_h, f);
    fwrite(u8, 1, (size_t)uv_w * uv_h, f);
    fwrite(v8, 1, (size_t)uv_w * uv_h, f);

    free(y8);
    free(u8);
    free(v8);
    fclose(f);
}
#endif
#if 0 // for debugging
static void dump_8bit_block_to_file(const char* prefix,
                                    uint32_t    dump_idx,
                                    const uint8_t* y,
                                    int         y_stride,
                                    const uint8_t* u,
                                    int         u_stride,
                                    const uint8_t* v,
                                    int         v_stride,
                                    int         y_w,
                                    int         y_h,
                                    int         uv_w,
                                    int         uv_h) {
    char file_name[160];
    snprintf(file_name, sizeof(file_name), "%s_%06u_%dx%d.yuv", prefix, dump_idx, y_w, y_h);

    FILE* f = fopen(file_name, "wb");
    if (!f) {
        return;
    }

    for (int row = 0; row < y_h; ++row) {
        fwrite(y + row * y_stride, 1, (size_t)y_w, f);
    }
    for (int row = 0; row < uv_h; ++row) {
        fwrite(u + row * u_stride, 1, (size_t)uv_w, f);
    }
    for (int row = 0; row < uv_h; ++row) {
        fwrite(v + row * v_stride, 1, (size_t)uv_w, f);
    }

    fclose(f);
}
#endif

static void copy_xd_recon_to_cand_buffer(MACROBLOCKD* xd, ModeDecisionContext* ctx,
                                         ModeDecisionCandidateBuffer* cand_bf) {
    uint8_t*  dst_y        = cand_bf->recon->y_buffer;
    uint16_t* src_y        = xd->plane[0].dst.buf;
    const int y_w          = ctx->blk_geom->bwidth;
    const int y_h          = ctx->blk_geom->bheight;
    const int y_src_stride = xd->plane[0].dst.stride;
    const int y_dst_stride = cand_bf->recon->y_stride;
    svt_convert_16bit_to_8bit(src_y, y_src_stride, dst_y, y_dst_stride, y_w, y_h);

    uint8_t*  dst_u        = cand_bf->recon->u_buffer;
    uint16_t* src_u        = xd->plane[1].dst.buf;
    const int uv_w         = ctx->blk_geom->bwidth_uv;
    const int uv_h         = ctx->blk_geom->bheight_uv;
    const int u_src_stride = xd->plane[1].dst.stride;
    const int u_dst_stride = cand_bf->recon->u_stride;
    svt_convert_16bit_to_8bit(src_u, u_src_stride, dst_u, u_dst_stride, uv_w, uv_h);

    uint8_t*  dst_v        = cand_bf->recon->v_buffer;
    uint16_t* src_v        = xd->plane[2].dst.buf;
    const int v_src_stride = xd->plane[2].dst.stride;
    const int v_dst_stride = cand_bf->recon->v_stride;
    svt_convert_16bit_to_8bit(src_v, v_src_stride, dst_v, v_dst_stride, uv_w, uv_h);
}

#if 0 // not needed
static void copy_cand_pred_to_xd_dst_buffer(MACROBLOCKD* xd, ModeDecisionContext* ctx,
                                            ModeDecisionCandidateBuffer* cand_bf) {
    // uint8_t*  src_y        = cand_bf->pred->y_buffer;
    // uint16_t* dst_y        = xd->plane[0].dst.buf;
    // const int y_w          = ctx->blk_geom->bwidth;
    // const int y_h          = ctx->blk_geom->bheight;
    // const int y_src_stride = cand_bf->pred->y_stride;
    // const int y_dst_stride = xd->plane[0].dst.stride;
    // svt_convert_8bit_to_16bit(src_y, y_src_stride, dst_y, y_dst_stride, y_w, y_h);

    uint8_t*  src_u        = cand_bf->pred->u_buffer;
    uint16_t* dst_u        = xd->plane[1].dst.buf;
    const int uv_w         = ctx->blk_geom->bwidth_uv;
    const int uv_h         = ctx->blk_geom->bheight_uv;
    const int u_src_stride = cand_bf->pred->u_stride;
    const int u_dst_stride = xd->plane[1].dst.stride;
    svt_convert_8bit_to_16bit(src_u, u_src_stride, dst_u, u_dst_stride, uv_w, uv_h);

    uint8_t*  src_v        = cand_bf->pred->v_buffer;
    uint16_t* dst_v        = xd->plane[2].dst.buf;
    const int v_src_stride = cand_bf->pred->v_stride;
    const int v_dst_stride = xd->plane[2].dst.stride;
    svt_convert_8bit_to_16bit(src_v, v_src_stride, dst_v, v_dst_stride, uv_w, uv_h);
}
#endif
#if 0 // for debugging
static void dump_cand_recon_to_file(ModeDecisionContext* ctx, const ModeDecisionCandidateBuffer* cand_bf) {
    static uint32_t dump_idx = 0;

    char file_name[128];
    snprintf(file_name,
             sizeof(file_name),
             "av2_cand_recon_%06u_%ux%u.yuv",
             dump_idx++,
             ctx->blk_geom->bwidth,
             ctx->blk_geom->bheight);

    FILE* f = fopen(file_name, "wb");
    if (!f) {
        return;
    }

    const uint8_t* y = cand_bf->recon->y_buffer;
    const uint8_t* u = cand_bf->recon->u_buffer;
    const uint8_t* v = cand_bf->recon->v_buffer;

    const int y_w = ctx->blk_geom->bwidth;
    const int y_h = ctx->blk_geom->bheight;
    const int uv_w = ctx->blk_geom->bwidth_uv;
    const int uv_h = ctx->blk_geom->bheight_uv;

    for (int row = 0; row < y_h; ++row) {
        fwrite(y + row * cand_bf->recon->y_stride, 1, (size_t)y_w, f);
    }
    for (int row = 0; row < uv_h; ++row) {
        fwrite(u + row * cand_bf->recon->u_stride, 1, (size_t)uv_w, f);
    }
    for (int row = 0; row < uv_h; ++row) {
        fwrite(v + row * cand_bf->recon->v_stride, 1, (size_t)uv_w, f);
    }

    fclose(f);
}
#endif

void copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd);

static void init_x_from_cand_bf(MACROBLOCK* x, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf) {
    x->plane[0].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->y_buffer)[0]);
    x->plane[0].qcoeff          = (tran_low_t*)cand_bf->quant->y_buffer;
    x->plane[0].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->y_buffer;
    x->plane[0].eobs            = cand_bf->eob2.y;
    x->plane[0].bobs            = cand_bf->bob.y;
    x->plane[0].txb_entropy_ctx = cand_bf->txb_ctx.y;

    x->plane[1].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->u_buffer)[0]);
    x->plane[1].qcoeff          = (tran_low_t*)cand_bf->quant->u_buffer;
    x->plane[1].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->u_buffer;
    x->plane[1].eobs            = cand_bf->eob2.u;
    x->plane[1].bobs            = cand_bf->bob.u;
    x->plane[1].txb_entropy_ctx = cand_bf->txb_ctx.u;

    x->plane[2].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->v_buffer)[0]);
    x->plane[2].qcoeff          = (tran_low_t*)cand_bf->quant->v_buffer;
    x->plane[2].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->v_buffer;
    x->plane[2].eobs            = cand_bf->eob2.v;
    x->plane[2].bobs            = cand_bf->bob.v;
    x->plane[2].txb_entropy_ctx = cand_bf->txb_ctx.v;

    MACROBLOCKD* xd = &x->e_mbd;
    for (int32_t plane = 0; plane < 3; ++plane) {
        xd->plane[plane].dst.buf    = cand_bf->pred_buf16[plane];
        xd->plane[plane].dst.stride = cand_bf->pred_stride16;
    }

    copy_cand_to_xd(cand_bf, xd);
}

static void av2_encode_intra_planes(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                    ModeDecisionCandidateBuffer* cand_bf) {
    MACROBLOCK*  x  = ctx->blk_ptr->av2x;
    MACROBLOCKD* xd = &x->e_mbd;
    //MB_MODE_INFO* mbmi = xd->mi[0];
    memset(&cand_bf->bob, 0, sizeof(cand_bf->bob));
    memset(&cand_bf->txb_ctx, 0, sizeof(cand_bf->txb_ctx));
    const int        start_plane = 0;
    const int        end_plane   = MAX_MB_PLANE;
    const BLOCK_SIZE bsize       = (BLOCK_SIZE)ctx->blk_geom->bsize;

#if 0
    static uint32_t debug_dump_idx = 0;
    const uint32_t  cur_dump_idx   = debug_dump_idx++;

    dump_16bit_block_to_file("av2_src_block",
                             cur_dump_idx,
                             (const uint16_t*)x->plane[0].src.buf,
                             x->plane[0].src.stride,
                             (const uint16_t*)x->plane[1].src.buf,
                             x->plane[1].src.stride,
                             (const uint16_t*)x->plane[2].src.buf,
                             x->plane[2].src.stride,
                             ctx->blk_geom->bwidth,
                             ctx->blk_geom->bheight,
                             ctx->blk_geom->bwidth_uv,
                             ctx->blk_geom->bheight_uv);

    dump_16bit_block_to_file("av2_xd_dst_pred_block",
                             cur_dump_idx,
                             (const uint16_t*)x->e_mbd.plane[0].dst.buf,
                             x->e_mbd.plane[0].dst.stride,
                             (const uint16_t*)x->e_mbd.plane[1].dst.buf,
                             x->e_mbd.plane[1].dst.stride,
                             (const uint16_t*)x->e_mbd.plane[2].dst.buf,
                             x->e_mbd.plane[2].dst.stride,
                             ctx->blk_geom->bwidth,
                             ctx->blk_geom->bheight,
                             ctx->blk_geom->bwidth_uv,
                             ctx->blk_geom->bheight_uv);
#endif
    for (int plane = start_plane; plane < end_plane; ++plane) {
#if USE_AV2_RDOQ
        // Populate xd->tmp_sign from U's quantized coefficients before V's
        // RDOQ runs. The RDOQ trellis uses v_dc_sign_cost[tmp_sign[pos]] for
        // V's DC sign cost, conditioned on U's coefficient signs. tmp_sign is
        // normally set during bitstream writing (av2_write_sig_txtype), which
        // runs after MD — so it's stale here. Fill it from U's qcoeff so V's
        // RDOQ sees correct cross-component context.
        if (plane == AVM_PLANE_V) {
            TX_SIZE           chroma_tx = av2_get_tx_size(AVM_PLANE_U, xd);
            int               n_coeffs  = av2_get_max_eob(chroma_tx);
            const tran_low_t* u_qcoeff  = x->plane[AVM_PLANE_U].qcoeff;
            memset(xd->tmp_sign, 0, n_coeffs * sizeof(xd->tmp_sign[0]));
            for (int i = 0; i < n_coeffs; i++) {
                if (u_qcoeff[i] != 0) {
                    xd->tmp_sign[i] = (u_qcoeff[i] < 0) ? 2 : 1;
                }
            }
        }
#endif
        av2_encode_intra_block_plane(
            pcs->ppcs->av2_cm,
            x,
            bsize,
            plane,
            OUTPUT_ENABLED,
#if USE_AV2_RDOQ
            (plane == 0 || pcs->ppcs->av2_cm->seq_params.enable_cctx) ? FULL_TRELLIS_OPT : NO_TRELLIS_OPT
#else
            NO_TRELLIS_OPT
#endif
        );
    }
    copy_xd_recon_to_cand_buffer(xd, ctx, cand_bf);

    cand_bf->eob             = cand_bf->eob2;
    cand_bf->y_has_coeff     = cand_bf->eob2.y[0] ? 1 : 0;
    cand_bf->u_has_coeff     = cand_bf->eob2.u[0] ? 1 : 0;
    cand_bf->v_has_coeff     = cand_bf->eob2.v[0] ? 1 : 0;
    cand_bf->block_has_coeff = (cand_bf->y_has_coeff || cand_bf->u_has_coeff || cand_bf->v_has_coeff) ? true : false;

#if 0
    dump_8bit_block_to_file("av2_pred_block",
                                cur_dump_idx,
                                (const uint8_t*)cand_bf->pred->y_buffer,
                                cand_bf->pred->y_stride,
                                (const uint8_t*)cand_bf->pred->u_buffer,
                                cand_bf->pred->u_stride,
                                (const uint8_t*)cand_bf->pred->v_buffer,
                                cand_bf->pred->v_stride,
                                ctx->blk_geom->bwidth,
                                ctx->blk_geom->bheight,
                                ctx->blk_geom->bwidth_uv,
                                ctx->blk_geom->bheight_uv);

    dump_16bit_block_to_file("av2_xd_dst_block",
                             cur_dump_idx,
                             (const uint16_t*)x->e_mbd.plane[0].dst.buf,
                             x->e_mbd.plane[0].dst.stride,
                             (const uint16_t*)x->e_mbd.plane[1].dst.buf,
                             x->e_mbd.plane[1].dst.stride,
                             (const uint16_t*)x->e_mbd.plane[2].dst.buf,
                             x->e_mbd.plane[2].dst.stride,
                             ctx->blk_geom->bwidth,
                             ctx->blk_geom->bheight,
                             ctx->blk_geom->bwidth_uv,
                             ctx->blk_geom->bheight_uv);
    dump_cand_recon_to_file(ctx, cand_bf);
#endif
}

void av2_full_loop_core(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                        PictureBufferDesc* input_pic, BlockLocation* loc) {
    ModeDecisionCandidate* cand                     = cand_bf->cand;
    const uint32_t         input_origin_index       = loc->input_origin_index;
    const uint32_t         input_cb_origin_in_index = loc->input_cb_origin_in_index;

    MACROBLOCK* const x = ctx->blk_ptr->av2x;
    init_x_from_cand_bf(x, ctx, cand_bf);
    MACROBLOCKD* const xd   = &x->e_mbd;
    MB_MODE_INFO*      mbmi = xd->mi[0];

    uint64_t y_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL];
    uint64_t cb_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL];
    uint64_t cr_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL];
    memset(y_full_distortion, 0, sizeof(y_full_distortion));
    memset(cb_full_distortion, 0, sizeof(cb_full_distortion));
    memset(cr_full_distortion, 0, sizeof(cr_full_distortion));

    //uint64_t      y_coeff_bits  = 0;
    uint64_t      cb_coeff_bits = 0;
    uint64_t      cr_coeff_bits = 0;
    uint32_t      full_lambda   = ctx->hbd_md ? ctx->full_lambda_md[SVT_10_BIT_MD] : ctx->full_lambda_md[SVT_8_BIT_MD];
    const int32_t is_inter      = (is_inter_mode(cand->block_mi.mode) || cand->block_mi.use_intrabc) ? true : false;
    cand_bf->full_dist          = 0;
    // Set Skip Flag
    cand->block_mi.skip_mode = false;
    if (is_inter_mode(cand->block_mi.mode)) {
        //opt_non_translation_motion_mode(pcs, ctx, cand_bf, cand);
        if (ctx->mds_do_chroma || ctx->mds_do_ifs || cand_bf->valid_luma_pred == 0 || ctx->need_hbd_comp_mds3) {
            // Perform INTER prediction
            product_prediction_fun_table[1](ctx->hbd_md, ctx, pcs, cand_bf);
            cand_bf->valid_luma_pred = 1;
        }
    } else if (ctx->mds_do_chroma || ctx->need_hbd_comp_mds3) {
        /* For intra, the luma pred should be valid from MDS0(there is no refinement - ifs, wm, etc. - that causes
         * inter to sometimes be invalid. If the encoder is changed so that luma pred becomes invalid, we should add that
         * check above to ensure the prediction is always valid before the transform.*/
        assert(cand_bf->valid_luma_pred);
        ctx->uv_intra_comp_only = ctx->need_hbd_comp_mds3 ? false : true;
        // Here, the mode is INTRA, but if intra_bc is used, must use inter prediction function
        product_prediction_fun_table[cand_bf->cand->block_mi.use_intrabc](ctx->hbd_md, ctx, pcs, cand_bf);
    }

    uint64_t pred_sse = 0;
    // Pixel-domain distortion: cand_bf->pred is always 8-bit b/c prediction funcs
    // converts 16-bit xd recon to 8-bit). Use the 8-bit enhanced_pic as source regardless
    // of hbd_md, since strides are sample-equivalent.
    {
        assert(ctx->hbd_md == 0); // temporary
        SpatialFullDistType spatial_full_dist_type_fun = ctx->hbd_md ? svt_full_distortion_kernel16_bits
                                                                     : svt_spatial_full_distortion_kernel;
        PictureBufferDesc*  src                        = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
        const uint32_t      y_w = MIN(ctx->blk_geom->bwidth, pcs->ppcs->aligned_width - ctx->blk_org_x);
        const uint32_t      y_h = MIN(ctx->blk_geom->bheight, pcs->ppcs->aligned_height - ctx->blk_org_y);
        pred_sse += (uint32_t)spatial_full_dist_type_fun(src->y_buffer,
                                                         input_origin_index,
                                                         src->y_stride,
                                                         cand_bf->pred->y_buffer,
                                                         0,
                                                         cand_bf->pred->y_stride,
                                                         y_w,
                                                         y_h);
        if (ctx->has_uv && ctx->blk_geom->bwidth_uv) {
            const uint32_t uv_w = MIN(ctx->blk_geom->bwidth_uv,
                                      (pcs->ppcs->aligned_width >> 1) - (ctx->round_origin_x >> 1));
            const uint32_t uv_h = MIN(ctx->blk_geom->bheight_uv,
                                      (pcs->ppcs->aligned_height >> 1) - (ctx->round_origin_y >> 1));
            pred_sse += (uint32_t)spatial_full_dist_type_fun(src->u_buffer,
                                                             input_cb_origin_in_index,
                                                             src->u_stride,
                                                             cand_bf->pred->u_buffer,
                                                             0,
                                                             cand_bf->pred->u_stride,
                                                             uv_w,
                                                             uv_h);
            pred_sse += (uint32_t)spatial_full_dist_type_fun(src->v_buffer,
                                                             input_cb_origin_in_index,
                                                             src->v_stride,
                                                             cand_bf->pred->v_buffer,
                                                             0,
                                                             cand_bf->pred->v_stride,
                                                             uv_w,
                                                             uv_h);
        }
    }

    // Initialize luma CBF
    cand_bf->y_has_coeff = 0;
    cand_bf->u_has_coeff = 0;
    cand_bf->v_has_coeff = 0;

#if USE_AV2_RDOQ
    // RDOQ needs cost tables, base lambda, and a scratch coef_info buffer
    // on the MACROBLOCK. SVT keeps the tables on MdRateEstimationContext
    // (per-thread MD ctx) and the lambda in ctx->full_lambda_md; just point
    // x at them. coef_info is a per-coefficient parity-hiding scratch buffer
    // sized for MAX_TX_SQUARE (64x64 = 4096 entries). The init loop in
    // av2_optimize_txb_new clears coef_info[0..eob) unconditionally even
    // though parity hiding is off in SVT, so the pointer must be valid.
    // _Thread_local because MD runs on multiple worker threads.
    x->coef_info   = ctx->rdoq_coef_info_buf;
    x->coeff_costs = ctx->md_rate_est_ctx->coeff_costs;
    x->mode_costs  = ctx->md_rate_est_ctx->mode_costs;
    (void)full_lambda;
    x->rdmult    = av2_compute_rd_mult_based_on_qindex(pcs->ppcs->av2_cm,
                                                       pcs->ppcs->frm_hdr.quantization_params.base_q_idx,
                                                       pcs->scs->allintra ? 0 : 1,
                                                       pcs->scs->static_config.pred_structure == 1 ? 0 : 1);

    // Point pd->above/left_entropy_context at SVT's MD neighbor arrays
    // so the vendored av2_get_entropy_contexts (restored in rd.c) can
    // memcpy real neighbor context into local ta[]/tl[]. The vendored
    // get_txb_ctx then derives TXB_CTX from those arrays directly.
    {
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            NeighborArrayUnit*        na = (plane == 0)
                ? ctx->luma_dc_sign_level_coeff_na
                : (plane == 1 ? ctx->cb_dc_sign_level_coeff_na : ctx->cr_dc_sign_level_coeff_na);
            struct macroblockd_plane* pd = &xd->plane[plane];
            if (na) {
                const uint32_t org_x      = (plane == 0) ? ctx->blk_org_x : (ctx->round_origin_x >> 1);
                const uint32_t org_y      = (plane == 0) ? ctx->blk_org_y : (ctx->round_origin_y >> 1);
                const uint32_t top_idx    = get_neighbor_array_unit_top_index(na, org_x);
                const uint32_t left_idx   = get_neighbor_array_unit_left_index(na, org_y);
                pd->above_entropy_context = (ENTROPY_CONTEXT*)(na->top_array + top_idx);
                pd->left_entropy_context  = (ENTROPY_CONTEXT*)(na->left_array + left_idx);
            } else {
                pd->above_entropy_context = NULL;
                pd->left_entropy_context  = NULL;
            }
        }
    }
    // Ensure xd->is_chroma_ref is set so av2_encode_intra_block_plane runs the
    // chroma planes. Without this, the vendored function returns early at
    // `if (plane && !xd->is_chroma_ref) return;`, skipping U/V RDOQ entirely.
    x->e_mbd.is_chroma_ref = ctx->has_uv ? 1 : 0;
    memset(x->svt_rdoq_rate, 0, sizeof(x->svt_rdoq_rate));
#endif

    //if(cand_bf->cand->mbmi.mode == NEWMV){
    //copy_cand_pred_to_xd_dst_buffer(&ctx->blk_ptr->av2x->e_mbd, ctx, cand_bf);
    //printf("");
    //}

    {
        if (is_inter) {
            memset(&cand_bf->bob, 0, sizeof(cand_bf->bob));
            memset(&cand_bf->txb_ctx, 0, sizeof(cand_bf->txb_ctx));

            av2_encode_sb(pcs->ppcs->av2_cm, x, mbmi->sb_type[xd->tree_type == CHROMA_PART], OUTPUT_ENABLED, 0, 3);

            copy_xd_recon_to_cand_buffer(xd, ctx, cand_bf);

            cand_bf->eob             = cand_bf->eob2;
            cand_bf->y_has_coeff     = cand_bf->eob2.y[0] ? 1 : 0;
            cand_bf->u_has_coeff     = cand_bf->eob2.u[0] ? 1 : 0;
            cand_bf->v_has_coeff     = cand_bf->eob2.v[0] ? 1 : 0;
            cand_bf->block_has_coeff = (cand_bf->y_has_coeff || cand_bf->u_has_coeff || cand_bf->v_has_coeff) ? true
                                                                                                              : false;
        } else {
            av2_encode_intra_planes(pcs, ctx, cand_bf);
        }

        // Pixel-domain distortion: cand_bf->recon is always 8-bit after av2_encode_intra_planes
        // (copy_xd_recon_to_cand_buffer converts 16-bit xd recon to 8-bit). Use the 8-bit
        // enhanced_pic as source regardless of hbd_md, since strides are sample-equivalent.
        {
            assert(ctx->hbd_md == 0); // temporary
            SpatialFullDistType spatial_full_dist_type_fun = ctx->hbd_md ? svt_full_distortion_kernel16_bits
                                                                         : svt_spatial_full_distortion_kernel;
            PictureBufferDesc*  src = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
            const uint32_t      y_w = MIN(ctx->blk_geom->bwidth, pcs->ppcs->aligned_width - ctx->blk_org_x);
            const uint32_t      y_h = MIN(ctx->blk_geom->bheight, pcs->ppcs->aligned_height - ctx->blk_org_y);
            cand_bf->full_dist      = (uint32_t)spatial_full_dist_type_fun(src->y_buffer,
                                                                           input_origin_index,
                                                                           src->y_stride,
                                                                           cand_bf->recon->y_buffer,
                                                                           0,
                                                                           cand_bf->recon->y_stride,
                                                                           y_w,
                                                                           y_h);
            if (ctx->has_uv && ctx->blk_geom->bwidth_uv) {
                const uint32_t uv_w = MIN(ctx->blk_geom->bwidth_uv,
                                          (pcs->ppcs->aligned_width >> 1) - (ctx->round_origin_x >> 1));
                const uint32_t uv_h = MIN(ctx->blk_geom->bheight_uv,
                                          (pcs->ppcs->aligned_height >> 1) - (ctx->round_origin_y >> 1));
                cand_bf->full_dist += (uint32_t)spatial_full_dist_type_fun(src->u_buffer,
                                                                           input_cb_origin_in_index,
                                                                           src->u_stride,
                                                                           cand_bf->recon->u_buffer,
                                                                           0,
                                                                           cand_bf->recon->u_stride,
                                                                           uv_w,
                                                                           uv_h);
                cand_bf->full_dist += (uint32_t)spatial_full_dist_type_fun(src->v_buffer,
                                                                           input_cb_origin_in_index,
                                                                           src->v_stride,
                                                                           cand_bf->recon->v_buffer,
                                                                           0,
                                                                           cand_bf->recon->v_stride,
                                                                           uv_w,
                                                                           uv_h);

                *cand_bf->full_cost = cand_bf->full_dist;
            }
        }

#if USE_AV2_RDOQ
        // cul_level feedback: after RDOQ modifies qcoeff in place, compute the
        // per-TU cul_level from the RDOQ output and store on cand_bf->quant_dc.
        // SVT's block-finalize (update_ctx_na_from_blk) then propagates these
        // bytes into the MD dc_sign_level_coeff NA so the next block's RDOQ
        // sees real post-RDOQ neighbor context. Without this the NA carries
        // pre-RDOQ values -> context drifts across blocks.
        {
            const TX_SIZE     tx_size_y_fb  = (TX_SIZE)tx_depth_to_tx_size[0][ctx->blk_geom->bsize];
            const TX_SIZE     tx_size_uv_fb = (TX_SIZE)av1_get_max_uv_txsize(ctx->blk_geom->bsize, 1, 1);
            const TxType      tx_type_dctdc = DCT_DCT; // bring-up: DCT_DCT only
            const SCAN_ORDER* so_y          = get_scan(tx_size_y_fb, tx_type_dctdc);
            const SCAN_ORDER* so_uv         = get_scan(tx_size_uv_fb, tx_type_dctdc);
            MACROBLOCK*       x_fb          = ctx->blk_ptr->av2x;
            // Single-TU bring-up (USE_FIXED_PART=8): txb_itr=0 only.
            uint16_t eob_y         = x_fb->plane[0].eobs[0];
            uint16_t eob_u         = x_fb->plane[1].eobs[0];
            uint16_t eob_v         = x_fb->plane[2].eobs[0];
            cand_bf->quant_dc.y[0] = (int8_t)svt_av2_compute_cul_level(
                so_y->scan, (const int32_t*)x_fb->plane[0].qcoeff, &eob_y);
            cand_bf->quant_dc.u[0] = (int8_t)svt_av2_compute_cul_level(
                so_uv->scan, (const int32_t*)x_fb->plane[1].qcoeff, &eob_u);
            cand_bf->quant_dc.v[0] = (int8_t)svt_av2_compute_cul_level(
                so_uv->scan, (const int32_t*)x_fb->plane[2].qcoeff, &eob_v);
        }

        assert(IMPLIES(!cand_bf->block_has_coeff, pred_sse == cand_bf->full_dist));
        svt_aom_full_cost(ctx, cand_bf, x->rdmult, pred_sse);
#endif

        return;
    }

    //uint8_t start_tx_depth = 0;
    //uint8_t end_tx_depth   = 0;
    //get_start_end_tx_depth(pcs, ctx, cand_bf, &start_tx_depth, &end_tx_depth);
    //Y Residual: residual for INTRA is computed inside the TU loop
    if (is_inter) {
        //Y Residual
        svt_aom_residual_kernel(input_pic->y_buffer,
                                input_origin_index,
                                input_pic->y_stride,
                                cand_bf->pred->y_buffer,
                                0,
                                cand_bf->pred->y_stride,
                                (int16_t*)cand_bf->residual->y_buffer,
                                0,
                                cand_bf->residual->y_stride,
                                ctx->hbd_md,
                                ctx->blk_geom->bwidth,
                                ctx->blk_geom->bheight);
    }
    // Check if should perform TX type search
    //if (ctx->blk_geom->sq_size <= 64 && start_tx_depth == 0 && end_tx_depth == 0 ){//&& // TXS off
    //!pcs->ppcs->sc_class1 && // Can't be SC b/c SC tries DCT_DCT and IDTX when only_dct_dct is 1
    // search_dct_dct_only(pcs,
    //                     ctx,
    //                     cand_bf,
    //                     0 /*tx_depth*/,
    //                     is_inter)) { // TXT off

    //uint8_t tx_search_skip_flag = 0;
    //if (ctx->perform_mds1 && ctx->md_stage == MD_STAGE_3 && ctx->tx_shortcut_ctrls.bypass_tx_th &&
    //    !cand_bf->block_has_coeff &&
    //    ((cand_bf->luma_fast_dist * ctx->tx_shortcut_ctrls.bypass_tx_th) <
    //     (uint32_t)(ctx->blk_geom->bheight * ctx->blk_geom->bwidth * ctx->qp_index))) {
    //    tx_search_skip_flag = 1;
    //}
    //perform_dct_dct_tx(
    //    pcs, ctx, cand_bf, tx_search_skip_flag, ctx->blk_ptr->qindex, &y_coeff_bits, y_full_distortion);
    //} else {
    //perform_tx_partitioning(
    //    cand_bf, ctx, pcs, start_tx_depth, end_tx_depth, ctx->blk_ptr->qindex, &y_coeff_bits, y_full_distortion);
    //}
    // Update coeff info based on luma TX so that chroma can take advantage of most accurate info
    cand_bf->block_has_coeff = (cand_bf->y_has_coeff) ? 1 : 0;

    const uint16_t txb_count = tx_blocks_per_depth[ctx->blk_geom->bsize][cand->block_mi.tx_depth];
    cand_bf->cnt_nz_coeff    = 0;
    for (uint8_t txb_itr = 0; txb_itr < txb_count; txb_itr++) {
        cand_bf->cnt_nz_coeff += cand_bf->eob.y[txb_itr];
    }
    //CHROMA
    if (ctx->mds_do_chroma) {
        assert(ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1);
        ctx->chroma_complexity = COMPONENT_LUMA;
        ctx->cfl_complexity    = COMPONENT_LUMA;
        if ((ctx->cfl_ctrls.enabled && ctx->cfl_ctrls.cplx_th) ||
            (ctx->tx_shortcut_ctrls.chroma_detector_level && ctx->md_stage == MD_STAGE_3 &&
             (ctx->tx_shortcut_ctrls.apply_pf_on_coeffs || ctx->use_tx_shortcuts_mds3))) {
            //chroma_complexity_check_pred(ctx, cand_bf, input_pic, loc, 1 /*use_var*/);
        }

        const uint16_t cb_qindex     = ctx->qp_index;
        bool           cfl_performed = false;
        if (!ctx->cfl_ctrls.cplx_th || ctx->cfl_complexity == COMPONENT_CHROMA) {
            if (!is_inter && ctx->md_stage == MD_STAGE_3 && ctx->cfl_ctrls.enabled &&
                MAX(ctx->blk_geom->bheight, ctx->blk_geom->bwidth) <= 32) {
                // Test CFL if allowable:
                // 1: Recon the Luma and form the pred_buf_q3
                // 2: Loop over alphas and find the best CFL params
                // 3: Compare CFL cost to the best non-CFL chroma mode and select best
                //cfl_prediction(pcs, cand_bf, ctx, input_pic, input_cb_origin_in_index, 0);

                cfl_performed = true;
            }
        }
        //Cb Residual
        svt_aom_residual_kernel(input_pic->u_buffer,
                                input_cb_origin_in_index,
                                input_pic->u_stride,
                                cand_bf->pred->u_buffer,
                                0,
                                cand_bf->pred->u_stride,
                                (int16_t*)cand_bf->residual->u_buffer,
                                0,
                                cand_bf->residual->u_stride,
                                ctx->hbd_md,
                                ctx->blk_geom->bwidth_uv,
                                ctx->blk_geom->bheight_uv);

        //Cr Residual
        svt_aom_residual_kernel(input_pic->v_buffer,
                                input_cb_origin_in_index,
                                input_pic->v_stride,
                                cand_bf->pred->v_buffer,
                                0,
                                cand_bf->pred->v_stride,
                                (int16_t*)cand_bf->residual->v_buffer,
                                0,
                                cand_bf->residual->v_stride,
                                ctx->hbd_md,
                                ctx->blk_geom->bwidth_uv,
                                ctx->blk_geom->bheight_uv);
        svt_aom_full_loop_uv(pcs,
                             ctx,
                             cand_bf,
                             input_pic,
                             COMPONENT_CHROMA,
                             cb_qindex,
                             cb_full_distortion,
                             cr_full_distortion,
                             &cb_coeff_bits,
                             &cr_coeff_bits,
                             1);
        // If CFL is performed, check independent chroma vs. cfl.
        // If independent chroma data is unavailable, update the chroma fast rate, since the rate computed
        // at MDS0 assumes UV_DC_PRED is used.
        if (cfl_performed) {
            if (ctx->ind_uv_avail) {
                // If palette is used for the chroma mode (currently not supported) the intra_chroma_mode must be UV_DC_PRED
                assert(cand->palette_info == NULL || cand->palette_size[1] == 0);
                // check_best_indepedant_cfl(pcs,
                //                           input_pic,
                //                           ctx,
                //                           input_cb_origin_in_index,
                //                                       0,
                //                           cand_bf,
                //                                       (uint8_t)cb_qindex,
                //                           cb_full_distortion,
                //                           cr_full_distortion,
                //                                       &cb_coeff_bits,
                //                                       &cr_coeff_bits);
            } else {
                cand_bf->fast_chroma_rate = svt_aom_get_intra_uv_fast_rate(pcs, ctx, cand_bf, 1);
            }
        }
    }
    cand_bf->block_has_coeff = (cand_bf->y_has_coeff || cand_bf->u_has_coeff || cand_bf->v_has_coeff) ? true : false;
    //svt_aom_full_cost(pcs,
    //                  ctx,
    //                  cand_bf,
    //                  full_lambda,
    //                  y_full_distortion,
    //                  cb_full_distortion,
    //                  cr_full_distortion,
    //                  &y_coeff_bits,
    //                  &cb_coeff_bits,
    //                  &cr_coeff_bits);
}
