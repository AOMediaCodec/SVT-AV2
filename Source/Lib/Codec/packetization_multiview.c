/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <string.h>

#include "packetization_multiview.h"
#include "packetization_reorder_queue.h"
#include "avm_bitstream.h"

// Size of a temporal delimiter. Multi-view streams use implicit output (USE_IMPLICIT_OUTPUT, see multiview.c), where
// a temporal delimiter starts every temporal unit.
#define TD_SIZE 2

// A temporal delimiter starts every TU: it precedes the frame of view 0
static bool frame_starts_temporal_unit(uint8_t view_id) {
    return view_id == 0;
}

// A packet ends with the frame of the last view of a shown time instant
static bool frame_ends_packet(uint8_t view_id, bool show_frame, uint8_t num_views) {
    return show_frame && view_id == num_views - 1;
}

// Entry of frame i of the queue, in decode order from the head
static const PacketizationReorderEntry* packet_entry(const MultiviewPacketQueue* queue, uint32_t i) {
    return queue->entries[(queue->head + i) % queue->size];
}

// Output buffer of an entry that holds a coded frame
static SvtBufferHeaderType* entry_output(const PacketizationReorderEntry* entry) {
    return (SvtBufferHeaderType*)entry->output_stream_wrapper_ptr->object_ptr;
}

uint32_t svt_multiview_packet_frames(const MultiviewPacketQueue* queue, uint8_t num_views, uint32_t* bytes) {
    uint32_t i = 0;
    *bytes     = 0;
    do {
        const PacketizationReorderEntry* queue_entry_ptr = packet_entry(queue, i);
        // not a completed packet
        if (!queue_entry_ptr->output_stream_wrapper_ptr) {
            return 0;
        }

        const SvtBufferHeaderType* output_stream_ptr = entry_output(queue_entry_ptr);
        // Add a temporal delimiter to every temporal unit
        *bytes += output_stream_ptr->n_filled_len;
        if (frame_starts_temporal_unit(queue_entry_ptr->view_id)) {
            *bytes += TD_SIZE;
        }

        i++;
        // the packet ends with the frame of the last view of a shown time instant
        if (frame_ends_packet(queue_entry_ptr->view_id, queue_entry_ptr->show_frame, num_views)) {
            break;
        }
        if (output_stream_ptr->flags & SVT_BUFFERFLAG_EOS) {
            break;
        }

    } while (i < queue->size);
    return i;
}

uint8_t* svt_multiview_write_packet(const MultiviewPacketQueue* queue, uint32_t frames, uint8_t* end) {
    uint8_t* dst = end;
    for (uint32_t i = frames; i-- > 0;) {
        const PacketizationReorderEntry* queue_entry_ptr = packet_entry(queue, i);
        const SvtBufferHeaderType*       src_stream_ptr  = entry_output(queue_entry_ptr);
        const uint32_t                   size            = src_stream_ptr->n_filled_len;
        dst -= size;
        memmove(dst, src_stream_ptr->p_buffer, size);
        // Give each temporal unit a temporal delimiter, before the frame of view 0
        if (frame_starts_temporal_unit(queue_entry_ptr->view_id)) {
            dst -= TD_SIZE;
            svt_avm_encode_td(dst);
        }
    }
    return dst;
}

MultiviewPacketBuffer svt_multiview_packet_buffer(const MultiviewPacketQueue* queue, uint32_t frames, uint32_t i) {
    // 1. The last frame is a displayable frame, others are undisplayed.
    // 2. We keep the view-0 frame of an undisplayed time instant, but not an alt ref frame since the overlay frame will
    //    carry the pts.
    // 3. The other stream buffers are released, for they will not be sent out
    if (i == frames - 1) {
        return MULTIVIEW_PACKET_BUFFER_CARRIES_PACKET;
    }
    const PacketizationReorderEntry* queue_entry_ptr = packet_entry(queue, i);
    return queue_entry_ptr->view_id == 0 && !queue_entry_ptr->show_frame && !queue_entry_ptr->is_alt_ref
        ? MULTIVIEW_PACKET_BUFFER_KEPT
        : MULTIVIEW_PACKET_BUFFER_RELEASED;
}

uint32_t svt_multiview_instant_frames(const MultiviewPacketQueue* queue, uint32_t frames, uint32_t first) {
    uint32_t count = 1;
    while (first + count < frames && count < SVT_AV2_MAX_NUM_VIEWS &&
           !frame_starts_temporal_unit(packet_entry(queue, first + count)->view_id)) {
        count++;
    }
    return count;
}

void svt_multiview_merge_instant_info(SvtBufferHeaderType* const* views, uint32_t view_count, bool ends_packet) {
    if (!view_count) {
        return;
    }
    SvtBufferHeaderType*       instant = ends_packet ? views[view_count - 1] : views[0];
    const SvtBufferHeaderType* view0   = views[0];

    uint64_t luma_sse = 0, cb_sse = 0, cr_sse = 0;
    double   luma_ssim = 0, cb_ssim = 0, cr_ssim = 0;
    for (uint32_t v = 0; v < view_count; v++) {
        luma_sse += views[v]->luma_sse;
        cb_sse += views[v]->cb_sse;
        cr_sse += views[v]->cr_sse;
        luma_ssim += views[v]->luma_ssim;
        cb_ssim += views[v]->cb_ssim;
        cr_ssim += views[v]->cr_ssim;
    }
    instant->pic_type             = view0->pic_type;
    instant->temporal_layer_index = view0->temporal_layer_index;
    instant->qp                   = view0->qp;
    instant->avg_qp               = view0->avg_qp;
    instant->luma_sse             = luma_sse;
    instant->cb_sse               = cb_sse;
    instant->cr_sse               = cr_sse;
    instant->luma_ssim            = luma_ssim / view_count;
    instant->cb_ssim              = cb_ssim / view_count;
    instant->cr_ssim              = cr_ssim / view_count;
}

void svt_multiview_merge_packet_info(const MultiviewPacketQueue* queue, uint32_t frames) {
    SvtBufferHeaderType* views[SVT_AV2_MAX_NUM_VIEWS];
    for (uint32_t first = 0, count = 0; first < frames; first += count) {
        count = svt_multiview_instant_frames(queue, frames, first);
        for (uint32_t v = 0; v < count; v++) {
            views[v] = entry_output(packet_entry(queue, first + v));
        }
        svt_multiview_merge_instant_info(views, count, first + count == frames);
    }
}

bool svt_multiview_eos_after_input(const MultiviewPacketQueue* queue, uint32_t input_pos, uint8_t view_id,
                                   bool show_frame, bool has_show_existing, uint8_t num_views, uint64_t shown_frames,
                                   uint64_t eos_shown_frames) {
    uint32_t pending_shown_frames = 0;
    bool     eos                  = false;
    for (uint32_t delta = 0; delta < queue->size; ++delta) {
        const uint32_t                   pos      = (queue->head + delta) % queue->size;
        const PacketizationReorderEntry* entry    = queue->entries[pos];
        const bool                       is_input = pos == input_pos;
        if (!is_input && !entry->output_stream_wrapper_ptr) {
            break;
        }

        const bool    frame_show_frame        = is_input ? show_frame : entry->show_frame;
        const bool    frame_has_show_existing = is_input ? has_show_existing : entry->has_show_existing;
        const uint8_t frame_view_id           = is_input ? view_id : entry->view_id;
        // A time instant is counted once, by the frame of its last view (as the packet that ends with it)
        if (frame_view_id == num_views - 1) {
            pending_shown_frames += frame_show_frame + frame_has_show_existing;
        }

        bool completes_packet = frame_ends_packet(frame_view_id, frame_show_frame, num_views);
        if (!is_input) {
            completes_packet |= !!(entry_output(entry)->flags & SVT_BUFFERFLAG_EOS);
        }
        if (completes_packet || delta + 1 == queue->size) {
            shown_frames += pending_shown_frames;
            pending_shown_frames = 0;
            eos                  = shown_frames == eos_shown_frames;
        }
    }
    return eos;
}
