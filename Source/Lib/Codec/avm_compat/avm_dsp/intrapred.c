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

/*
 * SVT2 AVM-compat intrapred.c
 *
 * Ported from avm-a/avm_dsp/intrapred.c.
 * Active code:  highbd DC predictors (128 / left / top / full) for
 *               TX_16X16 (chroma) and TX_32X32 (luma) only.
 * Everything else is omitted or guarded by #if 0.
 */

#include <stddef.h>
#include <stdint.h>

#include "../config/avm_config.h"
#include "avm_dsp_common.h"   /* avm_memset16, INLINE */

/* -------------------------------------------------------------------------
 * Highbd DC helper predictors (static inline — never generate object code
 * for unused sizes because they are only referenced via the macro below).
 * ----------------------------------------------------------------------- */

static INLINE void highbd_dc_128_predictor(uint16_t *dst, ptrdiff_t stride,
                                           int bw, int bh,
                                           const uint16_t *above,
                                           const uint16_t *left, int bd) {
    int r;
    (void)above;
    (void)left;
    for (r = 0; r < bh; r++) {
        avm_memset16(dst, 128 << (bd - 8), (size_t)bw);
        dst += stride;
    }
}

static INLINE void highbd_dc_left_predictor(uint16_t *dst, ptrdiff_t stride,
                                            int bw, int bh,
                                            const uint16_t *above,
                                            const uint16_t *left, int bd) {
    int i, r, expected_dc, sum = 0;
    (void)above;
    (void)bd;
    for (i = 0; i < bh; i++) sum += left[i];
    expected_dc = (sum + (bh >> 1)) / bh;
    for (r = 0; r < bh; r++) {
        avm_memset16(dst, expected_dc, (size_t)bw);
        dst += stride;
    }
}

static INLINE void highbd_dc_top_predictor(uint16_t *dst, ptrdiff_t stride,
                                           int bw, int bh,
                                           const uint16_t *above,
                                           const uint16_t *left, int bd) {
    int i, r, expected_dc, sum = 0;
    (void)left;
    (void)bd;
    for (i = 0; i < bw; i++) sum += above[i];
    expected_dc = (sum + (bw >> 1)) / bw;
    for (r = 0; r < bh; r++) {
        avm_memset16(dst, expected_dc, (size_t)bw);
        dst += stride;
    }
}

static INLINE void highbd_dc_predictor(uint16_t *dst, ptrdiff_t stride,
                                       int bw, int bh,
                                       const uint16_t *above,
                                       const uint16_t *left, int bd) {
    int i, r, expected_dc, sum = 0;
    const int count = bw + bh;
    (void)bd;
    for (i = 0; i < bw; i++) sum += above[i];
    for (i = 0; i < bh; i++) sum += left[i];
    expected_dc = (sum + (count >> 1)) / count;
    for (r = 0; r < bh; r++) {
        avm_memset16(dst, expected_dc, (size_t)bw);
        dst += stride;
    }
}

/* -------------------------------------------------------------------------
 * Macro: expand one (type, width, height) combination into a named C
 * function — identical to AVM's intra_pred_highbd_sized.
 * ----------------------------------------------------------------------- */
#define intra_pred_highbd_sized(type, width, height)                           \
    void svt_avm_highbd_##type##_predictor_##width##x##height##_c(                 \
        uint16_t *dst, ptrdiff_t stride,                                       \
        const uint16_t *above, const uint16_t *left, int bd) {                 \
        highbd_##type##_predictor(dst, stride, width, height, above, left, bd); \
    }

/* -------------------------------------------------------------------------
 * Active instantiations: only the sizes used in this port.
 *   TX_16X16 → chroma
 *   TX_32X32 → luma
 *   TX_64X64 → luma large block
 * ----------------------------------------------------------------------- */

/* has_left=0, has_top=0: fill with 128<<(bd-8) */
intra_pred_highbd_sized(dc_128, 16, 16)
intra_pred_highbd_sized(dc_128, 32, 32)
intra_pred_highbd_sized(dc_128, 64, 64)

/* has_left=1, has_top=0: average left column */
intra_pred_highbd_sized(dc_left, 16, 16)
intra_pred_highbd_sized(dc_left, 32, 32)
intra_pred_highbd_sized(dc_left, 64, 64)

/* has_left=0, has_top=1: average above row */
intra_pred_highbd_sized(dc_top, 16, 16)
intra_pred_highbd_sized(dc_top, 32, 32)
intra_pred_highbd_sized(dc_top, 64, 64)

/* has_left=1, has_top=1: average both */
intra_pred_highbd_sized(dc, 16, 16)
intra_pred_highbd_sized(dc, 32, 32)
intra_pred_highbd_sized(dc, 64, 64)

#undef intra_pred_highbd_sized

/* =========================================================================
 * Everything below this line is intentionally omitted (not #if 0, simply
 * not ported).  Inactive code lives only in the reference AVM source at
 * avm-a/avm_dsp/intrapred.c.
 * ========================================================================= */
