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

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "resize.h"

#include "aom_dsp_rtcd.h"
#include "md_process.h"
#include "entropy_coding.h"
#include "enc_inter_prediction.h"
#include "svt_log.h"
#include "random.h"
#include "pic_operators.h"
#include "pic_analysis_process.h"
#include "lanczos_resample.h"

#define DIVIDE_AND_ROUND(x, y) (((x) + ((y) >> 1)) / (y))

// Filters for factor of 2 downsampling.
const int16_t svt_aom_av1_down2_symeven_half_filter[] = {56, 12, -3, -1};
const int16_t av1_down2_symodd_half_filter[]          = {64, 35, 0, -3};

// Filters for interpolation (0.5-band) - note this also filters integer pels.
const InterpKernel svt_aom_av1_filteredinterp_filters500[(1 << RS_SUBPEL_BITS)] = {
    {-3, 0, 35, 64, 35, 0, -3, 0},    {-3, 0, 34, 64, 36, 0, -3, 0},    {-3, -1, 34, 64, 36, 1, -3, 0},
    {-3, -1, 33, 64, 37, 1, -3, 0},   {-3, -1, 32, 64, 38, 1, -3, 0},   {-3, -1, 31, 64, 39, 1, -3, 0},
    {-3, -1, 31, 63, 39, 2, -3, 0},   {-2, -2, 30, 63, 40, 2, -3, 0},   {-2, -2, 29, 63, 41, 2, -3, 0},
    {-2, -2, 29, 63, 41, 3, -4, 0},   {-2, -2, 28, 63, 42, 3, -4, 0},   {-2, -2, 27, 63, 43, 3, -4, 0},
    {-2, -3, 27, 63, 43, 4, -4, 0},   {-2, -3, 26, 62, 44, 5, -4, 0},   {-2, -3, 25, 62, 45, 5, -4, 0},
    {-2, -3, 25, 62, 45, 5, -4, 0},   {-2, -3, 24, 62, 46, 5, -4, 0},   {-2, -3, 23, 61, 47, 6, -4, 0},
    {-2, -3, 23, 61, 47, 6, -4, 0},   {-2, -3, 22, 61, 48, 7, -4, -1},  {-2, -3, 21, 60, 49, 7, -4, 0},
    {-1, -4, 20, 60, 49, 8, -4, 0},   {-1, -4, 20, 60, 50, 8, -4, -1},  {-1, -4, 19, 59, 51, 9, -4, -1},
    {-1, -4, 19, 59, 51, 9, -4, -1},  {-1, -4, 18, 58, 52, 10, -4, -1}, {-1, -4, 17, 58, 52, 11, -4, -1},
    {-1, -4, 16, 58, 53, 11, -4, -1}, {-1, -4, 16, 57, 53, 12, -4, -1}, {-1, -4, 15, 57, 54, 12, -4, -1},
    {-1, -4, 15, 56, 54, 13, -4, -1}, {-1, -4, 14, 56, 55, 13, -4, -1}, {-1, -4, 14, 55, 55, 14, -4, -1},
    {-1, -4, 13, 55, 56, 14, -4, -1}, {-1, -4, 13, 54, 56, 15, -4, -1}, {-1, -4, 12, 54, 57, 15, -4, -1},
    {-1, -4, 12, 53, 57, 16, -4, -1}, {-1, -4, 11, 53, 58, 16, -4, -1}, {-1, -4, 11, 52, 58, 17, -4, -1},
    {-1, -4, 10, 52, 58, 18, -4, -1}, {-1, -4, 9, 51, 59, 19, -4, -1},  {-1, -4, 9, 51, 59, 19, -4, -1},
    {-1, -4, 8, 50, 60, 20, -4, -1},  {0, -4, 8, 49, 60, 20, -4, -1},   {0, -4, 7, 49, 60, 21, -3, -2},
    {-1, -4, 7, 48, 61, 22, -3, -2},  {0, -4, 6, 47, 61, 23, -3, -2},   {0, -4, 6, 47, 61, 23, -3, -2},
    {0, -4, 5, 46, 62, 24, -3, -2},   {0, -4, 5, 45, 62, 25, -3, -2},   {0, -4, 5, 45, 62, 25, -3, -2},
    {0, -4, 5, 44, 62, 26, -3, -2},   {0, -4, 4, 43, 63, 27, -3, -2},   {0, -4, 3, 43, 63, 27, -2, -2},
    {0, -4, 3, 42, 63, 28, -2, -2},   {0, -4, 3, 41, 63, 29, -2, -2},   {0, -3, 2, 41, 63, 29, -2, -2},
    {0, -3, 2, 40, 63, 30, -2, -2},   {0, -3, 2, 39, 63, 31, -1, -3},   {0, -3, 1, 39, 64, 31, -1, -3},
    {0, -3, 1, 38, 64, 32, -1, -3},   {0, -3, 1, 37, 64, 33, -1, -3},   {0, -3, 1, 36, 64, 34, -1, -3},
    {0, -3, 0, 36, 64, 34, 0, -3},
};

// Filters for interpolation (0.625-band) - note this also filters integer pels.
const InterpKernel svt_aom_av1_filteredinterp_filters625[(1 << RS_SUBPEL_BITS)] = {
    {-1, -8, 33, 80, 33, -8, -1, 0}, {-1, -8, 31, 80, 34, -8, -1, 1}, {-1, -8, 30, 80, 35, -8, -1, 1},
    {-1, -8, 29, 80, 36, -7, -2, 1}, {-1, -8, 28, 80, 37, -7, -2, 1}, {-1, -8, 27, 80, 38, -7, -2, 1},
    {0, -8, 26, 79, 39, -7, -2, 1},  {0, -8, 25, 79, 40, -7, -2, 1},  {0, -8, 24, 79, 41, -7, -2, 1},
    {0, -8, 23, 78, 42, -6, -2, 1},  {0, -8, 22, 78, 43, -6, -2, 1},  {0, -8, 21, 78, 44, -6, -2, 1},
    {0, -8, 20, 78, 45, -5, -3, 1},  {0, -8, 19, 77, 47, -5, -3, 1},  {0, -8, 18, 77, 48, -5, -3, 1},
    {0, -8, 17, 77, 49, -5, -3, 1},  {0, -8, 16, 76, 50, -4, -3, 1},  {0, -8, 15, 76, 51, -4, -3, 1},
    {0, -8, 15, 75, 52, -3, -4, 1},  {0, -7, 14, 74, 53, -3, -4, 1},  {0, -7, 13, 74, 54, -3, -4, 1},
    {0, -7, 12, 73, 55, -2, -4, 1},  {0, -7, 11, 73, 56, -2, -4, 1},  {0, -7, 10, 72, 57, -1, -4, 1},
    {1, -7, 10, 71, 58, -1, -5, 1},  {0, -7, 9, 71, 59, 0, -5, 1},    {1, -7, 8, 70, 60, 0, -5, 1},
    {1, -7, 7, 69, 61, 1, -5, 1},    {1, -6, 6, 68, 62, 1, -5, 1},    {0, -6, 6, 68, 62, 2, -5, 1},
    {1, -6, 5, 67, 63, 2, -5, 1},    {1, -6, 5, 66, 64, 3, -6, 1},    {1, -6, 4, 65, 65, 4, -6, 1},
    {1, -6, 3, 64, 66, 5, -6, 1},    {1, -5, 2, 63, 67, 5, -6, 1},    {1, -5, 2, 62, 68, 6, -6, 0},
    {1, -5, 1, 62, 68, 6, -6, 1},    {1, -5, 1, 61, 69, 7, -7, 1},    {1, -5, 0, 60, 70, 8, -7, 1},
    {1, -5, 0, 59, 71, 9, -7, 0},    {1, -5, -1, 58, 71, 10, -7, 1},  {1, -4, -1, 57, 72, 10, -7, 0},
    {1, -4, -2, 56, 73, 11, -7, 0},  {1, -4, -2, 55, 73, 12, -7, 0},  {1, -4, -3, 54, 74, 13, -7, 0},
    {1, -4, -3, 53, 74, 14, -7, 0},  {1, -4, -3, 52, 75, 15, -8, 0},  {1, -3, -4, 51, 76, 15, -8, 0},
    {1, -3, -4, 50, 76, 16, -8, 0},  {1, -3, -5, 49, 77, 17, -8, 0},  {1, -3, -5, 48, 77, 18, -8, 0},
    {1, -3, -5, 47, 77, 19, -8, 0},  {1, -3, -5, 45, 78, 20, -8, 0},  {1, -2, -6, 44, 78, 21, -8, 0},
    {1, -2, -6, 43, 78, 22, -8, 0},  {1, -2, -6, 42, 78, 23, -8, 0},  {1, -2, -7, 41, 79, 24, -8, 0},
    {1, -2, -7, 40, 79, 25, -8, 0},  {1, -2, -7, 39, 79, 26, -8, 0},  {1, -2, -7, 38, 80, 27, -8, -1},
    {1, -2, -7, 37, 80, 28, -8, -1}, {1, -2, -7, 36, 80, 29, -8, -1}, {1, -1, -8, 35, 80, 30, -8, -1},
    {1, -1, -8, 34, 80, 31, -8, -1},
};

// Filters for interpolation (0.75-band) - note this also filters integer pels.
const InterpKernel svt_aom_av1_filteredinterp_filters750[(1 << RS_SUBPEL_BITS)] = {
    {2, -11, 25, 96, 25, -11, 2, 0}, {2, -11, 24, 96, 26, -11, 2, 0}, {2, -11, 22, 96, 28, -11, 2, 0},
    {2, -10, 21, 96, 29, -12, 2, 0}, {2, -10, 19, 96, 31, -12, 2, 0}, {2, -10, 18, 95, 32, -11, 2, 0},
    {2, -10, 17, 95, 34, -12, 2, 0}, {2, -9, 15, 95, 35, -12, 2, 0},  {2, -9, 14, 94, 37, -12, 2, 0},
    {2, -9, 13, 94, 38, -12, 2, 0},  {2, -8, 12, 93, 40, -12, 1, 0},  {2, -8, 11, 93, 41, -12, 1, 0},
    {2, -8, 9, 92, 43, -12, 1, 1},   {2, -8, 8, 92, 44, -12, 1, 1},   {2, -7, 7, 91, 46, -12, 1, 0},
    {2, -7, 6, 90, 47, -12, 1, 1},   {2, -7, 5, 90, 49, -12, 1, 0},   {2, -6, 4, 89, 50, -12, 1, 0},
    {2, -6, 3, 88, 52, -12, 0, 1},   {2, -6, 2, 87, 54, -12, 0, 1},   {2, -5, 1, 86, 55, -12, 0, 1},
    {2, -5, 0, 85, 57, -12, 0, 1},   {2, -5, -1, 84, 58, -11, 0, 1},  {2, -5, -2, 83, 60, -11, 0, 1},
    {2, -4, -2, 82, 61, -11, -1, 1}, {1, -4, -3, 81, 63, -10, -1, 1}, {2, -4, -4, 80, 64, -10, -1, 1},
    {1, -4, -4, 79, 66, -10, -1, 1}, {1, -3, -5, 77, 67, -9, -1, 1},  {1, -3, -6, 76, 69, -9, -1, 1},
    {1, -3, -6, 75, 70, -8, -2, 1},  {1, -2, -7, 74, 71, -8, -2, 1},  {1, -2, -7, 72, 72, -7, -2, 1},
    {1, -2, -8, 71, 74, -7, -2, 1},  {1, -2, -8, 70, 75, -6, -3, 1},  {1, -1, -9, 69, 76, -6, -3, 1},
    {1, -1, -9, 67, 77, -5, -3, 1},  {1, -1, -10, 66, 79, -4, -4, 1}, {1, -1, -10, 64, 80, -4, -4, 2},
    {1, -1, -10, 63, 81, -3, -4, 1}, {1, -1, -11, 61, 82, -2, -4, 2}, {1, 0, -11, 60, 83, -2, -5, 2},
    {1, 0, -11, 58, 84, -1, -5, 2},  {1, 0, -12, 57, 85, 0, -5, 2},   {1, 0, -12, 55, 86, 1, -5, 2},
    {1, 0, -12, 54, 87, 2, -6, 2},   {1, 0, -12, 52, 88, 3, -6, 2},   {0, 1, -12, 50, 89, 4, -6, 2},
    {0, 1, -12, 49, 90, 5, -7, 2},   {1, 1, -12, 47, 90, 6, -7, 2},   {0, 1, -12, 46, 91, 7, -7, 2},
    {1, 1, -12, 44, 92, 8, -8, 2},   {1, 1, -12, 43, 92, 9, -8, 2},   {0, 1, -12, 41, 93, 11, -8, 2},
    {0, 1, -12, 40, 93, 12, -8, 2},  {0, 2, -12, 38, 94, 13, -9, 2},  {0, 2, -12, 37, 94, 14, -9, 2},
    {0, 2, -12, 35, 95, 15, -9, 2},  {0, 2, -12, 34, 95, 17, -10, 2}, {0, 2, -11, 32, 95, 18, -10, 2},
    {0, 2, -12, 31, 96, 19, -10, 2}, {0, 2, -12, 29, 96, 21, -10, 2}, {0, 2, -11, 28, 96, 22, -11, 2},
    {0, 2, -11, 26, 96, 24, -11, 2},
};

// Filters for interpolation (0.875-band) - note this also filters integer pels.
const InterpKernel svt_aom_av1_filteredinterp_filters875[(1 << RS_SUBPEL_BITS)] = {
    {3, -8, 13, 112, 13, -8, 3, 0},   {2, -7, 12, 112, 15, -8, 3, -1},  {3, -7, 10, 112, 17, -9, 3, -1},
    {2, -6, 8, 112, 19, -9, 3, -1},   {2, -6, 7, 112, 21, -10, 3, -1},  {2, -5, 6, 111, 22, -10, 3, -1},
    {2, -5, 4, 111, 24, -10, 3, -1},  {2, -4, 3, 110, 26, -11, 3, -1},  {2, -4, 1, 110, 28, -11, 3, -1},
    {2, -4, 0, 109, 30, -12, 4, -1},  {1, -3, -1, 108, 32, -12, 4, -1}, {1, -3, -2, 108, 34, -13, 4, -1},
    {1, -2, -4, 107, 36, -13, 4, -1}, {1, -2, -5, 106, 38, -13, 4, -1}, {1, -1, -6, 105, 40, -14, 4, -1},
    {1, -1, -7, 104, 42, -14, 4, -1}, {1, -1, -7, 103, 44, -15, 4, -1}, {1, 0, -8, 101, 46, -15, 4, -1},
    {1, 0, -9, 100, 48, -15, 4, -1},  {1, 0, -10, 99, 50, -15, 4, -1},  {1, 1, -11, 97, 53, -16, 4, -1},
    {0, 1, -11, 96, 55, -16, 4, -1},  {0, 1, -12, 95, 57, -16, 4, -1},  {0, 2, -13, 93, 59, -16, 4, -1},
    {0, 2, -13, 91, 61, -16, 4, -1},  {0, 2, -14, 90, 63, -16, 4, -1},  {0, 2, -14, 88, 65, -16, 4, -1},
    {0, 2, -15, 86, 67, -16, 4, 0},   {0, 3, -15, 84, 69, -17, 4, 0},   {0, 3, -16, 83, 71, -17, 4, 0},
    {0, 3, -16, 81, 73, -16, 3, 0},   {0, 3, -16, 79, 75, -16, 3, 0},   {0, 3, -16, 77, 77, -16, 3, 0},
    {0, 3, -16, 75, 79, -16, 3, 0},   {0, 3, -16, 73, 81, -16, 3, 0},   {0, 4, -17, 71, 83, -16, 3, 0},
    {0, 4, -17, 69, 84, -15, 3, 0},   {0, 4, -16, 67, 86, -15, 2, 0},   {-1, 4, -16, 65, 88, -14, 2, 0},
    {-1, 4, -16, 63, 90, -14, 2, 0},  {-1, 4, -16, 61, 91, -13, 2, 0},  {-1, 4, -16, 59, 93, -13, 2, 0},
    {-1, 4, -16, 57, 95, -12, 1, 0},  {-1, 4, -16, 55, 96, -11, 1, 0},  {-1, 4, -16, 53, 97, -11, 1, 1},
    {-1, 4, -15, 50, 99, -10, 0, 1},  {-1, 4, -15, 48, 100, -9, 0, 1},  {-1, 4, -15, 46, 101, -8, 0, 1},
    {-1, 4, -15, 44, 103, -7, -1, 1}, {-1, 4, -14, 42, 104, -7, -1, 1}, {-1, 4, -14, 40, 105, -6, -1, 1},
    {-1, 4, -13, 38, 106, -5, -2, 1}, {-1, 4, -13, 36, 107, -4, -2, 1}, {-1, 4, -13, 34, 108, -2, -3, 1},
    {-1, 4, -12, 32, 108, -1, -3, 1}, {-1, 4, -12, 30, 109, 0, -4, 2},  {-1, 3, -11, 28, 110, 1, -4, 2},
    {-1, 3, -11, 26, 110, 3, -4, 2},  {-1, 3, -10, 24, 111, 4, -5, 2},  {-1, 3, -10, 22, 111, 6, -5, 2},
    {-1, 3, -10, 21, 112, 7, -6, 2},  {-1, 3, -9, 19, 112, 8, -6, 2},   {-1, 3, -9, 17, 112, 10, -7, 3},
    {-1, 3, -8, 15, 112, 12, -7, 2},
};

void svt_aom_downsample_filtering_input_picture(PictureParentControlSet* pcs, PictureBufferDesc* input_padded_pic,
                                                PictureBufferDesc* quarter_picture_ptr,
                                                PictureBufferDesc* sixteenth_picture_ptr);

void calculate_scaled_size_helper(uint16_t* dim, uint8_t denom);

void pad_and_decimate_filtered_pic(PictureParentControlSet* centre_pcs);

static int get_down2_length(int length, int steps) {
    for (int s = 0; s < steps; ++s) {
        length = (length + 1) >> 1;
    }
    return length;
}

static int get_down2_steps(int in_length, int out_length) {
    int steps = 0;
    int proj_in_length;
    while ((proj_in_length = get_down2_length(in_length, 1)) >= out_length) {
        ++steps;
        in_length = proj_in_length;
        if (in_length == 1) {
            // Special case: we break because any further calls to get_down2_length()
            // with be with length == 1, which return 1, resulting in an infinite
            // loop.
            break;
        }
    }
    return steps;
}

void svt_av2_down2_symeven_c(const uint8_t* const input, int length, uint8_t* output) {
    // Actual filter len = 2 * filter_len_half.
    const int16_t* filter          = svt_aom_av1_down2_symeven_half_filter;
    const int      filter_len_half = sizeof(svt_aom_av1_down2_symeven_half_filter) / 2;
    int            i, j;
    uint8_t*       optr = output;
    int            l1   = filter_len_half;
    int            l2   = (length - filter_len_half);
    l1 += (l1 & 1);
    l2 += (l2 & 1);
    if (l1 > l2) {
        // Short input length.
        for (i = 0; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(i - j, 0)] + input[AOMMIN(i + 1 + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
    } else {
        // Initial part.
        for (i = 0; i < l1; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(i - j, 0)] + input[i + 1 + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
        // Middle part.
        for (; i < l2; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[i + 1 + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
        // End part.
        for (; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[AOMMIN(i + 1 + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
    }
}

static void down2_symodd(const uint8_t* const input, int length, uint8_t* output) {
    // Actual filter len = 2 * filter_len_half - 1.
    const int16_t* filter          = av1_down2_symodd_half_filter;
    const int      filter_len_half = sizeof(av1_down2_symodd_half_filter) / 2;
    int            i, j;
    uint8_t*       optr = output;
    int            l1   = filter_len_half - 1;
    int            l2   = (length - filter_len_half + 1);
    l1 += (l1 & 1);
    l2 += (l2 & 1);
    if (l1 > l2) {
        // Short input length.
        for (i = 0; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[(i - j < 0 ? 0 : i - j)] + input[(i + j >= length ? length - 1 : i + j)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
    } else {
        // Initial part.
        for (i = 0; i < l1; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[(i - j < 0 ? 0 : i - j)] + input[i + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
        // Middle part.
        for (; i < l2; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[i + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
        // End part.
        for (; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[(i + j >= length ? length - 1 : i + j)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel(sum);
        }
    }
}

static const InterpKernel* choose_interp_filter(int in_length, int out_length) {
    int out_length16 = out_length * 16;
    if (out_length16 >= in_length * 16) {
        return filteredinterp_filters1000;
    } else if (out_length16 >= in_length * 13) {
        return svt_aom_av1_filteredinterp_filters875;
    } else if (out_length16 >= in_length * 11) {
        return svt_aom_av1_filteredinterp_filters750;
    } else if (out_length16 >= in_length * 9) {
        return svt_aom_av1_filteredinterp_filters625;
    } else {
        return svt_aom_av1_filteredinterp_filters500;
    }
}

void svt_av2_interpolate_core_c(const uint8_t* const input, int in_length, uint8_t* output, int out_length,
                                const int16_t* interp_filters) {
    const int32_t delta  = (((uint32_t)in_length << RS_SCALE_SUBPEL_BITS) + out_length / 2) / out_length;
    const int32_t offset = in_length > out_length
        ? (((int32_t)(in_length - out_length) << (RS_SCALE_SUBPEL_BITS - 1)) + out_length / 2) / out_length
        : -(((int32_t)(out_length - in_length) << (RS_SCALE_SUBPEL_BITS - 1)) + out_length / 2) / out_length;
    uint8_t*      optr   = output;
    int           x, x1, x2, sum, k, int_pel, sub_pel;
    int32_t       y;

    x = 0;
    y = offset + RS_SCALE_EXTRA_OFF;
    while ((y >> RS_SCALE_SUBPEL_BITS) < (SUBPEL_TAPS / 2 - 1)) {
        x++;
        y += delta;
    }
    x1 = x;
    x  = out_length - 1;
    y  = delta * x + offset + RS_SCALE_EXTRA_OFF;
    while ((y >> RS_SCALE_SUBPEL_BITS) + (int32_t)(SUBPEL_TAPS / 2) >= in_length) {
        x--;
        y -= delta;
    }
    x2 = x;
    if (x1 > x2) {
        for (x = 0, y = offset + RS_SCALE_EXTRA_OFF; x < out_length; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                const int pk = int_pel - SUBPEL_TAPS / 2 + 1 + k;
                sum += filter[k] * input[AOMMAX(AOMMIN(pk, in_length - 1), 0)];
            }
            *optr++ = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
        }
    } else {
        // Initial part.
        for (x = 0, y = offset + RS_SCALE_EXTRA_OFF; x < x1; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[AOMMAX(int_pel - SUBPEL_TAPS / 2 + 1 + k, 0)];
            }
            *optr++ = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
        }
        // Middle part.
        for (; x <= x2; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[int_pel - SUBPEL_TAPS / 2 + 1 + k];
            }
            *optr++ = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
        }
        // End part.
        for (; x < out_length; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[AOMMIN(int_pel - SUBPEL_TAPS / 2 + 1 + k, in_length - 1)];
            }
            *optr++ = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
        }
    }
}

static void interpolate(const uint8_t* const input, int in_length, uint8_t* output, int out_length) {
    const InterpKernel* interp_filters = choose_interp_filter(in_length, out_length);

    svt_av2_interpolate_core(input, in_length, output, out_length, &interp_filters[0][0]);
}

static void resize_multistep(const uint8_t* const input, int length, uint8_t* output, int olength, uint8_t* otmp) {
    if (length == olength) {
        svt_memcpy(output, input, sizeof(output[0]) * length);
        return;
    }
    const int steps = get_down2_steps(length, olength);

    if (steps > 0) {
        // only denom 16 will come here and steps equals to 1
        uint8_t* out            = NULL;
        int      filteredlength = length;

        assert(otmp != NULL);
        uint8_t* otmp2 = otmp + get_down2_length(length, 1);
        for (int s = 0; s < steps; ++s) {
            const int            proj_filteredlength = get_down2_length(filteredlength, 1);
            const uint8_t* const in                  = (s == 0 ? input : out);
            if (s == steps - 1 && proj_filteredlength == olength) {
                out = output;
            } else {
                out = (s & 1) ? otmp2 : otmp;
            }
            if (filteredlength & 1) {
                down2_symodd(in, filteredlength, out);
            } else {
                svt_av2_down2_symeven(in, filteredlength, out);
            }
            filteredlength = proj_filteredlength;
        }
        if (filteredlength != olength) {
            interpolate(out, filteredlength, output, olength);
        }
    } else {
        // denom 9~15 comes here
        interpolate(input, length, output, olength);
    }
}

static void fill_arr_to_col(uint8_t* img, int stride, int len, uint8_t* arr) {
    int      i;
    uint8_t* iptr = img;
    uint8_t* aptr = arr;
    for (i = 0; i < len; ++i, iptr += stride) {
        *iptr = *aptr++;
    }
}

static void fill_col_to_arr(uint8_t* img, int stride, int len, uint8_t* arr) {
    int      i;
    uint8_t* iptr = img;
    uint8_t* aptr = arr;
    for (i = 0; i < len; ++i, iptr += stride) {
        *aptr++ = *iptr;
    }
}

SvtErrorType svt_av2_resize_plane_c(const uint8_t* const input, int height, int width, int in_stride, uint8_t* output,
                                    int height2, int width2, int out_stride) {
    int      i;
    uint8_t *intbuf, *tmpbuf, *arrbuf, *arrbuf2;

    assert(width > 0);
    assert(height > 0);
    assert(width2 > 0);
    assert(height2 > 0);

    SVT_MALLOC_ARRAY(intbuf, width2 * height);
    SVT_MALLOC_ARRAY(tmpbuf, AOMMAX(width, height));
    SVT_MALLOC_ARRAY(arrbuf, height);
    SVT_MALLOC_ARRAY(arrbuf2, height2);
    if (intbuf == NULL || tmpbuf == NULL || arrbuf == NULL || arrbuf2 == NULL) {
        SVT_FREE_ARRAY(intbuf);
        SVT_FREE_ARRAY(tmpbuf);
        SVT_FREE_ARRAY(arrbuf);
        SVT_FREE_ARRAY(arrbuf2);
        return SVT_ErrorInsufficientResources;
    }
    for (i = 0; i < height; ++i) {
        resize_multistep(input + in_stride * i, width, intbuf + width2 * i, width2, tmpbuf);
    }

    for (i = 0; i < width2; ++i) {
        // column to array conversion
        fill_col_to_arr(intbuf + i, width2, height, arrbuf);
        // resize 'arrbuf' from height to height2 and store the result to arrbuf2
        resize_multistep(arrbuf, height, arrbuf2, height2, tmpbuf);
        // array to column conversion
        fill_arr_to_col(output + i, out_stride, height2, arrbuf2);
    }

    SVT_FREE_ARRAY(intbuf);
    SVT_FREE_ARRAY(tmpbuf);
    SVT_FREE_ARRAY(arrbuf);
    SVT_FREE_ARRAY(arrbuf2);

    return SVT_ErrorNone;
}

SvtErrorType svt_av2_resize_plane_horizontal(const uint8_t* const input, int height, int width, int in_stride,
                                             uint8_t* output, int height2, int width2, int out_stride) {
    int      i;
    uint8_t* tmpbuf;

    assert(width > 0);
    assert(height > 0);
    assert(width2 > 0);
    assert(height2 == height);
    UNUSED(height2);

    SVT_MALLOC_ARRAY(tmpbuf, AOMMAX(width, height));
    if (tmpbuf == NULL) {
        return SVT_ErrorInsufficientResources;
    }
    for (i = 0; i < height; ++i) {
        resize_multistep(input + in_stride * i, width, output + out_stride * i, width2, tmpbuf);
    }

    SVT_FREE_ARRAY(tmpbuf);

    return SVT_ErrorNone;
}

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
void svt_av2_highbd_interpolate_core_c(const uint16_t* const input, int in_length, uint16_t* output, int out_length,
                                       int bd, const int16_t* interp_filters) {
    const int32_t delta  = (((uint32_t)in_length << RS_SCALE_SUBPEL_BITS) + out_length / 2) / out_length;
    const int32_t offset = in_length > out_length
        ? (((int32_t)(in_length - out_length) << (RS_SCALE_SUBPEL_BITS - 1)) + out_length / 2) / out_length
        : -(((int32_t)(out_length - in_length) << (RS_SCALE_SUBPEL_BITS - 1)) + out_length / 2) / out_length;
    uint16_t*     optr   = output;
    int           x, x1, x2, sum, k, int_pel, sub_pel;
    int32_t       y;

    x = 0;
    y = offset + RS_SCALE_EXTRA_OFF;
    while ((y >> RS_SCALE_SUBPEL_BITS) < (SUBPEL_TAPS / 2 - 1)) {
        x++;
        y += delta;
    }
    x1 = x;
    x  = out_length - 1;
    y  = delta * x + offset + RS_SCALE_EXTRA_OFF;
    while ((y >> RS_SCALE_SUBPEL_BITS) + (int32_t)(SUBPEL_TAPS / 2) >= in_length) {
        x--;
        y -= delta;
    }
    x2 = x;
    if (x1 > x2) {
        for (x = 0, y = offset + RS_SCALE_EXTRA_OFF; x < out_length; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                const int pk = int_pel - SUBPEL_TAPS / 2 + 1 + k;
                sum += filter[k] * input[AOMMAX(AOMMIN(pk, in_length - 1), 0)];
            }
            *optr++ = clip_pixel_highbd(ROUND_POWER_OF_TWO(sum, FILTER_BITS), bd);
        }
    } else {
        // Initial part.
        for (x = 0, y = offset + RS_SCALE_EXTRA_OFF; x < x1; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[AOMMAX(int_pel - SUBPEL_TAPS / 2 + 1 + k, 0)];
            }
            *optr++ = clip_pixel_highbd(ROUND_POWER_OF_TWO(sum, FILTER_BITS), bd);
        }
        // Middle part.
        for (; x <= x2; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[int_pel - SUBPEL_TAPS / 2 + 1 + k];
            }
            *optr++ = clip_pixel_highbd(ROUND_POWER_OF_TWO(sum, FILTER_BITS), bd);
        }
        // End part.
        for (; x < out_length; ++x, y += delta) {
            int_pel               = y >> RS_SCALE_SUBPEL_BITS;
            sub_pel               = (y >> RS_SCALE_EXTRA_BITS) & RS_SUBPEL_MASK;
            const int16_t* filter = &interp_filters[sub_pel * SUBPEL_TAPS];
            sum                   = 0;
            for (k = 0; k < SUBPEL_TAPS; ++k) {
                sum += filter[k] * input[AOMMIN(int_pel - SUBPEL_TAPS / 2 + 1 + k, in_length - 1)];
            }
            *optr++ = clip_pixel_highbd(ROUND_POWER_OF_TWO(sum, FILTER_BITS), bd);
        }
    }
}

static void highbd_interpolate(const uint16_t* const input, int in_length, uint16_t* output, int out_length, int bd) {
    const InterpKernel* interp_filters = choose_interp_filter(in_length, out_length);

    svt_av2_highbd_interpolate_core(input, in_length, output, out_length, bd, &interp_filters[0][0]);
}

void svt_av2_highbd_down2_symeven_c(const uint16_t* const input, int length, uint16_t* output, int bd) {
    // Actual filter len = 2 * filter_len_half.
    static const int16_t* filter          = svt_aom_av1_down2_symeven_half_filter;
    const int             filter_len_half = sizeof(svt_aom_av1_down2_symeven_half_filter) / 2;
    int                   i, j;
    uint16_t*             optr = output;
    int                   l1   = filter_len_half;
    int                   l2   = (length - filter_len_half);
    l1 += (l1 & 1);
    l2 += (l2 & 1);
    if (l1 > l2) {
        // Short input length.
        for (i = 0; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(0, i - j)] + input[AOMMIN(i + 1 + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
    } else {
        // Initial part.
        for (i = 0; i < l1; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(0, i - j)] + input[i + 1 + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
        // Middle part.
        for (; i < l2; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[i + 1 + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
        // End part.
        for (; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1));
            for (j = 0; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[AOMMIN(i + 1 + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
    }
}

static void highbd_down2_symodd(const uint16_t* const input, int length, uint16_t* output, int bd) {
    // Actual filter len = 2 * filter_len_half - 1.
    static const int16_t* filter          = av1_down2_symodd_half_filter;
    const int             filter_len_half = sizeof(av1_down2_symodd_half_filter) / 2;
    int                   i, j;
    uint16_t*             optr = output;
    int                   l1   = filter_len_half - 1;
    int                   l2   = (length - filter_len_half + 1);
    l1 += (l1 & 1);
    l2 += (l2 & 1);
    if (l1 > l2) {
        // Short input length.
        for (i = 0; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(i - j, 0)] + input[AOMMIN(i + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
    } else {
        // Initial part.
        for (i = 0; i < l1; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[AOMMAX(i - j, 0)] + input[i + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
        // Middle part.
        for (; i < l2; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[i + j]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
        // End part.
        for (; i < length; i += 2) {
            int sum = (1 << (FILTER_BITS - 1)) + input[i] * filter[0];
            for (j = 1; j < filter_len_half; ++j) {
                sum += (input[i - j] + input[AOMMIN(i + j, length - 1)]) * filter[j];
            }
            sum >>= FILTER_BITS;
            *optr++ = clip_pixel_highbd(sum, bd);
        }
    }
}

static void highbd_resize_multistep(const uint16_t* const input, int length, uint16_t* output, int olength,
                                    uint16_t* otmp, int bd) {
    if (length == olength) {
        svt_memcpy(output, input, sizeof(output[0]) * length);
        return;
    }
    const int steps = get_down2_steps(length, olength);

    if (steps > 0) {
        uint16_t* out            = NULL;
        int       filteredlength = length;

        assert(otmp != NULL);
        uint16_t* otmp2 = otmp + get_down2_length(length, 1);
        for (int s = 0; s < steps; ++s) {
            const int             proj_filteredlength = get_down2_length(filteredlength, 1);
            const uint16_t* const in                  = (s == 0 ? input : out);
            if (s == steps - 1 && proj_filteredlength == olength) {
                out = output;
            } else {
                out = (s & 1) ? otmp2 : otmp;
            }
            if (filteredlength & 1) {
                highbd_down2_symodd(in, filteredlength, out, bd);
            } else {
                svt_av2_highbd_down2_symeven(in, filteredlength, out, bd);
            }
            filteredlength = proj_filteredlength;
        }
        if (filteredlength != olength) {
            highbd_interpolate(out, filteredlength, output, olength, bd);
        }
    } else {
        highbd_interpolate(input, length, output, olength, bd);
    }
}

static void highbd_fill_col_to_arr(uint16_t* img, int stride, int len, uint16_t* arr) {
    int       i;
    uint16_t* iptr = img;
    uint16_t* aptr = arr;
    for (i = 0; i < len; ++i, iptr += stride) {
        *aptr++ = *iptr;
    }
}

static void highbd_fill_arr_to_col(uint16_t* img, int stride, int len, uint16_t* arr) {
    int       i;
    uint16_t* iptr = img;
    uint16_t* aptr = arr;
    for (i = 0; i < len; ++i, iptr += stride) {
        *iptr = *aptr++;
    }
}

SvtErrorType svt_av2_highbd_resize_plane_c(const uint16_t* const input, int height, int width, int in_stride,
                                           uint16_t* output, int height2, int width2, int out_stride, int bd) {
    int       i;
    uint16_t* intbuf;
    uint16_t* tmpbuf;
    uint16_t* arrbuf;
    uint16_t* arrbuf2;

    SVT_MALLOC_ARRAY(intbuf, width2 * height);
    SVT_MALLOC_ARRAY(tmpbuf, AOMMAX(width, height));
    SVT_MALLOC_ARRAY(arrbuf, height);
    SVT_MALLOC_ARRAY(arrbuf2, height2);
    if (intbuf == NULL || tmpbuf == NULL || arrbuf == NULL || arrbuf2 == NULL) {
        SVT_FREE_ARRAY(intbuf);
        SVT_FREE_ARRAY(tmpbuf);
        SVT_FREE_ARRAY(arrbuf);
        SVT_FREE_ARRAY(arrbuf2);
        return SVT_ErrorInsufficientResources;
    }
    for (i = 0; i < height; ++i) {
        highbd_resize_multistep(input + in_stride * i, width, intbuf + width2 * i, width2, tmpbuf, bd);
    }
    for (i = 0; i < width2; ++i) {
        highbd_fill_col_to_arr(intbuf + i, width2, height, arrbuf);
        highbd_resize_multistep(arrbuf, height, arrbuf2, height2, tmpbuf, bd);
        highbd_fill_arr_to_col(output + i, out_stride, height2, arrbuf2);
    }

    SVT_FREE_ARRAY(intbuf);
    SVT_FREE_ARRAY(tmpbuf);
    SVT_FREE_ARRAY(arrbuf);
    SVT_FREE_ARRAY(arrbuf2);

    return SVT_ErrorNone;
}

SvtErrorType svt_av2_highbd_resize_plane_horizontal(const uint16_t* const input, int height, int width, int in_stride,
                                                    uint16_t* output, int height2, int width2, int out_stride, int bd) {
    int       i;
    uint16_t* tmpbuf;

    UNUSED(height2);
    assert(height2 == height);

    SVT_MALLOC_ARRAY(tmpbuf, sizeof(uint16_t) * AOMMAX(width, height));
    if (tmpbuf == NULL) {
        return SVT_ErrorInsufficientResources;
    }
    for (i = 0; i < height; ++i) {
        highbd_resize_multistep(input + in_stride * i, width, output + out_stride * i, width2, tmpbuf, bd);
    }

    SVT_FREE_ARRAY(tmpbuf);
    return SVT_ErrorNone;
}

#if DEBUG_SCALING
void save_YUV_to_file(char* filename, Byte y_buffer, Byte buffer_u, Byte buffer_v, uint16_t width, uint16_t height,
                      uint16_t y_stride, uint16_t stride_u, uint16_t stride_v, uint16_t org_y, uint16_t org_x,
                      uint32_t ss_x, uint32_t ss_y);

void save_YUV_to_file_highbd(char* filename, uint16_t* y_buffer, uint16_t* buffer_u, uint16_t* buffer_v, uint16_t width,
                             uint16_t height, uint16_t y_stride, uint16_t stride_u, uint16_t stride_v, uint16_t org_y,
                             uint16_t org_x, uint32_t ss_x, uint32_t ss_y);
#endif

static void pack_highbd_pic_2d(const PictureBufferDesc* pic_ptr, uint16_t* buffer_16bit[3], uint32_t ss_x,
                               uint32_t ss_y) {
    uint16_t width  = pic_ptr->y_stride;
    uint16_t height = (uint16_t)(pic_ptr->height + (2 * pic_ptr->border));
    svt_aom_pack2d_src(pic_ptr->y_buffer - (pic_ptr->border + (pic_ptr->y_stride * pic_ptr->border)),
                       pic_ptr->y_stride,
                       pic_ptr->y_buffer_bit_inc - (pic_ptr->border) - (pic_ptr->y_stride_bit_inc * pic_ptr->border),
                       pic_ptr->y_stride_bit_inc,
                       buffer_16bit[0],
                       pic_ptr->y_stride,
                       width,
                       height);

    if (buffer_16bit[1]) {
        svt_aom_pack2d_src(
            pic_ptr->u_buffer - ((pic_ptr->border >> ss_x) + (pic_ptr->u_stride * (pic_ptr->border >> ss_y))),
            pic_ptr->u_stride,
            pic_ptr->u_buffer_bit_inc -
                ((pic_ptr->border >> ss_x) + (pic_ptr->u_stride_bit_inc * (pic_ptr->border >> ss_y))),
            pic_ptr->u_stride_bit_inc,
            buffer_16bit[1],
            pic_ptr->u_stride,
            (width + ss_x) >> ss_x,
            (height + ss_y) >> ss_y);
    }
    if (buffer_16bit[2]) {
        svt_aom_pack2d_src(
            pic_ptr->v_buffer - ((pic_ptr->border >> ss_x) + (pic_ptr->v_stride * (pic_ptr->border >> ss_y))),
            pic_ptr->v_stride,
            pic_ptr->v_buffer_bit_inc -
                ((pic_ptr->border >> ss_x) + (pic_ptr->v_stride_bit_inc * (pic_ptr->border >> ss_y))),
            pic_ptr->v_stride_bit_inc,
            buffer_16bit[2],
            pic_ptr->v_stride,
            (width + ss_x) >> ss_x,
            (height + ss_y) >> ss_y);
    }
}

static void svt_aom_unpack_highbd_pic_2d(uint16_t* buffer_highbd[3], PictureBufferDesc* pic_ptr, uint32_t ss_x,
                                         uint32_t ss_y) {
    uint16_t width  = pic_ptr->y_stride;
    uint16_t height = (uint16_t)(pic_ptr->height + (2 * pic_ptr->border));

    svt_aom_un_pack2d(buffer_highbd[0],
                      pic_ptr->y_stride,
                      pic_ptr->y_buffer - (pic_ptr->border + (pic_ptr->y_stride * pic_ptr->border)),
                      pic_ptr->y_stride,
                      pic_ptr->y_buffer_bit_inc - (pic_ptr->border) - (pic_ptr->y_stride_bit_inc * pic_ptr->border),
                      pic_ptr->y_stride_bit_inc,
                      width,
                      height);

    if (buffer_highbd[1]) {
        svt_aom_un_pack2d(
            buffer_highbd[1],
            pic_ptr->u_stride,
            pic_ptr->u_buffer - ((pic_ptr->border >> ss_x) + (pic_ptr->u_stride * (pic_ptr->border >> ss_y))),
            pic_ptr->u_stride,
            pic_ptr->u_buffer_bit_inc -
                ((pic_ptr->border >> ss_x) + (pic_ptr->u_stride_bit_inc * (pic_ptr->border >> ss_y))),
            pic_ptr->u_stride_bit_inc,
            (width + ss_x) >> ss_x,
            (height + ss_y) >> ss_y);
    }

    if (buffer_highbd[2]) {
        svt_aom_un_pack2d(
            buffer_highbd[2],
            pic_ptr->v_stride,
            pic_ptr->v_buffer - ((pic_ptr->border >> ss_x) + (pic_ptr->v_stride * (pic_ptr->border >> ss_y))),
            pic_ptr->v_stride,
            pic_ptr->v_buffer_bit_inc -
                ((pic_ptr->border >> ss_x) + (pic_ptr->v_stride_bit_inc * (pic_ptr->border >> ss_y))),
            pic_ptr->v_stride_bit_inc,
            (width + ss_x) >> ss_x,
            (height + ss_y) >> ss_y);
    }
}
#endif // CONFIG_ENABLE_HIGH_BIT_DEPTH

typedef SvtErrorType (*Av1HighbdResizePlane)(const uint16_t* const input, int height, int width, int in_stride,
                                             uint16_t* output, int height2, int width2, int out_stride, int bd);
typedef SvtErrorType (*Av1ResizePlane)(const uint8_t* const input, int height, int width, int in_stride,
                                       uint8_t* output, int height2, int width2, int out_stride);

// The Lanczos filters of AVM's source downscale (av2_resize_lanczos_and_extend_frame()): 5 lobes for all the planes
#define LANCZOS_A_ENC_NONNORMATIVE 5

// One plane resized by the rational factor num / denom with the Lanczos filters of AVM, from the 8-bit samples or the
// 16-bit ones (src16, dst16) of 10-bit pictures
static void resize_plane_lanczos(const PictureBufferDesc* src, PictureBufferDesc* dst, uint16_t* const src16[],
                                 uint16_t* const dst16[], int plane, int bd, uint32_t ss_x, uint32_t ss_y, int num,
                                 int denom) {
    const int is_uv = plane > 0;
    const int src_w = is_uv ? (src->width + ss_x) >> ss_x : src->width;
    const int src_h = is_uv ? (src->height + ss_y) >> ss_y : src->height;
    const int dst_w = is_uv ? (dst->width + ss_x) >> ss_x : dst->width;
    const int dst_h = is_uv ? (dst->height + ss_y) >> ss_y : dst->height;
    const int src_s = plane == 0 ? src->y_stride : plane == 1 ? src->u_stride : src->v_stride;
    const int dst_s = plane == 0 ? dst->y_stride : plane == 1 ? dst->u_stride : dst->v_stride;
    const int sub_x = is_uv ? (int)ss_x : 0;
    const int sub_y = is_uv ? (int)ss_y : 0;
    int       ok;
    if (bd > 8) {
        ok = svt_av2_resample_plane_2d_lanczos(src16[plane],
                                               src_h,
                                               src_w,
                                               src_s,
                                               dst16[plane],
                                               dst_h,
                                               dst_w,
                                               dst_s,
                                               sub_x,
                                               sub_y,
                                               bd,
                                               denom,
                                               num,
                                               LANCZOS_A_ENC_NONNORMATIVE,
                                               LANCZOS_A_ENC_NONNORMATIVE);
    } else {
        const uint8_t* src8 = plane == 0 ? src->y_buffer : plane == 1 ? src->u_buffer : src->v_buffer;
        uint8_t*       dst8 = plane == 0 ? dst->y_buffer : plane == 1 ? dst->u_buffer : dst->v_buffer;
        ok                  = svt_av2_resample_plane_2d_8b_lanczos(src8,
                                                                   src_h,
                                                                   src_w,
                                                                   src_s,
                                                                   dst8,
                                                                   dst_h,
                                                                   dst_w,
                                                                   dst_s,
                                                                   sub_x,
                                                                   sub_y,
                                                                   bd,
                                                                   denom,
                                                                   num,
                                                                   LANCZOS_A_ENC_NONNORMATIVE,
                                                                   LANCZOS_A_ENC_NONNORMATIVE);
    }
    assert(ok);
    UNUSED(ok);
}

/*
 * Resize frame according to dst resolution.
 * Supports 8-bit / 10-bit and either packed or unpacked buffers
 * lanczos: with the Lanczos filters of AVM's source downscale when the size ratio is a fraction with terms up to 16
 */
static SvtErrorType resize_frame(const PictureBufferDesc* src, PictureBufferDesc* dst, int bd, const int num_planes,
                                 const uint32_t ss_x, const uint32_t ss_y, uint8_t is_packed,
                                 uint32_t buffer_enable_mask, uint8_t is_2bcompress, bool lanczos) {
    // As AVM (av2_scale_if_required()), the factor from the widths, the AV1 resampler when there is none. The heights
    // must give the same factor, as in avmdec's Lanczos scaling: a height clamped to 16 would be read past its end
    int lanczos_num = -1, lanczos_denom = -1;
    if (lanczos) {
        int num_v = -1, denom_v = -1;
        svt_av2_derive_scale_factor(dst->width, src->width, &lanczos_num, &lanczos_denom);
        svt_av2_derive_scale_factor(dst->height, src->height, &num_v, &denom_v);
        if (num_v != lanczos_num || denom_v != lanczos_denom) {
            lanczos_num = lanczos_denom = -1;
        }
    }
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    uint16_t* src_buffer_highbd[MAX_PLANES];
    uint16_t* dst_buffer_highbd[MAX_PLANES];
    uint16_t* src_buffer_highbd_start[MAX_PLANES];
    uint16_t* dst_buffer_highbd_start[MAX_PLANES];
    if (bd > 8 && !is_packed) {
        SVT_MALLOC_ARRAY(src_buffer_highbd[0], src->luma_size);
        SVT_MALLOC_ARRAY(src_buffer_highbd[1], src->chroma_size);
        SVT_MALLOC_ARRAY(src_buffer_highbd[2], src->chroma_size);
        SVT_MALLOC_ARRAY(dst_buffer_highbd[0], dst->luma_size);
        SVT_MALLOC_ARRAY(dst_buffer_highbd[1], dst->chroma_size);
        SVT_MALLOC_ARRAY(dst_buffer_highbd[2], dst->chroma_size);
        if (is_2bcompress) {
            // The source can be a view of the source size in the picture padded to a multiple of 8 (resized frames):
            // the 2-bit unpacking takes chroma rows by pairs, so all the (padded) rows are converted
            PictureBufferDesc src_padded = *src;
            src_padded.height            = (uint16_t)ALIGN_POWER_OF_TWO(src->height, 3);
            svt_aom_pack_highbd_pic(&src_padded, src_buffer_highbd, ss_x, ss_y);
        } else {
            pack_highbd_pic_2d(src, src_buffer_highbd, ss_x, ss_y);
        }
        src_buffer_highbd_start[0] = src_buffer_highbd[0] + src->border * src->y_stride + src->border;
        src_buffer_highbd_start[1] = src_buffer_highbd[1] + (src->border >> ss_y) * src->u_stride +
            (src->border >> ss_x);
        src_buffer_highbd_start[2] = src_buffer_highbd[2] + (src->border >> ss_y) * src->v_stride +
            (src->border >> ss_x);
        dst_buffer_highbd_start[0] = dst_buffer_highbd[0] + dst->border * dst->y_stride + dst->border;
        dst_buffer_highbd_start[1] = dst_buffer_highbd[1] + (dst->border >> ss_y) * dst->u_stride +
            (dst->border >> ss_x);
        dst_buffer_highbd_start[2] = dst_buffer_highbd[2] + (dst->border >> ss_y) * dst->v_stride +
            (dst->border >> ss_x);
    } else {
        src_buffer_highbd_start[0] = (uint16_t*)src->y_buffer;
        src_buffer_highbd_start[1] = (uint16_t*)src->u_buffer;
        src_buffer_highbd_start[2] = (uint16_t*)src->v_buffer;
        dst_buffer_highbd_start[0] = (uint16_t*)dst->y_buffer;
        dst_buffer_highbd_start[1] = (uint16_t*)dst->u_buffer;
        dst_buffer_highbd_start[2] = (uint16_t*)dst->v_buffer;
    }
#if DEBUG_SCALING
    if (bd > 8) {
        save_YUV_to_file_highbd("unscaled_pic_highbd.yuv",
                                src_buffer_highbd[0],
                                src_buffer_highbd[1],
                                src_buffer_highbd[2],
                                src->width + src->border * 2,
                                src->height + src->border * 2,
                                src->y_stride,
                                src->u_stride,
                                src->v_stride,
                                0,
                                0,
                                1,
                                1);
    } else {
        save_YUV_to_file("unscaled_pic.yuv",
                         src->y_buffer - (src->border * src->y_stride + src->border),
                         src->u_buffer - ((src->border >> ss_y) * src->u_stride + (src->border >> ss_x)),
                         src->v_buffer - ((src->border >> ss_y) * src->v_stride + (src->border >> ss_x)),
                         src->width + src->border * 2,
                         src->height + src->border * 2,
                         src->y_stride,
                         src->u_stride,
                         src->v_stride,
                         0,
                         0,
                         1,
                         1);
    }
#endif
#else
    UNUSED(bd);
    UNUSED(is_packed);
    UNUSED(is_2bcompress);
#endif

    for (int plane = 0; plane <= AOMMIN(num_planes, MAX_PLANES - 1); ++plane) {
        if (lanczos_num > 0 && lanczos_denom > 0) {
            const uint32_t plane_flag = plane == 0 ? PICTURE_BUFFER_DESC_Y_FLAG
                : plane == 1                       ? PICTURE_BUFFER_DESC_Cb_FLAG
                                                   : PICTURE_BUFFER_DESC_Cr_FLAG;
            if (buffer_enable_mask & plane_flag) {
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
                resize_plane_lanczos(src,
                                     dst,
                                     src_buffer_highbd_start,
                                     dst_buffer_highbd_start,
                                     plane,
                                     bd,
                                     ss_x,
                                     ss_y,
                                     lanczos_num,
                                     lanczos_denom);
#else
                resize_plane_lanczos(src, dst, NULL, NULL, plane, bd, ss_x, ss_y, lanczos_num, lanczos_denom);
#endif
            }
            continue;
        }
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
        if (bd > 8) {
            Av1HighbdResizePlane resize_plane_func = (src->height == dst->height)
                ? svt_av2_highbd_resize_plane_horizontal
                : svt_av2_highbd_resize_plane;
            switch (plane) {
            case 0:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) && src_buffer_highbd_start[0] &&
                    dst_buffer_highbd_start[0]) {
                    resize_plane_func(src_buffer_highbd_start[0],
                                      src->height,
                                      src->width,
                                      src->y_stride,
                                      dst_buffer_highbd_start[0],
                                      dst->height,
                                      dst->width,
                                      dst->y_stride,
                                      bd);
                }
                break;
            case 1:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) && src_buffer_highbd_start[1] &&
                    dst_buffer_highbd_start[1]) {
                    resize_plane_func(src_buffer_highbd_start[1],
                                      (src->height + ss_y) >> ss_y,
                                      (src->width + ss_x) >> ss_x,
                                      src->u_stride,
                                      dst_buffer_highbd_start[1],
                                      (dst->height + ss_y) >> ss_y,
                                      (dst->width + ss_x) >> ss_x,
                                      dst->u_stride,
                                      bd);
                }
                break;
            case 2:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) && src_buffer_highbd_start[2] &&
                    dst_buffer_highbd_start[2]) {
                    resize_plane_func(src_buffer_highbd_start[2],
                                      (src->height + ss_y) >> ss_y,
                                      (src->width + ss_x) >> ss_x,
                                      src->v_stride,
                                      dst_buffer_highbd_start[2],
                                      (dst->height + ss_y) >> ss_y,
                                      (dst->width + ss_x) >> ss_x,
                                      dst->v_stride,
                                      bd);
                }
                break;
            default:
                break;
            }
        } else
#endif
        {
            Av1ResizePlane resize_plane_func = (src->height == dst->height) ? svt_av2_resize_plane_horizontal
                                                                            : svt_av2_resize_plane;
            switch (plane) {
            case 0:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) && src->y_buffer && dst->y_buffer) {
                    resize_plane_func(src->y_buffer,
                                      src->height,
                                      src->width,
                                      src->y_stride,
                                      dst->y_buffer,
                                      dst->height,
                                      dst->width,
                                      dst->y_stride);
                }
                break;
            case 1:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) && src->u_buffer && dst->u_buffer) {
                    resize_plane_func(src->u_buffer,
                                      (src->height + ss_y) >> ss_y,
                                      (src->width + ss_x) >> ss_x,
                                      src->u_stride,
                                      dst->u_buffer,
                                      (dst->height + ss_y) >> ss_y,
                                      (dst->width + ss_x) >> ss_x,
                                      dst->u_stride);
                }
                break;
            case 2:
                if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) && src->v_buffer && dst->v_buffer) {
                    resize_plane_func(src->v_buffer,
                                      (src->height + ss_y) >> ss_y,
                                      (src->width + ss_x) >> ss_x,
                                      src->v_stride,
                                      dst->v_buffer,
                                      (dst->height + ss_y) >> ss_y,
                                      (dst->width + ss_x) >> ss_x,
                                      dst->v_stride);
                }
                break;
            default:
                break;
            }
        }
    }

    // padding before unpack to support 10-bit with 2b compressed format
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (bd > 8) {
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) && dst_buffer_highbd_start[0]) {
            svt_aom_generate_padding16_bit(
                dst_buffer_highbd_start[0], dst->y_stride, dst->width, dst->height, dst->border, dst->border);
        }
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) && dst_buffer_highbd_start[1]) {
            svt_aom_generate_padding16_bit(dst_buffer_highbd_start[1],
                                           dst->u_stride,
                                           (dst->width + ss_x) >> ss_x,
                                           (dst->height + ss_y) >> ss_y,
                                           (dst->border + ss_x) >> ss_x,
                                           (dst->border + ss_y) >> ss_y);
        }
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) && dst_buffer_highbd_start[2]) {
            svt_aom_generate_padding16_bit(dst_buffer_highbd_start[2],
                                           dst->u_stride,
                                           (dst->width + ss_x) >> ss_x,
                                           (dst->height + ss_y) >> ss_y,
                                           (dst->border + ss_x) >> ss_x,
                                           (dst->border + ss_y) >> ss_y);
        }
    } else
#endif
    {
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) && dst->y_buffer) {
            svt_aom_generate_padding(dst->y_buffer, dst->y_stride, dst->width, dst->height, dst->border, dst->border);
        }
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) && dst->u_buffer) {
            svt_aom_generate_padding(dst->u_buffer,
                                     dst->u_stride,
                                     (dst->width + ss_x) >> ss_x,
                                     (dst->height + ss_y) >> ss_y,
                                     (dst->border + ss_x) >> ss_x,
                                     (dst->border + ss_y) >> ss_y);
        }
        if ((buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) && dst->v_buffer) {
            svt_aom_generate_padding(dst->v_buffer,
                                     dst->v_stride,
                                     (dst->width + ss_x) >> ss_x,
                                     (dst->height + ss_y) >> ss_y,
                                     (dst->border + ss_x) >> ss_x,
                                     (dst->border + ss_y) >> ss_y);
        }
    }

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#if DEBUG_SCALING
    if (bd > 8) {
        save_YUV_to_file_highbd("scaled_pic_highbd.yuv",
                                dst_buffer_highbd[0],
                                dst_buffer_highbd[1],
                                dst_buffer_highbd[2],
                                dst->width + dst->border * 2,
                                dst->height + dst->border * 2,
                                dst->y_stride,
                                dst->u_stride,
                                dst->v_stride,
                                0,
                                0,
                                1,
                                1);
    } else {
        save_YUV_to_file("scaled_pic.yuv",
                         dst->y_buffer,
                         dst->u_buffer,
                         dst->v_buffer,
                         dst->width + dst->border * 2,
                         dst->height + dst->border * 2,
                         dst->y_stride,
                         dst->u_stride,
                         dst->v_stride,
                         0,
                         0,
                         1,
                         1);
    }
#endif
    if (bd > 8 && !is_packed) {
        if (is_2bcompress) {
            svt_aom_unpack_highbd_pic(dst_buffer_highbd, dst, ss_x, ss_y);
        } else {
            svt_aom_unpack_highbd_pic_2d(dst_buffer_highbd, dst, ss_x, ss_y);
        }
        SVT_FREE(src_buffer_highbd[0]);
        SVT_FREE(src_buffer_highbd[1]);
        SVT_FREE(src_buffer_highbd[2]);
        SVT_FREE(dst_buffer_highbd[0]);
        SVT_FREE(dst_buffer_highbd[1]);
        SVT_FREE(dst_buffer_highbd[2]);
    }
#endif
    return SVT_ErrorNone;
}

SvtErrorType svt_aom_resize_frame(const PictureBufferDesc* src, PictureBufferDesc* dst, int bd, const int num_planes,
                                  const uint32_t ss_x, const uint32_t ss_y, uint8_t is_packed,
                                  uint32_t buffer_enable_mask, uint8_t is_2bcompress) {
    return resize_frame(src, dst, bd, num_planes, ss_x, ss_y, is_packed, buffer_enable_mask, is_2bcompress, false);
}

SvtErrorType svt_aom_resize_frame_lanczos(const PictureBufferDesc* src, PictureBufferDesc* dst, int bd,
                                          const int num_planes, const uint32_t ss_x, const uint32_t ss_y,
                                          uint8_t is_packed, uint8_t is_2bcompress) {
    return resize_frame(
        src, dst, bd, num_planes, ss_x, ss_y, is_packed, PICTURE_BUFFER_DESC_FULL_MASK, is_2bcompress, true);
}

int32_t svt_aom_get_frame_update_type(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    // Reasons why not use gf_group->update_type:
    //   1. It is valid only in 2nd pass of 2-pass encoding or lap_rc is true. E.g. It's invalid in 1-pass CQP mode.
    //   2. It is set in RC process, so can't use it in processes before RC.
    if (pcs->frm_hdr.frame_type == KEY_FRAME) {
        return SVT_AV2_KF_UPDATE;
    }

    if (scs->max_temporal_layers > 0) {
        if (pcs->temporal_layer_index == 0) {
            return SVT_AV2_ARF_UPDATE;
        } else if (pcs->temporal_layer_index == pcs->hierarchical_levels) {
            return SVT_AV2_LF_UPDATE;
        } else {
            return SVT_AV2_INTNL_ARF_UPDATE;
        }
    } else {
        return SVT_AV2_LF_UPDATE;
    }
}

SvtErrorType svt_aom_downscaled_source_buffer_desc_ctor(PictureBufferDesc** picture_ptr,
                                                        PictureBufferDesc*  picture_ptr_for_reference,
                                                        resize_params_type  spr_params) {
    PictureBufferDescInitData initData;

    initData.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    initData.max_width          = spr_params.encoding_width;
    initData.max_height         = spr_params.encoding_height;
    initData.bit_depth          = picture_ptr_for_reference->bit_depth;
    initData.color_format       = picture_ptr_for_reference->color_format;
    initData.split_mode         = (picture_ptr_for_reference->bit_depth > SVT_EIGHT_BIT &&
                           picture_ptr_for_reference->packed_flag == false)
                ? true
                : false;
    initData.border             = picture_ptr_for_reference->border;

    SVT_NEW(*picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&initData);

    return SVT_ErrorNone;
}

/*
 * Get the index of downscaled input pictures or reference pictures in 2D array
 * from the resize denominator, the index starts from 0 (denom 8, unscaled)
 */
uint8_t svt_aom_get_denom_idx(uint8_t scale_denom) {
    uint8_t denom_idx = (uint8_t)(scale_denom - SCALE_NUMERATOR);
    return denom_idx;
}

/*
 * Modify encoder parameters and structures that depend on picture resolution
 * Performed after a source picture has been scaled
 */
// coded_width x coded_height: the size of a resized frame (spr_params has it padded to a multiple of 8)
void scale_pcs_params(SequenceControlSet* scs, PictureParentControlSet* pcs, resize_params_type spr_params,
                      uint16_t coded_width, uint16_t coded_height) {
    Av1Common* cm = pcs->av1_cm;

    // frame sizes
    cm->frm_size.frame_width   = spr_params.encoding_width;
    cm->frm_size.frame_height  = spr_params.encoding_height;
    cm->frm_size.render_width  = pcs->render_width;
    cm->frm_size.render_height = pcs->render_height;

    // align width and height to be a multiple of 8
    uint16_t aligned_width  = (uint16_t)ALIGN_POWER_OF_TWO(spr_params.encoding_width, 3);
    uint16_t aligned_height = (uint16_t)ALIGN_POWER_OF_TWO(spr_params.encoding_height, 3);

    // remove this assertion because decoder specify allowing the width can be multiple of 8
    // encoder should fix the issue if downscaled pictures are not 8 pixel aligned
    //assert((aligned_width == spr_params.encoding_width) &&
    //       "Downscaled width needs to be a multiple of 8 "
    //       "(otherwise not yet implemented)");

    // change frame width and height params in pcs
    pcs->frame_width  = spr_params.encoding_width;
    pcs->frame_height = spr_params.encoding_height;

    pcs->aligned_width  = aligned_width;
    pcs->aligned_height = aligned_height;

    // number of SBs
    const uint16_t frame_sb_size     = block_size_wide[svt_aom_get_frame_sb_bsize(scs, pcs->slice_type)];
    const uint16_t picture_sb_width  = (uint16_t)((aligned_width + frame_sb_size - 1) / frame_sb_size);
    const uint16_t picture_sb_height = (uint16_t)((aligned_height + frame_sb_size - 1) / frame_sb_size);

    pcs->picture_sb_width  = picture_sb_width; // TODO: use this instead of re-computing
    pcs->picture_sb_height = picture_sb_height;

    // number of b64s
    const uint16_t picture_b64_width  = (uint16_t)((aligned_width + scs->b64_size - 1) / scs->b64_size);
    const uint16_t picture_b64_height = (uint16_t)((aligned_height + scs->b64_size - 1) / scs->b64_size);
    pcs->b64_total_count              = picture_b64_width * picture_b64_height;

    // mi params
    cm->mi_stride = picture_sb_width * (frame_sb_size >> MI_SIZE_LOG2);
    cm->mi_cols   = aligned_width >> MI_SIZE_LOG2;
    cm->mi_rows   = aligned_height >> MI_SIZE_LOG2;

    // AV2 frame size: the coded size of a resized frame, signalled as it differs from the sequence max size. As for a
    // source whose size is not a multiple of 8, the pictures and the mi grids have the size padded to 8; the mi grids,
    // the tiles and the TIP frame follow it in picture management, the allocations stay at the max size.
    // No LCR: the render size is the frame size
    AV2_COMMON* const av2_cm = pcs->av2_cm;
    av2_cm->width            = pcs->frame_resize_enabled ? coded_width : (int)scs->seq_header.max_frame_width;
    av2_cm->height           = pcs->frame_resize_enabled ? coded_height : (int)scs->seq_header.max_frame_height;
    av2_cm->render_width     = av2_cm->width;
    av2_cm->render_height    = av2_cm->height;

    svt_aom_derive_input_resolution(&pcs->input_resolution, spr_params.encoding_width * spr_params.encoding_height);

    if (pcs->frame_resize_enabled == true) {
        pcs->av2_cm->features.allow_ref_frame_mvs = 0;
    } else {
        if (pcs->slice_type == I_SLICE) {
            pcs->av2_cm->features.allow_ref_frame_mvs = 0;
        } else {
            pcs->av2_cm->features.allow_ref_frame_mvs = scs->mfmv_enabled;
        }
    }
}

/*
 * Memory allocation for donwscaled reconstructed reference pictures
 */
static SvtErrorType allocate_downscaled_reference_pics(PictureBufferDesc**      downscaled_reference_picture_ptr,
                                                       PictureBufferDesc*       picture_ptr_for_reference,
                                                       PictureParentControlSet* pcs) {
    PictureBufferDescInitData ref_pic_buf_desc_init_data;

    // Initialize the various Picture types
    ref_pic_buf_desc_init_data.max_width          = pcs->frame_width; // aligned_width;
    ref_pic_buf_desc_init_data.max_height         = pcs->frame_height; // aligned_height;
    ref_pic_buf_desc_init_data.bit_depth          = pcs->scs->encoder_bit_depth;
    ref_pic_buf_desc_init_data.color_format       = pcs->scs->static_config.encoder_color_format;
    ref_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;

    ref_pic_buf_desc_init_data.border = picture_ptr_for_reference->border;
    ref_pic_buf_desc_init_data.mfmv   = pcs->scs->mfmv_enabled;

    //TODO:12bit
    if (ref_pic_buf_desc_init_data.bit_depth == SVT_TEN_BIT) {
        // Hsan: set split_mode to 0 to construct the packed reference buffer (used @ EP)

        // align with svt_reference_object_ctor()
        // Use 10bit here to use in MD
        ref_pic_buf_desc_init_data.split_mode = true;
        ref_pic_buf_desc_init_data.bit_depth  = SVT_TEN_BIT;
        SVT_NEW(*downscaled_reference_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&ref_pic_buf_desc_init_data);
    } else {
        // Hsan: set split_mode to 0 to as 8BIT input
        ref_pic_buf_desc_init_data.split_mode = false;
        SVT_NEW(*downscaled_reference_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&ref_pic_buf_desc_init_data);
    }

    return SVT_ErrorNone;
}

/*
 * Memory allocation for donwscaled source reference pictures
 */
static SvtErrorType allocate_downscaled_source_reference_pics(PictureBufferDesc** input_padded_pic,
                                                              PictureBufferDesc** quarter_downsampled_picture_ptr,
                                                              PictureBufferDesc** sixteenth_downsampled_picture_ptr,
                                                              PictureBufferDesc*  picture_ptr_for_reference,
                                                              resize_params_type  spr_params) {
    PictureBufferDescInitData initData;

    initData.buffer_enable_mask = PICTURE_BUFFER_DESC_LUMA_MASK;
    initData.max_width          = spr_params.encoding_width;
    initData.max_height         = spr_params.encoding_height;
    initData.bit_depth          = picture_ptr_for_reference->bit_depth;
    initData.color_format       = picture_ptr_for_reference->color_format;
    initData.split_mode         = (picture_ptr_for_reference->bit_depth > SVT_EIGHT_BIT) ? true : false;
    initData.border             = picture_ptr_for_reference->border;

    SVT_NEW(*input_padded_pic, svt_picture_buffer_desc_ctor, (Ptr)&initData);

    initData.buffer_enable_mask = PICTURE_BUFFER_DESC_LUMA_MASK;
    initData.max_width          = spr_params.encoding_width >> 1;
    initData.max_height         = spr_params.encoding_height >> 1;
    initData.bit_depth          = picture_ptr_for_reference->bit_depth;
    initData.color_format       = picture_ptr_for_reference->color_format;
    initData.split_mode         = (picture_ptr_for_reference->bit_depth > SVT_EIGHT_BIT) ? true : false;
    initData.border             = picture_ptr_for_reference->border >> 1;

    SVT_NEW(*quarter_downsampled_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&initData);

    initData.buffer_enable_mask = PICTURE_BUFFER_DESC_LUMA_MASK;
    initData.max_width          = spr_params.encoding_width >> 2;
    initData.max_height         = spr_params.encoding_height >> 2;
    initData.bit_depth          = picture_ptr_for_reference->bit_depth;
    initData.color_format       = picture_ptr_for_reference->color_format;
    initData.split_mode         = (picture_ptr_for_reference->bit_depth > SVT_EIGHT_BIT) ? true : false;
    initData.border             = picture_ptr_for_reference->border >> 2;

    SVT_NEW(*sixteenth_downsampled_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&initData);
    return SVT_ErrorNone;
}

/*
 * The scaled copies of a reference live while frames use them. A frame takes the copies of its references at its size
 * (svt_aom_scale_rec_references(), scale_source_references()) and releases them with its references
 * (svt_aom_release_scaled_rec_refs(), svt_aom_release_scaled_source_refs()). Each take and release frees the copies of
 * the other sizes that no frame uses, which keeps the last one used for the next frames of its size. The object frees
 * the rest when it is recycled for a new picture.
 */
static void free_unused_source_copies(PaReferenceObject* obj, uint8_t keep_idx) {
    for (uint8_t idx = 0; idx < NUM_RESIZE_SCALES + 1; idx++) {
        if (idx == keep_idx) {
            continue;
        }
        svt_block_on_mutex(obj->resize_mutex[idx]);
        if (!obj->downscaled_users[idx]) {
            SVT_DELETE(obj->downscaled_input_padded_picture_ptr[idx]);
            SVT_DELETE(obj->downscaled_quarter_downsampled_picture_ptr[idx]);
            SVT_DELETE(obj->downscaled_sixteenth_downsampled_picture_ptr[idx]);
            obj->downscaled_input_padded_picture_ptr[idx]          = NULL;
            obj->downscaled_quarter_downsampled_picture_ptr[idx]   = NULL;
            obj->downscaled_sixteenth_downsampled_picture_ptr[idx] = NULL;
        }
        svt_release_mutex(obj->resize_mutex[idx]);
    }
}

static void free_unused_rec_copies(ReferenceObject* obj, uint8_t keep_idx) {
    for (uint8_t idx = 0; idx < NUM_RESIZE_SCALES + 1; idx++) {
        if (idx == keep_idx) {
            continue;
        }
        svt_block_on_mutex(obj->resize_mutex[idx]);
        if (!obj->downscaled_users[idx]) {
            SVT_DELETE(obj->downscaled_reference_picture[idx]);
            SVT_DELETE(obj->downscaled_reference_picture16b[idx]);
            obj->downscaled_reference_picture[idx]    = NULL;
            obj->downscaled_reference_picture16b[idx] = NULL;
        }
        svt_release_mutex(obj->resize_mutex[idx]);
    }
}

// Release the copies of the PA references that the frame took in scale_source_references(), before the references
void svt_aom_release_scaled_source_refs(PictureParentControlSet* pcs) {
    const uint8_t resize_denom_idx = svt_aom_get_denom_idx(pcs->resize_denom);
    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ref++) {
        PaReferenceObject* ref_object = pcs->scaled_pa_ref_obj[ref];
        if (ref_object) {
            svt_block_on_mutex(ref_object->resize_mutex[resize_denom_idx]);
            ref_object->downscaled_users[resize_denom_idx]--;
            svt_release_mutex(ref_object->resize_mutex[resize_denom_idx]);
            free_unused_source_copies(ref_object, resize_denom_idx);
            pcs->scaled_pa_ref_obj[ref] = NULL;
        }
    }
}

// Release the copies of the recon references that the frame took in svt_aom_scale_rec_references(), before the
// references
void svt_aom_release_scaled_rec_refs(PictureControlSet* pcs) {
    const uint8_t resize_denom_idx = svt_aom_get_denom_idx(pcs->ppcs->resize_denom);
    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ref++) {
        ReferenceObject* ref_object = pcs->scaled_ref_obj[ref];
        if (ref_object) {
            svt_block_on_mutex(ref_object->resize_mutex[resize_denom_idx]);
            ref_object->downscaled_users[resize_denom_idx]--;
            svt_release_mutex(ref_object->resize_mutex[resize_denom_idx]);
            free_unused_rec_copies(ref_object, resize_denom_idx);
            pcs->scaled_ref_obj[ref] = NULL;
        }
    }
}

/*
 * Allocate memory and perform scaling of the source reference picture (references to the current picture)
 * and its decimated/filtered versions to match with the input picture resolution
 * This is used in the open-loop stage.
 */
void scale_source_references(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureBufferDesc* input_pic) {
    PaReferenceObject* ref_object;

    uint8_t        resize_denom_idx = svt_aom_get_denom_idx(pcs->resize_denom);
    const int32_t  num_planes       = 0; // Y only
    const uint32_t ss_x             = scs->subsampling_x;
    const uint32_t ss_y             = scs->subsampling_y;
    for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
        ref_object = (PaReferenceObject*)pcs->ref_pa_pic_ptr_array[ref]->object_ptr;

        uint64_t ref_picture_number = pcs->ref_pic_poc_array[ref];

        PictureBufferDesc* ref_pic_ptr = ref_object->input_padded_pic;

        // if the size of the reference pic is different than the size of the input pic, then scale references
        if (ref_pic_ptr->width != input_pic->width) {
            bool do_resize = false;

            svt_block_on_mutex(ref_object->resize_mutex[resize_denom_idx]);
            if (ref_object->downscaled_input_padded_picture_ptr[resize_denom_idx] == NULL) {
                resize_params_type spr_params = {pcs->frame_width, // aligned_width
                                                 pcs->frame_height}; // aligned_height

                // Allocate downsampled reference picture buffer descriptors
                allocate_downscaled_source_reference_pics(
                    &ref_object->downscaled_input_padded_picture_ptr[resize_denom_idx],
                    &ref_object->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx],
                    &ref_object->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx],
                    ref_pic_ptr,
                    spr_params);

                do_resize = true;
            }

            // skip the duplicated scaling on the same reference picture
            if (ref_object->downscaled_picture_number[resize_denom_idx] != ref_picture_number) {
                do_resize = true;
            }

            if (do_resize) {
                PictureBufferDesc* down_ref_pic_ptr = ref_object->downscaled_input_padded_picture_ptr[resize_denom_idx];

                // downsample input padded picture buffer
                svt_aom_resize_frame(ref_pic_ptr,
                                     down_ref_pic_ptr,
                                     8, // only 8-bit buffer needed for open-loop processing
                                     num_planes,
                                     ss_x,
                                     ss_y,
                                     0, // is_packed
                                     PICTURE_BUFFER_DESC_LUMA_MASK, // buffer_enable_mask
                                     0); // is_2bcompress

                // 1/4 & 1/16 input picture downsampling
                svt_aom_downsample_filtering_input_picture(
                    pcs,
                    down_ref_pic_ptr,
                    ref_object->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx],
                    ref_object->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx]);

                ref_object->downscaled_picture_number[resize_denom_idx] = ref_picture_number;
            }
            ref_object->downscaled_users[resize_denom_idx]++;

            svt_release_mutex(ref_object->resize_mutex[resize_denom_idx]);
            pcs->scaled_pa_ref_obj[ref] = ref_object;
            free_unused_source_copies(ref_object, resize_denom_idx);
        }
    }
}

/*
 * Allocate memory and perform scaling of the input reference picture (current picture)
 * and its decimated/filtered versions to match with the input picture resolution
 * This is used in the open-loop stage.
 */
static void scale_input_references(PictureParentControlSet* pcs, resize_params_type resize_params) {
    uint8_t resize_denom_idx = svt_aom_get_denom_idx(pcs->resize_denom);

    // reference structures (padded pictures + downsampled versions)
    PaReferenceObject* src_object     = (PaReferenceObject*)pcs->pa_ref_pic_wrapper->object_ptr;
    PictureBufferDesc* padded_pic_ptr = src_object->input_padded_pic;
    bool               do_resize      = false;

    svt_block_on_mutex(src_object->resize_mutex[resize_denom_idx]);

    if (src_object->downscaled_input_padded_picture_ptr[resize_denom_idx] == NULL) {
        // Allocate downsampled reference picture buffer descriptors
        allocate_downscaled_source_reference_pics(
            &src_object->downscaled_input_padded_picture_ptr[resize_denom_idx],
            &src_object->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx],
            &src_object->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx],
            padded_pic_ptr,
            resize_params);
        do_resize = true;
    }

    if (src_object->downscaled_picture_number[resize_denom_idx] != pcs->picture_number) {
        do_resize = true;
    }

    if (do_resize) {
        padded_pic_ptr               = src_object->downscaled_input_padded_picture_ptr[resize_denom_idx];
        PictureBufferDesc* input_pic = pcs->enhanced_pic;

        Byte padded_pic_org = padded_pic_ptr->y_buffer - padded_pic_ptr->border -
            padded_pic_ptr->border * padded_pic_ptr->y_stride;
        Byte input_pic_org = input_pic->y_buffer - input_pic->border - input_pic->border * input_pic->y_stride;
        for (uint32_t row = 0; row < (uint32_t)(input_pic->height + 2 * input_pic->border); row++) {
            svt_memcpy(padded_pic_org + row * padded_pic_ptr->y_stride,
                       input_pic_org + row * input_pic->y_stride,
                       sizeof(uint8_t) * input_pic->y_stride);
        }

        // 1/4 & 1/16 downsampled input picture
        svt_aom_downsample_filtering_input_picture(
            pcs,
            padded_pic_ptr,
            src_object->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx],
            src_object->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx]);

        src_object->downscaled_picture_number[resize_denom_idx] = pcs->picture_number;
    }
    // The frame's own downscaled source stays until the object is recycled (svt_pa_reference_object_reset()): the frames
    // of this size that use the picture as a reference read it, and a copy scaled from the reference would differ
    src_object->downscaled_users[resize_denom_idx]++;

    svt_release_mutex(src_object->resize_mutex[resize_denom_idx]);
}

// 10-bit encodes: the 16-bit (non-split) copy of a reference picture at the size of the frame
static SvtErrorType allocate_downscaled_reference_pic16b(PictureBufferDesc**      downscaled_reference_picture_ptr,
                                                         PictureBufferDesc*       picture_ptr_for_reference,
                                                         PictureParentControlSet* pcs) {
    PictureBufferDescInitData init_data = {0};
    init_data.max_width                 = pcs->frame_width;
    init_data.max_height                = pcs->frame_height;
    init_data.bit_depth                 = SVT_TEN_BIT;
    init_data.color_format              = pcs->scs->static_config.encoder_color_format;
    init_data.buffer_enable_mask        = PICTURE_BUFFER_DESC_FULL_MASK;
    init_data.border                    = picture_ptr_for_reference->border;
    init_data.split_mode                = false;
    SVT_NEW(*downscaled_reference_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)&init_data);
    return SVT_ErrorNone;
}

// avm_highbd_convolve8_c() on 8-bit samples (the same arithmetic as at bd = 8): 2-D 8-tap convolution with steps in
// 1/16 pel, for w x h up to 16 x 16
void svt_av2_convolve8_scaled_8bit(const uint8_t* src, ptrdiff_t src_stride, uint8_t* dst, ptrdiff_t dst_stride,
                                   const InterpKernel* filter, int x0_q4, int x_step_q4, int y0_q4, int y_step_q4,
                                   int w, int h) {
    uint8_t   temp[64 * 135];
    const int intermediate_height = (((h - 1) * y_step_q4 + y0_q4) >> SUBPEL_BITS) + SUBPEL_TAPS;
    assert(w <= 64 && h <= 64 && x_step_q4 <= 64 && (y_step_q4 <= 32 || (y_step_q4 <= 64 && h <= 32)));
    const uint8_t* src_h = src - src_stride * (SUBPEL_TAPS / 2 - 1) - (SUBPEL_TAPS / 2 - 1);
    for (int y = 0; y < intermediate_height; ++y) {
        int x_q4 = x0_q4;
        for (int x = 0; x < w; ++x) {
            const uint8_t* const src_x    = &src_h[x_q4 >> SUBPEL_BITS];
            const int16_t* const x_filter = filter[x_q4 & SUBPEL_MASK];
            int                  sum      = 0;
            for (int k = 0; k < SUBPEL_TAPS; ++k) {
                sum += src_x[k] * x_filter[k];
            }
            temp[y * 64 + x] = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
            x_q4 += x_step_q4;
        }
        src_h += src_stride;
    }
    for (int x = 0; x < w; ++x) {
        int y_q4 = y0_q4;
        for (int y = 0; y < h; ++y) {
            const uint8_t* const src_y    = &temp[(y_q4 >> SUBPEL_BITS) * 64 + x];
            const int16_t* const y_filter = filter[y_q4 & SUBPEL_MASK];
            int                  sum      = 0;
            for (int k = 0; k < SUBPEL_TAPS; ++k) {
                sum += src_y[k * 64] * y_filter[k];
            }
            dst[y * dst_stride + x] = clip_pixel(ROUND_POWER_OF_TWO(sum, FILTER_BITS));
            y_q4 += y_step_q4;
        }
    }
}

// The copy at the size of the frame of an 8-bit reference of another size, made as AVM's encoder makes the copies its
// searches use (av2_scale_references() -> av2_resize_and_extend_frame_c()): 8-tap convolutions by blocks of 16x16, the
// filter and phase of encode_without_recode(), from the size of the frame against the source
static void scale_reference_8bit(const PictureBufferDesc* src, PictureBufferDesc* dst, int src_w, int src_h, int dst_w,
                                 int dst_h, int source_w, int source_h, int num_planes) {
    // 2:1 bilinear (8-tap smooth at 320x180 and below), 4:3 bilinear, the others 8-tap smooth
    const bool bilinear = ((dst_w << 1) == source_w && (dst_h << 1) == source_h && dst_w * dst_h > 320 * 180) ||
        ((dst_w << 2) == 3 * source_w && (dst_h << 2) == 3 * source_h);
    const InterpKernel* const kernel       = bilinear ? av2_bilinear_filters : av2_sub_pel_filters_8smooth;
    const int                 phase_scaler = 8;
    for (int i = 0; i < AOMMIN(num_planes, MAX_PLANES); ++i) {
        const int            factor     = i == 0 ? 1 : 2;
        const uint8_t* const src_buf    = i == 0 ? src->y_buffer : i == 1 ? src->u_buffer : src->v_buffer;
        uint8_t* const       dst_buf    = i == 0 ? dst->y_buffer : i == 1 ? dst->u_buffer : dst->v_buffer;
        const int            src_stride = i == 0 ? src->y_stride : i == 1 ? src->u_stride : src->v_stride;
        const int            dst_stride = i == 0 ? dst->y_stride : i == 1 ? dst->u_stride : dst->v_stride;
        for (int y = 0; y < dst_h; y += 16) {
            const int y_q4 = y * (16 / factor) * src_h / dst_h + phase_scaler;
            for (int x = 0; x < dst_w; x += 16) {
                const int x_q4 = x * (16 / factor) * src_w / dst_w + phase_scaler;
                svt_av2_convolve8_scaled_8bit(
                    src_buf + (y / factor) * src_h / dst_h * src_stride + (x / factor) * src_w / dst_w,
                    src_stride,
                    dst_buf + (y / factor) * dst_stride + (x / factor),
                    dst_stride,
                    kernel,
                    x_q4 & 0xf,
                    16 * src_w / dst_w,
                    y_q4 & 0xf,
                    16 * src_h / dst_h,
                    16 / factor,
                    16 / factor);
            }
        }
        // The searches read the border
        const int ss = i == 0 ? 0 : 1;
        svt_aom_generate_padding(dst_buf,
                                 dst_stride,
                                 (dst->width + ss) >> ss,
                                 (dst->height + ss) >> ss,
                                 (dst->border + ss) >> ss,
                                 (dst->border + ss) >> ss);
    }
}

/*
 * Allocate memory and perform scaling of the reconstructed reference pictures
 * to match with the input picture resolution
 */
void svt_aom_scale_rec_references(PictureControlSet* pcs, PictureBufferDesc* input_pic) {
    ReferenceObject* ref_object;

    PictureParentControlSet* ppcs = pcs->ppcs;
    SequenceControlSet*      scs  = ppcs->scs;

    uint8_t        resize_denom_idx = svt_aom_get_denom_idx(ppcs->resize_denom);
    const int32_t  num_planes       = av1_num_planes(&scs->seq_header.color_config);
    const uint32_t ss_x             = scs->subsampling_x;
    const uint32_t ss_y             = scs->subsampling_y;
    for (int ref = 0; ref < ppcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
        ref_object = (ReferenceObject*)pcs->ref_pic_ptr_array[ref]->object_ptr;

        uint64_t ref_picture_number = ppcs->ref_pic_poc_array[ref];

        PictureBufferDesc* ref_pic_ptr = svt_aom_get_ref_pic_buffer(pcs, ref);
        // if the size of the reference pic is different than the size of the input pic, then scale references
        if (ref_pic_ptr->width != input_pic->width) {
            bool do_resize = false;

            svt_block_on_mutex(ref_object->resize_mutex[resize_denom_idx]);

            PictureBufferDesc* down_ref_pic8bit = ref_object->downscaled_reference_picture[resize_denom_idx];

            PictureBufferDesc* down_ref_pic_ptr = down_ref_pic8bit;

            if (down_ref_pic_ptr != NULL) {
                if (ref_pic_ptr->bit_depth != down_ref_pic_ptr->bit_depth) {
                    SVT_DELETE(ref_object->downscaled_reference_picture[resize_denom_idx]);
                    down_ref_pic8bit = NULL;
                    down_ref_pic_ptr = NULL;
                }
            }

            if (down_ref_pic_ptr == NULL) {
                // Allocate downsampled reference picture buffer descriptors
                allocate_downscaled_reference_pics(
                    &ref_object->downscaled_reference_picture[resize_denom_idx], ref_pic_ptr, ppcs);

                down_ref_pic8bit = ref_object->downscaled_reference_picture[resize_denom_idx];
                do_resize        = true;
            }
            // 10-bit encodes: a 16-bit copy too, made from the 16-bit reference
            if (ref_object->reference_picture16b && !ref_object->downscaled_reference_picture16b[resize_denom_idx]) {
                allocate_downscaled_reference_pic16b(&ref_object->downscaled_reference_picture16b[resize_denom_idx],
                                                     ref_object->reference_picture16b,
                                                     ppcs);
                do_resize = true;
            }

            // skip the duplicated scaling on the same reference picture
            if (ref_object->downscaled_picture_number[resize_denom_idx] != ref_picture_number) {
                do_resize = true;
            }

            if (do_resize) {
                if (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
                    // As AVM, from the signalled size of the reference to the size of the frame
                    const YV12_BUFFER_CONFIG* const ref_buf = &ref_object->avm_ref_buf.buf;
                    scale_reference_8bit(ref_object->reference_picture,
                                         down_ref_pic8bit,
                                         ref_buf->y_crop_width,
                                         ref_buf->y_crop_height,
                                         ppcs->av2_cm->width,
                                         ppcs->av2_cm->height,
                                         scs->max_input_luma_width - scs->max_input_pad_right,
                                         scs->max_input_luma_height - scs->max_input_pad_bottom,
                                         num_planes);
                } else {
                    // downsample input padded picture buffer
                    svt_aom_resize_frame(ref_object->reference_picture,
                                         down_ref_pic8bit,
                                         down_ref_pic8bit->bit_depth,
                                         num_planes,
                                         ss_x,
                                         ss_y,
                                         down_ref_pic8bit->packed_flag,
                                         PICTURE_BUFFER_DESC_FULL_MASK, // buffer_enable_mask
                                         0); // is_2bcompress
                }
                PictureBufferDesc* const down_ref_pic16b =
                    ref_object->downscaled_reference_picture16b[resize_denom_idx];
                if (down_ref_pic16b) {
                    svt_aom_resize_frame(ref_object->reference_picture16b,
                                         down_ref_pic16b,
                                         down_ref_pic16b->bit_depth,
                                         num_planes,
                                         ss_x,
                                         ss_y,
                                         down_ref_pic16b->packed_flag,
                                         PICTURE_BUFFER_DESC_FULL_MASK, // buffer_enable_mask
                                         0); // is_2bcompress
                }

                ref_object->downscaled_picture_number[resize_denom_idx] = ref_picture_number;
            }
            ref_object->downscaled_users[resize_denom_idx]++;

            svt_release_mutex(ref_object->resize_mutex[resize_denom_idx]);
            pcs->scaled_ref_obj[ref] = ref_object;
            free_unused_rec_copies(ref_object, resize_denom_idx);
        }
    }
}

/*
 * Check if width of input and reference <reconstructed> pictures match.
 * if not, return pointers to downscaled reference picture of the correct resolution
 */
void svt_aom_use_scaled_rec_refs_if_needed(PictureControlSet* pcs, PictureBufferDesc* input_pic,
                                           ReferenceObject* ref_obj, PictureBufferDesc** ref_pic, uint8_t hbd_md) {
    if ((*ref_pic)->width != input_pic->width) {
        uint8_t resize_denom_idx = svt_aom_get_denom_idx(pcs->ppcs->resize_denom);
        // hbd_md: the 16-bit copy (10-bit encodes)
        if (hbd_md) {
            assert(ref_obj->downscaled_reference_picture16b[resize_denom_idx] != NULL);
            *ref_pic = ref_obj->downscaled_reference_picture16b[resize_denom_idx];
        } else {
            assert(ref_obj->downscaled_reference_picture[resize_denom_idx] != NULL);
            *ref_pic = ref_obj->downscaled_reference_picture[resize_denom_idx];
        }
    }
    assert((*ref_pic)->width == input_pic->width);
}

/*
 * Check if width of input and reference <source> pictures match.
 * if not, return pointers to downscaled reference picture of the correct resolution.
 * These are used in the open-loop stage.
 */
void svt_aom_use_scaled_source_refs_if_needed(PictureParentControlSet* pcs, PictureBufferDesc* input_pic,
                                              PaReferenceObject* ref_obj, PictureBufferDesc** ref_pic_ptr,
                                              PictureBufferDesc** quarter_ref_pic_ptr,
                                              PictureBufferDesc** sixteenth_ref_pic_ptr) {
    if ((*ref_pic_ptr)->width != input_pic->width) {
        uint8_t resize_denom_idx = svt_aom_get_denom_idx(pcs->resize_denom);

        assert(ref_obj->downscaled_input_padded_picture_ptr[resize_denom_idx] != NULL);

        *ref_pic_ptr           = ref_obj->downscaled_input_padded_picture_ptr[resize_denom_idx];
        *quarter_ref_pic_ptr   = ref_obj->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx];
        *sixteenth_ref_pic_ptr = ref_obj->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx];
    }
    assert((*ref_pic_ptr)->width == input_pic->width);
}

void svt_aom_reset_resized_picture(SequenceControlSet* scs, PictureParentControlSet* pcs,
                                   PictureBufferDesc* input_pic) {
    resize_params_type spr_params = {input_pic->width, // encoding_width
                                     input_pic->height}; // encoding_height
    pcs->resize_denom             = SCALE_NUMERATOR;
    pcs->frame_resize_enabled     = false;
    pcs->render_width             = input_pic->width;
    pcs->render_height            = input_pic->height;
    // restore frame size (width) which was changed by frame resize
    scale_pcs_params(scs, pcs, spr_params, input_pic->width, input_pic->height);
    // delete picture buffer allocated by frame resize
    // TODO: reuse the buffer if current picture's denominator is the same as previous one's.
    SVT_DELETE(pcs->enhanced_downscaled_pic);
}

// The resolution pattern of the AVM CTC (AVM av2/encoder/scale.c, RESIZE_PATTERN) for low delay
static uint8_t get_resolution_ratio_pattern1(const int display_order_hint) {
    uint8_t       new_denom           = 8;
    const uint8_t denom_indices8[8]   = {8, 10, 12, 14, 16, 15, 13, 9};
    const uint8_t denom_indices16[16] = {8, 9, 10, 11, 12, 13, 14, 15, 16, 15, 14, 13, 12, 11, 10, 9};
    int           chunk_size          = display_order_hint % 48;
    if (chunk_size < 8) {
        new_denom = denom_indices8[chunk_size];
    } else if (chunk_size < 16) {
        new_denom = 8;
    } else if (chunk_size < 32) {
        new_denom = denom_indices16[chunk_size - 16];
    } else {
        new_denom = 8;
    }
    return new_denom;
}

// The resolution pattern of the AVM CTC for random access
static uint8_t get_resolution_ratio_pattern2(const int display_order_hint) {
    uint8_t new_denom  = 8;
    int     chunk_size = display_order_hint % 65;
    if (chunk_size < 17) {
        new_denom = 8;
    } else if (chunk_size < 33) {
        new_denom = 16;
    } else if (chunk_size < 49) {
        new_denom = 8;
    } else {
        new_denom = 12;
    }
    return new_denom;
}

static uint8_t calculate_next_resize_scale(const SequenceControlSet* scs, const PictureParentControlSet* pcs) {
    // Choose an arbitrary random number
    static unsigned int seed = 56789;

    const SvtAv2EncConfiguration* cfg       = &scs->static_config;
    uint8_t                       new_denom = SCALE_NUMERATOR;

    // if (reduced_still_picture_hdr) return SCALE_NUMERATOR; // TODO: reduced_still_picture_hdr not supported
    switch (cfg->resize_mode) {
    case RESIZE_NONE:
        new_denom = SCALE_NUMERATOR;
        break;
    case RESIZE_FIXED:
        if (pcs->frm_hdr.frame_type == KEY_FRAME) {
            new_denom = cfg->resize_kf_denom;
        } else {
            new_denom = cfg->resize_denom;
        }
        break;
    case RESIZE_RANDOM:
        new_denom = lcg_rand16(&seed) % 9 + 8;
        break;
    case RESIZE_DYNAMIC:
        new_denom = scs->resize_pending_params.resize_denom;
        break;
    case RESIZE_PATTERN: {
        // As AVM: the display order from the last shown key frame, the low delay pattern without frame reordering
        const int display_order_hint = (int)(pcs->picture_number - pcs->last_idr_picture);
        new_denom = cfg->pred_structure == LOW_DELAY ? get_resolution_ratio_pattern1(display_order_hint)
                                                     : get_resolution_ratio_pattern2(display_order_hint);
        break;
    }
    case RESIZE_RANDOM_ACCESS: {
        switch (pcs->resize_evt.scale_mode) {
        case RESIZE_NONE:
            new_denom = SCALE_NUMERATOR;
            break;
        case RESIZE_FIXED:
            if (pcs->frm_hdr.frame_type == KEY_FRAME) {
                new_denom = pcs->resize_evt.scale_kf_denom;
            } else {
                new_denom = pcs->resize_evt.scale_denom;
            }
            break;
        case RESIZE_RANDOM:
            new_denom = lcg_rand16(&seed) % 9 + 8;
            break;
        default:
            svt_aom_assert_err(0, "unknown resize random access mode");
        }
        break;
    }
    default:
        svt_aom_assert_err(0, "unknown resize mode");
    }
    return new_denom;
}

/*
 * If frame resize is enabled, determine the resize denominator for current picture,
 * perform resizing of source picture and
 * adjust resolution related parameters
 */
void svt_aom_init_resize_picture(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    PictureBufferDesc* input_pic = pcs->enhanced_unscaled_pic;
    // The source size, before its padding to a multiple of 8
    const uint16_t source_width  = (uint16_t)(input_pic->width - scs->pad_right);
    const uint16_t source_height = (uint16_t)(input_pic->height - scs->pad_bottom);

    resize_params_type spr_params = {source_width, // encoding_width
                                     source_height}; // encoding_height
    bool               do_resize  = false;

    // step 1: calculate resized resolution
    pcs->resize_denom = SCALE_NUMERATOR;
    if (scs->static_config.resize_mode > RESIZE_NONE) {
        pcs->resize_denom = calculate_next_resize_scale(scs, pcs);
    }
    pcs->frame_resize_enabled = (pcs->resize_denom == SCALE_NUMERATOR ? false : true);
    if (pcs->frame_resize_enabled == true) {
        calculate_scaled_size_helper(&spr_params.encoding_width, pcs->resize_denom);
        calculate_scaled_size_helper(&spr_params.encoding_height, pcs->resize_denom);
    }
    // The coded size is the scaled size of the source (av2_calculate_scaled_size()). The scaled picture is padded to a
    // multiple of 8, as the input is
    const uint16_t scaled_width  = spr_params.encoding_width;
    const uint16_t scaled_height = spr_params.encoding_height;
    spr_params.encoding_width    = (uint16_t)ALIGN_POWER_OF_TWO(scaled_width, 3);
    spr_params.encoding_height   = (uint16_t)ALIGN_POWER_OF_TWO(scaled_height, 3);
    pcs->render_width  = spr_params.encoding_width;
    pcs->render_height = spr_params.encoding_height;

    // step 3: resize source picture to downscaled picture

    // delete picture buffer allocated by frame resize
    // TODO: reuse the buffer if current picture's denom is the same as previous one's.
    SVT_DELETE(pcs->enhanced_downscaled_pic);

    if (spr_params.encoding_width != input_pic->width || spr_params.encoding_height != input_pic->height) {
        do_resize = true;
    }

    if (do_resize) {
        // Allocate downsampled picture buffer descriptor
        svt_aom_downscaled_source_buffer_desc_ctor(&pcs->enhanced_downscaled_pic, input_pic, spr_params);

        const int32_t  num_planes = av1_num_planes(&scs->seq_header.color_config);
        const uint32_t ss_x       = scs->subsampling_x;
        const uint32_t ss_y       = scs->subsampling_y;

        // downsample picture buffer
        assert(pcs->enhanced_downscaled_pic);
        PictureBufferDesc* scaled_pic = pcs->enhanced_downscaled_pic;
        scaled_pic->width             = scaled_width;
        scaled_pic->height            = scaled_height;
        PictureBufferDesc source_pic  = *input_pic;
        source_pic.width              = source_width;
        source_pic.height             = source_height;
        // As AVM, with the Lanczos filters
        svt_aom_resize_frame_lanczos(&source_pic,
                                     scaled_pic,
                                     scaled_pic->bit_depth,
                                     num_planes,
                                     ss_x,
                                     ss_y,
                                     scaled_pic->packed_flag,
                                     1); // is_2bcompress
        scaled_pic->width  = spr_params.encoding_width;
        scaled_pic->height = spr_params.encoding_height;
        svt_aom_pad_picture_right_bottom(scaled_pic,
                                         spr_params.encoding_width - scaled_width,
                                         spr_params.encoding_height - scaled_height,
                                         scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT);
        svt_aom_pad_input_picture_borders(scs, scaled_pic);

        // use downscaled picture instead of original res for mode decision, encoding loop etc
        // after temporal filtering and motion estimation
        pcs->enhanced_pic = pcs->enhanced_downscaled_pic;

        scale_pcs_params(scs, pcs, spr_params, scaled_width, scaled_height);

        scale_input_references(pcs, spr_params);

        if (pcs->slice_type != I_SLICE) {
            scale_source_references(scs, pcs, pcs->enhanced_pic);
        }
    } else {
        // pcs previously might be used and dirty in params
        // clean up if current frame doesn't need scaling
        pcs->enhanced_pic = pcs->enhanced_unscaled_pic;
        svt_aom_reset_resized_picture(scs, pcs, input_pic);
    }
}
