/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef neighbor_arrays_h
#define neighbor_arrays_h

#include <string.h>

#include "definitions.h"
#include "object.h"

#ifdef __cplusplus
extern "C" {
#endif
// Neighbor Array Granulairity
#define PU_NEIGHBOR_ARRAY_GRANULARITY 4
#define SAMPLE_NEIGHBOR_ARRAY_GRANULARITY 1

typedef enum NeighborArrayType {
    NEIGHBOR_ARRAY_LEFT    = 0,
    NEIGHBOR_ARRAY_TOP     = 1,
    NEIGHBOR_ARRAY_TOPLEFT = 2,
    NEIGHBOR_ARRAY_INVALID = ~0
} NeighborArrayType;

#define NEIGHBOR_ARRAY_UNIT_LEFT_MASK (1 << NEIGHBOR_ARRAY_LEFT)
#define NEIGHBOR_ARRAY_UNIT_TOP_MASK (1 << NEIGHBOR_ARRAY_TOP)
#define NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK (1 << NEIGHBOR_ARRAY_TOPLEFT)

#define NEIGHBOR_ARRAY_UNIT_FULL_MASK \
    (NEIGHBOR_ARRAY_UNIT_LEFT_MASK | NEIGHBOR_ARRAY_UNIT_TOP_MASK | NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK)
#define NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK (NEIGHBOR_ARRAY_UNIT_LEFT_MASK | NEIGHBOR_ARRAY_UNIT_TOP_MASK)

typedef struct NeighborArrayUnit {
    Dctor    dctor;
    uint8_t* left_array;
    uint8_t* top_array;
    uint8_t* top_left_array;
    uint32_t left_array_size;
    uint32_t top_array_size;
    uint32_t top_left_array_size;
    uint32_t unit_size;
    uint8_t  granularity_log2;
} NeighborArrayUnit;

SvtErrorType svt_aom_neighbor_array_unit_ctor(NeighborArrayUnit* na_unit_ptr, uint32_t max_picture_width,
                                              uint32_t max_picture_height, uint32_t unit_size, uint8_t granularity,
                                              uint8_t type_mask);

void svt_aom_neighbor_array_unit_reset(NeighborArrayUnit* na_unit_ptr);
// Zero-initialise top/left/top-left arrays (context value 0 = no neighbour).
void svt_aom_neighbor_array_unit_reset_zero(NeighborArrayUnit* na_unit_ptr);

static INLINE uint32_t get_neighbor_array_unit_left_index(const NeighborArrayUnit* na_unit_ptr, uint32_t loc_y) {
    return loc_y >> na_unit_ptr->granularity_log2;
}

static INLINE uint32_t get_neighbor_array_unit_top_index(const NeighborArrayUnit* na_unit_ptr, uint32_t loc_x) {
    return loc_x >> na_unit_ptr->granularity_log2;
}

static INLINE uint32_t svt_aom_get_neighbor_array_unit_top_left_index(const NeighborArrayUnit* na_unit_ptr,
                                                                      int32_t loc_x, int32_t loc_y) {
    return na_unit_ptr->left_array_size + (loc_x >> na_unit_ptr->granularity_log2) -
        (loc_y >> na_unit_ptr->granularity_log2);
}

static INLINE uint32_t svt_aom_na_topleft_offset(const NeighborArrayUnit* na, uint32_t x, uint32_t y) {
    return na->left_array_size + x - y;
}

static INLINE uint8_t* svt_aom_na_topleft_ptr(NeighborArrayUnit* na, int32_t x, int32_t y) {
    return na->top_left_array + svt_aom_get_neighbor_array_unit_top_left_index(na, x, y) * na->unit_size;
}

static INLINE uint8_t* svt_aom_na_botleft_ptr(NeighborArrayUnit* na, int32_t x, int32_t y, int32_t h) {
    return svt_aom_na_topleft_ptr(na, x, y + h - 1);
}

static INLINE uint8_t* svt_aom_na_topright_ptr(NeighborArrayUnit* na, int32_t x, int32_t y, int32_t w) {
    return svt_aom_na_topleft_ptr(na, x + w - 1, y);
}

static INLINE uint8_t* svt_aom_na_top_ptr(const NeighborArrayUnit* na, uint32_t loc_x) {
    return na->top_array + get_neighbor_array_unit_top_index(na, loc_x) * na->unit_size;
}

static INLINE uint8_t* svt_aom_na_left_ptr(const NeighborArrayUnit* na, uint32_t loc_y) {
    return na->left_array + get_neighbor_array_unit_left_index(na, loc_y) * na->unit_size;
}

static INLINE uint32_t svt_aom_na_top_index_pu(uint32_t loc_x) {
    return loc_x >> 2;
}

static INLINE uint32_t svt_aom_na_left_index_pu(uint32_t loc_y) {
    return loc_y >> 2;
}

static INLINE uint8_t* svt_aom_na_top_ptr_pu(const NeighborArrayUnit* na, uint32_t loc_x) {
    return na->top_array + svt_aom_na_top_index_pu(loc_x);
}

static INLINE uint8_t* svt_aom_na_left_ptr_pu(const NeighborArrayUnit* na, uint32_t loc_y) {
    return na->left_array + svt_aom_na_left_index_pu(loc_y);
}

static INLINE void svt_aom_update_recon_neighbor_array(NeighborArrayUnit* na_unit_ptr, uint8_t* src_ptr_top,
                                                       uint8_t* src_ptr_left, uint32_t pic_origin_x,
                                                       uint32_t pic_origin_y, uint32_t bw, uint32_t bh) {
    uint8_t* dst_ptr = svt_aom_na_top_ptr(na_unit_ptr, pic_origin_x);
    memcpy(dst_ptr, src_ptr_top, bw);

    dst_ptr = svt_aom_na_left_ptr(na_unit_ptr, pic_origin_y);
    memcpy(dst_ptr, src_ptr_left, bh);

    dst_ptr = svt_aom_na_botleft_ptr(na_unit_ptr, pic_origin_x, pic_origin_y, bh);
    memcpy(dst_ptr, src_ptr_top, bw);

    uint8_t* read_ptr = src_ptr_left;
    dst_ptr           = svt_aom_na_topright_ptr(na_unit_ptr, pic_origin_x, pic_origin_y, bw);
    for (uint32_t idx = 0; idx < bh; ++idx) {
        *dst_ptr-- = *read_ptr++;
    }
}

static INLINE void svt_aom_update_recon_neighbor_array16bit(NeighborArrayUnit* na_unit_ptr, uint16_t* src_ptr_top,
                                                            uint16_t* src_ptr_left, uint32_t pic_origin_x,
                                                            uint32_t pic_origin_y, uint32_t bw, uint32_t bh) {
    uint16_t* dst_ptr = (uint16_t*)svt_aom_na_top_ptr(na_unit_ptr, pic_origin_x);
    memcpy(dst_ptr, src_ptr_top, bw * sizeof(uint16_t));

    dst_ptr = (uint16_t*)svt_aom_na_left_ptr(na_unit_ptr, pic_origin_y);
    memcpy(dst_ptr, src_ptr_left, bh * sizeof(uint16_t));

    dst_ptr = (uint16_t*)svt_aom_na_botleft_ptr(na_unit_ptr, pic_origin_x, pic_origin_y, bh);
    memcpy(dst_ptr, src_ptr_top, bw * sizeof(uint16_t));

    uint16_t* read_ptr = src_ptr_left;
    dst_ptr            = (uint16_t*)svt_aom_na_topright_ptr(na_unit_ptr, pic_origin_x, pic_origin_y, bw);
    for (uint32_t idx = 0; idx < bh; ++idx) {
        *dst_ptr-- = *read_ptr++;
    }
}

static INLINE void svt_aom_copy_neigh_arr(NeighborArrayUnit* na_src, NeighborArrayUnit* na_dst, uint32_t org_x,
                                          uint32_t org_y, uint32_t bw, uint32_t bh, uint8_t mask) {
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    const uint32_t na_unit_size = na_src->unit_size;
#else
    const uint32_t na_unit_size = 1;
#endif

    if (mask & NEIGHBOR_ARRAY_UNIT_TOP_MASK) {
        const uint32_t offset = get_neighbor_array_unit_top_index(na_src, org_x);
        const uint32_t count  = bw >> na_src->granularity_log2;
        memcpy(
            na_dst->top_array + offset * na_unit_size, na_src->top_array + offset * na_unit_size, na_unit_size * count);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_LEFT_MASK) {
        const uint32_t offset = get_neighbor_array_unit_left_index(na_src, org_y);
        const uint32_t count  = bh >> na_src->granularity_log2;
        memcpy(na_dst->left_array + offset * na_unit_size,
               na_src->left_array + offset * na_unit_size,
               na_unit_size * count);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK) {
        const uint32_t offset = svt_aom_get_neighbor_array_unit_top_left_index(na_src, org_x, org_y + (bh - 1));
        const uint32_t count  = ((bw + bh) >> na_src->granularity_log2) - 1;
        memcpy(na_dst->top_left_array + offset * na_unit_size,
               na_src->top_left_array + offset * na_unit_size,
               na_unit_size * count);
    }
}

static INLINE void svt_aom_copy_neigh_arr_pu(NeighborArrayUnit* na_src, NeighborArrayUnit* na_dst, uint32_t org_x,
                                             uint32_t org_y, uint32_t bw, uint32_t bh, uint8_t mask) {
    if (mask & NEIGHBOR_ARRAY_UNIT_TOP_MASK) {
        memcpy(svt_aom_na_top_ptr_pu(na_dst, org_x), svt_aom_na_top_ptr_pu(na_src, org_x), bw >> 2);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_LEFT_MASK) {
        memcpy(svt_aom_na_left_ptr_pu(na_dst, org_y), svt_aom_na_left_ptr_pu(na_src, org_y), bh >> 2);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK) {
        const uint32_t offset = na_src->left_array_size + (org_x >> 2) - ((org_y + (bh - 1)) >> 2);
        memcpy(na_dst->top_left_array + offset, na_src->top_left_array + offset, ((bw + bh) >> 2) - 1);
    }
}

static INLINE void svt_aom_neighbor_array_unit_mode_write(NeighborArrayUnit* na_unit_ptr, uint8_t* value,
                                                          uint32_t org_x, uint32_t org_y, uint32_t bw, uint32_t bh,
                                                          uint8_t mask) {
    const uint32_t na_unit_size = na_unit_ptr->unit_size;

    if (mask & NEIGHBOR_ARRAY_UNIT_TOP_MASK) {
        uint8_t*       dst   = svt_aom_na_top_ptr(na_unit_ptr, org_x);
        const uint32_t count = bw >> na_unit_ptr->granularity_log2;
        for (uint32_t idx = 0; idx < count; ++idx) {
            memcpy(dst, value, na_unit_size);
            dst += na_unit_size;
        }
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_LEFT_MASK) {
        uint8_t*       dst   = svt_aom_na_left_ptr(na_unit_ptr, org_y);
        const uint32_t count = bh >> na_unit_ptr->granularity_log2;
        for (uint32_t idx = 0; idx < count; ++idx) {
            memcpy(dst, value, na_unit_size);
            dst += na_unit_size;
        }
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK) {
        uint8_t* dst = na_unit_ptr->top_left_array +
            svt_aom_get_neighbor_array_unit_top_left_index(na_unit_ptr, org_x, org_y + (bh - 1)) * na_unit_size;
        const uint32_t count = ((bw + bh) >> na_unit_ptr->granularity_log2) - 1;
        for (uint32_t idx = 0; idx < count; ++idx) {
            memcpy(dst, value, na_unit_size);
            dst += na_unit_size;
        }
    }
}

static INLINE void svt_aom_neighbor_array_unit_mode_write_pu(NeighborArrayUnit* na_unit_ptr, uint8_t* value,
                                                             uint32_t org_x, uint32_t org_y, uint32_t bw, uint32_t bh,
                                                             uint8_t mask) {
    const uint8_t v = *value;

    if (mask & NEIGHBOR_ARRAY_UNIT_TOP_MASK) {
        memset(svt_aom_na_top_ptr_pu(na_unit_ptr, org_x), v, bw >> 2);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_LEFT_MASK) {
        memset(svt_aom_na_left_ptr_pu(na_unit_ptr, org_y), v, bh >> 2);
    }
    if (mask & NEIGHBOR_ARRAY_UNIT_TOPLEFT_MASK) {
        const uint32_t offset = na_unit_ptr->left_array_size + (org_x >> 2) - ((org_y + (bh - 1)) >> 2);
        memset(na_unit_ptr->top_left_array + offset, v, ((bw + bh) >> 2) - 1);
    }
}

#ifdef __cplusplus
}
#endif
#endif //neighbor_arrays_h
