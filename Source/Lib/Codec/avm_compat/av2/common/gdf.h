/*
 * Copyright (c) 2025, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef AVM_AV2_COMMON_GDF_H
#define AVM_AV2_COMMON_GDF_H
#include "av2/common/av2_common_int.h"
//#include "av2/common/bru.h"
#ifdef __cplusplus
extern "C" {
#endif

enum Direction { GDF_VER, GDF_HOR, GDF_DIAG0, GDF_DIAG1, GDF_NUM_DIRS };

#define GDF_VERBOSE 0

#define GDF_RDO_QP_NUM_LOG2 2
#define GDF_RDO_SCALE_NUM_LOG2 2
#define GDF_RDO_QP_NUM (1 << GDF_RDO_QP_NUM_LOG2)
#define GDF_RDO_SCALE_NUM (1 << GDF_RDO_SCALE_NUM_LOG2)

/*!\brief Function to calculate block index in list of block on/off flags
 */
int gdf_get_block_idx(const AV2_COMMON* cm, int y_h, int y_w);

/*!\brief Function to check whether GDF allowed.
 */
static inline int is_allow_gdf(const AV2_COMMON* cm) {
    return !cm->features.coded_lossless;
}

/*!\brief Function to check whether GDF enabled.
 */
static inline int is_gdf_enabled(const AV2_COMMON* cm) {
    return is_allow_gdf(cm) && cm->gdf_info.gdf_mode > 0;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_COMMON_GDF_H
