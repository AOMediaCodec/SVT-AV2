/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "enc_cdef.h"
#include <stdint.h>
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "rd_cost.h"
#include "rc_process.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "avm_compat/av2/encoder/pickcdef.h"
#include "av1_common.h"
#include "avm_compat/av2/encoder/rd.h" // av2_compute_rd_mult (== av2_compute_rd_mult_based_on_qindex here)

// build a highbd YV12 wrapping a fresh 16-bit shadow (mi-aligned).
static void cdef_build_yv12(YV12_BUFFER_CONFIG* y, AV2_COMMON* cm, int num_planes, int mi_cols, int mi_rows) {
    memset(y, 0, sizeof(*y));
    y->subsampling_x      = cm->seq_params.subsampling_x;
    y->subsampling_y      = cm->seq_params.subsampling_y;
    y->bit_depth          = cm->seq_params.bit_depth;
    const int luma_stride = ((mi_cols << MI_SIZE_LOG2) + 15) & ~15;
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv        = pli > 0;
        const int ss_x         = is_uv ? cm->seq_params.subsampling_x : 0;
        const int ss_y         = is_uv ? cm->seq_params.subsampling_y : 0;
        const int stride       = luma_stride >> ss_x;
        const int height       = (mi_rows << MI_SIZE_LOG2) >> ss_y;
        const int width        = (mi_cols << MI_SIZE_LOG2) >> ss_x;
        y->strides[is_uv]      = stride;
        y->widths[is_uv]       = width;
        y->heights[is_uv]      = height;
        y->crop_widths[is_uv]  = width;
        y->crop_heights[is_uv] = height;
        y->buffers[pli]        = (uint16_t*)svt_aom_malloc(sizeof(uint16_t) * (size_t)stride * height);
        memset(y->buffers[pli], 0, sizeof(uint16_t) * (size_t)stride * height);
    }
}

// Load one recon/source plane into a 16-bit YV12 plane.
static void cdef_load_plane(YV12_BUFFER_CONFIG* y, PictureBufferDesc* pic, int pli, bool is_16bit) {
    const int is_uv      = pli > 0;
    const int stride     = y->strides[is_uv];
    const int height     = y->heights[is_uv];
    const int src_stride = pic->stride[pli];
    const int load_w     = AOMMIN(stride, src_stride);
    if (is_16bit) {
        const uint16_t* s = (const uint16_t*)pic->buffer[pli];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&y->buffers[pli][(size_t)r * stride], &s[(size_t)r * src_stride], sizeof(uint16_t) * load_w);
        }
    } else {
        const uint8_t* s = pic->buffer[pli];
        for (int r = 0; r < height; r++) {
            for (int c = 0; c < load_w; c++) {
                y->buffers[pli][(size_t)r * stride + c] = s[(size_t)r * src_stride + c];
            }
        }
    }
}

/*
Apply CDEF to the reconstructed frame using the per-block strengths chosen during
the CDEF search. The filter works on 16-bit samples and needs its own scratch
buffers + a block context, so this:
  1. builds a 16-bit shadow of the recon and loads the recon into it;
  2. allocates the CDEF scratch buffers + a throwaway block context, then filters
     the shadow in place (dst planes are set from the shadow via av2_setup_dst_planes);
  3. writes the filtered shadow back to the recon and frees everything.
*/
void svt_av2_cdef_frame(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs      = pcs->ppcs;
    AV2_COMMON*              av2cm     = ppcs->av2_cm;
    CdefInfo* const          cdef_info = &av2cm->cdef_info;
    bool                     is_16bit  = scs->is_16bit_pipeline;

    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

    const int num_planes  = av1_num_planes(&scs->seq_header.color_config);
    const int mi_cols     = av2cm->mi_params.mi_cols;
    const int mi_rows     = av2cm->mi_params.mi_rows;
    const int luma_stride = ALIGN_POWER_OF_TWO(mi_cols << MI_SIZE_LOG2, 4);
    const int num_bufs    = 3;

    // 1. Build a 16-bit YV12 shadow of the recon and load the recon into it.
    YV12_BUFFER_CONFIG shadow;
    cdef_build_yv12(&shadow, av2cm, num_planes, mi_cols, mi_rows);
    for (int pli = 0; pli < num_planes; pli++) {
        cdef_load_plane(&shadow, recon_pic, pli, is_16bit);
    }

    // 2. Allocate the CDEF scratch buffers + throwaway block context, then apply in place.
    SVT_MALLOC_NO_CHECK(cdef_info->srcbuf, sizeof(*cdef_info->srcbuf) * CDEF_INBUF_SIZE);
    for (int plane = 0; plane < num_planes; plane++) {
        const int shift = plane == AVM_PLANE_Y ? 0 : av2cm->seq_params.subsampling_x;
        SVT_MALLOC_NO_CHECK(
            cdef_info->linebuf[plane],
            sizeof(*cdef_info->linebuf[plane]) * num_bufs * (CDEF_VBORDER << 1) * (luma_stride >> shift));
        const int block_height = (CDEF_BLOCKSIZE << (MI_SIZE_LOG2 - shift)) * 2 * CDEF_VBORDER;
        SVT_MALLOC_NO_CHECK(cdef_info->colbuf[plane], sizeof(*cdef_info->colbuf[plane]) * block_height * CDEF_HBORDER);
    }

    MACROBLOCKD* xd = NULL;
    SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
    for (int plane = 0; plane < num_planes; plane++) {
        // av2_setup_dst_planes (in av2_cdef_frame) reads these to point dst at the shadow.
        xd->plane[plane].subsampling_x = plane ? av2cm->seq_params.subsampling_x : 0;
        xd->plane[plane].subsampling_y = plane ? av2cm->seq_params.subsampling_y : 0;
    }

    av2_cdef_frame(&shadow, av2cm, xd, av2_cdef_init_fb_row);

    SVT_FREE(xd);
    SVT_FREE(cdef_info->srcbuf);
    for (int plane = 0; plane < num_planes; plane++) {
        SVT_FREE(cdef_info->linebuf[plane]);
        SVT_FREE(cdef_info->colbuf[plane]);
    }

    // 3. Write the filtered shadow back to the recon and free it.
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv      = pli > 0;
        const int stride     = shadow.strides[is_uv];
        const int height     = shadow.heights[is_uv];
        const int rec_stride = recon_pic->stride[pli];
        const int store_w    = AOMMIN(stride, rec_stride);
        if (is_16bit) {
            uint16_t* rec = (uint16_t*)recon_pic->buffer[pli];
            for (int r = 0; r < height; r++) {
                svt_memcpy(
                    &rec[(size_t)r * rec_stride], &shadow.buffers[pli][(size_t)r * stride], sizeof(uint16_t) * store_w);
            }
        } else {
            uint8_t* rec = recon_pic->buffer[pli];
            for (int r = 0; r < height; r++) {
                for (int c = 0; c < store_w; c++) {
                    rec[(size_t)r * rec_stride + c] = (uint8_t)shadow.buffers[pli][(size_t)r * stride + c];
                }
            }
        }
        svt_aom_free(shadow.buffers[pli]);
    }
}

/*
Search one segment for the best CDEF strengths: for each 64x64 filter block in this
segment's range, measure the per-strength distortion of the recon against the source
and store it in the shared per-block arrays for the joint decision done in the finish.
*/
void svt_av2_cdef_search(SequenceControlSet* scs, PictureControlSet* pcs, uint32_t segment_index) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    AV2_COMMON*              av2cm    = ppcs->av2_cm;
    bool                     is_16bit = scs->is_16bit_pipeline;
    FrameHeader*             frm_hdr  = &ppcs->frm_hdr;

    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);
    PictureBufferDesc* input_pic = is_16bit ? pcs->input_frame16bit : ppcs->enhanced_pic;

    const int num_planes = av1_num_planes(&scs->seq_header.color_config);
    const int mi_cols    = av2cm->mi_params.mi_cols;
    const int mi_rows    = av2cm->mi_params.mi_rows;

    // 1. Build 16-bit shadows of the recon (to filter) and source (reference).
    YV12_BUFFER_CONFIG frame, ref; // frame = recon (to filter), ref = source
    cdef_build_yv12(&frame, av2cm, num_planes, mi_cols, mi_rows);
    cdef_build_yv12(&ref, av2cm, num_planes, mi_cols, mi_rows);
    for (int pli = 0; pli < num_planes; pli++) {
        cdef_load_plane(&frame, recon_pic, pli, is_16bit);
        cdef_load_plane(&ref, input_pic, pli, is_16bit);
    }

    // 2. Set up a throwaway block context and the RD lambda.
    MACROBLOCKD* xd = NULL;
    SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
    for (int pli = 0; pli < num_planes; pli++) {
        xd->plane[pli].subsampling_x = pli ? av2cm->seq_params.subsampling_x : 0;
        xd->plane[pli].subsampling_y = pli ? av2cm->seq_params.subsampling_y : 0;
    }

    const int full_lambda = av2_compute_rd_mult(av2cm, frm_hdr->quantization_params.base_q_idx);

    // 3. Compute this segment's filter-block range, run the per-segment search into
    //    the shared per-block arrays, then free.
    uint32_t       x_seg, y_seg;
    const uint32_t b64_w = (ppcs->aligned_width + 64 - 1) / 64;
    const uint32_t b64_h = (ppcs->aligned_height + 64 - 1) / 64;
    SEGMENT_CONVERT_IDX_TO_XY(segment_index, x_seg, y_seg, pcs->cdef_segments_column_count);
    const uint32_t fbc_start = SEGMENT_START_IDX(x_seg, b64_w, pcs->cdef_segments_column_count);
    const uint32_t fbc_end   = SEGMENT_END_IDX(x_seg, b64_w, pcs->cdef_segments_column_count);
    const uint32_t fbr_start = SEGMENT_START_IDX(y_seg, b64_h, pcs->cdef_segments_row_count);
    const uint32_t fbr_end   = SEGMENT_END_IDX(y_seg, b64_h, pcs->cdef_segments_row_count);

    CdefSearchContext ctx;
    ctx.mse[0] = pcs->mse_seg[0];
    ctx.mse[1] = pcs->mse_seg[1];
    ctx.skip   = pcs->skip_cdef_seg;
    av2_cdef_search(&frame,
                    &ref,
                    av2cm,
                    xd,
                    (CDEF_PICK_METHOD)ppcs->cdef_search_ctrls.cdef_pick_method,
                    (int)full_lambda,
                    &ctx,
                    (int)fbc_start,
                    (int)fbc_end,
                    (int)fbr_start,
                    (int)fbr_end);

    SVT_FREE(xd);
    for (int pli = 0; pli < num_planes; pli++) {
        svt_aom_free(frame.buffers[pli]);
        svt_aom_free(ref.buffers[pli]);
    }
}

/*
Finalize CDEF for the frame (runs once, after every segment has been searched): from
the collected per-block distortion, run the joint strength RD search and write the
chosen strengths per superblock — or take a frame-level shortcut when enabled.
*/
void svt_av2_cdef_finish(PictureControlSet* pcs) {
    PictureParentControlSet* ppcs              = pcs->ppcs;
    AV2_COMMON*              av2cm             = ppcs->av2_cm;
    FrameHeader*             frm_hdr           = &ppcs->frm_hdr;
    CdefSearchControls*      cdef_search_ctrls = &ppcs->cdef_search_ctrls;

    CdefSearchContext ctx;
    ctx.mse[0]            = pcs->mse_seg[0];
    ctx.mse[1]            = pcs->mse_seg[1];
    ctx.skip              = pcs->skip_cdef_seg;
    const int full_lambda = av2_compute_rd_mult(av2cm, frm_hdr->quantization_params.base_q_idx);

    // 1a. QP shortcut: derive the strengths from the frame QP, no per-block search.
    if (cdef_search_ctrls->use_qp_strength) {
        av2_cdef_finish(av2cm, CDEF_PICK_FROM_Q, full_lambda, &ctx);
        return;
    }
    // 1b. Reference-strength shortcut: reuse a reference frame's chosen strengths.
    if (cdef_search_ctrls->use_reference_cdef_fs) {
        const int32_t nvfb       = (av2cm->mi_params.mi_rows + MI_SIZE_64X64 - 1) / MI_SIZE_64X64;
        const int32_t nhfb       = (av2cm->mi_params.mi_cols + MI_SIZE_64X64 - 1) / MI_SIZE_64X64;
        const int32_t av2_stride = av2cm->mi_params.mi_stride;
        for (int32_t r = 0; r < nvfb; ++r) {
            for (int32_t c = 0; c < nhfb; ++c) {
                MB_MODE_INFO* am = av2cm->mi_params.mi_grid_base[(MI_SIZE_64X64 * r) * av2_stride + MI_SIZE_64X64 * c];
                if (am) {
                    am->cdef_strength = 0;
                }
            }
        }
        av2cm->cdef_info.nb_cdef_strengths    = 1;
        av2cm->cdef_info.cdef_damping         = 3 + (frm_hdr->quantization_params.base_q_idx >> 6);
        av2cm->cdef_info.cdef_strengths[0]    = cdef_search_ctrls->pred_y_f;
        av2cm->cdef_info.cdef_uv_strengths[0] = cdef_search_ctrls->pred_uv_f;
        av2cm->cdef_info.cdef_frame_enable    = (cdef_search_ctrls->pred_y_f || cdef_search_ctrls->pred_uv_f) ? 1 : 0;
        return;
    }

    // 2. Full joint strength search over the collected per-block distortion.
    av2_cdef_finish(av2cm, (CDEF_PICK_METHOD)cdef_search_ctrls->cdef_pick_method, full_lambda, &ctx);
}
