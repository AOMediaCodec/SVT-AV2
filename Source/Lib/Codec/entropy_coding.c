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
#include <math.h>

#include "svt_av2.h"
#include "entropy_coding.h"
#include "utility.h"
#include "transforms.h"
#include "ec_process.h"
#include "common_utils.h"
#include "adaptive_mv_pred.h"
#include "rd_cost.h"
#include "svt_log.h"
#include "full_loop.h"
#include "aom_dsp_rtcd.h"
#include "inter_prediction.h"
#include "mode_decision.h"
#include "restoration.h"
#include "avm_compat/av2/common/entropymode.h"
#include "avm_compat/av2/common/pred_common.h"
#include "avm_compat/av2/common/bru.h"
#include "avm_compat/avm_dsp/bitwriter_buffer.h"
#include "recon_intra.h"
#include "avm_compat/av2/encoder/encodetxb.h"
#include "avm_compat/av2/common/scan.h"

const uint8_t SV1_eob_to_pos_small[33] = {
    0, 1, 2, // 0-2
    3, 3, // 3-4
    4, 4, 4, 4, // 5-8
    5, 5, 5, 5, 5, 5, 5, 5, // 9-16
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6 // 17-32
};

const int16_t eob_group_start[12]         = {0, 1, 2, 3, 5, 9, 17, 33, 65, 129, 257, 513};
const int16_t svt_aom_eob_offset_bits[12] = {0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9};

const uint8_t SV1_eob_to_pos_large[17] = {
    6, // place holder
    7, // 33-64
    8,
    8, // 65-128
    9,
    9,
    9,
    9, // 129-256
    10,
    10,
    10,
    10,
    10,
    10,
    10,
    10, // 257-512
    11 // 513-
};

/************************************************************************************************/
// blockd.h

void svt_aom_get_txb_ctx(PictureControlSet* pcs, const int32_t plane,
                         NeighborArrayUnit* dc_sign_level_coeff_neighbor_array, uint32_t blk_org_x, uint32_t blk_org_y,
                         const BlockSize plane_bsize, const TxSize tx_size, int16_t* const txb_skip_ctx,
                         int16_t* const dc_sign_ctx) {
    uint32_t dc_sign_lvl_coeff_left_neighbor_idx = get_neighbor_array_unit_left_index(
        dc_sign_level_coeff_neighbor_array, blk_org_y);
    uint32_t dc_sign_lvl_coeff_top_neighbor_idx = get_neighbor_array_unit_top_index(dc_sign_level_coeff_neighbor_array,
                                                                                    blk_org_x);

    static const int8_t signs[3] = {0, -1, 1};
    int32_t             txb_w_unit;
    int32_t             txb_h_unit;
    if (plane) {
        txb_w_unit = MIN(svt_tx_size_wide_unit[tx_size], (int32_t)(pcs->ppcs->aligned_width / 2 - blk_org_x) >> 2);
        txb_h_unit = MIN(svt_tx_size_high_unit[tx_size], (int32_t)(pcs->ppcs->aligned_height / 2 - blk_org_y) >> 2);
    } else {
        txb_w_unit = MIN(svt_tx_size_wide_unit[tx_size], (int32_t)(pcs->ppcs->aligned_width - blk_org_x) >> 2);
        txb_h_unit = MIN(svt_tx_size_high_unit[tx_size], (int32_t)(pcs->ppcs->aligned_height - blk_org_y) >> 2);
    }
    int16_t  dc_sign = 0;
    uint16_t k       = 0;

    uint8_t sign;

    if (dc_sign_level_coeff_neighbor_array->top_array[dc_sign_lvl_coeff_top_neighbor_idx] != INVALID_NEIGHBOR_DATA) {
        do {
            sign = ((uint8_t)dc_sign_level_coeff_neighbor_array->top_array[k + dc_sign_lvl_coeff_top_neighbor_idx] >>
                    COEFF_CONTEXT_BITS);
            assert(sign <= 2);
            dc_sign += signs[sign];
        } while (++k < txb_w_unit);
    }

    if (dc_sign_level_coeff_neighbor_array->left_array[dc_sign_lvl_coeff_left_neighbor_idx] != INVALID_NEIGHBOR_DATA) {
        k = 0;
        do {
            sign = ((uint8_t)dc_sign_level_coeff_neighbor_array->left_array[k + dc_sign_lvl_coeff_left_neighbor_idx] >>
                    COEFF_CONTEXT_BITS);
            assert(sign <= 2);
            dc_sign += signs[sign];
        } while (++k < txb_h_unit);
    }

    if (dc_sign > 0) {
        *dc_sign_ctx = 2;
    } else if (dc_sign < 0) {
        *dc_sign_ctx = 1;
    } else {
        *dc_sign_ctx = 0;
    }

    if (plane == 0) {
        if (plane_bsize == txsize_to_bsize[tx_size]) {
            *txb_skip_ctx = 0;
        } else {
            static const uint8_t skip_contexts[5][5] = {
                {1, 2, 2, 2, 3}, {1, 4, 4, 4, 5}, {1, 4, 4, 4, 5}, {1, 4, 4, 4, 5}, {1, 4, 4, 4, 6}};
            int32_t top  = 0;
            int32_t left = 0;

            k = 0;
            if (dc_sign_level_coeff_neighbor_array->top_array[dc_sign_lvl_coeff_top_neighbor_idx] !=
                INVALID_NEIGHBOR_DATA) {
                do {
                    top |= (int32_t)(dc_sign_level_coeff_neighbor_array
                                         ->top_array[k + dc_sign_lvl_coeff_top_neighbor_idx]);
                } while (++k < txb_w_unit);
            }
            top &= COEFF_CONTEXT_MASK;

            if (dc_sign_level_coeff_neighbor_array->left_array[dc_sign_lvl_coeff_left_neighbor_idx] !=
                INVALID_NEIGHBOR_DATA) {
                k = 0;
                do {
                    left |= (int32_t)(dc_sign_level_coeff_neighbor_array
                                          ->left_array[k + dc_sign_lvl_coeff_left_neighbor_idx]);
                } while (++k < txb_h_unit);
            }
            left &= COEFF_CONTEXT_MASK;
            //do {
            //    top |= a[k];
            //} while (++k < txb_w_unit);
            //top &= COEFF_CONTEXT_MASK;

            //k = 0;
            //do {
            //    left |= l[k];
            //} while (++k < txb_h_unit);
            //left &= COEFF_CONTEXT_MASK;
            const int32_t max = AOMMIN(top | left, 4);
            const int32_t min = AOMMIN(AOMMIN(top, left), 4);

            *txb_skip_ctx = skip_contexts[min][max];
        }
    } else {
        //const int32_t ctx_base = get_entropy_context(tx_size, a, l);
        int16_t ctx_base_left = 0;
        int16_t ctx_base_top  = 0;

        if (dc_sign_level_coeff_neighbor_array->top_array[dc_sign_lvl_coeff_top_neighbor_idx] !=
            INVALID_NEIGHBOR_DATA) {
            k = 0;
            do {
                ctx_base_top +=
                    (dc_sign_level_coeff_neighbor_array->top_array[k + dc_sign_lvl_coeff_top_neighbor_idx] != 0);
            } while (++k < txb_w_unit);
        }
        if (dc_sign_level_coeff_neighbor_array->left_array[dc_sign_lvl_coeff_left_neighbor_idx] !=
            INVALID_NEIGHBOR_DATA) {
            k = 0;
            do {
                ctx_base_left +=
                    (dc_sign_level_coeff_neighbor_array->left_array[k + dc_sign_lvl_coeff_left_neighbor_idx] != 0);
            } while (++k < txb_h_unit);
        }
        const int32_t ctx_base   = ((ctx_base_left != 0) + (ctx_base_top != 0));
        const int32_t ctx_offset = (svt_num_pels_log2_lookup[plane_bsize] >
                                    svt_num_pels_log2_lookup[txsize_to_bsize[tx_size]])
            ? 10
            : 7;
        *txb_skip_ctx            = (int16_t)(ctx_base + ctx_offset);
    }
}

uint8_t av1_get_skip_context(const MacroBlockD* xd) {
    const MbModeInfo* const above_mi   = xd->above_mbmi;
    const MbModeInfo* const left_mi    = xd->left_mbmi;
    const uint8_t           above_skip = above_mi ? above_mi->block_mi.skip : 0;
    const uint8_t           left_skip  = left_mi ? left_mi->block_mi.skip : 0;
    return above_skip + left_skip;
}

/* Get the contexts (left and top) for writing the intra luma mode for key frames. Intended to
 * be used for key frame only. */
void svt_aom_get_kf_y_mode_ctx(const MacroBlockD* xd, uint8_t* above_ctx, uint8_t* left_ctx) {
    PredictionMode intra_luma_left_mode = SV1_DC_PRED;
    PredictionMode intra_luma_top_mode  = SV1_DC_PRED;
    if (xd->left_available) {
        // When called for key frame, neighbouring mode should be intra
        assert(!SV1_is_inter_block(&xd->mi[-1]->block_mi) || SV1_is_intrabc_block(&xd->mi[-1]->block_mi));
        intra_luma_left_mode = xd->mi[-1]->block_mi.mode;
    }
    if (xd->up_available) {
        // When called for key frame, neighbouring mode should be intra
        assert(!SV1_is_inter_block(&xd->mi[-xd->mi_stride]->block_mi) ||
               SV1_is_intrabc_block(&xd->mi[-xd->mi_stride]->block_mi));
        intra_luma_top_mode = xd->mi[-xd->mi_stride]->block_mi.mode;
    }

    *above_ctx = intra_mode_context[intra_luma_top_mode];
    *left_ctx  = intra_mode_context[intra_luma_left_mode];
}

uint8_t av1_get_skip_mode_context(const MacroBlockD* xd) {
    const MbModeInfo* const above_mi        = xd->above_mbmi;
    const MbModeInfo* const left_mi         = xd->left_mbmi;
    const int               above_skip_mode = above_mi ? above_mi->block_mi.skip_mode : 0;
    const int               left_skip_mode  = left_mi ? left_mi->block_mi.skip_mode : 0;
    return above_skip_mode + left_skip_mode;
}

/*******************************************************************************
* The mode info data structure has a one element border above and to the
* left of the entries corresponding to real macroblocks.
* The prediction flags in these dummy entries are initialized to 0.
* 0 - inter/inter, inter/--, --/inter, --/--
* 1 - intra/inter, inter/intra
* 2 - intra/--, --/intra
* 3 - intra/intra
 ******************************************************************************/
uint8_t svt_av2_get_intra_inter_context(const MacroBlockD* xd) {
    const MbModeInfo* const above_mbmi = xd->above_mbmi;
    const MbModeInfo* const left_mbmi  = xd->left_mbmi;
    const int               has_above  = xd->up_available;
    const int               has_left   = xd->left_available;

    if (has_above && has_left) { // both edges available
        const int above_intra = !SV1_is_inter_block(&above_mbmi->block_mi);
        const int left_intra  = !SV1_is_inter_block(&left_mbmi->block_mi);
        return left_intra && above_intra ? 3 : left_intra || above_intra;
    } else if (has_above || has_left) { // one edge available
        return 2 * !SV1_is_inter_block(has_above ? &above_mbmi->block_mi : &left_mbmi->block_mi);
    } else {
        return 0;
    }
}

#if !SHUT_OBMC
//****************************************************************************************************//

/*********************************************************************
* svt_aom_motion_mode_allowed
*   checks the motion modes that are allowed for the current block
*********************************************************************/
MotionMode svt_aom_motion_mode_allowed(const PictureControlSet* pcs, uint16_t num_proj_ref,
                                       uint32_t overlappable_neighbors, const BlockSize bsize, MvReferenceFrame rf0,
                                       MvReferenceFrame rf1, PredictionMode mode) {
    FrameHeader* frm_hdr = &pcs->ppcs->frm_hdr;
    if (!frm_hdr->is_motion_mode_switchable) {
        return SV1_SIMPLE_TRANSLATION;
    }

    if (frm_hdr->force_integer_mv == 0) {
        const TransformationType gm_type = pcs->ppcs->global_motion[rf0].wmtype;
        if (is_global_mv_block(mode, bsize, gm_type)) {
            return SV1_SIMPLE_TRANSLATION;
        }
    }
    if (is_motion_variation_allowed_bsize(bsize) && is_inter_singleref_mode(mode) && rf1 != SV1_INTRA_FRAME &&
        !(rf1 > SV1_INTRA_FRAME)) // is_motion_variation_allowed_compound
    {
        if (overlappable_neighbors == 0) {
            return SV1_SIMPLE_TRANSLATION;
        }

        if (frm_hdr->allow_warped_motion &&
            /* TODO(JS): when scale is added, put: !av1_is_scaled(&(xd->block_refs[0]->sf)) && */
            num_proj_ref >= 1) {
            if (frm_hdr->force_integer_mv) {
#if SHUT_OBMC
                return SV1_SIMPLE_TRANSLATION;
#else
                return SV1_OBMC_CAUSAL;
#endif
            }
            return SV1_WARPED_CAUSAL;
        }
#if SHUT_OBMC
        return SV1_SIMPLE_TRANSLATION;
#else
        return SV1_OBMC_CAUSAL;
#endif
    } else {
        return SV1_SIMPLE_TRANSLATION;
    }
}

//****************************************************************************************************//
#endif

static void entropy_tile_info_dctor(Ptr p) {
    EntropyTileInfo* obj = (EntropyTileInfo*)p;
    SVT_DELETE(obj->ec);
}

SvtErrorType svt_aom_entropy_tile_info_ctor(EntropyTileInfo* eti, uint32_t buf_size) {
    SvtErrorType return_error = SVT_ErrorNone;
    eti->dctor                = entropy_tile_info_dctor;
    SVT_NEW(eti->ec, svt_aom_entropy_coder_ctor, buf_size);
    eti->entropy_coding_tile_done = false;
    return return_error;
}

static void bitstream_dctor(Ptr p) {
    Bitstream* obj = (Bitstream*)p;
    SVT_DELETE(obj->output_bitstream_ptr);
}

SvtErrorType svt_aom_bitstream_ctor(Bitstream* bitstream_ptr, uint32_t buffer_size) {
    bitstream_ptr->dctor = bitstream_dctor;
    SVT_NEW(bitstream_ptr->output_bitstream_ptr, svt_aom_output_bitstream_unit_ctor, buffer_size);
    return SVT_ErrorNone;
}

void svt_aom_bitstream_reset(Bitstream* bitstream_ptr) {
    svt_aom_output_bitstream_reset(bitstream_ptr->output_bitstream_ptr);
}

int svt_aom_bitstream_get_bytes_count(const Bitstream* bitstream_ptr) {
    const OutputBitstreamUnit* unit = bitstream_ptr->output_bitstream_ptr;
    return (int)(unit->buffer_av1 - unit->buffer_begin_av1);
}

void svt_aom_bitstream_copy(const Bitstream* bitstream_ptr, void* dest, int size) {
    const OutputBitstreamUnit* unit = bitstream_ptr->output_bitstream_ptr;
    svt_memcpy(dest, unit->buffer_begin_av1, size);
}

static void entropy_coder_dctor(Ptr p) {
    EntropyCoder*        obj                  = (EntropyCoder*)p;
    OutputBitstreamUnit* output_bitstream_ptr = (OutputBitstreamUnit*)obj->ec_output_bitstream_ptr;
    SVT_DELETE(output_bitstream_ptr);

    SVT_FREE(obj->fc);
}

SvtErrorType svt_aom_entropy_coder_ctor(EntropyCoder* ec, uint32_t buffer_size) {
    OutputBitstreamUnit* output_bitstream_ptr;

    ec->dctor = entropy_coder_dctor;

    SVT_MALLOC_OBJECT(ec->fc);

    SVT_NEW(output_bitstream_ptr, svt_aom_output_bitstream_unit_ctor, buffer_size);
    ec->ec_output_bitstream_ptr = output_bitstream_ptr;

    return SVT_ErrorNone;
}

int svt_aom_is_nontrans_global_motion(const BlockModeInfo* block_mi, const BlockSize bsize,
                                      PictureParentControlSet* pcs) {
    // First check if all modes are SV1_GLOBALMV
    if (block_mi->mode != SV1_GLOBALMV && block_mi->mode != SV1_GLOBAL_GLOBALMV) {
        return 0;
    }

    if (MIN(SV1_mi_size_wide[bsize], SV1_mi_size_high[bsize]) < 2) {
        return 0;
    }
    const uint8_t is_compound = is_inter_compound_mode(block_mi->mode);
    // Now check if all global motion is non translational
    for (int ref = 0; ref < 1 + is_compound; ++ref) {
        if (pcs->global_motion[block_mi->ref_frame[ref]].wmtype == TRANSLATION) {
            return 0;
        }
    }
    return 1;
}

void svt_aom_collect_neighbors_ref_counts_new(MacroBlockD* const xd) {
    av1_zero(xd->neighbors_ref_counts);

    uint8_t* const ref_counts = xd->neighbors_ref_counts;

    const MbModeInfo* const above_mbmi     = xd->above_mbmi;
    const MbModeInfo* const left_mbmi      = xd->left_mbmi;
    const int               above_in_image = xd->up_available;
    const int               left_in_image  = xd->left_available;

    // Above neighbor
    if (above_in_image && SV1_is_inter_block(&above_mbmi->block_mi)) {
        ref_counts[above_mbmi->block_mi.ref_frame[0]]++;
        if (SV1_has_second_ref(&above_mbmi->block_mi)) {
            ref_counts[above_mbmi->block_mi.ref_frame[1]]++;
        }
    }

    // Left neighbor
    if (left_in_image && SV1_is_inter_block(&left_mbmi->block_mi)) {
        ref_counts[left_mbmi->block_mi.ref_frame[0]]++;
        if (SV1_has_second_ref(&left_mbmi->block_mi)) {
            ref_counts[left_mbmi->block_mi.ref_frame[1]]++;
        }
    }
}

#define WRITE_REF_BIT(bname, pname) aom_write_symbol(w, bname, svt_aom_get_pred_cdf_##pname(xd), 2)

/***************************************************************************************/

void svt_aom_get_tile_limits(PictureParentControlSet* pcs) {
    Av1Common* cm = pcs->av1_cm;

    //int32_t mi_cols                  = ALIGN_POWER_OF_TWO(cm->mi_cols, pcs->log2_sb_size);
    //int32_t mi_rows                  = ALIGN_POWER_OF_TWO(cm->mi_rows, pcs->log2_sb_size);
    //int32_t sb_cols                  = mi_cols >> pcs->log2_sb_size;
    //int32_t sb_rows                  = mi_rows >> pcs->log2_sb_size;
    int32_t sb_size_log2             = pcs->log2_sb_size + MI_SIZE_LOG2;
    cm->tiles_info.max_tile_width_sb = MAX_TILE_WIDTH >> sb_size_log2;
    //int32_t max_tile_area_sb         = MAX_TILE_AREA >> (2 * sb_size_log2);

    cm->tiles_info.min_log2_tile_cols = 0; //tile_log2(cm->tiles_info.max_tile_width_sb, sb_cols);
    cm->tiles_info.max_log2_tile_cols = 0; //tile_log2(1, AOMMIN(sb_cols, MAX_TILE_COLS));
    cm->tiles_info.max_log2_tile_rows = 0; //tile_log2(1, AOMMIN(sb_rows, MAX_TILE_ROWS));
    cm->tiles_info.min_log2_tile_rows = 0; // CHKN Tiles
    cm->tiles_info.min_log2_tiles     = 0; //tile_log2(max_tile_area_sb, sb_cols * sb_rows);
    cm->tiles_info.min_log2_tiles     = AOMMAX(cm->tiles_info.min_log2_tiles, cm->tiles_info.min_log2_tile_cols);
}

void svt_aom_calculate_tile_cols(PictureParentControlSet* pcs) {
    Av1Common* const cm = pcs->av1_cm;

    const int mi_cols      = ALIGN_POWER_OF_TWO(cm->mi_cols, pcs->log2_sb_size);
    const int mi_rows      = ALIGN_POWER_OF_TWO(cm->mi_rows, pcs->log2_sb_size);
    const int sb_cols      = mi_cols >> pcs->log2_sb_size;
    const int sb_rows      = mi_rows >> pcs->log2_sb_size;
    const int sb_size_log2 = pcs->log2_sb_size;

    if (cm->tiles_info.uniform_tile_spacing_flag) {
        int size_sb = ALIGN_POWER_OF_TWO(sb_cols, cm->log2_tile_cols);
        size_sb >>= cm->log2_tile_cols;
        assert(size_sb > 0);
        int i = 0;
        for (int start_sb = 0; start_sb < sb_cols; i++) {
            cm->tiles_info.tile_col_start_mi[i] = start_sb << sb_size_log2;
            start_sb += size_sb;
        }
        cm->tiles_info.tile_cols            = i;
        cm->tiles_info.tile_col_start_mi[i] = sb_cols << sb_size_log2;
        cm->tiles_info.min_log2_tile_rows   = AOMMAX(cm->tiles_info.min_log2_tiles - cm->log2_tile_cols, 0);
        cm->tiles_info.max_tile_height_sb   = sb_rows >> cm->tiles_info.min_log2_tile_rows;

        cm->tile_width = size_sb << pcs->log2_sb_size;
        cm->tile_width = AOMMIN(cm->tile_width, cm->mi_cols);
    } else {
        int max_tile_area_sb = (sb_rows * sb_cols);
        int widest_tile_sb   = 1;
        cm->log2_tile_cols   = tile_log2(1, cm->tiles_info.tile_cols);
        for (int i = 0; i < cm->tiles_info.tile_cols; i++) {
            int size_sb = (cm->tiles_info.tile_col_start_mi[i + 1] - cm->tiles_info.tile_col_start_mi[i]) >>
                sb_size_log2;
            widest_tile_sb = AOMMAX(widest_tile_sb, size_sb);
        }
        if (cm->tiles_info.min_log2_tiles) {
            max_tile_area_sb >>= (cm->tiles_info.min_log2_tiles + 1);
        }

        cm->tiles_info.max_tile_height_sb = AOMMAX(max_tile_area_sb / widest_tile_sb, 1);
    }
}

void svt_aom_calculate_tile_rows(PictureParentControlSet* pcs) {
    Av1Common* const cm = pcs->av1_cm;

    int mi_rows      = ALIGN_POWER_OF_TWO(cm->mi_rows, pcs->log2_sb_size);
    int sb_rows      = mi_rows >> pcs->log2_sb_size;
    int sb_size_log2 = pcs->log2_sb_size;

    if (cm->tiles_info.uniform_tile_spacing_flag) {
        int size_sb = ALIGN_POWER_OF_TWO(sb_rows, cm->log2_tile_rows);
        size_sb >>= cm->log2_tile_rows;
        assert(size_sb > 0);
        int i = 0;
        for (int start_sb = 0; start_sb < sb_rows; i++) {
            cm->tiles_info.tile_row_start_mi[i] = start_sb << sb_size_log2;
            start_sb += size_sb;
        }
        cm->tiles_info.tile_rows            = i;
        cm->tiles_info.tile_row_start_mi[i] = sb_rows << sb_size_log2;

        cm->tile_height = size_sb << pcs->log2_sb_size;
        cm->tile_height = AOMMIN(cm->tile_height, cm->mi_rows);
    } else {
        cm->log2_tile_rows = tile_log2(1, cm->tiles_info.tile_rows);
    }
}

void svt_aom_set_tile_info(PictureParentControlSet* pcs) {
    /*  Tiling algorithm:
        input : log2_tile_count ==> tile_count = 1<<log2_tile_count

        step1) compute pic_size_in_sb
        step2) then round up to the closed n.tile_count.
        step3) tile_size = rounded_pic_size_in_sb / tile_count.
        step4) we fill tiles of size tile_size until we reach the end of the pic

        Note that: the last tile could have smaller size, and the final number
        of tiles could be less than tile_count
     */

    Av1Common* cm = pcs->av1_cm;
    //to connect later if non uniform tile spacing is needed.

    svt_aom_get_tile_limits(pcs);

    // configure tile columns
    cm->tiles_info.uniform_tile_spacing_flag = 1;
    cm->log2_tile_cols                       = AOMMAX(pcs->log2_tile_cols, cm->tiles_info.min_log2_tile_cols);
    cm->log2_tile_cols                       = AOMMIN(cm->log2_tile_cols, cm->tiles_info.max_log2_tile_cols);

    svt_aom_calculate_tile_cols(pcs);

    // configure tile rows
    if (cm->tiles_info.uniform_tile_spacing_flag) {
        cm->log2_tile_rows = AOMMAX(pcs->log2_tile_rows, cm->tiles_info.min_log2_tile_rows);
        cm->log2_tile_rows = AOMMIN(cm->log2_tile_rows, cm->tiles_info.max_log2_tile_rows);
    } else {
        int       i            = 0;
        const int mi_rows      = ALIGN_POWER_OF_TWO(cm->mi_rows, pcs->log2_sb_size);
        const int sb_rows      = mi_rows >> pcs->log2_sb_size;
        const int sb_size_log2 = pcs->scs->seq_header.sb_size_log2;
        for (int start_sb = 0; start_sb < sb_rows && i < MAX_TILE_ROWS; i++) {
            cm->tiles_info.tile_row_start_mi[i] = start_sb << sb_size_log2;
            start_sb += cm->tiles_info.max_tile_height_sb;
        }
        cm->tiles_info.tile_rows            = i;
        cm->tiles_info.tile_row_start_mi[i] = sb_rows << sb_size_log2;
    }
    svt_aom_calculate_tile_rows(pcs);
}

static uint32_t write_obu_header(ObuType obu_type, int32_t obuExtension, uint8_t* const dst) {
    struct avm_write_bit_buffer wb   = {dst, 0};
    uint32_t                    size = 0;

    avm_wb_write_literal(&wb, 0, 1); // forbidden bit.
    avm_wb_write_literal(&wb, (int32_t)obu_type, 4);
    avm_wb_write_literal(&wb, obuExtension ? 1 : 0, 1);
    avm_wb_write_literal(&wb, 1, 1); // obu_has_payload_length_field
    avm_wb_write_literal(&wb, 0, 1); // reserved

    if (obuExtension) {
        avm_wb_write_literal(&wb, obuExtension & 0xFF, 8);
    }
    size = avm_wb_bytes_written(&wb);
    return size;
}

static int32_t write_uleb_obu_size(uint32_t obu_header_size, uint32_t obu_payload_size, uint8_t* dest) {
    const uint32_t obu_size       = obu_payload_size;
    const uint32_t offset         = obu_header_size;
    size_t         coded_obu_size = 0;

    if (avm_uleb_encode(obu_size, sizeof(obu_size), dest + offset, &coded_obu_size) != 0) {
        return SVT_AOM_CODEC_ERROR;
    }

    return SVT_AOM_CODEC_OK;
}

static size_t obu_mem_move(uint32_t obu_header_size, uint32_t obu_payload_size, uint8_t* data) {
    const size_t   length_field_size = avm_uleb_size_in_bytes(obu_payload_size);
    const uint32_t move_dst_offset   = (uint32_t)length_field_size + obu_header_size;
    const uint32_t move_src_offset   = obu_header_size;
    const uint32_t move_size         = obu_payload_size;
    memmove(data + move_dst_offset, data + move_src_offset, move_size);
    return length_field_size;
}

static void add_trailing_bits(struct avm_write_bit_buffer* wb) {
    if (avm_wb_is_byte_aligned(wb)) {
        avm_wb_write_literal(wb, 0x80, 8);
    } else {
        // assumes that the other bits are already 0s
        avm_wb_write_bit(wb, 1);
    }
}

// writes the type and payload of the provided metadata to the address dst as a metadata OBU
static uint32_t write_obu_metadata(SvtMetadataT* metadata, uint8_t* const dst) {
    if (!metadata || !metadata->payload) {
        return 0;
    }
    struct avm_write_bit_buffer wb   = {dst, 0};
    uint32_t                    size = 0;
    avm_wb_write_literal(&wb, metadata->type, 8);
    for (size_t i = 0; i < metadata->sz; ++i) {
        avm_wb_write_literal(&wb, metadata->payload[i], 8);
    }
    add_trailing_bits(&wb);
    size = avm_wb_bytes_written(&wb);
    return size;
}

SvtErrorType svt_aom_write_metadata_av1(Bitstream* bitstream_ptr, SvtMetadataArrayT* metadata,
                                        const SvtAv2MetadataType type) {
    SvtErrorType return_error = SVT_ErrorNone;
    if (!metadata || !metadata->metadata_array) {
        return SVT_ErrorBadParameter;
    }

    OutputBitstreamUnit* output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    uint8_t*             data                 = output_bitstream_ptr->buffer_av1;

    for (size_t i = 0; i < metadata->sz; i++) {
        SvtMetadataT* current_metadata = metadata->metadata_array[i];
        if (current_metadata && current_metadata->payload && current_metadata->type == type) {
            uint32_t      obu_header_size      = 0;
            int32_t       curr_data_size       = 0;
            const uint8_t obu_extension_header = 0;
            // A new tile group begins at this tile.  Write the obu header and
            // tile group header
            const ObuType obu_type = OBU_METADATA;
            curr_data_size         = write_obu_header(obu_type, obu_extension_header, data);
            obu_header_size        = curr_data_size;
            curr_data_size += write_obu_metadata(current_metadata, data + curr_data_size);
            const uint32_t obu_payload_size  = curr_data_size - obu_header_size;
            const size_t   length_field_size = obu_mem_move(obu_header_size, obu_payload_size, data);
            if (write_uleb_obu_size(obu_header_size, obu_payload_size, data) != SVT_AOM_CODEC_OK) {
                assert(0);
            }
            curr_data_size += (int32_t)length_field_size;
            data += curr_data_size;
        }
    }
    output_bitstream_ptr->buffer_av1 = data;
    return return_error;
}

void svt_av2_reset_loop_restoration(EntropyCodingContext* ctx) {
    for (int32_t p = 0; p < MAX_PLANES; ++p) {
        set_default_wiener(ctx->wiener_info + p);
        set_default_sgrproj(ctx->sgrproj_info + p);
    }
}

int svt_aom_allow_palette(int allow_screen_content_tools, BlockSize bsize) {
    return allow_screen_content_tools && SV1_block_size_wide[bsize] <= 64 && SV1_block_size_high[bsize] <= 64 &&
        bsize >= SV1_BLOCK_8X8;
}

int svt_aom_get_palette_bsize_ctx(BlockSize bsize) {
    return svt_num_pels_log2_lookup[bsize] - svt_num_pels_log2_lookup[SV1_BLOCK_8X8];
}

void svt_av2_tokenize_color_map(FRAME_CONTEXT* frame_context, EcBlkStruct* blk_ptr, int plane, TOKENEXTRA** t,
                                BlockSize bsize, TxSize tx_size, COLOR_MAP_TYPE type, int allow_update_cdf);
void svt_aom_get_block_dimensions(BlockSize bsize, int plane, const MacroBlockD* xd, int* width, int* height,
                                  int* rows_within_bounds, int* cols_within_bounds);
int  svt_get_palette_cache_y(const MacroBlockD* const xd, uint16_t* cache);
int  svt_av2_index_color_cache(const uint16_t* color_cache, int n_cache, const uint16_t* colors, int n_colors,
                               uint8_t* cache_color_found, int* out_cache_colors);

int svt_aom_get_palette_mode_ctx(const MacroBlockD* xd) {
    const MbModeInfo* const above_mi = xd->above_mbmi;
    const MbModeInfo* const left_mi  = xd->left_mbmi;
    int                     ctx      = 0;
    if (above_mi) {
        ctx += (above_mi->palette_mode_info.palette_size > 0);
    }
    if (left_mi) {
        ctx += (left_mi->palette_mode_info.palette_size > 0);
    }
    return ctx;
}

int svt_aom_allow_intrabc(const FrameHeader* frm_hdr, SliceType slice_type) {
    return (slice_type == I_SLICE && frm_hdr->allow_screen_content_tools && frm_hdr->allow_intrabc);
}

void SV1_set_mi_row_col(PictureControlSet* pcs, MacroBlockD* xd, SV1_TileInfo* tile, int mi_row, int bh, int mi_col,
                        int bw, uint32_t mi_stride, int mi_rows, int mi_cols) {
    xd->mb_to_top_edge    = -((mi_row * MI_SIZE) * 8);
    xd->mb_to_bottom_edge = ((mi_rows - bh - mi_row) * MI_SIZE) * 8;
    xd->mb_to_left_edge   = -((mi_col * MI_SIZE) * 8);
    xd->mb_to_right_edge  = ((mi_cols - bw - mi_col) * MI_SIZE) * 8;

    xd->mi_stride = mi_stride;

    // Are edges available for intra prediction?
    xd->up_available     = (mi_row > tile->mi_row_start);
    xd->left_available   = (mi_col > tile->mi_col_start);
    const int32_t offset = mi_row * mi_stride + mi_col;
    xd->mi               = pcs->mi_grid_base + offset;

    if (xd->up_available) {
        xd->above_mbmi = xd->mi[-xd->mi_stride];
    } else {
        xd->above_mbmi = NULL;
    }

    if (xd->left_available) {
        xd->left_mbmi = xd->mi[-1];
    } else {
        xd->left_mbmi = NULL;
    }

    xd->n8_h        = bh;
    xd->n8_w        = bw;
    xd->is_sec_rect = 0;
    if (xd->n8_w < xd->n8_h) {
        // Only mark is_sec_rect as 1 for the last block.
        // For SV1_PARTITION_VERT_4, it would be (0, 0, 0, 1);
        // For other partitions, it would be (0, 1).
        if (!((mi_col + xd->n8_w) & (xd->n8_h - 1))) {
            xd->is_sec_rect = 1;
        }
    }

    if (xd->n8_w > xd->n8_h) {
        if (mi_row & (xd->n8_w - 1)) {
            xd->is_sec_rect = 1;
        }
    }
}

static INLINE int svt_aom_get_segment_id(Av1Common* cm, const uint8_t* segment_ids, BlockSize bsize, int mi_row,
                                         int mi_col) {
    const int mi_offset = mi_row * cm->mi_cols + mi_col;
    const int bw        = SV1_mi_size_wide[bsize];
    const int bh        = SV1_mi_size_high[bsize];
    const int xmis      = AOMMIN(cm->mi_cols - mi_col, bw);
    const int ymis      = AOMMIN(cm->mi_rows - mi_row, bh);
    int       x, y, segment_id = MAX_SEGMENTS;

    for (y = 0; y < ymis; ++y) {
        for (x = 0; x < xmis; ++x) {
            segment_id = AOMMIN(segment_id, segment_ids[mi_offset + y * cm->mi_cols + x]);
        }
    }

    assert(segment_id >= 0 && segment_id < MAX_SEGMENTS);
    return segment_id;
}

int svt_av2_get_spatial_seg_prediction(PictureControlSet* pcs, MacroBlockD* xd, uint32_t blk_org_x, uint32_t blk_org_y,
                                       int* cdf_index) {
    int prev_ul = -1; // top left segment_id
    int prev_l  = -1; // left segment_id
    int prev_u  = -1; // top segment_id

    uint32_t                 mi_col           = blk_org_x >> MI_SIZE_LOG2;
    uint32_t                 mi_row           = blk_org_y >> MI_SIZE_LOG2;
    bool                     left_available   = xd->left_available;
    bool                     up_available     = xd->up_available;
    Av1Common*               cm               = pcs->ppcs->av1_cm;
    SegmentationNeighborMap* segmentation_map = pcs->segmentation_neighbor_map;

    //    SVT_LOG("Left available = %d, Up Available = %d ", left_available, up_available);

    if ((up_available) && (left_available)) {
        prev_ul = svt_aom_get_segment_id(cm, segmentation_map->data, SV1_BLOCK_4X4, mi_row - 1, mi_col - 1);
    }

    if (up_available) {
        prev_u = svt_aom_get_segment_id(cm, segmentation_map->data, SV1_BLOCK_4X4, mi_row - 1, mi_col - 0);
    }

    if (left_available) {
        prev_l = svt_aom_get_segment_id(cm, segmentation_map->data, SV1_BLOCK_4X4, mi_row - 0, mi_col - 1);
    }

    // Pick CDF index based on number of matching/out-of-bounds segment IDs.
    if (prev_ul < 0 || prev_u < 0 || prev_l < 0) { /* Edge case */
        *cdf_index = 0;
    } else if ((prev_ul == prev_u) && (prev_ul == prev_l)) {
        *cdf_index = 2;
    } else if ((prev_ul == prev_u) || (prev_ul == prev_l) || (prev_u == prev_l)) {
        *cdf_index = 1;
    } else {
        *cdf_index = 0;
    }

    // If 2 or more are identical returns that as predictor, otherwise prev_l.
    if (prev_u == -1) { // edge case
        return prev_l == -1 ? 0 : prev_l;
    }
    if (prev_l == -1) { // edge case
        return prev_u;
    }
    return (prev_ul == prev_u) ? prev_u : prev_l;
}

int svt_av2_neg_interleave(int x, int ref, int max) {
    assert(x < max);
    const int diff = x - ref;
    if (!ref) {
        return x;
    }
    if (ref >= (max - 1)) {
        return -x + max - 1;
    }
    if (2 * ref < max) {
        if (abs(diff) <= ref) {
            return diff > 0 ? (diff << 1) - 1 : ((-diff) << 1);
        }
        return x;
    } else {
        if (abs(diff) < (max - ref)) {
            return diff > 0 ? (diff << 1) - 1 : ((-diff) << 1);
        }
        return (max - x) - 1;
    }
}

void svt_av2_update_segmentation_map(PictureControlSet* pcs, BlockSize bsize, uint32_t blk_org_x, uint32_t blk_org_y,
                                     uint8_t segment_id) {
    Av1Common* cm          = pcs->ppcs->av1_cm;
    uint8_t*   segment_ids = pcs->segmentation_neighbor_map->data;
    uint32_t   mi_col      = blk_org_x >> MI_SIZE_LOG2;
    uint32_t   mi_row      = blk_org_y >> MI_SIZE_LOG2;
    const int  mi_offset   = mi_row * cm->mi_cols + mi_col;
    const int  bw          = SV1_mi_size_wide[bsize];
    const int  bh          = SV1_mi_size_high[bsize];
    const int  xmis        = AOMMIN((int)(cm->mi_cols - mi_col), bw);
    const int  ymis        = AOMMIN((int)(cm->mi_rows - mi_row), bh);
    int        x, y;

    for (y = 0; y < ymis; ++y) {
        for (x = 0; x < xmis; ++x) {
            segment_ids[mi_offset + y * cm->mi_cols + x] = segment_id;
        }
    }
}

int svt_aom_is_interintra_allowed(const MbModeInfo* mbmi) {
    return svt_aom_is_interintra_allowed_bsize(mbmi->bsize) &&
        svt_aom_is_interintra_allowed_mode(mbmi->block_mi.mode) &&
        svt_aom_is_interintra_allowed_ref(mbmi->block_mi.ref_frame);
}

int svt_aom_is_interintra_wedge_used(BlockSize bsize);

static AVM_INLINE void write_intra_uv_mode(MACROBLOCKD* const xd, CFL_ALLOWED_TYPE cfl_allowed, avm_writer* w) {
    UNUSED(cfl_allowed);
    FRAME_CONTEXT*      ec_ctx = xd->tile_ctx;
    MB_MODE_INFO* const mbmi   = xd->mi[0];
    //if (cfl_allowed) {
    //    const int cfl_ctx = get_cfl_ctx(xd);
    //    avm_write_symbol(w, mbmi->uv_mode == UV_CFL_PRED, ec_ctx->cfl_cdf[cfl_ctx],
    //        2);
    //    if (mbmi->uv_mode == UV_CFL_PRED) return;
    //}

    const int uv_mode_idx = mbmi->uv_mode_idx;
    assert(uv_mode_idx >= 0 && uv_mode_idx < UV_INTRA_MODES);
    const int context      = 0; // av2_is_directional_mode(mbmi->mode) ? 1 : 0;
    int       mode_set_low = AVMMIN(uv_mode_idx, CHROMA_INTRA_MODE_INDEX_COUNT - 1);
    avm_write_symbol(w, mode_set_low, ec_ctx->uv_mode_cdf[context], CHROMA_INTRA_MODE_INDEX_COUNT);
    if (mode_set_low == (CHROMA_INTRA_MODE_INDEX_COUNT - 1)) {
        avm_write_literal(w, uv_mode_idx - mode_set_low, 3);
    }
}

// write mode set index and mode index in set for y component
static AVM_INLINE void write_intra_luma_mode(MACROBLOCKD* const xd, avm_writer* w) {
    FRAME_CONTEXT*      ec_ctx   = xd->tile_ctx;
    MB_MODE_INFO* const mbmi     = xd->mi[0];
    const int           mode_idx = mbmi->y_mode_idx;
    assert(mode_idx >= 0 && mode_idx < LUMA_MODE_COUNT);
    assert(mbmi->joint_y_mode_delta_angle >= 0 && mbmi->joint_y_mode_delta_angle < LUMA_MODE_COUNT);
    if (mbmi->joint_y_mode_delta_angle < NON_DIRECTIONAL_MODES_COUNT) {
        assert(mbmi->joint_y_mode_delta_angle == mbmi->y_mode_idx);
    }
    const int context        = get_y_mode_idx_ctx(xd);
    int       mode_set_index = mode_idx < FIRST_MODE_COUNT ? 0 : 1;
    mode_set_index += ((mode_idx - FIRST_MODE_COUNT) / SECOND_MODE_COUNT);
    avm_write_symbol(w, mode_set_index, ec_ctx->y_mode_set_cdf, INTRA_MODE_SETS);
    if (mode_set_index == 0) {
        int mode_set_low = AVMMIN(mode_idx, LUMA_INTRA_MODE_INDEX_COUNT - 1);
        avm_write_symbol(w, mode_set_low, ec_ctx->y_mode_idx_cdf[context], LUMA_INTRA_MODE_INDEX_COUNT);
        if (mode_set_low == (LUMA_INTRA_MODE_INDEX_COUNT - 1)) {
            avm_write_symbol(
                w, mode_idx - mode_set_low, ec_ctx->y_mode_idx_offset_cdf[context], LUMA_INTRA_MODE_OFFSET_COUNT);
        }
    } else {
        avm_write_literal(w, mode_idx - FIRST_MODE_COUNT - (mode_set_index - 1) * SECOND_MODE_COUNT, 4);
    }
    if (mbmi->joint_y_mode_delta_angle < NON_DIRECTIONAL_MODES_COUNT) {
        assert(mbmi->joint_y_mode_delta_angle == mbmi->y_mode_idx);
    }
}

static AVM_INLINE void write_intra_prediction_modes(const AV2_COMMON* const cm, MACROBLOCKD* const xd, int is_keyframe,
                                                    avm_writer* w) {
    UNUSED(is_keyframe);
    //const AV2_COMMON* const cm = &cpi->common;
    //MACROBLOCK* const x = &cpi->td.mb;
    //MACROBLOCKD* const xd = &x->e_mbd;
    //FRAME_CONTEXT* ec_ctx = xd->tile_ctx;
    //const MB_MODE_INFO* const mbmi = xd->mi[0];
    //const PREDICTION_MODE mode = mbmi->mode;
    //const BLOCK_SIZE bsize = mbmi->sb_type[xd->tree_type == CHROMA_PART];

    // Y mode.
    if (xd->tree_type != CHROMA_PART) {
        //if (xd->lossless[mbmi->segment_id]) {
        //    write_dpcm_index(ec_ctx, mbmi->use_dpcm_y, w);
        //}
        //if (xd->lossless[mbmi->segment_id]) {
        //    if (mbmi->use_dpcm_y == 0) {
        //        write_intra_luma_mode(xd, w);
        //    }
        //    else {
        //        write_dpcm_vert_horz_mode(ec_ctx, mbmi->dpcm_mode_y, w);
        //    }
        //}
        //else {
        write_intra_luma_mode(xd, w);
        //}

        //if (allow_fsc_intra(cm, bsize, mbmi) && xd->tree_type != CHROMA_PART) {
        //    avm_cdf_prob* fsc_cdf = get_fsc_mode_cdf(xd, bsize, is_keyframe);
        //    write_fsc_mode(mbmi->fsc_mode[xd->tree_type == CHROMA_PART], w, fsc_cdf);
        //}

        //// Encoding reference line index
        //if (cm->seq_params.enable_mrls && av2_is_directional_mode(mode)) {
        //    if (xd->lossless[mbmi->segment_id]) {
        //        if (mbmi->use_dpcm_y == 0) {
        //            write_mrl_index(ec_ctx, xd->neighbors[0], xd->neighbors[1],
        //                mbmi->mrl_index, w);
        //            if (mbmi->mrl_index) {
        //                write_multi_line_mrl(ec_ctx, xd->neighbors[0], xd->neighbors[1],
        //                    mbmi->multi_line_mrl, w);
        //            }
        //        }
        //    }
        //    else {
        //        write_mrl_index(ec_ctx, xd->neighbors[0], xd->neighbors[1],
        //            mbmi->mrl_index, w);
        //        if (mbmi->mrl_index) {
        //            write_multi_line_mrl(ec_ctx, xd->neighbors[0], xd->neighbors[1],
        //                mbmi->multi_line_mrl, w);
        //        }
        //    }
        //}
    }

    // UV mode and UV angle delta.
    if (!cm->seq_params.monochrome && xd->is_chroma_ref && xd->tree_type != LUMA_PART) {
        //const UV_PREDICTION_MODE uv_mode = mbmi->uv_mode;
        //if (xd->lossless[mbmi->segment_id]) {
        //    write_dpcm_uv_index(ec_ctx, mbmi->use_dpcm_uv, w);
        //    if (mbmi->use_dpcm_uv == 0) {
        //        write_intra_uv_mode(
        //            xd,
        //            is_cfl_allowed(cm->seq_params.enable_cfl_intra, xd) ||
        //            is_mhccp_allowed(cm, xd),
        //            w);
        //    }
        //    else {
        //        write_dpcm_uv_vert_horz_mode(ec_ctx, mbmi->dpcm_mode_uv, w);
        //    }
        //}
        //else {
        write_intra_uv_mode(xd,
                            0,
                            //is_cfl_allowed(cm->seq_params.enable_cfl_intra, xd) ||
                            //is_mhccp_allowed(cm, xd),
                            w);
        //}

        //if (uv_mode == UV_CFL_PRED) {
        //    if (is_mhccp_allowed(cm, xd)) {
        //        if (cm->seq_params.enable_cfl_intra)
        //            write_cfl_mhccp_switch(ec_ctx, mbmi->cfl_idx == CFL_MULTI_PARAM, w);
        //        if (mbmi->cfl_idx != CFL_MULTI_PARAM) {
        //            write_cfl_index(ec_ctx, mbmi->cfl_idx, w);
        //        }
        //    }
        //    else if (cm->seq_params.enable_cfl_intra) {
        //        write_cfl_index(ec_ctx, mbmi->cfl_idx, w);
        //    }
        //    if (mbmi->cfl_idx == CFL_MULTI_PARAM) {
        //        const uint8_t mh_size_group = svt_size_group_lookup[bsize];
        //        avm_cdf_prob* mh_dir_cdf = ec_ctx->filter_dir_cdf[mh_size_group];
        //        write_mh_dir(mh_dir_cdf, mbmi->mh_dir, w);
        //    }
        //    if (mbmi->cfl_idx == 0)
        //        write_cfl_alphas(ec_ctx, mbmi->cfl_alpha_idx, mbmi->cfl_alpha_signs, w);
        //}
    }
    //// Palette.
    //if (av2_allow_palette(PLANE_TYPE_Y, cm->features.allow_screen_content_tools,
    //    bsize)) {
    //    write_palette_mode_info(cm, xd, mbmi, w);
    //}
    //// Intra ML prediction
    //write_intra_dip_mode_info(cm, xd, mbmi, w);
}

static AVM_INLINE void write_mb_modes_kf(AV2_COMMON* const cm, MACROBLOCKD* xd,
                                         /*const MB_MODE_INFO_EXT_FRAME* mbmi_ext_frame,*/ avm_writer* w) {
    //AV2_COMMON* const cm = &cpi->common;
    //FRAME_CONTEXT* ec_ctx = xd->tile_ctx;
    //const struct segmentation* const seg = &cm->seg;
    //struct segmentation_probs* const segp = &ec_ctx->seg;
    //const MB_MODE_INFO* const mbmi = xd->mi[0];

    //if (seg->segid_preskip && xd->tree_type != CHROMA_PART)
    //    write_segment_id(cpi, mbmi, w, seg, segp, 0);

    //if (av2_allow_intrabc(cm, xd, mbmi->sb_type[xd->tree_type == CHROMA_PART]) &&
    //    xd->tree_type != CHROMA_PART) {
    //    const int use_intrabc = is_intrabc_block(mbmi, xd->tree_type);
    //    if (xd->tree_type == CHROMA_PART) assert(use_intrabc == 0);
    //    const int intrabc_ctx = get_intrabc_ctx(xd);
    //    avm_write_symbol(w, use_intrabc, ec_ctx->intrabc_cdf[intrabc_ctx], 2);
    //}

    //int skip = 0;
    //if (is_intrabc_block(mbmi, xd->tree_type)) {
    //    skip = write_skip(cm, xd, mbmi->segment_id, mbmi, w);
    //}

    //if (!seg->segid_preskip && seg->update_map && xd->tree_type != CHROMA_PART)
    //    write_segment_id(cpi, mbmi, w, seg, segp, skip);

    //if (xd->tree_type != CHROMA_PART) write_gdf(cm, xd, w);

    //if (xd->tree_type != CHROMA_PART) write_cdef(cm, xd, w, skip);

    //if (cm->seq_params.enable_ccso && xd->tree_type != CHROMA_PART)
    //    write_ccso(cm, xd, w);

    //if (xd->tree_type != CHROMA_PART) write_delta_q_params(cpi, skip, w);
    //assert(IMPLIES(xd->lossless[mbmi->segment_id],
    //    !cpi->common.delta_q_info.delta_q_present_flag));
    //const int seg_qindex =
    //    av2_get_qindex(&cm->seg, mbmi->segment_id,
    //        cpi->common.delta_q_info.delta_q_present_flag
    //        ? xd->current_base_qindex
    //        : cpi->common.quant_params.base_qindex,
    //        cm->seq_params.bit_depth);
    //get_qindex_with_offsets(cm, seg_qindex,
    //    ((MB_MODE_INFO*)mbmi)->final_qindex_dc,
    //    ((MB_MODE_INFO*)mbmi)->final_qindex_ac);
    //#ifndef NDEBUG
    //    const CommonQuantParams* const quant_params = &cm->quant_params;
    //    for (int k = 0; k < av2_num_planes(cm); k++) {
    //        assert(IMPLIES(
    //            xd->lossless[mbmi->segment_id],
    //            mbmi->final_qindex_dc[k] == 0 && mbmi->final_qindex_ac[k] == 0));
    //        assert(
    //            IMPLIES(!cpi->common.delta_q_info.delta_q_present_flag && !seg->enabled,
    //                mbmi->final_qindex_dc[k] == cm->quant_params.base_qindex &&
    //                mbmi->final_qindex_ac[k] == cm->quant_params.base_qindex));
    //
    //        if (cpi->common.delta_q_info.delta_q_present_flag) {
    //            const int dc_delta_q = k == 0 ? quant_params->y_dc_delta_q
    //                : (k == 1 ? quant_params->u_dc_delta_q
    //                    : quant_params->v_dc_delta_q);
    //            const int ac_delta_q = k == 0 ? 0
    //                : (k == 1 ? quant_params->u_ac_delta_q
    //                    : quant_params->v_ac_delta_q);
    //            assert(mbmi->final_qindex_dc[k] ==
    //                av2_q_clamped(seg_qindex, dc_delta_q,
    //                    k == 0 ? cm->seq_params.base_y_dc_delta_q
    //                    : cm->seq_params.base_uv_dc_delta_q,
    //                    cm->seq_params.bit_depth));
    //
    //            assert(mbmi->final_qindex_ac[k] ==
    //                av2_q_clamped(seg_qindex, ac_delta_q,
    //                    k == 0 ? 0 : cm->seq_params.base_uv_ac_delta_q,
    //                    cm->seq_params.bit_depth));
    //        }
    //    }
    //#endif  // NDEBUG
    //
    //    if (av2_allow_intrabc(cm, xd, mbmi->sb_type[xd->tree_type == CHROMA_PART]) &&
    //        xd->tree_type != CHROMA_PART) {
    //        write_intrabc_info(cm->features.max_bvp_drl_bits, cm, xd, mbmi_ext_frame,
    //            w);
    //        if (is_intrabc_block(mbmi, xd->tree_type)) return;
    //    }

    write_intra_prediction_modes(cm, xd, 1, w);
}
static int write_skip(const AV2_COMMON *cm, const MACROBLOCKD *xd,
                      int segment_id, const MB_MODE_INFO *mi, avm_writer *w) {
  if (segfeature_active(&cm->seg, segment_id, SEG_LVL_SKIP)) {
    return 1;
  } else {
    const int skip_txfm = mi->skip_txfm[xd->tree_type == CHROMA_PART];
    const int ctx = av2_get_skip_txfm_context(xd);
    FRAME_CONTEXT *ec_ctx = xd->tile_ctx;
    avm_write_symbol(w, skip_txfm, ec_ctx->skip_txfm_cdfs[ctx], 2);
    return skip_txfm;
  }
}
// The mode info data structure has a one element border above and to the
// left of the entries corresponding to real macroblocks.
// The prediction flags in these dummy entries are initialized to 0.
// 0 - inter/inter, inter/--, --/inter, --/--
// 1 - intra/inter, inter/intra
// 2 - intra/--, --/intra
// 3 - intra/intra
int av2_get_intra_inter_context(const MACROBLOCKD *xd) {
  const MB_MODE_INFO *const neighbor0 = xd->neighbors_line_buffer[0];
  const MB_MODE_INFO *const neighbor1 = xd->neighbors_line_buffer[1];

  if (neighbor0 && neighbor1) {  // both neighbors available
    const int is_neighbor0_intra = !is_inter_block(neighbor0, xd->tree_type);
    const int is_neighbor1_intra = !is_inter_block(neighbor1, xd->tree_type);
    return is_neighbor0_intra && is_neighbor1_intra
               ? 3
               : is_neighbor0_intra || is_neighbor1_intra;
  } else if (neighbor0 || neighbor1) {  // one neighbor available
    const MB_MODE_INFO *const neighbor = neighbor0 ? neighbor0 : neighbor1;
    return 2 * !is_inter_block(neighbor, xd->tree_type);
  } else {
    return 0;
  }
}
static AVM_INLINE void write_is_inter(const AV2_COMMON *cm,
                                      const MACROBLOCKD *xd, int segment_id,
                                      avm_writer *w, const int is_inter) {
  MB_MODE_INFO *const mbmi = xd->mi[0];
  if (mbmi->sb_type[PLANE_TYPE_Y] == BLOCK_4X4) {
    assert(!is_inter);
    return;
  }
  if (mbmi->region_type == INTRA_REGION) return;
  if (segfeature_active(&cm->seg, segment_id, SEG_LVL_GLOBALMV)) {
    assert(is_inter);
    return;
  }
  if (mbmi->tree_type == SHARED_PART &&
      mbmi->region_type == MIXED_INTER_INTRA_REGION &&
      mbmi->chroma_ref_info.offset_started) {
    assert(is_inter);
    return;
  }
  const int ctx = av2_get_intra_inter_context(xd);
  FRAME_CONTEXT *ec_ctx = xd->tile_ctx;
  avm_write_symbol(w, is_inter, ec_ctx->intra_inter_cdf[ctx], 2);
}

static AVM_INLINE void pack_inter_mode_mvs(AV2_COMMON* const cm, MACROBLOCKD* xd, avm_writer *w) {
  FRAME_CONTEXT *ec_ctx = xd->tile_ctx;
  const struct segmentation *const seg = &cm->seg;
  struct segmentation_probs *const segp = &ec_ctx->seg;
  MB_MODE_INFO *mbmi = xd->mi[0];
  //const MB_MODE_INFO_EXT_FRAME *const mbmi_ext_frame = x->mbmi_ext_frame;
  const PREDICTION_MODE mode = mbmi->mode;
  const int segment_id = mbmi->segment_id;
  const BLOCK_SIZE bsize = mbmi->sb_type[PLANE_TYPE_Y];
  //const MvSubpelPrecision pb_mv_precision = mbmi->pb_mv_precision;

  const int is_intrabc = is_intrabc_block(mbmi, xd->tree_type);
  const int is_inter = is_inter_block(mbmi, xd->tree_type) && !is_intrabc;
  const int is_compound = has_second_ref(mbmi);

  assert(IMPLIES(bsize == BLOCK_4X4, !is_inter && !mbmi->skip_mode));
//   if (xd->tree_type != CHROMA_PART)
//     write_inter_segment_id(cpi, w, seg, segp, 0, 1);

  //write_skip_mode(cm, xd, mbmi, w);

  if (!mbmi->skip_mode) {
    write_is_inter(cm, xd, mbmi->segment_id, w, is_inter);

    // if (!is_inter && av2_allow_intrabc(cm, xd, bsize) &&
    //     xd->tree_type != CHROMA_PART) {
    //   const int use_intrabc = is_intrabc_block(mbmi, xd->tree_type);
    //   if (xd->tree_type == CHROMA_PART) assert(use_intrabc == 0);
    //   const int intrabc_ctx = get_intrabc_ctx(xd);
    //   avm_write_symbol(w, use_intrabc, ec_ctx->intrabc_cdf[intrabc_ctx], 2);
    // }
  }

  int skip = 0;
  if (is_inter || (!is_inter && is_intrabc_block(mbmi, xd->tree_type))) {
    skip = write_skip(cm, xd, segment_id, mbmi, w);
    // if (!skip && !bru_is_sb_active(cm, xd->mi_col, xd->mi_row)) {
    // //   avm_internal_error(&cm->error, AVM_CODEC_ERROR,
    // //                      "Invalid BRU skip_txfm: only active SB has transform");
    //     assert(0);
    // }
  }

//   if (xd->tree_type != CHROMA_PART)
//     write_inter_segment_id(cpi, w, seg, segp, skip, 0);

  // check BRU inter prediction motion vector
  // if (is_inter && !bru_is_valid_inter(cm, xd)) {
  //   // avm_internal_error(&cm->error, AVM_CODEC_ERROR,
  //   //                    "Invalid BRU inter prediction");
  //   assert(0);
  // }

  //if (xd->tree_type != CHROMA_PART) write_gdf(cm, xd, w);

  //if (xd->tree_type != CHROMA_PART) write_cdef(cm, xd, w, skip);

  //if (cm->seq_params.enable_ccso && xd->tree_type != CHROMA_PART)
  // write_ccso(cm, xd, w);

//   if (xd->tree_type != CHROMA_PART) write_delta_q_params(cpi, skip, w);

//   assert(IMPLIES(xd->lossless[mbmi->segment_id],
//                  !cpi->common.delta_q_info.delta_q_present_flag));

  const int seg_qindex =
      av2_get_qindex(&cm->seg, mbmi->segment_id,
                     cm->delta_q_info.delta_q_present_flag
                         ? xd->current_base_qindex
                         : cm->quant_params.base_qindex,
                     cm->seq_params.bit_depth);
  get_qindex_with_offsets(cm, seg_qindex,
                          ((MB_MODE_INFO *)mbmi)->final_qindex_dc,
                          ((MB_MODE_INFO *)mbmi)->final_qindex_ac);

#if 0//ndef NDEBUG
  const CommonQuantParams *const quant_params = &cm->quant_params;
  for (int k = 0; k < av2_num_planes(cm); k++) {
    assert(IMPLIES(
        xd->lossless[mbmi->segment_id],
        mbmi->final_qindex_dc[k] == 0 && mbmi->final_qindex_ac[k] == 0));

    assert(
        IMPLIES(!cpi->common.delta_q_info.delta_q_present_flag && !seg->enabled,
                mbmi->final_qindex_dc[k] == cm->quant_params.base_qindex &&
                    mbmi->final_qindex_ac[k] == cm->quant_params.base_qindex));

    if (cpi->common.delta_q_info.delta_q_present_flag) {
      const int dc_delta_q = k == 0 ? quant_params->y_dc_delta_q
                                    : (k == 1 ? quant_params->u_dc_delta_q
                                              : quant_params->v_dc_delta_q);
      const int ac_delta_q = k == 0 ? 0
                                    : (k == 1 ? quant_params->u_ac_delta_q
                                              : quant_params->v_ac_delta_q);
      assert(mbmi->final_qindex_dc[k] ==
             av2_q_clamped(seg_qindex, dc_delta_q,
                           k == 0 ? cm->seq_params.base_y_dc_delta_q
                                  : cm->seq_params.base_uv_dc_delta_q,
                           cm->seq_params.bit_depth));

      assert(mbmi->final_qindex_ac[k] ==
             av2_q_clamped(seg_qindex, ac_delta_q,
                           k == 0 ? 0 : cm->seq_params.base_uv_ac_delta_q,
                           cm->seq_params.bit_depth));
    }
  }
#endif  // NDEBUG

//   assert(IMPLIES(mbmi->refinemv_flag,
//                  mbmi->skip_mode ? is_refinemv_allowed_skip_mode(cm, mbmi)
//                                  : is_refinemv_allowed(cm, mbmi, bsize)));
//   if (mbmi->refinemv_flag && switchable_refinemv_flag(cm, mbmi)) {
//     assert(mbmi->interinter_comp.type == COMPOUND_AVERAGE);
//     assert(mbmi->comp_group_idx == 0);
//     assert(mbmi->bawp_flag[0] == 0);
//   }
//   assert(IMPLIES(mbmi->refinemv_flag, mbmi->cwp_idx == CWP_EQUAL));
//   // Just for debugging purpose
//   if (mbmi->mode == WARPMV) {
//     assert(mbmi->skip_mode == 0);
//     assert(mbmi->motion_mode == WARP_DELTA);
//     assert(get_ref_mv_idx(mbmi, 0) == 0);
//     assert(get_ref_mv_idx(mbmi, 1) == 0);
//     assert(!is_tip_ref_frame(mbmi->ref_frame[0]));
//     assert(is_inter);
//     assert(!have_drl_index(mode));
//     assert(mbmi->pb_mv_precision == mbmi->max_mv_precision);
//     assert(mbmi->bawp_flag[0] == 0);
//   }

//   if (!is_inter && av2_allow_intrabc(cm, xd, bsize) &&
//       xd->tree_type != CHROMA_PART) {
//     write_intrabc_info(cm->features.max_bvp_drl_bits, cm, xd, mbmi_ext_frame,
//                        w);
//     if (is_intrabc_block(mbmi, xd->tree_type)) return;
//   }

  if (mbmi->skip_mode) {
    // av2_collect_neighbors_ref_counts(xd);
    // write_drl_idx(cm->features.max_drl_bits, mbmi_ext_frame->mode_context,
    //               ec_ctx, mbmi, mbmi_ext_frame, w);
    return;
  }
  if (!is_inter) {
    write_intra_prediction_modes(cm,xd, mbmi->region_type == INTRA_REGION, w);
  } else {
    // int16_t mode_ctx;

    // av2_collect_neighbors_ref_counts(xd);

    // if (is_tip_allowed(cm, xd)) {
    //   const int tip_ctx = get_tip_ctx(xd);
    //   avm_write_symbol(w, is_tip_ref_frame(mbmi->ref_frame[0]),
    //                    ec_ctx->tip_cdf[tip_ctx], 2);
    // }

    // if (!is_tip_ref_frame(mbmi->ref_frame[0])) write_ref_frames(cm, xd, w);

    // mode_ctx =
    //     mode_context_analyzer(mbmi_ext_frame->mode_context, mbmi->ref_frame);

    // const int jmvd_base_ref_list = get_joint_mvd_base_ref_list(cm, mbmi);

    // // If segment skip is not enabled code the mode.
    // if (!segfeature_active(seg, segment_id, SEG_LVL_SKIP)) {
    //   if (is_inter_compound_mode(mode))
    //     write_inter_compound_mode(xd, w, mode, cm, mbmi, mode_ctx);
    //   else if (is_inter_singleref_mode(mode))
    //     write_inter_mode(w, mode, ec_ctx, mode_ctx, cm, xd, mbmi, bsize);

    //   if (cm->seq_params.enable_adaptive_mvd && allow_amvd_mode(mode)) {
    //     int amvd_index = amvd_mode_to_index(mbmi->mode);
    //     assert(amvd_index >= 0);
    //     int amvd_ctx = get_amvd_context(xd);
    //     avm_write_symbol(w, mbmi->use_amvd,
    //                      ec_ctx->amvd_mode_cdf[amvd_index][amvd_ctx], 2);
    //   }
    //   if (cm->features.enable_bawp &&
    //       av2_allow_bawp(cm, mbmi, xd->mi_row, xd->mi_col)) {
    //     avm_write_symbol(w, mbmi->bawp_flag[0] > 0, xd->tile_ctx->bawp_cdf[0],
    //                      2);
    //     if (mbmi->bawp_flag[0] > 0 && av2_allow_explicit_bawp(mbmi)) {
    //       const int ctx_index =
    //           (mbmi->mode == NEARMV)
    //               ? 0
    //               : ((mbmi->mode == NEWMV && mbmi->use_amvd) ? 1 : 2);
    //       avm_write_symbol(w, mbmi->bawp_flag[0] > 1,
    //                        xd->tile_ctx->explicit_bawp_cdf[ctx_index], 2);
    //       if (mbmi->bawp_flag[0] > 1) {
    //         avm_write_symbol(w, mbmi->bawp_flag[0] - 2,
    //                          xd->tile_ctx->explicit_bawp_scale_cdf,
    //                          EXPLICIT_BAWP_SCALE_CNT);
    //       }
    //     }
    //   }

    //   if (!cm->seq_params.monochrome && xd->is_chroma_ref &&
    //       mbmi->bawp_flag[0]) {
    //     avm_write_symbol(w, mbmi->bawp_flag[1] == 1, xd->tile_ctx->bawp_cdf[1],
    //                      2);
    //   } else {
    //     assert(mbmi->bawp_flag[1] == 0);
    //   }

    //   if (is_motion_variation_allowed_bsize(mbmi->sb_type[PLANE_TYPE_Y],
    //                                         xd->mi_row, xd->mi_col) &&
    //       !is_tip_ref_frame(mbmi->ref_frame[0]) && !mbmi->skip_mode &&
    //       (!has_second_ref(mbmi) ||
    //        is_compound_warp_causal_allowed(cm, xd, mbmi))) {
    //     int pts[SAMPLES_ARRAY_SIZE], pts_inref[SAMPLES_ARRAY_SIZE];
    //     mbmi->num_proj_ref[0] = mbmi->num_proj_ref[1] = 0;
    //     mbmi->num_proj_ref[0] = av2_findSamples(cm, xd, pts, pts_inref, 0);
    //     if (has_second_ref(mbmi))
    //       mbmi->num_proj_ref[1] = av2_findSamples(cm, xd, pts, pts_inref, 1);
    //   }
    //   write_motion_mode(cm, xd, mbmi, mbmi_ext_frame, w);
    //   if (mbmi->motion_mode == WARP_DELTA)
    //     write_warp_ref_idx(xd->tile_ctx, mbmi, w);

    //   if (allow_warpmv_with_mvd_coding(cm, mbmi)) {
    //     write_warpmv_with_mvd_flag(xd->tile_ctx, mbmi, w);
    //   } else {
    //     assert(mbmi->warpmv_with_mvd_flag == 0);
    //   }

    //   write_jmvd_scale_mode(xd, w, mbmi);
    //   int max_drl_bits = cm->features.max_drl_bits;
    //   if (have_drl_index(mode)) {
    //     write_drl_idx(max_drl_bits, mbmi_ext_frame->mode_context, ec_ctx, mbmi,
    //                   mbmi_ext_frame, w);
    //   } else {
    //     assert(get_ref_mv_idx(mbmi, 0) == 0);
    //     assert(get_ref_mv_idx(mbmi, 1) == 0);
    //   }
    //   if (is_pb_mv_precision_active(cm, mbmi, bsize)) {
    //     write_pb_mv_precision(cm, xd, w);
    //   }
    // }
    // MV mv_diff[2] = { kZeroMv, kZeroMv };
    // const int is_adaptive_mvd = enable_adaptive_mvd_resolution(cm, mbmi);
    // int num_signaled_mvd = 0;
    // int start_signaled_mvd_idx = 0;
    // if (mbmi->mode == WARPMV && mbmi->warpmv_with_mvd_flag) {
    //   nmv_context *nmvc = &ec_ctx->nmvc;
    //   WarpedMotionParams ref_warp_model =
    //       x->mbmi_ext_frame->warp_param_stack[mbmi->warp_ref_idx].wm_params;
    //   int_mv ref_mv =
    //       get_mv_from_wrl(xd, &ref_warp_model, mbmi->pb_mv_precision, bsize,
    //                       xd->mi_col, xd->mi_row);
    //   num_signaled_mvd = 1;
    //   start_signaled_mvd_idx = 0;

    //   get_mvd_from_ref_mv(mbmi->mv[0].as_mv, ref_mv.as_mv, is_adaptive_mvd,
    //                       pb_mv_precision, &mv_diff[0]);
    //   av2_encode_mv(cpi, mbmi->mv[0].as_mv, w, nmvc, mv_diff[0],
    //                 pb_mv_precision, is_adaptive_mvd);

    // } else {
    //   if (have_newmv_in_each_reference(mode)) {
    //     num_signaled_mvd = 1 + is_compound;
    //     start_signaled_mvd_idx = 0;
    //     for (ref = 0; ref < 1 + is_compound; ++ref) {
    //       nmv_context *nmvc = &ec_ctx->nmvc;
    //       int_mv ref_mv = get_ref_mv(x, ref);

    //       get_mvd_from_ref_mv(mbmi->mv[ref].as_mv, ref_mv.as_mv,
    //                           is_adaptive_mvd, pb_mv_precision, &mv_diff[ref]);
    //       av2_encode_mv(cpi, mbmi->mv[ref].as_mv, w, nmvc, mv_diff[ref],
    //                     pb_mv_precision, is_adaptive_mvd);
    //     }
    //   } else if (mode == NEAR_NEWMV || mode == NEAR_NEWMV_OPTFLOW ||
    //              (is_joint_mvd_coding_mode(mode) && jmvd_base_ref_list == 1)) {
    //     nmv_context *nmvc = &ec_ctx->nmvc;
    //     int_mv ref_mv = get_ref_mv(x, 1);

    //     num_signaled_mvd = 1;
    //     start_signaled_mvd_idx = 1;
    //     get_mvd_from_ref_mv(mbmi->mv[1].as_mv, ref_mv.as_mv, is_adaptive_mvd,
    //                         pb_mv_precision, &mv_diff[1]);
    //     av2_encode_mv(cpi, mbmi->mv[1].as_mv, w, nmvc, mv_diff[1],
    //                   pb_mv_precision, is_adaptive_mvd);

    //   } else if (mode == NEW_NEARMV || mode == NEW_NEARMV_OPTFLOW ||
    //              (is_joint_mvd_coding_mode(mode) && jmvd_base_ref_list == 0)) {
    //     nmv_context *nmvc = &ec_ctx->nmvc;
    //     int_mv ref_mv = get_ref_mv(x, 0);
    //     num_signaled_mvd = 1;
    //     start_signaled_mvd_idx = 0;
    //     get_mvd_from_ref_mv(mbmi->mv[0].as_mv, ref_mv.as_mv, is_adaptive_mvd,
    //                         pb_mv_precision, &mv_diff[0]);
    //     av2_encode_mv(cpi, mbmi->mv[0].as_mv, w, nmvc, mv_diff[0],
    //                   pb_mv_precision, is_adaptive_mvd);
    //   }
    // }

    // // Code sign in the second pass
    // if (num_signaled_mvd > 0) {
    //   int last_ref = -1;
    //   int last_comp = -1;
    //   uint16_t sum_mvd = 0;
    //   int precision_shift = MV_PRECISION_ONE_EIGHTH_PEL - pb_mv_precision;
    //   int th_for_num_nonzero = get_derive_sign_nzero_th(mbmi);
    //   uint8_t num_nonzero_mvd_comp = 0;
    //   uint8_t enable_sign_derive = 0;
    //   if (is_mvd_sign_derive_allowed(cm, xd, mbmi)) {
    //     for (ref = start_signaled_mvd_idx;
    //          ref < start_signaled_mvd_idx + num_signaled_mvd; ++ref) {
    //       assert(ref == 0 || ref == 1);
    //       for (int comp = 0; comp < 2; comp++) {
    //         int this_mvd_comp = comp == 0 ? mv_diff[ref].row : mv_diff[ref].col;
    //         if (this_mvd_comp) {
    //           last_ref = ref;
    //           last_comp = comp;
    //           sum_mvd = sum_mvd + (abs(this_mvd_comp) >> precision_shift);
    //           num_nonzero_mvd_comp++;
    //         }
    //       }
    //     }
    //     if (num_nonzero_mvd_comp >= th_for_num_nonzero) enable_sign_derive = 1;
    //   }

    //   for (ref = start_signaled_mvd_idx;
    //        ref < start_signaled_mvd_idx + num_signaled_mvd; ++ref) {
    //     assert(ref == 0 || ref == 1);
    //     for (int comp = 0; comp < 2; comp++) {
    //       int this_mvd_comp = comp == 0 ? mv_diff[ref].row : mv_diff[ref].col;
    //       if (enable_sign_derive && (ref == last_ref && comp == last_comp)) {
    //         assert((this_mvd_comp < 0) == (sum_mvd & 0x1));
    //         continue;
    //       }
    //       if (this_mvd_comp) {
    //         const int sign = this_mvd_comp < 0;
    //         avm_write_literal(w, sign, 1);
    //       }
    //     }
    //   }
    // }

    // if (mbmi->motion_mode == WARP_DELTA) {
    //   write_warp_delta(cm, xd, mbmi, mbmi_ext_frame, w);
    // }

    // if (allow_warp_inter_intra(mbmi)) {
    //   const int bsize_group = size_group_lookup[bsize];
    //   avm_write_symbol(w, mbmi->warp_inter_intra,
    //                    xd->tile_ctx->warp_interintra_cdf[bsize_group], 2);

    //   if (mbmi->warp_inter_intra) {
    //     avm_write_symbol(w, mbmi->interintra_mode,
    //                      xd->tile_ctx->interintra_mode_cdf[bsize_group],
    //                      INTERINTRA_MODES);
    //     if (av2_is_wedge_used(bsize)) {
    //       avm_write_symbol(w, mbmi->use_wedge_interintra,
    //                        xd->tile_ctx->wedge_interintra_cdf, 2);
    //       if (mbmi->use_wedge_interintra) {
    //         write_wedge_mode(w, xd->tile_ctx, bsize,
    //                          mbmi->interintra_wedge_index);
    //       }
    //     }
    //   }
    // }

    // if (!mbmi->skip_mode) {
    //   write_refinemv_flag(cm, xd, w, bsize);
    // }

    // // First write idx to indicate current compound inter prediction mode
    // // group Group A (0): dist_wtd_comp, compound_average Group B (1):
    // // interintra, compound_diffwtd, wedge

    // if (has_second_ref(mbmi) && mbmi->mode < NEAR_NEARMV_OPTFLOW &&
    //     (!mbmi->refinemv_flag || !switchable_refinemv_flag(cm, mbmi)) &&
    //     !is_joint_amvd_coding_mode(mbmi->mode, mbmi->use_amvd)) {
    //   const int masked_compound_used = is_any_masked_compound_used(bsize) &&
    //                                    cm->seq_params.enable_masked_compound;

    //   if (masked_compound_used) {
    //     const int ctx_comp_group_idx = get_comp_group_idx_context(cm, xd);
    //     avm_write_symbol(w, mbmi->comp_group_idx,
    //                      ec_ctx->comp_group_idx_cdf[ctx_comp_group_idx], 2);
    //   } else {
    //     assert(mbmi->comp_group_idx == 0);
    //   }

    //   if (mbmi->comp_group_idx == 0) {
    //     assert(mbmi->interinter_comp.type == COMPOUND_AVERAGE);
    //   } else {
    //     assert(cpi->common.current_frame.reference_mode != SINGLE_REFERENCE &&
    //            is_inter_compound_mode(mbmi->mode) &&
    //            (mbmi->motion_mode == SIMPLE_TRANSLATION ||
    //             is_compound_warp_causal_allowed(cm, xd, mbmi)));
    //     assert(masked_compound_used);
    //     // compound_diffwtd, wedge
    //     assert(mbmi->interinter_comp.type == COMPOUND_WEDGE ||
    //            mbmi->interinter_comp.type == COMPOUND_DIFFWTD);

    //     if (is_interinter_compound_used(COMPOUND_WEDGE, bsize)) {
    //       avm_write_symbol(w, mbmi->interinter_comp.type - COMPOUND_WEDGE,
    //                        ec_ctx->compound_type_cdf, MASKED_COMPOUND_TYPES);
    //     }

    //     if (mbmi->interinter_comp.type == COMPOUND_WEDGE) {
    //       assert(is_interinter_compound_used(COMPOUND_WEDGE, bsize));
    //       write_wedge_mode(w, ec_ctx, bsize, mbmi->interinter_comp.wedge_index);
    //       avm_write_bit(w, mbmi->interinter_comp.wedge_sign);
    //     } else {
    //       assert(mbmi->interinter_comp.type == COMPOUND_DIFFWTD);
    //       avm_write_literal(w, mbmi->interinter_comp.mask_type,
    //                         MAX_DIFFWTD_MASK_BITS);
    //     }
    //   }
    // }
    // if (cm->features.enable_cwp && is_cwp_allowed(mbmi) && !mbmi->skip_mode)
    //   write_cwp_idx(xd, w, cm, mbmi);
    // write_mb_interp_filter(cm, xd, w);
  }
}
static AVM_INLINE void write_mbmi_b(AV2_COMMON* const cm, MACROBLOCK* const x, avm_writer* w) {
    //AV2_COMMON* const cm = &cpi->common;
    //MACROBLOCKD* const xd = &cpi->td.mb.e_mbd;
    MACROBLOCKD* const xd = &x->e_mbd;
    //MB_MODE_INFO* m = xd->mi[0];

    if (frame_is_intra_only(cm)) {
        write_mb_modes_kf(cm, xd, /*cpi->td.mb.mbmi_ext_frame,*/ w);
    }
    else {
        // has_subpel_mv_component needs the ref frame buffers set up to look
        // up if they are scaled. has_subpel_mv_component is in turn needed by
        // write_switchable_interp_filter, which is called by pack_inter_mode_mvs.
        //set_ref_ptrs(cm, xd, m->ref_frame[0], m->ref_frame[1]);    


        pack_inter_mode_mvs(cm, xd, w);
    }
}

void av2_write_intra_coeffs_mb(const AV2_COMMON* const cm, MACROBLOCK* x, avm_writer* w, BLOCK_SIZE bsize) {
    MACROBLOCKD*              xd   = &x->e_mbd;
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    //const int is_inter = is_inter_block(mbmi, xd->tree_type);
    int block[MAX_MB_PLANE] = {0};
    int row, col;
    assert(bsize == get_plane_block_size(bsize, xd->plane[0].subsampling_x, xd->plane[0].subsampling_y));
    const int        max_blocks_wide = max_block_wide(xd, bsize, 0);
    const int        max_blocks_high = max_block_high(xd, bsize, 0);
    const BLOCK_SIZE max_unit_bsize  = BLOCK_64X64;
    int              mu_blocks_wide  = mi_size_wide[max_unit_bsize];
    int              mu_blocks_high  = mi_size_high[max_unit_bsize];
    mu_blocks_wide                   = AVMMIN(max_blocks_wide, mu_blocks_wide);
    mu_blocks_high                   = AVMMIN(max_blocks_high, mu_blocks_high);

    const int mu128_wide = mi_size_wide[BLOCK_128X128];
    const int mu128_high = mi_size_high[BLOCK_128X128];
    // Loop through each 128x128 block within the current coding block
    for (int row128 = 0; row128 < max_blocks_high; row128 += mu128_high) {
        for (int col128 = 0; col128 < max_blocks_wide; col128 += mu128_wide) {
            // Loop through each 64x64 block within the current 128x128 block
            for (row = row128; row < AVMMIN(row128 + mu128_high, max_blocks_high); row += mu_blocks_high) {
                for (col = col128; col < AVMMIN(col128 + mu128_wide, max_blocks_wide); col += mu_blocks_wide) {
                    const int plane_start = get_partition_plane_start(xd->tree_type);
                    const int plane_end   = get_partition_plane_end(xd->tree_type, av2_num_planes(cm));
                    for (int plane = plane_start; plane < plane_end; ++plane) {
                        if (plane == AVM_PLANE_Y && !xd->lossless[mbmi->segment_id]) {
                            struct macroblockd_plane* const pd   = &xd->plane[plane];
                            const int                       ss_x = pd->subsampling_x;
                            const int                       ss_y = pd->subsampling_y;
                            const BLOCK_SIZE plane_bsize         = get_mb_plane_block_size(xd, mbmi, plane, ss_x, ss_y);
                            const int plane_unit_height = get_plane_tx_unit_height(xd, plane_bsize, plane, row, ss_y);
                            const int plane_unit_width  = get_plane_tx_unit_width(xd, plane_bsize, plane, col, ss_x);

                            const TX_SIZE max_tx_size = max_txsize_rect_lookup[plane_bsize];
                            TXB_POS_INFO  txb_pos;
                            TX_SIZE       sub_txs[MAX_TX_PARTITIONS];
                            get_tx_partition_sizes(
                                mbmi->tx_partition_type[0], max_tx_size, &txb_pos, sub_txs /*, xd->error_info*/);
                            for (int txb_idx = 0; txb_idx < txb_pos.n_partitions; ++txb_idx) {
                                TX_SIZE   tx_size  = sub_txs[txb_idx];
                                const int stepr    = tx_size_high_unit[tx_size];
                                const int stepc    = tx_size_wide_unit[tx_size];
                                const int step     = stepr * stepc;
                                int       blk_row  = row + txb_pos.row_offset[txb_idx];
                                int       blk_col  = col + txb_pos.col_offset[txb_idx];
                                xd->mi[0]->txb_idx = txb_idx;
                                if (blk_row >= plane_unit_height || blk_col >= plane_unit_width) {
                                    continue;
                                }

                                // Update the entropy context for this TXB. In libavm this is done during
                                // encdec in av2_update_and_record_txb_context. In libavm, the
                                // entropy_ctx is first assigned the txb_skip_ctx, then later is |= to include
                                // the dc_sign_ctx. Here it is updated as one shot.
                                TXB_CTX txb_ctx;
                                get_txb_ctx(plane_bsize,
                                            tx_size,
                                            plane,
                                            pd->above_entropy_context + col,
                                            pd->left_entropy_context + row,
                                            &txb_ctx,
                                            mbmi->fsc_mode[xd->tree_type == CHROMA_PART] && cm->seq_params.enable_fsc);
                                CB_COEFF_BUFFER* cb_coef_buff = x->cb_coef_buff;
                                const int        txb_offset   = x->mbmi_ext_frame->cb_offset[plane] /
                                    (TX_SIZE_W_MIN * TX_SIZE_H_MIN);
                                uint8_t* const entropy_ctx = cb_coef_buff->entropy_ctx[plane] + txb_offset;
                                entropy_ctx[block[plane]]  = (uint8_t)((txb_ctx.txb_skip_ctx & TXB_SKIP_CTX_MASK) |
                                                                      (txb_ctx.dc_sign_ctx << DC_SIGN_CTX_SHIFT));

                                const int code_rest = av2_write_sig_txtype(
                                    cm, x, w, blk_row, blk_col, plane, block[plane], tx_size);
                                const TX_TYPE tx_type = av2_get_tx_type(
                                    xd,
                                    get_plane_type(plane),
                                    blk_row,
                                    blk_col,
                                    tx_size,
                                    is_reduced_tx_set_used(cm, get_plane_type(plane)));
                                if (code_rest) {
                                    //if (((cm->seq_params.enable_fsc &&
                                    //    mbmi->fsc_mode[xd->tree_type == CHROMA_PART] &&
                                    //    get_primary_tx_type(tx_type) == IDTX &&
                                    //    plane == PLANE_TYPE_Y) ||
                                    //    use_inter_fsc(cm, plane, tx_type, is_inter))) {
                                    //    av2_write_coeffs_txb_skip(cm, x, w, blk_row, blk_col, plane,
                                    //        block[plane], tx_size);
                                    //}
                                    //else {
                                    av2_write_coeffs_txb(cm, x, w, blk_row, blk_col, plane, block[plane], tx_size);
                                    //}
                                }

                                // Update neighbour arrays: compute cul_level from actual coefficients
                                // so neighboring blocks use the correct txb_skip_ctx (matches decoder).
                                {
                                    const uint16_t eob       = cb_coef_buff->eobs[plane][txb_offset + block[plane]];
                                    uint8_t        cul_level = 0;
                                    if (eob > 0) {
                                        const tran_low_t* tc = cb_coef_buff->tcoeff[plane] +
                                            x->mbmi_ext_frame->cb_offset[plane] + BLOCK_OFFSET(block[plane]);
                                        const SCAN_ORDER* const scan_order = get_scan(tx_size, tx_type);
                                        cul_level = av2_get_txb_entropy_context(tc, scan_order, eob);
                                    }
                                    av2_set_entropy_contexts(
                                        xd, pd, plane, plane_bsize, tx_size, cul_level, blk_col, blk_row);
                                }

                                block[plane] += step;
                            }
                        } else {
                            if (plane && !xd->is_chroma_ref) {
                                break;
                            }
                            //if (plane == AVM_PLANE_U && is_cctx_allowed(cm, xd)) continue;
                            const TX_SIZE                   tx_size = av2_get_tx_size(plane, xd);
                            const int                       stepr   = tx_size_high_unit[tx_size];
                            const int                       stepc   = tx_size_wide_unit[tx_size];
                            const int                       step    = stepr * stepc;
                            struct macroblockd_plane* const pd      = &xd->plane[plane];
                            const int                       ss_x    = pd->subsampling_x;
                            const int                       ss_y    = pd->subsampling_y;
                            const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, ss_x, ss_y);
                            const int plane_unit_height  = get_plane_tx_unit_height(xd, plane_bsize, plane, row, ss_y);
                            const int plane_unit_width   = get_plane_tx_unit_width(xd, plane_bsize, plane, col, ss_x);

                            const bool lossless = xd->lossless[mbmi->segment_id];
                            if (plane != AVM_PLANE_Y && !lossless && ((ss_x && (col & 16)) || (ss_y && (row & 16)))) {
                                continue;
                            }

                            for (int blk_row = row >> ss_y; blk_row < plane_unit_height; blk_row += stepr) {
                                for (int blk_col = col >> ss_x; blk_col < plane_unit_width; blk_col += stepc) {
                                    // Loop order for the two chroma planes is changed for CCTX
                                    // because the transform information for both planes are
                                    // needed at once at the decoder side.
                                    //if (plane == AVM_PLANE_V && is_cctx_allowed(cm, xd)) {
                                    //    const int code_rest = av2_write_sig_txtype(
                                    //        cm, x, w, blk_row, blk_col, AVM_PLANE_U,
                                    //        block[AVM_PLANE_U], tx_size);
                                    //    if (code_rest)
                                    //        av2_write_coeffs_txb(cm, x, w, blk_row, blk_col,
                                    //            AVM_PLANE_U, block[AVM_PLANE_U],
                                    //            tx_size);
                                    //    block[AVM_PLANE_U] += step;
                                    //}

                                    // Update the entropy context for this TXB. In libavm this is done during
                                    // encdec in av2_update_and_record_txb_context. In libavm, the
                                    // entropy_ctx is first assigned the txb_skip_ctx, then later is |= to include
                                    // the dc_sign_ctx. Here it is updated as one shot.
                                    TXB_CTX txb_ctx;
                                    get_txb_ctx(
                                        plane_bsize,
                                        tx_size,
                                        plane,
                                        pd->above_entropy_context + col,
                                        pd->left_entropy_context + row,
                                        &txb_ctx,
                                        mbmi->fsc_mode[xd->tree_type == CHROMA_PART] && cm->seq_params.enable_fsc);
                                    CB_COEFF_BUFFER* cb_coef_buff = x->cb_coef_buff;
                                    const int        txb_offset   = x->mbmi_ext_frame->cb_offset[plane] /
                                        (TX_SIZE_W_MIN * TX_SIZE_H_MIN);
                                    uint8_t* const entropy_ctx = cb_coef_buff->entropy_ctx[plane] + txb_offset;
                                    entropy_ctx[block[plane]]  = (uint8_t)((txb_ctx.txb_skip_ctx & TXB_SKIP_CTX_MASK) |
                                                                          (txb_ctx.dc_sign_ctx << DC_SIGN_CTX_SHIFT));

                                    const int code_rest = av2_write_sig_txtype(
                                        cm, x, w, blk_row, blk_col, plane, block[plane], tx_size);
                                    const TX_TYPE tx_type = av2_get_tx_type(
                                        xd,
                                        get_plane_type(plane),
                                        blk_row,
                                        blk_col,
                                        tx_size,
                                        is_reduced_tx_set_used(cm, get_plane_type(plane)));
                                    if (code_rest) {
                                        //if (((cm->seq_params.enable_fsc &&
                                        //    mbmi->fsc_mode[xd->tree_type == CHROMA_PART] &&
                                        //    get_primary_tx_type(tx_type) == IDTX &&
                                        //    plane == PLANE_TYPE_Y) ||
                                        //    use_inter_fsc(cm, plane, tx_type, is_inter))) {
                                        //    av2_write_coeffs_txb_skip(cm, x, w, blk_row, blk_col,
                                        //        plane, block[plane], tx_size);
                                        //}
                                        //else {
                                        av2_write_coeffs_txb(cm, x, w, blk_row, blk_col, plane, block[plane], tx_size);
                                        //}
                                    }

                                    // Update neighbour arrays: compute cul_level from actual coefficients
                                    // so neighboring blocks use the correct txb_skip_ctx (matches decoder).
                                    {
                                        const uint16_t eob       = cb_coef_buff->eobs[plane][txb_offset + block[plane]];
                                        uint8_t        cul_level = 0;
                                        if (eob > 0) {
                                            const tran_low_t* tc = cb_coef_buff->tcoeff[plane] +
                                                x->mbmi_ext_frame->cb_offset[plane] + BLOCK_OFFSET(block[plane]);
                                            const SCAN_ORDER* const scan_order = get_scan(tx_size, tx_type);
                                            cul_level = av2_get_txb_entropy_context(tc, scan_order, eob);
                                        }
                                        av2_set_entropy_contexts(
                                            xd, pd, plane, plane_bsize, tx_size, cul_level, blk_col, blk_row);
                                    }

                                    block[plane] += step;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // below update of cb_offset done in encode_b() in libavm.
    for (int plane = 0; plane < 3; ++plane) {
        if (plane == 0) {
            x->mbmi_ext_frame->cb_offset[plane] += block_size_wide[bsize] * block_size_high[bsize];
        } else if (xd->is_chroma_ref) {
            const BLOCK_SIZE bsize_base = mbmi->chroma_ref_info.bsize_base;
            x->mbmi_ext_frame->cb_offset[plane] += block_size_wide[bsize_base] * block_size_high[bsize_base];
        }
    }
}

static AVM_INLINE void write_tokens_b(AV2_COMMON* const cm, MACROBLOCK* const x, avm_writer* w/*,
    const TokenExtra** tok,
    const TokenExtra* const tok_end*/) {
    //AV2_COMMON* const cm = &cpi->common;
    //MACROBLOCK* const x = &cpi->td.mb;
    MACROBLOCKD* const  xd    = &x->e_mbd;
    MB_MODE_INFO* const mbmi  = xd->mi[0];
    const BLOCK_SIZE    bsize = get_bsize_base(xd, mbmi, AVM_PLANE_Y);
    assert(!mbmi->skip_txfm[xd->tree_type == CHROMA_PART]);
    const int is_inter = is_inter_block(mbmi, xd->tree_type);

    if (!is_inter) {
        av2_write_intra_coeffs_mb(cm, x, w, bsize);
    }
    //    else {
    //        int block[MAX_MB_PLANE] = { 0 };
    //        assert(bsize == get_plane_block_size(bsize, xd->plane[0].subsampling_x,
    //            xd->plane[0].subsampling_y));
    //        const int num_4x4_w = mi_size_wide[bsize];
    //        const int num_4x4_h = mi_size_high[bsize];
    //        TOKEN_STATS token_stats;
    //        init_token_stats(&token_stats);
    //
    //        const BLOCK_SIZE max_unit_bsize = BLOCK_64X64;
    //        assert(max_unit_bsize == get_plane_block_size(BLOCK_64X64,
    //            xd->plane[0].subsampling_x,
    //            xd->plane[0].subsampling_y));
    //        int mu_blocks_wide = mi_size_wide[max_unit_bsize];
    //        int mu_blocks_high = mi_size_high[max_unit_bsize];
    //        mu_blocks_wide = AVMMIN(num_4x4_w, mu_blocks_wide);
    //        mu_blocks_high = AVMMIN(num_4x4_h, mu_blocks_high);
    //
    //        const int mu128_wide = mi_size_wide[BLOCK_128X128];
    //        const int mu128_high = mi_size_high[BLOCK_128X128];
    //        // Loop through each 128x128 block within the current coding block
    //        for (int row128 = 0; row128 < num_4x4_h; row128 += mu128_high) {
    //            for (int col128 = 0; col128 < num_4x4_w; col128 += mu128_wide) {
    //                // Loop through each 64x64 block within the current 128x128 block
    //                for (int row = row128; row < AVMMIN(row128 + mu128_high, num_4x4_h);
    //                    row += mu_blocks_high) {
    //                    for (int col = col128; col < AVMMIN(col128 + mu128_wide, num_4x4_w);
    //                        col += mu_blocks_wide) {
    //                        const int plane_start = get_partition_plane_start(xd->tree_type);
    //                        const int plane_end =
    //                            get_partition_plane_end(xd->tree_type, av2_num_planes(cm));
    //                        for (int plane = plane_start; plane < plane_end; ++plane) {
    //                            if (plane && !xd->is_chroma_ref) break;
    //                            if (plane == AVM_PLANE_U && is_cctx_allowed(cm, xd)) continue;
    //                            const int ss_x = xd->plane[plane].subsampling_x;
    //                            const int ss_y = xd->plane[plane].subsampling_y;
    //                            const bool lossless = xd->lossless[mbmi->segment_id];
    //                            if (skip_parsing_recon(row, col, ss_x, ss_y, lossless)) {
    //                                continue;
    //                            }
    //                            write_inter_txb_coeff(cm, x, mbmi, w, tok, tok_end, &token_stats,
    //                                row, col, block, plane);
    //                        }
    //                    }
    //                }
    //            }
    //        }
    //#if CONFIG_RD_DEBUG
    //        for (int plane = 0; plane < av2_num_planes(cm); ++plane) {
    //            if (mbmi->sb_type[xd->tree_type == CHROMA_PART] >= BLOCK_8X8 &&
    //                rd_token_stats_mismatch(&mbmi->rd_stats, &token_stats, plane)) {
    //                dump_mode_info(mbmi);
    //                assert(0);
    //            }
    //        }
    //#endif  // CONFIG_RD_DEBUG
    //    }
}

static void write_modes_b(PictureControlSet* pcs, EcBlkStruct* blk_ptr, AV2_COMMON* cm, MACROBLOCK* const x,
                          const TileInfo* const tile, avm_writer* w, /*const TokenExtra** tok,
    const TokenExtra* const tok_end,*/
                          int mi_row, int mi_col) {
    UNUSED(mi_row);
    UNUSED(mi_col);
    UNUSED(tile);
    //const AV2_COMMON* cm = &cpi->common;
    const CommonModeInfoParams* const mi_params = &cm->mi_params;
    MACROBLOCKD* xd = &x->e_mbd;
    const int grid_idx = mi_row * mi_params->mi_stride + mi_col;
    xd->mi = mi_params->mi_grid_base + grid_idx;
    //cpi->td.mb.mbmi_ext_frame =
    //    cpi->mbmi_ext_info.frame_base +
    //    get_mi_ext_idx(mi_row, mi_col, cm->mi_params.mi_alloc_bsize,
    //        cpi->mbmi_ext_info.stride);
    //xd->tx_type_map = mi_params->tx_type_map + grid_idx;
    //xd->tx_type_map_stride = mi_params->mi_stride;
    //xd->cctx_type_map = mi_params->cctx_type_map + grid_idx;
    //xd->cctx_type_map_stride = mi_params->mi_stride;

    MB_MODE_INFO* mbmi = xd->mi[0];
    UNUSED(mbmi);
    const BLOCK_SIZE bsize =  mbmi->sb_type[xd->tree_type == CHROMA_PART];
    assert(IMPLIES(xd->tree_type == SHARED_PART && av2_num_planes(cm) > 1,
                   mbmi->sb_type[PLANE_TYPE_Y] == mbmi->sb_type[PLANE_TYPE_UV]));
    assert(bsize <= cm->sb_size || (bsize > BLOCK_LARGEST && bsize < BLOCK_SIZES_ALL));

    const int bh = mi_size_high[bsize];
    const int bw = mi_size_wide[bsize];
    set_mi_row_col(cm, xd, tile, mi_row, bh, mi_col, bw, mi_params->mi_rows,
        mi_params->mi_cols, &mbmi->chroma_ref_info);

    // Update per-plane entropy context pointers for this block's (mi_row, mi_col).
    // Without this, all blocks in the SB use context pointers set at SB granularity
    // in ec_process.c, causing wrong dc_sign_ctx for blocks whose position != SB origin.
    set_entropy_context(xd, mi_row, mi_col, av2_num_planes(cm), &mbmi->chroma_ref_info);

    // For skip blocks, reset the corresponding area in cctx_type_map to
    // CCTX_NONE, which will be used as contexts for later blocks. No need to use
    // av2_get_adjusted_tx_size because uv_txsize is intended to cover the entire
    // prediction block area
    //if (is_cctx_enabled(cm, xd) &&
    //    mbmi->skip_txfm[xd->tree_type == CHROMA_PART] &&
    //    xd->tree_type != LUMA_PART && xd->is_chroma_ref) {
    //    struct macroblockd_plane* const pd = &xd->plane[AVM_PLANE_U];
    //    const BLOCK_SIZE uv_bsize = get_mb_plane_block_size(
    //        xd, mbmi, AVM_PLANE_U, pd->subsampling_x, pd->subsampling_y);
    //    const TX_SIZE uv_txsize = max_txsize_rect_lookup[uv_bsize];
    //    int row_offset, col_offset;
    //    get_chroma_mi_offsets(xd, &row_offset, &col_offset);
    //    update_cctx_array(xd, 0, 0, row_offset, col_offset, uv_txsize, CCTX_NONE);
    //}

    // move write ccso to here in order to make get_ccso_context match
    // enc need to update part ctx on inactive and ext
    // but only inactive need to return.
    //if (!bru_is_sb_active(cm, mi_col, mi_row) ||
    //    cm->bridge_frame_info.is_bridge_frame) {
    //    if (!is_inter_block(mbmi, xd->tree_type)) {
    //        avm_internal_error(&cpi->common.error, AVM_CODEC_ERROR,
    //            "BRU: intra prediction on inactive/support SB");
    //    }
    //    if (!cm->bru.frame_inactive_flag &&
    //        !cm->bridge_frame_info.is_bridge_frame) {
    //        if (xd->tree_type != CHROMA_PART) write_gdf(cm, xd, w);
    //        if (cm->seq_params.enable_ccso && xd->tree_type != CHROMA_PART) {
    //            write_ccso(cm, xd, w);
    //        }
    //    }
    //    return;
    //}
    //else
    write_mbmi_b(cm, x, w);

    //const int plane_start = get_partition_plane_start(xd->tree_type);
    //const int plane_end =
    //    get_partition_plane_end(xd->tree_type, AVMMIN(2, av2_num_planes(cm)));
    //for (int plane = plane_start; plane < plane_end; ++plane) {
    //    const uint8_t palette_size_plane =
    //        mbmi->palette_mode_info.palette_size[plane];
    //    assert(!mbmi->skip_mode || !palette_size_plane);
    //    if (palette_size_plane > 0) {
    //        assert(mbmi->use_intrabc[plane] == 0);
    //        assert(av2_allow_palette(plane, cm->features.allow_screen_content_tools,
    //            mbmi->sb_type[plane]));
    //        assert(!plane || xd->is_chroma_ref);
    //        int rows, cols;
    //        av2_get_block_dimensions(mbmi->sb_type[plane], plane, xd, NULL, NULL,
    //            &rows, &cols);
    //        assert(*tok < tok_end);

    //        const struct macroblockd_plane* const pd = &xd->plane[plane];
    //        assert(IMPLIES(plane == PLANE_TYPE_Y, pd->subsampling_x == 0));
    //        assert(IMPLIES(plane == PLANE_TYPE_Y, pd->subsampling_y == 0));
    //        const int block_height = block_size_high[bsize];
    //        const int block_width = block_size_wide[bsize];
    //        const int plane_block_width = block_width >> pd->subsampling_x;
    //        const int plane_block_height = block_height >> pd->subsampling_y;
    //        const bool direction_allowed =
    //            plane_block_width < 64 && plane_block_height < 64;
    //        pack_map_tokens(xd, w, tok, palette_size_plane, cols, rows, plane,
    //            direction_allowed);
    //    }
    //}

    //xd->reduced_tx_part_set = cm->seq_params.reduced_tx_part_set;
    //const int is_inter_tx = is_inter_block(mbmi, xd->tree_type);
    //const int skip_txfm = mbmi->skip_txfm[xd->tree_type == CHROMA_PART];
    //const int segment_id = mbmi->segment_id;
    //if (xd->tree_type != CHROMA_PART) {
    //    if (cm->features.tx_mode == TX_MODE_SELECT && block_signals_txsize(bsize) &&
    //        !(is_inter_tx && skip_txfm) && !xd->lossless[segment_id]) {
    //        const TX_SIZE max_tx_size = get_vartx_max_txsize(xd, bsize, 0);
    //        if (is_inter_tx) {  // This implies skip flag is 0.
    //            const int txbh = tx_size_high_unit[max_tx_size];
    //            const int txbw = tx_size_wide_unit[max_tx_size];
    //            const int width = mi_size_wide[bsize];
    //            const int height = mi_size_high[bsize];
    //            for (int idy = 0; idy < height; idy += txbh) {
    //                for (int idx = 0; idx < width; idx += txbw) {
    //                    write_tx_partition(xd, mbmi, max_tx_size, idy, idx, w);
    //                }
    //            }
    //        }
    //        else {
    //            write_tx_partition(xd, mbmi, max_tx_size, 0, 0, w);
    //        }
    //    }
    //    if (xd->lossless[segment_id]) {
    //        const int is_fsc = xd->mi[0]->fsc_mode[xd->tree_type == CHROMA_PART];
    //        if (bsize > BLOCK_4X4 && (is_inter_tx || (!is_inter_tx && is_fsc)) &&
    //            !skip_txfm) {
    //            const int bsize_group = svt_size_group_lookup[bsize];
    //            avm_write_symbol(
    //                w, mbmi->tx_size != TX_4X4,
    //                xd->tile_ctx->lossless_tx_size_cdf[bsize_group][is_inter_tx], 2);
    //        }
    //    }
    //}

    if (!mbmi->skip_txfm[xd->tree_type == CHROMA_PART]) {
        write_tokens_b(cm, x, w /*, tok, tok_end*/);
    }
    //else if (!cm->features.coded_lossless) {
    //    // Assert only when LR is enabled.
    //    assert(1 == av2_get_txk_skip(cm, xd->mi_row, xd->mi_col, xd->tree_type,
    //        &xd->mi[0]->chroma_ref_info, 0, 0, 0));
    //}

    //av2_mark_block_as_coded(xd, bsize, cm->sb_size);

    // Temporary check that blk_ptr is non-null since we for PARTITION_NONE, which may not
    // be accurate for incomplete blocks
    if (blk_ptr) {
        svt_block_on_mutex(pcs->entropy_coding_pic_mutex);
        pcs->ppcs->tot_qindex += blk_ptr->qindex * bw * bh;
        pcs->ppcs->valid_qindex_area += bw * bh;
        svt_release_mutex(pcs->entropy_coding_pic_mutex);

        // TODO: Remove casting
        if (svt_av2_allow_palette(pcs->ppcs->palette_level, (BlockSize)bsize)) {
            // free ENCDEC palette info buffer
            assert(blk_ptr->palette_info->color_idx_map != NULL && "free palette:Null");
            SVT_FREE(blk_ptr->palette_info->color_idx_map);
            blk_ptr->palette_info->color_idx_map = NULL;
            SVT_FREE(blk_ptr->palette_info);
        }
    }
}

static AVM_INLINE PARTITION_TYPE write_partition(const AV2_COMMON* const cm, const MACROBLOCKD* const xd, int mi_row,
                                                 int mi_col, PARTITION_TYPE p, BLOCK_SIZE bsize,
                                                 const PARTITION_TREE* ptree, const PARTITION_TREE* ptree_luma,
                                                 avm_writer* w) {
    const int plane = xd->tree_type == CHROMA_PART;

    const int      ssx               = cm->seq_params.subsampling_x;
    const int      ssy               = cm->seq_params.subsampling_y;
    PARTITION_TYPE derived_partition = av2_get_normative_forced_partition_type(
        &cm->mi_params, xd->tree_type, ssx, ssy, mi_row, mi_col, bsize, ptree_luma);

    bool partition_allowed[ALL_PARTITION_TYPES];
    init_allowed_partitions_for_signaling(partition_allowed,
                                          cm,
                                          xd->tree_type,
                                          (ptree->parent ? ptree->parent->region_type : INTRA_REGION),
                                          mi_row,
                                          mi_col,
                                          ssx,
                                          ssy,
                                          bsize,
                                          &ptree->chroma_ref_info);
    if (derived_partition != PARTITION_INVALID && partition_allowed[derived_partition]) {
        // TODO: Re-add this assert
        //assert(IMPLIES(bru_is_sb_active(cm, mi_col, mi_row) &&
        //    !cm->bridge_frame_info.is_bridge_frame,
        //    p == derived_partition));
        return derived_partition;
    }

    derived_partition = only_allowed_partition(partition_allowed);
    if (derived_partition != PARTITION_INVALID) {
        // TODO: Re-add this assert
        //assert(IMPLIES(bru_is_sb_active(cm, mi_col, mi_row) &&
        //    !cm->bridge_frame_info.is_bridge_frame,
        //    p == derived_partition));
        return derived_partition;
    }
    FRAME_CONTEXT* ec_ctx = xd->tile_ctx;

    bool do_split = p != PARTITION_NONE;
    bool implied_do_split;
    if (is_do_split_implied(partition_allowed, &implied_do_split)) {
        // BRU inactive won't go futher implied partition
        if (!bru_is_sb_active(cm, mi_col, mi_row)) {
            do_split = false;
        } else {
            assert(do_split == implied_do_split);
        }
    } else {
        // if not derived partition, based on inactive/support set do_split to false
        if (!bru_is_sb_active(cm, mi_col, mi_row)) {
            do_split = false;
        } else {
            const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, SPLIT_CTX_MODE);
            avm_write_symbol(w, do_split, ec_ctx->do_split_cdf[plane][ctx], 2);
        }
    }
    if (!do_split) {
        return PARTITION_NONE;
    }

    const bool do_square_split = p == PARTITION_SPLIT;
    if (partition_allowed[PARTITION_SPLIT]) {
        const int square_split_ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, SQUARE_SPLIT_CTX_MODE);
        avm_write_symbol(w, do_square_split, ec_ctx->do_square_split_cdf[plane][square_split_ctx], 2);
    }
    if (do_square_split) {
        return PARTITION_SPLIT;
    }

    RECT_PART_TYPE rect_type = rect_type_implied_by_bsize(bsize, xd->tree_type);
    if (rect_type == RECT_INVALID) {
        rect_type = only_allowed_rect_type(partition_allowed);
    }
    if (rect_type == RECT_INVALID) {
        rect_type     = get_rect_part_type(p);
        const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, 0, RECT_TYPE_CTX_MODE);
        avm_write_symbol(w, rect_type, ec_ctx->rect_type_cdf[plane][ctx], NUM_RECT_PARTS);
    } else {
        assert(rect_type == get_rect_part_type(p));
    }

    bool do_ext_partition = (p >= PARTITION_HORZ_3);
    bool implied_do_ext;
    if (is_do_ext_partition_implied(partition_allowed, rect_type, &implied_do_ext)) {
        assert(do_ext_partition == implied_do_ext);
    } else {
        const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, rect_type, EXT_PART_CTX_MODE);
        avm_write_symbol(w, do_ext_partition, ec_ctx->do_ext_partition_cdf[plane][0][ctx], 2);
    }
    if (do_ext_partition) {
        const bool do_uneven_4way_partition = (p >= PARTITION_HORZ_4A);
        bool       implied_do_uneven_4way;
        if (is_do_uneven_4way_partition_implied(partition_allowed, rect_type, &implied_do_uneven_4way)) {
            assert(do_uneven_4way_partition == implied_do_uneven_4way);
        } else {
            const int ctx = partition_plane_context(xd, mi_row, mi_col, bsize, rect_type, FOUR_WAY_CTX_MODE);
            avm_write_symbol(w, do_uneven_4way_partition, ec_ctx->do_uneven_4way_partition_cdf[plane][0][ctx], 2);
        }
        if (do_uneven_4way_partition) {
            const UNEVEN_4WAY_PART_TYPE uneven_4way_type = (p == PARTITION_HORZ_4A || p == PARTITION_VERT_4A)
                ? UNEVEN_4A
                : UNEVEN_4B;
            avm_write_bit(w, uneven_4way_type);
        }
    }
    return p;
}

/**********************************************
 * Write sb
 **********************************************/
void svt_avm_write_modes_sb(AV2_COMMON* cm, MACROBLOCK* x, EntropyCodingContext* ec_ctx,
                            /*SuperBlock* sb_ptr, */ PictureControlSet* pcs, uint16_t tile_idx, EntropyCoder* ec,
                            /*PictureBufferDesc* coeff_ptr,*/ PARTITION_TREE* ptree, int mi_row, int mi_col,
                            BLOCK_SIZE bsize) {
    // Temporarily unused - commented out to avoid build warnings
    //FRAME_CONTEXT*     frame_context        = ec->fc;
    avm_writer* ec_writer = &ec->ec_writer;
    //NeighborArrayUnit* partition_context_na = pcs->partition_context_na[tile_idx];

    //AV2_COMMON* cm = &cpi->common;
    const CommonModeInfoParams* const mi_params = &cm->mi_params;
    MACROBLOCKD* const                xd        = &x->e_mbd;
    assert(bsize < BLOCK_SIZES_ALL);
    const int hbs_w = mi_size_wide[bsize] / 2;
    const int hbs_h = mi_size_high[bsize] / 2;
    const int ebs_w = mi_size_wide[bsize] / 8;
    const int ebs_h = mi_size_high[bsize] / 8;
    assert(ptree);

    if (mi_row >= mi_params->mi_rows || mi_col >= mi_params->mi_cols) {
        //av2_mark_block_as_pseudo_coded(xd, mi_row, mi_col, bsize, cm->sb_size);
        return;
    }
    PARTITION_TYPE partition = ptree->partition;
    BLOCK_SIZE     subsize   = get_partition_subsize(bsize, partition);
    // special treatment for bru boundary inactive SBs
    //  there are possible that the bsize is chagned
    if (!bru_is_sb_active(cm, mi_col, mi_row)) {
        const int grid_idx    = mi_row * mi_params->mi_stride + mi_col;
        xd->mi                = mi_params->mi_grid_base + grid_idx;
        xd->mi[0]->sb_type[0] = bsize;
        xd->mi[0]->sb_type[1] = bsize;
    }
    if (subsize == BLOCK_INVALID) {
        return;
    }

    //    // only signal for the first PARTITION_NONE and not implied partition
    //    if (cm->bru.enabled) {
    //#ifndef NDEBUG
    //        BruActiveMode sb_active_mode = xd->sbi->sb_active_mode;
    //        assert(sb_active_mode == enc_get_cur_sb_active_mode(cm, mi_col, mi_row));
    //#endif
    //        if (bsize == cm->seq_params.sb_size) {
    //            write_bru_mode(cm, tile, mi_col, mi_row, xd->tile_ctx, w);
    //        }
    //    }
    //
    //    const int intra_sdp_enabled = is_sdp_enabled_in_keyframe(cm);
    //    const int total_loop_num =
    //        (intra_sdp_enabled && bsize == BLOCK_64X64) ? 2 : 1;
    //    if (total_loop_num == 2 && xd->tree_type == SHARED_PART) {
    //        xd->tree_type = LUMA_PART;
    //        write_modes_sb(cpi, tile, w, tok, tok_end, tok_chroma, tok_chroma_end,
    //            ptree, ptree_luma, mi_row, mi_col, bsize);
    //        xd->tree_type = CHROMA_PART;
    //        assert(ptree_luma);
    //
    //        write_modes_sb(cpi, tile, w, tok, tok_end, tok_chroma, tok_chroma_end,
    //            ptree_luma, ptree, mi_row, mi_col, bsize);
    //        xd->tree_type = SHARED_PART;
    //        return;
    //    }

    //const int plane_start = get_partition_plane_start(xd->tree_type);
    //const int plane_end =
    //    get_partition_plane_end(xd->tree_type, av2_num_planes(cm));
    //for (int plane = plane_start; plane < plane_end; ++plane) {
    //    int rcol0, rcol1, rrow0, rrow1;
    //    if (cm->rst_info[plane].frame_restoration_type != RESTORE_NONE &&
    //        !cm->bru.frame_inactive_flag &&
    //        !cm->bridge_frame_info.is_bridge_frame &&
    //        av2_loop_restoration_corners_in_sb(cm, plane, mi_row, mi_col, bsize,
    //            &rcol0, &rcol1, &rrow0, &rrow1)) {
    //        const int rstride = cm->rst_info[plane].horz_units_per_frame;
    //        for (int rrow = rrow0; rrow < rrow1; ++rrow) {
    //            for (int rcol = rcol0; rcol < rcol1; ++rcol) {
    //                const int runit_idx = rcol + rrow * rstride;
    //                const RestorationUnitInfo* rui =
    //                    &cm->rst_info[plane].unit_info[runit_idx];
    //                loop_restoration_write_sb_coeffs(cm, xd, rui, w, plane,
    //                    cpi->td.counts);
    //            }
    //        }
    //    }
    //}

    const PARTITION_TYPE p = write_partition(cm,
                                             xd,
                                             mi_row,
                                             mi_col,
                                             partition,
                                             bsize,
                                             ptree,
                                             /*ptree_luma*/ NULL /*no SDP*/,
                                             &ec->ec_writer);
    UNUSED(p);
    //if (partition == PARTITION_NONE)
    //    xd->is_cfl_allowed_in_sdp =
    //    ptree->is_cfl_allowed_for_this_chroma_partition |
    //    is_cfl_allowed_for_sdp(cm, xd, ptree_luma, partition, bsize);
    //const int is_sb_root = bsize == cm->sb_size;
    //PARTITION_TREE* parent = ptree->parent;
    //if (!is_sb_root && !frame_is_intra_only(cm) && parent && partition &&
    //    parent->region_type != INTRA_REGION && ptree->extended_sdp_allowed_flag &&
    //    is_extended_sdp_allowed(cm->seq_params.enable_extended_sdp, parent->bsize,
    //        parent->partition) &&
    //    is_bsize_allowed_for_extended_sdp(bsize, ptree->partition)) {
    //    const int ctx = get_intra_region_context(bsize);
    //    assert(xd->tree_type != CHROMA_PART);
    //    avm_write_symbol(w, ptree->region_type, xd->tile_ctx->region_type_cdf[ctx],
    //        REGION_TYPES);
    //    if (ptree->region_type == INTRA_REGION) {
    //        xd->tree_type = LUMA_PART;
    //    }
    //}
    //// on BRU, the border SB are set to paritition non
    //// but for decoding correclly, use the implied logic
    //// change the partition accordingly
    //if (!bru_is_sb_active(cm, mi_col, mi_row)) {
    //    if (ptree->partition != p) {
    //        // if partition tree changes, rebuild recursive tree
    //        ptree->partition = p;
    //        partition = p;
    //        subsize = get_partition_subsize(bsize, partition);
    //        switch (p) {
    //        case PARTITION_HORZ_4A:
    //        case PARTITION_HORZ_4B:
    //        case PARTITION_VERT_4A:
    //        case PARTITION_VERT_4B:
    //        case PARTITION_SPLIT:
    //            ptree->sub_tree[0] = av2_alloc_ptree_node(ptree, 0);
    //            ptree->sub_tree[0]->partition = PARTITION_NONE;
    //            ptree->sub_tree[1] = av2_alloc_ptree_node(ptree, 1);
    //            ptree->sub_tree[1]->partition = PARTITION_NONE;
    //            ptree->sub_tree[2] = av2_alloc_ptree_node(ptree, 2);
    //            ptree->sub_tree[2]->partition = PARTITION_NONE;
    //            ptree->sub_tree[3] = av2_alloc_ptree_node(ptree, 3);
    //            ptree->sub_tree[3]->partition = PARTITION_NONE;
    //            break;
    //        case PARTITION_HORZ:
    //        case PARTITION_VERT:
    //            ptree->sub_tree[0] = av2_alloc_ptree_node(ptree, 0);
    //            ptree->sub_tree[0]->partition = PARTITION_NONE;
    //            ptree->sub_tree[1] = av2_alloc_ptree_node(ptree, 1);
    //            ptree->sub_tree[1]->partition = PARTITION_NONE;
    //            break;
    //        case PARTITION_HORZ_3:
    //        case PARTITION_VERT_3:
    //            ptree->sub_tree[0] = av2_alloc_ptree_node(ptree, 0);
    //            ptree->sub_tree[0]->partition = PARTITION_NONE;
    //            ptree->sub_tree[1] = av2_alloc_ptree_node(ptree, 1);
    //            ptree->sub_tree[1]->partition = PARTITION_NONE;
    //            ptree->sub_tree[2] = av2_alloc_ptree_node(ptree, 2);
    //            ptree->sub_tree[2]->partition = PARTITION_NONE;
    //            ptree->sub_tree[3] = av2_alloc_ptree_node(ptree, 3);
    //            ptree->sub_tree[3]->partition = PARTITION_NONE;
    //            break;
    //        default: break;
    //        }
    //    }
    //}

    switch (partition) {
    case PARTITION_NONE:
        write_modes_b(pcs,
                      ptree->blk_data[0],
                      cm,
                      x,
                      &xd->tile,
                      ec_writer,
                      //(intra_sdp_enabled && xd->tree_type == CHROMA_PART) ? tok_chroma
                      //: tok,
                      //(intra_sdp_enabled && xd->tree_type == CHROMA_PART) ? tok_chroma_end
                      //: tok_end,
                      mi_row,
                      mi_col);
        break;
    case PARTITION_HORZ:
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row + hbs_h,
                               mi_col,
                               subsize);
        break;
    case PARTITION_VERT:
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row,
                               mi_col + hbs_w,
                               subsize);
        break;
    case PARTITION_HORZ_4A: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_HORZ][bsize_big];
        assert(subsize == subsize_lookup[PARTITION_HORZ][bsize_med]);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row + ebs_h,
                               mi_col,
                               bsize_med);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[2],
                               //get_partition_subtree_const(ptree_luma, 2),
                               mi_row + 3 * ebs_h,
                               mi_col,
                               bsize_big);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[3],
                               //get_partition_subtree_const(ptree_luma, 3),
                               mi_row + 7 * ebs_h,
                               mi_col,
                               subsize);
        break;
    }
    case PARTITION_HORZ_4B: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_HORZ][bsize_big];
        assert(subsize == subsize_lookup[PARTITION_HORZ][bsize_med]);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row + ebs_h,
                               mi_col,
                               bsize_big);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[2],
                               //get_partition_subtree_const(ptree_luma, 2),
                               mi_row + 5 * ebs_h,
                               mi_col,
                               bsize_med);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[3],
                               //get_partition_subtree_const(ptree_luma, 3),
                               mi_row + 7 * ebs_h,
                               mi_col,
                               subsize);
        break;
    }
    case PARTITION_VERT_4A: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_VERT][bsize_big];
        assert(subsize == subsize_lookup[PARTITION_VERT][bsize_med]);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row,
                               mi_col + ebs_w,
                               bsize_med);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[2],
                               /*get_partition_subtree_const(ptree_luma, 2),*/ mi_row,
                               mi_col + 3 * ebs_w,
                               bsize_big);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[3],
                               /*get_partition_subtree_const(ptree_luma, 3),*/ mi_row,
                               mi_col + 7 * ebs_w,
                               subsize);
        break;
    }
    case PARTITION_VERT_4B: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_VERT][bsize_big];
        assert(subsize == subsize_lookup[PARTITION_VERT][bsize_med]);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row,
                               mi_col + ebs_w,
                               bsize_big);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[2],
                               /*get_partition_subtree_const(ptree_luma, 2),*/ mi_row,
                               mi_col + 5 * ebs_w,
                               bsize_med);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[3],
                               /*get_partition_subtree_const(ptree_luma, 3),*/ mi_row,
                               mi_col + 7 * ebs_w,
                               subsize);
        break;
    }
    case PARTITION_HORZ_3:
    case PARTITION_VERT_3:
        for (int i = 0; i < 4; ++i) {
            BLOCK_SIZE this_bsize = get_h_partition_subsize(bsize, i, partition);
            const int  offset_r   = get_h_partition_offset_mi_row(bsize, i, partition);
            const int  offset_c   = get_h_partition_offset_mi_col(bsize, i, partition);

            assert(this_bsize != BLOCK_INVALID);
            assert(offset_r >= 0 && offset_c >= 0);

            const int this_mi_row = mi_row + offset_r;
            const int this_mi_col = mi_col + offset_c;

            svt_avm_write_modes_sb(cm,
                                   x,
                                   ec_ctx,
                                   pcs,
                                   tile_idx,
                                   ec,
                                   ptree->sub_tree[i],
                                   /*get_partition_subtree_const(ptree_luma, i),*/ this_mi_row,
                                   this_mi_col,
                                   this_bsize);
        }
        break;
    case PARTITION_SPLIT:
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[0],
                               /*get_partition_subtree_const(ptree_luma, 0),*/ mi_row,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[1],
                               /*get_partition_subtree_const(ptree_luma, 1),*/ mi_row,
                               mi_col + hbs_w,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[2],
                               /*get_partition_subtree_const(ptree_luma, 2),*/ mi_row + hbs_h,
                               mi_col,
                               subsize);
        svt_avm_write_modes_sb(cm,
                               x,
                               ec_ctx,
                               pcs,
                               tile_idx,
                               ec,
                               ptree->sub_tree[3],
                               /*get_partition_subtree_const(ptree_luma, 3),*/ mi_row + hbs_h,
                               mi_col + hbs_w,
                               subsize);
        break;
    default:
        assert(0);
        break;
    }

    //if (!is_sb_root && !frame_is_intra_only(cm) && !cm->seq_params.monochrome &&
    //    parent && partition && parent->region_type != INTRA_REGION &&
    //    ptree->region_type == INTRA_REGION) {
    //    // run chroma part in luma region
    //    xd->tree_type = CHROMA_PART;
    //    write_modes_b(
    //        cpi, tile, w,
    //        (intra_sdp_enabled && xd->tree_type == CHROMA_PART) ? tok_chroma : tok,
    //        (intra_sdp_enabled && xd->tree_type == CHROMA_PART) ? tok_chroma_end
    //        : tok_end,
    //        mi_row, mi_col);
    //    // reset back to shared part
    //    xd->tree_type = SHARED_PART;
    //}

    // update partition context
    update_ext_partition_context(xd, mi_row, mi_col, subsize, bsize, partition);
    //if (intra_sdp_enabled && xd->tree_type == SHARED_PART) {
    //    xd->tree_type = CHROMA_PART;
    //    update_ext_partition_context(xd, mi_row, mi_col, subsize, bsize, partition);
    //    xd->tree_type = SHARED_PART;
    //}
}
