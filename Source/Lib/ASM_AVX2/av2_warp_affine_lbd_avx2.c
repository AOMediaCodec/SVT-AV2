/*
 * Copyright (c) 2019, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#include <immintrin.h>
#include "common_dsp_rtcd.h"
#include "warped_motion.h"
#include "av2/common/convolve2.h"
#include "av2/common/warp_motion2.h"

/* av2_warped_filter as 8-bit coefficients for _mm256_maddubs_epi16, each row ordered as taps
   (0, 4, 1, 5, 2, 6, 3, 7): the products are summed in the pairs (0 + 4), (1 + 5), (2 + 6), (3 + 7), and no
   pair of this table can reach the 16-bit saturation of maddubs (largest pair: 255 * 127). Generated from
   av2_warped_filter. */
/* clang-format off */
DECLARE_ALIGNED(8, static const int8_t, av2_warped_filter_8bit[WARPEDPIXEL_PREC_SHIFTS * 7 + 1][8]) = {
    {127,   0,   1,   0,   0,   0,   0,   0}, {126,   0,   2,   0,   0,   0,   0,   0},
    {124,   0,   4,   0,   0,   0,   0,   0}, {122,   0,   6,   0,   0,   0,   0,   0},
    {120,   0,   8,   0,   0,   0,   0,   0}, {118,   0,  10,   0,   0,   0,   0,   0},
    {116,   0,  12,   0,   0,   0,   0,   0}, {114,   0,  14,   0,   0,   0,   0,   0},
    {112,   0,  16,   0,   0,   0,   0,   0}, {110,   0,  18,   0,   0,   0,   0,   0},
    {108,   0,  20,   0,   0,   0,   0,   0}, {106,   0,  22,   0,   0,   0,   0,   0},
    {104,   0,  24,   0,   0,   0,   0,   0}, {102,   0,  26,   0,   0,   0,   0,   0},
    {100,   0,  28,   0,   0,   0,   0,   0}, { 98,   0,  30,   0,   0,   0,   0,   0},
    { 96,   0,  32,   0,   0,   0,   0,   0}, { 94,   0,  34,   0,   0,   0,   0,   0},
    { 92,   0,  36,   0,   0,   0,   0,   0}, { 90,   0,  38,   0,   0,   0,   0,   0},
    { 88,   0,  40,   0,   0,   0,   0,   0}, { 86,   0,  42,   0,   0,   0,   0,   0},
    { 84,   0,  44,   0,   0,   0,   0,   0}, { 82,   0,  46,   0,   0,   0,   0,   0},
    { 80,   0,  48,   0,   0,   0,   0,   0}, { 78,   0,  50,   0,   0,   0,   0,   0},
    { 76,   0,  52,   0,   0,   0,   0,   0}, { 74,   0,  54,   0,   0,   0,   0,   0},
    { 72,   0,  56,   0,   0,   0,   0,   0}, { 70,   0,  58,   0,   0,   0,   0,   0},
    { 68,   0,  60,   0,   0,   0,   0,   0}, { 66,   0,  62,   0,   0,   0,   0,   0},
    { 64,   0,  64,   0,   0,   0,   0,   0}, { 62,   0,  66,   0,   0,   0,   0,   0},
    { 60,   0,  68,   0,   0,   0,   0,   0}, { 58,   0,  70,   0,   0,   0,   0,   0},
    { 56,   0,  72,   0,   0,   0,   0,   0}, { 54,   0,  74,   0,   0,   0,   0,   0},
    { 52,   0,  76,   0,   0,   0,   0,   0}, { 50,   0,  78,   0,   0,   0,   0,   0},
    { 48,   0,  80,   0,   0,   0,   0,   0}, { 46,   0,  82,   0,   0,   0,   0,   0},
    { 44,   0,  84,   0,   0,   0,   0,   0}, { 42,   0,  86,   0,   0,   0,   0,   0},
    { 40,   0,  88,   0,   0,   0,   0,   0}, { 38,   0,  90,   0,   0,   0,   0,   0},
    { 36,   0,  92,   0,   0,   0,   0,   0}, { 34,   0,  94,   0,   0,   0,   0,   0},
    { 32,   0,  96,   0,   0,   0,   0,   0}, { 30,   0,  98,   0,   0,   0,   0,   0},
    { 28,   0, 100,   0,   0,   0,   0,   0}, { 26,   0, 102,   0,   0,   0,   0,   0},
    { 24,   0, 104,   0,   0,   0,   0,   0}, { 22,   0, 106,   0,   0,   0,   0,   0},
    { 20,   0, 108,   0,   0,   0,   0,   0}, { 18,   0, 110,   0,   0,   0,   0,   0},
    { 16,   0, 112,   0,   0,   0,   0,   0}, { 14,   0, 114,   0,   0,   0,   0,   0},
    { 12,   0, 116,   0,   0,   0,   0,   0}, { 10,   0, 118,   0,   0,   0,   0,   0},
    {  8,   0, 120,   0,   0,   0,   0,   0}, {  6,   0, 122,   0,   0,   0,   0,   0},
    {  4,   0, 124,   0,   0,   0,   0,   0}, {  2,   0, 126,   0,   0,   0,   0,   0},
    {  0,   0, 127,   0,   1,   0,   0,   0}, { -1,   0, 127,   0,   2,   0,   0,   0},
    { -2,   0, 127,   0,   4,   0,  -1,   0}, { -3,   0, 126,   0,   6,   0,  -1,   0},
    { -3,   0, 125,   0,   8,   0,  -2,   0}, { -4,   0, 124,   0,  11,   0,  -3,   0},
    { -5,   0, 123,   0,  13,   0,  -3,   0}, { -5,   0, 121,   0,  15,   0,  -3,   0},
    { -6,   0, 120,   0,  18,   0,  -4,   0}, { -7,   0, 119,   0,  20,   0,  -4,   0},
    { -7,   0, 118,   0,  22,   0,  -5,   0}, { -8,   0, 116,   0,  25,   0,  -5,   0},
    { -8,   0, 115,   0,  27,   0,  -6,   0}, { -9,   0, 113,   0,  30,   0,  -6,   0},
    { -9,   0, 112,   0,  32,   0,  -7,   0}, { -9,   0, 110,   0,  34,   0,  -7,   0},
    {-10,   0, 108,   0,  37,   0,  -7,   0}, {-10,   0, 107,   0,  39,   0,  -8,   0},
    {-10,   0, 105,   0,  41,   0,  -8,   0}, {-11,   0, 103,   0,  44,   0,  -8,   0},
    {-11,   0, 101,   0,  47,   0,  -9,   0}, {-11,   0,  99,   0,  49,   0,  -9,   0},
    {-11,   0,  97,   0,  51,   0,  -9,   0}, {-11,   0,  95,   0,  54,   0, -10,   0},
    {-11,   0,  93,   0,  56,   0, -10,   0}, {-12,   0,  91,   0,  59,   0, -10,   0},
    {-12,   0,  89,   0,  61,   0, -10,   0}, {-12,   0,  87,   0,  64,   0, -11,   0},
    {-12,   0,  85,   0,  66,   0, -11,   0}, {-12,   0,  82,   0,  69,   0, -11,   0},
    {-12,   0,  80,   0,  71,   0, -11,   0}, {-12,   0,  78,   0,  73,   0, -11,   0},
    {-11,   0,  75,   0,  75,   0, -11,   0}, {-11,   0,  73,   0,  78,   0, -12,   0},
    {-11,   0,  71,   0,  80,   0, -12,   0}, {-11,   0,  69,   0,  82,   0, -12,   0},
    {-11,   0,  66,   0,  85,   0, -12,   0}, {-11,   0,  64,   0,  87,   0, -12,   0},
    {-10,   0,  61,   0,  89,   0, -12,   0}, {-10,   0,  59,   0,  91,   0, -12,   0},
    {-10,   0,  56,   0,  93,   0, -11,   0}, {-10,   0,  54,   0,  95,   0, -11,   0},
    { -9,   0,  51,   0,  97,   0, -11,   0}, { -9,   0,  49,   0,  99,   0, -11,   0},
    { -9,   0,  47,   0, 101,   0, -11,   0}, { -8,   0,  44,   0, 103,   0, -11,   0},
    { -8,   0,  41,   0, 105,   0, -10,   0}, { -8,   0,  39,   0, 107,   0, -10,   0},
    { -7,   0,  37,   0, 108,   0, -10,   0}, { -7,   0,  34,   0, 110,   0,  -9,   0},
    { -7,   0,  32,   0, 112,   0,  -9,   0}, { -6,   0,  30,   0, 113,   0,  -9,   0},
    { -6,   0,  27,   0, 115,   0,  -8,   0}, { -5,   0,  25,   0, 116,   0,  -8,   0},
    { -5,   0,  22,   0, 118,   0,  -7,   0}, { -4,   0,  20,   0, 119,   0,  -7,   0},
    { -4,   0,  18,   0, 120,   0,  -6,   0}, { -3,   0,  15,   0, 121,   0,  -5,   0},
    { -3,   0,  13,   0, 123,   0,  -5,   0}, { -3,   0,  11,   0, 124,   0,  -4,   0},
    { -2,   0,   8,   0, 125,   0,  -3,   0}, { -1,   0,   6,   0, 126,   0,  -3,   0},
    { -1,   0,   4,   0, 127,   0,  -2,   0}, {  0,   0,   2,   0, 127,   0,  -1,   0},
    {  0,   0,   0,   0, 127,   0,   1,   0}, {  0,   0,  -1,   0, 127,   0,   2,   0},
    {  1,  -1,  -3,   0, 127,   0,   4,   0}, {  1,  -2,  -4,   1, 126,   0,   6,   0},
    {  1,  -3,  -5,   1, 126,   0,   8,   0}, {  1,  -4,  -6,   1, 125,   0,  11,   0},
    {  1,  -4,  -7,   1, 124,   0,  13,   0}, {  2,  -5,  -8,   1, 123,   0,  15,   0},
    {  2,  -6,  -9,   1, 122,   0,  18,   0}, {  2,  -6, -10,   1, 121,   0,  20,   0},
    {  2,  -7, -11,   2, 120,   0,  22,   0}, {  2,  -8, -12,   2, 119,   0,  25,   0},
    {  3,  -8, -13,   2, 117,   0,  27,   0}, {  3,  -9, -13,   2, 116,   0,  29,   0},
    {  3, -10, -14,   3, 114,   0,  32,   0}, {  3, -10, -15,   2, 113,   0,  35,   0},
    {  3, -11, -15,   3, 111,   0,  37,   0}, {  3, -11, -16,   3, 109,   0,  40,   0},
    {  3, -12, -16,   3, 108,   0,  42,   0}, {  4, -13, -17,   3, 106,   0,  45,   0},
    {  4, -13, -17,   3, 104,   0,  47,   0}, {  4, -14, -17,   3, 102,   0,  50,   0},
    {  4, -14, -17,   3, 100,   0,  52,   0}, {  4, -15, -18,   4,  98,   0,  55,   0},
    {  4, -15, -18,   3,  96,   0,  58,   0}, {  4, -16, -18,   4,  94,   0,  60,   0},
    {  4, -16, -18,   4,  91,   0,  63,   0}, {  4, -16, -18,   4,  89,   0,  65,   0},
    {  4, -17, -18,   4,  87,   0,  68,   0}, {  4, -17, -18,   4,  85,   0,  70,   0},
    {  4, -17, -18,   4,  82,   0,  73,   0}, {  4, -17, -18,   4,  80,   0,  75,   0},
    {  4, -18, -18,   4,  78,   0,  78,   0}, {  4, -18, -17,   4,  75,   0,  80,   0},
    {  4, -18, -17,   4,  73,   0,  82,   0}, {  4, -18, -17,   4,  70,   0,  85,   0},
    {  4, -18, -17,   4,  68,   0,  87,   0}, {  4, -18, -16,   4,  65,   0,  89,   0},
    {  4, -18, -16,   4,  63,   0,  91,   0}, {  4, -18, -16,   4,  60,   0,  94,   0},
    {  3, -18, -15,   4,  58,   0,  96,   0}, {  4, -18, -15,   4,  55,   0,  98,   0},
    {  3, -17, -14,   4,  52,   0, 100,   0}, {  3, -17, -14,   4,  50,   0, 102,   0},
    {  3, -17, -13,   4,  47,   0, 104,   0}, {  3, -17, -13,   4,  45,   0, 106,   0},
    {  3, -16, -12,   3,  42,   0, 108,   0}, {  3, -16, -11,   3,  40,   0, 109,   0},
    {  3, -15, -11,   3,  37,   0, 111,   0}, {  2, -15, -10,   3,  35,   0, 113,   0},
    {  3, -14, -10,   3,  32,   0, 114,   0}, {  2, -13,  -9,   3,  29,   0, 116,   0},
    {  2, -13,  -8,   3,  27,   0, 117,   0}, {  2, -12,  -8,   2,  25,   0, 119,   0},
    {  2, -11,  -7,   2,  22,   0, 120,   0}, {  1, -10,  -6,   2,  20,   0, 121,   0},
    {  1,  -9,  -6,   2,  18,   0, 122,   0}, {  1,  -8,  -5,   2,  15,   0, 123,   0},
    {  1,  -7,  -4,   1,  13,   0, 124,   0}, {  1,  -6,  -4,   1,  11,   0, 125,   0},
    {  1,  -5,  -3,   1,   8,   0, 126,   0}, {  1,  -4,  -2,   1,   6,   0, 126,   0},
    {  0,  -3,  -1,   1,   4,   0, 127,   0}, {  0,  -1,   0,   0,   2,   0, 127,   0},
    {  0,   1,   0,   0,   0,   0, 127,   0}, {  0,   2,   0,   0,  -1,   0, 127,   0},
    {  0,   4,   1,  -2,  -3,   1, 127,   0}, {  0,   6,   1,  -2,  -5,   1, 127,   0},
    {  0,   8,   2,  -3,  -6,   1, 126,   0}, { -1,  11,   2,  -4,  -7,   2, 126,  -1},
    { -1,  13,   3,  -5,  -8,   2, 125,  -1}, { -1,  16,   3,  -6, -10,   3, 124,  -1},
    { -1,  18,   4,  -7, -11,   3, 123,  -1}, { -1,  20,   4,  -7, -12,   3, 122,  -1},
    { -1,  23,   4,  -8, -13,   3, 121,  -1}, { -2,  25,   5,  -9, -14,   4, 120,  -1},
    { -1,  27,   5, -10, -15,   4, 119,  -1}, { -1,  30,   5, -11, -16,   4, 118,  -1},
    { -2,  33,   6, -12, -17,   5, 116,  -1}, { -2,  35,   6, -12, -17,   5, 114,  -1},
    { -2,  38,   6, -13, -18,   5, 113,  -1}, { -2,  41,   7, -14, -19,   6, 111,  -2},
    { -2,  43,   7, -15, -19,   6, 110,  -2}, { -2,  46,   7, -15, -20,   6, 108,  -2},
    { -2,  49,   7, -16, -20,   6, 106,  -2}, { -2,  51,   7, -16, -21,   7, 104,  -2},
    { -2,  54,   7, -17, -21,   7, 102,  -2}, { -2,  56,   8, -18, -21,   7, 100,  -2},
    { -2,  59,   8, -18, -22,   7,  98,  -2}, { -2,  62,   8, -19, -22,   7,  96,  -2},
    { -2,  64,   8, -19, -22,   7,  94,  -2}, { -2,  67,   8, -20, -22,   8,  91,  -2},
    { -2,  69,   8, -20, -22,   8,  89,  -2}, { -2,  72,   8, -21, -22,   8,  87,  -2},
    { -2,  74,   8, -21, -21,   8,  84,  -2}, { -2,  77,   8, -21, -22,   8,  82,  -2},
    { -2,  79,   8, -21, -21,   8,  79,  -2}, { -2,  82,   8, -22, -21,   8,  77,  -2},
    { -2,  84,   8, -21, -21,   8,  74,  -2}, { -2,  87,   8, -22, -21,   8,  72,  -2},
    { -2,  89,   8, -22, -20,   8,  69,  -2}, { -2,  91,   8, -22, -20,   8,  67,  -2},
    { -2,  94,   7, -22, -19,   8,  64,  -2}, { -2,  96,   7, -22, -19,   8,  62,  -2},
    { -2,  98,   7, -22, -18,   8,  59,  -2}, { -2, 100,   7, -21, -18,   8,  56,  -2},
    { -2, 102,   7, -21, -17,   7,  54,  -2}, { -2, 104,   7, -21, -16,   7,  51,  -2},
    { -2, 106,   6, -20, -16,   7,  49,  -2}, { -2, 108,   6, -20, -15,   7,  46,  -2},
    { -2, 110,   6, -19, -15,   7,  43,  -2}, { -2, 111,   6, -19, -14,   7,  41,  -2},
    { -1, 113,   5, -18, -13,   6,  38,  -2}, { -1, 114,   5, -17, -12,   6,  35,  -2},
    { -1, 116,   5, -17, -12,   6,  33,  -2}, { -1, 118,   4, -16, -11,   5,  30,  -1},
    { -1, 119,   4, -15, -10,   5,  27,  -1}, { -1, 120,   4, -14,  -9,   5,  25,  -2},
    { -1, 121,   3, -13,  -8,   4,  23,  -1}, { -1, 122,   3, -12,  -7,   4,  20,  -1},
    { -1, 123,   3, -11,  -7,   4,  18,  -1}, { -1, 124,   3, -10,  -6,   3,  16,  -1},
    { -1, 125,   2,  -8,  -5,   3,  13,  -1}, { -1, 126,   2,  -7,  -4,   2,  11,  -1},
    {  0, 126,   1,  -6,  -3,   2,   8,   0}, {  0, 127,   1,  -5,  -2,   1,   6,   0},
    {  0, 127,   1,  -3,  -2,   1,   4,   0}, {  0, 127,   0,  -1,   0,   0,   2,   0},
    {  0, 127,   0,   0,   0,   0,   1,   0}, {  0, 127,   0,   2,   0,   0,  -1,   0},
    {  0, 127,   0,   4,   1,  -1,  -3,   0}, {  0, 126,   0,   6,   1,  -2,  -4,   1},
    {  0, 126,   0,   8,   1,  -3,  -5,   1}, {  0, 125,   0,  11,   1,  -4,  -6,   1},
    {  0, 124,   0,  13,   1,  -4,  -7,   1}, {  0, 123,   0,  15,   2,  -5,  -8,   1},
    {  0, 122,   0,  18,   2,  -6,  -9,   1}, {  0, 121,   0,  20,   2,  -6, -10,   1},
    {  0, 120,   0,  22,   2,  -7, -11,   2}, {  0, 119,   0,  25,   2,  -8, -12,   2},
    {  0, 117,   0,  27,   3,  -8, -13,   2}, {  0, 116,   0,  29,   3,  -9, -13,   2},
    {  0, 114,   0,  32,   3, -10, -14,   3}, {  0, 113,   0,  35,   3, -10, -15,   2},
    {  0, 111,   0,  37,   3, -11, -15,   3}, {  0, 109,   0,  40,   3, -11, -16,   3},
    {  0, 108,   0,  42,   3, -12, -16,   3}, {  0, 106,   0,  45,   4, -13, -17,   3},
    {  0, 104,   0,  47,   4, -13, -17,   3}, {  0, 102,   0,  50,   4, -14, -17,   3},
    {  0, 100,   0,  52,   4, -14, -17,   3}, {  0,  98,   0,  55,   4, -15, -18,   4},
    {  0,  96,   0,  58,   4, -15, -18,   3}, {  0,  94,   0,  60,   4, -16, -18,   4},
    {  0,  91,   0,  63,   4, -16, -18,   4}, {  0,  89,   0,  65,   4, -16, -18,   4},
    {  0,  87,   0,  68,   4, -17, -18,   4}, {  0,  85,   0,  70,   4, -17, -18,   4},
    {  0,  82,   0,  73,   4, -17, -18,   4}, {  0,  80,   0,  75,   4, -17, -18,   4},
    {  0,  78,   0,  78,   4, -18, -18,   4}, {  0,  75,   0,  80,   4, -18, -17,   4},
    {  0,  73,   0,  82,   4, -18, -17,   4}, {  0,  70,   0,  85,   4, -18, -17,   4},
    {  0,  68,   0,  87,   4, -18, -17,   4}, {  0,  65,   0,  89,   4, -18, -16,   4},
    {  0,  63,   0,  91,   4, -18, -16,   4}, {  0,  60,   0,  94,   4, -18, -16,   4},
    {  0,  58,   0,  96,   3, -18, -15,   4}, {  0,  55,   0,  98,   4, -18, -15,   4},
    {  0,  52,   0, 100,   3, -17, -14,   4}, {  0,  50,   0, 102,   3, -17, -14,   4},
    {  0,  47,   0, 104,   3, -17, -13,   4}, {  0,  45,   0, 106,   3, -17, -13,   4},
    {  0,  42,   0, 108,   3, -16, -12,   3}, {  0,  40,   0, 109,   3, -16, -11,   3},
    {  0,  37,   0, 111,   3, -15, -11,   3}, {  0,  35,   0, 113,   2, -15, -10,   3},
    {  0,  32,   0, 114,   3, -14, -10,   3}, {  0,  29,   0, 116,   2, -13,  -9,   3},
    {  0,  27,   0, 117,   2, -13,  -8,   3}, {  0,  25,   0, 119,   2, -12,  -8,   2},
    {  0,  22,   0, 120,   2, -11,  -7,   2}, {  0,  20,   0, 121,   1, -10,  -6,   2},
    {  0,  18,   0, 122,   1,  -9,  -6,   2}, {  0,  15,   0, 123,   1,  -8,  -5,   2},
    {  0,  13,   0, 124,   1,  -7,  -4,   1}, {  0,  11,   0, 125,   1,  -6,  -4,   1},
    {  0,   8,   0, 126,   1,  -5,  -3,   1}, {  0,   6,   0, 126,   1,  -4,  -2,   1},
    {  0,   4,   0, 127,   0,  -3,  -1,   1}, {  0,   2,   0, 127,   0,  -1,   0,   0},
    {  0,   0,   0, 127,   0,   1,   0,   0}, {  0,  -1,   0, 127,   0,   2,   0,   0},
    {  0,  -2,   0, 127,   0,   4,   0,  -1}, {  0,  -3,   0, 126,   0,   6,   0,  -1},
    {  0,  -3,   0, 125,   0,   8,   0,  -2}, {  0,  -4,   0, 124,   0,  11,   0,  -3},
    {  0,  -5,   0, 123,   0,  13,   0,  -3}, {  0,  -5,   0, 121,   0,  15,   0,  -3},
    {  0,  -6,   0, 120,   0,  18,   0,  -4}, {  0,  -7,   0, 119,   0,  20,   0,  -4},
    {  0,  -7,   0, 118,   0,  22,   0,  -5}, {  0,  -8,   0, 116,   0,  25,   0,  -5},
    {  0,  -8,   0, 115,   0,  27,   0,  -6}, {  0,  -9,   0, 113,   0,  30,   0,  -6},
    {  0,  -9,   0, 112,   0,  32,   0,  -7}, {  0,  -9,   0, 110,   0,  34,   0,  -7},
    {  0, -10,   0, 108,   0,  37,   0,  -7}, {  0, -10,   0, 107,   0,  39,   0,  -8},
    {  0, -10,   0, 105,   0,  41,   0,  -8}, {  0, -11,   0, 103,   0,  44,   0,  -8},
    {  0, -11,   0, 101,   0,  47,   0,  -9}, {  0, -11,   0,  99,   0,  49,   0,  -9},
    {  0, -11,   0,  97,   0,  51,   0,  -9}, {  0, -11,   0,  95,   0,  54,   0, -10},
    {  0, -11,   0,  93,   0,  56,   0, -10}, {  0, -12,   0,  91,   0,  59,   0, -10},
    {  0, -12,   0,  89,   0,  61,   0, -10}, {  0, -12,   0,  87,   0,  64,   0, -11},
    {  0, -12,   0,  85,   0,  66,   0, -11}, {  0, -12,   0,  82,   0,  69,   0, -11},
    {  0, -12,   0,  80,   0,  71,   0, -11}, {  0, -12,   0,  78,   0,  73,   0, -11},
    {  0, -11,   0,  75,   0,  75,   0, -11}, {  0, -11,   0,  73,   0,  78,   0, -12},
    {  0, -11,   0,  71,   0,  80,   0, -12}, {  0, -11,   0,  69,   0,  82,   0, -12},
    {  0, -11,   0,  66,   0,  85,   0, -12}, {  0, -11,   0,  64,   0,  87,   0, -12},
    {  0, -10,   0,  61,   0,  89,   0, -12}, {  0, -10,   0,  59,   0,  91,   0, -12},
    {  0, -10,   0,  56,   0,  93,   0, -11}, {  0, -10,   0,  54,   0,  95,   0, -11},
    {  0,  -9,   0,  51,   0,  97,   0, -11}, {  0,  -9,   0,  49,   0,  99,   0, -11},
    {  0,  -9,   0,  47,   0, 101,   0, -11}, {  0,  -8,   0,  44,   0, 103,   0, -11},
    {  0,  -8,   0,  41,   0, 105,   0, -10}, {  0,  -8,   0,  39,   0, 107,   0, -10},
    {  0,  -7,   0,  37,   0, 108,   0, -10}, {  0,  -7,   0,  34,   0, 110,   0,  -9},
    {  0,  -7,   0,  32,   0, 112,   0,  -9}, {  0,  -6,   0,  30,   0, 113,   0,  -9},
    {  0,  -6,   0,  27,   0, 115,   0,  -8}, {  0,  -5,   0,  25,   0, 116,   0,  -8},
    {  0,  -5,   0,  22,   0, 118,   0,  -7}, {  0,  -4,   0,  20,   0, 119,   0,  -7},
    {  0,  -4,   0,  18,   0, 120,   0,  -6}, {  0,  -3,   0,  15,   0, 121,   0,  -5},
    {  0,  -3,   0,  13,   0, 123,   0,  -5}, {  0,  -3,   0,  11,   0, 124,   0,  -4},
    {  0,  -2,   0,   8,   0, 125,   0,  -3}, {  0,  -1,   0,   6,   0, 126,   0,  -3},
    {  0,  -1,   0,   4,   0, 127,   0,  -2}, {  0,   0,   0,   2,   0, 127,   0,  -1},
    {  0,   0,   0,   0,   0, 127,   0,   1}, {  0,   0,   0,   0,   0, 126,   0,   2},
    {  0,   0,   0,   0,   0, 124,   0,   4}, {  0,   0,   0,   0,   0, 122,   0,   6},
    {  0,   0,   0,   0,   0, 120,   0,   8}, {  0,   0,   0,   0,   0, 118,   0,  10},
    {  0,   0,   0,   0,   0, 116,   0,  12}, {  0,   0,   0,   0,   0, 114,   0,  14},
    {  0,   0,   0,   0,   0, 112,   0,  16}, {  0,   0,   0,   0,   0, 110,   0,  18},
    {  0,   0,   0,   0,   0, 108,   0,  20}, {  0,   0,   0,   0,   0, 106,   0,  22},
    {  0,   0,   0,   0,   0, 104,   0,  24}, {  0,   0,   0,   0,   0, 102,   0,  26},
    {  0,   0,   0,   0,   0, 100,   0,  28}, {  0,   0,   0,   0,   0,  98,   0,  30},
    {  0,   0,   0,   0,   0,  96,   0,  32}, {  0,   0,   0,   0,   0,  94,   0,  34},
    {  0,   0,   0,   0,   0,  92,   0,  36}, {  0,   0,   0,   0,   0,  90,   0,  38},
    {  0,   0,   0,   0,   0,  88,   0,  40}, {  0,   0,   0,   0,   0,  86,   0,  42},
    {  0,   0,   0,   0,   0,  84,   0,  44}, {  0,   0,   0,   0,   0,  82,   0,  46},
    {  0,   0,   0,   0,   0,  80,   0,  48}, {  0,   0,   0,   0,   0,  78,   0,  50},
    {  0,   0,   0,   0,   0,  76,   0,  52}, {  0,   0,   0,   0,   0,  74,   0,  54},
    {  0,   0,   0,   0,   0,  72,   0,  56}, {  0,   0,   0,   0,   0,  70,   0,  58},
    {  0,   0,   0,   0,   0,  68,   0,  60}, {  0,   0,   0,   0,   0,  66,   0,  62},
    {  0,   0,   0,   0,   0,  64,   0,  64}, {  0,   0,   0,   0,   0,  62,   0,  66},
    {  0,   0,   0,   0,   0,  60,   0,  68}, {  0,   0,   0,   0,   0,  58,   0,  70},
    {  0,   0,   0,   0,   0,  56,   0,  72}, {  0,   0,   0,   0,   0,  54,   0,  74},
    {  0,   0,   0,   0,   0,  52,   0,  76}, {  0,   0,   0,   0,   0,  50,   0,  78},
    {  0,   0,   0,   0,   0,  48,   0,  80}, {  0,   0,   0,   0,   0,  46,   0,  82},
    {  0,   0,   0,   0,   0,  44,   0,  84}, {  0,   0,   0,   0,   0,  42,   0,  86},
    {  0,   0,   0,   0,   0,  40,   0,  88}, {  0,   0,   0,   0,   0,  38,   0,  90},
    {  0,   0,   0,   0,   0,  36,   0,  92}, {  0,   0,   0,   0,   0,  34,   0,  94},
    {  0,   0,   0,   0,   0,  32,   0,  96}, {  0,   0,   0,   0,   0,  30,   0,  98},
    {  0,   0,   0,   0,   0,  28,   0, 100}, {  0,   0,   0,   0,   0,  26,   0, 102},
    {  0,   0,   0,   0,   0,  24,   0, 104}, {  0,   0,   0,   0,   0,  22,   0, 106},
    {  0,   0,   0,   0,   0,  20,   0, 108}, {  0,   0,   0,   0,   0,  18,   0, 110},
    {  0,   0,   0,   0,   0,  16,   0, 112}, {  0,   0,   0,   0,   0,  14,   0, 114},
    {  0,   0,   0,   0,   0,  12,   0, 116}, {  0,   0,   0,   0,   0,  10,   0, 118},
    {  0,   0,   0,   0,   0,   8,   0, 120}, {  0,   0,   0,   0,   0,   6,   0, 122},
    {  0,   0,   0,   0,   0,   4,   0, 124}, {  0,   0,   0,   0,   0,   2,   0, 126},
    {  0,   0,   0,   0,   0,   2,   0, 126},
};
/* clang-format on */

DECLARE_ALIGNED(32, static const uint8_t, shuffle_alpha0_mask01_avx2[32]) = {
    0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_alpha0_mask23_avx2[32]) = {
    2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_alpha0_mask45_avx2[32]) = {
    4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5, 4, 5};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_alpha0_mask67_avx2[32]) = {
    6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7, 6, 7};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_gamma0_mask0_avx2[32]) = {
    0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_gamma0_mask1_avx2[32]) = {
    4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7, 4, 5, 6, 7};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_gamma0_mask2_avx2[32]) = {
    8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11, 8, 9, 10, 11};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_gamma0_mask3_avx2[32]) = {12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14,
                                                                            15, 12, 13, 14, 15, 12, 13, 14, 15, 12, 13,
                                                                            14, 15, 12, 13, 14, 15, 12, 13, 14, 15};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_src0[32]) = {0, 4, 2, 6, 4, 8, 6, 10, 1, 5, 3, 7, 5, 9, 7, 11,
                                                               0, 4, 2, 6, 4, 8, 6, 10, 1, 5, 3, 7, 5, 9, 7, 11};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_src1[32]) = {1, 5, 3, 7, 5, 9, 7, 11, 2, 6, 4, 8, 6, 10, 8, 12,
                                                               1, 5, 3, 7, 5, 9, 7, 11, 2, 6, 4, 8, 6, 10, 8, 12};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_src2[32]) = {2, 6, 4, 8, 6, 10, 8, 12, 3, 7, 5, 9, 7, 11, 9, 13,
                                                               2, 6, 4, 8, 6, 10, 8, 12, 3, 7, 5, 9, 7, 11, 9, 13};

DECLARE_ALIGNED(32, static const uint8_t, shuffle_src3[32]) = {3, 7, 5, 9, 7, 11, 9, 13, 4, 8, 6, 10, 8, 12, 10, 14,
                                                               3, 7, 5, 9, 7, 11, 9, 13, 4, 8, 6, 10, 8, 12, 10, 14};

static INLINE void filter_src_pixels_avx2(const __m256i src, __m256i* horz_out, __m256i* coeff,
                                          const __m256i* shuffle_src, const __m256i* round_const, const __m128i* shift,
                                          int row) {
    const __m256i src_0 = _mm256_shuffle_epi8(src, shuffle_src[0]);
    const __m256i src_1 = _mm256_shuffle_epi8(src, shuffle_src[1]);
    const __m256i src_2 = _mm256_shuffle_epi8(src, shuffle_src[2]);
    const __m256i src_3 = _mm256_shuffle_epi8(src, shuffle_src[3]);

    const __m256i res_02 = _mm256_maddubs_epi16(src_0, coeff[0]);
    const __m256i res_46 = _mm256_maddubs_epi16(src_1, coeff[1]);
    const __m256i res_13 = _mm256_maddubs_epi16(src_2, coeff[2]);
    const __m256i res_57 = _mm256_maddubs_epi16(src_3, coeff[3]);

    const __m256i res_even = _mm256_add_epi16(res_02, res_46);
    const __m256i res_odd  = _mm256_add_epi16(res_13, res_57);
    const __m256i res      = _mm256_add_epi16(_mm256_add_epi16(res_even, res_odd), *round_const);
    horz_out[row]          = _mm256_srl_epi16(res, *shift);
}

static INLINE void prepare_horizontal_filter_coeff_avx2(int alpha, int beta, int sx, __m256i* coeff) {
    //AVX2 Calculation: idx_final[i] = (sx + i * alpha) >> WARPEDDIFF_PREC_BITS
    const __m256i idx       = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i sx_val    = _mm256_set1_epi32(sx);
    const __m256i sx_b_val  = _mm256_set1_epi32(sx + beta);
    __m256i       alpha_val = _mm256_set1_epi32(alpha);
    alpha_val               = _mm256_mullo_epi32(alpha_val, idx);

    DECLARE_ALIGNED(32, int32_t, idx_final[8]);
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sx_val, alpha_val), WARPEDDIFF_PREC_BITS));

    __m128i tmp_0 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[0]]);
    __m128i tmp_1 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[1]]);
    __m128i tmp_2 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[2]]);
    __m128i tmp_3 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[3]]);
    __m128i tmp_4 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[4]]);
    __m128i tmp_5 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[5]]);
    __m128i tmp_6 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[6]]);
    __m128i tmp_7 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[7]]);

    tmp_0 = _mm_unpacklo_epi16(tmp_0, tmp_2);
    tmp_1 = _mm_unpacklo_epi16(tmp_1, tmp_3);
    tmp_4 = _mm_unpacklo_epi16(tmp_4, tmp_6);
    tmp_5 = _mm_unpacklo_epi16(tmp_5, tmp_7);

    //AVX2 Calculation: idx_final[i] = ((sx + beta) + i * alpha) >> WARPEDDIFF_PREC_BITS
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sx_b_val, alpha_val), WARPEDDIFF_PREC_BITS));

    __m128i tmp_8  = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[0]]);
    __m128i tmp_9  = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[1]]);
    __m128i tmp_10 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[2]]);
    __m128i tmp_11 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[3]]);
    tmp_2          = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[4]]);
    tmp_3          = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[5]]);
    tmp_6          = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[6]]);
    tmp_7          = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[7]]);

    tmp_8 = _mm_unpacklo_epi16(tmp_8, tmp_10);
    tmp_2 = _mm_unpacklo_epi16(tmp_2, tmp_6);
    tmp_9 = _mm_unpacklo_epi16(tmp_9, tmp_11);
    tmp_3 = _mm_unpacklo_epi16(tmp_3, tmp_7);

    const __m256i tmp_12 = _mm256_inserti128_si256(_mm256_castsi128_si256(tmp_0), tmp_8, 0x1);
    const __m256i tmp_13 = _mm256_inserti128_si256(_mm256_castsi128_si256(tmp_1), tmp_9, 0x1);
    const __m256i tmp_14 = _mm256_inserti128_si256(_mm256_castsi128_si256(tmp_4), tmp_2, 0x1);
    const __m256i tmp_15 = _mm256_inserti128_si256(_mm256_castsi128_si256(tmp_5), tmp_3, 0x1);

    const __m256i res_0 = _mm256_unpacklo_epi32(tmp_12, tmp_14);
    const __m256i res_1 = _mm256_unpackhi_epi32(tmp_12, tmp_14);
    const __m256i res_2 = _mm256_unpacklo_epi32(tmp_13, tmp_15);
    const __m256i res_3 = _mm256_unpackhi_epi32(tmp_13, tmp_15);

    coeff[0] = _mm256_unpacklo_epi64(res_0, res_2);
    coeff[1] = _mm256_unpackhi_epi64(res_0, res_2);
    coeff[2] = _mm256_unpacklo_epi64(res_1, res_3);
    coeff[3] = _mm256_unpackhi_epi64(res_1, res_3);
}

static INLINE void prepare_horizontal_filter_coeff_beta0_avx2(int alpha, int sx, __m256i* coeff) {
    //AVX2 Calculation: idx_final[i] = (sx + i * alpha) >> WARPEDDIFF_PREC_BITS
    const __m256i idx       = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i sx_val    = _mm256_set1_epi32(sx);
    __m256i       alpha_val = _mm256_set1_epi32(alpha);
    alpha_val               = _mm256_mullo_epi32(alpha_val, idx);

    DECLARE_ALIGNED(32, int32_t, idx_final[8]);
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sx_val, alpha_val), WARPEDDIFF_PREC_BITS));

    __m128i tmp_0 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[0]]);
    __m128i tmp_1 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[1]]);
    __m128i tmp_2 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[2]]);
    __m128i tmp_3 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[3]]);
    __m128i tmp_4 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[4]]);
    __m128i tmp_5 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[5]]);
    __m128i tmp_6 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[6]]);
    __m128i tmp_7 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[7]]);

    tmp_0 = _mm_unpacklo_epi16(tmp_0, tmp_2);
    tmp_1 = _mm_unpacklo_epi16(tmp_1, tmp_3);
    tmp_4 = _mm_unpacklo_epi16(tmp_4, tmp_6);
    tmp_5 = _mm_unpacklo_epi16(tmp_5, tmp_7);

    const __m256i tmp_12 = _mm256_broadcastsi128_si256(tmp_0);
    const __m256i tmp_13 = _mm256_broadcastsi128_si256(tmp_1);
    const __m256i tmp_14 = _mm256_broadcastsi128_si256(tmp_4);
    const __m256i tmp_15 = _mm256_broadcastsi128_si256(tmp_5);

    const __m256i res_0 = _mm256_unpacklo_epi32(tmp_12, tmp_14);
    const __m256i res_1 = _mm256_unpackhi_epi32(tmp_12, tmp_14);
    const __m256i res_2 = _mm256_unpacklo_epi32(tmp_13, tmp_15);
    const __m256i res_3 = _mm256_unpackhi_epi32(tmp_13, tmp_15);

    coeff[0] = _mm256_unpacklo_epi64(res_0, res_2);
    coeff[1] = _mm256_unpackhi_epi64(res_0, res_2);
    coeff[2] = _mm256_unpacklo_epi64(res_1, res_3);
    coeff[3] = _mm256_unpackhi_epi64(res_1, res_3);
}

static INLINE void prepare_horizontal_filter_coeff_alpha0_avx2(int beta, int sx, __m256i* coeff) {
    const __m128i tmp_0 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[sx >> WARPEDDIFF_PREC_BITS]);
    const __m128i tmp_1 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[(sx + beta) >> WARPEDDIFF_PREC_BITS]);

    const __m256i res_0 = _mm256_inserti128_si256(_mm256_castsi128_si256(tmp_0), tmp_1, 0x1);

    coeff[0] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_alpha0_mask01_avx2));
    coeff[1] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_alpha0_mask23_avx2));
    coeff[2] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_alpha0_mask45_avx2));
    coeff[3] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_alpha0_mask67_avx2));
}

static INLINE void horizontal_filter_avx2(const __m256i src, __m256i* horz_out, int sx, int alpha, int beta, int row,
                                          const __m256i* shuffle_src, const __m256i* round_const,
                                          const __m128i* shift) {
    __m256i coeff[4];
    prepare_horizontal_filter_coeff_avx2(alpha, beta, sx, coeff);
    filter_src_pixels_avx2(src, horz_out, coeff, shuffle_src, round_const, shift, row);
}

static INLINE void prepare_horizontal_filter_coeff(int alpha, int sx, __m256i* coeff) {
    //AVX2 Calculation: idx_final[i] = (sx + i * alpha) >> WARPEDDIFF_PREC_BITS
    const __m256i idx       = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i sx_val    = _mm256_set1_epi32(sx);
    __m256i       alpha_val = _mm256_set1_epi32(alpha);
    alpha_val               = _mm256_mullo_epi32(alpha_val, idx);

    DECLARE_ALIGNED(32, int32_t, idx_final[8]);
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sx_val, alpha_val), WARPEDDIFF_PREC_BITS));

    __m128i tmp_0 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[0]]);
    __m128i tmp_1 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[1]]);
    __m128i tmp_2 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[2]]);
    __m128i tmp_3 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[3]]);
    __m128i tmp_4 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[4]]);
    __m128i tmp_5 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[5]]);
    __m128i tmp_6 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[6]]);
    __m128i tmp_7 = _mm_loadl_epi64((__m128i*)&av2_warped_filter_8bit[idx_final[7]]);

    const __m128i tmp_8  = _mm_unpacklo_epi16(tmp_0, tmp_2);
    const __m128i tmp_9  = _mm_unpacklo_epi16(tmp_1, tmp_3);
    const __m128i tmp_10 = _mm_unpacklo_epi16(tmp_4, tmp_6);
    const __m128i tmp_11 = _mm_unpacklo_epi16(tmp_5, tmp_7);

    const __m128i tmp_12 = _mm_unpacklo_epi32(tmp_8, tmp_10);
    const __m128i tmp_13 = _mm_unpackhi_epi32(tmp_8, tmp_10);
    const __m128i tmp_14 = _mm_unpacklo_epi32(tmp_9, tmp_11);
    const __m128i tmp_15 = _mm_unpackhi_epi32(tmp_9, tmp_11);

    coeff[0] = _mm256_castsi128_si256(_mm_unpacklo_epi64(tmp_12, tmp_14));
    coeff[1] = _mm256_castsi128_si256(_mm_unpackhi_epi64(tmp_12, tmp_14));
    coeff[2] = _mm256_castsi128_si256(_mm_unpacklo_epi64(tmp_13, tmp_15));
    coeff[3] = _mm256_castsi128_si256(_mm_unpackhi_epi64(tmp_13, tmp_15));
}

static INLINE void warp_horizontal_filter_avx2(const uint8_t* ref, __m256i* horz_out, int stride, int32_t ix4,
                                               int32_t iy4, int32_t sx4, int alpha, int beta, int p_height, int height,
                                               int i, const __m256i* round_const, const __m128i* shift,
                                               const __m256i* shuffle_src) {
    int     k, iy, sx, row = 0;
    __m256i coeff[4];
    ref += ix4 - 7;
    for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
        iy                   = iy4 + k;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_0  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        iy                   = iy4 + k + 1;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_1  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        const __m256i src_01 = _mm256_inserti128_si256(_mm256_castsi128_si256(src_0), src_1, 0x1);
        sx                   = sx4 + beta * (k + 4);
        horizontal_filter_avx2(src_01, horz_out, sx, alpha, beta, row, shuffle_src, round_const, shift);
        row += 1;
    }
    iy                   = iy4 + k;
    iy                   = clamp(iy, 0, height - 1);
    const __m256i src_01 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)(ref + iy * stride)));
    sx                   = sx4 + beta * (k + 4);
    prepare_horizontal_filter_coeff(alpha, sx, coeff);
    filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
}

static INLINE void warp_horizontal_filter_alpha0_avx2(const uint8_t* ref, __m256i* horz_out, int stride, int32_t ix4,
                                                      int32_t iy4, int32_t sx4, int alpha, int beta, int p_height,
                                                      int height, int i, const __m256i* round_const,
                                                      const __m128i* shift, const __m256i* shuffle_src) {
    (void)alpha;
    int     k, iy, sx, row = 0;
    __m256i coeff[4];
    ref += ix4 - 7;
    for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
        iy                   = iy4 + k;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_0  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        iy                   = iy4 + k + 1;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_1  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        const __m256i src_01 = _mm256_inserti128_si256(_mm256_castsi128_si256(src_0), src_1, 0x1);
        sx                   = sx4 + beta * (k + 4);
        prepare_horizontal_filter_coeff_alpha0_avx2(beta, sx, coeff);
        filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
        row += 1;
    }
    iy                   = iy4 + k;
    iy                   = clamp(iy, 0, height - 1);
    const __m256i src_01 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)(ref + iy * stride)));
    sx                   = sx4 + beta * (k + 4);
    // Last row only: beta = 0 to avoid reading past the filter table
    prepare_horizontal_filter_coeff_alpha0_avx2(0, sx, coeff);
    filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
}

static INLINE void warp_horizontal_filter_beta0_avx2(const uint8_t* ref, __m256i* horz_out, int stride, int32_t ix4,
                                                     int32_t iy4, int32_t sx4, int alpha, int beta, int p_height,
                                                     int height, int i, const __m256i* round_const,
                                                     const __m128i* shift, const __m256i* shuffle_src) {
    (void)beta;
    int     k, iy, row = 0;
    __m256i coeff[4];
    prepare_horizontal_filter_coeff_beta0_avx2(alpha, sx4, coeff);
    ref += ix4 - 7;
    for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
        iy                   = iy4 + k;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_0  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        iy                   = iy4 + k + 1;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src_1  = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        const __m256i src_01 = _mm256_inserti128_si256(_mm256_castsi128_si256(src_0), src_1, 0x1);
        filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
        row += 1;
    }
    iy                   = iy4 + k;
    iy                   = clamp(iy, 0, height - 1);
    const __m256i src_01 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)(ref + iy * stride)));
    filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
}

static INLINE void warp_horizontal_filter_alpha0_beta0_avx2(const uint8_t* ref, __m256i* horz_out, int stride,
                                                            int32_t ix4, int32_t iy4, int32_t sx4, int alpha, int beta,
                                                            int p_height, int height, int i, const __m256i* round_const,
                                                            const __m128i* shift, const __m256i* shuffle_src) {
    (void)alpha;
    int     k, iy, row = 0;
    __m256i coeff[4];
    prepare_horizontal_filter_coeff_alpha0_avx2(beta, sx4, coeff);
    ref += ix4 - 7;
    for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
        iy                   = iy4 + k;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src0   = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        iy                   = iy4 + k + 1;
        iy                   = clamp(iy, 0, height - 1);
        const __m128i src1   = _mm_loadu_si128((__m128i*)(ref + iy * stride));
        const __m256i src_01 = _mm256_inserti128_si256(_mm256_castsi128_si256(src0), src1, 0x1);
        filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
        row += 1;
    }
    iy                   = iy4 + k;
    iy                   = clamp(iy, 0, height - 1);
    const __m256i src_01 = _mm256_castsi128_si256(_mm_loadu_si128((__m128i*)(ref + iy * stride)));
    filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, round_const, shift, row);
}

static INLINE void unpack_weights_and_set_round_const_avx2(ConvolveParams* conv_params, const int round_bits,
                                                           const int offset_bits, __m256i* res_sub_const,
                                                           __m256i* round_bits_const, __m256i* wt) {
    *res_sub_const    = _mm256_set1_epi16(-(1 << (offset_bits - conv_params->round_1)) -
                                          (1 << (offset_bits - conv_params->round_1 - 1)));
    *round_bits_const = _mm256_set1_epi16(((1 << round_bits) >> 1));

    const int     w0  = conv_params->fwd_offset;
    const int     w1  = conv_params->bck_offset;
    const __m256i wt0 = _mm256_set1_epi16(w0);
    const __m256i wt1 = _mm256_set1_epi16(w1);
    *wt               = _mm256_unpacklo_epi16(wt0, wt1);
}

static INLINE void prepare_vertical_filter_coeffs_avx2(int gamma, int delta, int sy, __m256i* coeffs) {
    //AVX2 Calculation: [0;7] idx_final[i] = ((sy + i * gamma) >> WARPEDDIFF_PREC_BITS)
    //AVX2 Calculation: [8;15] idx_final[i] = (((sy + delta) + i * gamma) >> WARPEDDIFF_PREC_BITS)
    const __m256i idx       = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i sy_val    = _mm256_set1_epi32(sy);
    const __m256i sy_d_val  = _mm256_set1_epi32(sy + delta);
    __m256i       gamma_val = _mm256_set1_epi32(gamma);
    gamma_val               = _mm256_mullo_epi32(gamma_val, idx);

    DECLARE_ALIGNED(32, int32_t, idx_final[16]);
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sy_val, gamma_val), WARPEDDIFF_PREC_BITS));
    _mm256_storeu_si256((__m256i*)(idx_final + 8),
                        _mm256_srli_epi32(_mm256_add_epi32(sy_d_val, gamma_val), WARPEDDIFF_PREC_BITS));

    __m128i filt_00 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[0]));
    __m128i filt_01 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[2]));
    __m128i filt_02 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[4]));
    __m128i filt_03 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[6]));

    __m128i filt_10 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[8]));
    __m128i filt_11 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[10]));
    __m128i filt_12 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[12]));
    __m128i filt_13 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[14]));

    __m256i filt_0 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_00), filt_10, 0x1);
    __m256i filt_1 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_01), filt_11, 0x1);
    __m256i filt_2 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_02), filt_12, 0x1);
    __m256i filt_3 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_03), filt_13, 0x1);

    __m256i res_0 = _mm256_unpacklo_epi32(filt_0, filt_1);
    __m256i res_1 = _mm256_unpacklo_epi32(filt_2, filt_3);
    __m256i res_2 = _mm256_unpackhi_epi32(filt_0, filt_1);
    __m256i res_3 = _mm256_unpackhi_epi32(filt_2, filt_3);

    coeffs[0] = _mm256_unpacklo_epi64(res_0, res_1);
    coeffs[1] = _mm256_unpackhi_epi64(res_0, res_1);
    coeffs[2] = _mm256_unpacklo_epi64(res_2, res_3);
    coeffs[3] = _mm256_unpackhi_epi64(res_2, res_3);

    filt_00 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[1]));
    filt_01 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[3]));
    filt_02 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[5]));
    filt_03 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[7]));

    filt_10 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[9]));
    filt_11 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[11]));
    filt_12 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[13]));
    filt_13 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[15]));

    filt_0 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_00), filt_10, 0x1);
    filt_1 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_01), filt_11, 0x1);
    filt_2 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_02), filt_12, 0x1);
    filt_3 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_03), filt_13, 0x1);

    res_0 = _mm256_unpacklo_epi32(filt_0, filt_1);
    res_1 = _mm256_unpacklo_epi32(filt_2, filt_3);
    res_2 = _mm256_unpackhi_epi32(filt_0, filt_1);
    res_3 = _mm256_unpackhi_epi32(filt_2, filt_3);

    coeffs[4] = _mm256_unpacklo_epi64(res_0, res_1);
    coeffs[5] = _mm256_unpackhi_epi64(res_0, res_1);
    coeffs[6] = _mm256_unpacklo_epi64(res_2, res_3);
    coeffs[7] = _mm256_unpackhi_epi64(res_2, res_3);
}

static INLINE void prepare_vertical_filter_coeffs_delta0_avx2(int gamma, int sy, __m256i* coeffs) {
    //AVX2 Calculation: idx_final[i] = ((sy + i * gamma) >> WARPEDDIFF_PREC_BITS)
    const __m256i idx       = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i sy_val    = _mm256_set1_epi32(sy);
    __m256i       gamma_val = _mm256_set1_epi32(gamma);
    gamma_val               = _mm256_mullo_epi32(gamma_val, idx);

    DECLARE_ALIGNED(32, int32_t, idx_final[8]);
    _mm256_storeu_si256((__m256i*)idx_final,
                        _mm256_srli_epi32(_mm256_add_epi32(sy_val, gamma_val), WARPEDDIFF_PREC_BITS));

    __m128i filt_00 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[0]));
    __m128i filt_01 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[2]));
    __m128i filt_02 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[4]));
    __m128i filt_03 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[6]));

    __m256i filt_0 = _mm256_broadcastsi128_si256(filt_00);
    __m256i filt_1 = _mm256_broadcastsi128_si256(filt_01);
    __m256i filt_2 = _mm256_broadcastsi128_si256(filt_02);
    __m256i filt_3 = _mm256_broadcastsi128_si256(filt_03);

    __m256i res_0 = _mm256_unpacklo_epi32(filt_0, filt_1);
    __m256i res_1 = _mm256_unpacklo_epi32(filt_2, filt_3);
    __m256i res_2 = _mm256_unpackhi_epi32(filt_0, filt_1);
    __m256i res_3 = _mm256_unpackhi_epi32(filt_2, filt_3);

    coeffs[0] = _mm256_unpacklo_epi64(res_0, res_1);
    coeffs[1] = _mm256_unpackhi_epi64(res_0, res_1);
    coeffs[2] = _mm256_unpacklo_epi64(res_2, res_3);
    coeffs[3] = _mm256_unpackhi_epi64(res_2, res_3);

    filt_00 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[1]));
    filt_01 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[3]));
    filt_02 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[5]));
    filt_03 = _mm_loadu_si128((__m128i*)(av2_warped_filter + idx_final[7]));

    filt_0 = _mm256_broadcastsi128_si256(filt_00);
    filt_1 = _mm256_broadcastsi128_si256(filt_01);
    filt_2 = _mm256_broadcastsi128_si256(filt_02);
    filt_3 = _mm256_broadcastsi128_si256(filt_03);

    res_0 = _mm256_unpacklo_epi32(filt_0, filt_1);
    res_1 = _mm256_unpacklo_epi32(filt_2, filt_3);
    res_2 = _mm256_unpackhi_epi32(filt_0, filt_1);
    res_3 = _mm256_unpackhi_epi32(filt_2, filt_3);

    coeffs[4] = _mm256_unpacklo_epi64(res_0, res_1);
    coeffs[5] = _mm256_unpackhi_epi64(res_0, res_1);
    coeffs[6] = _mm256_unpacklo_epi64(res_2, res_3);
    coeffs[7] = _mm256_unpackhi_epi64(res_2, res_3);
}

static INLINE void prepare_vertical_filter_coeffs_gamma0_avx2(int delta, int sy, __m256i* coeffs) {
    const __m128i filt_0 = _mm_loadu_si128((__m128i*)(av2_warped_filter + (sy >> WARPEDDIFF_PREC_BITS)));
    const __m128i filt_1 = _mm_loadu_si128((__m128i*)(av2_warped_filter + ((sy + delta) >> WARPEDDIFF_PREC_BITS)));

    __m256i res_0 = _mm256_inserti128_si256(_mm256_castsi128_si256(filt_0), filt_1, 0x1);

    coeffs[0] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_gamma0_mask0_avx2));
    coeffs[1] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_gamma0_mask1_avx2));
    coeffs[2] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_gamma0_mask2_avx2));
    coeffs[3] = _mm256_shuffle_epi8(res_0, _mm256_loadu_si256((__m256i*)shuffle_gamma0_mask3_avx2));

    coeffs[4] = coeffs[0];
    coeffs[5] = coeffs[1];
    coeffs[6] = coeffs[2];
    coeffs[7] = coeffs[3];
}

static INLINE void filter_src_pixels_vertical_avx2(__m256i* horz_out, __m256i* src, __m256i* coeffs, __m256i* res_lo,
                                                   __m256i* res_hi, int row) {
    const __m256i src_6 = horz_out[row + 3];
    const __m256i src_7 = _mm256_permute2x128_si256(horz_out[row + 3], horz_out[row + 4], 0x21);

    src[6] = _mm256_unpacklo_epi16(src_6, src_7);

    const __m256i res_0 = _mm256_madd_epi16(src[0], coeffs[0]);
    const __m256i res_2 = _mm256_madd_epi16(src[2], coeffs[1]);
    const __m256i res_4 = _mm256_madd_epi16(src[4], coeffs[2]);
    const __m256i res_6 = _mm256_madd_epi16(src[6], coeffs[3]);

    const __m256i res_even = _mm256_add_epi32(_mm256_add_epi32(res_0, res_2), _mm256_add_epi32(res_4, res_6));

    src[7] = _mm256_unpackhi_epi16(src_6, src_7);

    const __m256i res_1 = _mm256_madd_epi16(src[1], coeffs[4]);
    const __m256i res_3 = _mm256_madd_epi16(src[3], coeffs[5]);
    const __m256i res_5 = _mm256_madd_epi16(src[5], coeffs[6]);
    const __m256i res_7 = _mm256_madd_epi16(src[7], coeffs[7]);

    const __m256i res_odd = _mm256_add_epi32(_mm256_add_epi32(res_1, res_3), _mm256_add_epi32(res_5, res_7));

    // Rearrange pixels back into the order 0 ... 7
    *res_lo = _mm256_unpacklo_epi32(res_even, res_odd);
    *res_hi = _mm256_unpackhi_epi32(res_even, res_odd);
}

static INLINE void store_vertical_filter_output_avx2(const __m256i* res_lo, const __m256i* res_hi,
                                                     const __m256i* res_add_const, const __m256i* wt,
                                                     const __m256i* res_sub_const, const __m256i* round_bits_const,
                                                     uint8_t* pred, ConvolveParams* conv_params, int i, int j, int k,
                                                     const int reduce_bits_vert, int p_stride, int p_width,
                                                     const int round_bits) {
    __m256i res_lo_1 = *res_lo;
    __m256i res_hi_1 = *res_hi;

    if (conv_params->is_compound) {
        __m128i* const p_0 = (__m128i*)&conv_params->dst[(i + k + 4) * conv_params->dst_stride + j];
        __m128i* const p_1 = (__m128i*)&conv_params->dst[(i + (k + 1) + 4) * conv_params->dst_stride + j];

        res_lo_1 = _mm256_srai_epi32(_mm256_add_epi32(res_lo_1, *res_add_const), reduce_bits_vert);

        const __m256i temp_lo_16 = _mm256_packus_epi32(res_lo_1, res_lo_1);
        __m256i       res_lo_16;
        if (conv_params->do_average) {
            __m128i* const dst8_0 = (__m128i*)&pred[(i + k + 4) * p_stride + j];
            __m128i* const dst8_1 = (__m128i*)&pred[(i + (k + 1) + 4) * p_stride + j];
            const __m128i  p_16_0 = _mm_loadl_epi64(p_0);
            const __m128i  p_16_1 = _mm_loadl_epi64(p_1);
            const __m256i  p_16   = _mm256_inserti128_si256(_mm256_castsi128_si256(p_16_0), p_16_1, 1);
            if (is_uneven_wtd_comp_avg(conv_params)) {
                const __m256i p_16_lo    = _mm256_unpacklo_epi16(p_16, temp_lo_16);
                const __m256i wt_res_lo  = _mm256_madd_epi16(p_16_lo, *wt);
                const __m256i shifted_32 = _mm256_srai_epi32(wt_res_lo, DIST_PRECISION_BITS);
                res_lo_16                = _mm256_packus_epi32(shifted_32, shifted_32);
            } else {
                res_lo_16 = _mm256_srai_epi16(_mm256_add_epi16(p_16, temp_lo_16), 1);
            }
            res_lo_16                = _mm256_add_epi16(res_lo_16, *res_sub_const);
            res_lo_16                = _mm256_srai_epi16(_mm256_add_epi16(res_lo_16, *round_bits_const), round_bits);
            const __m256i res_8_lo   = _mm256_packus_epi16(res_lo_16, res_lo_16);
            const __m128i res_8_lo_0 = _mm256_castsi256_si128(res_8_lo);
            const __m128i res_8_lo_1 = _mm256_extracti128_si256(res_8_lo, 1);
            *(uint32_t*)dst8_0       = _mm_cvtsi128_si32(res_8_lo_0);
            *(uint32_t*)dst8_1       = _mm_cvtsi128_si32(res_8_lo_1);
        } else {
            const __m128i temp_lo_16_0 = _mm256_castsi256_si128(temp_lo_16);
            const __m128i temp_lo_16_1 = _mm256_extracti128_si256(temp_lo_16, 1);
            _mm_storel_epi64(p_0, temp_lo_16_0);
            _mm_storel_epi64(p_1, temp_lo_16_1);
        }
        if (p_width > 4) {
            __m128i* const p4_0      = (__m128i*)&conv_params->dst[(i + k + 4) * conv_params->dst_stride + j + 4];
            __m128i* const p4_1      = (__m128i*)&conv_params->dst[(i + (k + 1) + 4) * conv_params->dst_stride + j + 4];
            res_hi_1                 = _mm256_srai_epi32(_mm256_add_epi32(res_hi_1, *res_add_const), reduce_bits_vert);
            const __m256i temp_hi_16 = _mm256_packus_epi32(res_hi_1, res_hi_1);
            __m256i       res_hi_16;
            if (conv_params->do_average) {
                __m128i* const dst8_4_0 = (__m128i*)&pred[(i + k + 4) * p_stride + j + 4];
                __m128i* const dst8_4_1 = (__m128i*)&pred[(i + (k + 1) + 4) * p_stride + j + 4];
                const __m128i  p4_16_0  = _mm_loadl_epi64(p4_0);
                const __m128i  p4_16_1  = _mm_loadl_epi64(p4_1);
                const __m256i  p4_16    = _mm256_inserti128_si256(_mm256_castsi128_si256(p4_16_0), p4_16_1, 1);
                if (is_uneven_wtd_comp_avg(conv_params)) {
                    const __m256i p_16_hi    = _mm256_unpacklo_epi16(p4_16, temp_hi_16);
                    const __m256i wt_res_hi  = _mm256_madd_epi16(p_16_hi, *wt);
                    const __m256i shifted_32 = _mm256_srai_epi32(wt_res_hi, DIST_PRECISION_BITS);
                    res_hi_16                = _mm256_packus_epi32(shifted_32, shifted_32);
                } else {
                    res_hi_16 = _mm256_srai_epi16(_mm256_add_epi16(p4_16, temp_hi_16), 1);
                }
                res_hi_16              = _mm256_add_epi16(res_hi_16, *res_sub_const);
                res_hi_16              = _mm256_srai_epi16(_mm256_add_epi16(res_hi_16, *round_bits_const), round_bits);
                __m256i       res_8_hi = _mm256_packus_epi16(res_hi_16, res_hi_16);
                const __m128i res_8_hi_0 = _mm256_castsi256_si128(res_8_hi);
                const __m128i res_8_hi_1 = _mm256_extracti128_si256(res_8_hi, 1);
                *(uint32_t*)dst8_4_0     = _mm_cvtsi128_si32(res_8_hi_0);
                *(uint32_t*)dst8_4_1     = _mm_cvtsi128_si32(res_8_hi_1);
            } else {
                const __m128i temp_hi_16_0 = _mm256_castsi256_si128(temp_hi_16);
                const __m128i temp_hi_16_1 = _mm256_extracti128_si256(temp_hi_16, 1);
                _mm_storel_epi64(p4_0, temp_hi_16_0);
                _mm_storel_epi64(p4_1, temp_hi_16_1);
            }
        }
    } else {
        const __m256i res_lo_round = _mm256_srai_epi32(_mm256_add_epi32(res_lo_1, *res_add_const), reduce_bits_vert);
        const __m256i res_hi_round = _mm256_srai_epi32(_mm256_add_epi32(res_hi_1, *res_add_const), reduce_bits_vert);

        const __m256i res_16bit = _mm256_packs_epi32(res_lo_round, res_hi_round);
        const __m256i res_8bit  = _mm256_packus_epi16(res_16bit, res_16bit);
        const __m128i res_8bit0 = _mm256_castsi256_si128(res_8bit);
        const __m128i res_8bit1 = _mm256_extracti128_si256(res_8bit, 1);

        // Store, blending with 'pred' if needed
        __m128i* const p  = (__m128i*)&pred[(i + k + 4) * p_stride + j];
        __m128i* const p1 = (__m128i*)&pred[(i + (k + 1) + 4) * p_stride + j];

        if (p_width == 4) {
            *(uint32_t*)p  = _mm_cvtsi128_si32(res_8bit0);
            *(uint32_t*)p1 = _mm_cvtsi128_si32(res_8bit1);
        } else {
            _mm_storel_epi64(p, res_8bit0);
            _mm_storel_epi64(p1, res_8bit1);
        }
    }
}

static INLINE void warp_vertical_filter_avx2(uint8_t* pred, __m256i* horz_out, ConvolveParams* conv_params,
                                             int16_t gamma, int16_t delta, int p_height, int p_stride, int p_width,
                                             int i, int j, int sy4, const int reduce_bits_vert,
                                             const __m256i* res_add_const, const int round_bits,
                                             const __m256i* res_sub_const, const __m256i* round_bits_const,
                                             const __m256i* wt) {
    int           k, row = 0;
    __m256i       src[8];
    const __m256i src_0 = horz_out[0];
    const __m256i src_1 = _mm256_permute2x128_si256(horz_out[0], horz_out[1], 0x21);
    const __m256i src_2 = horz_out[1];
    const __m256i src_3 = _mm256_permute2x128_si256(horz_out[1], horz_out[2], 0x21);
    const __m256i src_4 = horz_out[2];
    const __m256i src_5 = _mm256_permute2x128_si256(horz_out[2], horz_out[3], 0x21);

    src[0] = _mm256_unpacklo_epi16(src_0, src_1);
    src[2] = _mm256_unpacklo_epi16(src_2, src_3);
    src[4] = _mm256_unpacklo_epi16(src_4, src_5);

    src[1] = _mm256_unpackhi_epi16(src_0, src_1);
    src[3] = _mm256_unpackhi_epi16(src_2, src_3);
    src[5] = _mm256_unpackhi_epi16(src_4, src_5);

    for (k = -4; k < AOMMIN(4, p_height - i - 4); k += 2) {
        int     sy = sy4 + delta * (k + 4);
        __m256i coeffs[8];
        prepare_vertical_filter_coeffs_avx2(gamma, delta, sy, coeffs);
        __m256i res_lo, res_hi;
        filter_src_pixels_vertical_avx2(horz_out, src, coeffs, &res_lo, &res_hi, row);
        store_vertical_filter_output_avx2(&res_lo,
                                          &res_hi,
                                          res_add_const,
                                          wt,
                                          res_sub_const,
                                          round_bits_const,
                                          pred,
                                          conv_params,
                                          i,
                                          j,
                                          k,
                                          reduce_bits_vert,
                                          p_stride,
                                          p_width,
                                          round_bits);
        src[0] = src[2];
        src[2] = src[4];
        src[4] = src[6];
        src[1] = src[3];
        src[3] = src[5];
        src[5] = src[7];

        row += 1;
    }
}

static INLINE void warp_vertical_filter_gamma0_avx2(uint8_t* pred, __m256i* horz_out, ConvolveParams* conv_params,
                                                    int16_t gamma, int16_t delta, int p_height, int p_stride,
                                                    int p_width, int i, int j, int sy4, const int reduce_bits_vert,
                                                    const __m256i* res_add_const, const int round_bits,
                                                    const __m256i* res_sub_const, const __m256i* round_bits_const,
                                                    const __m256i* wt) {
    (void)gamma;
    int           k, row = 0;
    __m256i       src[8];
    const __m256i src_0 = horz_out[0];
    const __m256i src_1 = _mm256_permute2x128_si256(horz_out[0], horz_out[1], 0x21);
    const __m256i src_2 = horz_out[1];
    const __m256i src_3 = _mm256_permute2x128_si256(horz_out[1], horz_out[2], 0x21);
    const __m256i src_4 = horz_out[2];
    const __m256i src_5 = _mm256_permute2x128_si256(horz_out[2], horz_out[3], 0x21);

    src[0] = _mm256_unpacklo_epi16(src_0, src_1);
    src[2] = _mm256_unpacklo_epi16(src_2, src_3);
    src[4] = _mm256_unpacklo_epi16(src_4, src_5);

    src[1] = _mm256_unpackhi_epi16(src_0, src_1);
    src[3] = _mm256_unpackhi_epi16(src_2, src_3);
    src[5] = _mm256_unpackhi_epi16(src_4, src_5);

    for (k = -4; k < AOMMIN(4, p_height - i - 4); k += 2) {
        int     sy = sy4 + delta * (k + 4);
        __m256i coeffs[8];
        prepare_vertical_filter_coeffs_gamma0_avx2(delta, sy, coeffs);
        __m256i res_lo, res_hi;
        filter_src_pixels_vertical_avx2(horz_out, src, coeffs, &res_lo, &res_hi, row);
        store_vertical_filter_output_avx2(&res_lo,
                                          &res_hi,
                                          res_add_const,
                                          wt,
                                          res_sub_const,
                                          round_bits_const,
                                          pred,
                                          conv_params,
                                          i,
                                          j,
                                          k,
                                          reduce_bits_vert,
                                          p_stride,
                                          p_width,
                                          round_bits);
        src[0] = src[2];
        src[2] = src[4];
        src[4] = src[6];
        src[1] = src[3];
        src[3] = src[5];
        src[5] = src[7];
        row += 1;
    }
}

static INLINE void warp_vertical_filter_delta0_avx2(uint8_t* pred, __m256i* horz_out, ConvolveParams* conv_params,
                                                    int16_t gamma, int16_t delta, int p_height, int p_stride,
                                                    int p_width, int i, int j, int sy4, const int reduce_bits_vert,
                                                    const __m256i* res_add_const, const int round_bits,
                                                    const __m256i* res_sub_const, const __m256i* round_bits_const,
                                                    const __m256i* wt) {
    (void)delta;
    int           k, row = 0;
    __m256i       src[8], coeffs[8];
    const __m256i src_0 = horz_out[0];
    const __m256i src_1 = _mm256_permute2x128_si256(horz_out[0], horz_out[1], 0x21);
    const __m256i src_2 = horz_out[1];
    const __m256i src_3 = _mm256_permute2x128_si256(horz_out[1], horz_out[2], 0x21);
    const __m256i src_4 = horz_out[2];
    const __m256i src_5 = _mm256_permute2x128_si256(horz_out[2], horz_out[3], 0x21);

    src[0] = _mm256_unpacklo_epi16(src_0, src_1);
    src[2] = _mm256_unpacklo_epi16(src_2, src_3);
    src[4] = _mm256_unpacklo_epi16(src_4, src_5);

    src[1] = _mm256_unpackhi_epi16(src_0, src_1);
    src[3] = _mm256_unpackhi_epi16(src_2, src_3);
    src[5] = _mm256_unpackhi_epi16(src_4, src_5);

    prepare_vertical_filter_coeffs_delta0_avx2(gamma, sy4, coeffs);

    for (k = -4; k < AOMMIN(4, p_height - i - 4); k += 2) {
        __m256i res_lo, res_hi;
        filter_src_pixels_vertical_avx2(horz_out, src, coeffs, &res_lo, &res_hi, row);
        store_vertical_filter_output_avx2(&res_lo,
                                          &res_hi,
                                          res_add_const,
                                          wt,
                                          res_sub_const,
                                          round_bits_const,
                                          pred,
                                          conv_params,
                                          i,
                                          j,
                                          k,
                                          reduce_bits_vert,
                                          p_stride,
                                          p_width,
                                          round_bits);
        src[0] = src[2];
        src[2] = src[4];
        src[4] = src[6];
        src[1] = src[3];
        src[3] = src[5];
        src[5] = src[7];
        row += 1;
    }
}

static INLINE void warp_vertical_filter_gamma0_delta0_avx2(
    uint8_t* pred, __m256i* horz_out, ConvolveParams* conv_params, int16_t gamma, int16_t delta, int p_height,
    int p_stride, int p_width, int i, int j, int sy4, const int reduce_bits_vert, const __m256i* res_add_const,
    const int round_bits, const __m256i* res_sub_const, const __m256i* round_bits_const, const __m256i* wt) {
    (void)gamma;
    int           k, row = 0;
    __m256i       src[8], coeffs[8];
    const __m256i src_0 = horz_out[0];
    const __m256i src_1 = _mm256_permute2x128_si256(horz_out[0], horz_out[1], 0x21);
    const __m256i src_2 = horz_out[1];
    const __m256i src_3 = _mm256_permute2x128_si256(horz_out[1], horz_out[2], 0x21);
    const __m256i src_4 = horz_out[2];
    const __m256i src_5 = _mm256_permute2x128_si256(horz_out[2], horz_out[3], 0x21);

    src[0] = _mm256_unpacklo_epi16(src_0, src_1);
    src[2] = _mm256_unpacklo_epi16(src_2, src_3);
    src[4] = _mm256_unpacklo_epi16(src_4, src_5);

    src[1] = _mm256_unpackhi_epi16(src_0, src_1);
    src[3] = _mm256_unpackhi_epi16(src_2, src_3);
    src[5] = _mm256_unpackhi_epi16(src_4, src_5);

    prepare_vertical_filter_coeffs_gamma0_avx2(delta, sy4, coeffs);

    for (k = -4; k < AOMMIN(4, p_height - i - 4); k += 2) {
        __m256i res_lo, res_hi;
        filter_src_pixels_vertical_avx2(horz_out, src, coeffs, &res_lo, &res_hi, row);
        store_vertical_filter_output_avx2(&res_lo,
                                          &res_hi,
                                          res_add_const,
                                          wt,
                                          res_sub_const,
                                          round_bits_const,
                                          pred,
                                          conv_params,
                                          i,
                                          j,
                                          k,
                                          reduce_bits_vert,
                                          p_stride,
                                          p_width,
                                          round_bits);
        src[0] = src[2];
        src[2] = src[4];
        src[4] = src[6];
        src[1] = src[3];
        src[3] = src[5];
        src[5] = src[7];
        row += 1;
    }
}

static INLINE void prepare_warp_vertical_filter_avx2(uint8_t* pred, __m256i* horz_out, ConvolveParams* conv_params,
                                                     int16_t gamma, int16_t delta, int p_height, int p_stride,
                                                     int p_width, int i, int j, int sy4, const int reduce_bits_vert,
                                                     const __m256i* res_add_const, const int round_bits,
                                                     const __m256i* res_sub_const, const __m256i* round_bits_const,
                                                     const __m256i* wt) {
    if (gamma == 0 && delta == 0) {
        warp_vertical_filter_gamma0_delta0_avx2(pred,
                                                horz_out,
                                                conv_params,
                                                gamma,
                                                delta,
                                                p_height,
                                                p_stride,
                                                p_width,
                                                i,
                                                j,
                                                sy4,
                                                reduce_bits_vert,
                                                res_add_const,
                                                round_bits,
                                                res_sub_const,
                                                round_bits_const,
                                                wt);
    } else if (gamma == 0 && delta != 0) {
        warp_vertical_filter_gamma0_avx2(pred,
                                         horz_out,
                                         conv_params,
                                         gamma,
                                         delta,
                                         p_height,
                                         p_stride,
                                         p_width,
                                         i,
                                         j,
                                         sy4,
                                         reduce_bits_vert,
                                         res_add_const,
                                         round_bits,
                                         res_sub_const,
                                         round_bits_const,
                                         wt);
    } else if (gamma != 0 && delta == 0) {
        warp_vertical_filter_delta0_avx2(pred,
                                         horz_out,
                                         conv_params,
                                         gamma,
                                         delta,
                                         p_height,
                                         p_stride,
                                         p_width,
                                         i,
                                         j,
                                         sy4,
                                         reduce_bits_vert,
                                         res_add_const,
                                         round_bits,
                                         res_sub_const,
                                         round_bits_const,
                                         wt);
    } else {
        warp_vertical_filter_avx2(pred,
                                  horz_out,
                                  conv_params,
                                  gamma,
                                  delta,
                                  p_height,
                                  p_stride,
                                  p_width,
                                  i,
                                  j,
                                  sy4,
                                  reduce_bits_vert,
                                  res_add_const,
                                  round_bits,
                                  res_sub_const,
                                  round_bits_const,
                                  wt);
    }
}

static INLINE void prepare_warp_horizontal_filter_avx2(const uint8_t* ref, __m256i* horz_out, int stride, int32_t ix4,
                                                       int32_t iy4, int32_t sx4, int alpha, int beta, int p_height,
                                                       int height, int i, const __m256i* round_const,
                                                       const __m128i* shift, const __m256i* shuffle_src) {
    if (alpha == 0 && beta == 0) {
        warp_horizontal_filter_alpha0_beta0_avx2(
            ref, horz_out, stride, ix4, iy4, sx4, alpha, beta, p_height, height, i, round_const, shift, shuffle_src);
    } else if (alpha == 0 && beta != 0) {
        warp_horizontal_filter_alpha0_avx2(
            ref, horz_out, stride, ix4, iy4, sx4, alpha, beta, p_height, height, i, round_const, shift, shuffle_src);
    } else if (alpha != 0 && beta == 0) {
        warp_horizontal_filter_beta0_avx2(
            ref, horz_out, stride, ix4, iy4, sx4, alpha, beta, p_height, height, i, round_const, shift, shuffle_src);
    } else {
        warp_horizontal_filter_avx2(
            ref, horz_out, stride, ix4, iy4, sx4, alpha, beta, p_height, height, i, round_const, shift, shuffle_src);
    }
}

void av2_warp_affine_lbd_avx2(const int32_t* mat, const uint8_t* ref, int width, int height, int stride, uint8_t* pred,
                              int p_col, int p_row, int p_width, int p_height, int p_stride, int subsampling_x,
                              int subsampling_y, ConvolveParams* conv_params, int16_t alpha, int16_t beta,
                              int16_t gamma, int16_t delta) {
    __m256i   horz_out[8];
    int       i, j, k;
    const int bd                = 8;
    const int reduce_bits_horiz = conv_params->round_0;
    const int reduce_bits_vert  = conv_params->is_compound ? conv_params->round_1 : 2 * FILTER_BITS - reduce_bits_horiz;
    const int offset_bits_horiz = bd + FILTER_BITS - 1;
    assert(IMPLIES(conv_params->is_compound, conv_params->dst != NULL));

    const int     offset_bits_vert       = bd + 2 * FILTER_BITS - reduce_bits_horiz;
    const __m256i reduce_bits_vert_const = _mm256_set1_epi32(((1 << reduce_bits_vert) >> 1));
    const __m256i res_add_const          = _mm256_set1_epi32(1 << offset_bits_vert);
    const int     round_bits             = 2 * FILTER_BITS - conv_params->round_0 - conv_params->round_1;
    const int     offset_bits            = bd + 2 * FILTER_BITS - conv_params->round_0;
    assert(IMPLIES(conv_params->do_average, conv_params->is_compound));

    const __m256i round_const = _mm256_set1_epi16((1 << offset_bits_horiz) + ((1 << reduce_bits_horiz) >> 1));
    const __m128i shift       = _mm_cvtsi32_si128(reduce_bits_horiz);

    __m256i res_sub_const, round_bits_const, wt;
    unpack_weights_and_set_round_const_avx2(
        conv_params, round_bits, offset_bits, &res_sub_const, &round_bits_const, &wt);

    __m256i res_add_const_1;
    if (conv_params->is_compound == 1) {
        res_add_const_1 = _mm256_add_epi32(reduce_bits_vert_const, res_add_const);
    } else {
        res_add_const_1 = _mm256_set1_epi32(-(1 << (bd + reduce_bits_vert - 1)) + ((1 << reduce_bits_vert) >> 1));
    }
    const int32_t const1 = alpha * (-4) + beta * (-4) + (1 << (WARPEDDIFF_PREC_BITS - 1)) +
        ((3 * WARPEDPIXEL_PREC_SHIFTS) << WARPEDDIFF_PREC_BITS);
    const int32_t const2 = gamma * (-4) + delta * (-4) + (1 << (WARPEDDIFF_PREC_BITS - 1)) +
        ((3 * WARPEDPIXEL_PREC_SHIFTS) << WARPEDDIFF_PREC_BITS);
    const int32_t const3 = ((1 << WARP_PARAM_REDUCE_BITS) - 1);
    const int16_t const4 = (1 << (bd + FILTER_BITS - reduce_bits_horiz - 1));
    const int16_t const5 = (1 << (FILTER_BITS - reduce_bits_horiz));

    __m256i shuffle_src[4];
    shuffle_src[0] = _mm256_loadu_si256((__m256i*)shuffle_src0);
    shuffle_src[1] = _mm256_loadu_si256((__m256i*)shuffle_src1);
    shuffle_src[2] = _mm256_loadu_si256((__m256i*)shuffle_src2);
    shuffle_src[3] = _mm256_loadu_si256((__m256i*)shuffle_src3);

    for (i = 0; i < p_height; i += 8) {
        for (j = 0; j < p_width; j += 8) {
            const int32_t src_x = (p_col + j + 4) << subsampling_x;
            const int32_t src_y = (p_row + i + 4) << subsampling_y;
            const int64_t dst_x = (int64_t)mat[2] * src_x + (int64_t)mat[3] * src_y + (int64_t)mat[0];
            const int64_t dst_y = (int64_t)mat[4] * src_x + (int64_t)mat[5] * src_y + (int64_t)mat[1];
            const int64_t x4    = dst_x >> subsampling_x;
            const int64_t y4    = dst_y >> subsampling_y;

            int32_t ix4 = (int32_t)(x4 >> WARPEDMODEL_PREC_BITS);
            int32_t sx4 = (int32_t)(x4 & ((1 << WARPEDMODEL_PREC_BITS) - 1));
            int32_t iy4 = (int32_t)(y4 >> WARPEDMODEL_PREC_BITS);
            int32_t sy4 = (int32_t)(y4 & ((1 << WARPEDMODEL_PREC_BITS) - 1));

            // Add in all the constant terms, including rounding and offset
            sx4 += const1;
            sy4 += const2;

            sx4 &= ~const3;
            sy4 &= ~const3;

            // Horizontal filter
            // If the block is aligned such that, after clamping, every sample
            // would be taken from the leftmost/rightmost column, then we can
            // skip the expensive horizontal filter.

            if (ix4 <= -7) {
                int iy, row = 0;
                for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
                    iy                   = iy4 + k;
                    iy                   = clamp(iy, 0, height - 1);
                    const __m256i temp_0 = _mm256_set1_epi16(const4 + ref[iy * stride] * const5);
                    iy                   = iy4 + k + 1;
                    iy                   = clamp(iy, 0, height - 1);
                    const __m256i temp_1 = _mm256_set1_epi16(const4 + ref[iy * stride] * const5);
                    horz_out[row]        = _mm256_blend_epi32(temp_0, temp_1, 0xf0);
                    row += 1;
                }
                iy            = iy4 + k;
                iy            = clamp(iy, 0, height - 1);
                horz_out[row] = _mm256_set1_epi16(const4 + ref[iy * stride] * const5);
            } else if (ix4 >= width + 6) {
                int iy, row = 0;
                for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
                    iy                   = iy4 + k;
                    iy                   = clamp(iy, 0, height - 1);
                    const __m256i temp_0 = _mm256_set1_epi16(const4 + ref[iy * stride + (width - 1)] * const5);
                    iy                   = iy4 + k + 1;
                    iy                   = clamp(iy, 0, height - 1);
                    const __m256i temp_1 = _mm256_set1_epi16(const4 + ref[iy * stride + (width - 1)] * const5);
                    horz_out[row]        = _mm256_blend_epi32(temp_0, temp_1, 0xf0);
                    row += 1;
                }
                iy            = iy4 + k;
                iy            = clamp(iy, 0, height - 1);
                horz_out[row] = _mm256_set1_epi16(const4 + ref[iy * stride + (width - 1)] * const5);
            } else if (((ix4 - 7) < 0) || ((ix4 + 9) > width)) {
                const int out_of_boundary_left  = -(ix4 - 6);
                const int out_of_boundary_right = (ix4 + 8) - width;
                int       iy, sx, row = 0;
                for (k = -7; k <= (AOMMIN(8, p_height - i) - 2); k += 2) {
                    iy           = iy4 + k;
                    iy           = clamp(iy, 0, height - 1);
                    __m128i src0 = _mm_loadu_si128((__m128i*)(ref + iy * stride + ix4 - 7));
                    iy           = iy4 + k + 1;
                    iy           = clamp(iy, 0, height - 1);
                    __m128i src1 = _mm_loadu_si128((__m128i*)(ref + iy * stride + ix4 - 7));

                    if (out_of_boundary_left >= 0) {
                        const __m128i shuffle_reg_left = _mm_loadu_si128(
                            (__m128i*)SV1_warp_pad_left[out_of_boundary_left]);
                        src0 = _mm_shuffle_epi8(src0, shuffle_reg_left);
                        src1 = _mm_shuffle_epi8(src1, shuffle_reg_left);
                    }
                    if (out_of_boundary_right >= 0) {
                        const __m128i shuffle_reg_right = _mm_loadu_si128(
                            (__m128i*)SV1_warp_pad_right[out_of_boundary_right]);
                        src0 = _mm_shuffle_epi8(src0, shuffle_reg_right);
                        src1 = _mm_shuffle_epi8(src1, shuffle_reg_right);
                    }
                    sx                   = sx4 + beta * (k + 4);
                    const __m256i src_01 = _mm256_inserti128_si256(_mm256_castsi128_si256(src0), src1, 0x1);
                    horizontal_filter_avx2(src_01, horz_out, sx, alpha, beta, row, shuffle_src, &round_const, &shift);
                    row += 1;
                }
                iy          = iy4 + k;
                iy          = clamp(iy, 0, height - 1);
                __m128i src = _mm_loadu_si128((__m128i*)(ref + iy * stride + ix4 - 7));
                if (out_of_boundary_left >= 0) {
                    const __m128i shuffle_reg_left = _mm_loadu_si128((__m128i*)SV1_warp_pad_left[out_of_boundary_left]);
                    src                            = _mm_shuffle_epi8(src, shuffle_reg_left);
                }
                if (out_of_boundary_right >= 0) {
                    const __m128i shuffle_reg_right = _mm_loadu_si128(
                        (__m128i*)SV1_warp_pad_right[out_of_boundary_right]);
                    src = _mm_shuffle_epi8(src, shuffle_reg_right);
                }
                sx                   = sx4 + beta * (k + 4);
                const __m256i src_01 = _mm256_castsi128_si256(src);
                __m256i       coeff[4];
                prepare_horizontal_filter_coeff(alpha, sx, coeff);
                filter_src_pixels_avx2(src_01, horz_out, coeff, shuffle_src, &round_const, &shift, row);
            } else {
                prepare_warp_horizontal_filter_avx2(ref,
                                                    horz_out,
                                                    stride,
                                                    ix4,
                                                    iy4,
                                                    sx4,
                                                    alpha,
                                                    beta,
                                                    p_height,
                                                    height,
                                                    i,
                                                    &round_const,
                                                    &shift,
                                                    shuffle_src);
            }

            // Vertical filter
            prepare_warp_vertical_filter_avx2(pred,
                                              horz_out,
                                              conv_params,
                                              gamma,
                                              delta,
                                              p_height,
                                              p_stride,
                                              p_width,
                                              i,
                                              j,
                                              sy4,
                                              reduce_bits_vert,
                                              &res_add_const_1,
                                              round_bits,
                                              &res_sub_const,
                                              &round_bits_const,
                                              &wt);
        }
    }
}
