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

#include <stdlib.h>

#include "config/avm_config.h"
#include "config/avm_dsp_rtcd.h"
#include "aom_dsp_rtcd.h" // sad_16b_kernel
#include "avm_dsp/variance.h" // the comp-avg and cwp blends

#include "avm/avm_integer.h"
#include "avm_ports/mem.h"

// #include "avm_dsp/blend.h"

static INLINE unsigned int highbd_sad(const uint16_t* a, int a_stride, const uint16_t* b, int b_stride, int width,
                                      int height) {
    int          y, x;
    unsigned int sad = 0;
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            sad += abs(a[x] - b[x]);
        }

        a += a_stride;
        b += b_stride;
    }
    return sad;
}

static INLINE unsigned int highbd_sad_ds(const uint16_t* a, int a_stride, const uint16_t* b, int b_stride, int width,
                                         int height) {
    int          y, x;
    unsigned int sad = 0;
    for (y = 0; y < height; y += 2) {
        for (x = 0; x < width; x++) {
            sad += abs(a[x] - b[x]);
        }

        a += a_stride << 1;
        b += b_stride << 1;
    }
    return sad;
}

// 8-bit version of highbd_sad_ds() (every other row), for the refinemv search sizes
unsigned int avm_sad_ds_lbd_c(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width, int height) {
    int          y, x;
    unsigned int sad = 0;
    for (y = 0; y < height; y += 2) {
        for (x = 0; x < width; x++) {
            sad += abs(a[x] - b[x]);
        }

        a += a_stride << 1;
        b += b_stride << 1;
    }
    return sad;
}

void avm_refinemv_sad24_lbd_c(const uint8_t* ref0, const uint8_t* ref1, int stride, int width, int height,
                              uint32_t* sad) {
    int idx = 0;
    for (int r = -2; r <= 2; r++) {
        for (int c = -2; c <= 2; c++) {
            if (!r && !c) {
                continue;
            }
            sad[idx++] = avm_sad_ds_lbd_c(
                ref0 + (2 + r) * stride + 2 + c, stride, ref1 + (2 - r) * stride + 2 - c, stride, width, height);
        }
    }
}

void avm_refinemv_sad24_highbd_c(const uint16_t* ref0, const uint16_t* ref1, int stride, int width, int height,
                                 uint32_t* sad) {
    int idx = 0;
    for (int r = -2; r <= 2; r++) {
        for (int c = -2; c <= 2; c++) {
            if (!r && !c) {
                continue;
            }
            sad[idx++] = highbd_sad_ds(
                ref0 + (2 + r) * stride + 2 + c, stride, ref1 + (2 - r) * stride + 2 - c, stride, width, height);
        }
    }
}

#define highbd_sadMxN(m, n)                                                         \
    unsigned int avm_highbd_sad##m##x##n##_c(                                       \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride) { \
        return highbd_sad(src, src_stride, ref, ref_stride, m, n);                  \
    }

/* Same generated function as highbd_sadMxN, but reaching SVT's sad_16b_kernel instead of the scalar
 * loop above. sad_16b_kernel is rtcd-dispatched across SSE2/AVX2/AVX512/Neon/SVE, so these stay the
 * leaf despite the _c suffix - avm_dsp_rtcd.h aliases the dispatched name straight to _c. The two
 * bodies agree bit for bit, both being a plain sum of absolute differences.
 *
 * Used only for the block sizes the AV2 variance table indexes. The TIP/OPFL sizes below (12x12,
 * 20x20 and friends) keep AVM's scalar body: they already have their own dispatched AVX2 kernels,
 * and sad_16b_kernel's width decomposition is only exercised for powers of two.
 *
 * AVM's own per-size SAD kernels are vendored but parked - see ASM_SSE2/avm_highbd_sad_sse2.asm and
 * ASM_AVX2/avm_sad_highbd_avx2.c. They are not used because AVM has no Neon SAD at all, so adopting
 * them would cost SVT its AArch64 SIMD; unparking them and adding rtcd entries is all that is needed
 * to switch. */
#define highbd_sadMxN_svt_kernel(m, n)                                                                           \
    unsigned int avm_highbd_sad##m##x##n##_c(                                                                    \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride) {                              \
        return sad_16b_kernel((uint16_t*)src, (uint32_t)src_stride, (uint16_t*)ref, (uint32_t)ref_stride, n, m); \
    }

/* AVM's highbd_avg_skip_sadMxN (avm_dsp/sad4d.c). Three changes: the skip arm is parked, as with
 * highbd_sadMxNx4D, since SVT's variance vtable has no sdsx4df; the SAD leaf calls the dispatched
 * avm_highbd_sad<W>x<H> rather than AVM's scalar highbd_sadb, for the same reason
 * highbd_sadMxN_svt_kernel does; and the blend helpers are the _c ones, SVT having no rtcd entry
 * for avm_highbd_comp_avg_pred or avm_highbd_cwp. The generated names drop AVM's _c suffix,
 * there being no dispatched alias to stand in front of them. */
#define highbd_avg_sadMxN(m, n)                                                                                  \
    unsigned int avm_highbd_sad##m##x##n##_avg(                                                                  \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, const uint16_t* second_pred) { \
        uint16_t comp_pred[m * n];                                                                               \
        avm_highbd_comp_avg_pred_c(comp_pred, second_pred, m, n, ref, ref_stride);                               \
        return avm_highbd_sad##m##x##n(src, src_stride, comp_pred, m);                                           \
    }                                                                                                            \
    unsigned int avm_highbd_cwp_sad##m##x##n##_avg(const uint16_t*          src,                                 \
                                                   int                      src_stride,                          \
                                                   const uint16_t*          ref,                                 \
                                                   int                      ref_stride,                          \
                                                   const uint16_t*          second_pred,                         \
                                                   const struct cwp_params* cwp_param) {                         \
        uint16_t comp_pred[m * n];                                                                               \
        avm_highbd_cwp_c(comp_pred, second_pred, m, n, ref, ref_stride, cwp_param);                              \
        return avm_highbd_sad##m##x##n(src, src_stride, comp_pred, m);                                           \
    }

/* AVM's highbd_sadMxNx4D (avm_dsp/sad4d.c), verbatim apart from the parked skip arm: SVT's variance
 * vtable has no sdsx4df (avm_dsp/variance.h), so avm_highbd_sad_skip_<W>x<H>x4d has no consumer.
 * One further change: the body calls the dispatched avm_highbd_sad<W>x<H> rather than AVM's _c, so
 * that the sizes TIP already dispatches (8x8, 8x16, 16x8, 16x16) keep their SIMD here too. */
#define highbd_sadMxNx4D(m, n)                                                                                         \
    void avm_highbd_sad##m##x##n##x4d_c(                                                                               \
        const uint16_t* src, int src_stride, const uint16_t* const ref_array[], int ref_stride, uint32_t* sad_array) { \
        int i;                                                                                                         \
        for (i = 0; i < 4; ++i) {                                                                                      \
            sad_array[i] = avm_highbd_sad##m##x##n##_c(src, src_stride, ref_array[i], ref_stride);                     \
        }                                                                                                              \
    }
#if 0 // parked: AVM's skip arm of highbd_sadMxNx4D; SVT's vtable has no sdsx4df
  void avm_highbd_sad_skip_##m##x##n##x4d_c(                                  \
      const uint16_t *src, int src_stride, const uint16_t *const ref_array[], \
      int ref_stride, uint32_t *sad_array) {                                  \
    int i;                                                                    \
    for (i = 0; i < 4; ++i) {                                                 \
      sad_array[i] = 2 * highbd_sad(src, 2 * src_stride, ref_array[i],        \
                                    2 * ref_stride, (m), (n / 2));            \
    }                                                                         \
  }
#endif

highbd_avg_sadMxN(64, 16);
highbd_avg_sadMxN(16, 64);
highbd_avg_sadMxN(32, 8);
highbd_avg_sadMxN(8, 32);
highbd_avg_sadMxN(16, 4);
highbd_avg_sadMxN(4, 16);
highbd_avg_sadMxN(32, 16);
highbd_avg_sadMxN(16, 32);
highbd_avg_sadMxN(64, 32);
highbd_avg_sadMxN(32, 64);
highbd_avg_sadMxN(32, 32);
highbd_avg_sadMxN(64, 64);
highbd_avg_sadMxN(16, 16);
highbd_avg_sadMxN(16, 8);
highbd_avg_sadMxN(8, 16);
highbd_avg_sadMxN(8, 8);
highbd_avg_sadMxN(8, 4);
highbd_avg_sadMxN(4, 8);
highbd_avg_sadMxN(4, 4);
highbd_avg_sadMxN(128, 128);
highbd_avg_sadMxN(128, 64);
highbd_avg_sadMxN(64, 128);
highbd_avg_sadMxN(64, 8);
highbd_avg_sadMxN(8, 64);
highbd_avg_sadMxN(32, 4);
highbd_avg_sadMxN(4, 32);
highbd_avg_sadMxN(128, 256);
highbd_avg_sadMxN(256, 128);
highbd_avg_sadMxN(256, 256);

#define highbd_sadMxN_ds(m, n)                                                      \
    unsigned int avm_highbd_sad##m##x##n##_ds_c(                                    \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride) { \
        return highbd_sad_ds(src, src_stride, ref, ref_stride, m, n);               \
    }

highbd_sadMxN_ds(16, 16);
highbd_sadMxN_ds(16, 8);
highbd_sadMxN_ds(8, 8);
highbd_sadMxN_ds(8, 16);
highbd_sadMxN_ds(12, 20);
highbd_sadMxN_ds(20, 12);
highbd_sadMxN_ds(12, 12);
highbd_sadMxN_ds(20, 20);

// 256X256
// highbd_sadMxN(256, 256);

// 256X128
// highbd_sadMxN(256, 128);

// 128X256
// highbd_sadMxN(128, 256);

// 128x128
// highbd_sadMxN(128, 128);

// 128x64
// highbd_sadMxN(128, 64);

// 64x128
// highbd_sadMxN(64, 128);

// 64x64
// highbd_sadMxN(64, 64);

// 64x32
// highbd_sadMxN(64, 32);

// 32x64
// highbd_sadMxN(32, 64);

// 32x32
// highbd_sadMxN(32, 32);

// 32x16
// highbd_sadMxN(32, 16);

// 16x32
// highbd_sadMxN(16, 32);

// 16x16
highbd_sadMxN(16, 16);

// 16x8
highbd_sadMxN(16, 8);

// 8x16
highbd_sadMxN(8, 16);

// 8x8
highbd_sadMxN(8, 8);

// 8x4
// highbd_sadMxN(8, 4);

// 4x8
// highbd_sadMxN(4, 8);

// 4x4
// highbd_sadMxN(4, 4);

highbd_sadMxN(12, 12);
highbd_sadMxN(12, 20);
highbd_sadMxN(20, 12);
highbd_sadMxN(20, 20);

// highbd_sadMxN(4, 16);
// highbd_sadMxN(16, 4);
// highbd_sadMxN(8, 32);
// highbd_sadMxN(32, 8);
// highbd_sadMxN(16, 64);
// highbd_sadMxN(64, 16);

// highbd_sadMxN(4, 32);
// highbd_sadMxN(32, 4);
// highbd_sadMxN(8, 64);
// highbd_sadMxN(64, 8);
// highbd_sadMxN(4, 64);
// highbd_sadMxN(64, 4);

/* The block sizes the AV2 variance table indexes, on SVT's dispatched SAD kernel. 8x8, 8x16,
 * 16x8 and 16x16 are absent: TIP already dispatches those through av2_rtcd.h onto AVM's own
 * kernels, so they stay on AVM's scalar body above. */
highbd_sadMxN_svt_kernel(4, 4);
highbd_sadMxN_svt_kernel(4, 8);
highbd_sadMxN_svt_kernel(4, 16);
highbd_sadMxN_svt_kernel(4, 32);
highbd_sadMxN_svt_kernel(8, 4);
highbd_sadMxN_svt_kernel(8, 32);
highbd_sadMxN_svt_kernel(8, 64);
highbd_sadMxN_svt_kernel(16, 4);
highbd_sadMxN_svt_kernel(16, 32);
highbd_sadMxN_svt_kernel(16, 64);
highbd_sadMxN_svt_kernel(32, 4);
highbd_sadMxN_svt_kernel(32, 8);
highbd_sadMxN_svt_kernel(32, 16);
highbd_sadMxN_svt_kernel(32, 32);
highbd_sadMxN_svt_kernel(32, 64);
highbd_sadMxN_svt_kernel(64, 8);
highbd_sadMxN_svt_kernel(64, 16);
highbd_sadMxN_svt_kernel(64, 32);
highbd_sadMxN_svt_kernel(64, 64);
highbd_sadMxN_svt_kernel(64, 128);
highbd_sadMxN_svt_kernel(128, 64);
highbd_sadMxN_svt_kernel(128, 128);
highbd_sadMxN_svt_kernel(128, 256);
highbd_sadMxN_svt_kernel(256, 128);
highbd_sadMxN_svt_kernel(256, 256);

/* 4d for every size the AV2 variance table indexes. AVM instantiates these in avm_dsp/sad4d.c; they
 * live here because the macro body calls avm_highbd_sad<W>x<H>_c, defined just above. */
highbd_sadMxNx4D(4, 4);
highbd_sadMxNx4D(4, 8);
highbd_sadMxNx4D(4, 16);
highbd_sadMxNx4D(4, 32);
highbd_sadMxNx4D(8, 4);
highbd_sadMxNx4D(8, 8);
highbd_sadMxNx4D(8, 16);
highbd_sadMxNx4D(8, 32);
highbd_sadMxNx4D(8, 64);
highbd_sadMxNx4D(16, 4);
highbd_sadMxNx4D(16, 8);
highbd_sadMxNx4D(16, 16);
highbd_sadMxNx4D(16, 32);
highbd_sadMxNx4D(16, 64);
highbd_sadMxNx4D(32, 4);
highbd_sadMxNx4D(32, 8);
highbd_sadMxNx4D(32, 16);
highbd_sadMxNx4D(32, 32);
highbd_sadMxNx4D(32, 64);
highbd_sadMxNx4D(64, 8);
highbd_sadMxNx4D(64, 16);
highbd_sadMxNx4D(64, 32);
highbd_sadMxNx4D(64, 64);
highbd_sadMxNx4D(64, 128);
highbd_sadMxNx4D(128, 64);
highbd_sadMxNx4D(128, 128);
highbd_sadMxNx4D(128, 256);
highbd_sadMxNx4D(256, 128);
highbd_sadMxNx4D(256, 256);
