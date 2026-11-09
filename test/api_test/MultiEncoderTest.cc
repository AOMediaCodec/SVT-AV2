/*
 * Copyright(c) 2025 Meta Platforms, Inc. and affiliates.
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
 * @file MultiEncoderTest.cc
 *
 * @brief SVT-AV2 multi-encoder thread safety test
 *
 * Tests running multiple encoder instances on different threads with RTC
 * configuration to verify thread safety of global state initialization.
 *
 ******************************************************************************/

#include "svt_av2_enc.h"
#include "gtest/gtest.h"
#include "DummyVideoSource.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

using svt_av2_video_source::DummyVideoSource;

namespace {

// Test configuration constants
static constexpr int kNumEncoders = 2;
static constexpr int kWidth = 640;
static constexpr int kHeight = 360;
static constexpr int kNumFrames = 30;
static constexpr int kTargetBitrateKbps = 500;
static constexpr int kFrameRate = 30;
static constexpr int kTimeoutSeconds = 30;

// Global test state
static std::mutex g_log_mutex;
static std::atomic<bool> g_test_failed{false};
static std::atomic<int> g_completed_encoders{0};

// Geometry size configuration for VaryingBlockGeometrySizes test
enum class GeometrySize { SMALL, LARGE };

// The encoders run with level_of_parallelism 1, which runs the encoder kernels
// on the thread that sends the pictures. Mode decision needs more stack than
// the default of secondary threads on macOS (512 KiB), so the encoder threads
// get the stack size the library uses for its own threads on macOS.
class EncoderThread {
  public:
    template <typename F, typename... Args>
    explicit EncoderThread(F &&f, Args &&...args)
        : fn_(new std::function<void()>(
              std::bind(std::forward<F>(f), std::forward<Args>(args)...))) {
#ifdef _WIN32
        handle_ = reinterpret_cast<HANDLE>(
            _beginthreadex(nullptr, kStackSize, &Run, fn_.get(), 0, nullptr));
        started_ = handle_ != nullptr;
#else
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, kStackSize);
        started_ = pthread_create(&thread_, &attr, &Run, fn_.get()) == 0;
        pthread_attr_destroy(&attr);
#endif
        EXPECT_TRUE(started_) << "Failed to create an encoder thread";
    }
    EncoderThread(EncoderThread &&other) noexcept
        : fn_(std::move(other.fn_)), started_(other.started_) {
#ifdef _WIN32
        handle_ = other.handle_;
#else
        thread_ = other.thread_;
#endif
        other.started_ = false;
    }
    EncoderThread(const EncoderThread &) = delete;
    EncoderThread &operator=(const EncoderThread &) = delete;
    ~EncoderThread() {
        join();
    }

    bool joinable() const {
        return started_;
    }
    void join() {
        if (!started_) {
            return;
        }
#ifdef _WIN32
        WaitForSingleObject(handle_, INFINITE);
        CloseHandle(handle_);
#else
        pthread_join(thread_, nullptr);
#endif
        started_ = false;
    }

  private:
    static constexpr size_t kStackSize = 4 * 1024 * 1024;
#ifdef _WIN32
    static unsigned __stdcall Run(void *arg) {
        (*static_cast<std::function<void()> *>(arg))();
        return 0;
    }
    HANDLE handle_ = nullptr;
#else
    static void *Run(void *arg) {
        (*static_cast<std::function<void()> *>(arg))();
        return nullptr;
    }
    pthread_t thread_{};
#endif
    std::unique_ptr<std::function<void()>> fn_;
    bool started_ = false;
};

/*****************************************************************************
 * Helper Functions
 *****************************************************************************/

// Log an error message thread-safely and set test failure flag
static void log_error(int id, const char *msg, SvtErrorType err) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cerr << "[Encoder " << id << "] " << msg << ": " << err << std::endl;
    g_test_failed = true;
}

// Configure encoder with RTC settings (small block geometry)
// When geometry_size is LARGE, adjusts settings to enable all block partitions
static void configure_encoder(
    SvtAv2EncConfiguration &config,
    GeometrySize geometry_size = GeometrySize::SMALL) {
    // Common settings
    config.screen_content_mode = 0;
    config.fast_decode = 0;
    config.level_of_parallelism = 1;
    config.use_cpu_flags = SVT_CPU_FLAGS_ALL;
    config.recon_enabled = false;
    config.enable_dg = false;

    config.source_width = kWidth;
    config.source_height = kHeight;
    config.resize_mode = RESIZE_NONE;

    config.frame_rate_numerator = kFrameRate;
    config.frame_rate_denominator = 1;

    config.encoder_bit_depth = 8;
    config.encoder_color_format = SVT_YUV420;
    config.profile = SVT_PROFILE_MAIN_420_10_IP0;

    config.look_ahead_distance = 0;
    config.recode_loop = 0;

    if (geometry_size == GeometrySize::SMALL) {
        // Fastest supported preset (11 is mapped to M3), low delay CBR
        config.enc_mode = 11;
        config.tune = 1;
        config.intra_period_length = -1;
        config.hierarchical_levels = 0;
        config.pred_structure = LOW_DELAY;

        config.rate_control_mode = SVT_AV2_RC_MODE_CBR;
        config.target_bit_rate = kTargetBitrateKbps * 1000;
        config.max_qp_allowed = 255;
        config.min_qp_allowed = 4;
    } else {
        // Slow preset, random access
        config.enc_mode = 0;
        config.tune = 0;  // PSNR tune
        config.rtc = false;
        config.intra_period_length = 32;
        config.hierarchical_levels = 4;
        config.pred_structure = RANDOM_ACCESS;

        config.rate_control_mode = SVT_AV2_RC_MODE_CQP_OR_CRF;
        config.qp = 30;
        config.max_qp_allowed = 255;
        config.min_qp_allowed = 1;
    }
}

// Initialize encoder: init_handle -> set_parameter -> init
// Returns true on success, false on failure (logs error and sets g_test_failed)
static bool init_encoder(SvtComponentType **encoder_handle,
                         SvtAv2EncConfiguration *config, int id,
                         GeometrySize geometry_size = GeometrySize::SMALL) {
    SvtErrorType ret = svt_av2_enc_init_handle(encoder_handle, config);
    if (ret != SVT_ErrorNone) {
        log_error(id, "svt_av2_enc_init_handle failed", ret);
        return false;
    }

    configure_encoder(*config, geometry_size);

    ret = svt_av2_enc_set_parameter(*encoder_handle, config);
    if (ret != SVT_ErrorNone) {
        log_error(id, "svt_av2_enc_set_parameter failed", ret);
        svt_av2_enc_deinit_handle(*encoder_handle);
        return false;
    }

    ret = svt_av2_enc_init(*encoder_handle);
    if (ret != SVT_ErrorNone) {
        log_error(id, "svt_av2_enc_init failed", ret);
        svt_av2_enc_deinit_handle(*encoder_handle);
        return false;
    }

    return true;
}

// Shutdown encoder: deinit -> deinit_handle
static void shutdown_encoder(SvtComponentType *encoder_handle) {
    if (encoder_handle) {
        svt_av2_enc_deinit(encoder_handle);
        svt_av2_enc_deinit_handle(encoder_handle);
    }
}

// Encode frames from video source and drain output
// Returns true on success, false on failure
static bool encode_frames(SvtComponentType *encoder_handle,
                          DummyVideoSource &video_source, int num_frames,
                          int id) {
    SvtBufferHeaderType input_header{};
    input_header.size = sizeof(SvtBufferHeaderType);

    // Encode frames
    for (int frame_idx = 0; frame_idx < num_frames && !g_test_failed;
         frame_idx++) {
        SvtIOFormat *frame = video_source.get_next_frame();
        if (!frame) {
            log_error(
                id, "Failed to get frame from video source", SVT_ErrorMax);
            return false;
        }

        input_header.p_buffer = reinterpret_cast<uint8_t *>(frame);
        input_header.n_filled_len = video_source.get_frame_size();
        input_header.pts = frame_idx;
        input_header.flags = 0;
        input_header.pic_type =
            (frame_idx == 0) ? SVT_AV2_KEY_PICTURE : SVT_AV2_INVALID_PICTURE;

        SvtErrorType ret =
            svt_av2_enc_send_picture(encoder_handle, &input_header);
        if (ret != SVT_ErrorNone) {
            log_error(id, "svt_av2_enc_send_picture failed", ret);
            return false;
        }

        // Try to get output (non-blocking)
        SvtBufferHeaderType *output_header = nullptr;
        ret = svt_av2_enc_get_packet(encoder_handle, &output_header, 0);
        if (ret == SVT_ErrorNone && output_header) {
            svt_av2_enc_release_out_buffer(&output_header);
        }
    }

    return !g_test_failed;
}

// Send EOS and drain remaining packets
static void flush_encoder(SvtComponentType *encoder_handle) {
    SvtBufferHeaderType eos_header{};
    eos_header.size = sizeof(SvtBufferHeaderType);
    eos_header.flags = SVT_BUFFERFLAG_EOS;
    eos_header.pic_type = SVT_AV2_INVALID_PICTURE;

    svt_av2_enc_send_picture(encoder_handle, &eos_header);

    // Drain remaining packets
    while (!g_test_failed) {
        SvtBufferHeaderType *output_header = nullptr;
        SvtErrorType ret =
            svt_av2_enc_get_packet(encoder_handle, &output_header, 1);

        if (ret != SVT_ErrorNone) {
            break;
        }

        if (output_header) {
            bool is_eos = (output_header->flags & SVT_BUFFERFLAG_EOS) != 0;
            svt_av2_enc_release_out_buffer(&output_header);
            if (is_eos) {
                break;
            }
        }
    }
}

// Wait for encoder threads to complete with timeout
static void wait_for_completion(std::vector<EncoderThread> &threads,
                                int expected_count) {
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::seconds(kTimeoutSeconds);

    while (g_completed_encoders < expected_count && !g_test_failed) {
        if (std::chrono::steady_clock::now() > deadline) {
            g_test_failed = true;
            std::cerr << "TIMEOUT: Test exceeded " << kTimeoutSeconds
                      << " seconds. Completed: " << g_completed_encoders.load()
                      << "/" << expected_count << std::endl;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    for (auto &t : threads) {
        if (t.joinable()) {
            t.join();
        }
    }
}

// Reset global test state
static void reset_test_state() {
    g_test_failed = false;
    g_completed_encoders = 0;
}

/*****************************************************************************
 * Tests
 *****************************************************************************/

/**
 * @brief Test that multiple encoder instances can run concurrently
 *
 * This test verifies thread safety of the encoder's global state
 * initialization, specifically the RTCD function pointers and
 * block geometry tables which are shared across encoder instances.
 */
TEST(MultiEncoderTest, ConcurrentEncoders) {
    reset_test_state();

    auto encoder_thread = [](int encoder_id) {
        // Each thread has its own video source
        DummyVideoSource video_source(IMG_FMT_420, kWidth, kHeight, 8);
        if (video_source.open_source(0, kNumFrames) != SVT_ErrorNone) {
            log_error(encoder_id, "Failed to open video source", SVT_ErrorMax);
            return;
        }

        SvtComponentType *encoder_handle = nullptr;
        SvtAv2EncConfiguration config{};

        if (!init_encoder(&encoder_handle, &config, encoder_id)) {
            video_source.close_source();
            return;
        }

        if (encode_frames(
                encoder_handle, video_source, kNumFrames, encoder_id)) {
            flush_encoder(encoder_handle);
        }

        shutdown_encoder(encoder_handle);
        video_source.close_source();
        g_completed_encoders++;
    };

    std::vector<EncoderThread> threads;
    for (int i = 0; i < kNumEncoders; i++) {
        threads.emplace_back(encoder_thread, i);
    }

    wait_for_completion(threads, kNumEncoders);

    EXPECT_FALSE(g_test_failed) << "Multi-encoder test failed";
    EXPECT_EQ(g_completed_encoders.load(), kNumEncoders)
        << "Not all encoders completed";
}

/**
 * @brief Test repeated init/deinit cycles with multiple encoders
 *
 * This test verifies that the reference counting for shared resources
 * works correctly across multiple init/deinit cycles.
 */
TEST(MultiEncoderTest, RepeatedInitDeinit) {
    constexpr int kIterations = 5;

    auto encoder_thread = [](int encoder_id) {
        DummyVideoSource video_source(IMG_FMT_420, kWidth, kHeight, 8);
        if (video_source.open_source(0, kNumFrames) != SVT_ErrorNone) {
            log_error(encoder_id, "Failed to open video source", SVT_ErrorMax);
            return;
        }

        SvtComponentType *encoder_handle = nullptr;
        SvtAv2EncConfiguration config{};

        if (!init_encoder(&encoder_handle, &config, encoder_id)) {
            video_source.close_source();
            return;
        }

        if (encode_frames(
                encoder_handle, video_source, kNumFrames, encoder_id)) {
            flush_encoder(encoder_handle);
        }

        shutdown_encoder(encoder_handle);
        video_source.close_source();
        g_completed_encoders++;
    };

    for (int iter = 0; iter < kIterations; iter++) {
        reset_test_state();

        std::vector<EncoderThread> threads;
        for (int i = 0; i < kNumEncoders; i++) {
            threads.emplace_back(encoder_thread, i);
        }

        wait_for_completion(threads, kNumEncoders);

        EXPECT_FALSE(g_test_failed) << "Iteration " << iter << " failed";
        EXPECT_EQ(g_completed_encoders.load(), kNumEncoders)
            << "Iteration " << iter << ": not all encoders completed";
    }
}

/**
 * @brief Test concurrent encoders with unsynchronized recreation
 *
 * This test verifies thread safety when multiple encoder instances
 * are created and destroyed repeatedly at different times (not synchronized).
 * Each thread independently creates, encodes a few frames, destroys,
 * and repeats this cycle multiple times.
 */
TEST(MultiEncoderTest, UnsynchronizedRecreation) {
    reset_test_state();

    constexpr int kCyclesPerThread = 3;
    constexpr int kFramesPerCycle = 5;

    auto cycling_encoder_thread = [=](int thread_id) {
        for (int cycle = 0; cycle < kCyclesPerThread && !g_test_failed;
             cycle++) {
            DummyVideoSource video_source(IMG_FMT_420, kWidth, kHeight, 8);
            if (video_source.open_source(0, kFramesPerCycle) != SVT_ErrorNone) {
                log_error(
                    thread_id, "Failed to open video source", SVT_ErrorMax);
                return;
            }

            SvtComponentType *encoder_handle = nullptr;
            SvtAv2EncConfiguration config{};

            // Add delay to desynchronize threads
            int delay_ms = (thread_id * 7 + cycle * 3) % 50;
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));

            if (!init_encoder(&encoder_handle, &config, thread_id)) {
                video_source.close_source();
                return;
            }

            if (encode_frames(
                    encoder_handle, video_source, kFramesPerCycle, thread_id)) {
                flush_encoder(encoder_handle);
            }

            shutdown_encoder(encoder_handle);
            video_source.close_source();
        }

        g_completed_encoders++;
    };

    std::vector<EncoderThread> threads;
    for (int i = 0; i < kNumEncoders; i++) {
        threads.emplace_back(cycling_encoder_thread, i);
    }

    wait_for_completion(threads, kNumEncoders);

    EXPECT_FALSE(g_test_failed) << "Unsynchronized recreation test failed";
    EXPECT_EQ(g_completed_encoders.load(), kNumEncoders)
        << "Not all encoder threads completed";
}

/**
 * @brief Test concurrent encoders with varying block geometry sizes
 *
 * This test verifies thread safety when encoder instances are created with
 * different configurations that result in different max_block_cnt values.
 * The svt_aom_blk_geom_mds global table is allocated based on max_block_cnt,
 * and if a smaller allocation is used when a larger one is needed, it will
 * cause out-of-bounds access, crash, or hang.
 *
 * Configuration strategy:
 * - GeometrySize::SMALL (enc_mode=11, mapped to M3, low delay CBR)
 * - GeometrySize::LARGE (enc_mode=0)
 */
TEST(MultiEncoderTest, VaryingBlockGeometrySizes) {
    reset_test_state();

    constexpr int kCyclesPerThread = 3;
    constexpr int kFramesPerCycle = 3;

    // Thread that alternates between small and large geometry configurations
    auto varying_geometry_thread = [=](int thread_id) {
        for (int cycle = 0; cycle < kCyclesPerThread && !g_test_failed;
             cycle++) {
            DummyVideoSource video_source(IMG_FMT_420, kWidth, kHeight, 8);
            if (video_source.open_source(0, kFramesPerCycle) != SVT_ErrorNone) {
                log_error(
                    thread_id, "Failed to open video source", SVT_ErrorMax);
                return;
            }

            SvtComponentType *encoder_handle = nullptr;
            SvtAv2EncConfiguration config{};

            // Add delay to desynchronize threads
            int delay_ms = (thread_id * 11 + cycle * 7) % 30;
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));

            // Alternate: even thread_id+cycle -> small, odd -> large
            // This creates interleaved allocation patterns
            GeometrySize geometry = ((thread_id + cycle) % 2 == 0)
                                        ? GeometrySize::SMALL
                                        : GeometrySize::LARGE;

            if (!init_encoder(&encoder_handle, &config, thread_id, geometry)) {
                video_source.close_source();
                return;
            }

            if (encode_frames(
                    encoder_handle, video_source, kFramesPerCycle, thread_id)) {
                flush_encoder(encoder_handle);
            }

            shutdown_encoder(encoder_handle);
            video_source.close_source();
        }

        g_completed_encoders++;
    };

    std::vector<EncoderThread> threads;
    for (int i = 0; i < kNumEncoders; i++) {
        threads.emplace_back(varying_geometry_thread, i);
    }

    wait_for_completion(threads, kNumEncoders);

    EXPECT_FALSE(g_test_failed)
        << "Varying block geometry test failed - possible svt_aom_blk_geom_mds "
           "allocation size mismatch";
    EXPECT_EQ(g_completed_encoders.load(), kNumEncoders)
        << "Not all encoder threads completed";
}

}  // namespace
