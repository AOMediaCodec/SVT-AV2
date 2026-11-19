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

// NULL unless rf is a single (non-TIP) inter reference
PictureBufferDesc* svt_aom_get_ref_pic_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf) {
    if (rf < 0 || rf >= INTER_REFS_PER_FRAME) {
        return NULL;
    }
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[rf]->object_ptr))->reference_picture;
}

PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf) {
    if (rf < 0 || rf >= INTER_REFS_PER_FRAME) {
        return NULL;
    }
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[rf]->object_ptr))->reference_picture16b;
}

// The 8-bit reference picture of a TIP reference: the ReferenceObject whose avm_ref_buf is ref_buf
PictureBufferDesc* svt_aom_get_tip_ref_pic8_buffer(const RefCntBuffer* ref_buf) {
    const ReferenceObject* ref_obj = (const ReferenceObject*)((const uint8_t*)ref_buf -
                                                              offsetof(ReferenceObject, avm_ref_buf));
    return ref_obj->reference_picture;
}

PictureBufferDesc* svt_aom_get_ref_pic8_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf) {
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[rf]->object_ptr))->reference_picture;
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

// The SIMD kernels of the 8-bit SAD and subtraction stop at 128 columns: 256-wide blocks take them on two halves (the
// same sums and differences as a single call)
static uint32_t cmp_sad8(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, uint32_t h, uint32_t w) {
    if (w <= 128) {
        return svt_nxm_sad_kernel(a, a_stride, b, b_stride, h, w);
    }
    return svt_nxm_sad_kernel(a, a_stride, b, b_stride, h, w / 2) +
        svt_nxm_sad_kernel(a + w / 2, a_stride, b + w / 2, b_stride, h, w / 2);
}

static void cmp_subtract8(uint32_t h, uint32_t w, int16_t* diff, int diff_stride, const uint8_t* src, int src_stride,
                          const uint8_t* pred, int pred_stride) {
    if (w <= 128) {
        svt_aom_subtract_block(h, w, diff, diff_stride, src, src_stride, pred, pred_stride);
        return;
    }
    svt_aom_subtract_block(h, w / 2, diff, diff_stride, src, src_stride, pred, pred_stride);
    svt_aom_subtract_block(h, w / 2, diff + w / 2, diff_stride, src + w / 2, src_stride, pred + w / 2, pred_stride);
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
    PictureBufferDesc*       ref_pic_0 = svt_aom_get_ref_pic_buffer(pcs, cand->mbmi.ref_frame[0]);
    PictureBufferDesc*       ref_pic_1 = svt_aom_get_ref_pic_buffer(pcs, cand->mbmi.ref_frame[1]);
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
    const uint32_t pred0_to_pred1_dist = cmp_sad8(pred0, bwidth, pred1, bwidth, bheight, bwidth);
    if (pred0_to_pred1_dist < (bheight * bwidth * ctx->inter_comp_ctrls.pred0_to_pred1_mult)) {
        return true;
    }

    const uint8_t* const src_buf = src_pic->y_buffer + ctx->blk_org_x + (size_t)ctx->blk_org_y * src_pic->y_stride;
    cmp_subtract8(bheight, bwidth, x->comp_rd_buffer.residual1, bwidth, src_buf, src_pic->y_stride, pred1, bwidth);
    cmp_subtract8(bheight, bwidth, x->comp_rd_buffer.diff10, bwidth, pred1, bwidth, pred0, bwidth);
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
    ctx->cmp_search_8bit = ctx->inter_comp_ctrls.use_8bit_search && xd->bd == SVT_EIGHT_BIT;
    if (ctx->cmp_search_8bit) {
        return calc_pred_masked_compound_8bit(pcs, ctx, cand);
    }

    PictureBufferDesc* ref_pic_0 = svt_aom_get_ref_pic16b_buffer(pcs, cand->mbmi.ref_frame[0]);
    PictureBufferDesc* ref_pic_1 = svt_aom_get_ref_pic16b_buffer(pcs, cand->mbmi.ref_frame[1]);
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

// SVT: MD stage 3 TIP-mode predictions without MV delta copy the TIP frame. The TIP frame is built per picture with
// the inputs such a prediction uses (projected MVs, refinemv, OPFL, filter, weights); a check build over the probe
// streams (rmv-tip-check) found every one of them equal to the TIP frame at the block position, luma and chroma. The
// copy is limited to that class: MD stage 3 (optical flow on), TIP mode, mi->mv[0] == 0 and no TIP global motion (MD
// adds the block MV to the projected MVs, the frame build adds the global motion), the TIP frame filter, no filter
// search, no refinemv counting, the block (and its chroma) inside the visible frame, and not the encode-pass rebuild,
// which needs the refined MVs of the prediction for the TMVP list. Nothing after an MDS3 TIP prediction reads the
// other outputs of the build (xd->mv_refined, refinemv_subinfo, opfl_vxy_bufs: read by the chroma of the same build,
// copied too, and by the rebuild); xd->svt_opfl_skipped stays 0 (OPFL is on at MDS3), the TIP unit memo is only
// skipped (its entries stay valid).
// Build with -DRMV_TIP_FRAME_VERIFY=1 to also predict every copied block and abort on a different sample.
#ifndef RMV_TIP_FRAME_VERIFY
#define RMV_TIP_FRAME_VERIFY 0
#endif

// Plane p of the TIP frame at (x, y), w x h, into the prediction (8-bit or 16-bit samples)
static void tip_frame_copy_plane(const YV12_BUFFER_CONFIG* tip, int lbd_tip, int p, int x, int y, int w, int h,
                                 uint8_t* dst, int dst_stride, int hbd_md) {
    const int stride = tip->strides[p > 0];
    for (int r = 0; r < h; r++) {
        if (lbd_tip) {
            const uint8_t* const s = tip->buffers8[p] + (size_t)(y + r) * stride + x;
            if (hbd_md) {
                for (int c = 0; c < w; c++) {
                    ((uint16_t*)dst)[(size_t)r * dst_stride + c] = s[c];
                }
            } else {
                svt_memcpy(dst + (size_t)r * dst_stride, s, w);
            }
        } else {
            assert(hbd_md);
            svt_memcpy((uint16_t*)dst + (size_t)r * dst_stride,
                       tip->buffers[p] + (size_t)(y + r) * stride + x,
                       w * sizeof(uint16_t));
        }
    }
}

// The rows of a strip of the 8-bit shift widened to a 16-bit MD prediction
#define TIP_MD0_STRIP_ROWS 16

// Luma of the TIP frame at (x, y) + (sub_x, sub_y) / 16, bw x bh, through the kernels of filter, into the prediction
static void tip_frame_shift(const YV12_BUFFER_CONFIG* tip, int lbd_tip, int bd, InterpFilter filter, int x, int y,
                            int sub_x, int sub_y, int bw, int bh, PictureBufferDesc* pred, int hbd_md) {
    const InterpFilterParams* filters[2] = {av2_get_interp_filter_params_with_block_size(filter, bw),
                                            av2_get_interp_filter_params_with_block_size(filter, bh)};
    ConvolveParams            conv       = get_conv_params_no_round(0, AVM_PLANE_Y, NULL, 0, 0, bd);
    const int                 stride     = tip->strides[0];
    if (!lbd_tip) {
        av2_highbd_convolve_2d_facade(tip->buffers[0] + (size_t)y * stride + x,
                                      stride,
                                      (uint16_t*)pred->buffer[0],
                                      pred->stride[0],
                                      bw,
                                      bh,
                                      filters,
                                      sub_x,
                                      SUBPEL_SHIFTS,
                                      sub_y,
                                      SUBPEL_SHIFTS,
                                      0,
                                      &conv,
                                      bd,
                                      0);
    } else if (!hbd_md) {
        av2_convolve_2d_facade_lbd(tip->buffers8[0] + (size_t)y * stride + x,
                                   stride,
                                   pred->buffer[0],
                                   pred->stride[0],
                                   bw,
                                   bh,
                                   filters,
                                   sub_x,
                                   sub_y,
                                   &conv);
    } else {
        // 16-bit MD of an 8-bit encode: the 8-bit kernels by strips of rows, widened
        uint8_t strip[TIP_MD0_STRIP_ROWS * MAX_SB_SIZE];
        for (int r = 0; r < bh; r += TIP_MD0_STRIP_ROWS) {
            const int rows = AVMMIN(TIP_MD0_STRIP_ROWS, bh - r);
            av2_convolve_2d_facade_lbd(tip->buffers8[0] + (size_t)(y + r) * stride + x,
                                       stride,
                                       strip,
                                       bw,
                                       bw,
                                       rows,
                                       filters,
                                       sub_x,
                                       sub_y,
                                       &conv);
            for (int i = 0; i < rows; i++) {
                uint16_t* const dst = (uint16_t*)pred->buffer[0] + (size_t)(r + i) * pred->stride[0];
                for (int c = 0; c < bw; c++) {
                    dst[c] = strip[i * bw + c];
                }
            }
        }
    }
}

// The largest block side of the MD stage 0 TIP frame shift near a frame edge (the local copy is on the stack)
#define TIP_EDGE_MAX 128

// Luma of the TIP frame at (x0, y0), w x h, at coordinates clamped to the visible frame, into dst (dst_stride samples
// per row, 16-bit samples when hbd_dst, else 8-bit)
static void tip_frame_clamped_read(const YV12_BUFFER_CONFIG* tip, int lbd_tip, int x0, int y0, int w, int h, void* dst,
                                   int dst_stride, int hbd_dst) {
    const int stride = tip->strides[0];
    const int cw     = tip->crop_widths[0];
    const int ch     = tip->crop_heights[0];
    for (int r = 0; r < h; r++) {
        const size_t row = (size_t)AVMMIN(AVMMAX(y0 + r, 0), ch - 1) * stride;
        for (int c = 0; c < w; c++) {
            const int    xx = AVMMIN(AVMMAX(x0 + c, 0), cw - 1);
            const int    v  = lbd_tip ? tip->buffers8[0][row + xx] : tip->buffers[0][row + xx];
            const size_t o  = (size_t)r * dst_stride + c;
            if (hbd_dst) {
                ((uint16_t*)dst)[o] = (uint16_t)v;
            } else {
                ((uint8_t*)dst)[o] = (uint8_t)v;
            }
        }
    }
}

// Copies the TIP frame into the prediction of the candidate when the prediction is of the class above (true), else
// leaves it to the build (false). MD stage 3 (TipCtrls::md_tip_frame_copy): the samples of the build. MD stage 0
// (TipCtrls::md0_tip_frame_copy): luma only; the build there skips optical flow, the TIP frame has it. Without MV delta
// the copy is the samples of the build with optical flow, so the later stages keep it (no new prediction at MDS2, the
// first stage with optical flow at M5); with an MV delta it is flagged approximate (ctx->tip_md0_approx,
// cand_bf->pred_without_opfl) and that stage predicts the block again. The TIP unit memo is not used, so it never holds
// a copy. A TIP prediction adds its MV
// delta (mi->mv[0], 1/8 pel) to the projected MVs of both references, so where the projected motion is smooth it is the
// TIP frame shifted by the delta: MD stage 0 level 2 takes that shifted TIP frame (a copy at whole-pel deltas, else
// the TIP frame filter). Near a frame edge MD stage 0 reads the TIP frame at coordinates clamped to the visible frame
// (flagged approximate, also without delta); MD stage 3 copies only blocks inside the visible frame.
static bool tip_frame_copy(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                           MACROBLOCKD* xd, const InterPuParams* pu) {
    const MB_MODE_INFO* const mi  = xd->mi[0];
    const AV2_COMMON* const   cm  = pcs->ppcs->av2_cm;
    const TipCtrls* const     tc  = &pcs->scs->tip_ctrls;
    const bool                md0 = ctx->md_stage == MD_STAGE_0;
    // MD stage 3: TIP levels 4+, MD stage 0: TIP levels 5+
    if (md0 ? !tc->md0_tip_frame_copy || pu->plane_to != AVM_PLANE_Y
            : !tc->md_tip_frame_copy || ctx->md_stage != MD_STAGE_3 || ctx->mds_skip_opfl || xd->svt_skip_opfl ||
                mi->mv[0].as_int) {
        return false;
    }
    if (!pu->is_tip_pred || pu->plane_from != AVM_PLANE_Y || pu->ifs_runs || pu->bawp_stage || pu->ibc_pred ||
        ctx->tmvp_rebuild || ctx->uv_inter_comp_only || xd->svt_refinemv_cnt || cm->tip_global_motion.as_int ||
        mi->interp_fltr != cm->tip_interp_filter || is_interintra_pred(mi) || !cm->tip_ref.tip_frame) {
        return false;
    }
    const YV12_BUFFER_CONFIG* const tip     = &cm->tip_ref.tip_frame->buf;
    const int                       lbd_tip = cm->seq_params.bit_depth == AVM_BITS_8;
    if (lbd_tip ? !tip->buffers8[0] : (!tip->buffers[0] || !ctx->hbd_md)) {
        return false;
    }
    const BLOCK_SIZE bsize = mi->sb_type[PLANE_TYPE_Y];
    const int        bw    = block_size_wide[bsize];
    const int        bh    = block_size_high[bsize];
    // The (shifted) block: whole-pel position and 1/16-pel fraction (the unit of the kernels) of the origin + delta
    const MV   mv    = mi->mv[0].as_mv;
    const int  sub_x = (2 * mv.col) & SUBPEL_MASK;
    const int  sub_y = (2 * mv.row) & SUBPEL_MASK;
    const int  x     = (int)ctx->blk_org_x + (2 * mv.col - sub_x) / SUBPEL_SHIFTS;
    const int  y     = (int)ctx->blk_org_y + (2 * mv.row - sub_y) / SUBPEL_SHIFTS;
    const bool whole = !sub_x && !sub_y;
    // The filter support of a fractional direction: SUBPEL_TAPS / 2 - 1 samples before, SUBPEL_TAPS / 2 after
    const int  bx      = sub_x ? SUBPEL_TAPS / 2 - 1 : 0;
    const int  by      = sub_y ? SUBPEL_TAPS / 2 - 1 : 0;
    const bool outside = x - bx < 0 || y - by < 0 || x + bw + (sub_x ? SUBPEL_TAPS / 2 : 0) > tip->crop_widths[0] ||
        y + bh + (sub_y ? SUBPEL_TAPS / 2 : 0) > tip->crop_heights[0];
    // Near a frame edge only the MD stage 0 approximation, and the shift with the filter only up to 128x128 blocks
    if ((outside && (!md0 || (!whole && (bw > TIP_EDGE_MAX || bh > TIP_EDGE_MAX)))) ||
        (mi->mv[0].as_int && tc->md0_tip_frame_copy < 2)) {
        return false;
    }
    if (outside) {
        // MD stage 0 near a frame edge: the TIP frame read at coordinates clamped to the visible frame (its border
        // repeated, as in the padded references)
        PictureBufferDesc* const pred = cand_bf->pred;
        if (whole) {
            tip_frame_clamped_read(tip, lbd_tip, x, y, bw, bh, pred->buffer[0], pred->stride[0], ctx->hbd_md);
        } else {
            DECLARE_ALIGNED(32, uint16_t, edge_buf[(TIP_EDGE_MAX + SUBPEL_TAPS) * (TIP_EDGE_MAX + SUBPEL_TAPS) + 64]);
            const int ew = bx + bw + (sub_x ? SUBPEL_TAPS / 2 : 0);
            const int eh = by + bh + (sub_y ? SUBPEL_TAPS / 2 : 0);
            tip_frame_clamped_read(tip, lbd_tip, x - bx, y - by, ew, eh, edge_buf, ew, !lbd_tip);
            // A local picture whose origin is the shifted block
            YV12_BUFFER_CONFIG edge = *tip;
            if (lbd_tip) {
                edge.buffers8[0] = (uint8_t*)edge_buf + by * ew + bx;
            } else {
                edge.buffers[0] = edge_buf + by * ew + bx;
            }
            edge.strides[0] = ew;
            tip_frame_shift(&edge,
                            lbd_tip,
                            cm->seq_params.bit_depth,
                            cm->tip_interp_filter,
                            0,
                            0,
                            sub_x,
                            sub_y,
                            bw,
                            bh,
                            pred,
                            ctx->hbd_md);
        }
        ctx->tip_md0_approx = true;
        return true;
    }
    if (!whole) {
        tip_frame_shift(tip,
                        lbd_tip,
                        cm->seq_params.bit_depth,
                        cm->tip_interp_filter,
                        x,
                        y,
                        sub_x,
                        sub_y,
                        bw,
                        bh,
                        cand_bf->pred,
                        ctx->hbd_md);
        ctx->tip_md0_approx = true;
        return true;
    }
    const int with_chroma = pu->plane_to == AVM_PLANE_V;
    int       cx = 0, cy = 0, cw = 0, ch = 0;
    if (with_chroma) {
        const CHROMA_REF_INFO* const cri = &mi->chroma_ref_info;
        cx = (cri->mi_col_chroma_base << MI_SIZE_LOG2) >> xd->plane[AVM_PLANE_U].subsampling_x;
        cy = (cri->mi_row_chroma_base << MI_SIZE_LOG2) >> xd->plane[AVM_PLANE_U].subsampling_y;
        cw = xd->plane[AVM_PLANE_U].width;
        ch = xd->plane[AVM_PLANE_U].height;
        if (cx + cw > tip->crop_widths[1] || cy + ch > tip->crop_heights[1]) {
            return false;
        }
    }
    PictureBufferDesc* const pred = cand_bf->pred;
    tip_frame_copy_plane(tip, lbd_tip, AVM_PLANE_Y, x, y, bw, bh, pred->buffer[0], pred->stride[0], ctx->hbd_md);
    if (with_chroma) {
        tip_frame_copy_plane(tip, lbd_tip, AVM_PLANE_U, cx, cy, cw, ch, pred->buffer[1], pred->stride[1], ctx->hbd_md);
        tip_frame_copy_plane(tip, lbd_tip, AVM_PLANE_V, cx, cy, cw, ch, pred->buffer[2], pred->stride[2], ctx->hbd_md);
    }
    ctx->tip_md0_approx = md0 && mi->mv[0].as_int;
    return true;
}

#if RMV_TIP_FRAME_VERIFY
// Keeps the copied planes of the prediction (save = 1) or compares them with the new build and aborts on a
// difference (save = 0)
static void tip_frame_verify(const ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd, const InterPuParams* pu,
                             int hbd_md, uint8_t* keep, int save) {
    const int bps = hbd_md ? 2 : 1;
    size_t    off = 0;
    for (int p = AVM_PLANE_Y; p <= pu->plane_to; p++) {
        const int      w   = p ? xd->plane[p].width : block_size_wide[xd->mi[0]->sb_type[PLANE_TYPE_Y]];
        const int      h   = p ? xd->plane[p].height : block_size_high[xd->mi[0]->sb_type[PLANE_TYPE_Y]];
        const uint8_t* buf = cand_bf->pred->buffer[p];
        const int      st  = cand_bf->pred->stride[p];
        for (int r = 0; r < h; r++) {
            uint8_t* const       k = keep + off;
            const uint8_t* const b = buf + (size_t)r * st * bps;
            if (save) {
                memcpy(k, b, (size_t)w * bps);
            } else if (memcmp(k, b, (size_t)w * bps)) {
                fprintf(stderr, "RMV_TIP_FRAME_VERIFY: TIP frame copy differs from the prediction (plane %d)\n", p);
                abort();
            }
            off += (size_t)w * bps;
        }
    }
}
#endif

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
            : svt_aom_get_ref_pic8_buffer(pcs, cand->mbmi.ref_frame[ref]);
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

    if (!tip_frame_copy(pcs, ctx, cand_bf, xd, pu)) {
        av2_enc_build_inter_predictor_lbd(
            pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);
    }
#if RMV_TIP_FRAME_VERIFY
    else if (ctx->md_stage != MD_STAGE_0) {
        uint8_t* const keep = (uint8_t*)malloc((size_t)MAX_SB_SQUARE * 3 * sizeof(uint16_t));
        tip_frame_verify(cand_bf, xd, pu, ctx->hbd_md, keep, 1);
        av2_enc_build_inter_predictor_lbd(
            pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);
        tip_frame_verify(cand_bf, xd, pu, ctx->hbd_md, keep, 0);
        free(keep);
    }
#endif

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
            : svt_aom_get_ref_pic16b_buffer(pcs, cand->mbmi.ref_frame[ref]);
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

    if (!tip_frame_copy(pcs, ctx, cand_bf, xd, pu)) {
        av2_enc_build_inter_predictor(
            pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);
    }
#if RMV_TIP_FRAME_VERIFY
    else if (ctx->md_stage != MD_STAGE_0) {
        uint8_t* const keep = (uint8_t*)malloc((size_t)MAX_SB_SQUARE * 3 * sizeof(uint16_t));
        tip_frame_verify(cand_bf, xd, pu, ctx->hbd_md, keep, 1);
        av2_enc_build_inter_predictor(
            pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, pu->bsize, pu->plane_from, pu->plane_to);
        tip_frame_verify(cand_bf, xd, pu, ctx->hbd_md, keep, 0);
        free(keep);
    }
#endif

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
    ctx->tip_md0_approx               = false;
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
    const RefinemvCtrls* const rmv_ctrls = &pcs->scs->refinemv_ctrls;
    const bool                 rmv_count = !ctx->uv_inter_comp_only && (rmv_ctrls->srch_bias || rmv_ctrls->exit_bias);
    // See MACROBLOCKD::svt_refinemv_cnt
    uint64_t rmv_cnt[4] = {0};
    if (rmv_count) {
        xd->svt_refinemv_cnt = rmv_cnt;
    }
    if (hbd_md) {
        inter_pu_prediction_hbd(ctx, pcs, cand_bf, &pu);
    } else {
        // 10-bit encodes always use the 16-bit MD
        assert(ctx->encoder_bit_depth == SVT_EIGHT_BIT);
        inter_pu_prediction_lbd(ctx, pcs, cand_bf, &pu);
    }
    if (rmv_count) {
        xd->svt_refinemv_cnt = NULL;
        // srch_bias % weighted by the share of the block in searched sub-blocks, plus exit_bias % weighted by the
        // share in sub-blocks that stop at the first SAD check; x 10 for per mille
        const BLOCK_SIZE bsize   = cand->mbmi.sb_type[PLANE_TYPE_Y];
        const uint64_t   blk_px  = block_size_wide[bsize] * block_size_high[bsize];
        const uint64_t   srch_px = rmv_cnt[3];
        const uint64_t   exit_px = rmv_cnt[1] - srch_px;
        cand_bf->refinemv_bias   = (uint16_t)(10 * (rmv_ctrls->srch_bias * srch_px + rmv_ctrls->exit_bias * exit_px) /
                                              blk_px);
    }
    cand->mbmi.bawp_flag[0] = xd->mi[0]->bawp_flag[0];
    cand->mbmi.bawp_flag[1] = xd->mi[0]->bawp_flag[1];
    // A chroma-only prediction keeps the luma prediction, and so its flag. An MD stage 0 TIP frame copy with an MV
    // delta is predicted again like a prediction without optical flow
    if (!ctx->uv_inter_comp_only) {
        cand_bf->pred_without_opfl = xd->svt_opfl_skipped != 0 || ctx->tip_md0_approx;
    }
    xd->svt_skip_opfl = 0;
    return SVT_ErrorNone;
}
