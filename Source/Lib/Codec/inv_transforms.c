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

void svt_av2_round_shift_array_c(int32_t* arr, int32_t size, int32_t bit) {
    int32_t i;
    if (bit == 0) {
        return;
    } else {
        if (bit > 0) {
            for (i = 0; i < size; i++) {
                arr[i] = round_shift(arr[i], bit);
            }
        } else {
            for (i = 0; i < size; i++) {
                arr[i] = arr[i] * (1 << (-bit));
            }
        }
    }
}

// av1_cospi_arr[i][j] = (int32_t)round(cos(M_PI*j/128) * (1<<(cos_bit_min+i)));
const int32_t svt_aom_eb_av1_cospi_arr_data[7][64] = {
    {1024, 1024, 1023, 1021, 1019, 1016, 1013, 1009, 1004, 999, 993, 987, 980, 972, 964, 955,
     946,  936,  926,  915,  903,  891,  878,  865,  851,  837, 822, 807, 792, 775, 759, 742,
     724,  706,  688,  669,  650,  630,  610,  590,  569,  548, 526, 505, 483, 460, 438, 415,
     392,  369,  345,  321,  297,  273,  249,  224,  200,  175, 150, 125, 100, 75,  50,  25},
    {2048, 2047, 2046, 2042, 2038, 2033, 2026, 2018, 2009, 1998, 1987, 1974, 1960, 1945, 1928, 1911,
     1892, 1872, 1851, 1829, 1806, 1782, 1757, 1730, 1703, 1674, 1645, 1615, 1583, 1551, 1517, 1483,
     1448, 1412, 1375, 1338, 1299, 1260, 1220, 1179, 1138, 1096, 1053, 1009, 965,  921,  876,  830,
     784,  737,  690,  642,  595,  546,  498,  449,  400,  350,  301,  251,  201,  151,  100,  50},
    {4096, 4095, 4091, 4085, 4076, 4065, 4052, 4036, 4017, 3996, 3973, 3948, 3920, 3889, 3857, 3822,
     3784, 3745, 3703, 3659, 3612, 3564, 3513, 3461, 3406, 3349, 3290, 3229, 3166, 3102, 3035, 2967,
     2896, 2824, 2751, 2675, 2598, 2520, 2440, 2359, 2276, 2191, 2106, 2019, 1931, 1842, 1751, 1660,
     1567, 1474, 1380, 1285, 1189, 1092, 995,  897,  799,  700,  601,  501,  401,  301,  201,  101},
    {8192, 8190, 8182, 8170, 8153, 8130, 8103, 8071, 8035, 7993, 7946, 7895, 7839, 7779, 7713, 7643,
     7568, 7489, 7405, 7317, 7225, 7128, 7027, 6921, 6811, 6698, 6580, 6458, 6333, 6203, 6070, 5933,
     5793, 5649, 5501, 5351, 5197, 5040, 4880, 4717, 4551, 4383, 4212, 4038, 3862, 3683, 3503, 3320,
     3135, 2948, 2760, 2570, 2378, 2185, 1990, 1795, 1598, 1401, 1202, 1003, 803,  603,  402,  201},
    {16384, 16379, 16364, 16340, 16305, 16261, 16207, 16143, 16069, 15986, 15893, 15791, 15679, 15557, 15426, 15286,
     15137, 14978, 14811, 14635, 14449, 14256, 14053, 13842, 13623, 13395, 13160, 12916, 12665, 12406, 12140, 11866,
     11585, 11297, 11003, 10702, 10394, 10080, 9760,  9434,  9102,  8765,  8423,  8076,  7723,  7366,  7005,  6639,
     6270,  5897,  5520,  5139,  4756,  4370,  3981,  3590,  3196,  2801,  2404,  2006,  1606,  1205,  804,   402},
    {32768, 32758, 32729, 32679, 32610, 32522, 32413, 32286, 32138, 31972, 31786, 31581, 31357, 31114, 30853, 30572,
     30274, 29957, 29622, 29269, 28899, 28511, 28106, 27684, 27246, 26791, 26320, 25833, 25330, 24812, 24279, 23732,
     23170, 22595, 22006, 21403, 20788, 20160, 19520, 18868, 18205, 17531, 16846, 16151, 15447, 14733, 14010, 13279,
     12540, 11793, 11039, 10279, 9512,  8740,  7962,  7180,  6393,  5602,  4808,  4011,  3212,  2411,  1608,  804},
    {65536, 65516, 65457, 65358, 65220, 65043, 64827, 64571, 64277, 63944, 63572, 63162, 62714, 62228, 61705, 61145,
     60547, 59914, 59244, 58538, 57798, 57022, 56212, 55368, 54491, 53581, 52639, 51665, 50660, 49624, 48559, 47464,
     46341, 45190, 44011, 42806, 41576, 40320, 39040, 37736, 36410, 35062, 33692, 32303, 30893, 29466, 28020, 26558,
     25080, 23586, 22078, 20557, 19024, 17479, 15924, 14359, 12785, 11204, 9616,  8022,  6424,  4821,  3216,  1608}};

// svt_aom_eb_av1_sinpi_arr_data[i][j] = (int32_t)round((sqrt(2) * sin(j*Pi/9) * 2 / 3) * (1
// << (cos_bit_min + i))) modified so that elements j=1,2 sum to element j=4.
const int32_t svt_aom_eb_av1_sinpi_arr_data[7][5] = {{0, 330, 621, 836, 951},
                                                     {0, 660, 1241, 1672, 1901},
                                                     {0, 1321, 2482, 3344, 3803},
                                                     {0, 2642, 4964, 6689, 7606},
                                                     {0, 5283, 9929, 13377, 15212},
                                                     {0, 10566, 19858, 26755, 30424},
                                                     {0, 21133, 39716, 53510, 60849}};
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
