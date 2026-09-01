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

#ifndef AVM_AV2_ENCODER_CDF_UPDATE_H_
#define AVM_AV2_ENCODER_CDF_UPDATE_H_

// Encode-pass CDF adaptation. Everything here is AVM code, ported verbatim but
// collected into one file rather than importing AVM's encodeframe_utils.c and
// partition_search.c, which carry AVM's whole encdec and partition search.
// Provenance:
//   av2/encoder/encodeframe_utils.h: update_wedge_mode_cdf,
//                                    update_filter_type_cdf, is_bsize_square
//   av2/encoder/encodeframe_utils.c: av2_update_inter_mode_stats,
//                                    update_fsc_cdf, av2_sum_intra_stats
//   av2/encoder/partition_search.c:  update_stats, update_partition_stats

#include "av2/common/pred_common.h"
#include "av2/common/reconinter.h"
#include "av2/encoder/block.h"
/* clang-format off */
#ifdef __cplusplus
extern "C" {
#endif

static AVM_INLINE void update_wedge_mode_cdf(FRAME_CONTEXT *fc,
                                             const BLOCK_SIZE bsize,
                                             const int8_t wedge_index
#if CONFIG_ENTROPY_STATS
                                             ,
                                             FRAME_COUNTS *const counts
#endif
) {
  (void)bsize;
  const int wedge_angle = wedge_index_2_angle[wedge_index];
  const int wedge_dist = wedge_index_2_dist[wedge_index];
  const int wedge_quad = (wedge_angle / QUAD_WEDGE_ANGLES);
  const int wedge_angle_in_quad = (wedge_angle % QUAD_WEDGE_ANGLES);
#if CONFIG_ENTROPY_STATS
  counts->wedge_quad_cnt[wedge_quad]++;
#endif
  update_cdf(fc->wedge_quad_cdf, wedge_quad, WEDGE_QUADS);
#if CONFIG_ENTROPY_STATS
  counts->wedge_angle_cnt[wedge_quad][wedge_angle_in_quad]++;
#endif
  update_cdf(fc->wedge_angle_cdf[wedge_quad], wedge_angle_in_quad,
             QUAD_WEDGE_ANGLES);
  if ((wedge_angle >= H_WEDGE_ANGLES) ||
      (wedge_angle == WEDGE_90 || wedge_angle == WEDGE_0)) {
    assert(wedge_dist != 0);
#if CONFIG_ENTROPY_STATS
    counts->wedge_dist2_cnt[wedge_dist - 1]++;
#endif
    update_cdf(fc->wedge_dist_cdf2, wedge_dist - 1, NUM_WEDGE_DIST - 1);
  } else {
#if CONFIG_ENTROPY_STATS
    counts->wedge_dist_cnt[wedge_dist]++;
#endif
    update_cdf(fc->wedge_dist_cdf, wedge_dist, NUM_WEDGE_DIST);
  }
}

static AVM_INLINE void update_filter_type_cdf(const MACROBLOCKD *xd,
                                              const MB_MODE_INFO *mbmi) {
  const int ctx = av2_get_pred_context_switchable_interp(xd, 0 /*(xd)*/);
  update_cdf(xd->tile_ctx->switchable_interp_cdf[ctx], mbmi->interp_fltr,
             SWITCHABLE_FILTERS);
}

void av2_update_inter_mode_stats(FRAME_CONTEXT *fc, void *counts /*FRAME_COUNTS *counts*/,
                                 PREDICTION_MODE mode, int16_t mode_context,
                                 const AV2_COMMON *const cm,
                                 const MACROBLOCKD *xd,
                                 const MB_MODE_INFO *mbmi, BLOCK_SIZE bsize);

void av2_sum_intra_stats(const AV2_COMMON *const cm, void *counts /*FRAME_COUNTS *counts*/,
                         MACROBLOCKD *xd, const MB_MODE_INFO *const mbmi);

#ifndef NDEBUG
static AVM_INLINE int is_bsize_square(BLOCK_SIZE bsize) {
  return block_size_wide[bsize] == block_size_high[bsize];
}
#endif  // NDEBUG

void update_stats(const AV2_COMMON *const cm, MACROBLOCK *x /*ThreadData *td*/);
void update_partition_stats(
    const AV2_COMMON *const cm, MACROBLOCKD *const xd,
#if CONFIG_ENTROPY_STATS
    FRAME_COUNTS *counts,
#endif  // CONFIG_ENTROPY_STATS
    REGION_TYPE parent_region_type, int allow_update_cdf,
    const CommonModeInfoParams *const mi_params,
    PARTITION_TREE const *ptree_luma, const CHROMA_REF_INFO *chroma_ref_info,
    PARTITION_TYPE partition, const int mi_row, const int mi_col,
    BLOCK_SIZE bsize, int ctx);

void av2_update_txfm_stats(const AV2_COMMON *const cm, MACROBLOCK *x,
                           uint8_t allow_update_cdf);

#ifdef __cplusplus
}  // extern "C"
#endif
/* clang-format on */
#endif // AVM_AV2_ENCODER_CDF_UPDATE_H_
