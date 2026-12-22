/*
* Copyright(c) 2019 Intel Corporation
* Copyright(c) 2019 Netflix, Inc.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdio.h>
#include <inttypes.h>

#include "aom_dsp_rtcd.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "motion_estimation.h"
#include "utility.h"
#include "avm_compat/avm_ports/bitops.h"

#include "compute_sad.h"
#ifdef SVT_AV2_VULKAN
#include "../Vulkan/compute.h"
#endif
#include "reference_object.h"

#include "enc_intra_prediction.h"
#include "transforms.h"

#include "svt_log.h"
#include "resize.h"

/********************************************
 * Constants
 ********************************************/
#define REFERENCE_PIC_LIST_0 0
#define REFERENCE_PIC_LIST_1 1

/*******************************************
 * Compute8x4SAD_Default
 *   Unoptimized 8x4 SAD
 *******************************************/
uint32_t svt_aom_compute8x4_sad_kernel_c(uint8_t* src, // input parameter, source samples Ptr
                                         uint32_t src_stride, // input parameter, source stride
                                         uint8_t* ref, // input parameter, reference samples Ptr
                                         uint32_t ref_stride) // input parameter, reference stride
{
    uint32_t row_number_in_blocks_8x4;
    uint32_t sad_block_8x4 = 0;

    for (row_number_in_blocks_8x4 = 0; row_number_in_blocks_8x4 < 4; ++row_number_in_blocks_8x4) {
        sad_block_8x4 += SVT_ABS_DIFF(src[0x00], ref[0x00]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x01], ref[0x01]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x02], ref[0x02]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x03], ref[0x03]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x04], ref[0x04]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x05], ref[0x05]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x06], ref[0x06]);
        sad_block_8x4 += SVT_ABS_DIFF(src[0x07], ref[0x07]);
        src += src_stride;
        ref += ref_stride;
    }

    return sad_block_8x4;
}

/*******************************************
 * Compute8x8SAD_Default
 *   Unoptimized 8x8 SAD
 *******************************************/
static uint32_t compute8x8_sad_kernel_c(uint8_t* src, // input parameter, source samples Ptr
                                        uint32_t src_stride, // input parameter, source stride
                                        uint8_t* ref, // input parameter, reference samples Ptr
                                        uint32_t ref_stride) // input parameter, reference stride
{
    uint32_t row_number_in_blocks_8x8;
    uint32_t sad_block_8x8 = 0;

    for (row_number_in_blocks_8x8 = 0; row_number_in_blocks_8x8 < 8; ++row_number_in_blocks_8x8) {
        sad_block_8x8 += SVT_ABS_DIFF(src[0x00], ref[0x00]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x01], ref[0x01]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x02], ref[0x02]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x03], ref[0x03]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x04], ref[0x04]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x05], ref[0x05]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x06], ref[0x06]);
        sad_block_8x8 += SVT_ABS_DIFF(src[0x07], ref[0x07]);
        src += src_stride;
        ref += ref_stride;
    }

    return sad_block_8x8;
}

/*******************************************
Calculate SAD for 16x16 and its 8x8 sublcoks
and check if there is improvment, if yes keep
the best SAD+MV
*******************************************/
void svt_ext_sad_calculation_8x8_16x16_c(uint8_t* src, uint32_t src_stride, uint8_t* ref, uint32_t ref_stride,
                                         uint32_t* p_best_sad_8x8, uint32_t* p_best_sad_16x16, uint32_t* p_best_mv8x8,
                                         uint32_t* p_best_mv16x16, uint32_t mv, uint32_t* p_sad16x16,
                                         uint32_t* p_sad8x8, bool sub_sad) {
    uint32_t sad16x16;

    if (sub_sad) {
        p_sad8x8[0] = (svt_aom_compute8x4_sad_kernel_c(
                          src + 0 * src_stride + 0, 2 * src_stride, ref + 0 * ref_stride + 0, 2 * ref_stride))
            << 1;
        p_sad8x8[1] = (svt_aom_compute8x4_sad_kernel_c(
                          src + 0 * src_stride + 8, 2 * src_stride, ref + 0 * ref_stride + 8, 2 * ref_stride))
            << 1;
        p_sad8x8[2] = (svt_aom_compute8x4_sad_kernel_c(
                          src + 8 * src_stride + 0, 2 * src_stride, ref + 8 * ref_stride + 0, 2 * ref_stride))
            << 1;
        p_sad8x8[3] = (svt_aom_compute8x4_sad_kernel_c(
                          src + 8 * src_stride + 8, 2 * src_stride, ref + 8 * ref_stride + 8, 2 * ref_stride))
            << 1;
    } else {
        p_sad8x8[0] = compute8x8_sad_kernel_c(
            src + 0 * src_stride + 0, src_stride, ref + 0 * ref_stride + 0, ref_stride);
        p_sad8x8[1] = compute8x8_sad_kernel_c(
            src + 0 * src_stride + 8, src_stride, ref + 0 * ref_stride + 8, ref_stride);
        p_sad8x8[2] = compute8x8_sad_kernel_c(
            src + 8 * src_stride + 0, src_stride, ref + 8 * ref_stride + 0, ref_stride);
        p_sad8x8[3] = compute8x8_sad_kernel_c(
            src + 8 * src_stride + 8, src_stride, ref + 8 * ref_stride + 8, ref_stride);
    }

    if (p_sad8x8[0] < p_best_sad_8x8[0]) {
        p_best_sad_8x8[0] = (uint32_t)p_sad8x8[0];
        p_best_mv8x8[0]   = mv;
    }

    if (p_sad8x8[1] < p_best_sad_8x8[1]) {
        p_best_sad_8x8[1] = (uint32_t)p_sad8x8[1];
        p_best_mv8x8[1]   = mv;
    }

    if (p_sad8x8[2] < p_best_sad_8x8[2]) {
        p_best_sad_8x8[2] = (uint32_t)p_sad8x8[2];
        p_best_mv8x8[2]   = mv;
    }

    if (p_sad8x8[3] < p_best_sad_8x8[3]) {
        p_best_sad_8x8[3] = (uint32_t)p_sad8x8[3];
        p_best_mv8x8[3]   = mv;
    }

    sad16x16 = p_sad8x8[0] + p_sad8x8[1] + p_sad8x8[2] + p_sad8x8[3];
    if (sad16x16 < p_best_sad_16x16[0]) {
        p_best_sad_16x16[0] = (uint32_t)sad16x16;
        p_best_mv16x16[0]   = mv;
    }

    *p_sad16x16 = (uint32_t)sad16x16;
}

/*******************************************
Calculate SAD for 32x32,64x64 from 16x16
and check if there is improvment, if yes keep
the best SAD+MV
*******************************************/
void svt_ext_sad_calculation_32x32_64x64_c(uint32_t* p_sad16x16, uint32_t* p_best_sad_32x32, uint32_t* p_best_sad_64x64,
                                           uint32_t* p_best_mv32x32, uint32_t* p_best_mv64x64, uint32_t mv,
                                           uint32_t* p_sad32x32) {
    uint32_t sad32x32_0, sad32x32_1, sad32x32_2, sad32x32_3, sad64x64;

    p_sad32x32[0] = sad32x32_0 = p_sad16x16[0] + p_sad16x16[1] + p_sad16x16[2] + p_sad16x16[3];
    if (sad32x32_0 < p_best_sad_32x32[0]) {
        p_best_sad_32x32[0] = sad32x32_0;
        p_best_mv32x32[0]   = mv;
    }

    p_sad32x32[1] = sad32x32_1 = p_sad16x16[4] + p_sad16x16[5] + p_sad16x16[6] + p_sad16x16[7];
    if (sad32x32_1 < p_best_sad_32x32[1]) {
        p_best_sad_32x32[1] = sad32x32_1;
        p_best_mv32x32[1]   = mv;
    }

    p_sad32x32[2] = sad32x32_2 = p_sad16x16[8] + p_sad16x16[9] + p_sad16x16[10] + p_sad16x16[11];
    if (sad32x32_2 < p_best_sad_32x32[2]) {
        p_best_sad_32x32[2] = sad32x32_2;
        p_best_mv32x32[2]   = mv;
    }

    p_sad32x32[3] = sad32x32_3 = p_sad16x16[12] + p_sad16x16[13] + p_sad16x16[14] + p_sad16x16[15];
    if (sad32x32_3 < p_best_sad_32x32[3]) {
        p_best_sad_32x32[3] = sad32x32_3;
        p_best_mv32x32[3]   = mv;
    }
    sad64x64 = sad32x32_0 + sad32x32_1 + sad32x32_2 + sad32x32_3;
    if (sad64x64 < p_best_sad_64x64[0]) {
        p_best_sad_64x64[0] = sad64x64;
        p_best_mv64x64[0]   = mv;
    }
}

/*******************************************
 * svt_ext_eight_sad_calculation_8x8_16x16
 *******************************************/
static void svt_ext_eight_sad_calculation_8x8_16x16(uint8_t* src, uint32_t src_stride, uint8_t* ref,
                                                    uint32_t ref_stride, uint32_t mv, uint32_t start_16x16_pos,
                                                    uint32_t* p_best_sad_8x8, uint32_t* p_best_sad_16x16,
                                                    uint32_t* p_best_mv8x8, uint32_t* p_best_mv16x16,
                                                    uint32_t p_eight_sad16x16[16][8], uint32_t p_eight_sad8x8[64][8],
                                                    bool sub_sad) {
    const uint32_t start_8x8_pos = 4 * start_16x16_pos;
    int16_t        x_mv, y_mv;

    (void)p_eight_sad8x8;

    p_best_sad_8x8 += start_8x8_pos;
    p_best_mv8x8 += start_8x8_pos;
    p_best_sad_16x16 += start_16x16_pos;
    p_best_mv16x16 += start_16x16_pos;
    if (sub_sad) {
        uint32_t src_stride_sub = (src_stride << 1);
        uint32_t ref_stride_sub = (ref_stride << 1);
        for (int search_index = 0; search_index < 8; search_index++) {
            uint32_t sad8x8_0 =
                (svt_aom_compute8x4_sad_kernel_c(src, src_stride_sub, ref + search_index, ref_stride_sub)) << 1;
            if (sad8x8_0 < p_best_sad_8x8[0]) {
                p_best_sad_8x8[0] = (uint32_t)sad8x8_0;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_1 =
                (svt_aom_compute8x4_sad_kernel_c(src + 8, src_stride_sub, ref + 8 + search_index, ref_stride_sub)) << 1;
            if (sad8x8_1 < p_best_sad_8x8[1]) {
                p_best_sad_8x8[1] = (uint32_t)sad8x8_1;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[1]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_2 = (svt_aom_compute8x4_sad_kernel_c(src + (src_stride << 3),
                                                                 src_stride_sub,
                                                                 ref + (ref_stride << 3) + search_index,
                                                                 ref_stride_sub))
                << 1;
            if (sad8x8_2 < p_best_sad_8x8[2]) {
                p_best_sad_8x8[2] = (uint32_t)sad8x8_2;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[2]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_3 = (svt_aom_compute8x4_sad_kernel_c(src + (src_stride << 3) + 8,
                                                                 src_stride_sub,
                                                                 ref + (ref_stride << 3) + 8 + search_index,
                                                                 ref_stride_sub))
                << 1;
            if (sad8x8_3 < p_best_sad_8x8[3]) {
                p_best_sad_8x8[3] = (uint32_t)sad8x8_3;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[3]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }
            uint32_t sad16x16 = p_eight_sad16x16[start_16x16_pos][search_index] = sad8x8_0 + sad8x8_1 + sad8x8_2 +
                sad8x8_3;
            if (sad16x16 < p_best_sad_16x16[0]) {
                p_best_sad_16x16[0] = (uint32_t)sad16x16;
                x_mv                = _MVXT(mv) + (int16_t)search_index;
                y_mv                = _MVYT(mv);
                p_best_mv16x16[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }
        }
    } else {
        for (int search_index = 0; search_index < 8; search_index++) {
            uint32_t sad8x8_0 = compute8x8_sad_kernel_c(src, src_stride, ref + search_index, ref_stride);
            if (sad8x8_0 < p_best_sad_8x8[0]) {
                p_best_sad_8x8[0] = (uint32_t)sad8x8_0;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_1 = (compute8x8_sad_kernel_c(src + 8, src_stride, ref + 8 + search_index, ref_stride));
            if (sad8x8_1 < p_best_sad_8x8[1]) {
                p_best_sad_8x8[1] = (uint32_t)sad8x8_1;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[1]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_2 = (compute8x8_sad_kernel_c(
                src + (src_stride << 3), src_stride, ref + (ref_stride << 3) + search_index, ref_stride));
            if (sad8x8_2 < p_best_sad_8x8[2]) {
                p_best_sad_8x8[2] = (uint32_t)sad8x8_2;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[2]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }

            uint32_t sad8x8_3 = (compute8x8_sad_kernel_c(
                src + (src_stride << 3) + 8, src_stride, ref + (ref_stride << 3) + 8 + search_index, ref_stride));
            if (sad8x8_3 < p_best_sad_8x8[3]) {
                p_best_sad_8x8[3] = (uint32_t)sad8x8_3;
                x_mv              = _MVXT(mv) + (int16_t)search_index;
                y_mv              = _MVYT(mv);
                p_best_mv8x8[3]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }
            uint32_t sad16x16 = p_eight_sad16x16[start_16x16_pos][search_index] = sad8x8_0 + sad8x8_1 + sad8x8_2 +
                sad8x8_3;
            if (sad16x16 < p_best_sad_16x16[0]) {
                p_best_sad_16x16[0] = (uint32_t)sad16x16;
                x_mv                = _MVXT(mv) + (int16_t)search_index;
                y_mv                = _MVYT(mv);
                p_best_mv16x16[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
            }
        }
    }
}

void svt_ext_all_sad_calculation_8x8_16x16_c(uint8_t* src, uint32_t src_stride, uint8_t* ref, uint32_t ref_stride,
                                             uint32_t mv, uint32_t* p_best_sad_8x8, uint32_t* p_best_sad_16x16,
                                             uint32_t* p_best_mv8x8, uint32_t* p_best_mv16x16,
                                             uint32_t p_eight_sad16x16[16][8], uint32_t p_eight_sad8x8[64][8],
                                             bool sub_sad) {
    static const char offsets[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};
    //---- 16x16 : 0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            const uint32_t block_index           = 16 * y * src_stride + 16 * x;
            const uint32_t search_position_index = 16 * y * ref_stride + 16 * x;
            svt_ext_eight_sad_calculation_8x8_16x16(src + block_index,
                                                    src_stride,
                                                    ref + search_position_index,
                                                    ref_stride,
                                                    mv,
                                                    offsets[4 * y + x],
                                                    p_best_sad_8x8,
                                                    p_best_sad_16x16,
                                                    p_best_mv8x8,
                                                    p_best_mv16x16,
                                                    p_eight_sad16x16,
                                                    p_eight_sad8x8,
                                                    sub_sad);
        }
    }
}

/*******************************************
Calculate SAD for 32x32,64x64 from 16x16
and check if there is improvment, if yes keep
the best SAD+MV
*******************************************/
void svt_ext_eight_sad_calculation_32x32_64x64_c(const uint32_t p_sad16x16[16][8], uint32_t* p_best_sad_32x32,
                                                 uint32_t* p_best_sad_64x64, uint32_t* p_best_mv32x32,
                                                 uint32_t* p_best_mv64x64, uint32_t mv, uint32_t p_sad32x32[4][8]) {
    uint32_t search_index;
    int16_t  x_mv, y_mv;
    for (search_index = 0; search_index < 8; search_index++) {
        uint32_t sad32x32_0, sad32x32_1, sad32x32_2, sad32x32_3, sad64x64;

        p_sad32x32[0][search_index] = sad32x32_0 = p_sad16x16[0][search_index] + p_sad16x16[1][search_index] +
            p_sad16x16[2][search_index] + p_sad16x16[3][search_index];
        if (sad32x32_0 < p_best_sad_32x32[0]) {
            p_best_sad_32x32[0] = sad32x32_0;
            x_mv                = _MVXT(mv) + (int16_t)search_index;
            y_mv                = _MVYT(mv);
            p_best_mv32x32[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
        }

        p_sad32x32[1][search_index] = sad32x32_1 = p_sad16x16[4][search_index] + p_sad16x16[5][search_index] +
            p_sad16x16[6][search_index] + p_sad16x16[7][search_index];
        if (sad32x32_1 < p_best_sad_32x32[1]) {
            p_best_sad_32x32[1] = sad32x32_1;
            x_mv                = _MVXT(mv) + (int16_t)search_index;
            y_mv                = _MVYT(mv);
            p_best_mv32x32[1]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
        }

        p_sad32x32[2][search_index] = sad32x32_2 = p_sad16x16[8][search_index] + p_sad16x16[9][search_index] +
            p_sad16x16[10][search_index] + p_sad16x16[11][search_index];
        if (sad32x32_2 < p_best_sad_32x32[2]) {
            p_best_sad_32x32[2] = sad32x32_2;
            x_mv                = _MVXT(mv) + (int16_t)search_index;
            y_mv                = _MVYT(mv);
            p_best_mv32x32[2]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
        }

        p_sad32x32[3][search_index] = sad32x32_3 = p_sad16x16[12][search_index] + p_sad16x16[13][search_index] +
            p_sad16x16[14][search_index] + p_sad16x16[15][search_index];
        if (sad32x32_3 < p_best_sad_32x32[3]) {
            p_best_sad_32x32[3] = sad32x32_3;
            x_mv                = _MVXT(mv) + (int16_t)search_index;
            y_mv                = _MVYT(mv);
            p_best_mv32x32[3]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
        }

        sad64x64 = sad32x32_0 + sad32x32_1 + sad32x32_2 + sad32x32_3;
        if (sad64x64 < p_best_sad_64x64[0]) {
            p_best_sad_64x64[0] = sad64x64;
            x_mv                = _MVXT(mv) + (int16_t)search_index;
            y_mv                = _MVYT(mv);
            p_best_mv64x64[0]   = ((uint32_t)y_mv << 16) | ((uint16_t)x_mv);
        }
    }
}

// SAD of one 8x8 at one position, ME convention
static INLINE uint32_t me_sad8x8(uint8_t* src, uint32_t src_stride, uint8_t* ref, uint32_t ref_stride, bool sub_sad) {
    return sub_sad ? svt_aom_compute8x4_sad_kernel_c(src, src_stride << 1, ref, ref_stride << 1) << 1
                   : compute8x8_sad_kernel_c(src, src_stride, ref, ref_stride);
}

void svt_ext_all_sad_calculation_8x8_16x16_cost_c(uint8_t* src, uint32_t src_stride, uint8_t* ref, uint32_t ref_stride,
                                                  uint32_t mv, uint32_t* p_best_sad_8x8, uint32_t* p_best_sad_16x16,
                                                  uint32_t* p_best_mv8x8, uint32_t* p_best_mv16x16,
                                                  uint32_t p_eight_sad16x16[16][8], const uint16_t cost[8],
                                                  bool sub_sad) {
    static const char offsets[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};
    //---- 16x16 : 0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            const uint32_t pos16 = offsets[4 * y + x];
            uint8_t*       s     = src + 16 * y * src_stride + 16 * x;
            uint8_t*       r     = ref + 16 * y * ref_stride + 16 * x;
            for (int k = 0; k < 8; k++) {
                const uint32_t mv_k     = ((uint32_t)_MVYT(mv) << 16) | (uint16_t)(_MVXT(mv) + k);
                uint32_t       sad16x16 = 0;
                for (int b = 0; b < 4; b++) {
                    const uint32_t row = (b >> 1) * 8;
                    const uint32_t col = (b & 1) * 8;
                    const uint32_t sad = me_sad8x8(
                        s + row * src_stride + col, src_stride, r + row * ref_stride + col + k, ref_stride, sub_sad);
                    // 16-bit saturation, as in the SIMD kernel
                    const uint32_t c = MIN(sad + cost[k], 0xFFFF);
                    if (c < p_best_sad_8x8[4 * pos16 + b]) {
                        p_best_sad_8x8[4 * pos16 + b] = c;
                        p_best_mv8x8[4 * pos16 + b]   = mv_k;
                    }
                    sad16x16 += sad;
                }
                p_eight_sad16x16[pos16][k] = sad16x16;
                const uint32_t c           = MIN(sad16x16 + cost[k], 0xFFFF);
                if (c < p_best_sad_16x16[pos16]) {
                    p_best_sad_16x16[pos16] = c;
                    p_best_mv16x16[pos16]   = mv_k;
                }
            }
        }
    }
}

void svt_ext_eight_sad_calculation_32x32_64x64_cost_c(const uint32_t p_sad16x16[16][8], uint32_t* p_best_sad_32x32,
                                                      uint32_t* p_best_sad_64x64, uint32_t* p_best_mv32x32,
                                                      uint32_t* p_best_mv64x64, uint32_t mv, const uint16_t cost[8]) {
    for (int k = 0; k < 8; k++) {
        const uint32_t mv_k     = ((uint32_t)_MVYT(mv) << 16) | (uint16_t)(_MVXT(mv) + k);
        uint32_t       sad64x64 = 0;
        for (int q = 0; q < 4; q++) {
            const uint32_t sad32x32 = p_sad16x16[4 * q][k] + p_sad16x16[4 * q + 1][k] + p_sad16x16[4 * q + 2][k] +
                p_sad16x16[4 * q + 3][k];
            if (sad32x32 + cost[k] < p_best_sad_32x32[q]) {
                p_best_sad_32x32[q] = sad32x32 + cost[k];
                p_best_mv32x32[q]   = mv_k;
            }
            sad64x64 += sad32x32;
        }
        if (sad64x64 + cost[k] < p_best_sad_64x64[0]) {
            p_best_sad_64x64[0] = sad64x64 + cost[k];
            p_best_mv64x64[0]   = mv_k;
        }
    }
}

#define ME_MV_COST_MAX 4095

// Approximate MV component bits, full-pel: 2 per bit of |d|
static INLINE uint32_t me_mv_bits(int32_t d) {
    const uint32_t a = (uint32_t)ABS(d);
    return a ? 2 * (uint32_t)(get_msb(a) + 1) : 0;
}

// MV cost in SAD units vs (0,0)
static INLINE uint16_t me_mv_cost(const MeContext* me_ctx, int32_t mv_x, int32_t mv_y) {
    const uint32_t bits = me_mv_bits(mv_x) + me_mv_bits(mv_y);
    return (uint16_t)MIN(ME_MV_COST_MAX, bits * me_ctx->me_mv_sad_per_bit);
}

// me_mv_cost() of the 8 positions x .. x + 7 of row y
static INLINE void me_mv_cost_row(const MeContext* me_ctx, int32_t x, int32_t y, uint16_t cost[8]) {
    const uint32_t bits_y_zero = me_mv_bits(y);
    for (int k = 0; k < 8; k++) {
        const uint32_t bits = me_mv_bits(x + k) + bits_y_zero;
        cost[k]             = (uint16_t)MIN(ME_MV_COST_MAX, bits * me_ctx->me_mv_sad_per_bit);
    }
}

// Back from SAD + MV cost to SAD for the ref bests
static void me_mv_cost_remove(MeContext* me_ctx, int ref) {
    uint32_t*       best = me_ctx->p_sb_best_sad[ref];
    const uint32_t* mv   = me_ctx->p_sb_best_mv[ref];
    for (int i = 0; i < ME_BLOCK_COUNT; i++) {
        if (best[i] == MAX_SAD_VALUE) {
            continue;
        }
        const uint32_t c = me_mv_cost(me_ctx, _MVXT(mv[i]), _MVYT(mv[i]));
        best[i]          = best[i] > c ? best[i] - c : 0;
    }
}

/*******************************************
 * open_loop_me_get_search_point_results_block
 *******************************************/
static void open_loop_me_get_eight_search_point_results_block(
    MeContext* me_ctx, // input parameter, ME context Ptr, used to get SB Ptr
    int        ref, // input parameter, ref pic
    int32_t    search_region_index, // input parameter, search area origin, used to
    // point to reference samples
    int32_t x_search_index, // input parameter, search region position in the
    // horizontal direction, used to derive xMV
    int32_t y_search_index // input parameter, search region position in the
    // vertical direction, used to derive yMV
) {
    // uint32_t ref_luma_stride = ref_pic_ptr->y_stride; // NADER
    // uint8_t  *ref_ptr = ref_pic_ptr->y_buffer; // NADER
    const bool sub_sad         = (me_ctx->me_search_method == SUB_SAD_SEARCH);
    uint32_t   ref_luma_stride = me_ctx->interpolated_full_stride[ref];
    uint8_t*   ref_ptr         = me_ctx->integer_buffer_ptr[ref] +
        ((ME_FILTER_TAP >> 1) * me_ctx->interpolated_full_stride[ref]) + (ME_FILTER_TAP >> 1) + search_region_index;

    uint32_t curr_mv_1 = (((uint32_t)y_search_index) << 16);
    uint16_t curr_mv_2 = ((uint16_t)x_search_index);
    uint32_t curr_mv   = curr_mv_1 | curr_mv_2;

    if (me_ctx->me_mv_sad_per_bit) {
        uint16_t cost[8];
        me_mv_cost_row(me_ctx, x_search_index, y_search_index, cost);
        svt_ext_all_sad_calculation_8x8_16x16_cost(me_ctx->b64_src_ptr,
                                                   me_ctx->b64_src_stride,
                                                   ref_ptr,
                                                   ref_luma_stride,
                                                   curr_mv,
                                                   me_ctx->p_best_sad_8x8,
                                                   me_ctx->p_best_sad_16x16,
                                                   me_ctx->p_best_mv8x8,
                                                   me_ctx->p_best_mv16x16,
                                                   me_ctx->p_eight_sad16x16,
                                                   cost,
                                                   sub_sad);
        svt_ext_eight_sad_calculation_32x32_64x64_cost(me_ctx->p_eight_sad16x16,
                                                       me_ctx->p_best_sad_32x32,
                                                       me_ctx->p_best_sad_64x64,
                                                       me_ctx->p_best_mv32x32,
                                                       me_ctx->p_best_mv64x64,
                                                       curr_mv,
                                                       cost);
        return;
    }

    svt_ext_all_sad_calculation_8x8_16x16(me_ctx->b64_src_ptr,
                                          me_ctx->b64_src_stride,
                                          ref_ptr,
                                          ref_luma_stride,
                                          curr_mv,
                                          me_ctx->p_best_sad_8x8,
                                          me_ctx->p_best_sad_16x16,
                                          me_ctx->p_best_mv8x8,
                                          me_ctx->p_best_mv16x16,
                                          me_ctx->p_eight_sad16x16,
                                          me_ctx->p_eight_sad8x8,
                                          sub_sad);

    svt_ext_eight_sad_calculation_32x32_64x64(me_ctx->p_eight_sad16x16,
                                              me_ctx->p_best_sad_32x32,
                                              me_ctx->p_best_sad_64x64,
                                              me_ctx->p_best_mv32x32,
                                              me_ctx->p_best_mv64x64,
                                              curr_mv,
                                              me_ctx->p_eight_sad32x32);
}

/*******************************************
 * open_loop_me_get_search_point_results_block
 *******************************************/
static void open_loop_me_get_search_point_results_block(
    MeContext* me_ctx, // input parameter, ME context Ptr, used to get SB Ptr
    int        ref, // input parameter, ref pic
    int32_t    search_region_index, // input parameter, search area origin, used to
    // point to reference samples
    int32_t x_search_index, // input parameter, search region position in the
    // horizontal direction, used to derive xMV
    int32_t y_search_index) // input parameter, search region position in the
// vertical direction, used to derive yMV
{
    const bool sub_sad = (me_ctx->me_search_method == SUB_SAD_SEARCH);
    uint8_t*   src_ptr = me_ctx->b64_src_ptr;

    // uint8_t  *ref_ptr = ref_pic_ptr->y_buffer; // NADER
    uint8_t* ref_ptr = me_ctx->integer_buffer_ptr[ref] + (ME_FILTER_TAP >> 1) +
        ((ME_FILTER_TAP >> 1) * me_ctx->interpolated_full_stride[ref]);
    // uint32_t ref_luma_stride = ref_pic_ptr->y_stride; // NADER
    uint32_t ref_luma_stride          = me_ctx->interpolated_full_stride[ref];
    int32_t  search_position_tl_index = search_region_index;
    int32_t  search_position_index;
    int32_t  block_index;
    int32_t  src_next_16x16_offset;
    // uint32_t ref_next_16x16_offset = (ref_pic_ptr->y_stride << 4); // NADER
    uint32_t  ref_next_16x16_offset = (ref_luma_stride << 4);
    uint32_t  curr_mv_1             = (((uint32_t)y_search_index) << 16);
    uint16_t  curr_mv_2             = ((uint16_t)x_search_index);
    uint32_t  curr_mv               = curr_mv_1 | curr_mv_2;
    uint32_t* p_best_sad_8x8        = me_ctx->p_best_sad_8x8;
    uint32_t* p_best_sad_16x16      = me_ctx->p_best_sad_16x16;
    uint32_t* p_best_sad_32x32      = me_ctx->p_best_sad_32x32;
    uint32_t* p_best_sad_64x64      = me_ctx->p_best_sad_64x64;
    uint32_t* p_best_mv8x8          = me_ctx->p_best_mv8x8;
    uint32_t* p_best_mv16x16        = me_ctx->p_best_mv16x16;
    uint32_t* p_best_mv32x32        = me_ctx->p_best_mv32x32;
    uint32_t* p_best_mv64x64        = me_ctx->p_best_mv64x64;
    uint32_t* p_sad32x32            = me_ctx->p_sad32x32;
    uint32_t* p_sad16x16            = me_ctx->p_sad16x16;
    uint32_t* p_sad8x8              = me_ctx->p_sad8x8;

    // TODO: block_index search_position_index could be removed
    const uint32_t src_stride = me_ctx->b64_src_stride;
    src_next_16x16_offset     = src_stride << 4;

    //---- 16x16 : 0
    block_index           = 0;
    search_position_index = search_position_tl_index;

    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[0],
                                      &p_best_sad_16x16[0],
                                      &p_best_mv8x8[0],
                                      &p_best_mv16x16[0],
                                      curr_mv,
                                      &p_sad16x16[0],
                                      &p_sad8x8[0],
                                      sub_sad);

    //---- 16x16 : 1
    block_index           = block_index + 16;
    search_position_index = search_position_tl_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[4],
                                      &p_best_sad_16x16[1],
                                      &p_best_mv8x8[4],
                                      &p_best_mv16x16[1],
                                      curr_mv,
                                      &p_sad16x16[1],
                                      &p_sad8x8[4],
                                      sub_sad);
    //---- 16x16 : 4
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;

    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[16],
                                      &p_best_sad_16x16[4],
                                      &p_best_mv8x8[16],
                                      &p_best_mv16x16[4],
                                      curr_mv,
                                      &p_sad16x16[4],
                                      &p_sad8x8[16],
                                      sub_sad);

    //---- 16x16 : 5
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[20],
                                      &p_best_sad_16x16[5],
                                      &p_best_mv8x8[20],
                                      &p_best_mv16x16[5],
                                      curr_mv,
                                      &p_sad16x16[5],
                                      &p_sad8x8[20],
                                      sub_sad);

    //---- 16x16 : 2
    block_index           = src_next_16x16_offset;
    search_position_index = search_position_tl_index + ref_next_16x16_offset;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[8],
                                      &p_best_sad_16x16[2],
                                      &p_best_mv8x8[8],
                                      &p_best_mv16x16[2],
                                      curr_mv,
                                      &p_sad16x16[2],
                                      &p_sad8x8[8],
                                      sub_sad);
    //---- 16x16 : 3
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[12],
                                      &p_best_sad_16x16[3],
                                      &p_best_mv8x8[12],
                                      &p_best_mv16x16[3],
                                      curr_mv,
                                      &p_sad16x16[3],
                                      &p_sad8x8[12],
                                      sub_sad);
    //---- 16x16 : 6
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[24],
                                      &p_best_sad_16x16[6],
                                      &p_best_mv8x8[24],
                                      &p_best_mv16x16[6],
                                      curr_mv,
                                      &p_sad16x16[6],
                                      &p_sad8x8[24],
                                      sub_sad);
    //---- 16x16 : 7
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[28],
                                      &p_best_sad_16x16[7],
                                      &p_best_mv8x8[28],
                                      &p_best_mv16x16[7],
                                      curr_mv,
                                      &p_sad16x16[7],
                                      &p_sad8x8[28],
                                      sub_sad);

    //---- 16x16 : 8
    block_index           = (src_next_16x16_offset << 1);
    search_position_index = search_position_tl_index + (ref_next_16x16_offset << 1);
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[32],
                                      &p_best_sad_16x16[8],
                                      &p_best_mv8x8[32],
                                      &p_best_mv16x16[8],
                                      curr_mv,
                                      &p_sad16x16[8],
                                      &p_sad8x8[32],
                                      sub_sad);
    //---- 16x16 : 9
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[36],
                                      &p_best_sad_16x16[9],
                                      &p_best_mv8x8[36],
                                      &p_best_mv16x16[9],
                                      curr_mv,
                                      &p_sad16x16[9],
                                      &p_sad8x8[36],
                                      sub_sad);
    //---- 16x16 : 12
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[48],
                                      &p_best_sad_16x16[12],
                                      &p_best_mv8x8[48],
                                      &p_best_mv16x16[12],
                                      curr_mv,
                                      &p_sad16x16[12],
                                      &p_sad8x8[48],
                                      sub_sad);
    //---- 16x16 : 13
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[52],
                                      &p_best_sad_16x16[13],
                                      &p_best_mv8x8[52],
                                      &p_best_mv16x16[13],
                                      curr_mv,
                                      &p_sad16x16[13],
                                      &p_sad8x8[52],
                                      sub_sad);

    //---- 16x16 : 10
    block_index           = (src_next_16x16_offset * 3);
    search_position_index = search_position_tl_index + (ref_next_16x16_offset * 3);
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[40],
                                      &p_best_sad_16x16[10],
                                      &p_best_mv8x8[40],
                                      &p_best_mv16x16[10],
                                      curr_mv,
                                      &p_sad16x16[10],
                                      &p_sad8x8[40],
                                      sub_sad);
    //---- 16x16 : 11
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[44],
                                      &p_best_sad_16x16[11],
                                      &p_best_mv8x8[44],
                                      &p_best_mv16x16[11],
                                      curr_mv,
                                      &p_sad16x16[11],
                                      &p_sad8x8[44],
                                      sub_sad);
    //---- 16x16 : 14
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[56],
                                      &p_best_sad_16x16[14],
                                      &p_best_mv8x8[56],
                                      &p_best_mv16x16[14],
                                      curr_mv,
                                      &p_sad16x16[14],
                                      &p_sad8x8[56],
                                      sub_sad);
    //---- 16x16 : 15
    block_index           = block_index + 16;
    search_position_index = search_position_index + 16;
    svt_ext_sad_calculation_8x8_16x16(src_ptr + block_index,
                                      src_stride,
                                      ref_ptr + search_position_index,
                                      ref_luma_stride,
                                      &p_best_sad_8x8[60],
                                      &p_best_sad_16x16[15],
                                      &p_best_mv8x8[60],
                                      &p_best_mv16x16[15],
                                      curr_mv,
                                      &p_sad16x16[15],
                                      &p_sad8x8[60],
                                      sub_sad);

    svt_ext_sad_calculation_32x32_64x64(
        p_sad16x16, p_best_sad_32x32, p_best_sad_64x64, p_best_mv32x32, p_best_mv64x64, curr_mv, &p_sad32x32[0]);
}

// One search point on SAD + MV cost: the bests are lowered by the cost, searched, then restored
static void open_loop_me_get_search_point_results_block_cost(MeContext* me_ctx, int ref, int32_t search_region_index,
                                                             int32_t x_search_index, int32_t y_search_index) {
    uint32_t*      best = me_ctx->p_sb_best_sad[ref];
    const uint32_t c    = me_mv_cost(me_ctx, x_search_index, y_search_index);
    uint32_t       saved[ME_BLOCK_COUNT], shifted[ME_BLOCK_COUNT];
    for (int i = 0; i < ME_BLOCK_COUNT; i++) {
        saved[i]   = best[i];
        shifted[i] = best[i] > c ? best[i] - c : 0;
        best[i]    = shifted[i];
    }
    open_loop_me_get_search_point_results_block(me_ctx, ref, search_region_index, x_search_index, y_search_index);
    for (int i = 0; i < ME_BLOCK_COUNT; i++) {
        best[i] = best[i] != shifted[i] ? best[i] + c : saved[i];
    }
}

/*******************************************
 * open_loop_me_fullpel_search_sblock
 *******************************************/
static void open_loop_me_fullpel_search_sblock(MeContext* me_ctx, int ref, int16_t x_search_area_origin,
                                               int16_t y_search_area_origin, uint32_t search_area_width,
                                               uint32_t search_area_height) {
    uint32_t x_search_index, y_search_index;
    uint32_t search_area_width_rest_8 = search_area_width & 7;
    uint32_t search_area_width_mult_8 = search_area_width - search_area_width_rest_8;

    for (y_search_index = 0; y_search_index < search_area_height; y_search_index++) {
        for (x_search_index = 0; x_search_index < search_area_width_mult_8; x_search_index += 8) {
            // this function will do:  x_search_index, +1, +2, ..., +7
            open_loop_me_get_eight_search_point_results_block(
                me_ctx,
                ref,
                x_search_index + y_search_index * me_ctx->interpolated_full_stride[ref],
                (int32_t)x_search_index + x_search_area_origin,
                (int32_t)y_search_index + y_search_area_origin);
        }

        for (x_search_index = search_area_width_mult_8; x_search_index < search_area_width; x_search_index++) {
            if (me_ctx->me_mv_sad_per_bit) {
                open_loop_me_get_search_point_results_block_cost(
                    me_ctx,
                    ref,
                    x_search_index + y_search_index * me_ctx->interpolated_full_stride[ref],
                    (int32_t)x_search_index + x_search_area_origin,
                    (int32_t)y_search_index + y_search_area_origin);
                continue;
            }
            open_loop_me_get_search_point_results_block(
                me_ctx,
                ref,
                x_search_index + y_search_index * me_ctx->interpolated_full_stride[ref],
                (int32_t)x_search_index + x_search_area_origin,
                (int32_t)y_search_index + y_search_area_origin);
        }
    }
}

// Independent level-zero search regions for a single reference.
typedef struct {
    uint8_t*  ref;
    uint32_t  stride;
    int16_t   nx, ny, ox, oy;
    uint64_t* sad;
    int16_t*  x;
    int16_t*  y;
} HmeWindow;
#ifdef SVT_AV2_VULKAN
static bool dispatch_hme(MeContext* me, HmeWindow* windows, unsigned count, unsigned w, unsigned h, unsigned step) {
    if (!count || !w || !h || w > 16 || h > 16) {
        return false;
    }
    bool first = me->compute_pending;
    if (first) {
        me->compute_pending = false;
        me->compute         = svt_compute_create();
        if (!me->compute) {
            fprintf(stderr, "SVT Vulkan unavailable, using CPU search\n");
        }
    }
    if (!me->compute) {
        return false;
    }
    Search*  jobs   = svt_compute_buffer(me->compute);
    uint8_t* bytes  = (uint8_t*)jobs;
    unsigned src    = count * sizeof(Search);
    unsigned offset = src + w * h;
    for (unsigned y = 0; y < h; y++) {
        memcpy(bytes + src + y * w, me->sixteenth_b64_buffer + y * step * me->sixteenth_b64_buffer_stride, w);
    }
    for (unsigned i = 0; i < count; i++) {
        HmeWindow a = windows[i];
        if (a.nx <= 0 || a.ny <= 0) {
            return false;
        }
        unsigned pitch = w + a.nx - 1, rows = (h - 1) * step + a.ny;
        if (rows > (SVT_BATCH_BYTES - offset) / pitch) {
            return false;
        }
        jobs[i] = (Search){.src = src,
                           .ref = offset,
                           .ss  = w,
                           .rs  = pitch * step,
                           .raw = pitch,
                           .w   = w,
                           .h   = h,
                           .nx  = a.nx,
                           .ny  = a.ny};
        for (unsigned y = 0; y < rows; y++) {
            memcpy(bytes + offset + y * pitch, a.ref + (size_t)y * a.stride, pitch);
        }
        offset += rows * pitch;
    }
    if (svt_compute_dispatch(me->compute, count)) {
        svt_compute_destroy(me->compute);
        me->compute = NULL;
        fprintf(stderr, "SVT Vulkan dispatch failed, using CPU search\n");
        return false;
    }
    if (first) {
        fprintf(stderr, "SVT Vulkan HME batch completed\n");
    }
    for (unsigned i = 0; i < count; i++) {
        *windows[i].sad = jobs[i].sad;
        *windows[i].x   = (int16_t)jobs[i].x;
        *windows[i].y   = (int16_t)jobs[i].y;
    }
    return true;
}
#endif
static HmeWindow hme_level_0(MeContext* me_ctx, // ME context Ptr, used to get/update ME results
                             int16_t    org_x, // Block position in the horizontal direction- sixteenth resolution
                             int16_t    org_y, // Block position in the vertical direction- sixteenth resolution
                             int16_t    sa_width, // search area width
                             int16_t    sa_height, // search area height
                             PictureBufferDesc* sixteenth_ref_pic_ptr, // sixteenth-downsampled reference picture
                             uint32_t           sr_w, // current search region index in the horizontal direction
                             uint32_t           sr_h, // current search region index in the vertical direction
                             uint64_t*          best_sad, // output: Level0 SAD at (sr_w, sr_h)
                             int16_t*           hme_l0_sc_x, // output: Level0 xMV at (sr_w, sr_h)
                             int16_t*           hme_l0_sc_y // output: Level0 yMV at (sr_w, sr_h)
) {
    // round up the search region width to nearest multiple of 8 because the SAD calculation performance (for
    // intrinsic functions) is the same for search region width from 1 to 8
    sa_width                         = (int16_t)((sa_width + 7) & ~0x07);
    int16_t pad_width                = (int16_t)(sixteenth_ref_pic_ptr->border) - 1;
    int16_t pad_height               = (int16_t)(sixteenth_ref_pic_ptr->border) - 1;
    int16_t x_search_region_distance = sa_width * sr_w;
    int16_t y_search_region_distance = sa_height * sr_h;
    int16_t sa_origin_x              = -(int16_t)((sa_width * me_ctx->num_hme_sa_w) >> 1) + x_search_region_distance;
    int16_t sa_origin_y              = -(int16_t)((sa_height * me_ctx->num_hme_sa_h) >> 1) + y_search_region_distance;
    // Correct the left edge of the Search Area if it is not on the reference picture
    if (((org_x + sa_origin_x) < -pad_width)) {
        sa_origin_x = -pad_width - org_x;
        sa_width    = sa_width - (-pad_width - (org_x + sa_origin_x));
    }
    // Correct the right edge of the Search Area if its not on the reference picture
    if (((org_x + sa_origin_x) > (int16_t)sixteenth_ref_pic_ptr->width - 1)) {
        sa_origin_x = sa_origin_x - ((org_x + sa_origin_x) - ((int16_t)sixteenth_ref_pic_ptr->width - 1));
    }
    if (((org_x + sa_origin_x + sa_width) > (int16_t)sixteenth_ref_pic_ptr->width)) {
        sa_width = MAX(1, sa_width - ((org_x + sa_origin_x + sa_width) - (int16_t)sixteenth_ref_pic_ptr->width));
    }
    // Constrain x_HME_L1 to be a multiple of 8 (round down as cropping alrea performed)
    sa_width = (sa_width < 8) ? sa_width : sa_width & ~0x07;
    // Correct the top edge of the Search Area if it is not on the reference picture
    if (((org_y + sa_origin_y) < -pad_height)) {
        sa_origin_y = -pad_height - org_y;
        sa_height   = sa_height - (-pad_height - (org_y + sa_origin_y));
    }
    // Correct the bottom edge of the Search Area if its not on the reference picture
    if (((org_y + sa_origin_y) > (int16_t)sixteenth_ref_pic_ptr->height - 1)) {
        sa_origin_y = sa_origin_y - ((org_y + sa_origin_y) - ((int16_t)sixteenth_ref_pic_ptr->height - 1));
    }
    if ((org_y + sa_origin_y + sa_height > (int16_t)sixteenth_ref_pic_ptr->height)) {
        sa_height = MAX(1, sa_height - ((org_y + sa_origin_y + sa_height) - (int16_t)sixteenth_ref_pic_ptr->height));
    }
    // Move to the top left of the search region
    int16_t x_top_left_search_region = (org_x) + sa_origin_x;
    int16_t y_top_left_search_region = (org_y) + sa_origin_y;
    int32_t search_region_index = x_top_left_search_region + y_top_left_search_region * sixteenth_ref_pic_ptr->y_stride;
    return (HmeWindow){sixteenth_ref_pic_ptr->y_buffer + search_region_index,
                       sixteenth_ref_pic_ptr->y_stride,
                       sa_width,
                       sa_height,
                       sa_origin_x,
                       sa_origin_y,
                       best_sad,
                       hme_l0_sc_x,
                       hme_l0_sc_y};
}

// Perform HME Level 1 for one 64x64 block on the given picture
static void hme_level_1(MeContext*         me_ctx, // ME context Ptr, used to get/update ME results
                        int16_t            org_x, // Block position in the horizontal direction - quarter resolution
                        int16_t            org_y, // Block position in the vertical direction - quarter resolution
                        uint32_t           block_width, // Block width - quarter resolution
                        uint32_t           block_height, // Block height - quarter resolution
                        PictureBufferDesc* quarter_ref_pic_ptr, // quarter reference picture
                        int16_t            sa_width, // hme level 1 search area in width
                        int16_t            sa_height, // hme level 1 search area in height
                        int16_t            hme_l0_sc_x, // input parameter, best Level0 xMV at (sr_w, sr_h)
                        int16_t            hme_l0_sc_y, // input parameter, best Level0 yMV at (sr_w, sr_h)
                        uint64_t*          best_sad, // output parameter, Level1 SAD at (sr_w, sr_h)
                        int16_t*           hme_l1_sc_x, // output parameter, Level1 xMV at (sr_w, sr_h)
                        int16_t*           hme_l1_sc_y // output parameter, Level1 yMV at (sr_w, sr_h)
) {
    // round up the search region width to nearest multiple of 8 because the SAD calculation performance (for
    // intrinsic functions) is the same for search region width from 1 to 8
    sa_width = (int16_t)((sa_width + 7) & ~0x07);

    int16_t pad_width  = (int16_t)(quarter_ref_pic_ptr->border) - 1;
    int16_t pad_height = (int16_t)(quarter_ref_pic_ptr->border) - 1;

    int16_t sa_origin_x = -(sa_width >> 1) + hme_l0_sc_x;
    int16_t sa_origin_y = -(sa_height >> 1) + hme_l0_sc_y;

    // Correct the left edge of the Search Area if it is not on the reference picture
    if (((org_x + sa_origin_x) < -pad_width)) {
        sa_origin_x = -pad_width - org_x;
        sa_width    = sa_width - (-pad_width - (org_x + sa_origin_x));
    }

    // Correct the right edge of the Search Area if its not on the reference picture
    if (((org_x + sa_origin_x) > (int16_t)quarter_ref_pic_ptr->width - 1)) {
        sa_origin_x = sa_origin_x - ((org_x + sa_origin_x) - ((int16_t)quarter_ref_pic_ptr->width - 1));
    }

    if (((org_x + sa_origin_x + sa_width) > (int16_t)quarter_ref_pic_ptr->width)) {
        sa_width = MAX(1, sa_width - ((org_x + sa_origin_x + sa_width) - (int16_t)quarter_ref_pic_ptr->width));
    }

    // Constrain x_HME_L1 to be a multiple of 8 (round down as cropping alrea performed)
    sa_width = (sa_width < 8) ? sa_width : sa_width & ~0x07;

    // Correct the top edge of the Search Area if it is not on the reference picture
    if (((org_y + sa_origin_y) < -pad_height)) {
        sa_origin_y = -pad_height - org_y;
        sa_height   = sa_height - (-pad_height - (org_y + sa_origin_y));
    }

    // Correct the bottom edge of the Search Area if its not on the reference picture
    if (((org_y + sa_origin_y) > (int16_t)quarter_ref_pic_ptr->height - 1)) {
        sa_origin_y = sa_origin_y - ((org_y + sa_origin_y) - ((int16_t)quarter_ref_pic_ptr->height - 1));
    }

    if ((org_y + sa_origin_y + sa_height > (int16_t)quarter_ref_pic_ptr->height)) {
        sa_height = MAX(1, sa_height - ((org_y + sa_origin_y + sa_height) - (int16_t)quarter_ref_pic_ptr->height));
    }

    // Move to the top left of the search region
    int16_t x_top_left_search_region = (org_x) + sa_origin_x;
    int16_t y_top_left_search_region = (org_y) + sa_origin_y;
    int32_t search_region_index = x_top_left_search_region + y_top_left_search_region * quarter_ref_pic_ptr->y_stride;

    // Put the first search location into level1 results
    svt_sad_loop_kernel(&me_ctx->quarter_b64_buffer[0],
                        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? me_ctx->quarter_b64_buffer_stride
                                                                       : me_ctx->quarter_b64_buffer_stride * 2,
                        &quarter_ref_pic_ptr->y_buffer[search_region_index],
                        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? quarter_ref_pic_ptr->y_stride
                                                                       : quarter_ref_pic_ptr->y_stride * 2,
                        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? block_height : block_height >> 1,
                        block_width,
                        /* results */
                        best_sad,
                        hme_l1_sc_x,
                        hme_l1_sc_y,
                        /* range */
                        quarter_ref_pic_ptr->y_stride,
                        0, // skip search line
                        sa_width,
                        sa_height);

    *best_sad = (me_ctx->hme_search_method == FULL_SAD_SEARCH)
        ? *best_sad
        : *best_sad * 2; // Multiply by 2 because considered only ever other line
    *hme_l1_sc_x += sa_origin_x;
    *hme_l1_sc_x *= 2; // Multiply by 2 because operating on 1/2 resolution
    *hme_l1_sc_y += sa_origin_y;
    *hme_l1_sc_y *= 2; // Multiply by 2 because operating on 1/2 resolution

    return;
}

// Perform HME Level 2 for one 64x64 block on the given picture
void hme_level_2(MeContext*         me_ctx, // ME context Ptr, used to get/update ME results
                 int16_t            org_x, // Block position in the horizontal direction
                 int16_t            org_y, // Block position in the vertical direction
                 uint32_t           block_width, // Block pwidth - full resolution
                 uint32_t           block_height, // Block height - full resolution
                 PictureBufferDesc* ref_pic_ptr, // reference picture
                 int16_t            sa_width, // hme level 1 search area in width
                 int16_t            sa_height, // hme level 1 search area in height
                 int16_t            hme_l1_sc_x, // best Level1 xMV at (sr_w, sr_h)
                 int16_t            hme_l1_sc_y, // best Level1 yMV at (sr_w, sr_h)
                 uint64_t*          best_sad, // Level2 SAD at (sr_w, sr_h)
                 int16_t*           hme_l2_sc_x, // Level2 xMV at (sr_w, sr_h)
                 int16_t*           hme_l2_sc_y // Level2 yMV at (sr_w, sr_h)
) {
    // round up the search region width to nearest multiple of 8 because the SAD calculation performance (for
    // intrinsic functions) is the same for search region width from 1 to 8
    sa_width = (int16_t)((sa_width + 7) & ~0x07);

    int16_t pad_width  = (int16_t)BLOCK_SIZE_64 - 1;
    int16_t pad_height = (int16_t)BLOCK_SIZE_64 - 1;

    int16_t sa_origin_x = -(sa_width >> 1) + hme_l1_sc_x;
    int16_t sa_origin_y = -(sa_height >> 1) + hme_l1_sc_y;

    // Correct the left edge of the Search Area if it is not on the reference picture
    if (((org_x + sa_origin_x) < -pad_width)) {
        sa_origin_x = -pad_width - org_x;
        sa_width    = sa_width - (-pad_width - (org_x + sa_origin_x));
    }

    // Correct the right edge of the Search Area if its not on the reference picture
    if (((org_x + sa_origin_x) > (int16_t)ref_pic_ptr->width - 1)) {
        sa_origin_x = sa_origin_x - ((org_x + sa_origin_x) - ((int16_t)ref_pic_ptr->width - 1));
    }

    if (((org_x + sa_origin_x + sa_width) > (int16_t)ref_pic_ptr->width)) {
        sa_width = MAX(1, sa_width - ((org_x + sa_origin_x + sa_width) - (int16_t)ref_pic_ptr->width));
    }

    // Constrain x_HME_L1 to be a multiple of 8 (round down as cropping already performed)
    sa_width = (sa_width < 8) ? sa_width : sa_width & ~0x07;

    // Correct the top edge of the Search Area if it is not on the reference picture
    if (((org_y + sa_origin_y) < -pad_height)) {
        sa_origin_y = -pad_height - org_y;
        sa_height   = sa_height - (-pad_height - (org_y + sa_origin_y));
    }

    // Correct the bottom edge of the Search Area if its not on the reference picture
    if (((org_y + sa_origin_y) > (int16_t)ref_pic_ptr->height - 1)) {
        sa_origin_y = sa_origin_y - ((org_y + sa_origin_y) - ((int16_t)ref_pic_ptr->height - 1));
    }

    if ((org_y + sa_origin_y + sa_height > (int16_t)ref_pic_ptr->height)) {
        sa_height = MAX(1, sa_height - ((org_y + sa_origin_y + sa_height) - (int16_t)ref_pic_ptr->height));
    }

    // Move to the top left of the search region
    int16_t x_top_left_search_region = (org_x) + sa_origin_x;
    int16_t y_top_left_search_region = (org_y) + sa_origin_y;
    int32_t search_region_index      = x_top_left_search_region + y_top_left_search_region * ref_pic_ptr->y_stride;

    // Put the first search location into level2 results
    svt_sad_loop_kernel(
        me_ctx->b64_src_ptr,
        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? me_ctx->b64_src_stride : me_ctx->b64_src_stride * 2,
        &ref_pic_ptr->y_buffer[search_region_index],
        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? ref_pic_ptr->y_stride : ref_pic_ptr->y_stride * 2,
        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? block_height : block_height >> 1,
        block_width,
        /* results */
        best_sad,
        hme_l2_sc_x,
        hme_l2_sc_y,
        /* range */
        ref_pic_ptr->y_stride,
        0, // skip search line
        sa_width,
        sa_height);

    *best_sad = (me_ctx->hme_search_method == FULL_SAD_SEARCH)
        ? *best_sad
        : *best_sad * 2; // Multiply by 2 because considered only ever other line
    *hme_l2_sc_x += sa_origin_x;
    *hme_l2_sc_y += sa_origin_y;

    return;
}

uint32_t check_00_center(PictureBufferDesc* ref_pic_ptr, MeContext* me_ctx, uint32_t sb_origin_x, uint32_t sb_origin_y,
                         uint32_t sb_width, uint32_t sb_height, int16_t* x_search_center, int16_t* y_search_center,
                         uint32_t zz_sad)

{
    uint64_t zero_mv_sad, hme_mv_sad;
    uint64_t hme_mv_cost, zero_mv_cost, search_center_cost;
    int16_t  org_x         = (int16_t)sb_origin_x;
    int16_t  org_y         = (int16_t)sb_origin_y;
    uint32_t subsample_sad = 1;
    int16_t  pad_width     = (int16_t)BLOCK_SIZE_64 - 1;
    int16_t  pad_height    = (int16_t)BLOCK_SIZE_64 - 1;

    int32_t search_region_index = org_x + (org_y)*ref_pic_ptr->y_stride;
    if (me_ctx->me_early_exit_th) {
        zero_mv_sad = zz_sad;
    } else {
        zero_mv_sad = svt_nxm_sad_kernel(me_ctx->b64_src_ptr,
                                         me_ctx->b64_src_stride << subsample_sad,
                                         &(ref_pic_ptr->y_buffer[search_region_index]),
                                         ref_pic_ptr->y_stride << subsample_sad,
                                         sb_height >> subsample_sad,
                                         sb_width);
    }

    zero_mv_sad = zero_mv_sad << subsample_sad;

    // FIX
    // Correct the left edge of the Search Area if it is not on the reference
    // Picture
    *x_search_center = ((org_x + *x_search_center) < -pad_width) ? -pad_width - org_x : *x_search_center;
    // Correct the right edge of the Search Area if its not on the reference
    // Picture
    *x_search_center = ((org_x + *x_search_center) > (int16_t)ref_pic_ptr->width - 1)
        ? *x_search_center - ((org_x + *x_search_center) - ((int16_t)ref_pic_ptr->width - 1))
        : *x_search_center;
    // Correct the top edge of the Search Area if it is not on the reference
    // Picture
    *y_search_center = ((org_y + *y_search_center) < -pad_height) ? -pad_height - org_y : *y_search_center;
    // Correct the bottom edge of the Search Area if its not on the reference
    // Picture
    *y_search_center = ((org_y + *y_search_center) > (int16_t)ref_pic_ptr->height - 1)
        ? *y_search_center - ((org_y + *y_search_center) - ((int16_t)ref_pic_ptr->height - 1))
        : *y_search_center;
    ///

    zero_mv_cost        = zero_mv_sad << 8;
    search_region_index = (int16_t)(org_x) + *x_search_center +
        ((int16_t)(org_y) + *y_search_center) * ref_pic_ptr->y_stride;

    hme_mv_sad = svt_nxm_sad_kernel(me_ctx->b64_src_ptr,
                                    me_ctx->b64_src_stride << subsample_sad,
                                    &(ref_pic_ptr->y_buffer[search_region_index]),
                                    ref_pic_ptr->y_stride << subsample_sad,
                                    sb_height >> subsample_sad,
                                    sb_width);

    hme_mv_sad         = hme_mv_sad << subsample_sad;
    hme_mv_cost        = hme_mv_sad << 8;
    search_center_cost = MIN(zero_mv_cost, hme_mv_cost);

    *x_search_center = (search_center_cost == zero_mv_cost) ? 0 : *x_search_center;
    *y_search_center = (search_center_cost == zero_mv_cost) ? 0 : *y_search_center;
    return (uint32_t)hme_mv_sad;
}

// get ME references based on level:
// level: 0 => sixteenth, 1 => quarter, 2 => original

static PictureBufferDesc* get_me_reference(PictureParentControlSet* pcs, MeContext* me_ctx, int ref, uint8_t level,
                                           uint16_t* dist, uint16_t input_width, uint16_t input_height) {
    PictureBufferDesc* ref_pic_ptr;
    ref_pic_ptr = level == 0 ? me_ctx->me_ds_ref_array[ref].sixteenth_picture_ptr
        : level == 1         ? me_ctx->me_ds_ref_array[ref].quarter_picture_ptr
                             : me_ctx->me_ds_ref_array[ref].picture_ptr;

    if ((input_width >> (2 - level)) != ref_pic_ptr->width || (input_height >> (2 - level)) != ref_pic_ptr->height) {
        SVT_WARN("picture %3llu: HME level%d resolution mismatch! input (%dx%d) != (%dx%d) pa ref. \n",
                 pcs->picture_number,
                 level,
                 input_width >> (2 - level),
                 input_height >> (2 - level),
                 ref_pic_ptr->width,
                 ref_pic_ptr->height);
    }

    *dist = (int16_t)ABS((int64_t)pcs->picture_number - (int64_t)me_ctx->me_ds_ref_array[ref].picture_number);
    // An inter-view reference (same time instant) would collapse the search areas
    if (*dist == 0 && me_ctx->iv_pseudo_dist) {
        *dist = me_ctx->iv_pseudo_dist;
    }
    return ref_pic_ptr;
}

// factor to slowdown the ME search region growth to MAX
uint16_t svt_aom_get_scaled_picture_distance(uint16_t dist) {
    return DIVIDE_AND_CEIL(dist * 5, 8);
}

static const double search_area_multipliers[3][5] = {
    {1.0, 1.0, 3.0, 4.0, 5.0}, /* boost=1 */
    {1.0, 1.0, 2.5, 3.5, 4.5}, /* boost=2 */
    {1.0, 1.0, 2.0, 2.5, 3.5} /* boost=3 */
};

static void apply_me_sa_boost(int16_t* width, int16_t* height, uint64_t hme_sad, int sc_class_me_boost) {
    int index;
    if (hme_sad > 4 * 64 * 64) {
        index = 4;
    } else if (hme_sad > 3 * 64 * 64) {
        index = 3;
    } else if (hme_sad > 2 * 64 * 64) {
        index = 2;
    } else {
        index = 0;
    }

    const double mult = search_area_multipliers[sc_class_me_boost - 1][index];

    *width  = (int16_t)(*width * mult);
    *height = (int16_t)(*height * mult);
}

/*******************************************
 *   performs integer search motion estimation for
 all avaiable references frames
 *******************************************/
static void integer_search_b64(PictureParentControlSet* pcs, MeContext* me_ctx, uint32_t b64_origin_x,
                               uint32_t b64_origin_y, PictureBufferDesc* input_ptr) {
    int16_t  picture_width  = pcs->aligned_width;
    int16_t  picture_height = pcs->aligned_height;
    uint32_t b64_width      = me_ctx->b64_width;
    uint32_t b64_height     = me_ctx->b64_height;
    int16_t  pad_width      = (int16_t)BLOCK_SIZE_64 - 1;
    int16_t  pad_height     = (int16_t)BLOCK_SIZE_64 - 1;
    int16_t  org_x          = (int16_t)b64_origin_x;
    int16_t  org_y          = (int16_t)b64_origin_y;
    int16_t  x_search_area_origin;
    int16_t  y_search_area_origin;
    int16_t  x_top_left_search_region;
    int16_t  y_top_left_search_region;
    int32_t  search_region_index;

    // Uni-Prediction motion estimation loop
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        uint16_t           dist        = 0;
        PictureBufferDesc* ref_pic_ptr = get_me_reference(
            pcs, me_ctx, ref, 2, &dist, input_ptr->width, input_ptr->height);
        // Get hme results
        if (me_ctx->search_results[ref].do_ref == 0) {
            continue; //so will not get ME results for those references.
        }
        int16_t x_search_center    = me_ctx->search_results[ref].hme_sc_x;
        int16_t y_search_center    = me_ctx->search_results[ref].hme_sc_y;
        int16_t search_area_width  = me_ctx->me_sa.sa_min.width;
        int16_t search_area_height = me_ctx->me_sa.sa_min.height;

        // factor to slowdown the ME search region growth to MAX
        if (me_ctx->me_type != ME_MCTF) {
            dist = svt_aom_get_scaled_picture_distance(dist);
        }
        search_area_width  = MIN((search_area_width * dist), me_ctx->me_sa.sa_max.width);
        search_area_height = MIN((search_area_height * dist), me_ctx->me_sa.sa_max.height);
        if (me_ctx->mv_based_sa_adj.enabled && (!me_ctx->mv_based_sa_adj.nearest_ref_only || ref < 2)) {
            if (ABS(x_search_center) > me_ctx->mv_based_sa_adj.mv_size_th) {
                search_area_width *= me_ctx->mv_based_sa_adj.sa_multiplier;
            }
            if (ABS(y_search_center) > me_ctx->mv_based_sa_adj.mv_size_th) {
                search_area_height *= me_ctx->mv_based_sa_adj.sa_multiplier;
            }
        }
        if (me_ctx->sc_class_me_boost &&
            (pcs->ahd_error == (uint32_t)~0 || // Use ahd_error only when it is derived
             pcs->ahd_error <
                 ((((20 * pcs->enhanced_pic->width * pcs->enhanced_pic->height) / 128)) *
                  (uint32_t)(INPUT_SIZE_COUNT -
                             pcs->input_resolution)))) { // Only if there are low temporal variations between frames
            const uint64_t hme_sad = me_ctx->search_results[ref].hme_sad;
            apply_me_sa_boost(&search_area_width, &search_area_height, hme_sad, me_ctx->sc_class_me_boost);
        }
        // Constrain x_ME to be a multiple of 8 (round up)
        // Update ME search reagion size based on hme-data
        search_area_width  = (MAX(1, (search_area_width / me_ctx->reduce_me_sr_divisor[ref])) + 7) & ~0x07;
        search_area_height = MAX(3, (search_area_height / me_ctx->reduce_me_sr_divisor[ref]));
        int16_t  search_area_height_before_sr_reduction = search_area_height;
        uint64_t best_hme_sad                           = (uint64_t)~0;
        if (me_ctx->me_early_exit_th) {
            if (me_ctx->zz_sad[ref] < (me_ctx->me_early_exit_th / 6)) {
                search_area_width  = 1;
                search_area_height = 1;
            }
        } else {
            uint8_t hme_is_accuarte = 1;
            if ((x_search_center != 0 || y_search_center != 0) && (me_ctx->is_ref == true)) {
                best_hme_sad = check_00_center(ref_pic_ptr,
                                               me_ctx,
                                               b64_origin_x,
                                               b64_origin_y,
                                               b64_width,
                                               b64_height,
                                               &x_search_center,
                                               &y_search_center,
                                               me_ctx->zz_sad[ref]);

                if (x_search_center == 0 && y_search_center == 0) {
                    hme_is_accuarte = 0;
                }
            }
            if (me_ctx->me_sr_adjustment_ctrls.enable_me_sr_adjustment == 2) {
                if ((hme_is_accuarte && (best_hme_sad < (24 * 24))) ||
                    (me_ctx->is_ref && me_ctx->search_results[ref].hme_sad < (24 * 24))) {
                    search_area_height = search_area_height / 2;
                }
                if (ref != 0) {
                    if (me_ctx->p_sb_best_sad[0][0] < 5000) {
                        if (search_area_height == search_area_height_before_sr_reduction) {
                            search_area_height = search_area_height >> 1;
                            search_area_width  = search_area_width >> 1;
                        }
                    }
                }
            }
        }
        svt_initialize_buffer_32bits(me_ctx->p_sb_best_sad[ref], 21, 1, MAX_SAD_VALUE);
        me_ctx->p_best_sad_64x64 = &(me_ctx->p_sb_best_sad[ref][ME_BLOCK_64x64]);
        me_ctx->p_best_sad_32x32 = &(me_ctx->p_sb_best_sad[ref][ME_BLOCK_32x32_0]);
        me_ctx->p_best_sad_16x16 = &(me_ctx->p_sb_best_sad[ref][ME_BLOCK_16x16_0]);
        me_ctx->p_best_sad_8x8   = &(me_ctx->p_sb_best_sad[ref][ME_BLOCK_8x8_0]);

        me_ctx->p_best_mv64x64 = &(me_ctx->p_sb_best_mv[ref][ME_BLOCK_64x64]);
        me_ctx->p_best_mv32x32 = &(me_ctx->p_sb_best_mv[ref][ME_BLOCK_32x32_0]);
        me_ctx->p_best_mv16x16 = &(me_ctx->p_sb_best_mv[ref][ME_BLOCK_16x16_0]);
        me_ctx->p_best_mv8x8   = &(me_ctx->p_sb_best_mv[ref][ME_BLOCK_8x8_0]);

        /* If search area is large enough, check the ME 8x8 SAD variance, and if low, reduce search area
        * (as the 64x64 MVs are likely good for all the 8x8 blocks that make it up).  If the search area
        * is already low, the overhead of searching one additional point will be high (and fruitless, since
        * the minimum search size that will be set by the 8x8 SAD variance algorithm is 8x3.
        */
        if (me_ctx->me_8x8_var_ctrls.enabled && (search_area_width * search_area_height > 24)) {
            x_search_area_origin     = x_search_center;
            y_search_area_origin     = y_search_center;
            x_top_left_search_region = (int16_t)(b64_origin_x) - (ME_FILTER_TAP >> 1) + x_search_area_origin;
            y_top_left_search_region = (int16_t)(b64_origin_y) - (ME_FILTER_TAP >> 1) + y_search_area_origin;
            search_region_index      = (x_top_left_search_region) + (y_top_left_search_region)*ref_pic_ptr->y_stride;
            me_ctx->integer_buffer_ptr[ref]       = &(ref_pic_ptr->y_buffer[search_region_index]);
            me_ctx->interpolated_full_stride[ref] = ref_pic_ptr->y_stride;

            open_loop_me_fullpel_search_sblock(me_ctx, ref, x_search_center, y_search_center, 1, 1);

            // Since only one point was searched, the 64x64 SAD will be the same as the sum of the 8x8 SADs
            // The probe bests include the centre MV cost; remove it
            const uint32_t c_centre          = me_mv_cost(me_ctx, x_search_center, y_search_center);
            const uint32_t mean_dist_8x8     = (me_ctx->p_best_sad_64x64[0] - c_centre) / 64;
            uint32_t       sum_ofsq_dist_8x8 = 0;
            for (unsigned i = 0; i < 64; i++) {
                const int32_t diff = ((int32_t)(me_ctx->p_best_sad_8x8[i] - c_centre) - (int32_t)mean_dist_8x8);
                sum_ofsq_dist_8x8 += diff * diff;
            }

            uint32_t me_8x8_cost_var = (uint32_t)(sum_ofsq_dist_8x8 / 64);

            if (me_8x8_cost_var > me_ctx->me_8x8_var_ctrls.me_sr_mult2_th) {
                search_area_width  = (MAX(1, search_area_width * 3 / 2) + 7) & ~0x7;
                search_area_height = MAX(1, search_area_height * 3 / 2);
            }

            if (me_8x8_cost_var < me_ctx->me_8x8_var_ctrls.me_sr_div4_th) {
                search_area_width  = (MAX(1, search_area_width >> 2) + 7) & ~0x7;
                search_area_height = MAX(1, search_area_height >> 2);
                search_area_height = MAX(3, search_area_height);
            } else if (me_8x8_cost_var < me_ctx->me_8x8_var_ctrls.me_sr_div2_th) {
                search_area_width  = (MIN(search_area_width, search_area_width >> 1) + 7) & ~0x7;
                search_area_height = MIN(search_area_height, search_area_height >> 1);
                search_area_height = MAX(3, search_area_height);
            }
        }
        x_search_area_origin = x_search_center - (search_area_width >> 1);
        y_search_area_origin = y_search_center - (search_area_height >> 1);

        // Correct the left edge of the Search Area if it is not on the
        // reference Picture
        x_search_area_origin = ((org_x + x_search_area_origin) < -pad_width) ? -pad_width - org_x
                                                                             : x_search_area_origin;
        search_area_width    = ((org_x + x_search_area_origin) < -pad_width)
            ? search_area_width - (-pad_width - (org_x + x_search_area_origin))
            : search_area_width;
        // Correct the right edge of the Search Area if its not on the
        // reference Picture
        x_search_area_origin = ((org_x + x_search_area_origin) > picture_width - 1)
            ? x_search_area_origin - ((org_x + x_search_area_origin) - (picture_width - 1))
            : x_search_area_origin;

        search_area_width = ((org_x + x_search_area_origin + search_area_width) > picture_width)
            ? MAX(1, search_area_width - ((org_x + x_search_area_origin + search_area_width) - picture_width))
            : search_area_width;

        // Constrain x_ME to be a multiple of 8 (round down as cropping
        // already performed)
        search_area_width = (search_area_width < 8) ? search_area_width : search_area_width & ~0x07;

        // Correct the top edge of the Search Area if it is not on the
        // reference Picture
        y_search_area_origin = ((org_y + y_search_area_origin) < -pad_height) ? -pad_height - org_y
                                                                              : y_search_area_origin;
        search_area_height   = ((org_y + y_search_area_origin) < -pad_height)
            ? search_area_height - (-pad_height - (org_y + y_search_area_origin))
            : search_area_height;
        // Correct the bottom edge of the Search Area if its not on the
        // reference Picture
        y_search_area_origin = ((org_y + y_search_area_origin) > picture_height - 1)
            ? y_search_area_origin - ((org_y + y_search_area_origin) - (picture_height - 1))
            : y_search_area_origin;
        search_area_height   = (org_y + y_search_area_origin + search_area_height > picture_height)
            ? MAX(1, search_area_height - ((org_y + y_search_area_origin + search_area_height) - picture_height))
            : search_area_height;

        x_top_left_search_region        = (int16_t)(b64_origin_x) - (ME_FILTER_TAP >> 1) + x_search_area_origin;
        y_top_left_search_region        = (int16_t)(b64_origin_y) - (ME_FILTER_TAP >> 1) + y_search_area_origin;
        search_region_index             = (x_top_left_search_region) + (y_top_left_search_region)*ref_pic_ptr->y_stride;
        me_ctx->integer_buffer_ptr[ref] = &(ref_pic_ptr->y_buffer[search_region_index]);
        me_ctx->interpolated_full_stride[ref] = ref_pic_ptr->y_stride;

        // Move to the top left of the search region
        x_top_left_search_region = (int16_t)(b64_origin_x) + x_search_area_origin;
        y_top_left_search_region = (int16_t)(b64_origin_y) + y_search_area_origin;
        open_loop_me_fullpel_search_sblock(
            me_ctx, ref, x_search_area_origin, y_search_area_origin, search_area_width, search_area_height);
        // back to pure SAD for the ME consumers
        if (me_ctx->me_mv_sad_per_bit) {
            me_mv_cost_remove(me_ctx, ref);
        }
    }
}

/*
  using previous stage ME results (Integer Search) for each reference
  frame. keep only the references that are close to the best reference.
*/
static void me_prune_ref(MeContext* me_ctx) {
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        me_ctx->search_results[ref].hme_sad = 0;
        // Get hme results
        if (me_ctx->search_results[ref].do_ref == 0) {
            me_ctx->search_results[ref].hme_sad = MAX_SAD_VALUE * 64;
            continue;
        }
        me_ctx->p_best_sad_8x8 = &(me_ctx->p_sb_best_sad[ref][ME_BLOCK_8x8_0]);
        // 8x8   [64 partitions]
        for (uint32_t pu_index = 0; pu_index < 64; ++pu_index) {
            uint32_t idx = tab8x8[pu_index];
            me_ctx->search_results[ref].hme_sad += me_ctx->p_best_sad_8x8[idx];
        }
    }

    uint16_t prune_ref_th = me_ctx->me_hme_prune_ctrls.prune_ref_if_me_sad_dev_bigger_than_th;
    if (me_ctx->me_hme_prune_ctrls.enable_me_hme_ref_pruning && prune_ref_th != (uint16_t)~0) {
        uint64_t best = (uint64_t)~0;
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (me_ctx->search_results[ref].hme_sad < best) {
                best = me_ctx->search_results[ref].hme_sad;
            }
        }
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            // Never prune ref_idx 0 (nearest ref) of either list
            if (ref < 2) {
                continue;
            }
            // Prune references based on ME sad
            if ((me_ctx->search_results[ref].hme_sad - best) * 100 > (prune_ref_th * best)) {
                me_ctx->search_results[ref].do_ref = 0;
            }
        }
    }
}

/* perform  motion search over a given search area*/
static void prehme_core(MeContext* me_ctx, int16_t org_x, int16_t org_y, uint32_t sb_width, uint32_t sb_height,
                        PictureBufferDesc* sixteenth_ref_pic_ptr, SearchInfo* prehme_data) {
    int16_t x_top_left_search_region;
    int16_t y_top_left_search_region;
    int32_t search_region_index;

    int16_t pad_width  = (int16_t)(sixteenth_ref_pic_ptr->border) - 1;
    int16_t pad_height = (int16_t)(sixteenth_ref_pic_ptr->border) - 1;

    int16_t search_area_width  = prehme_data->sa.width;
    int16_t search_area_height = prehme_data->sa.height;

    int16_t x_search_area_origin = -(int16_t)(search_area_width >> 1);
    int16_t y_search_area_origin = -(int16_t)(search_area_height >> 1);

    // Correct the left edge of the Search Area if it is not on the reference Picture
    x_search_area_origin = ((org_x + x_search_area_origin) < -pad_width) ? -pad_width - org_x : x_search_area_origin;

    search_area_width = ((org_x + x_search_area_origin) < -pad_width)
        ? search_area_width - (-pad_width - (org_x + x_search_area_origin))
        : search_area_width;

    // Correct the right edge of the Search Area if its not on the reference Picture
    x_search_area_origin = ((org_x + x_search_area_origin) > (int16_t)sixteenth_ref_pic_ptr->width - 1)
        ? x_search_area_origin - ((org_x + x_search_area_origin) - ((int16_t)sixteenth_ref_pic_ptr->width - 1))
        : x_search_area_origin;

    search_area_width = ((org_x + x_search_area_origin + search_area_width) > (int16_t)sixteenth_ref_pic_ptr->width)
        ? MAX(1,
              search_area_width -
                  ((org_x + x_search_area_origin + search_area_width) - (int16_t)sixteenth_ref_pic_ptr->width))
        : search_area_width;

    // Correct the top edge of the Search Area if it is not on the reference Picture
    y_search_area_origin = ((org_y + y_search_area_origin) < -pad_height) ? -pad_height - org_y : y_search_area_origin;

    search_area_height = ((org_y + y_search_area_origin) < -pad_height)
        ? search_area_height - (-pad_height - (org_y + y_search_area_origin))
        : search_area_height;

    // Correct the bottom edge of the Search Area if its not on the reference Picture
    y_search_area_origin = ((org_y + y_search_area_origin) > (int16_t)sixteenth_ref_pic_ptr->height - 1)
        ? y_search_area_origin - ((org_y + y_search_area_origin) - ((int16_t)sixteenth_ref_pic_ptr->height - 1))
        : y_search_area_origin;

    search_area_height = (org_y + y_search_area_origin + search_area_height > (int16_t)sixteenth_ref_pic_ptr->height)
        ? MAX(1,
              search_area_height -
                  ((org_y + y_search_area_origin + search_area_height) - (int16_t)sixteenth_ref_pic_ptr->height))
        : search_area_height;

    x_top_left_search_region = (org_x) + x_search_area_origin;
    y_top_left_search_region = (org_y) + y_search_area_origin;
    search_region_index      = x_top_left_search_region + y_top_left_search_region * sixteenth_ref_pic_ptr->y_stride;

    svt_sad_loop_kernel(&me_ctx->sixteenth_b64_buffer[0],
                        me_ctx->hme_search_method == FULL_SAD_SEARCH ? me_ctx->sixteenth_b64_buffer_stride
                                                                     : me_ctx->sixteenth_b64_buffer_stride * 2,
                        &sixteenth_ref_pic_ptr->y_buffer[search_region_index],
                        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? sixteenth_ref_pic_ptr->y_stride
                                                                       : sixteenth_ref_pic_ptr->y_stride * 2,
                        (me_ctx->hme_search_method == FULL_SAD_SEARCH) ? sb_height : sb_height >> 1,
                        sb_width,
                        /* results */
                        &prehme_data->sad,
                        // TODO: Update func to take Mv type since MVs are now int32_t
                        (int16_t*)&prehme_data->best_mv.x,
                        (int16_t*)&prehme_data->best_mv.y,
                        sixteenth_ref_pic_ptr->y_stride,
                        me_ctx->prehme_ctrl.skip_search_line,
                        search_area_width,
                        search_area_height);

    prehme_data->sad = (me_ctx->hme_search_method == FULL_SAD_SEARCH)
        ? prehme_data->sad
        : prehme_data->sad * 2; // Multiply by 2 because considered only ever other line
    prehme_data->best_mv.x += x_search_area_origin;
    prehme_data->best_mv.x *= 4; // Multiply by 4 because operating on 1/4 resolution
    prehme_data->best_mv.y += y_search_area_origin;
    prehme_data->best_mv.y *= 4; // Multiply by 4 because operating on 1/4 resolution
    prehme_data->valid = 1;
    return;
}

static uint32_t get_zz_sad(PictureBufferDesc* ref_pic_ptr, MeContext* me_ctx, uint32_t sb_origin_x,
                           uint32_t sb_origin_y, uint32_t sb_width, uint32_t sb_height)

{
    uint32_t zero_mv_sad;
    int16_t  org_x         = (int16_t)sb_origin_x;
    int16_t  org_y         = (int16_t)sb_origin_y;
    uint32_t subsample_sad = 1;

    int32_t search_region_index = org_x + (org_y)*ref_pic_ptr->y_stride;

    zero_mv_sad = svt_nxm_sad_kernel(me_ctx->b64_src_ptr,
                                     me_ctx->b64_src_stride << subsample_sad,
                                     &(ref_pic_ptr->y_buffer[search_region_index]),
                                     ref_pic_ptr->y_stride << subsample_sad,
                                     sb_height >> subsample_sad,
                                     sb_width);

    zero_mv_sad = zero_mv_sad << subsample_sad;

    return zero_mv_sad;
}

// Determine if pre-HME for the current picture and search region should be skipped.
// Return 1 if can early exit (i.e. skip pre-hme for current frame and search region)
// Return 0 if can't skip
static bool check_prehme_early_exit(MeContext* me_ctx, uint32_t ref, uint8_t sr_i) {
    SearchInfo* prehme_data = &me_ctx->prehme_data[ref][sr_i];

    if (me_ctx->me_early_exit_th) {
        if (me_ctx->zz_sad[ref] < me_ctx->me_early_exit_th) {
            prehme_data->best_mv.as_int = 0;
            prehme_data->sad            = 0;
            prehme_data->valid          = 1;
            return 1;
        }
    }
    return 0;
}

/* Perform Pre-HME for one Block 64x64*/
static void prehme_b64(PictureParentControlSet* pcs, uint32_t org_x, uint32_t org_y, MeContext* me_ctx,
                       PictureBufferDesc* input_ptr) {
    const uint32_t block_width  = me_ctx->b64_width;
    const uint32_t block_height = me_ctx->b64_height;
    uint32_t       best_sad     = MAX_U32;

    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        uint16_t           dist              = 0;
        PictureBufferDesc* sixteenth_ref_pic = get_me_reference(
            pcs, me_ctx, ref, 0, &dist, input_ptr->width, input_ptr->height);

        uint32_t hme_sr_factor = svt_aom_get_scaled_picture_distance(dist);

        for (uint8_t sr_i = 0; sr_i < SEARCH_REGION_COUNT; sr_i++) {
            if (check_prehme_early_exit(me_ctx, ref, sr_i)) {
                continue;
            }

            SearchInfo* prehme_data = &me_ctx->prehme_data[ref][sr_i];
            if (!me_ctx->search_results[ref].do_ref) {
                prehme_data->best_mv.as_int = 0;
                prehme_data->sad            = MAX_U32;
                continue;
            }
            prehme_data->sa.width  = MIN((me_ctx->prehme_ctrl.prehme_sa_cfg[sr_i].sa_min.width * hme_sr_factor),
                                         me_ctx->prehme_ctrl.prehme_sa_cfg[sr_i].sa_max.width);
            prehme_data->sa.height = MIN((me_ctx->prehme_ctrl.prehme_sa_cfg[sr_i].sa_min.height * hme_sr_factor),
                                         me_ctx->prehme_ctrl.prehme_sa_cfg[sr_i].sa_max.height);

            prehme_core(me_ctx,
                        ((int16_t)org_x) >> 2,
                        ((int16_t)org_y) >> 2,
                        block_width >> 2,
                        block_height >> 2,
                        sixteenth_ref_pic,
                        prehme_data);
            me_ctx->performed_phme[ref][sr_i] = 1;
        }
        uint32_t min_sad = (uint32_t)MIN(me_ctx->prehme_data[ref][0].sad, me_ctx->prehme_data[ref][1].sad);
        best_sad         = MIN(best_sad, min_sad);
    } // End ref pic loop

    if (me_ctx->temporal_layer_index > 0 && best_sad < me_ctx->me_hme_prune_ctrls.phme_sad_th) {
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (!me_ctx->search_results[ref].do_ref) {
                continue;
            }
            if (ref < 2) {
                continue;
            }

            const uint32_t prhme_th   = me_ctx->me_hme_prune_ctrls.phme_sad_pct;
            uint32_t       prehme_sad = (uint32_t)MIN(me_ctx->prehme_data[ref][0].sad, me_ctx->prehme_data[ref][1].sad);
            if ((prehme_sad - best_sad) * 100 > (prhme_th * best_sad)) {
                me_ctx->search_results[ref].do_ref = 0;
            }
        }
    }
}

// Set the HME L0 search area.  Perform scaling based on list index and ref index.
// HME L0 search area should be the same for each search region
static void get_hme_l0_search_area(MeContext* me_ctx, int ref, uint16_t dist, int16_t* sa_width, int16_t* sa_height) {
    // Reduce HME search area for higher ref indices
    if (me_ctx->me_sr_adjustment_ctrls.enable_me_sr_adjustment &&
        me_ctx->me_sr_adjustment_ctrls.distance_based_hme_resizing) {
        uint8_t is_hor   = 1;
        uint8_t is_ver   = 1;
        uint8_t is_still = 0;

        if (me_ctx->reduce_hme_l0_sr_th_min && me_ctx->reduce_hme_l0_sr_th_max) {
            if (ref != 0) {
                int16_t l0_mvx = me_ctx->x_hme_level0_search_center[0][0 /*quadrant-x*/][0 /*quadrant-y*/];
                int16_t l0_mvy = me_ctx->y_hme_level0_search_center[0][0 /*quadrant-x*/][0 /*quadrant-y*/];

                // Determine whether the computed motion from list0/ref_index0 is in vertical or horizintal direction
                is_ver   = ((ABS(l0_mvx) < me_ctx->reduce_hme_l0_sr_th_min) &&
                          (ABS(l0_mvy) > me_ctx->reduce_hme_l0_sr_th_max));
                is_hor   = ((ABS(l0_mvx) > me_ctx->reduce_hme_l0_sr_th_max) &&
                          (ABS(l0_mvy) < me_ctx->reduce_hme_l0_sr_th_min));
                is_still = ((ABS(l0_mvx) < (me_ctx->reduce_hme_l0_sr_th_min * 3)) &&
                            (ABS(l0_mvy) < (me_ctx->reduce_hme_l0_sr_th_min * 3)));
            }
        }

        uint8_t x_offset = 1;
        uint8_t y_offset = 1;
        if (!is_ver) {
            y_offset = 2;
        }
        if (!is_hor) {
            x_offset = 2;
        }

        if (me_ctx->me_sr_adjustment_ctrls.enable_me_sr_adjustment == 2) {
            if (is_still) {
                x_offset = 4;
                y_offset = 4;
            }
        }

        // ref index is used to scale the search area down for higher (i.e. less likely) ref indices
        me_ctx->hme_l0_sa.sa_min.width  = me_ctx->hme_l0_sa.sa_min.width / (x_offset + ref);
        me_ctx->hme_l0_sa.sa_min.height = me_ctx->hme_l0_sa.sa_min.height / (y_offset + ref);
        me_ctx->hme_l0_sa.sa_max.width  = me_ctx->hme_l0_sa.sa_max.width / (x_offset + ref);
        me_ctx->hme_l0_sa.sa_max.height = me_ctx->hme_l0_sa.sa_max.height / (y_offset + ref);
    }

    int32_t hme_sr_factor = svt_aom_get_scaled_picture_distance(dist);

    // Derive the search area width and height, rounding the width up to the nearest sixteenth
    int16_t search_area_width  = me_ctx->hme_l0_sa.sa_min.width / me_ctx->num_hme_sa_w;
    search_area_width          = (int16_t)MIN((((search_area_width * hme_sr_factor) + 15) & ~0x0F),
                                     (((me_ctx->hme_l0_sa.sa_max.width / me_ctx->num_hme_sa_w) + 15) & ~0x0F));
    int16_t search_area_height = me_ctx->hme_l0_sa.sa_min.height / me_ctx->num_hme_sa_h;
    search_area_height         = (int16_t)MIN((search_area_height * hme_sr_factor),
                                      me_ctx->hme_l0_sa.sa_max.height / me_ctx->num_hme_sa_h);

    *sa_width  = search_area_width;
    *sa_height = search_area_height;
}

//this functions returns the worst quadrant in terms of sad.
//it is implemented w/o for loops to get away from a VS2022 compiler issue.
//it then assumes a fixed quadrant sizes of 2 each direction.
static void get_worst_quadrant(MeContext* me_ctx, uint32_t ref, uint8_t* best_w, uint8_t* best_h) {
    if (me_ctx->num_hme_sa_w != 2 || me_ctx->num_hme_sa_h != 2) {
        svt_aom_assert_err(0, "update other quadrant sizes");
        return;
    }
    uint64_t max_sad = 0;

    if (me_ctx->hme_level0_sad[ref][0][0] > max_sad) {
        max_sad = me_ctx->hme_level0_sad[ref][0][0];
        *best_w = 0;
        *best_h = 0;
    }
    if (me_ctx->hme_level0_sad[ref][1][0] > max_sad) {
        max_sad = me_ctx->hme_level0_sad[ref][1][0];
        *best_w = 1;
        *best_h = 0;
    }
    if (me_ctx->hme_level0_sad[ref][0][1] > max_sad) {
        max_sad = me_ctx->hme_level0_sad[ref][0][1];
        *best_w = 0;
        *best_h = 1;
    }
    if (me_ctx->hme_level0_sad[ref][1][1] > max_sad) {
        *best_w = 1;
        *best_h = 1;
    }
}

/*******************************************
 * performs hierarchical ME level 0 for one 64x64 block (uni-prediction only)
 *******************************************/
static void hme_level0_b64(PictureParentControlSet* pcs, uint32_t org_x, uint32_t org_y, MeContext* me_ctx,
                           PictureBufferDesc* input_ptr) {
    const uint32_t block_width  = me_ctx->b64_width;
    const uint32_t block_height = me_ctx->b64_height;

    // store base HME sizes, to be used if using ref-index based HME resizing
    SearchAreaMinMax base_hme_sa;
    base_hme_sa.sa_min = (SearchArea){me_ctx->hme_l0_sa.sa_min.width, me_ctx->hme_l0_sa.sa_min.height};
    base_hme_sa.sa_max = (SearchArea){me_ctx->hme_l0_sa.sa_max.width, me_ctx->hme_l0_sa.sa_max.height};

    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        // If me_early_exit_th is enabled, skip HME L0 for the current block if the zero-zero SAD is low
        if (me_ctx->me_early_exit_th) {
            if (me_ctx->zz_sad[ref] < (me_ctx->me_early_exit_th >> 2)) {
                for (uint32_t sr_idx_y = 0; sr_idx_y < me_ctx->num_hme_sa_h; sr_idx_y++) {
                    for (uint32_t sr_idx_x = 0; sr_idx_x < me_ctx->num_hme_sa_w; sr_idx_x++) {
                        me_ctx->x_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                        me_ctx->y_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                        me_ctx->hme_level0_sad[ref][sr_idx_x][sr_idx_y]             = 0;
                    }
                }
                continue;
            }
        }
        if (me_ctx->prev_me_stage_based_exit_th) {
            uint8_t sr_i = me_ctx->prehme_data[ref][0].sad <= me_ctx->prehme_data[ref][1].sad ? 0 : 1;
            if (me_ctx->performed_phme[ref][sr_i]) {
                if (me_ctx->prehme_data[ref][sr_i].sad < (me_ctx->prev_me_stage_based_exit_th >> 4)) {
                    for (uint32_t sr_idx_y = 0; sr_idx_y < me_ctx->num_hme_sa_h; sr_idx_y++) {
                        for (uint32_t sr_idx_x = 0; sr_idx_x < me_ctx->num_hme_sa_w; sr_idx_x++) {
                            me_ctx->x_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] =
                                me_ctx->prehme_data[ref][sr_i].best_mv.x;
                            me_ctx->y_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] =
                                me_ctx->prehme_data[ref][sr_i].best_mv.y;
                            me_ctx->hme_level0_sad[ref][sr_idx_x][sr_idx_y] = me_ctx->prehme_data[ref][sr_i].sad;
                        }
                    }
                    continue;
                }
            }
        }

        if (!me_ctx->search_results[ref].do_ref) {
            for (uint32_t sr_idx_y = 0; sr_idx_y < me_ctx->num_hme_sa_h; sr_idx_y++) {
                for (uint32_t sr_idx_x = 0; sr_idx_x < me_ctx->num_hme_sa_w; sr_idx_x++) {
                    me_ctx->x_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                    me_ctx->y_hme_level0_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                    me_ctx->hme_level0_sad[ref][sr_idx_x][sr_idx_y]             = MAX_U32;
                }
            }
            continue;
        }
        // Get the sixteenth downsampled reference picture
        uint16_t           dist              = 0;
        PictureBufferDesc* sixteenth_ref_pic = get_me_reference(
            pcs, me_ctx, ref, 0, &dist, input_ptr->width, input_ptr->height);

        // Get the HME L0 search dimensions for the current frame
        int16_t sa_width = 0, sa_height = 0;
        get_hme_l0_search_area(me_ctx, ref, dist, &sa_width, &sa_height);
        HmeWindow windows[SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT * SVT_HME_SEARCH_AREA_ROW_MAX_COUNT];
        unsigned  count = 0;
        for (uint8_t sr_h = 0; sr_h < me_ctx->num_hme_sa_h; sr_h++) {
            for (uint8_t sr_w = 0; sr_w < me_ctx->num_hme_sa_w; sr_w++) {
                windows[count++] = hme_level_0(me_ctx,
                                               ((int16_t)org_x) >> 2,
                                               ((int16_t)org_y) >> 2,
                                               sa_width,
                                               sa_height,
                                               sixteenth_ref_pic,
                                               sr_w,
                                               sr_h,
                                               &(me_ctx->hme_level0_sad[ref][sr_w][sr_h]),
                                               &(me_ctx->x_hme_level0_search_center[ref][sr_w][sr_h]),
                                               &(me_ctx->y_hme_level0_search_center[ref][sr_w][sr_h]));
            }
        }

        unsigned step = me_ctx->hme_search_method == FULL_SAD_SEARCH ? 1 : 2;
        unsigned w = block_width >> 2, h = (block_height >> 2) / step;
        bool     dispatched = false;
#ifdef SVT_AV2_VULKAN
        dispatched = dispatch_hme(me_ctx, windows, count, w, h, step);
#endif
        for (unsigned i = 0; i < count; i++) {
            HmeWindow a = windows[i];
            if (!dispatched) {
                svt_sad_loop_kernel(me_ctx->sixteenth_b64_buffer,
                                    me_ctx->sixteenth_b64_buffer_stride * step,
                                    a.ref,
                                    a.stride * step,
                                    h,
                                    w,
                                    a.sad,
                                    a.x,
                                    a.y,
                                    a.stride,
                                    0,
                                    a.nx,
                                    a.ny);
            }
            *a.sad *= step;
            *a.x = (int16_t)((*a.x + a.ox) * 4);
            *a.y = (int16_t)((*a.y + a.oy) * 4);
        }
        // reset base HME area
        if (me_ctx->me_sr_adjustment_ctrls.enable_me_sr_adjustment &&
            me_ctx->me_sr_adjustment_ctrls.distance_based_hme_resizing) {
            me_ctx->hme_l0_sa.sa_min = base_hme_sa.sa_min;
            me_ctx->hme_l0_sa.sa_max = base_hme_sa.sa_max;
        }

        if (me_ctx->prehme_ctrl.enable) {
            //get the worst quadrant
            uint8_t sr_h_max = 0, sr_w_max = 0;
            get_worst_quadrant(me_ctx, ref, &sr_w_max, &sr_h_max);

            uint8_t sr_i = me_ctx->prehme_data[ref][0].sad <= me_ctx->prehme_data[ref][1].sad ? 0 : 1;
            //replace worst with pre-hme
            if (me_ctx->prehme_data[ref][sr_i].sad < me_ctx->hme_level0_sad[ref][sr_w_max][sr_h_max]) {
                me_ctx->hme_level0_sad[ref][sr_w_max][sr_h_max] = me_ctx->prehme_data[ref][sr_i].sad;

                me_ctx->x_hme_level0_search_center[ref][sr_w_max][sr_h_max] = me_ctx->prehme_data[ref][sr_i].best_mv.x;

                me_ctx->y_hme_level0_search_center[ref][sr_w_max][sr_h_max] = me_ctx->prehme_data[ref][sr_i].best_mv.y;
            }
        }
    } // End ref pic loop
}

/*******************************************
 * performs hierarchical ME level 1 for one 64x64 block (uni-prediction only)
 *******************************************/
static void hme_level1_b64(PictureParentControlSet* pcs, uint32_t org_x, uint32_t org_y, MeContext* me_ctx,
                           PictureBufferDesc* input_ptr) {
    const uint32_t block_width  = me_ctx->b64_width;
    const uint32_t block_height = me_ctx->b64_height;

    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        uint16_t           dist            = 0;
        PictureBufferDesc* quarter_ref_pic = get_me_reference(
            pcs, me_ctx, ref, 1, &dist, input_ptr->width, input_ptr->height);

        // If me_early_exit_th is enabled, skip HME L0 for the current block if the zero-zero SAD is low
        if (me_ctx->me_early_exit_th) {
            if (me_ctx->zz_sad[ref] < (me_ctx->me_early_exit_th >> 2)) {
                for (uint32_t sr_idx_y = 0; sr_idx_y < me_ctx->num_hme_sa_h; sr_idx_y++) {
                    for (uint32_t sr_idx_x = 0; sr_idx_x < me_ctx->num_hme_sa_w; sr_idx_x++) {
                        me_ctx->x_hme_level1_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                        me_ctx->y_hme_level1_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                        me_ctx->hme_level1_sad[ref][sr_idx_x][sr_idx_y]             = 0;
                    }
                }
                continue;
            }
        }
        if (!me_ctx->search_results[ref].do_ref) {
            for (uint32_t sr_idx_y = 0; sr_idx_y < me_ctx->num_hme_sa_h; sr_idx_y++) {
                for (uint32_t sr_idx_x = 0; sr_idx_x < me_ctx->num_hme_sa_w; sr_idx_x++) {
                    me_ctx->x_hme_level1_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                    me_ctx->y_hme_level1_search_center[ref][sr_idx_x][sr_idx_y] = 0;
                    me_ctx->hme_level1_sad[ref][sr_idx_x][sr_idx_y]             = MAX_U32;
                }
            }
            continue;
        }
        for (uint8_t sr_h = 0; sr_h < me_ctx->num_hme_sa_h; sr_h++) {
            for (uint8_t sr_w = 0; sr_w < me_ctx->num_hme_sa_w; sr_w++) {
                if (me_ctx->prev_me_stage_based_exit_th) {
                    if (me_ctx->hme_level0_sad[ref][sr_w][sr_h] < (me_ctx->prev_me_stage_based_exit_th >> 5)) {
                        me_ctx->x_hme_level1_search_center[ref][sr_w][sr_h] =
                            me_ctx->x_hme_level0_search_center[ref][sr_w][sr_h];
                        me_ctx->y_hme_level1_search_center[ref][sr_w][sr_h] =
                            me_ctx->y_hme_level0_search_center[ref][sr_w][sr_h];
                        me_ctx->hme_level1_sad[ref][sr_w][sr_h] = me_ctx->hme_level0_sad[ref][sr_w][sr_h];
                        continue;
                    }
                }

                hme_level_1(me_ctx,
                            ((int16_t)org_x) >> 1,
                            ((int16_t)org_y) >> 1,
                            block_width >> 1,
                            block_height >> 1,
                            quarter_ref_pic,
                            (int16_t)me_ctx->hme_l1_sa.width,
                            (int16_t)me_ctx->hme_l1_sa.height,
                            me_ctx->x_hme_level0_search_center[ref][sr_w][sr_h] >> 1,
                            me_ctx->y_hme_level0_search_center[ref][sr_w][sr_h] >> 1,
                            &(me_ctx->hme_level1_sad[ref][sr_w][sr_h]),
                            &(me_ctx->x_hme_level1_search_center[ref][sr_w][sr_h]),
                            &(me_ctx->y_hme_level1_search_center[ref][sr_w][sr_h]));
            }
        }
    } // End ref pic loop
}

/*******************************************
 * performs hierarchical ME level 2 for one 64x64 block (uni-prediction only)
 *******************************************/
static void hme_level2_b64(PictureParentControlSet* pcs, uint32_t org_x, uint32_t org_y, MeContext* me_ctx,
                           PictureBufferDesc* input_ptr) {
    const uint32_t block_width  = me_ctx->b64_width;
    const uint32_t block_height = me_ctx->b64_height;
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        uint16_t           dist    = 0;
        PictureBufferDesc* ref_pic = get_me_reference(pcs, me_ctx, ref, 2, &dist, input_ptr->width, input_ptr->height);

        for (uint8_t sr_h = 0; sr_h < me_ctx->num_hme_sa_h; sr_h++) {
            for (uint8_t sr_w = 0; sr_w < me_ctx->num_hme_sa_w; sr_w++) {
                if (me_ctx->prev_me_stage_based_exit_th) {
                    if (me_ctx->hme_level1_sad[ref][sr_w][sr_h] < (me_ctx->prev_me_stage_based_exit_th >> 2)) {
                        me_ctx->x_hme_level2_search_center[ref][sr_w][sr_h] =
                            me_ctx->x_hme_level1_search_center[ref][sr_w][sr_h];
                        me_ctx->y_hme_level2_search_center[ref][sr_w][sr_h] =
                            me_ctx->y_hme_level1_search_center[ref][sr_w][sr_h];
                        me_ctx->hme_level2_sad[ref][sr_w][sr_h] = me_ctx->hme_level1_sad[ref][sr_w][sr_h];
                        continue;
                    }
                }

                hme_level_2(me_ctx,
                            (int16_t)org_x,
                            (int16_t)org_y,
                            block_width,
                            block_height,
                            ref_pic,
                            (int16_t)me_ctx->hme_l2_sa.width,
                            (int16_t)me_ctx->hme_l2_sa.height,
                            me_ctx->x_hme_level1_search_center[ref][sr_w][sr_h],
                            me_ctx->y_hme_level1_search_center[ref][sr_w][sr_h],
                            &(me_ctx->hme_level2_sad[ref][sr_w][sr_h]),
                            &(me_ctx->x_hme_level2_search_center[ref][sr_w][sr_h]),
                            &(me_ctx->y_hme_level2_search_center[ref][sr_w][sr_h]));
            }
        }
    } // End ref pic loop
}

/*******************************************
 *   Set the final search centre
 *******************************************/

void set_final_search_centre_sb(PictureParentControlSet* pcs, MeContext* me_ctx) {
    UNUSED(pcs);
    // Hierarchical ME Search Center
    int16_t xHmeSearchCenter = 0;
    int16_t yHmeSearchCenter = 0;

    // Final ME Search Center
    int16_t x_search_center = 0;
    int16_t y_search_center = 0;

    // Search Center SADs
    uint64_t hmeMvSad = 0;
    // Configure HME level 0, level 1 and level 2 from static config parameters
    bool enable_hme_level0_flag = me_ctx->enable_hme_level0_flag;
    bool enable_hme_level1_flag = me_ctx->enable_hme_level1_flag;
    bool enable_hme_level2_flag = me_ctx->enable_hme_level2_flag;

    // Uni-Prediction motion estimation loop
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        if (me_ctx->enable_hme_flag) {
            // Hierarchical ME - Search Center
            if (enable_hme_level0_flag && !enable_hme_level1_flag && !enable_hme_level2_flag) {
                xHmeSearchCenter = me_ctx->x_hme_level0_search_center[ref][0][0];
                yHmeSearchCenter = me_ctx->y_hme_level0_search_center[ref][0][0];
                hmeMvSad         = me_ctx->hme_level0_sad[ref][0][0];

                uint32_t search_region_number_in_width  = 1;
                uint32_t search_region_number_in_height = 0;
                while (search_region_number_in_height < me_ctx->num_hme_sa_h) {
                    while (search_region_number_in_width < me_ctx->num_hme_sa_w) {
                        xHmeSearchCenter = (me_ctx->hme_level0_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->x_hme_level0_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : xHmeSearchCenter;
                        yHmeSearchCenter = (me_ctx->hme_level0_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->y_hme_level0_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : yHmeSearchCenter;
                        hmeMvSad         = (me_ctx->hme_level0_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->hme_level0_sad[ref][search_region_number_in_width][search_region_number_in_height]
                            : hmeMvSad;
                        search_region_number_in_width++;
                    }
                    search_region_number_in_width = 0;
                    search_region_number_in_height++;
                }
            }

            if (enable_hme_level1_flag && !enable_hme_level2_flag) {
                xHmeSearchCenter = me_ctx->x_hme_level1_search_center[ref][0][0];
                yHmeSearchCenter = me_ctx->y_hme_level1_search_center[ref][0][0];
                hmeMvSad         = me_ctx->hme_level1_sad[ref][0][0];

                uint32_t search_region_number_in_width  = 1;
                uint32_t search_region_number_in_height = 0;
                while (search_region_number_in_height < me_ctx->num_hme_sa_h) {
                    while (search_region_number_in_width < me_ctx->num_hme_sa_w) {
                        xHmeSearchCenter = (me_ctx->hme_level1_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->x_hme_level1_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : xHmeSearchCenter;
                        yHmeSearchCenter = (me_ctx->hme_level1_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->y_hme_level1_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : yHmeSearchCenter;
                        hmeMvSad         = (me_ctx->hme_level1_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->hme_level1_sad[ref][search_region_number_in_width][search_region_number_in_height]
                            : hmeMvSad;
                        search_region_number_in_width++;
                    }
                    search_region_number_in_width = 0;
                    search_region_number_in_height++;
                }
            }

            if (enable_hme_level2_flag) {
                xHmeSearchCenter = me_ctx->x_hme_level2_search_center[ref][0][0];
                yHmeSearchCenter = me_ctx->y_hme_level2_search_center[ref][0][0];
                hmeMvSad         = me_ctx->hme_level2_sad[ref][0][0];

                uint32_t search_region_number_in_width  = 1;
                uint32_t search_region_number_in_height = 0;
                while (search_region_number_in_height < me_ctx->num_hme_sa_h) {
                    while (search_region_number_in_width < me_ctx->num_hme_sa_w) {
                        xHmeSearchCenter = (me_ctx->hme_level2_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->x_hme_level2_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : xHmeSearchCenter;
                        yHmeSearchCenter = (me_ctx->hme_level2_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->y_hme_level2_search_center[ref][search_region_number_in_width]
                                                                [search_region_number_in_height]
                            : yHmeSearchCenter;
                        hmeMvSad         = (me_ctx->hme_level2_sad[ref][search_region_number_in_width]
                                                                  [search_region_number_in_height] < hmeMvSad)
                            ? me_ctx->hme_level2_sad[ref][search_region_number_in_width][search_region_number_in_height]
                            : hmeMvSad;
                        search_region_number_in_width++;
                    }
                    search_region_number_in_width = 0;
                    search_region_number_in_height++;
                }
            }

            x_search_center = xHmeSearchCenter;
            y_search_center = yHmeSearchCenter;
        }

        // search centre valid for all cases. (0,0) if hme not done.
        me_ctx->search_results[ref].hme_sc_x = x_search_center;
        me_ctx->search_results[ref].hme_sc_y = y_search_center;

        // this is not valid in all cases. only when HME is done, and when HMELevel2 is done
        me_ctx->search_results[ref].hme_sad = hmeMvSad;
    }
}

// Initialize zz SAD array
static void init_zz_sad(PictureParentControlSet* pcs, MeContext* me_ctx, uint32_t org_x, uint32_t org_y) {
    const uint32_t block_width  = me_ctx->b64_width;
    const uint32_t block_height = me_ctx->b64_height;
    uint32_t       best_zz_sad  = MAX_U32;
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        PictureBufferDesc* ref_pic = me_ctx->me_ds_ref_array[ref].picture_ptr;
        uint32_t           zz_sad  = get_zz_sad(ref_pic, me_ctx, org_x, org_y, block_width, block_height);
        //normalize for incomplete b64
        zz_sad              = (zz_sad * 64 * 64) / (block_width * block_height);
        me_ctx->zz_sad[ref] = zz_sad;
        best_zz_sad         = MIN(best_zz_sad, zz_sad);
    }
    const uint32_t zz_th = me_ctx->me_hme_prune_ctrls.zz_sad_th;
    if (me_ctx->temporal_layer_index > 0 && best_zz_sad < zz_th) {
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (ref < 2) {
                continue;
            }

            const uint32_t zz_sad_pct = me_ctx->me_hme_prune_ctrls.zz_sad_pct;
            if ((me_ctx->zz_sad[ref] - best_zz_sad) * 100 > (zz_sad_pct * best_zz_sad)) {
                me_ctx->search_results[ref].do_ref = 0;
            }
        }
    }

    const uint32_t safe_limit_zz_th = me_ctx->me_safe_limit_zz_th;
    if (safe_limit_zz_th) {
        bool me_safe_limit_refs = false;
        if (pcs->hierarchical_levels > 0 && me_ctx->num_of_ref_to_search > 1 &&
            pcs->temporal_layer_index >= pcs->hierarchical_levels && pcs->similar_brightness_refs &&
            me_ctx->zz_sad[0] < safe_limit_zz_th && me_ctx->zz_sad[1] < safe_limit_zz_th) {
            me_safe_limit_refs = true;
        }

        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (me_safe_limit_refs && ref > 1) {
                me_ctx->search_results[ref].do_ref = 0;
            }
        }
    }
}

/*******************************************
 * performs hierarchical ME for a 64x64 block for every ref frame
 *******************************************/
static void hme_b64(PictureParentControlSet* pcs, uint32_t org_x, uint32_t org_y, MeContext* me_ctx,
                    PictureBufferDesc* input_ptr) {
    // If needed, initialize the zz sad array
    if (me_ctx->me_early_exit_th || me_ctx->me_safe_limit_zz_th) {
        init_zz_sad(pcs, me_ctx, org_x, org_y);
    }

    if (me_ctx->prehme_ctrl.enable) {
        // perform pre-HME
        prehme_b64(pcs, org_x, org_y, me_ctx, input_ptr);
    }

    if (me_ctx->enable_hme_flag) {
        // perform hierarchical ME level 0
        if (me_ctx->enable_hme_level0_flag) {
            hme_level0_b64(pcs, org_x, org_y, me_ctx, input_ptr);
        }

        // perform hierarchical ME level 1
        if (me_ctx->enable_hme_level1_flag) {
            hme_level1_b64(pcs, org_x, org_y, me_ctx, input_ptr);
        }

        // perform hierarchical ME level 2
        if (me_ctx->enable_hme_level2_flag) {
            hme_level2_b64(pcs, org_x, org_y, me_ctx, input_ptr);
        }
    }

    // Set final MV centre
    set_final_search_centre_sb(pcs, me_ctx);

    if (me_ctx->me_type == ME_MCTF) {
        if (ABS(me_ctx->search_results[0].hme_sc_x) > ABS(me_ctx->search_results[0].hme_sc_y)) {
            me_ctx->tf_tot_horz_blks++;
        } else {
            me_ctx->tf_tot_vert_blks++;
        }
    }
}

static void hme_prune_ref_and_adjust_sr(MeContext* me_ctx) {
    uint16_t prune_ref_th = me_ctx->me_hme_prune_ctrls.prune_ref_if_hme_sad_dev_bigger_than_th;
    if (me_ctx->me_hme_prune_ctrls.enable_me_hme_ref_pruning && (prune_ref_th != (uint16_t)~0)) {
        uint64_t best = (uint64_t)~0;
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (me_ctx->search_results[ref].hme_sad < best) {
                best = me_ctx->search_results[ref].hme_sad;
            }
        }
        // Prune references based on HME sad
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            // Never prune ref_idx 0 (nearest ref) of either list
            if (ref < 2) {
                continue;
            }
            if ((me_ctx->search_results[ref].hme_sad - best) * 100 > (prune_ref_th * best)) {
                me_ctx->search_results[ref].do_ref = 0;
            }
        }
    }
    if (me_ctx->me_sr_adjustment_ctrls.enable_me_sr_adjustment) {
        uint16_t mv_length_th              = me_ctx->me_sr_adjustment_ctrls.reduce_me_sr_based_on_mv_length_th;
        uint16_t stationary_hme_sad_abs_th = me_ctx->me_sr_adjustment_ctrls.stationary_hme_sad_abs_th;
        uint16_t reduce_me_sr_based_on_hme_sad_abs_th =
            me_ctx->me_sr_adjustment_ctrls.reduce_me_sr_based_on_hme_sad_abs_th;
        // Reduce the ME search region if the hme sad is low
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            if (ABS(me_ctx->search_results[ref].hme_sc_x) <= mv_length_th &&
                ABS(me_ctx->search_results[ref].hme_sc_y) <= mv_length_th &&
                me_ctx->search_results[ref].hme_sad < stationary_hme_sad_abs_th) {
                me_ctx->reduce_me_sr_divisor[ref] = me_ctx->me_sr_adjustment_ctrls.stationary_me_sr_divisor;
            } else if (me_ctx->search_results[ref].hme_sad < reduce_me_sr_based_on_hme_sad_abs_th) {
                me_ctx->reduce_me_sr_divisor[ref] = me_ctx->me_sr_adjustment_ctrls.me_sr_divisor_for_low_hme_sad;
            }
        }
    }
}

static void construct_me_candidate_array(PictureParentControlSet* pcs, MeContext* me_ctx, uint32_t sb_index) {
    for (uint32_t n_idx = 0; n_idx < pcs->max_number_of_pus_per_sb; ++n_idx) {
        MeCandidate* me_candidate_array = &pcs->pa_me_data->me_results[sb_index][n_idx * pcs->pa_me_data->max_cand];
        for (int i = 0; i < pcs->av2_cm->ref_frames_info.num_total_refs; i++) {
            me_candidate_array[i].mv.as_int = ME_CAND_INVALID_MV;
        }
        uint8_t        blk_do_ref[INTER_REFS_PER_FRAME] = {0};
        uint32_t       current_to_best_dist_distance;
        const uint32_t me_prune_th  = me_ctx->prune_me_candidates_th; //to change to 32bit
        uint32_t       best_me_dist = (uint32_t)~0;

        // Determine the best ME distortion
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            blk_do_ref[ref] = me_ctx->search_results[ref].do_ref;
            if (blk_do_ref[ref] == 0) {
                continue;
            }

            best_me_dist = me_ctx->p_sb_best_sad[ref][n_idx] < best_me_dist ? me_ctx->p_sb_best_sad[ref][n_idx]
                                                                            : best_me_dist;
        }

        me_ctx->me_distortion[n_idx] = best_me_dist;
        // Unipred candidates
        for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
            assert(ref < INTER_REFS_PER_FRAME);
            //ME was skipped, so do not add this Unipred candidate
            if (blk_do_ref[ref] == 0) {
                continue;
            }

            if (me_prune_th > 0) {
                current_to_best_dist_distance = (me_ctx->p_sb_best_sad[ref][n_idx] - best_me_dist) * 100;
                if (current_to_best_dist_distance > (best_me_dist * me_prune_th)) {
                    blk_do_ref[ref] = 0;
                    continue;
                }
            }
            me_candidate_array[ref].mv.as_int = me_ctx->p_sb_best_mv[ref][n_idx];
        }
    }
}

// Active and stationary detection for global motion
static void perform_gm_detection(PictureParentControlSet* pcs, uint32_t sb_index, MeContext* me_ctx) {
    ResolutionRange resolution = pcs->scs->input_resolution;
    uint64_t        per_sig_cnt[INTER_REFS_PER_FRAME][NUM_MV_COMPONENTS][NUM_MV_HIST];
    uint64_t        tot_cnt = 0;
    svt_memset(per_sig_cnt, 0, sizeof(per_sig_cnt));

    int start_n_idx = !pcs->enable_me_16x16                           ? ME_BLOCK_32x32_0
        : !pcs->enable_me_8x8 || (resolution > INPUT_SIZE_480p_RANGE) ? ME_BLOCK_16x16_0
                                                                      : ME_BLOCK_8x8_0;
    int end_n_idx   = !pcs->enable_me_16x16                           ? ME_BLOCK_32x32_3
        : !pcs->enable_me_8x8 || (resolution > INPUT_SIZE_480p_RANGE) ? ME_BLOCK_16x16_15
                                                                      : ME_BLOCK_8x8_63;
    for (int n_idx = start_n_idx; n_idx <= end_n_idx; n_idx++) {
        MeCandidate* me_candidate = &(pcs->pa_me_data->me_results[sb_index][n_idx * pcs->pa_me_data->max_cand]);

        uint32_t valid_ref = 0;
        for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
            if (svt_aom_me_cand_valid(&me_candidate[ref])) {
                valid_ref = ref;
                break;
            }
        }

        // Active block detection
        const int active_th = (resolution <= INPUT_SIZE_480p_RANGE) ? 4 : 32;
        int       mx        = _MVXT(me_ctx->p_sb_best_mv[valid_ref][n_idx]) * 4;
        if (mx < -active_th) {
            per_sig_cnt[valid_ref][0][0]++;
        } else if (mx > active_th) {
            per_sig_cnt[valid_ref][0][1]++;
        }
        int my = _MVYT(me_ctx->p_sb_best_mv[valid_ref][n_idx]) * 4;
        if (my < -active_th) {
            per_sig_cnt[valid_ref][1][0]++;
        } else if (my > active_th) {
            per_sig_cnt[valid_ref][1][1]++;
        }

        tot_cnt++;
    }

    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        for (int c = 0; c < NUM_MV_COMPONENTS; c++) {
            for (int s = 0; s < NUM_MV_HIST; s++) {
                if (per_sig_cnt[ref][c][s] > (tot_cnt / 2)) {
                    pcs->rc_me_allow_gm[sb_index] = 1;
                    break;
                }
            }
        }
    }
}

// Compute the distortion per block size based on the ME results
static void compute_distortion(
    PictureParentControlSet* pcs, // input parameter, Picture Control Set Ptr
    uint32_t                 b64_index, // input parameter, B64 Index
    MeContext*               me_ctx // input parameter, ME Context Ptr, used to store decimated/interpolated SB/SR
) {
    SequenceControlSet* scs = pcs->scs;
    // Determine sb_64x64_me_class
    uint32_t b64_size   = 64 * 64;
    uint32_t dist_64x64 = 0, dist_32x32 = 0, dist_16x16 = 0, dist_8x8 = 0;

    // 64x64
    { dist_64x64 = me_ctx->me_distortion[0]; }

    // 32x32
    for (unsigned i = 0; i < 4; i++) {
        dist_32x32 += me_ctx->me_distortion[1 + i];
    }

    // 16x16
    for (unsigned i = 0; i < 16; i++) {
        dist_16x16 += me_ctx->me_distortion[5 + i];
    }

    // 8x8
    for (unsigned i = 0; i < 64; i++) {
        dist_8x8 += me_ctx->me_distortion[21 + i];
    }

    uint64_t mean_dist_8x8     = dist_8x8 / 64;
    uint64_t sum_ofsq_dist_8x8 = 0;
    for (unsigned i = 0; i < 64; i++) {
        const int64_t diff = ((int64_t)me_ctx->me_distortion[21 + i] - (int64_t)mean_dist_8x8);
        sum_ofsq_dist_8x8 += diff * diff;
    }

    pcs->me_8x8_cost_variance[b64_index] = (uint32_t)(sum_ofsq_dist_8x8 / 64);
    // Compute the sum of the distortion of all 16 16x16 (720 and above) and
    // 64 8x8 (for lower resolutions) blocks in the SB
    pcs->rc_me_distortion[b64_index] = (scs->input_resolution <= INPUT_SIZE_480p_RANGE) ? dist_8x8 : dist_16x16;
    // Visible dimensions of this b64 (b64s at the picture edges are only partly visible)
    const uint32_t pix_num = me_ctx->b64_width * me_ctx->b64_height;
    // Normalize
    pcs->me_64x64_distortion[b64_index] = (dist_64x64 * b64_size) / (pix_num);
    pcs->me_32x32_distortion[b64_index] = (dist_32x32 * b64_size) / (pix_num);
    pcs->me_16x16_distortion[b64_index] = (dist_16x16 * b64_size) / (pix_num);
    pcs->me_8x8_distortion[b64_index]   = (dist_8x8 * b64_size) / (pix_num);
}

// Initialize data used in ME/HME
static INLINE void init_me_hme_data(MeContext* me_ctx) {
    // Initialize HME search centres to 0
    if (me_ctx->enable_hme_flag) {
        svt_memset(me_ctx->x_hme_level0_search_center, 0, sizeof(me_ctx->x_hme_level0_search_center));
        svt_memset(me_ctx->y_hme_level0_search_center, 0, sizeof(me_ctx->y_hme_level0_search_center));

        svt_memset(me_ctx->x_hme_level1_search_center, 0, sizeof(me_ctx->x_hme_level1_search_center));
        svt_memset(me_ctx->y_hme_level1_search_center, 0, sizeof(me_ctx->y_hme_level1_search_center));

        svt_memset(me_ctx->x_hme_level2_search_center, 0, sizeof(me_ctx->x_hme_level2_search_center));
        svt_memset(me_ctx->y_hme_level2_search_center, 0, sizeof(me_ctx->y_hme_level2_search_center));
    }

    // R2R FIX: no winner integer MV is set in special case like initial p_sb_best_mv for overlay case,
    // then it sends dirty p_sb_best_mv to MD, initializing it is necessary
    svt_memset(me_ctx->p_sb_best_mv, 0, sizeof(me_ctx->p_sb_best_mv));

    //init hme results buffer
    for (int ref = 0; ref < me_ctx->num_of_ref_to_search; ref++) {
        me_ctx->search_results[ref].do_ref  = 1;
        me_ctx->search_results[ref].hme_sad = MAX_U32;
        me_ctx->reduce_me_sr_divisor[ref]   = 1;
        me_ctx->zz_sad[ref]                 = (uint32_t)~0;
        me_ctx->prehme_data[ref][0].valid   = 0;
        me_ctx->prehme_data[ref][1].valid   = 0;
    }
    svt_memset(me_ctx->performed_phme, 0, sizeof(me_ctx->performed_phme));
}

/*******************************************
* motion_estimation
*   performs ME on 64x64 blocks
*******************************************/

#if OPT_ME_STATIC_B64
// Early-exit path for static 64x64 blocks. If the ref0 (0,0) SAD is below
// me_ctx->me_static_b64_th, populate the minimal set of outputs that downstream
// consumers (construct_me_candidate_array, compute_distortion) need and return
// true so the caller can skip HME + integer ME.
//
// SVT-AV2 indexes references as one flat [INTER_REFS_PER_FRAME] array, where
// SVT-AV1 used [list][ref]; upstream list0/ref0 is ref 0 here, and the nested
// list/ref loop collapses to a single loop over num_of_ref_to_search.
static bool me_static_b64_bypass(MeContext* me_ctx, uint32_t b64_origin_x, uint32_t b64_origin_y) {
    if (!me_ctx->me_static_b64_th) {
        return false;
    }

    // The bypass decision uses the ref0 zero-motion SAD: if the block is static against the
    // primary reference, skip the full ME pipeline (HME + integer search).
    const uint32_t r0_raw = get_zz_sad(me_ctx->me_ds_ref_array[0].picture_ptr,
                                       me_ctx,
                                       b64_origin_x,
                                       b64_origin_y,
                                       me_ctx->b64_width,
                                       me_ctx->b64_height);
    if ((uint64_t)r0_raw * 64 * 64 >= (uint64_t)me_ctx->me_static_b64_th * me_ctx->b64_width * me_ctx->b64_height) {
        return false;
    }

    // Static against ref0. Fill the zero-MV ME result for ref0 only and disable every farther
    // reference (do_ref = 0) so mode decision skips it entirely. Disabling them is what keeps
    // this deterministic: the other slots still hold a stale per-ref best-SAD from a previously
    // processed b64, and which b64s a thread picks up depends on ME segment scheduling, so
    // reading them would make the bitstream thread-count dependent. do_ref is re-initialised to
    // 1 for every reference by init_me_hme_data() at the top of each b64, so this is per-b64 safe.
    const uint32_t zz_sad = (uint32_t)((uint64_t)r0_raw * 64 * 64 / (me_ctx->b64_width * me_ctx->b64_height));
    me_ctx->zz_sad[0]     = zz_sad;
    me_ctx->search_results[0].do_ref = 1;
    // 64x64
    me_ctx->p_sb_best_sad[0][RASTER_SCAN_CU_INDEX_64x64] = zz_sad;
    // 32x32
    const uint32_t sad32 = zz_sad >> 2;
    for (int i = RASTER_SCAN_CU_INDEX_32x32_0; i <= RASTER_SCAN_CU_INDEX_32x32_3; i++) {
        me_ctx->p_sb_best_sad[0][i] = sad32;
    }
    // 16x16
    const uint32_t sad16 = zz_sad >> 4;
    for (int i = RASTER_SCAN_CU_INDEX_16x16_0; i <= RASTER_SCAN_CU_INDEX_16x16_15; i++) {
        me_ctx->p_sb_best_sad[0][i] = sad16;
    }
    // 8x8
    const uint32_t sad8 = zz_sad >> 6;
    for (int i = RASTER_SCAN_CU_INDEX_8x8_0; i < ME_BLOCK_COUNT; i++) {
        me_ctx->p_sb_best_sad[0][i] = sad8;
    }
    // Disable every farther reference: do_ref = 0 => skipped in MD, stale SAD never read.
    for (int ref = 1; ref < me_ctx->num_of_ref_to_search; ref++) {
        me_ctx->search_results[ref].do_ref = 0;
    }
    return true;
}
#endif
SvtErrorType svt_aom_motion_estimation_b64(
    PictureParentControlSet* pcs, // input parameter, Picture Control Set Ptr
    uint32_t                 b64_index, // input parameter, SB Index
    uint32_t                 b64_origin_x, // input parameter, SB Origin X
    uint32_t                 b64_origin_y, // input parameter, SB Origin X
    MeContext*               me_ctx, // input parameter, ME Context Ptr, used to store decimated/interpolated SB/SR
    PictureBufferDesc*       input_ptr) // input parameter, source Picture Ptr

{
    SvtErrorType return_error = SVT_ErrorNone;

    // input picture width and height might be disaligned after resizing
    // we use aligned width and height to avoid disalignment of calculation
    // of block size
    uint16_t aligned_width  = (uint16_t)ALIGN_POWER_OF_TWO(input_ptr->width, 3);
    uint16_t aligned_height = (uint16_t)ALIGN_POWER_OF_TWO(input_ptr->height, 3);
    me_ctx->b64_width  = (aligned_width - b64_origin_x) < BLOCK_SIZE_64 ? aligned_width - b64_origin_x : BLOCK_SIZE_64;
    me_ctx->b64_height = (aligned_height - b64_origin_y) < BLOCK_SIZE_64 ? aligned_height - b64_origin_y
                                                                         : BLOCK_SIZE_64;

    //pruning of the references is not done for alt-ref / when HMeLevel2 not done
    uint8_t prune_ref = me_ctx->enable_hme_flag && me_ctx->me_type != ME_MCTF;
    // Initialize ME/HME buffers
    init_me_hme_data(me_ctx);
#if OPT_ME_STATIC_B64
    if (!me_static_b64_bypass(me_ctx, b64_origin_x, b64_origin_y)) {
#endif
        // HME: Perform Hierarchical Motion Estimation for all reference frames for the current 64x64 block.
        hme_b64(pcs, b64_origin_x, b64_origin_y, me_ctx, input_ptr);

        if (me_ctx->me_type == ME_MCTF && me_ctx->search_results[0].hme_sad < me_ctx->tf_me_exit_th) {
            me_ctx->tf_use_pred_64x64_only_th = (uint8_t)~0;
            return return_error;
        }
        // prune the reference frames based on the HME outputs.
        if (prune_ref) {
            hme_prune_ref_and_adjust_sr(me_ctx);
        }
        // Full pel: Perform the Integer Motion Estimation on the allowed reference frames.
        integer_search_b64(pcs, me_ctx, b64_origin_x, b64_origin_y, input_ptr);

        // prune the reference frames
        if (prune_ref && me_ctx->me_hme_prune_ctrls.enable_me_hme_ref_pruning) {
            me_prune_ref(me_ctx);
        }
#if OPT_ME_STATIC_B64
    }
#endif

    if (me_ctx->me_type != ME_MCTF) {
        construct_me_candidate_array(pcs, me_ctx, b64_index);

        // Save the distortion per block size
        compute_distortion(pcs, b64_index, me_ctx);

        // Perform GM detection if GM is enabled
        pcs->rc_me_allow_gm[b64_index] = 0;

        if (pcs->gm_ctrls.enabled) {
            perform_gm_detection(pcs, b64_index, me_ctx);
        }
    }
    return return_error;
}
