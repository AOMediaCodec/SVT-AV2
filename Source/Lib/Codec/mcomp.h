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

int svt_aom_fp_mv_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);
int svt_aom_fp_mvsad_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);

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
