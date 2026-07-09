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

#include "../common/cost.h"
#include "../common/av2_common_int.h"
#include "block.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDDIV_BITS 7
#define RD_EPB_SHIFT 6

// Compute RD cost (Rate-distortion cost) given distortion in 8-bit scale.
// This assumes that the given input parameters are as follows:
// - Rate `R` is (rate_in_bits << AV2_PROB_COST_SHIFT)
// - Distortion `D` is distortion in 8-bit scale computed as follows:
//   * D_NATIVE_BD = SSE << 4              <-- Distortion at native bitdepth
//   * D = D_NATIVE_BD >> (2 * (BD - 8))   <-- Distortion at 8-bit
#define RDCOST(RM, R, D) (ROUND_POWER_OF_TWO(((int64_t)(R)) * (RM), AV2_PROB_COST_SHIFT) + ((D) * (1 << RDDIV_BITS)))

// Similar to RDCOST(), but for special case where rate `R` is negative.
#define RDCOST_NEG_R(RM, R, D) \
    (((D) * (1 << RDDIV_BITS)) - ROUND_POWER_OF_TWO(((int64_t)(R)) * (RM), AV2_PROB_COST_SHIFT))

// Compute RD cost at double precision given distortion at native bitdepth.
// This differs from RDCOST() in a few ways:
// - Rate `R` is assumed to be (rate_in_bits << (AV2_PROB_COST_SHIFT - 4))
// - Distortion `D` is assumed to be unscaled SSE at native bitdepth.
// - Outputs RD cost at double precision floating point instead of an integer.
#define RDCOST_DBL_WITH_NATIVE_BD_DIST(RM, R, D, BD)                 \
    (((((double)(R)) * (RM)) / (double)(1 << AV2_PROB_COST_SHIFT)) + \
     ((double)((D) >> (2 * (BD - 8))) * (1 << RDDIV_BITS)))

#define MV_COST_WEIGHT 108
#define MV_COST_WEIGHT_SUB 120

// Populate all mode-level costs from the FRAME_CONTEXT CDFs.
// Parameters:
//   skip_mode_flag  - whether skip mode is enabled for this frame
//   is_intra_only   - whether this is an intra-only frame
//   reduced_tx_set  - whether reduced tx set is used
//   mode_costs      - output mode cost arrays (ModeCosts aka MdRateEstimationContext)
//   fc              - frame context containing CDFs
void svt_av2_fill_mode_rates(AV2_COMMON* const cm, ModeCosts* mode_costs, FRAME_CONTEXT* fc);

// Populate loop restoration costs from CDFs.
void svt_av2_fill_lr_rates(ModeCosts* mode_costs, FRAME_CONTEXT* fc);

// Populate coefficient costs from CDFs.
void svt_av2_fill_coeff_costs(CoeffCosts* coeff_costs, FRAME_CONTEXT* fc, int num_planes);

// Populate intraBC (DV) motion vector costs from CDFs.
void svt_av2_fill_dv_costs(IntraBCMvCosts* dv_costs, const FRAME_CONTEXT* fc, MvCosts* mv_costs);

// Restored from AVM upstream (av2/encoder/rd.h) — dropped during vendoring.
// Original AVM signature:
// int av2_compute_rd_mult_based_on_qindex(const AV2_COMP *cpi, int qindex);
// changed signature: dropped `const AV2_COMP *cpi`, added `const AV2_COMMON *cm`.
//   cpi->common                          -> cm (passed in)
//   cpi->oxcf.kf_cfg.key_freq_max        -> key_freq_max
//   cpi->oxcf.gf_cfg.lag_in_frames       -> lag_in_frames
int av2_compute_rd_mult_based_on_qindex(const AV2_COMMON* cm, int qindex, int key_freq_max, int lag_in_frames);
int av2_compute_rd_mult_based_on_qindex_bit_depth(const AV2_COMMON* cm, int qindex, int key_freq_max, int lag_in_frames,
                                                  int bit_depth);

// Restored from AVM upstream (av2/encoder/rd.h) — dropped during vendoring.
void av2_get_entropy_contexts(BLOCK_SIZE plane_bsize, const struct macroblockd_plane* pd,
                              ENTROPY_CONTEXT t_above[MAX_MIB_SIZE], ENTROPY_CONTEXT t_left[MAX_MIB_SIZE]);

void svt_av2_fill_mv_costs(const FRAME_CONTEXT* fc, int integer_mv, MvSubpelPrecision fr_mv_precision,
                           MvCosts* mv_costs);
int  av2_compute_rd_mult(const AV2_COMMON* cm, int qindex);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_ENCODER_RD_H_
