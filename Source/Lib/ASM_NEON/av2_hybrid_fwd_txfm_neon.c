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
#include <assert.h>
#include <stdbool.h>
#include <string.h>

#include "config/av2_rtcd.h"
#include "config/avm_dsp_rtcd.h"

#include "av2/common/av2_txfm.h"
#include "av2/common/common_data.h"
#include "av2/common/txb_common.h"
#include "mem_neon.h"
#include "transpose_neon.h"

// clang-format off
static const int16_t tx_kernel_adst_size4_col_s16[4][4] = {
#if USE_TUNED_ADST4
    {18,  50,  75,  89},
    {50,  89,  18, -75},
    {75,  18, -89,  50},
    {89, -75,  50, -18},
#else
    {29,  55,  74,  84},
    {74,  74,   0, -74},
    {84, -29, -74,  55},
    {55, -84,  74, -29},
#endif
};

static const int16_t tx_kernel_adst_size8_col_s16[8][8] = {
#if USE_TUNED_ADST8
    {11,  28,  44,  58,  70,  79,  86,  89},
    {34,  74,  89,  76,  39, -12, -58, -86},
    {54,  89,  48, -34, -87, -66,  12,  79},
    {71,  68, -41, -86,   1,  87,  38, -70},
    {84,  17, -89,  10,  86, -35, -75,  58},
    {88, -44, -44,  88, -44, -44,  88, -44},
    {79, -83,  50,   6, -59,  86, -74,  29},
    {50, -69,  81, -84,  78, -62,  40, -14},
#else
    { 9,  26,  43,  57,  70,  80,  87,  90},
    {26,  70,  90,  80,  43,  -9, -57, -87},
    {43,  90,  57, -26, -87, -70,   9,  80},
    {57,  80, -26, -90,  -9,  87,  43, -70},
    {70,  43, -87,  -9,  90, -26, -80,  57},
    {80,  -9, -70,  87, -26, -57,  90, -43},
    {87, -57,   9,  43, -80,  90, -70,  26},
    {90, -87,  80, -70,  57, -43,  26,  -9},
#endif
};

static const int16_t tx_kernel_adst_size16_col_s16[16][16] = {
#if USE_TUNED_ADST16
    { 8,  17,  25,  33,  41,  48,  55,  62,  67,  73,  77,  81,  84,  87,  88,  89},
    {25,  48,  67,  81,  88,  88,  81,  67,  48,  25,   0, -25, -48, -67, -81, -88},
    {41,  73,  88,  84,  62,  25, -17, -55, -81, -89, -77, -48,  -8,  33,  67,  87},
    {55,  87,  81,  41, -17, -67, -89, -73, -25,  33,  77,  88,  62,   8, -48, -84},
    {67,  88,  48, -25, -81, -81, -25,  48,  88,  67,   0, -67, -88, -48,  25,  81},
    {77,  77,   0, -77, -77,   0,  77,  77,   0, -77, -77,   0,  77,  77,   0, -77},
    {84,  55, -48, -87,  -8,  81,  62, -41, -88, -17,  77,  67, -33, -89, -25,  73},
    {88,  25, -81, -48,  67,  67, -48, -81,  25,  88,   0, -88, -25,  81,  48, -67},
    {89,  -8, -88,  17,  87, -25, -84,  33,  81, -41, -77,  48,  73, -55, -67,  62},
    {87, -41, -67,  73,  33, -88,   8,  84, -48, -62,  77,  25, -89,  17,  81, -55},
    {81, -67, -25,  88, -48, -48,  88, -25, -67,  81,   0, -81,  67,  25, -88,  48},
    {73, -84,  25,  55, -89,  48,  33, -87,  67,   8, -77,  81, -17, -62,  88, -41},
    {62, -89,  67,  -8, -55,  88, -73,  17,  48, -87,  77, -25, -41,  84, -81,  33},
    {48, -81,  88, -67,  25,  25, -67,  88, -81,  48,   0, -48,  81, -88,  67, -25},
    {33, -62,  81, -89,  84, -67,  41,  -8, -25,  55, -77,  88, -87,  73, -48,  17},
    {17, -33,  48, -62,  73, -81,  87, -89,  88, -84,  77, -67,  55, -41,  25,  -8},
#else
    { 4,  13,  22,  30,  39,  47,  54,  61,  67,  73,  78,  82,  85,  88,  90,  90},
    {13,  39,  61,  78,  88,  90,  85,  73,  54,  30,   4, -22, -47, -67, -82, -90},
    {22,  61,  85,  90,  73,  39,  -4, -47, -78, -90, -82, -54, -13,  30,  67,  88},
    {30,  78,  90,  61,   4, -54, -88, -82, -39,  22,  73,  90,  67,  13, -47, -85},
    {39,  88,  73,   4, -67, -90, -47,  30,  85,  78,  13, -61, -90, -54,  22,  82},
    {47,  90,  39, -54, -90, -30,  61,  88,  22, -67, -85, -13,  73,  82,   4, -78},
    {54,  85,  -4, -88, -47,  61,  82, -13, -90, -39,  67,  78, -22, -90, -30,  73},
    {61,  73, -47, -82,  30,  88, -13, -90,  -4,  90,  22, -85, -39,  78,  54, -67},
    {67,  54, -78, -39,  85,  22, -90,  -4,  90, -13, -88,  30,  82, -47, -73,  61},
    {73,  30, -90,  22,  78, -67, -39,  90, -13, -82,  61,  47, -88,   4,  85, -54},
    {78,   4, -82,  73,  13, -85,  67,  22, -88,  61,  30, -90,  54,  39, -90,  47},
    {82, -22, -54,  90, -61, -13,  78, -85,  30,  47, -90,  67,   4, -73,  88, -39},
    {85, -47, -13,  67, -90,  73, -22, -39,  82, -88,  54,   4, -61,  90, -78,  30},
    {88, -67,  30,  13, -54,  82, -90,  78, -47,   4,  39, -73,  90, -85,  61, -22},
    {90, -82,  67, -47,  22,   4, -30,  54, -73,  85, -90,  88, -78,  61, -39,  13},
    {90, -90,  88, -85,  82, -78,  73, -67,  61, -54,  47, -39,  30, -22,  13,  -4},
#endif
};

static const int16_t tx_kernel_fdst_size4_col_s16[4][4] = {
#if USE_TUNED_ADST4
    {89,  75,  50,  18},
    {75, -18, -89, -50},
    {50, -89,  18,  75},
    {18, -50,  75, -89},
#else
    {84,  74,  55,  29},
    {74,   0, -74, -74},
    {55, -74, -29,  84},
    {29, -74,  84, -55},
#endif
};

static const int16_t tx_kernel_fdst_size8_col_s16[8][8] = {
#if USE_TUNED_ADST8
    { 89,  86,  79,  70,  58,  44,  28,  11},
    {-86, -58, -12,  39,  76,  89,  74,  34},
    { 79,  12, -66, -87, -34,  48,  89,  54},
    {-70,  38,  87,   1, -86, -41,  68,  71},
    { 58, -75, -35,  86,  10, -89,  17,  84},
    {-44,  88, -44, -44,  88, -44, -44,  88},
    { 29, -74,  86, -59,   6,  50, -83,  79},
    {-14,  40, -62,  78, -84,  81, -69,  50},
#else
    { 90,  87,  80,  70,  57,  43,  26,   9},
    { 87,  57,   9, -43, -80, -90, -70, -26},
    { 80,   9, -70, -87, -26,  57,  90,  43},
    { 70, -43, -87,   9,  90,  26, -80, -57},
    { 57, -80, -26,  90,  -9, -87,  43,  70},
    { 43, -90,  57,  26, -87,  70,   9, -80},
    { 26, -70,  90, -80,  43,   9, -57,  87},
    {  9, -26,  43, -57,  70, -80,  87, -90},
#endif
};

static const int16_t tx_kernel_fdst_size16_col_s16[16][16] = {
#if USE_TUNED_ADST16
    {89,  88,  87,  84,  81,  77,  73,  67,  62,  55,  48,  41,  33,  25,  17,   8},
    {88,  81,  67,  48,  25,   0, -25, -48, -67, -81, -88, -88, -81, -67, -48, -25},
    {87,  67,  33,  -8, -48, -77, -89, -81, -55, -17,  25,  62,  84,  88,  73,  41},
    {84,  48,  -8, -62, -88, -77, -33,  25,  73,  89,  67,  17, -41, -81, -87, -55},
    {81,  25, -48, -88, -67,   0,  67,  88,  48, -25, -81, -81, -25,  48,  88,  67},
    {77,   0, -77, -77,   0,  77,  77,   0, -77, -77,   0,  77,  77,   0, -77, -77},
    {73, -25, -89, -33,  67,  77, -17, -88, -41,  62,  81,  -8, -87, -48,  55,  84},
    {67, -48, -81,  25,  88,   0, -88, -25,  81,  48, -67, -67,  48,  81, -25, -88},
    {62, -67, -55,  73,  48, -77, -41,  81,  33, -84, -25,  87,  17, -88,  -8,  89},
    {55, -81, -17,  89, -25, -77,  62,  48, -84,  -8,  88, -33, -73,  67,  41, -87},
    {48, -88,  25,  67, -81,   0,  81, -67, -25,  88, -48, -48,  88, -25, -67,  81},
    {41, -88,  62,  17, -81,  77,  -8, -67,  87, -33, -48,  89, -55, -25,  84, -73},
    {33, -81,  84, -41, -25,  77, -87,  48,  17, -73,  88, -55,  -8,  67, -89,  62},
    {25, -67,  88, -81,  48,   0, -48,  81, -88,  67, -25, -25,  67, -88,  81, -48},
    {17, -48,  73, -87,  88, -77,  55, -25,  -8,  41, -67,  84, -89,  81, -62,  33},
    { 8, -25,  41, -55,  67, -77,  84, -88,  89, -87,  81, -73,  62, -48,  33, -17},
#else
    {90,  90,  88,  85,  82,  78,  73,  67,  61,  54,  47,  39,  30,  22,  13,   4},
    {90,  82,  67,  47,  22,  -4, -30, -54, -73, -85, -90, -88, -78, -61, -39, -13},
    {88,  67,  30, -13, -54, -82, -90, -78, -47,  -4,  39,  73,  90,  85,  61,  22},
    {85,  47, -13, -67, -90, -73, -22,  39,  82,  88,  54,  -4, -61, -90, -78, -30},
    {82,  22, -54, -90, -61,  13,  78,  85,  30, -47, -90, -67,   4,  73,  88,  39},
    {78,  -4, -82, -73,  13,  85,  67, -22, -88, -61,  30,  90,  54, -39, -90, -47},
    {73, -30, -90, -22,  78,  67, -39, -90, -13,  82,  61, -47, -88,  -4,  85,  54},
    {67, -54, -78,  39,  85, -22, -90,   4,  90,  13, -88, -30,  82,  47, -73, -61},
    {61, -73, -47,  82,  30, -88, -13,  90,  -4, -90,  22,  85, -39, -78,  54,  67},
    {54, -85,  -4,  88, -47, -61,  82,  13, -90,  39,  67, -78, -22,  90, -30, -73},
    {47, -90,  39,  54, -90,  30,  61, -88,  22,  67, -85,  13,  73, -82,   4,  78},
    {39, -88,  73,  -4, -67,  90, -47, -30,  85, -78,  13,  61, -90,  54,  22, -82},
    {30, -78,  90, -61,   4,  54, -88,  82, -39, -22,  73, -90,  67, -13, -47,  85},
    {22, -61,  85, -90,  73, -39,  -4,  47, -78,  90, -82,  54, -13, -30,  67, -88},
    {13, -39,  61, -78,  88, -90,  85, -73,  54, -30,   4,  22, -47,  67, -82,  90},
    { 4, -13,  22, -30,  39, -47,  54, -61,  67, -73,  78, -82,  85, -88,  90, -90},
#endif
};

static const int16_t tx_kernel_ddtx_size4_col_s16[4][4] = {
    {  2,  20,  72, 104},
    { 14,  68,  81, -69},
    { 67,  86, -61,  25},
    {108, -61,  27,  -8},
};

static const int16_t tx_kernel_ddtx_size8_col_s16[8][8] = {
    {  4,   7,  15,  33,  65,  98, 106,  80},
    {  6,  14,  36,  77, 100,  45, -57, -98},
    { 22,  48,  85,  88,   0, -86, -23,  82},
    { 57,  94,  76, -26, -73,  34,  54, -66},
    { 96,  73, -43, -69,  55,  20, -71,  53},
    {103, -17, -80,  56,  15, -66,  75, -41},
    { 78, -79,   7,  56, -82,  79, -56,  26},
    { 56, -96,  98, -77,  54, -33,  19,  -6},
};

static const int16_t tx_kernel_ddtx_size16_col_s16[16][16] = {
    { 12,  15,  19,   23,  30,  39,   51,  66,  78,  88,  94,  97,  93,  83,  68,  50},
    { 17,  23,  30,   38,  48,  61,   76,  87,  83,  59,  19, -30, -73, -99, -99, -76},
    { 37,  49,  60,   69,  75,  75,   61,  29, -18, -67, -96, -83, -28,  40,  84,  83},
    { 45,  60,  69,   73,  66,  40,   -8, -65, -91, -57,  21,  86,  81,   8, -69, -90},
    { 47,  60,  61,   49,  19, -29,  -77, -83, -16,  75,  93,   3, -92, -74,  32,  97},
    { 60,  74,  64,   28, -31, -87,  -82,   4,  88,  54, -55, -77,  29,  88,   3, -86},
    { 64,  70,  40,  -19, -79, -78,   11,  92,  28, -85, -41,  82,  39, -83, -37,  83},
    { 82,  73,   3,  -80, -91,  10,   94,  18, -84,  -5,  80, -17, -70,  47,  55, -68},
    { 89,  48, -53,  -96,  -5,  89,   16, -83,  12,  75, -51, -43,  81, -14, -75,  67},
    {100,   9, -99,  -45,  84,  36,  -81,   4,  73, -60, -17,  76, -55, -21,  81, -56},
    { 92, -35, -91,   42,  71, -69,  -22,  85, -60, -17,  77, -70,  11,  56, -83,  49},
    { 84, -71, -46,   88, -16, -67,   79, -22, -46,  84, -68,  15,  46, -83,  82, -40},
    { 69, -83,   2,   75, -78,  18,   50, -85,  81, -43,  -6,  53, -81,  88, -69,  32},
    { 50, -79,  47,   14, -60,  67,  -37,  -6,  49, -80,  98, -99,  90, -71,  48, -19},
    { 51, -89,  73,  -17, -45,  89, -103,  97, -83,  71, -56,  44, -31,  22, -11,   5},
    { 44, -95, 124, -126, 108, -81,   54, -30,  16,  -6,   1,   3,  -4,   5,  -3,   2},
};

// Transposed forward transform matrices for the row pass.
static const int32_t tx_kernel_adst_size4_row_s32[4][4] = {
#if USE_TUNED_ADST4
    {18,  50,  75,  89},
    {50,  89,  18, -75},
    {75,  18, -89,  50},
    {89, -75,  50, -18},
#else
    {29,  74,  84,  55},
    {55,  74, -29, -84},
    {74,   0, -74,  74},
    {84, -74,  55, -29},
#endif
};

static const int32_t tx_kernel_adst_size8_row_s32[8][8] = {
#if USE_TUNED_ADST8
    {11,  34,  54,  71,  84,  88,  79,  50},
    {28,  74,  89,  68,  17, -44, -83, -69},
    {44,  89,  48, -41, -89, -44,  50,  81},
    {58,  76, -34, -86,  10,  88,   6, -84},
    {70,  39, -87,   1,  86, -44, -59,  78},
    {79, -12, -66,  87, -35, -44,  86, -62},
    {86, -58,  12,  38, -75,  88, -74,  40},
    {89, -86,  79, -70,  58, -44,  29, -14},
#else
    { 9,  26,  43,  57,  70,  80,  87,  90},
    {26,  70,  90,  80,  43,  -9, -57, -87},
    {43,  90,  57, -26, -87, -70,   9,  80},
    {57,  80, -26, -90,  -9,  87,  43, -70},
    {70,  43, -87,  -9,  90, -26, -80,  57},
    {80,  -9, -70,  87, -26, -57,  90, -43},
    {87, -57,   9,  43, -80,  90, -70,  26},
    {90, -87,  80, -70,  57, -43,  26,  -9},
#endif
};

static const int32_t tx_kernel_adst_size16_row_s32[16][16] = {
#if USE_TUNED_ADST16
    { 8,  25,  41,  55,  67,  77,  84,  88,  89,  87,  81,  73,  62,  48,  33,  17},
    {17,  48,  73,  87,  88,  77,  55,  25,  -8, -41, -67, -84, -89, -81, -62, -33},
    {25,  67,  88,  81,  48,   0, -48, -81, -88, -67, -25,  25,  67,  88,  81,  48},
    {33,  81,  84,  41, -25, -77, -87, -48,  17,  73,  88,  55,  -8, -67, -89, -62},
    {41,  88,  62, -17, -81, -77,  -8,  67,  87,  33, -48, -89, -55,  25,  84,  73},
    {48,  88,  25, -67, -81,   0,  81,  67, -25, -88, -48,  48,  88,  25, -67, -81},
    {55,  81, -17, -89, -25,  77,  62, -48, -84,   8,  88,  33, -73, -67,  41,  87},
    {62,  67, -55, -73,  48,  77, -41, -81,  33,  84, -25, -87,  17,  88,  -8, -89},
    {67,  48, -81, -25,  88,   0, -88,  25,  81, -48, -67,  67,  48, -81, -25,  88},
    {73,  25, -89,  33,  67, -77, -17,  88, -41, -62,  81,   8, -87,  48,  55, -84},
    {77,   0, -77,  77,   0, -77,  77,   0, -77,  77,   0, -77,  77,   0, -77,  77},
    {81, -25, -48,  88, -67,   0,  67, -88,  48,  25, -81,  81, -25, -48,  88, -67},
    {84, -48,  -8,  62, -88,  77, -33, -25,  73, -89,  67, -17, -41,  81, -87,  55},
    {87, -67,  33,   8, -48,  77, -89,  81, -55,  17,  25, -62,  84, -88,  73, -41},
    {88, -81,  67, -48,  25,   0, -25,  48, -67,  81, -88,  88, -81,  67, -48,  25},
    {89, -88,  87, -84,  81, -77,  73, -67,  62, -55,  48, -41,  33, -25,  17,  -8},
#else
    { 4,  13,  22,  30,  39,  47,  54,  61,  67,  73,  78,  82,  85,  88,  90,  90},
    {13,  39,  61,  78,  88,  90,  85,  73,  54,  30,   4, -22, -47, -67, -82, -90},
    {22,  61,  85,  90,  73,  39,  -4, -47, -78, -90, -82, -54, -13,  30,  67,  88},
    {30,  78,  90,  61,   4, -54, -88, -82, -39,  22,  73,  90,  67,  13, -47, -85},
    {39,  88,  73,   4, -67, -90, -47,  30,  85,  78,  13, -61, -90, -54,  22,  82},
    {47,  90,  39, -54, -90, -30,  61,  88,  22, -67, -85, -13,  73,  82,   4, -78},
    {54,  85,  -4, -88, -47,  61,  82, -13, -90, -39,  67,  78, -22, -90, -30,  73},
    {61,  73, -47, -82,  30,  88, -13, -90,  -4,  90,  22, -85, -39,  78,  54, -67},
    {67,  54, -78, -39,  85,  22, -90,  -4,  90, -13, -88,  30,  82, -47, -73,  61},
    {73,  30, -90,  22,  78, -67, -39,  90, -13, -82,  61,  47, -88,   4,  85, -54},
    {78,   4, -82,  73,  13, -85,  67,  22, -88,  61,  30, -90,  54,  39, -90,  47},
    {82, -22, -54,  90, -61, -13,  78, -85,  30,  47, -90,  67,   4, -73,  88, -39},
    {85, -47, -13,  67, -90,  73, -22, -39,  82, -88,  54,   4, -61,  90, -78,  30},
    {88, -67,  30,  13, -54,  82, -90,  78, -47,   4,  39, -73,  90, -85,  61, -22},
    {90, -82,  67, -47,  22,   4, -30,  54, -73,  85, -90,  88, -78,  61, -39,  13},
    {90, -90,  88, -85,  82, -78,  73, -67,  61, -54,  47, -39,  30, -22,  13,  -4},
#endif
};

static const int32_t tx_kernel_fdst_size4_row_s32[4][4] = {
#if USE_TUNED_ADST4
    {89,  75,  50,  18},
    {75, -18, -89, -50},
    {50, -89,  18,  75},
    {18, -50,  75, -89},
#else
    {84,  74,  55,  29},
    {74,   0, -74, -74},
    {55, -74, -29,  84},
    {29, -74,  84, -55},
#endif
};

static const int32_t tx_kernel_fdst_size8_row_s32[8][8] = {
#if USE_TUNED_ADST8
    {89, -86,  79, -70,  58, -44,  29, -14},
    {86, -58,  12,  38, -75,  88, -74,  40},
    {79, -12, -66,  87, -35, -44,  86, -62},
    {70,  39, -87,   1,  86, -44, -59,  78},
    {58,  76, -34, -86,  10,  88,   6, -84},
    {44,  89,  48, -41, -89, -44,  50,  81},
    {28,  74,  89,  68,  17, -44, -83, -69},
    {11,  34,  54,  71,  84,  88,  79,  50},
#else
    {90,  87,  80,  70,  57,  43,  26,   9},
    {87,  57,   9, -43, -80, -90, -70, -26},
    {80,   9, -70, -87, -26,  57,  90,  43},
    {70, -43, -87,   9,  90,  26, -80, -57},
    {57, -80, -26,  90,  -9, -87,  43,  70},
    {43, -90,  57,  26, -87,  70,   9, -80},
    {26, -70,  90, -80,  43,   9, -57,  87},
    { 9, -26,  43, -57,  70, -80,  87, -90},
#endif
};

static const int32_t tx_kernel_fdst_size16_row_s32[16][16] = {
#if USE_TUNED_ADST16
    {89,  88,  87,  84,  81,  77,  73,  67,  62,  55,  48,  41,  33,  25,  17,   8},
    {88,  81,  67,  48,  25,   0, -25, -48, -67, -81, -88, -88, -81, -67, -48, -25},
    {87,  67,  33,  -8, -48, -77, -89, -81, -55, -17,  25,  62,  84,  88,  73,  41},
    {84,  48,  -8, -62, -88, -77, -33,  25,  73,  89,  67,  17, -41, -81, -87, -55},
    {81,  25, -48, -88, -67,   0,  67,  88,  48, -25, -81, -81, -25,  48,  88,  67},
    {77,   0, -77, -77,   0,  77,  77,   0, -77, -77,   0,  77,  77,   0, -77, -77},
    {73, -25, -89, -33,  67,  77, -17, -88, -41,  62,  81,  -8, -87, -48,  55,  84},
    {67, -48, -81,  25,  88,   0, -88, -25,  81,  48, -67, -67,  48,  81, -25, -88},
    {62, -67, -55,  73,  48, -77, -41,  81,  33, -84, -25,  87,  17, -88,  -8,  89},
    {55, -81, -17,  89, -25, -77,  62,  48, -84,  -8,  88, -33, -73,  67,  41, -87},
    {48, -88,  25,  67, -81,   0,  81, -67, -25,  88, -48, -48,  88, -25, -67,  81},
    {41, -88,  62,  17, -81,  77,  -8, -67,  87, -33, -48,  89, -55, -25,  84, -73},
    {33, -81,  84, -41, -25,  77, -87,  48,  17, -73,  88, -55,  -8,  67, -89,  62},
    {25, -67,  88, -81,  48,   0, -48,  81, -88,  67, -25, -25,  67, -88,  81, -48},
    {17, -48,  73, -87,  88, -77,  55, -25,  -8,  41, -67,  84, -89,  81, -62,  33},
    { 8, -25,  41, -55,  67, -77,  84, -88,  89, -87,  81, -73,  62, -48,  33, -17},
#else
    {90,  90,  88,  85,  82,  78,  73,  67,  61,  54,  47,  39,  30,  22,  13,   4},
    {90,  82,  67,  47,  22,  -4, -30, -54, -73, -85, -90, -88, -78, -61, -39, -13},
    {88,  67,  30, -13, -54, -82, -90, -78, -47,  -4,  39,  73,  90,  85,  61,  22},
    {85,  47, -13, -67, -90, -73, -22,  39,  82,  88,  54,  -4, -61, -90, -78, -30},
    {82,  22, -54, -90, -61,  13,  78,  85,  30, -47, -90, -67,   4,  73,  88,  39},
    {78,  -4, -82, -73,  13,  85,  67, -22, -88, -61,  30,  90,  54, -39, -90, -47},
    {73, -30, -90, -22,  78,  67, -39, -90, -13,  82,  61, -47, -88,  -4,  85,  54},
    {67, -54, -78,  39,  85, -22, -90,   4,  90,  13, -88, -30,  82,  47, -73, -61},
    {61, -73, -47,  82,  30, -88, -13,  90,  -4, -90,  22,  85, -39, -78,  54,  67},
    {54, -85,  -4,  88, -47, -61,  82,  13, -90,  39,  67, -78, -22,  90, -30, -73},
    {47, -90,  39,  54, -90,  30,  61, -88,  22,  67, -85,  13,  73, -82,   4,  78},
    {39, -88,  73,  -4, -67,  90, -47, -30,  85, -78,  13,  61, -90,  54,  22, -82},
    {30, -78,  90, -61,   4,  54, -88,  82, -39, -22,  73, -90,  67, -13, -47,  85},
    {22, -61,  85, -90,  73, -39,  -4,  47, -78,  90, -82,  54, -13, -30,  67, -88},
    {13, -39,  61, -78,  88, -90,  85, -73,  54, -30,   4,  22, -47,  67, -82,  90},
    { 4, -13,  22, -30,  39, -47,  54, -61,  67, -73,  78, -82,  85, -88,  90, -90},
#endif
};

static const int32_t tx_kernel_ddtx_size4_row_s32[4][4] = {
    {  2,  14,  67, 108},
    { 20,  68,  86, -61},
    { 72,  81, -61,  27},
    {104, -69,  25,  -8},
};

static const int32_t tx_kernel_ddtx_size8_row_s32[8][8] = {
    {  4,   6,  22,  57,  96, 103,  78,  56},
    {  7,  14,  48,  94,  73, -17, -79, -96},
    { 15,  36,  85,  76, -43, -80,   7,  98},
    { 33,  77,  88, -26, -69,  56,  56, -77},
    { 65, 100,   0, -73,  55,  15, -82,  54},
    { 98,  45, -86,  34,  20, -66,  79, -33},
    {106, -57, -23,  54, -71,  75, -56,  19},
    { 80, -98,  82, -66,  53, -41,  26,  -6},
};

static const int32_t tx_kernel_ddtx_size16_row_s32[16][16] = {
    {12,  17,  37,  45,  47,  60,  64,  82,  89, 100,  92,  84,  69,  50,   51,   44},
    {15,  23,  49,  60,  60,  74,  70,  73,  48,   9, -35, -71, -83, -79,  -89,  -95},
    {19,  30,  60,  69,  61,  64,  40,   3, -53, -99, -91, -46,   2,  47,   73,  124},
    {23,  38,  69,  73,  49,  28, -19, -80, -96, -45,  42,  88,  75,  14,  -17, -126},
    {30,  48,  75,  66,  19, -31, -79, -91,  -5,  84,  71, -16, -78, -60,  -45,  108},
    {39,  61,  75,  40, -29, -87, -78,  10,  89,  36, -69, -67,  18,  67,   89,  -81},
    {51,  76,  61,  -8, -77, -82,  11,  94,  16, -81, -22,  79,  50, -37, -103,   54},
    {66,  87,  29, -65, -83,   4,  92,  18, -83,   4,  85, -22, -85,  -6,   97,  -30},
    {78,  83, -18, -91, -16,  88,  28, -84,  12,  73, -60, -46,  81,  49,  -83,   16},
    {88,  59, -67, -57,  75,  54, -85,  -5,  75, -60, -17,  84, -43, -80,   71,   -6},
    {94,  19, -96,  21,  93, -55, -41,  80, -51, -17,  77, -68,  -6,  98,  -56,    1},
    {97, -30, -83,  86,   3, -77,  82, -17, -43,  76, -70,  15,  53, -99,   44,    3},
    {93, -73, -28,  81, -92,  29,  39, -70,  81, -55,  11,  46, -81,  90,  -31,   -4},
    {83, -99,  40,   8, -74,  88, -83,  47, -14, -21,  56, -83,  88, -71,   22,    5},
    {68, -99,  84, -69,  32,   3, -37,  55, -75,  81, -83,  82, -69,  48,  -11,   -3},
    {50, -76,  83, -90,  97, -86,  83, -68,  67, -56,  49, -40,  32, -19,    5,    2},
};
// clang-format on

static INLINE void zero_s32_4x16(int32x4_t odd[16]) {
    for (int k = 0; k < 16; k++) {
        odd[k] = vdupq_n_s32(0);
    }
}

static INLINE void rshl_s32_4x4(int32x4_t* r0, int32x4_t* r1, int32x4_t* r2, int32x4_t* r3, int32x4_t shift) {
    *r0 = vrshlq_s32(*r0, shift);
    *r1 = vrshlq_s32(*r1, shift);
    *r2 = vrshlq_s32(*r2, shift);
    *r3 = vrshlq_s32(*r3, shift);
}

static INLINE void maybe_scale_maybe_transpose_store_s32_4x4(int32_t* dst, ptrdiff_t stride, int32x4_t r0, int32x4_t r1,
                                                             int32x4_t r2, int32x4_t r3, int scale, bool do_transpose) {
    if (scale) {
        r0 = vaddq_s32(r0, vqrdmulhq_n_s32(r0, scale));
        r1 = vaddq_s32(r1, vqrdmulhq_n_s32(r1, scale));
        r2 = vaddq_s32(r2, vqrdmulhq_n_s32(r2, scale));
        r3 = vaddq_s32(r3, vqrdmulhq_n_s32(r3, scale));
    }
    if (do_transpose) {
        transpose_elems_inplace_s32_4x4(&r0, &r1, &r2, &r3);
    }
    store_s32_4x4(dst, stride, r0, r1, r2, r3);
}

static INLINE void maybe_scale_store_s32_4x4(int32_t* dst, ptrdiff_t stride, int32x4_t r0, int32x4_t r1, int32x4_t r2,
                                             int32x4_t r3, int scale) {
    maybe_scale_maybe_transpose_store_s32_4x4(dst, stride, r0, r1, r2, r3, scale, false);
}

static INLINE int32x4_t dot_s32_4x4(int32x4_t r, int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3,
                                    int32x4_t coeff) {
    r = vmlaq_laneq_s32(r, s0, coeff, 0);
    r = vmlaq_laneq_s32(r, s1, coeff, 1);
    r = vmlaq_laneq_s32(r, s2, coeff, 2);
    r = vmlaq_laneq_s32(r, s3, coeff, 3);

    return r;
}

static INLINE int32x4_t dot_zero_s32_4x4(int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int32x4_t coeff) {
    return dot_s32_4x4(vdupq_n_s32(0), s0, s1, s2, s3, coeff);
}

static INLINE int32x4_t dot_s32_4x8(int32x4_t r, int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int32x4_t s4,
                                    int32x4_t s5, int32x4_t s6, int32x4_t s7, int32x4_t coeff0123,
                                    int32x4_t coeff4567) {
    r = dot_s32_4x4(r, s0, s1, s2, s3, coeff0123);
    r = dot_s32_4x4(r, s4, s5, s6, s7, coeff4567);

    return r;
}

static INLINE int32x4_t dot_zero_s32_4x8(int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int32x4_t s4,
                                         int32x4_t s5, int32x4_t s6, int32x4_t s7, int32x4_t coeff0123,
                                         int32x4_t coeff4567) {
    return dot_s32_4x8(vdupq_n_s32(0), s0, s1, s2, s3, s4, s5, s6, s7, coeff0123, coeff4567);
}

static INLINE int32x4_t dot_zero_rshl_s32_4x8(int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int32x4_t s4,
                                              int32x4_t s5, int32x4_t s6, int32x4_t s7, int32x4_t coeff0123,
                                              int32x4_t coeff4567, int32x4_t shift) {
    int32x4_t r = dot_zero_s32_4x8(s0, s1, s2, s3, s4, s5, s6, s7, coeff0123, coeff4567);

    return vrshlq_s32(r, shift);
}

static INLINE int32x4_t dot_s16_4x4(int32x4_t r, int16x4_t s0, int16x4_t s1, int16x4_t s2, int16x4_t s3,
                                    int16x4_t coeff) {
    r = vmlal_lane_s16(r, s0, coeff, 0);
    r = vmlal_lane_s16(r, s1, coeff, 1);
    r = vmlal_lane_s16(r, s2, coeff, 2);
    r = vmlal_lane_s16(r, s3, coeff, 3);

    return r;
}

static INLINE int32x4_t dot_zero_s16_4x4(int16x4_t s0, int16x4_t s1, int16x4_t s2, int16x4_t s3, int16x4_t coeff) {
    return dot_s16_4x4(vdupq_n_s32(0), s0, s1, s2, s3, coeff);
}

static INLINE int32x4_t dot_s16_4x8(int32x4_t r, int16x4_t s0, int16x4_t s1, int16x4_t s2, int16x4_t s3, int16x4_t s4,
                                    int16x4_t s5, int16x4_t s6, int16x4_t s7, int16x8_t coeff) {
    r = dot_s16_4x4(r, s0, s1, s2, s3, vget_low_s16(coeff));
    r = dot_s16_4x4(r, s4, s5, s6, s7, vget_high_s16(coeff));

    return r;
}

static INLINE int32x4_t dot_zero_s16_4x8(int16x4_t s0, int16x4_t s1, int16x4_t s2, int16x4_t s3, int16x4_t s4,
                                         int16x4_t s5, int16x4_t s6, int16x4_t s7, int16x8_t coeff) {
    return dot_s16_4x8(vdupq_n_s32(0), s0, s1, s2, s3, s4, s5, s6, s7, coeff);
}

static INLINE int32x4_t dot_zero_rshl_s16_4x8(int16x4_t s0, int16x4_t s1, int16x4_t s2, int16x4_t s3, int16x4_t s4,
                                              int16x4_t s5, int16x4_t s6, int16x4_t s7, int16x8_t coeff,
                                              int32x4_t shift) {
    int32x4_t r = dot_zero_s16_4x8(s0, s1, s2, s3, s4, s5, s6, s7, coeff);

    return vrshlq_s32(r, shift);
}

static INLINE void butterfly4_s32(const int32x4_t s[4], int32x4_t a[2], int32x4_t b[2]) {
    a[0] = vaddq_s32(s[0], s[3]);
    b[0] = vsubq_s32(s[0], s[3]);
    a[1] = vaddq_s32(s[1], s[2]);
    b[1] = vsubq_s32(s[1], s[2]);
}

static INLINE void butterfly4_s16(const int16x4_t s[4], int32x4_t a[2], int32x4_t b[2]) {
    a[0] = vaddl_s16(s[0], s[3]);
    b[0] = vsubl_s16(s[0], s[3]);
    a[1] = vaddl_s16(s[1], s[2]);
    b[1] = vsubl_s16(s[1], s[2]);
}

static INLINE void load_head2_tail2_butterfly4_s16(const int16_t* head, const int16_t* tail, ptrdiff_t stride,
                                                   int32x4_t a[2], int32x4_t b[2]) {
    int16x4_t s[4];
    s[0] = vld1_s16(head);
    s[1] = vld1_s16(head + stride);
    s[2] = vld1_s16(tail - stride);
    s[3] = vld1_s16(tail);

    butterfly4_s16(s, a, b);
}

static INLINE void butterfly8_s32(const int32x4_t s[8], int32x4_t a[4], int32x4_t b[4]) {
    a[0] = vaddq_s32(s[0], s[7]);
    b[0] = vsubq_s32(s[0], s[7]);
    a[1] = vaddq_s32(s[1], s[6]);
    b[1] = vsubq_s32(s[1], s[6]);
    a[2] = vaddq_s32(s[2], s[5]);
    b[2] = vsubq_s32(s[2], s[5]);
    a[3] = vaddq_s32(s[3], s[4]);
    b[3] = vsubq_s32(s[3], s[4]);
}

static INLINE void butterfly8_s16(const int16x4_t s[8], int32x4_t a[4], int32x4_t b[4]) {
    a[0] = vaddl_s16(s[0], s[7]);
    b[0] = vsubl_s16(s[0], s[7]);
    a[1] = vaddl_s16(s[1], s[6]);
    b[1] = vsubl_s16(s[1], s[6]);
    a[2] = vaddl_s16(s[2], s[5]);
    b[2] = vsubl_s16(s[2], s[5]);
    a[3] = vaddl_s16(s[3], s[4]);
    b[3] = vsubl_s16(s[3], s[4]);
}

static INLINE void butterflyN_s32(const int32x4_t s[], int32x4_t a[], int32x4_t b[], int n) {
    for (int k = 0; k < n / 2; k++) {
        a[k] = vaddq_s32(s[k], s[n - 1 - k]);
        b[k] = vsubq_s32(s[k], s[n - 1 - k]);
    }
}

static INLINE void dct_core0_s32(int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int shift, int32x4_t* r0,
                                 int32x4_t* r1, int32x4_t* r2, int32x4_t* r3) {
    const int32x4_t zero   = vdupq_n_s32(0);
    const int*      tx_mat = tx_kernel_dct2_size4[FWD_TXFM][0];

    int32x4_t m1, m3;
    load_s32_4x2(tx_mat + 4, 8, &m1, &m3);

    // Coefficient 64 = 2^6; combine the left shift with the rounding shift.
    const int32x4_t shift_plus6 = vdupq_n_s32(-shift + 6);
    const int32x4_t v_shift     = vdupq_n_s32(-shift);

    *r0 = vrshlq_s32(s0, shift_plus6);
    *r2 = vrshlq_s32(s1, shift_plus6);

    *r1 = dot_zero_s32_4x4(s2, s3, zero, zero, m1);
    *r1 = vrshlq_s32(*r1, v_shift);

    *r3 = dot_zero_s32_4x4(s2, s3, zero, zero, m3);
    *r3 = vrshlq_s32(*r3, v_shift);
}

static INLINE void dct_core1_s32(int32x4_t s0, int32x4_t s1, int32x4_t s2, int32x4_t s3, int32x4_t shift, int32x4_t* r0,
                                 int32x4_t* r1, int32x4_t* r2, int32x4_t* r3) {
    const int* tx_mat = tx_kernel_dct2_size8[FWD_TXFM][0];

    int32x4_t m0, m1, m2, m3;
    load_s32_4x4(tx_mat + 8, 16, &m0, &m1, &m2, &m3);

    *r0 = dot_zero_s32_4x4(s0, s1, s2, s3, m0);
    *r0 = vrshlq_s32(*r0, shift);

    *r1 = dot_zero_s32_4x4(s0, s1, s2, s3, m1);
    *r1 = vrshlq_s32(*r1, shift);

    *r2 = dot_zero_s32_4x4(s0, s1, s2, s3, m2);
    *r2 = vrshlq_s32(*r2, shift);

    *r3 = dot_zero_s32_4x4(s0, s1, s2, s3, m3);
    *r3 = vrshlq_s32(*r3, shift);
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size4_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    do {
        int32x4_t s[4];
        load_s32_4x4(src, 4, &s[0], &s[1], &s[2], &s[3]);
        transpose_elems_inplace_s32_4x4(&s[0], &s[1], &s[2], &s[3]);

        int32x4_t a[2], b[2];
        butterfly4_s32(s, a, b);

        int32x4_t c0 = vaddq_s32(a[0], a[1]);
        int32x4_t d0 = vsubq_s32(a[0], a[1]);

        int32x4_t r0, r1, r2, r3;
        dct_core0_s32(c0, d0, b[0], b[1], shift, &r0, &r1, &r2, &r3);

        maybe_scale_maybe_transpose_store_s32_4x4(dst, 4, r0, r1, r2, r3, scale, true);

        src += 16;
        dst += 16;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size8_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    do {
        int32x4_t s[8];
        load_s32_4x4(src + 0, 8, &s[0], &s[1], &s[2], &s[3]);
        load_s32_4x4(src + 4, 8, &s[4], &s[5], &s[6], &s[7]);
        transpose_elems_inplace_s32_4x4(&s[0], &s[1], &s[2], &s[3]);
        transpose_elems_inplace_s32_4x4(&s[4], &s[5], &s[6], &s[7]);

        int32x4_t a[4], b[4];
        butterfly8_s32(s, a, b);

        int32x4_t r1, r3, r5, r7;
        dct_core1_s32(b[0], b[1], b[2], b[3], v_shift, &r1, &r3, &r5, &r7);

        int32x4_t c[2], d[2];
        butterfly4_s32(a, c, d);

        int32x4_t e0 = vaddq_s32(c[0], c[1]);
        int32x4_t f1 = vsubq_s32(c[0], c[1]);

        int32x4_t r0, r2, r4, r6;
        dct_core0_s32(e0, f1, d[0], d[1], shift, &r0, &r2, &r4, &r6);

        maybe_scale_maybe_transpose_store_s32_4x4(dst + 0, 8, r0, r1, r2, r3, scale, true);
        maybe_scale_maybe_transpose_store_s32_4x4(dst + 4, 8, r4, r5, r6, r7, scale, true);

        src += 4 * 8;
        dst += 4 * 8;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void dct2_size16_core(const int32x4_t a[8], const int32x4_t b[8], int* dst, int shift,
                                              int scale, bool do_transpose, int stride, const int* tx_mat) {
    int32x4_t c[4], d[4];
    butterfly8_s32(a, c, d);

    int32x4_t e[2], f[2];
    butterfly4_s32(c, e, f);

    int32x4_t g0 = vaddq_s32(e[0], e[1]);
    int32x4_t h1 = vsubq_s32(e[0], e[1]);

    const int32x4_t v_shift = vdupq_n_s32(-shift);

    int32x4_t even[8];
    dct_core1_s32(d[0], d[1], d[2], d[3], v_shift, &even[1], &even[3], &even[5], &even[7]);
    dct_core0_s32(g0, h1, f[0], f[1], shift, &even[0], &even[2], &even[4], &even[6]);

    for (int k = 0; k < 4; k++) {
        int32x4_t m0_lo, m0_hi, m2_lo, m2_hi;
        load_s32_4x2(tx_mat + 1 * 16, 4, &m0_lo, &m0_hi);
        load_s32_4x2(tx_mat + 3 * 16, 4, &m2_lo, &m2_hi);

        int32x4_t odd0 = dot_zero_rshl_s32_4x8(b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], m0_lo, m0_hi, v_shift);
        int32x4_t odd1 = dot_zero_rshl_s32_4x8(b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], m2_lo, m2_hi, v_shift);

        maybe_scale_maybe_transpose_store_s32_4x4(
            dst, stride, even[2 * k], odd0, even[2 * k + 1], odd1, scale, do_transpose);

        dst += do_transpose ? 4 : 4 * stride;
        tx_mat += 4 * 16;
    }
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size16_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    const int* tx_mat = tx_kernel_dct2_size16[FWD_TXFM][0];

    do {
        int32x4_t a[8], b[8];
        for (int i = 0; i < 8; i += 4) {
            int32x4_t s[8];
            load_s32_4x4(src + i, 16, &s[0], &s[1], &s[2], &s[3]);
            load_s32_4x4(src + 16 - 4 - i, 16, &s[4], &s[5], &s[6], &s[7]);
            transpose_elems_inplace_s32_4x4(&s[0], &s[1], &s[2], &s[3]);
            transpose_elems_inplace_s32_4x4(&s[4], &s[5], &s[6], &s[7]);

            butterfly8_s32(s, a + i, b + i);
        }

        dct2_size16_core(a, b, dst, shift, scale, true, 16, tx_mat);

        src += 4 * 16;
        dst += 4 * 16;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void dct2_size32_odd_core(const int32x4_t b[4], int32x4_t odd[16], int i, const int* tx_mat) {
    for (int k = 0; k < 16; k += 2) {
        const int*      m_base = tx_mat + (2 * k + 1) * 32;
        const int32x4_t m0     = vld1q_s32(m_base + i + 0);
        const int32x4_t m1     = vld1q_s32(m_base + i + 64);

        odd[k + 0] = dot_s32_4x4(odd[k + 0], b[0], b[1], b[2], b[3], m0);
        odd[k + 1] = dot_s32_4x4(odd[k + 1], b[0], b[1], b[2], b[3], m1);
    }
}

static AOM_FORCE_INLINE void dct2_size32_even_core(const int32x4_t a[16], const int32x4_t odd[16], int* dst, int shift,
                                                   int scale, bool do_transpose, int stride, const int* tx_mat) {
    int32x4_t c[8], d[8];
    butterflyN_s32(a, c, d, 16);

    int32x4_t e[4], f[4];
    butterfly8_s32(c, e, f);

    int32x4_t g[2], h[2];
    butterfly4_s32(e, g, h);

    int32x4_t i0 = vaddq_s32(g[0], g[1]);
    int32x4_t j0 = vsubq_s32(g[0], g[1]);

    const int32x4_t v_shift = vdupq_n_s32(-shift);

    int32x4_t even[8];
    // Calculate output 0, 8, 16, 24 use i0, j0 and h[0..1].
    dct_core0_s32(i0, j0, h[0], h[1], shift, &even[0], &even[2], &even[4], &even[6]);

    // Calculate output 4, 12, 20, 28 use f[0..3].
    dct_core1_s32(f[0], f[1], f[2], f[3], v_shift, &even[1], &even[3], &even[5], &even[7]);

    // Calculate output 2, 6, 10, 14, 18, 22, 26, 30 using d[0..7]. Store whenever 4 lines are ready.
    for (int k = 0; k < 8; k++) {
        int32x4_t m_lo, m_hi;
        load_s32_4x2(tx_mat + (4 * k + 2) * 32, 4, &m_lo, &m_hi);

        int32x4_t r1 = vrshlq_s32(odd[2 * k], v_shift);
        int32x4_t r2 = dot_zero_rshl_s32_4x8(d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], m_lo, m_hi, v_shift);
        int32x4_t r3 = vrshlq_s32(odd[2 * k + 1], v_shift);

        maybe_scale_maybe_transpose_store_s32_4x4(dst, stride, even[k], r1, r2, r3, scale, do_transpose);

        dst += do_transpose ? 4 : 4 * stride;
    }
}

static NOINLINE void fwd_txfm_dct2_size32_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    const int* tx_mat = tx_kernel_dct2_size32[FWD_TXFM][0];

    do {
        int32x4_t a[16], odd[16];
        zero_s32_4x16(odd);

        for (int i = 0; i < 16; i += 4) {
            int32x4_t s[8], b[4];
            load_s32_4x4(src + i, 32, &s[0], &s[1], &s[2], &s[3]);
            load_s32_4x4(src + 32 - 4 - i, 32, &s[4], &s[5], &s[6], &s[7]);
            transpose_elems_inplace_s32_4x4(&s[0], &s[1], &s[2], &s[3]);
            transpose_elems_inplace_s32_4x4(&s[4], &s[5], &s[6], &s[7]);

            butterfly8_s32(s, a + i, b);

            // Accumulate what is available into odd results.
            dct2_size32_odd_core(b, odd, i, tx_mat);
        }

        dct2_size32_even_core(a, odd, dst, shift, scale, true, 32, tx_mat);

        src += 4 * 32;
        dst += 4 * 32;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_matmul_size4_row_neon(const int* src, int* dst, int shift, int line,
                                                            const int32_t* tx_mat, bool flip, int scale) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);
    // Read backward for flipped transforms.
    const int m_start  = flip ? 3 * 4 : 0;
    const int m_stride = flip ? -4 : 4;

    int32x4_t m0[4];
    load_s32_4x4(tx_mat + m_start, m_stride, &m0[0], &m0[1], &m0[2], &m0[3]);

    do {
        int32x4_t s0, s1, s2, s3;
        load_s32_4x4(src, 4, &s0, &s1, &s2, &s3);

        int32x4_t r0 = dot_zero_s32_4x4(m0[0], m0[1], m0[2], m0[3], s0);
        int32x4_t r1 = dot_zero_s32_4x4(m0[0], m0[1], m0[2], m0[3], s1);
        int32x4_t r2 = dot_zero_s32_4x4(m0[0], m0[1], m0[2], m0[3], s2);
        int32x4_t r3 = dot_zero_s32_4x4(m0[0], m0[1], m0[2], m0[3], s3);

        rshl_s32_4x4(&r0, &r1, &r2, &r3, v_shift);

        maybe_scale_store_s32_4x4(dst, 4, r0, r1, r2, r3, scale);

        src += 16;
        dst += 16;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_matmul_size8_row_neon(const int* src, int* dst, int shift, int line,
                                                            const int32_t* tx_mat, bool flip, int scale) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);
    // Read backward for flipped transforms.
    const int m_start  = flip ? 7 * 8 : 0;
    const int m_stride = flip ? -8 : 8;

    int32x4_t      m0[8], m4[8];
    const int32_t* m_base = tx_mat + m_start;
    load_s32_4x8(m_base + 0, m_stride, &m0[0], &m0[1], &m0[2], &m0[3], &m0[4], &m0[5], &m0[6], &m0[7]);
    load_s32_4x8(m_base + 4, m_stride, &m4[0], &m4[1], &m4[2], &m4[3], &m4[4], &m4[5], &m4[6], &m4[7]);

    do {
        int32x4_t s[8];
        load_s32_4x4(src + 0, 8, &s[0], &s[1], &s[2], &s[3]);
        load_s32_4x4(src + 4, 8, &s[4], &s[5], &s[6], &s[7]);

        int32x4_t r0 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[0], s[4]);
        int32x4_t r1 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[1], s[5]);
        int32x4_t r2 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[2], s[6]);
        int32x4_t r3 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[3], s[7]);

        rshl_s32_4x4(&r0, &r1, &r2, &r3, v_shift);
        maybe_scale_store_s32_4x4(dst, 8, r0, r1, r2, r3, scale);

        int32x4_t r4 = dot_zero_s32_4x8(m4[0], m4[1], m4[2], m4[3], m4[4], m4[5], m4[6], m4[7], s[0], s[4]);
        int32x4_t r5 = dot_zero_s32_4x8(m4[0], m4[1], m4[2], m4[3], m4[4], m4[5], m4[6], m4[7], s[1], s[5]);
        int32x4_t r6 = dot_zero_s32_4x8(m4[0], m4[1], m4[2], m4[3], m4[4], m4[5], m4[6], m4[7], s[2], s[6]);
        int32x4_t r7 = dot_zero_s32_4x8(m4[0], m4[1], m4[2], m4[3], m4[4], m4[5], m4[6], m4[7], s[3], s[7]);

        rshl_s32_4x4(&r4, &r5, &r6, &r7, v_shift);
        maybe_scale_store_s32_4x4(dst + 4, 8, r4, r5, r6, r7, scale);

        src += 32;
        dst += 32;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_matmul_size16_row_neon(const int* src, int* dst, int shift, int line,
                                                             const int32_t* tx_mat, bool flip, int scale) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);
    // Read backward for flipped transforms.
    const int m_start  = flip ? 15 * 16 : 0;
    const int m_stride = flip ? -16 : 16;

    do {
        int32x4_t s[16];
        load_s32_4x4(src + 0, 16, &s[0], &s[1], &s[2], &s[3]);
        load_s32_4x4(src + 4, 16, &s[4], &s[5], &s[6], &s[7]);
        load_s32_4x4(src + 8, 16, &s[8], &s[9], &s[10], &s[11]);
        load_s32_4x4(src + 12, 16, &s[12], &s[13], &s[14], &s[15]);

        for (int h = 0; h < 16; h += 4) {
            const int32_t* m_base = tx_mat + m_start + h;
            int32x4_t      m0[8];
            load_s32_4x8(m_base, m_stride, &m0[0], &m0[1], &m0[2], &m0[3], &m0[4], &m0[5], &m0[6], &m0[7]);

            int32x4_t r0 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[0], s[4]);
            int32x4_t r1 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[1], s[5]);
            int32x4_t r2 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[2], s[6]);
            int32x4_t r3 = dot_zero_s32_4x8(m0[0], m0[1], m0[2], m0[3], m0[4], m0[5], m0[6], m0[7], s[3], s[7]);

            int32x4_t m8[8];
            load_s32_4x8(
                m_base + 8 * m_stride, m_stride, &m8[0], &m8[1], &m8[2], &m8[3], &m8[4], &m8[5], &m8[6], &m8[7]);

            r0 = dot_s32_4x8(r0, m8[0], m8[1], m8[2], m8[3], m8[4], m8[5], m8[6], m8[7], s[8], s[12]);
            r1 = dot_s32_4x8(r1, m8[0], m8[1], m8[2], m8[3], m8[4], m8[5], m8[6], m8[7], s[9], s[13]);
            r2 = dot_s32_4x8(r2, m8[0], m8[1], m8[2], m8[3], m8[4], m8[5], m8[6], m8[7], s[10], s[14]);
            r3 = dot_s32_4x8(r3, m8[0], m8[1], m8[2], m8[3], m8[4], m8[5], m8[6], m8[7], s[11], s[15]);

            rshl_s32_4x4(&r0, &r1, &r2, &r3, v_shift);
            maybe_scale_store_s32_4x4(dst + h, 16, r0, r1, r2, r3, scale);
        }

        src += 64;
        dst += 64;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_row_neon(const int* src, int* dst, int shift, int line, int tx1d_size,
                                                    int tx_scale, int scale) {
    const int32x4_t v_scale = vdupq_n_s32(tx_scale);
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    do {
        int* src_ptr = (int*)src;
        int* dst_ptr = dst;
        int  w       = tx1d_size;
        do {
            int32x4_t s0, s1, s2, s3;
            load_s32_4x4(src_ptr, tx1d_size, &s0, &s1, &s2, &s3);

            int32x4_t r0 = vrshlq_s32(vmulq_s32(s0, v_scale), v_shift);
            int32x4_t r1 = vrshlq_s32(vmulq_s32(s1, v_scale), v_shift);
            int32x4_t r2 = vrshlq_s32(vmulq_s32(s2, v_scale), v_shift);
            int32x4_t r3 = vrshlq_s32(vmulq_s32(s3, v_scale), v_shift);

            maybe_scale_store_s32_4x4(dst_ptr, tx1d_size, r0, r1, r2, r3, scale);

            src_ptr += 4;
            dst_ptr += 4;
            w -= 4;
        } while (w != 0);

        src += 4 * tx1d_size;
        dst += 4 * tx1d_size;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size4_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    // Scale 128 = 2^7; Combine multiplication and rounded right shift into one shift.
    const int32x4_t v_shift = vdupq_n_s32(7 - shift);

    do {
        int32x4_t s0, s1, s2, s3;
        load_s32_4x4(src, 4, &s0, &s1, &s2, &s3);

        int32x4_t r0 = vrshlq_s32(s0, v_shift);
        int32x4_t r1 = vrshlq_s32(s1, v_shift);
        int32x4_t r2 = vrshlq_s32(s2, v_shift);
        int32x4_t r3 = vrshlq_s32(s3, v_shift);

        maybe_scale_store_s32_4x4(dst, 4, r0, r1, r2, r3, scale);

        src += 16;
        dst += 16;
        line -= 4;
    } while (line != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size8_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    fwd_txfm_idtx_row_neon(src, dst, shift, line, 8, 181, scale);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size16_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    // Scale 256 = 2^8; Combine multiplication and rounded right shift into one shift.
    const int32x4_t v_shift = vdupq_n_s32(8 - shift);

    do {
        int* src_ptr = (int*)src;
        int* dst_ptr = dst;
        for (int w = 0; w < 16; w += 4) {
            int32x4_t s0, s1, s2, s3;
            load_s32_4x4(src_ptr, 16, &s0, &s1, &s2, &s3);

            int32x4_t r0 = vrshlq_s32(s0, v_shift);
            int32x4_t r1 = vrshlq_s32(s1, v_shift);
            int32x4_t r2 = vrshlq_s32(s2, v_shift);
            int32x4_t r3 = vrshlq_s32(s3, v_shift);

            maybe_scale_store_s32_4x4(dst_ptr, 16, r0, r1, r2, r3, scale);

            src_ptr += 4;
            dst_ptr += 4;
        }

        src += 64;
        dst += 64;
        line -= 4;
    } while (line != 0);
}

static NOINLINE void fwd_txfm_idtx_size32_row_neon(const int* src, int* dst, int shift, int line, int scale) {
    fwd_txfm_idtx_row_neon(src, dst, shift, line, 32, 362, scale);
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size4_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                          int stride) {
    int nz = line;
    do {
        int16x4_t s[4];
        load_s16_4x4(src, stride, &s[0], &s[1], &s[2], &s[3]);

        int32x4_t a[2], b[2];
        butterfly4_s16(s, a, b);

        int32x4_t c0 = vaddq_s32(a[0], a[1]);
        int32x4_t d0 = vsubq_s32(a[0], a[1]);

        int32x4_t r0, r1, r2, r3;
        dct_core0_s32(c0, d0, b[0], b[1], shift, &r0, &r1, &r2, &r3);

        store_s32_4x4(dst, line, r0, r1, r2, r3);

        src += 4;
        dst += 4;
        nz -= 4;
    } while (nz != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size8_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                          int stride) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    int j = 0;
    do {
        int16x4_t s[8];
        load_s16_4x8(src, stride, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);

        int32x4_t a[4], b[4];
        butterfly8_s16(s, a, b);

        int32x4_t out[8];
        dct_core1_s32(b[0], b[1], b[2], b[3], v_shift, &out[1], &out[3], &out[5], &out[7]);

        int32x4_t c[2], d[2];
        butterfly4_s32(a, c, d);

        int32x4_t e0 = vaddq_s32(c[0], c[1]);
        int32x4_t f0 = vsubq_s32(c[0], c[1]);

        dct_core0_s32(e0, f0, d[0], d[1], shift, &out[0], &out[2], &out[4], &out[6]);

        store_s32_4x4(dst + 0, line, out[0], out[1], out[2], out[3]);
        store_s32_4x4(dst + 4 * line, line, out[4], out[5], out[6], out[7]);

        src += 4;
        dst += 4;
        j += 4;
    } while (j < line);
}

static AOM_FORCE_INLINE void fwd_txfm_dct2_size16_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                           int stride) {
    const int* tx_mat = tx_kernel_dct2_size16[FWD_TXFM][0];

    int nz = line;
    do {
        int32x4_t a[8], b[8];
        load_head2_tail2_butterfly4_s16(src + 0 * stride, src + 15 * stride, stride, a + 0, b + 0);
        load_head2_tail2_butterfly4_s16(src + 2 * stride, src + 13 * stride, stride, a + 2, b + 2);
        load_head2_tail2_butterfly4_s16(src + 4 * stride, src + 11 * stride, stride, a + 4, b + 4);
        load_head2_tail2_butterfly4_s16(src + 6 * stride, src + 9 * stride, stride, a + 6, b + 6);

        dct2_size16_core(a, b, dst, shift, 0, false, line, tx_mat);

        src += 4;
        dst += 4;
        nz -= 4;
    } while (nz != 0);
}

static NOINLINE void fwd_txfm_dct2_size32_col_neon(const int16_t* src, int* dst, int shift, int line, int stride) {
    const int* tx_mat = tx_kernel_dct2_size32[FWD_TXFM][0];

    int nz = line;
    do {
        int32x4_t a[16], odd[16];
        zero_s32_4x16(odd);

        int i = 0;
        do {
            int16x4_t s[8];
            load_s16_4x4(src + i * stride, stride, &s[0], &s[1], &s[2], &s[3]);
            load_s16_4x4(src + (32 - 4 - i) * stride, stride, &s[4], &s[5], &s[6], &s[7]);

            int32x4_t b[4];
            butterfly8_s16(s, a + i, b);

            // Accumulate what is available into odd results.
            dct2_size32_odd_core(b, odd, i, tx_mat);

            i += 4;
        } while (i != 16);

        dct2_size32_even_core(a, odd, dst, shift, 0, false, line, tx_mat);

        src += 4;
        dst += 4;
        nz -= 4;
    } while (nz != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_matmul_size4_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                            int stride, const int16_t* tx_mat, bool flip) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    // Read backward for flipped transform.
    const int h_start  = flip ? 3 * stride : 0;
    const int h_stride = flip ? -stride : stride;

    int16x8_t mat01, mat23;
    load_s16_8x2(tx_mat, 8, &mat01, &mat23);

    int w = line;
    do {
        int16x4_t s0, s1, s2, s3;
        load_s16_4x4(src + h_start, h_stride, &s0, &s1, &s2, &s3);

        int32x4_t r0 = dot_zero_s16_4x4(s0, s1, s2, s3, vget_low_s16(mat01));
        int32x4_t r1 = dot_zero_s16_4x4(s0, s1, s2, s3, vget_high_s16(mat01));
        int32x4_t r2 = dot_zero_s16_4x4(s0, s1, s2, s3, vget_low_s16(mat23));
        int32x4_t r3 = dot_zero_s16_4x4(s0, s1, s2, s3, vget_high_s16(mat23));

        rshl_s32_4x4(&r0, &r1, &r2, &r3, v_shift);
        store_s32_4x4(dst, line, r0, r1, r2, r3);

        src += 4;
        dst += 4;
        w -= 4;
    } while (w != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_matmul_size8_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                            int stride, const int16_t* tx_mat, bool flip) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    // Read backward for flipped transform.
    const int h_start  = flip ? 7 * stride : 0;
    const int h_stride = flip ? -stride : stride;

    int16x8_t mat[8];
    load_s16_8x8(tx_mat, 8, &mat[0], &mat[1], &mat[2], &mat[3], &mat[4], &mat[5], &mat[6], &mat[7]);

    int w = line;
    do {
        int16x4_t s[8];
        load_s16_4x8(src + h_start, h_stride, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);

        int32x4_t r[8];
        r[0] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[0], v_shift);
        r[1] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[1], v_shift);
        r[2] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[2], v_shift);
        r[3] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[3], v_shift);

        store_s32_4x4(dst, line, r[0], r[1], r[2], r[3]);

        r[4] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[4], v_shift);
        r[5] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[5], v_shift);
        r[6] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[6], v_shift);
        r[7] = dot_zero_rshl_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[7], v_shift);

        store_s32_4x4(dst + 4 * line, line, r[4], r[5], r[6], r[7]);

        src += 4;
        dst += 4;
        w -= 4;
    } while (w != 0);
}

static INLINE void fwd_txfm_matmul_size16_col_neon(const int16_t* src, int* dst, int shift, int line, int stride,
                                                   const int16_t* tx_mat, bool flip) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    // Read backward for flipped transform.
    const int h_start  = flip ? 15 * stride : 0;
    const int h_stride = flip ? -stride : stride;

    int w = line;
    do {
        for (int h = 0; h < 16; h += 4) {
            int16x4_t s[8];
            load_s16_4x8(src + h_start, h_stride, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);

            int16x8_t mat[4];
            load_s16_8x4(tx_mat + h * 16, 16, &mat[0], &mat[1], &mat[2], &mat[3]);

            int32x4_t r[4];
            r[0] = dot_zero_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[0]);
            r[1] = dot_zero_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[1]);
            r[2] = dot_zero_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[2]);
            r[3] = dot_zero_s16_4x8(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat[3]);

            load_s16_4x8(
                src + h_start + 8 * h_stride, h_stride, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);

            int16x8_t mat8[4];
            load_s16_8x4(tx_mat + h * 16 + 8, 16, &mat8[0], &mat8[1], &mat8[2], &mat8[3]);

            r[0] = dot_s16_4x8(r[0], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat8[0]);
            r[1] = dot_s16_4x8(r[1], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat8[1]);
            r[2] = dot_s16_4x8(r[2], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat8[2]);
            r[3] = dot_s16_4x8(r[3], s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], mat8[3]);

            rshl_s32_4x4(&r[0], &r[1], &r[2], &r[3], v_shift);
            store_s32_4x4(dst + h * line, line, r[0], r[1], r[2], r[3]);
        }

        src += 4;
        dst += 4;
        w -= 4;
    } while (w != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_col_neon(const int16_t* src, int* dst, int shift, int line, int stride,
                                                    int tx1d_size, int scale) {
    const int32x4_t v_shift = vdupq_n_s32(-shift);

    int w = line;
    do {
        const int16_t* src_ptr = src;
        int*           dst_ptr = dst;
        int            height  = tx1d_size;
        do {
            int16x4_t s0, s1, s2, s3;
            load_s16_4x4(src_ptr, stride, &s0, &s1, &s2, &s3);

            int32x4_t r0 = vmull_n_s16(s0, scale);
            int32x4_t r1 = vmull_n_s16(s1, scale);
            int32x4_t r2 = vmull_n_s16(s2, scale);
            int32x4_t r3 = vmull_n_s16(s3, scale);

            r0 = vrshlq_s32(r0, v_shift);
            r1 = vrshlq_s32(r1, v_shift);
            r2 = vrshlq_s32(r2, v_shift);
            r3 = vrshlq_s32(r3, v_shift);

            store_s32_4x4(dst_ptr, line, r0, r1, r2, r3);

            src_ptr += 4 * stride;
            dst_ptr += 4 * line;
            height -= 4;
        } while (height != 0);

        src += 4;
        dst += 4;
        w -= 4;
    } while (w != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size4_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                          int stride) {
    (void)shift;
    assert(shift == 1);

    int w = line;
    do {
        int16x4_t s0, s1, s2, s3;
        load_s16_4x4(src, stride, &s0, &s1, &s2, &s3);

        // Scale = 128 = 2^7, shift = 1. Combine and do a left shift of 6.
        int32x4_t r0 = vshll_n_s16(s0, 6);
        int32x4_t r1 = vshll_n_s16(s1, 6);
        int32x4_t r2 = vshll_n_s16(s2, 6);
        int32x4_t r3 = vshll_n_s16(s3, 6);

        store_s32_4x4(dst, line, r0, r1, r2, r3);

        src += 4;
        dst += 4;
        w -= 4;
    } while (w != 0);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size8_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                          int stride) {
    fwd_txfm_idtx_col_neon(src, dst, shift, line, stride, 8, 181);
}

static AOM_FORCE_INLINE void fwd_txfm_idtx_size16_col_neon(const int16_t* src, int* dst, int shift, int line,
                                                           int stride) {
    fwd_txfm_idtx_col_neon(src, dst, shift, line, stride, 16, 256);
}

static NOINLINE void fwd_txfm_idtx_size32_col_neon(const int16_t* src, int* dst, int shift, int line, int stride) {
    fwd_txfm_idtx_col_neon(src, dst, shift, line, stride, 32, 362);
}

#define FWD_MATMUL(name, matrix, size, flip)                                                    \
    static AOM_FORCE_INLINE void fwd_txfm_##name##_size##size##_col_neon(                       \
        const int16_t* src, int* dst, int shift, int line, int stride) {                        \
        fwd_txfm_matmul_size##size##_col_neon(                                                  \
            src, dst, shift, line, stride, tx_kernel_##matrix##_size##size##_col_s16[0], flip); \
    }                                                                                           \
    static AOM_FORCE_INLINE void fwd_txfm_##name##_size##size##_row_neon(                       \
        const int* src, int* dst, int shift, int line, int scale) {                             \
        fwd_txfm_matmul_size##size##_row_neon(                                                  \
            src, dst, shift, line, tx_kernel_##matrix##_size##size##_row_s32[0], flip, scale);  \
    }

FWD_MATMUL(adst, adst, 4, false)
FWD_MATMUL(fdst, fdst, 4, false)
FWD_MATMUL(ddtx, ddtx, 4, false)
FWD_MATMUL(fddt, ddtx, 4, true)
FWD_MATMUL(adst, adst, 8, false)
FWD_MATMUL(fdst, fdst, 8, false)
FWD_MATMUL(ddtx, ddtx, 8, false)
FWD_MATMUL(fddt, ddtx, 8, true)
FWD_MATMUL(adst, adst, 16, false)
FWD_MATMUL(fdst, fdst, 16, false)
FWD_MATMUL(ddtx, ddtx, 16, false)
FWD_MATMUL(fddt, ddtx, 16, true)

#undef FWD_MATMUL

static INLINE void av2_fwd_txfm_downsample_input_neon(const int16_t* resi, int stride, TX_SIZE tx_size,
                                                      int16_t* downsampled) {
    int        width      = tx_size_wide[tx_size];
    int        height     = tx_size_high[tx_size];
    const bool ds_x       = width > 32;
    const bool ds_y       = height > 32;
    const int  dst_stride = ds_x ? 32 : width;

    if (ds_x && ds_y) {
        do {
            const int16_t* src_ptr = resi;
            int16_t*       dst_ptr = downsampled;
            int            w       = width;
            do {
                int16x8_t s0, s1, s2, s3;
                load_s16_8x2(src_ptr + 0, stride, &s0, &s2);
                load_s16_8x2(src_ptr + 8, stride, &s1, &s3);

                int16x8_t d0 = vpaddq_s16(s0, s1);
                int16x8_t d1 = vpaddq_s16(s2, s3);
                d0           = vaddq_s16(d0, d1);

                vst1q_s16(dst_ptr, d0);

                src_ptr += 16;
                dst_ptr += 8;
                w -= 16;
            } while (w != 0);

            resi += 2 * stride;
            downsampled += dst_stride;
            height -= 2;
        } while (height != 0);
    } else if (ds_x) {
        do {
            const int16_t* src_ptr = resi;
            int16_t*       dst_ptr = downsampled;
            int            w       = width;
            do {
                int16x8_t s0, s1, s2, s3;
                load_s16_8x2(src_ptr + 0, stride, &s0, &s2);
                load_s16_8x2(src_ptr + 8, stride, &s1, &s3);

                int16x8_t d0 = vpaddq_s16(s0, s1);
                int16x8_t d1 = vpaddq_s16(s2, s3);

                vst1q_s16(dst_ptr, d0);
                vst1q_s16(dst_ptr + dst_stride, d1);

                src_ptr += 16;
                dst_ptr += 8;
                w -= 16;
            } while (w != 0);

            resi += 2 * stride;
            downsampled += 2 * dst_stride;
            height -= 2;
        } while (height != 0);
    } else {
        if (width == 4) {
            do {
                int16x4_t s0 = vld1_s16(resi);
                int16x4_t s1 = vld1_s16(resi + stride);

                int16x4_t d0 = vadd_s16(s0, s1);

                vst1_s16(downsampled, d0);

                resi += stride * 2;
                downsampled += dst_stride;
                height -= 2;
            } while (height != 0);
        } else if (width == 8) {
            do {
                int16x8_t s0, s1;
                load_s16_8x2(resi, stride, &s0, &s1);

                int16x8_t d0 = vaddq_s16(s0, s1);

                vst1q_s16(downsampled, d0);

                resi += 2 * stride;
                downsampled += dst_stride;
                height -= 2;
            } while (height != 0);
        } else {
            do {
                const int16_t* src_ptr = resi;
                int16_t*       dst_ptr = downsampled;
                int            w       = width;
                do {
                    int16x8_t s0, s1, s2, s3;
                    load_s16_8x2(src_ptr + 0, stride, &s0, &s2);
                    load_s16_8x2(src_ptr + 8, stride, &s1, &s3);

                    int16x8_t d0 = vaddq_s16(s0, s2);
                    int16x8_t d1 = vaddq_s16(s1, s3);

                    vst1q_s16(dst_ptr + 0, d0);
                    vst1q_s16(dst_ptr + 8, d1);

                    src_ptr += 16;
                    dst_ptr += 16;
                    w -= 16;
                } while (w != 0);

                resi += 2 * stride;
                downsampled += dst_stride;
                height -= 2;
            } while (height != 0);
        }
    }
}

// Placeholder for nonexistent implementations.
#define fwd_txfm_adst_size32_col_neon(...)
#define fwd_txfm_fdst_size32_col_neon(...)
#define fwd_txfm_ddtx_size32_col_neon(...)
#define fwd_txfm_fddt_size32_col_neon(...)
#define fwd_txfm_adst_size32_row_neon(...)
#define fwd_txfm_fdst_size32_row_neon(...)
#define fwd_txfm_ddtx_size32_row_neon(...)
#define fwd_txfm_fddt_size32_row_neon(...)

#define FWD_TXFM_2D(width, height, col_size, row_size)                                            \
    static void fwd_txfm_2d_##width##x##height##_neon(                                            \
        const int16_t* resi, int* coeff, int diff_stride, int tx_type_col, int tx_type_row) {     \
        const TX_SIZE tx_size   = TX_##width##X##height;                                          \
        const int     shift_1st = fwd_tx_shift[tx_size][0];                                       \
        const int     shift_2nd = fwd_tx_shift[tx_size][1];                                       \
        const int     scale     = ((tx_size_wide_log2[tx_size] + tx_size_high_log2[tx_size]) & 1) \
            ? (NewSqrt2 - (1 << NewSqrt2Bits)) << (31 - NewSqrt2Bits)                             \
            : 0;                                                                                  \
        int           buf[col_size * row_size];                                                   \
        int16_t       downsampled[col_size * row_size];                                           \
        if (width > 32 || height > 32) {                                                          \
            av2_fwd_txfm_downsample_input_neon(resi, diff_stride, tx_size, downsampled);          \
            resi        = downsampled;                                                            \
            diff_stride = row_size;                                                               \
        }                                                                                         \
        switch (tx_type_col) {                                                                    \
        case DCT2:                                                                                \
            fwd_txfm_dct2_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        case IDT:                                                                                 \
            fwd_txfm_idtx_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        case DST7:                                                                                \
            fwd_txfm_adst_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        case DCT8:                                                                                \
            fwd_txfm_fdst_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        case DDTX:                                                                                \
            fwd_txfm_ddtx_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        case FDDT:                                                                                \
            fwd_txfm_fddt_size##col_size##_col_neon(resi, buf, shift_1st, row_size, diff_stride); \
            break;                                                                                \
        default:                                                                                  \
            assert(0);                                                                            \
            return;                                                                               \
        }                                                                                         \
        switch (tx_type_row) {                                                                    \
        case DCT2:                                                                                \
            fwd_txfm_dct2_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        case IDT:                                                                                 \
            fwd_txfm_idtx_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        case DST7:                                                                                \
            fwd_txfm_adst_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        case DCT8:                                                                                \
            fwd_txfm_fdst_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        case DDTX:                                                                                \
            fwd_txfm_ddtx_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        case FDDT:                                                                                \
            fwd_txfm_fddt_size##row_size##_row_neon(buf, coeff, shift_2nd, col_size, scale);      \
            break;                                                                                \
        default:                                                                                  \
            assert(0);                                                                            \
            return;                                                                               \
        }                                                                                         \
    }

FWD_TXFM_2D(4, 4, 4, 4)
FWD_TXFM_2D(8, 8, 8, 8)
FWD_TXFM_2D(16, 16, 16, 16)
FWD_TXFM_2D(32, 32, 32, 32)
FWD_TXFM_2D(64, 64, 32, 32)
FWD_TXFM_2D(4, 8, 8, 4)
FWD_TXFM_2D(8, 4, 4, 8)
FWD_TXFM_2D(8, 16, 16, 8)
FWD_TXFM_2D(16, 8, 8, 16)
FWD_TXFM_2D(16, 32, 32, 16)
FWD_TXFM_2D(32, 16, 16, 32)
FWD_TXFM_2D(32, 64, 32, 32)
FWD_TXFM_2D(64, 32, 32, 32)
FWD_TXFM_2D(4, 16, 16, 4)
FWD_TXFM_2D(16, 4, 4, 16)
FWD_TXFM_2D(8, 32, 32, 8)
FWD_TXFM_2D(32, 8, 8, 32)
FWD_TXFM_2D(16, 64, 32, 16)
FWD_TXFM_2D(64, 16, 16, 32)
FWD_TXFM_2D(4, 32, 32, 4)
FWD_TXFM_2D(32, 4, 4, 32)
FWD_TXFM_2D(8, 64, 32, 8)
FWD_TXFM_2D(64, 8, 8, 32)
FWD_TXFM_2D(4, 64, 32, 4)
FWD_TXFM_2D(64, 4, 4, 32)

#undef FWD_TXFM_2D
#undef fwd_txfm_adst_size32_col_neon
#undef fwd_txfm_fdst_size32_col_neon
#undef fwd_txfm_ddtx_size32_col_neon
#undef fwd_txfm_fddt_size32_col_neon
#undef fwd_txfm_adst_size32_row_neon
#undef fwd_txfm_fdst_size32_row_neon
#undef fwd_txfm_ddtx_size32_row_neon
#undef fwd_txfm_fddt_size32_row_neon

typedef void (*FwdTxfm2d)(const int16_t* resi, int* coeff, int diff_stride, int tx_type_col, int tx_type_row);

// clang-format off
static const FwdTxfm2d fwd_txfm_2d_funcs[TX_SIZES_ALL] = {
    [TX_4X4]   = fwd_txfm_2d_4x4_neon,
    [TX_8X8]   = fwd_txfm_2d_8x8_neon,
    [TX_16X16] = fwd_txfm_2d_16x16_neon,
    [TX_32X32] = fwd_txfm_2d_32x32_neon,
    [TX_64X64] = fwd_txfm_2d_64x64_neon,
    [TX_4X8]   = fwd_txfm_2d_4x8_neon,
    [TX_8X4]   = fwd_txfm_2d_8x4_neon,
    [TX_8X16]  = fwd_txfm_2d_8x16_neon,
    [TX_16X8]  = fwd_txfm_2d_16x8_neon,
    [TX_16X32] = fwd_txfm_2d_16x32_neon,
    [TX_32X16] = fwd_txfm_2d_32x16_neon,
    [TX_32X64] = fwd_txfm_2d_32x64_neon,
    [TX_64X32] = fwd_txfm_2d_64x32_neon,
    [TX_4X16]  = fwd_txfm_2d_4x16_neon,
    [TX_16X4]  = fwd_txfm_2d_16x4_neon,
    [TX_8X32]  = fwd_txfm_2d_8x32_neon,
    [TX_32X8]  = fwd_txfm_2d_32x8_neon,
    [TX_16X64] = fwd_txfm_2d_16x64_neon,
    [TX_64X16] = fwd_txfm_2d_64x16_neon,
    [TX_4X32]  = fwd_txfm_2d_4x32_neon,
    [TX_32X4]  = fwd_txfm_2d_32x4_neon,
    [TX_8X64]  = fwd_txfm_2d_8x64_neon,
    [TX_64X8]  = fwd_txfm_2d_64x8_neon,
    [TX_4X64]  = fwd_txfm_2d_4x64_neon,
    [TX_64X4]  = fwd_txfm_2d_64x4_neon,
};
// clang-format on

void fwd_txfm_neon(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param) {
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
