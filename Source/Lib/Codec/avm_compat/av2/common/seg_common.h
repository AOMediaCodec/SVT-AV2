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

/*
 * SVT2 stub for av2/common/seg_common.h
 *
 * Contains only the subset of definitions from avm-a/av2/common/seg_common.h
 * that are needed by the AVM compatibility layer (avm_bitstream.c /
 * Av2SequenceHeader.h).  CDF probability tables and inline helpers are omitted.
 *
 * AV2-prefixed names (AV2_MAX_SEGMENTS etc.) are used instead of the bare
 * AVM names to avoid clashing with SVT2's own MAX_SEGMENTS=8 / SEG_LVL_MAX=8.
 */

#ifndef AVM_COMPAT_AV2_COMMON_SEG_COMMON_H_
#define AVM_COMPAT_AV2_COMMON_SEG_COMMON_H_

#include <stdint.h>
#include "EbDebugMacros.h"
#if NEW_FRAME_CTX
#include "../../avm_dsp/prob.h"
#endif
#include "common.h"

/* -------------------------------------------------------------------------
 * Segmentation constants
 * AVM: MAX_SEGMENTS=16, MAX_SEGMENTS_8=8, SEG_LVL_MAX=3.
 * Use AV2_ prefix to avoid clashing with SVT2's MAX_SEGMENTS=8.
 * ----------------------------------------------------------------------- */
#define MAX_SEGMENTS 16
#define MAX_SEGMENTS_8 8

#define SEG_TEMPORAL_PRED_CTXS 3
#define SPATIAL_PREDICTION_PROBS 3

// TODO: Remove SEG_LVL_ALT_LF_Y_V to SEG_LVL_REF_FRAME
enum {
    SEG_LVL_ALT_Q, // Use alternate Quantizer ....
    SEG_LVL_ALT_LF_Y_V, // Use alternate loop filter value on y plane vertical
    SEG_LVL_ALT_LF_Y_H, // Use alternate loop filter value on y plane horizontal
    SEG_LVL_ALT_LF_U, // Use alternate loop filter value on u plane
    SEG_LVL_ALT_LF_V, // Use alternate loop filter value on v plane
    SEG_LVL_REF_FRAME, // Optional Segment reference frame
    SEG_LVL_SKIP, // Optional Segment (0,0) + skip mode
    SEG_LVL_GLOBALMV,
    SEG_LVL_MAX,
} UENUM1BYTE(SEG_LVL_FEATURES);

struct segmentation {
    uint8_t enabled;
    uint8_t update_map;
    uint8_t update_data;
    uint8_t temporal_update;

    int16_t      feature_data[MAX_SEGMENTS][SEG_LVL_MAX];
    unsigned int feature_mask[MAX_SEGMENTS];
    int          last_active_segid; // The highest numbered segment id that has some
    // enabled feature.
    uint8_t segid_preskip; // Whether the segment id will be read before the
    // skip syntax element.
    // 1: the segment id will be read first.
    // 0: the skip syntax element will be read first.
    uint8_t enable_ext_seg; // Enable the extended max segment num = 16
};

/* -------------------------------------------------------------------------
 * Segmentation info syntax struct
 * ----------------------------------------------------------------------- */
typedef struct SegmentationInfoSyntax {
    uint8_t      allow_seg_info_change;
    int16_t      feature_data[MAX_SEGMENTS][SEG_LVL_MAX];
    unsigned int feature_mask[MAX_SEGMENTS];
    int          last_active_segid;
    uint8_t      segid_preskip;
    uint8_t      enable_ext_seg;
} SegmentationInfoSyntax;

#if NEW_FRAME_CTX
struct segmentation_probs {
    avm_cdf_prob pred_cdf[SEG_TEMPORAL_PRED_CTXS][CDF_SIZE(2)];
    // *_cdf[]  : seg_id 0 ~ 7, before post-processing
    // *_cdf1[] : seg_id 8 ~ 15, before post-processing
    avm_cdf_prob tree_cdf[CDF_SIZE(MAX_SEGMENTS_8)];
    avm_cdf_prob tree_cdf1[CDF_SIZE(MAX_SEGMENTS_8)];
    avm_cdf_prob spatial_pred_seg_cdf[SPATIAL_PREDICTION_PROBS][CDF_SIZE(MAX_SEGMENTS_8)];
    avm_cdf_prob spatial_pred_seg_cdf1[SPATIAL_PREDICTION_PROBS][CDF_SIZE(MAX_SEGMENTS_8)];
    avm_cdf_prob seg_id_ext_flag_cdf[SPATIAL_PREDICTION_PROBS][CDF_SIZE(2)];
};
#endif

static INLINE int segfeature_active(const struct segmentation* seg, int segment_id, SEG_LVL_FEATURES feature_id) {
    return seg->enabled && (seg->feature_mask[segment_id] & (1 << feature_id));
}

static INLINE void segfeatures_copy(struct segmentation* dst, const struct segmentation* src) {
    int i, j;

    const int max_seg_num = src->enable_ext_seg ? MAX_SEGMENTS : MAX_SEGMENTS_8;
    for (i = 0; i < max_seg_num; i++) {
        dst->feature_mask[i] = src->feature_mask[i];
        for (j = 0; j < SEG_LVL_MAX; j++) {
            dst->feature_data[i][j] = src->feature_data[i][j];
        }
    }
    dst->segid_preskip     = src->segid_preskip;
    dst->last_active_segid = src->last_active_segid;
    dst->enable_ext_seg    = src->enable_ext_seg;
}

void av2_clearall_segfeatures(struct segmentation* seg);

void av2_enable_segfeature(struct segmentation* seg, int segment_id, SEG_LVL_FEATURES feature_id);

int av2_check_seg_equivalence(const struct SegmentationInfoSyntax* seg_params, const struct segmentation* seg);

void av2_reconstruct_seg_params(const struct SegmentationInfoSyntax* seg_params, struct segmentation* seg);

void av2_calculate_segdata_from_syntax(struct SegmentationInfoSyntax* seg_params);

void av2_calculate_segdata(struct segmentation* seg);

int av2_seg_feature_data_max(SEG_LVL_FEATURES feature_id);

int av2_is_segfeature_signed(SEG_LVL_FEATURES feature_id);

void av2_set_segdata(struct segmentation* seg, int segment_id, SEG_LVL_FEATURES feature_id, int seg_data);

static INLINE int av2_get_segdata(const struct segmentation* seg, int segment_id, SEG_LVL_FEATURES feature_id) {
    return seg->feature_data[segment_id][feature_id];
}

#endif /* AVM_COMPAT_AV2_COMMON_SEG_COMMON_H_ */
