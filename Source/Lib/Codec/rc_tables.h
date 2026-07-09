/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef RC_TABLES_H_
#define RC_TABLES_H_

#include "definitions.h"
#include "av2/encoder/ratectrl.h"

typedef enum {
    SVT_AV2_MINQ_TABLE_kf_low_motion_minq_cqp,
    SVT_AV2_MINQ_TABLE_kf_high_motion_minq,
    SVT_AV2_MINQ_TABLE_arfgf_low_motion_minq,
    SVT_AV2_MINQ_TABLE_arfgf_high_motion_minq,
    SVT_AV2_MINQ_TABLE_arfgf_ld_low_motion_minq,
    SVT_AV2_MINQ_TABLE_arfgf_ld_high_motion_minq,
    SVT_AV2_MINQ_TABLE_inter_minq,
    SVT_AV2_MINQ_TABLE_rtc_minq,
} SvtAv2MinqTable;

const int* svt_av2_get_minq_lut(avm_bit_depth_t bit_depth, SvtAv2MinqTable table);

static INLINE avm_bit_depth_t svt_av2_minq_bit_depth(SvtBitDepth bit_depth) {
    switch (bit_depth) {
    case SVT_TEN_BIT:
        return AVM_BITS_10;
    case SVT_TWELVE_BIT:
        return AVM_BITS_12;
    case SVT_EIGHT_BIT:
        return AVM_BITS_8;
    default:
        assert(0 && "bit_depth should be SVT_EIGHT_BIT, SVT_TEN_BIT or SVT_TWELVE_BIT");
        return AVM_BITS_8;
    }
}

#define ASSIGN_MINQ_TABLE(bit_depth, name)                                                         \
    do {                                                                                           \
        name = svt_av2_get_minq_lut(svt_av2_minq_bit_depth(bit_depth), SVT_AV2_MINQ_TABLE_##name); \
    } while (0)

#endif // RC_TABLES_H_
