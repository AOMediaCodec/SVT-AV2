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

#ifndef AVM_AV2_ENCODER_ENCODER_UTILS_H_
#define AVM_AV2_ENCODER_ENCODER_UTILS_H_

#include "av2/common/enums.h"
#include "avm_dsp/variance.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clang-format off */

// Fills the per-bit-depth variance tables that svt_get_avm_vfp() hands out; wraps avm's
// highbd_set_var_fns(). Must run after svt_aom_setup_rtcd_internal() has resolved the
// avm_highbd_*_variance* pointers it copies, and is called from there.
void svt_aom_set_avm_var_fns(void);

// Returns the variance functions for `bsize` at the coded precision `bit_depth` (AVM_BITS_8 or
// AVM_BITS_10), or NULL if either argument is out of range or the entry is not populated. Stands in
// for avm's cpi->fn_ptr[]: the 10-bit entries normalize their SAD/SSE back to the 8-bit scale, so
// distortions are comparable across bit depths.
const avm_variance_fn_ptr_t* svt_get_avm_vfp(BLOCK_SIZE bsize, avm_bit_depth_t bit_depth);

// The 8-bit twin of svt_get_avm_vfp(): the same kernels on 8-bit samples (the 8-bit scale), or NULL if `bsize`
// is out of range or the entry is not populated. Filled by svt_aom_set_avm_var_fns() too.
const avm_variance_fn_ptr_lbd_t* svt_get_avm_vfp_lbd(BLOCK_SIZE bsize);

/* clang-format on */

#ifdef __cplusplus
}
#endif

#endif // AVM_AV2_ENCODER_ENCODER_UTILS_H_
