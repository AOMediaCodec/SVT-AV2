/*
 * Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

/******************************************************************************
 * @file MultiviewPacketTest.cc
 *
 * @brief Unit tests of the packetization of multi-view streams: the helpers
 * that the packetization process calls on its reorder queue
 * (packetization_multiview.h), on concrete queues:
 * - the frames and the size of the packet at the head of the queue
 *   (svt_multiview_packet_frames())
 * - the bytes of the packet, a temporal delimiter before every temporal unit
 *   (svt_multiview_write_packet())
 * - the output buffers kept for the implicit-frame packets of the hidden time
 *   instants and those released (svt_multiview_packet_buffer())
 * - the time instants of a packet (svt_multiview_instant_frames()) and their
 * packet information (svt_multiview_merge_packet_info(),
 * svt_multiview_merge_instant_info())
 * - the end-of-stream lookahead of the single-thread mode
 *   (svt_multiview_eos_after_input())
 * With one view they give the packets of the single-view functions of the
 * packetization process.
 ******************************************************************************/

#include <cstdint>
#include <initializer_list>
#include <vector>

#include "gtest/gtest.h"
#include "sequence_control_set.h"
#include "packetization_multiview.h"
#include "packetization_reorder_queue.h"

namespace {

// A coded frame of the reorder queue
struct Frame {
    Frame(uint64_t time, uint8_t view_id, bool show_frame, uint32_t bytes,
          bool is_alt_ref = false, bool has_show_existing = false,
          bool eos_flag = false)
        : t(time),
          view(view_id),
          show(show_frame),
          size(bytes),
          alt_ref(is_alt_ref),
          show_existing(has_show_existing),
          eos(eos_flag) {
    }
    uint64_t t;  // time instant
    uint8_t view;
    bool show;
    uint32_t size;  // bytes of the OBUs of the frame
    bool alt_ref;
    // has_show_existing: the next time instant in display order, hidden, is
    // output after this one
    bool show_existing;
    bool eos;  // the output buffer is flagged SVT_BUFFERFLAG_EOS
};

// The bytes of a frame: distinct for each time instant and view
std::vector<uint8_t> frame_bytes(const Frame& frame) {
    std::vector<uint8_t> bytes(frame.size);
    for (uint32_t i = 0; i < frame.size; i++)
        bytes[i] =
            static_cast<uint8_t>((frame.t << 4) | (frame.view << 2) | (i & 3));
    return bytes;
}

// A temporal delimiter OBU: obu_size 1, then the OBU header of type
// OBU_TEMPORAL_DELIMITER
const std::vector<uint8_t> kTd = {0x01, 0x08};

std::vector<uint8_t> concat(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> bytes;
    for (const std::vector<uint8_t>& part : parts)
        bytes.insert(bytes.end(), part.begin(), part.end());
    return bytes;
}

/* A reorder queue of the packetization process: a ring of entries and the
 * output buffers of their frames. Positions count in decode order from the
 * head, which is near the end of the ring, so the frames wrap around. */
class Queue {
  public:
    explicit Queue(uint32_t size = 8, uint32_t head = 5)
        : entries_(size),
          pointers_(size),
          wrappers_(size),
          buffers_(size),
          bytes_(size) {
        for (uint32_t i = 0; i < size; i++)
            pointers_[i] = &entries_[i];
        queue_.entries = pointers_.data();
        queue_.size = size;
        queue_.head = head;
    }

    // Index of a position in the ring (the decode order modulo the size)
    uint32_t index(uint32_t pos) const {
        return (queue_.head + pos) % queue_.size;
    }

    // The frame at a position is coded: its entry gets its output buffer
    void put(uint32_t pos, const Frame& frame) {
        const uint32_t i = index(pos);
        PacketizationReorderEntry& entry = entries_[i];
        entry.poc = frame.t;
        entry.view_id = frame.view;
        entry.show_frame = frame.show;
        entry.is_alt_ref = frame.alt_ref;
        entry.has_show_existing = frame.show_existing;
        bytes_[i] = frame_bytes(frame);
        SvtBufferHeaderType& output = buffers_[i];
        output = SvtBufferHeaderType{};
        output.p_buffer = bytes_[i].data();
        output.n_alloc_len = frame.size;
        output.n_filled_len = frame.size;
        output.pts = static_cast<int64_t>(frame.t);
        output.flags = frame.eos ? SVT_BUFFERFLAG_EOS : 0;
        wrappers_[i] = ObjectWrapper{};
        wrappers_[i].object_ptr = &output;
        entry.output_stream_wrapper_ptr = &wrappers_[i];
    }

    void put(const std::vector<Frame>& frames) {
        for (uint32_t pos = 0; pos < frames.size(); pos++)
            put(pos, frames[pos]);
    }

    // The packet of the first frames frames is sent: the head moves past them
    // (release_frames())
    void release(uint32_t frames) {
        for (uint32_t pos = 0; pos < frames; pos++)
            entries_[index(pos)].output_stream_wrapper_ptr = nullptr;
        queue_.head = index(frames);
    }

    // The output buffer of the frame at a position grows to the packet size,
    // keeping the frame at its start, as encode_tu() does with the buffer of
    // the last frame of a packet
    uint8_t* grow(uint32_t pos, uint32_t bytes) {
        std::vector<uint8_t>& frame = bytes_[index(pos)];
        frame.resize(bytes, 0xEE);
        buffers_[index(pos)].p_buffer = frame.data();
        buffers_[index(pos)].n_alloc_len = bytes;
        return frame.data();
    }

    SvtBufferHeaderType& buffer(uint32_t pos) {
        return buffers_[index(pos)];
    }

    const MultiviewPacketQueue* get() const {
        return &queue_;
    }

  private:
    std::vector<PacketizationReorderEntry> entries_;
    std::vector<PacketizationReorderEntry*> pointers_;
    std::vector<ObjectWrapper> wrappers_;
    std::vector<SvtBufferHeaderType> buffers_;
    std::vector<std::vector<uint8_t>> bytes_;
    MultiviewPacketQueue queue_{};
};

// Writes the packet of the first frames frames over the output buffer of its
// last frame, as encode_tu() does, and returns it. The packet must fill the
// bytes counted by svt_multiview_packet_frames() exactly.
std::vector<uint8_t> write_packet(Queue& queue, uint32_t frames,
                                  uint32_t bytes) {
    uint8_t* buffer = queue.grow(frames - 1, bytes);
    const uint8_t* start =
        svt_multiview_write_packet(queue.get(), frames, buffer + bytes);
    EXPECT_EQ(buffer, start);
    return std::vector<uint8_t>(buffer, buffer + bytes);
}

std::vector<MultiviewPacketBuffer> packet_buffers(const Queue& queue,
                                                  uint32_t frames) {
    std::vector<MultiviewPacketBuffer> buffers;
    for (uint32_t i = 0; i < frames; i++)
        buffers.push_back(svt_multiview_packet_buffer(queue.get(), frames, i));
    return buffers;
}

const MultiviewPacketBuffer kCarrier = MULTIVIEW_PACKET_BUFFER_CARRIES_PACKET;
const MultiviewPacketBuffer kKept = MULTIVIEW_PACKET_BUFFER_KEPT;
const MultiviewPacketBuffer kReleased = MULTIVIEW_PACKET_BUFFER_RELEASED;

// Packet information of an output buffer, distinct for each seed
void set_info(SvtBufferHeaderType* buffer, int seed) {
    buffer->pic_type =
        seed == 0 ? SVT_AV2_INTRA_ONLY_PICTURE : SVT_AV2_NON_REF_PICTURE;
    buffer->temporal_layer_index = (uint8_t)(seed + 1);
    buffer->qp = 10 * (seed + 1);
    buffer->avg_qp = (uint32_t)(20 * (seed + 1));
    buffer->luma_sse = 1000u << seed;
    buffer->cb_sse = 100u << seed;
    buffer->cr_sse = 10u << seed;
    buffer->luma_ssim = 0.5 + 0.125 * seed;
    buffer->cb_ssim = 0.25 + 0.125 * seed;
    buffer->cr_ssim = 0.125 * seed;
}

SvtBufferHeaderType make_buffer(int seed) {
    SvtBufferHeaderType buffer{};
    buffer.pts = 100;
    set_info(&buffer, seed);
    return buffer;
}

// The buffer with the packet information of a time instant: picture type,
// temporal layer, qp and average qp of view 0 (set_info(view0_seed)), and the
// SSEs and SSIMs of the instant
SvtBufferHeaderType merged(SvtBufferHeaderType buffer, int view0_seed,
                           uint64_t luma_sse, uint64_t cb_sse, uint64_t cr_sse,
                           double luma_ssim, double cb_ssim, double cr_ssim) {
    const SvtBufferHeaderType view0 = make_buffer(view0_seed);
    buffer.pic_type = view0.pic_type;
    buffer.temporal_layer_index = view0.temporal_layer_index;
    buffer.qp = view0.qp;
    buffer.avg_qp = view0.avg_qp;
    buffer.luma_sse = luma_sse;
    buffer.cb_sse = cb_sse;
    buffer.cr_sse = cr_sse;
    buffer.luma_ssim = luma_ssim;
    buffer.cb_ssim = cb_ssim;
    buffer.cr_ssim = cr_ssim;
    return buffer;
}

void expect_same(const SvtBufferHeaderType& a, const SvtBufferHeaderType& b) {
    EXPECT_EQ(a.pts, b.pts);
    EXPECT_EQ(a.pic_type, b.pic_type);
    EXPECT_EQ(a.temporal_layer_index, b.temporal_layer_index);
    EXPECT_EQ(a.qp, b.qp);
    EXPECT_EQ(a.avg_qp, b.avg_qp);
    EXPECT_EQ(a.luma_sse, b.luma_sse);
    EXPECT_EQ(a.cb_sse, b.cb_sse);
    EXPECT_EQ(a.cr_sse, b.cr_sse);
    EXPECT_DOUBLE_EQ(a.luma_ssim, b.luma_ssim);
    EXPECT_DOUBLE_EQ(a.cb_ssim, b.cb_ssim);
    EXPECT_DOUBLE_EQ(a.cr_ssim, b.cr_ssim);
}

/* 2 views: time instants 4 and 2 hidden, then 1 shown, in decode order. One
 * packet of 3 temporal units. The view-0 buffers of the hidden instants are
 * kept for their implicit-frame packets and carry their packet information;
 * the buffer of the last frame carries the packet and the information of the
 * shown instant; the other buffers are released. */
TEST(MultiviewPacketTest, TwoViews) {
    const std::vector<Frame> frames = {{4, 0, false, 10},
                                       {4, 1, false, 7},
                                       {2, 0, false, 5},
                                       {2, 1, false, 4},
                                       {1, 0, true, 3},
                                       {1, 1, true, 2}};
    Queue queue;
    queue.put(frames);
    uint32_t bytes = 0;
    ASSERT_EQ(6u, svt_multiview_packet_frames(queue.get(), 2, &bytes));
    // 31 bytes of frames and 3 temporal delimiters of 2 bytes
    EXPECT_EQ(37u, bytes);
    // Kept: t4 v0, t2 v0; released: t4 v1, t2 v1, t1 v0
    const std::vector<MultiviewPacketBuffer> buffers = {
        kKept, kReleased, kKept, kReleased, kReleased, kCarrier};
    EXPECT_EQ(buffers, packet_buffers(queue, 6));
    // The time instants 4, 2 and 1
    EXPECT_EQ(2u, svt_multiview_instant_frames(queue.get(), 6, 0));
    EXPECT_EQ(2u, svt_multiview_instant_frames(queue.get(), 6, 2));
    EXPECT_EQ(2u, svt_multiview_instant_frames(queue.get(), 6, 4));

    std::vector<SvtBufferHeaderType> before;
    for (uint32_t i = 0; i < 6; i++) {
        set_info(&queue.buffer(i), static_cast<int>(i));
        before.push_back(queue.buffer(i));
    }
    svt_multiview_merge_packet_info(queue.get(), 6);
    std::vector<SvtBufferHeaderType> expected = before;
    expected[0] = merged(before[0], 0, 3000, 300, 30, 0.5625, 0.3125, 0.0625);
    expected[2] =
        merged(before[2], 2, 12000, 1200, 120, 0.8125, 0.5625, 0.3125);
    expected[5] =
        merged(before[5], 4, 48000, 4800, 480, 1.0625, 0.8125, 0.5625);
    for (uint32_t i = 0; i < 6; i++) {
        SCOPED_TRACE(i);
        expect_same(expected[i], queue.buffer(i));
    }

    // TD, t4 v0, t4 v1, TD, t2 v0, t2 v1, TD, t1 v0, t1 v1
    const std::vector<uint8_t> packet = concat({kTd,
                                                frame_bytes(frames[0]),
                                                frame_bytes(frames[1]),
                                                kTd,
                                                frame_bytes(frames[2]),
                                                frame_bytes(frames[3]),
                                                kTd,
                                                frame_bytes(frames[4]),
                                                frame_bytes(frames[5])});
    EXPECT_EQ(packet, write_packet(queue, 6, bytes));
}

// A packet is complete once all its frames are coded, in whatever order they
// arrive
TEST(MultiviewPacketTest, IncompletePacket) {
    const struct {
        uint8_t num_views;
        std::vector<Frame> frames;
        uint32_t bytes;
    } cases[] = {
        {2,
         {{4, 0, false, 10},
          {4, 1, false, 7},
          {1, 0, true, 3},
          {1, 1, true, 2}},
         26},
        {1, {{4, 0, false, 10}, {2, 0, false, 5}, {1, 0, true, 3}}, 24},
    };
    for (const auto& c : cases) {
        const uint32_t count = static_cast<uint32_t>(c.frames.size());
        for (uint32_t missing = 0; missing < count; missing++) {
            SCOPED_TRACE(missing);
            Queue queue;
            for (uint32_t pos = 0; pos < count; pos++) {
                if (pos != missing)
                    queue.put(pos, c.frames[pos]);
            }
            uint32_t bytes = 0;
            EXPECT_EQ(
                0u,
                svt_multiview_packet_frames(queue.get(), c.num_views, &bytes));
            queue.put(missing, c.frames[missing]);
            EXPECT_EQ(
                count,
                svt_multiview_packet_frames(queue.get(), c.num_views, &bytes));
            EXPECT_EQ(c.bytes, bytes);
        }
    }
}

/* One view, as the single-view packetization: a temporal delimiter before
 * every frame, a packet ends with the first shown frame, the buffers of the
 * hidden frames are kept, but that of an alt ref, whose overlay frame carries
 * the pts, is released. */
TEST(MultiviewPacketTest, SingleView) {
    const std::vector<Frame> frames = {
        {4, 0, false, 10}, {2, 0, false, 5}, {1, 0, true, 3}};
    Queue queue;
    queue.put(frames);
    queue.put(3, {3, 0, true, 6});
    uint32_t bytes = 0;
    ASSERT_EQ(3u, svt_multiview_packet_frames(queue.get(), 1, &bytes));
    EXPECT_EQ(24u, bytes);
    EXPECT_EQ(std::vector<MultiviewPacketBuffer>({kKept, kKept, kCarrier}),
              packet_buffers(queue, 3));
    for (uint32_t first = 0; first < 3; first++)
        EXPECT_EQ(1u, svt_multiview_instant_frames(queue.get(), 3, first));
    // TD, 4, TD, 2, TD, 1
    EXPECT_EQ(concat({kTd,
                      frame_bytes(frames[0]),
                      kTd,
                      frame_bytes(frames[1]),
                      kTd,
                      frame_bytes(frames[2])}),
              write_packet(queue, 3, bytes));
    // The next packet is the shown frame 3
    queue.release(3);
    ASSERT_EQ(1u, svt_multiview_packet_frames(queue.get(), 1, &bytes));
    EXPECT_EQ(8u, bytes);
    EXPECT_EQ(std::vector<MultiviewPacketBuffer>({kCarrier}),
              packet_buffers(queue, 1));

    Queue alt_ref;
    alt_ref.put({{8, 0, false, 10, true}, {4, 0, false, 5}, {1, 0, true, 3}});
    ASSERT_EQ(3u, svt_multiview_packet_frames(alt_ref.get(), 1, &bytes));
    EXPECT_EQ(24u, bytes);
    EXPECT_EQ(std::vector<MultiviewPacketBuffer>({kReleased, kKept, kCarrier}),
              packet_buffers(alt_ref, 3));
}

// A packet also ends with a frame whose buffer is flagged SVT_BUFFERFLAG_EOS,
// and holds at most the whole queue
TEST(MultiviewPacketTest, EndOfStreamAndFullQueue) {
    for (uint8_t num_views = 1; num_views <= 2; num_views++) {
        Queue queue;
        queue.put({{4, 0, false, 10, false, false, true}, {4, 1, false, 7}});
        uint32_t bytes = 0;
        EXPECT_EQ(1u,
                  svt_multiview_packet_frames(queue.get(), num_views, &bytes));
        EXPECT_EQ(12u, bytes);

        Queue full(4, 2);
        for (uint32_t pos = 0; pos < 4; pos++)
            full.put(pos, {8 + pos, 0, false, 1});
        EXPECT_EQ(4u,
                  svt_multiview_packet_frames(full.get(), num_views, &bytes));
        EXPECT_EQ(12u, bytes);
    }
}

/* A random-access mini-GOP of 2 hierarchical levels after a key frame, coded
 * as time instants 0, 4 (hidden), 2 (hidden), 1, 3, with 1 to 4 views: the
 * packets of the single-view stream, of time instants {0}, {4, 2, 1} and {3},
 * with one temporal unit per time instant. The view-0 buffers of 4 and 2 are
 * kept and get the packet information of their instants, the last buffer of
 * each packet gets that of its shown instant. */
TEST(MultiviewPacketTest, MiniGop) {
    const Frame instants[] = {{0, 0, true, 9},
                              {4, 0, false, 8},
                              {2, 0, false, 5},
                              {1, 0, true, 2, false, true},
                              {3, 0, true, 3, false, true}};
    for (uint8_t num_views = 1; num_views <= 4; num_views++) {
        SCOPED_TRACE(static_cast<int>(num_views));
        Queue queue(32, 29);
        uint32_t pos = 0;
        for (const Frame& instant : instants) {
            for (uint8_t view = 0; view < num_views; view++) {
                Frame frame = instant;
                frame.view = view;
                queue.put(pos++, frame);
            }
        }
        // The time instants of each packet
        const std::vector<int64_t> packets[] = {{0}, {4, 2, 1}, {3}};
        for (const std::vector<int64_t>& packet : packets) {
            uint32_t bytes = 0;
            const uint32_t frames =
                svt_multiview_packet_frames(queue.get(), num_views, &bytes);
            ASSERT_EQ(packet.size() * num_views, frames);
            // The SSE of view v is 1 << v: an instant has (1 << N) - 1
            for (uint32_t i = 0; i < frames; i++)
                queue.buffer(i).luma_sse = uint64_t{1} << (i % num_views);
            svt_multiview_merge_packet_info(queue.get(), frames);
            uint32_t first = 0;
            for (int64_t t : packet) {
                const uint32_t count =
                    svt_multiview_instant_frames(queue.get(), frames, first);
                EXPECT_EQ(static_cast<uint32_t>(num_views), count);
                const bool hidden = t == 4 || t == 2;
                for (uint32_t v = 0; v < count; v++) {
                    SCOPED_TRACE(testing::Message() << t << " " << v);
                    const uint32_t i = first + v;
                    EXPECT_EQ(t, queue.buffer(i).pts);
                    const bool represents = hidden ? v == 0 : v == count - 1;
                    EXPECT_EQ(represents ? (1u << num_views) - 1 : 1u << v,
                              queue.buffer(i).luma_sse);
                    MultiviewPacketBuffer buffer = kReleased;
                    if (i == frames - 1)
                        buffer = kCarrier;
                    else if (hidden && v == 0)
                        buffer = kKept;
                    EXPECT_EQ(
                        buffer,
                        svt_multiview_packet_buffer(queue.get(), frames, i));
                }
                first += count;
            }
            EXPECT_EQ(frames, first);
            queue.release(frames);
        }
    }
}

// A time instant has at most SVT_AV2_MAX_NUM_VIEWS frames
TEST(MultiviewPacketTest, InstantOfMostViews) {
    Queue queue(16, 12);
    for (uint32_t pos = 0; pos < 10; pos++) {
        queue.put(pos,
                  {7, static_cast<uint8_t>(pos < 8 ? pos : 7), pos == 9, 1});
    }
    EXPECT_EQ(static_cast<uint32_t>(SVT_AV2_MAX_NUM_VIEWS),
              svt_multiview_instant_frames(queue.get(), 10, 0));
    EXPECT_EQ(2u, svt_multiview_instant_frames(queue.get(), 10, 8));
}

/* End-of-stream lookahead: the call that brings a frame whose packet makes
 * the time instants output so far reach the number of time instants of the
 * stream emits the EOS packet too. Every time instant is counted once, by its
 * last view, with the hidden instant output after it (has_show_existing). */
TEST(MultiviewPacketTest, EosLookahead) {
    // 2 views, 2 time instants, instant 0 output: the end comes with (1, v1)
    Queue two(8, 6);
    EXPECT_FALSE(svt_multiview_eos_after_input(
        two.get(), two.index(0), 0, true, false, 2, 1, 2));
    two.put(0, {1, 0, true, 3});
    EXPECT_TRUE(svt_multiview_eos_after_input(
        two.get(), two.index(1), 1, true, false, 2, 1, 2));
    // Before the end, or a stream that is longer
    EXPECT_FALSE(svt_multiview_eos_after_input(
        two.get(), two.index(1), 1, true, false, 2, 0, 2));
    EXPECT_FALSE(svt_multiview_eos_after_input(
        two.get(), two.index(1), 1, true, false, 2, 1, 3));

    // The mini-GOP 4 (hidden), 2 (hidden), 1, 3 after instant 0: 5 instants
    for (uint8_t num_views = 1; num_views <= 2; num_views++) {
        SCOPED_TRACE(static_cast<int>(num_views));
        const uint8_t last = num_views - 1;
        Queue queue(16, 13);
        uint32_t pos = 0;
        for (uint64_t t : {4, 2}) {
            for (uint8_t view = 0; view < num_views; view++) {
                EXPECT_FALSE(svt_multiview_eos_after_input(queue.get(),
                                                           queue.index(pos),
                                                           view,
                                                           false,
                                                           false,
                                                           num_views,
                                                           1,
                                                           5));
                queue.put(pos++, {t, view, false, 4});
            }
        }
        if (num_views > 1) {
            EXPECT_FALSE(svt_multiview_eos_after_input(
                queue.get(), queue.index(pos), 0, true, true, num_views, 1, 5));
            queue.put(pos++, {1, 0, true, 4, false, true});
        }
        // Instants 1 and 2 are output: 3 of 5
        EXPECT_FALSE(svt_multiview_eos_after_input(
            queue.get(), queue.index(pos), last, true, true, num_views, 1, 5));
        EXPECT_TRUE(svt_multiview_eos_after_input(
            queue.get(), queue.index(pos), last, true, true, num_views, 1, 3));
        queue.put(pos++, {1, last, true, 4, false, true});
        queue.release(pos);
        pos = 0;
        if (num_views > 1) {
            EXPECT_FALSE(svt_multiview_eos_after_input(
                queue.get(), queue.index(pos), 0, true, true, num_views, 3, 5));
            queue.put(pos++, {3, 0, true, 4, false, true});
        }
        // Instants 3 and 4 are output: the end
        EXPECT_TRUE(svt_multiview_eos_after_input(
            queue.get(), queue.index(pos), last, true, true, num_views, 3, 5));
    }
}

TEST(MultiviewPacketInfoTest, Instant) {
    for (bool ends_packet : {false, true}) {
        SvtBufferHeaderType buffers[3] = {
            make_buffer(0), make_buffer(1), make_buffer(2)};
        const SvtBufferHeaderType before[3] = {
            buffers[0], buffers[1], buffers[2]};
        SvtBufferHeaderType* views[3] = {&buffers[0], &buffers[1], &buffers[2]};
        svt_multiview_merge_instant_info(views, 3, ends_packet);

        // The shown instant is represented by the buffer of the last view,
        // which carries the packet; a hidden one by the buffer of view 0
        const int instant = ends_packet ? 2 : 0;
        SvtBufferHeaderType expected = before[instant];
        expected.pic_type = SVT_AV2_INTRA_ONLY_PICTURE;
        expected.temporal_layer_index = 1;
        expected.qp = 10;
        expected.avg_qp = 20;
        expected.luma_sse = 1000 + 2000 + 4000;
        expected.cb_sse = 100 + 200 + 400;
        expected.cr_sse = 10 + 20 + 40;
        expected.luma_ssim = (0.5 + 0.625 + 0.75) / 3;
        expected.cb_ssim = (0.25 + 0.375 + 0.5) / 3;
        expected.cr_ssim = (0 + 0.125 + 0.25) / 3;
        for (int v = 0; v < 3; v++) {
            expect_same(v == instant ? expected : before[v], buffers[v]);
        }
    }
}

TEST(MultiviewPacketInfoTest, SingleViewIsUnchanged) {
    for (bool ends_packet : {false, true}) {
        SvtBufferHeaderType buffer = make_buffer(1);
        const SvtBufferHeaderType before = buffer;
        SvtBufferHeaderType* views[1] = {&buffer};
        svt_multiview_merge_instant_info(views, 1, ends_packet);
        expect_same(before, buffer);
    }
}

}  // namespace
