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
/*clang-format off*/
#ifndef AVM_AV2_ENCODER_PICKCDEF_H_
#define AVM_AV2_ENCODER_PICKCDEF_H_

#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/cdef.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CDEF_FULL_SEARCH,
    CDEF_FAST_SEARCH_LVL1,
    CDEF_FAST_SEARCH_LVL2,
    CDEF_FAST_SEARCH_LVL3,
    CDEF_PICK_FROM_Q,
    CDEF_PICK_METHODS
} CDEF_PICK_METHOD;

typedef struct CdefSearchContext {
    uint64_t (*mse[2])[TOTAL_STRENGTHS];
    uint8_t* skip;
    // Strength indices to search for luma [0] and chroma [1], one bit per index. 0 = search all
    uint16_t cand_mask[2];
} CdefSearchContext;

void av2_cdef_search(const YV12_BUFFER_CONFIG* frame, const YV12_BUFFER_CONFIG* ref, AV2_COMMON* cm, MACROBLOCKD* xd,
                     CDEF_PICK_METHOD pick_method, int rdmult, CdefSearchContext* ctx, int fbc_start, int fbc_end,
                     int fbr_start, int fbr_end);

void av2_cdef_finish(AV2_COMMON* cm, CDEF_PICK_METHOD pick_method, int rdmult, CdefSearchContext* ctx);

#ifdef __cplusplus
} // extern "C"
#endif
#endif // AVM_AV2_ENCODER_PICKCDEF_H_
