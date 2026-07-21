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

#ifndef AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_
#define AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_

#include "av2/common/av2_common_int.h"
#include "av2/common/blockd.h"
#include "av2/encoder/block.h"

#ifdef __cplusplus
extern "C" {
#endif

void search_tx_type(const AV2_COMMON* const cm, MACROBLOCK* const x, int plane, PLANE_TYPE plane_type, int block,
                    TX_SIZE tx_size, int blk_row, int blk_col, BLOCK_SIZE plane_bsize, const ENTROPY_CONTEXT* a,
                    const ENTROPY_CONTEXT* l, int use_trellis);

#ifdef __cplusplus
}
#endif

#endif // AVM_COMPAT_AV2_ENCODER_AVM_TX_SEARCH_H_
