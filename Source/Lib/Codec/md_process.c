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
#include <string.h>

#include "utility.h"
#include "md_process.h"
#include "rc_process.h"
#include "enc_mode_config.h"
#include "coding_loop.h"
#include "entropy_coding.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/encoder/tip_memo.h"

const int percents[2][FIXED_QP_OFFSET_COUNT] = {
    {75, 70, 60, 20, 15, 0}, {76, 60, 30, 15, 8, 4} // libaom offsets
};

static void drain_pc_tree_pool(ModeDecisionContext* ctx);

static void mode_decision_context_dctor(Ptr p) {
    ModeDecisionContext* obj = (ModeDecisionContext*)p;

    for (uint8_t depth = 0; depth < NA_TOT_CNT; depth++) {
        SVT_DELETE(obj->md_luma_recon_na[depth]);
        SVT_DELETE(obj->md_cb_recon_na[depth]);
        SVT_DELETE(obj->md_cr_recon_na[depth]);
        SVT_DELETE(obj->md_luma_recon_na_16bit[depth]);
        SVT_DELETE(obj->md_cb_recon_na_16bit[depth]);
        SVT_DELETE(obj->md_cr_recon_na_16bit[depth]);
        SVT_DELETE(obj->mdleaf_partition_na[depth]);
        SVT_DELETE(obj->mdleaf_partition_na_chroma[depth]);
        SVT_DELETE(obj->md_y_dcs_na[depth]);
        SVT_DELETE(obj->md_cb_dc_sign_level_coeff_na[depth]);
        SVT_DELETE(obj->md_cr_dc_sign_level_coeff_na[depth]);
    }

    SVT_FREE_ARRAY(obj->part_boundaries);
    SVT_FREE_ARRAY(obj->avm_eob.u);
    SVT_FREE_ARRAY(obj->avm_eob.v);
    SVT_FREE_ARRAY(obj->avm_bob.u);
    SVT_FREE_ARRAY(obj->avm_bob.v);
    SVT_FREE_ARRAY(obj->avm_txb_ctx.u);
    SVT_FREE_ARRAY(obj->avm_txb_ctx.v);
    SVT_FREE_ARRAY(obj->recon_map_uv);

    for (CandClass cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        SVT_FREE_ARRAY(obj->cand_buff_indices[cand_class_it]);
    }
    SVT_FREE_ARRAY(obj->best_candidate_index_array);
    for (int hx = 0; hx < 2; hx++) {
        for (int hy = 0; hy < 2; hy++) {
            SVT_FREE_ARRAY(obj->intrabc_hash_info.hash_value_buffer[hx][hy]);
        }
    }

    SVT_FREE_ALIGNED_ARRAY(obj->cand_bf_pool);
    SVT_FREE_ARRAY(obj->cand_tx_type_maps);
    SVT_FREE_ARRAY(obj->cand_bf_ptr_array);
    svt_aom_pic_buf_desc_pool_dctor(&obj->cand_pred_pool);
    svt_aom_pic_buf_desc_pool_dctor(&obj->cand_rec_coeff_pool);
    svt_aom_pic_buf_desc_pool_dctor(&obj->cand_quant_pool);
#if TEMP_NO_RECON
    svt_aom_pic_buf_desc_pool_dctor(&obj->cand_recon_pool);
#endif
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_luma_recon);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_chroma_recon);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_luma_recon8);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_temp_chroma_recon8);
    SVT_FREE_ALIGNED_ARRAY(obj->mrl_temp_luma_recon);
    SVT_FREE_ALIGNED_ARRAY(obj->mrl_temp_luma_recon8);
    SVT_FREE_ALIGNED_ARRAY(obj->intra_win_luma);
    SVT_FREE_ALIGNED_ARRAY(obj->intra_win_luma8);
    SVT_FREE_ALIGNED_ARRAY(obj->bawp_win[0]);
    SVT_FREE_ALIGNED_ARRAY(obj->bawp_win[1]);
    SVT_FREE_ALIGNED_ARRAY(obj->bawp_win[2]);
    SVT_FREE_ALIGNED_ARRAY(obj->bawp_off_pred[0]);
    SVT_FREE_ALIGNED_ARRAY(obj->bawp_off_pred[1]);
    SVT_FREE_ALIGNED_ARRAY(obj->fsc_save_recon);
    SVT_FREE_ALIGNED_ARRAY(obj->fsc_save_recon8);
    SVT_FREE_ALIGNED_ARRAY(obj->fsc_save_qcoeff);
    SVT_FREE_ALIGNED_ARRAY(obj->dlk_rd_luma);
    SVT_FREE_ALIGNED_ARRAY(obj->dlk_rd_src);
    for (int mode = 0; mode < INTERINTRA_MODES; mode++) {
        SVT_FREE_ALIGNED_ARRAY(obj->ii_intra_pred[mode]);
    }
    SVT_FREE_ALIGNED_ARRAY(obj->ii_inter_pred);
    SVT_FREE_ALIGNED_ARRAY(obj->ii_blend);
    for (int mode = 0; mode < INTERINTRA_MODES; mode++) {
        SVT_FREE_ALIGNED_ARRAY(obj->ii_intra_pred8[mode]);
    }
    SVT_FREE_ALIGNED_ARRAY(obj->ii_inter_pred8);
    SVT_FREE_ALIGNED_ARRAY(obj->ii_blend8);
    SVT_FREE_ALIGNED_ARRAY(obj->cwp_pred8[0]);
    SVT_FREE_ALIGNED_ARRAY(obj->cwp_pred8[1]);
    SVT_FREE_ARRAY(obj->dlk_rd_mi_save);
    SVT_FREE_ARRAY(obj->fast_cand_array);
    SVT_FREE_ARRAY(obj->mode_cache);
    SVT_FREE_ARRAY(obj->known_cost);
    SVT_FREE_ARRAY(obj->known_cost_tag);
    SVT_FREE_2D(obj->injected_mvs);
    SVT_FREE_ARRAY(obj->injected_ref_types);
    SVT_FREE_ARRAY(obj->fast_cost_array);
    SVT_FREE_ARRAY(obj->full_cost_array);
    SVT_FREE_ARRAY(obj->palette_cand_map);
    SVT_FREE_ARRAY(obj->palette_kmeans_data);
    SVT_FREE_ARRAY(obj->palette_cand_pmi);
    if (obj->av2x) {
        SVT_FREE(obj->av2x->tmp_conv_dst);
        SVT_FREE_ARRAY(obj->av2x->svt_warp_cost_memo);
        SVT_FREE_ALIGNED(obj->av2x->opfl_vxy_bufs);
        SVT_FREE_ALIGNED(obj->av2x->opfl_gxy_bufs);
        SVT_FREE_ALIGNED(obj->av2x->opfl_dst_bufs);
        SVT_FREE_ALIGNED(obj->av2x->opfl_tmp_bufs);
        SVT_FREE_ALIGNED(obj->av2x->omvs_scratch);
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            SVT_FREE_ARRAY(obj->av2x->e_mbd.interintra_top_neigh[plane]);
            SVT_FREE_ARRAY(obj->av2x->e_mbd.interintra_left_neigh[plane]);
        }
        SVT_FREE(obj->av2x->upsample_pred);
        SVT_FREE(obj->av2x->comp_rd_buffer.pred0);
        SVT_FREE(obj->av2x->comp_rd_buffer.pred1);
        SVT_FREE(obj->av2x->comp_rd_buffer.residual1);
        SVT_FREE(obj->av2x->comp_rd_buffer.diff10);
        SVT_FREE_ALIGNED_ARRAY(obj->av2x->e_mbd.cfl.recon_buf_q3);
        SVT_FREE_ALIGNED_ARRAY(obj->av2x->e_mbd.cfl.ac_buf_q3);
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            SVT_FREE_ALIGNED_ARRAY(obj->av2x->e_mbd.cfl.mhccp_ref_buf_q3[plane]);
        }
    }
    SVT_FREE_ARRAY(obj->av2x);
    av2_tip_memo_free(&obj->tip_unit_memo);

    // Free any BlkStruct(s) still allocated in the pc_tree, and the pc_tree nodes themselves
    // (should normally already be freed after each SB's encode_sb call via svt_aom_free_pc_tree,
    // but free defensively here too in case the context is destroyed mid-SB).
    svt_aom_free_pc_tree(obj);
    drain_pc_tree_pool(obj);
    svt_aom_reset_searched_blks(obj);
    SVT_FREE_ARRAY(obj->searched_blks);
    SVT_FREE_ARRAY(obj->searched_blks_used);
    svt_aom_drain_blk_pool(&obj->blk_pool);
    while (obj->bank_saves.all) {
        BankSave* save      = obj->bank_saves.all;
        obj->bank_saves.all = save->all_next;
        SVT_FREE(save);
    }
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

    if (obj->diffwtd_seg_mask) {
        SVT_FREE(obj->diffwtd_seg_mask);
    }

    SVT_DELETE(obj->tx_coeffs);
    SVT_FREE_ALIGNED_ARRAY(obj->cfl_win_coeff);
    SVT_FREE_ALIGNED_ARRAY(obj->cctx_scratch_qcoeff);
    SVT_FREE_ALIGNED_ARRAY(obj->cctx_scratch_search);
    SVT_DELETE(obj->temp_residual);
#if !TEMP_NO_RECON
    SVT_DELETE(obj->temp_recon_ptr);
#endif
    SVT_FREE_ARRAY(obj->full_cost_ssim_array);
}

void svt_aom_set_nics(SequenceControlSet* scs, NicScalingCtrls* scaling_ctrls, uint32_t mds1_count[CAND_CLASS_TOTAL],
                      uint32_t mds2_count[CAND_CLASS_TOTAL], uint32_t mds3_count[CAND_CLASS_TOTAL], uint8_t pic_type,
                      uint32_t qp);

/*
 * Allocate a BlkStruct on the fly, along with the MD-only sub-fields it needs (based on the current
 * ctx settings), when a block is first tested in MD (see pc_tree->block_data usage).
 */
// One pool list per allocation width x height: both are powers of two from 4 to 256 (log2 2 to 8), so
// (log2(width) - 2) * 8 + (log2(height) - 2) gives each pair its own list, 0 to 62
static int blk_pool_bucket(const BlkAllocKey* key) {
    return (svt_log2f(key->alloc_width) - 2) * 8 + (svt_log2f(key->alloc_height) - 2);
}

SvtErrorType svt_aom_alloc_blk_struct(ModeDecisionContext* ctx, const BlockGeom* blk_geom,
                                      const CHROMA_REF_INFO* chroma_ref_info, BlkStruct** blk_ptr_out) {
    uint16_t alloc_width  = blk_geom->bwidth;
    uint16_t alloc_height = blk_geom->bheight;
    if (chroma_ref_info && chroma_ref_info->offset_started) {
        alloc_width  = MAX(alloc_width, block_size_wide[chroma_ref_info->bsize_base]);
        alloc_height = MAX(alloc_height, block_size_high[chroma_ref_info->bsize_base]);
    }
    const int num_pix = blk_geom->bwidth * blk_geom->bheight;
    // Mirrors the "ctx->hbd_md > SVT_8_BIT_MD" condition used to bulk-allocate the 16bit neighbour
    // buffers in the ctor, plus 10-bit encodes with EncDec bypassed.
    const bool need_16bit = ctx->hbd_md > SVT_8_BIT_MD ||
        (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec);
    // Mirrors the "ctx->hbd_md != SVT_10_BIT_MD" condition used to bulk-allocate the 8bit neighbour
    // buffers in the ctor.
    const bool need_8bit = ctx->hbd_md != SVT_10_BIT_MD;

    BlkAllocKey key;
    memset(&key, 0, sizeof(key));
    key.bwidth       = blk_geom->bwidth;
    key.bheight      = blk_geom->bheight;
    key.alloc_width  = alloc_width;
    key.alloc_height = alloc_height;
    key.sb_size      = ctx->sb_size;
    key.palette      = ctx->pcs->ppcs->palette_level && num_pix <= MAX_PALETTE_SQUARE;
    key.coeff_tmp    = ctx->bypass_encdec;
    key.recon_10bit  = ctx->encoder_bit_depth > SVT_EIGHT_BIT;
    key.need_16bit   = need_16bit;
    key.need_8bit    = need_8bit;

    // Reuse a freed BlkStruct of the same sizes. Its buffers hold stale data, like freshly malloc'ed ones.
    BlkStructPool* pool = &ctx->blk_pool;
    for (BlkStruct** link = &pool->head[blk_pool_bucket(&key)]; *link; link = &(*link)->pool_next) {
        if (!memcmp(&(*link)->pool_key, &key, sizeof(key))) {
            BlkStruct* blk_ptr  = *link;
            *link               = blk_ptr->pool_next;
            blk_ptr->pool_next  = NULL;
            blk_ptr->segment_id = 0;
            blk_ptr->recon_id   = 0;
            blk_ptr->owners     = 1;
            *blk_ptr_out        = blk_ptr;
            return SVT_ErrorNone;
        }
    }

    BlkStruct* blk_ptr;
    SVT_MALLOC_ARRAY(blk_ptr, 1);
    blk_ptr->pool            = pool;
    blk_ptr->pool_next       = NULL;
    blk_ptr->initial_bank    = NULL;
    blk_ptr->initial_bank_id = 0;
    blk_ptr->pool_key  = key;
    blk_ptr->owners          = 1;

    blk_ptr->segment_id = 0;
    blk_ptr->recon_id   = 0;

    // avm av2_alloc_pmc(): palette color index map and map tokens (luma only)
    blk_ptr->color_index_map = NULL;
    blk_ptr->palette_tok     = NULL;
    if (key.palette) {
        SVT_MALLOC_ARRAY(blk_ptr->color_index_map, num_pix);
        SVT_MALLOC_ARRAY(blk_ptr->palette_tok, num_pix);
    }

    // tx type map at the block's own size, one entry per 4x4 unit
    SVT_MALLOC_ARRAY(blk_ptr->tx_type_map, (blk_geom->bwidth >> 2) * (blk_geom->bheight >> 2));

    SVT_MALLOC_ARRAY(blk_ptr->av1xd, 1);

    if (ctx->bypass_encdec) {
        PictureBufferDescInitData init_data;

        init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
        init_data.max_width          = alloc_width;
        init_data.max_height         = alloc_height;
        init_data.bit_depth          = SVT_THIRTYTWO_BIT;
        init_data.color_format       = (alloc_width > 4 && alloc_height > 4)
            ? ctx->color_format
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
        init_data.max_width          = alloc_width;
        init_data.max_height         = alloc_height;
        init_data.bit_depth          = ctx->encoder_bit_depth > SVT_EIGHT_BIT ? SVT_TEN_BIT : SVT_EIGHT_BIT;
        init_data.color_format       = (alloc_width > 4 && alloc_height > 4) ? ctx->color_format : SVT_YUV444;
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

    const uint16_t sb_size = ctx->sb_size;
    const uint16_t uv_top  = sb_size >> get_chroma_ssx(ctx->color_format);
    const uint16_t uv_left = sb_size >> get_chroma_ssy(ctx->color_format);

    if (need_16bit) {
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[1], uv_left);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[1], uv_top);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon_16bit[2], uv_left);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon_16bit[2], uv_top);
    }
    if (need_8bit) {
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[0], sb_size);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[1], uv_left);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[1], uv_top);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_left_recon[2], uv_left);
        SVT_MALLOC_ARRAY(blk_ptr->neigh_top_recon[2], uv_top);
    }

    *blk_ptr_out = blk_ptr;
    return SVT_ErrorNone;
}

// Frees a BlkStruct for real (whatever its pool)
static void free_blk_struct(BlkStruct* blk_ptr);

BankSave* svt_aom_bank_snapshot(ModeDecisionContext* ctx) {
    BankSavePool* const pool = &ctx->bank_saves;
    BankSave*           save = pool->cur;
    if (!save || pool->cur_id != ctx->bank_id) {
        save = pool->free;
        if (save) {
            pool->free = save->next;
        } else {
            SVT_MALLOC_OBJECT_NO_CHECK(save);
            assert(save);
            save->pool     = pool;
            save->all_next = pool->all;
            pool->all      = save;
        }
        save->refs   = 0;
        save->filled = false;
        pool->cur    = save;
        pool->cur_id = ctx->bank_id;
    }
    save->refs++;
    return save;
}

void svt_aom_bank_release(BankSave** save_ptr) {
    BankSave* const save = *save_ptr;
    if (!save) {
        return;
    }
    *save_ptr = NULL;
    assert(save->refs > 0);
    if (--save->refs == 0) {
        BankSavePool* const pool = save->pool;
        if (pool->cur == save) {
            pool->cur = NULL;
        }
        save->next = pool->free;
        pool->free = save;
    }
}

void svt_aom_bank_before_change(ModeDecisionContext* ctx) {
    BankSavePool* const pool = &ctx->bank_saves;
    BankSave* const     cur  = pool->cur;
    if (!cur) {
        return;
    }
    assert(cur->filled || pool->cur_id == ctx->bank_id);
    if (!cur->filled) {
        const MACROBLOCKD* const xd = &ctx->av2x->e_mbd;
        cur->ref_mv_bank            = xd->ref_mv_bank;
        cur->warp_param_bank        = xd->warp_param_bank;
        cur->filled                 = true;
    }
    pool->cur = NULL;
}

void svt_aom_bank_restore(ModeDecisionContext* ctx, BankSave* save, uint64_t bank_id) {
    svt_aom_bank_before_change(ctx);
    assert(save && save->filled);
    MACROBLOCKD* const xd  = &ctx->av2x->e_mbd;
    xd->ref_mv_bank        = save->ref_mv_bank;
    xd->warp_param_bank    = save->warp_param_bank;
    ctx->bank_id           = bank_id;
    ctx->bank_saves.cur    = save;
    ctx->bank_saves.cur_id = bank_id;
}

void svt_aom_free_blk_struct(BlkStruct** blk_ptr_ptr) {
    BlkStruct* blk_ptr = *blk_ptr_ptr;
    if (!blk_ptr) {
        return;
    }
    *blk_ptr_ptr = NULL;
    if (--blk_ptr->owners) {
        return;
    }
    svt_aom_bank_release(&blk_ptr->initial_bank);
    if (blk_ptr->pool) {
        BlkStruct** head   = &blk_ptr->pool->head[blk_pool_bucket(&blk_ptr->pool_key)];
        blk_ptr->pool_next = *head;
        *head              = blk_ptr;
        return;
    }
    free_blk_struct(blk_ptr);
}

void svt_aom_reset_searched_blks(ModeDecisionContext* ctx) {
    for (uint32_t i = 0; i < ctx->searched_blks_cnt; i++) {
        svt_aom_free_blk_struct(&ctx->searched_blks[ctx->searched_blks_used[i]].blk);
    }
    ctx->searched_blks_cnt = 0;
}

void svt_aom_drain_blk_pool(BlkStructPool* pool) {
    for (int b = 0; b < BLK_POOL_BUCKETS; b++) {
        while (pool->head[b]) {
            BlkStruct* blk_ptr = pool->head[b];
            pool->head[b]      = blk_ptr->pool_next;
            free_blk_struct(blk_ptr);
        }
    }
}

static void free_blk_struct(BlkStruct* blk_ptr) {
    SVT_FREE_ARRAY(blk_ptr->color_index_map);
    blk_ptr->color_index_map = NULL;
    SVT_FREE_ARRAY(blk_ptr->palette_tok);
    blk_ptr->palette_tok = NULL;

    SVT_DELETE(blk_ptr->coeff_tmp);
    SVT_DELETE(blk_ptr->recon_tmp);
    SVT_FREE_ARRAY(blk_ptr->tx_type_map);
    SVT_FREE_ARRAY(blk_ptr->av1xd);

    for (int i = 0; i < 3; i++) {
        SVT_FREE_ARRAY(blk_ptr->neigh_left_recon[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_top_recon[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_left_recon_16bit[i]);
        SVT_FREE_ARRAY(blk_ptr->neigh_top_recon_16bit[i]);
    }

    SVT_FREE_ARRAY(blk_ptr);
}

/*
 * Allocate a single PC_TREE node on the fly (parent may be NULL for the root node). The caller
 * is responsible for linking the returned node into parent->split[index] (or ctx->pc_tree for
 * the root).
 */
PC_TREE* svt_aom_alloc_pc_tree_node(ModeDecisionContext* ctx, const AV2_COMMON* const cm, PC_TREE* parent, int index,
                                    BLOCK_SIZE bsize, int mi_row, int mi_col, TREE_TYPE tree_type) {
    // Reuse a freed node, cleared like a freshly calloc'ed one
    PC_TREE* pc_tree = ctx->pc_tree_pool;
    if (pc_tree) {
        ctx->pc_tree_pool = pc_tree->pool_next;
        memset(pc_tree, 0, sizeof(*pc_tree));
    } else {
        SVT_NO_THROW_CALLOC(pc_tree, 1, sizeof(*pc_tree));
    }
    pc_tree->pool   = &ctx->pc_tree_pool;
    pc_tree->parent = parent;
    pc_tree->index  = index;
    pc_tree->bsize  = bsize;
    pc_tree->mi_row = mi_row;
    pc_tree->mi_col = mi_col;
    pc_tree->depth  = parent ? parent->depth + 1 : 0;
    assert(pc_tree->depth < MAX_MD_PARTITION_RECURSION_DEPTH &&
           "MAX_MD_PARTITION_RECURSION_DEPTH exceeded - increase the constant (pcs.h)");
    pc_tree->rdc.valid     = 0;
    pc_tree->region_budget = INT64_MAX;
    // region_type: the region the node is in, inherited from the parent.
    // The root defaults to INTRA_REGION.
    pc_tree->region_type = parent ? parent->region_type : INTRA_REGION;
    // SDP: the tree type this node belongs to, and the CfL / extended-SDP flags, inherited
    // from the parent for now
    pc_tree->tree_type                                = tree_type;
    pc_tree->is_cfl_allowed_for_this_chroma_partition = parent ? parent->is_cfl_allowed_for_this_chroma_partition
                                                               : CFL_ALLOWED_FOR_CHROMA;
    pc_tree->extended_sdp_allowed_flag                = parent ? parent->extended_sdp_allowed_flag : 0;
    // Extended SDP: set while the parent's flag is set and the parent's size and partition allow it. The root's flag is set by the caller.
    pc_tree->extended_sdp_allowed_flag = parent && parent->extended_sdp_allowed_flag
        ? (uint8_t)is_extended_sdp_allowed(cm->seq_params.enable_extended_sdp, parent->bsize, parent->partition)
        : 0;

    if (!parent) {
        pc_tree->sb_root_partition_info = INVALID_INTRABC_SB_PARTITION;
    } else if (parent->bsize == cm->sb_size) {
        pc_tree->sb_root_partition_info = parent->partition == PARTITION_VERT ? SB_VERT_PARTITION
            : (parent->partition == PARTITION_HORZ || parent->partition == PARTITION_SPLIT)
            ? SB_HORZ_OR_QUAD_PARTITION
            : INVALID_INTRABC_SB_PARTITION;
    } else {
        pc_tree->sb_root_partition_info = parent->sb_root_partition_info;
    }

    set_chroma_ref_info(tree_type,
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

static void reset_pc_tree_node_recursive(PC_TREE* pc_tree) {
    if (!pc_tree) {
        return;
    }

    // Clear search results while keeping node geometry and tree structure.
    // partition is reset explicitly because PARTITION_NONE is 0.
    pc_tree->partition              = PARTITION_INVALID;
    pc_tree->rdc.valid              = 0;
    pc_tree->rdc.rd_cost            = 0;
    pc_tree->no_split_rdc.valid     = 0;
    pc_tree->no_split_rdc.rd_cost   = 0;
    pc_tree->best_split_rdc.valid   = 0;
    pc_tree->best_split_rdc.rd_cost = 0;
    pc_tree->tested_blk             = false;

    for (int partition = 0; partition < ALL_PARTITION_TYPES; ++partition) {
        for (int i = 0; i < svt_aom_num_av2_partition_subblocks(partition); ++i) {
            reset_pc_tree_node_recursive(pc_tree->split[partition][i]);
        }
    }
}

/*
 * Clear the previous pass's search results while keeping the allocated tree.
 */
void svt_aom_reset_pc_tree(ModeDecisionContext* ctx) {
    reset_pc_tree_node_recursive(ctx->pc_tree);
}

static void free_pc_tree_node_recursive(PC_TREE* pc_tree) {
    if (!pc_tree) {
        return;
    }

    svt_aom_free_blk_struct(&pc_tree->blk_data);
    // Extended SDP: free the intra-region trees of the node
    free_pc_tree_node_recursive(pc_tree->region_luma);
    free_pc_tree_node_recursive(pc_tree->region_chroma);

    for (int partition = 0; partition < ALL_PARTITION_TYPES; ++partition) {
        for (int i = 0; i < svt_aom_num_av2_partition_subblocks(partition); ++i) {
            free_pc_tree_node_recursive(pc_tree->split[partition][i]);
        }
    }
    pc_tree->pool_next = *pc_tree->pool;
    *pc_tree->pool     = pc_tree;
}

static void drain_pc_tree_pool(ModeDecisionContext* ctx) {
    while (ctx->pc_tree_pool) {
        PC_TREE* pc_tree  = ctx->pc_tree_pool;
        ctx->pc_tree_pool = pc_tree->pool_next;
        SVT_FREE(pc_tree);
    }
}

void svt_aom_free_pc_tree_blk_data(PC_TREE* pc_tree, bool keep_regions) {
    if (!pc_tree) {
        return;
    }
    svt_aom_free_blk_struct(&pc_tree->blk_data);
    pc_tree->tested_blk = false;
    if (!keep_regions) {
        svt_aom_free_pc_tree_regions(pc_tree);
    }
    for (int partition = 0; partition < ALL_PARTITION_TYPES; ++partition) {
        for (int i = 0; i < svt_aom_num_av2_partition_subblocks(partition); ++i) {
            svt_aom_free_pc_tree_blk_data(pc_tree->split[partition][i], false);
        }
    }
}

/*
 * Free the BlkStruct(s) allocated on the fly during MD (stored in pc_tree->block_data) along
 * with the pc_tree nodes themselves, recursively. Should be called once the pc_tree is no
 * longer needed (e.g. after svt_aom_encode_sb for the current SB has completed).
 */
void svt_aom_free_pc_tree(ModeDecisionContext* ctx) {
    free_pc_tree_node_recursive(ctx->pc_tree);
    ctx->pc_tree = NULL;
    free_pc_tree_node_recursive(ctx->pc_tree_chroma);
    ctx->pc_tree_chroma = NULL;
}

void svt_aom_free_pc_tree_shape(PC_TREE* pc_tree, PARTITION_TYPE partition) {
    if (partition == PARTITION_NONE || partition == PARTITION_INVALID) {
        return;
    }
    for (int i = 0; i < svt_aom_num_av2_partition_subblocks(partition); ++i) {
        free_pc_tree_node_recursive(pc_tree->split[partition][i]);
        pc_tree->split[partition][i] = NULL;
    }
}

void svt_aom_free_pc_tree_regions(PC_TREE* pc_tree) {
    free_pc_tree_node_recursive(pc_tree->region_luma);
    pc_tree->region_luma = NULL;
    free_pc_tree_node_recursive(pc_tree->region_chroma);
    pc_tree->region_chroma = NULL;
}

/******************************************************
 * Mode Decision Context Constructor
 ******************************************************/
SvtErrorType svt_aom_mode_decision_context_ctor(ModeDecisionContext* ctx, SequenceControlSet* scs,
                                                SvtColorFormat color_format, uint16_t sb_size, EncMode enc_mode,
                                                uint32_t encoder_bit_depth,
                                                Fifo*    mode_decision_configuration_input_fifo_ptr,
                                                Fifo* mode_decision_output_fifo_ptr, uint8_t enable_hbd_mode_decision) {
    const bool allintra = scs->allintra;
    const bool rtc_tune = scs->static_config.rtc;
    uint32_t   buffer_index;

    ctx->dctor   = mode_decision_context_dctor;
    ctx->sb_size = sb_size;
    memset(ctx->md_luma_recon_na, 0, sizeof(ctx->md_luma_recon_na));
    memset(ctx->md_cb_recon_na, 0, sizeof(ctx->md_cb_recon_na));
    memset(ctx->md_cr_recon_na, 0, sizeof(ctx->md_cr_recon_na));
    memset(ctx->md_luma_recon_na_16bit, 0, sizeof(ctx->md_luma_recon_na_16bit));
    memset(ctx->md_cb_recon_na_16bit, 0, sizeof(ctx->md_cb_recon_na_16bit));
    memset(ctx->md_cr_recon_na_16bit, 0, sizeof(ctx->md_cr_recon_na_16bit));
    memset(ctx->mdleaf_partition_na, 0, sizeof(ctx->mdleaf_partition_na));
    memset(ctx->mdleaf_partition_na_chroma, 0, sizeof(ctx->mdleaf_partition_na_chroma));
    memset(ctx->md_y_dcs_na, 0, sizeof(ctx->md_y_dcs_na));
    memset(ctx->md_cb_dc_sign_level_coeff_na, 0, sizeof(ctx->md_cb_dc_sign_level_coeff_na));
    memset(ctx->md_cr_dc_sign_level_coeff_na, 0, sizeof(ctx->md_cr_dc_sign_level_coeff_na));
    // The SB-sized scratch is sized for the sequence SB, the largest one a frame can use
    const uint32_t sb_square = (uint32_t)sb_size * sb_size;
    // 8-bit encodes: no 16-bit-only scratch (their MD runs on the 8-bit buffers), and the scratch they share with
    // 10-bit encodes, read as 8-bit samples, at 8-bit size
    const bool   lbd_only     = encoder_bit_depth == SVT_EIGHT_BIT;
    const size_t sample_bytes = lbd_only ? sizeof(uint8_t) : sizeof(uint16_t);

    SVT_MALLOC_ARRAY(ctx->part_boundaries, MAX_MD_PARTITION_RECURSION_DEPTH * MAX_MIB_SQUARE);
    ctx->color_format = color_format;
    {
        // Chroma arrays indexed by the 4x4 units of the chroma plane, for the largest SB
        const uint32_t ss_x           = get_chroma_ssx(color_format);
        const uint32_t ss_y           = get_chroma_ssy(color_format);
        ctx->txb_block_index_uv_count = MAX_TXB_BLOCK_INDEX_UV(ss_x, ss_y);
        const uint32_t n_uv           = ctx->txb_block_index_uv_count;
        SVT_CALLOC_ARRAY(ctx->avm_eob.u, n_uv);
        SVT_CALLOC_ARRAY(ctx->avm_eob.v, n_uv);
        SVT_CALLOC_ARRAY(ctx->avm_bob.u, n_uv);
        SVT_CALLOC_ARRAY(ctx->avm_bob.v, n_uv);
        SVT_CALLOC_ARRAY(ctx->avm_txb_ctx.u, n_uv);
        SVT_CALLOC_ARRAY(ctx->avm_txb_ctx.v, n_uv);
        SVT_CALLOC_ARRAY(ctx->recon_map_uv, MAX_MIB_SQUARE >> (ss_x + ss_y));
    }

    ctx->hbd_md = enable_hbd_mode_decision;

    {
        const uint32_t ss_x         = get_chroma_ssx(color_format);
        const uint32_t ss_y         = get_chroma_ssy(color_format);
        const uint32_t na_max_pic_w = (uint32_t)scs->max_input_luma_width + 2 * sb_size;
        const uint32_t na_max_pic_h = (uint32_t)scs->max_input_luma_height + 2 * sb_size;
        for (uint8_t depth = 0; depth < NA_TOT_CNT; depth++) {
            SVT_NEW(ctx->mdleaf_partition_na[depth],
                    svt_aom_neighbor_array_unit_ctor,
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(PARTITION_CONTEXT),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
            SVT_NEW(ctx->mdleaf_partition_na_chroma[depth],
                    svt_aom_neighbor_array_unit_ctor,
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(PARTITION_CONTEXT),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
            SVT_NEW(ctx->md_y_dcs_na[depth],
                    svt_aom_neighbor_array_unit_ctor,
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
            SVT_NEW(ctx->md_cb_dc_sign_level_coeff_na[depth],
                    svt_aom_neighbor_array_unit_ctor,
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
            SVT_NEW(ctx->md_cr_dc_sign_level_coeff_na[depth],
                    svt_aom_neighbor_array_unit_ctor,
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
            if (enable_hbd_mode_decision != SVT_10_BIT_MD) {
                SVT_NEW(ctx->md_luma_recon_na[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w,
                        na_max_pic_h,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
                SVT_NEW(ctx->md_cb_recon_na[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w >> ss_x,
                        na_max_pic_h >> ss_y,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
                SVT_NEW(ctx->md_cr_recon_na[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w >> ss_x,
                        na_max_pic_h >> ss_y,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
            }
            if (enable_hbd_mode_decision > SVT_8_BIT_MD) {
                SVT_NEW(ctx->md_luma_recon_na_16bit[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w,
                        na_max_pic_h,
                        sizeof(uint16_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
                SVT_NEW(ctx->md_cb_recon_na_16bit[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w >> ss_x,
                        na_max_pic_h >> ss_y,
                        sizeof(uint16_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
                SVT_NEW(ctx->md_cr_recon_na_16bit[depth],
                        svt_aom_neighbor_array_unit_ctor,
                        na_max_pic_w >> ss_x,
                        na_max_pic_h >> ss_y,
                        sizeof(uint16_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK);
            }
            // Picture arrays are zeroed at frame start. Zero these per-thread arrays too:
            // get_txb_ctx asserts that DC-sign context is 0..2.
            svt_aom_neighbor_array_unit_reset_zero(ctx->mdleaf_partition_na[depth]);
            svt_aom_neighbor_array_unit_reset_zero(ctx->mdleaf_partition_na_chroma[depth]);
            svt_aom_neighbor_array_unit_reset_zero(ctx->md_y_dcs_na[depth]);
            svt_aom_neighbor_array_unit_reset_zero(ctx->md_cb_dc_sign_level_coeff_na[depth]);
            svt_aom_neighbor_array_unit_reset_zero(ctx->md_cr_dc_sign_level_coeff_na[depth]);
            if (ctx->md_luma_recon_na[depth]) {
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_luma_recon_na[depth]);
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_cb_recon_na[depth]);
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_cr_recon_na[depth]);
            }
            if (ctx->md_luma_recon_na_16bit[depth]) {
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_luma_recon_na_16bit[depth]);
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_cb_recon_na_16bit[depth]);
                svt_aom_neighbor_array_unit_reset_zero(ctx->md_cr_recon_na_16bit[depth]);
            }
        }
    }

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
        for (uint8_t is_base = 0; is_base < 2; is_base++) {
            uint8_t nic_level         = svt_aom_get_nic_level_default(enc_mode, is_base);
            uint8_t nic_scaling_level = svt_aom_set_nic_controls(NULL, nic_level);
            min_nic_scaling_level     = MIN(min_nic_scaling_level, nic_scaling_level);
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

        const int32_t min_qp_allowed = scs->static_config.min_qp_allowed;
        const int32_t max_qp_allowed = scs->static_config.max_qp_allowed;
        for (uint8_t pic_type = 0; pic_type < NICS_PIC_TYPE; pic_type++) {
            for (int32_t qp = min_qp_allowed; qp <= max_qp_allowed; qp++) {
                svt_aom_set_nics(
                    scs, &scaling_ctrls, mds1_count, mds2_count, mds3_count, pic_type, (uint32_t)MAX(0, qp));

                uint32_t nics = 0;
                for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
                    nics += mds1_count[cidx];
                }
                max_nics = MAX(max_nics, nics);
            }
        }
    }

    max_nics += CAND_CLASS_TOTAL; //need one extra temp buffer for each fast loop call
    ctx->max_nics                     = max_nics;

    // Cfl scratch memory
    ctx->cfl_recon_staged = false;
    {
        const uint32_t cfl_w      = CFL_NBR_LUMA_DIM;
        const uint32_t cfl_h      = CFL_NBR_LUMA_DIM;
        ctx->cfl_temp_luma_stride = cfl_w;
        const uint32_t cfl_cw       = CFL_NBR_CHROMA_DIM;
        const uint32_t cfl_ch       = CFL_NBR_CHROMA_DIM;
        ctx->cfl_temp_chroma_stride = cfl_cw;
        if (!lbd_only) {
            SVT_MALLOC_ALIGNED(ctx->cfl_temp_luma_recon, sizeof(uint16_t) * cfl_w * cfl_h);
            SVT_MALLOC_ALIGNED(ctx->cfl_temp_chroma_recon, sizeof(uint16_t) * cfl_cw * cfl_ch);
        }
        ctx->cfl_lbd = false;
        if (encoder_bit_depth == SVT_EIGHT_BIT) {
            SVT_MALLOC_ALIGNED(ctx->cfl_temp_luma_recon8, cfl_w * cfl_h);
            SVT_MALLOC_ALIGNED(ctx->cfl_temp_chroma_recon8, cfl_cw * cfl_ch);
        }
    }
    // Partition-search trial deblock scratch (16-bit luma, block + DLK_RD_MARGIN above/left)
    {
        const uint32_t dim      = (uint32_t)ctx->sb_size + DLK_RD_MARGIN;
        ctx->dlk_rd_luma_stride = dim;
        SVT_MALLOC_ALIGNED(ctx->dlk_rd_luma, sizeof(uint16_t) * dim * dim);
        SVT_MALLOC_ALIGNED(ctx->dlk_rd_src, sizeof(uint16_t) * dim * dim);
        const uint32_t mi_dim = (uint32_t)ctx->sb_size >> MI_SIZE_LOG2;
        SVT_MALLOC_ARRAY(ctx->dlk_rd_mi_save, mi_dim * mi_dim);
    }
    // MRLS scratch memory
    ctx->mrl_recon_staged   = false;
    ctx->mrl_nbr_staged_hbd = -1;
    ctx->mrl_nbr_staged_lbd = false;
    {
        const uint32_t mrl_w      = MRL_NBR_LUMA_DIM;
        const uint32_t mrl_h      = MRL_NBR_LUMA_DIM;
        ctx->mrl_temp_luma_stride = mrl_w;
        if (!lbd_only) {
            SVT_MALLOC_ALIGNED(ctx->mrl_temp_luma_recon, sizeof(uint16_t) * mrl_w * mrl_h);
        }
        SVT_MALLOC_ALIGNED(ctx->mrl_temp_luma_recon8, sizeof(uint8_t) * mrl_w * mrl_h);
    }
    // Luma window of the intra blocks coded with a TX partition
    ctx->intra_win_stride = INTRA_WIN_DIM_X(sb_size);
    if (lbd_only) {
        SVT_MALLOC_ALIGNED(ctx->intra_win_luma8, INTRA_WIN_DIM_X(sb_size) * INTRA_WIN_DIM_Y(sb_size));
    } else {
        SVT_MALLOC_ALIGNED(ctx->intra_win_luma, sizeof(uint16_t) * INTRA_WIN_DIM_X(sb_size) * INTRA_WIN_DIM_Y(sb_size));
    }
    // The BAWP window and the saved chroma prediction hold samples of the encode's size, the chroma ones the chroma of
    // an SB of the color format
    const uint32_t bawp_uv_w = (uint32_t)ctx->sb_size >> get_chroma_ssx(color_format);
    const uint32_t bawp_uv_h = (uint32_t)ctx->sb_size >> get_chroma_ssy(color_format);
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        const uint32_t w            = plane ? bawp_uv_w : (uint32_t)ctx->sb_size;
        const uint32_t h            = plane ? bawp_uv_h : (uint32_t)ctx->sb_size;
        ctx->bawp_win_stride[plane] = w + BAWP_WIN_LEFT_MARGIN;
        SVT_MALLOC_ALIGNED(ctx->bawp_win[plane],
                           sample_bytes * ctx->bawp_win_stride[plane] * (h + BAWP_WIN_TOP_MARGIN));
    }
    for (int i = 0; i < 2; ++i) {
        SVT_MALLOC_ALIGNED(ctx->bawp_off_pred[i], sample_bytes * bawp_uv_w * bawp_uv_h);
    }
    {
        const uint32_t n = (uint32_t)ctx->sb_size * ctx->sb_size;
        if (!lbd_only) {
            SVT_MALLOC_ALIGNED(ctx->fsc_save_recon, sizeof(uint16_t) * n);
        }
        if (encoder_bit_depth == SVT_EIGHT_BIT) {
            SVT_MALLOC_ALIGNED(ctx->fsc_save_recon8, n);
        }
        SVT_MALLOC_ALIGNED(ctx->fsc_save_qcoeff, sizeof(int32_t) * n);
    }
    // MD rate estimation memory
    SVT_CALLOC_ARRAY(ctx->rate_est_table, 1);
    const int sb_mi           = sb_size >> MI_SIZE_LOG2;
    uint32_t  mode_cache_size = 0;
    for (int region_type = 0; region_type < REGION_TYPES; region_type++) {
        for (int bsize = 0; bsize < BLOCK_SIZES_ALL; bsize++) {
            const int cols = mi_size_wide[bsize] > sb_mi ? 0 : sb_mi / md_mode_cache_step(mi_size_wide[bsize]);
            const int rows = mi_size_high[bsize] > sb_mi ? 0 : sb_mi / md_mode_cache_step(mi_size_high[bsize]);
            ctx->mode_cache_stride[bsize]              = (uint8_t)cols;
            ctx->mode_cache_offset[region_type][bsize] = mode_cache_size;
            mode_cache_size += (uint32_t)(rows * cols) * MD_NUM_CACHED_MODES;
        }
    }
    ctx->mode_cache_size = mode_cache_size;
    SVT_CALLOC_ARRAY(ctx->mode_cache, mode_cache_size);
    {
        const int      part_level = allintra ? get_partition_level_allintra(enc_mode)
            : rtc_tune                       ? get_partition_level_rtc(enc_mode)
                                             : get_partition_level_default(enc_mode, scs->input_resolution, 1);
        PartitionCtrls part_ctrls = {0};
        set_partition_ctrls(NULL, &part_ctrls, (uint8_t)part_level, NULL);
        if (part_ctrls.known_cost_exit_shift) {
            SVT_CALLOC_ARRAY(ctx->known_cost, BLOCK_SIZES_ALL * MAX_MIB_SQUARE);
            SVT_CALLOC_ARRAY(ctx->known_cost_tag, BLOCK_SIZES_ALL * MAX_MIB_SQUARE);
        }
        if (part_ctrls.reuse_searched_blks) {
            SVT_CALLOC_ARRAY(ctx->searched_blks, SEARCHED_BLKS_CNT);
            SVT_MALLOC_ARRAY(ctx->searched_blks_used, SEARCHED_BLKS_CNT);
        }
    }
    ctx->intra_luma_limit = INT64_MAX;
    // Per-context IBC hash-search scratch (each MD thread hashes independently).
    ctx->intrabc_hash_info.g_crc_initialized = 0;
    av2_hash_table_init(&ctx->intrabc_hash_info);
    for (int hx = 0; hx < 2; hx++) {
        for (int hy = 0; hy < 2; hy++) {
            SVT_MALLOC_ARRAY(ctx->intrabc_hash_info.hash_value_buffer[hx][hy], AVM_BUFFER_SIZE_FOR_BLOCK_HASH);
        }
    }
    // Allocate buffer for inter-inter compound prediction
    if (get_inter_compound_level(enc_mode, 1)) {
        // (8-bit encodes store 8-bit predictions)
        for (int i = 0; i < NEAREST_NEAR_MV_CNT; i++) {
            SVT_MALLOC(ctx->cmp_store.pred0_buf[i], sb_size * sb_size * sample_bytes);
            SVT_MALLOC(ctx->cmp_store.pred1_buf[i], sb_size * sb_size * sample_bytes);
        }
        SVT_MALLOC(ctx->diffwtd_seg_mask, sb_size * sb_size * sizeof(ctx->diffwtd_seg_mask[0]));
    }

    // Fast Candidate Array
    uint16_t max_can_count = svt_aom_get_max_can_count(enc_mode);
    SVT_MALLOC_ARRAY(ctx->fast_cand_array, max_can_count);
    SVT_MALLOC_2D(ctx->injected_mvs, max_can_count, 2);
    SVT_MALLOC_ARRAY(ctx->injected_ref_types, max_can_count);

    // Set buffers for MD palette search to NULL; will be init'd at runtime if needed

    // Cost Arrays
    SVT_MALLOC_ARRAY(ctx->fast_cost_array, ctx->max_nics);
    SVT_MALLOC_ARRAY(ctx->full_cost_array, ctx->max_nics);
    SVT_MALLOC_ARRAY(ctx->full_cost_ssim_array, ctx->max_nics);
    // Candidate Buffers

    SVT_CALLOC(ctx->av2x, 1, sizeof(*(ctx->av2x)));
    // CfL / MHCCP buffers: only the MD xd predicts intra, the other MACROBLOCKDs leave them NULL
    {
        CFL_CTX* const cfl = &ctx->av2x->e_mbd.cfl;
        SVT_CALLOC_ALIGNED_ARRAY(cfl->recon_buf_q3, CFL_BUF_SQUARE);
        SVT_CALLOC_ALIGNED_ARRAY(cfl->ac_buf_q3, CFL_BUF_SQUARE);
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            SVT_CALLOC_ALIGNED_ARRAY(cfl->mhccp_ref_buf_q3[plane], CFL_BUF_SQUARE * 4);
        }
    }

    SVT_CALLOC(ctx->av2x->tmp_conv_dst, MAX_SB_SIZE * MAX_SB_SIZE, sizeof(uint16_t));
    ctx->av2x->e_mbd.tmp_conv_dst = ctx->av2x->tmp_conv_dst;
    SVT_CALLOC_ARRAY(ctx->av2x->svt_warp_cost_memo, WARP_COST_MEMO_SIZE);
    // Optical-flow refinement scratch, allocated as in the avm encoder (encoder.c)
    SVT_CALLOC_ALIGNED_ARRAY(ctx->av2x->opfl_vxy_bufs, N_OF_OFFSETS * 4);
    ctx->av2x->e_mbd.opfl_vxy_bufs = ctx->av2x->opfl_vxy_bufs;
    SVT_CALLOC_ALIGNED_ARRAY(ctx->av2x->opfl_gxy_bufs, MAX_SB_SQUARE * 4);
    ctx->av2x->e_mbd.opfl_gxy_bufs = ctx->av2x->opfl_gxy_bufs;
    SVT_CALLOC_ALIGNED_ARRAY(ctx->av2x->opfl_dst_bufs, MAX_SB_SQUARE * 2);
    ctx->av2x->e_mbd.opfl_dst_bufs = ctx->av2x->opfl_dst_bufs;
    SVT_CALLOC_ALIGNED_ARRAY(ctx->av2x->opfl_tmp_bufs, MAX_SB_SQUARE * 2);
    ctx->av2x->e_mbd.opfl_tmp_bufs = ctx->av2x->opfl_tmp_bufs;
    SVT_MALLOC_ALIGNED_ARRAY(ctx->av2x->omvs_scratch, 6 * MAX_SB_SQUARE);
    SVT_CALLOC(ctx->av2x->upsample_pred, ((sb_size + 16) + 16) * MAX_SB_SIZE, sizeof(uint16_t));
    ctx->av2x->e_mbd.tmp_upsample_pred  = ctx->av2x->upsample_pred;
    ctx->av2x->e_mbd.tmp_upsample_pred8 = (uint8_t*)ctx->av2x->upsample_pred;
    // (8-bit encodes: the CWP search has its own 8-bit predictions, these two are the 8-bit compound store scratch)
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.pred0, sb_square, sample_bytes);
    if (encoder_bit_depth == SVT_EIGHT_BIT) {
        SVT_MALLOC_ALIGNED_ARRAY(ctx->cwp_pred8[0], sb_square);
        SVT_MALLOC_ALIGNED_ARRAY(ctx->cwp_pred8[1], sb_square);
    }
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.pred1, sb_square, sample_bytes);
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.residual1, sb_square, sizeof(int16_t));
    SVT_CALLOC(ctx->av2x->comp_rd_buffer.diff10, sb_square, sizeof(int16_t));

    // pc_tree is allocated on the fly, one node at a time (see svt_aom_alloc_pc_tree_node/
    // svt_aom_free_pc_tree); the root is allocated before MD starts for each SB.
    ctx->pc_tree      = NULL;
    ctx->pc_tree_pool = NULL;
    ctx->bank_id_last = 0;
    svt_aom_new_bank_id(ctx);
    // the first reset of prev_partition clears the whole array
    ctx->prev_partition_set_cnt = PREV_PARTITION_SET_MAX + 1;
    ctx->prev_rd_bound_set_cnt  = PREV_PARTITION_SET_MAX + 1;

    for (CandClass cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        SVT_MALLOC_ARRAY(ctx->cand_buff_indices[cand_class_it], ctx->max_nics);
    }

    SVT_MALLOC_ARRAY(ctx->best_candidate_index_array, ctx->max_nics);
    PictureBufferDescInitData thirty_two_width_picture_buffer_desc_init_data = {0};
#if !TEMP_NO_RECON
    PictureBufferDescInitData picture_buffer_desc_init_data = {0};

    picture_buffer_desc_init_data.max_width          = sb_size;
    picture_buffer_desc_init_data.max_height         = sb_size;
    picture_buffer_desc_init_data.bit_depth          = ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT;
    picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
#endif

    thirty_two_width_picture_buffer_desc_init_data.max_width          = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.max_height         = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.bit_depth          = SVT_THIRTYTWO_BIT;
    thirty_two_width_picture_buffer_desc_init_data.color_format       = color_format;
    thirty_two_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;

    SVT_NEW(ctx->tx_coeffs, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
    SVT_MALLOC_ALIGNED_ARRAY(ctx->cfl_win_coeff, 4 * CFL_WIN_COEFF_PER_PLANE);
    {
        // Chroma area of the SB for the color format: 2 x qcoeff and 2 x dqcoeff of a chroma plane, then 2 x original
        // coefficients, 2 x dqcoeff and 2 x 16-bit recon of a transform block
        MACROBLOCK* const x      = ctx->av2x;
        const uint32_t    uv_cap = sb_square >> (get_chroma_ssx(color_format) + get_chroma_ssy(color_format));
        SVT_MALLOC_ALIGNED_ARRAY(ctx->cctx_scratch_qcoeff, 2 * uv_cap);
        x->svt_cctx_scratch_qcoeff_cap = (int)uv_cap;
        SVT_MALLOC_ALIGNED_ARRAY(ctx->cctx_scratch_search, 2 * uv_cap + 5 * MAX_TX_SQUARE);
        tran_low_t* buf                 = ctx->cctx_scratch_search;
        x->svt_cctx_scratch_dqcoeff[0]  = buf;
        x->svt_cctx_scratch_dqcoeff[1]  = buf + uv_cap;
        x->svt_cctx_scratch_dqcoeff_cap = (int)uv_cap;
        buf += 2 * uv_cap;
        x->svt_cctx_scratch_coeff[0]  = buf;
        x->svt_cctx_scratch_coeff[1]  = buf + MAX_TX_SQUARE;
        x->svt_juv_scratch_dqcoeff[0] = buf + 2 * MAX_TX_SQUARE;
        x->svt_juv_scratch_dqcoeff[1] = buf + 3 * MAX_TX_SQUARE;
        x->svt_juv_scratch_recon[0]   = (uint16_t*)(buf + 4 * MAX_TX_SQUARE);
        x->svt_juv_scratch_recon[1]   = (uint16_t*)(buf + 4 * MAX_TX_SQUARE + MAX_TX_SQUARE / 2);
    }
    if (svt_aom_get_inter_intra_level(enc_mode, scs->static_config.screen_content_mode != 0, 1)) {
        if (!lbd_only) {
            for (int mode = 0; mode < INTERINTRA_MODES; mode++) {
                SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_intra_pred[mode], MAX_INTERINTRA_SB_SQUARE);
            }
            SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_inter_pred, MAX_INTERINTRA_SB_SQUARE);
            SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_blend, MAX_INTERINTRA_SB_SQUARE);
        }
        if (encoder_bit_depth == SVT_EIGHT_BIT) {
            for (int mode = 0; mode < INTERINTRA_MODES; mode++) {
                SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_intra_pred8[mode], MAX_INTERINTRA_SB_SQUARE);
            }
            SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_inter_pred8, MAX_INTERINTRA_SB_SQUARE);
            SVT_MALLOC_ALIGNED_ARRAY(ctx->ii_blend8, MAX_INTERINTRA_SB_SQUARE);
        }
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            SVT_CALLOC_ARRAY(ctx->av2x->e_mbd.interintra_top_neigh[plane], (64 * 2 + 1) * 2);
            SVT_CALLOC_ARRAY(ctx->av2x->e_mbd.interintra_left_neigh[plane], (64 * 2 + 1) * 2);
        }
    }
    PictureBufferDescInitData double_width_picture_buffer_desc_init_data;
    double_width_picture_buffer_desc_init_data.max_width          = sb_size;
    double_width_picture_buffer_desc_init_data.max_height         = sb_size;
    double_width_picture_buffer_desc_init_data.bit_depth          = SVT_SIXTEEN_BIT;
    double_width_picture_buffer_desc_init_data.color_format       = color_format;
    double_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    double_width_picture_buffer_desc_init_data.border             = 0;
    double_width_picture_buffer_desc_init_data.split_mode         = false;

    // The temp_recon_ptr and temp_residual will be shared by all candidates
    // If you want to do something with residual or recon, you need to create one
#if TEMP_NO_RECON
    ctx->temp_recon_ptr = NULL;
#else
    SVT_NEW(ctx->temp_recon_ptr, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
#endif
    SVT_NEW(ctx->temp_residual, svt_picture_buffer_desc_ctor, (Ptr)&double_width_picture_buffer_desc_init_data);

    // Candidate Buffers
    SVT_ALLOC_PTR_ARRAY(ctx->cand_bf_ptr_array, ctx->max_nics);
    SVT_CALLOC_ALIGNED_ARRAY(ctx->cand_bf_pool, ctx->max_nics);
    PictureBufferDescInitData* cand_pred_init_data;
    PictureBufferDescInitData* cand_coeff_init_data;
    SVT_CALLOC_ARRAY_NO_CHECK(cand_pred_init_data, ctx->max_nics);
    SVT_CALLOC_ARRAY_NO_CHECK(cand_coeff_init_data, ctx->max_nics);
    if (!cand_pred_init_data || !cand_coeff_init_data) {
        SVT_FREE_ARRAY(cand_coeff_init_data);
        SVT_FREE_ARRAY(cand_pred_init_data);
        return SVT_ErrorInsufficientResources;
    }
    for (buffer_index = 0; buffer_index < ctx->max_nics; ++buffer_index) {
        cand_pred_init_data[buffer_index] = (PictureBufferDescInitData){
            .max_width          = sb_size,
            .max_height         = sb_size,
            .bit_depth          = ctx->hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT,
            .color_format       = color_format,
            .buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK,
        };
        cand_coeff_init_data[buffer_index] = (PictureBufferDescInitData){
            .max_width          = sb_size,
            .max_height         = sb_size,
            .bit_depth          = SVT_THIRTYTWO_BIT,
            .color_format       = color_format,
            .buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK,
        };
    }

    // Shared TX output sets: a scratch and the MDS3 best
    ctx->share_cand_tx_sets   = scs->static_config.tune != TUNE_SSIM && scs->static_config.tune != TUNE_IQ;
    ctx->cand_tx_scratch_set  = 0;
    const uint32_t tx_set_cnt = ctx->share_cand_tx_sets ? 2 : ctx->max_nics;
    assert(!ctx->share_cand_tx_sets || ctx->max_nics >= tx_set_cnt);
    SVT_MALLOC_ARRAY_NO_CHECK(ctx->cand_tx_type_maps, (size_t)tx_set_cnt * CAND_TX_TYPE_MAP_SIZE);
    if (!ctx->cand_tx_type_maps) {
        SVT_FREE_ARRAY(cand_coeff_init_data);
        SVT_FREE_ARRAY(cand_pred_init_data);
        return SVT_ErrorInsufficientResources;
    }

    SvtErrorType pool_err = svt_aom_pic_buf_desc_pool_ctor_var(
        &ctx->cand_pred_pool, cand_pred_init_data, ctx->max_nics);
    if (pool_err == SVT_ErrorNone) {
        pool_err = svt_aom_pic_buf_desc_pool_ctor_var(&ctx->cand_rec_coeff_pool, cand_coeff_init_data, tx_set_cnt);
    }
    if (pool_err == SVT_ErrorNone) {
        pool_err = svt_aom_pic_buf_desc_pool_ctor_var(&ctx->cand_quant_pool, cand_coeff_init_data, tx_set_cnt);
    }
#if TEMP_NO_RECON
    if (pool_err == SVT_ErrorNone) {
        pool_err = svt_aom_pic_buf_desc_pool_ctor_var(&ctx->cand_recon_pool, cand_pred_init_data, tx_set_cnt);
    }
#endif
    SVT_FREE_ARRAY(cand_coeff_init_data);
    SVT_FREE_ARRAY(cand_pred_init_data);
    if (pool_err != SVT_ErrorNone) {
        return pool_err;
    }

    for (buffer_index = 0; buffer_index < ctx->max_nics; ++buffer_index) {
        const uint32_t tx_set = ctx->share_cand_tx_sets ? ctx->cand_tx_scratch_set : buffer_index;
#if TEMP_NO_RECON
        PictureBufferDesc* recon = &ctx->cand_recon_pool.descs[tx_set];
#else
        PictureBufferDesc* recon = ctx->temp_recon_ptr;
#endif
        ctx->cand_bf_ptr_array[buffer_index] = &ctx->cand_bf_pool[buffer_index];

        SvtErrorType cand_err;
        cand_err = svt_aom_mode_decision_cand_bf_ctor(ctx->cand_bf_ptr_array[buffer_index],
                                                      &ctx->cand_pred_pool.descs[buffer_index],
                                                      &ctx->cand_rec_coeff_pool.descs[tx_set],
                                                      &ctx->cand_quant_pool.descs[tx_set],
                                                      ctx->temp_residual,
                                                      recon,
                                                      &ctx->fast_cost_array[buffer_index],
                                                      &ctx->full_cost_array[buffer_index],
                                                      &ctx->full_cost_ssim_array[buffer_index]);
        if (cand_err != SVT_ErrorNone) {
            return cand_err;
        }
        ctx->cand_bf_pool[buffer_index].tx_type_map = ctx->cand_tx_type_maps + (size_t)tx_set * CAND_TX_TYPE_MAP_SIZE;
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
        // neighbour" - same reasoning as the dc-sign-level-coeff arrays below.
        svt_aom_neighbor_array_unit_reset_zero(pcs->mdleaf_partition_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->mdleaf_partition_na_chroma[depth][tile_idx]);
        if (pcs->hbd_md != SVT_10_BIT_MD) {
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_luma_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_cb_recon_na[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_cr_recon_na[depth][tile_idx]);
        }
        if (pcs->hbd_md > SVT_8_BIT_MD || (pcs->scs->encoder_bit_depth > SVT_EIGHT_BIT && pcs->pic_bypass_encdec)) {
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_luma_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_cb_recon_na_16bit[depth][tile_idx]);
            svt_aom_neighbor_array_unit_reset_zero(pcs->md_cr_recon_na_16bit[depth][tile_idx]);
        }

        // AVM get_txb_ctx asserts (value >> COEFF_CONTEXT_BITS) <= 2, so a 0xFF fill (31) would
        // trip it; 0 is "no neighbour".
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_y_dcs_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_cb_dc_sign_level_coeff_na[depth][tile_idx]);
        svt_aom_neighbor_array_unit_reset_zero(pcs->md_cr_dc_sign_level_coeff_na[depth][tile_idx]);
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
    ctx->rdmult[0] = (uint32_t)av2_compute_rd_mult_bit_depth(
        pcs->ppcs->av2_cm,
        ctx->qp_index,
        pcs->scs->allintra ? 0 : 1,
        pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
        SVT_EIGHT_BIT);
    ctx->rdmult[1] = (uint32_t)av2_compute_rd_mult_bit_depth(
        pcs->ppcs->av2_cm,
        ctx->qp_index,
        pcs->scs->allintra ? 0 : 1,
        pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
        SVT_TEN_BIT);

    if (!pcs->scs->static_config.rtc && pcs->scs->stats_based_sb_lambda_modulation) {
        if (pcs->temporal_layer_index > 0) {
            if (pcs->ref_intra_percentage < LAMBDA_MOD_INTRA_TH) {
                // 64-bit intermediates: at AV2 q-indices >= 227 the 8-bit rdmult exceeds
                // 2^32 / 138, so a 32-bit multiply wraps and collapses the lambda.
                ctx->rdmult[0] = (uint32_t)(((uint64_t)ctx->rdmult[0] * LAMBDA_MOD_INTRA_SCALING_FACTOR) >> 7);
                ctx->rdmult[1] = (uint32_t)(((uint64_t)ctx->rdmult[1] * LAMBDA_MOD_INTRA_SCALING_FACTOR) >> 7);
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
    ctx->hbd_md = pcs->hbd_md;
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
    return;
}

/******************************************************
 * Mode Decision Configure SB
 ******************************************************/
void svt_aom_mode_decision_configure_sb(ModeDecisionContext* ctx, PictureControlSet* pcs, uint16_t sb_qp) {
    /* Note(CHKN) : when Qp modulation varies QP on a sub-SB(CU) basis,  Lamda has to change based on Cu->QP , and then this code has to move inside the CU loop in MD */

    // Lambda Assignement
    ctx->qp_index = pcs->ppcs->av2_cm->delta_q_info.delta_q_present_flag || pcs->ppcs->r0_delta_qp_md
        ? sb_qp
        : pcs->ppcs->frm_hdr.quantization_params.base_q_idx;

    set_md_sb_lambda(pcs, ctx);

    ctx->hbd_pack_done = 0;

    return;
}
