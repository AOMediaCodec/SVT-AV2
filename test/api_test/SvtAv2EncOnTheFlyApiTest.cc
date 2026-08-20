/*
 * Copyright(c) 2026 Alliance for Open Media. All rights reserved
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
 * @file SvtAv2EncOnTheFlyApiTest.cc
 *
 * @brief A rejected on-the-fly setting change must return SVT_ErrorBadParameter
 *        and leave the stream intact. The regression it guards against latched
 *        EOS instead, deadlocking a sender that keeps sending. Each send loop
 *        runs on a watchdog-guarded worker thread so a regression fails the
 * test instead of hanging the suite.
 *
 *        Ported from SVT-AV1 855872233 (!2698). AV2 bounds an on-the-fly
 * q-index by svt_av2_get_max_config_qindex() (255) rather than 63, and has no
 *        PRESET_CHANGE_EVENT.
 ******************************************************************************/

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include "DummyVideoSource.h"
#include "svt_av2.h"
#include "svt_av2_enc.h"
#include "gtest/gtest.h"

namespace {

constexpr uint32_t kWidth = 320;
constexpr uint32_t kHeight = 240;
// Enough frames after the rejection to exhaust the input buffer pool, so a
// regression actually deadlocks.
constexpr uint32_t kNumFrames = 64;
constexpr uint32_t kRejectFrame = 16;
// Only a genuine deadlock reaches this.
constexpr int kWatchdogSec = 15;
// Above the AV2 ceiling, svt_av2_get_max_config_qindex().
constexpr uint32_t kOutOfRangeQIndex = 300;

/* Filled by the worker, read by the main thread only after it finishes. */
struct LoopResult {
    SvtErrorType reject_rc =
        SVT_ErrorNone;  // rc of the frame carrying the event
    SvtErrorType first_post_reject_bad = SVT_ErrorNone;
    bool all_post_reject_ok = true;  // every frame after reject was accepted
    size_t frames_accepted_after_reject = 0;
    size_t packets = 0;
    bool completed = false;
};

class OnTheFlyRejectTest : public ::testing::Test {
  protected:
    SvtComponentType* enc_{nullptr};
    SvtAv2EncConfiguration cfg_{};
    bool hung_{false};

    void SetUp() override {
        ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init_handle(&enc_, &cfg_));
        cfg_.source_width = kWidth;
        cfg_.source_height = kHeight;
        cfg_.frame_rate_numerator = 30000;
        cfg_.frame_rate_denominator = 1000;
        cfg_.encoder_bit_depth = 8;
        cfg_.encoder_color_format = SVT_YUV420;
        cfg_.enc_mode = 8;
        cfg_.tune = 1;
        cfg_.rtc = true;
        cfg_.intra_period_length = 100;
        cfg_.hierarchical_levels = 0;
        cfg_.pred_structure = LOW_DELAY;
        // on-the-fly TBR change is only valid in Low-Delay CBR
        cfg_.rate_control_mode = SVT_AV2_RC_MODE_CBR;
        cfg_.target_bit_rate = 500000;
        cfg_.look_ahead_distance = 0;
        cfg_.recode_loop = 0;

        ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_set_parameter(enc_, &cfg_));
        ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(enc_));
    }

    void TearDown() override {
        // On a deadlock the worker is still inside the encoder; tearing down
        // here would touch a live, locked instance.
        if (hung_ || !enc_) {
            return;
        }
        svt_av2_enc_deinit(enc_);
        svt_av2_enc_deinit_handle(enc_);
        enc_ = nullptr;
    }

    /* Send kNumFrames, attaching a RATE_CHANGE_EVENT carrying *evt* at
     * kRejectFrame (nullptr = no event), then keep sending and flush.
     * Runs on a worker thread. */
    void run_loop(const SvtAv2RateInfo* evt, LoopResult* out) {
        svt_av2_video_source::DummyVideoSource src(
            IMG_FMT_420, kWidth, kHeight, 8);
        if (src.open_source(0, 0) != SVT_ErrorNone) {
            return;
        }

        SvtBufferHeaderType in_hdr{};
        in_hdr.size = sizeof(SvtBufferHeaderType);

        for (uint32_t fi = 0; fi < kNumFrames; ++fi) {
            SvtIOFormat* frame = src.get_next_frame();
            if (!frame) {
                break;
            }

            // send_picture copies the private-data list, so these need only
            // outlive the call below.
            SvtAv2RateInfo evt_copy{};
            SvtPrivDataNode node{};

            in_hdr.p_buffer = reinterpret_cast<uint8_t*>(frame);
            in_hdr.n_filled_len = src.get_frame_size();
            in_hdr.pts = fi;
            in_hdr.flags = 0;
            in_hdr.pic_type =
                (fi == 0) ? SVT_AV2_KEY_PICTURE : SVT_AV2_INVALID_PICTURE;
            in_hdr.p_app_private = nullptr;

            const bool is_reject_frame = (fi == kRejectFrame && evt != nullptr);
            if (is_reject_frame) {
                evt_copy = *evt;
                node.node_type = RATE_CHANGE_EVENT;
                node.data = &evt_copy;
                node.size = sizeof(SvtAv2RateInfo);
                node.next = nullptr;
                in_hdr.p_app_private = &node;
            }

            const SvtErrorType rc = svt_av2_enc_send_picture(enc_, &in_hdr);

            if (is_reject_frame) {
                out->reject_rc = rc;
            } else if (evt != nullptr && fi > kRejectFrame) {
                if (rc == SVT_ErrorNone) {
                    ++out->frames_accepted_after_reject;
                } else if (out->first_post_reject_bad == SVT_ErrorNone) {
                    out->first_post_reject_bad = rc;
                    out->all_post_reject_ok = false;
                }
            }

            // In low delay get_packet() blocks regardless of the done flag, and
            // only an accepted frame produces a packet. Drain once per accepted
            // frame; draining for a rejected one would block forever.
            if (rc == SVT_ErrorNone) {
                SvtBufferHeaderType* o = nullptr;
                if (svt_av2_enc_get_packet(enc_, &o, 0) == SVT_ErrorNone && o) {
                    if (!(o->flags & SVT_BUFFERFLAG_EOS)) {
                        ++out->packets;
                    }
                    svt_av2_enc_release_out_buffer(&o);
                }
            }
        }

        // Normal end-of-stream and final drain.
        SvtBufferHeaderType eos{};
        eos.size = sizeof(SvtBufferHeaderType);
        eos.flags = SVT_BUFFERFLAG_EOS;
        eos.pic_type = SVT_AV2_INVALID_PICTURE;
        svt_av2_enc_send_picture(enc_, &eos);
        for (;;) {
            SvtBufferHeaderType* o = nullptr;
            const SvtErrorType rc = svt_av2_enc_get_packet(enc_, &o, 1);
            if (rc != SVT_ErrorNone || !o) {
                break;
            }
            const bool is_eos = (o->flags & SVT_BUFFERFLAG_EOS) != 0;
            if (!is_eos) {
                ++out->packets;
            }
            svt_av2_enc_release_out_buffer(&o);
            if (is_eos) {
                break;
            }
        }

        out->completed = true;
    }

    /* Returns true if run_loop() finished in time, false (and marks hung_) if
     * it looks deadlocked. */
    bool run_with_watchdog(const SvtAv2RateInfo* evt, LoopResult* out) {
        std::atomic<bool> done{false};
        std::thread worker([&] {
            run_loop(evt, out);
            done.store(true, std::memory_order_release);
        });

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(kWatchdogSec);
        while (!done.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }

        if (done.load(std::memory_order_acquire)) {
            worker.join();
            return true;
        }
        // Stuck in a blocking encoder call; the worker cannot be joined.
        hung_ = true;
        worker.detach();
        return false;
    }
};

// Above the 100 Mbps cap: rejected even on a valid Low-Delay CBR encoder.
TEST_F(OnTheFlyRejectTest, rejected_out_of_range_bitrate_does_not_deadlock) {
    SvtAv2RateInfo evt{};
    evt.seq_qp = 0;                   // 0 = do not override the q-index
    evt.target_bit_rate = 200000000;  // over the [0, 100000] kbps cap

    LoopResult r{};
    ASSERT_TRUE(run_with_watchdog(&evt, &r))
        << "svt_av2_enc_send_picture deadlocked after a rejected on-the-fly "
           "bitrate change";
    EXPECT_EQ(SVT_ErrorBadParameter, r.reject_rc)
        << "rejected bitrate change should report SVT_ErrorBadParameter";
    EXPECT_TRUE(r.all_post_reject_ok)
        << "stream torn down: a frame after the rejected change returned "
        << r.first_post_reject_bad;
    EXPECT_GT(r.frames_accepted_after_reject, 0u)
        << "no frames accepted after the rejection";
    EXPECT_GT(r.packets, 0u) << "encoder produced no packets";
}

// Above the q-index ceiling: rejected without tearing down the stream.
TEST_F(OnTheFlyRejectTest, rejected_out_of_range_qindex_does_not_deadlock) {
    SvtAv2RateInfo evt{};
    evt.seq_qp = kOutOfRangeQIndex;
    evt.target_bit_rate =
        cfg_.target_bit_rate;  // unchanged: isolate the q-index

    LoopResult r{};
    ASSERT_TRUE(run_with_watchdog(&evt, &r))
        << "svt_av2_enc_send_picture deadlocked after a rejected on-the-fly "
           "q-index change";
    EXPECT_EQ(SVT_ErrorBadParameter, r.reject_rc)
        << "rejected q-index change should report SVT_ErrorBadParameter";
    EXPECT_TRUE(r.all_post_reject_ok)
        << "stream torn down: a frame after the rejected change returned "
        << r.first_post_reject_bad;
    EXPECT_GT(r.frames_accepted_after_reject, 0u)
        << "no frames accepted after the rejection";
    EXPECT_GT(r.packets, 0u) << "encoder produced no packets";
}

// Happy path: guards against over-rejecting a valid change.
TEST_F(OnTheFlyRejectTest, valid_bitrate_change_is_accepted) {
    SvtAv2RateInfo evt{};
    evt.seq_qp = 0;
    evt.target_bit_rate =
        800000;  // in range, different from the configured TBR

    LoopResult r{};
    ASSERT_TRUE(run_with_watchdog(&evt, &r))
        << "encoder did not return for a valid on-the-fly bitrate change";
    EXPECT_EQ(SVT_ErrorNone, r.reject_rc)
        << "valid bitrate change should be accepted";
    EXPECT_TRUE(r.all_post_reject_ok);
    EXPECT_GT(r.packets, 0u) << "encoder produced no packets";
}

}  // namespace
