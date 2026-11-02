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

#include "definitions.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "pic_buffer_desc.h"
#include "utility.h"
#include "resource_coordination_process.h"
#include "md_config_process.h"
#include "enc_mode_config.h"
#include "avm_compat/av2/common/gdf.h"
#include "avm_compat/avm_scale/yv12config.h"
#include "svt_malloc.h"
#include "enc_ccso.h"

void svt_aom_set_tile_info(PictureParentControlSet* pcs);

SvtErrorType svt_av2_alloc_restoration_buffers(PictureControlSet* pcs, Av1Common* cm);

static void dg_detector_seg_dctor(Ptr p) {
    DGDetectorSeg* obj = (DGDetectorSeg*)p;

    SVT_DESTROY_SEMAPHORE(obj->frame_done_sem);
    SVT_DESTROY_MUTEX(obj->metrics_mutex);
}

SvtErrorType svt_aom_dg_detector_seg_ctor(DGDetectorSeg* obj_ptr) {
    obj_ptr->dctor = dg_detector_seg_dctor;

    SVT_CREATE_SEMAPHORE(obj_ptr->frame_done_sem, 0, 1);
    SVT_CREATE_MUTEX(obj_ptr->metrics_mutex);
    return SVT_ErrorNone;
}

static void segmentation_map_dctor(Ptr p) {
    SegmentationNeighborMap* obj = (SegmentationNeighborMap*)p;
    SVT_FREE_ARRAY(obj->data);
}

SvtErrorType segmentation_map_ctor(SegmentationNeighborMap* seg_neighbor_map, uint16_t pic_width, uint16_t pic_height) {
    uint32_t num_elements = (pic_width >> MI_SIZE_LOG2) * (pic_height >> MI_SIZE_LOG2);

    seg_neighbor_map->dctor = segmentation_map_dctor;

    seg_neighbor_map->map_size = num_elements;
    SVT_CALLOC_ARRAY(seg_neighbor_map->data, num_elements);
    return SVT_ErrorNone;
}

/*
  controls how many references are needed for ME results allocation
*/
void svt_aom_get_max_allocated_me_refs(uint8_t ref_count_used, uint8_t* max_cand_to_alloc) {
    *max_cand_to_alloc = MIN(ref_count_used, INTER_REFS_PER_FRAME);
}

BLOCK_SIZE svt_aom_get_frame_sb_bsize(const SequenceControlSet* scs, SliceType slice_type) {
    const BLOCK_SIZE seq_sb_bsize = scs->super_block_size == 256 ? BLOCK_256X256
        : scs->super_block_size == 128                           ? BLOCK_128X128
                                                                 : BLOCK_64X64;
    if (slice_type == I_SLICE && seq_sb_bsize == BLOCK_256X256) {
        return BLOCK_128X128;
    }
    return seq_sb_bsize;
}

// Point the SB coefficient buffers at their storage for a frame coded with frame_sb_size SBs. Each
// plane of a SB holds frame_sb_size x frame_sb_size coefficients: the chroma offsets advance by the
// luma area of the chroma reference blocks (coded_area_sb_cb_offset_uv, cb_offset).
void svt_aom_set_coeff_buffers(PictureControlSet* pcs, uint16_t frame_sb_size, uint32_t sb_cnt) {
    const size_t tcoeff_cnt = (size_t)frame_sb_size * frame_sb_size;
    const size_t txb_cnt    = tcoeff_cnt / (TX_SIZE_W_MIN * TX_SIZE_H_MIN);
    assert((size_t)sb_cnt * MAX_MB_PLANE * tcoeff_cnt <= pcs->coeff_buffer_tcoeff_cnt);
    pcs->coeff_buffer_txb_cnt = (uint32_t)txb_cnt;
    for (uint32_t sb = 0; sb < sb_cnt; ++sb) {
        CB_COEFF_BUFFER* const cb = &pcs->coeff_buffer_base[sb];
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            const size_t idx       = (size_t)sb * MAX_MB_PLANE + plane;
            cb->tcoeff[plane]      = pcs->coeff_buffer_tcoeff + idx * tcoeff_cnt;
            cb->eobs[plane]        = pcs->coeff_buffer_eobs_bobs + idx * 2 * txb_cnt;
            cb->bobs[plane]        = cb->eobs[plane] + txb_cnt;
            cb->entropy_ctx[plane] = pcs->coeff_buffer_entropy_ctx + idx * txb_cnt;
        }
    }
}

// Number of sb_size SBs covering a picture
static size_t sb_grid_cnt(uint32_t width, uint32_t height, uint32_t sb_size) {
    return (size_t)DIVIDE_AND_CEIL(width, sb_size) * DIVIDE_AND_CEIL(height, sb_size);
}

// Coefficient count of a plane of a picture covered by sb_size SBs
static size_t sb_grid_area(uint32_t width, uint32_t height, uint32_t sb_size) {
    return sb_grid_cnt(width, height, sb_size) * sb_size * sb_size;
}

// Final block slots of a SB: one per 4x4 (4xN blocks), plus one per 8x8 for the SDP chroma-tree
// blocks of key frames (chroma blocks are at least 4x4)
static uint32_t final_blk_arr_stride(uint32_t sb_size) {
    const uint32_t blk_4x4_cnt = (sb_size >> 2) * (sb_size >> 2);
    return blk_4x4_cnt + (blk_4x4_cnt >> 2);
}

// Point the SB final block arrays at their slices of sb_final_blk_arr_pool for a frame coded with
// frame_sb_size SBs
void svt_aom_set_final_blk_arrs(PictureControlSet* pcs, uint16_t frame_sb_size, uint32_t sb_cnt) {
    pcs->sb_final_blk_arr_stride = final_blk_arr_stride(frame_sb_size);
    assert((size_t)sb_cnt * pcs->sb_final_blk_arr_stride <= pcs->sb_final_blk_arr_cnt);
    for (uint32_t sb = 0; sb < sb_cnt; ++sb) {
        pcs->sb_ptr_array[sb]->final_blk_arr = pcs->sb_final_blk_arr_pool +
            (size_t)sb * pcs->sb_final_blk_arr_stride;
    }
}

void recon_coef_dctor(Ptr p) {
    EncDecSet* obj = (EncDecSet*)p;

    SVT_DELETE(obj->recon_pic_16bit);
    SVT_DELETE(obj->recon_pic);
}

static void picture_control_set_dctor(Ptr p) {
    PictureControlSet* obj      = (PictureControlSet*)p;
    uint16_t           tile_cnt = obj->tile_row_count * obj->tile_column_count;
    uint8_t            depth;
    av2_hash_table_destroy(&obj->intrabc_hash_info.intrabc_hash_table);
    svt_aom_ccso_free_pcs_buffers(obj);
    SVT_FREE(obj->tpl_mvs);
    SVT_FREE(obj->tpl_mvs_rows);
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        uint16_t* tip_buf = obj->tip_frame.buf.store_buf_adr[plane] ? obj->tip_frame.buf.store_buf_adr[plane]
                                                                    : obj->tip_frame.buf.buffers[plane];
        SVT_FREE(tip_buf);
    }
    for (int rf = 0; rf < INTER_REFS_PER_FRAME; rf++) {
        SVT_FREE(obj->id_offset_map[rf]);
        SVT_FREE(obj->id_offset_map_rows[rf]);
        for (int k = 0; k < 3; k++) {
            SVT_FREE(obj->blk_id_map[k][rf]);
            SVT_FREE(obj->blk_id_map_rows[k][rf]);
        }
    }
    SVT_DELETE_PTR_ARRAY(obj->enc_dec_segment_ctrl, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_luma_recon_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cb_recon_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cr_recon_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_luma_dc_sign_level_coeff_na_update, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cb_dc_sign_level_coeff_na_update, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cr_dc_sign_level_coeff_na_update, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->partition_context_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->partition_context_na_chroma, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->luma_dc_sign_level_coeff_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->cr_dc_sign_level_coeff_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->cb_dc_sign_level_coeff_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->txfm_context_array, tile_cnt);
    SVT_DELETE(obj->segmentation_neighbor_map); // Jing, double check here
    SVT_DELETE_PTR_ARRAY(obj->ep_luma_recon_na_16bit, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cb_recon_na_16bit, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_cr_recon_na_16bit, tile_cnt);
    // SVT_DELETE(obj->ep_partition_context_na); //Jing: Double check here
    SVT_DELETE_PTR_ARRAY(obj->ep_partition_context_na, tile_cnt);
    SVT_DELETE_PTR_ARRAY(obj->ep_partition_context_na_chroma, tile_cnt);

    for (depth = 0; depth < NA_TOT_CNT; depth++) {
        SVT_DELETE_PTR_ARRAY(obj->mdleaf_partition_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->mdleaf_partition_na_chroma[depth], tile_cnt);

        SVT_DELETE_PTR_ARRAY(obj->md_luma_recon_na_16bit[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cb_recon_na_16bit[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cr_recon_na_16bit[depth], tile_cnt);

        SVT_DELETE_PTR_ARRAY(obj->md_luma_recon_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cb_recon_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cr_recon_na[depth], tile_cnt);

        SVT_DELETE_PTR_ARRAY(obj->md_y_dcs_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cr_dc_sign_level_coeff_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_cb_dc_sign_level_coeff_na[depth], tile_cnt);
        SVT_DELETE_PTR_ARRAY(obj->md_txfm_context_array[depth], tile_cnt);
    }
    SVT_FREE_ARRAY(obj->coeff_buffer_base);
    SVT_FREE_ARRAY(obj->coeff_buffer_tcoeff);
    SVT_FREE_ARRAY(obj->coeff_buffer_eobs_bobs);
    SVT_FREE_ARRAY(obj->coeff_buffer_entropy_ctx);

    // Free the mi_params, ensuring to free all the arrays allocated inside it first
    for (int plane = 0; plane < MAX_MB_PLANE; plane++) {
        SVT_FREE_ARRAY(obj->mi_params->tx_skip[plane]);
    }
    SVT_FREE_ARRAY(obj->mi_params->mi_alloc);
    SVT_FREE_ARRAY(obj->mi_params->mi_grid_base);
    SVT_FREE_ARRAY(obj->mi_params->submi_grid_base);
    SVT_FREE_ARRAY(obj->mi_params->mi_alloc_sub);
    SVT_FREE_ARRAY(obj->mi_params->tx_type_map);
    SVT_FREE_ARRAY(obj->mi_params->cctx_type_map);
    SVT_FREE_ARRAY(obj->mi_params);

    SVT_DELETE_PTR_ARRAY(obj->sb_ptr_array, obj->sb_total_count_unscaled);
    SVT_FREE_ARRAY(obj->sb_final_blk_arr_pool);
    SVT_FREE_ARRAY(obj->sb_intra);
    SVT_FREE_ARRAY(obj->sb_min_sq_size);
    SVT_FREE_ARRAY(obj->sb_max_sq_size);
    SVT_DELETE(obj->bitstream_ptr);
    SVT_DELETE_PTR_ARRAY(obj->ec_info, tile_cnt);

    const int32_t num_planes = 3; // av1_num_planes(cm);
    for (int32_t pl = 0; pl < num_planes; ++pl) {
        Sv1RestorationInfo*             ri         = obj->rst_info + pl;
        Sv1RestorationStripeBoundaries* boundaries = &ri->boundaries;
        SVT_FREE(boundaries->stripe_boundary_above);
        SVT_FREE(boundaries->stripe_boundary_below);
    }
    SVT_DELETE(obj->input_frame16bit);

    SVT_FREE_ARRAY(obj->mse_seg[0]);
    SVT_FREE_ARRAY(obj->mse_seg[1]);
    SVT_FREE_ARRAY(obj->skip_cdef_seg);
    SVT_FREE_ARRAY(obj->cdef_dir_data);
    SVT_FREE_ARRAY(obj->mi_grid_base);
    SVT_FREE_ARRAY(obj->mip);
    SVT_FREE_ARRAY(obj->md_rate_est_ctx);
    SVT_FREE_ARRAY(obj->ref_mv_bank_array);
    SVT_FREE_ARRAY(obj->warp_param_bank_array);
    SVT_DESTROY_MUTEX(obj->entropy_coding_pic_mutex);
    SVT_DESTROY_MUTEX(obj->intra_mutex);
    SVT_DESTROY_MUTEX(obj->cdef_search_mutex);
    SVT_DESTROY_MUTEX(obj->rest_search_mutex);
}

typedef struct InitData {
    NeighborArrayUnit** na_unit_dbl_ptr;
    uint32_t            max_picture_width;
    uint32_t            max_picture_height;
    uint32_t            unit_size;
    uint8_t             granularity;
    uint8_t             type_mask;
} InitData;

#define DIM(array) (sizeof(array) / sizeof(array[0]))

static SvtErrorType create_neighbor_array_units(InitData* data, size_t count) {
    for (size_t i = 0; i < count; i++) {
        SVT_NEW(*data[i].na_unit_dbl_ptr,
                svt_aom_neighbor_array_unit_ctor,
                data[i].max_picture_width,
                data[i].max_picture_height,
                data[i].unit_size,
                data[i].granularity,
                data[i].type_mask);
    }
    return SVT_ErrorNone;
}

/*
recon_coef_update_param: update the parameters in EncDecSet for changing the resolution on the fly
*/
SvtErrorType recon_coef_update_param(EncDecSet* object_ptr, SequenceControlSet* scs) {
    PictureBufferDescInitData input_pic_buf_desc_init_data;
    bool                      is_16bit = scs->encoder_bit_depth > 8 ? true : false;
    // Init Picture Init data
    input_pic_buf_desc_init_data.max_width          = scs->max_input_luma_width;
    input_pic_buf_desc_init_data.max_height         = scs->max_input_luma_height;
    input_pic_buf_desc_init_data.bit_depth          = scs->encoder_bit_depth;
    input_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    input_pic_buf_desc_init_data.color_format       = scs->static_config.encoder_color_format;
    uint16_t padding                                = scs->super_block_size + 32;
    if (scs->static_config.resize_mode > RESIZE_NONE) {
        padding += scs->super_block_size;
    }
    input_pic_buf_desc_init_data.border     = padding;
    input_pic_buf_desc_init_data.split_mode = false;

    //  Reconstructed Picture Buffer
    if (is_16bit) {
        svt_recon_picture_buffer_desc_update(object_ptr->recon_pic_16bit, (Ptr)&input_pic_buf_desc_init_data);
        // recon_pic is not allocated for  hbd
        assert(object_ptr->recon_pic == NULL);
    } else {
        svt_recon_picture_buffer_desc_update(object_ptr->recon_pic, (Ptr)&input_pic_buf_desc_init_data);
        if (object_ptr->recon_pic_16bit) {
            input_pic_buf_desc_init_data.bit_depth = SVT_SIXTEEN_BIT;
            svt_recon_picture_buffer_desc_update(object_ptr->recon_pic_16bit, (Ptr)&input_pic_buf_desc_init_data);
        }
    }

    // SB Array
    object_ptr->b64_total_count = scs->b64_total_count;

    return SVT_ErrorNone;
}

static SvtErrorType recon_coef_ctor(EncDecSet* object_ptr, Ptr object_init_data_ptr) {
    PictureControlSetInitData* init_data_ptr = (PictureControlSetInitData*)object_init_data_ptr;

    PictureBufferDescInitData input_pic_buf_desc_init_data = {0};

    bool is_16bit = init_data_ptr->bit_depth > 8 ? true : false;

    //object_ptr->tile_row_count  = init_data_ptr->tile_row_count;
    //object_ptr->tile_column_count = init_data_ptr->tile_column_count;

    object_ptr->dctor = recon_coef_dctor;

    // Init Picture Init data
    input_pic_buf_desc_init_data.max_width          = init_data_ptr->picture_width;
    input_pic_buf_desc_init_data.max_height         = init_data_ptr->picture_height;
    input_pic_buf_desc_init_data.bit_depth          = init_data_ptr->bit_depth;
    input_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    input_pic_buf_desc_init_data.color_format       = init_data_ptr->color_format;
    uint16_t padding                                = init_data_ptr->sb_size + 32;
    if (init_data_ptr->is_scale) {
        padding += init_data_ptr->sb_size;
    }
    input_pic_buf_desc_init_data.border     = padding;
    input_pic_buf_desc_init_data.split_mode = false;

    object_ptr->recon_pic_16bit = NULL;
    object_ptr->recon_pic       = NULL; // OMK
    // object_ptr->color_format           = init_data_ptr->color_format;
    //  Reconstructed Picture Buffer
    if (is_16bit) {
        SVT_NEW(object_ptr->recon_pic_16bit, svt_recon_picture_buffer_desc_ctor, (Ptr)&input_pic_buf_desc_init_data);

        // CHKN: restore this allocation for  8bit/hybrid MD
        //SVT_NEW(object_ptr->recon_pic, svt_recon_picture_buffer_desc_ctor, (Ptr)&input_pic_buf_desc_init_data);
    } else {
        SVT_NEW(object_ptr->recon_pic, // OMK
                svt_recon_picture_buffer_desc_ctor,
                (Ptr)&input_pic_buf_desc_init_data);
        if (init_data_ptr->is_16bit_pipeline || init_data_ptr->ibc_recon16) {
            input_pic_buf_desc_init_data.bit_depth = SVT_SIXTEEN_BIT;
            SVT_NEW(
                object_ptr->recon_pic_16bit, svt_recon_picture_buffer_desc_ctor, (Ptr)&input_pic_buf_desc_init_data);
        }
    }

    // SB Array
    const uint16_t picture_b64_width = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_width, init_data_ptr->b64_size);
    const uint16_t picture_b64_height = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_height,
                                                                  init_data_ptr->b64_size);
    object_ptr->b64_total_count       = picture_b64_width * picture_b64_height;
    object_ptr->init_b64_total_count  = object_ptr->b64_total_count;

    //object_ptr->sb_total_count_pix = all_sb;

    return SVT_ErrorNone;
}

uint32_t svt_aom_get_out_buffer_size(uint32_t picture_width, uint32_t picture_height) {
    // Compressed frames are normally much smaller; the bitstream writer grows this buffer on demand.
    return MAX(picture_width * picture_height * 3 / 2 / 4, BITSTREAM_BUFFER_SIZE(16));
}

static uint32_t get_entropy_buffer_size(uint32_t picture_width, uint32_t picture_height) {
    const uint32_t pixels     = picture_width * picture_height;
    const uint32_t frame_size = pixels * 3 / 2;
    return frame_size > INPUT_SIZE_4K_TH ? frame_size : BITSTREAM_BUFFER_SIZE(pixels);
}

static AVM_INLINE void set_mb_mi(CommonModeInfoParams* mi_params, int width, int height) {
    // Ensure that the decoded width and height are both multiples of
    // 8 luma pixels (note: this may only be a multiple of 4 chroma pixels if
    // subsampling is used).
    // This simplifies the implementation of various experiments,
    // eg. cdef, which operates on units of 8x8 luma pixels.
    const int aligned_width  = ALIGN_POWER_OF_TWO(width, 3);
    const int aligned_height = ALIGN_POWER_OF_TWO(height, 3);

    mi_params->mi_cols   = aligned_width >> MI_SIZE_LOG2;
    mi_params->mi_rows   = aligned_height >> MI_SIZE_LOG2;
    mi_params->mi_stride = calc_mi_size(mi_params->mi_cols);

    mi_params->mb_cols = (mi_params->mi_cols + 2) >> 2;
    mi_params->mb_rows = (mi_params->mi_rows + 2) >> 2;
    mi_params->MBs     = mi_params->mb_rows * mi_params->mb_cols;

    const int mi_alloc_size_1d = mi_size_wide[mi_params->mi_alloc_bsize];
    mi_params->mi_alloc_stride = (mi_params->mi_stride + mi_alloc_size_1d - 1) / mi_alloc_size_1d;

    assert(mi_size_wide[mi_params->mi_alloc_bsize] == mi_size_high[mi_params->mi_alloc_bsize]);
}

// Allocate the dynamically allocated arrays in 'mi_params' assuming
// 'mi_params->set_mb_mi()' was already called earlier to initialize the rest of
// the struct members.
static int alloc_mi(CommonModeInfoParams* mi_params, AV2_COMMON* cm, int height) {
    UNUSED(cm);
    UNUSED(height);
    const int aligned_mi_rows = calc_mi_size(mi_params->mi_rows);
    const int mi_grid_size    = mi_params->mi_stride * aligned_mi_rows;
    const int alloc_size_1d   = mi_size_wide[mi_params->mi_alloc_bsize];
    const int alloc_mi_size   = mi_params->mi_alloc_stride * (aligned_mi_rows / alloc_size_1d);

    if (mi_params->mi_alloc_size < alloc_mi_size || mi_params->mi_grid_size < mi_grid_size) {
        //mi_params->free_mi(mi_params);

        //mi_params->mi_alloc =
        //    avm_calloc(alloc_mi_size, sizeof(*mi_params->mi_alloc));
        SVT_CALLOC_ARRAY(mi_params->mi_alloc, alloc_mi_size);
        mi_params->mi_alloc_size = alloc_mi_size;

        // mi_params->mi_grid_base = (MB_MODE_INFO **)avm_calloc(
        //     mi_grid_size, sizeof(*mi_params->mi_grid_base));
        SVT_CALLOC_ARRAY(mi_params->mi_grid_base, mi_grid_size);
        mi_params->mi_grid_size = mi_grid_size;
        av2_alloc_txk_skip_array(mi_params, cm);
        //av2_alloc_class_id_array(mi_params, cm, height);
        //mi_params->mi_alloc_sub =
        //    avm_calloc(alloc_mi_size, sizeof(*mi_params->mi_alloc_sub));
        SVT_CALLOC_ARRAY(mi_params->mi_alloc_sub, alloc_mi_size);
        //mi_params->submi_grid_base = (SUBMB_INFO **)avm_calloc(
        //    mi_grid_size, sizeof(*mi_params->submi_grid_base));
        SVT_CALLOC_ARRAY(mi_params->submi_grid_base, mi_grid_size);
        /* mi_params->tx_type_map =
             avm_calloc(mi_grid_size, sizeof(*mi_params->tx_type_map));*/
        SVT_CALLOC_ARRAY(mi_params->tx_type_map, mi_grid_size);
        // mi_params->cctx_type_map =
        //     avm_calloc(mi_grid_size, sizeof(*mi_params->cctx_type_map));
        // if (!mi_params->cctx_type_map) return 1;
        SVT_CALLOC_ARRAY(mi_params->cctx_type_map, mi_grid_size);
    } else {
        // Set only the strides corresponding to the current frame dims
        //av2_set_txk_skip_array_stride(mi_params, cm);
        //av2_set_class_id_array_stride(mi_params, cm, height);
    }

    return 0;
}

/*
pcs_update_param: update the parameters in PictureParentControlSet for changing the resolution on the fly
*/
SvtErrorType pcs_update_param(PictureControlSet* pcs, int8_t enc_mode) {
    SequenceControlSet* scs = pcs->scs;
    // Max/Min CU Sizes
    const uint32_t max_blk_size = scs->super_block_size;
    // SBs
    uint16_t sb_index;
    uint16_t sb_origin_x;
    uint16_t sb_origin_y;

    bool is_16bit = scs->encoder_bit_depth > 8 ? true : false;
    // Init Picture Init data
    PictureBufferDescInitData coeff_buffer_desc_init_data;
    uint16_t                  padding = scs->super_block_size + 32;

    coeff_buffer_desc_init_data.max_width          = scs->max_input_luma_width;
    coeff_buffer_desc_init_data.max_height         = scs->max_input_luma_height;
    coeff_buffer_desc_init_data.bit_depth          = SVT_SIXTEEN_BIT;
    coeff_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    coeff_buffer_desc_init_data.color_format       = scs->static_config.encoder_color_format;

    coeff_buffer_desc_init_data.border            = padding;
    coeff_buffer_desc_init_data.split_mode        = false;
    coeff_buffer_desc_init_data.is_16bit_pipeline = scs->is_16bit_pipeline;
    if ((is_16bit) || (scs->is_16bit_pipeline)) {
        svt_picture_buffer_desc_update(pcs->input_frame16bit, (Ptr)&coeff_buffer_desc_init_data);
    }
    pcs->frame_width  = scs->max_input_luma_width;
    pcs->frame_height = scs->max_input_luma_height;
    // SB Array
    pcs->b64_total_count = scs->b64_total_count;
    sb_origin_x          = 0;
    sb_origin_y          = 0;

    // Only reached on a resolution change, which forces a 64px SB, so the sequence value is
    // also the frame value here; no intra downgrade to account for.
    const uint16_t picture_sb_w = (uint16_t)DIVIDE_AND_CEIL(scs->max_input_luma_width, scs->super_block_size);
    const uint16_t picture_sb_h = (uint16_t)DIVIDE_AND_CEIL(scs->max_input_luma_height, scs->super_block_size);
    const uint16_t all_sb       = picture_sb_w * picture_sb_h;
    pcs->sb_total_count         = all_sb;

    for (sb_index = 0; sb_index < all_sb; ++sb_index) {
        pcs->sb_ptr_array[sb_index]->org_x = (uint16_t)(sb_origin_x * max_blk_size);
        pcs->sb_ptr_array[sb_index]->org_y = (uint16_t)(sb_origin_y * max_blk_size);

        pcs->sb_ptr_array[sb_index]->index = sb_index;
        // Increment the Order in coding order (Raster Scan Order)
        sb_origin_y = (sb_origin_x == picture_sb_w - 1) ? sb_origin_y + 1 : sb_origin_y;
        sb_origin_x = (sb_origin_x == picture_sb_w - 1) ? 0 : sb_origin_x + 1;
    }

    uint32_t mi_stride = picture_sb_w * (scs->super_block_size >> MI_SIZE_LOG2);
    for (uint32_t mi_h = 0; mi_h < picture_sb_h * (scs->super_block_size >> MI_SIZE_LOG2); mi_h++) {
        for (uint32_t mi_w = 0; mi_w < picture_sb_w * (scs->super_block_size >> MI_SIZE_LOG2); mi_w++) {
            uint32_t mi_grid_idx = mi_h * mi_stride + mi_w;
            uint32_t mip_idx     = (mi_h >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) *
                    (mi_stride >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) +
                (mi_w >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames));
            pcs->mi_grid_base[mi_grid_idx] = pcs->mip + mip_idx;
        }
    }
    pcs->mi_stride = picture_sb_w * (scs->super_block_size >> MI_SIZE_LOG2);
    if (svt_aom_get_tip_level(enc_mode)) {
        avm_realloc_tip_frame_buffer(&pcs->tip_frame.buf,
                                     scs->max_input_luma_width,
                                     scs->max_input_luma_height,
                                     (scs->static_config.encoder_color_format == SVT_YUV444 ? 0 : 1),
                                     (scs->static_config.encoder_color_format >= SVT_YUV422 ? 0 : 1),
                                     AVM_ENC_NO_SCALE_BORDER,
                                     32,
                                     NULL,
                                     NULL,
                                     NULL,
                                     false);
    }
    return SVT_ErrorNone;
}

static SvtErrorType picture_control_set_ctor(PictureControlSet* object_ptr, Ptr object_init_data_ptr) {
    PictureControlSetInitData* init_data_ptr = (PictureControlSetInitData*)object_init_data_ptr;

    const bool                allintra = init_data_ptr->allintra;
    const bool                rtc_tune = init_data_ptr->rtc_tune;
    PictureBufferDescInitData coeff_buffer_desc_init_data;

    // Max/Min CU Sizes
    const uint32_t max_blk_size = init_data_ptr->sb_size;
    uint16_t       sb_index;
    uint16_t       sb_origin_x;
    uint16_t       sb_origin_y;
    SvtErrorType   return_error;

    bool           is_16bit      = init_data_ptr->bit_depth > 8 ? true : false;
    const uint16_t subsampling_x = (init_data_ptr->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t subsampling_y = (init_data_ptr->color_format >= SVT_YUV422 ? 0 : 1);

    uint32_t total_tile_cnt = init_data_ptr->tile_row_count * init_data_ptr->tile_column_count;
    uint32_t tile_idx       = 0;

    const uint32_t picture_width       = init_data_ptr->picture_width;
    const uint32_t picture_height      = init_data_ptr->picture_height;
    const uint32_t output_buffer_size  = svt_aom_get_out_buffer_size(picture_width, picture_height);
    const uint32_t entropy_buffer_size = get_entropy_buffer_size(picture_width, picture_height);
    object_ptr->frame_width            = init_data_ptr->picture_width;
    object_ptr->frame_height           = init_data_ptr->picture_height;
    object_ptr->tile_row_count         = init_data_ptr->tile_row_count;
    object_ptr->tile_column_count      = init_data_ptr->tile_column_count;

    object_ptr->dctor = picture_control_set_dctor;

    object_ptr->intrabc_hash_info.g_crc_initialized = 0;
    memset(
        &object_ptr->intrabc_hash_info.intrabc_hash_table, 0, sizeof(object_ptr->intrabc_hash_info.intrabc_hash_table));

    // Init Picture Init data
    uint16_t padding = init_data_ptr->sb_size + 32;

    coeff_buffer_desc_init_data.max_width          = init_data_ptr->picture_width;
    coeff_buffer_desc_init_data.max_height         = init_data_ptr->picture_height;
    coeff_buffer_desc_init_data.bit_depth          = SVT_SIXTEEN_BIT;
    coeff_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    coeff_buffer_desc_init_data.color_format       = init_data_ptr->color_format;

    coeff_buffer_desc_init_data.border            = padding;
    coeff_buffer_desc_init_data.split_mode        = false;
    coeff_buffer_desc_init_data.is_16bit_pipeline = init_data_ptr->is_16bit_pipeline;
    object_ptr->color_format                      = init_data_ptr->color_format;
    object_ptr->temp_lf_recon_pic_16bit           = NULL;
    object_ptr->temp_lf_recon_pic                 = NULL;
    object_ptr->scaled_input_pic                  = NULL;
    bool enable_restoration                       = allintra
        ? svt_aom_get_enable_restoration_allintra(init_data_ptr->enc_mode,
                                                  init_data_ptr->static_config.enable_restoration_filtering)
        : rtc_tune ? svt_aom_get_enable_restoration_rtc(init_data_ptr->enc_mode,
                                                        init_data_ptr->static_config.enable_restoration_filtering,
                                                        init_data_ptr->input_resolution)
                   : svt_aom_get_enable_restoration_default(init_data_ptr->enc_mode,
                                                            init_data_ptr->static_config.enable_restoration_filtering,
                                                            init_data_ptr->input_resolution);
    // GDF has its own seq-level flag and can run even when LR itself is off (see rest_process.c), but
    // it reads the same stripe-boundary buffers LR's save step populates - allocate them whenever
    // either tool needs them, not just when LR does.
    bool gdf_enabled = svt_aom_get_gdf_level_default(init_data_ptr->enc_mode,
                                                     (int8_t)init_data_ptr->static_config.enable_gdf,
                                                     init_data_ptr->static_config.fast_decode,
                                                     init_data_ptr->input_resolution) != 0;
    if (enable_restoration || gdf_enabled) {
        if (svt_av2_alloc_restoration_buffers(object_ptr, init_data_ptr->av1_cm) != SVT_ErrorNone) {
            return SVT_ErrorInsufficientResources;
        }
    }

    //if ((is_16bit) || (init_data_ptr->is_16bit_pipeline))
    { SVT_NEW(object_ptr->input_frame16bit, svt_picture_buffer_desc_ctor, (Ptr)&coeff_buffer_desc_init_data); }
    // Entropy Coder
    SVT_ALLOC_PTR_ARRAY(object_ptr->ec_info, total_tile_cnt);
    for (tile_idx = 0; tile_idx < total_tile_cnt; tile_idx++) {
        SVT_NEW(object_ptr->ec_info[tile_idx], svt_aom_entropy_tile_info_ctor, entropy_buffer_size / total_tile_cnt);
    }

    // Packetization process Bitstream
    SVT_NEW(object_ptr->bitstream_ptr, svt_aom_bitstream_ctor, output_buffer_size);

    // GOP
    object_ptr->picture_number       = 0;
    object_ptr->temporal_layer_index = 0;

    // SB Array
    const uint16_t picture_b64_width = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_width, init_data_ptr->b64_size);
    const uint16_t picture_b64_height = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_height,
                                                                  init_data_ptr->b64_size);
    object_ptr->b64_total_count       = picture_b64_width * picture_b64_height;
    object_ptr->init_b64_total_count  = object_ptr->b64_total_count;
    if (!allintra) {
        SVT_MALLOC_ARRAY(object_ptr->sb_intra, object_ptr->init_b64_total_count);
        SVT_MALLOC_ARRAY(object_ptr->sb_min_sq_size, object_ptr->init_b64_total_count);
        SVT_MALLOC_ARRAY(object_ptr->sb_max_sq_size, object_ptr->init_b64_total_count);
    }
    sb_origin_x = 0;
    sb_origin_y = 0;

    const uint16_t picture_sb_w = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_width, init_data_ptr->sb_size);
    const uint16_t picture_sb_h = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_height, init_data_ptr->sb_size);
    // Raw sb_size above keeps picture_sb_w/h consistent with the mi-per-SB factor used by the
    // mi_grid loop below; all_sb is the only count that needs the 128 worst case.
    const uint16_t all_sb = init_data_ptr->sb_total_count;

    object_ptr->sb_total_count          = all_sb;
    object_ptr->sb_total_count_unscaled = all_sb;

    // Alloc under pcs b/c only need coeffs for closed loop. Therefore don't have av2_cm,
    // and can't use av2_alloc_txb_buf
    SVT_MALLOC_ARRAY(object_ptr->coeff_buffer_base, all_sb);
    // Frame SB size of the initial SB layout: the intra frames of a 256 SB sequence use 128 SBs
    const uint16_t alloc_sb_size = init_data_ptr->sb_size == 256 ? 128 : init_data_ptr->sb_size;
    {
        // Per-plane capacity, SB 256: max(ceil(W/128)*ceil(H/128)*128^2, ceil(W/256)*ceil(H/256)*256^2),
        // covering the intra (128) and inter (256) frame SB layouts; else ceil(W/sb)*ceil(H/sb)*sb^2.
        // Re-pointed per frame (svt_aom_set_coeff_buffers).
        size_t plane_cnt = sb_grid_area(picture_width, picture_height, alloc_sb_size);
        if (init_data_ptr->sb_size == 256) {
            plane_cnt = MAX(plane_cnt, sb_grid_area(picture_width, picture_height, 256));
        }
        const size_t txb_cnt                = plane_cnt / (TX_SIZE_W_MIN * TX_SIZE_H_MIN);
        object_ptr->coeff_buffer_tcoeff_cnt = MAX_MB_PLANE * plane_cnt;
        SVT_MALLOC_ARRAY(object_ptr->coeff_buffer_tcoeff, MAX_MB_PLANE * plane_cnt);
        SVT_MALLOC_ARRAY(object_ptr->coeff_buffer_eobs_bobs, MAX_MB_PLANE * 2 * txb_cnt);
        SVT_MALLOC_ARRAY(object_ptr->coeff_buffer_entropy_ctx, MAX_MB_PLANE * txb_cnt);
        svt_aom_set_coeff_buffers(object_ptr, alloc_sb_size, all_sb);
    }
    SVT_MALLOC_ARRAY(object_ptr->ref_mv_bank_array, all_sb);
    SVT_MALLOC_ARRAY(object_ptr->warp_param_bank_array, all_sb);
    SVT_CALLOC_ARRAY(object_ptr->mi_params, 1);
    int            part_lvl   = allintra ? get_partition_level_allintra(init_data_ptr->enc_mode)
                   : rtc_tune ? get_partition_level_rtc(init_data_ptr->enc_mode)
                              : get_partition_level_default(init_data_ptr->enc_mode, init_data_ptr->input_resolution);
    PartitionCtrls part_ctrls = {0};
    set_partition_ctrls(NULL, &part_ctrls, part_lvl, NULL);

    // The active mode can change after construction, so allocate for the maximum 4xN partition capacity.
    // Sized like the coefficient buffers, for the frame SB layout with the most slots, and re-pointed per
    // frame (svt_aom_set_final_blk_arrs).
    object_ptr->sb_final_blk_arr_stride = final_blk_arr_stride(init_data_ptr->sb_size);
    {
        size_t blk_cnt = sb_grid_cnt(picture_width, picture_height, alloc_sb_size) *
            final_blk_arr_stride(alloc_sb_size);
        if (init_data_ptr->sb_size == 256) {
            blk_cnt = MAX(blk_cnt, sb_grid_cnt(picture_width, picture_height, 256) * final_blk_arr_stride(256));
        }
        object_ptr->sb_final_blk_arr_cnt = blk_cnt;
        SVT_MALLOC_ARRAY(object_ptr->sb_final_blk_arr_pool, blk_cnt);
    }
    object_ptr->mi_params->mi_alloc_bsize = BLOCK_4X4;
    set_mb_mi(object_ptr->mi_params, init_data_ptr->picture_width, init_data_ptr->picture_height);
    alloc_mi(object_ptr->mi_params, NULL /*cm not used inside*/, init_data_ptr->picture_height);

    SVT_ALLOC_PTR_ARRAY(object_ptr->sb_ptr_array, object_ptr->sb_total_count_unscaled);
    for (sb_index = 0; sb_index < all_sb; ++sb_index) {
        SVT_NEW(object_ptr->sb_ptr_array[sb_index],
                svt_aom_largest_coding_unit_ctor,
                (uint16_t)init_data_ptr->sb_size,
                (uint16_t)(sb_origin_x * max_blk_size),
                (uint16_t)(sb_origin_y * max_blk_size),
                (uint16_t)sb_index,
                init_data_ptr->enc_mode,
                init_data_ptr->static_config.rtc,
                allintra,
                object_ptr);
        // Increment the Order in coding order (Raster Scan Order)
        sb_origin_y = (sb_origin_x == picture_sb_w - 1) ? sb_origin_y + 1 : sb_origin_y;
        sb_origin_x = (sb_origin_x == picture_sb_w - 1) ? 0 : sb_origin_x + 1;
    }
    svt_aom_set_final_blk_arrs(object_ptr, alloc_sb_size, all_sb);
    // MD Rate Estimation Array
    SVT_MALLOC_ARRAY(object_ptr->md_rate_est_ctx, 1);
    memset(object_ptr->md_rate_est_ctx, 0, sizeof(MdRateEstimationContext));
    if (init_data_ptr->hbd_md == DEFAULT) {
        object_ptr->hbd_md = init_data_ptr->hbd_md = 2;
    } else {
        object_ptr->hbd_md = init_data_ptr->hbd_md;
    }
    // Mode Decision Neighbor Arrays
    uint8_t depth;
    for (depth = 0; depth < NA_TOT_CNT; depth++) {
        SVT_ALLOC_PTR_ARRAY(object_ptr->mdleaf_partition_na[depth], total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->mdleaf_partition_na_chroma[depth], total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->md_y_dcs_na[depth], total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->md_cr_dc_sign_level_coeff_na[depth], total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->md_cb_dc_sign_level_coeff_na[depth], total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->md_txfm_context_array[depth], total_tile_cnt);
        if (init_data_ptr->hbd_md != SVT_10_BIT_MD) {
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_luma_recon_na[depth], total_tile_cnt);
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_cb_recon_na[depth], total_tile_cnt);
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_cr_recon_na[depth], total_tile_cnt);
        }
        if (init_data_ptr->hbd_md > SVT_8_BIT_MD) {
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_luma_recon_na_16bit[depth], total_tile_cnt);
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_cb_recon_na_16bit[depth], total_tile_cnt);
            SVT_ALLOC_PTR_ARRAY(object_ptr->md_cr_recon_na_16bit[depth], total_tile_cnt);
        }
    }

    const uint32_t na_max_pic_w = init_data_ptr->picture_width + 2 * (init_data_ptr->sb_size >> 1);
    const uint32_t na_max_pic_h = init_data_ptr->picture_height + 2 * (init_data_ptr->sb_size >> 1);

    for (tile_idx = 0; tile_idx < total_tile_cnt; tile_idx++) {
        for (depth = 0; depth < NA_TOT_CNT; depth++) {
            InitData data0[] = {
                {
                    &object_ptr->mdleaf_partition_na[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(PARTITION_CONTEXT),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
                // SDP chroma-tree partition context
                {
                    &object_ptr->mdleaf_partition_na_chroma[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(PARTITION_CONTEXT),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
                // for each 4x4
                {
                    &object_ptr->md_y_dcs_na[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
                // for each 4x4
                // for each 4x4
                {
                    &object_ptr->md_cr_dc_sign_level_coeff_na[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
                // for each 4x4
                {
                    &object_ptr->md_cb_dc_sign_level_coeff_na[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint8_t),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
                {
                    &object_ptr->md_txfm_context_array[depth][tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(TXFM_CONTEXT),
                    PU_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
                },
            };
            return_error = create_neighbor_array_units(data0, DIM(data0));
            if (return_error == SVT_ErrorInsufficientResources) {
                return SVT_ErrorInsufficientResources;
            }
            if (init_data_ptr->hbd_md != SVT_10_BIT_MD) {
                InitData data[] = {

                    {
                        &object_ptr->md_luma_recon_na[depth][tile_idx],
                        na_max_pic_w,
                        na_max_pic_h,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                    },
                    {
                        &object_ptr->md_cb_recon_na[depth][tile_idx],
                        na_max_pic_w >> subsampling_x,
                        na_max_pic_h >> subsampling_y,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                    },
                    {
                        &object_ptr->md_cr_recon_na[depth][tile_idx],
                        na_max_pic_w >> subsampling_x,
                        na_max_pic_h >> subsampling_y,
                        sizeof(uint8_t),
                        SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                        NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                    }

                };
                return_error = create_neighbor_array_units(data, DIM(data));
                if (return_error == SVT_ErrorInsufficientResources) {
                    return SVT_ErrorInsufficientResources;
                }
            }
            if (init_data_ptr->hbd_md > SVT_8_BIT_MD) {
                InitData data[] = {{
                                       &object_ptr->md_luma_recon_na_16bit[depth][tile_idx],
                                       na_max_pic_w,
                                       na_max_pic_h,
                                       sizeof(uint16_t),
                                       SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                                       NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                                   },
                                   {
                                       &object_ptr->md_cb_recon_na_16bit[depth][tile_idx],
                                       na_max_pic_w >> subsampling_x,
                                       na_max_pic_h >> subsampling_y,
                                       sizeof(uint16_t),
                                       SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                                       NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                                   },
                                   {
                                       &object_ptr->md_cr_recon_na_16bit[depth][tile_idx],
                                       na_max_pic_w >> subsampling_x,
                                       na_max_pic_h >> subsampling_y,
                                       sizeof(uint16_t),
                                       SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                                       NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                                   }};
                return_error    = create_neighbor_array_units(data, DIM(data));
                if (return_error == SVT_ErrorInsufficientResources) {
                    return SVT_ErrorInsufficientResources;
                }
            }
        }
    }
    // EncDec Neighbor
    //EncDec
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_luma_recon_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cb_recon_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cr_recon_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_luma_dc_sign_level_coeff_na_update, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cb_dc_sign_level_coeff_na_update, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cr_dc_sign_level_coeff_na_update, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_partition_context_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->ep_partition_context_na_chroma, total_tile_cnt);
    // Entropy
    SVT_ALLOC_PTR_ARRAY(object_ptr->partition_context_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->partition_context_na_chroma, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->luma_dc_sign_level_coeff_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->cr_dc_sign_level_coeff_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->cb_dc_sign_level_coeff_na, total_tile_cnt);
    SVT_ALLOC_PTR_ARRAY(object_ptr->txfm_context_array, total_tile_cnt);
    if ((is_16bit) || (init_data_ptr->is_16bit_pipeline)) {
        SVT_ALLOC_PTR_ARRAY(object_ptr->ep_luma_recon_na_16bit, total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cb_recon_na_16bit, total_tile_cnt);
        SVT_ALLOC_PTR_ARRAY(object_ptr->ep_cr_recon_na_16bit, total_tile_cnt);
    }

    for (tile_idx = 0; tile_idx < total_tile_cnt; tile_idx++) {
        InitData data0[] = {
            {
                &object_ptr->ep_luma_recon_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_FULL_MASK,
            },
            {
                &object_ptr->ep_cb_recon_na[tile_idx],
                na_max_pic_w >> subsampling_x,
                na_max_pic_h >> subsampling_y,
                sizeof(uint8_t),
                SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_FULL_MASK,
            },
            {

                &object_ptr->ep_cr_recon_na[tile_idx],
                na_max_pic_w >> subsampling_x,
                na_max_pic_h >> subsampling_y,
                sizeof(uint8_t),
                SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_FULL_MASK,
            },
            // for each 4x4
            {
                &object_ptr->ep_luma_dc_sign_level_coeff_na_update[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // for each 4x4
            {
                &object_ptr->ep_cb_dc_sign_level_coeff_na_update[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // for each 4x4
            {
                &object_ptr->ep_cr_dc_sign_level_coeff_na_update[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // Encode pass partition neighbor array
            {
                &object_ptr->ep_partition_context_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(PARTITION_CONTEXT),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // SDP chroma-tree encode pass partition neighbor array
            {
                &object_ptr->ep_partition_context_na_chroma[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(PARTITION_CONTEXT),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // Entropy Coding Neighbor Arrays
            {
                &object_ptr->partition_context_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(PARTITION_CONTEXT),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            {
                &object_ptr->partition_context_na_chroma[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(PARTITION_CONTEXT),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // for each 4x4
            {
                &object_ptr->luma_dc_sign_level_coeff_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // for each 4x4
            {
                &object_ptr->cr_dc_sign_level_coeff_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            // for each 4x4
            {
                &object_ptr->cb_dc_sign_level_coeff_na[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(uint8_t),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
            {
                &object_ptr->txfm_context_array[tile_idx],
                na_max_pic_w,
                na_max_pic_h,
                sizeof(TXFM_CONTEXT),
                PU_NEIGHBOR_ARRAY_GRANULARITY,
                NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK,
            },
        };
        return_error = create_neighbor_array_units(data0, DIM(data0));
        if (return_error == SVT_ErrorInsufficientResources) {
            return SVT_ErrorInsufficientResources;
        }

        if ((is_16bit) || (init_data_ptr->is_16bit_pipeline)) {
            InitData data[] = {
                {
                    &object_ptr->ep_luma_recon_na_16bit[tile_idx],
                    na_max_pic_w,
                    na_max_pic_h,
                    sizeof(uint16_t),
                    SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                },
                {
                    &object_ptr->ep_cb_recon_na_16bit[tile_idx],
                    na_max_pic_w >> subsampling_x,
                    na_max_pic_h >> subsampling_y,
                    sizeof(uint16_t),
                    SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                },
                {
                    &object_ptr->ep_cr_recon_na_16bit[tile_idx],
                    na_max_pic_w >> subsampling_x,
                    na_max_pic_h >> subsampling_y,
                    sizeof(uint16_t),
                    SAMPLE_NEIGHBOR_ARRAY_GRANULARITY,
                    NEIGHBOR_ARRAY_UNIT_FULL_MASK,
                },
            };
            return_error = create_neighbor_array_units(data, DIM(data));
            if (return_error == SVT_ErrorInsufficientResources) {
                return SVT_ErrorInsufficientResources;
            }
        } else {
            object_ptr->ep_luma_recon_na_16bit = 0;
            object_ptr->ep_cb_recon_na_16bit   = 0;
            object_ptr->ep_cr_recon_na_16bit   = 0;
        }
    }
    //Segmentation neighbor arrays
    SVT_NEW(object_ptr->segmentation_neighbor_map,
            segmentation_map_ctor,
            init_data_ptr->picture_width,
            init_data_ptr->picture_height);
    // Segments
    object_ptr->enc_dec_coded_sb_count = 0;

    SVT_MALLOC_ARRAY(object_ptr->enc_dec_segment_ctrl, total_tile_cnt);

    for (tile_idx = 0; tile_idx < total_tile_cnt; tile_idx++) {
        SVT_NEW(object_ptr->enc_dec_segment_ctrl[tile_idx],
                svt_aom_enc_dec_segments_ctor,
                init_data_ptr->enc_dec_segment_col,
                init_data_ptr->enc_dec_segment_row);
    }

    // Entropy Rows
    SVT_CREATE_MUTEX(object_ptr->entropy_coding_pic_mutex);

    SVT_CREATE_MUTEX(object_ptr->intra_mutex);

    SVT_CREATE_MUTEX(object_ptr->cdef_search_mutex);

    SVT_MALLOC_ARRAY(object_ptr->mse_seg[0], object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->mse_seg[1], object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->skip_cdef_seg, object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->cdef_dir_data, object_ptr->b64_total_count);
    SVT_CREATE_MUTEX(object_ptr->rest_search_mutex);

    //the granularity is 4x4
    // Sized for the frame SB layout with the most 4x4 units: the SB-aligned picture at the intra (128) or
    // inter (256) frame SB size of a 256 SB sequence, else at the SB size
    size_t mi_cnt = sb_grid_area(picture_width, picture_height, alloc_sb_size) >> (2 * MI_SIZE_LOG2);
    if (init_data_ptr->sb_size == 256) {
        mi_cnt = MAX(mi_cnt, sb_grid_area(picture_width, picture_height, 256) >> (2 * MI_SIZE_LOG2));
    }
    SVT_MALLOC_ARRAY(object_ptr->mi_grid_base, mi_cnt);

    // If 4xN blocks are not used, memory can be allocated for an 8x8 grid instead. Note that if NSQ
    // is allowed, then may need a 4x4 MI grid because 8x8 NSQ shapes will require 4x4 granularity
    uint8_t disallow_4x4 = !part_ctrls.enable_4xN_blocks;
    uint8_t disallow_8x8 = false;

    object_ptr->disallow_4x4_all_frames = !part_ctrls.enable_4xN_blocks;
    object_ptr->disallow_8x8_all_frames = false;
    /* If 4x4 blocks are disallowed for all frames, the the MI blocks only need to be allocated for
    8x8 blocks.  The mi_grid will still be 4x4 so that the data can be accessed the same way throughout
    the code. */
    const size_t mip_cnt = mi_cnt >> (2 * (disallow_4x4 + disallow_8x8));
    SVT_MALLOC_ARRAY(object_ptr->mip, mip_cnt);

    memset(object_ptr->mip, 0, sizeof(MbModeInfo) * mip_cnt);

    uint32_t mi_stride = picture_sb_w * (init_data_ptr->sb_size >> MI_SIZE_LOG2);
    for (uint32_t mi_h = 0; mi_h < picture_sb_h * (init_data_ptr->sb_size >> MI_SIZE_LOG2); mi_h++) {
        for (uint32_t mi_w = 0; mi_w < picture_sb_w * (init_data_ptr->sb_size >> MI_SIZE_LOG2); mi_w++) {
            uint32_t mi_grid_idx = mi_h * mi_stride + mi_w;
            uint32_t mip_idx = (mi_h >> (disallow_4x4 + disallow_8x8)) * (mi_stride >> (disallow_4x4 + disallow_8x8)) +
                (mi_w >> (disallow_4x4 + disallow_8x8));
            object_ptr->mi_grid_base[mi_grid_idx] = object_ptr->mip + mip_idx;
        }
    }
    object_ptr->mi_stride = picture_sb_w * (init_data_ptr->sb_size >> MI_SIZE_LOG2);
    if (init_data_ptr->mfmv) {
        //MFMV: map is 8x8 based.
        const int mi_rows  = init_data_ptr->picture_height >> MI_SIZE_LOG2;
        const int mi_cols  = init_data_ptr->picture_width >> MI_SIZE_LOG2;
        const int tpl_rows = ROUND_POWER_OF_TWO(mi_rows, TMVP_SHIFT_BITS);
        const int tpl_cols = ROUND_POWER_OF_TWO(mi_cols, TMVP_SHIFT_BITS);
        const int mem_size = tpl_rows * tpl_cols;
        SVT_CALLOC(object_ptr->tpl_mvs, 1, mem_size * sizeof(*object_ptr->tpl_mvs));
        SVT_MALLOC(object_ptr->tpl_mvs_rows, tpl_rows * sizeof(*object_ptr->tpl_mvs_rows));
        for (int r = 0; r < tpl_rows; r++) {
            object_ptr->tpl_mvs_rows[r] = object_ptr->tpl_mvs + r * tpl_cols;
        }
        object_ptr->tpl_mvs_mem_size_row = tpl_rows;
        object_ptr->tpl_mvs_mem_size_col = tpl_cols;
        for (int rf = 0; rf < INTER_REFS_PER_FRAME; rf++) {
            SVT_MALLOC(object_ptr->id_offset_map[rf], mem_size * sizeof(*object_ptr->id_offset_map[rf]));
            SVT_MALLOC(object_ptr->id_offset_map_rows[rf], tpl_rows * sizeof(*object_ptr->id_offset_map_rows[rf]));
            for (int r = 0; r < tpl_rows; r++) {
                object_ptr->id_offset_map_rows[rf][r] = object_ptr->id_offset_map[rf] + r * tpl_cols;
            }
            for (int k = 0; k < 3; k++) {
                SVT_MALLOC(object_ptr->blk_id_map[k][rf], mem_size * sizeof(*object_ptr->blk_id_map[k][rf]));
                SVT_MALLOC(object_ptr->blk_id_map_rows[k][rf], tpl_rows * sizeof(*object_ptr->blk_id_map_rows[k][rf]));
                for (int r = 0; r < tpl_rows; r++) {
                    object_ptr->blk_id_map_rows[k][rf][r] = object_ptr->blk_id_map[k][rf] + r * tpl_cols;
                }
            }
        }
    }
    memset(&object_ptr->tip_frame, 0, sizeof(object_ptr->tip_frame));
    if (init_data_ptr->tip_enabled) {
        avm_realloc_tip_frame_buffer(&object_ptr->tip_frame.buf,
                                     init_data_ptr->picture_width,
                                     init_data_ptr->picture_height,
                                     subsampling_x,
                                     subsampling_y,
                                     AVM_ENC_NO_SCALE_BORDER,
                                     32,
                                     NULL,
                                     NULL,
                                     NULL,
                                     false);
    }

    // CCSO unit on/off maps of avm_ref_buf
    // allocated once and reused for every picture this PCS carries
    {
        const uint32_t mi_rows = ((init_data_ptr->picture_height + 7) & ~7) >> MI_SIZE_LOG2;
        const uint32_t mi_cols = ((init_data_ptr->picture_width + 7) & ~7) >> MI_SIZE_LOG2;
        return_error           = svt_aom_ccso_alloc_frame_info(&object_ptr->avm_ref_buf.ccso_info, mi_rows, mi_cols);
        if (return_error != SVT_ErrorNone) {
            return return_error;
        }
    }
    return SVT_ErrorNone;
}

SvtErrorType svt_aom_recon_coef_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    EncDecSet* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, recon_coef_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

SvtErrorType svt_aom_picture_control_set_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    PictureControlSet* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, picture_control_set_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

static void picture_parent_control_set_dctor(Ptr ptr) {
    PictureParentControlSet* obj = (PictureParentControlSet*)ptr;

    if (obj->is_chroma_downsampled_picture_ptr_owner) {
        SVT_DELETE(obj->chroma_downsampled_pic);
    }

    if (obj->variance) {
        SVT_FREE_2D(obj->variance);
    }

    if (obj->picture_histogram) {
        for (int region_in_picture_width_index = 0; region_in_picture_width_index < MAX_NUMBER_OF_REGIONS_IN_WIDTH;
             region_in_picture_width_index++) {
            if (obj->picture_histogram[region_in_picture_width_index]) {
                for (int region_in_picture_height_index = 0;
                     region_in_picture_height_index < MAX_NUMBER_OF_REGIONS_IN_HEIGHT;
                     region_in_picture_height_index++) {
                    SVT_FREE_ARRAY(
                        obj->picture_histogram[region_in_picture_width_index][region_in_picture_height_index]);
                }
            }
            SVT_FREE_PTR_ARRAY(obj->picture_histogram[region_in_picture_width_index], MAX_NUMBER_OF_REGIONS_IN_HEIGHT);
        }
        SVT_FREE_PTR_ARRAY(obj->picture_histogram, MAX_NUMBER_OF_REGIONS_IN_WIDTH);
    }
    SVT_FREE_ARRAY(obj->rc_me_distortion);
    SVT_FREE_ARRAY(obj->rc_me_allow_gm);
    SVT_FREE_ARRAY(obj->me_64x64_distortion);
    SVT_FREE_ARRAY(obj->me_32x32_distortion);
    SVT_FREE_ARRAY(obj->me_16x16_distortion);
    SVT_FREE_ARRAY(obj->me_8x8_distortion);

    SVT_FREE_ARRAY(obj->me_8x8_cost_variance);
    if (obj->av1_cm) {
        SVT_FREE_ARRAY(obj->av1_cm->frame_to_show);
        if (obj->av1_cm->rst_frame.buffer_alloc_sz) {
            SVT_FREE_ARRAY(obj->av1_cm->rst_frame.buffer_alloc);
        }
        SVT_FREE_ARRAY(obj->av1_cm);
    }
    for (int plane = 0; plane < MAX_MB_PLANE; plane++) {
        // LR unit_info: allocated lazily in av2_reset_restoration_struct.
        SVT_FREE(obj->av2_cm->rst_info[plane].unit_info);
    }
    // GDF scratch: (re)allocated every frame in alloc_gdf_buffers; free_gdf_buffers is defensive
    // (NULL-checks each pointer), so it's safe here whether or not GDF ran on this ppcs's last frame.
    free_gdf_buffers(&obj->av2_cm->gdf_info);
    SVT_FREE_ARRAY(obj->av2_cm);

    SVT_FREE_ARRAY(obj->av1x);
    SVT_DESTROY_MUTEX(obj->me_processed_b64_mutex);
    SVT_DESTROY_SEMAPHORE(obj->temp_filt_done_semaphore);
    SVT_DESTROY_MUTEX(obj->temp_filt_mutex);
    SVT_FREE_ARRAY(obj->tile_group_info);
    SVT_DESTROY_MUTEX(obj->pa_me_done.mutex);
    if (obj->frame_resize_enabled) {
        SVT_DELETE(obj->enhanced_downscaled_pic);
    }
    SVT_DESTROY_SEMAPHORE(obj->tpl_disp_done_semaphore);
    SVT_DESTROY_MUTEX(obj->tpl_disp_mutex);
    uint16_t tile_cnt = 1; /*obj->tile_row_count * obj->tile_column_count;*/
    SVT_DELETE_PTR_ARRAY(obj->tpl_disp_segment_ctrl, tile_cnt);
    if (obj->dg_detector) {
        SVT_DELETE(obj->dg_detector);
    }
}

/*
ppcs_update_param: update the parameters in PictureParentControlSet for changing the resolution on the fly
*/
SvtErrorType ppcs_update_param(PictureParentControlSet* ppcs) {
    SvtErrorType        return_error = SVT_ErrorNone;
    SequenceControlSet* scs          = ppcs->scs;

    if (ppcs->av1_cm->color_format >= SVT_YUV422) {
        PictureBufferDescInitData input_pic_buf_desc_init_data;
        input_pic_buf_desc_init_data.max_width          = scs->max_input_luma_width;
        input_pic_buf_desc_init_data.max_height         = scs->max_input_luma_height;
        input_pic_buf_desc_init_data.bit_depth          = 8; //Should be 8bit
        input_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_CHROMA_MASK;
        input_pic_buf_desc_init_data.border             = scs->border;
        input_pic_buf_desc_init_data.color_format       = SVT_YUV420; //set to 420 for MD
        input_pic_buf_desc_init_data.split_mode         = false;
        svt_picture_buffer_desc_update(ppcs->chroma_downsampled_pic, (Ptr)&input_pic_buf_desc_init_data);
    }
    // GOP
    ppcs->b64_total_count   = scs->b64_total_count;
    ppcs->av1_cm->mi_stride = scs->pic_width_in_b64 * (BLOCK_SIZE_64 / 4);

    ppcs->av1_cm->frm_size.frame_width  = scs->max_input_luma_width - scs->max_input_pad_right;
    ppcs->av1_cm->frm_size.frame_height = scs->max_input_luma_height - scs->max_input_pad_bottom;
    ppcs->av1_cm->mi_cols               = scs->max_input_luma_width >> MI_SIZE_LOG2;
    ppcs->av1_cm->mi_rows               = scs->max_input_luma_height >> MI_SIZE_LOG2;

    ppcs->aligned_width  = scs->max_input_luma_width;
    ppcs->aligned_height = scs->max_input_luma_height;
    ppcs->frame_width    = scs->max_input_luma_width;
    ppcs->frame_height   = scs->max_input_luma_height;
    ppcs->render_width   = scs->max_input_luma_width;
    ppcs->render_height  = scs->max_input_luma_height;

    AV2_COMMON* const av2_cm         = ppcs->av2_cm;
    av2_cm->width                    = scs->max_input_luma_width;
    av2_cm->height                   = scs->max_input_luma_height;
    av2_cm->seq_params.subsampling_x = (scs->static_config.encoder_color_format == SVT_YUV444 ? 0 : 1);
    av2_cm->seq_params.subsampling_y = (scs->static_config.encoder_color_format >= SVT_YUV422 ? 0 : 1);

    return return_error;
}

static INLINE void init_tip_ref_frame(AV2_COMMON* const cm) {
    cm->tip_ref.ref_frame[0] = NONE_FRAME;
    cm->tip_ref.ref_frame[1] = NONE_FRAME;
}

static void init_av2_cm_data(AV2_COMMON* cm) {
    init_tip_ref_frame(cm);
    init_ibp_info(cm->ibp_directional_weights);
}

static SvtErrorType picture_parent_control_set_ctor(PictureParentControlSet* object_ptr, Ptr object_init_data_ptr) {
    PictureControlSetInitData* init_data_ptr = (PictureControlSetInitData*)object_init_data_ptr;

    SvtErrorType   return_error  = SVT_ErrorNone;
    const uint16_t subsampling_x = (init_data_ptr->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t subsampling_y = (init_data_ptr->color_format >= SVT_YUV422 ? 0 : 1);

    object_ptr->dctor = picture_parent_control_set_dctor;

    object_ptr->input_pic_wrapper       = NULL;
    object_ptr->ref_pic_wrapper         = NULL;
    object_ptr->enhanced_pic            = NULL;
    object_ptr->enhanced_downscaled_pic = NULL;
    object_ptr->enhanced_unscaled_pic   = NULL;

    if (init_data_ptr->color_format >= SVT_YUV422) {
        PictureBufferDescInitData input_pic_buf_desc_init_data;
        input_pic_buf_desc_init_data.max_width          = init_data_ptr->picture_width;
        input_pic_buf_desc_init_data.max_height         = init_data_ptr->picture_height;
        input_pic_buf_desc_init_data.bit_depth          = 8; //Should be 8bit
        input_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_CHROMA_MASK;
        input_pic_buf_desc_init_data.border             = init_data_ptr->border;
        input_pic_buf_desc_init_data.color_format       = SVT_YUV420; //set to 420 for MD
        input_pic_buf_desc_init_data.split_mode         = false;
        SVT_NEW(object_ptr->chroma_downsampled_pic, svt_picture_buffer_desc_ctor, (Ptr)&input_pic_buf_desc_init_data);
        object_ptr->is_chroma_downsampled_picture_ptr_owner = true;
    } else if (init_data_ptr->color_format == SVT_YUV420) {
        object_ptr->chroma_downsampled_pic = NULL;
    } else {
        return SVT_ErrorBadParameter;
    }
    // GOP
    object_ptr->pred_struct_index    = 0;
    object_ptr->picture_number       = 0;
    object_ptr->idr_flag             = false;
    object_ptr->temporal_layer_index = 0;
    object_ptr->total_num_bits       = 0;
    object_ptr->last_idr_picture     = 0;

    const uint16_t picture_b64_width = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_width, init_data_ptr->b64_size);
    const uint16_t picture_b64_height = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_height,
                                                                  init_data_ptr->b64_size);
    object_ptr->b64_total_count       = picture_b64_width * picture_b64_height;

    if (init_data_ptr->calculate_variance) {
        uint8_t block_count;
        if (init_data_ptr->allintra || init_data_ptr->aq_mode == 1 || init_data_ptr->variance_octile) {
            block_count = 85;
        } else {
            block_count = 1;
        }
        SVT_MALLOC_2D(object_ptr->variance, object_ptr->b64_total_count, block_count);
    }
    if (init_data_ptr->calc_hist) {
        SVT_ALLOC_PTR_ARRAY(object_ptr->picture_histogram, MAX_NUMBER_OF_REGIONS_IN_WIDTH);

        for (uint32_t region_in_picture_width_index = 0; region_in_picture_width_index < MAX_NUMBER_OF_REGIONS_IN_WIDTH;
             region_in_picture_width_index++) { // loop over horizontal regions
            SVT_ALLOC_PTR_ARRAY(object_ptr->picture_histogram[region_in_picture_width_index],
                                MAX_NUMBER_OF_REGIONS_IN_HEIGHT);
            for (uint32_t region_in_picture_height_index = 0;
                 region_in_picture_height_index < MAX_NUMBER_OF_REGIONS_IN_HEIGHT;
                 region_in_picture_height_index++) {
                SVT_MALLOC_ARRAY(
                    object_ptr->picture_histogram[region_in_picture_width_index][region_in_picture_height_index],
                    HISTOGRAM_NUMBER_OF_BINS);
            }
        }
    }

    object_ptr->r0 = 0;

    SVT_MALLOC_ARRAY(object_ptr->rc_me_distortion, object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->rc_me_allow_gm, object_ptr->b64_total_count);
    SVT_CALLOC_ARRAY(object_ptr->me_64x64_distortion, object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->me_32x32_distortion, object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->me_16x16_distortion, object_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(object_ptr->me_8x8_distortion, object_ptr->b64_total_count);

    SVT_MALLOC_ARRAY(object_ptr->me_8x8_cost_variance, object_ptr->b64_total_count);
    // SB noise variance array
    SVT_CREATE_MUTEX(object_ptr->me_processed_b64_mutex);
    SVT_CREATE_SEMAPHORE(object_ptr->temp_filt_done_semaphore, 0, 1);
    SVT_CREATE_MUTEX(object_ptr->temp_filt_mutex);
    SVT_MALLOC_ARRAY(object_ptr->av1_cm, 1);
    SVT_CALLOC_ARRAY(object_ptr->av2_cm, 1);

    SVT_CREATE_MUTEX(object_ptr->pa_me_done.mutex);

    SVT_CREATE_SEMAPHORE(object_ptr->tpl_disp_done_semaphore, 0, 1);
    SVT_CREATE_MUTEX(object_ptr->tpl_disp_mutex);

    SVT_MALLOC_ARRAY(object_ptr->tpl_disp_segment_ctrl, 1);
    for (uint32_t tile_idx = 0; tile_idx < 1; tile_idx++) {
        SVT_NEW(object_ptr->tpl_disp_segment_ctrl[tile_idx],
                svt_aom_enc_dec_segments_ctor,
                init_data_ptr->enc_dec_segment_col,
                init_data_ptr->enc_dec_segment_row);
    }
    object_ptr->av1_cm->mi_stride = picture_b64_width * (BLOCK_SIZE_64 / 4);

    SVT_MALLOC_ARRAY(object_ptr->av1_cm->frame_to_show, 1);

    object_ptr->av1_cm->use_highbitdepth = ((init_data_ptr->bit_depth > 8) || (init_data_ptr->is_16bit_pipeline)) ? 1
                                                                                                                  : 0;
    object_ptr->av1_cm->bit_depth        = init_data_ptr->bit_depth;
    object_ptr->av1_cm->color_format     = init_data_ptr->color_format;
    object_ptr->av1_cm->subsampling_x    = subsampling_x;
    object_ptr->av1_cm->subsampling_y    = subsampling_y;
    object_ptr->av1_cm->frm_size.frame_width  = init_data_ptr->picture_width - init_data_ptr->non_m8_pad_w;
    object_ptr->av1_cm->frm_size.frame_height = init_data_ptr->picture_height - init_data_ptr->non_m8_pad_h;

    object_ptr->av1_cm->mi_cols = init_data_ptr->picture_width >> MI_SIZE_LOG2;
    object_ptr->av1_cm->mi_rows = init_data_ptr->picture_height >> MI_SIZE_LOG2;

    object_ptr->av1_cm->byte_alignment = 0;
    memset(&object_ptr->av1_cm->rst_frame, 0, sizeof(Yv12BufferConfig));

    object_ptr->av2_cm->width                    = init_data_ptr->picture_width;
    object_ptr->av2_cm->height                   = init_data_ptr->picture_height;
    object_ptr->av2_cm->seq_params.subsampling_x = subsampling_x;
    object_ptr->av2_cm->seq_params.subsampling_y = subsampling_y;
    object_ptr->av2_cm->seq_params.bit_depth     = (int)init_data_ptr->bit_depth;

    init_av2_cm_data(object_ptr->av2_cm);

    SVT_MALLOC_ARRAY(object_ptr->av1x, 1);

    //Jing: need to know the tile split info at pcs initialize stage
    object_ptr->log2_tile_rows = init_data_ptr->log2_tile_rows;
    object_ptr->log2_tile_cols = init_data_ptr->log2_tile_cols;
    object_ptr->log2_sb_size   = init_data_ptr->log2_sb_size;
    svt_aom_set_tile_info(object_ptr);
    SVT_MALLOC_ARRAY(object_ptr->tile_group_info,
                     (object_ptr->av1_cm->tiles_info.tile_rows * object_ptr->av1_cm->tiles_info.tile_cols));

    object_ptr->aligned_width  = init_data_ptr->picture_width;
    object_ptr->aligned_height = init_data_ptr->picture_height;
    object_ptr->frame_width    = init_data_ptr->picture_width;
    object_ptr->frame_height   = init_data_ptr->picture_height;
    object_ptr->render_width   = init_data_ptr->picture_width;
    object_ptr->render_height  = init_data_ptr->picture_height;

    object_ptr->frame_resize_enabled = false;
    object_ptr->resize_denom         = SCALE_NUMERATOR;

    // Loop variables
    object_ptr->loop_count      = 0;
    object_ptr->overshoot_seen  = 0;
    object_ptr->undershoot_seen = 0;
    object_ptr->low_cr_seen     = 0;
    ResolutionRange resolution;
    svt_aom_derive_input_resolution(&resolution, init_data_ptr->picture_width * init_data_ptr->picture_height);
    object_ptr->enable_me_16x16 = svt_aom_get_enable_me_16x16(init_data_ptr->enc_mode);

    // 8x8 can only be used if 16x16 is enabled
    object_ptr->enable_me_8x8            = object_ptr->enable_me_16x16
        ? svt_aom_get_enable_me_8x8(
              init_data_ptr->enc_mode, resolution, init_data_ptr->static_config.rtc, init_data_ptr->use_flat_ipp)
        : 0;
    object_ptr->max_number_of_pus_per_sb = object_ptr->enable_me_16x16
        ? object_ptr->enable_me_8x8 ? ME_BLOCK_COUNT : ME_BLOCK_COUNT_NO_8X8
        : ME_BLOCK_COUNT_NO_16X16;
    SVT_NEW(object_ptr->dg_detector, svt_aom_dg_detector_seg_ctor);
    return return_error;
}

static void me_dctor(Ptr p) {
    MotionEstimationData* obj = (MotionEstimationData*)p;
    SVT_FREE_2D(obj->me_results);
    if (obj->tpl_frame.tpl_stats_ptr) {
        SVT_FREE_ARRAY(obj->tpl_frame.tpl_stats_ptr);
    }
    if (obj->tpl_beta) {
        SVT_FREE_ARRAY(obj->tpl_beta);
    }
    if (obj->tpl_rdmult_scaling_factors) {
        SVT_FREE_ARRAY(obj->tpl_rdmult_scaling_factors);
    }
    if (obj->tpl_sb_rdmult_scaling_factors) {
        SVT_FREE_ARRAY(obj->tpl_sb_rdmult_scaling_factors);
    }
    if (obj->tpl_src_stats_buffer) {
        SVT_FREE_ARRAY(obj->tpl_src_stats_buffer);
    }
    if (obj->ssim_rdmult_scaling_factors) {
        SVT_FREE_ARRAY(obj->ssim_rdmult_scaling_factors);
    }
}

/*
me_update_param: update the parameters in MotionEstimationData for changing the resolution on the fly
*/
SvtErrorType me_update_param(MotionEstimationData* me_data, SequenceControlSet* scs) {
    SvtErrorType return_error = SVT_ErrorNone;
    me_data->b64_total_count  = scs->b64_total_count;

    return return_error;
}

static SvtErrorType me_ctor(MotionEstimationData* object_ptr, Ptr object_init_data_ptr) {
    PictureControlSetInitData* init_data_ptr = (PictureControlSetInitData*)object_init_data_ptr;

    SvtErrorType return_error = SVT_ErrorNone;
    object_ptr->dctor         = me_dctor;

    const uint16_t picture_b64_width = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_width, init_data_ptr->b64_size);
    const uint16_t picture_b64_height = (uint16_t)DIVIDE_AND_CEIL(init_data_ptr->picture_height,
                                                                  init_data_ptr->b64_size);
    uint32_t       sb_total_count     = picture_b64_width * picture_b64_height;
    object_ptr->b64_total_count       = sb_total_count;
    object_ptr->init_b64_total_count  = sb_total_count;

    if (!init_data_ptr->allintra) {
        uint8_t max_cand_to_alloc;
        svt_aom_get_max_allocated_me_refs(init_data_ptr->ref_count_used, &max_cand_to_alloc);
        ResolutionRange resolution;
        svt_aom_derive_input_resolution(&resolution, init_data_ptr->picture_width * init_data_ptr->picture_height);
        uint8_t number_of_pus = svt_aom_get_enable_me_16x16(init_data_ptr->enc_mode)
            ? svt_aom_get_enable_me_8x8(
                  init_data_ptr->enc_mode, resolution, init_data_ptr->static_config.rtc, init_data_ptr->use_flat_ipp)
                ? ME_BLOCK_COUNT
                : ME_BLOCK_COUNT_NO_8X8
            : ME_BLOCK_COUNT_NO_16X16;

        SVT_MALLOC_2D(object_ptr->me_results, sb_total_count, number_of_pus * max_cand_to_alloc);
    }
    uint16_t adaptive_picture_width_in_mb  = (uint16_t)((init_data_ptr->picture_width + 15) / 16);
    uint16_t adaptive_picture_height_in_mb = (uint16_t)((init_data_ptr->picture_height + 15) / 16);
    if (init_data_ptr->static_config.tune == TUNE_SSIM || init_data_ptr->static_config.tune == TUNE_IQ ||
        init_data_ptr->static_config.tune == TUNE_MS_SSIM) {
        SVT_MALLOC_ARRAY(object_ptr->ssim_rdmult_scaling_factors,
                         adaptive_picture_width_in_mb * adaptive_picture_height_in_mb);
    } else {
        object_ptr->ssim_rdmult_scaling_factors = NULL;
    }
    if (init_data_ptr->enable_tpl_la) {
        const uint16_t picture_width_in_mb  = (uint16_t)((init_data_ptr->picture_width + 15) / 16);
        const uint16_t picture_height_in_mb = (uint16_t)((init_data_ptr->picture_height + 15) / 16);
        if (init_data_ptr->tpl_synth_size == 8) {
            adaptive_picture_width_in_mb  = adaptive_picture_width_in_mb << 1;
            adaptive_picture_height_in_mb = adaptive_picture_height_in_mb << 1;
        } else if (init_data_ptr->tpl_synth_size == 32) {
            adaptive_picture_width_in_mb  = (uint16_t)((init_data_ptr->picture_width + 31) / 32);
            adaptive_picture_height_in_mb = (uint16_t)((init_data_ptr->picture_height + 31) / 32);
        }
        SVT_MALLOC_ARRAY(object_ptr->tpl_frame.tpl_stats_ptr,
                         (uint32_t)((adaptive_picture_width_in_mb) * (adaptive_picture_height_in_mb)));
        if (init_data_ptr->tpl_lad_mg > 0) {
            SVT_MALLOC_ARRAY(object_ptr->tpl_src_stats_buffer,
                             (uint32_t)picture_width_in_mb * (uint32_t)picture_height_in_mb);
        } else {
            object_ptr->tpl_src_stats_buffer = NULL;
        }
        SVT_MALLOC_ARRAY(object_ptr->tpl_beta, sb_total_count);
        SVT_MALLOC_ARRAY(object_ptr->tpl_rdmult_scaling_factors,
                         adaptive_picture_width_in_mb * adaptive_picture_height_in_mb);
        SVT_MALLOC_ARRAY(object_ptr->tpl_sb_rdmult_scaling_factors,
                         adaptive_picture_width_in_mb * adaptive_picture_height_in_mb);
    } else {
        object_ptr->tpl_frame.tpl_stats_ptr       = NULL;
        object_ptr->tpl_beta                      = NULL;
        object_ptr->tpl_rdmult_scaling_factors    = NULL;
        object_ptr->tpl_sb_rdmult_scaling_factors = NULL;
        object_ptr->tpl_src_stats_buffer          = NULL;
    }
    return return_error;
}

SvtErrorType svt_aom_picture_parent_control_set_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    PictureParentControlSet* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, picture_parent_control_set_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

SvtErrorType svt_aom_me_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    MotionEstimationData* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, me_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}
