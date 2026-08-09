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

#include <stdlib.h>

#include "utility.h"
#include "md_process.h"
#include "rc_process.h"
#include "enc_mode_config.h"
#include "common_utils.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/rd.h"

const int percents[2][FIXED_QP_OFFSET_COUNT] = {
    {75, 70, 60, 20, 15, 0}, {76, 60, 30, 15, 8, 4} // libaom offsets
};

static void mode_decision_context_dctor(Ptr p) {
    ModeDecisionContext* obj = (ModeDecisionContext*)p;

    // MD palette search
    if (obj->palette_buffer) {
        SVT_FREE(obj->palette_buffer);
    }
    if (obj->palette_cand_array) {
        // Free fields in palette_cand_array before freeing palette_cand_array
        for (int cd = 0; cd < MAX_PAL_CAND; cd++) {
            if (obj->palette_cand_array[cd].color_idx_map) {
                SVT_FREE_ARRAY(obj->palette_cand_array[cd].color_idx_map);
            }
        }

        SVT_FREE_ARRAY(obj->palette_cand_array);
    }
    if (obj->palette_size_array_0) {
        SVT_FREE_ARRAY(obj->palette_size_array_0);
    }
    for (CandClass cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        SVT_FREE_ARRAY(obj->cand_buff_indices[cand_class_it]);
    }
    SVT_FREE_ARRAY(obj->best_candidate_index_array);

    SVT_FREE_ARRAY(obj->above_txfm_context);
    SVT_FREE_ARRAY(obj->left_txfm_context);
    SVT_DELETE_PTR_ARRAY(obj->cand_bf_ptr_array, obj->max_nics_uv);
    SVT_FREE_ARRAY(obj->cand_bf_tx_depth_1->cand);
    SVT_DELETE(obj->cand_bf_tx_depth_1);
    SVT_FREE_ARRAY(obj->cand_bf_tx_depth_2->cand);
    SVT_DELETE(obj->cand_bf_tx_depth_2);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_luma_recon);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_chroma_recon);
    SVT_FREE_ARRAY(obj->fast_cand_array);
    SVT_FREE_2D(obj->injected_mvs);
    SVT_FREE_ARRAY(obj->injected_ref_types);
    SVT_FREE_ARRAY(obj->fast_cost_array);
    SVT_FREE_ARRAY(obj->full_cost_array);
    if (obj->av2x) {
        SVT_FREE(obj->av2x->tmp_conv_dst);
        SVT_FREE(obj->av2x->upsample_pred);
        SVT_FREE(obj->av2x->comp_rd_buffer.pred0);
        SVT_FREE(obj->av2x->comp_rd_buffer.pred1);
        SVT_FREE(obj->av2x->comp_rd_buffer.residual1);
        SVT_FREE(obj->av2x->comp_rd_buffer.diff10);
    }
    SVT_FREE_ARRAY(obj->av2x);

    // Free any BlkStruct(s) still allocated in the pc_tree, and the pc_tree nodes themselves
    // (should normally already be freed after each SB's encode_sb call via svt_aom_free_pc_tree,
    // but free defensively here too in case the context is destroyed mid-SB).
    svt_aom_free_pc_tree(obj);
    if (obj->rate_est_table) {
        SVT_FREE_ARRAY(obj->rate_est_table);
    }

    for (int i = 0; i < NEAREST_NEAR_MV_CNT; i++) {
        if (obj->cmp_store.pred0_buf[i]) {
            SVT_FREE(obj->cmp_store.pred0_buf[i]);
        }
        if (obj->cmp_store.pred1_buf[i]) {
            SVT_FREE(obj->cmp_store.pred1_buf[i]);
        }
    }
    if (obj->residual1) {
        SVT_FREE(obj->residual1);
    }
    if (obj->diff10) {
        SVT_FREE(obj->diff10);
    }

    if (obj->intrapred_buf) {
        SVT_FREE_2D(obj->intrapred_buf);
    }

    for (uint32_t txt_itr = 0; txt_itr < TX_TYPES; ++txt_itr) {
        SVT_DELETE(obj->recon_coeff_ptr[txt_itr]);
        SVT_DELETE(obj->recon_ptr[txt_itr]);
        SVT_DELETE(obj->quant_coeff_ptr[txt_itr]);
    }
    SVT_DELETE(obj->tx_coeffs);
    SVT_DELETE(obj->scratch_prediction_ptr);
    SVT_DELETE(obj->temp_residual);
#if !TEMP_NO_RECON
    SVT_DELETE(obj->temp_recon_ptr);
#endif
    SVT_FREE_ARRAY(obj->full_cost_ssim_array);
}

void svt_aom_set_nics(SequenceControlSet* scs, NicScalingCtrls* scaling_ctrls, uint32_t mds1_count[CAND_CLASS_TOTAL],
                      uint32_t mds2_count[CAND_CLASS_TOTAL], uint32_t mds3_count[CAND_CLASS_TOTAL], uint8_t pic_type,
                      uint32_t qp);

// Get base block size for pick mode context allocation.
int get_num_pix_bsize_base(BLOCK_SIZE bsize, TREE_TYPE tree_type, const CHROMA_REF_INFO* const chroma_ref_info,
                           int num_planes) {
    if (num_planes == 1 || tree_type == LUMA_PART) {
        // No chroma pixels required in this case. But we return value 1 to avoid
        // special cases for malloc(), memcpy() etc.
        return 1;
    }
    BLOCK_SIZE bsize_base = BLOCK_INVALID;
    if (tree_type == SHARED_PART) {
        bsize_base = chroma_ref_info->bsize_base;
    } else {
        assert(tree_type == CHROMA_PART);
        bsize_base = bsize;
    }
    assert(bsize_base != BLOCK_INVALID);
    return block_size_wide[bsize_base] * block_size_high[bsize_base];
}

/*
 * Allocate a BlkStruct on the fly, along with the MD-only sub-fields it needs (based on the current
 * ctx settings), when a block is first tested in MD (see pc_tree->block_data usage).
 */
SvtErrorType svt_aom_alloc_blk_struct(ModeDecisionContext* ctx, const BlockGeom* blk_geom, const PC_TREE* pc_tree,
                                      int num_planes, BlkStruct** blk_ptr_out) {
    BlkStruct* blk_ptr;
    SVT_MALLOC_ARRAY(blk_ptr, 1);

    blk_ptr->segment_id   = 0;
    blk_ptr->palette_mem  = 0;
    blk_ptr->palette_info = NULL;

    // avm av2_alloc_pmc(): palette color index map, sized per plane
    blk_ptr->color_index_map[0] = NULL;
    blk_ptr->color_index_map[1] = NULL;
    blk_ptr->palette_tok        = NULL;
    // SVT always codes with a shared luma/chroma tree (see xd->tree_type in svt_aom_update_mi_map)
    const int num_pix           = blk_geom->bwidth * blk_geom->bheight;
    const int num_pix_bize_base = get_num_pix_bsize_base(
        pc_tree->bsize, SHARED_PART, &pc_tree->chroma_ref_info, num_planes);
    // SVT-only gate: avm allocates unconditionally, skip it entirely when palette is off
    if (ctx->md_palette_level && num_pix <= MAX_PALETTE_SQUARE) {
        for (int i = 0; i < 2; ++i) {
            const int color_map_size = (i == 0) ? num_pix : num_pix_bize_base;
            SVT_MALLOC_ARRAY(blk_ptr->color_index_map[i], color_map_size);
        }
        SVT_MALLOC_ARRAY(blk_ptr->palette_tok, num_pix);
    }

    SVT_MALLOC_ARRAY(blk_ptr->av1xd, 1);

    if (ctx->bypass_encdec) {
        PictureBufferDescInitData init_data;

        init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
        init_data.max_width          = blk_geom->bwidth;
        init_data.max_height         = blk_geom->bheight;
        init_data.bit_depth          = SVT_THIRTYTWO_BIT;
        init_data.color_format       = (blk_geom->bwidth > 4 && blk_geom->bheight > 4)
            ? SVT_YUV420
            : SVT_YUV444; // PW - must have at least 4x4 for chroma coeffs
        init_data.border             = 0;
        init_data.split_mode         = false;

        SVT_NEW(blk_ptr->coeff_tmp, svt_picture_buffer_desc_ctor, (Ptr)&init_data);
    } else {
        blk_ptr->coeff_tmp = NULL;
    }

    // recon_tmp is used by the bypass-encdec recon path AND by CfL/MHCCP (to fill the 2-D
    // recon-frame buffer used for the MHCCP neighbor template). Its precision must match the encoder's
    // output bit depth (independent of the current hbd_md state), since that is what the read/write
    // sites (e.g. copy_recon()) branch on.
    {
        PictureBufferDescInitData init_data;

        init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
        init_data.max_width          = blk_geom->bwidth;
        init_data.max_height         = blk_geom->bheight;
        init_data.bit_depth          = ctx->encoder_bit_depth > SVT_EIGHT_BIT ? SVT_TEN_BIT : SVT_EIGHT_BIT;
        init_data.color_format       = (blk_geom->bwidth > 4 && blk_geom->bheight > 4) ? SVT_YUV420 : SVT_YUV444;
        init_data.border             = 0;
        init_data.split_mode         = false;

        SVT_NEW(blk_ptr->recon_tmp, svt_picture_buffer_desc_ctor, (Ptr)&init_data);
    }

    for (int i = 0; i < 3; i++) {
        blk_ptr->neigh_left_recon[i]       = NULL;
        blk_ptr->neigh_top_recon[i]        = NULL;
        blk_ptr->neigh_left_recon_16bit[i] = NULL;
        blk_ptr->neigh_top_recon_16bit[i]  = NULL;
    }

    const uint8_t sb_size = ctx->sb_size;
    // Mirrors the "ctx->hbd_md > SVT_8_BIT_MD" condition used to bulk-allocate the 16bit neighbour
    // buffers in the ctor, plus the case where hbd_md starts at 0 for the picture, but MDS3 may
    // temporarily switch to a 10bit compensation pass (see "need_hbd_comp_mds3" in product_coding_loop.c),
    // which also needs the 16bit buffers.
    const bool need_16bit = ctx->hbd_md > SVT_8_BIT_MD ||
        (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec);
    // Mirrors the "ctx->hbd_md != SVT_10_BIT_MD" condition used to bulk-allocate the 8bit neighbour
    // buffers in the ctor.
    const bool need_8bit = ctx->hbd_md != SVT_10_BIT_MD;

    if (need_16bit) {
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[1], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[1], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[2], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[2], sb_size >> 1);
    }
    if (need_8bit) {
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[1], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[1], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[2], sb_size >> 1);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[2], sb_size >> 1);
    }

    *blk_ptr_out = blk_ptr;
    return SVT_ErrorNone;
}

void svt_aom_free_blk_struct(BlkStruct** blk_ptr_ptr) {
    BlkStruct* blk_ptr = *blk_ptr_ptr;
    if (!blk_ptr) {
        return;
    }

    if (blk_ptr->palette_mem) {
        SVT_FREE_ARRAY(blk_ptr->palette_info->color_idx_map);
        SVT_FREE_ARRAY(blk_ptr->palette_info);
        blk_ptr->palette_mem = 0;
    }

    for (int pi = 0; pi < 2; ++pi) {
        SVT_FREE_ARRAY(blk_ptr->color_index_map[pi]);
        blk_ptr->color_index_map[pi] = NULL;
    }
    SVT_FREE_ARRAY(blk_ptr->palette_tok);
    blk_ptr->palette_tok = NULL;

    SVT_DELETE(blk_ptr->coeff_tmp);
    SVT_DELETE(blk_ptr->recon_tmp);
    SVT_FREE_ARRAY(blk_ptr->av1xd);

    for (int i = 0; i < 3; i++) {
        SVT_FREE_ARRAY(blk_ptr->neigh_left_recon[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_top_recon[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_left_recon_16bit[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_top_recon_16bit[i]);
    }

    SVT_FREE_ARRAY(blk_ptr);
    *blk_ptr_ptr = NULL;
}

/*
 * Allocate a single PC_TREE node on the fly (parent may be NULL for the root node). The caller
 * is responsible for linking the returned node into parent->split[index] (or ctx->pc_tree for
 * the root).
 */
PC_TREE* svt_aom_alloc_pc_tree_node(const AV2_COMMON* const cm, PC_TREE* parent, int index, BLOCK_SIZE bsize,
                                    int mi_row, int mi_col) {
    PC_TREE* pc_tree;
    SVT_NO_THROW_CALLOC(pc_tree, 1, sizeof(*pc_tree));
    pc_tree->parent = parent;
    pc_tree->index  = index;
    pc_tree->bsize  = bsize;
    pc_tree->mi_row = mi_row;
    pc_tree->mi_col = mi_col;
    pc_tree->depth  = parent ? parent->depth + 1 : 0;
    assert(pc_tree->depth < MAX_MD_PARTITION_RECURSION_DEPTH &&
           "MAX_MD_PARTITION_RECURSION_DEPTH exceeded - increase the constant (pcs.h)");
    pc_tree->rdc.valid = 0;
    // region_type is inherited from the parent - SVT doesn't yet implement AV2 SDP region
    // switching, so it's constant across the whole SB. For the root node (parent == NULL) this
    // defaults to INTRA_REGION; the caller must overwrite it with the correct frame-type-derived
    // value right after allocating the root (see enc_dec_process.c).
    pc_tree->region_type = parent ? parent->region_type : INTRA_REGION;

    set_chroma_ref_info(SHARED_PART,
                        mi_row,
                        mi_col,
                        index,
                        bsize,
                        &pc_tree->chroma_ref_info,
                        parent ? &parent->chroma_ref_info : NULL,
                        parent ? parent->bsize : BLOCK_INVALID,
                        parent ? parent->partition : PARTITION_NONE,
                        cm->seq_params.subsampling_x,
                        cm->seq_params.subsampling_y);
    return pc_tree;
}

static void free_pc_tree_node_recursive(PC_TREE* pc_tree) {
    if (!pc_tree) {
        return;
    }

    svt_aom_free_blk_struct(&pc_tree->blk_data);

    for (int partition = 0; partition < ALL_PARTITION_TYPES; ++partition) {
        for (int i = 0; i < 4; ++i) {
            free_pc_tree_node_recursive(pc_tree->split[partition][i]);
        }
    }
    SVT_FREE(pc_tree);
}

/*
 * Free the BlkStruct(s) allocated on the fly during MD (stored in pc_tree->block_data) along
 * with the pc_tree nodes themselves, recursively. Should be called once the pc_tree is no
 * longer needed (e.g. after svt_aom_encode_sb for the current SB has completed).
 */
void svt_aom_free_pc_tree(ModeDecisionContext* ctx) {
    free_pc_tree_node_recursive(ctx->pc_tree);
    ctx->pc_tree = NULL;
}

/******************************************************
 * Mode Decision Context Constructor
 ******************************************************/
SvtErrorType svt_aom_mode_decision_context_ctor(ModeDecisionContext* ctx, SequenceControlSet* scs,
                                                SvtColorFormat color_format, uint8_t sb_size, EncMode enc_mode,
                                                uint32_t encoder_bit_depth,
                                                Fifo*    mode_decision_configuration_input_fifo_ptr,
                                                Fifo* mode_decision_output_fifo_ptr, uint8_t enable_hbd_mode_decision) {
    const bool allintra = scs->allintra;
    const bool rtc_tune = scs->static_config.rtc;
    uint32_t   buffer_index;
    uint32_t   cand_index;

    ctx->sb_size = sb_size;
    (void)color_format;
    UNUSED(encoder_bit_depth);

    ctx->dctor  = mode_decision_context_dctor;
    ctx->hbd_md = enable_hbd_mode_decision;

    // Input/Output System Resource Manager FIFOs
    ctx->mode_decision_configuration_input_fifo_ptr = mode_decision_configuration_input_fifo_ptr;
    ctx->mode_decision_output_fifo_ptr              = mode_decision_output_fifo_ptr;

    // Maximum number of candidates MD can support
    // determine MAX_NICS for a given preset
    // get the min scaling level (the smallest scaling level is the most conservative)
    uint8_t min_nic_scaling_level = NICS_SCALING_LEVELS - 1;
    uint8_t stage1_scaling_num;
    if (allintra) {
        uint8_t nic_level  = svt_aom_get_nic_level_allintra(enc_mode);
        stage1_scaling_num = MD_STAGE_NICS_SCAL_NUM[svt_aom_set_nic_controls(NULL, nic_level)][MD_STAGE_1];
    } else if (rtc_tune) {
        uint8_t nic_level  = svt_aom_get_nic_level_rtc(enc_mode, scs->use_flat_ipp);
        stage1_scaling_num = MD_STAGE_NICS_SCAL_NUM[svt_aom_set_nic_controls(NULL, nic_level)][MD_STAGE_1];
    } else {
        for (uint8_t sc_class1 = 0; sc_class1 < 2; sc_class1++) {
            for (uint8_t is_base = 0; is_base < 2; is_base++) {
                uint8_t nic_level         = svt_aom_get_nic_level_default(enc_mode, is_base, sc_class1);
                uint8_t nic_scaling_level = svt_aom_set_nic_controls(NULL, nic_level);
                min_nic_scaling_level     = MIN(min_nic_scaling_level, nic_scaling_level);
            }
        }

        stage1_scaling_num = MD_STAGE_NICS_SCAL_NUM[min_nic_scaling_level][MD_STAGE_1];
    }
    // scale max_nics
    uint32_t max_nics = 0;
    {
        NicScalingCtrls scaling_ctrls;
        scaling_ctrls.stage1_scaling_num = stage1_scaling_num;
        scaling_ctrls.stage2_scaling_num = stage1_scaling_num;
        scaling_ctrls.stage3_scaling_num = stage1_scaling_num;
        uint32_t mds1_count[CAND_CLASS_TOTAL];
        uint32_t mds2_count[CAND_CLASS_TOTAL];
        uint32_t mds3_count[CAND_CLASS_TOTAL];
        for (uint8_t pic_type = 0; pic_type < NICS_PIC_TYPE; pic_type++) {
            for (uint16_t qp = scs->static_config.min_qp_allowed; qp <= scs->static_config.max_qp_allowed; qp++) {
                svt_aom_set_nics(scs, &scaling_ctrls, mds1_count, mds2_count, mds3_count, pic_type, qp);

                uint32_t nics = 0;
                for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
                    nics += mds1_count[cidx];
                }
                max_nics = MAX(max_nics, nics);
            }
        }
    }

    // If independent chroma search is used, need to allocate additional 84 candidate buffers
    bool is_chroma_mode_0;
    if (allintra) {
        is_chroma_mode_0 = svt_aom_set_chroma_controls(NULL, svt_aom_get_chroma_level_allintra(enc_mode)) ==
            CHROMA_MODE_0;
    } else if (scs->static_config.rtc) {
        for (uint8_t is_i_slice = 0; is_i_slice < 2; is_i_slice++) {
            is_chroma_mode_0 = svt_aom_set_chroma_controls(NULL, svt_aom_get_chroma_level_rtc(enc_mode, is_i_slice)) ==
                CHROMA_MODE_0;
            if (is_chroma_mode_0) {
                break;
            }
        }
    } else {
        for (uint8_t is_i_slice = 0; is_i_slice < 2; is_i_slice++) {
            is_chroma_mode_0 = svt_aom_set_chroma_controls(
                                   NULL, svt_aom_get_chroma_level_default(enc_mode, is_i_slice)) == CHROMA_MODE_0;
            if (is_chroma_mode_0) {
                break;
            }
        }
    }
    const uint8_t ind_uv_cands = is_chroma_mode_0 ? 84 : 0;
    max_nics += CAND_CLASS_TOTAL; //need one extra temp buffer for each fast loop call
    ctx->max_nics    = max_nics;
    ctx->max_nics_uv = max_nics + ind_uv_cands;
    // Cfl scratch memory
    ctx->cfl_recon_staged = false;
    {
        const uint32_t cfl_w      = CFL_NBR_LUMA_DIM;
        const uint32_t cfl_h      = CFL_NBR_LUMA_DIM;
        ctx->cfl_temp_luma_stride = cfl_w;
        SVT_MALLOC_ALIGNED(ctx->cfl_temp_luma_recon, sizeof(uint16_t) * cfl_w * cfl_h);
        const uint32_t cfl_cw       = CFL_NBR_CHROMA_DIM;
        const uint32_t cfl_ch       = CFL_NBR_CHROMA_DIM;
        ctx->cfl_temp_chroma_stride = cfl_cw;
        SVT_MALLOC_ALIGNED(ctx->cfl_temp_chroma_recon, sizeof(uint16_t) * cfl_cw * cfl_ch);
    }
    uint8_t use_update_cdf = 0;
    if (allintra) {
        use_update_cdf = svt_aom_get_update_cdf_level_allintra(enc_mode);
    } else if (rtc_tune) {
        for (uint8_t sc_class1 = 0; sc_class1 < 2; sc_class1++) {
            for (uint8_t is_islice = 0; is_islice < 2; is_islice++) {
                for (uint8_t is_base = 0; is_base < 2; is_base++) {
                    if (use_update_cdf) {
                        break;
                    }
                    use_update_cdf |= svt_aom_get_update_cdf_level_rtc(enc_mode, is_islice, is_base, sc_class1);
                }
            }
        }
    } else {
        for (uint8_t sc_class1 = 0; sc_class1 < 2; sc_class1++) {
            for (uint8_t is_islice = 0; is_islice < 2; is_islice++) {
                for (uint8_t is_base = 0; is_base < 2; is_base++) {
                    if (use_update_cdf) {
                        break;
                    }
                    use_update_cdf |= svt_aom_get_update_cdf_level_default(enc_mode, is_islice, is_base, sc_class1);
                }
            }
        }
    }
    if (use_update_cdf) {
        SVT_CALLOC_ARRAY(ctx->rate_est_table, 1);
    } else {
        ctx->rate_est_table = NULL;
    }
    // Allocate buffer for inter-inter compound prediction
    if (get_inter_compound_level(enc_mode)) {
        const uint8_t bits = ctx->hbd_md > SVT_8_BIT_MD ? 2 : 1;
        for (int i = 0; i < NEAREST_NEAR_MV_CNT; i++) {
            SVT_MALLOC(ctx->cmp_store.pred0_buf[i], sb_size * sb_size * bits * sizeof(uint8_t));
            SVT_MALLOC(ctx->cmp_store.pred1_buf[i], sb_size * sb_size * bits * sizeof(uint8_t));
        }
        SVT_MALLOC(ctx->residual1, sb_size * sb_size * sizeof(ctx->residual1[0]));
        SVT_MALLOC(ctx->diff10, sb_size * sb_size * sizeof(ctx->diff10[0]));
    }

    // Allocate buffer for inter-intra prediction
    uint8_t ii_allowed = 0;
    for (uint8_t transition_present = 0; transition_present < 2; transition_present++) {
        if (ii_allowed) {
            break;
        }
        ii_allowed |= svt_aom_get_inter_intra_level(enc_mode, transition_present);
    }
    if (ii_allowed) {
        const uint8_t bits = ctx->hbd_md > SVT_8_BIT_MD ? 2 : 1;
        // MAX block size for inter intra is 32x32
        SVT_MALLOC_2D(ctx->intrapred_buf, INTERINTRA_MODES, 32 * 32 * bits * sizeof(ctx->intrapred_buf[0][0]));
    }

    // Fast Candidate Array
    uint16_t max_can_count = svt_aom_get_max_can_count(enc_mode) + ind_uv_cands;
    SVT_MALLOC_ARRAY(ctx->fast_cand_array, max_can_count);

    for (cand_index = 0; cand_index < max_can_count; ++cand_index) {
        ctx->fast_cand_array[cand_index].palette_info = NULL;
    }
    svt_aom_assert_err(max_can_count > ind_uv_cands, "Max. candidates is too low");
    SVT_MALLOC_2D(ctx->injected_mvs, (uint16_t)(max_can_count - ind_uv_cands), 2);
    SVT_MALLOC_ARRAY(ctx->injected_ref_types, (max_can_count - ind_uv_cands));

    // Set buffers for MD palette search to NULL; will be init'd at runtime if needed
    ctx->palette_buffer       = NULL;
    ctx->palette_cand_array   = NULL;
    ctx->palette_size_array_0 = NULL;

    // Cost Arrays
    SVT_MALLOC_ARRAY(ctx->fast_cost_array, ctx->max_nics_uv);
    SVT_MALLOC_ARRAY(ctx->full_cost_array, ctx->max_nics_uv);
    SVT_MALLOC_ARRAY(ctx->full_cost_ssim_array, ctx->max_nics_uv);
    // Candidate Buffers
    SVT_NEW(ctx->cand_bf_tx_depth_1,
            svt_aom_mode_decision_scratch_cand_bf_ctor,
            sb_size,
            ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT);

    SVT_ALLOC_PTR_ARRAY(ctx->cand_bf_tx_depth_1->cand, 1);
    SVT_NEW(ctx->cand_bf_tx_depth_2,
            svt_aom_mode_decision_scratch_cand_bf_ctor,
            sb_size,
            ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT);

    SVT_ALLOC_PTR_ARRAY(ctx->cand_bf_tx_depth_2->cand, 1);

    SVT_CALLOC(ctx->av2x, 1, sizeof(*(ctx->av2x)));
    SVT_CALLOC(ctx->av2x->tmp_conv_dst, MAX_SB_SIZE * MAX_SB_SIZE, sizeof(uint16_t));
    ctx->av2x->e_mbd.tmp_conv_dst = ctx->av2x->tmp_conv_dst;
    SVT_CALLOC(ctx->av2x->upsample_pred, ((MAX_SB_SIZE + 16) + 16) * MAX_SB_SIZE, sizeof(uint16_t));
    ctx->av2x->e_mbd.tmp_upsample_pred = ctx->av2x->upsample_pred;
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.pred0, MAX_SB_SQUARE, sizeof(uint16_t));
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.pred1, MAX_SB_SQUARE, sizeof(uint16_t));
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.residual1, MAX_SB_SQUARE, sizeof(int16_t));
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.diff10, MAX_SB_SQUARE, sizeof(int16_t));

    // pc_tree is allocated on the fly, one node at a time (see svt_aom_alloc_pc_tree_node/
    // svt_aom_free_pc_tree); the root is allocated before MD starts for each SB.
    ctx->pc_tree = NULL;

    for (CandClass cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        SVT_MALLOC_ARRAY(ctx->cand_buff_indices[cand_class_it], ctx->max_nics_uv);
    }

    SVT_MALLOC_ARRAY(ctx->best_candidate_index_array, ctx->max_nics_uv);
    SVT_MALLOC_ARRAY(ctx->above_txfm_context, (sb_size >> MI_SIZE_LOG2));
    SVT_MALLOC_ARRAY(ctx->left_txfm_context, (sb_size >> MI_SIZE_LOG2));
    PictureBufferDescInitData thirty_two_width_picture_buffer_desc_init_data;
    PictureBufferDescInitData picture_buffer_desc_init_data;

    picture_buffer_desc_init_data.max_width          = sb_size;
    picture_buffer_desc_init_data.max_height         = sb_size;
    picture_buffer_desc_init_data.bit_depth          = ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT;
    picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    picture_buffer_desc_init_data.border             = 0;
    picture_buffer_desc_init_data.split_mode         = false;
    picture_buffer_desc_init_data.is_16bit_pipeline  = false;

    thirty_two_width_picture_buffer_desc_init_data.max_width          = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.max_height         = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.bit_depth          = SVT_THIRTYTWO_BIT;
    thirty_two_width_picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    thirty_two_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    thirty_two_width_picture_buffer_desc_init_data.border             = 0;
    thirty_two_width_picture_buffer_desc_init_data.split_mode         = false;
    thirty_two_width_picture_buffer_desc_init_data.is_16bit_pipeline  = false;
    for (uint32_t txt_itr = 0; txt_itr < TX_TYPES; ++txt_itr) {
        SVT_NEW(ctx->recon_coeff_ptr[txt_itr],
                svt_picture_buffer_desc_ctor,
                (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
        SVT_NEW(ctx->recon_ptr[txt_itr], svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
        SVT_NEW(ctx->quant_coeff_ptr[txt_itr],
                svt_picture_buffer_desc_ctor,
                (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
    }
    SVT_NEW(ctx->tx_coeffs, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
    SVT_NEW(ctx->scratch_prediction_ptr, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
    PictureBufferDescInitData double_width_picture_buffer_desc_init_data;
    double_width_picture_buffer_desc_init_data.max_width          = sb_size;
    double_width_picture_buffer_desc_init_data.max_height         = sb_size;
    double_width_picture_buffer_desc_init_data.bit_depth          = SVT_SIXTEEN_BIT;
    double_width_picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    double_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    double_width_picture_buffer_desc_init_data.border             = 0;
    double_width_picture_buffer_desc_init_data.split_mode         = false;
    double_width_picture_buffer_desc_init_data.is_16bit_pipeline  = false;

    // The temp_recon_ptr and temp_residual will be shared by all candidates
    // If you want to do something with residual or recon, you need to create one
#if TEMP_NO_RECON
    ctx->temp_recon_ptr = NULL;
#else
    SVT_NEW(ctx->temp_recon_ptr, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
#endif
    SVT_NEW(ctx->temp_residual, svt_picture_buffer_desc_ctor, (Ptr)&double_width_picture_buffer_desc_init_data);

    // Candidate Buffers
    SVT_ALLOC_PTR_ARRAY(ctx->cand_bf_ptr_array, ctx->max_nics_uv);

    for (buffer_index = 0; buffer_index < ctx->max_nics; ++buffer_index) {
        SVT_NEW(ctx->cand_bf_ptr_array[buffer_index],
                svt_aom_mode_decision_cand_bf_ctor,
                ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT,
                sb_size,
                PICTURE_BUFFER_DESC_FULL_MASK,
                ctx->temp_residual,
                ctx->temp_recon_ptr,
                &(ctx->fast_cost_array[buffer_index]),
                &(ctx->full_cost_array[buffer_index]),
                &(ctx->full_cost_ssim_array[buffer_index]));
    }

    for (buffer_index = max_nics; buffer_index < ctx->max_nics_uv; ++buffer_index) {
        SVT_NEW(ctx->cand_bf_ptr_array[buffer_index],
                svt_aom_mode_decision_cand_bf_ctor,
                ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT,
                sb_size,
                PICTURE_BUFFER_DESC_CHROMA_MASK,
                ctx->temp_residual,
                ctx->temp_recon_ptr,
                &(ctx->fast_cost_array[buffer_index]),
                &(ctx->full_cost_array[buffer_index]),
                &(ctx->full_cost_ssim_array[buffer_index]));
    }

    return SVT_ErrorNone;
}

/**************************************************
 * Reset Mode Decision Neighbor Arrays
 *************************************************/
void svt_aom_reset_mode_decision_neighbor_arrays(PictureControlSet* pcs, uint16_t tile_idx) {
    uint8_t depth;
    for (depth = 0; depth < NA_TOT_CNT; depth++) {
        // AVM's partition_plane_context() reads xd->above_partition_context/left_partition_context
        // (wired directly to this array's storage, see init_ctx_na_ptrs_from_pcs(),
        // product_coding_loop.c) with raw bit-shift ops that expect a 0 baseline for "no
        // neighbour", not SVT's usual 0xFF (INVALID_NEIGHBOR_DATA) sentinel - same reasoning as the
        // dc-sign-level-coeff arrays below (USE_AV2_RDOQ comment).
        svt_aom_neighbor_array_unit_reset_zero(pcs->mdleaf_partition_na[depth][tile_idx]);
        if (pcs->hbd_md != SVT_10_BIT_MD) {
            svt_aom_neighbor_array_unit_reset(pcs->md_luma_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_tx_depth_1_luma_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_tx_depth_2_luma_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_cb_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_cr_recon_na[depth][tile_idx]);
        }
        if (pcs->hbd_md > SVT_8_BIT_MD || (pcs->scs->encoder_bit_depth > SVT_EIGHT_BIT && pcs->pic_bypass_encdec)) {
            svt_aom_neighbor_array_unit_reset(pcs->md_luma_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_tx_depth_1_luma_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_tx_depth_2_luma_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_cb_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset(pcs->md_cr_recon_na_16bit[depth][tile_idx]);
        }

#if USE_AV2_RDOQ
        // AVM get_txb_ctx asserts (value >> COEFF_CONTEXT_BITS) <= 2.
        // SVT's reset fills with 0xFF (INVALID_NEIGHBOR_DATA), which
        // yields 31 and trips the assertion. Zero-init is functionally
        // equivalent: SVT's svt_aom_get_txb_ctx adds 0 instead of
        // skipping the INVALID_NEIGHBOR_DATA branch — same result.
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_y_dcs_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_tx_depth_1_luma_dc_sign_level_coeff_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_cb_dc_sign_level_coeff_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_cr_dc_sign_level_coeff_na[depth][tile_idx]);
#else
        svt_aom_neighbor_array_unit_reset(pcs->md_y_dcs_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset(pcs->md_tx_depth_1_luma_dc_sign_level_coeff_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset(pcs->md_cb_dc_sign_level_coeff_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset(pcs->md_cr_dc_sign_level_coeff_na[depth][tile_idx]);
#endif
        svt_aom_neighbor_array_unit_reset(pcs->md_txfm_context_array[depth][tile_idx]);
    }

    return;
}

// If the ref intra percentage is below the TH, applying modulation to the MD lambda
#define LAMBDA_MOD_INTRA_TH 50
#define LAMBDA_MOD_INTRA_SCALING_FACTOR 138

// Computes and initializes the MD lambda for the current SB.
// The base RD multiplier is derived from the q-index and bit depth using
// av2_compute_rd_mult_based_on_qindex_bit_depth(). Frame- and SB-level
// lambda modulation is then applied, and the final values are stored in
// ctx->rdmult. When block lambda tuning is enabled, ctx->rdmult may be
// further adjusted on a per-block basis by svt_aom_set_tuned_blk_lambda(),
// while ctx->rdmult_sb retains the original SB-level lambda.
static void set_md_sb_lambda(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    ctx->rdmult[0] = (uint32_t)av2_compute_rd_mult_based_on_qindex_bit_depth(
        pcs->ppcs->av2_cm,
        ctx->qp_index,
        pcs->scs->allintra ? 0 : 1,
        pcs->scs->static_config.pred_structure == 1 ? 0 : 1,
        SVT_EIGHT_BIT);
    ctx->rdmult[1] = (uint32_t)av2_compute_rd_mult_based_on_qindex_bit_depth(
                         pcs->ppcs->av2_cm,
                         ctx->qp_index,
                         pcs->scs->allintra ? 0 : 1,
                         pcs->scs->static_config.pred_structure == 1 ? 0 : 1,
                         SVT_TEN_BIT)
        << 4;

    if (!pcs->scs->static_config.rtc && pcs->scs->stats_based_sb_lambda_modulation) {
        if (pcs->temporal_layer_index > 0) {
            if (pcs->ref_intra_percentage < LAMBDA_MOD_INTRA_TH) {
                ctx->rdmult[0] = (ctx->rdmult[0] * LAMBDA_MOD_INTRA_SCALING_FACTOR) >> 7;
                ctx->rdmult[1] = (ctx->rdmult[1] * LAMBDA_MOD_INTRA_SCALING_FACTOR) >> 7;
            }
        }
    }

    SequenceControlSet* scs          = pcs->scs;
    uint64_t            scale_factor = scs->static_config.lambda_scale_factors[pcs->ppcs->update_type];
    ctx->rdmult[0]                   = (uint32_t)((ctx->rdmult[0] * scale_factor) >> 7);
    ctx->rdmult[1]                   = (uint32_t)((ctx->rdmult[1] * scale_factor) >> 7);

    ctx->rdmult_sb[0] = ctx->rdmult[0];
    ctx->rdmult_sb[1] = ctx->rdmult[1];
}

void svt_aom_reset_mode_decision(SequenceControlSet* scs, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                 uint16_t tile_group_idx, uint32_t segment_index) {
    const bool rtc_tune = scs->static_config.rtc;
    ctx->hbd_md         = pcs->hbd_md;
    // Reset MD rate Estimation table to initial values by copying from md_rate_est_ctx
    ctx->md_rate_est_ctx = pcs->md_rate_est_ctx;
    // Reset CABAC Contexts

    // Reset Neighbor Arrays at start of new Segment / Picture
    if (segment_index == 0) {
        for (uint16_t r = pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_start_y;
             r < pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_end_y;
             r++) {
            for (uint16_t c = pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_start_x;
                 c < pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_end_x;
                 c++) {
                uint16_t tile_idx = c + r * pcs->ppcs->av1_cm->tiles_info.tile_cols;
                svt_aom_reset_mode_decision_neighbor_arrays(pcs, tile_idx);
            }
        }
        (void)scs;
    }
    //each segment enherits the bypass encdec from the picture level
    ctx->bypass_encdec = pcs->pic_bypass_encdec;

    if (!rtc_tune && (pcs->enc_mode <= ENC_M11 || pcs->temporal_layer_index != 0)) {
        ctx->rtc_use_N4_dct_dct_shortcut = 1;
    } else {
        ctx->rtc_use_N4_dct_dct_shortcut = 0;
    }
    return;
}

/******************************************************
 * Mode Decision Configure SB
 ******************************************************/
void svt_aom_mode_decision_configure_sb(ModeDecisionContext* ctx, PictureControlSet* pcs, uint16_t sb_qp) {
    /* Note(CHKN) : when Qp modulation varies QP on a sub-SB(CU) basis,  Lamda has to change based on Cu->QP , and then this code has to move inside the CU loop in MD */

    // Lambda Assignement
    ctx->qp_index = pcs->ppcs->frm_hdr.delta_q_params.delta_q_present || pcs->ppcs->r0_delta_qp_md
        ? sb_qp
        : pcs->ppcs->frm_hdr.quantization_params.base_q_idx;

    set_md_sb_lambda(pcs, ctx);

    ctx->hbd_pack_done = 0;

    return;
}
