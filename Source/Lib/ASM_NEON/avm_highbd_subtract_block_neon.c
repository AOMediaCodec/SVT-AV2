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

#include "mem_neon.h"
#include <arm_neon.h>
#include <assert.h>

static inline void highbd_subtract_block_4xh_neon(int rows, const uint16_t* src, const uint16_t* pred, int16_t* diff,
                                                  ptrdiff_t src_stride, ptrdiff_t pred_stride, ptrdiff_t diff_stride) {
    do {
        uint16x8_t s0 = load_u16_4x2(src, src_stride);
        uint16x8_t p0 = load_u16_4x2(pred, pred_stride);

        uint16x8_t s1 = load_u16_4x2(src + 2 * src_stride, src_stride);
        uint16x8_t p1 = load_u16_4x2(pred + 2 * pred_stride, pred_stride);

        int16x8_t d0 = vreinterpretq_s16_u16(vsubq_u16(s0, p0));
        int16x8_t d1 = vreinterpretq_s16_u16(vsubq_u16(s1, p1));

        store_s16_4x4(diff, diff_stride, vget_low_s16(d0), vget_high_s16(d0), vget_low_s16(d1), vget_high_s16(d1));

        src += 4 * src_stride;
        pred += 4 * pred_stride;
        diff += 4 * diff_stride;
        rows -= 4;
    } while (rows != 0);
}

static inline void highbd_subtract_block_8xh_neon(int rows, const uint16_t* src, const uint16_t* pred, int16_t* diff,
                                                  ptrdiff_t src_stride, ptrdiff_t pred_stride, ptrdiff_t diff_stride) {
    do {
        uint16x8_t s0 = vld1q_u16(src + 0 * src_stride);
        uint16x8_t s1 = vld1q_u16(src + 1 * src_stride);
        uint16x8_t s2 = vld1q_u16(src + 2 * src_stride);
        uint16x8_t s3 = vld1q_u16(src + 3 * src_stride);

        uint16x8_t p0 = vld1q_u16(pred + 0 * pred_stride);
        uint16x8_t p1 = vld1q_u16(pred + 1 * pred_stride);
        uint16x8_t p2 = vld1q_u16(pred + 2 * pred_stride);
        uint16x8_t p3 = vld1q_u16(pred + 3 * pred_stride);

        int16x8_t d0 = vreinterpretq_s16_u16(vsubq_u16(s0, p0));
        int16x8_t d1 = vreinterpretq_s16_u16(vsubq_u16(s1, p1));
        int16x8_t d2 = vreinterpretq_s16_u16(vsubq_u16(s2, p2));
        int16x8_t d3 = vreinterpretq_s16_u16(vsubq_u16(s3, p3));

        vst1q_s16(diff + 0 * diff_stride, d0);
        vst1q_s16(diff + 1 * diff_stride, d1);
        vst1q_s16(diff + 2 * diff_stride, d2);
        vst1q_s16(diff + 3 * diff_stride, d3);

        src += 4 * src_stride;
        diff += 4 * diff_stride;
        pred += 4 * pred_stride;
        rows -= 4;
    } while (rows != 0);
}

static inline void highbd_subtract_block_16xh_neon(int rows, const uint16_t* src, const uint16_t* pred, int16_t* diff,
                                                   ptrdiff_t src_stride, ptrdiff_t pred_stride, ptrdiff_t diff_stride) {
    do {
        uint16x8_t s0 = vld1q_u16(src + 0);
        uint16x8_t s1 = vld1q_u16(src + 8);
        uint16x8_t s2 = vld1q_u16(src + src_stride);
        uint16x8_t s3 = vld1q_u16(src + src_stride + 8);

        uint16x8_t p0 = vld1q_u16(pred + 0);
        uint16x8_t p1 = vld1q_u16(pred + 8);
        uint16x8_t p2 = vld1q_u16(pred + pred_stride);
        uint16x8_t p3 = vld1q_u16(pred + pred_stride + 8);

        int16x8_t d0 = vreinterpretq_s16_u16(vsubq_u16(s0, p0));
        int16x8_t d1 = vreinterpretq_s16_u16(vsubq_u16(s1, p1));
        int16x8_t d2 = vreinterpretq_s16_u16(vsubq_u16(s2, p2));
        int16x8_t d3 = vreinterpretq_s16_u16(vsubq_u16(s3, p3));

        vst1q_s16(diff + 0, d0);
        vst1q_s16(diff + 8, d1);
        vst1q_s16(diff + diff_stride, d2);
        vst1q_s16(diff + diff_stride + 8, d3);

        src += 2 * src_stride;
        pred += 2 * pred_stride;
        diff += 2 * diff_stride;
        rows -= 2;
    } while (rows != 0);
}

static inline void highbd_subtract_block_32xh_neon(int rows, const uint16_t* src, const uint16_t* pred, int16_t* diff,
                                                   ptrdiff_t src_stride, ptrdiff_t pred_stride, ptrdiff_t diff_stride) {
    do {
        uint16x8_t s0 = vld1q_u16(src + 0);
        uint16x8_t s1 = vld1q_u16(src + 8);
        uint16x8_t s2 = vld1q_u16(src + 16);
        uint16x8_t s3 = vld1q_u16(src + 24);

        uint16x8_t p0 = vld1q_u16(pred + 0);
        uint16x8_t p1 = vld1q_u16(pred + 8);
        uint16x8_t p2 = vld1q_u16(pred + 16);
        uint16x8_t p3 = vld1q_u16(pred + 24);

        int16x8_t d0 = vreinterpretq_s16_u16(vsubq_u16(s0, p0));
        int16x8_t d1 = vreinterpretq_s16_u16(vsubq_u16(s1, p1));
        int16x8_t d2 = vreinterpretq_s16_u16(vsubq_u16(s2, p2));
        int16x8_t d3 = vreinterpretq_s16_u16(vsubq_u16(s3, p3));

        vst1q_s16(diff + 0, d0);
        vst1q_s16(diff + 8, d1);
        vst1q_s16(diff + 16, d2);
        vst1q_s16(diff + 24, d3);

        src += src_stride;
        pred += pred_stride;
        diff += diff_stride;
    } while (--rows != 0);
}

static inline void highbd_subtract_block_wxh_neon(int rows, int cols, const uint16_t* src, const uint16_t* pred,
                                                  int16_t* diff, ptrdiff_t src_stride, ptrdiff_t pred_stride,
                                                  ptrdiff_t diff_stride) {
    do {
        int             i         = cols;
        const uint16_t* curr_src  = src;
        const uint16_t* curr_pred = pred;
        int16_t*        curr_diff = diff;

        do {
            uint16x8_t s0 = vld1q_u16(curr_src + 0);
            uint16x8_t s1 = vld1q_u16(curr_src + 8);
            uint16x8_t s2 = vld1q_u16(curr_src + 16);
            uint16x8_t s3 = vld1q_u16(curr_src + 24);

            uint16x8_t p0 = vld1q_u16(curr_pred + 0);
            uint16x8_t p1 = vld1q_u16(curr_pred + 8);
            uint16x8_t p2 = vld1q_u16(curr_pred + 16);
            uint16x8_t p3 = vld1q_u16(curr_pred + 24);

            int16x8_t d0 = vreinterpretq_s16_u16(vsubq_u16(s0, p0));
            int16x8_t d1 = vreinterpretq_s16_u16(vsubq_u16(s1, p1));
            int16x8_t d2 = vreinterpretq_s16_u16(vsubq_u16(s2, p2));
            int16x8_t d3 = vreinterpretq_s16_u16(vsubq_u16(s3, p3));

            vst1q_s16(curr_diff + 0, d0);
            vst1q_s16(curr_diff + 8, d1);
            vst1q_s16(curr_diff + 16, d2);
            vst1q_s16(curr_diff + 24, d3);

            curr_src += 32;
            curr_pred += 32;
            curr_diff += 32;
            i -= 32;
        } while (i != 0);

        src += src_stride;
        pred += pred_stride;
        diff += diff_stride;
    } while (--rows != 0);
}

void avm_highbd_subtract_block_neon(int rows, int cols, int16_t* diff, ptrdiff_t diff_stride, const uint16_t* src,
                                    ptrdiff_t src_stride, const uint16_t* pred, ptrdiff_t pred_stride, int bd) {
    (void)bd;

    assert(rows % 4 == 0);
    if (cols == 4) {
        highbd_subtract_block_4xh_neon(rows, src, pred, diff, src_stride, pred_stride, diff_stride);
    } else if (cols == 8) {
        highbd_subtract_block_8xh_neon(rows, src, pred, diff, src_stride, pred_stride, diff_stride);
    } else if (cols == 16) {
        highbd_subtract_block_16xh_neon(rows, src, pred, diff, src_stride, pred_stride, diff_stride);
    } else if (cols == 32) {
        highbd_subtract_block_32xh_neon(rows, src, pred, diff, src_stride, pred_stride, diff_stride);
    } else {
        highbd_subtract_block_wxh_neon(rows, cols, src, pred, diff, src_stride, pred_stride, diff_stride);
    }
}
