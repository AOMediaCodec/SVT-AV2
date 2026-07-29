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

#ifndef AVM_AV2_ENCODER_ENCODER_UTILS_H_
#define AVM_AV2_ENCODER_ENCODER_UTILS_H_

#include "av2/common/enums.h"
#include "avm_dsp/variance.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clang-format off */

// Every AV2 block size, as (width, height, BLOCK_SIZE) triples, for generating per-size tables.
#define SVT_AVM_BLOCK_SIZE_LIST(ENTRY) \
    ENTRY(4, 4, BLOCK_4X4)             \
    ENTRY(4, 8, BLOCK_4X8)             \
    ENTRY(8, 4, BLOCK_8X4)             \
    ENTRY(8, 8, BLOCK_8X8)             \
    ENTRY(8, 16, BLOCK_8X16)           \
    ENTRY(16, 8, BLOCK_16X8)           \
    ENTRY(16, 16, BLOCK_16X16)         \
    ENTRY(16, 32, BLOCK_16X32)         \
    ENTRY(32, 16, BLOCK_32X16)         \
    ENTRY(32, 32, BLOCK_32X32)         \
    ENTRY(32, 64, BLOCK_32X64)         \
    ENTRY(64, 32, BLOCK_64X32)         \
    ENTRY(64, 64, BLOCK_64X64)         \
    ENTRY(64, 128, BLOCK_64X128)       \
    ENTRY(128, 64, BLOCK_128X64)       \
    ENTRY(128, 128, BLOCK_128X128)     \
    ENTRY(128, 256, BLOCK_128X256)     \
    ENTRY(256, 128, BLOCK_256X128)     \
    ENTRY(256, 256, BLOCK_256X256)     \
    ENTRY(4, 16, BLOCK_4X16)           \
    ENTRY(16, 4, BLOCK_16X4)           \
    ENTRY(8, 32, BLOCK_8X32)           \
    ENTRY(32, 8, BLOCK_32X8)           \
    ENTRY(16, 64, BLOCK_16X64)         \
    ENTRY(64, 16, BLOCK_64X16)         \
    ENTRY(4, 32, BLOCK_4X32)           \
    ENTRY(32, 4, BLOCK_32X4)           \
    ENTRY(8, 64, BLOCK_8X64)           \
    ENTRY(64, 8, BLOCK_64X8)

// Only .vf is wired up; libavm's HIGHBD_BFP also fills the entries below.
//   #define SVT_AVM_SDF_ENTRY(W, H, BS)  [BS] = { .sdf = svt_avm_sad_##W##x##H },
//   #define SVT_AVM_SVF_ENTRY(W, H, BS)  [BS] = { .svf = svt_avm_sub_pixel_variance_##W##x##H },

// Returns the variance functions for `bsize`, or NULL if out of range or not populated.
const avm_variance_fn_ptr_t* svt_get_avm_vfp(BLOCK_SIZE bsize);

/* clang-format on */

#ifdef __cplusplus
}
#endif

#endif // AVM_AV2_ENCODER_ENCODER_UTILS_H_
