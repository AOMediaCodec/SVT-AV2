/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>
#include "inv_transforms.h"
#include "common_dsp_rtcd.h"

// Coefficient scaling and quantization with AV1 TX are tailored to
// the AV1 TX transforms.  Regardless of the bit-depth of the input,
// the transform stages scale the coefficient values up by a factor of
// 8 (3 bits) over the scale of the pixel values.  Thus, for 8-bit
// input, the coefficients have effectively 11 bits of scale depth
// (8+3), 10-bit input pixels result in 13-bit coefficient depth
// (10+3) and 12-bit pixels yield 15-bit (12+3) coefficient depth.
// All quantizers are built using this invariant of x8, 3-bit scaling,
// thus the Q3 suffix.

// A partial exception to this rule is large transforms; to avoid
// overflow, TX blocks with > 256 pels (>16x16) are scaled only
// 4-times unity (2 bits) over the pixel depth, and TX blocks with
// over 1024 pixels (>32x32) are scaled up only 2x unity (1 bit).
// This descaling is found via av1_tx_get_scale().  Thus, 16x32, 32x16
// and 32x32 transforms actually return Q2 coefficients, and 32x64,
// 64x32 and 64x64 transforms return Q1 coefficients.  However, the
// quantizers are de-scaled down on-the-fly by the same amount
// (av1_tx_get_scale()) during quantization, and as such the
// dequantized/decoded coefficients, even for large TX blocks, are always
// effectively Q3. Meanwhile, quantized/coded coefficients are Q0
// because Qn quantizers are applied to Qn tx coefficients.

// Note that encoder decision making (which uses the quantizer to
// generate several bespoke lamdas for RDO and other heuristics)
// expects quantizers to be larger for higher-bitdepth input.  In
// addition, the minimum allowable quantizer is 4; smaller values will
// underflow to 0 in the actual quantization routines.
//      32,                                              q_index = 0
// Q =  2^((q_index + 127)/24)                           q_index in [1, 24]
//      Q[(q_index - 1) % 24) + 1] * 2^((q_index-1)/24)  q_index in [25, 255]
static const uint16_t ac_qlookup_QTX[25] = {32, 40, 41, 43, 44, 45, 47, 48, 49, 51, 52, 54, 55,
                                            57, 59, 60, 62, 64, 66, 68, 70, 72, 74, 76, 78};

int32_t svt_aom_dc_quant_qtx(int qindex, int delta, int base_dc_delta_q, SvtBitDepth bit_depth) {
    int q_clamped;
    if ((qindex == 0) && (delta + base_dc_delta_q <= 0)) {
        q_clamped = 0;
    } else {
        q_clamped = clamp(qindex + base_dc_delta_q + delta,
                          1,
                          bit_depth == SVT_EIGHT_BIT     ? MAXQ_8_BITS
                              : bit_depth == SVT_TEN_BIT ? MAXQ_10_BITS
                                                         : MAXQ);
    }

    if (q_clamped == 0) {
        return (int32_t)ac_qlookup_QTX[q_clamped];
    }

    int qindex_offset = MAXQ_OFFSET * (bit_depth - 8);

    // for 8 bit video, Q is calculated as
    //      32,                                          q_idx = 0
    // Q =  2^((q_idx + 127)/24)                         q_idx in [1, 24]
    //      Q[(q_idx - 1) % 24) + 1] * 2^((q_idx-1)/24)  q_idx in [25, 255]
    if (q_clamped > MAXQ_8_BITS) {
        switch (bit_depth) {
        case SVT_EIGHT_BIT:
            assert(q_clamped <= MAXQ_8_BITS);
        case SVT_TEN_BIT: {
            int32_t Q;
            if ((q_clamped - qindex_offset) < 25) {
                Q = ac_qlookup_QTX[q_clamped - qindex_offset];
            } else {
                Q = ac_qlookup_QTX[(q_clamped - qindex_offset - 1) % 24 + 1] << ((q_clamped - qindex_offset - 1) / 24);
            }
            return 4 * Q;
        }
        case SVT_TWELVE_BIT: {
            int32_t Q;
            if ((q_clamped - qindex_offset) < 25) {
                Q = ac_qlookup_QTX[q_clamped - qindex_offset];
            } else {
                Q = ac_qlookup_QTX[(q_clamped - qindex_offset - 1) % 24 + 1] << ((q_clamped - qindex_offset - 1) / 24);
            }
            return 16 * Q;
        }
        default:
            assert(0 && "bit_depth should be SVT_EIGHT_BIT, SVT_TEN_BIT or SVT_TWELVE_BIT");
            return -1;
        }
    } else {
        int32_t Q;
        if (q_clamped < 25) {
            Q = ac_qlookup_QTX[q_clamped];
        } else {
            Q = ac_qlookup_QTX[((q_clamped - 1) % 24) + 1] << ((q_clamped - 1) / 24);
        }
        return Q;
    }
}

int32_t svt_aom_ac_quant_qtx(int qindex, int delta, SvtBitDepth bit_depth) {
    int q_clamped;
    if ((qindex == 0) && (delta <= 0)) {
        q_clamped = 0;
    } else {
        q_clamped = clamp(qindex + delta,
                          1,
                          bit_depth == SVT_EIGHT_BIT     ? MAXQ_8_BITS
                              : bit_depth == SVT_TEN_BIT ? MAXQ_10_BITS
                                                         : MAXQ);
    }

    if (q_clamped == 0) {
        return (int32_t)ac_qlookup_QTX[q_clamped];
    }

    int qindex_offset = MAXQ_OFFSET * (bit_depth - 8);

    // for 8 bit video, Q is calculated as
    //      32,                                          q_idx = 0
    // Q =  2^((q_idx + 127)/24)                         q_idx in [1, 24]
    //      Q[(q_idx - 1) % 24) + 1] * 2^((q_idx-1)/24)  q_idx in [25, 255]
    if (q_clamped > MAXQ_8_BITS) {
        switch (bit_depth) {
        case SVT_EIGHT_BIT:
            assert(q_clamped <= MAXQ_8_BITS);
        case SVT_TEN_BIT: {
            int32_t Q;
            if ((q_clamped - qindex_offset) < 25) {
                Q = ac_qlookup_QTX[q_clamped - qindex_offset];
            } else {
                Q = ac_qlookup_QTX[(q_clamped - qindex_offset - 1) % 24 + 1] << ((q_clamped - qindex_offset - 1) / 24);
            }
            return 4 * Q;
        }
        case SVT_TWELVE_BIT: {
            int32_t Q;
            if ((q_clamped - qindex_offset) < 25) {
                Q = ac_qlookup_QTX[q_clamped - qindex_offset];
            } else {
                Q = ac_qlookup_QTX[(q_clamped - qindex_offset - 1) % 24 + 1] << ((q_clamped - qindex_offset - 1) / 24);
            }
            return 16 * Q;
        }
        default:
            assert(0 && "bit_depth should be SVT_EIGHT_BIT, SVT_TEN_BIT or SVT_TWELVE_BIT");
            return -1;
        }
    } else {
        int32_t Q;
        if (q_clamped < 25) {
            Q = ac_qlookup_QTX[q_clamped];
        } else {
            Q = ac_qlookup_QTX[((q_clamped - 1) % 24) + 1] << ((q_clamped - 1) / 24);
        }
        return Q;
    }
}

int32_t svt_aom_get_qzbin_factor(int32_t q, int base_y_dc_delta_q, SvtBitDepth bit_depth) {
    const int32_t quant = svt_aom_dc_quant_qtx(q, 0, base_y_dc_delta_q, bit_depth);
    switch (bit_depth) {
    case SVT_EIGHT_BIT:
        return q == 0 ? 64 : (quant < (148 << QUANT_TABLE_BITS) ? 84 : 80);
    case SVT_TEN_BIT:
        return q == 0 ? 64 : (quant < (592 << QUANT_TABLE_BITS) ? 84 : 80);
    case SVT_TWELVE_BIT:
        return q == 0 ? 64 : (quant < (2368 << QUANT_TABLE_BITS) ? 84 : 80);
    default:
        assert(0 && "bit_depth should be SVT_EIGHT_BIT, SVT_TEN_BIT or SVT_TWELVE_BIT");
        return -1;
    }
}
void svt_aom_invert_quant(int32_t* quant, int32_t* shift, int32_t d) {
    uint32_t t;
    int      l;
    t = d;
    for (l = 0; t > 1; l++) {
        t >>= 1;
    }
    const int lcap = AOMMIN(l, 15);
    const int m    = (int)(1 + (1U << (16 + lcap)) / (d >> (l - lcap)));
    *quant         = (int32_t)(m - (1 << 16));
    *shift         = 1 << (16 - l + QUANT_TABLE_BITS);
}
