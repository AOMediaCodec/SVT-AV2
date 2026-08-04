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

#include "av2/common/av2_common_int.h"
#include "av2/encoder/encoder_utils.h"
#include "av2/encoder/mcomp2.h"
#include "aom_dsp_rtcd.h"

/* clang-format off */

// The RTCD variance_highbd SIMD kernels only accept w == 16 || w == 32, so use the C version.
// cleanup TODO: declare all sizes in RTCD and wire each to the best available intrinsic,
// falling back to C only where none exists (see init_fn_ptr in AV1).
#define SVT_DECL_AVM_VARIANCE_WRAPPER(W, H, BS)                                                \
    static unsigned int svt_avm_variance_##W##x##H(                                            \
        const uint16_t* a, int a_stride, const uint16_t* b, int b_stride, unsigned int* sse) { \
        return svt_aom_variance_highbd_c(a, a_stride, b, b_stride, W, H, sse);                 \
    }

SVT_AVM_BLOCK_SIZE_LIST(SVT_DECL_AVM_VARIANCE_WRAPPER)

#define SVT_DECL_AVM_SAD_WRAPPER(W, H, BS)                                                            \
    static unsigned int svt_avm_sad_##W##x##H(                                                        \
        const uint16_t* a, int a_stride, const uint16_t* b, int b_stride) {                           \
        return sad_16b_kernel((uint16_t*)a, (uint32_t)a_stride, (uint16_t*)b, (uint32_t)b_stride, H, W); \
    }

SVT_AVM_BLOCK_SIZE_LIST(SVT_DECL_AVM_SAD_WRAPPER)

#define SVT_DECL_AVM_SAD4D_WRAPPER(W, H, BS)                                                   \
    static void svt_avm_sad_##W##x##H##x4d(const uint16_t* a, int a_stride,                     \
                                           const uint16_t* const b_array[], int b_stride,       \
                                           unsigned int* sad_array) {                           \
        for (int i = 0; i < 4; ++i) {                                                           \
            sad_array[i] = svt_avm_sad_##W##x##H(a, a_stride, b_array[i], b_stride);             \
        }                                                                                       \
    }

SVT_AVM_BLOCK_SIZE_LIST(SVT_DECL_AVM_SAD4D_WRAPPER)

#define SVT_AVM_VFP_ENTRY(W, H, BS)                       \
    [BS] = {.vf     = svt_avm_variance_##W##x##H,         \
            .sdf    = svt_avm_sad_##W##x##H,              \
            .sdx4df = svt_avm_sad_##W##x##H##x4d},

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

// Function pointer to search site config initialization
// of different search method functions.
typedef void (*av2_init_search_site_config)(search_site_config *cfg,
                                            int enable_high_motion, int stride);

static av2_init_search_site_config
    av2_init_motion_compensation[NUM_DISTINCT_SEARCH_METHODS] = {
      av2_init_dsmotion_compensation, av2_init_motion_compensation_nstep,
      av2_init_motion_compensation_hex, av2_init_motion_compensation_bigdia,
      av2_init_motion_compensation_square
    };

const search_site_config* svt_get_avm_search_sites(search_site_config sites[NUM_DISTINCT_SEARCH_METHODS],
                                                   int* cached_stride, int stride) {
    if (*cached_stride != stride) {
        const int enable_high_motion = 0;
        for (int i = DIAMOND; i < NUM_DISTINCT_SEARCH_METHODS; i++) {
            av2_init_motion_compensation[i](&sites[i], enable_high_motion, stride);
        }
        *cached_stride = stride;
    }
    return sites;
}

/* clang-format on */
