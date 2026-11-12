/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at www.aomedia.org/license/patent.
*/

#include <stdlib.h>

#include "enc_handle.h"
#include "rest_process.h"
#include "enc_rest.h"
#include "enc_dec_results.h"
#include "svt_threads.h"
#include "pic_demux_results.h"
#include "reference_object.h"
#include "pic_operators.h"
#include "pcs.h"
#include "resource_coordination_process.h"
#include "resize.h"
#include "enc_mode_config.h"
#include "enc_gdf.h"

/**************************************
 * Rest Context
 **************************************/
typedef struct RestContext {
    Dctor dctor;
    Fifo* rest_input_fifo_ptr;
    Fifo* rest_output_fifo_ptr;
    Fifo* picture_demux_fifo_ptr;
} RestContext;

SvtErrorType psnr_calculations(PictureControlSet* pcs, SequenceControlSet* scs, bool free_memory);
SvtErrorType svt_aom_ssim_calculations(PictureControlSet* pcs, SequenceControlSet* scs, bool free_memory);
void         pad_ref_and_set_flags(PictureControlSet* pcs, SequenceControlSet* scs);

static void rest_context_dctor(Ptr p) {
    ThreadContext* thread_ctx = (ThreadContext*)p;
    RestContext*   obj        = (RestContext*)thread_ctx->priv;
    SVT_FREE_ARRAY(obj);
}

/******************************************************
 * Rest Context Constructor
 ******************************************************/
SvtErrorType svt_aom_rest_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                       int demux_index) {
    RestContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = rest_context_dctor;

    // Input/Output System Resource Manager FIFOs
    context_ptr->rest_input_fifo_ptr  = svt_system_resource_get_consumer_fifo(enc_handle_ptr->cdef_results_resource_ptr,
                                                                             index);
    context_ptr->rest_output_fifo_ptr = svt_system_resource_get_producer_fifo(enc_handle_ptr->rest_results_resource_ptr,
                                                                              index);
    context_ptr->picture_demux_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_demux_results_resource_ptr, demux_index);

    return SVT_ErrorNone;
}

static void copy_statistics_to_ref_obj_ect(PictureControlSet* pcs) {
    PictureParentControlSet* ppcs    = pcs->ppcs;
    FrameHeader*             frm_hdr = &ppcs->frm_hdr;
    const CdefInfo* const    cdef_info = &ppcs->av2_cm->cdef_info;
    ReferenceObject*         obj     = (ReferenceObject*)ppcs->ref_pic_wrapper->object_ptr;

    // avm_ref_buf fields init'd in pic mgr
    //obj->avm_ref_buf.display_order_hint = pcs->picture_number;
    //obj->avm_ref_buf.frame_type = frm_hdr->frame_type;
    //obj->avm_ref_buf.order_hint = ppcs->cur_order_hint;
    //svt_memcpy(&obj->avm_ref_buf.ref_order_hints, ppcs->ref_order_hint, sizeof(obj->avm_ref_buf.ref_order_hints));
    //svt_memcpy(&obj->avm_ref_buf.ref_display_order_hint,
    //    ppcs->av2_cm->ref_frames_info.ref_display_order_hint,
    //    sizeof(ppcs->av2_cm->ref_frames_info.ref_display_order_hint));
    //obj->avm_ref_buf.is_restricted = 0;
    //obj->avm_ref_buf.mi_cols = ppcs->av2_cm->mi_params.mi_cols;
    //obj->avm_ref_buf.mi_rows = ppcs->av2_cm->mi_params.mi_rows;
    //obj->avm_ref_buf.width = ppcs->av2_cm->width;
    //obj->avm_ref_buf.height = ppcs->av2_cm->height;
    //obj->avm_ref_buf.num_ref_frames = ppcs->av2_cm->ref_frames_info.num_total_refs;
    //obj->avm_ref_buf.mvs = obj->mvs;

    if (pcs->prune_bawp_by_gop_usage && !frame_is_intra_only(ppcs->av2_cm) && pcs->temporal_layer_index <= 1) {
        pcs->bawp_gop_usage[pcs->temporal_layer_index] = pcs->bawp_eligible_area > 0
            ? (double)pcs->bawp_used_area / (double)pcs->bawp_eligible_area
            : 0.0;
    }
    obj->bawp_gop_id       = pcs->bawp_gop_id;
    obj->bawp_gop_usage[0] = pcs->bawp_gop_usage[0];
    obj->bawp_gop_usage[1] = pcs->bawp_gop_usage[1];
    obj->intra_coded_area = (uint8_t)pcs->intra_coded_area;
    obj->warp_usage        = pcs->warp_usage;
    obj->skip_coded_area  = (uint8_t)pcs->skip_coded_area;
    obj->hp_coded_area    = (uint8_t)pcs->hp_coded_area;
    obj->is_mfmv_used     = ppcs->av2_cm->features.allow_ref_frame_mvs;

    obj->ref_cdef_strengths_num = cdef_info->nb_cdef_strengths;
    for (int i = 0; i < cdef_info->nb_cdef_strengths; i++) {
        obj->ref_cdef_strengths[0][i] = cdef_info->cdef_strengths[i];
        obj->ref_cdef_strengths[1][i] = cdef_info->cdef_uv_strengths[i];
    }
    // sb_index
    for (uint32_t sb_index = 0; sb_index < pcs->sb_total_count; ++sb_index) {
        obj->sb_intra[sb_index]       = pcs->sb_intra[sb_index];
        obj->sb_min_sq_size[sb_index] = pcs->sb_min_sq_size[sb_index];
        obj->sb_max_sq_size[sb_index] = pcs->sb_max_sq_size[sb_index];
    }
    // b64_index
    for (uint32_t b64_index = 0; b64_index < pcs->b64_total_count; ++b64_index) {
        obj->sb_me_64x64_dist[b64_index]   = ppcs->me_64x64_distortion[b64_index];
        obj->sb_me_8x8_cost_var[b64_index] = ppcs->me_8x8_cost_variance[b64_index];
    }
    obj->tmp_layer_idx   = pcs->temporal_layer_index;
    obj->is_scene_change = ppcs->scene_change_flag;

    obj->frame_type = frm_hdr->frame_type;
    obj->order_hint = ppcs->cur_order_hint;
    svt_memcpy(obj->ref_order_hint, ppcs->ref_order_hint, sizeof(obj->ref_order_hint));
}

// With TIP disabled, publish from restoration as in the original pipeline.
// With TIP enabled, entropy publishes after  TIP-vs-normal decision.
SvtErrorType svt_av2_publish_reconstruction(PictureControlSet* pcs, Fifo* picture_demux_fifo,
                                            ObjectWrapper* output_recon_wrapper, ObjectWrapper* picture_demux_wrapper) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    SequenceControlSet*      scs      = pcs->scs;
    const bool               is_16bit = scs->is_16bit_pipeline;
    // normalize stats - RC uses these even for non-ref frames
    int num_pixels        = ppcs->aligned_width * ppcs->aligned_height;
    pcs->intra_coded_area = (pcs->slice_type == I_SLICE) ? 0 : 100 * pcs->intra_coded_area / num_pixels;
    pcs->skip_coded_area  = 100 * pcs->skip_coded_area / num_pixels;
    pcs->hp_coded_area    = 100 * pcs->hp_coded_area / num_pixels;
    pcs->avg_cnt_zeromv   = 100 * pcs->avg_cnt_zeromv / num_pixels;
    pcs->warp_usage       = pcs->slice_type == I_SLICE ? 1000
        : pcs->inter_coded_area                        ? (uint16_t)(1000 * pcs->warp_coded_area / pcs->inter_coded_area)
                                                       : 0;

    if (ppcs->ref_pic_wrapper != NULL) {
        // copy stat to ref object (intra_coded_area, Luminance, Scene change detection
        // flags)
        copy_statistics_to_ref_obj_ect(pcs);
    }

    // Pad the reference picture and set ref POC
    {
        if (ppcs->is_ref == true) {
            pad_ref_and_set_flags(pcs, scs);

            // For 8-bit encoding: upscale the padded reference picture to 16-bit so that
            // AVM inter prediction (which works exclusively with uint16_t samples) can
            // access a properly-padded 16-bit reference buffer via reference_picture16b.
            if (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT && ppcs->ref_pic_wrapper != NULL) {
                ReferenceObject*   ref_obj      = (ReferenceObject*)ppcs->ref_pic_wrapper->object_ptr;
                PictureBufferDesc* ref8         = ref_obj->reference_picture;
                PictureBufferDesc* ref16        = ref_obj->reference_picture16b;
                const uint32_t     color_format = ref8->color_format;
                const uint32_t     ss_x         = (color_format == SVT_YUV444 ? 0 : 1);
                const uint32_t     ss_y         = (color_format >= SVT_YUV422 ? 0 : 1);

                // Y — convert full padded region so border samples are valid for sub-pel filter taps
                {
                    const uint32_t brd = ref8->border;
                    uint8_t*       src = ref8->y_buffer - brd - brd * (int)ref8->y_stride;
                    uint16_t*      dst = (uint16_t*)ref16->y_buffer - brd - brd * (int)ref16->y_stride;
                    svt_convert_8bit_to_16bit(
                        src, ref8->y_stride, dst, ref16->y_stride, ref8->width + 2 * brd, ref8->height + 2 * brd);
                }
                // U
                {
                    const uint32_t brd_w = (ref8->border + ss_x) >> ss_x;
                    const uint32_t brd_h = (ref8->border + ss_y) >> ss_y;
                    uint8_t*       src   = ref8->u_buffer - brd_w - brd_h * (int)ref8->u_stride;
                    uint16_t*      dst   = (uint16_t*)ref16->u_buffer - brd_w - brd_h * (int)ref16->u_stride;
                    svt_convert_8bit_to_16bit(src,
                                              ref8->u_stride,
                                              dst,
                                              ref16->u_stride,
                                              (ref8->width >> ss_x) + 2 * brd_w,
                                              (ref8->height >> ss_y) + 2 * brd_h);
                }
                // V
                {
                    const uint32_t brd_w = (ref8->border + ss_x) >> ss_x;
                    const uint32_t brd_h = (ref8->border + ss_y) >> ss_y;
                    uint8_t*       src   = ref8->v_buffer - brd_w - brd_h * (int)ref8->v_stride;
                    uint16_t*      dst   = (uint16_t*)ref16->v_buffer - brd_w - brd_h * (int)ref16->v_stride;
                    svt_convert_8bit_to_16bit(src,
                                              ref8->v_stride,
                                              dst,
                                              ref16->v_stride,
                                              (ref8->width >> ss_x) + 2 * brd_w,
                                              (ref8->height >> ss_y) + 2 * brd_h);
                }
            }

#if DEBUG_REF_UNPACK
            //add a pixel per pixel compare to verify 16b vs 8bit
            {
                static const char* plane_name[3] = {"Y", "U", "V"};
                const uint8_t*     src8[3]       = {ref8->y_buffer, ref8->u_buffer, ref8->v_buffer};
                const uint16_t*    src16[3]      = {
                    (uint16_t*)ref16->y_buffer, (uint16_t*)ref16->u_buffer, (uint16_t*)ref16->v_buffer};
                const uint32_t strd8[3]  = {ref8->y_stride, ref8->u_stride, ref8->v_stride};
                const uint32_t strd16[3] = {ref16->y_stride, ref16->u_stride, ref16->v_stride};
                const uint32_t w[3]      = {ref8->width, ref8->width >> ss_x, ref8->width >> ss_x};
                const uint32_t h[3]      = {ref8->height, ref8->height >> ss_y, ref8->height >> ss_y};

                for (int pl = 0; pl < 3; ++pl) {
                    for (uint32_t row = 0; row < h[pl]; ++row) {
                        for (uint32_t col = 0; col < w[pl]; ++col) {
                            uint8_t  v8  = src8[pl][row * strd8[pl] + col];
                            uint16_t v16 = src16[pl][row * strd16[pl] + col];
                            if ((uint16_t)v8 != v16) {
                                SVT_LOG("[REF16_VERIFY] plane=%s row=%u col=%u  8b=%u  16b=%u\n",
                                        plane_name[pl],
                                        row,
                                        col,
                                        v8,
                                        v16);
                            }
                        }
                    }
                }
            }
#endif
            // 10-bit: AVM inter prediction reads  samples from reference_picture16b
            if (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT && ppcs->ref_pic_wrapper != NULL) {
                ReferenceObject*   ref_obj      = (ReferenceObject*)ppcs->ref_pic_wrapper->object_ptr;
                PictureBufferDesc* ref16        = ref_obj->reference_picture16b;
                PictureBufferDesc* recon16      = ppcs->enc_dec_ptr->recon_pic_16bit;
                const uint32_t     color_format = ref16->color_format;
                const uint32_t     ss_x         = (color_format == SVT_YUV444 ? 0 : 1);
                const uint32_t     ss_y         = (color_format >= SVT_YUV422 ? 0 : 1);
                const uint32_t     w[3]         = {ref16->width, ref16->width >> ss_x, ref16->width >> ss_x};
                const uint32_t     h[3]         = {ref16->height, ref16->height >> ss_y, ref16->height >> ss_y};

                const uint32_t brd      = AOMMIN(recon16->border, ref16->border);
                const uint32_t brd_x[3] = {brd, brd >> ss_x, brd >> ss_x};
                const uint32_t brd_y[3] = {brd, brd >> ss_y, brd >> ss_y};
                for (int pl = 0; pl < 3; ++pl) {
                    const uint32_t cols = w[pl] + 2 * brd_x[pl];
                    const uint32_t rows = h[pl] + 2 * brd_y[pl];
                    assert(cols <= recon16->stride[pl] && cols <= ref16->stride[pl]);
                    const uint16_t* src = (const uint16_t*)recon16->buffer[pl] - brd_x[pl] -
                        (size_t)brd_y[pl] * recon16->stride[pl];
                    uint16_t* dst = (uint16_t*)ref16->buffer[pl] - brd_x[pl] - (size_t)brd_y[pl] * ref16->stride[pl];
                    for (uint32_t r = 0; r < rows; ++r) {
                        svt_memcpy(dst + (size_t)r * ref16->stride[pl],
                                   src + (size_t)r * recon16->stride[pl],
                                   (size_t)cols * sizeof(uint16_t));
                    }
                }
            }
        } else {
            // convert non-reference frame buffer from 16-bit to 8-bit, to export recon and
            // psnr/ssim calculation
            if (is_16bit && scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
                PictureBufferDesc* ref_pic_ptr       = ppcs->enc_dec_ptr->recon_pic;
                PictureBufferDesc* ref_pic_16bit_ptr = ppcs->enc_dec_ptr->recon_pic_16bit;
                // Y
                uint16_t* buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->y_buffer) -
                    (ref_pic_16bit_ptr->border + (ref_pic_16bit_ptr->border * ref_pic_16bit_ptr->y_stride));
                uint8_t* buf_8bit = ref_pic_ptr->y_buffer -
                    (ref_pic_ptr->border + (ref_pic_ptr->border * ref_pic_ptr->y_stride));
                svt_convert_16bit_to_8bit(buf_16bit,
                                          ref_pic_16bit_ptr->y_stride,
                                          buf_8bit,
                                          ref_pic_ptr->y_stride,
                                          ref_pic_16bit_ptr->width + (ref_pic_ptr->border << 1),
                                          ref_pic_16bit_ptr->height + (ref_pic_ptr->border << 1));

                //CB
                buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->u_buffer) -
                    ((ref_pic_16bit_ptr->border >> scs->subsampling_x) +
                     ((ref_pic_16bit_ptr->border >> scs->subsampling_y) * ref_pic_16bit_ptr->u_stride));
                buf_8bit = ref_pic_ptr->u_buffer -
                    ((ref_pic_ptr->border >> scs->subsampling_x) +
                     ((ref_pic_ptr->border >> scs->subsampling_y) * ref_pic_ptr->u_stride));
                svt_convert_16bit_to_8bit(
                    buf_16bit,
                    ref_pic_16bit_ptr->u_stride,
                    buf_8bit,
                    ref_pic_ptr->u_stride,
                    (ref_pic_16bit_ptr->width + (ref_pic_ptr->border << 1)) >> scs->subsampling_x,
                    (ref_pic_16bit_ptr->height + (ref_pic_ptr->border << 1)) >> scs->subsampling_y);

                //CR
                buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->v_buffer) -
                    ((ref_pic_16bit_ptr->border >> scs->subsampling_x) +
                     ((ref_pic_16bit_ptr->border >> scs->subsampling_y) * ref_pic_16bit_ptr->v_stride));
                buf_8bit = ref_pic_ptr->v_buffer -
                    ((ref_pic_ptr->border >> scs->subsampling_x) +
                     ((ref_pic_ptr->border >> scs->subsampling_y) * ref_pic_ptr->v_stride));
                svt_convert_16bit_to_8bit(
                    buf_16bit,
                    ref_pic_16bit_ptr->v_stride,
                    buf_8bit,
                    ref_pic_ptr->v_stride,
                    (ref_pic_16bit_ptr->width + (ref_pic_ptr->border << 1)) >> scs->subsampling_x,
                    (ref_pic_16bit_ptr->height + (ref_pic_ptr->border << 1)) >> scs->subsampling_y);
            }
        }
    }

    // PSNR and SSIM Calculation.
    {
        SvtErrorType return_error = SVT_ErrorNone;
        if (pcs->ppcs->compute_psnr) {
            // Note: if temporal_filtering is used, memory needs to be freed in the last of these calls
            return_error = psnr_calculations(pcs, scs, !pcs->ppcs->compute_ssim);
            if (return_error != SVT_ErrorNone) {
                svt_aom_assert_err(0,
                                   "Couldn't allocate memory for uncompressed 10bit buffers for PSNR "
                                   "calculations");
            }
        }
        if (pcs->ppcs->compute_ssim) {
            return_error = svt_aom_ssim_calculations(pcs, scs, true /* free memory here */);
            if (return_error != SVT_ErrorNone) {
                svt_aom_assert_err(0,
                                   "Couldn't allocate memory for uncompressed 10bit buffers for SSIM "
                                   "calculations");
            }
        }
    }

    {
        if (scs->static_config.recon_enabled) {
            const SvtErrorType status = svt_aom_recon_output(pcs, scs, output_recon_wrapper);
            if (status != SVT_ErrorNone) {
                if (picture_demux_wrapper != NULL) {
                    svt_release_object(picture_demux_wrapper);
                }
                return status;
            }
        }
        if (ppcs->is_ref) {
            // Get Empty PicMgr Results
            ObjectWrapper* picture_demux_results_wrapper_ptr = picture_demux_wrapper;
            if (picture_demux_results_wrapper_ptr == NULL) {
                const SvtErrorType status = svt_get_empty_object(picture_demux_fifo,
                                                                 &picture_demux_results_wrapper_ptr);
                if (status != SVT_ErrorNone) {
                    return status;
                }
            }

            PictureDemuxResults* picture_demux_results_rtr = (PictureDemuxResults*)
                                                                 picture_demux_results_wrapper_ptr->object_ptr;
            picture_demux_results_rtr->ref_pic_wrapper     = ppcs->ref_pic_wrapper;
            picture_demux_results_rtr->scs                 = pcs->scs;
            picture_demux_results_rtr->picture_number      = pcs->picture_number;
            picture_demux_results_rtr->picture_type        = SVT_PIC_REFERENCE;

            // Post Reference Picture
            const SvtErrorType status = svt_post_full_object(picture_demux_results_wrapper_ptr);
            if (status != SVT_ErrorNone) {
                svt_release_object(picture_demux_results_wrapper_ptr);
                return status;
            }
        }
    }
    return SVT_ErrorNone;
}

/******************************************************
 * Rest Kernel
 ******************************************************/
SvtErrorType svt_aom_rest_kernel_iter(void* context) {
    RestContext* context_ptr = (RestContext*)context;

    // Get Cdef Results
    ObjectWrapper*     cdef_results_wrapper = NULL;
    const SvtErrorType status = svt_get_full_object(context_ptr->rest_input_fifo_ptr, &cdef_results_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }
    CdefResults*             cdef_results          = (CdefResults*)cdef_results_wrapper->object_ptr;
    PictureControlSet*       pcs                   = (PictureControlSet*)cdef_results->pcs_wrapper->object_ptr;
    PictureParentControlSet* ppcs                  = pcs->ppcs;
    SequenceControlSet*      scs                   = pcs->scs;
    const int                tile_cols             = ppcs->av1_cm->tiles_info.tile_cols;
    const int                tile_rows             = ppcs->av1_cm->tiles_info.tile_rows;
    ObjectWrapper*           output_recon_wrapper  = NULL;
    ObjectWrapper*           picture_demux_wrapper = NULL;
#if CONFIG_SINGLE_THREAD_KERNEL
    const uint32_t tile_count                           = (uint32_t)(tile_cols * tile_rows);
    ObjectWrapper* reserved_rest_results[MAX_TILE_CNTS] = {NULL};
    const bool     final_segment = pcs->tot_seg_searched_rest + 1 == pcs->rest_segments_total_count;
    if (scs->lp == 1 && final_segment) {
        if (tile_count > MAX_TILE_CNTS) {
            svt_release_object(cdef_results_wrapper);
            return SVT_ErrorBadParameter;
        }

        SvtErrorType reserve_status = SVT_ErrorNone;
        uint32_t     reserved_count = 0;
        for (; reserved_count < tile_count; ++reserved_count) {
            reserve_status = svt_get_empty_object(context_ptr->rest_output_fifo_ptr,
                                                  &reserved_rest_results[reserved_count]);
            if (reserve_status != SVT_ErrorNone) {
                break;
            }
        }
        const bool publish_reconstruction = !ppcs->av2_cm->seq_params.enable_tip;
        if (reserve_status == SVT_ErrorNone && publish_reconstruction && scs->static_config.recon_enabled &&
            !ppcs->is_alt_ref) {
            reserve_status = svt_get_empty_object(scs->enc_ctx->recon_output_fifo_ptr, &output_recon_wrapper);
        }
        if (reserve_status == SVT_ErrorNone && publish_reconstruction && ppcs->is_ref) {
            reserve_status = svt_get_empty_object(context_ptr->picture_demux_fifo_ptr, &picture_demux_wrapper);
        }
        if (reserve_status != SVT_ErrorNone) {
            if (picture_demux_wrapper != NULL) {
                svt_release_object(picture_demux_wrapper);
            }
            if (output_recon_wrapper != NULL) {
                svt_release_object(output_recon_wrapper);
            }
            while (reserved_count > 0) {
                svt_release_object(reserved_rest_results[--reserved_count]);
            }
            return svt_handle_input_backpressure(
                context_ptr->rest_input_fifo_ptr, cdef_results_wrapper, reserve_status);
        }
    }
#endif
    // The per-segment LR search is retired; the whole-frame search (svt_av2_lr_search) runs once
    // after all segments are counted. Per-segment steps here only advance the segment count.

    // All segment-based search is done: update the processed count; when all are done, run the
    // whole-frame search + apply.
    // NOTE: these setup/restore boundary steps mutate the shared recon during search.
    // Safe for now only, because LR runs single-threaded. If per-segment MT is re-added,
    // each thread needs its own recon copy (refer to previous use_boundaries_in_rest_search).
    svt_block_on_mutex(pcs->rest_search_mutex);
    pcs->tot_seg_searched_rest++;
    if (pcs->tot_seg_searched_rest == pcs->rest_segments_total_count) {
        // LR and GDF are separate tools with separate seq-level flags, so gate each on its own
        // flag rather than nesting GDF inside LR's enable_restoration (GDF must still run when
        // LR is disabled but enable_gdf is on).
        bool run_lr  = ppcs->enable_restoration;
        bool run_gdf = ppcs->av2_cm->seq_params.enable_gdf && !pcs->tip_first_skip;
        if (run_lr || run_gdf) {
            // Whole-frame loop-restoration: the search fills av2_cm->rst_info, then the apply consumes it.
            svt_aom_lr_build_shadows(scs, pcs);
            if (run_gdf) {
                svt_av2_gdf_prepare(scs, pcs);
            }
            if (run_lr) {
                svt_av2_lr_search(scs, pcs);

                // Only need recon if REF pic or recon is output, or TIP OUTPUT is enabled, or the GDF search
                // reads it
                if (ppcs->is_ref || scs->static_config.recon_enabled || scs->static_config.stat_report ||
                    allow_tip_direct_output(ppcs->av2_cm) || run_gdf) {
                    svt_av2_lr_frame(scs, pcs);
                }
            } else {
                for (int p = 0; p < MAX_MB_PLANE; p++) {
                    ppcs->av2_cm->rst_info[p].frame_restoration_type = RESTORE_NONE;
                    av2_set_lr_tools(
                        ppcs->av2_cm->seq_params.lr_tools_disable_mask[p > 0 ? 1 : 0], p, &ppcs->av2_cm->features);
                }
            }
            if (run_gdf) {
                svt_av2_gdf_search(scs, pcs);
                // svt_av2_gdf_frame internally skips filtering (but still frees the guided-frame
                // snapshot) when this frame is neither a REF pic nor recon output.
                svt_av2_gdf_frame(scs, pcs);
            } else {
                ppcs->av2_cm->gdf_info.gdf_mode = 0;
            }
            svt_aom_lr_free_shadows(pcs);
        } else {
            for (int p = 0; p < MAX_MB_PLANE; p++) {
                ppcs->av2_cm->rst_info[p].frame_restoration_type = RESTORE_NONE;
                av2_set_lr_tools(
                    ppcs->av2_cm->seq_params.lr_tools_disable_mask[p > 0 ? 1 : 0], p, &ppcs->av2_cm->features);
            }
            ppcs->av2_cm->gdf_info.gdf_mode = 0;
        }

        // TIP-first: the search already ran in MD config
        if (scs->tip_ctrls.output_early_term_margin < 0 && !pcs->tip_first_searched) {
            if (compute_tip_direct_output_mode_RD(ppcs->av2_cm,
                                                  svt_av2_tip_source_pic(pcs),
                                                  &pcs->tip_direct_output_rd,
                                                  0,
                                                  0,
                                                  -1,
                                                  scs->tip_ctrls.output_rank_band_period,
                                                  0,
                                                  0) != 0) {
                SVT_LOG("TIP direct-output evaluation failed; retaining normal coding.\n");
            }
        }
        SVT_DELETE(pcs->scaled_input_pic);

        if (!ppcs->av2_cm->seq_params.enable_tip) {
            const SvtErrorType return_error = svt_av2_publish_reconstruction(
                pcs, context_ptr->picture_demux_fifo_ptr, output_recon_wrapper, picture_demux_wrapper);
            if (return_error != SVT_ErrorNone) {
#if CONFIG_SINGLE_THREAD_KERNEL
                if (scs->lp == 1) {
                    for (uint32_t unwind_index = tile_count; unwind_index > 0; --unwind_index) {
                        svt_release_object(reserved_rest_results[unwind_index - 1]);
                    }
                }
#endif
                svt_release_mutex(pcs->rest_search_mutex);
                svt_release_object(cdef_results_wrapper);
                return return_error;
            }
        }

        for (int tile_row_idx = 0; tile_row_idx < tile_rows; tile_row_idx++) {
            for (int tile_col_idx = 0; tile_col_idx < tile_cols; tile_col_idx++) {
                const int      tile_idx             = tile_row_idx * tile_cols + tile_col_idx;
                ObjectWrapper* rest_results_wrapper = NULL;
#if CONFIG_SINGLE_THREAD_KERNEL
                if (scs->lp == 1) {
                    rest_results_wrapper = reserved_rest_results[tile_idx];
                } else
#endif
                {
                    const SvtErrorType return_error = svt_get_empty_object(context_ptr->rest_output_fifo_ptr,
                                                                           &rest_results_wrapper);
                    if (return_error != SVT_ErrorNone) {
                        svt_release_mutex(pcs->rest_search_mutex);
                        svt_release_object(cdef_results_wrapper);
                        return return_error;
                    }
                }
                RestResults* rest_results = (RestResults*)rest_results_wrapper->object_ptr;
                rest_results->pcs_wrapper = cdef_results->pcs_wrapper;
                rest_results->tile_index  = tile_idx;
                // Post Rest Results
                const SvtErrorType return_error = svt_post_full_object(rest_results_wrapper);
                if (return_error != SVT_ErrorNone) {
#if CONFIG_SINGLE_THREAD_KERNEL
                    if (scs->lp == 1) {
                        for (uint32_t unwind_index = tile_count; unwind_index > (uint32_t)tile_idx; --unwind_index) {
                            svt_release_object(reserved_rest_results[unwind_index - 1]);
                        }
                    } else
#endif
                    {
                        svt_release_object(rest_results_wrapper);
                    }
                    svt_release_mutex(pcs->rest_search_mutex);
                    svt_release_object(cdef_results_wrapper);
                    return return_error;
                }
            }
        }
    }
    svt_release_mutex(pcs->rest_search_mutex);

    // Release input Results
    svt_release_object(cdef_results_wrapper);
    return SVT_ErrorNone;
}

void* svt_aom_rest_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_rest_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
