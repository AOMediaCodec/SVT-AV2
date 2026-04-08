/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef AVM_AV2_ENCODER_RD_H_
#define AVM_AV2_ENCODER_RD_H_

#include "EbDebugMacros.h"
#if AVM_COST_EST

#include "../common/cost.h"
#include "md_rate_estimation.h"

#ifdef __cplusplus
extern "C" {
#endif

// Populate all mode-level costs from the FRAME_CONTEXT CDFs.
// Parameters:
//   skip_mode_flag  - whether skip mode is enabled for this frame
//   is_intra_only   - whether this is an intra-only frame
//   reduced_tx_set  - whether reduced tx set is used
//   mode_costs      - output mode cost arrays (ModeCosts aka MdRateEstimationContext)
//   fc              - frame context containing CDFs
void av2_fill_mode_rates(AV2_COMMON* const cm, ModeCosts* mode_costs,
    FRAME_CONTEXT* fc);

// Populate loop restoration costs from CDFs.
void av2_fill_lr_rates(ModeCosts *mode_costs, FRAME_CONTEXT *fc);

// Populate coefficient costs from CDFs.
void av2_fill_coeff_costs(CoeffCosts *coeff_costs, FRAME_CONTEXT *fc,
                          int num_planes);

// Populate intraBC (DV) motion vector costs from CDFs.
void av2_fill_dv_costs(IntraBCMvCosts *dv_costs, const FRAME_CONTEXT *fc,
                       MvCosts *mv_costs);

// Populate inter motion vector costs from CDFs.
void av2_fill_mv_costs(const FRAME_CONTEXT *fc, int integer_mv,
                       MvSubpelPrecision fr_mv_precision, MvCosts *mv_costs);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // AVM_COST_EST

#endif  // AVM_AV2_ENCODER_RD_H_
