/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 */

#ifndef AOM_AV1_ENCODER_MCOMP_H_
#define AOM_AV1_ENCODER_MCOMP_H_

#include "mv.h"
#include "coding_unit.h"
#include "block_structures.h"
#include "av1_common.h"
#include "av1me.h"
#include "rd_cost.h"

#ifdef __cplusplus
extern "C" {
#endif
// =============================================================================
//  Cost functions
// =============================================================================

enum {
    SV1_MV_COST_ENTROPY, // Use the entropy rate of the mv as the cost
    SV1_MV_COST_L1_LOWRES, // Use the l1 norm of the mv as the cost (<480p)
    SV1_MV_COST_L1_MIDRES, // Use the l1 norm of the mv as the cost (>=480p)
    SV1_MV_COST_L1_HDRES, // Use the l1 norm of the mv as the cost (>=720p)
    SV1_MV_COST_OPT,
    SV1_MV_COST_NONE // Use 0 as as cost irrespective of the current mv
} UENUM1BYTE(SV1_MV_COST_TYPE);

typedef struct svt_mv_cost_param {
    // The reference mv used to compute the mv cost
    const Mv*    ref_mv;
    Mv           full_ref_mv;
    SV1_MV_COST_TYPE mv_cost_type;
    const int*   mvjcost;
    const int*   mvcost[2];
    int          error_per_bit;
    int          early_exit_th;
    // A multiplier used to convert rate to sad cost
    int sad_per_bit;
} svt_mv_cost_param;

// =============================================================================
//  Motion Search
// =============================================================================
typedef struct svt_buf_2d {
    uint8_t* buf;
    int      width;
    int      height;
    int      stride;
} svt_buf_2d;

typedef struct {
    // The reference buffer
    svt_buf_2d* ref;

    // The source and predictors/mask used by translational search
    svt_buf_2d* src;
} SV1_MSBuffers;

// =============================================================================
//  Subpixel Motion Search
// =============================================================================
typedef struct {
    const AomVarianceFnPtr* vfp;

    SUBPEL_SEARCH_TYPE subpel_search_type;

    // Source and reference buffers
    SV1_MSBuffers ms_buffers;

    int w, h;
    int32_t
        bias_fp; // Bias towards fpel at the MD subpel-search: apply a penalty to the cost of fractional positions during the subpel-search each time we check against a full-pel MV
} SV1_SUBPEL_SEARCH_VAR_PARAMS;

// This struct holds subpixel motion search parameters that should be constant
// during the search
typedef struct {
    // High level motion search settings
    int               allow_hp;
    SUBPEL_FORCE_STOP forced_stop;
    int               iters_per_step;
    int               pred_variance_th;
    uint8_t           abs_th_mult;
    int               round_dev_th;
    uint8_t           skip_diag_refinement;
    SUBPEL_STAGE      search_stage; //0: ME  1: PME
    MV_REFERENCE_FRAME ref; // Which ref is being tested; used to access ref info. [0, num_total_refs - 1]
    SubpelMvLimits    mv_limits;
    // For calculating mv cost
    svt_mv_cost_param mv_cost_params;

    // Distortion calculation params
    SV1_SUBPEL_SEARCH_VAR_PARAMS var_params;
} SV1_SUBPEL_MOTION_SEARCH_PARAMS;

typedef int(SV1_fractional_mv_step_fp)(void* ictx, MacroBlockD* xd, const struct Av1Common* const cm,
                                       SV1_SUBPEL_MOTION_SEARCH_PARAMS* ms_params, Mv start_mv, Mv* bestmv,
                                       int* distortion, unsigned int* sse1, int qp, BlockSize bsize,
                                       uint8_t is_intra_bordered);
extern SV1_fractional_mv_step_fp svt_av2_find_best_sub_pixel_tree;
extern SV1_fractional_mv_step_fp svt_av2_find_best_sub_pixel_tree_pruned;

int svt_aom_fp_mv_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);
int svt_aom_fp_mvsad_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);

static INLINE void svt_av2_set_subpel_mv_search_range(SubpelMvLimits* subpel_limits, const SV1_FullMvLimits* mv_limits,
                                                      const Mv* ref_mv) {
    const int max_mv = GET_MV_SUBPEL(SV1_MAX_FULL_PEL_VAL);
    const int minc   = AOMMAX(GET_MV_SUBPEL(mv_limits->col_min), ref_mv->x - max_mv);
    const int maxc   = AOMMIN(GET_MV_SUBPEL(mv_limits->col_max), ref_mv->x + max_mv);
    const int minr   = AOMMAX(GET_MV_SUBPEL(mv_limits->row_min), ref_mv->y - max_mv);
    const int maxr   = AOMMIN(GET_MV_SUBPEL(mv_limits->row_max), ref_mv->y + max_mv);

    subpel_limits->col_min = AOMMAX(MV_LOW + 1, minc);
    subpel_limits->col_max = AOMMIN(MV_UPP - 1, maxc);
    subpel_limits->row_min = AOMMAX(MV_LOW + 1, minr);
    subpel_limits->row_max = AOMMIN(MV_UPP - 1, maxr);
}

static INLINE int svt_av2_is_subpelmv_in_range(const SubpelMvLimits* mv_limits, Mv mv) {
    return (mv.x >= mv_limits->col_min) && (mv.x <= mv_limits->col_max) && (mv.y >= mv_limits->row_min) &&
        (mv.y <= mv_limits->row_max);
}

// Returns the rate of encoding the current motion vector based on the
// joint_cost and comp_cost. joint_costs covers the cost of transmitting
// JOINT_MV, and comp_cost covers the cost of transmitting the actual motion
// vector.
static INLINE int svt_mv_cost(const Mv* mv, const int* joint_cost, const int* const comp_cost[2]) {
    UNUSED(mv);
    UNUSED(joint_cost);
    UNUSED(comp_cost);
    // TODO: Update MV cost estimation
    // Set cost to 1 to avoid divide by 0 errors
    return 1;
    // The y-component (row component) of the MV is coded first, so the cost is in the 0th idx
    //return joint_cost[svt_av2_get_mv_joint(mv)] + comp_cost[0][CLIP3(MV_LOW, MV_UPP, mv->y)] +
    //    comp_cost[1][CLIP3(MV_LOW, MV_UPP, mv->x)];
}

#ifdef __cplusplus
} // extern "C"
#endif
#endif // AOM_AV1_ENCODER_MCOMP_H_
