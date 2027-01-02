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

#include "enc_handle.h"
#include "packetization_process.h"
#include "packetization_multiview.h"
#include "ec_results.h"
#include "sequence_control_set.h"
#include "pcs.h"
#include "entropy_coding.h"
#include "rc_tasks.h"
#include "svt_time.h"
#include "md_process.h"
#include "pic_demux_results.h"
#include "svt_log.h"
#include "svt_av2_error_codes.h"
#include "pd_results.h"
#include "rc_process.h"
#include "enc_mode_config.h"
#include "avm_bitstream.h"

/**************************************
 * Context
 **************************************/
typedef struct PacketizationContext {
    Dctor dctor;
    Fifo* entropy_coding_input_fifo_ptr;
    Fifo* rate_control_tasks_output_fifo_ptr;
    Fifo* picture_demux_fifo_ptr; // to picture manager process
#if DETAILED_FRAME_OUTPUT
    uint64_t dpb_disp_order[8], dpb_dec_order[8];
#endif
    uint64_t tot_shown_frames;
    uint64_t disp_order_continuity_count;
} PacketizationContext;

void         free_temporal_filtering_buffer(PictureControlSet* pcs);
void         svt_aom_init_resize_picture(SequenceControlSet* scs, PictureParentControlSet* pcs);
void         pad_ref_and_set_flags(PictureControlSet* pcs, SequenceControlSet* scs);
void         svt_aom_update_rc_counts(PictureParentControlSet* ppcs);
SvtErrorType svt_aom_ssim_calculations(PictureControlSet* pcs, SequenceControlSet* scs, bool free_memory);

// svt_aom_write_metadata_av1() writes AV1 metadata OBUs, which are not valid in an AV2 stream (AV2 has
// OBU_METADATA_SHORT / OBU_METADATA_GROUP with a different OBU header). Drop the metadata attached to the input
// pictures until the AV2 metadata OBUs are implemented.
static SvtErrorType drop_metadata(SvtMetadataArrayT* metadata, const SvtAv2MetadataType type) {
    static bool warned = false;
    if (!metadata || !metadata->metadata_array) {
        return SVT_ErrorBadParameter;
    }
    for (size_t i = 0; i < metadata->sz && !warned; i++) {
        if (metadata->metadata_array[i] && metadata->metadata_array[i]->type == type) {
            SVT_WARN("Metadata OBUs are not supported yet in SVT-AV2, the attached metadata is dropped\n");
            warned = true;
        }
    }
    return SVT_ErrorNone;
}

static void packetization_context_dctor(Ptr p) {
    ThreadContext*        thread_ctx = (ThreadContext*)p;
    PacketizationContext* obj        = (PacketizationContext*)thread_ctx->priv;
    SVT_FREE_ARRAY(obj);
}

SvtErrorType svt_aom_packetization_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                int rate_control_index, int demux_index) {
    PacketizationContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = packetization_context_dctor;

    context_ptr->dctor                         = packetization_context_dctor;
    context_ptr->entropy_coding_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->entropy_coding_results_resource_ptr, 0);
    context_ptr->rate_control_tasks_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->rate_control_tasks_resource_ptr, rate_control_index);
    context_ptr->picture_demux_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_demux_results_resource_ptr, demux_index);
    context_ptr->tot_shown_frames            = 0;
    context_ptr->disp_order_continuity_count = 0;

    return SVT_ErrorNone;
}

static SvtErrorType preserve_packetization_input_on_backpressure(PacketizationContext* context_ptr,
                                                                 ObjectWrapper*        input_wrapper_ptr,
                                                                 SvtErrorType          output_status) {
    return svt_handle_input_backpressure(context_ptr->entropy_coding_input_fifo_ptr, input_wrapper_ptr, output_status);
}

static inline int get_reorder_queue_pos(const EncodeContext* enc_ctx, int delta) {
    return (enc_ctx->packetization_reorder_queue_head_index + delta) % enc_ctx->packetization_reorder_queue_size;
}

static inline PacketizationReorderEntry* get_reorder_queue_entry(const EncodeContext* enc_ctx, int delta) {
    int pos = get_reorder_queue_pos(enc_ctx, delta);
    return enc_ctx->packetization_reorder_queue[pos];
}

static bool should_emit_eos(const EncodeContext* enc_ctx, uint64_t shown_frames) {
    return enc_ctx->terminating_sequence_flag_received && shown_frames == enc_ctx->terminating_picture_number + 1;
}

#if CONFIG_SINGLE_THREAD_KERNEL
static bool will_emit_eos_after_input(const PacketizationContext* context_ptr, const PictureControlSet* pcs) {
    const EncodeContext* enc_ctx = pcs->scs->enc_ctx;
    if (!context_ptr->entropy_coding_input_fifo_ptr->queue_ptr->single_thread_mode ||
        !enc_ctx->terminating_sequence_flag_received) {
        return false;
    }

    const uint32_t input_pos            = pcs->ppcs->decode_order % enc_ctx->packetization_reorder_queue_size;
    uint64_t       shown_frames         = enc_ctx->total_number_of_shown_frames;
    uint32_t       pending_shown_frames = 0;
    bool           eos                  = false;

    for (uint32_t delta = 0; delta < enc_ctx->packetization_reorder_queue_size; ++delta) {
        const uint32_t                   pos      = get_reorder_queue_pos(enc_ctx, delta);
        const PacketizationReorderEntry* entry    = enc_ctx->packetization_reorder_queue[pos];
        const bool                       is_input = pos == input_pos;
        if (!is_input && !entry->output_stream_wrapper_ptr) {
            break;
        }

        const bool show_frame        = is_input ? pcs->ppcs->frm_hdr.show_frame : entry->show_frame;
        const bool has_show_existing = is_input ? pcs->ppcs->has_show_existing : entry->has_show_existing;
        pending_shown_frames += show_frame + has_show_existing;

        bool completes_tu = show_frame;
        if (!is_input) {
            const SvtBufferHeaderType* output = (const SvtBufferHeaderType*)
                                                    entry->output_stream_wrapper_ptr->object_ptr;
            completes_tu |= !!(output->flags & SVT_BUFFERFLAG_EOS);
        }
        if (completes_tu || delta + 1 == enc_ctx->packetization_reorder_queue_size) {
            shown_frames += pending_shown_frames;
            pending_shown_frames = 0;
            eos                  = should_emit_eos(enc_ctx, shown_frames);
        }
    }
    return eos;
}
#endif

#if USE_IMPLICIT_OUTPUT
#define TD_SIZE 2
#endif
static uint32_t count_frames_in_next_tu(const EncodeContext* enc_ctx, uint32_t* data_size) {
    uint32_t i = 0;
    *data_size = 0;
    do {
        const PacketizationReorderEntry* queue_entry_ptr = get_reorder_queue_entry(enc_ctx, i);
        const ObjectWrapper*             wrapper         = queue_entry_ptr->output_stream_wrapper_ptr;
        // not a completed td
        if (!wrapper) {
            return 0;
        }

        const SvtBufferHeaderType* output_stream_ptr = (SvtBufferHeaderType*)wrapper->object_ptr;
#if USE_IMPLICIT_OUTPUT
        // Add a temporal delimiter to every frame
        *data_size += output_stream_ptr->n_filled_len + TD_SIZE;
#else
        *data_size += output_stream_ptr->n_filled_len;
#endif

        i++;
        //we have a td when we got a displable frame
        if (queue_entry_ptr->show_frame) {
            break;
        }
        if (output_stream_ptr->flags & SVT_BUFFERFLAG_EOS) {
            break;
        }

    } while (i < enc_ctx->packetization_reorder_queue_size);
    return i;
}

static int pts_descend(const void* pa, const void* pb) {
    ObjectWrapper*       a  = *(ObjectWrapper**)pa;
    ObjectWrapper*       b  = *(ObjectWrapper**)pb;
    SvtBufferHeaderType* ba = (SvtBufferHeaderType*)(a->object_ptr);
    SvtBufferHeaderType* bb = (SvtBufferHeaderType*)(b->object_ptr);
    return (int)(bb->pts - ba->pts);
}

static void push_undisplayed_frame(EncodeContext* enc_ctx, ObjectWrapper* wrapper) {
    if (enc_ctx->picture_decision_undisplayed_queue_count >= UNDISP_QUEUE_SIZE) {
        SVT_ERROR("bug, too many frames in undisplayed queue");
        // drop it as the alt ref path does, rather than leak the buffer. leaking drains the output
        // pool and stalls packetization for good, which hides the bug being reported here
        SVT_FREE(((SvtBufferHeaderType*)wrapper->object_ptr)->p_buffer);
        svt_release_object(wrapper);
        return;
    }
    uint32_t count                                       = enc_ctx->picture_decision_undisplayed_queue_count;
    enc_ctx->picture_decision_undisplayed_queue[count++] = wrapper;
    enc_ctx->picture_decision_undisplayed_queue_count    = count;
}

static ObjectWrapper* pop_undisplayed_frame(EncodeContext* enc_ctx) {
    uint32_t count = enc_ctx->picture_decision_undisplayed_queue_count;
    if (!count) {
        SVT_ERROR("bug, no frame in undisplayed queue");
        return NULL;
    }
    count--;
    ObjectWrapper* ret                                = enc_ctx->picture_decision_undisplayed_queue[count];
    enc_ctx->picture_decision_undisplayed_queue_count = count;
    return ret;
}

static void sort_undisplayed_frame(EncodeContext* enc_ctx) {
    qsort(&enc_ctx->picture_decision_undisplayed_queue[0],
          enc_ctx->picture_decision_undisplayed_queue_count,
          sizeof(ObjectWrapper*),
          pts_descend);
}

#if DETAILED_FRAME_OUTPUT
static void print_detailed_frame_info(PacketizationContext*            context_ptr,
                                      const PacketizationReorderEntry* queue_entry_ptr) {
    int32_t i;
    uint8_t showTab[] = {'H', 'V'};

    //Countinuity count check of visible frames
    if (queue_entry_ptr->show_frame) {
        if (context_ptr->disp_order_continuity_count == queue_entry_ptr->poc) {
            context_ptr->disp_order_continuity_count++;
        } else {
            SVT_ERROR("disp_order_continuity_count Error1 POC:%i\n", (int32_t)queue_entry_ptr->poc);
            exit(0);
        }
    }

    if (queue_entry_ptr->has_show_existing) {
        if (context_ptr->disp_order_continuity_count ==
            context_ptr->dpb_disp_order[queue_entry_ptr->show_existing_frame]) {
            context_ptr->disp_order_continuity_count++;
        } else {
            SVT_ERROR("disp_order_continuity_count Error2 POC:%i\n", (int32_t)queue_entry_ptr->poc);
            exit(0);
        }
    }

    //update total number of shown frames
    if (queue_entry_ptr->show_frame) {
        context_ptr->tot_shown_frames++;
    }
    if (queue_entry_ptr->has_show_existing) {
        context_ptr->tot_shown_frames++;
    }

    //implement the GOP here - Serial dec order
    if (queue_entry_ptr->frame_type == KEY_FRAME) {
        //reset the DPB on a Key frame
        for (i = 0; i < 8; i++) {
            context_ptr->dpb_dec_order[i]  = queue_entry_ptr->picture_number;
            context_ptr->dpb_disp_order[i] = queue_entry_ptr->poc;
        }
        SVT_LOG("%i  %i  %c ****KEY***** %i frames\n",
                (int32_t)queue_entry_ptr->picture_number,
                (int32_t)queue_entry_ptr->poc,
                showTab[queue_entry_ptr->show_frame],
                (int32_t)context_ptr->tot_shown_frames);
    } else {
        // ref_dpb_index slots (priority order): 0=LAST, 1=BWD, 2=LAST2, 3=ALT2, 4=LAST3, 5=ALT, 6=GOLD
        int32_t LASTrefIdx = queue_entry_ptr->av1_ref_signal.ref_dpb_index[0];
        int32_t BWDrefIdx  = queue_entry_ptr->av1_ref_signal.ref_dpb_index[1];

        if (queue_entry_ptr->frame_type == INTER_FRAME) {
            if (queue_entry_ptr->has_show_existing) {
                SVT_LOG("%i (%i  %i)    %i  (%i  %i)   %c  showEx: %i   %i frames\n",
                        (int32_t)queue_entry_ptr->picture_number,
                        (int32_t)context_ptr->dpb_dec_order[LASTrefIdx],
                        (int32_t)context_ptr->dpb_dec_order[BWDrefIdx],
                        (int32_t)queue_entry_ptr->poc,
                        (int32_t)context_ptr->dpb_disp_order[LASTrefIdx],
                        (int32_t)context_ptr->dpb_disp_order[BWDrefIdx],
                        showTab[queue_entry_ptr->show_frame],
                        (int32_t)context_ptr->dpb_disp_order[queue_entry_ptr->show_existing_frame],
                        (int32_t)context_ptr->tot_shown_frames);
            } else {
                SVT_LOG("%i (%i  %i)    %i  (%i  %i)   %c  %i frames\n",
                        (int32_t)queue_entry_ptr->picture_number,
                        (int32_t)context_ptr->dpb_dec_order[LASTrefIdx],
                        (int32_t)context_ptr->dpb_dec_order[BWDrefIdx],
                        (int32_t)queue_entry_ptr->poc,
                        (int32_t)context_ptr->dpb_disp_order[LASTrefIdx],
                        (int32_t)context_ptr->dpb_disp_order[BWDrefIdx],
                        showTab[queue_entry_ptr->show_frame],
                        (int32_t)context_ptr->tot_shown_frames);
            }

            if (queue_entry_ptr->ref_poc_list0 != context_ptr->dpb_disp_order[LASTrefIdx]) {
                SVT_LOG("L0 MISMATCH POC:%i\n", (int32_t)queue_entry_ptr->poc);
                exit(0);
            }

            for (int rr = 0; rr < 7; rr++) {
                uint8_t dpb_spot = queue_entry_ptr->av1_ref_signal.ref_dpb_index[rr];

                if (queue_entry_ptr->ref_poc_array[rr] != context_ptr->dpb_disp_order[dpb_spot]) {
                    SVT_LOG("REF_POC MISMATCH POC:%i  ref:%i\n", (int32_t)queue_entry_ptr->poc, rr);
                }
            }
        } else {
            if (queue_entry_ptr->has_show_existing) {
                SVT_LOG("%i  %i  %c   showEx: %i ----INTRA---- %i frames \n",
                        (int32_t)queue_entry_ptr->picture_number,
                        (int32_t)queue_entry_ptr->poc,
                        showTab[queue_entry_ptr->show_frame],
                        (int32_t)context_ptr->dpb_disp_order[queue_entry_ptr->show_existing_frame],
                        (int32_t)context_ptr->tot_shown_frames);
            } else {
                SVT_LOG("%i  %i  %c   ----INTRA---- %i frames\n",
                        (int32_t)queue_entry_ptr->picture_number,
                        (int32_t)queue_entry_ptr->poc,
                        (int32_t)showTab[queue_entry_ptr->show_frame],
                        (int32_t)context_ptr->tot_shown_frames);
            }
        }

        //Update the DPB
        for (i = 0; i < 8; i++) {
            if ((queue_entry_ptr->av1_ref_signal.refresh_frame_mask >> i) & 1) {
                context_ptr->dpb_dec_order[i]  = queue_entry_ptr->picture_number;
                context_ptr->dpb_disp_order[i] = queue_entry_ptr->poc;
            }
        }
    }
}
#endif

static void collect_frames_info(PacketizationContext* context_ptr, const EncodeContext* enc_ctx, int frames) {
    for (int i = 0; i < frames; i++) {
        PacketizationReorderEntry* queue_entry_ptr   = get_reorder_queue_entry(enc_ctx, i);
        SvtBufferHeaderType*       output_stream_ptr = (SvtBufferHeaderType*)
                                                     queue_entry_ptr->output_stream_wrapper_ptr->object_ptr;
#if DETAILED_FRAME_OUTPUT
        print_detailed_frame_info(context_ptr, queue_entry_ptr);
#else
        (void)context_ptr;

#endif
        // Calculate frame latency in milliseconds
        uint64_t finish_time_seconds   = 0;
        uint64_t finish_time_u_seconds = 0;
        svt_av2_get_time(&finish_time_seconds, &finish_time_u_seconds);

        output_stream_ptr->n_tick_count = (uint32_t)svt_av2_compute_overall_elapsed_time_ms(
            queue_entry_ptr->start_time_seconds,
            queue_entry_ptr->start_time_u_seconds,
            finish_time_seconds,
            finish_time_u_seconds);
        output_stream_ptr->p_app_private = (SvtBufferHeaderType*)NULL;
        if (queue_entry_ptr->is_alt_ref) {
            output_stream_ptr->flags |= (uint32_t)SVT_BUFFERFLAG_IS_ALT_REF;
        }
    }
}

#if !USE_IMPLICIT_OUTPUT
#define TD_SIZE 2
#endif

// a tu start with a td, + 0 more not displable frame, + 1 display frame
static SvtErrorType encode_tu(EncodeContext* enc_ctx, int frames, uint32_t total_bytes,
                              SvtBufferHeaderType* output_stream_ptr) {
#if !USE_IMPLICIT_OUTPUT
    total_bytes += TD_SIZE;
#endif
    if (total_bytes > output_stream_ptr->n_alloc_len) {
        uint8_t* pbuff;
        SVT_MALLOC(pbuff, total_bytes);
        if (!pbuff) {
            SVT_ERROR("failed to allocate more memory in encode_tu");
            return SVT_ErrorInsufficientResources;
        }
        svt_memcpy(pbuff,
                   output_stream_ptr->p_buffer,
                   output_stream_ptr->n_alloc_len > total_bytes ? total_bytes : output_stream_ptr->n_alloc_len);
        SVT_FREE(output_stream_ptr->p_buffer);
        output_stream_ptr->p_buffer    = pbuff;
        output_stream_ptr->n_alloc_len = total_bytes;
    }
    uint8_t* dst = output_stream_ptr->p_buffer + total_bytes;
    // we use last frame's output_stream_ptr to hold entire tu, so we need copy backward.
    for (int i = frames - 1; i >= 0; i--) {
        PacketizationReorderEntry* queue_entry_ptr = get_reorder_queue_entry(enc_ctx, i);
        ObjectWrapper*             wrapper         = queue_entry_ptr->output_stream_wrapper_ptr;
        SvtBufferHeaderType*       src_stream_ptr  = (SvtBufferHeaderType*)wrapper->object_ptr;
        uint32_t                   size            = src_stream_ptr->n_filled_len;
        dst -= size;
        memmove(dst, src_stream_ptr->p_buffer, size);

#if USE_IMPLICIT_OUTPUT
        // Give each frame a temporal delimiter
        dst -= TD_SIZE;
        svt_avm_encode_td(dst);
#endif

        // 1. The last frame is a displayable frame, others are undisplayed.
        // 2. We do not push alt ref frame since the overlay frame will carry the pts.
        // 3. Release alt ref stream buffer here for it will not be sent out
        if (i != frames - 1 && !queue_entry_ptr->is_alt_ref) {
            push_undisplayed_frame(enc_ctx, wrapper);
        } else if (queue_entry_ptr->is_alt_ref) {
            SVT_FREE(src_stream_ptr->p_buffer);
            svt_release_object(wrapper);
        }
    }
    if (frames > 1) {
        sort_undisplayed_frame(enc_ctx);
    }
#if !USE_IMPLICIT_OUTPUT
    dst -= TD_SIZE;
    svt_avm_encode_td(dst);
#endif
    output_stream_ptr->n_filled_len = total_bytes;
    output_stream_ptr->flags |= SVT_BUFFERFLAG_HAS_TD;
    return SVT_ErrorNone;
}

/* Multi-view (num_views > 1): count_frames_in_next_tu(), encode_tu() and will_emit_eos_after_input() for a stream of
 * several views, made with the packet functions of packetization_multiview.h */

// The reorder queue of the encoder, as the multi-view packet functions read it
static MultiviewPacketQueue multiview_packet_queue(const EncodeContext* enc_ctx) {
    const MultiviewPacketQueue queue = {enc_ctx->packetization_reorder_queue,
                                        enc_ctx->packetization_reorder_queue_size,
                                        enc_ctx->packetization_reorder_queue_head_index};
    return queue;
}

#if CONFIG_SINGLE_THREAD_KERNEL
static bool multiview_will_emit_eos_after_input(const PacketizationContext* context_ptr, const PictureControlSet* pcs) {
    const EncodeContext* enc_ctx = pcs->scs->enc_ctx;
    if (!context_ptr->entropy_coding_input_fifo_ptr->queue_ptr->single_thread_mode ||
        !enc_ctx->terminating_sequence_flag_received) {
        return false;
    }
    const MultiviewPacketQueue queue = multiview_packet_queue(enc_ctx);
    return svt_multiview_eos_after_input(&queue,
                                         pcs->ppcs->decode_order % enc_ctx->packetization_reorder_queue_size,
                                         pcs->ppcs->view_id,
                                         pcs->ppcs->frm_hdr.show_frame,
                                         pcs->ppcs->has_show_existing,
                                         pcs->scs->multiview.num_views,
                                         enc_ctx->total_number_of_shown_frames,
                                         enc_ctx->terminating_picture_number + 1);
}
#endif

static uint32_t multiview_count_frames_in_next_tu(const EncodeContext* enc_ctx, uint8_t num_views,
                                                  uint32_t* data_size) {
    const MultiviewPacketQueue queue = multiview_packet_queue(enc_ctx);
    return svt_multiview_packet_frames(&queue, num_views, data_size);
}

// Each time instant of the packet gets its packet information and is a tu: a td followed by the frames of all the
// views. Only the output buffers of view 0 of the hidden time instants are kept.
static SvtErrorType multiview_encode_tu(EncodeContext* enc_ctx, int frames, uint32_t total_bytes,
                                        SvtBufferHeaderType* output_stream_ptr) {
    const MultiviewPacketQueue queue = multiview_packet_queue(enc_ctx);
    svt_multiview_merge_packet_info(&queue, (uint32_t)frames);
    if (total_bytes > output_stream_ptr->n_alloc_len) {
        uint8_t* pbuff;
        SVT_MALLOC(pbuff, total_bytes);
        if (!pbuff) {
            SVT_ERROR("failed to allocate more memory in multiview_encode_tu");
            return SVT_ErrorInsufficientResources;
        }
        svt_memcpy(pbuff,
                   output_stream_ptr->p_buffer,
                   output_stream_ptr->n_alloc_len > total_bytes ? total_bytes : output_stream_ptr->n_alloc_len);
        SVT_FREE(output_stream_ptr->p_buffer);
        output_stream_ptr->p_buffer    = pbuff;
        output_stream_ptr->n_alloc_len = total_bytes;
    }
    // we use last frame's output_stream_ptr to hold entire packet, so we need copy backward.
    uint8_t* dst = svt_multiview_write_packet(&queue, (uint32_t)frames, output_stream_ptr->p_buffer + total_bytes);
    assert(dst == output_stream_ptr->p_buffer);
    (void)dst;
    for (int i = frames - 1; i >= 0; i--) {
        const MultiviewPacketBuffer buffer  = svt_multiview_packet_buffer(&queue, (uint32_t)frames, (uint32_t)i);
        ObjectWrapper*              wrapper = get_reorder_queue_entry(enc_ctx, i)->output_stream_wrapper_ptr;
        if (buffer == MULTIVIEW_PACKET_BUFFER_KEPT) {
            push_undisplayed_frame(enc_ctx, wrapper);
        } else if (buffer == MULTIVIEW_PACKET_BUFFER_RELEASED) {
            SVT_FREE(((SvtBufferHeaderType*)wrapper->object_ptr)->p_buffer);
            svt_release_object(wrapper);
        }
    }
    if (frames > 1) {
        sort_undisplayed_frame(enc_ctx);
    }
    output_stream_ptr->n_filled_len = total_bytes;
    output_stream_ptr->flags |= SVT_BUFFERFLAG_HAS_TD;
    return SVT_ErrorNone;
}

static SvtErrorType copy_data_from_bitstream(EncodeContext* enc_ctx, Bitstream* bitstream_ptr,
                                             SvtBufferHeaderType* output_stream_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;
    int          size         = svt_aom_bitstream_get_bytes_count(bitstream_ptr);

    CHECK_REPORT_ERROR((size + output_stream_ptr->n_filled_len < output_stream_ptr->n_alloc_len),
                       enc_ctx->app_callback_ptr,
                       SVT_ENC_EC_ERROR2);

    void* dest = output_stream_ptr->p_buffer + output_stream_ptr->n_filled_len;
    svt_aom_bitstream_copy(bitstream_ptr, dest, size);
    output_stream_ptr->n_filled_len += size;

    return return_error;
}

#if !USE_IMPLICIT_OUTPUT
static void encode_show_existing(EncodeContext* enc_ctx, PacketizationReorderEntry* queue_entry_ptr,
                                 SvtBufferHeaderType* output_stream_ptr) {
    uint8_t* dst = output_stream_ptr->p_buffer;

    svt_avm_encode_td(dst);
    output_stream_ptr->n_filled_len = TD_SIZE;

    copy_data_from_bitstream(enc_ctx, queue_entry_ptr->bitstream_ptr, output_stream_ptr);

    output_stream_ptr->flags |= (SVT_BUFFERFLAG_SHOW_EXT | SVT_BUFFERFLAG_HAS_TD);
}
#endif

static void release_frames(EncodeContext* enc_ctx, int frames) {
    for (int i = 0; i < frames; i++) {
        PacketizationReorderEntry* queue_entry_ptr = get_reorder_queue_entry(enc_ctx, i);
        // Reset the Reorder Queue Entry
        queue_entry_ptr->picture_number += enc_ctx->packetization_reorder_queue_size;
        queue_entry_ptr->output_stream_wrapper_ptr = (ObjectWrapper*)NULL;
        // return the ppcs now the slot is free, instead of when rate control consumed the feedback
        if (queue_entry_ptr->ppcs_wrapper) {
            svt_release_object(queue_entry_ptr->ppcs_wrapper);
            queue_entry_ptr->ppcs_wrapper = NULL;
        }
    }
    enc_ctx->packetization_reorder_queue_head_index = get_reorder_queue_pos(enc_ctx, frames);
}

// Release the pd_dpb and ref_pic_list at the end of the sequence
void release_references_eos(SequenceControlSet* scs) {
    EncodeContext* enc_ctx = scs->enc_ctx;
    // At the end of the sequence release all the refs (needed for MacOS CI tests), in every entry of pd_dpb (the
    // multi-view DPB has more than SV1_REF_FRAMES slots)
    svt_block_on_mutex(enc_ctx->pd_dpb_mutex);
    for (uint8_t i = 0; i < REF_FRAMES; i++) {
        // Get the current entry at that spot in the DPB
        PaReferenceEntry* input_entry = enc_ctx->pd_dpb[i];

        // If DPB entry is occupied, release the current entry
        if (input_entry->is_valid) {
            // Release the entry at that DPB spot
            // Release the nominal live_count value
            svt_release_object(input_entry->input_object_ptr);

            if (input_entry->y8b_wrapper) {
                //y8b needs to get decremented at the same time of pa ref
                svt_release_object(input_entry->y8b_wrapper);
            }

            input_entry->input_object_ptr = (ObjectWrapper*)NULL;
            input_entry->is_valid         = false;
        }
    }
    svt_release_mutex(enc_ctx->pd_dpb_mutex);

    svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
    ReferenceQueueEntry* ref_entry = NULL;
    for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
        ref_entry = enc_ctx->ref_pic_list[i];
        if (ref_entry->is_valid && ref_entry->reference_object_ptr) {
            // Remove the entry & release the reference if there are no remaining references
            // Release the nominal live_count value
            svt_release_object(ref_entry->reference_object_ptr);
            ref_entry->reference_object_ptr  = (ObjectWrapper*)NULL;
            ref_entry->reference_available   = false;
            ref_entry->is_ref                = false;
            ref_entry->is_valid              = false;
            ref_entry->frame_context_updated = false;
            ref_entry->feedback_arrived      = false;
            if (scs->ref_buffer_available_semaphore) {
                svt_post_semaphore(scs->ref_buffer_available_semaphore);
            }
        } else if (ref_entry->is_valid) {
            // The picture manager has not received this reference yet: no later picture uses it, so its last use is
            // its own picture, and the release loop of the picture manager frees it as soon as it arrives
            ref_entry->dec_order_of_last_ref = ref_entry->decode_order;
        }
    }
    svt_release_mutex(enc_ctx->ref_pic_list_mutex);
}

inline static void clear_eos_flag(SvtBufferHeaderType* output_stream_ptr) {
    output_stream_ptr->flags &= ~SVT_BUFFERFLAG_EOS;
}

inline static void set_eos_flag(SvtBufferHeaderType* output_stream_ptr) {
    output_stream_ptr->flags |= SVT_BUFFERFLAG_EOS;
}

/* Wrapper function to capture the return of SVT_MALLOC */
static inline SvtErrorType malloc_p_buffer(SvtBufferHeaderType* output_stream_ptr) {
    SVT_MALLOC(output_stream_ptr->p_buffer, output_stream_ptr->n_alloc_len);
    return SVT_ErrorNone;
}

void update_firstpass_stats(PictureParentControlSet* pcs, const int frame_number, const double ts_duration,
                            StatStruct* stat_struct);
void svt_av2_end_first_pass(PictureParentControlSet* pcs);

SvtErrorType svt_aom_packetization_kernel_iter(void* context) {
    // Context
    PacketizationContext* context_ptr = (PacketizationContext*)context;

    // Input
    ObjectWrapper* entropy_coding_results_wrapper_ptr;

    // Output
    ObjectWrapper* rate_control_tasks_wrapper_ptr      = NULL;
    ObjectWrapper* picture_manager_results_wrapper_ptr = NULL;
    ObjectWrapper* output_stream_wrapper_ptr           = NULL;
    ObjectWrapper* eos_output_stream_wrapper_ptr       = NULL;

    // Get EntropyCoding Results
    const SvtErrorType status = svt_get_full_object(context_ptr->entropy_coding_input_fifo_ptr,
                                                    &entropy_coding_results_wrapper_ptr);
    if (status == SVT_NoErrorFifoShutdown) {
        return status;
    }

    EntropyCodingResults*    entropy_coding_results_ptr = (EntropyCodingResults*)
                                                              entropy_coding_results_wrapper_ptr->object_ptr;
    PictureControlSet*       pcs           = (PictureControlSet*)entropy_coding_results_ptr->pcs_wrapper->object_ptr;
    SequenceControlSet*      scs           = pcs->scs;
    EncodeContext*           enc_ctx       = scs->enc_ctx;
    FrameHeader*             frm_hdr       = &pcs->ppcs->frm_hdr;
    PictureParentControlSet* ppcs          = (PictureParentControlSet*)pcs->ppcs;
    AV2_COMMON*              av2cm         = ppcs->av2_cm;
    // TIP-first: the picture manager waits for every picture, also non-reference ones (see svt_av2_tip_first_publish)
    const bool send_picture_manager_result = scs->enable_dec_order ||
        (svt_aom_pic_is_ref(pcs->ppcs) && pcs->ppcs->ref_pic_wrapper) || scs->tip_ctrls.tip_first_max_run;

    SvtErrorType output_status = svt_get_empty_object(scs->enc_ctx->stream_output_fifo_ptr, &output_stream_wrapper_ptr);
    if (output_status != SVT_ErrorNone) {
        return preserve_packetization_input_on_backpressure(
            context_ptr, entropy_coding_results_wrapper_ptr, output_status);
    }
    output_status = svt_get_empty_object(context_ptr->rate_control_tasks_output_fifo_ptr,
                                         &rate_control_tasks_wrapper_ptr);
    if (output_status != SVT_ErrorNone) {
        svt_release_object(output_stream_wrapper_ptr);
        return preserve_packetization_input_on_backpressure(
            context_ptr, entropy_coding_results_wrapper_ptr, output_status);
    }
    if (send_picture_manager_result) {
        output_status = svt_get_empty_object(context_ptr->picture_demux_fifo_ptr, &picture_manager_results_wrapper_ptr);
        if (output_status != SVT_ErrorNone) {
            svt_release_object(rate_control_tasks_wrapper_ptr);
            svt_release_object(output_stream_wrapper_ptr);
            return preserve_packetization_input_on_backpressure(
                context_ptr, entropy_coding_results_wrapper_ptr, output_status);
        }
    }
#if CONFIG_SINGLE_THREAD_KERNEL
    if (scs->static_config.num_views > 1 ? multiview_will_emit_eos_after_input(context_ptr, pcs)
                                         : will_emit_eos_after_input(context_ptr, pcs)) {
        output_status = svt_get_empty_object(scs->enc_ctx->stream_output_fifo_ptr, &eos_output_stream_wrapper_ptr);
        if (output_status != SVT_ErrorNone) {
            if (picture_manager_results_wrapper_ptr) {
                svt_release_object(picture_manager_results_wrapper_ptr);
            }
            svt_release_object(rate_control_tasks_wrapper_ptr);
            svt_release_object(output_stream_wrapper_ptr);
            return preserve_packetization_input_on_backpressure(
                context_ptr, entropy_coding_results_wrapper_ptr, output_status);
        }
    }
#endif

    if (!(pcs->ppcs->compute_psnr || pcs->ppcs->compute_ssim)) {
        free_temporal_filtering_buffer(pcs);
    }
    //****************************************************
    // Input Entropy Results into Reordering Queue
    //****************************************************
    // get a new entry spot
    int32_t                    queue_entry_index = pcs->ppcs->decode_order % enc_ctx->packetization_reorder_queue_size;
    PacketizationReorderEntry* queue_entry_ptr   = enc_ctx->packetization_reorder_queue[queue_entry_index];
    // Slot i always holds decode order i modulo the queue size, so a mismatch means the entry
    // is still live and is about to be overwritten, losing a whole queue's worth of TUs and
    // leaving EOS unreachable. Report it loudly.
    svt_aom_assert_err(queue_entry_ptr->picture_number == pcs->ppcs->decode_order,
                       "packetization reorder queue overrun");
    // assert_err only logs under NDEBUG, so drop the stale ppcs rather than leaking it
    if (queue_entry_ptr->ppcs_wrapper) {
        svt_release_object(queue_entry_ptr->ppcs_wrapper);
    }
    // hold the ppcs until the slot drains, so an undrained entry always accounts for one ppcs.
    // also keeps it alive past the rate control post below, which may drop rc's own reference
    svt_object_inc_live_count(pcs->ppcs_wrapper, 1);
    queue_entry_ptr->ppcs_wrapper          = pcs->ppcs_wrapper;
    queue_entry_ptr->start_time_seconds    = pcs->ppcs->start_time_seconds;
    queue_entry_ptr->start_time_u_seconds  = pcs->ppcs->start_time_u_seconds;
    queue_entry_ptr->is_alt_ref            = pcs->ppcs->is_alt_ref;
    pcs->ppcs->output_stream_wrapper_ptr   = output_stream_wrapper_ptr;
    SvtBufferHeaderType* output_stream_ptr = (SvtBufferHeaderType*)output_stream_wrapper_ptr->object_ptr;

    if (frm_hdr->frame_type == KEY_FRAME) {
        if (scs->static_config.mastering_display.max_luma) {
            svt_av2_add_metadata(pcs->ppcs->input_ptr,
                                 SVT_AV2_METADATA_TYPE_HDR_MDCV,
                                 (const uint8_t*)&scs->static_config.mastering_display,
                                 sizeof(scs->static_config.mastering_display));
        }
        if (scs->static_config.content_light_level.max_cll) {
            svt_av2_add_metadata(pcs->ppcs->input_ptr,
                                 SVT_AV2_METADATA_TYPE_HDR_CLL,
                                 (const uint8_t*)&scs->static_config.content_light_level,
                                 sizeof(scs->static_config.content_light_level));
        }
    }

    output_stream_ptr->flags        = 0;
    output_stream_ptr->n_filled_len = 0;
    output_stream_ptr->pts          = pcs->ppcs->input_ptr->pts;
    // we output one temporal unit a time, so dts alwasy equals to pts.
    output_stream_ptr->dts = output_stream_ptr->pts;
    if (pcs->ppcs->idr_flag) {
        output_stream_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else if (pcs->slice_type == I_SLICE) {
        output_stream_ptr->pic_type = SVT_AV2_INTRA_ONLY_PICTURE;
    } else if (pcs->ppcs->is_ref) {
        output_stream_ptr->pic_type = SVT_AV2_INTER_PICTURE;
    } else {
        output_stream_ptr->pic_type = SVT_AV2_NON_REF_PICTURE;
    }
    output_stream_ptr->p_app_private        = pcs->ppcs->input_ptr->p_app_private;
    output_stream_ptr->temporal_layer_index = pcs->ppcs->temporal_layer_index;
    output_stream_ptr->qp                   = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;
    output_stream_ptr->avg_qp               = pcs->ppcs->avg_qp;
    if (pcs->ppcs->compute_psnr) {
        output_stream_ptr->luma_sse = pcs->ppcs->luma_sse;
        output_stream_ptr->cr_sse   = pcs->ppcs->cr_sse;
        output_stream_ptr->cb_sse   = pcs->ppcs->cb_sse;
    } else {
        output_stream_ptr->luma_sse = 0;
        output_stream_ptr->cr_sse   = 0;
        output_stream_ptr->cb_sse   = 0;
    }
    if (pcs->ppcs->compute_ssim) {
        output_stream_ptr->luma_ssim = pcs->ppcs->luma_ssim;
        output_stream_ptr->cr_ssim   = pcs->ppcs->cr_ssim;
        output_stream_ptr->cb_ssim   = pcs->ppcs->cb_ssim;
    } else {
        output_stream_ptr->luma_ssim = 0;
        output_stream_ptr->cr_ssim   = 0;
        output_stream_ptr->cb_ssim   = 0;
    }

    RateControlTasks* rc_tasks = (RateControlTasks*)rate_control_tasks_wrapper_ptr->object_ptr;
    rc_tasks->pcs_wrapper      = pcs->ppcs_wrapper;
    rc_tasks->task_type        = RC_PACKETIZATION_FEEDBACK_RESULT;
    if (send_picture_manager_result) {
        PictureDemuxResults* picture_manager_results_ptr = (PictureDemuxResults*)
                                                               picture_manager_results_wrapper_ptr->object_ptr;
        picture_manager_results_ptr->picture_number      = pcs->picture_number;
        picture_manager_results_ptr->view_id             = ppcs->view_id;
        picture_manager_results_ptr->picture_type        = SVT_PIC_FEEDBACK;
        picture_manager_results_ptr->decode_order        = pcs->ppcs->decode_order;
        picture_manager_results_ptr->scs                 = pcs->scs;
    }
    // Reset the Bitstream before writing to it
    svt_aom_bitstream_reset(pcs->bitstream_ptr);

    size_t metadata_sz = 0;

    // Code the SPS
    if (frm_hdr->frame_type == KEY_FRAME) {
        // Multi-view: the layer configuration record precedes the SPS
        if (scs->static_config.num_views > 1) {
            CHECK_REPORT_ERROR(svt_avm_encode_lcr(pcs->bitstream_ptr, scs) == SVT_ErrorNone,
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_EC_ERROR2);
        }
        CHECK_REPORT_ERROR(
            svt_avm_encode_sps(pcs->bitstream_ptr, scs) == SVT_ErrorNone, enc_ctx->app_callback_ptr, SVT_ENC_EC_ERROR2);
        // The decoder resets the color description at every key frame, so it is repeated with each SPS
        CHECK_REPORT_ERROR(
            svt_avm_encode_ci(pcs->bitstream_ptr, scs) == SVT_ErrorNone, enc_ctx->app_callback_ptr, SVT_ENC_EC_ERROR2);
        // Add CLL and MDCV meta when frame is keyframe and SPS is written
        if (pcs->ppcs->input_ptr->metadata) {
            CHECK_REPORT_ERROR(
                drop_metadata(pcs->ppcs->input_ptr->metadata, SVT_AV2_METADATA_TYPE_HDR_CLL) == SVT_ErrorNone,
                enc_ctx->app_callback_ptr,
                SVT_ENC_EC_ERROR2);
            CHECK_REPORT_ERROR(
                drop_metadata(pcs->ppcs->input_ptr->metadata, SVT_AV2_METADATA_TYPE_HDR_MDCV) == SVT_ErrorNone,
                enc_ctx->app_callback_ptr,
                SVT_ENC_EC_ERROR2);
        }
    }

    if (ppcs->view_id > 0) {
        // Multi-view: resource coordination drops the metadata of the views above 0, so that the queue entry of a
        // picture number below holds the metadata of view 0
        assert(!ppcs->input_ptr->metadata);
    } else if (frm_hdr->show_frame) {
        // Add HDR10+ dynamic metadata when show frame flag is enabled
        if (pcs->ppcs->input_ptr->metadata) {
            CHECK_REPORT_ERROR(
                drop_metadata(pcs->ppcs->input_ptr->metadata, SVT_AV2_METADATA_TYPE_ITUT_T35) == SVT_ErrorNone,
                enc_ctx->app_callback_ptr,
                SVT_ENC_EC_ERROR2);
        }
        svt_av2_metadata_array_free(&pcs->ppcs->input_ptr->metadata);
    } else {
        // Copy metadata pointer to the queue entry related to current frame number
        uint64_t current_picture_number = pcs->picture_number;
        // TODO: Shouldn't entry be indexed based on decode order, not picture number
        PacketizationReorderEntry* temp_entry =
            enc_ctx->packetization_reorder_queue[current_picture_number % enc_ctx->packetization_reorder_queue_size];
        temp_entry->metadata           = pcs->ppcs->input_ptr->metadata;
        pcs->ppcs->input_ptr->metadata = NULL;
        metadata_sz                    = svt_av2_metadata_size(temp_entry->metadata, SVT_AV2_METADATA_TYPE_ITUT_T35);
    }

    CHECK_REPORT_ERROR(svt_avm_write_frame_obu(pcs->bitstream_ptr, pcs, 0) == SVT_ErrorNone,
                       enc_ctx->app_callback_ptr,
                       SVT_ENC_EC_ERROR2);

    output_stream_ptr->n_alloc_len = (uint32_t)(svt_aom_bitstream_get_bytes_count(pcs->bitstream_ptr) + TD_SIZE +
                                                metadata_sz);
    malloc_p_buffer(output_stream_ptr);

    assert(output_stream_ptr->p_buffer != NULL && "bit-stream memory allocation failure");

    copy_data_from_bitstream(enc_ctx, pcs->bitstream_ptr, output_stream_ptr);

#if !USE_IMPLICIT_OUTPUT
    if (pcs->ppcs->has_show_existing) {
        uint64_t next_picture_number = pcs->picture_number + 1;
        // TODO: Shouldn't entry be indexed based on decode order, not picture number
        PacketizationReorderEntry* temp_entry =
            enc_ctx->packetization_reorder_queue[next_picture_number % enc_ctx->packetization_reorder_queue_size];
        // Reset the Bitstream before writing to it
        svt_aom_bitstream_reset(queue_entry_ptr->bitstream_ptr);
        if (temp_entry->metadata) {
            CHECK_REPORT_ERROR(drop_metadata(temp_entry->metadata, SVT_AV2_METADATA_TYPE_ITUT_T35) == SVT_ErrorNone,
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_EC_ERROR2);
        }
        CHECK_REPORT_ERROR(svt_avm_write_frame_obu(queue_entry_ptr->bitstream_ptr, pcs, 1) == SVT_ErrorNone,
                           enc_ctx->app_callback_ptr,
                           SVT_ENC_EC_ERROR2);
        svt_av2_metadata_array_free(&temp_entry->metadata);
    }
#endif

    // Retain references through final OBU packing
    for (int ref = 0; ref < av2cm->ref_frames_info.num_total_refs; ++ref) {
        if (pcs->ref_pic_ptr_array[ref]) {
            svt_release_object(pcs->ref_pic_ptr_array[ref]);
            pcs->ref_pic_ptr_array[ref] = NULL;
        }
    }

    // Send the number of bytes per frame to RC
    pcs->ppcs->total_num_bits = (uint64_t)output_stream_ptr->n_filled_len << 3;
    if (scs->passes == 2 && scs->static_config.pass == ENC_FIRST_PASS) {
        StatStruct stat_struct;
        stat_struct.poc = pcs->picture_number;
        if (scs->first_pass_downsample) {
            stat_struct.total_num_bits = pcs->ppcs->total_num_bits * DS_SC_FACT / 10;
        } else {
            stat_struct.total_num_bits = pcs->ppcs->total_num_bits;
        }
        stat_struct.qindex = frm_hdr->quantization_params.base_q_idx;

        stat_struct.worst_qindex = scs->static_config.qp;

        if (svt_aom_is_pic_skipped(pcs->ppcs)) {
            stat_struct.total_num_bits = 0;
        }
        stat_struct.temporal_layer_index = pcs->temporal_layer_index;
        update_firstpass_stats(pcs->ppcs, (const int)pcs->picture_number, pcs->ppcs->ts_duration, &stat_struct);
        if (ppcs->end_of_sequence_flag) {
            svt_av2_end_first_pass(ppcs);
        }
    }
    queue_entry_ptr->total_num_bits = pcs->ppcs->total_num_bits;
    queue_entry_ptr->frame_type     = frm_hdr->frame_type;
    queue_entry_ptr->poc            = pcs->picture_number;
    queue_entry_ptr->view_id        = ppcs->view_id;
    svt_memcpy(&queue_entry_ptr->av1_ref_signal, &pcs->ppcs->av1_ref_signal, sizeof(Av1RpsNode));

    queue_entry_ptr->slice_type = pcs->slice_type;
#if DETAILED_FRAME_OUTPUT
    queue_entry_ptr->ref_poc_list0 = pcs->ppcs->ref_pic_poc_array[0];
    queue_entry_ptr->ref_poc_list1 = pcs->ppcs->ref_pic_poc_array[1];
    svt_memcpy(queue_entry_ptr->ref_poc_array, pcs->ppcs->av1_ref_signal.ref_poc_array, 7 * sizeof(uint64_t));
#endif
    queue_entry_ptr->show_frame          = frm_hdr->show_frame;
    queue_entry_ptr->has_show_existing   = pcs->ppcs->has_show_existing;
    queue_entry_ptr->show_existing_frame = frm_hdr->show_existing_frame;

    //Store the output buffer in the Queue
    queue_entry_ptr->output_stream_wrapper_ptr = output_stream_wrapper_ptr;

    // Note: last chance here to add more output meta data for an encoded picture -->

    if (scs->speed_control_flag) {
        // update speed control variables
        svt_block_on_mutex(enc_ctx->sc_buffer_mutex);
        enc_ctx->sc_frame_out++;
        svt_release_mutex(enc_ctx->sc_buffer_mutex);
    }

    // In decode order the picture manager starts the next picture on this feedback, and that picture goes to the
    // rate control: the rate control must find the feedback of this picture first in its queue, so that it always
    // takes a picture with the sizes of all the pictures before it. The picture manager result holds no pointer to
    // the ppcs, which the rate control releases.
    if (scs->enable_dec_order) {
        svt_post_full_object(rate_control_tasks_wrapper_ptr);
        if (send_picture_manager_result) {
            svt_post_full_object(picture_manager_results_wrapper_ptr);
        }
    } else {
        if (send_picture_manager_result) {
            // Post the Full Results Object
            svt_post_full_object(picture_manager_results_wrapper_ptr);
        }
        // Post Rate Control Task. Be done after postig to PM as RC might release ppcs
        svt_post_full_object(rate_control_tasks_wrapper_ptr);
    }
    // Free the IBC hash table if built (EC may reset allow_intrabc)
    if (pcs->intrabc_hash_info.intrabc_hash_table.bucket_count) {
        av2_hash_table_destroy(&pcs->intrabc_hash_info.intrabc_hash_table);
    }
    svt_release_object(pcs->ppcs->enc_dec_ptr->enc_dec_wrapper); // Child
    // ppcs->av2_cm->mi_params is set to fields allocated in the child pcs to save memory.
    // Before freeing the child pcs, ensure the parent is no longer pointing to those fields.
    memset(&pcs->ppcs->av2_cm->mi_params, 0, sizeof(pcs->ppcs->av2_cm->mi_params));
    assert(entropy_coding_results_ptr->pcs_wrapper->live_count == 1);
    svt_release_object(entropy_coding_results_ptr->pcs_wrapper); // Child
    // Release the Entropy Coding Result
    svt_release_object(entropy_coding_results_wrapper_ptr);

    //****************************************************
    // Process the head of the queue
    //****************************************************
    // Look at head of queue and see if we got a td
    uint32_t frames, total_bytes;
    svt_block_on_mutex(enc_ctx->total_number_of_shown_frames_mutex);
    bool eos = false;
    // Multi-view: the packets of several views are made by the multi-view functions
    const bool multiview = scs->static_config.num_views > 1;
    while ((frames = multiview ? multiview_count_frames_in_next_tu(enc_ctx, scs->multiview.num_views, &total_bytes)
                               : count_frames_in_next_tu(enc_ctx, &total_bytes))) {
        collect_frames_info(context_ptr, enc_ctx, frames);
        // last frame in a termporal unit is a displable frame. only the last frame has pts.
        // so we collect all bitstream to last frames' output buffer.
        queue_entry_ptr           = get_reorder_queue_entry(enc_ctx, frames - 1);
        output_stream_wrapper_ptr = queue_entry_ptr->output_stream_wrapper_ptr;
        output_stream_ptr         = (SvtBufferHeaderType*)output_stream_wrapper_ptr->object_ptr;
        eos                       = output_stream_ptr->flags & SVT_BUFFERFLAG_EOS;
        if (multiview) {
            multiview_encode_tu(enc_ctx, frames, total_bytes, output_stream_ptr);
        } else {
            encode_tu(enc_ctx, frames, total_bytes, output_stream_ptr);
        }

        if (eos && queue_entry_ptr->has_show_existing) {
            clear_eos_flag(output_stream_ptr);
        }

        svt_post_full_object(output_stream_wrapper_ptr);
        if (queue_entry_ptr->has_show_existing) {
            ObjectWrapper* existed = pop_undisplayed_frame(enc_ctx);
            if (existed) {
                SvtBufferHeaderType* existed_output_stream_ptr = (SvtBufferHeaderType*)existed->object_ptr;
#if USE_IMPLICIT_OUTPUT
                existed_output_stream_ptr->flags        = SVT_BUFFERFLAG_IMPLICIT_FRAME;
                existed_output_stream_ptr->n_filled_len = 0;
#else
                encode_show_existing(enc_ctx, queue_entry_ptr, existed_output_stream_ptr);
#endif
                if (eos) {
                    set_eos_flag(existed_output_stream_ptr);
                }
                svt_post_full_object(existed);
            }
        }

        if (queue_entry_ptr->show_frame) {
            enc_ctx->total_number_of_shown_frames++;
        }
        if (queue_entry_ptr->has_show_existing) {
            enc_ctx->total_number_of_shown_frames++;
        }
        eos = should_emit_eos(enc_ctx, enc_ctx->total_number_of_shown_frames);
        release_frames(enc_ctx, frames);
    }
#if CONFIG_SINGLE_THREAD_KERNEL
    assert(!eos_output_stream_wrapper_ptr || eos);
#endif
    if (eos) {
        ObjectWrapper* tmp_out_str_wrp = eos_output_stream_wrapper_ptr;
#if CONFIG_SINGLE_THREAD_KERNEL
        if (!context_ptr->entropy_coding_input_fifo_ptr->queue_ptr->single_thread_mode)
#endif
        {
            output_status = svt_get_empty_object(scs->enc_ctx->stream_output_fifo_ptr, &tmp_out_str_wrp);
            if (output_status != SVT_ErrorNone) {
                svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
                return output_status;
            }
        }
        assert(tmp_out_str_wrp);
        SvtBufferHeaderType* tmp_out_str = (SvtBufferHeaderType*)tmp_out_str_wrp->object_ptr;

        tmp_out_str->flags        = SVT_BUFFERFLAG_EOS;
        tmp_out_str->n_filled_len = 0;

        svt_post_full_object(tmp_out_str_wrp);
        release_references_eos(scs);
    }
    svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
    return SVT_ErrorNone;
}

void* svt_aom_packetization_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_packetization_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
