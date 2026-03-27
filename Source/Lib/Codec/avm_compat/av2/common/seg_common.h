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

/* -------------------------------------------------------------------------
 * Segmentation constants
 * AVM: MAX_SEGMENTS=16, MAX_SEGMENTS_8=8, SEG_LVL_MAX=3.
 * Use AV2_ prefix to avoid clashing with SVT2's MAX_SEGMENTS=8.
 * ----------------------------------------------------------------------- */
#define AV2_MAX_SEGMENTS 16
#define AV2_MAX_SEGMENTS_8 8
#define AV2_SEG_LVL_MAX 3 /* SEG_LVL_ALT_Q, SEG_LVL_SKIP, SEG_LVL_GLOBALMV */

/* -------------------------------------------------------------------------
 * Segmentation info syntax struct
 * ----------------------------------------------------------------------- */
typedef struct SegmentationInfoSyntax {
    uint8_t      allow_seg_info_change;
    int16_t      feature_data[AV2_MAX_SEGMENTS][AV2_SEG_LVL_MAX];
    unsigned int feature_mask[AV2_MAX_SEGMENTS];
    int          last_active_segid;
    uint8_t      segid_preskip;
    uint8_t      enable_ext_seg;
} SegmentationInfoSyntax;

#endif /* AVM_COMPAT_AV2_COMMON_SEG_COMMON_H_ */
