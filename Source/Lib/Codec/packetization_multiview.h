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

#ifndef packetization_multiview_h
#define packetization_multiview_h

#include "definitions.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Packetization of multi-view streams (num_views > 1). The packetization process makes the packets of a stream of
 * several views with these functions, in place of its single-view ones (count_frames_in_next_tu(), encode_tu() and
 * will_emit_eos_after_input()). None of them runs with a single view; the unit tests check them on concrete queues.
 *
 * In decode order, the frames of the views of a time instant follow each other, view 0 first, and they share
 * show_frame. A temporal unit (TU) holds the frames of one time instant. A packet holds the TUs from the previous
 * packet up to the TU of a shown time instant; every other time instant of the packet is hidden and gets a zero-size
 * SVT_BUFFERFLAG_IMPLICIT_FRAME packet later. With one view, these are the single-view rules: a temporal delimiter
 * before every frame, and a packet ends with the first shown frame.
 *
 * The functions only read the queue, except svt_multiview_write_packet(), which writes the packet bytes, and
 * svt_multiview_merge_packet_info(), which writes the packet information into the output buffers. */

struct PacketizationReorderEntry;

/* The packetization reorder queue: a ring of size entries, read in decode order from the entry at head. An entry
 * holds a coded frame once its output buffer (output_stream_wrapper_ptr) is set. */
typedef struct MultiviewPacketQueue {
    struct PacketizationReorderEntry* const* entries;
    uint32_t                                 size;
    uint32_t                                 head;
} MultiviewPacketQueue;

/* Number of frames of the packet at the head of the queue, 0 while one of them is not coded yet: the frames up to the
 * first one of the last view of a shown time instant or whose output buffer is flagged SVT_BUFFERFLAG_EOS, at most the
 * whole queue. *bytes is set to the size of the packet: the frames and a temporal delimiter per temporal unit. */
uint32_t svt_multiview_packet_frames(const MultiviewPacketQueue* queue, uint8_t num_views, uint32_t* bytes);

/* Writes the packet of the first frames frames of the queue backward, so that it ends at end: the frames in decode
 * order, each temporal unit starting with a temporal delimiter. Returns the start of the packet. The frames are moved
 * from the last one back, so the packet may be written over the output buffer of the last frame, which holds that frame
 * at its start. */
uint8_t* svt_multiview_write_packet(const MultiviewPacketQueue* queue, uint32_t frames, uint8_t* end);

// What becomes of the output buffer of a frame of a packet
typedef enum MultiviewPacketBuffer {
    MULTIVIEW_PACKET_BUFFER_CARRIES_PACKET, // the buffer of the last frame, which carries the packet
    MULTIVIEW_PACKET_BUFFER_KEPT, // kept for the SVT_BUFFERFLAG_IMPLICIT_FRAME packet of its hidden time instant
    MULTIVIEW_PACKET_BUFFER_RELEASED, // released (its frame is in the packet)
} MultiviewPacketBuffer;

/* What becomes of the output buffer of frame i of the packet of the first frames frames of the queue: the last frame
 * carries the packet. The buffer of another frame is kept when it is the frame of view 0 of a hidden time instant,
 * unless the frame is an alt ref, whose overlay frame carries the pts; the other buffers are released. */
MultiviewPacketBuffer svt_multiview_packet_buffer(const MultiviewPacketQueue* queue, uint32_t frames, uint32_t i);

/* Number of frames of the time instant that starts with frame first of the packet of the first frames frames of the
 * queue: the frame and the frames that follow it up to the next frame of view 0, at most SVT_AV2_MAX_NUM_VIEWS. */
uint32_t svt_multiview_instant_frames(const MultiviewPacketQueue* queue, uint32_t frames, uint32_t first);

/* Packet information of a time instant of a packet. views[0..view_count-1] are the output buffers of the frames of the
 * instant, view 0 first. One buffer represents the instant: the last one when the instant ends the packet (that buffer
 * carries the packet), the view-0 one otherwise (it becomes the implicit-frame packet of the hidden instant). That
 * buffer gets pic_type, temporal_layer_index, qp and avg_qp of view 0, the SSEs summed over the views and the SSIMs
 * averaged over the views. (pts is already the pts of the TU in every buffer.) */
void svt_multiview_merge_instant_info(SvtBufferHeaderType* const* views, uint32_t view_count, bool ends_packet);

/* Gives each time instant of the packet of the first frames frames of the queue its packet information: the packet is
 * split into time instants by svt_multiview_instant_frames(), and svt_multiview_merge_instant_info() is applied to the
 * output buffers of each, the last time instant ending the packet. */
void svt_multiview_merge_packet_info(const MultiviewPacketQueue* queue, uint32_t frames);

/* Single-thread mode: whether the end of the stream is reached once a frame arrives, so that its kernel call must also
 * emit the EOS packet. The frame (view_id, show_frame, has_show_existing) goes to position input_pos of the queue (it
 * is not in it yet). The time instants of the packets the frames of the queue complete, up to the first frame not coded
 * yet, are added to shown_frames, the number of time instants output so far; a time instant (shown, and the hidden one
 * output after it with has_show_existing) is counted by the frame of its last view. The end is reached when the count
 * after the last complete packet is eos_shown_frames. A packet is complete with the frame of the last view of a shown
 * time instant, a frame whose buffer is flagged SVT_BUFFERFLAG_EOS, or at the end of the queue. */
bool svt_multiview_eos_after_input(const MultiviewPacketQueue* queue, uint32_t input_pos, uint8_t view_id,
                                   bool show_frame, bool has_show_existing, uint8_t num_views, uint64_t shown_frames,
                                   uint64_t eos_shown_frames);
#ifdef __cplusplus
}
#endif
#endif // packetization_multiview_h
