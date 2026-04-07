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

/* SVT2 stub for av2/common/common.h
 * Provides only the macros and inline functions used by the avm_compat
 * bit-writing layer. Omits avm_mem/avm_mem.h to avoid the full AVM
 * memory management dependency. */

#ifndef AVM_AV2_COMMON_COMMON_H_
#define AVM_AV2_COMMON_COMMON_H_

#include <assert.h>
#include <string.h>

#include "../../avm_dsp/avm_dsp_common.h"
#include "../../avm/avm_integer.h"
#include "../../avm_ports/bitops.h"
#include "../../config/avm_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PI 3.141592653589793238462643383279502884

#define av2_copy(dest, src)                  \
    {                                        \
        assert(sizeof(dest) == sizeof(src)); \
        memcpy(dest, src, sizeof(src));      \
    }

#define av2_copy_array(dest, src, n)               \
    {                                              \
        assert(sizeof(*(dest)) == sizeof(*(src))); \
        memcpy(dest, src, n * sizeof(*(src)));     \
    }

#define av2_zero(dest) memset(&(dest), 0, sizeof(dest))
#define av2_zero_array(dest, n) memset(dest, 0, n * sizeof(*(dest)))

static INLINE int get_unsigned_bits(unsigned int num_values) {
    return num_values > 0 ? get_msb(num_values) + 1 : 0;
}

#define AV2_MIN_TILE_SIZE_BYTES 1
#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_COMMON_COMMON_H_
