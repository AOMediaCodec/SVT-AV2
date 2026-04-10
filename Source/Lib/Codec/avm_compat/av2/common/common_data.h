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

#ifndef AVM_AV2_COMMON_COMMON_DATA_H_
#define AVM_AV2_COMMON_COMMON_DATA_H_

#include <assert.h>
#include <stdbool.h>

#include "enums.h"
#include "../../avm/avm_integer.h"
#include "../../avm_dsp/avm_dsp_common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Log 2 conversion lookup tables in units of mode info (4x4).
// The Mi_Width_Log2 table in the spec (Section 9.3. Conversion tables).
static const uint8_t av2_mi_size_wide_log2[BLOCK_SIZES_ALL] = {
    0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 0, 2, 1, 3, 2, 4, 0, 3, 1, 4,
};
// The Mi_Height_Log2 table in the spec (Section 9.3. Conversion tables).
static const uint8_t av2_mi_size_high_log2[BLOCK_SIZES_ALL] = {
    0, 1, 0, 1, 2, 1, 2, 3, 2, 3, 4, 3, 4, 5, 4, 5, 6, 5, 6, 2, 0, 3, 1, 4, 2, 3, 0, 4, 1,
};

// Width/height lookup tables in units of mode info (4x4).
// The Num_4x4_Blocks_Wide table in the spec (Section 9.3. Conversion tables).
static const uint8_t av2_mi_size_wide[BLOCK_SIZES_ALL] = {
    1, 1, 2, 2, 2, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 64, 1, 4, 2, 8, 4, 16, 1, 8, 2, 16,
};

// The Num_4x4_Blocks_High table in the spec (Section 9.3. Conversion tables).
static const uint8_t av2_mi_size_high[BLOCK_SIZES_ALL] = {
    1, 2, 1, 2, 4, 2, 4, 8, 4, 8, 16, 8, 16, 32, 16, 32, 64, 32, 64, 4, 1, 8, 2, 16, 4, 8, 1, 16, 2,
};

// Width/height lookup tables in units of samples.
// The Block_Width table in the spec (Section 9.3. Conversion tables).
static const uint16_t av2_block_size_wide[BLOCK_SIZES_ALL] = {
    4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 64, 64, 128, 128, 128, 256, 256, 4, 16, 8, 32, 16, 64, 4, 32, 8, 64,
};

// The Block_Height table in the spec (Section 9.3. Conversion tables).
static const uint16_t av2_block_size_high[BLOCK_SIZES_ALL] = {
    4, 8, 4, 8, 16, 8, 16, 32, 16, 32, 64, 32, 64, 128, 64, 128, 256, 128, 256, 16, 4, 32, 8, 64, 16, 32, 4, 64, 8,
};

#define TX_SIZE_W_MIN 4

// Transform block width in pixels
static const int SV2_tx_size_wide[TX_SIZES_ALL] = {
  4, 8,  16, 32, 64, 4,  8, 8,  16, 16, 32, 32, 64,
  4, 16, 8,  32, 16, 64, 4, 32, 8,  64, 4,  64,
};

#define TX_SIZE_H_MIN 4

// Transform block height in pixels
static const int SV2_tx_size_high[TX_SIZES_ALL] = {
  4,  8, 16, 32, 64, 8,  4,  16, 8,  32, 16, 64, 32,
  16, 4, 32, 8,  64, 16, 32, 4,  64, 8,  64, 4,
};

// Transform block width in unit
static const int SV2_tx_size_wide_unit[TX_SIZES_ALL] = {
  1, 2, 4, 8, 16, 1,  2, 2, 4, 4,  8, 8,  16,
  1, 4, 2, 8, 4,  16, 1, 8, 2, 16, 1, 16,
};

// Transform block height in unit
static const int SV2_tx_size_high_unit[TX_SIZES_ALL] = {
  1, 2, 4, 8, 16, 2, 1, 4, 2,  8, 4,  16, 8,
  4, 1, 8, 2, 16, 4, 8, 1, 16, 2, 16, 1,
};


#ifdef __cplusplus
} // extern "C"
#endif
#endif // AVM_AV2_COMMON_COMMON_DATA_H_
