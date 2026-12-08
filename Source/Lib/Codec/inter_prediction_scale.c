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

// 8-bit prediction from a reference of another size than the frame (reference picture resampling). AVM predicts 8-bit
// content at 16 bits: these are av2_highbd_convolve_2d_scale_c() and av2_ext_highbd_warp_affine_scaled_c() on 8-bit
// samples, with the same arithmetic at bd = 8, so they give the same samples.

#include <assert.h>

#include "common_dsp_rtcd.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/convolve2.h"
#include "avm_compat/av2/common/warp_motion2.h"

// av2_highbd_convolve_2d_scale_c() at bd = 8. filter_x / filter_y are the kernels of the filters (taps_x / taps_y
// coefficients per phase, av2_get_interp_filter_subpel_kernel()).
void svt_av2_convolve_2d_scale_lbd_c(const uint8_t* src, int src_stride, uint8_t* dst, int dst_stride, int w, int h,
                                     const int16_t* filter_x, int taps_x, const int16_t* filter_y, int taps_y,
                                     const int subpel_x_qn, const int x_step_qn, const int subpel_y_qn,
                                     const int y_step_qn, ConvolveParams* conv_params) {
    const int      bd = 8;
    int16_t        im_block[(2 * MAX_SB_SIZE + MAX_FILTER_TAP) * MAX_SB_SIZE];
    int            im_h             = (((h - 1) * y_step_qn + subpel_y_qn) >> SCALE_SUBPEL_BITS) + taps_y;
    int            im_stride        = w;
    const int      fo_vert          = taps_y / 2 - 1;
    const int      fo_horiz         = taps_x / 2 - 1;
    CONV_BUF_TYPE* dst16            = conv_params->dst;
    const int      dst16_stride     = conv_params->dst_stride;
    const int      bits             = FILTER_BITS * 2 - conv_params->round_0 - conv_params->round_1;
    const int      use_wtd_comp_avg = is_uneven_wtd_comp_avg(conv_params);
    assert(bits >= 0);
    // horizontal filter
    const uint8_t* src_horiz = src - fo_vert * src_stride;
    for (int y = 0; y < im_h; ++y) {
        int x_qn = subpel_x_qn;
        for (int x = 0; x < w; ++x, x_qn += x_step_qn) {
            const uint8_t* const src_x        = &src_horiz[(x_qn >> SCALE_SUBPEL_BITS)];
            const int            x_filter_idx = (x_qn & SCALE_SUBPEL_MASK) >> SCALE_EXTRA_BITS;
            assert(x_filter_idx < SUBPEL_SHIFTS);
            const int16_t* x_filter = filter_x + taps_x * x_filter_idx;
            int32_t        sum      = (1 << (bd + FILTER_BITS - 1));
            for (int k = 0; k < taps_x; ++k) {
                sum += x_filter[k] * src_x[k - fo_horiz];
            }
            assert(0 <= sum && sum < (1 << (bd + FILTER_BITS + 1)));
            im_block[y * im_stride + x] = (int16_t)ROUND_POWER_OF_TWO(sum, conv_params->round_0);
        }
        src_horiz += src_stride;
    }

    // vertical filter
    int16_t*  src_vert    = im_block + fo_vert * im_stride;
    const int offset_bits = bd + 2 * FILTER_BITS - conv_params->round_0;
    for (int x = 0; x < w; ++x) {
        int y_qn = subpel_y_qn;
        for (int y = 0; y < h; ++y, y_qn += y_step_qn) {
            const int16_t* src_y        = &src_vert[(y_qn >> SCALE_SUBPEL_BITS) * im_stride];
            const int      y_filter_idx = (y_qn & SCALE_SUBPEL_MASK) >> SCALE_EXTRA_BITS;
            assert(y_filter_idx < SUBPEL_SHIFTS);
            const int16_t* y_filter = filter_y + taps_y * y_filter_idx;
            int32_t        sum      = 1 << offset_bits;
            for (int k = 0; k < taps_y; ++k) {
                sum += y_filter[k] * src_y[(k - fo_vert) * im_stride];
            }
            assert(0 <= sum && sum < (1 << (offset_bits + 2)));
            CONV_BUF_TYPE res = ROUND_POWER_OF_TWO(sum, conv_params->round_1);
            if (conv_params->is_compound) {
                if (conv_params->do_average) {
                    int32_t tmp = dst16[y * dst16_stride + x];
                    if (use_wtd_comp_avg) {
                        tmp = tmp * conv_params->fwd_offset + res * conv_params->bck_offset;
                        tmp = tmp >> DIST_PRECISION_BITS;
                    } else {
                        tmp += res;
                        tmp = tmp >> 1;
                    }
                    /* Subtract round offset and convolve round */
                    tmp = tmp -
                        ((1 << (offset_bits - conv_params->round_1)) + (1 << (offset_bits - conv_params->round_1 - 1)));
                    dst[y * dst_stride + x] = clip_pixel(ROUND_POWER_OF_TWO(tmp, bits));
                } else {
                    dst16[y * dst16_stride + x] = res;
                }
            } else {
                /* Subtract round offset and convolve round */
                int32_t tmp = res -
                    ((1 << (offset_bits - conv_params->round_1)) + (1 << (offset_bits - conv_params->round_1 - 1)));
                dst[y * dst_stride + x] = clip_pixel(ROUND_POWER_OF_TWO(tmp, bits));
            }
        }
        src_vert++;
    }
}

// av2_ext_highbd_warp_affine_scaled_c() at bd = 8
void svt_av2_ext_warp_affine_scaled_lbd_c(const int32_t* mat, const uint8_t* ref, int width, int height, int stride,
                                          uint8_t* pred, int p_col, int p_row, int p_width, int p_height, int p_stride,
                                          int subsampling_x, int subsampling_y, ConvolveParams* conv_params,
                                          const struct scale_factors* sf, int use_warp_bd_box, PadBlock* warp_bd_box) {
    const int bd = 8;
    int32_t   im_block[(2 * 4 + EXT_WARP_TAPS) * 4];
    const int reduce_bits_horiz = conv_params->round_0;
    const int reduce_bits_vert  = conv_params->is_compound ? conv_params->round_1 : 2 * FILTER_BITS - reduce_bits_horiz;
    const int max_bits_horiz    = bd + FILTER_BITS + 1 - reduce_bits_horiz;
    const int offset_bits_horiz = bd + FILTER_BITS - 1;
    const int offset_bits_vert  = bd + 2 * FILTER_BITS - reduce_bits_horiz;
    const int round_bits        = 2 * FILTER_BITS - conv_params->round_0 - conv_params->round_1;
    const int offset_bits       = bd + 2 * FILTER_BITS - conv_params->round_0;
    const int use_wtd_comp_avg  = is_uneven_wtd_comp_avg(conv_params);
    (void)max_bits_horiz;
    assert(IMPLIES(conv_params->is_compound, conv_params->dst != NULL));

    const int taps      = EXT_WARP_TAPS;
    const int taps_half = taps >> 1;
    const int fo_vert   = taps_half - 1;
    const int fo_horiz  = taps_half - 1;

    int left_limit             = 0;
    int right_limit            = width - 1;
    int top_limit              = 0;
    int bottom_limit           = height - 1;
    int warp_bd_box_mem_stride = MAX_WARP_BD_SIZE;
    int box_idx, x_loc, y_loc;
    assert(use_warp_bd_box);

    for (int i = p_row; i < p_row + p_height; i += 4) {
        for (int j = p_col; j < p_col + p_width; j += 4) {
            if (use_warp_bd_box) {
                x_loc        = j - p_col;
                y_loc        = i - p_row;
                box_idx      = (x_loc >> 3) + (y_loc >> 3) * warp_bd_box_mem_stride;
                left_limit   = warp_bd_box[box_idx].x0;
                right_limit  = warp_bd_box[box_idx].x1 - 1;
                top_limit    = warp_bd_box[box_idx].y0;
                bottom_limit = warp_bd_box[box_idx].y1 - 1;
            }
            // The center of this 4x4 block, projected to luma coordinates (if in a subsampled chroma plane), the affine
            // transformation, then back to the original coordinates
            const int32_t src_x = (j + 2) << subsampling_x;
            const int32_t src_y = (i + 2) << subsampling_y;
            const int64_t dst_x = (int64_t)mat[2] * src_x + (int64_t)mat[3] * src_y + (int64_t)mat[0];
            const int64_t dst_y = (int64_t)mat[4] * src_x + (int64_t)mat[5] * src_y + (int64_t)mat[1];

            // Top left location in ref frame of a 4x4 block (dst_x and dst_y are at the center of the block)
            const int64_t x4_org = (dst_x >> subsampling_x) - 2 * (1 << WARPEDMODEL_PREC_BITS);
            const int64_t y4_org = (dst_y >> subsampling_y) - 2 * (1 << WARPEDMODEL_PREC_BITS);

            const int64_t x4 = sf->scale_value_warp_x(x4_org, sf); // 16 bit sub-pel precision
            const int64_t y4 = sf->scale_value_warp_y(y4_org, sf); // 16 bit sub-pel precision

            const int32_t x_step_qn = sf->x_step_q4 << (WARPEDMODEL_PREC_BITS - SCALE_SUBPEL_BITS);
            const int32_t y_step_qn = sf->y_step_q4 << (WARPEDMODEL_PREC_BITS - SCALE_SUBPEL_BITS);

            const int32_t iy4         = (int32_t)(y4 >> WARPEDMODEL_PREC_BITS);
            int32_t       subpel_y_qn = y4 & ((1 << WARPEDMODEL_PREC_BITS) - 1);

            // Horizontal Filter
            int im_h      = (((4 - 1) * y_step_qn + subpel_y_qn) >> WARPEDMODEL_PREC_BITS) + taps;
            int im_stride = 4;
            int init_y    = iy4 - fo_vert;

            for (int y = 0; y < im_h; ++y) {
                const int y_pos = init_y + y;
                const int iy    = clamp(y_pos, top_limit, bottom_limit);
                int64_t   x_qn  = x4;
                for (int x = 0; x < 4; ++x, x_qn += x_step_qn) {
                    // Extract the filter parameters
                    int32_t   sx4    = x_qn & ((1 << WARPEDMODEL_PREC_BITS) - 1);
                    const int offs_x = ROUND_POWER_OF_TWO(sx4, EXT_WARP_ROUND_BITS);
                    assert(offs_x >= 0 && offs_x <= EXT_WARP_PHASES);
                    const int16_t* coeffs_x = av2_ext_warped_filter[offs_x];

                    // position in the unit of integer pixel
                    int ix = (int32_t)(x_qn >> WARPEDMODEL_PREC_BITS);

                    int32_t sum = 1 << offset_bits_horiz;
                    for (int m = 0; m < taps; ++m) {
                        const int sample_x = clamp(ix - fo_horiz + m, left_limit, right_limit);
                        sum += ref[iy * stride + sample_x] * coeffs_x[m];
                    }
                    sum = ROUND_POWER_OF_TWO(sum, reduce_bits_horiz);
                    assert(0 <= sum && sum < (1 << max_bits_horiz));
                    im_block[y * im_stride + x] = sum;
                }
            }

            // Vertical filter
            int32_t* src_vert = im_block + fo_vert * im_stride;

            for (int x = 0; x < AVMMIN(4, p_col + p_width - j); ++x) {
                int64_t y_qn = subpel_y_qn;
                for (int y = 0; y < AVMMIN(4, p_row + p_height - i); ++y, y_qn += y_step_qn) {
                    // Extract the filter parameters
                    int32_t   sy4    = y_qn & ((1 << WARPEDMODEL_PREC_BITS) - 1);
                    const int offs_y = ROUND_POWER_OF_TWO(sy4, EXT_WARP_ROUND_BITS);
                    assert(offs_y >= 0 && offs_y <= EXT_WARP_PHASES);
                    const int16_t* coeffs_y = av2_ext_warped_filter[offs_y];

                    const int32_t* src_vert_y = &src_vert[(y_qn >> WARPEDMODEL_PREC_BITS) * im_stride];

                    int32_t sum = 1 << offset_bits_vert;
                    for (int m = 0; m < taps; ++m) {
                        sum += src_vert_y[(m - fo_vert) * im_stride] * coeffs_y[m];
                    }

                    if (conv_params->is_compound) {
                        CONV_BUF_TYPE* p =
                            &conv_params->dst[(i - p_row + y) * conv_params->dst_stride + (j - p_col + x)];
                        sum = ROUND_POWER_OF_TWO(sum, reduce_bits_vert);
                        if (conv_params->do_average) {
                            uint8_t* dst8  = &pred[(i - p_row + y) * p_stride + (j - p_col + x)];
                            int32_t  tmp32 = *p;
                            if (use_wtd_comp_avg) {
                                tmp32 = tmp32 * conv_params->fwd_offset + sum * conv_params->bck_offset;
                                tmp32 = tmp32 >> DIST_PRECISION_BITS;
                            } else {
                                tmp32 += sum;
                                tmp32 = tmp32 >> 1;
                            }
                            tmp32 = tmp32 - (1 << (offset_bits - conv_params->round_1)) -
                                (1 << (offset_bits - conv_params->round_1 - 1));
                            *dst8 = clip_pixel(ROUND_POWER_OF_TWO(tmp32, round_bits));
                        } else {
                            *p = sum;
                        }
                    } else {
                        uint8_t* p = &pred[(i - p_row + y) * p_stride + (j - p_col + x)];
                        sum        = ROUND_POWER_OF_TWO(sum, reduce_bits_vert);
                        assert(0 <= sum && sum < (1 << (bd + 2)));
                        *p = clip_pixel(sum - (1 << (bd - 1)) - (1 << bd));
                    }
                }
                src_vert++;
            }
        }
    }
}
