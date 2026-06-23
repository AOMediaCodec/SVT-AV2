/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 */

#ifndef AOM_AV1_COMMON_MV_H_
#define AOM_AV1_COMMON_MV_H_

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <assert.h>
#include "avm_definitions.h"
#include "avm_compat/config/avm_config.h"
#include "avm_compat/avm_ports/mem.h"
#include "avm_compat/av2/common/common_data.h"
#include "avm_compat/avm_dsp/avm_dsp_common.h"
#include "avm_compat/av2/common/mv2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SV1_INVALID_MV 0x80008000
#define CHECK_MV_EQUAL(mv1, mv2) (((mv1).y == (mv2).y) && ((mv1).x == (mv2).x))

// The mv limit for fullpel mvs
typedef struct {
    int col_min;
    int col_max;
    int row_min;
    int row_max;
} FullMvLimits;

#pragma pack(push, 1)

typedef union Mv {
    struct {
        int16_t x;
        int16_t y;
    };

    uint32_t as_int; /* facilitates faster equality tests and copies */
} Mv;

#pragma pack(pop)

#if CONFIG_SMVP_IMPROVEMENT
typedef struct single_mv_candidate {
    Mv               mv;
    MvReferenceFrame ref_frame;
} SINGLE_MV_CANDIDATE;
#endif

typedef struct CandidateMv {
    Mv      this_mv;
    Mv      comp_mv;
    int32_t weight;
} CandidateMv;

// Get the number of shell class for a given precision
static INLINE int get_default_num_shell_class(MvSubpelPrecision precision) {
    return (MAX_NUM_SHELL_CLASS - (MV_PRECISION_ONE_EIGHTH_PEL - precision));
}

// Split the number of shell class into two
static INLINE void split_num_shell_class(const int num_mv_class, int* num_mv_class_0, int* num_mv_class_1) {
    *num_mv_class_0 = num_mv_class >> 1;
    *num_mv_class_1 = num_mv_class - *num_mv_class_0;
}

static INLINE void full_pel_lower_mv_precision_one_comp(int* comp_value, MvSubpelPrecision precision, int is_max) {
    if (precision >= MV_PRECISION_ONE_PEL) {
        return;
    }
    // declare shift as unsigned to avoid warnings about shifting by a negative value
    const unsigned int shift = MV_PRECISION_ONE_PEL - precision;
    assert(shift <= (MV_PRECISION_ONE_PEL - MV_PRECISION_8_PEL));
    const int radix = (1 << shift);
    int       value = *comp_value;
    int       mod   = (value % radix);
    if (mod != 0) {
        if (mod < 0) {
            value -= mod;
        } else {
            value += (radix - abs(mod));
        }

        if (is_max) {
            value -= radix;
        }
        // cppcheck-suppress shiftNegative
        *comp_value = clamp(value, GET_MV_RAWPEL(MV_LOW) + radix, GET_MV_RAWPEL(MV_UPP) - radix);
    }
}

static AOM_INLINE Mv get_fullmv_from_mv(const Mv* subpel_mv) {
    const Mv full_mv = {{(int16_t)GET_MV_RAWPEL(subpel_mv->x), (int16_t)GET_MV_RAWPEL(subpel_mv->y)}};
    return full_mv;
}

static AOM_INLINE Mv get_mv_from_fullmv(const Mv* full_mv) {
    const Mv subpel_mv = {{(int16_t)GET_MV_SUBPEL(full_mv->x), (int16_t)GET_MV_SUBPEL(full_mv->y)}};
    return subpel_mv;
}

static INLINE void SV1_clamp_mv(Mv* mv, int32_t min_col, int32_t max_col, int32_t min_row, int32_t max_row) {
    mv->x = clamp(mv->x, min_col, max_col);
    mv->y = clamp(mv->y, min_row, max_row);
}
#ifdef __cplusplus
} // extern "C"
#endif

#endif // AOM_AV1_COMMON_MV_H_
