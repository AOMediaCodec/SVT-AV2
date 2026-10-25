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
#include "ac_bias.h"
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
static PictureBufferDesc* get_tip_ref_pic8_buffer(const RefCntBuffer* ref_buf) {
    const ReferenceObject* ref_obj = (const ReferenceObject*)((const uint8_t*)ref_buf -
                                                              offsetof(ReferenceObject, avm_ref_buf));
    return ref_obj->reference_picture;
}

// The 8-bit reference picture of rf (reference_picture16b is its 16-bit copy)
static PictureBufferDesc* get_ref_pic8_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture;
}

static INLINE Mv SV1_clamp_mv_to_umv_border_sb(const MacroBlockD* xd, const Mv* src_mv, int32_t bw, int32_t bh,
                                               int32_t ss_x, int32_t ss_y) {
    // If the MV points so far into the UMV border that no visible pixels
    // are used for reconstruction, the subpel part of the MV can be
    // discarded and the MV limited to 16 pixels with equivalent results.
    const int32_t spel_left   = (AOM_INTERP_EXTEND + bw) << SUBPEL_BITS;
    const int32_t spel_right  = spel_left - SUBPEL_SHIFTS;
    const int32_t spel_top    = (AOM_INTERP_EXTEND + bh) << SUBPEL_BITS;
    const int32_t spel_bottom = spel_top - SUBPEL_SHIFTS;
    Mv            clamped_mv  = {{(int16_t)(src_mv->x * (1 << (1 - ss_x))), (int16_t)(src_mv->y * (1 << (1 - ss_y)))}};
    assert(ss_x <= 1);
    assert(ss_y <= 1);

    SV1_clamp_mv(&clamped_mv,
                 xd->mb_to_left_edge * (1 << (1 - ss_x)) - spel_left,
                 xd->mb_to_right_edge * (1 << (1 - ss_x)) + spel_right,
                 xd->mb_to_top_edge * (1 << (1 - ss_y)) - spel_top,
                 xd->mb_to_bottom_edge * (1 << (1 - ss_y)) + spel_bottom);

    return clamped_mv;
}

static void av1_make_masked_scaled_inter_predictor(
    uint8_t* src_ptr, uint8_t* src_ptr_2b, uint32_t src_stride, uint8_t* dst_ptr, uint32_t dst_stride, BLOCK_SIZE bsize,
    uint16_t bwidth, uint16_t bheight, InterpFilter interp_filters, const SV1_SubpelParams* subpel_params,
    const ScaleFactors* sf, ConvolveParams* conv_params, const InterInterCompoundData* const comp_data,
    uint8_t* seg_mask, uint8_t bitdepth, uint8_t plane, uint8_t use_intrabc, uint8_t is_16bit) {
    //We come here when we have a prediction done using regular path for the ref0 stored in conv_param.dst.
    //use regular path to generate a prediction for ref1 into  a temporary buffer,
    //then  blend that temporary buffer with that from  the first reference.

#define INTER_PRED_BYTES_PER_PIXEL 2
    DECLARE_ALIGNED(32, uint8_t, tmp_buf[INTER_PRED_BYTES_PER_PIXEL * MAX_SB_SQUARE]);
#undef INTER_PRED_BYTES_PER_PIXEL
    //uint8_t *tmp_dst =  tmp_buf;
    const int tmp_buf_stride = MAX_SB_SIZE;

    CONV_BUF_TYPE* org_dst        = conv_params->dst; //save the ref0 prediction pointer
    int            org_dst_stride = conv_params->dst_stride;
    CONV_BUF_TYPE* tmp_buf16      = (CONV_BUF_TYPE*)tmp_buf;
    conv_params->dst              = tmp_buf16;
    conv_params->dst_stride       = tmp_buf_stride;
    assert(conv_params->do_average == 0);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (bitdepth > SVT_EIGHT_BIT || is_16bit) {
        // for reference scaling, the reference frame block might be up to 4x the predictor
        // (both width and height can be scaled 2x), so pack enough buffer for the scaled reference
        DECLARE_ALIGNED(16, uint16_t, src16[PACKED_BUFFER_SIZE * 4]);
        uint16_t* src_ptr_10b;
        int32_t   src_stride16;
        if (src_ptr_2b) {
            // pack the reference into temp 16bit buffer
            uint8_t  offset       = INTERPOLATION_OFFSET;
            uint32_t width_scale  = 1;
            uint32_t height_scale = 1;
            if (av1_is_scaled(sf)) {
                width_scale  = sf->x_scale_fp != REF_NO_SCALE ? 2 : 1;
                height_scale = sf->y_scale_fp != REF_NO_SCALE ? 2 : 1;
            }
            // optimize stride from MAX_SB_SIZE to bwidth to minimum the block buffer size
            src_stride16 = bwidth * width_scale + (offset << 1);
            // 16-byte align of src16
            if (src_stride16 % 8) {
                src_stride16 = ALIGN_POWER_OF_TWO(src_stride16, 3);
            }

            svt_aom_pack_block(src_ptr - offset - (offset * src_stride),
                               src_stride,
                               src_ptr_2b - offset - (offset * src_stride),
                               src_stride,
                               src16,
                               src_stride16,
                               bwidth * width_scale + (offset << 1),
                               bheight * height_scale + (offset << 1));
            src_ptr_10b = src16 + offset + (offset * src_stride16);
        } else {
            src_ptr_10b  = (uint16_t*)src_ptr;
            src_stride16 = src_stride;
        }
        svt_highbd_inter_predictor(src_ptr_10b,
                                   src_stride16,
                                   (uint16_t*)dst_ptr,
                                   dst_stride,
                                   subpel_params,
                                   sf,
                                   bwidth,
                                   bheight,
                                   conv_params,
                                   interp_filters,
                                   use_intrabc,
                                   bitdepth);
    } else
#else
    UNUSED(src_ptr_2b);
#endif
    {
        svt_inter_predictor(src_ptr,
                            src_stride,
                            dst_ptr,
                            dst_stride,
                            subpel_params,
                            sf,
                            bwidth,
                            bheight,
                            conv_params,
                            interp_filters,
                            use_intrabc);
    }

    if (!plane && comp_data->type == COMPOUND_DIFFWTD) {
        //CHKN  for DIFF: need to compute the mask  comp_data->seg_mask is the output computed from the two preds org_dst and tmp_buf16
        //for WEDGE the mask is fixed from the table based on wedge_sign/index
        svt_av2_build_compound_diffwtd_mask_d16(seg_mask,
                                                comp_data->mask_type,
                                                org_dst,
                                                org_dst_stride,
                                                tmp_buf16,
                                                tmp_buf_stride,
                                                bheight,
                                                bwidth,
                                                conv_params,
                                                bitdepth);
    }

    svt_aom_build_masked_compound_no_round(dst_ptr,
                                           dst_stride,
                                           org_dst,
                                           org_dst_stride,
                                           tmp_buf16,
                                           tmp_buf_stride,
                                           comp_data,
                                           seg_mask,
                                           bsize,
                                           bheight,
                                           bwidth,
                                           conv_params,
                                           bitdepth,
                                           is_16bit);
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

static void av1_make_masked_warp_inter_predictor(uint8_t* src_ptr, uint8_t* src_2b_ptr, uint32_t src_stride,
                                                 uint16_t buf_width, uint16_t buf_height, uint8_t* dst_ptr,
                                                 uint32_t dst_stride, const BLOCK_SIZE bsize, uint16_t bwidth,
                                                 uint16_t bheight, ConvolveParams* conv_params,
                                                 const InterInterCompoundData* const comp_data, uint8_t* seg_mask,
                                                 uint8_t bitdepth, uint8_t plane, uint16_t pu_origin_x,
                                                 uint16_t pu_origin_y, WarpedMotionParams* wm_params_l1, bool is16bit) {
    //We come here when we have a prediction done using regular path for the ref0 stored in conv_param.dst.
    //use regular path to generate a prediction for ref1 into  a temporary buffer,
    //then  blend that temporary buffer with that from  the first reference.

#define INTER_PRED_BYTES_PER_PIXEL 2
    DECLARE_ALIGNED(32, uint8_t, tmp_buf[INTER_PRED_BYTES_PER_PIXEL * MAX_SB_SQUARE]);
#undef INTER_PRED_BYTES_PER_PIXEL
    uint8_t*  tmp_dst        = tmp_buf;
    const int tmp_buf_stride = MAX_SB_SIZE;

    CONV_BUF_TYPE* org_dst        = conv_params->dst; //save the ref0 prediction pointer
    int            org_dst_stride = conv_params->dst_stride;
    CONV_BUF_TYPE* tmp_buf16      = (CONV_BUF_TYPE*)tmp_buf;
    conv_params->dst              = tmp_buf16;
    conv_params->dst_stride       = tmp_buf_stride;
    assert(conv_params->do_average == 0);

    uint8_t ss_x = plane == 0 ? 0 : 1; // subsamplings
    uint8_t ss_y = plane == 0 ? 0 : 1;

    svt_av2_warp_plane(wm_params_l1,
                       (int)is16bit,
                       bitdepth,
                       src_ptr,
                       src_2b_ptr,
                       (int)buf_width,
                       (int)buf_height,
                       src_stride,
                       tmp_dst,
                       pu_origin_x,
                       pu_origin_y,
                       bwidth,
                       bheight,
                       MAX_SB_SQUARE,
                       ss_x, //int subsampling_x,
                       ss_y, //int subsampling_y,
                       conv_params);

    if (!plane && comp_data->type == COMPOUND_DIFFWTD) {
        //CHKN  for DIFF: need to compute the mask  comp_data->seg_mask is the output computed from the two preds org_dst and tmp_buf16
        //for WEDGE the mask is fixed from the table based on wedge_sign/index
        svt_av2_build_compound_diffwtd_mask_d16(seg_mask,
                                                comp_data->mask_type,
                                                org_dst,
                                                org_dst_stride,
                                                tmp_buf16,
                                                tmp_buf_stride,
                                                bheight,
                                                bwidth,
                                                conv_params,
                                                bitdepth);
    }

    svt_aom_build_masked_compound_no_round(dst_ptr,
                                           dst_stride,
                                           org_dst,
                                           org_dst_stride,
                                           tmp_buf16,
                                           tmp_buf_stride,
                                           comp_data,
                                           seg_mask,
                                           bsize,
                                           bheight,
                                           bwidth,
                                           conv_params,
                                           bitdepth,
                                           is16bit);
    conv_params->dst = NULL; // null out the pointer to avoid misuse
}

static void compute_subpel_params(SequenceControlSet* scs, int16_t pre_y, int16_t pre_x, Mv mv,
                                  const struct ScaleFactors* const sf, uint16_t frame_width, uint16_t frame_height,
                                  uint16_t blk_width, uint16_t blk_height, MacroBlockD* av1xd, const uint32_t ss_y,
                                  const uint32_t ss_x, SV1_SubpelParams* subpel_params, int32_t* pos_y,
                                  int32_t* pos_x) {
    const int32_t is_scaled = av1_is_scaled(sf);

    if (is_scaled) {
        int orig_pos_y = (pre_y + 0) << SUBPEL_BITS;
        orig_pos_y += mv.y * (1 << (1 - ss_y));
        int orig_pos_x = (pre_x + 0) << SUBPEL_BITS;
        orig_pos_x += mv.x * (1 << (1 - ss_x));
        *pos_y = sf->scale_value_y(orig_pos_y, sf);
        *pos_x = sf->scale_value_x(orig_pos_x, sf);
        *pos_x += SCALE_EXTRA_OFF;
        *pos_y += SCALE_EXTRA_OFF;

        // Note 1: Equations of top and left are expanded from macro -AOM_LEFT_TOP_MARGIN_SCALED(ss_y),
        //      except recon ref padding in svt is 'scs->static_config.super_block_size * 2 + 32' when resize is on instead of 288.
        //      since 'is_scaled' is set, 'border_in_pixels' should be constant value of 2*sb_size+32
        //
        // Note 2: for issue 1835 (memory access underflow with scaled references):
        //      Limit top & left offset from AOM_INTERP_EXTEND(4) to INTERPOLATION_OFFSET(8) to avoid memory access underflow,
        //      because svt_aom_pack_block() may access src_mod - INTERPOLATION_OFFSET - (INTERPOLATION_OFFSET * src_stride) later.
        const int border_in_pixels = scs->super_block_size * 2 + 32;
        const int top              = -(((border_in_pixels >> ss_y) - INTERPOLATION_OFFSET) << SCALE_SUBPEL_BITS);
        const int left             = -(((border_in_pixels >> ss_x) - INTERPOLATION_OFFSET) << SCALE_SUBPEL_BITS);
        const int bottom           = ((frame_height >> ss_y) + AOM_INTERP_EXTEND) << SCALE_SUBPEL_BITS;
        const int right            = ((frame_width >> ss_x) + AOM_INTERP_EXTEND) << SCALE_SUBPEL_BITS;

        *pos_y = clamp(*pos_y, top, bottom);
        *pos_x = clamp(*pos_x, left, right);

        subpel_params->subpel_x = *pos_x & SCALE_SUBPEL_MASK;
        subpel_params->subpel_y = *pos_y & SCALE_SUBPEL_MASK;
        subpel_params->xs       = sf->x_step_q4;
        subpel_params->ys       = sf->y_step_q4;

        *pos_y = *pos_y >> SCALE_SUBPEL_BITS;
        *pos_x = *pos_x >> SCALE_SUBPEL_BITS;

    } else {
        const Mv mv_q4 = SV1_clamp_mv_to_umv_border_sb(av1xd, &mv, blk_width, blk_height, ss_x, ss_y);

        subpel_params->subpel_x = (mv_q4.x & SUBPEL_MASK) << SCALE_EXTRA_BITS;
        subpel_params->subpel_y = (mv_q4.y & SUBPEL_MASK) << SCALE_EXTRA_BITS;
        subpel_params->xs       = SCALE_SUBPEL_SHIFTS;
        subpel_params->ys       = SCALE_SUBPEL_SHIFTS;
        *pos_y                  = pre_y + (mv_q4.y >> SUBPEL_BITS);
        *pos_x                  = pre_x + (mv_q4.x >> SUBPEL_BITS);
    }
}

void tf_inter_predictor(SequenceControlSet* scs, uint8_t* src_ptr, uint8_t* dst_ptr, int16_t pre_y, int16_t pre_x,
                        Mv mv, const struct ScaleFactors* const sf, ConvolveParams* conv_params,
                        InterpFilters interp_filters, uint16_t frame_width, uint16_t frame_height, uint8_t blk_width,
                        uint8_t blk_height, MacroBlockD* av1xd, int32_t src_stride, int32_t dst_stride,
                        uint8_t bit_depth, uint8_t subsamling_shift) {
    SV1_SubpelParams subpel_params;
    int32_t          pos_y, pos_x;
    uint8_t          is_highbd = (uint8_t)(bit_depth > SVT_EIGHT_BIT);

    compute_subpel_params(scs,
                          pre_y,
                          pre_x,
                          mv,
                          sf,
                          frame_width,
                          frame_height,
                          blk_width,
                          blk_height,
                          av1xd,
                          0, //ss_y,
                          0, //ss_x,
                          &subpel_params,
                          &pos_y,
                          &pos_x);

    uint8_t* src_mod;
    src_mod = src_ptr + ((pos_x + (pos_y * src_stride)) * (1 << is_highbd));

    if (is_highbd) {
        uint16_t* src16 = (uint16_t*)src_mod;
        svt_highbd_inter_predictor(src16,
                                   src_stride << subsamling_shift,
                                   (uint16_t*)dst_ptr,
                                   dst_stride << subsamling_shift,
                                   &subpel_params,
                                   sf,
                                   blk_width,
                                   blk_height >> subsamling_shift,
                                   conv_params,
                                   interp_filters,
                                   0, //use_intrabc,
                                   bit_depth);
    } else {
        svt_inter_predictor(src_mod,
                            src_stride << subsamling_shift,
                            dst_ptr,
                            dst_stride << subsamling_shift,
                            &subpel_params,
                            sf,
                            blk_width,
                            blk_height >> subsamling_shift,
                            conv_params,
                            interp_filters,
                            0); // use_intrabc);
    }
}

void svt_aom_enc_make_inter_predictor(SequenceControlSet* scs, uint8_t* src_ptr, uint8_t* src_ptr_2b,
                                      uint16_t* packed_ref_buf, uint8_t* dst_ptr, int16_t pre_y, int16_t pre_x, Mv mv,
                                      const struct ScaleFactors* const sf, ConvolveParams* conv_params,
                                      InterpFilters interp_filters, const InterInterCompoundData* const interinter_comp,
                                      uint8_t* seg_mask, uint16_t frame_width, uint16_t frame_height,
                                      uint16_t blk_width, uint16_t blk_height, BLOCK_SIZE bsize, MacroBlockD* av1xd,
                                      int32_t src_stride, int32_t dst_stride, uint8_t plane, const uint32_t ss_y,
                                      const uint32_t ss_x, uint8_t bit_depth, uint8_t use_intrabc,
                                      uint8_t is_masked_compound, uint8_t is16bit, bool is_wm,
                                      WarpedMotionParams* wm_params) {
    if (is_wm) {
        if (is_masked_compound) {
            conv_params->do_average = 0;
            av1_make_masked_warp_inter_predictor(src_ptr,
                                                 src_ptr_2b,
                                                 src_stride,
                                                 frame_width >> ss_x,
                                                 frame_height >> ss_y,
                                                 dst_ptr,
                                                 dst_stride,
                                                 bsize,
                                                 blk_width,
                                                 blk_height,
                                                 conv_params,
                                                 interinter_comp,
                                                 seg_mask,
                                                 bit_depth,
                                                 plane,
                                                 pre_x,
                                                 pre_y,
                                                 wm_params,
                                                 is16bit);
            return;
        }
        svt_av2_warp_plane(wm_params,
                           (int)is16bit,
                           bit_depth,
                           src_ptr,
                           src_ptr_2b,
                           (int)(frame_width >> ss_x),
                           (int)(frame_height >> ss_y),
                           src_stride,
                           dst_ptr,
                           pre_x,
                           pre_y,
                           blk_width,
                           blk_height,
                           dst_stride,
                           ss_x,
                           ss_y,
                           conv_params);
    } else {
        SV1_SubpelParams subpel_params;
        int32_t          pos_y, pos_x;

        compute_subpel_params(scs,
                              pre_y,
                              pre_x,
                              mv,
                              sf,
                              frame_width,
                              frame_height,
                              blk_width,
                              blk_height,
                              av1xd,
                              ss_y,
                              ss_x,
                              &subpel_params,
                              &pos_y,
                              &pos_x);

        uint8_t* src_mod;
        uint8_t* src_mod_2b = NULL;
        if (src_ptr_2b) {
            src_mod    = src_ptr + ((pos_x + (pos_y * src_stride)));
            src_mod_2b = src_ptr_2b + ((pos_x + (pos_y * src_stride)));
        } else {
            src_mod = src_ptr + ((pos_x + (pos_y * src_stride)) * (1 << is16bit));
        }
        if (is_masked_compound) {
            conv_params->do_average = 0;
            av1_make_masked_scaled_inter_predictor(src_mod,
                                                   src_mod_2b,
                                                   src_stride,
                                                   dst_ptr,
                                                   dst_stride,
                                                   bsize,
                                                   blk_width,
                                                   blk_height,
                                                   interp_filters,
                                                   &subpel_params,
                                                   sf,
                                                   conv_params,
                                                   interinter_comp,
                                                   seg_mask,
                                                   bit_depth,
                                                   plane ? 1 : 0,
                                                   use_intrabc,
                                                   is16bit);
            return;
        }
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
        if (is16bit) {
            uint16_t* src16_ptr;
            int32_t   src_stride16;
            if (src_ptr_2b) {
                assert(packed_ref_buf != NULL);
                // pack the reference into temp 16bit buffer
                uint8_t  offset       = INTERPOLATION_OFFSET;
                uint32_t width_scale  = 1;
                uint32_t height_scale = 1;
                if (av1_is_scaled(sf)) {
                    width_scale  = sf->x_scale_fp != REF_NO_SCALE ? 2 : 1;
                    height_scale = sf->y_scale_fp != REF_NO_SCALE ? 2 : 1;
                }
                // optimize stride from MAX_SB_SIZE to blk_width to minimum the block buffer size
                src_stride16 = blk_width * width_scale + (offset << 1);
                // 16-byte align of src16
                if (src_stride16 % 8) {
                    src_stride16 = ALIGN_POWER_OF_TWO(src_stride16, 3);
                }

                svt_aom_pack_block(src_mod - offset - (offset * src_stride),
                                   src_stride,
                                   src_mod_2b - offset - (offset * src_stride),
                                   src_stride,
                                   packed_ref_buf,
                                   src_stride16,
                                   blk_width * width_scale + (offset << 1),
                                   blk_height * height_scale + (offset << 1));
                src16_ptr = packed_ref_buf + offset + (offset * src_stride16);
            } else {
                src16_ptr    = (uint16_t*)src_mod;
                src_stride16 = src_stride;
            }
            svt_highbd_inter_predictor(src16_ptr,
                                       src_stride16,
                                       (uint16_t*)dst_ptr,
                                       dst_stride,
                                       &subpel_params,
                                       sf,
                                       blk_width,
                                       blk_height,
                                       conv_params,
                                       interp_filters,
                                       use_intrabc,
                                       bit_depth);
        } else
#endif
        {
            svt_inter_predictor(src_mod,
                                src_stride,
                                dst_ptr,
                                dst_stride,
                                &subpel_params,
                                sf,
                                blk_width,
                                blk_height,
                                conv_params,
                                interp_filters,
                                use_intrabc);
        }
    }
}

SvtErrorType svt_aom_simple_luma_unipred(SequenceControlSet* scs, ScaleFactors sf_identity, uint32_t interp_filters,
                                         BlkStruct* blk_ptr, Mv mv, uint16_t pu_origin_x, uint16_t pu_origin_y,
                                         uint8_t bwidth, uint8_t bheight, PictureBufferDesc* ref_pic_list0,
                                         PictureBufferDesc* prediction_ptr, uint16_t dst_origin_x,
                                         uint16_t dst_origin_y, uint8_t bit_depth, uint8_t subsampling_shift) {
    uint8_t      is16bit      = bit_depth > SVT_EIGHT_BIT;
    SvtErrorType return_error = SVT_ErrorNone;
    DECLARE_ALIGNED(32, uint16_t, tmp_dstY[128 * 128]); //move this to context if stack does not hold.

    uint8_t is_compound = 0;

    uint8_t*       src_ptr;
    uint8_t*       dst_ptr;
    ConvolveParams conv_params;
    // List0-Y
    assert(ref_pic_list0 != NULL);

    src_ptr = ref_pic_list0->y_buffer;
    dst_ptr = prediction_ptr->y_buffer + ((dst_origin_x + (dst_origin_y)*prediction_ptr->y_stride) << is16bit);

    int32_t dst_stride = prediction_ptr->y_stride;
    /*ScaleFactor*/
    const struct ScaleFactors* const sf = &sf_identity;
    conv_params                         = SV1_get_conv_params_no_round(0, 0, 0, tmp_dstY, 128, is_compound, bit_depth);

    tf_inter_predictor(scs,
                       src_ptr,
                       dst_ptr,
                       (int16_t)pu_origin_y,
                       (int16_t)pu_origin_x,
                       mv,
                       sf,
                       &conv_params,
                       interp_filters,
                       ref_pic_list0->width,
                       ref_pic_list0->height,
                       bwidth,
                       bheight,
                       blk_ptr->av1xd,
                       ref_pic_list0->y_stride,
                       dst_stride,
                       bit_depth,
                       subsampling_shift);
    return return_error;
}

// special treatment for chroma in 4XN/NX4 blocks if one of the neighbour blocks of the parent square is
// intra the chroma prediction will follow the normal path using the luma MV of the current nsq block which
// is the latest sub8x8. for this case: only uniPred is allowed.
//
// return whether sub8x8_inter prediction is performed
static uint8_t inter_chroma_4xn_pred(PictureControlSet* pcs, MacroBlockD* xd, BlockModeInfo* block_mi,
                                     PictureBufferDesc* pred_pic, uint16_t dst_origin_x, uint16_t dst_origin_y,
                                     uint16_t pu_origin_x_chroma, uint16_t pu_origin_y_chroma, uint8_t ss_x,
                                     uint8_t ss_y, const BLOCK_SIZE bsize, ConvolveParams* conv_params_cb,
                                     ConvolveParams* conv_params_cr, ScaleFactors* sf_identity, uint8_t* seg_mask,
                                     uint8_t bit_depth) {
    assert(bsize < BLOCK_SIZES_ALL);
    assert(pcs != NULL);

    uint8_t is16bit = bit_depth > SVT_EIGHT_BIT;

    // CHKN fill current mi from current block
    // only need to update top left mbmi for partition b/c all other MI blocks will reference the top left
    MbModeInfo* mbmi              = xd->mi[0];
    mbmi->block_mi.use_intrabc    = block_mi->use_intrabc;
    mbmi->block_mi.ref_frame[0]   = block_mi->ref_frame[0];
    mbmi->block_mi.interp_filters = block_mi->interp_filters;
    mbmi->block_mi.mv[0].as_int   = block_mi->mv[0].as_int;
    if (SV1_has_second_ref(block_mi)) {
        mbmi->block_mi.mv[1].as_int = block_mi->mv[0].as_int;
    }

    const uint8_t sub8x8_inter = (block_size_wide[bsize] < 8 && ss_x) || (block_size_high[bsize] < 8 && ss_y);

    if (!sub8x8_inter || block_mi->use_intrabc) {
        return 0;
    }

    // For sub8x8 chroma blocks, we may be covering more than one luma block's
    // worth of pixels. Thus (mi_x, mi_y) may not be the correct coordinates for
    // the top-left corner of the prediction source - the correct top-left corner
    // is at (pre_x, pre_y).
    const int32_t row_start = (block_size_high[bsize] == 4) && ss_y ? -1 : 0;
    const int32_t col_start = (block_size_wide[bsize] == 4) && ss_x ? -1 : 0;

    for (int32_t row = row_start; row <= 0; ++row) {
        for (int32_t col = col_start; col <= 0; ++col) {
            const MbModeInfo* this_mbmi = xd->mi[row * xd->mi_stride + col];
            if (!SV1_is_inter_block(&this_mbmi->block_mi)) {
                return 0;
            }
        }
    }

    assert(sub8x8_inter);
    // block size
    const int32_t    b4_w        = block_size_wide[bsize] >> ss_x;
    const int32_t    b4_h        = block_size_high[bsize] >> ss_y;
    const BLOCK_SIZE plane_bsize = svt_aom_scale_chroma_bsize(bsize, ss_x, ss_y);
    assert(plane_bsize < BLOCK_SIZES_ALL);
    const int32_t b8_w = block_size_wide[plane_bsize] >> ss_x;
    const int32_t b8_h = block_size_high[plane_bsize] >> ss_y;

    ScaleFactors scale_factors[SV1_REF_FRAMES];
    if (!block_mi->use_intrabc && !pcs->ppcs->is_not_scaled) {
        // Generate all possible scale factors since we will loop over the neighbours, which could use any of the ref pics
        // TODO: generate scale factors in the loop only for needed refs, and save results to avoid redoing
        for (int ref_it = 0; ref_it < pcs->ppcs->av2_tot_ref_frame_types; ++ref_it) {
            MV_REFERENCE_FRAME rf_av2[2];
            av2_set_ref_frame(rf_av2, pcs->ppcs->av2_ref_frame_type_arr[ref_it]);
            MvReferenceFrame rf[2] = {av2_ref_to_av1_ref(rf_av2[0]), av2_ref_to_av1_ref(rf_av2[1])};

            //single ref/list
            if (rf[1] != SV1_NONE_FRAME) {
                continue;
            }
            PictureBufferDesc* ref_pic_ptr = svt_aom_get_ref_pic_buffer(pcs, rf[0]);

            svt_av2_setup_scale_factors_for_frame(&(scale_factors[rf[0]]),
                                                  ref_pic_ptr->width,
                                                  ref_pic_ptr->height,
                                                  pcs->ppcs->enhanced_pic->width,
                                                  pcs->ppcs->enhanced_pic->height);
        }
    }

    int32_t row = row_start;
    for (int32_t y = 0; y < b8_h; y += b4_h) {
        int32_t col = col_start;
        for (int32_t x = 0; x < b8_w; x += b4_w) {
            const MbModeInfo* this_mbmi = xd->mi[row * xd->mi_stride + col];
            // bipred disallowed when a block dimension is <8, so rf[1] is SV1_NONE_FRAME
            PictureBufferDesc* ref_pic = svt_aom_get_ref_pic_buffer(pcs, this_mbmi->block_mi.ref_frame[0]);

            const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs->ppcs->is_not_scaled)
                ? sf_identity
                : &(scale_factors[this_mbmi->block_mi.ref_frame[0]]);

            // Cb
            uint8_t* src_ptr = ref_pic->u_buffer;

            uint8_t* src_ptr_2b = NULL;
            if (ref_pic->u_buffer_bit_inc) {
                src_ptr_2b = ref_pic->u_buffer_bit_inc;
            }
            uint8_t* dst_ptr = pred_pic->u_buffer +
                (((((dst_origin_x >> 3) << 3)) / 2 + (((dst_origin_y >> 3) << 3)) / 2 * pred_pic->u_stride) << is16bit);
            dst_ptr += (x + y * pred_pic->u_stride) << is16bit;
            int32_t dst_stride = pred_pic->u_stride;

            svt_aom_enc_make_inter_predictor(
                pcs->ppcs->scs,
                src_ptr,
                src_ptr_2b,
                NULL, // packed_ref_buf
                dst_ptr,
                pu_origin_y_chroma + y,
                pu_origin_x_chroma + x,
                this_mbmi->block_mi.mv[0],
                sf,
                conv_params_cb,
                this_mbmi->block_mi.interp_filters,
                &this_mbmi->block_mi.interinter_comp, // not used b/c bipred not allowed for 4xN blocks
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                (uint8_t)b4_w,
                (uint8_t)b4_h,
                bsize,
                xd,
                ref_pic->u_stride,
                dst_stride,
                1,
                ss_y,
                ss_x,
                bit_depth,
                0, //block_mi->use_intrabc, // if was intrabc, exit earlier in the function
                0,
                is16bit,
                0, // is_wm
                NULL); // wm_params

            //Cr
            src_ptr    = ref_pic->v_buffer;
            src_ptr_2b = NULL;
            if (ref_pic->v_buffer_bit_inc) {
                src_ptr_2b = ref_pic->v_buffer_bit_inc;
            }
            dst_ptr = pred_pic->v_buffer +
                (((((dst_origin_x >> 3) << 3)) / 2 + (((dst_origin_y >> 3) << 3)) / 2 * pred_pic->v_stride) << is16bit);
            dst_ptr += (x + y * pred_pic->v_stride) << is16bit;
            dst_stride = pred_pic->v_stride;

            svt_aom_enc_make_inter_predictor(
                pcs->ppcs->scs,
                src_ptr,
                src_ptr_2b,
                NULL, // packed_ref_buf
                dst_ptr,
                pu_origin_y_chroma + y,
                pu_origin_x_chroma + x,
                this_mbmi->block_mi.mv[0],
                sf,
                conv_params_cr,
                this_mbmi->block_mi.interp_filters,
                &this_mbmi->block_mi.interinter_comp, // not used b/c bipred not allowed for 4xN blocks
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                (uint8_t)b4_w,
                (uint8_t)b4_h,
                bsize,
                xd,
                ref_pic->v_stride,
                dst_stride,
                2,
                ss_y,
                ss_x,
                bit_depth,
                0, //block_mi->use_intrabc, // if was intrabc, exit earlier in the function
                0,
                is16bit,
                0, // is_wm
                NULL); // wm_params

            ++col;
        }
        ++row;
    }

    return sub8x8_inter;
}

// The offset for the ref pic block is (ref_origin_x, ref_origin_y)
SvtErrorType svt_aom_inter_prediction(SequenceControlSet* scs, PictureControlSet* pcs, BlockModeInfo* block_mi,
                                      WarpedMotionParams* wm_params_0, WarpedMotionParams* wm_params_1,
                                      BlkStruct* blk_ptr, const BLOCK_SIZE bsize, ModeDecisionContext* ctx,
                                      PictureBufferDesc* ref_pic_0, PictureBufferDesc* ref_pic_1, uint16_t ref_origin_x,
                                      uint16_t ref_origin_y, PictureBufferDesc* pred_pic, uint16_t dst_origin_x,
                                      uint16_t dst_origin_y, uint32_t component_mask, uint8_t bit_depth,
                                      uint8_t is_16bit_pipeline) {
    const uint8_t is16bit     = bit_depth > SVT_EIGHT_BIT || is_16bit_pipeline;
    const uint8_t is_compound = SV1_has_second_ref(block_mi);

    // Process chroma after luma to re-use buffer. ctx is NULL only on the temporal-filtering
    // path, which is single-ref and so never dereferences these.
    uint16_t* tmp_dst_y      = ctx ? ctx->tmp_conv_buf : NULL;
    uint16_t* tmp_dst_cb     = tmp_dst_y;
    uint16_t* tmp_dst_cr     = ctx ? &ctx->tmp_conv_buf[(MAX_SB_SIZE / 2) * (MAX_SB_SIZE / 2)] : NULL;
    uint16_t* packed_ref_buf = ctx ? ctx->inter_pred_packed_buf : NULL;

    // seg_mask is computed for luma and used for chroma
    uint8_t* seg_mask = ctx ? ctx->seg_mask_buf : NULL;

    uint8_t* src_ptr;
    uint8_t* src_ptr_2b = NULL;

#if CONFIG_REMOVE_DIST_WTD_COMP
    int32_t fwd_offset = 0, bck_offset = 0, use_dist_wtd_comp_avg = 0;
#endif

    const uint16_t bwidth      = block_size_wide[bsize];
    const uint16_t bheight     = block_size_high[bsize];
    ScaleFactors  sf_identity = scs->sf_identity;

    ScaleFactors ref0_scale_factors;
    if (pcs != NULL && !pcs->ppcs->is_not_scaled && ref_pic_0 != NULL) {
        svt_av2_setup_scale_factors_for_frame(&ref0_scale_factors,
                                              ref_pic_0->width,
                                              ref_pic_0->height,
                                              pcs->ppcs->enhanced_pic->width,
                                              pcs->ppcs->enhanced_pic->height);
    }

    ScaleFactors ref1_scale_factors;
    if (pcs != NULL && !pcs->ppcs->is_not_scaled && ref_pic_1 != NULL) {
        svt_av2_setup_scale_factors_for_frame(&ref1_scale_factors,
                                              ref_pic_1->width,
                                              ref_pic_1->height,
                                              pcs->ppcs->enhanced_pic->width,
                                              pcs->ppcs->enhanced_pic->height);
    }

#if !CONFIG_REMOVE_DIST_WTD_COMP
    // Get compound info; computed once at beginning as the data is the same for luma/chroma
    if (is_compound) {
        svt_av2_dist_wtd_comp_weight_assign(&pcs->ppcs->scs->seq_header,
                                            pcs->ppcs->cur_order_hint, // cur_frame_index,
                                            pcs->ppcs->ref_order_hint[block_mi->ref_frame[0] - 1], // bck_frame_index,
                                            pcs->ppcs->ref_order_hint[block_mi->ref_frame[1] - 1], // fwd_frame_index,
                                            block_mi->compound_idx,
                                            0, // order_idx,
                                            &fwd_offset,
                                            &bck_offset,
                                            &use_dist_wtd_comp_avg,
                                            is_compound);
    }
#endif

    // Perform luma prediction
    if (component_mask & PICTURE_BUFFER_DESC_LUMA_MASK) {
        const uint8_t  ss_x          = 0;
        const uint8_t  ss_y          = 0;
        ConvolveParams conv_params_y = SV1_get_conv_params_no_round(
            0, 0, 0, tmp_dst_y, MAX_SB_SIZE, is_compound, bit_depth);
        uint8_t*       dst_ptr_y = pred_pic->y_buffer + ((dst_origin_x + (dst_origin_y)*pred_pic->y_stride) << is16bit);

        for (int ref_itr = 0; ref_itr < 1 + is_compound; ref_itr++) {
            PictureBufferDesc*  ref_pic   = ref_itr ? ref_pic_1 : ref_pic_0;
            WarpedMotionParams* wm_params = ref_itr ? wm_params_1 : wm_params_0;
            bool                is_wm     = block_mi->motion_mode == SV1_WARPED_CAUSAL ||
                SV1_is_global_mv_block(block_mi->mode, bsize, wm_params ? wm_params->wmtype : TRANSLATION);
            // for 4xN blocks, useWarp will be set to 0 (see section 7.11.3.1 of the AV1 spec)
            assert(IMPLIES(is_wm, bwidth >= 8 && bheight >= 8));
            if (ref_itr /*&& is_compound*/) {
                conv_params_y.do_average            = 1;
                conv_params_y.fwd_offset            = fwd_offset;
                conv_params_y.bck_offset            = bck_offset;
                conv_params_y.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                conv_params_y.use_jnt_comp_avg      = conv_params_y.use_dist_wtd_comp_avg;
            }

            if (ref_pic->y_buffer_bit_inc) {
                src_ptr    = ref_pic->y_buffer;
                src_ptr_2b = ref_pic->y_buffer_bit_inc;
            } else {
                src_ptr    = ref_pic->y_buffer;
                src_ptr_2b = NULL;
            }
            // ScaleFactor
            const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs == NULL || pcs->ppcs->is_not_scaled)
                ? &sf_identity
                : ref_itr ? &ref1_scale_factors
                          : &ref0_scale_factors;

            svt_aom_enc_make_inter_predictor(
                scs,
                src_ptr,
                src_ptr_2b,
                packed_ref_buf,
                dst_ptr_y,
                (int16_t)ref_origin_y,
                (int16_t)ref_origin_x,
                block_mi->mv[ref_itr],
                sf,
                &conv_params_y,
                block_mi->interp_filters,
                &block_mi->interinter_comp,
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                bwidth,
                bheight,
                bsize,
                blk_ptr->av1xd,
                ref_pic->y_stride,
                pred_pic->y_stride,
                0,
                ss_y,
                ss_x,
                bit_depth,
                block_mi->use_intrabc,
                ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                is16bit,
                is_wm,
                wm_params);
        }
    }

    // Perform chroma prediction
    if ((component_mask & PICTURE_BUFFER_DESC_CHROMA_MASK)) {
        assert(IMPLIES(ctx, ctx->has_uv));
        uint8_t* dst_ptr_cb = pred_pic->u_buffer +
            ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->u_stride) << is16bit);
        uint8_t* dst_ptr_cr = pred_pic->v_buffer +
            ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->v_stride) << is16bit);
        ConvolveParams conv_params_cb = SV1_get_conv_params_no_round(
            0, 0, 0, tmp_dst_cb, MAX_SB_SIZE / 2, is_compound, bit_depth);
        ConvolveParams conv_params_cr = SV1_get_conv_params_no_round(
            0, 0, 0, tmp_dst_cr, MAX_SB_SIZE / 2, is_compound, bit_depth);
        const uint8_t   ss_x           = 1; // pd->subsampling_x;
        const uint8_t   ss_y           = 1; //pd->subsampling_y;
        const BLOCK_SIZE bsize_uv           = get_plane_block_size(bsize, ss_x, ss_y);
        const int        bwidth_uv          = block_size_wide[bsize_uv];
        const int        bheight_uv         = block_size_high[bsize_uv];
        const int16_t   pu_origin_y_chroma = ROUND_UV(ref_origin_y) / 2;
        const int16_t   pu_origin_x_chroma = ROUND_UV(ref_origin_x) / 2;
        uint8_t         sub8x8_inter       = 0;

        // special treatment for chroma in 4XN/NX4 blocks if one of the neighbour blocks of the parent square is
        // intra the chroma prediction will follow the normal path using the luma MV of the current nsq block which
        // is the latest sub8x8. for this case: only uniPred is allowed.
        if ((bwidth == 4 || bheight == 4) && pcs) {
            assert(!is_compound);
            sub8x8_inter = inter_chroma_4xn_pred(pcs,
                                                 blk_ptr->av1xd,
                                                 block_mi,
                                                 pred_pic,
                                                 dst_origin_x,
                                                 dst_origin_y,
                                                 pu_origin_x_chroma,
                                                 pu_origin_y_chroma,
                                                 ss_x,
                                                 ss_y,
                                                 bsize,
                                                 &conv_params_cb,
                                                 &conv_params_cr,
                                                 &sf_identity,
                                                 seg_mask,
                                                 bit_depth);
        }

        if (!sub8x8_inter) {
            for (int ref_itr = 0; ref_itr < 1 + is_compound; ref_itr++) {
                PictureBufferDesc* ref_pic = ref_itr ? ref_pic_1 : ref_pic_0;
                assert(ref_pic != NULL);
                WarpedMotionParams* wm_params = ref_itr ? wm_params_1 : wm_params_0;
                // for block dimensions where chroma would be 4, useWarp will be set to 0 (see section 7.11.3.1 of the AV1 spec),
                // so use translation prediction for chroma
                bool is_wm = (block_mi->motion_mode == SV1_WARPED_CAUSAL ||
                              SV1_is_global_mv_block(
                                  block_mi->mode, bsize_uv, wm_params ? wm_params->wmtype : TRANSLATION)) &&
                    bwidth_uv >= 8 && bheight_uv >= 8;
                if (ref_itr /*&& is_compound*/) {
                    conv_params_cb.do_average            = 1;
                    conv_params_cb.fwd_offset            = fwd_offset;
                    conv_params_cb.bck_offset            = bck_offset;
                    conv_params_cb.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                    conv_params_cb.use_jnt_comp_avg      = conv_params_cb.use_dist_wtd_comp_avg;

                    conv_params_cr.do_average            = 1;
                    conv_params_cr.fwd_offset            = fwd_offset;
                    conv_params_cr.bck_offset            = bck_offset;
                    conv_params_cr.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                    conv_params_cr.use_jnt_comp_avg      = conv_params_cr.use_dist_wtd_comp_avg;
                }
                // ScaleFactor
                const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs == NULL || pcs->ppcs->is_not_scaled)
                    ? &sf_identity
                    : ref_itr ? &ref1_scale_factors
                              : &ref0_scale_factors;

                // Cb pred
                if (ref_pic->u_buffer_bit_inc) {
                    src_ptr    = ref_pic->u_buffer;
                    src_ptr_2b = ref_pic->u_buffer_bit_inc;
                } else {
                    src_ptr    = ref_pic->u_buffer;
                    src_ptr_2b = NULL;
                }

                svt_aom_enc_make_inter_predictor(
                    scs,
                    src_ptr,
                    src_ptr_2b,
                    packed_ref_buf,
                    dst_ptr_cb,
                    pu_origin_y_chroma,
                    pu_origin_x_chroma,
                    block_mi->mv[ref_itr],
                    sf,
                    &conv_params_cb,
                    block_mi->interp_filters,
                    &block_mi->interinter_comp,
                    seg_mask,
                    ref_pic->width,
                    ref_pic->height,
                    (uint8_t)bwidth_uv,
                    (uint8_t)bheight_uv,
                    bsize,
                    blk_ptr->av1xd,
                    ref_pic->u_stride,
                    pred_pic->u_stride,
                    1,
                    ss_y,
                    ss_x,
                    bit_depth,
                    block_mi->use_intrabc,
                    ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                    is16bit,
                    is_wm,
                    wm_params);

                // Pred Cr
                if (ref_pic->v_buffer_bit_inc) {
                    src_ptr    = ref_pic->v_buffer;
                    src_ptr_2b = ref_pic->v_buffer_bit_inc;
                } else {
                    src_ptr    = ref_pic->v_buffer;
                    src_ptr_2b = NULL;
                }
                svt_aom_enc_make_inter_predictor(
                    scs,
                    src_ptr,
                    src_ptr_2b,
                    packed_ref_buf,
                    dst_ptr_cr,
                    pu_origin_y_chroma,
                    pu_origin_x_chroma,
                    block_mi->mv[ref_itr],
                    sf,
                    &conv_params_cr,
                    block_mi->interp_filters,
                    &block_mi->interinter_comp,
                    seg_mask,
                    ref_pic->width,
                    ref_pic->height,
                    bwidth_uv,
                    bheight_uv,
                    bsize,
                    blk_ptr->av1xd,
                    ref_pic->v_stride,
                    pred_pic->v_stride,
                    2,
                    ss_y,
                    ss_x,
                    bit_depth,
                    block_mi->use_intrabc,
                    ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                    is16bit,
                    is_wm,
                    wm_params);
            }
        }
    }

    return SVT_ErrorNone;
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

// svt 8-bit path
static bool calc_pred_masked_compound_8bit(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           ModeDecisionCandidate* cand) {
    SequenceControlSet* const scs     = pcs->scs;
    MACROBLOCK* const         x       = ctx->av2x;
    PictureBufferDesc* const  src_pic = pcs->ppcs->enhanced_pic;
    const uint32_t            bwidth  = ctx->blk_geom->bwidth;
    const uint32_t            bheight = ctx->blk_geom->bheight;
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

    PictureBufferDesc pred_desc;
    pred_desc.border   = 0;
    pred_desc.y_stride = bwidth;

    for (int ref = 0; ref < 2; ref++) {
        if (ref ? found1 : found0) {
            continue;
        }
        // Copy the candidate and force it to be the unipred candidate for this ref.
        BlockModeInfo block_mi = cand->block_mi;
        if (ref) {
            block_mi.mv[0]        = block_mi.mv[1];
            block_mi.ref_frame[0] = block_mi.ref_frame[1];
        }
        block_mi.ref_frame[1]   = SV1_NONE_FRAME;
        block_mi.mode           = cand->block_mi.mode == SV1_GLOBAL_GLOBALMV ? SV1_GLOBALMV : SV1_NEWMV;
        block_mi.interp_filters = 0;
        pred_desc.y_buffer      = ref ? pred1 : pred0;
        svt_aom_inter_prediction(scs,
                                 pcs,
                                 &block_mi,
                                 ref ? &cand->wm_params_l1 : &cand->wm_params_l0,
                                 NULL,
                                 ctx->blk_ptr,
                                 ctx->blk_geom->bsize,
                                 ctx,
                                 ref ? ref_pic_1 : ref_pic_0,
                                 NULL, // unipred prediction
                                 ctx->blk_org_x,
                                 ctx->blk_org_y,
                                 &pred_desc, //output
                                 0, //output org_x
                                 0, //output org_y
                                 PICTURE_BUFFER_DESC_LUMA_MASK,
                                 SVT_EIGHT_BIT,
                                 0); // is_16bit_pipeline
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

// Applies IBC morph/BAWP to the built luma prediction (cand_bf->pred_buf16[0]).
// av2_build_morph_pred operates on a single 16-bit full-frame buffer, so the block's prediction
// and its committed top/left recon neighbours are staged into the IBC recon
// mirror, morphed in place, copied back to pred_buf16, and the mirror is then restored.
static void apply_ibc_morph_pred(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                 MACROBLOCKD* xd, BLOCK_SIZE bsize, uint16_t* ibc_mirror_y, int ibc_mirror_ys,
                                 int ibc_mirror_w, int ibc_mirror_h) {
    const int          blk_w       = block_size_wide[bsize];
    const int          blk_h       = block_size_high[bsize];
    const int          mir_stride  = ibc_mirror_ys;
    const int          pred_stride = (int)cand_bf->pred_stride16;
    const int          blk_x = (int)ctx->blk_org_x, blk_y = (int)ctx->blk_org_y;
    const int          has_top     = (xd->mi_row > xd->tile.mi_row_start);
    const int          has_left    = (xd->mi_col > xd->tile.mi_col_start);
    const int          valid_w     = (blk_x + blk_w > ibc_mirror_w) ? (ibc_mirror_w - blk_x) : blk_w;
    const int          valid_h     = (blk_y + blk_h > ibc_mirror_h) ? (ibc_mirror_h - blk_y) : blk_h;
    uint16_t*          mir_blk     = ibc_mirror_y + (size_t)blk_y * mir_stride + blk_x;
    uint16_t*          pred        = cand_bf->pred_buf16[0];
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
    // 4) Copy the morphed block to pred_buf16 and restore the mirror region.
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
        struct macroblockd_plane* pd      = &xd->plane[plane];
        const int                 stride  = (int)ctx->bawp_win_stride[plane];
        uint8_t*                  origin  = (uint8_t*)ctx->bawp_win[plane] + BAWP_WIN_TOP_MARGIN * stride +
            BAWP_WIN_LEFT_MARGIN;
        const int                 x       = (xd->mi_col * MI_SIZE) >> pd->subsampling_x;
        const int                 y       = (xd->mi_row * MI_SIZE) >> pd->subsampling_y;
        const int                 max_ref = plane ? (BAWP_MAX_REF_NUMB >> 1) : BAWP_MAX_REF_NUMB;
        const int                 n_top   = AVMMIN(AVMMIN(pd->width, pd->dst.width - x), max_ref);
        const int                 n_left  = AVMMIN(AVMMIN(pd->height, pd->dst.height - y), max_ref);
        NeighborArrayUnit*        recon_neigh = plane == 0 ? ctx->recon_neigh_y
            : plane == 1                                   ? ctx->recon_neigh_cb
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
    }
}

SvtErrorType svt_aom_inter_pu_prediction_av1(uint8_t hbd_md, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                             ModeDecisionCandidateBuffer* cand_bf) {
    ModeDecisionCandidate* const cand = cand_bf->cand;
    MACROBLOCKD*                 xd   = &ctx->av2x->e_mbd;
    if (!ctx->uv_inter_comp_only) {
        copy_cand_to_xd(cand_bf, xd);
    }
    assert(IMPLIES(ctx->uv_inter_comp_only,
                   xd->mi[0]->mv[0].as_int == cand->mbmi.mv[0].as_int &&
                       xd->mi[0]->ref_frame[0] == cand->mbmi.ref_frame[0] &&
                       xd->mi[0]->bawp_flag[0] == cand->mbmi.bawp_flag[0]));

    BLOCK_SIZE       bsize = xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART];
    const BUFFER_SET dst   = {
        {cand_bf->pred_buf16[0], cand_bf->pred_buf16[1], cand_bf->pred_buf16[2]},
        {cand_bf->pred_stride16, cand_bf->pred_stride16, cand_bf->pred_stride16},
    };

    int       plane_from  = ctx->uv_inter_comp_only ? 1 : 0;
    int       plane_to    = ctx->mds_do_chroma && xd->is_chroma_ref ? 2 : 0;
    const int is_tip_pred = is_tip_ref_frame(cand->mbmi.ref_frame[0]);

    PictureBufferDesc* ref_pic0 = is_tip_pred ? NULL : svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic1 = is_tip_pred ? NULL : svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[1]);

    const int ibc_pred      = cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART];
    uint16_t* ibc_mirror_y  = NULL;
    uint16_t* ibc_mirror_u  = NULL;
    uint16_t* ibc_mirror_v  = NULL;
    int       ibc_mirror_ys = 0, ibc_mirror_us = 0, ibc_mirror_vs = 0, ibc_mirror_w = 0, ibc_mirror_h = 0;
    uint16_t  ibc_save[MAX_MB_PLANE][64 * 64];
    if (ibc_pred) {
        svt_aom_ibc_get_recon_ref16(pcs,
                                    ctx,
                                    &ibc_mirror_y,
                                    &ibc_mirror_u,
                                    &ibc_mirror_v,
                                    &ibc_mirror_ys,
                                    &ibc_mirror_us,
                                    &ibc_mirror_vs,
                                    &ibc_mirror_w,
                                    &ibc_mirror_h);
    }

    if (!ibc_pred && is_tip_pred) {
        setup_pred_planes_for_tip(&pcs->ppcs->av2_cm->tip_ref, xd, plane_from, plane_to + 1, xd->mi_col, xd->mi_row);
    }

    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(pcs, &recon_pic, hbd_md);

    for (int plane = plane_from; plane <= plane_to; ++plane) {
        struct macroblockd_plane* pd = &xd->plane[plane];

        if (ibc_pred) {
            uint16_t* plane_buf;
            int       plane_stride, plane_w, plane_h;
            if (plane == 0) {
                plane_buf    = ibc_mirror_y;
                plane_stride = ibc_mirror_ys;
                plane_w      = ibc_mirror_w;
                plane_h      = ibc_mirror_h;
            } else if (plane == 1) {
                plane_buf    = ibc_mirror_u;
                plane_stride = ibc_mirror_us;
                plane_w      = ibc_mirror_w >> 1;
                plane_h      = ibc_mirror_h >> 1;
            } else {
                plane_buf    = ibc_mirror_v;
                plane_stride = ibc_mirror_vs;
                plane_w      = ibc_mirror_w >> 1;
                plane_h      = ibc_mirror_h >> 1;
            }
            const int pos_x = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
            const int pos_y = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
            const int bw    = pd->width;
            const int bh    = pd->height;
            uint16_t* blk   = plane_buf + (size_t)pos_y * plane_stride + pos_x;
            for (int r = 0; r < bh; ++r) {
                svt_memcpy(ibc_save[plane] + (size_t)r * bw, blk + (size_t)r * plane_stride, bw * sizeof(uint16_t));
            }
            pd->dst.buf0           = plane_buf;
            pd->dst.buf            = blk;
            pd->dst.stride         = plane_stride;
            pd->dst.width          = plane_w;
            pd->dst.height         = plane_h;
            pd->dst.crop_width     = plane_w;
            pd->dst.crop_height    = plane_h;
            pd->pre[0].buf0        = plane_buf;
            pd->pre[0].buf         = plane_buf;
            pd->pre[0].stride      = plane_stride;
            pd->pre[0].width       = plane_w;
            pd->pre[0].height      = plane_h;
            pd->pre[0].crop_width  = plane_w;
            pd->pre[0].crop_height = plane_h;
            continue;
        }

        pd->dst.width  = (int)recon_pic->width >> pd->subsampling_x;
        pd->dst.height = (int)recon_pic->height >> pd->subsampling_y;

        if (is_tip_pred) {
            pd->dst.buf    = cand_bf->pred_buf16[plane];
            pd->dst.stride = (int)cand_bf->pred_stride16;
            continue;
        }

        // Wire the 16-bit reference buffer for this plane
        pd->pre[0].buf0   = (uint16_t*)(ref_pic0->buffer[plane]);
        pd->pre[0].buf    = (uint16_t*)(ref_pic0->buffer[plane]);
        pd->pre[0].stride = (int)ref_pic0->stride[plane];
        pd->pre[0].width  = (int)ref_pic0->width >> pd->subsampling_x;
        pd->pre[0].height = (int)ref_pic0->height >> pd->subsampling_y;

        if (ref_pic1) {
            pd->pre[1].buf0   = (uint16_t*)(ref_pic1->buffer[plane]);
            pd->pre[1].buf    = (uint16_t*)(ref_pic1->buffer[plane]);
            pd->pre[1].stride = (int)ref_pic1->stride[plane];
            pd->pre[1].width  = (int)ref_pic1->width >> pd->subsampling_x;
            pd->pre[1].height = (int)ref_pic1->height >> pd->subsampling_y;
        }

        // Destination buffer (16-bit pred_buf16)
        pd->dst.buf    = cand_bf->pred_buf16[plane];
        pd->dst.stride = (int)cand_bf->pred_stride16;
    }

    // The 8-bit path for the supported predictions. MDS0 builds the luma ones straight into cand_bf->pred; the other
    // stages build them into cand_bf->pred and copy them to pred_buf16, the reverse of the conversion that ends the
    // 16-bit path. The interpolation filter search runs at 8 bits too.
    const int ifs_runs = ctx->mds_do_ifs && pcs->ppcs->av2_cm->features.interp_filter == SWITCHABLE &&
        av2_is_interp_needed(pcs->ppcs->av2_cm, xd) && !cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART];
    const int lbd = !hbd_md && ctx->encoder_bit_depth == SVT_EIGHT_BIT && !ctx->need_hbd_comp_mds3 &&
        (!ctx->luma_lbd_allowed || (plane_from == AVM_PLANE_Y && plane_to == AVM_PLANE_Y)) &&
        !(ibc_pred && (!ibc_mirror_y || (xd->mi[0]->morph_pred && plane_from != AVM_PLANE_Y))) &&
        av2_inter_lbd_supported(pcs->ppcs->av2_cm, xd);

    const int  bawp_stage = xd->mi[0]->bawp_flag[0] > 0 && !ibc_pred && !is_tip_pred;
    BUFFER_SET bawp_dst   = dst;
    if (bawp_stage && !lbd) {
        stage_bawp_window(ctx, xd, plane_from, plane_to, &bawp_dst);
    }
    const BUFFER_SET* pred_dst = bawp_stage ? &bawp_dst : &dst;

    if (is_interintra_pred(xd->mi[0])) {
        if (lbd) {
            svt_av2_copy_interintra_neighbors_lbd(ctx, pcs->ppcs->av2_cm, xd);
        } else {
            svt_av2_copy_interintra_neighbors(ctx, pcs->ppcs->av2_cm, xd);
        }
    }

    if (lbd) {
        struct buf_2d_lbd pre_lbd[MAX_MB_PLANE][2];
        memset(pre_lbd, 0, sizeof(pre_lbd));
        PictureBufferDesc* ibc_recon8 = NULL;
        BufferSetLbd       ibc_lbd_dst = {{NULL, NULL, NULL}, {0, 0, 0}};
        uint8_t            ibc_save8[MAX_MB_PLANE][64 * 64];
        if (ibc_pred) {
            svt_aom_get_recon_pic(pcs, &ibc_recon8, false);
            for (int plane = plane_from; plane <= plane_to; ++plane) {
                struct macroblockd_plane* pd           = &xd->plane[plane];
                uint8_t*                  plane_buf    = plane == 0 ? ibc_recon8->y_buffer
                                    : plane == 1                    ? ibc_recon8->u_buffer
                                                                    : ibc_recon8->v_buffer;
                const int                 plane_stride = plane == 0 ? ibc_recon8->y_stride
                                    : plane == 1                    ? ibc_recon8->u_stride
                                                                    : ibc_recon8->v_stride;
                const int                 pos_x = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
                const int                 pos_y = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
                const int                 bw    = pd->width;
                const int                 bh    = pd->height;
                uint8_t*                  blk   = plane_buf + (size_t)pos_y * plane_stride + pos_x;
                for (int r = 0; r < bh; ++r) {
                    svt_memcpy(ibc_save8[plane] + (size_t)r * bw, blk + (size_t)r * plane_stride, bw);
                }
                ibc_lbd_dst.plane[plane]    = blk;
                ibc_lbd_dst.stride[plane]   = plane_stride;
                pre_lbd[plane][0].buf0      = plane_buf;
                pre_lbd[plane][0].stride    = plane_stride;
            }
        }
        for (int ref = 0; ref < (ibc_pred ? 0 : 1 + (is_tip_pred || has_second_ref(xd->mi[0]))); ++ref) {
            const PictureBufferDesc* ref_pic8 = is_tip_pred
                ? get_tip_ref_pic8_buffer(pcs->ppcs->av2_cm->tip_ref.ref_frame_buffer[ref])
                : get_ref_pic8_buffer(pcs, cand->block_mi.ref_frame[ref]);
            pre_lbd[AVM_PLANE_Y][ref].buf0    = ref_pic8->y_buffer;
            pre_lbd[AVM_PLANE_Y][ref].stride  = ref_pic8->y_stride;
            pre_lbd[AVM_PLANE_U][ref].buf0    = ref_pic8->u_buffer;
            pre_lbd[AVM_PLANE_U][ref].stride  = ref_pic8->u_stride;
            pre_lbd[AVM_PLANE_V][ref].buf0    = ref_pic8->v_buffer;
            pre_lbd[AVM_PLANE_V][ref].stride  = ref_pic8->v_stride;
        }
        const BufferSetLbd lbd_dst = {
            {cand_bf->pred->y_buffer, cand_bf->pred->u_buffer, cand_bf->pred->v_buffer},
            {cand_bf->pred->y_stride, cand_bf->pred->u_stride, cand_bf->pred->v_stride},
        };
        BufferSetLbd bawp_lbd_dst = lbd_dst;
        if (bawp_stage) {
            stage_bawp_window_lbd(ctx, xd, plane_from, plane_to, &bawp_lbd_dst);
        }
        const BufferSetLbd* pred_lbd_dst = ibc_pred ? &ibc_lbd_dst : bawp_stage ? &bawp_lbd_dst : &lbd_dst;
        // Interpolation filter search (AVM), as below on the 16-bit path
        if (ifs_runs) {
            MACROBLOCK*        x         = ctx->av2x;
            PictureBufferDesc* input_pic = pcs->ppcs->enhanced_pic;
            const uint32_t     y_origin  = (uint32_t)ctx->blk_org_y * input_pic->y_stride + (uint32_t)ctx->blk_org_x;
            const uint32_t     uv_origin = ((uint32_t)ctx->round_origin_y >> 1) * input_pic->u_stride +
                ((uint32_t)ctx->round_origin_x >> 1);
            InterpSearchLbd ifs = {
                pred_lbd_dst,
                {{input_pic->y_buffer + y_origin, input_pic->u_buffer + uv_origin, input_pic->v_buffer + uv_origin},
                 {input_pic->y_stride, input_pic->u_stride, input_pic->v_stride}},
                pre_lbd,
            };
            HandleInterModeArgs ifs_args;
            ifs_args.interp_filter_stats_idx = 0;
            int64_t ifs_rd                   = INT64_MAX;
            int     ifs_switchable_rate      = 0;
            int     ifs_skip_build_pred      = 0;
            av2_interpolation_filter_search_lbd(x,
                                                pcs->ppcs->av2_cm,
                                                bsize,
                                                pred_lbd_dst,
                                                pred_lbd_dst,
                                                &ifs_rd,
                                                &ifs_switchable_rate,
                                                &ifs_skip_build_pred,
                                                &ifs_args,
                                                INT64_MAX,
                                                &ifs);
            const InterpFilter ifs_best   = xd->mi[0]->interp_fltr;
            cand->block_mi.interp_filters = av1_broadcast_interp_filter(ifs_best);
            cand->mbmi.interp_fltr        = ifs_best;
            cand_bf->fast_luma_rate += ifs_switchable_rate;
        }
        av2_enc_build_inter_predictor_lbd(pcs->ppcs->av2_cm,
                                          xd,
                                          xd->mi_row,
                                          xd->mi_col,
                                          pred_lbd_dst,
                                          pred_lbd_dst,
                                          bsize,
                                          plane_from,
                                          plane_to,
                                          pre_lbd);
        if (bawp_stage) {
            for (int plane = plane_from; plane <= plane_to; ++plane) {
                if (bawp_lbd_dst.plane[plane] == lbd_dst.plane[plane]) {
                    continue;
                }
                struct macroblockd_plane* pd = &xd->plane[plane];
                for (int r = 0; r < pd->height; ++r) {
                    svt_memcpy(lbd_dst.plane[plane] + (size_t)r * lbd_dst.stride[plane],
                               bawp_lbd_dst.plane[plane] + (size_t)r * bawp_lbd_dst.stride[plane],
                               (size_t)pd->width);
                }
            }
        }
        if (ibc_pred) {
            for (int plane = plane_from; plane <= plane_to; ++plane) {
                struct macroblockd_plane* pd      = &xd->plane[plane];
                const int                 bw      = pd->width;
                const int                 bh      = pd->height;
                const int                 mstride = ibc_lbd_dst.stride[plane];
                uint8_t*                  blk     = ibc_lbd_dst.plane[plane];
                uint8_t*                  out     = lbd_dst.plane[plane];
                for (int r = 0; r < bh; ++r) {
                    svt_memcpy(out + (size_t)r * lbd_dst.stride[plane], blk + (size_t)r * mstride, bw);
                }
                for (int r = 0; r < bh; ++r) {
                    svt_memcpy(blk + (size_t)r * mstride, ibc_save8[plane] + (size_t)r * bw, bw);
                }
                pd->dst.buf    = cand_bf->pred_buf16[plane];
                pd->dst.stride = (int)cand_bf->pred_stride16;
            }
            if (xd->mi[0]->morph_pred && ctx->recon_neigh_y) {
                apply_ibc_morph_pred_lbd(pcs,
                                         ctx,
                                         cand_bf,
                                         xd,
                                         bsize,
                                         ibc_recon8->y_buffer,
                                         ibc_recon8->y_stride,
                                         ibc_mirror_w,
                                         ibc_mirror_h);
            }
        }
        if (ctx->luma_lbd_allowed) {
            ctx->luma_lbd_used = true;
        } else {
            // The same per-plane footprint as the conversion that ends the 16-bit path
            for (int plane = plane_from; plane <= plane_to; ++plane) {
                svt_convert_8bit_to_16bit(lbd_dst.plane[plane],
                                          (uint32_t)lbd_dst.stride[plane],
                                          cand_bf->pred_buf16[plane],
                                          (uint32_t)cand_bf->pred_stride16,
                                          (uint32_t)xd->plane[plane].width,
                                          (uint32_t)xd->plane[plane].height);
            }
        }
        cand->mbmi.bawp_flag[0] = xd->mi[0]->bawp_flag[0];
        cand->mbmi.bawp_flag[1] = xd->mi[0]->bawp_flag[1];
        return SVT_ErrorNone;
    }

    // Interpolation filter search (AVM). Runs at the IFS MD stage on switchable frames.
    if (ctx->mds_do_ifs && pcs->ppcs->av2_cm->features.interp_filter == SWITCHABLE &&
        av2_is_interp_needed(pcs->ppcs->av2_cm, xd) && !cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART]) {
        MACROBLOCK*         x = ctx->av2x;
        HandleInterModeArgs ifs_args;
        ifs_args.interp_filter_stats_idx = 0;
        int64_t ifs_rd                   = INT64_MAX;
        int     ifs_switchable_rate      = 0;
        int     ifs_skip_build_pred      = 0;
        // tmp_dst == orig_dst == the 16-bit pred buffer: the search's ping-pong
        // scratch is throwaway because the final prediction is rebuilt below.
        av2_interpolation_filter_search(x,
                                        pcs->ppcs->av2_cm,
                                        bsize,
                                        pred_dst,
                                        pred_dst,
                                        &ifs_rd,
                                        &ifs_switchable_rate,
                                        &ifs_skip_build_pred,
                                        &ifs_args,
                                        INT64_MAX);
        const InterpFilter ifs_best   = xd->mi[0]->interp_fltr;
        cand->block_mi.interp_filters = av1_broadcast_interp_filter(ifs_best);
        cand->mbmi.interp_fltr        = ifs_best;
        cand_bf->fast_luma_rate += ifs_switchable_rate;
    }

    av2_enc_build_inter_predictor(pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, pred_dst, bsize, plane_from, plane_to);

    if (bawp_stage) {
        for (int plane = plane_from; plane <= plane_to; ++plane) {
            if (bawp_dst.plane[plane] == dst.plane[plane]) {
                continue;
            }
            struct macroblockd_plane* pd = &xd->plane[plane];
            for (int r = 0; r < pd->height; ++r) {
                svt_memcpy(cand_bf->pred_buf16[plane] + (size_t)r * cand_bf->pred_stride16,
                           bawp_dst.plane[plane] + (size_t)r * bawp_dst.stride[plane],
                           (size_t)pd->width * sizeof(uint16_t));
            }
            pd->dst.buf    = cand_bf->pred_buf16[plane];
            pd->dst.stride = (int)cand_bf->pred_stride16;
        }
    }

    if (ibc_pred) {
        for (int plane = plane_from; plane <= plane_to; ++plane) {
            struct macroblockd_plane* pd      = &xd->plane[plane];
            const int                 bw      = pd->width;
            const int                 bh      = pd->height;
            const int                 mstride = pd->dst.stride;
            uint16_t*                 blk     = pd->dst.buf;
            uint16_t*                 out     = cand_bf->pred_buf16[plane];
            for (int r = 0; r < bh; ++r) {
                svt_memcpy(out + (size_t)r * cand_bf->pred_stride16, blk + (size_t)r * mstride, bw * sizeof(uint16_t));
            }
            for (int r = 0; r < bh; ++r) {
                svt_memcpy(blk + (size_t)r * mstride, ibc_save[plane] + (size_t)r * bw, bw * sizeof(uint16_t));
            }
            pd->dst.buf    = cand_bf->pred_buf16[plane];
            pd->dst.stride = (int)cand_bf->pred_stride16;
        }
    }

    // Morph pred done outside av2_enc_build_inter_predictor because we need to use temporary buffers for the neighbour
    // recon (similar to CFL) as the prediction path is 16bit only.
    if (ibc_pred && xd->mi[0]->morph_pred && ibc_mirror_y &&
        (ctx->hbd_md ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y)) {
        apply_ibc_morph_pred(pcs, ctx, cand_bf, xd, bsize, ibc_mirror_y, ibc_mirror_ys, ibc_mirror_w, ibc_mirror_h);
    }

    //for 8b: Convert the 16-bit AVM prediction output  to the 8-bit  cand pred buffer
    //for 10b:Copy    the 16-bit AVM prediction output  to the 16-bit cand pred buffer
    //so that downstream rate/distortion logic can consume it normally.
    {
        const int is_16bit = !!hbd_md;
        for (int plane = plane_from; plane <= plane_to; ++plane) {
            // Use the same per-plane footprint the prediction was built with
            // (av2_enc_build_inter_predictor() passes xd->plane[plane].width/height). For a chroma
            // reference block whose chroma is merged with earlier sub-8x8 siblings, this is derived
            // from chroma_ref_info.bsize_base and is LARGER than the block's own bsize >> ss.
            const int pw = xd->plane[plane].width;
            const int ph = xd->plane[plane].height;
            if (is_16bit) {
                uint16_t*     dst16      = (uint16_t*)cand_bf->pred->buffer[plane];
                const int32_t dst_stride = cand_bf->pred->stride[plane];
                for (int r = 0; r < ph; ++r) {
                    svt_memcpy(&dst16[r * dst_stride],
                               &cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                               (size_t)pw * sizeof(uint16_t));
                }
            } else {
                svt_convert_16bit_to_8bit(cand_bf->pred_buf16[plane],
                                          (uint32_t)cand_bf->pred_stride16,
                                          cand_bf->pred->buffer[plane],
                                          (uint32_t)cand_bf->pred->stride[plane],
                                          (uint32_t)pw,
                                          (uint32_t)ph);
            }
        }
    }
    cand->mbmi.bawp_flag[0] = xd->mi[0]->bawp_flag[0];
    cand->mbmi.bawp_flag[1] = xd->mi[0]->bawp_flag[1];
    return SVT_ErrorNone;
}
