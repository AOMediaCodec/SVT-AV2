/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#include <string.h>

#include "enc_gdf.h"
#include "enc_rest.h"
#include "pic_buffer_desc.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "enc_inter_prediction.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/restoration.h"
#include "avm_compat/av2/common/gdf.h"

// Border so GDF's out-of-frame reads/writes land in padding, not past the buffer (same technique as LR's shadow pad).
#define GDF_SHADOW_PAD (MAX_MIB_SIZE * MI_SIZE)
// Plane origin (0,0) inside the pad: top pad rows + left pad cols.
#define GDF_SHADOW_ORIGIN(base, stride) ((base) + (size_t)GDF_SHADOW_PAD * (stride) + GDF_SHADOW_PAD)

// GDF's luma shadow stride (SB-aligned, padded) and height; cm is unused, kept only so this
// matches gdf_wrap_yv12's parameter list.
static void gdf_plane_dims(AV2_COMMON* cm, int mi_cols, int mi_rows, int* stride, int* height) {
    (void)cm;
    const int luma_stride = ((mi_cols << MI_SIZE_LOG2) + 15) & ~15;
    *stride                = GDF_SHADOW_PAD + luma_stride + GDF_SHADOW_PAD;
    *height                = mi_rows << MI_SIZE_LOG2;
}

// Wrap the luma shadow buffer in a YV12_BUFFER_CONFIG for the GDF code (no pixel copy). GDF is
// luma-only, so unlike LR's lr_wrap_yv12 this fills plane 0 only.
static void gdf_wrap_yv12(YV12_BUFFER_CONFIG* y, AV2_COMMON* cm, uint16_t* luma_shadow, int mi_cols, int mi_rows) {
    memset(y, 0, sizeof(*y));
    y->subsampling_x = cm->seq_params.subsampling_x;
    y->subsampling_y = cm->seq_params.subsampling_y;
    y->bit_depth     = cm->seq_params.bit_depth;
    int stride, height;
    gdf_plane_dims(cm, mi_cols, mi_rows, &stride, &height);
    y->strides[0] = stride;
    y->widths[0]  = mi_cols << MI_SIZE_LOG2;
    y->heights[0] = height;
    y->buffers[0] = GDF_SHADOW_ORIGIN(luma_shadow, stride);
}

// Bridge the saved stripe boundaries into av2cm->rst_info[0].boundaries (the two structs differ:
// uint8_t*/no count vs uint16_t*/num_stripes) — same technique as LR's lr_bridge_boundaries,
// luma-only (plane 0) since GDF only filters luma.
static void gdf_bridge_boundaries(AV2_COMMON* av2cm, PictureControlSet* pcs, bool is_16bit) {
    const int                             mi_rows     = av2cm->mi_params.mi_rows;
    const int                             ext_h       = SV1_RESTORATION_UNIT_OFFSET + (mi_rows << MI_SIZE_LOG2);
    const int                             num_stripes = (ext_h + 63) / 64;
    const Sv1RestorationStripeBoundaries* av1b        = &pcs->rst_info[0].boundaries;
    RestorationStripeBoundaries*          av2b        = &av2cm->rst_info[0].boundaries;
    const int                             stride      = av1b->stripe_boundary_stride;
    av2b->stripe_boundary_stride                      = stride;
    av2b->num_stripes                                 = num_stripes;
    if (is_16bit) {
        av2b->stripe_boundary_above = (uint16_t*)av1b->stripe_boundary_above;
        av2b->stripe_boundary_below = (uint16_t*)av1b->stripe_boundary_below;
        av2b->stripe_boundary_size  = av1b->stripe_boundary_size;
    } else {
        const size_t n = (size_t)num_stripes * SV1_RESTORATION_CTX_VERT * stride;
        uint16_t*    a16;
        uint16_t*    b16;
        SVT_MALLOC_NO_CHECK(a16, n * sizeof(uint16_t));
        SVT_MALLOC_NO_CHECK(b16, n * sizeof(uint16_t));
        const uint8_t* a8 = av1b->stripe_boundary_above;
        const uint8_t* b8 = av1b->stripe_boundary_below;
        for (size_t k = 0; k < n; k++) {
            a16[k] = a8[k];
            b16[k] = b8[k];
        }
        av2b->stripe_boundary_above = a16;
        av2b->stripe_boundary_below = b16;
        av2b->stripe_boundary_size  = (int)(n * sizeof(uint16_t));
    }
}

// Free the widened 16-bit boundary buffers from gdf_bridge_boundaries (8-bit pipeline only; the
// 16-bit pipeline aliases the original buffers directly, so there's nothing to free there).
static void gdf_free_bridged_boundaries(AV2_COMMON* av2cm, bool is_16bit) {
    if (is_16bit) {
        return;
    }
    RestorationStripeBoundaries* av2b = &av2cm->rst_info[0].boundaries;
    SVT_FREE(av2b->stripe_boundary_above);
    SVT_FREE(av2b->stripe_boundary_below);
}

void svt_av2_gdf_frame(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs  = pcs->ppcs;
    AV2_COMMON*              av2cm = ppcs->av2_cm;

    if (!is_gdf_enabled(av2cm)) {
        return;
    }

    bool               is_16bit = scs->is_16bit_pipeline;
    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

    const int mi_cols = av2cm->mi_params.mi_cols;
    const int mi_rows = av2cm->mi_params.mi_rows;
    int       stride, height;
    gdf_plane_dims(av2cm, mi_cols, mi_rows, &stride, &height);

    YV12_BUFFER_CONFIG gdf_luma;
    gdf_wrap_yv12(&gdf_luma, av2cm, pcs->lr_shadow_recon[0], mi_cols, mi_rows);
    gdf_bridge_boundaries(av2cm, pcs, is_16bit);

    RefCntBuffer gdf_cur_frame;
    memset(&gdf_cur_frame, 0, sizeof(gdf_cur_frame));
    gdf_cur_frame.buf             = gdf_luma;
    RefCntBuffer* saved_cur_frame = av2cm->cur_frame;
    av2cm->cur_frame              = &gdf_cur_frame;

    gdf_copy_guided_frame(av2cm);
    gdf_filter_frame(av2cm);
    gdf_free_guided_frame(av2cm);

    av2cm->cur_frame = saved_cur_frame;
    gdf_free_bridged_boundaries(av2cm, is_16bit);

    const int rec_stride = recon_pic->stride[0];
    const int store_w    = AOMMIN(stride, rec_stride);
    uint16_t* src16       = gdf_luma.buffers[0];
    if (is_16bit) {
        uint16_t* d = (uint16_t*)recon_pic->buffer[0];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&d[(size_t)r * rec_stride], &src16[(size_t)r * stride], sizeof(uint16_t) * store_w);
        }
    } else {
        svt_convert_16bit_to_8bit(src16, stride, recon_pic->buffer[0], rec_stride, store_w, height);
    }
}
