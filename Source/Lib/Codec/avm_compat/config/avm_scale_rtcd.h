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

#ifndef AVM_CONFIG_AVM_SCALE_RTCD_H_
#define AVM_CONFIG_AVM_SCALE_RTCD_H_

#include "avm_compat/avm_scale/yv12config.h"

#ifdef __cplusplus
extern "C" {
#endif

// YV12 per-plane copies. Only the C implementations exist for now <TO ADD SIMD>
void avm_yv12_copy_y_c(const YV12_BUFFER_CONFIG* src_ybc, YV12_BUFFER_CONFIG* dst_ybc);
#define avm_yv12_copy_y avm_yv12_copy_y_c
void avm_yv12_copy_u_c(const YV12_BUFFER_CONFIG* src_bc, YV12_BUFFER_CONFIG* dst_bc);
#define avm_yv12_copy_u avm_yv12_copy_u_c
void avm_yv12_copy_v_c(const YV12_BUFFER_CONFIG* src_bc, YV12_BUFFER_CONFIG* dst_bc);
#define avm_yv12_copy_v avm_yv12_copy_v_c

// Partial co-located plane copy. C only for now <TO ADD SIMD>.
void avm_yv12_partial_coloc_copy_y_c(const YV12_BUFFER_CONFIG* src_ybc, YV12_BUFFER_CONFIG* dst_ybc, int hstart,
                                     int hend, int vstart, int vend);
#define avm_yv12_partial_coloc_copy_y avm_yv12_partial_coloc_copy_y_c
void avm_yv12_partial_coloc_copy_u_c(const YV12_BUFFER_CONFIG* src_bc, YV12_BUFFER_CONFIG* dst_bc, int hstart, int hend,
                                     int vstart, int vend);
#define avm_yv12_partial_coloc_copy_u avm_yv12_partial_coloc_copy_u_c
void avm_yv12_partial_coloc_copy_v_c(const YV12_BUFFER_CONFIG* src_bc, YV12_BUFFER_CONFIG* dst_bc, int hstart, int hend,
                                     int vstart, int vend);
#define avm_yv12_partial_coloc_copy_v avm_yv12_partial_coloc_copy_v_c

void avm_extend_frame_borders_c(YV12_BUFFER_CONFIG* ybf, const int num_planes, bool decoding);
#define avm_extend_frame_borders avm_extend_frame_borders_c

#ifdef __cplusplus
}
#endif

#endif // AVM_CONFIG_AVM_SCALE_RTCD_H_
