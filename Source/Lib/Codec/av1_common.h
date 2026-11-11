/*
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include "definitions.h"
#include "enc_rest.h"

#ifndef av1_common_h
#define av1_common_h

#ifdef __cplusplus
extern "C" {
#endif

// Segment Macros
#define SEGMENT_ROW_COMPLETION_TEST(mask, row_index, width) \
    ((((mask) >> ((row_index) * (width))) & ((1ull << (width)) - 1)) == ((1ull << (width)) - 1))
#define SEGMENT_CONVERT_IDX_TO_XY(index, x, y, pic_width_in_sb)    \
    MULTI_LINE_MACRO_BEGIN(y) = (index) / (pic_width_in_sb);       \
    (x)                       = (index) - (y) * (pic_width_in_sb); \
    MULTI_LINE_MACRO_END
#define SEGMENT_START_IDX(index, pic_size_in_sb, num_of_seg) (((index) * (pic_size_in_sb)) / (num_of_seg))
#define SEGMENT_END_IDX(index, pic_size_in_sb, num_of_seg) ((((index) + 1) * (pic_size_in_sb)) / (num_of_seg))

typedef struct WnFilterCtrls {
    bool     enabled;
    bool     avm_search_chroma; // 1: search LR for chroma planes too; 0: luma-only
    uint8_t  avm_refine_iters; // WN coordinate-descent refinement cap [0..4]; 4 = full convergence
    uint16_t avm_forced_ru_size; // 0: sweep all RU sizes (default); >0: force this luma RU size (px), single-pass
    bool     avm_reduce_ru_size_by_pyr;
    bool     avm_reduce_ru_size_by_pyr_drop_low;
    bool     avm_fast_frame_filter_opt;
    bool     avm_skip_frame_filter_rounding; // 1: skip the WIENER_NONSEP frame filter rounding refinement
    uint8_t  skip_top_layers; // no search on this many top temporal layers (0: search every layer)
    bool     avm_use_ref_frame_filters; // 1: use a reference frame's frame filters, skip the class-count search
    bool     avm_chroma_base_only; // 1: search chroma on the base layer only
    bool     avm_stat_merge_eval; // 1: evaluate the per-RU merge candidates from the RU statistics
    bool     avm_stat_class_search;
} WnFilterCtrls;

typedef struct CcsoCtrls {
    bool    enabled; // 1: run the CCSO search + apply for this frame
    uint8_t ccso_early_termination; // 1: skip the scale/BO pair after 3 misses, 2: stop plane search once cost stalls
    bool    ccso_luma_bypass; // 1 : enable CCSO luma search bypass based on chroma decision
    bool    ccso_param_reuse; // 1: reuse CCSO parameters from a signaled reference frame
    bool    ccso_reuse_bo_class_stats; // 1: gather BO stats once at the finest band count, sum for coarser ones
    int     ccso_max_band_candidates; // stop the plane search after this many band candidates, 0: no limit
    uint8_t skip_top_layers; // no search on this many top temporal layers (0: search every layer)
    // 1: search the parameters in the ranked order of AVM 32383acba (uses the pass counts and the edge offset band
    // mask), 0: search them in nested loops (uses ccso_early_termination, ccso_luma_bypass and
    // ccso_max_band_candidates, and needs ccso_eo_band_mask = 15)
    bool ccso_ranked_search;
    // Stop the ranked CCSO parameter search after this many consecutive passes without rd cost gain, 0: search
    // every pass
    int ccso_terminate_search_luma_pass_count;
    int ccso_terminate_search_chroma_pass_count;
    // Bit mask of the edge offset max_band_log2 values searched for every edge offset pass (band offset passes are
    // not affected)
    int ccso_eo_band_mask;
    // If set, the CCSO search computes the distortion of every filter unit from
    // the class statistics instead of filtering the plane.
    int ccso_dist_from_stats;
} CcsoCtrls;

typedef struct GdfCtrls {
    bool    enabled;
    uint8_t prune_qp_cands; // 0: search all QP models, 1: only the 2 highest, 2: only the highest
} GdfCtrls;

typedef struct Av1Common {
    int32_t  mi_rows;
    int32_t  mi_cols;
    uint8_t* last_frame_seg_map;
    int32_t  mi_stride;

    // Marks if we need to use 16bit frame buffers (1: yes, 0: no).
    int32_t                   use_highbitdepth;
    int32_t                   bit_depth;
    int32_t                   color_format;
    int32_t                   subsampling_x;
    int32_t                   subsampling_y;
    struct PictureControlSet* child_pcs;
    // Output of loop restoration
    Yv12BufferConfig  rst_frame;
    Yv12BufferConfig* frame_to_show;
    int32_t           byte_alignment;
    int32_t           last_tile_cols, last_tile_rows;
    int32_t           log2_tile_cols; // only valid for uniform tiles
    int32_t           log2_tile_rows; // only valid for uniform tiles
    int32_t           tile_width, tile_height; // In MI units

    //    SeqHeader                       *seq_header_ptr;
    FrameSize frm_size;
    TilesInfo tiles_info;

} Av1Common;

#ifdef __cplusplus
}
#endif
#endif // av1_common_h
