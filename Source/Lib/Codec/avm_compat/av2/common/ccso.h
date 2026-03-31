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

#ifndef AVM_AV2_COMMON_CCSO_H_
#define AVM_AV2_COMMON_CCSO_H_

#define CCSO_INPUT_INTERVAL 3
#define CCSO_PROC_BLK_LOG2 5

#include <float.h>
#include "config/avm_config.h"
#include "avm/avm_integer.h"
#include "avm_ports/mem.h"
#include "av2/common/av2_common_int.h"

static const uint16_t quant_sz[4][4] = { { 16, 8, 32, 0 },
                                         { 56, 40, 64, 128 },
                                         { 48, 24, 96, 192 },
                                         { 80, 112, 160, 256 } };

static const int edge_clf_to_edge_interval[2] = { 3, 2 };

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
}  // extern "C"
#endif
#endif  // AVM_AV2_COMMON_CCSO_H_
