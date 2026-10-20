/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */
// Non-separable Wiener filter search, NEON kernel: correlation accumulation.

#include <arm_neon.h>

#include "config/av2_rtcd.h"
#include "avm_compat/av2/common/blockd.h"

// Products of two int16 values are exact in double, so each fused
// multiply-add rounds the same way as the separate multiply and add.
void av2_accumulate_wienerns_correlation_neon(double* A_base, double* b_base, const int16_t* buf, int16_t y,
                                              int num_feat) {
    double buf_d[WIENERNS_TAPS_MAX];
    for (int k = 0; k < num_feat; ++k) {
        buf_d[k] = (double)buf[k];
    }

    // Lower triangle of A, two rows at a time: rows k and k + 1 share the
    // loads of buf_d.
    int k = 0;
    for (; k + 2 <= num_feat; k += 2) {
        double*           row0 = A_base + k * num_feat;
        double*           row1 = row0 + num_feat;
        const float64x2_t b0   = vdupq_n_f64(buf_d[k]);
        const float64x2_t b1   = vdupq_n_f64(buf_d[k + 1]);
        for (int l = 0; l < k; l += 2) {
            const float64x2_t bl = vld1q_f64(buf_d + l);
            vst1q_f64(row0 + l, vfmaq_f64(vld1q_f64(row0 + l), bl, b0));
            vst1q_f64(row1 + l, vfmaq_f64(vld1q_f64(row1 + l), bl, b1));
        }
        // Row k ends at column k, row k + 1 at column k + 1.
        row0[k] += buf_d[k] * buf_d[k];
        vst1q_f64(row1 + k, vfmaq_f64(vld1q_f64(row1 + k), vld1q_f64(buf_d + k), b1));
    }
    if (k < num_feat) {
        double*           row0 = A_base + k * num_feat;
        const float64x2_t b0   = vdupq_n_f64(buf_d[k]);
        for (int l = 0; l < k; l += 2) {
            vst1q_f64(row0 + l, vfmaq_f64(vld1q_f64(row0 + l), vld1q_f64(buf_d + l), b0));
        }
        row0[k] += buf_d[k] * buf_d[k];
    }

    // b is updated last. In the encoder's statistics buffer b follows A at a
    // 4 KiB-aligned offset, and updating b first measured slower.
    const float64x2_t vy = vdupq_n_f64((double)y);
    for (k = 0; k + 2 <= num_feat; k += 2) {
        vst1q_f64(b_base + k, vfmaq_f64(vld1q_f64(b_base + k), vld1q_f64(buf_d + k), vy));
    }
    if (k < num_feat) {
        b_base[k] += buf_d[k] * (double)y;
    }
}
