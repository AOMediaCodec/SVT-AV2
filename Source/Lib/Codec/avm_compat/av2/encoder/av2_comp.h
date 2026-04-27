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

#ifndef AVM_AV2_ENCODER_AV2_COMP_H_
#define AVM_AV2_ENCODER_AV2_COMP_H_

#include "av2/common/av2_common_int.h"

// Minimal AV2_COMP shim used by avm_compat encoder code paths.
typedef struct AV2_COMP {
  AV2_COMMON common;
} AV2_COMP;

#endif  // AVM_AV2_ENCODER_AV2_COMP_H_
