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

#define SWITCHABLE_INTERP_RATE_FACTOR 1

static INLINE void av2_init_rd_stats(RD_STATS* rd_stats) {
#if CONFIG_RD_DEBUG
    int plane;
#endif
    rd_stats->rate      = 0;
    rd_stats->dist      = 0;
    rd_stats->rdcost    = 0;
    rd_stats->sse       = 0;
    rd_stats->skip_txfm = 1;
    rd_stats->zero_rate = 0;
#if CONFIG_RD_DEBUG
    // This may run into problems when monochrome video is
    // encoded, as there will only be 1 plane
    for (plane = 0; plane < MAX_MB_PLANE; ++plane) {
        rd_stats->txb_coeff_cost[plane] = 0;
        {
            int r, c;
            for (r = 0; r < TXB_COEFF_COST_MAP_SIZE; ++r) {
                for (c = 0; c < TXB_COEFF_COST_MAP_SIZE; ++c) {
                    rd_stats->txb_coeff_cost_map[plane][r][c] = 0;
                }
            }
        }
    }
#endif
}

static INLINE void av2_invalid_rd_stats(RD_STATS* rd_stats) {
#if CONFIG_RD_DEBUG
    int plane;
#endif
    rd_stats->rate      = INT_MAX;
    rd_stats->dist      = INT64_MAX;
    rd_stats->rdcost    = INT64_MAX;
    rd_stats->sse       = INT64_MAX;
    rd_stats->skip_txfm = 0;
    rd_stats->zero_rate = 0;
#if CONFIG_RD_DEBUG
    // This may run into problems when monochrome video is
    // encoded, as there will only be 1 plane
    for (plane = 0; plane < MAX_MB_PLANE; ++plane) {
        rd_stats->txb_coeff_cost[plane] = INT_MAX;
        {
            int r, c;
            for (r = 0; r < TXB_COEFF_COST_MAP_SIZE; ++r) {
                for (c = 0; c < TXB_COEFF_COST_MAP_SIZE; ++c) {
                    rd_stats->txb_coeff_cost_map[plane][r][c] = INT_MAX;
                }
            }
        }
    }
#endif
}

static INLINE void av2_merge_rd_stats(RD_STATS* rd_stats_dst, const RD_STATS* rd_stats_src) {
    assert(rd_stats_dst->rate != INT_MAX && rd_stats_src->rate != INT_MAX);
    if (rd_stats_src->dist == INT64_MAX || rd_stats_src->rate == INT_MAX) {
        return;
    }
    rd_stats_dst->rate = (int)AVMMIN(((int64_t)rd_stats_dst->rate + (int64_t)rd_stats_src->rate), INT_MAX);
    if (!rd_stats_dst->zero_rate) {
        rd_stats_dst->zero_rate = rd_stats_src->zero_rate;
    }
    rd_stats_dst->dist += rd_stats_src->dist;
    rd_stats_dst->sse += rd_stats_src->sse;
    rd_stats_dst->skip_txfm &= rd_stats_src->skip_txfm;
#if CONFIG_RD_DEBUG
    // This may run into problems when monochrome video is
    // encoded, as there will only be 1 plane
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        rd_stats_dst->txb_coeff_cost[plane] += rd_stats_src->txb_coeff_cost[plane];
        {
            // TODO(angiebird): optimize this part
            int r, c;
            int ref_txb_coeff_cost = 0;
            for (r = 0; r < TXB_COEFF_COST_MAP_SIZE; ++r) {
                for (c = 0; c < TXB_COEFF_COST_MAP_SIZE; ++c) {
                    rd_stats_dst->txb_coeff_cost_map[plane][r][c] += rd_stats_src->txb_coeff_cost_map[plane][r][c];
                    ref_txb_coeff_cost += rd_stats_dst->txb_coeff_cost_map[plane][r][c];
                }
            }
            assert(ref_txb_coeff_cost == rd_stats_dst->txb_coeff_cost[plane]);
        }
    }
#endif
}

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

void av2_model_rd_from_var_lapndz(int64_t var, unsigned int n, unsigned int qstep, int* rate, int64_t* dist);

// Fits a curve for rate and distortion using log2(sse_norm/qstep^2) as feature.
// rate_dist_f[0] receives the estimated rate, rate_dist_f[1] the estimated
// distortion by normalized SSE.
void av2_model_rd_curvfit(BLOCK_SIZE bsize, double sse_norm, double xqr, double rate_dist_f[2]);

int av2_get_switchable_rate(const MACROBLOCK* x, const MACROBLOCKD* xd, InterpFilter interp_filter);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_ENCODER_RD_H_
