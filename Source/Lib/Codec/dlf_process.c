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
#include "enc_handle.h"
#include "dlf_process.h"
#include "enc_dec_results.h"
#include "reference_object.h"
#include "deblocking_filter.h"
#include "enc_cdef.h"
#include "definitions.h"
#include "sequence_control_set.h"
#include "pcs.h"
#include "aom_dsp_rtcd.h"
#include "pic_operators.h"

static void dlf_context_dctor(Ptr p) {
    ThreadContext* thread_ctx = (ThreadContext*)p;
    DlfContext*    obj        = (DlfContext*)thread_ctx->priv;
    svt_aom_dlf_xd_free(obj->dlf_xd);
    SVT_FREE_ARRAY(obj);
}

/******************************************************
 * Dlf Context Constructor
 ******************************************************/
SvtErrorType svt_aom_dlf_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index) {
    DlfContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = dlf_context_dctor;

    // Input/Output System Resource Manager FIFOs
    context_ptr->dlf_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->enc_dec_results_resource_ptr, index);
    context_ptr->dlf_output_fifo_ptr = svt_system_resource_get_producer_fifo(enc_handle_ptr->dlf_results_resource_ptr,
                                                                             index);

    // Per-thread DLF block context, allocated once at init.
    context_ptr->dlf_xd = svt_aom_dlf_xd_alloc();
    return SVT_ErrorNone;
}

/******************************************************
 * Dlf Kernel
 ******************************************************/
SvtErrorType svt_aom_dlf_kernel_iter(void* context) {
    // Context & SCS & PCS
    DlfContext*         context_ptr = (DlfContext*)context;
    PictureControlSet*  pcs;
    SequenceControlSet* scs;

    //// Input
    ObjectWrapper* enc_dec_results_wrapper = NULL;
    EncDecResults* enc_dec_results;

    // Get EncDec Results
    const SvtErrorType status = svt_get_full_object(context_ptr->dlf_input_fifo_ptr, &enc_dec_results_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

    enc_dec_results               = (EncDecResults*)enc_dec_results_wrapper->object_ptr;
    pcs                           = (PictureControlSet*)enc_dec_results->pcs_wrapper->object_ptr;
    PictureParentControlSet* ppcs = pcs->ppcs;
    scs                           = pcs->scs;

    const uint32_t cdef_segment_count = scs->cdef_segment_column_count * scs->cdef_segment_row_count;
#if CONFIG_SINGLE_THREAD_KERNEL
    enum { MAX_CDEF_SEGMENTS = 24 };

    ObjectWrapper* reserved_results[MAX_CDEF_SEGMENTS] = {NULL};
    if (scs->lp == 1) {
        if (cdef_segment_count > MAX_CDEF_SEGMENTS) {
            svt_release_object(enc_dec_results_wrapper);
            return SVT_ErrorBadParameter;
        }
        uint32_t reserved_count = 0;
        for (; reserved_count < cdef_segment_count; ++reserved_count) {
            const SvtErrorType reserve_status = svt_get_empty_object(context_ptr->dlf_output_fifo_ptr,
                                                                     &reserved_results[reserved_count]);
            if (reserve_status != SVT_ErrorNone) {
                while (reserved_count > 0) {
                    svt_release_object(reserved_results[--reserved_count]);
                }
                return svt_handle_input_backpressure(
                    context_ptr->dlf_input_fifo_ptr, enc_dec_results_wrapper, reserve_status);
            }
        }
    }
#endif

    bool is_16bit = scs->is_16bit_pipeline;
    if (is_16bit && scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
        svt_aom_convert_pic_8bit_to_16bit(pcs->ppcs->enhanced_pic,
                                          pcs->input_frame16bit,
                                          pcs->ppcs->scs->subsampling_x,
                                          pcs->ppcs->scs->subsampling_y);
        // convert 8-bit recon to 16-bit for it bypass encdec process
        if (pcs->pic_bypass_encdec) {
            PictureBufferDesc* recon_pic;
            PictureBufferDesc* recon_picture_16bit_ptr;
            svt_aom_get_recon_pic(pcs, &recon_pic, 0);
            svt_aom_get_recon_pic(pcs, &recon_picture_16bit_ptr, 1);
            svt_aom_convert_pic_8bit_to_16bit(
                recon_pic, recon_picture_16bit_ptr, pcs->ppcs->scs->subsampling_x, pcs->ppcs->scs->subsampling_y);
        }
    }
    bool dlf_enable_flag = (bool)pcs->ppcs->dlf_ctrls.enabled;

    // AV2 deblocking: RD-search the frame params into cm->lf, then apply (DLF -> CDEF).
    if (dlf_enable_flag) {
        // Build the per-picture 16-bit DLF shadows once here (single-threaded), used by the
        // search + apply below, then released.
        svt_aom_dlf_build_shadows(scs, pcs);
        svt_av2_dlf_search(pcs, context_ptr->dlf_xd);
        svt_av2_dlf_frame(scs, pcs, context_ptr->dlf_xd);
        svt_aom_dlf_free_shadows(pcs);
    } else {
        // The frame header still serializes cm->lf, so discard state from a recycled PCS.
        svt_memset(&ppcs->av2_cm->lf, 0, sizeof(ppcs->av2_cm->lf));
    }

    //pre-cdef prep
    {
        PictureBufferDesc* recon_pic;
        svt_aom_get_recon_pic(pcs, &recon_pic, is_16bit);

        Av1Common* cm = pcs->ppcs->av1_cm;
        // GDF has its own seq-level flag and can run even when LR's enable_restoration is off for
        // this frame (see rest_process.c) - it still needs this same stripe-boundary context, so
        // the save must fire for either tool, not just LR.
        if (ppcs->enable_restoration || pcs->ppcs->gdf_ctrls.enabled) {
            svt_aom_link_eb_to_aom_buffer_desc(
                recon_pic, cm->frame_to_show, scs->max_input_pad_right, scs->max_input_pad_bottom, is_16bit);
            svt_av2_loop_restoration_save_boundary_lines(cm->frame_to_show, cm, 0);
        }

        if (scs->seq_header.cdef_level && pcs->ppcs->cdef_level) {
            pcs->cdef_input_recon[0] = recon_pic->y_buffer;
            pcs->cdef_input_recon[1] = recon_pic->u_buffer;
            pcs->cdef_input_recon[2] = recon_pic->v_buffer;

            PictureBufferDesc* input_pic = is_16bit ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
            pcs->cdef_input_source[0]    = input_pic->y_buffer;
            pcs->cdef_input_source[1]    = input_pic->u_buffer;
            pcs->cdef_input_source[2]    = input_pic->v_buffer;

            // Build the per-picture 16-bit CDEF shadows once here (single-threaded), before the
            // CDEF search segments are dispatched; freed once the last CDEF segment finishes.
            svt_aom_cdef_build_shadows(scs, pcs);
        }
    }

    pcs->cdef_segments_column_count = scs->cdef_segment_column_count;
    pcs->cdef_segments_row_count    = scs->cdef_segment_row_count;
    pcs->cdef_segments_total_count  = (uint16_t)cdef_segment_count;
    pcs->tot_seg_searched_cdef      = 0;

    for (uint32_t segment_index = 0; segment_index < pcs->cdef_segments_total_count; ++segment_index) {
        // Get Empty DLF Results to Cdef
        ObjectWrapper* dlf_results_wrapper = NULL;
#if CONFIG_SINGLE_THREAD_KERNEL
        if (scs->lp == 1) {
            dlf_results_wrapper = reserved_results[segment_index];
        } else
#endif
        {
            const SvtErrorType return_error = svt_get_empty_object(context_ptr->dlf_output_fifo_ptr,
                                                                   &dlf_results_wrapper);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(enc_dec_results_wrapper);
                return return_error;
            }
        }
        struct DlfResults* dlf_results = (struct DlfResults*)dlf_results_wrapper->object_ptr;
        dlf_results->pcs_wrapper       = enc_dec_results->pcs_wrapper;
        dlf_results->segment_index     = segment_index;
        // Post DLF Results
        const SvtErrorType return_error = svt_post_full_object(dlf_results_wrapper);
        if (return_error != SVT_ErrorNone) {
#if CONFIG_SINGLE_THREAD_KERNEL
            if (scs->lp == 1) {
                for (uint32_t unwind_index = cdef_segment_count; unwind_index > segment_index; --unwind_index) {
                    svt_release_object(reserved_results[unwind_index - 1]);
                }
            } else
#endif
            {
                svt_release_object(dlf_results_wrapper);
            }
            svt_release_object(enc_dec_results_wrapper);
            return return_error;
        }
    }

    // Release EncDec Results
    svt_release_object(enc_dec_results_wrapper);
    return SVT_ErrorNone;
}

void* svt_aom_dlf_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_dlf_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
