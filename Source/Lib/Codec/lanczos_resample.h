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

// Lanczos resampling, from AVM v1.0.0 (commit 966a7d7cd6) common/lanczos_resample.h: the 2-D plane resampling only.

#ifndef LANCZOS_RESAMPLE_H
#define LANCZOS_RESAMPLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The rational factor p / q (both up to 16) closest to width_scaled / width, or -1 if there is none close enough
void svt_av2_derive_scale_factor(int width_scaled, int width, int* p, int* q);

// Resample a plane by num / denom with Lanczos filters of a_hor and a_ver lobes; subx: horizontally co-sited chroma.
// Return 0 if no filter can be generated (factors above 16)
int svt_av2_resample_plane_2d_lanczos(const uint16_t* const input, int height, int width, int in_stride,
                                      uint16_t* output, int height2, int width2, int out_stride, int subx, int suby,
                                      int bd, int denom, int num, int lanczos_a_hor, int lanczos_a_ver);
int svt_av2_resample_plane_2d_8b_lanczos(const uint8_t* const input, int height, int width, int in_stride,
                                         uint8_t* output, int height2, int width2, int out_stride, int subx, int suby,
                                         int bd, int denom, int num, int lanczos_a_hor, int lanczos_a_ver);

#ifdef __cplusplus
}
#endif

#endif // LANCZOS_RESAMPLE_H
