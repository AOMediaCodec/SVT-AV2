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

// NEON av2_get_nz_map_contexts(), same output as av2_get_nz_map_contexts_c()
// at every scan position below eob. Contexts are computed in raster order, 16
// positions per vector, over the rectangle that holds scan[0..eob-1] (rounded
// up to whole vectors); the other positions of that rectangle are also written.
#include <arm_neon.h>
#include <string.h>

#include "config/av2_rtcd.h"

#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/txb_common.h"

enum { LUMA_2D, LUMA_HOR, LUMA_VER, CHROMA_2D, CHROMA_1D };

// Per-position parameters, indexed by row + col (2D classes), col (horizontal)
// or row (vertical), saturated at 15: clip of the first neighbors, clip of the
// context and context offset.
static const uint8_t kLuma2dClip[16]   = {5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};
static const uint8_t kLuma2dCtxMax[16] = {8, 6, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};
static const uint8_t kLuma2dOffset[16] = {0, 9, 16, 16, 0, 0, 5, 5, 10, 10, 10, 10, 10, 10, 10, 10};
static const uint8_t kLuma1dClip[16]   = {5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};
static const uint8_t kLuma1dCtxMax[16] = {6, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};
static const uint8_t kLuma1dOffset[16] = {
    LF_SIG_COEF_CONTEXTS_2D, LF_SIG_COEF_CONTEXTS_2D + 7, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15};
static const uint8_t kChromaClip[16] = {5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};

// Lane -> row / col offset inside one vector for widths 4, 8 and 16+.
static const uint8_t kLaneRow[3][16] = {
    {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3},
    {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};
static const uint8_t kLaneCol[3][16] = {
    {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3},
    {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
};

// 16 levels: one row of 16 (lay 2), two rows of 8 (lay 1) or four rows of 4.
static AVM_FORCE_INLINE uint8x16_t load_group(const uint8_t* p, int stride, const int lay) {
    if (lay == 2) {
        return vld1q_u8(p);
    }
    if (lay == 1) {
        return vcombine_u8(vld1_u8(p), vld1_u8(p + stride));
    }
    uint32_t a[4];
    memcpy(&a[0], p, 4);
    memcpy(&a[1], p + stride, 4);
    memcpy(&a[2], p + 2 * stride, 4);
    memcpy(&a[3], p + 3 * stride, 4);
    return vreinterpretq_u8_u32(vld1q_u32(a));
}

static AVM_FORCE_INLINE uint8x16_t min_group(const uint8_t* p, int stride, const int lay, uint8x16_t clip) {
    return vminq_u8(load_group(p, stride, lay), clip);
}

// Contexts of the 16 positions whose levels start at p.
static AVM_FORCE_INLINE uint8x16_t group_ctx(const uint8_t* p, int stride, const int lay, const int cls,
                                             uint8x16_t clip, uint8x16_t ctx_max, uint8x16_t offset) {
    const uint8x16_t three = vdupq_n_u8(3);
    uint8x16_t       sum   = vaddq_u8(min_group(p + 1, stride, lay, clip), min_group(p + stride, stride, lay, clip));
    switch (cls) {
    case LUMA_2D:
        sum = vaddq_u8(sum, min_group(p + stride + 1, stride, lay, clip));
        sum = vaddq_u8(sum, min_group(p + 2, stride, lay, clip));
        sum = vaddq_u8(sum, min_group(p + 2 * stride, stride, lay, clip));
        break;
    case LUMA_HOR:
        sum = vaddq_u8(sum, min_group(p + 2, stride, lay, three));
        sum = vaddq_u8(sum, min_group(p + 3, stride, lay, three));
        sum = vaddq_u8(sum, min_group(p + 4, stride, lay, three));
        break;
    case LUMA_VER:
        sum = vaddq_u8(sum, min_group(p + 2 * stride, stride, lay, three));
        sum = vaddq_u8(sum, min_group(p + 3 * stride, stride, lay, three));
        sum = vaddq_u8(sum, min_group(p + 4 * stride, stride, lay, three));
        break;
    case CHROMA_2D:
        sum = vaddq_u8(sum, min_group(p + stride + 1, stride, lay, clip));
        break;
    default:
        break;
    }
    // min((sum + 1) >> 1, ctx_max) + offset
    return vaddq_u8(vminq_u8(vrhaddq_u8(sum, vdupq_n_u8(0)), ctx_max), offset);
}

// key: 0 row + col, 1 col, 2 row.
static AVM_FORCE_INLINE void nz_map_region(const uint8_t* levels, int bwl, int rows, int cols, const int lay,
                                           const int cls, const int key, uint8x16_t t_clip, uint8x16_t t_ctx_max,
                                           uint8x16_t t_offset, int8_t* coeff_contexts) {
    const int        w        = 1 << bwl;
    const int        stride   = w + TX_PAD_HOR;
    const int        rstep    = lay == 0 ? 4 : lay == 1 ? 2 : 1;
    const uint8x16_t lane_row = vld1q_u8(kLaneRow[lay]);
    const uint8x16_t lane_col = vld1q_u8(kLaneCol[lay]);
    const uint8x16_t max_key  = vdupq_n_u8(15);
    const int        luma     = cls == LUMA_2D || cls == LUMA_HOR || cls == LUMA_VER;

    for (int r = 0; r < rows; r += rstep) {
        const uint8x16_t row = vaddq_u8(lane_row, vdupq_n_u8((uint8_t)r));
        for (int c = 0; c < cols; c += 16) {
            const uint8x16_t col     = vaddq_u8(lane_col, vdupq_n_u8((uint8_t)c));
            const uint8x16_t k       = key == 0 ? vaddq_u8(row, col) : key == 1 ? col : row;
            const uint8x16_t idx     = vminq_u8(k, max_key);
            const uint8x16_t clip    = vqtbl1q_u8(t_clip, idx);
            const uint8x16_t ctx_max = luma ? vqtbl1q_u8(t_ctx_max, idx) : t_ctx_max;
            const uint8x16_t offset  = luma ? vqtbl1q_u8(t_offset, idx) : t_offset;
            const uint8x16_t ctx     = group_ctx(levels + r * stride + c, stride, lay, cls, clip, ctx_max, offset);
            vst1q_s8(coeff_contexts + r * w + c, vreinterpretq_s8_u8(ctx));
        }
    }
}

static AVM_FORCE_INLINE void nz_map_class(const uint8_t* levels, int bwl, int rows, int cols, const int lay,
                                          TX_CLASS tx_class, int plane, int8_t* coeff_contexts) {
    if (plane == 0) {
        if (tx_class == TX_CLASS_2D) {
            nz_map_region(levels,
                          bwl,
                          rows,
                          cols,
                          lay,
                          LUMA_2D,
                          0,
                          vld1q_u8(kLuma2dClip),
                          vld1q_u8(kLuma2dCtxMax),
                          vld1q_u8(kLuma2dOffset),
                          coeff_contexts);
        } else if (tx_class == TX_CLASS_HORIZ) {
            nz_map_region(levels,
                          bwl,
                          rows,
                          cols,
                          lay,
                          LUMA_HOR,
                          1,
                          vld1q_u8(kLuma1dClip),
                          vld1q_u8(kLuma1dCtxMax),
                          vld1q_u8(kLuma1dOffset),
                          coeff_contexts);
        } else {
            nz_map_region(levels,
                          bwl,
                          rows,
                          cols,
                          lay,
                          LUMA_VER,
                          2,
                          vld1q_u8(kLuma1dClip),
                          vld1q_u8(kLuma1dCtxMax),
                          vld1q_u8(kLuma1dOffset),
                          coeff_contexts);
        }
    } else {
        const uint8x16_t clip    = vld1q_u8(kChromaClip);
        const uint8x16_t ctx_max = vdupq_n_u8(3);
        if (tx_class == TX_CLASS_2D) {
            const uint8x16_t offset = vdupq_n_u8(plane == AVM_PLANE_U ? 0 : 4);
            nz_map_region(levels, bwl, rows, cols, lay, CHROMA_2D, 0, clip, ctx_max, offset, coeff_contexts);
        } else {
            const uint8x16_t offset = vdupq_n_u8(LF_SIG_COEF_CONTEXTS_2D_UV);
            nz_map_region(levels,
                          bwl,
                          rows,
                          cols,
                          lay,
                          CHROMA_1D,
                          tx_class == TX_CLASS_HORIZ ? 1 : 2,
                          clip,
                          ctx_max,
                          offset,
                          coeff_contexts);
        }
    }
}

void av2_get_nz_map_contexts_neon(const uint8_t* const levels, const int16_t* const scan, const uint16_t eob,
                                  const TX_SIZE tx_size, const TX_CLASS tx_class, int8_t* const coeff_contexts,
                                  const int plane) {
    if (eob == 0) {
        return;
    }
    const int bwl    = get_txb_bwl(tx_size);
    const int height = get_txb_high(tx_size);
    const int last   = eob - 1;

    if (last > 0) {
        // Bounding rectangle of scan[0..eob-1]. Loads cover whole vectors of
        // scan entries; the extra entries can only enlarge the rectangle.
        const uint16x8_t col_mask = vdupq_n_u16((uint16_t)((1 << bwl) - 1));
        const int16x8_t  row_sh   = vdupq_n_s16((int16_t)-bwl);
        uint16x8_t       max_r    = vdupq_n_u16(0);
        uint16x8_t       max_c    = vdupq_n_u16(0);
        for (int i = 0; i < eob; i += 8) {
            const uint16x8_t pos = vreinterpretq_u16_s16(vld1q_s16(scan + i));
            max_r                = vmaxq_u16(max_r, vshlq_u16(pos, row_sh));
            max_c                = vmaxq_u16(max_c, vandq_u16(pos, col_mask));
        }
        const int max_row = vmaxvq_u16(max_r);
        const int max_col = vmaxvq_u16(max_c);
        if (bwl == 2) {
            const int rows = AVMMIN((max_row & ~3) + 4, height);
            nz_map_class(levels, bwl, rows, 16, 0, tx_class, plane, coeff_contexts);
        } else if (bwl == 3) {
            const int rows = AVMMIN((max_row & ~1) + 2, height);
            nz_map_class(levels, bwl, rows, 16, 1, tx_class, plane, coeff_contexts);
        } else {
            const int cols = (max_col & ~15) + 16;
            nz_map_class(levels, bwl, max_row + 1, cols, 2, tx_class, plane, coeff_contexts);
        }
    }

    // Context of the last position, as get_lower_levels_ctx_eob().
    const int pos = scan[last];
    const int n   = height << bwl;
    if (last == 0) {
        coeff_contexts[pos] = 0;
    } else if (last <= n / 8) {
        coeff_contexts[pos] = 1;
    } else if (last <= n / 4) {
        coeff_contexts[pos] = 2;
    } else {
        coeff_contexts[pos] = 3;
    }
}
