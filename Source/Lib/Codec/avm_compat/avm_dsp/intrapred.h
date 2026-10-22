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

#ifndef AVM_AVM_DSP_INTRAPRED_H_
#define AVM_AVM_DSP_INTRAPRED_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 8-bit AV2 intra predictors (intrapred.c). Each one computes the same samples as its avm_highbd_ twin at bd = 8.
#define AVM_INTRA_PRED_PROTO(type, width, height)       \
    void avm_##type##_predictor_##width##x##height##_c( \
        uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left);

/* clang-format off */
#define AVM_INTRA_PRED_PROTO_ALL_SIZES(type) \
  AVM_INTRA_PRED_PROTO(type, 4, 4)           \
  AVM_INTRA_PRED_PROTO(type, 8, 8)           \
  AVM_INTRA_PRED_PROTO(type, 16, 16)         \
  AVM_INTRA_PRED_PROTO(type, 32, 32)         \
  AVM_INTRA_PRED_PROTO(type, 64, 64)         \
  AVM_INTRA_PRED_PROTO(type, 4, 8)           \
  AVM_INTRA_PRED_PROTO(type, 8, 4)           \
  AVM_INTRA_PRED_PROTO(type, 8, 16)          \
  AVM_INTRA_PRED_PROTO(type, 16, 8)          \
  AVM_INTRA_PRED_PROTO(type, 16, 32)         \
  AVM_INTRA_PRED_PROTO(type, 32, 16)         \
  AVM_INTRA_PRED_PROTO(type, 32, 64)         \
  AVM_INTRA_PRED_PROTO(type, 64, 32)         \
  AVM_INTRA_PRED_PROTO(type, 4, 16)          \
  AVM_INTRA_PRED_PROTO(type, 16, 4)          \
  AVM_INTRA_PRED_PROTO(type, 8, 32)          \
  AVM_INTRA_PRED_PROTO(type, 32, 8)          \
  AVM_INTRA_PRED_PROTO(type, 16, 64)         \
  AVM_INTRA_PRED_PROTO(type, 64, 16)         \
  AVM_INTRA_PRED_PROTO(type, 4, 32)          \
  AVM_INTRA_PRED_PROTO(type, 32, 4)          \
  AVM_INTRA_PRED_PROTO(type, 8, 64)          \
  AVM_INTRA_PRED_PROTO(type, 64, 8)          \
  AVM_INTRA_PRED_PROTO(type, 4, 64)          \
  AVM_INTRA_PRED_PROTO(type, 64, 4)

AVM_INTRA_PRED_PROTO_ALL_SIZES(v)
AVM_INTRA_PRED_PROTO_ALL_SIZES(h)
AVM_INTRA_PRED_PROTO_ALL_SIZES(paeth)
AVM_INTRA_PRED_PROTO_ALL_SIZES(smooth)
AVM_INTRA_PRED_PROTO_ALL_SIZES(smooth_v)
AVM_INTRA_PRED_PROTO_ALL_SIZES(smooth_h)
AVM_INTRA_PRED_PROTO_ALL_SIZES(dc_128)
AVM_INTRA_PRED_PROTO_ALL_SIZES(dc_left)
AVM_INTRA_PRED_PROTO_ALL_SIZES(dc_top)
AVM_INTRA_PRED_PROTO_ALL_SIZES(dc)
AVM_INTRA_PRED_PROTO_ALL_SIZES(ibp_dc_left)
AVM_INTRA_PRED_PROTO_ALL_SIZES(ibp_dc_top)
AVM_INTRA_PRED_PROTO_ALL_SIZES(ibp_dc)
/* clang-format on */

#undef AVM_INTRA_PRED_PROTO_ALL_SIZES
#undef AVM_INTRA_PRED_PROTO

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AVM_DSP_INTRAPRED_H_
