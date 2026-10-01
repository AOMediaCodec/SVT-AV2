/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#include "definitions.h"
#include "aom_dsp_rtcd.h"

#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t (*HighVarianceFn)(const uint16_t* src, int32_t src_stride, const uint16_t* ref, int32_t ref_stride,
                                   uint32_t* sse, int32_t* sum);

uint32_t svt_aom_highbd_calc4x4var_sse2(const uint16_t* src, int32_t src_stride, const uint16_t* ref,
                                        int32_t ref_stride, uint32_t* sse, int32_t* sum);

uint32_t svt_aom_highbd_calc8x8var_sse2(const uint16_t* src, int32_t src_stride, const uint16_t* ref,
                                        int32_t ref_stride, uint32_t* sse, int32_t* sum);

uint32_t svt_aom_highbd_calc16x16var_sse2(const uint16_t* src, int32_t src_stride, const uint16_t* ref,
                                          int32_t ref_stride, uint32_t* sse, int32_t* sum);

#ifdef __cplusplus
}
#endif // __cplusplus

static void highbd_10_variance_sse2(const uint16_t* src, int32_t src_stride, const uint16_t* ref, int32_t ref_stride,
                                    int32_t w, int32_t h, uint32_t* sse, int32_t* sum, HighVarianceFn var_fn,
                                    int32_t block_size) {
    int32_t  i, j;
    uint64_t sse_long = 0;
    int32_t  sum_long = 0;

    for (i = 0; i < h; i += block_size) {
        for (j = 0; j < w; j += block_size) {
            uint32_t sse0;
            int32_t  sum0;
            var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j, ref_stride, &sse0, &sum0);
            sse_long += sse0;
            sum_long += sum0;
        }
    }
    *sum = ROUND_POWER_OF_TWO(sum_long, 2);
    *sse = (uint32_t)ROUND_POWER_OF_TWO(sse_long, 4);
}

#define VAR_FN(w, h, block_size, shift)                                                                    \
    uint32_t svt_aom_highbd_10_variance##w##x##h##_sse2(                                                   \
        const uint8_t* src8, int32_t src_stride, const uint8_t* ref8, int32_t ref_stride, uint32_t* sse) { \
        int32_t   sum;                                                                                     \
        int64_t   var;                                                                                     \
        uint16_t* src = CONVERT_TO_SHORTPTR(src8);                                                         \
        uint16_t* ref = CONVERT_TO_SHORTPTR(ref8);                                                         \
        highbd_10_variance_sse2(src,                                                                       \
                                src_stride,                                                                \
                                ref,                                                                       \
                                ref_stride,                                                                \
                                w,                                                                         \
                                h,                                                                         \
                                sse,                                                                       \
                                &sum,                                                                      \
                                svt_aom_highbd_calc##block_size##x##block_size##var_sse2,                  \
                                block_size);                                                               \
        var = (int64_t)(*sse) - (((int64_t)sum * sum) >> shift);                                           \
        return (var >= 0) ? (uint32_t)var : 0;                                                             \
    }

VAR_FN(128, 128, 16, 14);
VAR_FN(128, 64, 16, 13);
VAR_FN(64, 128, 16, 13);
VAR_FN(64, 64, 16, 12);
VAR_FN(64, 32, 16, 11);
VAR_FN(32, 64, 16, 11);
VAR_FN(32, 32, 16, 10);
VAR_FN(32, 16, 16, 9);
VAR_FN(16, 32, 16, 9);
VAR_FN(16, 16, 16, 8);
VAR_FN(16, 8, 8, 7);
VAR_FN(8, 16, 8, 7);
VAR_FN(8, 8, 8, 6);
VAR_FN(16, 4, 4, 6);
VAR_FN(8, 32, 8, 8);
VAR_FN(32, 8, 8, 8);
VAR_FN(16, 64, 16, 10);
VAR_FN(64, 16, 16, 10);
VAR_FN(32, 4, 4, 7);
VAR_FN(8, 64, 8, 9);
VAR_FN(64, 8, 8, 9);

#undef VAR_FN

/* avm's per-size variance set (avm_dsp/x86/highbd_variance_sse2.c's VAR_FN). Same kernels as the
 * svt_aom_highbd_10_variance* set above; the differences are avm's uint16_t* signature, the extra
 * 8-bit flavour, and full coverage of the AV2 block sizes.
 *
 * BLOCK_SIZE selects the tile kernel and must divide both W and H: every size here has
 * min(W, H) in {4, 8, 16, ...}, so min(16, min(W, H)) always works.
 *
 * avm normalizes sum*sum with `>> shift` where shift is a hand-written log2(W*H) per row; this uses
 * `/ (W * H)` like the C reference instead. The two are identical because sum*sum is never negative,
 * and dropping the column means a mistyped shift cannot silently skew one block size. */
static void highbd_8_variance_sse2(const uint16_t* src, int32_t src_stride, const uint16_t* ref, int32_t ref_stride,
                                   int32_t w, int32_t h, uint32_t* sse, int32_t* sum, HighVarianceFn var_fn,
                                   int32_t block_size) {
    *sse = 0;
    *sum = 0;

    for (int32_t i = 0; i < h; i += block_size) {
        for (int32_t j = 0; j < w; j += block_size) {
            uint32_t sse0;
            int32_t  sum0;
            var_fn(src + src_stride * i + j, src_stride, ref + ref_stride * i + j, ref_stride, &sse0, &sum0);
            *sse += sse0;
            *sum += sum0;
        }
    }
}

#define AVM_VAR_FN(w, h, block_size)                                                               \
    uint32_t avm_highbd_8_variance##w##x##h##_sse2(                                                \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int32_t sum;                                                                               \
        highbd_8_variance_sse2(src,                                                                \
                               src_stride,                                                         \
                               ref,                                                                \
                               ref_stride,                                                         \
                               w,                                                                  \
                               h,                                                                  \
                               sse,                                                                \
                               &sum,                                                               \
                               svt_aom_highbd_calc##block_size##x##block_size##var_sse2,           \
                               block_size);                                                        \
        return *sse - (uint32_t)(((int64_t)sum * sum) / (w * h));                                  \
    }                                                                                              \
                                                                                                   \
    uint32_t avm_highbd_10_variance##w##x##h##_sse2(                                               \
        const uint16_t* src, int src_stride, const uint16_t* ref, int ref_stride, uint32_t* sse) { \
        int32_t sum;                                                                               \
        int64_t var;                                                                               \
        highbd_10_variance_sse2(src,                                                               \
                                src_stride,                                                        \
                                ref,                                                               \
                                ref_stride,                                                        \
                                w,                                                                 \
                                h,                                                                 \
                                sse,                                                               \
                                &sum,                                                              \
                                svt_aom_highbd_calc##block_size##x##block_size##var_sse2,          \
                                block_size);                                                       \
        var = (int64_t)(*sse) - (((int64_t)sum * sum) / (w * h));                                  \
        return (var >= 0) ? (uint32_t)var : 0;                                                     \
    }

AVM_VAR_FN(4, 4, 4)
AVM_VAR_FN(4, 8, 4)
AVM_VAR_FN(8, 4, 4)
AVM_VAR_FN(8, 8, 8)
AVM_VAR_FN(8, 16, 8)
AVM_VAR_FN(16, 8, 8)
AVM_VAR_FN(16, 16, 16)
AVM_VAR_FN(16, 32, 16)
AVM_VAR_FN(32, 16, 16)
AVM_VAR_FN(32, 32, 16)
AVM_VAR_FN(32, 64, 16)
AVM_VAR_FN(64, 32, 16)
AVM_VAR_FN(64, 64, 16)
AVM_VAR_FN(64, 128, 16)
AVM_VAR_FN(128, 64, 16)
AVM_VAR_FN(128, 128, 16)
AVM_VAR_FN(128, 256, 16)
AVM_VAR_FN(256, 128, 16)
AVM_VAR_FN(256, 256, 16)
AVM_VAR_FN(4, 16, 4)
AVM_VAR_FN(16, 4, 4)
AVM_VAR_FN(8, 32, 8)
AVM_VAR_FN(32, 8, 8)
AVM_VAR_FN(16, 64, 16)
AVM_VAR_FN(64, 16, 16)
AVM_VAR_FN(4, 32, 4)
AVM_VAR_FN(32, 4, 4)
AVM_VAR_FN(8, 64, 8)
AVM_VAR_FN(64, 8, 8)

#undef AVM_VAR_FN

uint32_t svt_aom_highbd_mse16x16_sse2(const uint8_t* src8, int32_t src_stride, const uint8_t* ref8,
                                      int32_t ref_stride) {
    uint16_t* src = CONVERT_TO_SHORTPTR(src8);
    uint16_t* ref = CONVERT_TO_SHORTPTR(ref8);

    /*TODO: Remove calculate unused sum.*/
    int32_t  sum;
    uint32_t sse;
    svt_aom_highbd_calc16x16var_sse2(src, src_stride, ref, ref_stride, &sse, &sum);

    return sse;
}
