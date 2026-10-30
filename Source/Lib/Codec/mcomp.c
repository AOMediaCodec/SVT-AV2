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

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include "mcomp.h"
#include "mv.h"
#include "av1_common.h"
#include "coding_unit.h"
#include "block_structures.h"
#include "av1me.h"
#include "aom_dsp_rtcd.h"
#include "rd_cost.h"
// ============================================================================
//  Cost of motion vectors
// ============================================================================
// TODO(any): Adaptively adjust the regularization strength based on image size
// and motion activity instead of using hard-coded values. It seems like we
// roughly half the lambda for each increase in resolution
// These are multiplier used to perform regularization in motion compensation
// when x->mv_cost_type is set to MV_COST_L1.
// LOWRES
#define SSE_LAMBDA_LOWRES 2 // Used by mv_cost_err_fn
// MIDRES
#define SSE_LAMBDA_MIDRES 0 // Used by mv_cost_err_fn
// HDRES
#define SSE_LAMBDA_HDRES 1 // Used by mv_cost_err_fn

// Returns the cost of using the current mv during the motion search. This is
// used when var is used as the error metric.
#define PIXEL_TRANSFORM_ERROR_SCALE 4

static INLINE int svt_mv_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params) {
    const Mv*        ref_mv        = mv_cost_params->ref_mv;
    const int        error_per_bit = mv_cost_params->error_per_bit;
    SV1_MV_COST_TYPE mv_cost_type  = mv_cost_params->mv_cost_type;
    const Mv         diff          = {{mv->x - ref_mv->x, mv->y - ref_mv->y}};
    const Mv         abs_diff      = {{abs(diff.x), abs(diff.y)}};

    switch (mv_cost_type) {
    case SV1_MV_COST_ENTROPY:
        if (mv_cost_params->mv_costs) {
            return (int)ROUND_POWER_OF_TWO_64(
                (int64_t)svt_mv_cost(mv, ref_mv, mv_cost_params) * error_per_bit,
                RDDIV_BITS + AV2_PROB_COST_SHIFT - RD_EPB_SHIFT + PIXEL_TRANSFORM_ERROR_SCALE);
        }
        return 0;
    case SV1_MV_COST_L1_LOWRES:
        return (SSE_LAMBDA_LOWRES * (abs_diff.y + abs_diff.x)) >> 3;
    case SV1_MV_COST_L1_MIDRES:
        return (SSE_LAMBDA_MIDRES * (abs_diff.y + abs_diff.x)) >> 3;
    case SV1_MV_COST_L1_HDRES:
        return (SSE_LAMBDA_HDRES * (abs_diff.y + abs_diff.x)) >> 3;
    case SV1_MV_COST_OPT: {
        return (int)ROUND_POWER_OF_TWO_64(
            (int64_t)((abs_diff.y + abs_diff.x) << 8) * error_per_bit,
            RDDIV_BITS + AV2_PROB_COST_SHIFT - RD_EPB_SHIFT + PIXEL_TRANSFORM_ERROR_SCALE);
    }
    case SV1_MV_COST_NONE:
        return 0;
    default:
        assert(0 && "Invalid rd_cost_type");
        return 0;
    }
}

// =============================================================================
//  SVT Functions
// =============================================================================
int svt_aom_fp_mv_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params) {
    return svt_mv_err_cost(mv, mv_cost_params);
}

// Returns the SAD-domain mv cost (rate * sad_per_bit), as in mvsad_err_cost(). The mv is in 1/8-pel
// units as used in md_full_pel_search.
int svt_aom_fp_mvsad_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params) {
    if (mv_cost_params->mv_cost_type == SV1_MV_COST_ENTROPY && mv_cost_params->mv_costs) {
        // Rate is computed against the full-pel ref_mv
        const Mv full_ref_mv = SV1_get_mv_from_fullmv(&mv_cost_params->full_ref_mv);
        return ROUND_POWER_OF_TWO((unsigned)svt_mv_cost(mv, &full_ref_mv, mv_cost_params) * mv_cost_params->sad_per_bit,
                                  AV2_PROB_COST_SHIFT);
    }
    // Constant rate of 1 for the other cost types
    return ROUND_POWER_OF_TWO((unsigned)1 * mv_cost_params->sad_per_bit, AV2_PROB_COST_SHIFT);
}
