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

#include <arm_neon.h>

#include "av2_hybrid_fwd_txfm_neon.h"
#include "mem_neon.h"
#include "transpose_neon.h"

static INLINE void maybe_scale_maybe_transpose_store_s32_4x4(int32_t* dst, ptrdiff_t stride, int32x4_t r0, int32x4_t r1,
                                                             int32x4_t r2, int32x4_t r3, int scale, bool do_transpose) {
    if (scale) {
        const int32x4_t v_scale = vdupq_n_s32(scale);

        r0 = vqrdmlahq_s32(r0, r0, v_scale);
        r1 = vqrdmlahq_s32(r1, r1, v_scale);
        r2 = vqrdmlahq_s32(r2, r2, v_scale);
        r3 = vqrdmlahq_s32(r3, r3, v_scale);
    }
    if (do_transpose) {
        transpose_elems_inplace_s32_4x4(&r0, &r1, &r2, &r3);
    }
    store_s32_4x4(dst, stride, r0, r1, r2, r3);
}

void fwd_txfm_neon_rdm(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param) {
    assert(txfm_param->bd == 8 || txfm_param->bd == 10);
    const TX_SIZE tx_size = txfm_param->tx_size;
    const int     width   = tx_size_wide[tx_size];
    const int     height  = tx_size_high[tx_size];
    assert(width >= 4 && height >= 4);

    PRIMARY_TX_TYPE tx_type = txfm_param->primary_tx_type;

    if (txfm_param->lossless) {
        assert(tx_type == DCT_DCT);
        av2_highbd_fwht4x4(resi, coeff, diff_stride);
        return;
    }

    int tx_type_row = g_hor_tx_type[tx_type];
    int tx_type_col = g_ver_tx_type[tx_type];

    if (txfm_param->use_ddt) {
        const int use_ddt_row = (width == 4 && REPLACE_ADST4) || (width == 8 && REPLACE_ADST8) ||
            (width == 16 && REPLACE_ADST16);
        if (use_ddt_row && (tx_type_row == DST7 || tx_type_row == DCT8)) {
            tx_type_row = (tx_type_row == DST7) ? DDTX : FDDT;
        }
        const int use_ddt_col = (height == 4 && REPLACE_ADST4) || (height == 8 && REPLACE_ADST8) ||
            (height == 16 && REPLACE_ADST16);
        if (use_ddt_col && (tx_type_col == DST7 || tx_type_col == DCT8)) {
            tx_type_col = (tx_type_col == DST7) ? DDTX : FDDT;
        }
    }

    fwd_txfm_2d_funcs[tx_size](resi, coeff, diff_stride, tx_type_col, tx_type_row);
}
