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

#include "rc_tables.h"

#define DECLARE_MINQ_TABLES(name)       \
    extern int name##_8[QINDEX_RANGE];  \
    extern int name##_10[QINDEX_RANGE]; \
    extern int name##_12[QINDEX_RANGE]

#define SELECT_MINQ_TABLE(bit_depth, name)                                             \
    do {                                                                               \
        switch (bit_depth) {                                                           \
        case AVM_BITS_8:                                                               \
            name = name##_8;                                                           \
            break;                                                                     \
        case AVM_BITS_10:                                                              \
            name = name##_10;                                                          \
            break;                                                                     \
        case AVM_BITS_12:                                                              \
            name = name##_12;                                                          \
            break;                                                                     \
        default:                                                                       \
            assert(0 && "bit_depth should be AVM_BITS_8, AVM_BITS_10 or AVM_BITS_12"); \
            name = NULL;                                                               \
        }                                                                              \
    } while (0)

DECLARE_MINQ_TABLES(kf_low_motion_minq);
DECLARE_MINQ_TABLES(kf_high_motion_minq);
DECLARE_MINQ_TABLES(arfgf_low_motion_minq);
DECLARE_MINQ_TABLES(arfgf_high_motion_minq);
DECLARE_MINQ_TABLES(arfgf_ld_low_motion_minq);
DECLARE_MINQ_TABLES(arfgf_ld_high_motion_minq);
DECLARE_MINQ_TABLES(inter_minq);
DECLARE_MINQ_TABLES(rtc_minq);

const int* svt_av2_get_minq_lut(avm_bit_depth_t bit_depth, SvtAv2MinqTable table) {
    const int* kf_low_motion_minq;
    const int* kf_high_motion_minq;
    const int* arfgf_low_motion_minq;
    const int* arfgf_high_motion_minq;
    const int* arfgf_ld_low_motion_minq;
    const int* arfgf_ld_high_motion_minq;
    const int* inter_minq;
    const int* rtc_minq;
    SELECT_MINQ_TABLE(bit_depth, kf_low_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, kf_high_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, arfgf_low_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, arfgf_high_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, arfgf_ld_low_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, arfgf_ld_high_motion_minq);
    SELECT_MINQ_TABLE(bit_depth, inter_minq);
    SELECT_MINQ_TABLE(bit_depth, rtc_minq);

    switch (table) {
    case SVT_AV2_MINQ_TABLE_kf_low_motion_minq_cqp:
        return kf_low_motion_minq;
    case SVT_AV2_MINQ_TABLE_kf_high_motion_minq:
        return kf_high_motion_minq;
    case SVT_AV2_MINQ_TABLE_arfgf_low_motion_minq:
        return arfgf_low_motion_minq;
    case SVT_AV2_MINQ_TABLE_arfgf_high_motion_minq:
        return arfgf_high_motion_minq;
    case SVT_AV2_MINQ_TABLE_arfgf_ld_low_motion_minq:
        return arfgf_ld_low_motion_minq;
    case SVT_AV2_MINQ_TABLE_arfgf_ld_high_motion_minq:
        return arfgf_ld_high_motion_minq;
    case SVT_AV2_MINQ_TABLE_inter_minq:
        return inter_minq;
    case SVT_AV2_MINQ_TABLE_rtc_minq:
        return rtc_minq;
    default:
        assert(0 && "Unknown AV2 minq table");
        return NULL;
    }
}
