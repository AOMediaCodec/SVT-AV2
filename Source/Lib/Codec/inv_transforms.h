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

#ifndef inv_transforms_h
#define inv_transforms_h

#include "common_utils.h"
#include "coefficients.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SV1_UNIT_QUANT_SHIFT 2
#define MAX_TX_SCALE 1


static INLINE int32_t round_shift(int64_t value, int32_t bit) {
    assert(bit >= 1);
    return (int32_t)((value + (1ll << (bit - 1))) >> bit);
}

static const int8_t SV1_txsize_log2_minus4[SV1_TX_SIZES_ALL] = {
    0, // SV1_TX_4X4
    2, // SV1_TX_8X8
    4, // SV1_TX_16X16
    6, // SV1_TX_32X32
    6, // SV1_TX_64X64
    1, // SV1_TX_4X8
    1, // SV1_TX_8X4
    3, // SV1_TX_8X16
    3, // SV1_TX_16X8
    5, // SV1_TX_16X32
    5, // SV1_TX_32X16
    6, // SV1_TX_32X64
    6, // SV1_TX_64X32
    2, // SV1_TX_4X16
    2, // SV1_TX_16X4
    4, // SV1_TX_8X32
    4, // SV1_TX_32X8
    5, // SV1_TX_16X64
    5, // SV1_TX_64X16
};

int32_t svt_aom_get_qzbin_factor(int32_t q, int base_y_dc_delta_q, SvtBitDepth bit_depth);
void    svt_aom_invert_quant(int32_t* quant, int32_t* shift, int32_t d);
int32_t svt_aom_dc_quant_qtx(int qindex, int delta, int base_dc_delta_q, SvtBitDepth bit_depth);
int32_t svt_aom_ac_quant_qtx(int qindex, int delta, SvtBitDepth bit_depth);
#ifdef __cplusplus
}
#endif

#endif // inv_transforms_h
