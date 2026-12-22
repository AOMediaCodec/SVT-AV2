/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef me_context_h
#define me_context_h

#include "definitions.h"
#include "pcs.h"
#include "coding_unit.h"
#include "object.h"
#ifdef __cplusplus
extern "C" {
#endif

#define VARIANCE_PRECISION 16

typedef enum MeType {
    ME_CLOSE_LOOP  = 0,
    ME_MCTF        = 1,
    ME_TPL         = 2,
    ME_OPEN_LOOP   = 3,
    ME_FIRST_PASS  = 4,
    ME_DG_DETECTOR = 5
} MeType;

typedef struct MeHmeRefPruneCtrls {
    bool enable_me_hme_ref_pruning;
    // TH used to prune references based on hme sad deviation
    uint16_t prune_ref_if_hme_sad_dev_bigger_than_th;
    // TH used to prune references based on me sad deviation
    uint16_t prune_ref_if_me_sad_dev_bigger_than_th;
    uint32_t zz_sad_th; // enable zz based ref pruning if zz sad < this threshold. set to zero to disable.
    uint16_t zz_sad_pct; // prune the ref that has sad-deviation-to-best > th_percentage
    uint32_t phme_sad_th; // enable preHme based ref pruning if prehme sad < this threshold. set to zero to disable.
    uint16_t phme_sad_pct; // prune the ref that has sad-deviation-to-best > th_percentage
} MeHmeRefPruneCtrls;

typedef struct MeSrCtrls {
    uint8_t enable_me_sr_adjustment;
    // reduce the ME search region if HME MVs and HME sad are small
    uint16_t reduce_me_sr_based_on_mv_length_th;
    // reduce the ME search region if HME MVs and HME sad are small
    uint16_t stationary_hme_sad_abs_th;
    // Reduction factor for the ME search region if HME MVs and HME sad are small
    uint16_t stationary_me_sr_divisor;
    // reduce the ME search region if HME sad is small
    uint16_t reduce_me_sr_based_on_hme_sad_abs_th;
    // Reduction factor for the ME search region if HME sad is small
    uint16_t me_sr_divisor_for_low_hme_sad;
    uint8_t  distance_based_hme_resizing; // scale down the HME search area for high ref-indices
} MeSrCtrls;

/* Me8x8VarCtrls will adjust the ME search area based on the 8x8 SAD variance of the search centre. The minimum
* search dimensions will be limited to height=8, width=3 when the algorithm is used.  Consequently, this
* algorithm will be bypassed if height * width <= 24.
*/
typedef struct Me8x8VarCtrls {
    // If true, adjust the ME search area based on the variance of the 8x8 SAD of the search centre
    uint8_t enabled;
    // If ME 8x8 SAD variance is below me_sr_div4_th, divide the search area width/height by 4
    uint32_t me_sr_div4_th;
    // If ME 8x8 SAD variance is below me_sr_div2_th, divide the search area width/height by 2
    uint32_t me_sr_div2_th;
    // If ME 8x8 SAD variance is above me_sr_mult2_th, multiply the search area width/height by 2
    uint32_t me_sr_mult2_th;
} Me8x8VarCtrls;

#define SEARCH_REGION_COUNT 2

typedef struct SearchArea {
    uint16_t width; // search area width
    uint16_t height; // search area height
} SearchArea;

typedef struct SearchAreaMinMax {
    SearchArea sa_min; // min search area
    SearchArea sa_max; // max search area
} SearchAreaMinMax;

typedef struct SearchInfo {
    SearchArea sa; // search area sizes
    Mv         best_mv; // best mv
    uint64_t   sad; // best sad
    uint8_t    valid; //1 if the mv+sad are valid; invalid for some pruned references.
} SearchInfo;

typedef struct PreHmeCtrls {
    uint8_t          enable;
    SearchAreaMinMax prehme_sa_cfg[SEARCH_REGION_COUNT];
    uint8_t          skip_search_line; //if 1 skips every other search region line
} PreHmeCtrls;

typedef struct SearchResults {
    int16_t  hme_sc_x; // hme search centre x
    int16_t  hme_sc_y; // hme search centre y
    uint64_t hme_sad; // hme sad
    uint8_t  do_ref; // to process this ref in ME or not
} SearchResults;

typedef struct MvBasedSearchAdj {
    bool enabled;
    // if true, apply search area increase to nearest ref frame only (ref_idx == 0)
    bool nearest_ref_only;
    // If an MV component of the ME search centre is larger than the TH, increase the search area
    // of that component by the sa_multiplier
    uint16_t mv_size_th;
    uint16_t sa_multiplier;
} MvBasedSearchAdj;

typedef struct MeContext {
    Dctor dctor;
#ifdef SVT_AV2_VULKAN
    struct SvtCompute *compute;
    bool compute_pending;
#endif
    // Search region stride
    uint32_t interpolated_full_stride[INTER_REFS_PER_FRAME];
    uint32_t me_distortion[ME_BLOCK_COUNT];

    uint32_t   tf_decay_factor_fp16[MAX_PLANES];
    double     tf_decay_factor[3];
    TfControls tf_ctrls;

    uint8_t* b64_src_ptr;
    uint32_t b64_src_stride;

    uint8_t*           quarter_b64_buffer;
    uint32_t           quarter_b64_buffer_stride;
    uint8_t*           sixteenth_b64_buffer;
    uint32_t           sixteenth_b64_buffer_stride;
    uint8_t*           integer_buffer_ptr[INTER_REFS_PER_FRAME];
    uint32_t*          p_best_sad_8x8;
    uint32_t*          p_best_sad_16x16;
    uint32_t*          p_best_sad_32x32;
    uint32_t*          p_best_sad_64x64;
    uint32_t*          p_best_mv8x8;
    uint32_t*          p_best_mv16x16;
    uint32_t*          p_best_mv32x32;
    uint32_t*          p_best_mv64x64;
    uint32_t           p_sad32x32[4];
    uint32_t           p_sad16x16[16];
    uint32_t           p_sad8x8[64];
    uint32_t           p_sb_best_sad[INTER_REFS_PER_FRAME][ME_BLOCK_COUNT];
    uint32_t           p_sb_best_mv[INTER_REFS_PER_FRAME][ME_BLOCK_COUNT];
    uint32_t*          p_best_full_pel_mv8x8;
    uint32_t*          p_best_full_pel_mv16x16;
    uint32_t*          p_best_full_pel_mv32x32;
    uint32_t*          p_best_full_pel_mv64x64;
    uint16_t*          p_eight_pos_sad16x16;
    uint32_t           p_eight_sad32x32[4][8];
    uint32_t           p_eight_sad16x16[16][8];
    uint32_t           p_eight_sad8x8[64][8];
    uint8_t            hme_search_method;
    uint8_t            me_search_method;
    bool               enable_hme_flag;
    bool               enable_hme_level0_flag;
    bool               enable_hme_level1_flag;
    bool               enable_hme_level2_flag;
    MeHmeRefPruneCtrls me_hme_prune_ctrls;
    MeSrCtrls          me_sr_adjustment_ctrls;
    Me8x8VarCtrls      me_8x8_var_ctrls;
    MvBasedSearchAdj   mv_based_sa_adj;
    // Full-pel ME picks on SAD + MV cost (SAD units per MV bit; 0: off); the reported SADs stay pure SAD
    uint16_t me_mv_sad_per_bit;
    // ME
    SearchAreaMinMax me_sa;

    // HME
    uint16_t         num_hme_sa_w;
    uint16_t         num_hme_sa_h;
    SearchAreaMinMax hme_l0_sa; // Total HME Level-0 search area
    SearchAreaMinMax hme_l0_sa_default_tf; // Total HME Level-0 search area TF
    SearchArea       hme_l1_sa; // HME Level-1 search area per HME-L0 search centre
    SearchArea       hme_l2_sa; // HME Level-2 search area per HME-L1 search centre
    SearchResults    search_results[INTER_REFS_PER_FRAME];
    uint32_t         reduce_me_sr_divisor[INTER_REFS_PER_FRAME];

    SearchInfo  prehme_data[INTER_REFS_PER_FRAME][SEARCH_REGION_COUNT];
    PreHmeCtrls prehme_ctrl;
    int16_t     x_hme_level0_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    int16_t     y_hme_level0_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    uint64_t    hme_level0_sad[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                              [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    int16_t     x_hme_level1_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    int16_t     y_hme_level1_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    uint64_t    hme_level1_sad[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                              [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    int16_t     x_hme_level2_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    int16_t     y_hme_level2_search_center[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                                          [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    uint64_t    hme_level2_sad[INTER_REFS_PER_FRAME][SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT]
                              [SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
    // ------- Context for Alt-Ref ME ------
    void* alt_ref_reference_ptr;
    // Open Loop ME
    MeType me_type;

    // Total number of reference frames to consider. Needed b/c TF doesn't search num_total_refs
    uint8_t num_of_ref_to_search;
#if OPT_ME_STATIC_B64
    uint32_t me_static_b64_th; // zz_sad threshold for skipping integer ME on static 64x64 blocks
#endif
    uint8_t temporal_layer_index;
    // Flag will be true if the current frame is used as a reference picture by other frames.
    bool                      is_ref;
    DownScaledBufDescPtrArray me_ds_ref_array[INTER_REFS_PER_FRAME];
    // Picture distance the search areas use for a reference at distance 0 (the inter-view references of a dependent
    // view, multi-view); 0: none
    uint16_t iv_pseudo_dist;
    // tf
    uint8_t  tf_chroma;
    int      tf_frame_index;
    int      tf_index_center;
    int16_t  tf_64x64_mv_x;
    int16_t  tf_64x64_mv_y;
    uint64_t tf_64x64_block_error;
    int16_t  tf_16x16_mv_x[16];
    int16_t  tf_16x16_mv_y[16];
    uint64_t tf_16x16_block_error[16];
    int16_t  tf_8x8_mv_x[64];
    int16_t  tf_8x8_mv_y[64];
    uint64_t tf_8x8_block_error[64];
    int      tf_16x16_block_split_flag[4][4];
    int16_t  tf_32x32_mv_x[4];
    int16_t  tf_32x32_mv_y[4];
    uint64_t tf_32x32_block_error[4];
    int      tf_32x32_block_split_flag[4];
    int      tf_block_row;
    int      tf_block_col;
    uint32_t idx_32x32;
    uint16_t tf_mv_dist_th;
    int32_t  prune_me_candidates_th;
    uint8_t  sc_class_me_boost;
    uint8_t  reduce_hme_l0_sr_th_min;
    uint8_t  reduce_hme_l0_sr_th_max;
    uint32_t tf_me_exit_th;
    uint8_t  tf_use_pred_64x64_only_th;
    uint32_t zz_sad[INTER_REFS_PER_FRAME];
    uint32_t me_early_exit_th;
    uint32_t me_safe_limit_zz_th;
    uint32_t tf_tot_vert_blks; //total vertical motion blocks in TF
    uint32_t tf_tot_horz_blks; //total horizontal motion blocks in TF
    uint32_t b64_width;
    uint32_t b64_height;
    uint8_t  performed_phme[INTER_REFS_PER_FRAME][2];
    uint32_t prev_me_stage_based_exit_th;
} MeContext;

typedef uint64_t (*SVT_ME_DISTORTION_FUNC)(uint8_t* src, uint32_t src_stride, uint8_t* ref, uint32_t ref_stride,
                                           uint32_t width, uint32_t height);
SvtErrorType svt_aom_me_context_ctor(MeContext* object_ptr);

#ifdef __cplusplus
}
#endif
#endif // me_context_h
