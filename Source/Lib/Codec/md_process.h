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

#ifndef md_process_h
#define md_process_h

#include "definitions.h"
#include "mode_decision.h"
#include "sys_resource_manager.h"
#include "pic_buffer_desc.h"
#include "reference_object.h"
#include "neighbor_arrays.h"
#include "object.h"
#include "enc_inter_prediction.h"

#include "avm_compat/av2/common/blockd.h"
#include "avm_compat/av2/encoder/mcomp2.h"
#include "avm_compat/av2/encoder/hash_motion.h"

#ifdef __cplusplus
extern "C" {
#endif

// CfL mini frame-recon windows: interior origin at (MARGIN, MARGIN), neighbor strips above/left.
// Luma margin = deepest read (4: MHCCP reads 4 luma lines; CfL ds filters read 3); the luma
// interior is memcpy-staged and C-read only. Chroma reads need 2 (MHCCP), but the margin is
// padded to 16 so the SIMD intra kernels writing the interior get 32B-aligned rows (32x32 DC).
#define CFL_WIN_COEFF_PER_PLANE 1024

#define CFL_NBR_LUMA_MARGIN 4
#define CFL_NBR_LUMA_DIM (2 * CFL_BUF_LINE + 2 * CFL_NBR_LUMA_MARGIN) // 264: 2x the block for MHCCP
#define CFL_NBR_CHROMA_MARGIN 16
#define CFL_NBR_CHROMA_DIM (CFL_BUF_LINE + 2 * CFL_NBR_CHROMA_MARGIN) // 160

// MRLS (Multiple Reference Line Selection) neighbor window, staged the same way as the CfL
// window. Margin = MRL_LINE_NUMBER real reference lines.
#define MRL_NBR_LUMA_MARGIN MRL_LINE_NUMBER
#define MRL_NBR_LUMA_ALIGN_MARGIN 8
#define MRL_NBR_LUMA_DIM (MAX_SB_SIZE + 2 * MRL_NBR_LUMA_ALIGN_MARGIN)

#define INTRA_WIN_ORIGIN_X 16 // 32-byte aligned origin: the SIMD intra kernels may use aligned stores
#define INTRA_WIN_ORIGIN_Y MRL_LINE_NUMBER // the MRL reference lines above
#define INTRA_WIN_DIM_X(sb_size) (INTRA_WIN_ORIGIN_X + 2 * (sb_size) + 16) // 32-byte aligned rows
#define INTRA_WIN_DIM_Y(sb_size) (INTRA_WIN_ORIGIN_Y + 2 * (sb_size) + MRL_LINE_NUMBER)
// Partition-search trial deblock: above/left context staged around the block (filters reach 14 px)
#define DLK_RD_MARGIN 16

#define BAWP_WIN_TOP_MARGIN BAWP_REF_LINES
#define BAWP_WIN_LEFT_MARGIN 16

/**************************************
 * Coding Loop Context
 **************************************/
typedef struct MdEncPassCuData {
    uint64_t chroma_distortion;
} MdEncPassCuData;

typedef struct RefResults {
    // to process this ref or not
    uint8_t do_ref;
} RefResults;

typedef struct PmeResults {
    // distortion
    uint32_t dist;
} PmeResults;

typedef enum InterCandGroup {
    // elementary-groups
    PA_ME_GROUP,
    UNI_3x3_GROUP,
    BI_3x3_GROUP,
    NEW_NEAR_GROUP,
    NEAR_GROUP,
    PRED_ME_GROUP,
    GLOBAL_GROUP,
    WARP_GROUP,
    // complex-groups
    INTER_INTRA_GROUP,
    INTER_COMP_GROUP, // diff, wedge
    AMVD_GROUP,
    JMVD_GROUP,
    FLEX_MV_RES_GROUP,
    OPTFLOW_GROUP,
    TOT_INTER_GROUP
} InterCandGroup;

typedef struct InterCompCtrls {
    // Number of references that a compound block can use twice (sequence header): 0 is off
    uint8_t num_same_ref_compound;
    // total compound types to test; 0: OFF, 1: AVG, 2: AVG/DIST, 3: AVG/DIST/DIFF/WEDGE, 4:
    // AVG/DIST/DIFF/WEDGE
    uint8_t tot_comp_types;
    // if true, test all compound types for me
    bool do_me;
    // if true, test all compound types for pme
    bool do_pme;
    // if true, test all compound types for nearest_nearest
    bool do_nearest_nearest;
    // if true, test all compound types for near_near
    bool do_near_near;
    // if true, test all compound types for nearest_near_new
    bool do_nearest_near_new;
    // if true, test all compound types for 3x3_bipred
    bool do_3x3_bi;
    // if true, test all compound types for global
    bool do_global;
    // multiplier to the pred0_to_pred1_sad; 0: no pred0_to_pred1_sad-based pruning, >= 1: towards
    // more inter-inter compound
    uint8_t pred0_to_pred1_mult;
    // Skip compound if any of the MV components are greater than max_mv_length
    uint16_t max_mv_length;
    // Skip MVP compound based on ref frame type and neighbour ref frame types
    bool skip_on_ref_info;
    // if true, use rate @ compound params derivation
    bool use_rate;
    // derive the sign from the residuals, halving the wedge evaluations.
    bool fast_wedge_sign;
    // Data path of the mask search. false: always the avm 16-bit path. true: on an
    // 8-bit encode, at every block width. 10-bit always uses the avm 16-bit path.
    bool use_8bit_search;
    // MDS0: DIFF/WEDGE searched at injection. MDS1-3: MDS0 sees AVG, survivors searched; skipped stages fall forward.
    MdStage search_stage;
    // With search_stage MDS0: the best DIFF/WEDGE is injected next to the AVG candidate (false: it replaces AVG)
    bool inj_separate;
    // With inj_separate: when WEDGE wins, it is also injected with its NEW MVs searched under the wedge mask
    bool wedge_mv_search;
} InterCompCtrls;

typedef struct InterIntraCompCtrls {
    bool enabled;
    // Max interintra mode to test (inclusive). Must test at least II_DC_PRED; max is II_SMOOTH_PRED
    INTERINTRA_MODE max_ii_mode;
    bool            enable_interintra_wedge;
    // If the cost of the regular is below the TH, skip testing interintra for that candidate. The threshold
    // is the per-pixel SSE, below which interintra will be skipped. The actual cost in the comparison also
    // contains an estimate of the interintra signalling rate. 0: off, higher is more aggressive
    int skip_ii_on_reg_th;
    // 0: inject regular interintra and wedge
    // 1: inject best of regular interintra and wedge
    // 2: level 1 + don't inject interintra if interintra off cost is lower
    int skip_ii_inj_level;
    // Skip wedge search if ii off cost is below TH% of the best regular ii cost.
    // 0: off, higher is more aggressive. 100 means skip if ii off is strictly better (regular ii cost
    // includes an estimate of wedge signalling rate cost)
    int skip_wedge_search_th;
    // Only test wedge for best regular (non-wedge) ii mode
    bool wedge_test_best_reg_ii_only;
} InterIntraCompCtrls;

typedef struct CctxControls {
    uint8_t enabled;
    // Skip the CCTX rotations of a chroma TX block when the normalized correlation |rho| of its U and V transform
    // coefficients is below rot_rho_th / 100
    uint8_t rot_rho_th;
    // Search only the rotations whose angle has the sign of rho (45/30/60 for rho > 0, -45/-30/-60 for rho < 0)
    bool rot_sign_only;
} CctxControls;

#if EN_3X3_INJECTION
typedef struct Bipred3x3Controls {
    // Specifies whether to refine the ME-MV(s) of bipred @ mds0 or not (0: OFF, 1: ON)
    uint8_t enabled;
    // Specifies whether to search the diagonal position(s) or not (0: OFF, 1: ON)
    uint8_t search_diag;
    // Specifies whether to refine the MV(s) of only the best ref (in terms of pred-error) or both (0: OFF, 1: ON)
    uint8_t use_best_ref;
    // Specifies whether to skip the refinement when the List0-to-List1 pred-error deviation is higher than use_best_list or not
    uint8_t use_l0_l1_dev;

} Bipred3x3Controls;
#endif

typedef struct RefPruningControls {
    // 0: OFF; 1: use inter to inter distortion deviation to derive best_refs
    uint8_t enabled;
    // 0: OFF; 1: limit the injection to the best references based on distortion
    uint32_t max_dev_to_best[TOT_INTER_GROUP];
    uint8_t  use_tpl_info_offset;
    uint8_t  check_closest_multiplier;
    // 0: OFF; 1: limit the injection to the closest references based on distance (LAST/BWD)
    uint8_t closest_refs[TOT_INTER_GROUP];
    // 0: OFF; N>0: restrict compound ref pairs (including NEAR_NEARMV) to the top N of comp_ref_priority
    uint8_t reduce_comp_refs;
    // Far reference probe: where the two closest references predict a block badly, no reference is pruned if a far one
    // (past the two closest) predicts the block better.
    // Badly: the full-pel error of the better closest reference at its ME MV, per 16x16 area, is at least this percentage
    // of the picture median of the same error. 0: probe off
    uint16_t far_ref_near_err_th;
    // Better: the full-pel error of the far reference, alone or averaged with the better closest one, is lower than the
    // best of the two closest ones, alone and averaged, by more than this percentage
    uint8_t far_ref_margin;
    // From the third mini-GOP after a key frame, the probe runs only in pictures whose references coded at least this
    // share of their area (per mille) with far references
    uint16_t far_ref_min_usage;
} RefPruningControls;

typedef struct DepthRemovalCtrls {
    uint8_t enabled;
    // remove 32x32 blocks and below based on the sb_64x64 (me_distortion, variance)
    uint8_t disallow_below_64x64;
    // remove 16x16 blocks and below based on the sb_64x64 (me_distortion, variance)
    uint8_t disallow_below_32x32;
    // remove 8x8 blocks and below based on the sb_64x64 (me_distortion, variance)
    uint8_t disallow_below_16x16;
    // remove 4x4 blocks and below based on the sb_64x64 (me_distortion, variance)
    uint8_t disallow_below_8x8;
} DepthRemovalCtrls;

// Multi-Pass PD: controls for how far PD_PASS_1 may refine around PD_PASS_0's
// chosen block, and the deviation thresholds for each level.
typedef struct DepthRefinementCtrls {
    uint8_t max_up;
    uint8_t max_down;
    // PD_PASS_1 down window capped at i levels where pd0_rd_density_score() is below down_density_th[i] (0: off)
    int16_t down_density_th[3];
    // down_density_th[] lowered by this much per temporal layer (0: same caps on every layer)
    int16_t down_density_tl_step;

    // Scale the thresholds below with QP (svt_aom_get_qp_based_th_scaling_factors).
    bool q_weight;

    uint16_t up_th_1;
    uint16_t up_th_2;
    uint16_t up_th_3;

    uint16_t down_th_1;
    uint16_t down_th_2;
    uint16_t down_th_3;

    uint8_t  trust_skip_min_size;
    int32_t  trust_skip_max_qp;
    uint16_t ref_min_sq_size_up;
    uint16_t ref_min_sq_size_down;
    uint16_t cost_band_th;
} DepthRefinementCtrls;

// Multi-Pass PD: a deviation is a percent of the reference cost, saturated at 100x
#define REFINE_DEVIATION_MAX_PCT 10000
#define DEPTH_REFINE_MAX_DEVIATION_PCT (REFINE_DEVIATION_MAX_PCT + 1)
#define REFINE_DEVIATION_UNKNOWN_PCT UINT16_MAX

// Multi-Pass PD: PD_PASS_0 decision info stored per 4x4 for PD_PASS_1.
typedef struct Pd0Info {
    BLOCK_SIZE bsize;
    uint8_t    refine_up;
    uint8_t    refine_down;
} Pd0Info;

typedef struct MdMeRefinementCtrls {
    // 0: MD ME refinement OFF; 1: refine blocks without an exact PA ME footprint
    uint8_t enabled;
    // 0: search using SAD; 1: search using Variance; 2: search using SSD
    DistortionType dist_type;
    // Full Pel search area width
    uint8_t full_pel_search_width;
    // Full Pel search area height
    uint8_t full_pel_search_height;
} MdMeRefinementCtrls;

typedef struct MdPmeCtrls {
    // 0: PME search @ MD OFF; 1: PME search @ MD ON
    uint8_t enabled;
    // 0: search using SAD; 1: search using Variance; 2: search using SSD
    DistortionType dist_type;
    // Do not perform PME search for blocks that have a valid ME_MV unless the ME_MV has a different
    // direction than all MVP(s) and the ME_MV mag is higher than MV_TH=f(early_check_mv_th_multiplier)
    int early_check_mv_th_multiplier;
    // Full Pel search area width
    uint8_t full_pel_search_width;
    // Full Pel search area height
    uint8_t full_pel_search_height;
    // If pre_fp_pme_to_me_cost higher than pre_fp_pme_to_me_cost_th then PME_MV = ME_MV and exit
    // (decrease towards a faster level)
    int pre_fp_pme_to_me_cost_th;
    // If pre_fp_pme_to_me_mv smaller than pre_fp_pme_to_me_mv_th then PME_MV = ME_MV and exit
    // (increase towards a faster level)
    int pre_fp_pme_to_me_mv_th;
    // If post_fp_pme_to_me_cost higher than post_fp_pme_to_me_cost_th then PME_MV = ME_MV and exit
    // (decrease towards a faster level)
    int post_fp_pme_to_me_cost_th;
    // If post_fp_pme_to_me_mv smaller than post_fp_pme_to_me_mv_th then PME_MV = ME_MV and exit
    // (increase towards a faster level)
    int post_fp_pme_to_me_mv_th;
    // Whether to perform QP-based search-area pruning
    uint8_t sa_q_weight;
} MdPmeCtrls;

typedef struct MdSubPelSearchCtrls {
    // Specifies whether the Sub-Pel search will be performed or not (0: OFF, 1: ON)
    uint8_t enabled;
    // Specifies the interpolation filter tap (1: 2-tap filter, 2: 4-tap filter, 3: 8-tap filter)
    SUBPEL_SEARCH_TYPE subpel_search_type;
    // Specifies the refinement precision (or number of rounds) (0: 1/8-Pel (3 rounds), 1: 1/4-Pel
    // (2 rounds), 2: 1/2-Pel (1 round), 3: Full-Pel-no refinement (0 round))
    SUBPEL_FORCE_STOP max_precision;
    // Specifies the maximum number of steps in logarithmic subpel search before giving up
    int subpel_iters_per_step;
    // Do the ME sub-pel search after the MD reference pruning, only for the unpruned references (0: OFF, 1: ON)
    uint8_t skip_pruned_refs;
} MdSubPelSearchCtrls;

typedef struct RdoqCtrls {
    uint8_t enabled;
} RdoqCtrls;

typedef struct NicScalingCtrls {
    // Scaling numerator for post-stage 0 NICS: <x>/16
    uint8_t stage1_scaling_num;
    // Scaling numerator for post-stage 1 NICS: <x>/16
    uint8_t stage2_scaling_num;
    // Scaling numerator for post-stage 2 NICS: <x>/16
    uint8_t stage3_scaling_num;
} NicScalingCtrls;

typedef struct NicPruningCtrls {
    // class pruning signal(s)
    // mdsx_class_th (for class removal); reduce cand if deviation to the best_cand is higher than mdsx_cand_th

    // All bands (except the last) are derived as follows:
    // For band_index=0 to band_index=(mdsx_band_cnt-2),
    //     band=[band_index*band_width, (band_index+1)*band_width]; band_width = mdsx_class_th/(band_cnt-1)
    //     multiplier= 1 / ((band_index+1)*2)
    // Last band is [mds1_class_th, +?] = kill (nic=0)

    // e.g. mds1_class_th=20 and mds1_band_cnt=3
    // band_index |0       |1         |2        |
    // band       |0 to 10 |10 to 20  |20 to +? |
    // action     |nic * 1 |nic * 1/2 |nic * 0  |
    uint64_t mds1_class_th; // Class threshold after MDS0 (ignored for intra frames)
    uint8_t  mds1_band_cnt;
    uint64_t mds2_class_th; // Class threshold after MDS1 (ignored for intra frames)
    uint8_t  mds2_band_cnt;
    uint64_t mds3_class_th; // Class threshold after MDS2
    uint8_t  i_mds3_class_th_mult; // Multiplier applied to MDS3 class pruning for intra frames only
    // cand pruning signal(s)
    // mdsx_cand_th (for single cand removal per class); remove cand if
    // deviation to the best_cand for @ the target class is higher than mdsx_cand_th
    // mdsx_cand_th = base_th + sq_offset_th + intra_class_offset_th Post mds0
    uint8_t mds3_band_cnt;
    // Post-MDS0 candidate pruning TH for intra classes
    uint64_t mds1_cand_base_th_intra;
    // Post-MDS0 candidate pruning TH for inter classes
    uint64_t mds1_cand_base_th_inter;

    // Use a more aggressive MDS0 candidate pruning TH based on how the candidate is ranked compared to others
    // (2nd best candidate will use a safer pruning TH than the 3rd best, and so on).
    // The new_th = mds1_cand_base_th / (mds1_cand_th_rank_factor * cand_count); where cand_count is the
    // number of candidates with better cost than the current candidate. 0 is off. Higher is more aggressive.
    uint16_t mds1_cand_th_rank_factor;

    // Post mds1
    uint64_t mds2_cand_base_th;
    // Use a more aggressive MDS1 candidate pruning TH based on how the candidate is ranked compared
    // to others (2nd best candidate will use a safer pruning TH than the 3rd best, and so on). The
    // new_th = mds2_cand_base_th / (mds2_cand_th_rank_factor * cand_count); where cand_count is the
    // number of candidates with better cost than the current candidate. 0 is off. Higher is more
    // aggressive.
    uint16_t mds2_cand_th_rank_factor;
    // Prune candidates based on the relative deviation compared to the previous candidate.
    // Deviations are still computed compared to the best candidate. If dev > previous_dev + th then
    // prune the candidate.
    uint16_t mds2_relative_dev_th;

    // Post mds2
    uint64_t mds3_cand_base_th;

    // enable skipping MDS1 in PD1 when there is only 1 cand post-mds0
    bool enable_skipping_mds1;
} NicPruningCtrls;

typedef struct NicCtrls {
    NicPruningCtrls pruning_ctrls;
    NicScalingCtrls scaling_ctrls;
    // to specify the number of md-stage(s)
    uint8_t md_staging_mode;
} NicCtrls;

typedef struct PartitionCtrls {
    // If true, only allows partition combos that result in square blocks (except at picture boundary)
    bool use_sq_only;
    //  If true, enable 3-way partitions
    bool enable_3way_parts;
    // If true, enable uneven 4-way partitions
    bool enable_4way_parts;
    // if true, enables partition shapes with width or height of 4. Used for memory allocation.
    bool enable_4xN_blocks;
    // Largest block aspect ratio allowed (2, 4, or 8); sets the sequence-level max_pb_aspect_ratio_log2_m1
    uint8_t max_pb_aspect_ratio;
    // If the rate cost of splitting into other partitions at the current block size is greater than the percentage threshold of the best-so-far cost of the block,
    // skip testing the lower depth.
    // split_cost_th is specified as a perentage * 10 (i.e. a value of 70 corresponds to skipping the lower depth if the split rate cost is > 7% of the parent cost).
    // 0 is off.  Lower values are more aggressive. Evaluated for index 0.
    int current_depth_split_cost_th;
    // Skip testing remaining blocks at the current block size if (curr_cost * 1000 > early_exit_th * parent_cost)
    // Tested before each index greater than index 0 (use split_cost_th to skip quadrant 0). Specified as a perentage * 10. 0 is off.  Lower values are
    // more aggressive.
    int current_depth_early_exit_th;
    // If the rate cost of splitting into lower depths is greater than the percentage threshold of the cost of the parent block, skip testing the lower depth.
    // split_cost_th is specified as a perentage * 10 (i.e. a value of 70 corresponds to skipping the lower depth if the split rate cost is > 7% of the parent cost).
    // 0 is off.  Lower values are more aggressive. Evaluated for quadrant 0.
    int parent_depth_split_cost_th;
    // Skip testing remaining blocks at the current depth if (curr_cost * 1000 > early_exit_th * parent_cost)
    // Tested before each quadrant greater than quadrant 0 (use split_cost_th to skip quadrant 0). Specified as a perentage * 10. 0 is off.  Lower values are
    // more aggressive.
    int parent_depth_early_exit_th;
    // Skip testing H or V if the signaling rate of H/V is significantly higher than the rate of V/H. Specified as a percentage TH. 0 is off, higher is more aggressive.
    uint16_t H_vs_V_split_rate_th;
    // Inter frames: when H_vs_V_split_rate_th skips one direction, search the other one first, and still search the
    // skipped one if a sub-block of the other one splits in the skipped direction. Off when the references are mostly
    // intra: the better shape is then rarely copied by the next frames
    bool H_vs_V_keep_with_sub_split;
    // PD_PASS_1 zero-residual PD0 leaf (square block, 8x8 to 64x64, covered by one PD_PASS_0 leaf, NONE searched first,
    // inter NONE winner without luma coefficients): its HORZ / VERT sub-blocks search NONE only
    bool pd0_leaf_zero_res;
    // Skip testing an extended partition (3-way or uneven 4-way) if its signaling rate is significantly higher
    // than the rate of the best partition so far. Never applied to NONE/H/V. Specified as a percentage TH.
    // 0 is off, higher is more aggressive.
    uint16_t ext_part_rate_th;
    // If true, ext_part_rate_th is only its QP offset (0, i.e. off, without QP scaling), except in inter frames whose
    // references are mostly intra
    bool ext_part_rate_qp_only;
    // If true, skip testing extended partitions when NONE is the best partition so far (inter frames only)
    bool prune_ext_part_none;
    // Skip H3/V3 when the best of NONE/H/V is H/V (inter frame only). 0: off, 1: neither sub-block splits at all,
    // 2: neither sub-block splits in the H3/V3 direction
    uint8_t prune_ext_part_rect;
    // Skip HORZ_3 (VERT_3) from the HORZ (VERT) result. 0: off, 1: HORZ was searched, is not the best shape so far
    // and was cut short, 2: as 1, and also when HORZ was allowed but not searched
    uint8_t prune_part_3_with_rect;
    // Skip HORZ_3 (VERT_3) when HORZ (VERT) was fully searched and lost to the best shape by at least this
    // (per mille); -1: off
    int prune_part_3_rect_loss_margin;
    // Do not apply the two prunes above to HORZ_3 (VERT_3) in intra-only frames, or when the best of NONE/H/V is H/V and
    // one of its sub-blocks splits in the H3 (V3) direction (avm prune_ext_part_with_part_rect 1)
    bool keep_part_3_with_sub_split;
    // If true, skip HORZ_4B (VERT_4B) when HORZ_4A (VERT_4A) was searched and is not the best shape so far
    bool prune_part_4b_with_part_4a;
    // with prune_part_4b_with_part_4a: 4B is still searched if a fully searched 4A lost by less than this (per mille)
    int prune_4b_cost_th;
    // If true, skip the uneven 4-way shapes when the best H3/V3 sub-blocks they would refine do not split their way
    bool prune_part_4_with_part_3;
    // If true, skip the uneven 4-way shapes of one direction (HORZ_4A/4B or VERT_4A/4B) when the 2-way shape of the
    // other direction is the best so far
    bool prune_part_4_horz_or_vert;
    // If true, frames of the top temporal layer skip the uneven 4-way shapes
    bool skip_4way_top_layer;
    // If true, skip the uneven 4-way shapes when the best shape so far has no edge where they split
    bool prune_4way_with_boundary;
    // a block searched again in the same pass reuses the partition it chose before
    bool reuse_prev_partition;
    // a block searched again in the same pass limits its NONE search to the modes that won its earlier searches
    // (avm reuse_erp_mode_flag)
    bool reuse_mode_cache;
    // With reuse_mode_cache: do not build and search the variants (inter-intra, masked compound, warp, BAWP, CWP, lower
    // MV precision, AMVD) of the modes that the cache drops afterwards
    bool skip_uncached_modes;
    // Skip searching a block again in the same pass when its earlier search shows it cannot fit in the rd budget
    // left by its parent partition (avm skip_revisit_by_rd_bound)
    bool skip_revisit_by_rd_bound;
    // Inter frames, PD_PASS_1: stop a shape when its cost so far plus the known costs of its remaining sub-blocks (the
    // lowest ones of their earlier searches in the SB, 0 if not searched) reaches the best cost of the block plus
    // (best cost >> known_cost_exit_shift). 0: off, higher is more aggressive (avm quadrant-pair RD estimate)
    uint8_t known_cost_exit_shift;
    // PD_PASS_1: a NONE search with the same block, the same coded area around it and the same MV / warp banks as an
    // earlier one of the SB takes over its result (avm av2_look_for_counterpart_block)
    bool reuse_searched_blks;
    // Next to much smaller neighbours, search NONE after HORZ/VERT and skip it if a sub-block of the best one splits
    bool adaptive_partition_search_order;
    // Recursion left below an H3/V3. 0: unrestricted, 1: 2 levels when the block area > 1024, 2: 1 level
    int ext_recur_depth_level;
    // If set, uneven 4-way sub-blocks recurse 1 level when the block is narrower or shorter than 64
    int uneven_4way_recur_depth_level;
    // Skip testing the recursive blocks if the distortion and the rate of the NONE block are below the thresholds (thresholds are scaled by bsize info).
    // 0: off, higher is more aggressive
    uint32_t dist_exit_th;
    uint32_t rate_exit_th;
    // When PARTITION_SPLIT is available, skip testing other recursive partitions.
    bool use_split_only;
    // From this QP on (8-bit q-index scale), use_split_only is off. 0: never
    uint8_t use_split_only_off_qp;
    // Level for 4xN blocks in inter frames (only applicable when enable_4xN_blocks is true)
    // 0: No 4xN blocks for inter frames
    // 1: Use 4xN blocks in inter frames (no restrictions)
    // 2: Use 4xN blocks in inter frames when the parent block uses intra prediction
    int bslice_4xN_level;
    // Skip testing a partition if the signalling rate of that partition is larger than th% of the
    // rate of the NONE partition. 0 is off. Higher is more aggressive. Applies when NONE did not use TIP.
    uint32_t part_rate_vs_none_rate_th;
    // Skip testing a partition if the signalling rate of that partition is larger than th% of the
    // rate of the NONE partition. 0 is off. Higher is more aggressive. Applies when NONE uses TIP.
    uint32_t part_rate_vs_none_rate_th_tip;
    // Skip all but SPLIT if NONE has no coeffs and a low rate and distortion; 0: off, 1: every NONE, 2: TIP NONE only
    uint8_t skip_breakout;
    // Also skip SPLIT on the skip_breakout exit (avm partition_search_breakout_prune_split)
    uint8_t skip_breakout_split;
} PartitionCtrls;

#define WARP_STAGE_OFF INVALID_MD_STAGE

typedef struct WmCtrls {
    uint8_t enabled;
    // Search stage of each warp mode. MDS0: at injection. MDS1-3: refine the survivors of that stage;
    // skipped stages fall forward. WARP_STAGE_OFF: the mode is not injected.
    MdStage causal_refinement_stage; // WARP_CAUSAL, single and compound
    MdStage warpmv_mvd_refinement_stage; // WARPMV with MVD
    MdStage extend_refinement_stage; // WARP_EXTEND
    MdStage delta_refinement_stage; // WARP_DELTA param search
    MdStage delta_base_refinement_stage; // WARP_DELTA without signalled params: MV search on the base model
    // delta_refinement_stage MDS0 only: 0 searches at injection, N searches the first N MDS0 survivors after the
    // MDS0 pruning
    uint8_t delta_winner_cands;
    // Number of iterations to use in the refinement search; each iteration searches the cardinal
    // neighbours around the best-so-far position; 0 is no refinement
    uint8_t refinement_iterations;
    // Neighbour pattern for the refinement search: SQUARE also searches the diagonals
    WARP_SEARCH_METHOD warp_search_method;
    // Number of leading WRL entries that also get a WARPMV-with-MVD variant; 0 disables the mode
    uint8_t warpmv_mvd_refs;
    // Run the full-pel translational search before the warp refinement of the MVD variant
    uint8_t warpmv_mvd_fullpel;
    // Search the two extra six-parameter warp delta params (WARP_NEWMV + WARP_DELTA only)
    uint8_t six_param_warp_delta;
    // Decouple the translational-MV and per-parameter warp delta searches (each converges on
    // its own before moving to the next) and add a cost-ratio early-out to each; faster but
    // less thorough than jointly refining all of them together each pass
    uint8_t fast_warp_delta_decoupled_search;
    uint8_t early_term_warp_delta_refine_th_perc; // 0 disables early termination
    // No WARP_DELTA search for references with index > 2 (avm prune_warp_delta_by_ref_idx)
    bool    prune_warp_delta_by_ref_idx;
    uint8_t prune_warp_delta_modes;
    // Stop the warp MV refinement when an iteration improves the cost by less than 5% (avm warp_mv_refine_early_term)
    bool refine_early_term;
} WmCtrls;

typedef struct CwpCtrls {
    bool enabled;
    // search the weighting factors on the first DRL entry only
    bool first_drl_only;
} CwpCtrls;

typedef struct BawpCtrls {
    bool enabled;
    bool uv_search;
} BawpCtrls;

typedef struct JmvdCtrls {
    bool enabled;
    // max drl index to search and inject jmvd candidates for
    uint8_t max_drl;
    // If the per-pixel unipred MVP distortion for both ref frames is below mvp_dist_th, jmvd
    // candidates will be skipped for that ref pair. 0 is off; higher is more aggressive
    uint32_t mvp_dist_th;
    // If the unipred MVP distortion for both ref frames is below an estimate of the MVD cost times this TH
    // then jmvd candidates will be skipped for that ref pair. This assumes the distortion would not be improved
    // enough to justify the MVD signalling. 0 is off; higher is more aggressive
    uint32_t dist_vs_mvd_th;
} JmvdCtrls;

typedef struct CompMvSearchCtrls {
    bool enabled;
    // NEW_NEARMV / NEAR_NEWMV*: keep the single-ref NEWMV, no single-side compound search (avm prune_amvd_newmv 2)
    bool reuse_single_newmv;
} CompMvSearchCtrls;

typedef struct AmvdCtrls {
    bool enabled;
    // inject the NEAR_NEWMV/NEW_NEARMV AMVD cands
    bool inj_near_new;
    // inject the NEWMV AMVD
    bool inj_new;
    // inject the NEW_NEWMV AMVD cands
    bool inj_new_new;
    // inject the JOINT_NEWMV AMVD cands
    bool inj_joint_new;
    // inject the NEAR_NEWMV_OPTFLOW AMVD cands (the other optical-flow AMVD modes are copied from their base-mode
    // cands by av2_inject_optflow_candidates; NEAR_NEWMV is not because its optical-flow variant has no second DRL)
    bool inj_near_new_opfl;
    // inject the non-NEAR_NEWMV_OPTFLOW opfl AMVD cands (i.e. the AMVD opfl modes which are copied from their base-mode
    // cands in av2_inject_optflow_candidates; NEAR_NEWMV -above - is not because its optical-flow variant has no second DRL)
    bool inj_opfl;
    // max drl index to search and inject amvd candidates for
    uint8_t max_drl;
    // If the unipred MVP distortion for both ref frames is below an estimate of the MVD cost times this TH
    // then jmvd candidates will be skipped for that ref pair. This assumes the distortion would not be improved
    // enough to justify the MVD signalling. 0 is off; higher is more aggressive
    uint32_t dist_vs_mvd_th;
} AmvdCtrls;

typedef struct InterpolationSearchCtrls {
    // Specifies the MD Stage where the interpolation filter search will take place (IFS_MDS0,
    // IFS_MDS1, IFS_MDS2, or IFS_MDS3 for respectively MD Stage 0, MD Stage 1, MD Stage 2, and MD
    // Stage 3)
    IfsLevel level;
} InterpolationSearchCtrls;

typedef struct BlockLocation {
    // luma block location in picture
    uint32_t input_origin_index;
    // chroma block location in picture
    uint32_t input_cb_origin_in_index;
} BlockLocation;

typedef struct CflCtrls {
    bool    enabled;
    uint8_t cplx_th;
} CflCtrls;

// Chroma intra mode search: every chroma mode
// of the candidate's chroma mode list is tested before CfL / MHCCP, instead of the luma mode only
typedef struct UvModeSearchCtrls {
    bool enabled;
} UvModeSearchCtrls;

typedef struct MhccpCtrls {
    bool enabled;
} MhccpCtrls;

typedef struct MdRateEstCtrls {
    // If true, update skip context and dc_sign context (updates are done in the same func, so
    // control together)
    bool update_skip_ctx_dc_sign_ctx;
    // If true, update skip coeff context
    bool update_skip_coeff_ctx;
    // 0: OFF (always use approx for coeff rate), 1: full; always compute coeff rate, 2: when
    // num_coeff is low, use approximation for coeff rate
    uint8_t coeff_rate_est_lvl;
} MdRateEstCtrls;

typedef struct IntraCtrls {
    // 0: intra off, 1: intra on
    uint8_t enable_intra;
    // Last luma intra mode searched, from DC_PRED up to PAETH_PRED (modes in PREDICTION_MODE order)
    uint8_t intra_mode_end;
    // Directional modes searched: 0: none, 1: all angle deltas, 2: angle deltas 0 and +/-3,
    // 3: angle delta 0 only, 4: angle delta 0 of V_PRED and H_PRED only
    uint8_t angular_pred_level;
    // Turn off directional modes in the SB if TPL found no intra block in it and the refs intra
    // percentage is below this threshold (0: off)
    uint8_t tpl_no_intra_ang_off_th;
    int8_t  skip_angular_delta1_th;
    int8_t  skip_angular_delta2_th;
    int8_t  skip_angular_delta3_th;
} IntraCtrls;

// MRLS (Multiple Reference Line Selection) search control
typedef struct MrlCtrls {
    // 0: MRLS off
    bool enabled;
    // Maximum allowed mrl_index
    uint8_t max_mrls_idx;
    // Allow blending predictions from multiple reference lines
    bool allow_multi_line_mrls;
    // Evaluate the MRLS candidates of every first-list mode; mds0_prune_th then only applies to the others
    bool first_list_modes;
    // % TH at MDS0: skip an MRLS candidate if its parent's cost deviates from the best regular cost by more; -1: OFF
    int16_t mds0_prune_th;
    // MRLS candidates go to MDS1 / MDS3 only if they rank among the default-reference-line ones that do
    bool rank_prune;
    // Skip the MRLS candidates when the default-reference-line intra class is class pruned after MDS0
    bool skip_if_reg_pruned;
    // Search the MRLS candidates of a mode only if the mode survived MDS0 (kept for MDS1)
    bool parent_survived;
    // Search the MRLS candidates of the non first-list modes only if a candidate of the mode survived MDS0
    bool mode_survived;
    // % TH to stop the MDS3 MRLS evaluations once one costs more than the TH above the best so far; -1: OFF
    int16_t mds3_exit_th;
} MrlCtrls;

// The MRLS candidates of a mode are injected with it when always evaluated, else only if they pass the MDS0 prune
static INLINE bool mrl_injected_with_mode(const MrlCtrls* mrls_ctrls, uint8_t y_mode_idx) {
    return (!mrls_ctrls->parent_survived && mrls_ctrls->first_list_modes && y_mode_idx < FIRST_MODE_COUNT) ||
        (mrls_ctrls->mds0_prune_th == -1 && !mrls_ctrls->mode_survived);
}

// Intra DIP search control
typedef struct DipCtrls {
    // 0: Intra DIP off
    bool enabled;
    // Maximum allowed Intra DIP modes : INTRA_DIP_MODE_CNT
    uint8_t max_intra_dip_modes;
    // Allow Intra DIP transpose
    bool allow_intra_dip_transpose;
} DipCtrls;

// Forward skip coding (FSC) intra search control
typedef struct FscCtrls {
    // Enable FSC for the regular and palette intra candidates (0: off)
    bool enabled;
    // Enable FSC also in MD stage 1 (ranking only; the final FSC decision is made in MD stage 3)
    bool allow_fsc_in_mds1;
} FscCtrls;

typedef struct FlexMvCtrls {
    // Allow/disallow the flexible MV resolution (MV precision per block)
    bool enabled;
    // Lowest block MV precision injected (e.g. MV_PRECISION_ONE_PEL skips 4-pel and 8-pel)
    uint8_t min_precision;
    // Max number of MV precisions injected below the frame MV precision; 0: no limit
    uint8_t max_levels;
} FlexMvCtrls;

typedef struct Mds0Ctrls {
    // 0: disabled, > 0: switch between: (1) reset reference cost for each subsequent class, (2) continuously update reference cost, (uint8_t) ~0: continuously update reference cost
    uint8_t pruning_method_th;
    // % TH(s) used to compare candidate distortion to best cost; higher is safer (applies to reg. PD1 only)
    uint16_t per_class_dist_to_cost_th[CAND_CLASS_TOTAL];
    uint16_t dist_to_cost_th;
} Mds0Ctrls;

typedef struct CompoundPredictionStore {
    //avoid doing Unipred prediction for redundant MV

    uint8_t   pred0_cnt;
    uint16_t* pred0_buf[NEAREST_NEAR_MV_CNT]; //stores prediction for up to 4 different MVs
    int_mv    pred0_mv[NEAREST_NEAR_MV_CNT]; //MVs for availble predictions
    uint8_t   pred0_ref[NEAREST_NEAR_MV_CNT];

    uint8_t   pred1_cnt;
    uint16_t* pred1_buf[NEAREST_NEAR_MV_CNT];
    int_mv    pred1_mv[NEAREST_NEAR_MV_CNT];
    uint8_t   pred1_ref[NEAREST_NEAR_MV_CNT];
} CompoundPredictionStore;

typedef struct RD_INFO {
    int64_t rd_cost;
    bool    valid;
} RD_INFO;

// TODO: replace BlkStrut with PICK_MODE_CONTEXT
#define PREV_PARTITION_SET_MAX 4096

typedef struct PC_TREE {
    BLOCK_SIZE     bsize; // should be written once when struct is initialized, then never overwritten
    PARTITION_TYPE partition; // AV2 partition type chosen for this node (NONE/HORZ/VERT/SPLIT/...)

    RD_INFO rdc;

    // Multi-Pass PD: rd-cost for no-split vs. best split.
    RD_INFO no_split_rdc;
    RD_INFO best_split_rdc;

    BlkStruct*      blk_data; // valid only when partition == PARTITION_NONE
    struct PC_TREE* split[ALL_PARTITION_TYPES]
                         [4]; // allocated on the fly (see svt_aom_alloc_pc_tree_node); NULL until needed
    int             index; // should be written once when struct is initialized, then never overwritten
    struct PC_TREE* parent; // this_pc_tree->parent->split[this_pc_tree->index] == this_pc_tree
    // Recursion depth of this node in the partition search (root == 0, incremented by 1 per
    // recursive svt_aom_pick_partition call). Used ONLY to select this node's private neighbour-
    // array scratch slot (MD_NEIGHBOR_ARRAY_SCRATCH_BASE + depth, see svt_av2_pick_partition) so
    // that nested HORZ/VERT recursion never aliases an ancestor's in-flight saved snapshot.
    int  depth;
    bool tested_blk; // true once blk_data has been produced/encoded for this node as PARTITION_NONE
    // PD_PASS_1 zero-residual PD0 leaf (part_ctrls.pd0_leaf_zero_res): the HORZ / VERT sub-blocks of this node search
    // NONE only
    bool hv_sub_none_only;
    // Origin of the current depth (square shape)
    int mi_row;
    int mi_col;
    // The region (INTRA_REGION or MIXED_INTER_INTRA_REGION) this node belongs to.
    REGION_TYPE region_type;
    // Stores whether this node codes chroma, its coordinates and block size info.
    CHROMA_REF_INFO chroma_ref_info;
    // Partition of the SB root this node descends from
    int sb_root_partition_info;
    // SDP: the partition tree this node belongs to. SHARED_PART unless SDP splits luma and chroma: LUMA_PART /
    // CHROMA_PART for the trees below 64x64 of an SDP key frame, and for the sub-tree / chroma block of an
    // INTRA_REGION in an inter frame (extended SDP).
    TREE_TYPE tree_type;
    // SDP: whether CfL / MHCCP may be used in this chroma-tree node
    CFL_ALLOWED_FOR_SDP_TYPE is_cfl_allowed_for_this_chroma_partition;
    // Extended SDP : whether this node may signal region_type
    uint8_t extended_sdp_allowed_flag;
    // Extended SDP :
    bool                  intra_region; // Node is coded as an INTRA_REGION
    uint8_t               is_region_root; // set if this is root node of INTRA_REGION
    struct PC_TREE*       region_luma; // LUMA_TREE of INTRA_REGION
    struct PC_TREE*       region_chroma; // CHROMA_TREE of INTRA_REGION
    const struct PC_TREE* region_ref; // in an INTRA_REGION: the node of the normal tree at the same place (or NULL)
    int64_t region_budget; // in an INTRA_REGION luma tree: cost the node must stay below (INT64_MAX: none)
    // free list the node returns to when freed (see svt_aom_alloc_pc_tree_node), and the next node of that list
    struct PC_TREE** pool;
    struct PC_TREE*  pool_next;
} PC_TREE;

// Temporary buffers used by AVM encode path. The buffers are indexed by block offset (mi units) rather than
// the SVT-style txb offset.
#define MAX_TXB_BLOCK_INDEX MAX_MIB_SQUARE
// The chroma block index range is the luma one scaled by the chroma area (a quarter for 4:2:0, half for 4:2:2, all
// of it for 4:4:4), so the chroma arrays are allocated for the color format (txb_block_index_uv_count entries). Above
// 128x128 (above 64x64 for 4:4:4) a block takes more than one chroma transform, so these are indexed well past the
// transform count.
#define MAX_TXB_BLOCK_INDEX_UV(ss_x, ss_y) (MAX_TXB_BLOCK_INDEX >> ((ss_x) + (ss_y)))

typedef struct AvmEobData {
    uint16_t  y[MAX_TXB_BLOCK_INDEX];
    uint16_t* u;
    uint16_t* v;
} AvmEobData;

typedef struct AvmBobData {
    uint16_t  y[MAX_TXB_BLOCK_INDEX];
    uint16_t* u;
    uint16_t* v;
} AvmBobData;

typedef struct AvmTxbCtxData {
    uint8_t  y[MAX_TXB_BLOCK_INDEX];
    uint8_t* u;
    uint8_t* v;
} AvmTxbCtxData;

// reuse_mode_cache: number of NONE-search winners kept per block, lowest cost first (avm NUMBER_OF_CACHED_MODES)
#define MD_NUM_CACHED_MODES 2

// reuse_mode_cache: the fields of a NONE-search winner that a later search of the same block filters its modes
// with; valid when tag equals mode_cache_tag of the context
typedef struct MdModeCacheEntry {
    uint64_t cost;
    uint16_t tag;
    uint8_t  mode;
    int8_t   ref_frame[2];
    int8_t   angle_delta_y;
    uint8_t  uv_mode : 5;
    uint8_t  mrl_index : 2;
    uint8_t  palette_y : 1;
    uint8_t  use_intra_dip : 1;
    uint8_t  fsc_y : 1;
    uint8_t  use_intrabc : 1;
} MdModeCacheEntry;

static INLINE int md_mode_cache_step(int side_mi) {
    return side_mi <= 2 ? 1 : side_mi <= 8 ? side_mi / 4 : side_mi / 2;
}

// reuse_searched_blks: a NONE search of the current SB, and a key of all that its result depends on
#define SEARCHED_BLKS_LOG2 12
#define SEARCHED_BLKS_CNT (1 << SEARCHED_BLKS_LOG2)

typedef struct SearchedBlk {
    uint64_t          key;
    struct BlkStruct* blk;
} SearchedBlk;

typedef struct ModeDecisionContext {
    Dctor dctor;

    Fifo*                         mode_decision_configuration_input_fifo_ptr;
    Fifo*                         mode_decision_output_fifo_ptr;
    ModeDecisionCandidate*        fast_cand_array;
    ModeDecisionCandidateBuffer** cand_bf_ptr_array;
    ModeDecisionCandidateBuffer*  cand_bf_pool;
    SvtPicBufDescPool             cand_pred_pool;
    SvtPicBufDescPool             cand_rec_coeff_pool;
    SvtPicBufDescPool             cand_quant_pool;
#if TEMP_NO_RECON
    SvtPicBufDescPool cand_recon_pool;
#endif
    // TX output sets (rec_coeff, quant, recon) shared by the candidates: a scratch and the MDS3 best.
    // Off for the SSIM tunes, whose final decision needs the outputs of all the MDS3 candidates.
    bool     share_cand_tx_sets;
    uint32_t cand_tx_scratch_set;
    // tx_type_map of the TX output sets, CAND_TX_TYPE_MAP_SIZE entries each
    TX_TYPE*                 cand_tx_type_maps;
    MdRateEstimationContext* md_rate_est_ctx;
    MdRateEstimationContext* rate_est_table;
    struct macroblock*       av2x;
    coeff_info               rdoq_coef_info_buf[MAX_TX_SQUARE];
    // Multi-Pass PD: per-4x4 PD_PASS_0 decision info for the SB
    Pd0Info pd0_info[MAX_MIB_SQUARE];
    // Used to store results of MD; allocated on the fly, one node at a time (see
    // svt_aom_alloc_pc_tree_node/svt_aom_free_pc_tree), NULL when not in use.
    PC_TREE* pc_tree;
    // SDP: root of the chroma partition tree of the SB (key / intra-only frames with enable_sdp)
    // Allocated and freed like pc_tree.
    PC_TREE* pc_tree_chroma;
    // BlkStructs of the pc_tree nodes, reused across blocks and SBs (svt_aom_alloc_blk_struct / svt_aom_free_blk_struct)
    BlkStructPool blk_pool;
    // id of the current content of the MD xd's ref_mv_bank / warp_param_bank: every change of the two banks gets a new
    // id, a snapshot keeps the id of the content it holds, so equal ids mean equal contents and a restore can be skipped
    uint64_t bank_id;
    uint64_t bank_id_last;
    // the shared saves of the bank snapshots (svt_aom_bank_snapshot())
    BankSavePool bank_saves;
    // freed pc_tree nodes, reused across blocks and SBs (svt_aom_alloc_pc_tree_node / svt_aom_free_pc_tree)
    PC_TREE* pc_tree_pool;
    // prev_partition (SimpleMotionData) per bsize and 4x4 position in the SB; PARTITION_INVALID when not searched.
    // [1]: extended-SDP intra regions with their own partition search; their partitions are not those of the normal tree
    uint8_t prev_partition[2][BLOCK_SIZES_ALL][MAX_MIB_SQUARE];
    // offsets of the prev_partition entries set since the last reset, so that the reset touches only those;
    // a count above PREV_PARTITION_SET_MAX means the list is not complete and the whole array is reset
    uint32_t prev_partition_set[PREV_PARTITION_SET_MAX];
    uint32_t prev_partition_set_cnt;
    // skip_revisit_by_rd_bound: rd bound per bsize and 4x4 position in the SB, valid when prev_rd_bound_state != 0
    // (1: no valid partition found, the bound is the largest failing budget; 2: the bound is the best rd cost)
    int64_t prev_rd_bound[BLOCK_SIZES_ALL][MAX_MIB_SQUARE];
    uint8_t prev_rd_bound_state[BLOCK_SIZES_ALL][MAX_MIB_SQUARE];
    // reuse_mode_cache: MD_NUM_CACHED_MODES entries per region type, bsize and block position in the SB, located
    // with mode_cache_offset and mode_cache_stride; mode_cache_tag changes at each SB search to invalidate them.
    // inter_mode_cache points at the valid entries of the block during its NONE search (NULL otherwise) and
    // mode_cache_intra_only is set when that block can only be intra (intra frame or intra region).
    MdModeCacheEntry*       mode_cache;
    uint32_t                mode_cache_size;
    uint32_t                mode_cache_offset[REGION_TYPES][BLOCK_SIZES_ALL];
    uint8_t                 mode_cache_stride[BLOCK_SIZES_ALL];
    uint16_t                mode_cache_tag;
    const MdModeCacheEntry* inter_mode_cache[MD_NUM_CACHED_MODES];
    uint8_t                 mode_cache_intra_only;
    // skip_uncached_modes: candidates were not built because the mode cache would drop them; if it then drops all the
    // others, the injection runs again with every candidate (mode_cache_build_all)
    bool mode_cache_skipped;
    bool mode_cache_build_all;
    // known_cost_exit_shift: lowest cost of the finished searches of a block in the current SB, per bsize and 4x4
    // position (MAX_MIB_SQUARE entries per bsize), valid when its tag equals known_cost_sb_tag. NULL when the preset
    // does not use it
    int64_t*  known_cost;
    uint32_t* known_cost_tag;
    uint32_t  known_cost_sb_tag;
    // reuse_searched_blks: hash table of the NONE searches of the current SB (SEARCHED_BLKS_CNT entries), and the
    // list of the entries in use. NULL when the preset does not use it
    SearchedBlk* searched_blks;
    uint16_t*    searched_blks_used;
    uint32_t     searched_blks_cnt;
    // offsets of the prev_rd_bound_state entries set since the last reset (same rule as prev_partition_set)
    uint32_t prev_rd_bound_set[PREV_PARTITION_SET_MAX];
    uint32_t prev_rd_bound_set_cnt;
    // partition_boundaries, one MAX_MIB_SQUARE map per partition recursion depth
    uint8_t* part_boundaries;
    // Extended SDP: partitions allowed for the luma root of the intra region being searched, and their rates (as
    // coded at the node, with region_type INTRA_REGION).
    bool               region_root_allowed[ALL_PARTITION_TYPES];
    int                region_root_rates[ALL_PARTITION_TYPES];
    bool               copied_neigh_arrays;
    MV_REFERENCE_FRAME av2_ref_frame_type_arr[MODE_CTX_REF_FRAMES];
    int                av2_tot_ref_frame_types;
    // Number of refs MD may use; 2: closest, INTER_REFS_PER_FRAME = all
    uint8_t max_refs;
    // max_refs clipped to the refs of the current picture
    int                num_total_refs_md;
    NeighborArrayUnit* recon_neigh_y;
    NeighborArrayUnit* recon_neigh_cb;
    NeighborArrayUnit* recon_neigh_cr;
    NeighborArrayUnit* luma_recon_na_16bit;
    NeighborArrayUnit* cb_recon_na_16bit;
    NeighborArrayUnit* cr_recon_na_16bit;
    // Stored per 4x4. 8 bit: lower 6 bits (COEFF_CONTEXT_BITS), shows if there is at least one
    // Coef. Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit* luma_dc_sign_level_coeff_na;
    // Stored per 4x4. 8 bit: lower 6 bits(COEFF_CONTEXT_BITS), shows if there is at least one Coef.
    // Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit* cr_dc_sign_level_coeff_na;
    // Stored per 4x4. 8 bit: lower 6 bits(COEFF_CONTEXT_BITS), shows if there is at least one Coef.
    // Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit*    cb_dc_sign_level_coeff_na;
    NeighborArrayUnit*    leaf_partition_na;
    NeighborArrayUnit*    leaf_partition_na_chroma; // SDP chroma-tree partition context
    struct EncDecContext* ed_ctx;

    uint64_t* fast_cost_array;
    uint64_t* full_cost_array;
    uint64_t* full_cost_ssim_array;
    // Lambda
    uint32_t rdmult[2];
    // for the case of lambda modulation (blk_lambda_tuning), rdmult
    // corresponds to block lambda and rdmult_sb is the full lambda per sb
    uint32_t rdmult_sb[2];
    bool     blk_lambda_tuning;
    // Context Variables---------------------------------
    SuperBlock*      sb_ptr;
    BlkStruct*       blk_ptr;
    const BlockGeom* blk_geom;
    uint32_t*        best_candidate_index_array;
    uint16_t         blk_org_x;
    uint16_t         blk_org_y;
    uint32_t         sb_origin_x;
    uint32_t         sb_origin_y;
    uint32_t         round_origin_x;
    uint32_t         round_origin_y;
    bool             has_uv;
    uint8_t          hbd_md;
    uint8_t          encoder_bit_depth;
    SvtColorFormat   color_format;
    uint16_t         qp_index;
    bool             uv_intra_comp_only;
    bool             uv_inter_comp_only;

    // Track all MVs that are prepared for candidates prior to MDS0. Used to avoid MV duplication.
    int_mv** injected_mvs;
    // Track the reference types for each MV
    MV_REFERENCE_FRAME* injected_ref_types;
    uint16_t            injected_mv_count;
    uint32_t            me_block_offset;
    uint32_t            me_cand_offset;
    uint32_t            me_sb_addr;
    uint32_t            geom_offset_x;
    uint32_t            geom_offset_y;
    // Multi-modes signal(s)
    uint8_t           global_mv_injection;
    uint8_t           skip_mode_injection;
    uint8_t           near_injection;
    uint8_t           new_near_injection;
    uint8_t           tip_injection;
    WmCtrls           wm_ctrls;
    CwpCtrls          cwp_ctrls;
    BawpCtrls         bawp_ctrls;
    JmvdCtrls         jmvd_ctrls;
    CompMvSearchCtrls comp_mv_search_ctrls;
    AmvdCtrls         amvd_ctrls;
    // Chroma blind @ MD: luma only (used for PD_PASS_0)
    bool chroma_blind;
#if EN_3X3_INJECTION
    uint8_t           unipred3x3_injection;
    Bipred3x3Controls bipred3x3_ctrls;
#endif
    uint16_t* cfl_temp_luma_recon;
    uint8_t*  cfl_temp_luma_recon8; // 8-bit encodes: the CfL windows at 8 bits, same strides
    uint8_t*  cfl_temp_chroma_recon8;
    bool      cfl_lbd; // the CfL search runs at 8 bits
    uint32_t  cfl_temp_luma_stride;
    uint16_t* cfl_temp_chroma_recon;
    uint32_t  cfl_temp_chroma_stride;

    bool           cfl_recon_staged;
    uint16_t*      mrl_temp_luma_recon;
    uint32_t       mrl_temp_luma_stride;
    uint16_t*      dlk_rd_luma;
    uint16_t*      dlk_rd_src; // 16-bit source of the measured area (8-bit MD)
    uint32_t       dlk_rd_luma_stride;
    MB_MODE_INFO   dlk_rd_mbmi;
    MB_MODE_INFO** dlk_rd_mi_save;
    bool           mrl_recon_staged;
    int8_t         mrl_nbr_staged_hbd;
    // 8-bit copy of the MRL reference lines (same layout as mrl_temp_luma_recon), for the 8-bit MDS0 prediction
    uint8_t* mrl_temp_luma_recon8;
    bool     mrl_nbr_staged_lbd;

    uint16_t* intra_win_luma;
    // 8-bit encodes: the same window at 8 bits (the 8-bit intra TX path), same stride
    uint8_t*  intra_win_luma8;
    uint32_t  intra_win_stride;
    uint16_t* bawp_win[MAX_MB_PLANE];
    uint32_t  bawp_win_stride[MAX_MB_PLANE];
    uint16_t* bawp_off_pred[2];
    // FSC: the regular luma coding saved while the FSC luma is tried
    uint16_t* fsc_save_recon;
    uint8_t*  fsc_save_recon8; // 8-bit encodes
    int32_t*  fsc_save_qcoeff;

    Mv                 sb_me_mv[INTER_REFS_PER_FRAME];
    Mv                 fp_me_mv[INTER_REFS_PER_FRAME];
    Mv                 sub_me_mv[INTER_REFS_PER_FRAME];
    uint32_t           post_subpel_me_mv_cost[INTER_REFS_PER_FRAME];
    Mv                 best_pme_mv[INTER_REFS_PER_FRAME];
    int8_t             valid_pme_mv[INTER_REFS_PER_FRAME];
    int16_t            mode_context[MODE_CTX_REF_FRAMES];
    PictureBufferDesc* input_sample16bit_buffer;
    // set to 1 once the packing of 10bit source is done for each SB
    uint8_t  hbd_pack_done;
    uint16_t tile_index;
    // Store buffers for inter-inter compound search
    CompoundPredictionStore cmp_store;
    // The two single-ref predictions the mask search runs on. They hold uint16_t samples on the avm
    // path and uint8_t samples when cmp_search_8bit is set, so both searches cast as needed.
    uint16_t* pred0;
    uint16_t* pred1;

    // svt's 8-bit path
    bool      cmp_search_8bit;
    uint8_t*  diffwtd_seg_mask;
    MdStage   md_stage;
    uint32_t* cand_buff_indices[CAND_CLASS_TOTAL];
    uint8_t   bypass_md_stage_1;
    uint8_t   bypass_md_stage_2;
    uint32_t  md_stage_0_count[CAND_CLASS_TOTAL];
    uint32_t  md_stage_1_count[CAND_CLASS_TOTAL];
    uint32_t  md_stage_2_count[CAND_CLASS_TOTAL];
    uint32_t  md_stage_3_count[CAND_CLASS_TOTAL];
    uint32_t  md_stage_1_total_count;
    uint32_t  md_stage_2_total_count;
    uint32_t  md_stage_3_total_count;
    CandClass target_class;
    uint8_t   perform_mds1;
    // Signals controlling which features are used at each MD stage
    bool mds_do_ifs;
    bool mds_skip_opfl;
    bool mds_do_txt;
    bool mds_do_rdoq;
    bool mds_do_tcq;
    bool mds_do_chroma;
    // The luma of the current prediction is an MD stage 0 TIP frame copy
    bool tip_md0_approx;
    // The prediction is the encode-pass rebuild of svt_refinemv_rebuild_subblock_mvs() (no TIP frame copy there)
    bool tmvp_rebuild;
    // TXS signals of the current MD stage: the only set the TX partition search reads
    TxsControls mds_txs_ctrls;
    // Reuse of the TX partition of an earlier MD stage, resolved for the candidate being encoded
    uint8_t        cand_tx_part_reuse;
    IntraCtrls     intra_ctrls;
    MrlCtrls       mrls_ctrls;
    DipCtrls       dip_ctrls;
    FscCtrls       fsc_ctrls;
    FlexMvCtrls    flex_mv_ctrls;
    MdRateEstCtrls rate_est_ctrls;
    // use coeff rate and slipt flag rate only (no MVP derivation)
    uint8_t shut_fast_rate;
    // Control subres_step per mds
    uint8_t md_allow_intrabc;
    uint8_t md_palette_level;
    // MAX_PAL_CAND maps of MAX_PALETTE_SQUARE, one per injected palette candidate
    uint8_t* palette_cand_map;
    // avm/SVT-AV1 PALETTE_BUFFER::kmeans_data_buf; too large for the stack
    int* palette_kmeans_data;
    // SVT-AV1 palette_cand_array/palette_size_array_0: one palette per injected candidate
    PALETTE_MODE_INFO* palette_cand_pmi;
    DepthRemovalCtrls  depth_removal_ctrls;
    // Control signals for MD ME refinement of blocks without an exact PA ME footprint
    MdMeRefinementCtrls md_me_refinement_ctrls;
    MdPmeCtrls          md_pme_ctrls;
    MdSubPelSearchCtrls md_subpel_me_ctrls;
    MdSubPelSearchCtrls md_subpel_pme_ctrls;
    search_site_config  av2_search_sites[NUM_DISTINCT_SEARCH_METHODS];
    int                 av2_search_sites_stride;
    IntraBCHashInfo     intrabc_hash_info;
    PmeResults          pme_res[INTER_REFS_PER_FRAME];
    InterCompCtrls      inter_comp_ctrls;
    InterIntraCompCtrls inter_intra_comp_ctrls;
    uint16_t*           ii_intra_pred[INTERINTRA_MODES];
    uint16_t*           ii_inter_pred;
    uint16_t*           ii_blend;
    // 8-bit encodes: the same buffers at 8 bits (the injection search runs at 8 bits)
    uint8_t*           ii_intra_pred8[INTERINTRA_MODES];
    uint8_t*           ii_inter_pred8;
    uint8_t*           ii_blend8;
    uint8_t*           cwp_pred8[2]; // 8-bit encodes: the predictions of the CWP weight search at 8 bits
    bool               ii_blk_ready;
    RefResults         ref_filtering_res[TOT_INTER_GROUP][INTER_REFS_PER_FRAME];
    RefPruningControls ref_pruning_ctrls;
    CflCtrls           cfl_ctrls;
    UvModeSearchCtrls  uv_mode_search_ctrls;
    // Chroma intra mode search: rate and distortion of each chroma mode of the current block.
    bool        uv_rd_valid[UV_INTRA_MODES][2 * MAX_ANGLE_DELTA + 1][2][2];
    int         uv_rd_rate[UV_INTRA_MODES][2 * MAX_ANGLE_DELTA + 1][2][2];
    uint64_t    uv_rd_dist[UV_INTRA_MODES][2 * MAX_ANGLE_DELTA + 1][2][2];
    MhccpCtrls  mhccp_ctrls;
    TxsControls txs_ctrls;
    // Best full cost of the current MD stage, and the TXS budget of the current candidate
    uint64_t txs_best_full_cost;
    int64_t  txs_ref_best_rd;
    // TXS cost limits: cost that the intra luma of the current candidate must stay below (INT64_MAX: none)
    int64_t intra_luma_limit;
    // TXS cost limits: the luma of the current candidate alone costs more than the best mode, and a lower bound of
    // the full cost of the candidate
    bool     luma_lost;
    uint64_t luma_lost_cost;
    // Disable multiway TX partitions in the current MD stage
    uint8_t              mds_disable_multiway_tx_part;
    TxtControls          txt_ctrls;
    IstCtrls             ist_ctrls;
    CctxControls         cctx_ctrls;
    PartitionCtrls       part_ctrls;
    DepthRefinementCtrls depth_refinement_ctrls;
    RdoqCtrls            rdoq_ctrls;
    TcqCtrls             tcq_ctrls;
    uint16_t             sb_size;

    // Data to store eob/bob/txb_ctx for avm encode paths. avm uses block offsets, rather than txb_itr to index the fields.
    // Hence we add dedicated (larger) structs to use just for the avm encode paths (data copied to smaller svt structures after).
    AvmEobData    avm_eob;
    AvmBobData    avm_bob;
    AvmTxbCtxData avm_txb_ctx;
    uint32_t      txb_block_index_uv_count; // entries of the chroma arrays of avm_eob / avm_bob / avm_txb_ctx
    uint32_t      avm_txb_dirty_y;
    uint32_t      avm_txb_dirty_uv;
    // avm's per-4x4-unit entropy context (cul_level packed with the dc_sign bits) for the block just
    // encoded, captured from the ta[]/tl[] arrays that av2_set_txb_context() paints during
    // av2_encode_sb()/av2_encode_intra_block_plane()/av2_encode_intra_block_joint_uv().
    // Copied on to the candidate, then to
    // BlkStruct, and finally into the MD dc_sign_level_coeff NAs by update_ctx_na_from_blk().
    EntropyCtxData avm_ent_ctx;
    // buffer used to store transformed coeffs during TX/Q/IQ. TX'd coeffs are only needed
    // temporarily, so no need to save for each TX type.
    PictureBufferDesc* tx_coeffs;
    tran_low_t*        cfl_win_coeff;
    tran_low_t*        cctx_scratch_qcoeff;
    tran_low_t*        cctx_scratch_search; // see the svt_cctx_scratch_* / svt_juv_scratch_* pointers of MACROBLOCK
    bool               cfl_win_valid;
    bool               cfl_win_trellised;
    int                cfl_win_block;
    TxSize             cfl_win_tx_size;
    uint16_t           cfl_win_eob[2];
    uint16_t           cfl_win_bob[2];
    int                cfl_win_rate[2];

    uint8_t            skip_intra;
    PictureBufferDesc* temp_residual;
    PictureBufferDesc* temp_recon_ptr;
    // Array for all nearest/near MVs for a block for single ref case
    Mv mvp_array[INTER_REFS_PER_FRAME][MAX_REF_MV_STACK_SIZE];
    // Count of all nearest/near MVs for a block for single ref case
    int8_t   mvp_count[INTER_REFS_PER_FRAME];
    uint16_t best_fp_mvp_idx[INTER_REFS_PER_FRAME];
    uint32_t best_fp_mvp_dist[INTER_REFS_PER_FRAME];
    uint32_t fp_me_dist[INTER_REFS_PER_FRAME];
    // Start/end position for MD sparse search
    int16_t  sprs_lev0_start_x;
    int16_t  sprs_lev0_end_x;
    int16_t  sprs_lev0_start_y;
    int16_t  sprs_lev0_end_y;
    NicCtrls nic_ctrls;
    Mv       ref_mv;
    // ref_mv used by the ME sub-pel search of each reference
    Mv       me_ref_mv[INTER_REFS_PER_FRAME];
    uint16_t sb_index;
    uint64_t mds0_best_cost_per_class[CAND_CLASS_TOTAL];
    uint64_t mds0_best_cost;
    // Extended SDP: lowest MDS0 luma prediction distortion of the intra / inter candidates (UINT64_MAX: none)
    uint64_t  mds0_best_intra_dist;
    uint64_t  mds0_best_inter_dist;
    uint8_t   mds0_best_class;
    uint32_t  mds0_best_idx;
    CandClass mds0_best_class_it;
    uint64_t  mds0_best_class0_cost;
    uint64_t  mds0_best_reg_intra_cost;
    uint64_t  mds0_reg_intra_cost[INTRA_MODES][2 * MAX_ANGLE_DELTA + 1];
    uint64_t  mds0_reg_intra_cutoff;
    bool      mrl0_mode_survived[INTRA_MODES];
    uint32_t  mds1_best_idx;
    CandClass mds1_best_class_it;
    Mds0Ctrls mds0_ctrls;
    uint32_t  md_me_dist;
    uint32_t  md_pme_dist;
    uint8_t   inject_new_me;
    uint8_t   inject_new_pme;
    uint8_t   reduce_comp_refs_near_near;
    // The far reference probe keeps every reference of the block, and the compound pairs of the far ones
    bool keep_far_refs;
    // Search one fewer DRL candidate per list for two-DRL modes (NEAR_NEARMV, NEAR_NEWMV). On/off.
    uint8_t reduce_max_drl_refmvs;
    // Max DRL candidates for NEARMV, and per list for NEAR_NEARMV before reduce_max_drl_refmvs (0: no cap)
    uint8_t      near_drl_cap;
    uint8_t      near_near_drl_cap;
    bool         ref_costs_initialized;
    unsigned int ref_costs_single[SINGLE_REF_FRAMES];
    unsigned int ref_costs_comp[MAX_COMPOUND_REF_INDEX][MAX_COMPOUND_REF_INDEX];
    // Maximum number of candidates MD can support
    uint32_t                 max_nics;
    InterpolationSearchCtrls ifs_ctrls;
    // If enabled, will bypass EncDec and copy recon/quant coeffs from MD
    bool bypass_encdec;
    // If true, indicates that there is a fixed partition structure for the current PD pass. When
    // the partition strucutre is fixed, there is no SQ/NSQ (d1) decision and no inter-depth (d2) decision.
    // When the partition structure in PD1 is fixed and EncDec is bypassed, the recon pic and QP info
    // can be written directly to final buffers instead of temporary buffers to be copied in EncDec.
    bool   fixed_partition;
    PdPass pd_pass;

    // use approximate rate for inter cost (set at pic-level b/c some pic-level initializations will
    // be removed)
    // 0: off, 1: on, 2: on (more aggressive)
    uint8_t approx_inter_rate;
    uint8_t updated_enable_pme;
    // Indicates which chroma components (if any) are complex, relative to luma. Chroma TX shortcuts
    // based on luma should not be used when chroma is complex.
    uint8_t chroma_complexity;
    uint8_t cfl_complexity;
    uint8_t corrupted_mv_check;
    uint8_t pred_mode_depth_refine;
    // SSIM_LVL_0: off
    // SSIM_LVL_1: use ssim cost to find best candidate in product_full_mode_decision()
    // SSIM_LVL_2: addition to level 1, also use ssim cost to find best tx type in tx_type_search()
    SsimLevel tune_ssim_level;
    // Destination of inter predictors (e.g. svt2_mvd_sign_model_rd()): the SIMD copy kernels store aligned rows
    DECLARE_ALIGNED(16, uint16_t, pred_buf16[3][MAX_SB_SQUARE]);
    int pred_stride16;

    uint8_t is_mi_coded[2][MAX_MIB_SQUARE];
    int     is_mi_coded_stride;
    // Local IBC may reference the coded blocks of the current SB
    uint8_t ibc_cur_sb;
    // Recon writer map of the SB: per 4x4 unit, the recon id of the block recon copied there last (0: not known)
    uint32_t  recon_map_y[MAX_MIB_SQUARE];
    uint32_t* recon_map_uv; // MAX_MIB_SQUARE scaled by the chroma area of the color format
    int       recon_map_stride;
    // hbd_md of the recon picture the map describes; UINT8_MAX when the map is to be reset before its next use
    uint8_t recon_map_hbd;
    // last recon id given to a BlkStruct::recon_tmp content, and its value at the last invalidation of the map
    uint64_t recon_id_last;
    uint64_t recon_map_base;

    PictureControlSet* pcs;

    struct TipUnitMemo* tip_unit_memo;
} ModeDecisionContext;

static INLINE const MdModeCacheEntry* get_reusable_intra_mode_cache(const ModeDecisionContext* ctx) {
    const MdModeCacheEntry* const cached_mode = ctx->inter_mode_cache[0];
    return cached_mode != NULL && cached_mode->mode < INTRA_MODE_END ? cached_mode : NULL;
}

// the ref_mv_bank / warp_param_bank of the MD xd were changed: their content gets an id never used before
static inline void svt_aom_new_bank_id(ModeDecisionContext* ctx) {
    ctx->bank_id = ++ctx->bank_id_last;
}

BankSave* svt_aom_bank_snapshot(ModeDecisionContext* ctx);
void      svt_aom_bank_release(BankSave** save);
void      svt_aom_bank_before_change(ModeDecisionContext* ctx);
// Forget the searched blocks of the SB (reuse_searched_blks)
void svt_aom_reset_searched_blks(ModeDecisionContext* ctx);
// Set the two banks of the MD xd to the content of the snapshot save of id bank_id
void svt_aom_bank_restore(ModeDecisionContext* ctx, BankSave* save, uint64_t bank_id);

// Aim the destination of plane at the candidate prediction in the 10-bit MD: the 16-bit cand_bf->pred, no 8-bit view
static INLINE void aim_xd_dst16_to_cand_pred(MACROBLOCKD* xd, const ModeDecisionCandidateBuffer* cand_bf, int plane) {
    xd->plane[plane].dst.buf     = (uint16_t*)cand_bf->pred->buffer[plane];
    xd->plane[plane].dst.stride  = cand_bf->pred->stride[plane];
    xd->plane[plane].dst.buf8    = NULL;
    xd->plane[plane].dst.stride8 = 0;
}

// Aim the destination of plane at the candidate prediction in the 8-bit MD: the 8-bit view of cand_bf->pred, no
// 16-bit destination
static INLINE void aim_xd_dst8_to_cand_pred(MACROBLOCKD* xd, const ModeDecisionCandidateBuffer* cand_bf, int plane) {
    xd->plane[plane].dst.buf8    = cand_bf->pred->buffer[plane];
    xd->plane[plane].dst.stride8 = cand_bf->pred->stride[plane];
    xd->plane[plane].dst.buf     = NULL;
    xd->plane[plane].dst.stride  = 0;
}

static inline void svt_aom_invalidate_recon_map(ModeDecisionContext* ctx) {
    ctx->recon_map_hbd  = UINT8_MAX;
    ctx->recon_map_base = ctx->recon_id_last;
}

// True when the deblock-aware partition search needs MD's per-block recon (recon_tmp + recon picture).
bool svt_av2_md_dlk_rd_recon(const PictureControlSet* pcs, const ModeDecisionContext* ctx);

/**************************************
 * Extern Function Declarations
 **************************************/
extern SvtErrorType svt_aom_mode_decision_context_ctor(ModeDecisionContext* ctx, SequenceControlSet* scs,
                                                       SvtColorFormat color_format, uint16_t sb_size, EncMode enc_mode,
                                                       uint32_t encoder_bit_depth,
                                                       Fifo*    mode_decision_configuration_input_fifo_ptr,
                                                       Fifo*    mode_decision_output_fifo_ptr,
                                                       uint8_t  enable_hbd_mode_decision);

#define FIXED_QP_OFFSET_COUNT 6
extern const int percents[2][FIXED_QP_OFFSET_COUNT];

extern void svt_aom_reset_mode_decision(SequenceControlSet* scs, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                        uint16_t tile_row_idx, uint32_t segment_index);

// Allocate a BlkStruct (and the MD-only sub-fields it needs, based on the current ctx settings) on the fly, or take
// one of the same sizes from ctx->blk_pool. *blk_ptr_out is set to the BlkStruct.
SvtErrorType svt_aom_alloc_blk_struct(ModeDecisionContext* ctx, const BlockGeom* blk_geom,
                                      const CHROMA_REF_INFO* chroma_ref_info, BlkStruct** blk_ptr_out);
// Free a BlkStruct previously allocated by svt_aom_alloc_blk_struct: it goes back to the pool of the MD context that
// allocated it. *blk_ptr_ptr is set to NULL. Safe to call if *blk_ptr_ptr is already NULL.
void svt_aom_free_blk_struct(BlkStruct** blk_ptr_ptr);
// Really frees the BlkStructs kept in the pool
void svt_aom_drain_blk_pool(BlkStructPool* pool);

// Allocate a single PC_TREE node on the fly (parent may be NULL for the root node). The caller
// is responsible for linking the returned node into parent->split[index] (or ctx->pc_tree for
// the root).
PC_TREE* svt_aom_alloc_pc_tree_node(ModeDecisionContext* ctx, const AV2_COMMON* const cm, PC_TREE* parent, int index,
                                    BLOCK_SIZE bsize, int mi_row, int mi_col, TREE_TYPE tree_type);

// Multi-Pass PD: Clear the previous pass's search results while keeping the allocated tree.
void svt_aom_reset_pc_tree(ModeDecisionContext* ctx);

// Free the BlkStruct(s) of a subtree, keeping its nodes; the intra-region trees too, except at the top node
// when keep_regions is set (its region won). Extended SDP: the region search of the enclosing nodes follows
// the partitions of the kept nodes.
void svt_aom_free_pc_tree_blk_data(PC_TREE* pc_tree, bool keep_regions);

// Free the BlkStruct(s) allocated on the fly during MD (stored in pc_tree->block_data) along
// with the pc_tree nodes themselves, recursively. ctx->pc_tree is set to NULL. Safe to call if
// ctx->pc_tree is already NULL.
void svt_aom_free_pc_tree(ModeDecisionContext* ctx);

// Free the sub-trees one partition shape built under pc_tree; only the chosen shape is read after the decision.
void svt_aom_free_pc_tree_shape(PC_TREE* pc_tree, PARTITION_TYPE partition);

// Extended SDP: free the intra-region trees of a node whose region try lost
void svt_aom_free_pc_tree_regions(PC_TREE* pc_tree);

void svt_aom_mode_decision_configure_sb(ModeDecisionContext* ctx, PictureControlSet* pcs, uint16_t sb_qp);
#ifdef __cplusplus
}
#endif
#endif // md_process_h
