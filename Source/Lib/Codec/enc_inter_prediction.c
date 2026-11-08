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

#include <stdlib.h>

#include "enc_inter_prediction.h"
#include "svt_av2_debug_macros.h"
#include "enc_intra_prediction.h"
#include "avm_compat/av2/encoder/interp_search.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/encoder/compound_type.h"
#include "avm_compat/av2/encoder/reconinter_enc.h"
#include "avm_compat/av2/encoder/rd.h"
#include "aom_dsp_rtcd.h"
#include "rd_cost.h"
#include "resize.h"
#include "av1me.h"
#include "sequence_control_set.h"
#include "warped_motion.h"

void svt_aom_get_recon_pic(PictureControlSet* pcs, PictureBufferDesc** recon_ptr, bool is_highbd) {
    if (!is_highbd) {
        if (pcs->ppcs->is_ref == true) {
            *recon_ptr = ((ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr)->reference_picture;
        } else {
            *recon_ptr = pcs->ppcs->enc_dec_ptr->recon_pic; // OMK
        }
    } else {
        *recon_ptr = pcs->ppcs->enc_dec_ptr->recon_pic_16bit;
    }

    // recon buffer is created in full resolution, it is resized to difference size
    // when reference scaling enabled. recon width and height should be adjusted to
    // upscaled render size
    if (*recon_ptr &&
        (pcs->ppcs->render_width != (*recon_ptr)->width || pcs->ppcs->render_height != (*recon_ptr)->height)) {
        (*recon_ptr)->width  = pcs->ppcs->render_width;
        (*recon_ptr)->height = pcs->ppcs->render_height;
    }
}

static void ibc_recon16_copy(const PictureBufferDesc* recon8, const PictureBufferDesc* recon16, int plane, int x0,
                             int y0, int x1, int y1) {
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    const uint8_t* src        = plane == 0 ? recon8->y_buffer : plane == 1 ? recon8->u_buffer : recon8->v_buffer;
    uint8_t*       dst        = plane == 0 ? recon16->y_buffer : plane == 1 ? recon16->u_buffer : recon16->v_buffer;
    const int      src_stride = plane == 0 ? recon8->y_stride : plane == 1 ? recon8->u_stride : recon8->v_stride;
    const int      dst_stride = plane == 0 ? recon16->y_stride : plane == 1 ? recon16->u_stride : recon16->v_stride;
    svt_convert_8bit_to_16bit((uint8_t*)src + (ptrdiff_t)y0 * src_stride + x0,
                              src_stride,
                              (uint16_t*)dst + (ptrdiff_t)y0 * dst_stride + x0,
                              dst_stride,
                              x1 - x0,
                              y1 - y0);
}

// Area of a super-block in plane coordinates; edge super-blocks also own the picture border.
static void ibc_recon16_sb_area(const PictureControlSet* pcs, const PictureBufferDesc* recon8, int plane, int sb_x,
                                int sb_y, int* x0, int* y0, int* x1, int* y1) {
    const int sb      = block_size_wide[pcs->ppcs->av2_cm->sb_size] >> (plane ? 1 : 0);
    const int border  = recon8->border >> (plane ? 1 : 0);
    const int width   = plane ? (recon8->width + 1) >> 1 : recon8->width;
    const int height  = plane ? (recon8->height + 1) >> 1 : recon8->height;
    const int sb_col  = (sb_x >> (plane ? 1 : 0)) / sb;
    const int sb_row  = (sb_y >> (plane ? 1 : 0)) / sb;
    const int sb_cols = (width + sb - 1) / sb;
    const int sb_rows = (height + sb - 1) / sb;
    *x0               = sb_col == 0 ? -border : sb_col * sb;
    *y0               = sb_row == 0 ? -border : sb_row * sb;
    *x1               = sb_col == sb_cols - 1 ? width + border : (sb_col + 1) * sb;
    *y1               = sb_row == sb_rows - 1 ? height + border : (sb_row + 1) * sb;
}

// 8-bit only: copies a finalized super-block of the recon into recon_pic_16bit, the IBC reference. Must run before
// the super-block is released to the dependent EncDec segments.
void svt_aom_ibc_update_recon16_sb(PictureControlSet* pcs, int sb_origin_x, int sb_origin_y) {
    if (pcs->scs->is_16bit_pipeline || !pcs->ppcs->av2_cm->features.allow_intrabc) {
        return;
    }
    PictureBufferDesc *recon8 = NULL, *recon16 = NULL;
    svt_aom_get_recon_pic(pcs, &recon16, true);
    svt_aom_get_recon_pic(pcs, &recon8, false);
    if (!recon16 || !recon8) {
        return;
    }
    for (int plane = 0; plane < 3; plane++) {
        int x0, y0, x1, y1;
        ibc_recon16_sb_area(pcs, recon8, plane, sb_origin_x, sb_origin_y, &x0, &y0, &x1, &y1);
        ibc_recon16_copy(recon8, recon16, plane, x0, y0, x1, y1);
    }
}

// 8-bit only: copies one committed MD block of the recon into recon_pic_16bit, for local IBC in the current SB
void svt_aom_ibc_update_recon16_blk(PictureControlSet* pcs, int x, int y, int w, int h, int x_uv, int y_uv, int w_uv,
                                    int h_uv, bool has_luma, bool has_chroma) {
    if (pcs->scs->is_16bit_pipeline) {
        return;
    }
    PictureBufferDesc *recon8 = NULL, *recon16 = NULL;
    svt_aom_get_recon_pic(pcs, &recon16, true);
    svt_aom_get_recon_pic(pcs, &recon8, false);
    if (!recon16 || !recon8) {
        return;
    }
    for (int plane = has_luma ? 0 : 1; plane < (has_chroma ? 3 : 1); plane++) {
        const int border = recon8->border >> (plane ? 1 : 0);
        const int max_x  = (plane ? (recon8->width + 1) >> 1 : recon8->width) + border;
        const int max_y  = (plane ? (recon8->height + 1) >> 1 : recon8->height) + border;
        const int x0     = plane ? x_uv : x;
        const int y0     = plane ? y_uv : y;
        ibc_recon16_copy(recon8,
                         recon16,
                         plane,
                         x0,
                         y0,
                         AOMMIN(x0 + (plane ? w_uv : w), max_x),
                         AOMMIN(y0 + (plane ? h_uv : h), max_y));
    }
}

// Returns a frame-origin, 16-bit view of the current picture's in-progress reconstruction (recon_pic_16bit), the
// reference for IBC prediction and the sub-pel BV search. 10/12-bit: written by the encode pass. 8-bit: each
// super-block is copied in once finalized (svt_aom_ibc_update_recon16_sb()); IBC only reads finalized super-blocks
// plus the 1-pixel morph template above/left of the block, which is refreshed here on every block-origin change.
void svt_aom_ibc_get_recon_ref16(PictureControlSet* pcs, ModeDecisionContext* ctx, uint16_t** mirror_y,
                                 uint16_t** mirror_u, uint16_t** mirror_v, int* y_stride, int* u_stride, int* v_stride,
                                 int* width, int* height) {
    *mirror_y = *mirror_u = *mirror_v = NULL;
    *y_stride = *u_stride = *v_stride = *width = *height = 0;
    PictureBufferDesc* recon16                           = NULL;
    svt_aom_get_recon_pic(pcs, &recon16, true);
    if (!recon16 || !recon16->y_buffer) {
        return;
    }
    if (!pcs->scs->is_16bit_pipeline &&
        (ctx->ibc_recon16_pcs != pcs || ctx->ibc_recon16_pic_num != pcs->picture_number ||
         ctx->ibc_recon16_blk_x != (int)ctx->blk_org_x || ctx->ibc_recon16_blk_y != (int)ctx->blk_org_y)) {
        ctx->ibc_recon16_pcs      = pcs;
        ctx->ibc_recon16_pic_num  = pcs->picture_number;
        ctx->ibc_recon16_blk_x    = (int)ctx->blk_org_x;
        ctx->ibc_recon16_blk_y    = (int)ctx->blk_org_y;
        PictureBufferDesc* recon8 = NULL;
        svt_aom_get_recon_pic(pcs, &recon8, false);
        const int bx = (int)ctx->blk_org_x;
        const int by = (int)ctx->blk_org_y;
        int       x0, y0, x1, y1;
        ibc_recon16_sb_area(pcs, recon8, 0, bx, by, &x0, &y0, &x1, &y1);
        if (by - 1 >= y0) {
            ibc_recon16_copy(recon8, recon16, 0, AOMMAX(bx, x0), by - 1, AOMMIN(bx + 16, x1), by);
        }
        if (bx - 1 >= x0) {
            ibc_recon16_copy(recon8, recon16, 0, bx - 1, AOMMAX(by, y0), bx, AOMMIN(by + 16, y1));
        }
    }
    *mirror_y = (uint16_t*)recon16->y_buffer;
    *mirror_u = (uint16_t*)recon16->u_buffer;
    *mirror_v = (uint16_t*)recon16->v_buffer;
    *y_stride = recon16->y_stride;
    *u_stride = recon16->u_stride;
    *v_stride = recon16->v_stride;
    *width    = recon16->width;
    *height   = recon16->height;
}

// Convert from AV1 list_idx/ref_idx style to AV2 style ref
// TODO: Replace AV1 ref types with AV2 types and remove this conversion
#define MAX_REF_IDX 4
#define AV1_TO_AV2_REF_IDX(list_idx, ref_idx) ((list_idx) * MAX_REF_IDX + (ref_idx))

PictureBufferDesc* svt_aom_get_ref_pic_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    if (rf <= SV1_INTRA_FRAME || rf >= SV1_REF_FRAMES) {
        return NULL;
    }
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture;
}

PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    if (rf <= SV1_INTRA_FRAME || rf >= SV1_REF_FRAMES) {
        return NULL;
    }
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture16b;
}

// The 8-bit reference picture of a TIP reference: the ReferenceObject whose avm_ref_buf is ref_buf
PictureBufferDesc* svt_aom_get_tip_ref_pic8_buffer(const RefCntBuffer* ref_buf) {
    const ReferenceObject* ref_obj = (const ReferenceObject*)((const uint8_t*)ref_buf -
                                                              offsetof(ReferenceObject, avm_ref_buf));
    return ref_obj->reference_picture;
}

PictureBufferDesc* svt_aom_get_ref_pic8_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture;
}

#define MAX_MASK_VALUE (1 << WEDGE_WEIGHT_BITS)

/**
 * Compute the element-wise difference of the squares of 2 arrays.
 *
 * d: Difference of the squares of the inputs: a**2 - b**2
 * a: First input array
 * b: Second input array
 * N: Number of elements
 *
 * 'd', 'a', and 'b' are contiguous.
 *
 * The result is saturated to signed 16 bits.
 */
void svt_av2_wedge_compute_delta_squares_c(int16_t* d, const int16_t* a, const int16_t* b, int N) {
    int i;

    for (i = 0; i < N; i++) {
        d[i] = clamp(a[i] * a[i] - b[i] * b[i], INT16_MIN, INT16_MAX);
    }
}

/**
 * Choose the mask sign for a compound predictor.
 *
 * ds:    Difference of the squares of the residuals.
 *        r0**2 - r1**2
 * m:     The blending mask
 * N:     Number of pixels
 * limit: Pre-computed threshold value.
 *        MAX_MASK_VALUE/2 * (sum(r0**2) - sum(r1**2))
 *
 * 'ds' and 'm' are contiguous.
 *
 * Returns true if the negated mask has lower SSE compared to the positive
 * mask. Computation is based on:
 *  Sum((mask*r0 + (MAX_MASK_VALUE-mask)*r1)**2)
 *                                     >
 *                                Sum(((MAX_MASK_VALUE-mask)*r0 + mask*r1)**2)
 *
 *  which can be simplified to:
 *
 *  Sum(mask*(r0**2 - r1**2)) > MAX_MASK_VALUE/2 * (sum(r0**2) - sum(r1**2))
 *
 *  The right hand side does not depend on the mask, and needs to be passed as
 *  the 'limit' parameter.
 *
 *  After pre-computing (r0**2 - r1**2), which is passed in as 'ds', the left
 *  hand side is simply a scalar product between an int16_t and uint8_t vector.
 *
 *  Note that for efficiency, ds is stored on 16 bits. Real input residuals
 *  being small, this should not cause a noticeable issue.
 */
int8_t svt_av2_wedge_sign_from_residuals_c(const int16_t* ds, const uint8_t* m, int N, int64_t limit) {
    int64_t acc = 0;

    do {
        acc += *ds++ * *m++;
    } while (--N);

    return acc > limit;
}

MD_COMP_TYPE svt_aom_determine_best_compound_type(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                  MD_COMP_TYPE tot_comp_types, INTERINTER_COMPOUND_DATA* best_comp) {
    AV2_COMMON* const  cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x          = ctx->av2x;
    MACROBLOCKD* const xd         = &x->e_mbd;
    const BLOCK_SIZE   bsize      = ctx->blk_geom->bsize;
    const int          n          = 1 << num_pels_log2_lookup[bsize];
    const ModeCosts*   mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    const int          bd_round   = (xd->bd - 8) * 2;

    const void* const    pred0     = ctx->pred0;
    const void* const    pred1     = ctx->pred1;
    const int16_t* const residual1 = x->comp_rd_buffer.residual1;
    const int16_t* const diff10    = x->comp_rd_buffer.diff10;

    const uint8_t* src8        = NULL;
    int            src8_stride = 0;
    if (ctx->cmp_search_8bit) {
        const PictureBufferDesc* const src_pic = pcs->ppcs->enhanced_pic;
        src8        = src_pic->y_buffer + ctx->blk_org_x + (size_t)ctx->blk_org_y * src_pic->y_stride;
        src8_stride = (int)src_pic->y_stride;
    }

    MB_MODE_INFO tmp_mbmi;
    memset(&tmp_mbmi, 0, sizeof(tmp_mbmi));
    tmp_mbmi.sb_type[PLANE_TYPE_Y] = bsize;

    // COMPOUND_AVERAGE is an all-ones-over-two mask
    DECLARE_ALIGNED(16, uint8_t, avg_mask[MAX_SB_SQUARE]);
    memset(avg_mask, MAX_MASK_VALUE / 2, n);
    uint64_t avg_sse = svt_av2_wedge_sse_from_residuals(residual1, diff10, avg_mask, n);
    avg_sse          = ROUND_POWER_OF_TWO(avg_sse, bd_round);
    int     avg_rate = 0;
    // svt_avm_model_rd_masked_compound was found to provide no BD-rate improvement over using SSE directly
    // in the cost (but cost signifcantly more in speed). Therefore, depart from libavm search
    // to use SSE only instead of model rd.
    //int64_t avg_dist = 0;
    //svt_avm_model_rd_masked_compound(x, bsize, avg_sse, n, &avg_rate, &avg_dist);

    tmp_mbmi.comp_group_idx       = 0;
    tmp_mbmi.interinter_comp.type = COMPOUND_AVERAGE;
    avg_rate += svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs);

    //int64_t      best_rd   = RDCOST(x->rdmult, avg_rate, avg_dist);
    int64_t      best_rd   = RDCOST(x->rdmult, avg_rate, avg_sse << 4);
    MD_COMP_TYPE best_type = MD_COMP_AVG;

    const INTERINTER_COMPOUND_DATA saved_comp = xd->mi[0]->interinter_comp;

    // search DIFF
    if (!is_thin_4xn_nx4_block(bsize)) {
        uint64_t diff_sse = UINT64_MAX;
        int64_t  diff_rd  = pick_interinter_seg(
            x, bsize, pred0, pred1, residual1, diff10, &diff_sse, ctx->cmp_search_8bit);
        tmp_mbmi.comp_group_idx            = 1;
        tmp_mbmi.interinter_comp.type      = COMPOUND_DIFFWTD;
        tmp_mbmi.interinter_comp.mask_type = xd->mi[0]->interinter_comp.mask_type;
        diff_rd += RDCOST(x->rdmult, svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs), 0);
        if (diff_rd < best_rd) {
            best_rd   = diff_rd;
            best_type = MD_COMP_DIFF0;
            // Carry the selected mask out
            best_comp->mask_type = xd->mi[0]->interinter_comp.mask_type;
        }
    }

    // search WEDGE
    if (tot_comp_types == MD_COMP_TYPES && get_wedge_types_lookup(bsize) > 0) {
        uint64_t wedge_sse                   = UINT64_MAX;
        int64_t  wedge_rd                    = pick_interinter_wedge(x,
                                                                     bsize,
                                                                     pred0,
                                                                     pred1,
                                                                     residual1,
                                                                     diff10,
                                                                     &wedge_sse,
                                                                     ctx->inter_comp_ctrls.fast_wedge_sign,
                                                                     src8,
                                                                     src8_stride);
        tmp_mbmi.comp_group_idx              = 1;
        tmp_mbmi.interinter_comp.type        = COMPOUND_WEDGE;
        tmp_mbmi.interinter_comp.wedge_index = xd->mi[0]->interinter_comp.wedge_index;
        wedge_rd += RDCOST(x->rdmult, svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs), 0);
        if (wedge_rd < best_rd) {
            best_rd   = wedge_rd;
            best_type = MD_COMP_WEDGE;
            // Carry the selected wedge out
            best_comp->wedge_sign  = xd->mi[0]->interinter_comp.wedge_sign;
            best_comp->wedge_index = xd->mi[0]->interinter_comp.wedge_index;
        }
    }

    xd->mi[0]->interinter_comp = saved_comp;
    return best_type;
}

//
int64_t svt_aom_highbd_sse_c(const uint8_t* a8, int a_stride, const uint8_t* b8, int b_stride, int width, int height) {
    int       y, x;
    int64_t   sse = 0;
    uint16_t* a   = (uint16_t*)a8; //CONVERT_TO_SHORTPTR(a8);
    uint16_t* b   = (uint16_t*)b8; //CONVERT_TO_SHORTPTR(b8);
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            sse += SQR((int32_t)(a[x]) - (int32_t)(b[x]));
        }
        a += a_stride;
        b += b_stride;
    }
    return sse;
}

int64_t svt_aom_sse_c(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width, int height) {
    int     y, x;
    int64_t sse = 0;

    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            sse += SQR(a[x] - b[x]);
        }
        a += a_stride;
        b += b_stride;
    }
    return sse;
}

static uint16_t* get_cmp_store_buf(ModeDecisionContext* ctx, const MB_MODE_INFO* mbmi, int ref, bool* found) {
    *found                  = false;
    uint16_t* const scratch = ref ? ctx->av2x->comp_rd_buffer.pred1 : ctx->av2x->comp_rd_buffer.pred0;

    assert(!is_warp_mode(mbmi->motion_mode));
    const WarpedMotionParams* const wm = &ctx->av2x->e_mbd.global_motion[mbmi->ref_frame[ref]];
    if (is_global_mv_block(mbmi, wm->wmtype)) {
        return scratch;
    }

    CompoundPredictionStore* const st        = &ctx->cmp_store;
    uint8_t* const                 cnt       = ref ? &st->pred1_cnt : &st->pred0_cnt;
    uint16_t** const               buf       = ref ? st->pred1_buf : st->pred0_buf;
    int_mv* const                  mv        = ref ? st->pred1_mv : st->pred0_mv;
    uint8_t* const                 ref_frame = ref ? st->pred1_ref : st->pred0_ref;

    for (int bufi = 0; bufi < *cnt; bufi++) {
        if (mv[bufi].as_int == mbmi->mv[ref].as_int && ref_frame[bufi] == (uint8_t)mbmi->ref_frame[ref]) {
            *found = true;
            return buf[bufi];
        }
    }

    if (*cnt >= NEAREST_NEAR_MV_CNT) {
        return scratch;
    }
    mv[*cnt].as_int = mbmi->mv[ref].as_int;
    ref_frame[*cnt] = (uint8_t)mbmi->ref_frame[ref];
    return buf[(*cnt)++];
}

// 8-bit version of the avm path below: the same predictions from the 8-bit reference pictures
static bool calc_pred_masked_compound_8bit(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           ModeDecisionCandidate* cand) {
    MACROBLOCK* const        x         = ctx->av2x;
    MACROBLOCKD* const       xd        = &x->e_mbd;
    const BLOCK_SIZE         bsize     = ctx->blk_geom->bsize;
    PictureBufferDesc* const src_pic   = pcs->ppcs->enhanced_pic;
    const uint32_t           bwidth    = ctx->blk_geom->bwidth;
    const uint32_t           bheight   = ctx->blk_geom->bheight;
    PictureBufferDesc* ref_pic_0 = svt_aom_get_ref_pic_buffer(pcs, cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic_1 = svt_aom_get_ref_pic_buffer(pcs, cand->block_mi.ref_frame[1]);
    if (!ref_pic_0 || !ref_pic_1) {
        return true;
    }

    // Same per-MV memoization as the avm path; the buffers just hold 8-bit samples here.
    bool           found0, found1;
    uint8_t* const pred0 = (uint8_t*)get_cmp_store_buf(ctx, &cand->mbmi, 0, &found0);
    uint8_t* const pred1 = (uint8_t*)get_cmp_store_buf(ctx, &cand->mbmi, 1, &found1);
    ctx->pred0           = (uint16_t*)pred0;
    ctx->pred1           = (uint16_t*)pred1;

    if (!found0 || !found1) {
        // As in the avm path, point xd at this candidate and at the 8-bit views of the reference pictures for the
        // duration of the call.
        MB_MODE_INFO*             mi0org;
        struct macroblockd_plane* pd         = &xd->plane[0];
        const struct buf_2d       saved_pre0 = pd->pre[0];
        const struct buf_2d       saved_pre1 = pd->pre[1];

        SAVE_MI(mi0org, xd->mi[0]);
        SET_MI(xd->mi[0], &cand->mbmi);

        for (int ref = 0; ref < 2; ref++) {
            const PictureBufferDesc* const ref_pic = ref ? ref_pic_1 : ref_pic_0;
            pd->pre[ref].buf0                      = NULL;
            pd->pre[ref].buf                       = NULL;
            pd->pre[ref].stride                    = 0;
            pd->pre[ref].width                     = (int)ref_pic->width;
            pd->pre[ref].height                    = (int)ref_pic->height;
            pd->pre[ref].crop_width                = (int)ref_pic->width;
            pd->pre[ref].crop_height               = (int)ref_pic->height;
            pd->pre[ref].buf8                      = ref_pic->y_buffer;
            pd->pre[ref].stride8                   = (int)ref_pic->y_stride;
        }
        if (!found0) {
            av2_build_inter_predictor_single_buf_y_lbd(xd, bsize, 0, pred0, (int)bwidth);
        }
        if (!found1) {
            av2_build_inter_predictor_single_buf_y_lbd(xd, bsize, 1, pred1, (int)bwidth);
        }

        RESTORE_MI(xd->mi[0], mi0org);
        pd->pre[0] = saved_pre0;
        pd->pre[1] = saved_pre1;
    }

    // Skip the mask search when the two predictions are nearly identical. Taken before the
    // residuals, which only the search itself needs.
    const uint32_t pred0_to_pred1_dist = svt_nxm_sad_kernel(pred0, bwidth, pred1, bwidth, bheight, bwidth);
    if (pred0_to_pred1_dist < (bheight * bwidth * ctx->inter_comp_ctrls.pred0_to_pred1_mult)) {
        return true;
    }

    const uint8_t* const src_buf = src_pic->y_buffer + ctx->blk_org_x + (size_t)ctx->blk_org_y * src_pic->y_stride;
    svt_aom_subtract_block(
        bheight, bwidth, x->comp_rd_buffer.residual1, bwidth, src_buf, src_pic->y_stride, pred1, bwidth);
    svt_aom_subtract_block(bheight, bwidth, x->comp_rd_buffer.diff10, bwidth, pred1, bwidth, pred0, bwidth);
    return false;
}

// Builds the two single-ref luma predictions used by the inter-inter masked compound search, plus
// residual1 = src - pred1 and diff10 = pred1 - pred0.
// Returns true if the search should be skipped because the two predictions are too similar.
bool svt_aom_calc_pred_masked_compound(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    MACROBLOCK* const  x       = ctx->av2x;
    MACROBLOCKD* const xd      = &x->e_mbd;
    const BLOCK_SIZE   bsize   = ctx->blk_geom->bsize;
    const int          stride  = block_size_wide[bsize];
    const uint32_t     bwidth  = ctx->blk_geom->bwidth;
    const uint32_t     bheight = ctx->blk_geom->bheight;

    // 10-bit always stays on the avm 16-bit path: its references only exist as 16-bit pictures.
    ctx->cmp_search_8bit = ctx->inter_comp_ctrls.use_8bit_search && xd->bd == SVT_EIGHT_BIT && bwidth <= 128;
    if (ctx->cmp_search_8bit) {
        return calc_pred_masked_compound_8bit(pcs, ctx, cand);
    }

    PictureBufferDesc* ref_pic_0 = svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic_1 = svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[1]);
    if (!ref_pic_0 || !ref_pic_1) {
        return true;
    }

    // avm builds the predictions straight off xd, so point it at this candidate and at the 16-bit
    // reference pictures for the duration of the call.
    MB_MODE_INFO*             mi0org;
    struct macroblockd_plane* pd         = &xd->plane[0];
    const struct buf_2d       saved_pre0 = pd->pre[0];
    const struct buf_2d       saved_pre1 = pd->pre[1];

    SAVE_MI(mi0org, xd->mi[0]);
    SET_MI(xd->mi[0], &cand->mbmi);

    pd->pre[0].buf0        = (uint16_t*)ref_pic_0->y_buffer;
    pd->pre[0].buf         = (uint16_t*)ref_pic_0->y_buffer;
    pd->pre[0].stride      = (int)ref_pic_0->y_stride;
    pd->pre[0].width       = (int)ref_pic_0->width;
    pd->pre[0].height      = (int)ref_pic_0->height;
    pd->pre[0].crop_width  = (int)ref_pic_0->width;
    pd->pre[0].crop_height = (int)ref_pic_0->height;
    pd->pre[1].buf0        = (uint16_t*)ref_pic_1->y_buffer;
    pd->pre[1].buf         = (uint16_t*)ref_pic_1->y_buffer;
    pd->pre[1].stride      = (int)ref_pic_1->y_stride;
    pd->pre[1].width       = (int)ref_pic_1->width;
    pd->pre[1].height      = (int)ref_pic_1->height;
    pd->pre[1].crop_width  = (int)ref_pic_1->width;
    pd->pre[1].crop_height = (int)ref_pic_1->height;

    bool found0, found1;
    ctx->pred0 = get_cmp_store_buf(ctx, &cand->mbmi, 0, &found0);
    ctx->pred1 = get_cmp_store_buf(ctx, &cand->mbmi, 1, &found1);
    if (!found0) {
        av2_build_inter_predictor_single_buf_y(xd, bsize, 0, ctx->pred0, stride);
    }
    if (!found1) {
        av2_build_inter_predictor_single_buf_y(xd, bsize, 1, ctx->pred1, stride);
    }
    const struct buf_2d* const src = &x->plane[0].src;
    const int                  bw  = block_size_wide[bsize];
    const int                  bh  = block_size_high[bsize];
    avm_highbd_subtract_block(bh, bw, x->comp_rd_buffer.residual1, bw, src->buf, src->stride, ctx->pred1, bw, xd->bd);
    avm_highbd_subtract_block(bh, bw, x->comp_rd_buffer.diff10, bw, ctx->pred1, bw, ctx->pred0, bw, xd->bd);

    RESTORE_MI(xd->mi[0], mi0org);
    pd->pre[0] = saved_pre0;
    pd->pre[1] = saved_pre1;

    // Skip the mask search when the two predictions are nearly identical.
    const uint32_t pred0_to_pred1_dist = sad_16b_kernel(ctx->pred0, stride, ctx->pred1, stride, bheight, bwidth);

    return pred0_to_pred1_dist < (bheight * bwidth * ctx->inter_comp_ctrls.pred0_to_pred1_mult);
}

void av2_enc_build_inter_predictor(const AV2_COMMON* cm, MACROBLOCKD* xd, int mi_row, int mi_col, const BUFFER_SET* ctx,
                                   BLOCK_SIZE bsize, int plane_from, int plane_to);
void copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd);

// Applies IBC morph/BAWP to the built luma prediction (cand_bf->pred, 10-bit encodes).
// av2_build_morph_pred operates on a single 16-bit full-frame buffer, so the block's prediction
// and its committed top/left recon neighbours are staged into the IBC recon
// mirror, morphed in place, copied back to cand_bf->pred, and the mirror is then restored.
static void apply_ibc_morph_pred(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                 MACROBLOCKD* xd, BLOCK_SIZE bsize, uint16_t* ibc_mirror_y, int ibc_mirror_ys,
                                 int ibc_mirror_w, int ibc_mirror_h) {
    const int          blk_w       = block_size_wide[bsize];
    const int          blk_h       = block_size_high[bsize];
    const int          mir_stride  = ibc_mirror_ys;
    const int          pred_stride = (int)cand_bf->pred->stride[AVM_PLANE_Y];
    const int          blk_x = (int)ctx->blk_org_x, blk_y = (int)ctx->blk_org_y;
    const int          has_top     = (xd->mi_row > xd->tile.mi_row_start);
    const int          has_left    = (xd->mi_col > xd->tile.mi_col_start);
    const int          valid_w     = (blk_x + blk_w > ibc_mirror_w) ? (ibc_mirror_w - blk_x) : blk_w;
    const int          valid_h     = (blk_y + blk_h > ibc_mirror_h) ? (ibc_mirror_h - blk_y) : blk_h;
    uint16_t*          mir_blk     = ibc_mirror_y + (size_t)blk_y * mir_stride + blk_x;
    uint16_t*          pred        = (uint16_t*)cand_bf->pred->buffer[AVM_PLANE_Y];
    const int          is_16bit    = !!ctx->hbd_md;
    NeighborArrayUnit* recon_neigh = is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y;
    // 1) Copy the block prediction into the mirror (save the overwritten region).
    uint16_t* saved_blk;
    SVT_MALLOC_NO_CHECK(saved_blk, (size_t)blk_w * blk_h * sizeof(uint16_t));
    for (int r = 0; r < blk_h; ++r) {
        memcpy(saved_blk + (size_t)r * blk_w, mir_blk + (size_t)r * mir_stride, (size_t)blk_w * sizeof(uint16_t));
        memcpy(mir_blk + (size_t)r * mir_stride, pred + (size_t)r * pred_stride, (size_t)blk_w * sizeof(uint16_t));
    }
    // 2) Write the committed top/left recon neighbours into the mirror border (save the originals).
    uint16_t* saved_top  = NULL;
    uint16_t* saved_left = NULL;
    if (has_top) {
        SVT_MALLOC_NO_CHECK(saved_top, (size_t)valid_w * sizeof(uint16_t));
        uint16_t*      top_row   = mir_blk - mir_stride;
        const uint8_t* top_neigh = svt_aom_na_top_ptr(recon_neigh, blk_x);
        for (int i = 0; i < valid_w; ++i) {
            saved_top[i] = top_row[i];
            top_row[i]   = is_16bit ? ((const uint16_t*)top_neigh)[i] : (uint16_t)top_neigh[i];
        }
    }
    if (has_left) {
        SVT_MALLOC_NO_CHECK(saved_left, (size_t)valid_h * sizeof(uint16_t));
        const uint8_t* left_neigh = svt_aom_na_left_ptr(recon_neigh, blk_y);
        for (int j = 0; j < valid_h; ++j) {
            uint16_t* left_px = mir_blk + (size_t)j * mir_stride - 1;
            saved_left[j]     = *left_px;
            *left_px          = is_16bit ? ((const uint16_t*)left_neigh)[j] : (uint16_t)left_neigh[j];
        }
    }
    // 3) Redirect the luma plane dst to the mirror and run av2_build_morph_pred.
    struct macroblockd_plane* luma_pd  = &xd->plane[0];
    struct buf_2d             orig_dst = luma_pd->dst;
    luma_pd->dst.buf                   = mir_blk;
    luma_pd->dst.buf0                  = ibc_mirror_y;
    luma_pd->dst.stride                = mir_stride;
    luma_pd->dst.width                 = ibc_mirror_w;
    luma_pd->dst.height                = ibc_mirror_h;
    luma_pd->dst.crop_width            = ibc_mirror_w;
    luma_pd->dst.crop_height           = ibc_mirror_h;
    const int orig_up = xd->up_available, orig_left = xd->left_available;
    xd->up_available   = has_top;
    xd->left_available = has_left;
    av2_build_morph_pred(pcs->ppcs->av2_cm, xd, bsize, xd->mi_row, xd->mi_col);
    xd->up_available   = orig_up;
    xd->left_available = orig_left;
    // 4) Copy the morphed block to cand_bf->pred and restore the mirror region.
    for (int r = 0; r < blk_h; ++r) {
        memcpy(pred + (size_t)r * pred_stride, mir_blk + (size_t)r * mir_stride, (size_t)blk_w * sizeof(uint16_t));
        memcpy(mir_blk + (size_t)r * mir_stride, saved_blk + (size_t)r * blk_w, (size_t)blk_w * sizeof(uint16_t));
    }
    // 5) Restore the mirror border and the luma plane dst.
    if (saved_top) {
        uint16_t* top_row = mir_blk - mir_stride;
        for (int i = 0; i < valid_w; ++i) {
            top_row[i] = saved_top[i];
        }
        SVT_FREE(saved_top);
    }
    if (saved_left) {
        for (int j = 0; j < valid_h; ++j) {
            *(mir_blk + (size_t)j * mir_stride - 1) = saved_left[j];
        }
        SVT_FREE(saved_left);
    }
    SVT_FREE(saved_blk);
    luma_pd->dst = orig_dst;
}

// 8-bit version of apply_ibc_morph_pred(): the block is staged in the 8-bit recon ibc_mirror_y (the 16-bit version
// stages it in the 16-bit mirror of the recon) and morphed in cand_bf->pred
static void apply_ibc_morph_pred_lbd(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                     ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd, BLOCK_SIZE bsize,
                                     uint8_t* ibc_mirror_y, int ibc_mirror_ys, int ibc_mirror_w, int ibc_mirror_h) {
    const int          blk_w       = block_size_wide[bsize];
    const int          blk_h       = block_size_high[bsize];
    const int          mir_stride  = ibc_mirror_ys;
    const int          pred_stride = (int)cand_bf->pred->stride[0];
    const int          blk_x = (int)ctx->blk_org_x, blk_y = (int)ctx->blk_org_y;
    const int          has_top     = (xd->mi_row > xd->tile.mi_row_start);
    const int          has_left    = (xd->mi_col > xd->tile.mi_col_start);
    const int          valid_w     = (blk_x + blk_w > ibc_mirror_w) ? (ibc_mirror_w - blk_x) : blk_w;
    const int          valid_h     = (blk_y + blk_h > ibc_mirror_h) ? (ibc_mirror_h - blk_y) : blk_h;
    uint8_t*           mir_blk     = ibc_mirror_y + (size_t)blk_y * mir_stride + blk_x;
    uint8_t*           pred        = cand_bf->pred->buffer[0];
    NeighborArrayUnit* recon_neigh = ctx->recon_neigh_y;
    // 1) Copy the block prediction into the mirror (save the overwritten region).
    uint8_t* saved_blk;
    SVT_MALLOC_NO_CHECK(saved_blk, (size_t)blk_w * blk_h);
    for (int r = 0; r < blk_h; ++r) {
        memcpy(saved_blk + (size_t)r * blk_w, mir_blk + (size_t)r * mir_stride, (size_t)blk_w);
        memcpy(mir_blk + (size_t)r * mir_stride, pred + (size_t)r * pred_stride, (size_t)blk_w);
    }
    // 2) Write the committed top/left recon neighbours into the mirror border (save the originals).
    uint8_t* saved_top  = NULL;
    uint8_t* saved_left = NULL;
    if (has_top) {
        SVT_MALLOC_NO_CHECK(saved_top, (size_t)valid_w);
        uint8_t*       top_row   = mir_blk - mir_stride;
        const uint8_t* top_neigh = svt_aom_na_top_ptr(recon_neigh, blk_x);
        for (int i = 0; i < valid_w; ++i) {
            saved_top[i] = top_row[i];
            top_row[i]   = top_neigh[i];
        }
    }
    if (has_left) {
        SVT_MALLOC_NO_CHECK(saved_left, (size_t)valid_h);
        const uint8_t* left_neigh = svt_aom_na_left_ptr(recon_neigh, blk_y);
        for (int j = 0; j < valid_h; ++j) {
            uint8_t* left_px = mir_blk + (size_t)j * mir_stride - 1;
            saved_left[j]    = *left_px;
            *left_px         = left_neigh[j];
        }
    }
    // 3) Run av2_build_morph_pred_lbd on the block in the recon.
    const int orig_up = xd->up_available, orig_left = xd->left_available;
    xd->up_available   = has_top;
    xd->left_available = has_left;
    av2_build_morph_pred_lbd(
        pcs->ppcs->av2_cm, xd, bsize, xd->mi_row, xd->mi_col, mir_blk, mir_stride, ibc_mirror_w, ibc_mirror_h);
    xd->up_available   = orig_up;
    xd->left_available = orig_left;
    // 4) Copy the morphed block to the prediction and restore the recon region.
    for (int r = 0; r < blk_h; ++r) {
        memcpy(pred + (size_t)r * pred_stride, mir_blk + (size_t)r * mir_stride, (size_t)blk_w);
        memcpy(mir_blk + (size_t)r * mir_stride, saved_blk + (size_t)r * blk_w, (size_t)blk_w);
    }
    // 5) Restore the recon border.
    if (saved_top) {
        uint8_t* top_row = mir_blk - mir_stride;
        for (int i = 0; i < valid_w; ++i) {
            top_row[i] = saved_top[i];
        }
        SVT_FREE(saved_top);
    }
    if (saved_left) {
        for (int j = 0; j < valid_h; ++j) {
            *(mir_blk + (size_t)j * mir_stride - 1) = saved_left[j];
        }
        SVT_FREE(saved_left);
    }
    SVT_FREE(saved_blk);
}

static void stage_bawp_window(ModeDecisionContext* ctx, MACROBLOCKD* xd, int plane_from, int plane_to,
                              BUFFER_SET* win) {
    const MB_MODE_INFO* const mbmi     = xd->mi[0];
    const int                 is_16bit = !!ctx->hbd_md;
    for (int plane = plane_from; plane <= plane_to; ++plane) {
        if (plane && !mbmi->bawp_flag[1]) {
            continue;
        }
        struct macroblockd_plane* pd      = &xd->plane[plane];
        const int                 stride  = (int)ctx->bawp_win_stride[plane];
        uint16_t*                 origin  = ctx->bawp_win[plane] + BAWP_WIN_TOP_MARGIN * stride + BAWP_WIN_LEFT_MARGIN;
        const int                 x       = (xd->mi_col * MI_SIZE) >> pd->subsampling_x;
        const int                 y       = (xd->mi_row * MI_SIZE) >> pd->subsampling_y;
        const int                 max_ref = plane ? (BAWP_MAX_REF_NUMB >> 1) : BAWP_MAX_REF_NUMB;
        const int                 n_top   = AVMMIN(AVMMIN(pd->width, pd->dst.width - x), max_ref);
        const int                 n_left  = AVMMIN(AVMMIN(pd->height, pd->dst.height - y), max_ref);
        NeighborArrayUnit*        recon_neigh = plane == 0 ? (is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y)
            : plane == 1                                   ? (is_16bit ? ctx->cb_recon_na_16bit : ctx->recon_neigh_cb)
                                                           : (is_16bit ? ctx->cr_recon_na_16bit : ctx->recon_neigh_cr);
        if (is_16bit) {
            const uint16_t* top  = (const uint16_t*)svt_aom_na_top_ptr(recon_neigh, x);
            const uint16_t* left = (const uint16_t*)svt_aom_na_left_ptr(recon_neigh, y);
            for (int i = 0; i < n_top; ++i) {
                origin[i - stride] = top[i];
            }
            for (int j = 0; j < n_left; ++j) {
                origin[j * stride - 1] = left[j];
            }
        } else {
            const uint8_t* top  = svt_aom_na_top_ptr(recon_neigh, x);
            const uint8_t* left = svt_aom_na_left_ptr(recon_neigh, y);
            for (int i = 0; i < n_top; ++i) {
                origin[i - stride] = (uint16_t)top[i];
            }
            for (int j = 0; j < n_left; ++j) {
                origin[j * stride - 1] = (uint16_t)left[j];
            }
        }
        win->plane[plane]  = origin;
        win->stride[plane] = stride;
        pd->dst.buf        = origin;
        pd->dst.stride     = stride;
    }
}

// 8-bit version of stage_bawp_window(): the 8-bit window lives in the memory of the 16-bit one
static void stage_bawp_window_lbd(ModeDecisionContext* ctx, MACROBLOCKD* xd, int plane_from, int plane_to,
                                  BufferSetLbd* win) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    for (int plane = plane_from; plane <= plane_to; ++plane) {
        if (plane && !mbmi->bawp_flag[1]) {
            continue;
        }
        struct macroblockd_plane* pd     = &xd->plane[plane];
        const int                 stride = (int)ctx->bawp_win_stride[plane];
        uint8_t*  origin  = (uint8_t*)ctx->bawp_win[plane] + BAWP_WIN_TOP_MARGIN * stride + BAWP_WIN_LEFT_MARGIN;
        const int x       = (xd->mi_col * MI_SIZE) >> pd->subsampling_x;
        const int y       = (xd->mi_row * MI_SIZE) >> pd->subsampling_y;
        const int max_ref = plane ? (BAWP_MAX_REF_NUMB >> 1) : BAWP_MAX_REF_NUMB;
        const int n_top   = AVMMIN(AVMMIN(pd->width, pd->dst.width - x), max_ref);
        const int n_left  = AVMMIN(AVMMIN(pd->height, pd->dst.height - y), max_ref);
        NeighborArrayUnit* recon_neigh = plane == 0 ? ctx->recon_neigh_y
            : plane == 1                            ? ctx->recon_neigh_cb
                                                    : ctx->recon_neigh_cr;
        {
            const uint8_t* top  = svt_aom_na_top_ptr(recon_neigh, x);
            const uint8_t* left = svt_aom_na_left_ptr(recon_neigh, y);
            for (int i = 0; i < n_top; ++i) {
                origin[i - stride] = top[i];
            }
            for (int j = 0; j < n_left; ++j) {
                origin[j * stride - 1] = left[j];
            }
        }
        win->plane[plane]  = origin;
        win->stride[plane] = stride;
        pd->dst.buf8       = origin;
        pd->dst.stride8    = stride;
    }
}

// The values of an MD inter prediction shared by its 8-bit and 16-bit paths
typedef struct InterPuParams {
    BLOCK_SIZE bsize;
    int        plane_from;
    int        plane_to;
    bool       ibc_pred;
    bool       is_tip_pred;
    bool       ifs_runs;
    bool       bawp_stage;
} InterPuParams;

// 8-bit encodes predict at 8 bits, straight into cand_bf->pred (their TX path is 8-bit too), IntraBC from the 8-bit
// recon. The interpolation filter search runs at 8 bits too. xd holds only the frame sizes the AVM prediction reads, the
// pixels are read through the 8-bit views: no 16-bit buffer in the 8-bit MD.
static void inter_pu_prediction_lbd(ModeDecisionContext* ctx, PictureControlSet* pcs,
                                    ModeDecisionCandidateBuffer* cand_bf, const InterPuParams* pu) {
    ModeDecisionCandidate* const cand = cand_bf->cand;
    MACROBLOCKD* const           xd   = &ctx->av2x->e_mbd;
    const BufferSetLbd           dst  = {
        {cand_bf->pred->y_buffer, cand_bf->pred->u_buffer, cand_bf->pred->v_buffer},
        {cand_bf->pred->y_stride, cand_bf->pred->u_stride, cand_bf->pred->v_stride},
    };
    // The recon: the IntraBC reference, its frame size the one of dst
    PictureBufferDesc* recon = NULL;
    svt_aom_get_recon_pic(pcs, &recon, false);

    // IntraBC predicts in place in the recon: save the block area, restored after the prediction
    BufferSetLbd ibc_dst = {{NULL, NULL, NULL}, {0, 0, 0}};
    uint8_t      ibc_save[MAX_MB_PLANE][64 * 64];
    for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
        struct macroblockd_plane* pd = &xd->plane[plane];
        const int                 w  = (int)recon->width >> pd->subsampling_x;
        const int                 h  = (int)recon->height >> pd->subsampling_y;
        aim_xd_dst8_to_cand_pred(xd, cand_bf, plane);
        pd->dst.width  = w;
        pd->dst.height = h;
        if (pu->ibc_pred) {
            uint8_t* const buf    = recon->buffer[plane];
            const int      stride = recon->stride[plane];
            const int      pos_x  = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
            const int      pos_y  = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
            uint8_t* const blk    = buf + (size_t)pos_y * stride + pos_x;
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(ibc_save[plane] + (size_t)r * pd->width, blk + (size_t)r * stride, pd->width);
            }
            ibc_dst.plane[plane]  = blk;
            ibc_dst.stride[plane] = stride;
            // The prediction is written through the 8-bit view, in place in the recon
            pd->dst.buf0           = NULL;
            pd->dst.buf            = NULL;
            pd->dst.stride         = 0;
            pd->dst.crop_width     = w;
            pd->dst.crop_height    = h;
            pd->pre[0].buf0        = NULL;
            pd->pre[0].buf         = NULL;
            pd->pre[0].stride      = 0;
            pd->pre[0].width       = w;
            pd->pre[0].height      = h;
            pd->pre[0].crop_width  = w;
            pd->pre[0].crop_height = h;

            pd->dst.buf8       = blk;
            pd->dst.stride8    = stride;
            pd->pre[0].buf8    = buf;
            pd->pre[0].stride8 = stride;
        }
    }

    // The references (IntraBC: the recon, above)
    for (int ref = 0; ref < (pu->ibc_pred ? 0 : 1 + (pu->is_tip_pred || has_second_ref(xd->mi[0]))); ++ref) {
        const PictureBufferDesc* ref_pic = pu->is_tip_pred
            ? svt_aom_get_tip_ref_pic8_buffer(pcs->ppcs->av2_cm->tip_ref.ref_frame_buffer[ref])
            : svt_aom_get_ref_pic8_buffer(pcs, cand->block_mi.ref_frame[ref]);
        // The 8-bit views, of the 3 planes: the chroma refinement reads the luma one
        for (int plane = AVM_PLANE_Y; plane <= AVM_PLANE_V; ++plane) {
            xd->plane[plane].pre[ref].buf8    = ref_pic->buffer[plane];
            xd->plane[plane].pre[ref].stride8 = ref_pic->stride[plane];
        }
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            struct macroblockd_plane* pd = &xd->plane[plane];
            if (pu->is_tip_pred) {
                const TIP* const          tip_ref = &pcs->ppcs->av2_cm->tip_ref;
                const YV12_BUFFER_CONFIG* tip_buf = &tip_ref->ref_frame_buffer[ref]->buf;
                const int                 is_uv   = plane > 0;

                pd->pre[ref].buf0        = NULL;
                pd->pre[ref].buf         = NULL;
                pd->pre[ref].stride      = 0;
                pd->pre[ref].width       = tip_buf->widths[is_uv];
                pd->pre[ref].height      = tip_buf->heights[is_uv];
                pd->pre[ref].crop_width  = tip_buf->crop_widths[is_uv];
                pd->pre[ref].crop_height = tip_buf->crop_heights[is_uv];
            } else {
                pd->pre[ref].buf0   = NULL;
                pd->pre[ref].buf    = NULL;
                pd->pre[ref].stride = 0;
                pd->pre[ref].width  = (int)ref_pic->width >> pd->subsampling_x;
                pd->pre[ref].height = (int)ref_pic->height >> pd->subsampling_y;
            }
        }
    }

    BufferSetLbd bawp_dst = dst;
    if (pu->bawp_stage) {
        stage_bawp_window_lbd(ctx, xd, pu->plane_from, pu->plane_to, &bawp_dst);
    }
    const BufferSetLbd* pred_dst = pu->ibc_pred ? &ibc_dst : pu->bawp_stage ? &bawp_dst : &dst;

    if (is_interintra_pred(xd->mi[0])) {
        svt_av2_copy_interintra_neighbors_lbd(ctx, pcs->ppcs->av2_cm, xd);
    }

    // Interpolation filter search (AVM). Runs at the IFS MD stage on switchable frames.
    if (pu->ifs_runs) {
        MACROBLOCK*         x = ctx->av2x;
        HandleInterModeArgs ifs_args;
        ifs_args.interp_filter_stats_idx = 0;
        int64_t ifs_rd                   = INT64_MAX;
        int     ifs_switchable_rate      = 0;
        int     ifs_skip_build_pred      = 0;
        av2_interpolation_filter_search_lbd(x,
                                            pcs->ppcs->av2_cm,
                                            pu->bsize,
                                            pred_dst,
                                            pred_dst,
                                            &ifs_rd,
                                            &ifs_switchable_rate,
                                            &ifs_skip_build_pred,
                                            &ifs_args,
                                            INT64_MAX);
        const InterpFilter ifs_best = xd->mi[0]->interp_fltr;
        cand->mbmi.interp_fltr      = ifs_best;
        cand_bf->fast_luma_rate += ifs_switchable_rate;
    }

    av2_enc_build_inter_predictor_lbd(
        pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);

    if (pu->bawp_stage) {
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            if (bawp_dst.plane[plane] == dst.plane[plane]) {
                continue;
            }
            const struct macroblockd_plane* pd = &xd->plane[plane];
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(dst.plane[plane] + (size_t)r * dst.stride[plane],
                           bawp_dst.plane[plane] + (size_t)r * bawp_dst.stride[plane],
                           (size_t)pd->width);
            }
            aim_xd_dst8_to_cand_pred(xd, cand_bf, plane);
        }
    }

    if (pu->ibc_pred) {
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            const struct macroblockd_plane* pd = &xd->plane[plane];
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(dst.plane[plane] + (size_t)r * dst.stride[plane],
                           ibc_dst.plane[plane] + (size_t)r * ibc_dst.stride[plane],
                           (size_t)pd->width);
                svt_memcpy(ibc_dst.plane[plane] + (size_t)r * ibc_dst.stride[plane],
                           ibc_save[plane] + (size_t)r * pd->width,
                           (size_t)pd->width);
            }
            aim_xd_dst8_to_cand_pred(xd, cand_bf, plane);
        }
    }

    // Morph pred done outside the predictor build because it needs the neighbour recon in temporary buffers (as CfL)
    if (pu->ibc_pred && xd->mi[0]->morph_pred && ctx->recon_neigh_y) {
        apply_ibc_morph_pred_lbd(
            pcs, ctx, cand_bf, xd, pu->bsize, recon->y_buffer, recon->y_stride, recon->width, recon->height);
    }
}

// 10-bit encodes predict at 16 bits, straight into cand_bf->pred, IntraBC from the 16-bit recon. xd holds the 16-bit
// references (or the recon for IntraBC) and the 16-bit destination.
static void inter_pu_prediction_hbd(ModeDecisionContext* ctx, PictureControlSet* pcs,
                                    ModeDecisionCandidateBuffer* cand_bf, const InterPuParams* pu) {
    ModeDecisionCandidate* const cand = cand_bf->cand;
    MACROBLOCKD* const           xd   = &ctx->av2x->e_mbd;
    const BUFFER_SET             dst  = {
        {(uint16_t*)cand_bf->pred->y_buffer, (uint16_t*)cand_bf->pred->u_buffer, (uint16_t*)cand_bf->pred->v_buffer},
        {cand_bf->pred->y_stride, cand_bf->pred->u_stride, cand_bf->pred->v_stride},
    };
    // The recon: the IntraBC reference, its frame size the one of dst
    PictureBufferDesc* recon = NULL;
    svt_aom_get_recon_pic(pcs, &recon, true);

    // IntraBC predicts in place in the recon: save the block area, restored after the prediction
    BUFFER_SET ibc_dst = {{NULL, NULL, NULL}, {0, 0, 0}};
    uint16_t   ibc_save[MAX_MB_PLANE][64 * 64];
    for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
        struct macroblockd_plane* pd = &xd->plane[plane];
        const int                 w  = (int)recon->width >> pd->subsampling_x;
        const int                 h  = (int)recon->height >> pd->subsampling_y;
        aim_xd_dst16_to_cand_pred(xd, cand_bf, plane);
        pd->dst.width  = w;
        pd->dst.height = h;
        if (pu->ibc_pred) {
            uint16_t* const buf    = (uint16_t*)recon->buffer[plane];
            const int       stride = recon->stride[plane];
            const int       pos_x  = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
            const int       pos_y  = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
            uint16_t* const blk    = buf + (size_t)pos_y * stride + pos_x;
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(
                    ibc_save[plane] + (size_t)r * pd->width, blk + (size_t)r * stride, pd->width * sizeof(uint16_t));
            }
            ibc_dst.plane[plane]  = blk;
            ibc_dst.stride[plane] = stride;
            // The prediction is written through xd, in place in the recon
            pd->dst.buf0           = buf;
            pd->dst.buf            = blk;
            pd->dst.stride         = stride;
            pd->dst.crop_width     = w;
            pd->dst.crop_height    = h;
            pd->pre[0].buf0        = buf;
            pd->pre[0].buf         = buf;
            pd->pre[0].stride      = stride;
            pd->pre[0].width       = w;
            pd->pre[0].height      = h;
            pd->pre[0].crop_width  = w;
            pd->pre[0].crop_height = h;
        }
    }

    // The references (IntraBC: the recon, above)
    for (int ref = 0; ref < (pu->ibc_pred ? 0 : 1 + (pu->is_tip_pred || has_second_ref(xd->mi[0]))); ++ref) {
        const PictureBufferDesc* ref_pic = pu->is_tip_pred
            ? NULL
            : svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[ref]);
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            struct macroblockd_plane* pd = &xd->plane[plane];
            if (pu->is_tip_pred) {
                const TIP* const          tip_ref = &pcs->ppcs->av2_cm->tip_ref;
                const YV12_BUFFER_CONFIG* tip_buf = &tip_ref->ref_frame_buffer[ref]->buf;
                const int                 is_uv   = plane > 0;

                pd->pre[ref].buf0        = tip_buf->buffers[plane];
                pd->pre[ref].buf         = tip_buf->buffers[plane];
                pd->pre[ref].stride      = tip_buf->strides[is_uv];
                pd->pre[ref].width       = tip_buf->widths[is_uv];
                pd->pre[ref].height      = tip_buf->heights[is_uv];
                pd->pre[ref].crop_width  = tip_buf->crop_widths[is_uv];
                pd->pre[ref].crop_height = tip_buf->crop_heights[is_uv];
            } else {
                pd->pre[ref].buf0   = (uint16_t*)ref_pic->buffer[plane];
                pd->pre[ref].buf    = (uint16_t*)ref_pic->buffer[plane];
                pd->pre[ref].stride = (int)ref_pic->stride[plane];
                pd->pre[ref].width  = (int)ref_pic->width >> pd->subsampling_x;
                pd->pre[ref].height = (int)ref_pic->height >> pd->subsampling_y;
            }
        }
    }

    BUFFER_SET bawp_dst = dst;
    if (pu->bawp_stage) {
        stage_bawp_window(ctx, xd, pu->plane_from, pu->plane_to, &bawp_dst);
    }
    const BUFFER_SET* pred_dst = pu->ibc_pred ? &ibc_dst : pu->bawp_stage ? &bawp_dst : &dst;

    if (is_interintra_pred(xd->mi[0])) {
        svt_av2_copy_interintra_neighbors(ctx, pcs->ppcs->av2_cm, xd);
    }

    // Interpolation filter search (AVM). Runs at the IFS MD stage on switchable frames.
    if (pu->ifs_runs) {
        MACROBLOCK* x = ctx->av2x;
        // tmp_dst == orig_dst == the 16-bit pred buffer: the search's ping-pong
        // scratch is throwaway because the final prediction is rebuilt below.
        HandleInterModeArgs ifs_args;
        ifs_args.interp_filter_stats_idx = 0;
        int64_t ifs_rd                   = INT64_MAX;
        int     ifs_switchable_rate      = 0;
        int     ifs_skip_build_pred      = 0;
        av2_interpolation_filter_search(x,
                                        pcs->ppcs->av2_cm,
                                        pu->bsize,
                                        pred_dst,
                                        pred_dst,
                                        &ifs_rd,
                                        &ifs_switchable_rate,
                                        &ifs_skip_build_pred,
                                        &ifs_args,
                                        INT64_MAX);
        const InterpFilter ifs_best = xd->mi[0]->interp_fltr;
        cand->mbmi.interp_fltr      = ifs_best;
        cand_bf->fast_luma_rate += ifs_switchable_rate;
    }

    av2_enc_build_inter_predictor(
        pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);

    if (pu->bawp_stage) {
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            if (bawp_dst.plane[plane] == dst.plane[plane]) {
                continue;
            }
            const struct macroblockd_plane* pd = &xd->plane[plane];
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(dst.plane[plane] + (size_t)r * dst.stride[plane],
                           bawp_dst.plane[plane] + (size_t)r * bawp_dst.stride[plane],
                           (size_t)pd->width * sizeof(uint16_t));
            }
            aim_xd_dst16_to_cand_pred(xd, cand_bf, plane);
        }
    }

    if (pu->ibc_pred) {
        for (int plane = pu->plane_from; plane <= pu->plane_to; ++plane) {
            const struct macroblockd_plane* pd = &xd->plane[plane];
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(dst.plane[plane] + (size_t)r * dst.stride[plane],
                           ibc_dst.plane[plane] + (size_t)r * ibc_dst.stride[plane],
                           (size_t)pd->width * sizeof(uint16_t));
                svt_memcpy(ibc_dst.plane[plane] + (size_t)r * ibc_dst.stride[plane],
                           ibc_save[plane] + (size_t)r * pd->width,
                           (size_t)pd->width * sizeof(uint16_t));
            }
            aim_xd_dst16_to_cand_pred(xd, cand_bf, plane);
        }
    }

    // Morph pred done outside the predictor build because it needs the neighbour recon in temporary buffers (as CfL)
    if (pu->ibc_pred && xd->mi[0]->morph_pred && ctx->luma_recon_na_16bit) {
        apply_ibc_morph_pred(
            pcs, ctx, cand_bf, xd, pu->bsize, (uint16_t*)recon->y_buffer, recon->y_stride, recon->width, recon->height);
    }
}

SvtErrorType svt_aom_inter_pu_prediction_av2(uint8_t hbd_md, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                             ModeDecisionCandidateBuffer* cand_bf) {
    ModeDecisionCandidate* const cand = cand_bf->cand;
    MACROBLOCKD* const           xd   = &ctx->av2x->e_mbd;
    xd->svt_skip_opfl                 = ctx->mds_skip_opfl;
    xd->svt_opfl_skipped              = 0;
    if (!ctx->uv_inter_comp_only) {
        copy_cand_to_xd(cand_bf, xd);
    }
    assert(IMPLIES(ctx->uv_inter_comp_only,
                   xd->mi[0]->mv[0].as_int == cand->mbmi.mv[0].as_int &&
                       xd->mi[0]->ref_frame[0] == cand->mbmi.ref_frame[0] &&
                       xd->mi[0]->bawp_flag[0] == cand->mbmi.bawp_flag[0]));

    const bool          ibc_pred    = cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART];
    const bool          is_tip_pred = is_tip_ref_frame(cand->mbmi.ref_frame[0]);
    const InterPuParams pu          = {
        .bsize       = xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART],
        .plane_from  = ctx->uv_inter_comp_only ? 1 : 0,
        .plane_to    = ctx->mds_do_chroma && xd->is_chroma_ref ? 2 : 0,
        .ibc_pred    = ibc_pred,
        .is_tip_pred = is_tip_pred,
        .ifs_runs    = ctx->mds_do_ifs && pcs->ppcs->av2_cm->features.interp_filter == SWITCHABLE &&
            av2_is_interp_needed(pcs->ppcs->av2_cm, xd) && !ibc_pred,
        .bawp_stage = xd->mi[0]->bawp_flag[0] > 0 && !ibc_pred && !is_tip_pred,
    };
    // The only chroma-only inter prediction (uv_inter_comp_only) is the BAWP chroma search, never an IntraBC block
    assert(!pu.ibc_pred || pu.plane_from == AVM_PLANE_Y);
    if (hbd_md) {
        inter_pu_prediction_hbd(ctx, pcs, cand_bf, &pu);
    } else {
        // 10-bit encodes always use the 16-bit MD
        assert(ctx->encoder_bit_depth == SVT_EIGHT_BIT);
        inter_pu_prediction_lbd(ctx, pcs, cand_bf, &pu);
    }
    cand->mbmi.bawp_flag[0] = xd->mi[0]->bawp_flag[0];
    cand->mbmi.bawp_flag[1] = xd->mi[0]->bawp_flag[1];
    // A chroma-only prediction keeps the luma prediction, and so its flag
    if (!ctx->uv_inter_comp_only) {
        cand_bf->pred_without_opfl = xd->svt_opfl_skipped != 0;
    }
    xd->svt_skip_opfl = 0;
    return SVT_ErrorNone;
}
