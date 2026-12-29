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
#include "aom_dsp_rtcd.h"
#include "enc_inter_prediction.h"
#include "neighbor_arrays.h"
#include "recon_intra.h"
#include "avm_compat/av2/common/cfl.h"
#include "avm_compat/av2/common/pred_common.h"
#include "config/av2_rtcd.h"
#include "intra_prediction.h"
#include "enc_intra_prediction.h"

#include "avm_compat/av2/encoder/tx_search.h"
#include "avm_compat/av2/encoder/encodemb.h"

static const PredictionFunc product_prediction_fun_table[2] = {svt_av2_intra_prediction,
                                                               svt_aom_inter_pu_prediction_av2};

static void copy_xd_tx_to_cand_buffer(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                      ModeDecisionCandidateBuffer* cand_bf, MACROBLOCK* x) {
    MACROBLOCKD*  xd   = &x->e_mbd;
    MB_MODE_INFO* mbmi = xd->mi[0];
    AV2_COMMON*   cm   = pcs->ppcs->av2_cm;

    cand_bf->y_has_coeff = false;
    cand_bf->u_has_coeff = false;
    cand_bf->v_has_coeff = false;

    const int plane_start = get_partition_plane_start(xd->tree_type);
    const int plane_end   = get_partition_plane_end(xd->tree_type, ctx->mds_do_chroma ? av2_num_planes(cm) : 1);

    // Save eobs from the final xd map, and generate has-coeff flags
    for (int plane = plane_start; plane < plane_end; ++plane) {
        if (plane && !xd->is_chroma_ref) {
            break;
        }

        memset(cand_bf->eob_per_tx[plane], 0, sizeof(cand_bf->eob_per_tx[plane]));

        bool plane_has_coeff = false;

        int       blocks[MAX_TXBS_PER_BLOCK]; //avm's accumulated 4×4-unit count in TX-traversal order
        const int n_txbs = svt_av2_get_txb_block_indices(xd, mbmi, plane, blocks, MAX_TXBS_PER_BLOCK);
        assert(n_txbs > 0);

        for (int i = 0; i < n_txbs; ++i) {
            const uint16_t eob            = x->plane[plane].eobs[blocks[i]];
            cand_bf->eob_per_tx[plane][i] = eob;
            plane_has_coeff |= (eob != 0);
        }

        if (plane == AVM_PLANE_Y) {
            cand_bf->y_has_coeff = plane_has_coeff;
        } else if (plane == AVM_PLANE_U) {
            cand_bf->u_has_coeff = plane_has_coeff;
        } else if (plane == AVM_PLANE_V) {
            cand_bf->v_has_coeff = plane_has_coeff;
        }
    }

    cand_bf->block_has_coeff = cand_bf->y_has_coeff || cand_bf->u_has_coeff || cand_bf->v_has_coeff;

    // Save candidate tx types from the final xd map
    {
        memcpy(&cand_bf->cand->mbmi.tx_partition_type, mbmi->tx_partition_type, sizeof(mbmi->tx_partition_type));

        if (!is_inter_block(mbmi, xd->tree_type)) {
            for (int i = 0; i < MAX_TX_PARTITIONS; ++i) {
                cand_bf->cand->mbmi.is_wide_angle[PLANE_TYPE_Y][i]     = mbmi->is_wide_angle[PLANE_TYPE_Y][i];
                cand_bf->cand->mbmi.mapped_intra_mode[PLANE_TYPE_Y][i] = mbmi->mapped_intra_mode[PLANE_TYPE_Y][i];
            }
        }

        const BLOCK_SIZE bsize             = mbmi->sb_type[xd->tree_type == CHROMA_PART];
        const uint32_t   plane_unit_width  = block_size_wide[bsize] / TX_SIZE_W_MIN;
        const uint32_t   plane_unit_height = block_size_high[bsize] / TX_SIZE_H_MIN;

        assert((uint32_t)xd->tx_type_map_stride == plane_unit_width);
        svt_memcpy(cand_bf->tx_type_map,
                   xd->tx_type_map,
                   (size_t)plane_unit_width * plane_unit_height * sizeof(cand_bf->tx_type_map[0]));
    }
}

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

// The TX path reconstructs in place in cand_bf->recon, at the MD bit depth: through the 8-bit views in
// 8-bit encodes, through the 16-bit ones in 10-bit encodes

// Copy the prediction of the planes start_plane..end_plane into cand_bf->recon: the luma block, the chroma blocks of
// the chroma reference
static void copy_cand_pred_to_cand_recon(const ModeDecisionContext* ctx, const MACROBLOCKD* xd,
                                         ModeDecisionCandidateBuffer* cand_bf, int start_plane, int end_plane) {
    const size_t                   bps   = ctx->hbd_md ? sizeof(uint16_t) : sizeof(uint8_t);
    PictureBufferDesc* const       recon = cand_bf->recon;
    const PictureBufferDesc* const pred  = cand_bf->pred;
    for (int plane = start_plane; plane <= end_plane; ++plane) {
        int w = ctx->blk_geom->bwidth;
        int h = ctx->blk_geom->bheight;
        if (plane != AVM_PLANE_Y) {
            const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(
                xd, xd->mi[0], plane, xd->plane[plane].subsampling_x, xd->plane[plane].subsampling_y);
            w = block_size_wide[plane_bsize];
            h = block_size_high[plane_bsize];
        }
        for (int r = 0; r < h; ++r) {
            svt_memcpy(recon->buffer[plane] + (size_t)r * recon->stride[plane] * bps,
                       pred->buffer[plane] + (size_t)r * pred->stride[plane] * bps,
                       (size_t)w * bps);
        }
    }
}

// Aim the TX path of the planes start_plane..end_plane at cand_pels: cand_bf->pred for the RD searches (they don't
// write it), or cand_bf->recon, which the encode reconstructs in place. 8-bit encodes go through the 8-bit views.
static void aim_xd_dst_to(const ModeDecisionContext* ctx, MACROBLOCKD* xd, const PictureBufferDesc* cand_pels,
                          int start_plane, int end_plane) {
    for (int plane = start_plane; plane <= end_plane; ++plane) {
        if (ctx->hbd_md) {
            xd->plane[plane].dst.buf    = (uint16_t*)cand_pels->buffer[plane];
            xd->plane[plane].dst.stride = cand_pels->stride[plane];
        } else {
            xd->plane[plane].dst.buf8    = cand_pels->buffer[plane];
            xd->plane[plane].dst.stride8 = cand_pels->stride[plane];
        }
    }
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

static void clear_avm_txb_scratch(ModeDecisionContext* ctx, int bw, int bh, int ss_x, int ss_y) {
    const uint32_t n_y  = ctx->avm_txb_dirty_y ? ctx->avm_txb_dirty_y : MAX_TXB_BLOCK_INDEX;
    const uint32_t n_uv = ctx->avm_txb_dirty_uv ? ctx->avm_txb_dirty_uv : ctx->txb_block_index_uv_count;
    memset(ctx->avm_eob.y, 0, n_y * sizeof(ctx->avm_eob.y[0]));
    memset(ctx->avm_bob.y, 0, n_y * sizeof(ctx->avm_bob.y[0]));
    memset(ctx->avm_txb_ctx.y, 0, n_y * sizeof(ctx->avm_txb_ctx.y[0]));
    memset(ctx->avm_eob.u, 0, n_uv * sizeof(ctx->avm_eob.u[0]));
    memset(ctx->avm_eob.v, 0, n_uv * sizeof(ctx->avm_eob.v[0]));
    memset(ctx->avm_bob.u, 0, n_uv * sizeof(ctx->avm_bob.u[0]));
    memset(ctx->avm_bob.v, 0, n_uv * sizeof(ctx->avm_bob.v[0]));
    memset(ctx->avm_txb_ctx.u, 0, n_uv * sizeof(ctx->avm_txb_ctx.u[0]));
    memset(ctx->avm_txb_ctx.v, 0, n_uv * sizeof(ctx->avm_txb_ctx.v[0]));
    ctx->avm_txb_dirty_y  = MIN(MAX_TXB_BLOCK_INDEX, (uint32_t)((bw >> 2) * (bh >> 2)));
    ctx->avm_txb_dirty_uv = MIN(ctx->txb_block_index_uv_count,
                                (uint32_t)(MAX(1, (MAX(bw, 8) >> ss_x) >> 2) * MAX(1, (MAX(bh, 8) >> ss_y) >> 2)));
}

static void init_x_from_cand_bf(MACROBLOCK* x, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf) {
    x->plane[0].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->y_buffer)[0]);
    x->plane[0].qcoeff          = (tran_low_t*)cand_bf->quant->y_buffer;
    x->plane[0].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->y_buffer;
    x->plane[0].eobs            = ctx->avm_eob.y;
    x->plane[0].bobs            = ctx->avm_bob.y;
    x->plane[0].txb_entropy_ctx = ctx->avm_txb_ctx.y;

    x->plane[1].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->u_buffer)[0]);
    x->plane[1].qcoeff          = (tran_low_t*)cand_bf->quant->u_buffer;
    x->plane[1].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->u_buffer;
    x->plane[1].eobs            = ctx->avm_eob.u;
    x->plane[1].bobs            = ctx->avm_bob.u;
    x->plane[1].txb_entropy_ctx = ctx->avm_txb_ctx.u;

    x->plane[2].coeff           = (tran_low_t*)&(((int32_t*)ctx->tx_coeffs->v_buffer)[0]);
    x->plane[2].qcoeff          = (tran_low_t*)cand_bf->quant->v_buffer;
    x->plane[2].dqcoeff         = (tran_low_t*)cand_bf->rec_coeff->v_buffer;
    x->plane[2].eobs            = ctx->avm_eob.v;
    x->plane[2].bobs            = ctx->avm_bob.v;
    x->plane[2].txb_entropy_ctx = ctx->avm_txb_ctx.v;

    MACROBLOCKD* xd = &x->e_mbd;
    for (int32_t plane = 0; plane < 3; ++plane) {
        if (ctx->hbd_md) {
            aim_xd_dst16_to_cand_pred(xd, cand_bf, plane);
        } else {
            aim_xd_dst8_to_cand_pred(xd, cand_bf, plane);
        }
    }

    // RDOQ needs a scratch coef_info buffer on the MACROBLOCK.
    // coef_info is a per-coefficient parity-hiding scratch buffer
    // sized for MAX_TX_SQUARE (64x64 = 4096 entries).
    x->coef_info = ctx->rdoq_coef_info_buf;

    copy_cand_to_xd(cand_bf, xd);
}

/*
 * Rate of the transform-partition syntax elements for the current block
   Assumes the block sends TX and Coeff info
 */
static int av2_tx_partition_rate(AV2_COMMON* cm, MACROBLOCK* x) {
    MACROBLOCKD* const xd   = &x->e_mbd;
    MB_MODE_INFO*      mbmi = xd->mi[0];

    if (xd->tree_type == CHROMA_PART) {
        return 0;
    }
    if (cm->features.tx_mode != TX_MODE_SELECT) {
        return 0;
    }
    if (xd->lossless[mbmi->segment_id]) {
        return 0;
    }

    const BLOCK_SIZE bsize = mbmi->sb_type[PLANE_TYPE_Y];
    if (!block_signals_txsize(bsize)) {
        return 0;
    }

    const TX_SIZE max_tx_size = get_vartx_max_txsize(xd, bsize, 0);
    if (!is_inter_block(mbmi, xd->tree_type)) {
        return intra_tx_partition_cost(x, mbmi->tx_partition_type[0], max_tx_size);
    }

    const int max_blocks_high = max_block_high(xd, bsize, 0);
    const int max_blocks_wide = max_block_wide(xd, bsize, 0);
    const int txbh            = tx_size_high_unit[max_tx_size];
    const int txbw            = tx_size_wide_unit[max_tx_size];
    const int height          = mi_size_high[bsize];
    const int width           = mi_size_wide[bsize];

    int rate = 0;
    for (int idy = 0; idy < height; idy += txbh) {
        for (int idx = 0; idx < width; idx += txbw) {
            if (idy >= max_blocks_high || idx >= max_blocks_wide) {
                continue;
            }
            const int txb_size_index = av2_get_txb_size_index(bsize, idy, idx);
            rate += inter_tx_partition_cost(x, mbmi->tx_partition_type[txb_size_index], bsize, max_tx_size);
        }
    }
    return rate;
}

// The chroma transform RD of the prediction in cand_bf->pred, at the MD bit depth
static void uv_txfm_rd(ModeDecisionContext* ctx, AV2_COMMON* cm, ModeDecisionCandidateBuffer* cand_bf,
                       BLOCK_SIZE uv_bsize, uint64_t* out_dist, int* out_rate, uint64_t* out_sse) {
    MACROBLOCK* const x                = ctx->av2x;
    const uint8_t     saved_enable_ist = x->e_mbd.enable_ist;
    const int         skip_trellis     = !ctx->mds_do_rdoq;
    RD_STATS          rd_stats_u, rd_stats_v;
    aim_xd_dst_to(ctx, &x->e_mbd, cand_bf->pred, AVM_PLANE_U, AVM_PLANE_V);
    if (ctx->cctx_ctrls.enabled && is_cctx_allowed(cm, &x->e_mbd)) {
        RD_STATS rd_stats_uv;
        av2_txfm_rd_joint_uv(x, cm, &rd_stats_uv, INT64_MAX, 0, uv_bsize, FTXS_NONE, skip_trellis);
        x->e_mbd.enable_ist = saved_enable_ist;
        *out_dist           = (uint64_t)rd_stats_uv.dist;
        *out_rate           = rd_stats_uv.rate;
        if (out_sse) {
            *out_sse = (uint64_t)rd_stats_uv.sse;
        }
        return;
    }
    av2_txfm_rd_in_plane(x, cm, &rd_stats_u, INT64_MAX, 0, AVM_PLANE_U, uv_bsize, FTXS_NONE, skip_trellis);
    av2_txfm_rd_in_plane(x, cm, &rd_stats_v, INT64_MAX, 0, AVM_PLANE_V, uv_bsize, FTXS_NONE, skip_trellis);
    x->e_mbd.enable_ist = saved_enable_ist;
    *out_dist           = (uint64_t)(rd_stats_u.dist + rd_stats_v.dist);
    *out_rate           = rd_stats_u.rate + rd_stats_v.rate;
    if (out_sse) {
        *out_sse = (uint64_t)(rd_stats_u.sse + rd_stats_v.sse);
    }
}

static void set_cctx_coeff_buffers(ModeDecisionContext* ctx, MACROBLOCK* x, ModeDecisionCandidateBuffer* cand_bf) {
    x->svt_cctx_reuse_qcoeff[0]   = (tran_low_t*)cand_bf->quant->u_buffer;
    x->svt_cctx_reuse_qcoeff[1]   = (tran_low_t*)cand_bf->quant->v_buffer;
    x->svt_cctx_reuse_dqcoeff[0]  = (tran_low_t*)cand_bf->rec_coeff->u_buffer;
    x->svt_cctx_reuse_dqcoeff[1]  = (tran_low_t*)cand_bf->rec_coeff->v_buffer;
    x->svt_cctx_scratch_qcoeff[0] = ctx->cctx_scratch_qcoeff;
    x->svt_cctx_scratch_qcoeff[1] = ctx->cctx_scratch_qcoeff + x->svt_cctx_scratch_qcoeff_cap;
}

// Can't use av2_cfl_predict_block in the per-alpha search: it recomputes the AC params every call,
// whereas we reuse the cached ac_buf_q3 -- so add cached-DC + alpha*AC via the leaf kernel directly.
static void cfl_predict_and_txfm_rd(ModeDecisionContext* ctx, AV2_COMMON* cm, BLOCK_SIZE uv_bsize, int cfl_plane,
                                    int64_t ref_best_rd, uint64_t* out_dist, int* out_rate) {
    MACROBLOCK* const         x        = ctx->av2x;
    MACROBLOCKD* const        xd       = &x->e_mbd;
    const MB_MODE_INFO* const mbmi     = xd->mi[0];
    const CFL_CTX* const      cfl      = &xd->cfl;
    const TX_SIZE             cfl_tx   = av2_get_tx_size(cfl_plane + 1, xd);
    const int                 uv_w     = tx_size_wide[cfl_tx];
    const int                 uv_h     = tx_size_high[cfl_tx];
    const int                 alpha_q3 = cfl_idx_to_alpha(mbmi->cfl_alpha_idx, mbmi->cfl_alpha_signs, cfl_plane) *
        (1 << CFL_ADD_BITS_ALPHA);
    RD_STATS      txfm_rd_stats;
    const uint8_t saved_enable_ist = xd->enable_ist;
    if (ctx->cfl_lbd) {
        // 8-bit: in the 8-bit chroma window
        struct buf_2d* const dst8 = &xd->plane[cfl_plane + 1].dst;
        dst8->stride8             = (int)ctx->cfl_temp_chroma_stride;
        dst8->buf8 = ctx->cfl_temp_chroma_recon8 + CFL_NBR_CHROMA_MARGIN * dst8->stride8 + CFL_NBR_CHROMA_MARGIN;
        av2_cfl_load_dc_pred_lbd(xd, dst8->buf8, dst8->stride8, cfl_tx, cfl_plane);
        av2_cfl_predict_lbd(cfl->ac_buf_q3, dst8->buf8, dst8->stride8, alpha_q3, uv_w, uv_h);
        av2_txfm_rd_in_plane(
            x, cm, &txfm_rd_stats, ref_best_rd, 0, cfl_plane + 1, uv_bsize, FTXS_NONE, !ctx->mds_do_rdoq);
    } else {
        uint16_t* const dst    = xd->plane[cfl_plane + 1].dst.buf;
        const int       stride = xd->plane[cfl_plane + 1].dst.stride;
        for (int row = 0; row < uv_h; ++row) {
            memcpy(&dst[row * stride], cfl->dc_pred_cache[cfl_plane], (size_t)uv_w * sizeof(*dst));
        }
        if (AVMMAX(uv_w, uv_h) > 32) {
            av2_cfl_predict_hbd_c(cfl->ac_buf_q3, dst, stride, alpha_q3, xd->bd, uv_w, uv_h);
        } else {
            av2_cfl_get_predict_hbd_fn(cfl_tx)(cfl->ac_buf_q3, dst, stride, alpha_q3, xd->bd);
        }
        av2_txfm_rd_in_plane(
            x, cm, &txfm_rd_stats, ref_best_rd, 0, cfl_plane + 1, uv_bsize, FTXS_NONE, !ctx->mds_do_rdoq);
    }
    xd->enable_ist = saved_enable_ist;
    *out_dist      = (uint64_t)txfm_rd_stats.dist;
    *out_rate      = txfm_rd_stats.rate;
}

static void av2_cfl_stage_neighbor_luma(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                        ModeDecisionCandidateBuffer* cand_bf) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(pcs, &recon_pic, ctx->hbd_md);
    const int frame_width  = (int)recon_pic->width;
    const int frame_height = (int)recon_pic->height;

    // chroma_bsize is the size in units of 4x4 luma samples of the chroma
    // block represented as a BLOCK_SIZE
    const BLOCK_SIZE chroma_bsize = get_bsize_base(xd, xd->mi[0], PLANE_TYPE_UV);
    const int        mi_row       = -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;
    const int        mi_col       = -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;

    // 4xN blocks will have chroma at a different starting position than luma so must copy the
    // luma pixels from the neighbouring block(s) (where is_chroma_ref was false) in addition to the
    // current block's luma pixels. The neighbour pixels (from the block above/left of the chroma origin
    // block are also necessary). For >4xN shapes, this is the neighbouring block; for 4xN shapes, the
    // chroma neighbour may be beside the luma neighbour (and need the luma pixels from that chroma neighbour).
    const int row_offset = mi_row - xd->mi[0]->chroma_ref_info.mi_row_chroma_base;
    const int col_offset = mi_col - xd->mi[0]->chroma_ref_info.mi_col_chroma_base;

    const int       blk_org_x      = (mi_col - col_offset) << MI_SIZE_LOG2;
    const int       blk_org_y      = (mi_row - row_offset) << MI_SIZE_LOG2;
    const int       blk_width      = block_size_wide[chroma_bsize];
    const int       blk_height     = block_size_high[chroma_bsize];
    const int       margin         = CFL_NBR_LUMA_MARGIN;
    const int       scratch_stride = (int)ctx->cfl_temp_luma_stride;
    uint16_t* const luma_scratch   = ctx->cfl_temp_luma_recon + CFL_NBR_LUMA_MARGIN * ctx->cfl_temp_luma_stride +
        CFL_NBR_LUMA_MARGIN;
    // All neighbor lines (-1..-margin above and left, plus the above-left corner) are read by (x,y)
    // directly from the REAL recon picture, which MD commits block-by-block in decode order
    const uint8_t* const recon_frame = recon_pic->y_buffer;
    const uint32_t       rf_stride   = (uint32_t)recon_pic->y_stride;
    const bool           hbd         = ctx->hbd_md != 0;
    assert(luma_scratch && recon_frame);

    assert(blk_height <= CFL_BUF_LINE);
    assert(blk_width <= CFL_BUF_LINE);
    // MHCCP requires up to bsize top right/bottom left pixels, so copy 2 * bwidth/bheight in the neighbour pixels
    const int row_start   = MAX(-margin, -blk_org_y);
    const int row_end     = MIN((row_offset << MI_SIZE_LOG2) + blk_height * 2, frame_height - blk_org_y);
    const int col_start   = MAX(-margin, -blk_org_x);
    const int max_col_end = MIN((col_offset << MI_SIZE_LOG2) + blk_width * 2, frame_width - blk_org_x);
    for (int row = row_start; row < row_end; row++) {
        // Copy the top and left neighbour pixels. Also copy the neighbour luma pixels if the luma neighbour is
        // not a chroma neighbour (4xn blocks, where is_chroma_ref is false). The luma pixels of the current
        // block are copied below (all prediction currently happens only for 16bit buffers so the current pred
        // cannot be done in place in the recon frame buffer. The recon_frame buffer may be 8bit, so cannot memcpy.
        const int col_end = row < 0                              ? max_col_end
            : row >= blk_height                                  ? 0
            : (row_offset && row < (row_offset << MI_SIZE_LOG2)) ? MIN(blk_width, max_col_end)
            : (col_offset)                                       ? MIN((col_offset << MI_SIZE_LOG2), max_col_end)
                                                                 : 0;
        for (int col = col_start; col < col_end; col++) {
            luma_scratch[row * scratch_stride + col] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(col + blk_org_x), (uint32_t)(row + blk_org_y), hbd);
        }
    }

    // Block's own reconstructed luma (coded before chroma, in cand_bf->recon) -> the window interior.
    const uint16_t* const blk_recon        = (const uint16_t*)cand_bf->recon->y_buffer;
    const uint32_t        blk_recon_stride = cand_bf->recon->y_stride;
    const BLOCK_SIZE      luma_bsize       = get_bsize_base(xd, xd->mi[0], PLANE_TYPE_Y);
    const int             blk_width_luma   = block_size_wide[luma_bsize];
    const int             blk_height_luma  = block_size_high[luma_bsize];
    if (xd->tree_type == CHROMA_PART) {
        // SDP chroma tree: the co-located luma is the final luma-tree recon, already in the recon picture (the whole
        // luma tree of the SB is coded first).
        const int w = AVMMIN(blk_width_luma, frame_width - blk_org_x);
        const int h = AVMMIN(blk_height_luma, frame_height - blk_org_y);
        for (int r = 0; r < h; ++r) {
            for (int c = 0; c < w; ++c) {
                luma_scratch[r * scratch_stride + c] = recon_sample(
                    recon_frame, rf_stride, (uint32_t)(c + blk_org_x), (uint32_t)(r + blk_org_y), hbd);
            }
        }
        return;
    }
    for (int r = 0; r < blk_height_luma; ++r) {
        memcpy(&luma_scratch[((row_offset << MI_SIZE_LOG2) + r) * scratch_stride + (col_offset << MI_SIZE_LOG2)],
               &blk_recon[(uint32_t)r * blk_recon_stride],
               (size_t)blk_width_luma * sizeof(uint16_t));
    }
}

// 8-bit version of av2_cfl_stage_neighbor_luma(), into ctx->cfl_temp_luma_recon8; the block's luma recon is in
// cand_bf->recon (coded at 8 bits)
static void av2_cfl_stage_neighbor_luma_lbd(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                            ModeDecisionCandidateBuffer* cand_bf) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(pcs, &recon_pic, false);
    const int frame_width  = (int)recon_pic->width;
    const int frame_height = (int)recon_pic->height;

    // chroma_bsize is the size in units of 4x4 luma samples of the chroma
    // block represented as a BLOCK_SIZE
    const BLOCK_SIZE chroma_bsize = get_bsize_base(xd, xd->mi[0], PLANE_TYPE_UV);
    const int        mi_row       = -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;
    const int        mi_col       = -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;

    // 4xN blocks will have chroma at a different starting position than luma so must copy the
    // luma pixels from the neighbouring block(s) (where is_chroma_ref was false) in addition to the
    // current block's luma pixels. The neighbour pixels (from the block above/left of the chroma origin
    // block are also necessary). For >4xN shapes, this is the neighbouring block; for 4xN shapes, the
    // chroma neighbour may be beside the luma neighbour (and need the luma pixels from that chroma neighbour).
    const int row_offset = mi_row - xd->mi[0]->chroma_ref_info.mi_row_chroma_base;
    const int col_offset = mi_col - xd->mi[0]->chroma_ref_info.mi_col_chroma_base;

    const int      blk_org_x      = (mi_col - col_offset) << MI_SIZE_LOG2;
    const int      blk_org_y      = (mi_row - row_offset) << MI_SIZE_LOG2;
    const int      blk_width      = block_size_wide[chroma_bsize];
    const int      blk_height     = block_size_high[chroma_bsize];
    const int      margin         = CFL_NBR_LUMA_MARGIN;
    const int      scratch_stride = (int)ctx->cfl_temp_luma_stride;
    uint8_t* const luma_scratch   = ctx->cfl_temp_luma_recon8 + CFL_NBR_LUMA_MARGIN * ctx->cfl_temp_luma_stride +
        CFL_NBR_LUMA_MARGIN;
    // All neighbor lines (-1..-margin above and left, plus the above-left corner) are read by (x,y)
    // directly from the REAL recon picture, which MD commits block-by-block in decode order
    const uint8_t* const recon_frame = recon_pic->y_buffer;
    const uint32_t       rf_stride   = (uint32_t)recon_pic->y_stride;
    assert(luma_scratch && recon_frame);

    assert(blk_height <= CFL_BUF_LINE);
    assert(blk_width <= CFL_BUF_LINE);
    // MHCCP requires up to bsize top right/bottom left pixels, so copy 2 * bwidth/bheight in the neighbour pixels
    const int row_start   = MAX(-margin, -blk_org_y);
    const int row_end     = MIN((row_offset << MI_SIZE_LOG2) + blk_height * 2, frame_height - blk_org_y);
    const int col_start   = MAX(-margin, -blk_org_x);
    const int max_col_end = MIN((col_offset << MI_SIZE_LOG2) + blk_width * 2, frame_width - blk_org_x);
    for (int row = row_start; row < row_end; row++) {
        // Copy the top and left neighbour pixels. Also copy the neighbour luma pixels if the luma neighbour is
        // not a chroma neighbour (4xn blocks, where is_chroma_ref is false). The luma pixels of the current
        // block are copied below (all prediction currently happens only for 16bit buffers so the current pred
        // cannot be done in place in the recon frame buffer. The recon_frame buffer may be 8bit, so cannot memcpy.
        const int col_end = row < 0                              ? max_col_end
            : row >= blk_height                                  ? 0
            : (row_offset && row < (row_offset << MI_SIZE_LOG2)) ? MIN(blk_width, max_col_end)
            : (col_offset)                                       ? MIN((col_offset << MI_SIZE_LOG2), max_col_end)
                                                                 : 0;
        for (int col = col_start; col < col_end; col++) {
            luma_scratch[row * scratch_stride + col] =
                recon_frame[(uint32_t)(row + blk_org_y) * rf_stride + (uint32_t)(col + blk_org_x)];
        }
    }

    // Block's own reconstructed luma (coded before chroma) -> the window interior.
    const uint8_t* const blk_recon       = cand_bf->recon->y_buffer;
    const BLOCK_SIZE     luma_bsize      = get_bsize_base(xd, xd->mi[0], PLANE_TYPE_Y);
    const int            blk_width_luma  = block_size_wide[luma_bsize];
    const int            blk_height_luma = block_size_high[luma_bsize];
    if (xd->tree_type == CHROMA_PART) {
        // SDP chroma tree: the co-located luma is the final luma-tree recon, already in the recon picture (the whole
        // luma tree of the SB is coded first).
        const int w = AVMMIN(blk_width_luma, frame_width - blk_org_x);
        const int h = AVMMIN(blk_height_luma, frame_height - blk_org_y);
        for (int r = 0; r < h; ++r) {
            for (int c = 0; c < w; ++c) {
                luma_scratch[r * scratch_stride + c] =
                    recon_frame[(uint32_t)(r + blk_org_y) * rf_stride + (uint32_t)(c + blk_org_x)];
            }
        }
        return;
    }
    for (int r = 0; r < blk_height_luma; ++r) {
        memcpy(&luma_scratch[((row_offset << MI_SIZE_LOG2) + r) * scratch_stride + (col_offset << MI_SIZE_LOG2)],
               &blk_recon[(uint32_t)r * (uint32_t)cand_bf->recon->y_stride],
               (size_t)blk_width_luma);
    }
}

static void av2_compute_cfl_ac_components(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                          ModeDecisionCandidateBuffer* cand_bf) {
    (void)cand_bf;
    AV2_COMMON* const   cm   = pcs->ppcs->av2_cm;
    MB_MODE_INFO* const mbmi = xd->mi[0];
    CFL_CTX* const      cfl  = &xd->cfl;
    mbmi->uv_mode            = UV_CFL_PRED;
    mbmi->cfl_idx            = CFL_EXPLICIT;
    mbmi->cfl_alpha_signs    = CFL_JOINT_SIGNS - 1;
    mbmi->cfl_alpha_idx      = 0;
    cfl->subsampling_x       = cm->seq_params.subsampling_x;
    cfl->subsampling_y       = cm->seq_params.subsampling_y;

    // Build ac_buf_q3 once for plane U (plane-independent), mirroring the facade prelude -- no throwaway chroma predict.
    const int                       plane              = AVM_PLANE_U;
    const TX_SIZE                   tx_size            = av2_get_tx_size(plane, xd);
    const BLOCK_SIZE                chroma_bsize       = get_bsize_base(xd, mbmi, PLANE_TYPE_UV);
    const int                       mi_row             = -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;
    const int                       mi_col             = -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;
    const int                       row_offset         = mi_row - mbmi->chroma_ref_info.mi_row_chroma_base;
    const int                       col_offset         = mi_col - mbmi->chroma_ref_info.mi_col_chroma_base;
    struct macroblockd_plane* const luma_pd            = &xd->plane[AVM_PLANE_Y];
    const int                       is_top_sb_boundary = !((mbmi->chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2) %
                                                           block_size_high[cm->sb_size]);
    if (ctx->cfl_lbd) {
        // 8-bit: the 8-bit luma window
        const uint8_t* const luma_dst =
            &luma_pd->dst.buf8[-((row_offset * luma_pd->dst.stride8 + col_offset) << MI_SIZE_LOG2)];
        cfl_store_lbd(xd,
                      cfl,
                      luma_dst,
                      luma_pd->dst.stride8,
                      0,
                      0,
                      block_size_wide[chroma_bsize],
                      block_size_high[chroma_bsize],
                      cm->seq_params.cfl_ds_filter_index);
        cfl_implicit_fetch_neighbor_luma_lbd(cm,
                                             xd,
                                             0,
                                             0,
                                             is_top_sb_boundary,
                                             block_size_wide[chroma_bsize],
                                             block_size_high[chroma_bsize],
                                             luma_pd->dst.buf8,
                                             luma_pd->dst.stride8);
    } else {
        uint16_t* const luma_dst =
            &luma_pd->dst.buf[-((row_offset * luma_pd->dst.stride + col_offset) << MI_SIZE_LOG2)];
        cfl_store(xd,
                  cfl,
                  luma_dst,
                  luma_pd->dst.stride,
                  0,
                  0,
                  block_size_wide[chroma_bsize],
                  block_size_high[chroma_bsize],
                  cm->seq_params.cfl_ds_filter_index);
        cfl_implicit_fetch_neighbor_luma(
            cm, xd, 0, 0, is_top_sb_boundary, block_size_wide[chroma_bsize], block_size_high[chroma_bsize]);
    }
    cfl_calc_luma_dc(xd, 0, 0, tx_size);
    cfl_compute_parameters_alt(cfl, tx_size);

    // The chroma windows, through the view of the search depth
    const size_t chroma_win_org = (size_t)CFL_NBR_CHROMA_MARGIN * ctx->cfl_temp_chroma_stride + CFL_NBR_CHROMA_MARGIN;
    for (int p = AVM_PLANE_U; p <= AVM_PLANE_V; ++p) {
        if (ctx->cfl_lbd) {
            xd->plane[p].dst.buf8    = ctx->cfl_temp_chroma_recon8 + chroma_win_org;
            xd->plane[p].dst.stride8 = (int)ctx->cfl_temp_chroma_stride;
            xd->plane[p].dst.buf     = NULL;
            xd->plane[p].dst.stride  = 0;
        } else {
            xd->plane[p].dst.buf     = ctx->cfl_temp_chroma_recon + chroma_win_org;
            xd->plane[p].dst.stride  = (int)ctx->cfl_temp_chroma_stride;
            xd->plane[p].dst.buf8    = NULL;
            xd->plane[p].dst.stride8 = 0;
        }
    }
}

// libavm PLANE_SIGN_TO_JOINT_SIGN (intra_mode_search.c): (U-sign a, V-sign b) -> joint sign index.
#define PLANE_SIGN_TO_JOINT_SIGN(plane, a, b) \
    ((plane) == CFL_PRED_U ? (a) * CFL_SIGNS + (b) - 1 : (b) * CFL_SIGNS + (a) - 1)

static void av2_cfl_rd_pick_alpha(ModeDecisionContext* ctx, AV2_COMMON* cm, BLOCK_SIZE uv_bsize,
                                  uint8_t best_sign[CFL_PRED_PLANES], uint8_t best_idx[CFL_PRED_PLANES],
                                  uint64_t best_dist[CFL_PRED_PLANES], int best_coeff_rate[CFL_PRED_PLANES]) {
    MACROBLOCKD* const     xd         = &ctx->av2x->e_mbd;
    MB_MODE_INFO* const    mbmi       = xd->mi[0];
    const uint32_t         rdmult     = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    const ModeCosts* const mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    const int              cfl_ctx    = get_cfl_ctx(xd);
    // CfL-flag signaling cost; constant across joint signs
    const int64_t mode_rd = RDCOST(rdmult, mode_costs->cfl_mode_cost[cfl_ctx][1], 0);

    // Per-joint-sign best magnitude for each plane, and that magnitude's RD / dist / coeff rate.
    int64_t  best_plane_rd[CFL_JOINT_SIGNS][CFL_PRED_PLANES];
    int      best_mag[CFL_JOINT_SIGNS][CFL_PRED_PLANES];
    uint64_t best_plane_dist[CFL_JOINT_SIGNS][CFL_PRED_PLANES];
    int      best_plane_rate[CFL_JOINT_SIGNS][CFL_PRED_PLANES];
    for (int joint_sign = 0; joint_sign < CFL_JOINT_SIGNS; ++joint_sign) {
        for (int plane = 0; plane < CFL_PRED_PLANES; ++plane) {
            best_plane_rd[joint_sign][plane]   = INT64_MAX;
            best_mag[joint_sign][plane]        = 0;
            best_plane_dist[joint_sign][plane] = 0;
            best_plane_rate[joint_sign][plane] = 0;
        }
    }

    int64_t  best_combined_rd = INT64_MAX;
    int8_t   best_joint_sign  = -1;
    uint64_t dist             = 0;
    int      rate             = 0;
    // The U alpha last evaluated (its prediction is in the U plane, and dist / rate are its result): the U
    // evaluation is skipped when repeated. -1: none, 0: alpha 0, 1 + (sign - 1) * CFL_ALPHABET_SIZE + magnitude
    int cfl_u_key = -1;

    // Phase 1: alpha 0 in U -> joint signs whose U-sign is ZERO (V-sign NEG/POS). (0,0) is invalid.
    for (int v_sign = CFL_SIGN_NEG; v_sign < CFL_SIGNS; ++v_sign) {
        const int8_t joint_sign = (int8_t)PLANE_SIGN_TO_JOINT_SIGN(CFL_PRED_U, CFL_SIGN_ZERO, v_sign);
        mbmi->cfl_alpha_idx     = 0;
        mbmi->cfl_alpha_signs   = joint_sign;
        if (cfl_u_key != 0) {
            cfl_predict_and_txfm_rd(ctx, cm, uv_bsize, CFL_PRED_U, best_combined_rd, &dist, &rate);
            cfl_u_key = 0;
        }
        if (rate == INT_MAX) {
            break;
        }
        best_plane_rd[joint_sign][CFL_PRED_U] = RDCOST(
            rdmult, rate + mode_costs->cfl_cost[joint_sign][CFL_PRED_U][0], dist);
        best_plane_dist[joint_sign][CFL_PRED_U] = dist;
        best_plane_rate[joint_sign][CFL_PRED_U] = rate;
    }
    // Phase 2: nonzero alpha in U -> joint signs whose U-sign is NEG/POS (any V-sign).
    for (int u_sign = CFL_SIGN_NEG; u_sign < CFL_SIGNS; ++u_sign) {
        int progress = 0;
        for (int mag = 0; mag < CFL_ALPHABET_SIZE; ++mag) {
            int flag = 0;
            if (mag > 2 && progress < mag) {
                break;
            }
            for (int v_sign = 0; v_sign < CFL_SIGNS; ++v_sign) {
                const int8_t joint_sign = (int8_t)PLANE_SIGN_TO_JOINT_SIGN(CFL_PRED_U, u_sign, v_sign);
                mbmi->cfl_alpha_idx     = (mag << CFL_ALPHABET_SIZE_LOG2) + mag;
                mbmi->cfl_alpha_signs   = joint_sign;
                if (v_sign == 0) {
                    cfl_predict_and_txfm_rd(ctx, cm, uv_bsize, CFL_PRED_U, best_combined_rd, &dist, &rate);
                    cfl_u_key = 1 + (u_sign - 1) * CFL_ALPHABET_SIZE + mag;
                }
                if (rate == INT_MAX) {
                    break;
                }
                int64_t combined_rd = RDCOST(rdmult, rate + mode_costs->cfl_cost[joint_sign][CFL_PRED_U][mag], dist);
                if (combined_rd >= best_plane_rd[joint_sign][CFL_PRED_U]) {
                    continue;
                }
                best_plane_rd[joint_sign][CFL_PRED_U]   = combined_rd;
                best_mag[joint_sign][CFL_PRED_U]        = mag;
                best_plane_dist[joint_sign][CFL_PRED_U] = dist;
                best_plane_rate[joint_sign][CFL_PRED_U] = rate;
                flag                                    = 2;
                if (best_plane_rd[joint_sign][CFL_PRED_V] == INT64_MAX) {
                    continue;
                }
                combined_rd += mode_rd + best_plane_rd[joint_sign][CFL_PRED_V];
                if (combined_rd >= best_combined_rd) {
                    continue;
                }
                best_combined_rd = combined_rd;
                best_joint_sign  = joint_sign;
            }
            progress += flag;
        }
    }
    // Phase 3: V for every joint sign, using the best U alpha already found for that joint sign. avm
    // measures U (plane 1) then V (plane 2) so CCTX sees U's residual under V. The joint sign is chosen here
    // (best_combined_rd).
    for (int joint_sign = 0; joint_sign < CFL_JOINT_SIGNS; ++joint_sign) {
        int progress = 0;
        for (int mag = 0; mag < CFL_ALPHABET_SIZE; ++mag) {
            int flag = 0;
            if (mag > 2 && progress < mag) {
                break;
            }
            if (mag > 0 && CFL_SIGN_V(joint_sign) == CFL_SIGN_ZERO) {
                break;
            }
            mbmi->cfl_alpha_idx   = (best_mag[joint_sign][CFL_PRED_U] << CFL_ALPHABET_SIZE_LOG2) + mag;
            mbmi->cfl_alpha_signs = (int8_t)joint_sign;
            const int u_sign      = CFL_SIGN_U(joint_sign);
            const int u_key       = u_sign == CFL_SIGN_ZERO
                ? 0
                : 1 + (u_sign - 1) * CFL_ALPHABET_SIZE + best_mag[joint_sign][CFL_PRED_U];
            if (u_key != cfl_u_key) {
                cfl_predict_and_txfm_rd(ctx, cm, uv_bsize, CFL_PRED_U, best_combined_rd, &dist, &rate);
                cfl_u_key = u_key;
            }
            cfl_predict_and_txfm_rd(ctx, cm, uv_bsize, CFL_PRED_V, best_combined_rd, &dist, &rate); // V (result used)
            if (rate == INT_MAX) {
                break;
            }
            int64_t combined_rd = RDCOST(rdmult, rate + mode_costs->cfl_cost[joint_sign][CFL_PRED_V][mag], dist);
            if (combined_rd >= best_plane_rd[joint_sign][CFL_PRED_V]) {
                continue;
            }
            best_plane_rd[joint_sign][CFL_PRED_V]   = combined_rd;
            best_mag[joint_sign][CFL_PRED_V]        = mag;
            best_plane_dist[joint_sign][CFL_PRED_V] = dist;
            best_plane_rate[joint_sign][CFL_PRED_V] = rate;
            flag                                    = 2;
            if (best_plane_rd[joint_sign][CFL_PRED_U] == INT64_MAX) {
                continue;
            }
            combined_rd += mode_rd + best_plane_rd[joint_sign][CFL_PRED_U];
            if (combined_rd >= best_combined_rd) {
                continue;
            }
            best_combined_rd = combined_rd;
            best_joint_sign  = (int8_t)joint_sign;
            progress += flag;
        }
    }

    if (best_joint_sign < 0) {
        best_sign[CFL_PRED_U] = best_sign[CFL_PRED_V] = CFL_SIGN_ZERO;
        best_idx[CFL_PRED_U] = best_idx[CFL_PRED_V] = 0;
        best_dist[CFL_PRED_U] = best_dist[CFL_PRED_V] = 0;
        best_coeff_rate[CFL_PRED_U] = best_coeff_rate[CFL_PRED_V] = 0;
        mbmi->cfl_alpha_idx                                       = 0;
        mbmi->cfl_alpha_signs                                     = 0;
        return;
    }

    const int best_u_mag        = best_mag[best_joint_sign][CFL_PRED_U];
    const int best_v_mag        = best_mag[best_joint_sign][CFL_PRED_V];
    best_sign[CFL_PRED_U]       = CFL_SIGN_U(best_joint_sign);
    best_sign[CFL_PRED_V]       = CFL_SIGN_V(best_joint_sign);
    best_idx[CFL_PRED_U]        = (uint8_t)best_u_mag;
    best_idx[CFL_PRED_V]        = (uint8_t)best_v_mag;
    best_dist[CFL_PRED_U]       = best_plane_dist[best_joint_sign][CFL_PRED_U];
    best_dist[CFL_PRED_V]       = best_plane_dist[best_joint_sign][CFL_PRED_V];
    best_coeff_rate[CFL_PRED_U] = best_plane_rate[best_joint_sign][CFL_PRED_U];
    best_coeff_rate[CFL_PRED_V] = best_plane_rate[best_joint_sign][CFL_PRED_V];
    mbmi->cfl_alpha_idx         = (uint8_t)((best_u_mag << CFL_ALPHABET_SIZE_LOG2) + best_v_mag);
    mbmi->cfl_alpha_signs       = best_joint_sign;
}

#undef PLANE_SIGN_TO_JOINT_SIGN

static void av2_compute_cfl_derived(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                    ModeDecisionCandidateBuffer* cand_bf) {
    MB_MODE_INFO* const mbmi = xd->mi[0];
    mbmi->uv_mode            = UV_CFL_PRED;
    mbmi->cfl_idx            = CFL_DERIVED_ALPHA;
    svt2_build_av2_intra_prediction(ctx, pcs->ppcs->av2_cm, xd, cand_bf);
}

static void av2_compute_cfl_explicit(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                     ModeDecisionCandidateBuffer* cand_bf, int8_t joint_sign,
                                     uint8_t packed_alpha_idx) {
    MB_MODE_INFO* const mbmi = xd->mi[0];
    mbmi->uv_mode            = UV_CFL_PRED;
    mbmi->cfl_idx            = CFL_EXPLICIT;
    mbmi->cfl_alpha_signs    = joint_sign;
    mbmi->cfl_alpha_idx      = packed_alpha_idx;
    svt2_build_av2_intra_prediction(ctx, pcs->ppcs->av2_cm, xd, cand_bf);
}

static void av2_compute_cfl_mhccp(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                  ModeDecisionCandidateBuffer* cand_bf, uint8_t mh_dir) {
    MB_MODE_INFO* const mbmi = xd->mi[0];
    mbmi->uv_mode            = UV_CFL_PRED;
    mbmi->cfl_idx            = CFL_MULTI_PARAM;
    mbmi->mh_dir             = mh_dir;
    svt2_build_av2_intra_prediction(ctx, pcs->ppcs->av2_cm, xd, cand_bf);
}

static bool cfl_win_buffers_are_the_candidates(MACROBLOCK* x, ModeDecisionCandidateBuffer* cand_bf) {
    return x->plane[AVM_PLANE_U].qcoeff == (tran_low_t*)cand_bf->quant->u_buffer &&
        x->plane[AVM_PLANE_V].qcoeff == (tran_low_t*)cand_bf->quant->v_buffer &&
        x->plane[AVM_PLANE_U].dqcoeff == (tran_low_t*)cand_bf->rec_coeff->u_buffer &&
        x->plane[AVM_PLANE_V].dqcoeff == (tran_low_t*)cand_bf->rec_coeff->v_buffer;
}

static bool cfl_win_capture_allowed(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd, MACROBLOCK* x,
                                    ModeDecisionCandidateBuffer* cand_bf) {
    if (!(ctx->cctx_ctrls.enabled && is_cctx_allowed(cm, xd))) {
        return false;
    }
    if (!cfl_win_buffers_are_the_candidates(x, cand_bf)) {
        return false;
    }
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(
        xd, xd->mi[0], AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);
    const TxSize tx_size = av2_get_tx_size(AVM_PLANE_U, xd);
    return tx_size_high_unit[tx_size] >= mi_size_high[plane_bsize] &&
        tx_size_wide_unit[tx_size] >= mi_size_wide[plane_bsize];
}

static void cfl_win_capture(ModeDecisionContext* ctx, MACROBLOCK* x, TxSize tx_size) {
    assert(av2_get_max_eob(tx_size) <= CFL_WIN_COEFF_PER_PLANE);
    const size_t      n_bytes  = (size_t)av2_get_max_eob(tx_size) * sizeof(tran_low_t);
    tran_low_t* const win_q[2] = {ctx->cfl_win_coeff + 0 * CFL_WIN_COEFF_PER_PLANE,
                                  ctx->cfl_win_coeff + 1 * CFL_WIN_COEFF_PER_PLANE};
    tran_low_t* const win_d[2] = {ctx->cfl_win_coeff + 2 * CFL_WIN_COEFF_PER_PLANE,
                                  ctx->cfl_win_coeff + 3 * CFL_WIN_COEFF_PER_PLANE};
    assert(x->svt_cctx_reuse_valid);
    for (int i = 0; i < 2; ++i) {
        const struct macroblock_plane* const p = &x->plane[AVM_PLANE_U + i];
        svt_memcpy(win_q[i], p->qcoeff, n_bytes);
        svt_memcpy(win_d[i], p->dqcoeff, n_bytes);
        ctx->cfl_win_bob[i]  = p->bobs[0];
        ctx->cfl_win_rate[i] = x->svt_cctx_reuse_rate[i];
    }
    ctx->cfl_win_eob[0]    = ctx->avm_eob.u[0];
    ctx->cfl_win_eob[1]    = ctx->avm_eob.v[0];
    ctx->cfl_win_block     = 0;
    ctx->cfl_win_tx_size   = tx_size;
    ctx->cfl_win_trellised = ctx->mds_do_rdoq;
    ctx->cfl_win_valid     = true;
}

static void cfl_win_restore(ModeDecisionContext* ctx, MACROBLOCK* x, ModeDecisionCandidateBuffer* cand_bf) {
    if (!ctx->cfl_win_valid) {
        return;
    }
    if (!cfl_win_buffers_are_the_candidates(x, cand_bf)) {
        ctx->cfl_win_valid = false;
        return;
    }
    const size_t            n_bytes  = (size_t)av2_get_max_eob(ctx->cfl_win_tx_size) * sizeof(tran_low_t);
    const tran_low_t* const win_q[2] = {ctx->cfl_win_coeff + 0 * CFL_WIN_COEFF_PER_PLANE,
                                        ctx->cfl_win_coeff + 1 * CFL_WIN_COEFF_PER_PLANE};
    const tran_low_t* const win_d[2] = {ctx->cfl_win_coeff + 2 * CFL_WIN_COEFF_PER_PLANE,
                                        ctx->cfl_win_coeff + 3 * CFL_WIN_COEFF_PER_PLANE};
    for (int i = 0; i < 2; ++i) {
        const struct macroblock_plane* const p = &x->plane[AVM_PLANE_U + i];
        svt_memcpy(p->qcoeff, win_q[i], n_bytes);
        svt_memcpy(p->dqcoeff, win_d[i], n_bytes);
        p->bobs[0] = ctx->cfl_win_bob[i];
    }
    ctx->avm_eob.u[0] = ctx->cfl_win_eob[0];
    ctx->avm_eob.v[0] = ctx->cfl_win_eob[1];
}

// The search runs at the MD bit depth
static void av2_cfl_prediction(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                               ModeDecisionCandidateBuffer* cand_bf) {
    MB_MODE_INFO* const mbmi           = xd->mi[0];
    AV2_COMMON* const   cm             = pcs->ppcs->av2_cm;
    const BLOCK_SIZE    plane_bsize_uv = get_mb_plane_block_size(
        xd, mbmi, 1, xd->plane[1].subsampling_x, xd->plane[1].subsampling_y);
    const int  uv_w = block_size_wide[plane_bsize_uv];
    const bool lbd  = !ctx->hbd_md;

    // Stage the CfL mini-recon windows and aim pd->dst at them (un-staged at the end of the search).
    ctx->cfl_lbd = lbd;
    if (lbd) {
        av2_cfl_stage_neighbor_luma_lbd(pcs, ctx, xd, cand_bf);
    } else {
        av2_cfl_stage_neighbor_luma(pcs, ctx, xd, cand_bf);
    }
    {
        PictureBufferDesc* recon_pic = NULL;
        svt_aom_get_recon_pic(pcs, &recon_pic, ctx->hbd_md);

        // intra pred expects xd->plane[0].dst.buf to point at the origin of the current luma block. For 4xN blocks
        // cfl_temp_luma_recon also has the pixels of the luma neighbour (where is_chroma_ref was false) so an
        // additional offset into cfl_temp_luma_recon is necessary as those pixels were also copied in
        // av2_cfl_stage_neighbor_luma.
        const int row_dst = (xd->mi_row - xd->mi[0]->chroma_ref_info.mi_row_chroma_base) << MI_SIZE_LOG2;
        const int col_dst = (xd->mi_col - xd->mi[0]->chroma_ref_info.mi_col_chroma_base) << MI_SIZE_LOG2;
        // Luma is aimed once and stays read-only: uv_intra_comp_only starts the facade at plane 1. The 8-bit search
        // reads the 8-bit window through the 8-bit view, with no 16-bit destination.
        const size_t luma_win_org = (size_t)(CFL_NBR_LUMA_MARGIN + row_dst) * ctx->cfl_temp_luma_stride +
            CFL_NBR_LUMA_MARGIN + col_dst;
        if (lbd) {
            xd->plane[0].dst.buf8    = ctx->cfl_temp_luma_recon8 + luma_win_org;
            xd->plane[0].dst.stride8 = (int)ctx->cfl_temp_luma_stride;
            xd->plane[0].dst.buf     = NULL;
            xd->plane[0].dst.stride  = 0;
        } else {
            xd->plane[0].dst.buf     = ctx->cfl_temp_luma_recon + luma_win_org;
            xd->plane[0].dst.stride  = (int)ctx->cfl_temp_luma_stride;
            xd->plane[0].dst.buf8    = NULL;
            xd->plane[0].dst.stride8 = 0;
        }
        // dst.width/height = frame plane dims: drive the frame-edge sample-repeat clamps, not the window size.
        xd->plane[0].dst.width  = (int)recon_pic->width;
        xd->plane[0].dst.height = (int)recon_pic->height;
        xd->plane[1].dst.width = xd->plane[2].dst.width = (int)recon_pic->width >> get_chroma_ssx(ctx->color_format);
        xd->plane[1].dst.height = xd->plane[2].dst.height = (int)recon_pic->height >> get_chroma_ssy(ctx->color_format);
        ctx->cfl_recon_staged                             = true;
    }

    const UV_PREDICTION_MODE non_cfl_uv_mode    = mbmi->uv_mode;
    const uint8_t            orig_uv_mode_idx   = mbmi->uv_mode_idx;
    const uint8_t            orig_cfl_idx       = mbmi->cfl_idx;
    const uint8_t            orig_cfl_alpha_idx = mbmi->cfl_alpha_idx;
    const int8_t             orig_cfl_signs     = mbmi->cfl_alpha_signs;

    // Chroma plane block size (same for U and V); passed to av2_txfm_rd_in_plane.
    const BLOCK_SIZE cfl_uv_bsize = get_mb_plane_block_size(
        xd, mbmi, AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);

    // Non-CFL candidate: transform-RD of the block's existing chroma prediction
    uint64_t non_cfl_dist       = 0;
    int      non_cfl_coeff_rate = 0;
    if (xd->tree_type != CHROMA_PART) {
        xd->is_cfl_allowed_in_sdp = CFL_ALLOWED_FOR_CHROMA;
    }
    const uint32_t         rdmult      = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    const ModeCosts* const mode_costs  = &ctx->md_rate_est_ctx->mode_costs;
    const int              cfl_allowed = is_cfl_allowed(cm->seq_params.enable_cfl_intra, xd);
    MACROBLOCK* const      x           = ctx->av2x;

    enum { CAND_NON_CFL, CAND_EXPLICIT, CAND_DERIVED, CAND_MHCCP } winner = CAND_NON_CFL;

    set_cctx_coeff_buffers(ctx, x, cand_bf);

    uv_txfm_rd(ctx, cm, cand_bf, cfl_uv_bsize, &non_cfl_dist, &non_cfl_coeff_rate, NULL);
    const CctxType non_cfl_cctx = av2_get_cctx_type(xd, 0, 0);
    const int      non_cfl_sig  = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
    uint64_t       win_cost     = RDCOST(rdmult, non_cfl_coeff_rate + non_cfl_sig, non_cfl_dist);
    ctx->cfl_win_valid          = false;
    if (cfl_win_capture_allowed(ctx, cm, xd, x, cand_bf)) {
        cfl_win_capture(ctx, x, av2_get_tx_size(AVM_PLANE_U, xd));
    }

    // Need DC prediction for CFL
    if (non_cfl_uv_mode != UV_DC_PRED) {
        mbmi->uv_mode = UV_DC_PRED;
        svt2_build_av2_intra_prediction(ctx, cm, xd, cand_bf);
    }

    // Cache the DC base (the DC prediction in cand_bf->pred) before the AC pass overwrites it.
    if (lbd) {
        av2_cfl_store_dc_pred_lbd(xd, cand_bf->pred->u_buffer, CFL_PRED_U, uv_w);
        av2_cfl_store_dc_pred_lbd(xd, cand_bf->pred->v_buffer, CFL_PRED_V, uv_w);
    } else {
        av2_cfl_store_dc_pred(xd, (const uint16_t*)cand_bf->pred->u_buffer, CFL_PRED_U, uv_w);
        av2_cfl_store_dc_pred(xd, (const uint16_t*)cand_bf->pred->v_buffer, CFL_PRED_V, uv_w);
    }

    // Compute AC component of CFL prediction
    av2_compute_cfl_ac_components(pcs, ctx, xd, cand_bf);

    // Explicit-alpha candidate: per-plane transform-RD search.
    uint8_t  best_sign[CFL_PRED_PLANES];
    uint8_t  best_idx[CFL_PRED_PLANES];
    uint64_t best_dist[CFL_PRED_PLANES];
    int      best_coeff_rate[CFL_PRED_PLANES];
    av2_cfl_rd_pick_alpha(ctx, cm, cfl_uv_bsize, best_sign, best_idx, best_dist, best_coeff_rate);

    const int explicit_valid = (best_sign[CFL_PRED_U] != CFL_SIGN_ZERO || best_sign[CFL_PRED_V] != CFL_SIGN_ZERO);
    uint64_t  explicit_dist  = 0;
    int       explicit_coeff = 0;
    if (explicit_valid) {
        av2_compute_cfl_explicit(pcs,
                                 ctx,
                                 xd,
                                 cand_bf,
                                 (int8_t)(CFL_SIGNS * best_sign[CFL_PRED_U] + best_sign[CFL_PRED_V] - 1),
                                 (uint8_t)((best_idx[CFL_PRED_U] << CFL_ALPHABET_SIZE_LOG2) | best_idx[CFL_PRED_V]));
        uv_txfm_rd(ctx, cm, cand_bf, cfl_uv_bsize, &explicit_dist, &explicit_coeff, NULL);
        const int      explicit_sig = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
        const uint64_t explicit_rd  = RDCOST(rdmult, explicit_coeff + explicit_sig, explicit_dist);
        if (cfl_allowed && explicit_rd <= win_cost) {
            winner             = CAND_EXPLICIT;
            win_cost           = explicit_rd;
            ctx->cfl_win_valid = false;
            if (cfl_win_capture_allowed(ctx, cm, xd, x, cand_bf)) {
                cfl_win_capture(ctx, x, av2_get_tx_size(AVM_PLANE_U, xd));
            }
        }
    }
    const CctxType explicit_cctx = explicit_valid ? av2_get_cctx_type(xd, 0, 0) : CCTX_NONE;

    // Derived-alpha candidate
    av2_compute_cfl_derived(pcs, ctx, xd, cand_bf);
    uint64_t derived_dist       = 0;
    int      derived_coeff_rate = 0;
    uv_txfm_rd(ctx, cm, cand_bf, cfl_uv_bsize, &derived_dist, &derived_coeff_rate, NULL);
    const CctxType derived_cctx = av2_get_cctx_type(xd, 0, 0);
    const int      derived_sig  = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
    const uint64_t derived_rd   = RDCOST(rdmult, derived_coeff_rate + derived_sig, derived_dist);
    if (cfl_allowed && (winner == CAND_NON_CFL ? derived_rd <= win_cost : derived_rd < win_cost)) {
        winner             = CAND_DERIVED;
        win_cost           = derived_rd;
        ctx->cfl_win_valid = false;
        if (cfl_win_capture_allowed(ctx, cm, xd, x, cand_bf)) {
            cfl_win_capture(ctx, x, av2_get_tx_size(AVM_PLANE_U, xd));
        }
    }

    const int mhccp_allowed = ctx->mhccp_ctrls.enabled && is_mhccp_allowed(cm, xd);
    uint8_t   best_mh_dir   = 0;
    CctxType  mhccp_cctx    = CCTX_NONE;
    if (mhccp_allowed) {
        uint64_t mh_local_best = 0;
        for (uint8_t dir = 0; dir < MHCCP_MODE_NUM; ++dir) {
            av2_compute_cfl_mhccp(pcs, ctx, xd, cand_bf, dir);
            uint64_t dist = 0;
            int      rt   = 0;
            uv_txfm_rd(ctx, cm, cand_bf, cfl_uv_bsize, &dist, &rt, NULL);
            const int      dir_sig = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
            const uint64_t dir_rd  = RDCOST(rdmult, rt + dir_sig, dist);
            if (dir == 0 || dir_rd < mh_local_best) {
                mh_local_best = dir_rd;
                best_mh_dir   = dir;
                mhccp_cctx    = av2_get_cctx_type(xd, 0, 0);
            }
            if (winner == CAND_NON_CFL ? dir_rd <= win_cost : dir_rd < win_cost) {
                winner             = CAND_MHCCP;
                win_cost           = dir_rd;
                ctx->cfl_win_valid = false;
                if (cfl_win_capture_allowed(ctx, cm, xd, x, cand_bf)) {
                    cfl_win_capture(ctx, x, av2_get_tx_size(AVM_PLANE_U, xd));
                }
            }
        }
        mbmi->mh_dir = best_mh_dir;
    }

    if (winner == CAND_NON_CFL) {
        // Restore the original non-CFL chroma mode-info (cand->mbmi was never modified).
        mbmi->uv_mode         = non_cfl_uv_mode;
        mbmi->uv_mode_idx     = orig_uv_mode_idx;
        mbmi->cfl_idx         = orig_cfl_idx;
        mbmi->cfl_alpha_idx   = orig_cfl_alpha_idx;
        mbmi->cfl_alpha_signs = orig_cfl_signs;
    } else if (winner == CAND_EXPLICIT) {
        const uint8_t joint_sign            = (uint8_t)(CFL_SIGNS * best_sign[CFL_PRED_U] + best_sign[CFL_PRED_V] - 1);
        const uint8_t packed_alpha_idx      = (uint8_t)((best_idx[CFL_PRED_U] << CFL_ALPHABET_SIZE_LOG2) |
                                                        best_idx[CFL_PRED_V]);
        mbmi->uv_mode                       = UV_CFL_PRED;
        mbmi->cfl_idx                       = CFL_EXPLICIT;
        mbmi->cfl_alpha_signs               = joint_sign;
        mbmi->cfl_alpha_idx                 = packed_alpha_idx;
        cand_bf->cand->mbmi.uv_mode         = UV_CFL_PRED;
        cand_bf->cand->mbmi.cfl_idx         = CFL_EXPLICIT;
        cand_bf->cand->mbmi.cfl_alpha_signs = joint_sign;
        cand_bf->cand->mbmi.cfl_alpha_idx   = packed_alpha_idx;
    } else if (winner == CAND_DERIVED) {
        mbmi->uv_mode               = UV_CFL_PRED;
        mbmi->cfl_idx               = CFL_DERIVED_ALPHA;
        cand_bf->cand->mbmi.uv_mode = UV_CFL_PRED;
        cand_bf->cand->mbmi.cfl_idx = CFL_DERIVED_ALPHA;
    } else {
        mbmi->uv_mode               = UV_CFL_PRED;
        mbmi->cfl_idx               = CFL_MULTI_PARAM;
        mbmi->mh_dir                = best_mh_dir;
        cand_bf->cand->mbmi.uv_mode = UV_CFL_PRED;
        cand_bf->cand->mbmi.cfl_idx = CFL_MULTI_PARAM;
        cand_bf->cand->mbmi.mh_dir  = best_mh_dir;
    }

    if (ctx->cctx_ctrls.enabled && is_cctx_allowed(cm, xd)) {
        const CctxType win_cctx = winner == CAND_NON_CFL ? non_cfl_cctx
            : winner == CAND_EXPLICIT                    ? explicit_cctx
            : winner == CAND_DERIVED                     ? derived_cctx
                                                         : mhccp_cctx;
        // no chroma mi offsets: set_offsets() already starts cctx_type_map at the chroma-ref base
        svt_aom_set_blk_cctx_type(xd, 0, 0, win_cctx);
    }

    // Re-predict with the winner so cand_bf->pred holds the chosen chroma prediction for the encode below.
    svt2_build_av2_intra_prediction(ctx, cm, xd, cand_bf);

    // Un-stage the windows; re-aim pd->dst at the luma recon and the chroma prediction (the chroma encode below
    // re-aims the chroma at its recon). 8-bit encodes code through the 8-bit views, with no 16-bit destination.
    ctx->cfl_recon_staged = false;
    ctx->cfl_lbd          = false;
    for (int p = 0; p < 3; ++p) {
        PictureBufferDesc* const pic = p == AVM_PLANE_Y ? cand_bf->recon : cand_bf->pred;
        if (ctx->hbd_md) {
            xd->plane[p].dst.buf     = (uint16_t*)pic->buffer[p];
            xd->plane[p].dst.stride  = pic->stride[p];
            xd->plane[p].dst.buf8    = NULL;
            xd->plane[p].dst.stride8 = 0;
        } else {
            xd->plane[p].dst.buf8    = pic->buffer[p];
            xd->plane[p].dst.stride8 = pic->stride[p];
            xd->plane[p].dst.buf     = NULL;
            xd->plane[p].dst.stride  = 0;
        }
    }

    cfl_win_restore(ctx, x, cand_bf);
}

// Enable FSC in MD stage 3 (and MD stage 1 when allow_fsc_in_mds1) for regular and palette intra candidates.
static bool fsc_search_allowed(PictureControlSet* pcs, ModeDecisionContext* ctx, const MB_MODE_INFO* mbmi) {
    const MdModeCacheEntry* const cached_mode = ctx->mode_cache_intra_only ? get_reusable_intra_mode_cache(ctx) : NULL;
    return ctx->fsc_ctrls.enabled &&
        (ctx->md_stage == MD_STAGE_3 || (ctx->md_stage == MD_STAGE_1 && ctx->fsc_ctrls.allow_fsc_in_mds1)) &&
        !svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) && !mbmi->fsc_mode[PLANE_TYPE_Y] &&
        !mbmi->use_intra_dip && !mbmi->use_intrabc[0] &&
        allow_fsc_intra(pcs->ppcs->av2_cm, ctx->blk_geom->bsize, mbmi) && !(cached_mode && !cached_mode->fsc_y);
}

// MD distortion extent of a block in a plane: the part inside the visible frame (avm get_visible_dimensions(), which
// uses frame dimensions >> subsampling), not the 8-aligned picture. org and dim are in samples of the plane.
static INLINE uint32_t md_dist_extent(const PictureControlSet* pcs, int plane, int vertical, uint32_t org,
                                      uint32_t dim) {
    const AV2_COMMON* const cm    = pcs->ppcs->av2_cm;
    const int               frame = vertical ? cm->height >> (plane ? cm->seq_params.subsampling_y : 0)
                                             : cm->width >> (plane ? cm->seq_params.subsampling_x : 0);
    return (uint32_t)AOMMAX(0, AOMMIN((int)dim, frame - (int)org));
}

// The SIMD distortion kernels take widths in multiples of 4 and even heights, which a block cut by the frame edge
// may not have: such areas use the C kernels
static uint64_t md_full_dist_8bit(uint8_t* input, uint32_t input_offset, uint32_t input_stride, uint8_t* recon,
                                  int32_t recon_offset, uint32_t recon_stride, uint32_t area_width,
                                  uint32_t area_height) {
    if (!area_width || !area_height) {
        return 0;
    }
    if ((area_width & 3) || (area_height & 1)) {
        return svt_spatial_full_distortion_kernel_c(
            input, input_offset, input_stride, recon, recon_offset, recon_stride, area_width, area_height);
    }
    return svt_spatial_full_distortion_kernel(
        input, input_offset, input_stride, recon, recon_offset, recon_stride, area_width, area_height);
}

static uint64_t md_full_dist_16bit(uint8_t* input, uint32_t input_offset, uint32_t input_stride, uint8_t* recon,
                                   int32_t recon_offset, uint32_t recon_stride, uint32_t area_width,
                                   uint32_t area_height) {
    if (!area_width || !area_height) {
        return 0;
    }
    if ((area_width & 3) || (area_height & 1)) {
        return svt_full_distortion_kernel16_bits_c(
            input, input_offset, input_stride, recon, recon_offset, recon_stride, area_width, area_height);
    }
    return svt_full_distortion_kernel16_bits(
        input, input_offset, input_stride, recon, recon_offset, recon_stride, area_width, area_height);
}

// Luma RD cost of the coded luma: coefficient rate + fsc_mode flag rate, and recon SSE
static uint64_t fsc_luma_rd_cost(PictureControlSet* pcs, ModeDecisionContext* ctx, int flag_rate) {
    MACROBLOCK* const  x      = ctx->av2x;
    MACROBLOCKD* const xd     = &x->e_mbd;
    const uint32_t     y_w    = md_dist_extent(pcs, 0, 0, ctx->blk_org_x, ctx->blk_geom->bwidth);
    const uint32_t     y_h    = md_dist_extent(pcs, 0, 1, ctx->blk_org_y, ctx->blk_geom->bheight);
    const uint64_t     sse    = xd->bd == AVM_BITS_8 ? md_full_dist_8bit(x->plane[0].src.buf8,
                                                                         0,
                                                                         x->plane[0].src.stride8,
                                                                         xd->plane[0].dst.buf8,
                                                                         0,
                                                                         xd->plane[0].dst.stride8,
                                                                         y_w,
                                                                         y_h)
                                                     : md_full_dist_16bit((uint8_t*)x->plane[0].src.buf,
                                                                          0,
                                                                          x->plane[0].src.stride,
                                                                          (uint8_t*)xd->plane[0].dst.buf,
                                                                          0,
                                                                          xd->plane[0].dst.stride,
                                                                          y_w,
                                                                          y_h);
    const uint32_t     rdmult = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    return RDCOST(rdmult, x->svt_rdoq_rate[0] + flag_rate, svt_aom_sse_to_8bit(sse << 4, ctx->hbd_md));
}

// Largest FSC block side in 4x4 units
#define FSC_MAX_MI (AVMMAX(FSC_MAXWIDTH, FSC_MAXHEIGHT) >> MI_SIZE_LOG2)

// Re-code the luma with fsc_mode=1 (IDTX + FSC coefficient coding) on the same prediction and keep the cheaper
// luma by RD cost. Chroma is coded afterwards on the kept luma.
static void fsc_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                       TRELLIS_OPT_TYPE y_optimize_b) {
    MACROBLOCK* const   x     = ctx->av2x;
    MACROBLOCKD* const  xd    = &x->e_mbd;
    MB_MODE_INFO* const mbmi  = xd->mi[0];
    const BLOCK_SIZE    bsize = ctx->blk_geom->bsize;
    const int           bw    = ctx->blk_geom->bwidth;
    const int           bh    = ctx->blk_geom->bheight;
    const int           n_px  = bw * bh;
    const int           mi_w  = mi_size_wide[bsize];
    const int           mi_h  = mi_size_high[bsize];
    // The per-TU arrays are indexed by the TU's first 4x4 unit, so a block uses at most mi_w * mi_h entries
    const int n_txb = mi_w * mi_h;
    assert(mi_w <= FSC_MAX_MI && mi_h <= FSC_MAX_MI);

    const int        fsc_ctx      = get_fsc_mode_ctx(xd, mbmi->region_type == INTRA_REGION);
    const int* const flag_cost    = ctx->md_rate_est_ctx->mode_costs.fsc_cost[fsc_ctx][fsc_bsize_groups[bsize]];
    // The regular luma is not coded if it already costs more than the best mode
    const bool     regular_lost      = ctx->luma_lost;
    const uint64_t regular_lost_cost = ctx->luma_lost_cost;
    const uint64_t regular_cost      = regular_lost ? UINT64_MAX : fsc_luma_rd_cost(pcs, ctx, flag_cost[0]);
    ctx->luma_lost                   = false;

    // Save the regular luma coding (only the entries of this block)
    const MB_MODE_INFO save_mbmi = *mbmi;
    const int          save_rate = x->svt_rdoq_rate[0];
    uint16_t           save_eob[FSC_MAX_MI * FSC_MAX_MI];
    uint16_t           save_bob[FSC_MAX_MI * FSC_MAX_MI];
    uint8_t            save_txb_ctx[FSC_MAX_MI * FSC_MAX_MI];
    uint8_t            save_above[FSC_MAX_MI];
    uint8_t            save_left[FSC_MAX_MI];
    TX_TYPE            save_tx_type[FSC_MAX_MI * FSC_MAX_MI];
    svt_memcpy(save_eob, ctx->avm_eob.y, n_txb * sizeof(save_eob[0]));
    svt_memcpy(save_bob, ctx->avm_bob.y, n_txb * sizeof(save_bob[0]));
    svt_memcpy(save_txb_ctx, ctx->avm_txb_ctx.y, n_txb * sizeof(save_txb_ctx[0]));
    svt_memcpy(save_above, ctx->avm_ent_ctx.above[AVM_PLANE_Y], mi_w * sizeof(save_above[0]));
    svt_memcpy(save_left, ctx->avm_ent_ctx.left[AVM_PLANE_Y], mi_h * sizeof(save_left[0]));
    for (int r = 0; r < mi_h; ++r) {
        svt_memcpy(save_tx_type + r * mi_w, xd->tx_type_map + r * xd->tx_type_map_stride, mi_w * sizeof(TX_TYPE));
    }
    for (int r = 0; r < bh; ++r) {
        if (xd->bd == AVM_BITS_8) {
            svt_memcpy(ctx->fsc_save_recon8 + r * bw, xd->plane[0].dst.buf8 + r * xd->plane[0].dst.stride8, bw);
        } else {
            svt_memcpy(ctx->fsc_save_recon + r * bw,
                       xd->plane[0].dst.buf + r * xd->plane[0].dst.stride,
                       bw * sizeof(uint16_t));
        }
    }
    svt_memcpy(ctx->fsc_save_qcoeff, x->plane[0].qcoeff, n_px * sizeof(int32_t));

    // FSC luma on the same prediction
    mbmi->fsc_mode[PLANE_TYPE_Y] = 1;
    x->svt_rdoq_rate[0]          = 0;
    copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_Y, AVM_PLANE_Y);
    // FSC has to beat both the regular luma and the best mode
    if (ctx->txs_ctrls.limit_intra_tx_part && ctx->md_stage == MD_STAGE_3) {
        const uint32_t rdmult  = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
        const int64_t  flag_rd = RDCOST(rdmult, flag_cost[1], 0);
        int64_t        limit   = ctx->intra_luma_limit;
        if (limit != INT64_MAX) {
            limit += (int64_t)RDCOST(rdmult, flag_cost[0], 0) - flag_rd + 2;
        }
        if (!regular_lost) {
            limit = MIN(limit, (int64_t)regular_cost - flag_rd + 2);
        }
        ctx->intra_luma_limit = limit;
    }
    av2_encode_intra_block_plane(ctx, pcs->ppcs->av2_cm, x, bsize, AVM_PLANE_Y, OUTPUT_ENABLED, y_optimize_b);
    const bool     fsc_lost = ctx->luma_lost;
    const uint64_t fsc_cost = fsc_lost ? UINT64_MAX : fsc_luma_rd_cost(pcs, ctx, flag_cost[1]);
    ctx->luma_lost          = false;

    if (!fsc_lost && fsc_cost < regular_cost) {
        cand_bf->cand->mbmi.fsc_mode[PLANE_TYPE_Y] = 1;
        cand_bf->fast_luma_rate += flag_cost[1] - flag_cost[0];
        return;
    }
    // Keep the regular luma
    *mbmi               = save_mbmi;
    x->svt_rdoq_rate[0] = save_rate;
    svt_memcpy(ctx->avm_eob.y, save_eob, n_txb * sizeof(save_eob[0]));
    svt_memcpy(ctx->avm_bob.y, save_bob, n_txb * sizeof(save_bob[0]));
    svt_memcpy(ctx->avm_txb_ctx.y, save_txb_ctx, n_txb * sizeof(save_txb_ctx[0]));
    svt_memcpy(ctx->avm_ent_ctx.above[AVM_PLANE_Y], save_above, mi_w * sizeof(save_above[0]));
    svt_memcpy(ctx->avm_ent_ctx.left[AVM_PLANE_Y], save_left, mi_h * sizeof(save_left[0]));
    for (int r = 0; r < mi_h; ++r) {
        svt_memcpy(xd->tx_type_map + r * xd->tx_type_map_stride, save_tx_type + r * mi_w, mi_w * sizeof(TX_TYPE));
    }
    for (int r = 0; r < bh; ++r) {
        if (xd->bd == AVM_BITS_8) {
            svt_memcpy(xd->plane[0].dst.buf8 + r * xd->plane[0].dst.stride8, ctx->fsc_save_recon8 + r * bw, bw);
        } else {
            svt_memcpy(xd->plane[0].dst.buf + r * xd->plane[0].dst.stride,
                       ctx->fsc_save_recon + r * bw,
                       bw * sizeof(uint16_t));
        }
    }
    svt_memcpy(x->plane[0].qcoeff, ctx->fsc_save_qcoeff, n_px * sizeof(int32_t));
    ctx->luma_lost = regular_lost;
    if (regular_lost) {
        ctx->luma_lost_cost = MIN(ctx->luma_lost_cost, regular_lost_cost);
    }
}

/*
Chroma intra mode search: used by the SDP chroma tree / intra-region chroma block and by shared-tree intra
candidates. Every mode of the chroma mode list of xd->mi[0] is predicted and costed with a chroma transform RD
(uv_txfm_rd()) plus its mode rate; a chroma mode uses the luma angle delta when it is same as the luma mode, 0 otherwise. The
best mode is set in xd->mi[0] and its prediction built.
use_cache: the coefficient rate and distortion of a mode do not depend on the luma candidate, so they are computed once
per block (ctx->uv_rd_*) and only the mode rate (which depends on the luma mode) is calculated per candidate.
*/
static void svt_av2_pick_uv_intra_mode(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                       ModeDecisionCandidateBuffer* cand_bf, bool use_cache) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MB_MODE_INFO* const    mbmi       = xd->mi[0];
    const uint32_t         rdmult     = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    const ModeCosts* const mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    const BLOCK_SIZE       uv_bsize   = get_mb_plane_block_size(
        xd, mbmi, AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);
    // cache index: the luma FSC mode also selects the chroma transform (IDTX)
    const int fsc = mbmi->fsc_mode[PLANE_TYPE_Y] ? 1 : 0;
    const int hbd = ctx->hbd_md ? 1 : 0;

    const MdModeCacheEntry* const cached_mode     = get_reusable_intra_mode_cache(ctx);
    const bool                    reuse_cached_uv = cached_mode != NULL && xd->tree_type == SHARED_PART;

    uint8_t uv_intra_mode_list[UV_INTRA_MODES];
    get_uv_intra_mode_set(mbmi, uv_intra_mode_list);
    uint64_t best_cost = UINT64_MAX;
    int      best_idx  = 0;
    for (int idx = 0; idx < UV_INTRA_MODES - 1; ++idx) {
        mbmi->uv_mode_idx = (uint8_t)idx;
        mbmi->uv_mode     = (UV_PREDICTION_MODE)uv_intra_mode_list[idx];
        if (reuse_cached_uv && mbmi->uv_mode != (UV_PREDICTION_MODE)cached_mode->uv_mode &&
            mbmi->uv_mode != UV_DC_PRED) {
            continue;
        }
        mbmi->angle_delta[PLANE_TYPE_UV] = mbmi->uv_mode == (UV_PREDICTION_MODE)mbmi->mode
            ? mbmi->angle_delta[PLANE_TYPE_Y]
            : 0;
        const int a                      = mbmi->angle_delta[PLANE_TYPE_UV] + MAX_ANGLE_DELTA;
        uint64_t  dist                   = 0;
        int       rate                   = 0;
        if (use_cache && ctx->uv_rd_valid[mbmi->uv_mode][a][fsc][hbd]) {
            rate = ctx->uv_rd_rate[mbmi->uv_mode][a][fsc][hbd];
            dist = ctx->uv_rd_dist[mbmi->uv_mode][a][fsc][hbd];
        } else {
            svt2_build_av2_intra_prediction(ctx, cm, xd, cand_bf);
            uv_txfm_rd(ctx, cm, cand_bf, uv_bsize, &dist, &rate, NULL);
            if (use_cache) {
                ctx->uv_rd_rate[mbmi->uv_mode][a][fsc][hbd]  = rate;
                ctx->uv_rd_dist[mbmi->uv_mode][a][fsc][hbd]  = dist;
                ctx->uv_rd_valid[mbmi->uv_mode][a][fsc][hbd] = true;
            }
        }
        rate += intra_uv_mode_rate(cm, xd, mbmi, mode_costs);
        const uint64_t cost = RDCOST(rdmult, rate, dist);
        if (cost < best_cost) {
            best_cost = cost;
            best_idx  = idx;
        }
    }
    mbmi->uv_mode_idx                = (uint8_t)best_idx;
    mbmi->uv_mode                    = (UV_PREDICTION_MODE)uv_intra_mode_list[best_idx];
    mbmi->angle_delta[PLANE_TYPE_UV] = mbmi->uv_mode == (UV_PREDICTION_MODE)mbmi->mode ? mbmi->angle_delta[PLANE_TYPE_Y]
                                                                                       : 0;
    svt2_build_av2_intra_prediction(ctx, cm, xd, cand_bf);
}

// Wrapper for chroma intra mode search
static void av2_search_uv_mode(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                               ModeDecisionCandidateBuffer* cand_bf) {
    AV2_COMMON* const   cm              = pcs->ppcs->av2_cm;
    MB_MODE_INFO* const mbmi            = xd->mi[0];
    const bool          saved_comp_only = ctx->uv_intra_comp_only;
    ctx->uv_intra_comp_only             = true;
    // the CfL flag is part of the rate of every chroma mode
    xd->is_cfl_allowed_in_sdp = CFL_ALLOWED_FOR_CHROMA;
    set_cctx_coeff_buffers(ctx, ctx->av2x, cand_bf);
    svt_av2_pick_uv_intra_mode(pcs, ctx, xd, cand_bf, true);

    ModeDecisionCandidate* const cand     = cand_bf->cand;
    cand->mbmi.uv_mode                    = mbmi->uv_mode;
    cand->mbmi.uv_mode_idx                = mbmi->uv_mode_idx;
    cand->mbmi.angle_delta[PLANE_TYPE_UV] = mbmi->angle_delta[PLANE_TYPE_UV];
    cand_bf->fast_chroma_rate             = intra_uv_mode_rate(cm, xd, mbmi, &ctx->md_rate_est_ctx->mode_costs);
    ctx->uv_intra_comp_only               = saved_comp_only;
}

// MDS3: true when the luma of the candidate alone costs more than the best mode so far. The chroma only adds
// cost, so the candidate cannot win (avm av2_txfm_search()).
static bool luma_exceeds_best(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                              const BlockLocation* loc, bool is_inter) {
    MACROBLOCK* const   x    = ctx->av2x;
    MACROBLOCKD* const  xd   = &x->e_mbd;
    const MB_MODE_INFO* mbmi = xd->mi[0];
    if (ctx->md_stage != MD_STAGE_3 || !ctx->txs_ctrls.mds3_drop_on_luma_cost || !ctx->mds_do_chroma ||
        ctx->txs_best_full_cost == UINT64_MAX || ctx->tune_ssim_level != SSIM_LVL_0 || xd->tree_type != SHARED_PART ||
        xd->lossless[mbmi->segment_id]) {
        return false;
    }
    const SpatialFullDistType dist_fn = ctx->hbd_md ? md_full_dist_16bit : md_full_dist_8bit;
    PictureBufferDesc* const  src     = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
    const uint32_t            y_w     = md_dist_extent(pcs, 0, 0, ctx->blk_org_x, ctx->blk_geom->bwidth);
    const uint32_t            y_h     = md_dist_extent(pcs, 0, 1, ctx->blk_org_y, ctx->blk_geom->bheight);
    const uint32_t            rdmult  = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const ModeCosts* const    costs   = &ctx->md_rate_est_ctx->mode_costs;
    int64_t                   dist    = (int64_t)dist_fn(src->y_buffer,
                                                         loc->input_origin_index,
                                                         src->y_stride,
                                                         cand_bf->recon->y_buffer,
                                                         0,
                                                         cand_bf->recon->y_stride,
                                                         y_w,
                                                         y_h);
    dist                              = (int64_t)svt_aom_sse_to_8bit((uint64_t)dist << 4, ctx->hbd_md);
    int      rate = (int)cand_bf->fast_luma_rate + x->svt_rdoq_rate[0] + av2_tx_partition_rate(pcs->ppcs->av2_cm, x);
    uint64_t cost;
    if (is_inter) {
        const int skip_ctx  = av2_get_skip_txfm_context(xd);
        int64_t   sse       = (int64_t)dist_fn(src->y_buffer,
                                               loc->input_origin_index,
                                               src->y_stride,
                                               cand_bf->pred->y_buffer,
                                               0,
                                               cand_bf->pred->y_stride,
                                               y_w,
                                               y_h);
        sse                 = (int64_t)svt_aom_sse_to_8bit((uint64_t)sse << 4, ctx->hbd_md);
        const uint64_t code = RDCOST(rdmult, rate + costs->skip_txfm_cost[skip_ctx][0], dist);
        const uint64_t skip = RDCOST(rdmult, (int)cand_bf->fast_luma_rate + costs->skip_txfm_cost[skip_ctx][1], sse);
        cost                = svt_refinemv_biased_cost(cand_bf, MIN(code, skip));
    } else {
        cost = RDCOST(rdmult, rate, dist);
    }
    ctx->luma_lost_cost = cost;
    return cost > ctx->txs_best_full_cost;
}

// The luma and the chroma are coded at the MD bit depth, in place in cand_bf->recon
static void av2_encode_intra_planes(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                    ModeDecisionCandidateBuffer* cand_bf, PictureBufferDesc* input_pic,
                                    BlockLocation* loc) {
    MACROBLOCK*      x           = ctx->av2x;
    MACROBLOCKD*     xd          = &x->e_mbd;
    const int        start_plane = 0;
    const int        end_plane   = ctx->mds_do_chroma ? MAX_MB_PLANE : 1;
    const BLOCK_SIZE bsize       = ctx->blk_geom->bsize;

    // Code luma first: CFL predicts chroma from the *reconstructed* luma.
#if USE_AV2_RDOQ
    const TRELLIS_OPT_TYPE y_optimize_b = ctx->mds_do_rdoq ? FULL_TRELLIS_OPT : NO_TRELLIS_OPT;
#else
    const TRELLIS_OPT_TYPE y_optimize_b = NO_TRELLIS_OPT;
#endif
    // A candidate that selected FSC in MD stage 1 is decided again in MD stage 3, against its TX type search
    if (ctx->md_stage == MD_STAGE_3 && ctx->fsc_ctrls.allow_fsc_in_mds1 && xd->mi[0]->fsc_mode[PLANE_TYPE_Y]) {
        const int        fsc_ctx          = get_fsc_mode_ctx(xd, xd->mi[0]->region_type == INTRA_REGION);
        const int* const flag_cost        = ctx->md_rate_est_ctx->mode_costs.fsc_cost[fsc_ctx][fsc_bsize_groups[bsize]];
        xd->mi[0]->fsc_mode[PLANE_TYPE_Y] = 0;
        cand_bf->cand->mbmi.fsc_mode[PLANE_TYPE_Y] = 0;
        cand_bf->fast_luma_rate -= flag_cost[1] - flag_cost[0];
    }
    copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_Y, AVM_PLANE_Y);
    aim_xd_dst_to(ctx, xd, cand_bf->recon, AVM_PLANE_Y, AVM_PLANE_Y);
    // Limit of the luma: the best full cost of the stage minus the luma mode rate (the chroma only adds cost)
    ctx->intra_luma_limit = INT64_MAX;
    if ((ctx->txs_ctrls.limit_intra_tx_part || ctx->txs_ctrls.mds3_drop_on_luma_cost) && ctx->md_stage == MD_STAGE_3 &&
        ctx->txs_best_full_cost < MAX_MODE_COST && ctx->tune_ssim_level == SSIM_LVL_0) {
        const uint32_t rdmult = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
        ctx->intra_luma_limit = (int64_t)ctx->txs_best_full_cost - (int64_t)RDCOST(rdmult, cand_bf->fast_luma_rate, 0);
    }
    av2_encode_intra_block_plane(ctx, pcs->ppcs->av2_cm, x, bsize, start_plane, OUTPUT_ENABLED, y_optimize_b);
    if (fsc_search_allowed(pcs, ctx, xd->mi[0])) {
        fsc_search(pcs, ctx, cand_bf, y_optimize_b);
    }
    ctx->intra_luma_limit = INT64_MAX;
    if (ctx->luma_lost || luma_exceeds_best(pcs, ctx, cand_bf, loc, false)) {
        ctx->cfl_win_valid = false;
        ctx->luma_lost     = true;
        return;
    }

    // Chroma intra mode search: every chroma mode, then CfL / MHCCP below
    if (ctx->uv_mode_search_ctrls.enabled && ctx->mds_do_chroma && ctx->has_uv && ctx->md_stage == MD_STAGE_3 &&
        xd->tree_type == SHARED_PART && !svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id)) {
        av2_search_uv_mode(pcs, ctx, xd, cand_bf);
    }

    ctx->chroma_complexity = COMPONENT_LUMA;
    ctx->cfl_complexity    = COMPONENT_LUMA;
    if (ctx->mds_do_chroma && ctx->cfl_ctrls.enabled && ctx->cfl_ctrls.cplx_th) {
        chroma_complexity_check_pred(ctx, cand_bf, input_pic, loc, 1 /*use_var*/);
    }

    ctx->cfl_win_valid = false;

    const MdModeCacheEntry* const cached_mode = get_reusable_intra_mode_cache(ctx);
    const bool cfl_by_cache = !(cached_mode && xd->tree_type == SHARED_PART && cached_mode->uv_mode != UV_CFL_PRED);
    // CFL search (MD_STAGE_3, 4:2:0, blocks <= CFL_BUF_LINE -- an encoder-side subset of
    // AV2's is_cfl_allowed, always conformant): pick non-CFL / explicit / derived / MHCCP.
    if (ctx->cfl_ctrls.enabled &&
        (pcs->ppcs->av2_cm->seq_params.enable_cfl_intra || pcs->ppcs->av2_cm->seq_params.enable_mhccp) &&
        ctx->md_stage == MD_STAGE_3 && ctx->has_uv &&
        (!ctx->cfl_ctrls.cplx_th || ctx->cfl_complexity == COMPONENT_CHROMA) &&
        AVMMAX(ctx->blk_geom->bwidth, ctx->blk_geom->bheight) <= CFL_BUF_LINE && cfl_by_cache) {
        av2_cfl_prediction(pcs, ctx, xd, cand_bf);
        cand_bf->fast_chroma_rate = intra_uv_mode_rate(
            pcs->ppcs->av2_cm, xd, xd->mi[0], &ctx->md_rate_est_ctx->mode_costs);
    } else if (ctx->mds_do_chroma && ctx->has_uv && ctx->cctx_ctrls.enabled && is_cctx_allowed(pcs->ppcs->av2_cm, xd)) {
        uint64_t         uv_dist  = 0;
        int              uv_rate  = 0;
        const BLOCK_SIZE uv_bsize = get_mb_plane_block_size(
            xd, xd->mi[0], AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);
        set_cctx_coeff_buffers(ctx, x, cand_bf);
        uv_txfm_rd(ctx, pcs->ppcs->av2_cm, cand_bf, uv_bsize, &uv_dist, &uv_rate, NULL);
        if (cfl_win_capture_allowed(ctx, pcs->ppcs->av2_cm, xd, x, cand_bf)) {
            cfl_win_capture(ctx, x, av2_get_tx_size(AVM_PLANE_U, xd));
        }
    }

    const TRELLIS_OPT_TYPE uv_optimize_b = ctx->mds_do_rdoq ? FULL_TRELLIS_OPT : NO_TRELLIS_OPT;
    if (ctx->mds_do_chroma && xd->is_chroma_ref) {
        copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_U, AVM_PLANE_V);
        aim_xd_dst_to(ctx, xd, cand_bf->recon, AVM_PLANE_U, AVM_PLANE_V);
    }
    for (int plane = start_plane + 1; plane < end_plane; ++plane) {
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
        if (!is_cctx_allowed(pcs->ppcs->av2_cm, xd)) {
            av2_encode_intra_block_plane(ctx, pcs->ppcs->av2_cm, x, bsize, plane, OUTPUT_ENABLED, uv_optimize_b);
        } else if (plane == AVM_PLANE_U) {
            av2_encode_intra_block_joint_uv(ctx, pcs->ppcs->av2_cm, x, bsize, OUTPUT_ENABLED, uv_optimize_b);
            ctx->cfl_win_valid = false;
        }
    }
}

// Save / restore the chroma prediction in cand_bf->pred, the one the chroma RD and encode read
static void copy_bawp_uv_pred(ModeDecisionContext* ctx, MACROBLOCKD* xd, ModeDecisionCandidateBuffer* cand_bf,
                              bool save) {
    const size_t bytes = ctx->hbd_md ? sizeof(uint16_t) : sizeof(uint8_t);
    for (int plane = AVM_PLANE_U; plane <= AVM_PLANE_V; ++plane) {
        const int      w      = xd->plane[plane].width;
        const int      h      = xd->plane[plane].height;
        uint8_t* const save_p = (uint8_t*)ctx->bawp_off_pred[plane - AVM_PLANE_U];
        for (int r = 0; r < h; ++r) {
            uint8_t* const buf_p = cand_bf->pred->buffer[plane] + (size_t)r * cand_bf->pred->stride[plane] * bytes;
            if (save) {
                svt_memcpy(save_p + (size_t)r * w * bytes, buf_p, (size_t)w * bytes);
            } else {
                svt_memcpy(buf_p, save_p + (size_t)r * w * bytes, (size_t)w * bytes);
            }
        }
    }
}

static uint64_t bawp_uv_block_rd(const ModeDecisionContext* ctx, uint32_t rdmult, int skip_ctx, bool lossless,
                                 int flag_rate, int luma_rate, uint64_t luma_dist, uint64_t luma_sse, int uv_rate,
                                 uint64_t uv_dist, uint64_t uv_sse) {
    const ModeCosts* const mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    const uint64_t         coded      = RDCOST(
        rdmult, luma_rate + uv_rate + mode_costs->skip_txfm_cost[skip_ctx][0], luma_dist + uv_dist);
    const uint64_t skipped = RDCOST(rdmult, mode_costs->skip_txfm_cost[skip_ctx][1], luma_sse + uv_sse);
    return RDCOST(rdmult, flag_rate, 0) + ((!lossless && skipped < coded) ? skipped : coded);
}

// The luma recon is in cand_bf->recon, the chroma RD runs at the MD bit depth
static bool search_bawp_chroma(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                               ModeDecisionCandidateBuffer* cand_bf, BlockLocation* loc) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MB_MODE_INFO* const    mbmi       = xd->mi[0];
    MACROBLOCK* const      x          = ctx->av2x;
    const ModeCosts* const mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    const uint32_t         rdmult     = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    const BLOCK_SIZE       uv_bsize   = get_mb_plane_block_size(
        xd, mbmi, AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);

    const int                 skip_ctx  = av2_get_skip_txfm_context(xd);
    const bool                lossless  = xd->lossless[mbmi->segment_id];
    const uint32_t            y_w       = md_dist_extent(pcs, 0, 0, ctx->blk_org_x, ctx->blk_geom->bwidth);
    const uint32_t            y_h       = md_dist_extent(pcs, 0, 1, ctx->blk_org_y, ctx->blk_geom->bheight);
    const SpatialFullDistType dist_fn   = ctx->hbd_md ? md_full_dist_16bit : md_full_dist_8bit;
    PictureBufferDesc* const  src       = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
    const uint64_t            pred_sse  = dist_fn(src->y_buffer,
                                                  loc->input_origin_index,
                                                  src->y_stride,
                                                  cand_bf->pred->y_buffer,
                                                  0,
                                                  cand_bf->pred->y_stride,
                                                  y_w,
                                                  y_h);
    const uint64_t            recon_sse = dist_fn(src->y_buffer,
                                                  loc->input_origin_index,
                                                  src->y_stride,
                                                  cand_bf->recon->y_buffer,
                                                  0,
                                                  cand_bf->recon->y_stride,
                                                  y_w,
                                                  y_h);
    const uint64_t            luma_sse  = svt_aom_sse_to_8bit(pred_sse << 4, ctx->hbd_md);
    const uint64_t            luma_dist = svt_aom_sse_to_8bit(recon_sse << 4, ctx->hbd_md);
    const int                 luma_rate = x->svt_rdoq_rate[0];

    set_cctx_coeff_buffers(ctx, x, cand_bf);

    uint64_t off_dist = 0, off_sse = 0;
    int      off_rate = 0;
    uv_txfm_rd(ctx, cm, cand_bf, uv_bsize, &off_dist, &off_rate, &off_sse);
    const uint64_t off_cost = bawp_uv_block_rd(ctx,
                                               rdmult,
                                               skip_ctx,
                                               lossless,
                                               inter_uv_mode_rate(cm, xd, mbmi, mode_costs),
                                               luma_rate,
                                               luma_dist,
                                               luma_sse,
                                               off_rate,
                                               off_dist,
                                               off_sse);

    bool       on_kept      = false;
    bool       on_scored    = false;
    const bool saved_do_ifs = ctx->mds_do_ifs;
    copy_bawp_uv_pred(ctx, xd, cand_bf, true);
    ctx->mds_do_ifs         = false;
    ctx->uv_inter_comp_only = true;
    mbmi->bawp_flag[1]      = 1;
    product_prediction_fun_table[1](ctx->hbd_md, ctx, pcs, cand_bf);
    if (mbmi->bawp_flag[1]) {
        uint64_t on_dist = 0, on_sse = 0;
        int      on_rate = 0;
        uv_txfm_rd(ctx, cm, cand_bf, uv_bsize, &on_dist, &on_rate, &on_sse);
        const uint64_t on_cost = bawp_uv_block_rd(ctx,
                                                  rdmult,
                                                  skip_ctx,
                                                  lossless,
                                                  inter_uv_mode_rate(cm, xd, mbmi, mode_costs),
                                                  luma_rate,
                                                  luma_dist,
                                                  luma_sse,
                                                  on_rate,
                                                  on_dist,
                                                  on_sse);

        on_scored = true;
        on_kept   = on_cost < off_cost;
    }
    if (!on_kept) {
        mbmi->bawp_flag[1]               = 0;
        cand_bf->cand->mbmi.bawp_flag[1] = 0;
        copy_bawp_uv_pred(ctx, xd, cand_bf, false);
    }
    ctx->uv_inter_comp_only = false;
    ctx->mds_do_ifs         = saved_do_ifs;

    const bool last_rd_is_final = on_kept || !on_scored;
    return last_rd_is_final && ctx->cctx_ctrls.enabled && is_cctx_allowed(cm, xd) && ctx->mds_do_rdoq;
}

void av2_full_loop_core(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                        PictureBufferDesc* input_pic, BlockLocation* loc) {
    ModeDecisionCandidate* cand                     = cand_bf->cand;
    const uint32_t         input_origin_index       = loc->input_origin_index;
    const uint32_t         input_cb_origin_in_index = loc->input_cb_origin_in_index;

    MACROBLOCK* const x = ctx->av2x;
    init_x_from_cand_bf(x, ctx, cand_bf);
    MACROBLOCKD* const xd   = &x->e_mbd;
    MB_MODE_INFO*      mbmi = xd->mi[0];

    uint32_t      rdmult   = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const int32_t is_inter = is_inter_mode(cand->mbmi.mode) || is_intrabc_block(&cand->mbmi, xd->tree_type);
    cand_bf->full_dist     = 0;
    mbmi->skip_txfm[xd->tree_type == CHROMA_PART] = 0;
    // The prediction is in cand_bf->pred, only IFS, chroma and a luma built without optical flow predict again
    if (is_inter_mode(cand->mbmi.mode)) {
        if (ctx->mds_do_ifs || ctx->mds_do_chroma || (cand_bf->pred_without_opfl && !ctx->mds_skip_opfl)) {
            product_prediction_fun_table[1](ctx->hbd_md, ctx, pcs, cand_bf);
        }
    } else if (ctx->mds_do_chroma) {
        ctx->uv_intra_comp_only = true;
        // Here, the mode is INTRA, but if intra_bc is used, must use inter prediction function
        product_prediction_fun_table[is_intrabc_block(&cand->mbmi, xd->tree_type)](ctx->hbd_md, ctx, pcs, cand_bf);
    }

    // Initialize luma CBF
    cand_bf->y_has_coeff = false;
    cand_bf->u_has_coeff = false;
    cand_bf->v_has_coeff = false;

#if USE_AV2_RDOQ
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
                const uint32_t org_x      = (plane == 0) ? ctx->blk_org_x
                                                         : (ctx->round_origin_x >> get_chroma_ssx(ctx->color_format));
                const uint32_t org_y      = (plane == 0) ? ctx->blk_org_y
                                                         : (ctx->round_origin_y >> get_chroma_ssy(ctx->color_format));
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
    memset(x->svt_rdoq_rate, 0, sizeof(x->svt_rdoq_rate));
    x->txt_ctrls              = ctx->txt_ctrls;
    x->ist_ctrls              = ctx->ist_ctrls;
    x->tcq_ctrls              = ctx->tcq_ctrls;
    x->svt_cctx_enabled       = ctx->cctx_ctrls.enabled;
    x->svt_cctx_rot_rho_th    = ctx->cctx_ctrls.rot_rho_th;
    x->svt_cctx_rot_sign_only = ctx->cctx_ctrls.rot_sign_only;
#endif

    {
        clear_avm_txb_scratch(ctx,
                              ctx->blk_geom->bwidth,
                              ctx->blk_geom->bheight,
                              xd->plane[AVM_PLANE_U].subsampling_x,
                              xd->plane[AVM_PLANE_U].subsampling_y);
        // Planes that are not encoded below (no chroma, no chroma reference) leave their entropy context
        // untouched, so clear it here rather than carrying the previous block's values into the NAs.
        memset(&ctx->avm_ent_ctx, 0, sizeof(ctx->avm_ent_ctx));
        // Both reuse levels keep the partition that copy_cand_to_xd() restored into mbmi: level 2
        // encodes with it, level 1 re-costs it and searches the multiway types on top of it
        ctx->cand_tx_part_reuse  = is_inter && cand_bf->valid_tx_part ? ctx->mds_txs_ctrls.tx_part_reuse_level : 0;
        const bool reuse_tx_part = ctx->cand_tx_part_reuse == 2;
        if (!ctx->cand_tx_part_reuse) {
            memset(mbmi->tx_partition_type, TX_PARTITION_NONE, sizeof(mbmi->tx_partition_type));
        }
        x->svt_cctx_reuse_valid = 0;
        if (ctx->has_uv && is_cctx_allowed(pcs->ppcs->av2_cm, xd)) {
            // no chroma mi offsets: set_offsets() already starts cctx_type_map at the chroma-ref base
            svt_aom_set_blk_cctx_type(xd, 0, 0, CCTX_NONE);
        }
        // TXS saves and restores a packed block-local transform type map.
        xd->tx_type_map        = x->txfm_search_info.tx_type_map_;
        xd->tx_type_map_stride = mi_size_wide[mbmi->sb_type[xd->tree_type == CHROMA_PART]];

        ctx->luma_lost = false;
        // TXS budget: the best full cost of the MD stage minus the mode cost of this candidate
        ctx->txs_ref_best_rd = INT64_MAX;
        if (ctx->mds_txs_ctrls.inter_enabled &&
            (ctx->mds_txs_ctrls.adaptive_tx_partition_type_search_idx ||
             ctx->mds_txs_ctrls.model_based_prune_tx_search_level) &&
            ctx->txs_best_full_cost != UINT64_MAX) {
            const int64_t best_rd = (int64_t)MIN(ctx->txs_best_full_cost, (uint64_t)INT64_MAX - 1);
            const int64_t mode_rd = RDCOST(rdmult, cand_bf->fast_luma_rate + cand_bf->fast_chroma_rate, 0);
            ctx->txs_ref_best_rd  = best_rd - mode_rd;
        }

        if (is_inter) {
            copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_Y, AVM_PLANE_Y);
            aim_xd_dst_to(ctx, xd, cand_bf->recon, AVM_PLANE_Y, AVM_PLANE_Y);
            // Skip the TXS search if the partition is inherited, or if the modeled cost is well above the budget
            const bool skip_txs_search = ctx->mds_txs_ctrls.inter_enabled &&
                (reuse_tx_part ||
                 (ctx->mds_txs_ctrls.model_based_prune_tx_search_level &&
                  svt_av2_model_based_tx_search_prune(pcs->ppcs->av2_cm,
                                                      x,
                                                      mbmi->sb_type[xd->tree_type == CHROMA_PART],
                                                      ctx->mds_txs_ctrls.model_based_prune_tx_search_level,
                                                      ctx->txs_ref_best_rd)));
            if (skip_txs_search) {
                ctx->mds_txs_ctrls.inter_enabled = 0;
            }
            av2_encode_sb(ctx, pcs->ppcs->av2_cm, x, mbmi->sb_type[xd->tree_type == CHROMA_PART], OUTPUT_ENABLED, 0, 1);
            ctx->cand_tx_part_reuse = 0;
            if (skip_txs_search) {
                ctx->mds_txs_ctrls.inter_enabled = 1;
            }
            if (ctx->luma_lost || luma_exceeds_best(pcs, ctx, cand_bf, loc, true)) {
                ctx->luma_lost        = true;
                *(cand_bf->full_cost) = MAX(ctx->luma_lost_cost, ctx->txs_best_full_cost + 1);
                return;
            }
            if (ctx->mds_do_chroma) {
                bool bawp_uv_rd_done = false;
                if (ctx->bawp_ctrls.uv_search && mbmi->bawp_flag[0] && xd->is_chroma_ref &&
                    !pcs->ppcs->av2_cm->seq_params.monochrome) {
                    bawp_uv_rd_done           = search_bawp_chroma(pcs, ctx, xd, cand_bf, loc);
                    cand_bf->fast_chroma_rate = inter_uv_mode_rate(
                        pcs->ppcs->av2_cm, xd, mbmi, &ctx->md_rate_est_ctx->mode_costs);
                }
                if (ctx->cctx_ctrls.enabled && is_cctx_allowed(pcs->ppcs->av2_cm, xd) && !bawp_uv_rd_done) {
                    const uint8_t saved_enable_ist = xd->enable_ist;
                    RD_STATS      rd_stats_uv;
                    set_cctx_coeff_buffers(ctx, x, cand_bf);
                    assert(ctx->mds_do_rdoq);
                    aim_xd_dst_to(ctx, xd, cand_bf->pred, AVM_PLANE_U, AVM_PLANE_V);
                    av2_txfm_uvrd(pcs->ppcs->av2_cm, x, &rd_stats_uv, INT64_MAX);
                    xd->enable_ist = saved_enable_ist;
                }
                if (xd->is_chroma_ref) {
                    copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_U, AVM_PLANE_V);
                    aim_xd_dst_to(ctx, xd, cand_bf->recon, AVM_PLANE_U, AVM_PLANE_V);
                }
                av2_encode_sb(ctx,
                              pcs->ppcs->av2_cm,
                              x,
                              mbmi->sb_type[xd->tree_type == CHROMA_PART],
                              OUTPUT_ENABLED,
                              AVM_PLANE_U,
                              MAX_MB_PLANE);
                x->svt_cctx_reuse_valid = 0;
            }
        } else {
            av2_encode_intra_planes(pcs, ctx, cand_bf, input_pic, loc);
            if (ctx->luma_lost) {
                *(cand_bf->full_cost) = MAX(ctx->luma_lost_cost, ctx->txs_best_full_cost + 1);
                return;
            }
        }

        copy_xd_tx_to_cand_buffer(pcs, ctx, cand_bf, x);
        // The TX partition just saved to cand->mbmi is the one this candidate was encoded with, so a
        // later MD stage can reuse it. Only a stage that searched it has one to hand over
        cand_bf->valid_tx_part      = is_inter && ctx->mds_txs_ctrls.inter_enabled;
        cand_bf->prev_luma_no_coeff = ctx->md_stage < MD_STAGE_3 && !cand_bf->y_has_coeff;

        if (ctx->has_uv && is_cctx_allowed(pcs->ppcs->av2_cm, xd)) {
            svt_aom_get_blk_cctx_types(xd, cand_bf->cand->cctx_type);
        }

        // pred_sse is computed here, AFTER av2_encode_intra_planes: the CfL search may replace the chroma
        // prediction, and the !block_has_coeff invariant needs the SSE of what was actually coded.
        const BLOCK_SIZE plane_bsize_uv = get_mb_plane_block_size(
            xd, xd->mi[0], 1, xd->plane[1].subsampling_x, xd->plane[1].subsampling_y);
        // A block without chroma can have no chroma block size (e.g. the first 4xN block of a pair in 4:2:2)
        const int blk_width_uv  = plane_bsize_uv == BLOCK_INVALID ? 0 : block_size_wide[plane_bsize_uv];
        const int blk_height_uv = plane_bsize_uv == BLOCK_INVALID ? 0 : block_size_high[plane_bsize_uv];
        uint64_t  pred_sse      = 0;
        {
            SpatialFullDistType spatial_full_dist_type_fun = ctx->hbd_md ? md_full_dist_16bit : md_full_dist_8bit;
            PictureBufferDesc*  src = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
            const uint32_t      y_w = md_dist_extent(pcs, 0, 0, ctx->blk_org_x, ctx->blk_geom->bwidth);
            const uint32_t      y_h = md_dist_extent(pcs, 0, 1, ctx->blk_org_y, ctx->blk_geom->bheight);
            pred_sse += spatial_full_dist_type_fun(src->y_buffer,
                                                   input_origin_index,
                                                   src->y_stride,
                                                   cand_bf->pred->y_buffer,
                                                   0,
                                                   cand_bf->pred->y_stride,
                                                   y_w,
                                                   y_h);
            if (ctx->mds_do_chroma && ctx->has_uv && blk_width_uv) {
                const uint32_t uv_w = md_dist_extent(
                    pcs, 1, 0, ctx->round_origin_x >> get_chroma_ssx(ctx->color_format), (uint32_t)blk_width_uv);
                const uint32_t uv_h = md_dist_extent(
                    pcs, 1, 1, ctx->round_origin_y >> get_chroma_ssy(ctx->color_format), (uint32_t)blk_height_uv);
                pred_sse += spatial_full_dist_type_fun(src->u_buffer,
                                                       input_cb_origin_in_index,
                                                       src->u_stride,
                                                       cand_bf->pred->u_buffer,
                                                       0,
                                                       cand_bf->pred->u_stride,
                                                       uv_w,
                                                       uv_h);
                pred_sse += spatial_full_dist_type_fun(src->v_buffer,
                                                       input_cb_origin_in_index,
                                                       src->v_stride,
                                                       cand_bf->pred->v_buffer,
                                                       0,
                                                       cand_bf->pred->v_stride,
                                                       uv_w,
                                                       uv_h);
            }
        }

        //include txs as part of the coeff rate
        x->svt_rdoq_rate[0] += av2_tx_partition_rate(pcs->ppcs->av2_cm, x);

        // Pixel-domain distortion: the TX path reconstructs in cand_bf->recon at the MD
        // buffer depth (16-bit when hbd_md, 8-bit otherwise), so source and kernel follow hbd_md.
        {
            SpatialFullDistType spatial_full_dist_type_fun = ctx->hbd_md ? md_full_dist_16bit : md_full_dist_8bit;
            PictureBufferDesc*  src = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
            const uint32_t      y_w = md_dist_extent(pcs, 0, 0, ctx->blk_org_x, ctx->blk_geom->bwidth);
            const uint32_t      y_h = md_dist_extent(pcs, 0, 1, ctx->blk_org_y, ctx->blk_geom->bheight);
            cand_bf->full_dist      = spatial_full_dist_type_fun(src->y_buffer,
                                                                 input_origin_index,
                                                                 src->y_stride,
                                                                 cand_bf->recon->y_buffer,
                                                                 0,
                                                                 cand_bf->recon->y_stride,
                                                                 y_w,
                                                                 y_h);
            if (ctx->mds_do_chroma && ctx->has_uv && blk_width_uv) {
                const uint32_t uv_w = md_dist_extent(
                    pcs, 1, 0, ctx->round_origin_x >> get_chroma_ssx(ctx->color_format), (uint32_t)blk_width_uv);
                const uint32_t uv_h = md_dist_extent(
                    pcs, 1, 1, ctx->round_origin_y >> get_chroma_ssy(ctx->color_format), (uint32_t)blk_height_uv);
                cand_bf->full_dist += spatial_full_dist_type_fun(src->u_buffer,
                                                                 input_cb_origin_in_index,
                                                                 src->u_stride,
                                                                 cand_bf->recon->u_buffer,
                                                                 0,
                                                                 cand_bf->recon->u_stride,
                                                                 uv_w,
                                                                 uv_h);
                cand_bf->full_dist += spatial_full_dist_type_fun(src->v_buffer,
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
        // dc_sign/cul_level feedback: the encode above left this block's outgoing entropy context in
        // ctx->avm_ent_ctx (see svt_save_entropy_ctx). Carry it on the candidate; once this candidate
        // wins, update_ctx_na_from_blk() writes it into the MD dc_sign_level_coeff neighbor arrays,
        // which is what get_txb_ctx() reads for the next block.
        svt_memcpy(&cand_bf->ent_ctx, &ctx->avm_ent_ctx, sizeof(EntropyCtxData));

        // With a TX partition the coded luma prediction is made of the sub-TX predictions, not of cand_bf->pred
        assert(IMPLIES(!cand_bf->block_has_coeff && (is_inter || !has_tx_part(xd)), pred_sse == cand_bf->full_dist));
        assert(rdmult == x->rdmult);
        svt_aom_full_cost(ctx, cand_bf, rdmult, pred_sse);
#endif

        return;
    }
}

// Chroma SSE between the source and cand_bf->recon (U + V)
static uint64_t sdp_chroma_recon_sse(PictureControlSet* pcs, ModeDecisionContext* ctx, MACROBLOCKD* xd,
                                     ModeDecisionCandidateBuffer* cand_bf, uint32_t input_cb_origin_in_index) {
    const BLOCK_SIZE plane_bsize_uv = get_mb_plane_block_size(
        xd, xd->mi[0], AVM_PLANE_U, xd->plane[AVM_PLANE_U].subsampling_x, xd->plane[AVM_PLANE_U].subsampling_y);
    const SpatialFullDistType dist_fn = ctx->hbd_md ? md_full_dist_16bit : md_full_dist_8bit;
    PictureBufferDesc*        src     = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
    const uint32_t            uv_w    = md_dist_extent(
        pcs, 1, 0, ctx->round_origin_x >> get_chroma_ssx(ctx->color_format), (uint32_t)block_size_wide[plane_bsize_uv]);
    const uint32_t uv_h = md_dist_extent(
        pcs, 1, 1, ctx->round_origin_y >> get_chroma_ssy(ctx->color_format), (uint32_t)block_size_high[plane_bsize_uv]);
    uint64_t sse = dist_fn(src->u_buffer,
                           input_cb_origin_in_index,
                           src->u_stride,
                           cand_bf->recon->u_buffer,
                           0,
                           cand_bf->recon->u_stride,
                           uv_w,
                           uv_h);
    sse += dist_fn(src->v_buffer,
                   input_cb_origin_in_index,
                   src->v_stride,
                   cand_bf->recon->v_buffer,
                   0,
                   cand_bf->recon->v_stride,
                   uv_w,
                   uv_h);
    return sse;
}

/*
SDP chroma tree (key frames): mode decision and encode of one chroma-tree block.

On entry xd->mi[0] is the mode info at the top-left of the block;cand_bf->cand->mbmi is a
copy of it.

1. Each chroma intra mode of the list (get_uv_intra_mode_set()) is predicted and costed with a chroma transform RD
   (uv_txfm_rd()) plus its mode rate; the uv angle delta follows the luma one when the modes match.
2. The best mode is compared with CfL / MHCCP (with the co-located luma taken from the recon
   picture).
3. The winner is encoded (U and V, or jointly with CCTX), its recon / coefficients / eobs copied to cand_bf, and the
   chroma-only cost set: total_rate = chroma coefficient rate + chroma mode rate, full_dist = chroma distortion.
*/
void svt_av2_sdp_chroma_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                               PictureBufferDesc* input_pic, BlockLocation* loc) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    const uint32_t         rdmult     = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const ModeCosts* const mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    (void)input_pic;
    assert(xd->tree_type == CHROMA_PART && xd->is_chroma_ref);

    init_x_from_cand_bf(x, ctx, cand_bf);
    MB_MODE_INFO* const mbmi = xd->mi[0];

    // Entropy contexts of the chroma planes (MD dc_sign / level neighbor arrays)
    for (int plane = AVM_PLANE_U; plane < MAX_MB_PLANE; ++plane) {
        NeighborArrayUnit* na = plane == AVM_PLANE_U ? ctx->cb_dc_sign_level_coeff_na : ctx->cr_dc_sign_level_coeff_na;
        struct macroblockd_plane* pd = &xd->plane[plane];
        if (na) {
            pd->above_entropy_context =
                (ENTROPY_CONTEXT*)(na->top_array +
                                   get_neighbor_array_unit_top_index(
                                       na, ctx->round_origin_x >> get_chroma_ssx(ctx->color_format)));
            pd->left_entropy_context =
                (ENTROPY_CONTEXT*)(na->left_array +
                                   get_neighbor_array_unit_left_index(
                                       na, ctx->round_origin_y >> get_chroma_ssy(ctx->color_format)));
        } else {
            pd->above_entropy_context = NULL;
            pd->left_entropy_context  = NULL;
        }
    }
    memset(x->svt_rdoq_rate, 0, sizeof(x->svt_rdoq_rate));
    x->txt_ctrls              = ctx->txt_ctrls;
    x->ist_ctrls              = ctx->ist_ctrls;
    x->tcq_ctrls              = ctx->tcq_ctrls;
    x->svt_cctx_enabled       = ctx->cctx_ctrls.enabled;
    x->svt_cctx_rot_rho_th    = ctx->cctx_ctrls.rot_rho_th;
    x->svt_cctx_rot_sign_only = ctx->cctx_ctrls.rot_sign_only;
    {
        const uint32_t n_uv = ctx->txb_block_index_uv_count;
        memset(ctx->avm_eob.y, 0, sizeof(ctx->avm_eob.y));
        memset(ctx->avm_eob.u, 0, n_uv * sizeof(ctx->avm_eob.u[0]));
        memset(ctx->avm_eob.v, 0, n_uv * sizeof(ctx->avm_eob.v[0]));
        memset(ctx->avm_bob.y, 0, sizeof(ctx->avm_bob.y));
        memset(ctx->avm_bob.u, 0, n_uv * sizeof(ctx->avm_bob.u[0]));
        memset(ctx->avm_bob.v, 0, n_uv * sizeof(ctx->avm_bob.v[0]));
        memset(ctx->avm_txb_ctx.y, 0, sizeof(ctx->avm_txb_ctx.y));
        memset(ctx->avm_txb_ctx.u, 0, n_uv * sizeof(ctx->avm_txb_ctx.u[0]));
        memset(ctx->avm_txb_ctx.v, 0, n_uv * sizeof(ctx->avm_txb_ctx.v[0]));
    }
    memset(&ctx->avm_ent_ctx, 0, sizeof(ctx->avm_ent_ctx));
    ctx->avm_txb_dirty_y    = 0;
    ctx->avm_txb_dirty_uv   = 0;
    x->svt_cctx_reuse_valid = 0;
    const bool cctx_on      = is_cctx_allowed(cm, xd);
    if (cctx_on) {
        // no chroma mi offsets: the chroma tree has no chroma-reference offset
        svt_aom_set_blk_cctx_type(xd, 0, 0, CCTX_NONE);
    }
    xd->tx_type_map                = x->txfm_search_info.tx_type_map_;
    xd->tx_type_map_stride         = mi_size_wide[mbmi->sb_type[PLANE_TYPE_UV]];
    mbmi->skip_txfm[PLANE_TYPE_UV] = 0;

    // The chroma tree is coded at the MD bit depth in cand_bf->recon , as the chroma of the shared tree

    // 1. Chroma intra modes (UV_CFL_PRED is not in the list; it is signalled separately)
    ctx->uv_intra_comp_only = true;
    ctx->mds_do_chroma      = true;
    svt_av2_pick_uv_intra_mode(pcs, ctx, xd, cand_bf, false);
    if (cctx_on) {
        svt_aom_set_blk_cctx_type(xd, 0, 0, CCTX_NONE);
    }
    svt_memcpy(&cand_bf->cand->mbmi, mbmi, sizeof(MB_MODE_INFO));

    // 2. CfL / MHCCP against the best chroma mode
    ctx->cfl_win_valid = false;
    if (ctx->cfl_ctrls.enabled && (cm->seq_params.enable_cfl_intra || cm->seq_params.enable_mhccp) &&
        AVMMAX(ctx->blk_geom->bwidth, ctx->blk_geom->bheight) <= CFL_BUF_LINE) {
        av2_cfl_prediction(pcs, ctx, xd, cand_bf);
    }
    cand_bf->fast_luma_rate   = 0;
    cand_bf->fast_chroma_rate = intra_uv_mode_rate(cm, xd, mbmi, mode_costs);

    // 3. Encode the winner
    x->svt_rdoq_rate[AVM_PLANE_U]        = 0;
    x->svt_rdoq_rate[AVM_PLANE_V]        = 0;
    const BLOCK_SIZE       bsize         = mbmi->sb_type[PLANE_TYPE_UV];
    const TRELLIS_OPT_TYPE uv_optimize_b = ctx->mds_do_rdoq ? FULL_TRELLIS_OPT : NO_TRELLIS_OPT;
    copy_cand_pred_to_cand_recon(ctx, xd, cand_bf, AVM_PLANE_U, AVM_PLANE_V);
    aim_xd_dst_to(ctx, xd, cand_bf->recon, AVM_PLANE_U, AVM_PLANE_V);
    for (int plane = AVM_PLANE_U; plane < MAX_MB_PLANE; ++plane) {
#if USE_AV2_RDOQ
        // V's RDOQ reads U's coefficient signs
        if (plane == AVM_PLANE_V) {
            const TX_SIZE     chroma_tx = av2_get_tx_size(AVM_PLANE_U, xd);
            const int         n_coeffs  = av2_get_max_eob(chroma_tx);
            const tran_low_t* u_qcoeff  = x->plane[AVM_PLANE_U].qcoeff;
            memset(xd->tmp_sign, 0, n_coeffs * sizeof(xd->tmp_sign[0]));
            for (int i = 0; i < n_coeffs; i++) {
                if (u_qcoeff[i] != 0) {
                    xd->tmp_sign[i] = (u_qcoeff[i] < 0) ? 2 : 1;
                }
            }
        }
#endif
        if (!cctx_on) {
            av2_encode_intra_block_plane(ctx, cm, x, bsize, plane, OUTPUT_ENABLED, uv_optimize_b);
        } else if (plane == AVM_PLANE_U) {
            av2_encode_intra_block_joint_uv(ctx, cm, x, bsize, OUTPUT_ENABLED, uv_optimize_b);
            ctx->cfl_win_valid = false;
        }
    }

    copy_xd_tx_to_cand_buffer(pcs, ctx, cand_bf, x);
    cand_bf->valid_tx_part = false;
    if (cctx_on) {
        svt_aom_get_blk_cctx_types(xd, cand_bf->cand->cctx_type);
    }
    // the chroma fields set while predicting / encoding (CfL parameters, wide-angle mapping)
    svt_memcpy(&cand_bf->cand->mbmi, mbmi, sizeof(MB_MODE_INFO));

#if USE_AV2_RDOQ
    svt_memcpy(&cand_bf->ent_ctx, &ctx->avm_ent_ctx, sizeof(EntropyCtxData));
#endif
    // Chroma-only cost (no skip flag: intra chroma always codes its coefficients)
    const uint64_t sse        = sdp_chroma_recon_sse(pcs, ctx, xd, cand_bf, loc->input_cb_origin_in_index);
    const uint64_t recon_dist = svt_aom_sse_to_8bit(sse << 4, ctx->hbd_md);
    const uint64_t rate       = (uint64_t)x->svt_rdoq_rate[AVM_PLANE_U] + (uint64_t)x->svt_rdoq_rate[AVM_PLANE_V] +
        cand_bf->fast_chroma_rate;
    *(cand_bf->full_cost) = RDCOST(rdmult, rate, recon_dist);
    cand_bf->total_rate   = rate;
    cand_bf->full_dist    = recon_dist;
}
