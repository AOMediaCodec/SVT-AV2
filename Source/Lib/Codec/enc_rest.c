/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 *
 */
#include "av1_common.h"
#include "common_dsp_rtcd.h"
#include "enc_rest.h"
#include "pic_buffer_desc.h"
#include "utility.h"
#include "svt_log.h"
#include "enc_inter_prediction.h"
#include "pcs.h"
#include "resize_util.h"
#include "sequence_control_set.h"
#include "aom_dsp_rtcd.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/restoration.h"
#include "avm_compat/av2/encoder/pickrst.h"
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/encoder/speed_features.h"
#include "entropy_coding.h" // svt_av2_get_txb_blocks()

// ===================================================================================================
// STRIPE-BOUNDARY CONTEXT:
// The above/below rows each restoration stripe needs; saved after DLF and after CDEF so the filter
// has valid context at stripe edges. Without it, the filter reads garbage at stripe borders.
// ===================================================================================================

// Pad a boundary line to the left and right so the filter can read past the frame edge.
static void extend_lines(uint8_t* buf, int32_t width, int32_t height, int32_t stride, int32_t extend,
                         int32_t use_highbitdepth) {
    for (int32_t i = 0; i < height; ++i) {
        if (use_highbitdepth) {
            uint16_t* buf16 = (uint16_t*)buf;
            svt_aom_memset16(buf16 - extend, buf16[0], extend);
            svt_aom_memset16(buf16 + width, buf16[width - 1], extend);
        } else {
            memset(buf - extend, buf[0], extend);
            memset(buf + width, buf[width - 1], extend);
        }
        buf += stride;
    }
}

// Save the deblocked rows at an internal stripe boundary as above/below filter context.
static void save_deblock_boundary_lines(uint8_t* src_buf, int32_t src_stride, int32_t src_width, int32_t src_height,
                                        int32_t row, int32_t stripe, int32_t use_highbd, int32_t is_above,
                                        Sv1RestorationStripeBoundaries* boundaries) {
    src_stride              = src_stride << use_highbd;
    const uint8_t* src_rows = src_buf + row * src_stride;

    uint8_t*      bdry_buf    = is_above ? boundaries->stripe_boundary_above : boundaries->stripe_boundary_below;
    uint8_t*      bdry_start  = bdry_buf + (RESTORATION_BORDER_HORZ << use_highbd);
    const int32_t bdry_stride = boundaries->stripe_boundary_stride << use_highbd;
    uint8_t*      bdry_rows   = bdry_start + RESTORATION_CTX_VERT * stripe * bdry_stride;

    const int32_t lines_to_save = AOMMIN(RESTORATION_CTX_VERT, src_height - row);

    assert(lines_to_save == 1 || lines_to_save == 2);

    const int32_t upscaled_width = src_width;
    const int32_t line_bytes     = upscaled_width << use_highbd;
    for (int32_t i = 0; i < lines_to_save; i++) {
        svt_memcpy(bdry_rows + i * bdry_stride, src_rows + i * src_stride, line_bytes);
    }
    if (lines_to_save == 1) {
        svt_memcpy(bdry_rows + bdry_stride, bdry_rows, line_bytes);
    }

    extend_lines(bdry_rows, upscaled_width, RESTORATION_CTX_VERT, bdry_stride, RESTORATION_BORDER_HORZ, use_highbd);
}

// At a frame edge (no neighbor stripe), snapshot the outermost CDEF row into both context lines.
static void save_cdef_boundary_lines(uint8_t* src_buf, int32_t src_stride, int32_t src_width, int32_t row,
                                     int32_t stripe, int32_t use_highbd, int32_t is_above,
                                     Sv1RestorationStripeBoundaries* boundaries) {
    src_stride              = src_stride << use_highbd;
    const uint8_t* src_rows = src_buf + row * src_stride;

    uint8_t*      bdry_buf    = is_above ? boundaries->stripe_boundary_above : boundaries->stripe_boundary_below;
    uint8_t*      bdry_start  = bdry_buf + (RESTORATION_BORDER_HORZ << use_highbd);
    const int32_t bdry_stride = boundaries->stripe_boundary_stride << use_highbd;
    uint8_t*      bdry_rows   = bdry_start + RESTORATION_CTX_VERT * stripe * bdry_stride;

    const int32_t upscaled_width = src_width;
    const int32_t line_bytes     = upscaled_width << use_highbd;
    for (int32_t i = 0; i < RESTORATION_CTX_VERT; i++) {
        svt_memcpy(bdry_rows + i * bdry_stride, src_rows, line_bytes);
    }
    extend_lines(bdry_rows, upscaled_width, RESTORATION_CTX_VERT, bdry_stride, RESTORATION_BORDER_HORZ, use_highbd);
}

// Save one plane's stripe-boundary context: after DLF (after_cdef=0) the deblocked rows at internal
// stripe boundaries; after CDEF (after_cdef=1) the CDEF rows at the frame top/bottom edges.
static void svt_av2_save_tile_row_boundary_lines(uint8_t* src, int32_t src_stride, int32_t src_width,
                                                 int32_t src_height, int32_t use_highbd, int32_t plane, Av1Common* cm,
                                                 int32_t after_cdef, Sv1RestorationStripeBoundaries* boundaries) {
    const int32_t is_uv         = plane > 0;
    const int32_t ss_y          = is_uv && cm->subsampling_y;
    const int32_t stripe_height = RESTORATION_PROC_UNIT_SIZE >> ss_y;
    const int32_t stripe_off    = RESTORATION_UNIT_OFFSET >> ss_y;

    AV2_COMMON* av2cm = cm->child_pcs->ppcs->av2_cm;

    const AV2PixelRect tile_rect = av2_whole_frame_rect(av2cm, is_uv);
    const int32_t      stripe0   = 0;

    int32_t plane_height = (av2cm->mi_params.mi_rows << MI_SIZE_LOG2) >> ss_y;

    int32_t tile_stripe;
    for (tile_stripe = 0;; ++tile_stripe) {
        const int32_t rel_y0 = AOMMAX(0, tile_stripe * stripe_height - stripe_off);
        const int32_t y0     = tile_rect.top + rel_y0;
        if (y0 >= tile_rect.bottom) {
            break;
        }

        const int32_t rel_y1 = (tile_stripe + 1) * stripe_height - stripe_off;
        const int32_t y1     = AOMMIN(tile_rect.top + rel_y1, tile_rect.bottom);

        const int32_t frame_stripe = stripe0 + tile_stripe;

        int32_t use_deblock_above, use_deblock_below;
        use_deblock_above = (frame_stripe > 0);
        use_deblock_below = (y1 < plane_height);

        if (!after_cdef) {
            if (use_deblock_above) {
                save_deblock_boundary_lines(src,
                                            src_stride,
                                            src_width,
                                            src_height,
                                            y0 - RESTORATION_CTX_VERT,
                                            frame_stripe,
                                            use_highbd,
                                            1,
                                            boundaries);
            }
            if (use_deblock_below) {
                save_deblock_boundary_lines(
                    src, src_stride, src_width, src_height, y1, frame_stripe, use_highbd, 0, boundaries);
            }
        } else {
            if (!use_deblock_above) {
                save_cdef_boundary_lines(src, src_stride, src_width, y0, frame_stripe, use_highbd, 1, boundaries);
            }
            if (!use_deblock_below) {
                save_cdef_boundary_lines(src, src_stride, src_width, y1 - 1, frame_stripe, use_highbd, 0, boundaries);
            }
        }
    }
}

// Save every plane's stripe-boundary context for the frame; after_cdef selects the deblocked internal
// rows (0) vs. the frame-edge CDEF rows (1), as in svt_av2_save_tile_row_boundary_lines.
void svt_av2_loop_restoration_save_boundary_lines(const Yv12BufferConfig* frame, Av1Common* cm, int32_t after_cdef) {
    const int32_t num_planes = 3;
    const int32_t use_highbd = cm->use_highbitdepth;

    for (int32_t p = 0; p < num_planes; ++p) {
        const int32_t                   is_uv       = p > 0;
        int32_t                         coded_width = frame->widths[is_uv];
        // The coded (8-aligned) height, as the decoder's frame->heights[], not the source height: rows up to it are
        // saved as stripe context
        int32_t                         coded_height = frame->heights[is_uv];
        uint8_t*                        src_buf      = REAL_PTR(use_highbd, frame->buffers[p]);
        int32_t                         src_stride   = frame->strides[is_uv];
        Sv1RestorationStripeBoundaries* boundaries   = &cm->child_pcs->rst_info[p].boundaries;

        svt_av2_save_tile_row_boundary_lines(
            src_buf, src_stride, coded_width, coded_height, use_highbd, p, cm, after_cdef, boundaries);
    }
}

// ===================================================================================================
// PER-PICTURE BUFFER ALLOCATION
// ===================================================================================================

// Allocates the per-plane stripe-boundary buffers on pcs->rst_info (assumes restoration_unit_size set).
SvtErrorType svt_av2_alloc_restoration_buffers(PictureControlSet* pcs, Av1Common* cm) {
    SvtErrorType  return_error = SVT_ErrorNone;
    const int32_t num_planes   = 3;

    // Single tile row: stripe count for the whole frame.
    const int32_t mi_h        = cm->mi_rows;
    const int32_t ext_h       = RESTORATION_UNIT_OFFSET + (mi_h << MI_SIZE_LOG2);
    const int32_t num_stripes = (ext_h + 63) / 64;
    pcs->rst_end_stripe[0]    = num_stripes;

    const int32_t frame_w = cm->frm_size.frame_width;
    for (int32_t p = 0; p < num_planes; ++p) {
        const int32_t                   is_uv      = p > 0;
        const int32_t                   ss_x       = is_uv && cm->subsampling_x;
        const int32_t                   plane_w    = ((frame_w + ss_x) >> ss_x) + 2 * RESTORATION_BORDER_HORZ;
        const int32_t                   stride     = ALIGN_POWER_OF_TWO(plane_w, 5);
        const int32_t                   buf_size   = num_stripes * stride * RESTORATION_CTX_VERT << 1;
        Sv1RestorationStripeBoundaries* boundaries = &pcs->rst_info[p].boundaries;

        {
            SVT_MALLOC(boundaries->stripe_boundary_above, buf_size);
            SVT_MALLOC(boundaries->stripe_boundary_below, buf_size);

            boundaries->stripe_boundary_size = buf_size;
        }
        boundaries->stripe_boundary_stride = stride;
    }

    return return_error;
}

// ===================================================================================================
// RECON/SOURCE SHADOWS:
// make 16-bit copies of the post-CDEF recon (to filter) and the source (search reference). The
// search/apply run on these, so the real recon is never modified (no per-thread copies so far).
// ===================================================================================================

// Border so LR's out-of-frame reads/writes land in padding, not past the buffers.
#define LR_SHADOW_PAD (MAX_MIB_SIZE * MI_SIZE)

// Plane origin (0,0) inside the four-sided pad: top pad rows + left pad cols.
#define LR_SHADOW_ORIGIN(base, stride) ((base) + (size_t)LR_SHADOW_PAD * (stride) + LR_SHADOW_PAD)

// One plane's shadow stride (pad + data + pad) and data height (top/bottom pad added at alloc).
static void lr_plane_dims(AV2_COMMON* cm, int pli, int mi_cols, int mi_rows, int* stride, int* height) {
    const int is_uv       = pli > 0;
    const int ss_x        = is_uv ? cm->seq_params.subsampling_x : 0;
    const int ss_y        = is_uv ? cm->seq_params.subsampling_y : 0;
    const int luma_stride = ((mi_cols << MI_SIZE_LOG2) + 15) & ~15;
    *stride               = LR_SHADOW_PAD + (luma_stride >> ss_x) + LR_SHADOW_PAD;
    *height               = (mi_rows << MI_SIZE_LOG2) >> ss_y;
}

// Copy one plane into its 16-bit shadow (widening from 8-bit when the pipeline is 8-bit).
static void lr_load_plane(uint16_t* dst, int stride, int height, PictureBufferDesc* pic, int pli, bool is_16bit) {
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

// Build the per-picture 16-bit shadows of the POST-CDEF recon (to filter) and the source
// (reference for the search). Called before search+apply, freed after.
void svt_aom_lr_build_shadows(SequenceControlSet* scs, PictureControlSet* pcs) {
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
        lr_plane_dims(av2cm, pli, mi_cols, mi_rows, &stride, &height);
        const size_t sz = sizeof(uint16_t) * (size_t)stride * (LR_SHADOW_PAD + height + LR_SHADOW_PAD);
        SVT_CALLOC_NO_CHECK(pcs->lr_shadow_recon[pli], 1, sz);
        SVT_CALLOC_NO_CHECK(pcs->lr_shadow_src[pli], 1, sz);
        lr_load_plane(LR_SHADOW_ORIGIN(pcs->lr_shadow_recon[pli], stride), stride, height, recon_pic, pli, is_16bit);
        lr_load_plane(LR_SHADOW_ORIGIN(pcs->lr_shadow_src[pli], stride), stride, height, input_pic, pli, is_16bit);
    }
}

// Free the per-picture 16-bit shadow buffers.
void svt_aom_lr_free_shadows(PictureControlSet* pcs) {
    for (int pli = 0; pli < 3; pli++) {
        SVT_FREE(pcs->lr_shadow_recon[pli]);
        SVT_FREE(pcs->lr_shadow_src[pli]);
    }
}

// ===================================================================================================
// TX-SKIP MAP:
// Per-4x4 transform-skip flags the filter classifier consults to choose per-region filters. The
// decoder rebuilds the same map (protect any chance of classifier diverging and recon desyncing).
// ===================================================================================================

// Records one coded block's transform-skip flags into the frame's per-4x4 tx-skip map, per transform
// unit, the way the decoder builds it: seed the block to 0, then mark each transform unit that
// carries no coefficients with av2_update_txk_skip_array(). A skipped block has no transform unit
// below it at all, so seeding the whole block covers it.
//
// The transform units come from svt_av2_get_txb_blocks(), the same walk that filled
// blk->eob_per_tx[plane][], so unit n's flag gets unit n's eob. That walk mirrors av2_encode_sb(),
// which produced those eobs; it is deliberately not av2_foreach_transformed_block_in_plane(), whose
// loops are clamped to the picture and which therefore numbers a boundary block's units differently.
void svt_aom_lr_set_block_txskip(AV2_COMMON* av2cm, MACROBLOCKD* xd, const EcBlkStruct* blk, int mr, int mc) {
    if (!blk) {
        return;
    }
    CommonModeInfoParams* mip = &av2cm->mi_params;
    MB_MODE_INFO*         m   = mip->mi_grid_base[get_mi_grid_idx(mip, mr, mc)];
    if (!m) {
        return;
    }
    // SDP: a luma-tree block records the luma plane only, a chroma-tree block the chroma planes only
    const TREE_TYPE  tree_type   = xd->tree_type;
    const int        tree_idx    = av2_get_sdp_idx(tree_type);
    const BLOCK_SIZE bs          = m->sb_type[tree_idx];
    const int        plane_start = get_partition_plane_start(tree_type);
    const int        plane_end   = get_partition_plane_end(tree_type, av2_num_planes(av2cm));

    // A skipped block codes no coefficients, so every unit under it is skipped. Out-of-picture parts
    // of a boundary block have no transform unit either, which the 0 seed leaves as the decoder has it.
    if (m->skip_txfm[tree_idx]) {
        av2_init_txk_skip_array(av2cm, mr, mc, bs, 1, tree_type, &m->chroma_ref_info, plane_start, plane_end);
        return;
    }
    av2_init_txk_skip_array(av2cm, mr, mc, bs, 0, tree_type, &m->chroma_ref_info, plane_start, plane_end);

    // svt_av2_get_txb_blocks() sizes the units through get_vartx_max_txsize(), which it asserts is
    // only called outside lossless; a lossless segment codes every unit, which the 0 seed says.
    if (xd->lossless[m->segment_id]) {
        return;
    }

    const int last_plane = m->chroma_ref_info.is_chroma_ref ? plane_end : AVMMIN(plane_end, 1);
    for (int plane = plane_start; plane < last_plane; plane++) {
        TxbBlockInfo txbs[MAX_TXBS_PER_BLOCK];
        const int    n_txbs = svt_av2_get_txb_blocks(xd, m, plane, txbs, MAX_TXBS_PER_BLOCK);
        for (int i = 0; i < n_txbs; i++) {
            if (blk->eob_per_tx[plane][i] == 0) {
                av2_update_txk_skip_array(av2cm,
                                          mr,
                                          mc,
                                          tree_type,
                                          &m->chroma_ref_info,
                                          plane,
                                          txbs[i].blk_row,
                                          txbs[i].blk_col,
                                          txbs[i].tx_size);
            }
        }
    }
}

// ===================================================================================================
// SVT->AVM ADAPTERS:
// Translate SVT buffers/boundaries into the structs the restoration search/apply expect.
// ===================================================================================================

// Wrap the 16-bit shadow buffers in a YV12_BUFFER_CONFIG for the restoration code (no pixel copy).
static void lr_wrap_yv12(YV12_BUFFER_CONFIG* y, AV2_COMMON* cm, uint16_t* const buffers[3], int num_planes, int mi_cols,
                         int mi_rows) {
    memset(y, 0, sizeof(*y));
    y->subsampling_x = cm->seq_params.subsampling_x;
    y->subsampling_y = cm->seq_params.subsampling_y;
    y->bit_depth     = cm->seq_params.bit_depth;
    for (int pli = 0; pli < num_planes; pli++) {
        const int is_uv = pli > 0;
        int       stride, height;
        lr_plane_dims(cm, pli, mi_cols, mi_rows, &stride, &height);
        const int width        = (mi_cols << MI_SIZE_LOG2) >> (is_uv ? cm->seq_params.subsampling_x : 0);
        y->strides[is_uv]      = stride;
        y->widths[is_uv]       = width;
        y->heights[is_uv]      = height;
        y->crop_widths[is_uv]  = width;
        y->crop_heights[is_uv] = height;
        y->buffers[pli]        = LR_SHADOW_ORIGIN(buffers[pli], stride); // plane origin inside the border
    }
}

// allocate cm->rst_frame as 16-bit planar buffers with border (used by the LR apply's frame init).
int avm_realloc_frame_buffer(YV12_BUFFER_CONFIG* ybf, int width, int height, int ss_x, int ss_y, int border,
                             int byte_alignment, void* fb, void* cb, void* cb_priv, bool alloc_pyramid) {
    (void)byte_alignment;
    (void)fb;
    (void)cb;
    (void)cb_priv;
    (void)alloc_pyramid;
    if (!ybf) {
        return -1;
    }
    const int aligned_w = (width + 15) & ~15;
    const int aligned_h = (height + 15) & ~15;
    const int y_stride  = aligned_w + 2 * border;
    const int uv_stride = (aligned_w >> ss_x) + 2 * border;
    const int y_h       = aligned_h + 2 * border;
    const int uv_h      = (aligned_h >> ss_y) + 2 * border;

    for (int p = 0; p < 3; p++) {
        SVT_FREE(ybf->buffers[p]);
    }
    memset(ybf, 0, sizeof(*ybf));

    SVT_CALLOC_NO_CHECK(ybf->buffers[0], 1, sizeof(uint16_t) * (size_t)y_stride * y_h);
    SVT_CALLOC_NO_CHECK(ybf->buffers[1], 1, sizeof(uint16_t) * (size_t)uv_stride * uv_h);
    SVT_CALLOC_NO_CHECK(ybf->buffers[2], 1, sizeof(uint16_t) * (size_t)uv_stride * uv_h);
    ybf->strides[0]      = y_stride;
    ybf->strides[1]      = uv_stride;
    ybf->widths[0]       = width;
    ybf->widths[1]       = width >> ss_x;
    ybf->heights[0]      = height;
    ybf->heights[1]      = height >> ss_y;
    ybf->crop_widths[0]  = width;
    ybf->crop_widths[1]  = width >> ss_x;
    ybf->crop_heights[0] = height;
    ybf->crop_heights[1] = height >> ss_y;
    ybf->subsampling_x   = ss_x;
    ybf->subsampling_y   = ss_y;
    ybf->border          = border;
    return 0;
}

int avm_realloc_tip_frame_buffer(YV12_BUFFER_CONFIG* ybf, int width, int height, int ss_x, int ss_y, int border,
                                 int byte_alignment, void* fb, void* cb, void* cb_priv, bool alloc_pyramid) {
    int return_error;

    if (!ybf) {
        return -1;
    }

    for (int p = 0; p < 3; ++p) {
        if (ybf->store_buf_adr[p]) {
            ybf->buffers[p] = ybf->store_buf_adr[p];
        }
    }

    return_error = avm_realloc_frame_buffer(
        ybf, width, height, ss_x, ss_y, border, byte_alignment, fb, cb, cb_priv, alloc_pyramid);
    if (return_error) {
        return return_error;
    }

    ybf->store_buf_adr[0] = ybf->buffers[0];
    ybf->store_buf_adr[1] = ybf->buffers[1];
    ybf->store_buf_adr[2] = ybf->buffers[2];
    ybf->buffers[0] += (size_t)border * ybf->y_stride + border;
    ybf->buffers[1] += (size_t)border * ybf->uv_stride + border;
    ybf->buffers[2] += (size_t)border * ybf->uv_stride + border;
    return 0;
}

int avm_realloc_tip_frame_buffer_lbd(YV12_BUFFER_CONFIG* ybf, int width, int height, int ss_x, int ss_y, int border) {
    if (!ybf) {
        return -1;
    }
    for (int p = 0; p < 3; p++) {
        SVT_FREE(ybf->store_buf_adr8[p]);
    }
    memset(ybf, 0, sizeof(*ybf));
    // The layout of the 16-bit TIP frame
    const int aligned_w = (width + 15) & ~15;
    const int aligned_h = (height + 15) & ~15;
    const int y_stride  = aligned_w + 2 * border;
    const int uv_stride = (aligned_w >> ss_x) + 2 * border;
    const int y_h       = aligned_h + 2 * border;
    const int uv_h      = (aligned_h >> ss_y) + 2 * border;
    SVT_CALLOC_NO_CHECK(ybf->store_buf_adr8[0], 1, (size_t)y_stride * y_h);
    SVT_CALLOC_NO_CHECK(ybf->store_buf_adr8[1], 1, (size_t)uv_stride * uv_h);
    SVT_CALLOC_NO_CHECK(ybf->store_buf_adr8[2], 1, (size_t)uv_stride * uv_h);
    if (!ybf->store_buf_adr8[0] || !ybf->store_buf_adr8[1] || !ybf->store_buf_adr8[2]) {
        return -1;
    }
    ybf->strides[0]      = y_stride;
    ybf->strides[1]      = uv_stride;
    ybf->widths[0]       = width;
    ybf->widths[1]       = width >> ss_x;
    ybf->heights[0]      = height;
    ybf->heights[1]      = height >> ss_y;
    ybf->crop_widths[0]  = width;
    ybf->crop_widths[1]  = width >> ss_x;
    ybf->crop_heights[0] = height;
    ybf->crop_heights[1] = height >> ss_y;
    ybf->subsampling_x   = ss_x;
    ybf->subsampling_y   = ss_y;
    ybf->border          = border;
    ybf->buffers8[0]     = ybf->store_buf_adr8[0] + (size_t)border * y_stride + border;
    ybf->buffers8[1]     = ybf->store_buf_adr8[1] + (size_t)border * uv_stride + border;
    ybf->buffers8[2]     = ybf->store_buf_adr8[2] + (size_t)border * uv_stride + border;
    return 0;
}

// Set up the MACROBLOCK the LR search needs: plane subsampling, frame entropy context, RD
// multiplier, and LR mode costs (svt_av2_fill_lr_rates).
static void lr_setup_x(MACROBLOCK* x, ModeCosts* mode_costs, PictureControlSet* pcs, AV2_COMMON* cm, int num_planes,
                       int rdmult) {
    memset(x, 0, sizeof(*x));
    x->mode_costs = mode_costs; // MACROBLOCK only points at cost tables; LR owns this one
    for (int pli = 0; pli < num_planes; pli++) {
        x->e_mbd.plane[pli].subsampling_x = pli ? cm->seq_params.subsampling_x : 0;
        x->e_mbd.plane[pli].subsampling_y = pli ? cm->seq_params.subsampling_y : 0;
    }
    x->e_mbd.tile_ctx = &pcs->md_frame_context;
    x->rdmult         = rdmult;
    svt_av2_fill_lr_rates(x->mode_costs, x->e_mbd.tile_ctx);
}

// Bridge the saved stripe boundaries into av2cm->rst_info (the two structs differ: uint8_t*/no count
// vs uint16_t*/num_stripes).
static void lr_bridge_boundaries(AV2_COMMON* av2cm, PictureControlSet* pcs, int num_planes, bool is_16bit) {
    const int mi_rows     = av2cm->mi_params.mi_rows;
    const int ext_h       = RESTORATION_UNIT_OFFSET + (mi_rows << MI_SIZE_LOG2);
    const int num_stripes = (ext_h + 63) / 64;
    for (int p = 0; p < num_planes; p++) {
        const Sv1RestorationStripeBoundaries* av1b   = &pcs->rst_info[p].boundaries;
        RestorationStripeBoundaries*          av2b   = &av2cm->rst_info[p].boundaries;
        const int                             stride = av1b->stripe_boundary_stride;
        av2b->stripe_boundary_stride                 = stride;
        av2b->num_stripes                            = num_stripes;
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
}

// Free the widened 16-bit boundary buffers from lr_bridge_boundaries (8-bit only; 16-bit aliases).
static void lr_free_bridged_boundaries(AV2_COMMON* av2cm, int num_planes, bool is_16bit) {
    if (is_16bit) {
        return;
    }
    for (int p = 0; p < num_planes; p++) {
        RestorationStripeBoundaries* av2b = &av2cm->rst_info[p].boundaries;
        SVT_FREE(av2b->stripe_boundary_above);
        SVT_FREE(av2b->stripe_boundary_below);
    }
}

// Allocate the per-4x4 WienerNonsep classification map (wiener_class_id[plane]): SB-aligned frame
// dims, one entry per 4x4. Per-frame scratch the classifier fills during search and apply.
static void lr_alloc_wiener_class_id(AV2_COMMON* av2cm) {
    CommonModeInfoParams* mip = &av2cm->mi_params;
    for (int plane = 0; plane < MAX_MB_PLANE; plane++) {
        int w            = mip->mi_cols << MI_SIZE_LOG2;
        int h            = mip->mi_rows << MI_SIZE_LOG2;
        w                = ((w + MAX_SB_SIZE - 1) >> MAX_SB_SIZE_LOG2) << MAX_SB_SIZE_LOG2;
        h                = ((h + MAX_SB_SIZE - 1) >> MAX_SB_SIZE_LOG2) << MAX_SB_SIZE_LOG2;
        const int stride = (w + MIN_TX_SIZE - 1) >> MIN_TX_SIZE_LOG2;
        const int rows   = (h + MIN_TX_SIZE - 1) >> MIN_TX_SIZE_LOG2;
        SVT_CALLOC_NO_CHECK(mip->wiener_class_id[plane], (size_t)rows * stride, sizeof(uint8_t));
        mip->wiener_class_id_buf_size[plane] = (uint32_t)(rows * stride);
        mip->wiener_class_id_stride[plane]   = (uint32_t)stride;
    }
}

static void lr_free_wiener_class_id(AV2_COMMON* av2cm) {
    CommonModeInfoParams* mip = &av2cm->mi_params;
    for (int plane = 0; plane < MAX_MB_PLANE; plane++) {
        SVT_FREE(mip->wiener_class_id[plane]);
        mip->wiener_class_id_buf_size[plane] = 0;
        mip->wiener_class_id_stride[plane]   = 0;
    }
}

// ===================================================================================================
// ORCHESTRATORS (search + apply)
// The two public entry points rest_process calls. Each wraps the shadows -> prepares the restoration
// inputs via the adapters above -> runs the search/apply -> frees its scratch.
// ===================================================================================================

/*
Runs the RD search that chooses the loop-restoration parameters for the frame and stores them
in cm->rst_info (per plane and per restoration unit). This is the data the apply stage later
reads. The search expects its inputs on the cm structure rather than as arguments, so this
function wraps the 16-bit shadow buffers into the cm structs, seeds the few fields the search
needs, runs the search, and then frees the scratch it allocated:
  1. wrap the 16-bit recon (search input) and source (target) shadows, and bridge the stripe boundaries;
  2. point cm->cur_frame at the recon shadow, since the search reads its input frame from there;
  3. seed the restoration-unit sizes and the per-plane loop-restoration tool config;
  4. set up the MACROBLOCK and translate the frame's WN level into the search options (lpf_sf);
  5. allocate the scratch the search needs (trial rst_frame, rlbs line buffer, wiener_class_id, frame-filter dictionary);
  6. run av2_pick_filter_restoration, restore cm->cur_frame, and free the scratch.
*/
void svt_av2_lr_search(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs       = pcs->ppcs;
    AV2_COMMON*              av2cm      = ppcs->av2_cm;
    const int                num_planes = av2_num_planes(av2cm);
    const int                mi_cols    = av2cm->mi_params.mi_cols;
    const int                mi_rows    = av2cm->mi_params.mi_rows;

    // 1. Wrap the recon (input) and source (target) shadows; bridge the stripe boundaries.
    YV12_BUFFER_CONFIG recon16, src16;
    lr_wrap_yv12(&recon16, av2cm, pcs->lr_shadow_recon, num_planes, mi_cols, mi_rows);
    lr_wrap_yv12(&src16, av2cm, pcs->lr_shadow_src, num_planes, mi_cols, mi_rows);
    const bool is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    lr_bridge_boundaries(av2cm, pcs, num_planes, is_16bit);

    // 2. Point cm->cur_frame at the recon shadow (search input); restored after the search.
    RefCntBuffer lr_cur_frame;
    memset(&lr_cur_frame, 0, sizeof(lr_cur_frame));
    lr_cur_frame.buf              = recon16;
    RefCntBuffer* saved_cur_frame = av2cm->cur_frame;
    av2cm->cur_frame              = &lr_cur_frame;

    // 3a. Seed the RU size bounds.
    set_restoration_unit_size(av2cm,
                              av2cm->width,
                              av2cm->height,
                              av2cm->seq_params.subsampling_x,
                              av2cm->seq_params.subsampling_y,
                              av2cm->rst_info,
                              ppcs->wn_filter_ctrls.avm_forced_ru_size);

    // 3b. Per-plane LR tool config from the disable mask (used by both the search and header signaling).
    for (int p = 0; p < num_planes; p++) {
        av2_set_lr_tools(av2cm->seq_params.lr_tools_disable_mask[p > 0 ? 1 : 0], p, &av2cm->features);
    }

    // 4. Set up the MACROBLOCK; map the WN level to search options (chroma on/off, refine cap).
    const int   rdmult = av2_compute_rd_mult(av2cm, ppcs->frm_hdr.quantization_params.base_q_idx);
    MACROBLOCK* x;
    ModeCosts*  lr_mode_costs;
    SVT_CALLOC_NO_CHECK(x, 1, sizeof(*x));
    SVT_CALLOC_NO_CHECK(lr_mode_costs, 1, sizeof(*lr_mode_costs));
    lr_setup_x(x, lr_mode_costs, pcs, av2cm, num_planes, rdmult);

    const WnFilterCtrls*       wnc = &ppcs->wn_filter_ctrls;
    LOOP_FILTER_SPEED_FEATURES lpf_sf;
    memset(&lpf_sf, 0, sizeof(lpf_sf));
    // Chroma: off, or searched on the base layer only
    lpf_sf.disable_loop_restoration_chroma = !wnc->avm_search_chroma ||
        (wnc->avm_chroma_base_only && ppcs->temporal_layer_index > 0);
    lpf_sf.disable_lr_filter                   = !wnc->enabled;
    lpf_sf.wienerns_refine_iters               = wnc->avm_refine_iters;
    lpf_sf.reduce_lr_unit_size_by_pyr          = wnc->avm_reduce_ru_size_by_pyr;
    lpf_sf.reduce_lr_unit_size_by_pyr_drop_low = wnc->avm_reduce_ru_size_by_pyr_drop_low;
    lpf_sf.wienerns_fast_frame_filter_opt      = wnc->avm_fast_frame_filter_opt;
    lpf_sf.skip_wienerns_frame_filter_rounding = wnc->avm_skip_frame_filter_rounding;
    lpf_sf.wienerns_use_ref_frame_filters      = wnc->avm_use_ref_frame_filters;
    lpf_sf.wienerns_stat_merge_eval            = wnc->avm_stat_merge_eval;
    lpf_sf.wienerns_stat_class_search          = wnc->avm_stat_class_search;

    // 5. Allocate search scratch (trial rst_frame, rlbs, wiener_class_id, frame-filter dictionary).
    avm_realloc_frame_buffer(&av2cm->rst_frame,
                             recon16.widths[0],
                             recon16.heights[0],
                             av2cm->seq_params.subsampling_x,
                             av2cm->seq_params.subsampling_y,
                             AVM_RESTORATION_FRAME_BORDER,
                             av2cm->features.byte_alignment,
                             NULL,
                             NULL,
                             NULL,
                             false);
    av2cm->rlbs = NULL;
    av2_alloc_restoration_line_buffers(av2cm, &av2cm->rlbs);
    lr_alloc_wiener_class_id(av2cm);
    allocate_frame_filter_dictionary(av2cm);
    translate_pcwiener_filters_to_wienerns(av2cm);

    // 6. Run the search, restore cm->cur_frame, free scratch (the apply allocates its own).
    av2_pick_filter_restoration(&src16, av2cm, x, rdmult, &lpf_sf, &av2cm->rst_frame);
    av2cm->cur_frame = saved_cur_frame;
    SVT_FREE(lr_mode_costs);
    SVT_FREE(x);

    for (int p = 0; p < 3; p++) {
        SVT_FREE(av2cm->rst_frame.buffers[p]);
    }
    memset(&av2cm->rst_frame, 0, sizeof(av2cm->rst_frame));
    av2_free_restoration_line_buffers(av2cm->rlbs);
    av2cm->rlbs = NULL;
    lr_free_wiener_class_id(av2cm);
    free_frame_filter_dictionary(av2cm);
    lr_free_bridged_boundaries(av2cm, num_planes, is_16bit);
}

/*
Apply loop restoration to the recon shadow using the parameters the search chose (cm->rst_info),
then write the filtered result back to the recon. Mirrors the search glue's setup:
  1. bail out if no plane has restoration enabled;
  2. wrap the recon shadow as the frame to filter and bridge the stripe boundaries;
  3. point cm->cur_frame at the recon shadow (the apply reads it for the UV-from-luma copy);
  4. allocate the apply scratch (rlbs line buffer, wiener_class_id, per-stripe lru_stripe_buf);
  5. copy the frame-level filters into every WN unit (matching the decoder) before filtering;
  6. run av2_loop_restoration_filter_frame, restore cm->cur_frame, and free the scratch;
  7. write the filtered shadow back to the recon and free the dst + boundary scratch.
*/
void svt_av2_lr_frame(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs       = pcs->ppcs;
    AV2_COMMON*              av2cm      = ppcs->av2_cm;
    bool                     is_16bit   = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    const int                num_planes = av2_num_planes(av2cm);
    const int                mi_cols    = av2cm->mi_params.mi_cols;
    const int                mi_rows    = av2cm->mi_params.mi_rows;

    // 1. Nothing enabled -> nothing to do.
    if (av2cm->rst_info[0].frame_restoration_type == RESTORE_NONE &&
        av2cm->rst_info[1].frame_restoration_type == RESTORE_NONE &&
        av2cm->rst_info[2].frame_restoration_type == RESTORE_NONE) {
        return;
    }

    PictureBufferDesc* recon_pic;
    svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

    // 2. Wrap the recon shadow (filtered in place); bridge the stripe boundaries.
    YV12_BUFFER_CONFIG recon16;
    lr_wrap_yv12(&recon16, av2cm, pcs->lr_shadow_recon, num_planes, mi_cols, mi_rows);
    lr_bridge_boundaries(av2cm, pcs, num_planes, is_16bit);

    // 3. Point cm->cur_frame at the recon shadow (used for the UV-from-luma copy); restored after.
    RefCntBuffer lr_cur_frame;
    memset(&lr_cur_frame, 0, sizeof(lr_cur_frame));
    lr_cur_frame.buf              = recon16;
    RefCntBuffer* saved_cur_frame = av2cm->cur_frame;
    av2cm->cur_frame              = &lr_cur_frame;

    // 4. Apply scratch: rlbs, wiener_class_id, and lru_stripe_buf (per-stripe filter input; NULL otherwise -> crash).
    av2cm->rlbs = NULL;
    av2_alloc_restoration_line_buffers(av2cm, &av2cm->rlbs);
    lr_alloc_wiener_class_id(av2cm);
    {
        const int lru_stride = RESTORATION_WIDTH_MAX + 2 * RESTORATION_BORDER_HORZ;
        const int lru_rows   = RESTORATION_PROC_UNIT_SIZE + 4 * RESTORATION_BORDER_VERT + 8;
        SVT_CALLOC_NO_CHECK(av2cm->lru_stripe_buf, (size_t)lru_stride * lru_rows, sizeof(uint16_t));
    }

    // 5. Copy frame-level filters into every WN unit before applying.
    for (int _p = 0; _p < num_planes; _p++) {
        RestorationInfo* _rsi = &av2cm->rst_info[_p];
        if ((_rsi->frame_restoration_type == RESTORE_WIENER_NONSEP ||
             _rsi->frame_restoration_type == RESTORE_SWITCHABLE) &&
            _rsi->frame_filters_on) {
            const int _nunits = _rsi->horz_units_per_frame * _rsi->vert_units_per_frame;
            for (int _u = 0; _u < _nunits; ++_u) {
                RestorationUnitInfo* _rui = &_rsi->unit_info[_u];
                if (_rui->restoration_type == RESTORE_WIENER_NONSEP) {
                    // Match per-RU num_classes to the frame count before the copy.
                    _rui->wienerns_info.num_classes = _rsi->num_filter_classes;
                    copy_nsfilter_taps(&_rui->wienerns_info, &_rsi->frame_filters);
                }
            }
        }
    }

    // 6. Run the apply, restore cm->cur_frame, free the scratch.
    AV2LrStruct lr_ctxt;
    memset(&lr_ctxt, 0, sizeof(lr_ctxt));
    av2_loop_restoration_filter_frame(&recon16, av2cm, /*optimized_lr=*/0, &lr_ctxt);
    av2cm->cur_frame = saved_cur_frame;
    av2_free_restoration_line_buffers(av2cm->rlbs);
    av2cm->rlbs = NULL;
    lr_free_wiener_class_id(av2cm);
    SVT_FREE(av2cm->lru_stripe_buf);

    // 7. Write the filtered shadow back to the recon (16->8 or 16->16); free dst + boundary scratch.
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

    for (int p = 0; p < 3; p++) {
        SVT_FREE(av2cm->rst_frame.buffers[p]);
    }
    memset(&av2cm->rst_frame, 0, sizeof(av2cm->rst_frame));
    lr_free_bridged_boundaries(av2cm, num_planes, is_16bit);
}
