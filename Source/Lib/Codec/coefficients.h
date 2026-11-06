/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef coefficients_h
#define coefficients_h

#include "definitions.h"
#include "coefficients.h"
#include "avm_compat/av2/common/entropymode.h"

#ifdef __cplusplus
extern "C" {
#endif

static const int32_t SV1_tx_size_2d[SV1_TX_SIZES_ALL + 1] = {
    16, 64, 256, 1024, 4096, 32, 32, 128, 128, 512, 512, 2048, 2048, 64, 64, 256, 256, 1024, 1024,
};

static inline int32_t av1_get_tx_scale(const TxSize tx_size) {
    const int32_t pels = SV1_tx_size_2d[tx_size];
    // Largest possible pels is 4096 (64x64).
    return (pels > 256) + (pels > 1024);
}

#ifdef __cplusplus
}
#endif

#endif // coefficients_h
