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

#include <assert.h>

#include "av2/encoder/encoder_utils.h"
#include "aom_dsp_rtcd.h"

/* clang-format off */

#define SVT_DECL_AVM_VARIANCE_WRAPPER(W, H, BS)                                                \
    static unsigned int svt_avm_variance_##W##x##H(                                            \
        const uint16_t* a, int a_stride, const uint16_t* b, int b_stride, unsigned int* sse) { \
        return svt_aom_variance_highbd_c(a, a_stride, b, b_stride, W, H, sse);                 \
    }

SVT_AVM_BLOCK_SIZE_LIST(SVT_DECL_AVM_VARIANCE_WRAPPER)

#define SVT_AVM_VFP_ENTRY(W, H, BS) [BS] = {.vf = svt_avm_variance_##W##x##H},

static const avm_variance_fn_ptr_t svt_avm_vfp_by_bsize[BLOCK_SIZES_ALL] = {SVT_AVM_BLOCK_SIZE_LIST(SVT_AVM_VFP_ENTRY)};

const avm_variance_fn_ptr_t* svt_get_avm_vfp(BLOCK_SIZE bsize) {
    assert(bsize < BLOCK_SIZES_ALL);
    if (bsize >= BLOCK_SIZES_ALL) {
        return NULL;
    }
    assert(svt_avm_vfp_by_bsize[bsize].vf != NULL);
    if (svt_avm_vfp_by_bsize[bsize].vf == NULL) {
        return NULL;
    }
    return &svt_avm_vfp_by_bsize[bsize];
}

/* clang-format on */
