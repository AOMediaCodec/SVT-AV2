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

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "config/av2_rtcd.h"

#include "hash.h"
#include "hash_motion.h"
#include "svt_malloc.h"

#define kSrcBits 16
#define kBlockSizeBits 3
#define kMaxAddr (1 << (kSrcBits + kBlockSizeBits))

static void get_pixels_in_1D_short_array_by_block_2x2(const uint16_t* y_src, int stride, uint16_t* p_pixels_in1D) {
    const uint16_t* p_pel = y_src;
    int             index = 0;
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            p_pixels_in1D[index++] = p_pel[j];
        }
        p_pel += stride;
    }
}

// The 8-bit twin of the function above: the 8-bit samples widened into the 16-bit array that is hashed
static void get_pixels_in_1D_short_array_by_block_2x2_lbd(const uint8_t* y_src, int stride, uint16_t* p_pixels_in1D) {
    const uint8_t* p_pel = y_src;
    int            index = 0;
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            p_pixels_in1D[index++] = p_pel[j];
        }
        p_pel += stride;
    }
}

static int is_block16_2x2_row_same_value(const uint16_t* p) {
    if (p[0] != p[1] || p[2] != p[3]) {
        return 0;
    }
    return 1;
}

static int is_block16_2x2_col_same_value(const uint16_t* p) {
    if ((p[0] != p[2]) || (p[1] != p[3])) {
        return 0;
    }
    return 1;
}

// the hash value (hash_value1 consists two parts, the first 3 bits relate to
// the block size and the remaining 16 bits are the crc values. This function
// is used to get the first 3 bits.
static int hash_block_size_to_index(int block_size) {
    switch (block_size) {
    case 4:
        return 0;
    case 8:
        return 1;
    case 16:
        return 2;
    case 32:
        return 3;
    case 64:
        return 4;
    case 128:
        return 5;
    case 256:
        return 6;
    default:
        return -1;
    }
}

void av2_hash_table_init(IntraBCHashInfo* intrabc_hash_info) {
    if (!intrabc_hash_info->g_crc_initialized) {
        av2_crc32c_calculator_init(&intrabc_hash_info->crc32c);
        intrabc_hash_info->g_crc_initialized = 1;
    }
    memset(&intrabc_hash_info->intrabc_hash_table, 0, sizeof(intrabc_hash_info->intrabc_hash_table));
}

void av2_hash_table_clear_all(hash_table* p_hash_table) {
    if (p_hash_table->bucket_count == NULL) {
        return;
    }
    memset(p_hash_table->bucket_count, 0, sizeof(*p_hash_table->bucket_count) * kMaxAddr);
    p_hash_table->num_entries = 0;
}

void av2_hash_table_destroy(hash_table* p_hash_table) {
    SVT_FREE_ARRAY(p_hash_table->bucket_start);
    SVT_FREE_ARRAY(p_hash_table->bucket_count);
    SVT_FREE_ARRAY(p_hash_table->fill_cursor);
    SVT_FREE_ARRAY(p_hash_table->entries);
    p_hash_table->num_entries      = 0;
    p_hash_table->entries_capacity = 0;
}

void av2_hash_table_create(hash_table* p_hash_table) {
    if (p_hash_table->bucket_count != NULL) {
        av2_hash_table_clear_all(p_hash_table);
        return;
    }
    SVT_MALLOC_ARRAY_NO_CHECK(p_hash_table->bucket_start, kMaxAddr);
    SVT_CALLOC_ARRAY_NO_CHECK(p_hash_table->bucket_count, kMaxAddr);
    SVT_MALLOC_ARRAY_NO_CHECK(p_hash_table->fill_cursor, 1 << kSrcBits);
    p_hash_table->entries          = NULL;
    p_hash_table->num_entries      = 0;
    p_hash_table->entries_capacity = 0;
}

int32_t av2_hash_table_count(const hash_table* p_hash_table, uint32_t hash_value) {
    if (p_hash_table->bucket_count == NULL) {
        return 0;
    }
    return (int32_t)p_hash_table->bucket_count[hash_value];
}

const block_hash* av2_hash_get_first(const hash_table* p_hash_table, uint32_t hash_value) {
    assert(av2_hash_table_count(p_hash_table, hash_value) > 0);
    return &p_hash_table->entries[p_hash_table->bucket_start[hash_value]];
}

void av2_generate_block_2x2_hash_value(IntraBCHashInfo* intrabc_hash_info, const uint16_t* y_buffer, int y_stride,
                                       int y_crop_width, int y_crop_height, uint32_t* pic_block_hash[2],
                                       int8_t* pic_block_same_info[3]) {
    const int       width  = 2;
    const int       height = 2;
    const int       x_end  = y_crop_width - width + 1;
    const int       y_end  = y_crop_height - height + 1;
    CRC32C*         crc32c = &intrabc_hash_info->crc32c;

    const int length = width * 2;
    uint16_t  p[4];
    int       pos = 0;
    for (int y_pos = 0; y_pos < y_end; y_pos++) {
        for (int x_pos = 0; x_pos < x_end; x_pos++) {
            get_pixels_in_1D_short_array_by_block_2x2(y_buffer + y_pos * y_stride + x_pos, y_stride, p);
            pic_block_same_info[0][pos] = is_block16_2x2_row_same_value(p);
            pic_block_same_info[1][pos] = is_block16_2x2_col_same_value(p);

            pic_block_hash[0][pos] = av2_get_crc32c_value(crc32c, (uint8_t*)p, length * sizeof(p[0]));
            pic_block_hash[1][pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)p, length * sizeof(p[0]));
            pos++;
        }
        pos += width - 1;
    }
}

// The 8-bit twin of the function above: the same hash values from the 8-bit picture
void av2_generate_block_2x2_hash_value_lbd(IntraBCHashInfo* intrabc_hash_info, const uint8_t* y_buffer, int y_stride,
                                           int y_crop_width, int y_crop_height, uint32_t* pic_block_hash[2],
                                           int8_t* pic_block_same_info[3]) {
    const int width  = 2;
    const int height = 2;
    const int x_end  = y_crop_width - width + 1;
    const int y_end  = y_crop_height - height + 1;
    CRC32C*   crc32c = &intrabc_hash_info->crc32c;

    const int length = width * 2;
    uint16_t  p[4];
    int       pos = 0;
    for (int y_pos = 0; y_pos < y_end; y_pos++) {
        for (int x_pos = 0; x_pos < x_end; x_pos++) {
            get_pixels_in_1D_short_array_by_block_2x2_lbd(y_buffer + y_pos * y_stride + x_pos, y_stride, p);
            pic_block_same_info[0][pos] = is_block16_2x2_row_same_value(p);
            pic_block_same_info[1][pos] = is_block16_2x2_col_same_value(p);

            pic_block_hash[0][pos] = av2_get_crc32c_value(crc32c, (uint8_t*)p, length * sizeof(p[0]));
            pic_block_hash[1][pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)p, length * sizeof(p[0]));
            pos++;
        }
        pos += width - 1;
    }
}

void av2_generate_block_hash_value(IntraBCHashInfo* intrabc_hash_info, int y_crop_width, int y_crop_height,
                                   int block_size, uint32_t* src_pic_block_hash[2], uint32_t* dst_pic_block_hash[2],
                                   int8_t* src_pic_block_same_info[3], int8_t* dst_pic_block_same_info[3]) {
    CRC32C* crc32c = &intrabc_hash_info->crc32c;

    const int pic_width = y_crop_width;
    const int x_end     = y_crop_width - block_size + 1;
    const int y_end     = y_crop_height - block_size + 1;

    const int src_size  = block_size >> 1;
    const int quad_size = block_size >> 2;

    uint32_t  p[4];
    const int length = sizeof(p);

    int pos = 0;
    for (int y_pos = 0; y_pos < y_end; y_pos++) {
        for (int x_pos = 0; x_pos < x_end; x_pos++) {
            p[0]                       = src_pic_block_hash[0][pos];
            p[1]                       = src_pic_block_hash[0][pos + src_size];
            p[2]                       = src_pic_block_hash[0][pos + src_size * pic_width];
            p[3]                       = src_pic_block_hash[0][pos + src_size * pic_width + src_size];
            dst_pic_block_hash[0][pos] = av2_get_crc32c_value(crc32c, (uint8_t*)p, length);

            p[0]                       = src_pic_block_hash[1][pos];
            p[1]                       = src_pic_block_hash[1][pos + src_size];
            p[2]                       = src_pic_block_hash[1][pos + src_size * pic_width];
            p[3]                       = src_pic_block_hash[1][pos + src_size * pic_width + src_size];
            dst_pic_block_hash[1][pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)p, length);

            dst_pic_block_same_info[0][pos] = src_pic_block_same_info[0][pos] &&
                src_pic_block_same_info[0][pos + quad_size] && src_pic_block_same_info[0][pos + src_size] &&
                src_pic_block_same_info[0][pos + src_size * pic_width] &&
                src_pic_block_same_info[0][pos + src_size * pic_width + quad_size] &&
                src_pic_block_same_info[0][pos + src_size * pic_width + src_size];

            dst_pic_block_same_info[1][pos] = src_pic_block_same_info[1][pos] &&
                src_pic_block_same_info[1][pos + src_size] && src_pic_block_same_info[1][pos + quad_size * pic_width] &&
                src_pic_block_same_info[1][pos + quad_size * pic_width + src_size] &&
                src_pic_block_same_info[1][pos + src_size * pic_width] &&
                src_pic_block_same_info[1][pos + src_size * pic_width + src_size];
            pos++;
        }
        pos += block_size - 1;
    }

    if (block_size >= 4) {
        const int size_minus_1 = block_size - 1;
        pos                    = 0;
        for (int y_pos = 0; y_pos < y_end; y_pos++) {
            for (int x_pos = 0; x_pos < x_end; x_pos++) {
                dst_pic_block_same_info[2][pos] = (!dst_pic_block_same_info[0][pos] &&
                                                   !dst_pic_block_same_info[1][pos]) ||
                    (((x_pos & size_minus_1) == 0) && ((y_pos & size_minus_1) == 0));
                pos++;
            }
            pos += block_size - 1;
        }
    }
}

// Counts (!fill) or writes (fill) the entries of one block size, both passes in the same block order.
static void explore_blocks(hash_table* p_hash_table, const uint32_t* const pic_hash[2], const int8_t* pic_is_same,
                           int pic_width, int x_end, int y_end, int add_value, bool fill) {
    const uint32_t  crc_mask = (1 << kSrcBits) - 1;
    uint32_t*       count    = p_hash_table->bucket_count;
    const uint32_t* start    = p_hash_table->bucket_start;
    uint32_t*       cursor   = p_hash_table->fill_cursor;
    block_hash*     entries  = p_hash_table->entries;

    for (int x_pos = 0; x_pos < x_end; x_pos++) {
        for (int y_pos = 0; y_pos < y_end; y_pos++) {
            const int pos = y_pos * pic_width + x_pos;
            // valid data
            if (pic_is_same[pos]) {
                const uint32_t bucket      = pic_hash[0][pos] & crc_mask;
                const uint32_t hash_value1 = bucket + add_value;
                if (!fill) {
                    count[hash_value1]++;
                } else {
                    block_hash* e  = &entries[start[hash_value1] + cursor[bucket]++];
                    e->x           = x_pos;
                    e->y           = y_pos;
                    e->hash_value2 = pic_hash[1][pos];
                }
            }
        }
    }
}

void av2_add_to_hash_map_by_row_with_precal_data(hash_table* p_hash_table, uint32_t* pic_hash[2], int8_t* pic_is_same,
                                                 int pic_width, int pic_height, int block_size) {
    const int x_end = pic_width - block_size + 1;
    const int y_end = pic_height - block_size + 1;

    const uint32_t* const src_hash[2] = {pic_hash[0], pic_hash[1]};

    int add_value = hash_block_size_to_index(block_size);
    assert(add_value >= 0);
    add_value <<= kSrcBits;

    explore_blocks(p_hash_table, src_hash, pic_is_same, pic_width, x_end, y_end, add_value, false);

    uint32_t total = p_hash_table->num_entries;
    for (int b = 0; b < (1 << kSrcBits); b++) {
        p_hash_table->bucket_start[add_value + b] = total;
        total += p_hash_table->bucket_count[add_value + b];
    }
    if (total > p_hash_table->entries_capacity) {
        SVT_REALLOC_ARRAY_NO_CHECK(p_hash_table->entries, total);
        if (p_hash_table->entries == NULL) {
            // The failed realloc freed all entries.
            memset(p_hash_table->bucket_count, 0, sizeof(*p_hash_table->bucket_count) * kMaxAddr);
            p_hash_table->num_entries      = 0;
            p_hash_table->entries_capacity = 0;
            return;
        }
        p_hash_table->entries_capacity = total;
    }
    p_hash_table->num_entries = total;

    memset(p_hash_table->fill_cursor, 0, sizeof(*p_hash_table->fill_cursor) << kSrcBits);
    explore_blocks(p_hash_table, src_hash, pic_is_same, pic_width, x_end, y_end, add_value, true);
}

int av2_hash_is_horizontal_perfect(const uint16_t* y_buffer, int y_stride, int block_size, int x_start, int y_start) {
    const int       stride = y_stride;
    const uint16_t* p      = y_buffer + y_start * stride + x_start;

    for (int i = 0; i < block_size; i++) {
        for (int j = 1; j < block_size; j++) {
            if (p[j] != p[0]) {
                return 0;
            }
        }
        p += stride;
    }

    return 1;
}

int av2_hash_is_vertical_perfect(const uint16_t* y_buffer, int y_stride, int block_size, int x_start, int y_start) {
    const int       stride = y_stride;
    const uint16_t* p      = y_buffer + y_start * stride + x_start;

    for (int i = 0; i < block_size; i++) {
        for (int j = 1; j < block_size; j++) {
            if (p[j * stride + i] != p[i]) {
                return 0;
            }
        }
    }
    return 1;
}

void av2_get_block_hash_value(IntraBCHashInfo* intrabc_hash_info, const uint16_t* y_src, int stride, int block_size,
                              uint32_t* hash_value1, uint32_t* hash_value2) {
    int add_value = hash_block_size_to_index(block_size);
    assert(add_value >= 0);
    add_value <<= kSrcBits;
    const int crc_mask = (1 << kSrcBits) - 1;

    CRC32C*         crc32c = &intrabc_hash_info->crc32c;
    uint32_t**      buf_1  = intrabc_hash_info->hash_value_buffer[0];
    uint32_t**      buf_2  = intrabc_hash_info->hash_value_buffer[1];

    // 2x2 subblock hash values in current CU
    int      sub_block_in_width = (block_size >> 1);
    uint16_t pixel_to_hash[4];
    for (int y_pos = 0; y_pos < block_size; y_pos += 2) {
        for (int x_pos = 0; x_pos < block_size; x_pos += 2) {
            int pos = (y_pos >> 1) * sub_block_in_width + (x_pos >> 1);
            get_pixels_in_1D_short_array_by_block_2x2(y_src + y_pos * stride + x_pos, stride, pixel_to_hash);
            assert(pos < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
            buf_1[0][pos] = av2_get_crc32c_value(crc32c, (uint8_t*)pixel_to_hash, sizeof(pixel_to_hash));
            buf_2[0][pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)pixel_to_hash, sizeof(pixel_to_hash));
        }
    }

    int src_sub_block_in_width = sub_block_in_width;
    sub_block_in_width >>= 1;

    int src_idx = 1;
    int dst_idx = 0;

    // 4x4 subblock hash values to current block hash values
    uint32_t to_hash[4];
    for (int sub_width = 4; sub_width <= block_size; sub_width *= 2) {
        src_idx = 1 - src_idx;
        dst_idx = 1 - dst_idx;

        int dst_pos = 0;
        for (int y_pos = 0; y_pos < sub_block_in_width; y_pos++) {
            for (int x_pos = 0; x_pos < sub_block_in_width; x_pos++) {
                int srcPos = (y_pos << 1) * src_sub_block_in_width + (x_pos << 1);

                assert(srcPos + 1 < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                assert(srcPos + src_sub_block_in_width + 1 < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                assert(dst_pos < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                to_hash[0] = buf_1[src_idx][srcPos];
                to_hash[1] = buf_1[src_idx][srcPos + 1];
                to_hash[2] = buf_1[src_idx][srcPos + src_sub_block_in_width];
                to_hash[3] = buf_1[src_idx][srcPos + src_sub_block_in_width + 1];

                buf_1[dst_idx][dst_pos] = av2_get_crc32c_value(crc32c, (uint8_t*)to_hash, sizeof(to_hash));

                to_hash[0]              = buf_2[src_idx][srcPos];
                to_hash[1]              = buf_2[src_idx][srcPos + 1];
                to_hash[2]              = buf_2[src_idx][srcPos + src_sub_block_in_width];
                to_hash[3]              = buf_2[src_idx][srcPos + src_sub_block_in_width + 1];
                buf_2[dst_idx][dst_pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)to_hash, sizeof(to_hash));
                dst_pos++;
            }
        }

        src_sub_block_in_width = sub_block_in_width;
        sub_block_in_width >>= 1;
    }

    *hash_value1 = (buf_1[dst_idx][0] & crc_mask) + add_value;
    *hash_value2 = buf_2[dst_idx][0];
}

// The 8-bit twin of the function above: the same hash values from the 8-bit block
void av2_get_block_hash_value_lbd(IntraBCHashInfo* intrabc_hash_info, const uint8_t* y_src, int stride, int block_size,
                                  uint32_t* hash_value1, uint32_t* hash_value2) {
    int add_value = hash_block_size_to_index(block_size);
    assert(add_value >= 0);
    add_value <<= kSrcBits;
    const int crc_mask = (1 << kSrcBits) - 1;

    CRC32C*    crc32c = &intrabc_hash_info->crc32c;
    uint32_t** buf_1  = intrabc_hash_info->hash_value_buffer[0];
    uint32_t** buf_2  = intrabc_hash_info->hash_value_buffer[1];

    // 2x2 subblock hash values in current CU
    int      sub_block_in_width = (block_size >> 1);
    uint16_t pixel_to_hash[4];
    for (int y_pos = 0; y_pos < block_size; y_pos += 2) {
        for (int x_pos = 0; x_pos < block_size; x_pos += 2) {
            int pos = (y_pos >> 1) * sub_block_in_width + (x_pos >> 1);
            get_pixels_in_1D_short_array_by_block_2x2_lbd(y_src + y_pos * stride + x_pos, stride, pixel_to_hash);
            assert(pos < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
            buf_1[0][pos] = av2_get_crc32c_value(crc32c, (uint8_t*)pixel_to_hash, sizeof(pixel_to_hash));
            buf_2[0][pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)pixel_to_hash, sizeof(pixel_to_hash));
        }
    }

    int src_sub_block_in_width = sub_block_in_width;
    sub_block_in_width >>= 1;

    int src_idx = 1;
    int dst_idx = 0;

    // 4x4 subblock hash values to current block hash values
    uint32_t to_hash[4];
    for (int sub_width = 4; sub_width <= block_size; sub_width *= 2) {
        src_idx = 1 - src_idx;
        dst_idx = 1 - dst_idx;

        int dst_pos = 0;
        for (int y_pos = 0; y_pos < sub_block_in_width; y_pos++) {
            for (int x_pos = 0; x_pos < sub_block_in_width; x_pos++) {
                int srcPos = (y_pos << 1) * src_sub_block_in_width + (x_pos << 1);

                assert(srcPos + 1 < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                assert(srcPos + src_sub_block_in_width + 1 < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                assert(dst_pos < AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
                to_hash[0] = buf_1[src_idx][srcPos];
                to_hash[1] = buf_1[src_idx][srcPos + 1];
                to_hash[2] = buf_1[src_idx][srcPos + src_sub_block_in_width];
                to_hash[3] = buf_1[src_idx][srcPos + src_sub_block_in_width + 1];

                buf_1[dst_idx][dst_pos] = av2_get_crc32c_value(crc32c, (uint8_t*)to_hash, sizeof(to_hash));

                to_hash[0]              = buf_2[src_idx][srcPos];
                to_hash[1]              = buf_2[src_idx][srcPos + 1];
                to_hash[2]              = buf_2[src_idx][srcPos + src_sub_block_in_width];
                to_hash[3]              = buf_2[src_idx][srcPos + src_sub_block_in_width + 1];
                buf_2[dst_idx][dst_pos] = av2_get_crc32c_rev_value(crc32c, (uint8_t*)to_hash, sizeof(to_hash));
                dst_pos++;
            }
        }

        src_sub_block_in_width = sub_block_in_width;
        sub_block_in_width >>= 1;
    }

    *hash_value1 = (buf_1[dst_idx][0] & crc_mask) + add_value;
    *hash_value2 = buf_2[dst_idx][0];
}
