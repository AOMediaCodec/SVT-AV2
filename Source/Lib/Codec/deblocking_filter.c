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

#include <string.h>

#include "deblocking_filter.h"
#include "definitions.h"
#include "utility.h"
#include "pcs.h"
#include "coding_unit.h"
#include "sequence_control_set.h"
#include "reference_object.h"
#include "inv_transforms.h"
#include "aom_dsp_rtcd.h"
#include "enc_inter_prediction.h"
#include "av1_common.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "avm_compat/av2/common/av2_loopfilter.h"
#include "avm_compat/av2/encoder/picklpf.h"
#include "avm_compat/av2/encoder/rd.h"

// Padding so boundary-edge filter writes stay within the shadow buffers.
#define DLF_SHADOW_PAD (MAX_MIB_SIZE * MI_SIZE)

// Per-plane 16-bit shadow dimensions (mi-aligned stride + right padding, height) for the given plane.
static void dlf_plane_dims(AV2_COMMON* cm, int pli, int mi_cols, int mi_rows, int* stride, int* height) {
    const int is_uv       = pli > 0;
    const int ss_x        = is_uv ? cm->seq_params.subsampling_x : 0;
    const int ss_y        = is_uv ? cm->seq_params.subsampling_y : 0;
    const int luma_stride = ((mi_cols << MI_SIZE_LOG2) + 15) & ~15;
    *stride               = (luma_stride >> ss_x) + DLF_SHADOW_PAD;
    *height               = (mi_rows << MI_SIZE_LOG2) >> ss_y;
}

// Wrap existing 16-bit plane buffers in a highbd YV12.
static void dlf_wrap_yv12(YV12_BUFFER_CONFIG* y, AV2_COMMON* cm, uint16_t* const buffers[3], int num_planes,
                          int mi_cols, int mi_rows) {
    memset(y, 0, sizeof(*y));
    y->subsampling_x = cm->seq_params.subsampling_x;
    y->subsampling_y = cm->seq_params.subsampling_y;
    y->bit_depth     = cm->seq_params.bit_depth;
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv = pli > 0;
        int       stride, height;
        dlf_plane_dims(cm, pli, mi_cols, mi_rows, &stride, &height);
        const int width        = (mi_cols << MI_SIZE_LOG2) >> (is_uv ? cm->seq_params.subsampling_x : 0);
        y->strides[is_uv]      = stride;
        y->widths[is_uv]       = width;
        y->heights[is_uv]      = height;
        y->crop_widths[is_uv]  = width;
        y->crop_heights[is_uv] = height;
        y->buffers[pli]        = buffers[pli];
    }
}

// Load one recon/source plane into a 16-bit shadow plane (mi-aligned stride).
static void dlf_load_plane(uint16_t* dst, int stride, int height, PictureBufferDesc* pic, int pli, bool is_16bit) {
    const int src_stride = pic->stride[pli];
    const int load_w     = AOMMIN(stride, src_stride);
    if (is_16bit) {
        const uint16_t* s = (const uint16_t*)pic->buffer[pli];
        for (int r = 0; r < height; r++) {
            svt_memcpy(&dst[(size_t)r * stride], &s[(size_t)r * src_stride], sizeof(uint16_t) * load_w);
        }
    } else {
        svt_convert_8bit_to_16bit(pic->buffer[pli], src_stride, dst, stride, load_w, height);
    }
}

void svt_aom_dlf_build_shadows(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    AV2_COMMON*              av2cm    = ppcs->av2_cm;
    bool                     is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);
    PictureBufferDesc* input_pic = is_16bit ? pcs->input_frame16bit : ppcs->enhanced_pic;

    const int num_planes = av2_num_planes(av2cm);
    const int mi_cols    = av2cm->mi_params.mi_cols;
    const int mi_rows    = av2cm->mi_params.mi_rows;
    for (int pli = 0; pli < num_planes; pli++) {
        int stride, height;
        dlf_plane_dims(av2cm, pli, mi_cols, mi_rows, &stride, &height);
        const size_t sz = sizeof(uint16_t) * (size_t)stride * (height + DLF_SHADOW_PAD); // bottom padding
        SVT_CALLOC_NO_CHECK(pcs->dlf_shadow_recon[pli], 1, sz);
        SVT_CALLOC_NO_CHECK(pcs->dlf_shadow_src[pli], 1, sz);
        SVT_CALLOC_NO_CHECK(pcs->dlf_shadow_bak[pli], 1, sz);
        dlf_load_plane(pcs->dlf_shadow_recon[pli], stride, height, recon_pic, pli, is_16bit);
        dlf_load_plane(pcs->dlf_shadow_bak[pli], stride, height, recon_pic, pli, is_16bit);
        dlf_load_plane(pcs->dlf_shadow_src[pli], stride, height, input_pic, pli, is_16bit);
    }
}

void svt_aom_dlf_free_shadows(PictureControlSet* pcs) {
    for (int pli = 0; pli < 3; pli++) {
        SVT_FREE(pcs->dlf_shadow_recon[pli]);
        SVT_FREE(pcs->dlf_shadow_src[pli]);
        SVT_FREE(pcs->dlf_shadow_bak[pli]);
    }
}

// Per-thread block context (xd)
struct macroblockd* svt_aom_dlf_xd_alloc(void) {
    MACROBLOCKD* xd = NULL;
    SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
    return xd;
}

void svt_aom_dlf_xd_free(struct macroblockd* xd) {
    SVT_FREE(xd);
}

// Reset the reused block context to the fresh-calloc state and set per-plane subsampling.
static void dlf_reset_xd(MACROBLOCKD* xd, AV2_COMMON* cm, int num_planes) {
    memset(xd, 0, sizeof(*xd));
    for (int pli = 0; pli < num_planes; pli++) {
        xd->plane[pli].subsampling_x = pli ? cm->seq_params.subsampling_x : 0;
        xd->plane[pli].subsampling_y = pli ? cm->seq_params.subsampling_y : 0;
    }
}

/*
RD-search the frame's deblocking params (delta_q + per-plane on/off) into cm->lf.
Builds 16-bit shadows of the recon (to filter/measure), the source (reference),
and an unfiltered backup, sets up a throwaway block context, and runs the AV2
search — which leaves the recon shadow unfiltered on return. cm->lf is what the
apply and the bitstream both read.
*/
/*
Luma deblocking state used by the MD trial deblock of the partition search (avm
encode_frame_internal: apply_deblocking_filter[0] + av2_loop_filter_frame_init(cm, 0, 1)).
avm keeps the previous frame's deltas here; SVT's pooled av2_cm has no previous-frame state, so
start from the neutral point of the DLF search (apply on, deltas 0). Only called when DLF is
enabled, because svt_av2_dlf_search() then rewrites every field before the apply and the bitstream.
*/
void svt_av2_dlf_init_for_md(PictureControlSet* pcs) {
    AV2_COMMON* const        cm = pcs->ppcs->av2_cm;
    struct loopfilter* const lf = &cm->lf;
    assert(pcs->ppcs->dlf_ctrls.enabled);
    lf->apply_deblocking_filter[VERT_EDGE] = 1;
    lf->apply_deblocking_filter[HORZ_EDGE] = 1;
    lf->delta_q_luma[VERT_EDGE] = lf->delta_q_luma[HORZ_EDGE] = 0;
    lf->delta_side_luma[VERT_EDGE] = lf->delta_side_luma[HORZ_EDGE] = 0;
    av2_loop_filter_frame_init(cm, 0, 1);
}

void svt_av2_dlf_search(PictureControlSet* pcs, struct macroblockd* xd) {
    PictureParentControlSet* ppcs  = pcs->ppcs;
    AV2_COMMON*              av2cm = ppcs->av2_cm;

    const int num_planes = av2_num_planes(av2cm);
    const int mi_cols    = av2cm->mi_params.mi_cols;
    const int mi_rows    = av2cm->mi_params.mi_rows;

    // 1. Wrap the shared per-picture 16-bit shadows: recon (to filter) + source (reference) + backup.
    YV12_BUFFER_CONFIG recon16, ref, bak16;
    dlf_wrap_yv12(&recon16, av2cm, pcs->dlf_shadow_recon, num_planes, mi_cols, mi_rows);
    dlf_wrap_yv12(&ref, av2cm, pcs->dlf_shadow_src, num_planes, mi_cols, mi_rows);
    dlf_wrap_yv12(&bak16, av2cm, pcs->dlf_shadow_bak, num_planes, mi_cols, mi_rows);

    // 2. Reset the thread's block context.
    dlf_reset_xd(xd, av2cm, num_planes);

    // 3. Run the RD search into cm->lf using this frame's RD multiplier.
    const int rdmult = av2_compute_rd_mult(av2cm, ppcs->frm_hdr.quantization_params.base_q_idx);
    av2_pick_filter_level(av2cm,
                          xd,
                          &recon16,
                          &ref,
                          &bak16,
                          rdmult,
                          num_planes,
                          ppcs->dlf_ctrls.early_exit_convergence,
                          ppcs->dlf_ctrls.fast_search,
                          ppcs->dlf_ctrls.pick_from_q);
}

/*
Apply the deblocking filter to the reconstructed frame using the per-frame params
in cm->lf. The filter works on 16-bit samples, so this:
  1. builds a 16-bit shadow of the recon and loads the recon into it;
  2. sets up a throwaway block context, then filters the shadow in place;
  3. writes the filtered shadow back to the recon and frees everything.
No-op when no plane is enabled.
*/
void svt_av2_dlf_frame(SequenceControlSet* scs, PictureControlSet* pcs, struct macroblockd* xd) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    AV2_COMMON*              av2cm    = ppcs->av2_cm;
    struct loopfilter* const lf       = &av2cm->lf;
    bool                     is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    if (!(lf->apply_deblocking_filter[0] || lf->apply_deblocking_filter[1] || lf->apply_deblocking_filter_u ||
          lf->apply_deblocking_filter_v)) {
        return;
    }

    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

    const int num_planes = av2_num_planes(av2cm);
    const int mi_cols    = av2cm->mi_params.mi_cols;
    const int mi_rows    = av2cm->mi_params.mi_rows;

    // 1. The search filters/restores its recon copy in place; the backup shadow still holds the
    //    pristine (unfiltered) recon, so wrap that and filter it here for real.
    YV12_BUFFER_CONFIG recon16;
    dlf_wrap_yv12(&recon16, av2cm, pcs->dlf_shadow_bak, num_planes, mi_cols, mi_rows);

    // 2. Reset the block context, then filter the shadow in place.
    dlf_reset_xd(xd, av2cm, num_planes);

    av2_loop_filter_frame(&recon16, av2cm, xd, 0, num_planes, 0);

    // 3. Write the filtered shadow back to the recon (16->8 uses the SIMD-dispatched kernel).
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv      = pli > 0;
        const int stride     = recon16.strides[is_uv];
        const int height     = recon16.heights[is_uv];
        const int rec_stride = recon_pic->stride[pli];
        const int store_w    = AOMMIN(stride, rec_stride);
        uint16_t* src16      = recon16.buffers[pli];
        if (is_16bit) {
            uint16_t* d = (uint16_t*)recon_pic->buffer[pli];
            for (int r = 0; r < height; r++) {
                svt_memcpy(&d[(size_t)r * rec_stride], &src16[(size_t)r * stride], sizeof(uint16_t) * store_w);
            }
        } else {
            svt_convert_16bit_to_8bit(src16, stride, recon_pic->buffer[pli], rec_stride, store_w, height);
        }
    }
}
