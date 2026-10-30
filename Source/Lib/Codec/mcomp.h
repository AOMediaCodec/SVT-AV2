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
    // MV cost tables and the mv precision used to compute the entropy-based mv cost
    const MvCosts*    mv_costs;
    MvSubpelPrecision pb_mv_precision;
    int          error_per_bit;
    int          early_exit_th;
    // A multiplier used to convert rate to sad cost
    int sad_per_bit;
} svt_mv_cost_param;

int svt_aom_fp_mv_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);
int svt_aom_fp_mvsad_err_cost(const Mv* mv, const svt_mv_cost_param* mv_cost_params);

int av2_get_mvd_rate(const MV* mv, const MV* ref_mv, MvSubpelPrecision pb_mv_precision, const MvCosts* mv_costs);

// Returns the rate of encoding mv against ref_mv using the entropy-based mv cost tables
static INLINE int svt_mv_cost(const Mv* mv, const Mv* ref, const svt_mv_cost_param* mv_cost_params) {
    const MV this_mv = {mv->y, mv->x};
    const MV ref_mv  = {ref->y, ref->x};
    return av2_get_mvd_rate(&this_mv, &ref_mv, mv_cost_params->pb_mv_precision, mv_cost_params->mv_costs);
}

#ifdef __cplusplus
} // extern "C"
#endif
#endif // AOM_AV1_ENCODER_MCOMP_H_
