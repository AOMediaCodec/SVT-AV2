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
    *stride               = GDF_SHADOW_PAD + luma_stride + GDF_SHADOW_PAD;
    *height               = mi_rows << MI_SIZE_LOG2;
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

// Wrap the luma shadow (gdf_wrap_yv12) and swap it in as cm->cur_frame, since every GDF helper
// (gdf_copy_guided_frame/gdf_optimizer/gdf_filter_frame) reads/writes its input via cm->cur_frame.
// Returns the previous cur_frame so the caller can restore it once done.
static RefCntBuffer* gdf_enter_shadow(AV2_COMMON* av2cm, YV12_BUFFER_CONFIG* gdf_luma, RefCntBuffer* gdf_cur_frame,
                                      uint16_t* luma_shadow, int mi_cols, int mi_rows) {
    gdf_wrap_yv12(gdf_luma, av2cm, luma_shadow, mi_cols, mi_rows);
    memset(gdf_cur_frame, 0, sizeof(*gdf_cur_frame));
    gdf_cur_frame->buf            = *gdf_luma;
    RefCntBuffer* saved_cur_frame = av2cm->cur_frame;
    av2cm->cur_frame              = gdf_cur_frame;
    return saved_cur_frame;
}

// Bridge the saved stripe boundaries into av2cm->rst_info[0].boundaries (the two structs differ:
// uint8_t*/no count vs uint16_t*/num_stripes) — same technique as LR's lr_bridge_boundaries,
// luma-only (plane 0) since GDF only filters luma.
static void gdf_bridge_boundaries(AV2_COMMON* av2cm, PictureControlSet* pcs, bool is_16bit) {
    const int                             mi_rows     = av2cm->mi_params.mi_rows;
    const int                             ext_h       = RESTORATION_UNIT_OFFSET + (mi_rows << MI_SIZE_LOG2);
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
        const size_t n = (size_t)num_stripes * RESTORATION_CTX_VERT * stride;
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

// Mirrors AVM's own frame-level use_gdf gate (encoder.c's loopfilter_frame): the sequence-level
// flag is on, and this isn't a BRU-inactive, bridge, or all-lossless frame.
static int gdf_frame_allowed(const PictureParentControlSet* ppcs, const AV2_COMMON* cm) {
    return ppcs->gdf_ctrls.enabled && cm->seq_params.enable_gdf && !cm->bru.frame_inactive_flag &&
        !cm->bridge_frame_info.is_bridge_frame && !cm->features.all_lossless;
}

// Captures the guided-frame snapshot that GDF's search and apply both read, before loop
// restoration runs — matching AVM's own ordering (gdf_copy_guided_frame runs right after CDEF,
// before av2_pick_filter_restoration). Steps:
//   1. bail out (and force gdf_mode off) if GDF isn't allowed for this frame;
//   2. wrap the pre-LR recon shadow as the frame to snapshot;
//   3. point cm->cur_frame at it, since gdf_copy_guided_frame reads its input from there;
//   4. size cm->gdf_info for this frame (init_gdf), allocate its scratch (alloc_gdf_buffers),
//      and take the snapshot (gdf_copy_guided_frame);
//   5. restore cm->cur_frame.
void svt_av2_gdf_prepare(SequenceControlSet* scs, PictureControlSet* pcs) {
    (void)scs;
    PictureParentControlSet* ppcs  = pcs->ppcs;
    AV2_COMMON*              av2cm = ppcs->av2_cm;

    if (!gdf_frame_allowed(ppcs, av2cm)) {
        av2cm->gdf_info.gdf_mode = 0;
        return;
    }

    const int mi_cols = av2cm->mi_params.mi_cols;
    const int mi_rows = av2cm->mi_params.mi_rows;

    YV12_BUFFER_CONFIG gdf_luma;
    RefCntBuffer       gdf_cur_frame;
    RefCntBuffer*      saved_cur_frame = gdf_enter_shadow(
        av2cm, &gdf_luma, &gdf_cur_frame, pcs->lr_shadow_recon[0], mi_cols, mi_rows);

    init_gdf(av2cm);
    if (alloc_gdf_buffers(&av2cm->gdf_info, av2cm->cur_frame->buf.y_width) != SVT_ErrorNone ||
        gdf_copy_guided_frame(av2cm) != SVT_ErrorNone) {
        av2cm->gdf_info.gdf_mode = 0;
        av2cm->cur_frame         = saved_cur_frame;
        return;
    }

    av2cm->cur_frame = saved_cur_frame;
}

// Runs the GDF RD search (gdf_optimizer) against the post-LR recon, using the guided-frame
// snapshot svt_av2_gdf_prepare already captured. Fills cm->gdf_info (gdf_mode, qp/scale idx,
// block flags) for the frame-header write and the apply (svt_av2_gdf_frame) to consume. Steps:
//   1. bail out if GDF isn't allowed for this frame;
//   2. wrap the post-LR recon and source shadows, and bridge the stripe boundaries;
//   3. point cm->cur_frame at the recon shadow, since the search reads its "current recon" from there;
//   4. run gdf_optimizer;
//   5. restore cm->cur_frame and free the boundary scratch.
void svt_av2_gdf_search(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs  = pcs->ppcs;
    AV2_COMMON*              av2cm = ppcs->av2_cm;

    if (!gdf_frame_allowed(ppcs, av2cm)) {
        return;
    }

    bool      is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    const int mi_cols  = av2cm->mi_params.mi_cols;
    const int mi_rows  = av2cm->mi_params.mi_rows;

    YV12_BUFFER_CONFIG gdf_src;
    gdf_wrap_yv12(&gdf_src, av2cm, pcs->lr_shadow_src[0], mi_cols, mi_rows);
    gdf_bridge_boundaries(av2cm, pcs, is_16bit);

    YV12_BUFFER_CONFIG gdf_luma;
    RefCntBuffer       gdf_cur_frame;
    RefCntBuffer*      saved_cur_frame = gdf_enter_shadow(
        av2cm, &gdf_luma, &gdf_cur_frame, pcs->lr_shadow_recon[0], mi_cols, mi_rows);

    gdf_optimizer(&gdf_src, av2cm, pcs->ppcs->gdf_ctrls.prune_qp_cands);

    av2cm->cur_frame = saved_cur_frame;
    gdf_free_bridged_boundaries(av2cm, is_16bit);
}

// Applies GDF to the reconstructed frame using the parameters the search chose (cm->gdf_info),
// then writes the filtered result back to the recon. Mirrors the search glue's setup. Steps:
//   1. if the search left GDF disabled for this frame, free the guided-frame snapshot (it's
//      still allocated whenever GDF was allowed for this frame) and bail out;
//   2. wrap the recon shadow as the frame to filter, and bridge the stripe boundaries;
//   3. point cm->cur_frame at it, since gdf_filter_frame reads/writes it directly;
//   4. run gdf_filter_frame, then free the guided-frame snapshot (now fully consumed);
//   5. restore cm->cur_frame and free the boundary scratch;
//   6. write the filtered shadow back to the recon (16->8 or 16->16).
void svt_av2_gdf_frame(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs  = pcs->ppcs;
    AV2_COMMON*              av2cm = ppcs->av2_cm;

    if (!is_gdf_enabled(av2cm)) {
        if (gdf_frame_allowed(ppcs, av2cm)) {
            gdf_free_guided_frame(av2cm);
        }
        return;
    }

    // Local recon is only needed if this frame is a reference or the user asked for recon output
    // (the same condition LR's own apply is gated on) - otherwise nothing reads these pixels, so
    // just release the guided-frame snapshot svt_av2_gdf_prepare captured and skip the filtering.
    // TIP-vs-normal decision also consume filtered recon.
    if (!(svt_aom_pic_is_ref(ppcs) || scs->static_config.recon_enabled || scs->static_config.stat_report ||
          allow_tip_direct_output(av2cm))) {
        gdf_free_guided_frame(av2cm);
        return;
    }

    bool               is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

    const int mi_cols = av2cm->mi_params.mi_cols;
    const int mi_rows = av2cm->mi_params.mi_rows;
    int       stride, height;
    gdf_plane_dims(av2cm, mi_cols, mi_rows, &stride, &height);

    gdf_bridge_boundaries(av2cm, pcs, is_16bit);

    YV12_BUFFER_CONFIG gdf_luma;
    RefCntBuffer       gdf_cur_frame;
    RefCntBuffer*      saved_cur_frame = gdf_enter_shadow(
        av2cm, &gdf_luma, &gdf_cur_frame, pcs->lr_shadow_recon[0], mi_cols, mi_rows);

    gdf_filter_frame(av2cm);
    gdf_free_guided_frame(av2cm);

    av2cm->cur_frame = saved_cur_frame;
    gdf_free_bridged_boundaries(av2cm, is_16bit);

    const int rec_stride = recon_pic->stride[0];
    const int store_w    = AOMMIN(stride, rec_stride);
    uint16_t* src16      = gdf_luma.buffers[0];
    if (is_16bit) {
        uint16_t* d = (uint16_t*)recon_pic->buffer[0];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&d[(size_t)r * rec_stride], &src16[(size_t)r * stride], sizeof(uint16_t) * store_w);
        }
    } else {
        svt_convert_16bit_to_8bit(src16, stride, recon_pic->buffer[0], rec_stride, store_w, height);
    }
}
