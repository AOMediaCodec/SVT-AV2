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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "enc_ccso.h"
#include <stdint.h>
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "avm_compat/av2/common/ccso.h"
#include "avm_compat/av2/encoder/pickccso.h"
#include "avm_compat/av2/common/reconinter.h"
#include "av1_common.h"
#include "avm_compat/av2/encoder/rd.h"
#include "enc_inter_prediction.h"

// Per-plane 16-bit shadow dimensions (mi-aligned stride + height) for the given plane.
static void ccso_plane_dims(AV2_COMMON* cm, int pli, int mi_cols, int mi_rows, int* stride, int* height) {
    const int is_uv       = pli > 0;
    const int ss_x        = is_uv ? cm->seq_params.subsampling_x : 0;
    const int ss_y        = is_uv ? cm->seq_params.subsampling_y : 0;
    const int luma_stride = ((mi_cols << MI_SIZE_LOG2) + 15) & ~15;
    *stride               = luma_stride >> ss_x;
    *height               = (mi_rows << MI_SIZE_LOG2) >> ss_y;
}

// Wrap existing 16-bit plane buffers in a highbd YV12.
static void ccso_wrap_yv12(YV12_BUFFER_CONFIG* y, AV2_COMMON* cm, uint16_t* const buffers[3], int num_planes,
                           int mi_cols, int mi_rows) {
    memset(y, 0, sizeof(*y));
    y->subsampling_x = cm->seq_params.subsampling_x;
    y->subsampling_y = cm->seq_params.subsampling_y;
    y->bit_depth     = cm->seq_params.bit_depth;
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv = pli > 0;
        int       stride, height;
        ccso_plane_dims(cm, pli, mi_cols, mi_rows, &stride, &height);
        const int width        = (mi_cols << MI_SIZE_LOG2) >> (is_uv ? cm->seq_params.subsampling_x : 0);
        y->strides[is_uv]      = stride;
        y->widths[is_uv]       = width;
        y->heights[is_uv]      = height;
        y->crop_widths[is_uv]  = width;
        y->crop_heights[is_uv] = height;
        y->buffers[pli]        = buffers[pli];
    }
}

static bool ccso_frame_enabled(AV2_COMMON* av2cm) {
    return !av2cm->features.coded_lossless && !av2cm->bru.frame_inactive_flag &&
        !av2cm->bridge_frame_info.is_bridge_frame && av2cm->features.tip_frame_mode != TIP_FRAME_AS_OUTPUT &&
        av2cm->seq_params.enable_ccso;
}

// Allocate per-plane CCSO unit on/off maps (sb_filter_control) of a frame buffer's CcsoInfo. Allocated once per buffer
// and reused for every frame.
SvtErrorType svt_aom_ccso_alloc_frame_info(CcsoInfo* info, uint32_t mi_rows, uint32_t mi_cols) {
    const int    min_unit_mi = 1 << (6 - MI_SIZE_LOG2);
    const size_t count       = (size_t)((mi_rows + min_unit_mi - 1) / min_unit_mi) *
        ((mi_cols + min_unit_mi - 1) / min_unit_mi);
    for (int pli = 0; pli < 3; pli++) {
        SVT_FREE(info->sb_filter_control[pli]);
        SVT_CALLOC_ARRAY(info->sb_filter_control[pli], count);
    }
    return SVT_ErrorNone;
}

void svt_aom_ccso_free_frame_info(CcsoInfo* info) {
    for (int pli = 0; pli < 3; pli++) {
        SVT_FREE(info->sb_filter_control[pli]);
    }
}

/*
Copy the pre-CDEF luma plane, padded by CCSO_PADDING_SIZE on every side, into pcs->ccso_ext_rec_y: from
cdef_shadow_recon, or for 8-bit encodes from the 8-bit recon (which the CDEF apply has not written yet) into
pcs->ccso_ext_rec_y8.
*/
void svt_aom_ccso_build_ext_rec_y(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    AV2_COMMON*              av2cm    = ppcs->av2_cm;
    bool                     is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    if (!ccso_frame_enabled(av2cm) || !(scs->seq_header.cdef_level && pcs->ppcs->cdef_level)) {
        pcs->ccso_ext_rec_y  = NULL;
        pcs->ccso_ext_rec_y8 = NULL;
        return;
    }

    const int mi_cols = av2cm->mi_params.mi_cols;
    const int mi_rows = av2cm->mi_params.mi_rows;

    int stride, height;
    ccso_plane_dims(av2cm, AVM_PLANE_Y, mi_cols, mi_rows, &stride, &height);

    const int width      = mi_cols << MI_SIZE_LOG2;
    const int ext_stride = width + (CCSO_PADDING_SIZE << 1);
    const int ext_height = height + (CCSO_PADDING_SIZE << 1);
    if (!is_16bit) {
        uint16_t* const    no_buffers[3] = {NULL, NULL, NULL};
        YV12_BUFFER_CONFIG luma_wrap; // the plane size only
        ccso_wrap_yv12(&luma_wrap, av2cm, no_buffers, 1, mi_cols, mi_rows);
        const size_t ext_size = sizeof(*pcs->ccso_ext_rec_y8) * (size_t)ext_stride * ext_height;
        SVT_MALLOC_NO_CHECK(pcs->ccso_ext_rec_y8, ext_size);
        memset(pcs->ccso_ext_rec_y8, 0, ext_size);

        PictureBufferDesc* recon_pic;
        svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);
        const uint8_t* rec_y      = recon_pic->buffer[AVM_PLANE_Y];
        const int      rec_stride = recon_pic->stride[AVM_PLANE_Y];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&pcs->ccso_ext_rec_y8[(size_t)(r + CCSO_PADDING_SIZE) * ext_stride + CCSO_PADDING_SIZE],
                       &rec_y[(size_t)r * rec_stride],
                       width);
        }
        extend_ccso_border_lbd(&luma_wrap, pcs->ccso_ext_rec_y8, CCSO_PADDING_SIZE);
        return;
    }

    YV12_BUFFER_CONFIG luma_wrap;
    ccso_wrap_yv12(&luma_wrap, av2cm, pcs->cdef_shadow_recon, 1, mi_cols, mi_rows);

    const size_t ext_size = sizeof(*pcs->ccso_ext_rec_y) * (size_t)ext_stride * ext_height;
    SVT_MALLOC_NO_CHECK(pcs->ccso_ext_rec_y, ext_size);
    memset(pcs->ccso_ext_rec_y, 0, ext_size);

    const uint16_t* rec_y = pcs->cdef_shadow_recon[AVM_PLANE_Y];
    for (int r = 0; r < height; r++) {
        for (int c = 0; c < width; c++) {
            pcs->ccso_ext_rec_y[(r + CCSO_PADDING_SIZE) * ext_stride + c + CCSO_PADDING_SIZE] = rec_y[r * stride + c];
        }
    }
    extend_ccso_border(&luma_wrap, pcs->ccso_ext_rec_y, CCSO_PADDING_SIZE);
}

void svt_aom_ccso_free_ext_rec_y(PictureControlSet* pcs) {
    SVT_FREE(pcs->ccso_ext_rec_y);
    SVT_FREE(pcs->ccso_ext_rec_y8);
}

void svt_aom_ccso_free_pcs_buffers(PictureControlSet* pcs) {
    svt_ccso_ctx_free(&pcs->ccso_ctx);
    svt_aom_ccso_free_frame_info(&pcs->avm_ref_buf.ccso_info);
}

/*
Search + apply CCSO for the whole frame:
  1. run ccso_search() then ccso_frame();
  4. write the filtered shadow back into SVT's actual recon buffer.
8-bit encodes search on their 8-bit recon and source and filter the 8-bit recon in place (nothing to write back).
*/
void svt_av2_ccso_search_and_frame(SequenceControlSet* scs, PictureControlSet* pcs, void* xd_ptr) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    AV2_COMMON*              av2cm    = ppcs->av2_cm;
    FrameHeader*             frm_hdr  = &ppcs->frm_hdr;
    bool                     is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    const bool               has_ext  = is_16bit ? pcs->ccso_ext_rec_y != NULL : pcs->ccso_ext_rec_y8 != NULL;

    if (!ccso_frame_enabled(av2cm) || !has_ext) {
        // CCSO not enabled for this frame and so later frames must not reuse its filters
        if (av2cm->cur_frame) {
            for (int pli = 0; pli < CCSO_NUM_COMPONENTS; pli++) {
                av2cm->cur_frame->ccso_info.ccso_enable[pli] = 0;
            }
        }
        return;
    }

    const int num_planes = av1_num_planes(&scs->seq_header.color_config);
    const int mi_cols    = av2cm->mi_params.mi_cols;
    const int mi_rows    = av2cm->mi_params.mi_rows;

    // Set mbmi->local_ccso_blk_flag = 1 for every coded block
    for (int mi_row = 0; mi_row < mi_rows; mi_row++) {
        for (int mi_col = 0; mi_col < mi_cols; mi_col++) {
            MB_MODE_INFO* mbmi = av2cm->mi_params.mi_grid_base[get_mi_grid_idx(&av2cm->mi_params, mi_row, mi_col)];
            if (mbmi) {
                mbmi->local_ccso_blk_flag = 1;
            }
        }
    }

    // 1. Wrap the post-CDEF recon shadow; ccso_frame() filters it in place. 8-bit encodes (which have freed the
    //    shadows) wrap the plane sizes only and set the 8-bit views of the planes on their 8-bit recon.
    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);
    uint16_t* const    no_buffers[3] = {NULL, NULL, NULL};
    YV12_BUFFER_CONFIG recon16;
    ccso_wrap_yv12(&recon16, av2cm, is_16bit ? pcs->cdef_shadow_recon : no_buffers, num_planes, mi_cols, mi_rows);

    MACROBLOCKD* xd = (MACROBLOCKD*)xd_ptr;
    memset(xd, 0, sizeof(*xd));
    xd->bd = av2cm->seq_params.bit_depth;
    for (int pli = 0; pli < num_planes; pli++) {
        xd->plane[pli].subsampling_x = pli ? av2cm->seq_params.subsampling_x : 0;
        xd->plane[pli].subsampling_y = pli ? av2cm->seq_params.subsampling_y : 0;
    }
    av2_setup_dst_planes(xd->plane, &recon16, 0, 0, 0, num_planes, NULL);
    if (!is_16bit) {
        for (int pli = 0; pli < num_planes; pli++) {
            xd->plane[pli].dst.buf8    = recon_pic->buffer[pli];
            xd->plane[pli].dst.stride8 = recon_pic->stride[pli];
        }
    }

    // 2. The search reads the unfiltered post-CDEF recon and the source in place, in the recon and source shadows:
    //    nothing writes them until the apply below, which runs after the whole search. 8-bit encodes: in their 8-bit
    //    recon and source.
    uint16_t* rec_uv[MAX_MB_PLANE]        = {NULL};
    uint16_t* org_uv[MAX_MB_PLANE]        = {NULL};
    uint8_t*  rec_uv8[MAX_MB_PLANE]       = {NULL};
    uint8_t*  org_uv8[MAX_MB_PLANE]       = {NULL};
    int       rec_uv_stride[MAX_MB_PLANE] = {0};
    int       org_uv_stride[MAX_MB_PLANE] = {0};
    for (int pli = 0; pli < num_planes; pli++) {
        if (is_16bit) {
            int src_stride, src_height_unused;
            ccso_plane_dims(av2cm, pli, mi_cols, mi_rows, &src_stride, &src_height_unused);
            rec_uv[pli]        = xd->plane[pli].dst.buf;
            rec_uv_stride[pli] = xd->plane[pli].dst.stride;
            org_uv[pli]        = pcs->cdef_shadow_src[pli];
            org_uv_stride[pli] = src_stride;
        } else {
            rec_uv8[pli]       = xd->plane[pli].dst.buf8;
            rec_uv_stride[pli] = xd->plane[pli].dst.stride8;
            org_uv8[pli]       = ppcs->enhanced_pic->buffer[pli];
            org_uv_stride[pli] = ppcs->enhanced_pic->stride[pli];
        }
    }

    // 3. Search + apply CCSO
    CcsoInfo* cur_frame_ccso_info = &av2cm->cur_frame->ccso_info;

    const int        full_lambda = av2_compute_rd_mult(av2cm, frm_hdr->quantization_params.base_q_idx);
    const CcsoCtrls* ccso_ctrls  = &pcs->ppcs->ccso_ctrls;
    ccso_search(av2cm,
                xd,
                &recon16,
                cur_frame_ccso_info,
                full_lambda,
                pcs->ccso_ext_rec_y,
                rec_uv,
                rec_uv_stride,
                org_uv,
                org_uv_stride,
                pcs->ccso_ext_rec_y8,
                rec_uv8,
                org_uv8,
                (bool)frm_hdr->error_resilient_mode,
                ccso_ctrls->ccso_param_reuse,
                ccso_ctrls->ccso_reuse_bo_class_stats,
                ccso_ctrls->ccso_eo_band_mask,
                ccso_ctrls->ccso_terminate_search_luma_pass_count,
                ccso_ctrls->ccso_terminate_search_chroma_pass_count,
                ccso_ctrls->ccso_ranked_search,
                ccso_ctrls->ccso_early_termination,
                ccso_ctrls->ccso_luma_bypass,
                ccso_ctrls->ccso_max_band_candidates,
                ccso_ctrls->ccso_dist_from_stats,
                &pcs->ccso_ctx);

    if (!is_16bit) {
        // The 8-bit recon is filtered in place
        ccso_frame_lbd(&recon16, av2cm, xd, pcs->ccso_ext_rec_y8);
        return;
    }
    ccso_frame(&recon16, av2cm, xd, pcs->ccso_ext_rec_y);

#if CCSO_RECON_CHECK_ENABLED
    // After CCSO: SSD of post-filter reconstruction (xd->plane[].dst.buf now
    // reflects the filtered picture, since ccso_frame modifies recon16 in place).
    for (int pli = 0; pli < num_planes; pli++) {
        const int pic_height = xd->plane[pli].dst.height;
        const int pic_width  = xd->plane[pli].dst.width;
        const int dst_stride = xd->plane[pli].dst.stride;
        uint64_t  ssd_after  = 0;
        for (int r = 0; r < pic_height; r++) {
            for (int c = 0; c < pic_width; c++) {
                const int64_t diff = (int64_t)xd->plane[pli].dst.buf[r * dst_stride + c] -
                    (int64_t)org_uv[pli][r * org_uv_stride[pli] + c];
                ssd_after += (uint64_t)(diff * diff);
            }
        }
        fprintf(stderr,
                "[CCSO_RECON_CHECK] frame=%d plane=%d ccso_enable=%d ssd_after=%llu\n",
                av2cm->current_frame.display_order_hint,
                pli,
                av2cm->ccso_info.ccso_enable[pli],
                (unsigned long long)ssd_after);
    }
#endif

    // 4. Write the filtered shadow back to SVT's actual recon buffer (10-bit encodes: 16 -> 16)
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv      = pli > 0;
        const int stride     = recon16.strides[is_uv];
        const int height     = recon16.heights[is_uv];
        const int rec_stride = recon_pic->stride[pli];
        const int store_w    = AOMMIN(stride, rec_stride);
        uint16_t* src16      = recon16.buffers[pli];
        uint16_t* rec        = (uint16_t*)recon_pic->buffer[pli];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&rec[(size_t)r * rec_stride], &src16[(size_t)r * stride], sizeof(uint16_t) * store_w);
        }
    }
}
