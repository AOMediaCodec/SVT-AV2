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
#include <string.h>
#include "enc_intra_prediction.h"
#include "md_process.h"
#include "common_dsp_rtcd.h"
#include "transforms.h"
#include "recon_intra.h"
#include "common_utils.h"
#include "avm_compat/av2/encoder/block.h"
#include "enc_inter_prediction.h"

static int get_filt_type(const MacroBlockD* xd, int plane) {
    int ab_sm, le_sm;

    if (plane == 0) {
        const MbModeInfo* ab = xd->above_mbmi;
        const MbModeInfo* le = xd->left_mbmi;
        ab_sm                = ab ? svt_aom_is_smooth(&ab->block_mi, plane) : 0;
        le_sm                = le ? svt_aom_is_smooth(&le->block_mi, plane) : 0;
    } else {
        const MbModeInfo* ab = xd->chroma_above_mbmi;
        const MbModeInfo* le = xd->chroma_left_mbmi;
        ab_sm                = ab ? svt_aom_is_smooth(&ab->block_mi, plane) : 0;
        le_sm                = le ? svt_aom_is_smooth(&le->block_mi, plane) : 0;
    }

    return (ab_sm || le_sm) ? 1 : 0;
}

////////////#####################...........Recurssive intra prediction ending...........#####################////////////

static void build_intra_predictors(const MacroBlockD* xd, uint8_t* top_neigh_array, uint8_t* left_neigh_array,
                                   // const uint8_t *ref,    int32_t ref_stride,
                                   uint8_t* dst, int32_t dst_stride, PredictionMode mode, int32_t angle_delta,
                                   TxSize tx_size, int32_t disable_edge_filter, int32_t n_top_px, int32_t n_topright_px,
                                   int32_t n_left_px, int32_t n_bottomleft_px, int32_t plane) {
    int32_t i;

    int32_t        ref_stride = 1;
    const uint8_t* above_ref  = top_neigh_array; //CHKN ref - ref_stride;
    const uint8_t* left_ref   = left_neigh_array; //CHKN ref - 1;
    DECLARE_ALIGNED(32, uint8_t, left_data[MAX_TX_SIZE * 2 + 48]);
    DECLARE_ALIGNED(32, uint8_t, above_data[MAX_TX_SIZE * 2 + 48]);
    memset(left_data, 0x80, sizeof(left_data));
    memset(above_data, 0x80, sizeof(above_data));
    uint8_t* const above_row = above_data + 32;
    uint8_t* const left_col  = left_data + 32;

    const int32_t txwpx           = SV1_tx_size_wide[tx_size];
    const int32_t txhpx           = SV1_tx_size_high[tx_size];
    int32_t       need_left       = extend_modes[mode] & NEED_LEFT;
    int32_t       need_above      = extend_modes[mode] & NEED_ABOVE;
    int32_t       need_above_left = extend_modes[mode] & NEED_ABOVELEFT;
    int32_t       p_angle         = 0;
    const int32_t is_dr_mode      = av1_is_directional_mode(mode);

    if (is_dr_mode) {
        p_angle = SV1_mode_to_angle_map[mode] + angle_delta * ANGLE_STEP;
        if (p_angle <= 90) {
            need_above = 1, need_left = 0, need_above_left = 1;
        } else if (p_angle < 180) {
            need_above = 1, need_left = 1, need_above_left = 1;
        } else {
            need_above = 0, need_left = 1, need_above_left = 1;
        }
    }

    assert(n_top_px >= 0);
    assert(n_topright_px >= 0);
    assert(n_left_px >= 0);
    assert(n_bottomleft_px >= 0);

    if ((!need_above && n_left_px == 0) || (!need_left && n_top_px == 0)) {
        int32_t val;
        if (need_left) {
            val = (n_top_px > 0) ? above_ref[0] : 129;
        } else {
            val = (n_left_px > 0) ? left_ref[0] : 127;
        }
        for (i = 0; i < txhpx; ++i) {
            memset(dst, val, txwpx);
            dst += dst_stride;
        }
        return;
    }

    // NEED_LEFT
    if (need_left) {
        int32_t need_bottom = !!(extend_modes[mode] & NEED_BOTTOMLEFT);
        if (is_dr_mode) {
            need_bottom = p_angle > 180;
        }
        const int32_t num_left_pixels_needed = txhpx + (need_bottom ? txwpx : 0);
        i                                    = 0;
        if (n_left_px > 0) {
            for (; i < n_left_px; i++) {
                left_col[i] = left_ref[i * ref_stride];
            }
            if (need_bottom && n_bottomleft_px > 0) {
                assert(i == txhpx);
                for (; i < txhpx + n_bottomleft_px; i++) {
                    left_col[i] = left_ref[i * ref_stride];
                }
            }
            if (i < num_left_pixels_needed) {
                memset(&left_col[i], left_col[i - 1], num_left_pixels_needed - i);
            }
        } else {
            if (n_top_px > 0) {
                memset(left_col, above_ref[0], num_left_pixels_needed);
            } else {
                memset(left_col, 129, num_left_pixels_needed);
            }
        }
    }

    // NEED_ABOVE
    if (need_above) {
        int32_t need_right = !!(extend_modes[mode] & NEED_ABOVERIGHT);
        if (is_dr_mode) {
            need_right = p_angle < 90;
        }
        const int32_t num_top_pixels_needed = txwpx + (need_right ? txhpx : 0);
        if (n_top_px > 0) {
            svt_memcpy(above_row, above_ref, n_top_px);
            i = n_top_px;
            if (need_right && n_topright_px > 0) {
                assert(n_top_px == txwpx);
                svt_memcpy(above_row + txwpx, above_ref + txwpx, n_topright_px);
                i += n_topright_px;
            }
            if (i < num_top_pixels_needed) {
                memset(&above_row[i], above_row[i - 1], num_top_pixels_needed - i);
            }
        } else {
            if (n_left_px > 0) {
                memset(above_row, left_ref[0], num_top_pixels_needed);
            } else {
                memset(above_row, 127, num_top_pixels_needed);
            }
        }
    }

    if (need_above_left) {
        if (n_top_px > 0 && n_left_px > 0) {
            above_row[-1] = above_ref[-1];
        } else if (n_top_px > 0) {
            above_row[-1] = above_ref[0];
        } else if (n_left_px > 0) {
            above_row[-1] = left_ref[0];
        } else {
            above_row[-1] = 128;
        }
        left_col[-1] = above_row[-1];
    }

    if (is_dr_mode) {
        int32_t upsample_above = 0;
        int32_t upsample_left  = 0;
        if (!disable_edge_filter) {
            const int32_t need_right  = p_angle < 90;
            const int32_t need_bottom = p_angle > 180;
            const int32_t filt_type   = get_filt_type(xd, plane);

            if (p_angle != 90 && p_angle != 180) {
                const int32_t ab_le = need_above_left ? 1 : 0;
                if (need_above && need_left && (txwpx + txhpx >= 24)) {
                    filter_intra_edge_corner(above_row, left_col);
                }
                if (need_above && n_top_px > 0) {
                    const int32_t strength = svt_aom_intra_edge_filter_strength(txwpx, txhpx, p_angle - 90, filt_type);
                    const int32_t n_px     = n_top_px + ab_le + (need_right ? txhpx : 0);
                    svt_av2_filter_intra_edge(above_row - ab_le, n_px, strength);
                }
                if (need_left && n_left_px > 0) {
                    const int32_t strength = svt_aom_intra_edge_filter_strength(txhpx, txwpx, p_angle - 180, filt_type);
                    const int32_t n_px     = n_left_px + ab_le + (need_bottom ? txwpx : 0);
                    svt_av2_filter_intra_edge(left_col - ab_le, n_px, strength);
                }
            }
            upsample_above = svt_aom_use_intra_edge_upsample(txwpx, txhpx, p_angle - 90, filt_type);
            if (need_above && upsample_above) {
                const int32_t n_px = txwpx + (need_right ? txhpx : 0);
                svt_av2_upsample_intra_edge(above_row, n_px);
            }
            upsample_left = svt_aom_use_intra_edge_upsample(txhpx, txwpx, p_angle - 180, filt_type);
            if (need_left && upsample_left) {
                const int32_t n_px = txhpx + (need_bottom ? txwpx : 0);
                svt_av2_upsample_intra_edge(left_col, n_px);
            }
        }
        svt_aom_dr_predictor(dst, dst_stride, tx_size, above_row, left_col, upsample_above, upsample_left, p_angle);
        return;
    }

    // predict
    if (mode == SV1_DC_PRED) {
        svt_aom_dc_pred[n_left_px > 0][n_top_px > 0][tx_size](dst, dst_stride, above_row, left_col);
    } else {
        svt_aom_eb_pred[mode][tx_size](dst, dst_stride, above_row, left_col);
    }
}
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
static void build_intra_predictors_high(const MacroBlockD* xd,
                                        uint16_t*          top_neigh_array, // int8_t
                                        uint16_t*          left_neigh_array, // int8_t
                                        //const uint8_t *ref8, int32_t ref_stride,
                                        uint16_t* dst, //uint8_t *dst8
                                        int32_t dst_stride, PredictionMode mode, int32_t angle_delta, TxSize tx_size,
                                        int32_t disable_edge_filter, int32_t n_top_px, int32_t n_topright_px,
                                        int32_t n_left_px, int32_t n_bottomleft_px, int32_t plane, int32_t bd) {
    (void)xd;
    int32_t i;
    //uint16_t *dst = CONVERT_TO_SHORTPTR(dst8);
    //uint16_t *ref = CONVERT_TO_SHORTPTR(ref8);

    DECLARE_ALIGNED(16, uint16_t, left_data[MAX_TX_SIZE * 2 + 32]);
    DECLARE_ALIGNED(16, uint16_t, above_data[MAX_TX_SIZE * 2 + 32]);
    memset(left_data, 0x80, sizeof(left_data));
    memset(above_data, 0x80, sizeof(above_data));
    uint16_t* const above_row       = above_data + 16;
    uint16_t* const left_col        = left_data + 16;
    const int32_t   txwpx           = SV1_tx_size_wide[tx_size];
    const int32_t   txhpx           = SV1_tx_size_high[tx_size];
    int32_t         need_left       = extend_modes[mode] & NEED_LEFT;
    int32_t         need_above      = extend_modes[mode] & NEED_ABOVE;
    int32_t         need_above_left = extend_modes[mode] & NEED_ABOVELEFT;

    int32_t         ref_stride = 1;
    const uint16_t* above_ref  = top_neigh_array;
    const uint16_t* left_ref   = left_neigh_array;
    //const uint16_t *above_ref = ref - ref_stride;
    //const uint16_t *left_ref = ref - 1;
    int32_t       p_angle    = 0;
    const int32_t is_dr_mode = av1_is_directional_mode(mode);
    int32_t       base       = 128 << (bd - 8);

    // The default values if ref pixels are not available:
    // base-1 base-1 base-1 .. base-1 base-1 base-1 base-1 base-1 base-1
    // base+1   A      b  ..     Y      Z
    // base+1   C      D  ..     W      X
    // base+1   E      F  ..     U      V
    // base+1   G      H  ..     S      T      T      T      T      T

    if (is_dr_mode) {
        p_angle = SV1_mode_to_angle_map[mode] + angle_delta * ANGLE_STEP;
        if (p_angle <= 90) {
            need_above = 1, need_left = 0, need_above_left = 1;
        } else if (p_angle < 180) {
            need_above = 1, need_left = 1, need_above_left = 1;
        } else {
            need_above = 0, need_left = 1, need_above_left = 1;
        }
    }

    assert(n_top_px >= 0);
    assert(n_topright_px >= 0);
    assert(n_left_px >= 0);
    assert(n_bottomleft_px >= 0);

    if ((!need_above && n_left_px == 0) || (!need_left && n_top_px == 0)) {
        int32_t val;
        if (need_left) {
            val = (n_top_px > 0) ? above_ref[0] : base + 1;
        } else {
            val = (n_left_px > 0) ? left_ref[0] : base - 1;
        }
        for (i = 0; i < txhpx; ++i) {
            svt_aom_memset16(dst, val, txwpx);
            dst += dst_stride;
        }
        return;
    }

    // NEED_LEFT
    if (need_left) {
        int32_t need_bottom = !!(extend_modes[mode] & NEED_BOTTOMLEFT);
        if (is_dr_mode) {
            need_bottom = p_angle > 180;
        }
        const int32_t num_left_pixels_needed = txhpx + (need_bottom ? txwpx : 0);
        i                                    = 0;
        if (n_left_px > 0) {
            for (; i < n_left_px; i++) {
                left_col[i] = left_ref[i * ref_stride];
            }
            if (need_bottom && n_bottomleft_px > 0) {
                assert(i == txhpx);
                for (; i < txhpx + n_bottomleft_px; i++) {
                    left_col[i] = left_ref[i * ref_stride];
                }
            }
            if (i < num_left_pixels_needed) {
                svt_aom_memset16(&left_col[i], left_col[i - 1], num_left_pixels_needed - i);
            }
        } else {
            if (n_top_px > 0) {
                svt_aom_memset16(left_col, above_ref[0], num_left_pixels_needed);
            } else {
                svt_aom_memset16(left_col, base + 1, num_left_pixels_needed);
            }
        }
    }

    // NEED_ABOVE
    if (need_above) {
        int32_t need_right = !!(extend_modes[mode] & NEED_ABOVERIGHT);
        if (is_dr_mode) {
            need_right = p_angle < 90;
        }
        const int32_t num_top_pixels_needed = txwpx + (need_right ? txhpx : 0);
        if (n_top_px > 0) {
            svt_memcpy(above_row, above_ref, n_top_px * sizeof(above_ref[0]));
            i = n_top_px;
            if (need_right && n_topright_px > 0) {
                assert(n_top_px == txwpx);
                svt_memcpy(above_row + txwpx, above_ref + txwpx, n_topright_px * sizeof(above_ref[0]));
                i += n_topright_px;
            }
            if (i < num_top_pixels_needed) {
                svt_aom_memset16(&above_row[i], above_row[i - 1], num_top_pixels_needed - i);
            }
        } else {
            if (n_left_px > 0) {
                svt_aom_memset16(above_row, left_ref[0], num_top_pixels_needed);
            } else {
                svt_aom_memset16(above_row, base - 1, num_top_pixels_needed);
            }
        }
    }

    if (need_above_left) {
        if (n_top_px > 0 && n_left_px > 0) {
            above_row[-1] = above_ref[-1];
        } else if (n_top_px > 0) {
            above_row[-1] = above_ref[0];
        } else if (n_left_px > 0) {
            above_row[-1] = left_ref[0];
        } else {
            above_row[-1] = (uint16_t)base;
        }
        left_col[-1] = above_row[-1];
    }
    if (is_dr_mode) {
        int32_t upsample_above = 0;
        int32_t upsample_left  = 0;
        if (!disable_edge_filter) {
            const int32_t need_right  = p_angle < 90;
            const int32_t need_bottom = p_angle > 180;
            //const int32_t filt_type = get_filt_type(xd, plane);
            const int32_t filt_type = get_filt_type(xd, plane);
            if (p_angle != 90 && p_angle != 180) {
                const int32_t ab_le = need_above_left ? 1 : 0;
                if (need_above && need_left && (txwpx + txhpx >= 24)) {
                    filter_intra_edge_corner_high(above_row, left_col);
                }
                if (need_above && n_top_px > 0) {
                    const int32_t strength = svt_aom_intra_edge_filter_strength(txwpx, txhpx, p_angle - 90, filt_type);
                    const int32_t n_px     = n_top_px + ab_le + (need_right ? txhpx : 0);
                    svt_av2_filter_intra_edge_high(above_row - ab_le, n_px, strength);
                }
                if (need_left && n_left_px > 0) {
                    const int32_t strength = svt_aom_intra_edge_filter_strength(txhpx, txwpx, p_angle - 180, filt_type);
                    const int32_t n_px     = n_left_px + ab_le + (need_bottom ? txwpx : 0);

                    svt_av2_filter_intra_edge_high(left_col - ab_le, n_px, strength);
                }
            }
            upsample_above = svt_aom_use_intra_edge_upsample(txwpx, txhpx, p_angle - 90, filt_type);
            if (need_above && upsample_above) {
                const int32_t n_px = txwpx + (need_right ? txhpx : 0);
                //av1_upsample_intra_edge_high(above_row, n_px, bd);// AMIR : to be replaced by optimized code
                svt_av2_upsample_intra_edge_high_c(above_row, n_px, bd);
            }
            upsample_left = svt_aom_use_intra_edge_upsample(txhpx, txwpx, p_angle - 180, filt_type);
            if (need_left && upsample_left) {
                const int32_t n_px = txhpx + (need_bottom ? txwpx : 0);
                //av1_upsample_intra_edge_high(left_col, n_px, bd);// AMIR: to be replaced by optimized code
                svt_av2_upsample_intra_edge_high_c(left_col, n_px, bd);
            }
        }
        svt_aom_highbd_dr_predictor(
            dst, dst_stride, tx_size, above_row, left_col, upsample_above, upsample_left, p_angle, bd);
        return;
    }

    // predict
    if (mode == SV1_DC_PRED) {
        svt_aom_dc_pred_high[n_left_px > 0][n_top_px > 0][tx_size](dst, dst_stride, above_row, left_col, bd);
    } else {
        svt_aom_pred_high[mode][tx_size](dst, dst_stride, above_row, left_col, bd);
    }
}
#endif

// bsize is luma bsize.
// tx_size should be the proper size for the plane (chroma size for UV plane, luma size for Y plane).
void svt_aom_predict_intra_block(MacroBlockD* xd, BlockSize bsize, TxSize tx_size, PredictionMode mode,
                                 int32_t angle_delta, uint8_t* top_neigh_array, uint8_t* left_neigh_array,
                                 PictureBufferDesc* recon_buffer, int32_t col_off, int32_t row_off, int32_t plane,
                                 Part shape, uint32_t dst_offset_x, uint32_t dst_offset_y, SeqHeader* seq_header_ptr,
                                 SvtBitDepth bit_depth) {
    const int       ss_x        = plane ? 1 : 0;
    const int       ss_y        = plane ? 1 : 0;
    const BlockSize plane_bsize = SV1_get_plane_block_size(bsize, ss_x, ss_y);
    const int       wpx         = SV1_block_size_wide[plane_bsize];
    const int       hpx         = SV1_block_size_high[plane_bsize];

    const int is_16bit = (bit_depth == SVT_EIGHT_BIT) ? 0 : 1;

    assert(plane >= PLANE_Y && plane < MAX_PLANES);
    uint8_t* dst = recon_buffer->buffer[plane] +
        ((dst_offset_x + (dst_offset_y)*recon_buffer->stride[plane]) << is_16bit);
    int32_t dst_stride = recon_buffer->stride[plane];

    const int32_t txwpx = SV1_tx_size_wide[tx_size];
    const int32_t txhpx = SV1_tx_size_high[tx_size];
    const int32_t x     = col_off << MI_SIZE_LOG2;
    const int32_t y     = row_off << MI_SIZE_LOG2;
    const int32_t txw           = svt_tx_size_wide_unit[tx_size];
    const int32_t txh           = svt_tx_size_high_unit[tx_size];
    const int32_t have_top      = row_off || (ss_y ? xd->chroma_up_available : xd->up_available);
    const int32_t have_left     = col_off || (ss_x ? xd->chroma_left_available : xd->left_available);
    const int32_t mi_row        = -xd->mb_to_top_edge >> (3 + MI_SIZE_LOG2);
    const int32_t mi_col        = -xd->mb_to_left_edge >> (3 + MI_SIZE_LOG2);
    const int32_t xr_chr_offset = 0;
    const int32_t yd_chr_offset = 0;

    // Distance between the right edge of this prediction block to
    // the frame right edge
    const int32_t xr = (xd->mb_to_right_edge >> (3 + ss_x)) + (wpx - x - txwpx) - xr_chr_offset;
    // Distance between the bottom edge of this prediction block to
    // the frame bottom edge
    const int32_t yd               = (xd->mb_to_bottom_edge >> (3 + ss_y)) + (hpx - y - txhpx) - yd_chr_offset;
    const int32_t right_available  = mi_col + ((col_off + txw) << ss_x) < xd->tile.mi_col_end;
    const int32_t bottom_available = (yd > 0) && (mi_row + ((row_off + txh) << ss_y) < xd->tile.mi_row_end);

    const PartitionType partition = from_shape_to_part[shape];

    // force 4x4 chroma component block size.
    bsize = svt_aom_scale_chroma_bsize(bsize, ss_x, ss_y);

    const int32_t have_top_right   = svt_aom_intra_has_top_right(seq_header_ptr->sb_size,
                                                               bsize,
                                                               mi_row,
                                                               mi_col,
                                                               have_top,
                                                               right_available,
                                                               partition,
                                                               tx_size,
                                                               row_off,
                                                               col_off,
                                                               ss_x,
                                                               ss_y);
    const int32_t have_bottom_left = svt_aom_intra_has_bottom_left(seq_header_ptr->sb_size,
                                                                   bsize,
                                                                   mi_row,
                                                                   mi_col,
                                                                   bottom_available,
                                                                   have_left,
                                                                   partition,
                                                                   tx_size,
                                                                   row_off,
                                                                   col_off,
                                                                   ss_x,
                                                                   ss_y);

    const int32_t disable_edge_filter = !(seq_header_ptr->enable_intra_edge_filter);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (is_16bit) {
        build_intra_predictors_high(xd,
                                    (uint16_t*)top_neigh_array,
                                    (uint16_t*)left_neigh_array,
                                    (uint16_t*)dst,
                                    dst_stride,
                                    mode,
                                    angle_delta,
                                    tx_size,
                                    disable_edge_filter,
                                    have_top ? AOMMIN(txwpx, xr + txwpx) : 0,
                                    have_top_right ? AOMMIN(txwpx, xr) : 0,
                                    have_left ? AOMMIN(txhpx, yd + txhpx) : 0,
                                    have_bottom_left ? AOMMIN(txhpx, yd) : 0,
                                    plane,
                                    bit_depth);
        return;
    }
#endif
    build_intra_predictors(xd,
                           top_neigh_array,
                           left_neigh_array,
                           dst,
                           dst_stride,
                           mode,
                           angle_delta,
                           tx_size,
                           disable_edge_filter,
                           have_top ? AOMMIN(txwpx, xr + txwpx) : 0,
                           have_top_right ? AOMMIN(txwpx, xr) : 0,
                           have_left ? AOMMIN(txhpx, yd + txhpx) : 0,
                           have_bottom_left ? AOMMIN(txhpx, yd) : 0,
                           plane);
}

void copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd) {
    memcpy(xd->mi[0], &cand_bf->cand->mbmi, sizeof(MB_MODE_INFO));
}

/** IntraPrediction()
is the main function to compute intra prediction for a PU
*/
SvtErrorType svt_av2_intra_prediction(uint8_t hbd_md, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                      ModeDecisionCandidateBuffer* cand_bf) {
    UNUSED(hbd_md);
    MACROBLOCKD* xd = &ctx->av2x->e_mbd;
    copy_cand_to_xd(cand_bf, xd); //TODO CHKN: when is the best time to do xd <- cand

    // Each palette candidate owns a map; aim the plane at this one's before predicting, or it would
    // read whichever candidate was predicted last.
    if (cand_bf->cand->mbmi.palette_mode_info.palette_size[0] > 0 && ctx->palette_cand_map != NULL) {
        xd->plane[0].color_index_map = ctx->palette_cand_map +
            (size_t)cand_bf->cand->palette_map_idx * MAX_PALETTE_SQUARE;
        xd->color_index_map_offset[0] = 0;
    }

    svt2_build_av2_intra_prediction(ctx, pcs->ppcs->av2_cm, xd, cand_bf);
    return SVT_ErrorNone;
}

static void intra_luma_prediction_for_interintra(ModeDecisionContext* ctx, PictureControlSet* pcs,
                                                 InterIntraMode interintra_mode, PictureBufferDesc* prediction_ptr) {
    const uint8_t        is_inter     = 0; // set to 0 b/c this is an intra path
    const TxSize         tx_size      = tx_depth_to_tx_size[0][ctx->blk_geom->bsize];
    const PredictionMode mode         = SV1_interintra_to_intra_mode[interintra_mode];
    const uint32_t       sb_size_luma = pcs->ppcs->scs->sb_size;

    const bool is_16bit = !!ctx->hbd_md;
    // No angular modes for interintra
    const IntraSize intra_size = svt_aom_intra_unit[mode];
    uint8_t         top_neigh_array[(64 * 2 + 1) << 1];
    uint8_t         left_neigh_array[(64 * 2 + 1) << 1];

    NeighborArrayUnit* recon_neigh = is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y;
    if (ctx->blk_org_y != 0) {
        svt_memcpy(top_neigh_array + ((uint64_t)1 << is_16bit),
                   recon_neigh->top_array + (ctx->blk_org_x << is_16bit),
                   (ctx->blk_geom->bwidth * intra_size.top) << is_16bit);
    }

    if (ctx->blk_org_x != 0) {
        uint16_t multipler = (ctx->blk_org_y % sb_size_luma + ctx->blk_geom->bheight * intra_size.left) > sb_size_luma
            ? 1
            : intra_size.left;
        svt_memcpy(left_neigh_array + ((uint64_t)1 << is_16bit),
                   recon_neigh->left_array + (ctx->blk_org_y << is_16bit),
                   (ctx->blk_geom->bheight * multipler) << is_16bit);
    }

    if (ctx->blk_org_y != 0 && ctx->blk_org_x != 0) {
        if (is_16bit) {
            uint16_t* top_hbd  = (uint16_t*)top_neigh_array;
            uint16_t* left_hbd = (uint16_t*)left_neigh_array;
            top_hbd[0] = left_hbd[0] = ((uint16_t*)(recon_neigh->top_left_array) + recon_neigh->max_pic_h +
                                        ctx->blk_org_x - ctx->blk_org_y)[0];
        } else {
            top_neigh_array[0] = left_neigh_array[0] =
                recon_neigh->top_left_array[recon_neigh->max_pic_h + ctx->blk_org_x - ctx->blk_org_y];
        }
    }
    svt_aom_predict_intra_block(ctx->blk_ptr->av1xd,
                                ctx->blk_geom->bsize,
                                tx_size,
                                mode,
                                0,
                                top_neigh_array + ((uint64_t)1 << is_16bit),
                                left_neigh_array + ((uint64_t)1 << is_16bit),
                                prediction_ptr,
                                (tx_org[ctx->blk_geom->bsize][is_inter][0][0].x) >> 2,
                                (tx_org[ctx->blk_geom->bsize][is_inter][0][0].y) >> 2,
                                PLANE_Y,
                                ctx->shape,
                                0,
                                0,
                                &pcs->scs->seq_header,
                                ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT);
}

// For every block, perform DC/V/H/S intra prediction to be used later in inter-intra search
void svt_aom_precompute_intra_pred_for_inter_intra(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    uint32_t          j;
    PictureBufferDesc pred_desc;
    pred_desc.border   = 0;
    pred_desc.y_stride = ctx->blk_geom->bwidth;

    for (j = 0; j < INTERINTRA_MODES; ++j) {
        InterIntraMode interintra_mode = (InterIntraMode)j;
        pred_desc.y_buffer             = ctx->intrapred_buf[j];
        intra_luma_prediction_for_interintra(ctx, pcs, interintra_mode, &pred_desc);
    }
}

SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb(uint8_t use_top_righ_bottom_left,
                                                                uint8_t update_top_neighbor, uint8_t* above_ref,
                                                                uint8_t* left_ref, PictureBufferDesc* input_ptr,
                                                                uint32_t stride, uint32_t src_origin_x,
                                                                uint32_t src_origin_y, uint8_t bwidth,
                                                                uint8_t bheight) {
    SvtErrorType return_error = SVT_ErrorNone;

    uint32_t idx;
    uint8_t* src_ptr;
    uint8_t* read_ptr;
    uint32_t count;

    uint32_t width              = input_ptr->width;
    uint32_t height             = input_ptr->height;
    uint32_t block_width_neigh  = use_top_righ_bottom_left ? bwidth << 1 : bwidth;
    uint32_t block_height_neigh = use_top_righ_bottom_left ? bheight << 1 : bheight;
    // Adjust the Source ptr to start at the origin of the block being updated
    src_ptr = input_ptr->y_buffer + (((src_origin_y)*stride) + (src_origin_x));

    //Initialise the Luma Intra Reference Array to the mid range value 128 (for CUs at the picture boundaries)
    SVT_MEMSET(above_ref, 127, block_width_neigh + 1);
    SVT_MEMSET(left_ref, 129, block_height_neigh + 1);

    // Get the upper left sample
    if (src_origin_x != 0 && src_origin_y != 0) {
        read_ptr   = src_ptr - stride - 1;
        *above_ref = *read_ptr;
        *left_ref  = *read_ptr;
        left_ref++;
        above_ref++;
    } else {
        *above_ref = *left_ref = 128;
        left_ref++;
        above_ref++;
    }
    // Get the left-column
    count = block_width_neigh;
    if (src_origin_x != 0) {
        read_ptr = src_ptr - 1;
        if (src_origin_y == 0) {
            *(left_ref - 1) = *read_ptr;
        }
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        for (idx = 0; idx < count; ++idx) {
            *left_ref = *read_ptr;
            read_ptr += stride;
            left_ref++;
        }
        left_ref += (block_width_neigh - count);
        if (use_top_righ_bottom_left) {
            // pading unknown left bottom pixels with value at(-1, -15)
            for (idx = 0; idx < bheight; idx++) {
                *(left_ref - bheight + idx) = *(left_ref - bheight - 1);
            }
        }
    } else if (src_origin_y != 0) {
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        SVT_MEMSET(left_ref - 1, *(src_ptr - stride), count + 1);
        *(above_ref - 1) = *(src_ptr - stride);
    } else {
        left_ref += count;
    }

    // Get the top-row
    count = block_width_neigh;
    if (src_origin_y != 0) {
        if (update_top_neighbor) {
            read_ptr = src_ptr - stride;
            count    = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
            svt_memcpy(above_ref, read_ptr, count);
        }
        // pading unknown top right pixels with value at(15, -1)
        if (use_top_righ_bottom_left) {
            if (src_origin_x != 0) {
                for (idx = 0; idx < bwidth; idx++) {
                    *(above_ref + bwidth + idx) = *(above_ref + bwidth - 1);
                }
            }
        }
    } else if (src_origin_x != 0) {
        count = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
        SVT_MEMSET(above_ref - 1, *(left_ref - count), count + 1);
    }

    return return_error;
}

SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb_recon(
    uint8_t use_top_righ_bottom_left, uint8_t update_top_neighbor, uint8_t* above_ref, uint8_t* left_ref,
    uint8_t* recon_ptr, uint32_t stride, uint32_t src_origin_x, uint32_t src_origin_y, uint8_t bwidth, uint8_t bheight,
    uint32_t width, uint32_t height) {
    SvtErrorType return_error = SVT_ErrorNone;

    uint32_t idx;
    uint8_t* src_ptr;
    uint8_t* read_ptr;
    uint32_t count;
    uint32_t block_width_neigh  = use_top_righ_bottom_left ? bwidth << 1 : bwidth;
    uint32_t block_height_neigh = use_top_righ_bottom_left ? bheight << 1 : bheight;
    // Adjust the Source ptr to start at the origin of the block being updated
    src_ptr = recon_ptr + (src_origin_y * stride + src_origin_x);

    //Initialise the Luma Intra Reference Array to the mid range value 128 (for CUs at the picture boundaries)
    SVT_MEMSET(above_ref, 127, block_width_neigh + 1);
    SVT_MEMSET(left_ref, 129, block_height_neigh + 1);
    // Get the upper left sample
    if (src_origin_x != 0 && src_origin_y != 0) {
        read_ptr   = src_ptr - stride - 1;
        *above_ref = *read_ptr;
        *left_ref  = *read_ptr;
        left_ref++;
        above_ref++;
    } else {
        *above_ref = *left_ref = 128;
        left_ref++;
        above_ref++;
    }
    // Get the left-column
    count = block_width_neigh;
    if (src_origin_x != 0) {
        read_ptr = src_ptr - 1;
        if (src_origin_y == 0) {
            *(left_ref - 1) = *read_ptr;
        }
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        for (idx = 0; idx < count; ++idx) {
            *left_ref = *read_ptr;
            read_ptr += stride;
            left_ref++;
        }
        left_ref += (block_width_neigh - count);
        // pading unknown left bottom pixels with value at(-1, -15)
        if (use_top_righ_bottom_left) {
            for (idx = 0; idx < bheight; idx++) {
                *(left_ref - bheight + idx) = *(left_ref - bheight - 1);
            }
        }
    } else if (src_origin_y != 0) {
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        SVT_MEMSET(left_ref - 1, *(src_ptr - stride), count + 1);
        *(above_ref - 1) = *(src_ptr - stride);
    } else {
        left_ref += count;
    }

    // Get the top-row
    count = block_width_neigh;
    if (src_origin_y != 0) {
        if (update_top_neighbor) {
            read_ptr = src_ptr - stride;
            count    = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
            svt_memcpy(above_ref, read_ptr, count);
        }
        // pading unknown top right pixels with value at(15, -1)
        if (use_top_righ_bottom_left) {
            if (src_origin_x != 0) {
                for (idx = 0; idx < bwidth; idx++) {
                    *(above_ref + bwidth + idx) = *(above_ref + bwidth - 1);
                }
            }
        }
    } else if (src_origin_x != 0) {
        count = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
        SVT_MEMSET(above_ref - 1, *(left_ref - count), count + 1);
    }

    return return_error;
}

// Read one sample from a recon plane that is 8-bit or 16-bit depending on the MD bit depth.
static INLINE uint16_t recon_sample(const uint8_t* plane, uint32_t stride, uint32_t x, uint32_t y, bool hbd) {
    return hbd ? ((const uint16_t*)plane)[(size_t)y * stride + x] : plane[(size_t)y * stride + x];
}

static void av2_cfl_stage_neighbor_chroma(ModeDecisionContext* ctx, MACROBLOCKD* xd, int32_t plane) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const int            chroma_width   = (int)recon_pic->width >> 1; // 4:2:0 chroma frame dims: edge clamps only
    const int            chroma_height  = (int)recon_pic->height >> 1;
    const int            chroma_org_x   = (int)ctx->round_origin_x >> 1; // block chroma origin
    const int            chroma_org_y   = (int)ctx->round_origin_y >> 1;
    const MB_MODE_INFO* const mbmi           = xd->mi[0];
    const BLOCK_SIZE          plane_bsize_uv = get_mb_plane_block_size(
        xd, mbmi, 1, xd->plane[1].subsampling_x, xd->plane[1].subsampling_y);
    const int            blk_width_uv   = block_size_wide[plane_bsize_uv];
    const int            blk_height_uv  = block_size_high[plane_bsize_uv];
    const int            margin         = CFL_NBR_CHROMA_MARGIN;
    const uint32_t       scratch_stride = ctx->cfl_temp_chroma_stride;
    uint16_t* const      chroma_scratch = ctx->cfl_temp_chroma_recon;
    const uint8_t* const recon_frame    = (plane == 1) ? recon_pic->u_buffer : recon_pic->v_buffer;
    const uint32_t       rf_stride      = (plane == 1) ? (uint32_t)recon_pic->u_stride : (uint32_t)recon_pic->v_stride;
    const bool           hbd            = ctx->hbd_md != 0;
    assert(chroma_scratch && recon_frame);
    (void)xd;

    // Above band: rows -1..-margin across the block width (+ MHCCP right extension) and the corner
    // columns (col_begin reaches -margin), all by (x,y) from the recon pic chroma plane.
    int col_begin = (chroma_org_x >= margin) ? -margin : -chroma_org_x;
    int col_end   = blk_width_uv + blk_width_uv;
    if (col_end > chroma_width - chroma_org_x) {
        col_end = chroma_width - chroma_org_x;
    }
    if (col_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        col_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int col_off = col_begin; col_off < col_end; ++col_off) {
        const uint32_t frame_x = (uint32_t)(chroma_org_x + col_off);
        const uint32_t local_x = (uint32_t)(margin + col_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_y - d < 0) {
                continue;
            }
            chroma_scratch[(uint32_t)(margin - d) * scratch_stride + local_x] = recon_sample(
                recon_frame, rf_stride, frame_x, (uint32_t)(chroma_org_y - d), hbd);
        }
    }

    // Left band: cols -1..-margin down the block height (+ MHCCP bottom extension).
    int row_end = blk_height_uv + blk_height_uv;
    if (row_end > chroma_height - chroma_org_y) {
        row_end = chroma_height - chroma_org_y;
    }
    if (row_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        row_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint32_t frame_y = (uint32_t)(chroma_org_y + row_off);
        const uint32_t local_y = (uint32_t)(margin + row_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_x - d < 0) {
                continue;
            }
            chroma_scratch[local_y * scratch_stride + (uint32_t)(margin - d)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(chroma_org_x - d), frame_y, hbd);
        }
    }
}

// Stage up to MRL_NBR_LUMA_MARGIN extra reference lines above/left of the current luma block
// into ctx->mrl_temp_luma_recon, for MRLS (mrl_index != 0) prediction.
static void av2_mrl_stage_neighbor_luma(ModeDecisionContext* ctx) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const int            frame_width    = (int)recon_pic->width;
    const int            frame_height   = (int)recon_pic->height;
    const int            blk_org_x      = (int)ctx->blk_org_x;
    const int            blk_org_y      = (int)ctx->blk_org_y;
    const int            margin         = MRL_NBR_LUMA_MARGIN;
    const int            align_margin   = MRL_NBR_LUMA_ALIGN_MARGIN;
    const uint32_t       scratch_stride = ctx->mrl_temp_luma_stride;
    uint16_t* const      luma_scratch   = ctx->mrl_temp_luma_recon;
    const uint8_t* const recon_frame    = recon_pic->y_buffer;
    const uint32_t       rf_stride      = (uint32_t)recon_pic->y_stride;
    const bool           hbd            = ctx->hbd_md != 0;
    assert(luma_scratch && recon_frame);

    // SB-row-boundary clamp.
    const bool is_sb_boundary = (blk_org_y % ctx->sb_size) == 0;
    const int  above_margin   = is_sb_boundary ? 1 : margin;

    // Above band: rows -1..-margin, columns 0..col_end.
    const int col_begin = 0;
    const int col_end   = AVMMIN(frame_width - blk_org_x, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int col_off = col_begin; col_off < col_end; ++col_off) {
        const uint32_t frame_x = (uint32_t)(blk_org_x + col_off);
        const uint32_t local_x = (uint32_t)(align_margin + col_off);
        for (int d = 1; d <= above_margin; ++d) {
            if (blk_org_y - d < 0) {
                continue;
            }
            luma_scratch[(uint32_t)(align_margin - d) * scratch_stride + local_x] = recon_sample(
                recon_frame, rf_stride, frame_x, (uint32_t)(blk_org_y - d), hbd);
        }
    }

    // Left band: cols -1..-margin, rows 0..row_end.
    const int row_end = AVMMIN(frame_height - blk_org_y, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint32_t frame_y = (uint32_t)(blk_org_y + row_off);
        const uint32_t local_y = (uint32_t)(align_margin + row_off);
        for (int d = 1; d <= margin; ++d) {
            if (blk_org_x - d < 0) {
                continue;
            }
            luma_scratch[local_y * scratch_stride + (uint32_t)(align_margin - d)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(blk_org_x - d), frame_y, hbd);
        }
    }

    // Above-left corner
    for (int dy = 1; dy <= above_margin; ++dy) {
        if (blk_org_y - dy < 0) {
            continue;
        }
        for (int dx = 1; dx <= margin; ++dx) {
            if (blk_org_x - dx < 0) {
                continue;
            }
            luma_scratch[(uint32_t)(align_margin - dy) * scratch_stride + (uint32_t)(align_margin - dx)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(blk_org_x - dx), (uint32_t)(blk_org_y - dy), hbd);
        }
    }
}

void svt2_build_av2_intra_prediction(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                     ModeDecisionCandidateBuffer* cand_bf) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    xd->cfl.subsampling_x                 = cm->seq_params.subsampling_x;
    xd->cfl.subsampling_y                 = cm->seq_params.subsampling_y;
    xd->cfl.use_dc_pred_cache             = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_U] = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_V] = 0;
    uint16_t                  top_neigh_array[(64 * 2 + 1) * 2];
    uint16_t                  left_neigh_array[(64 * 2 + 1) * 2];
    const int                 is_16bit    = !!ctx->hbd_md;
    int32_t                   start_plane = (ctx->uv_intra_comp_only) ? 1 : 0;
    int32_t                   end_plane   = ctx->mds_do_chroma && xd->is_chroma_ref ? MAX_PLANES : 1;

    for (int32_t plane = start_plane; plane < end_plane; ++plane) {
        //TODO CHKN: when is the best time to do xd <- cand
        if (ctx->cfl_recon_staged && plane != AVM_PLANE_Y) {
            av2_cfl_stage_neighbor_chroma(ctx, xd, plane);
            xd->plane[plane].dst.buf = ctx->cfl_temp_chroma_recon +
                CFL_NBR_CHROMA_MARGIN * ctx->cfl_temp_chroma_stride + CFL_NBR_CHROMA_MARGIN;
            xd->plane[plane].dst.stride = (int)ctx->cfl_temp_chroma_stride;
        } else {
            xd->plane[plane].dst.buf    = cand_bf->pred_buf16[plane];
            xd->plane[plane].dst.stride = cand_bf->pred_stride16;
        }

        // MRLS neighbor staging: luma only, and only when a non-default reference line is
        // actually in use.
        ctx->mrl_recon_staged = (plane == AVM_PLANE_Y) && (mbmi->mrl_index != 0);
        if (ctx->mrl_recon_staged) {
            av2_mrl_stage_neighbor_luma(ctx);
            // Origin uses MRL_NBR_LUMA_ALIGN_MARGIN (not MRL_NBR_LUMA_MARGIN) so dst lands on a
            // 16-byte boundary -- required by aligned SIMD predictors (e.g. `mova`-based SSE2
            // V_PRED/H_PRED) that can write here directly when a non-default mrl_index still
            // resolves to angle 90/180. See MRL_NBR_LUMA_ALIGN_MARGIN's comment in md_process.h.
            xd->plane[plane].dst.buf = ctx->mrl_temp_luma_recon +
                (uint32_t)MRL_NBR_LUMA_ALIGN_MARGIN * ctx->mrl_temp_luma_stride + MRL_NBR_LUMA_ALIGN_MARGIN;
            xd->plane[plane].dst.stride = (int)ctx->mrl_temp_luma_stride;
        }

        // Use the chroma-reference-aware plane block size (get_mb_plane_block_size(), via
        // get_bsize_base()) for BOTH the tx size lookup and the prediction extent below - for a
        // merged/offset_started chroma-owning block (e.g. a narrow 4xN/Nx4 block from a 3-way
        // partition), the real chroma area is the full chroma-reference group
        // (chroma_ref_info.bsize_base), not this leaf's own size. For luma this is equivalent to
        // this block's own size (no merging happens for luma).
        const struct macroblockd_plane* const pd          = &xd->plane[plane];
        const int                             ss_x        = pd->subsampling_x;
        const int                             ss_y        = pd->subsampling_y;
        const BLOCK_SIZE                      plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, ss_x, ss_y);
        TX_SIZE                               tx_size;
        if (plane == AVM_PLANE_Y) {
            const TX_SIZE max_tx_size = max_txsize_rect_lookup[plane_bsize];
            tx_size                   = max_tx_size; //CHKN TODO: TXS is off now
        } else {
            tx_size = av2_get_tx_size(plane, xd);
        }

        const int bwidth    = block_size_wide[plane_bsize];
        const int bheight   = block_size_high[plane_bsize];
        const int blk_org_x = plane ? ctx->round_origin_x >> 1 : ctx->blk_org_x;
        const int blk_org_y = plane ? ctx->round_origin_y >> 1 : ctx->blk_org_y;

        NeighborArrayUnit* recon_neigh = plane == 0 ? (is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y)
            : plane == 1                            ? (is_16bit ? ctx->cb_recon_na_16bit : ctx->recon_neigh_cb)
                                                    : (is_16bit ? ctx->cr_recon_na_16bit : ctx->recon_neigh_cr);


        if (is_16bit) {
            const uint16_t* const top_16      = (const uint16_t*)recon_neigh->top_array;
            const uint16_t* const left_16     = (const uint16_t*)recon_neigh->left_array;
            const uint16_t* const top_left_16 = (const uint16_t*)recon_neigh->top_left_array;
            if (blk_org_y != 0) {
                svt_memcpy(&top_neigh_array[1], &top_16[blk_org_x], (size_t)(bwidth * 2) * sizeof(uint16_t));
            }
            if (blk_org_x != 0) {
                svt_memcpy(&left_neigh_array[1], &left_16[blk_org_y], (size_t)(bheight * 2) * sizeof(uint16_t));
            }
            if (blk_org_y != 0 && blk_org_x != 0) {
                const int tl_idx   = recon_neigh->max_pic_h + blk_org_x - blk_org_y;
                top_neigh_array[0] = left_neigh_array[0] = top_left_16[tl_idx];
            }
        } else {
            if (blk_org_y != 0) {
                for (int i = 0; i < (bwidth * 2); i++) {
                    top_neigh_array[1 + i] = (uint16_t)(recon_neigh->top_array[blk_org_x + i]);
                }
            }
            if (blk_org_x != 0) {
                for (int i = 0; i < (bheight * 2); i++) {
                    left_neigh_array[1 + i] = (uint16_t)(recon_neigh->left_array[blk_org_y + i]);
                }
            }
            if (blk_org_y != 0 && blk_org_x != 0) {
                const int tl_idx   = recon_neigh->max_pic_h + blk_org_x - blk_org_y;
                top_neigh_array[0] = left_neigh_array[0] = (uint16_t)(recon_neigh->top_left_array[tl_idx]);
            }
        }

        /* Ensure predictor dispatch tables are initialised (lazy, idempotent). */
        av2_init_intra_predictors();

        int blk_col = 0; //0 for no TU splitting
        int blk_row = 0; //0 for no TU splitting

        av2_predict_intra_block_facade(cm, xd, plane, blk_col, blk_row, tx_size, top_neigh_array, left_neigh_array);

        // We are updating these fields, as they may be updated by intra pred in wide_angle_mapping
        const int wtxb                                         = get_tx_partition_idx(xd->mi[0], plane);
        cand_bf->cand->mbmi.is_wide_angle[plane > 0][wtxb]     = xd->mi[0]->is_wide_angle[plane > 0][wtxb];
        cand_bf->cand->mbmi.mapped_intra_mode[plane > 0][wtxb] = xd->mi[0]->mapped_intra_mode[plane > 0][wtxb];

        if (ctx->cfl_recon_staged && plane != AVM_PLANE_Y) {
            for (int r = 0; r < tx_size_high[tx_size]; ++r) {
                svt_memcpy(&cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           &xd->plane[plane].dst.buf[r * xd->plane[plane].dst.stride],
                           (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
            }
        }

        if (ctx->mrl_recon_staged) {
            for (int r = 0; r < tx_size_high[tx_size]; ++r) {
                svt_memcpy(&cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           &xd->plane[plane].dst.buf[r * xd->plane[plane].dst.stride],
                           (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
            }
            // Un-stage the windows; re-aim pd->dst at the per-candidate buffers.
            xd->plane[AVM_PLANE_Y].dst.buf    = cand_bf->pred_buf16[AVM_PLANE_Y];
            xd->plane[AVM_PLANE_Y].dst.stride = cand_bf->pred_stride16;
            ctx->mrl_recon_staged             = false;
        }

        //copy result from pred_buf16 to pred_buf
        const int dst_offset_x = 0;
        const int dst_offset_y = 0;
        const int32_t dst_stride = cand_bf->pred->stride[plane];
        const int     copy_w     = tx_size_wide[tx_size];
        const int     copy_h     = tx_size_high[tx_size];
        uint8_t*      dst        = cand_bf->pred->buffer[plane] +
            ((dst_offset_x + (dst_offset_y)*dst_stride) << is_16bit);
        if (is_16bit) {          
            uint16_t* dst16 = (uint16_t*)dst;
            for (int r = 0; r < copy_h; ++r) {
                svt_memcpy(&dst16[r * dst_stride],
                           &cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           (size_t)copy_w * sizeof(uint16_t));
            }
        } else {
            for (int r = 0; r < copy_h; ++r) {
                for (int c = 0; c < copy_w; ++c) {
                    dst[r * dst_stride + c] = (uint8_t)cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16 + c];
                }
            }
        }
    }
}
