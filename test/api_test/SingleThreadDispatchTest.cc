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

#include "svt_av2_enc.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#if CONFIG_SINGLE_THREAD_KERNEL
#include "enc_dec_results.h"
#include "enc_handle.h"
#include "initial_rc_process.h"
#include "kernel_dispatch.h"
#include "pic_manager_process.h"
#include "pcs.h"
#endif

namespace {

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 64;
constexpr uint32_t kHierarchicalLevels = 4;
constexpr uint32_t kMiniGopSize = 1U << kHierarchicalLevels;
constexpr uint32_t kShorterThanMiniGop = 7;
// Kernel set for the preset-0 stress case. Pinned (rather than
// SVT_CPU_FLAGS_ALL) so the run time does not depend on which runner picks the
// test up; "up to AVX2" is what every x86-64 CI machine has and is the same
// mask the library's --asm avx2 setting resolves to. The C kernels alone made
// the two encodes several times slower than the per-test budget allows.
#ifdef ARCH_X86_64
constexpr uint64_t kStressCaseCpuFlags = (SVT_CPU_FLAGS_AVX2 << 1) - 1;
#else
constexpr uint64_t kStressCaseCpuFlags = SVT_CPU_FLAGS_ALL;
#endif

class TestVideoSource {
  public:
    TestVideoSource()
        : luma_(kWidth * kHeight),
          cb_(kWidth * kHeight / 4),
          cr_(kWidth * kHeight / 4) {
        frame_.luma = luma_.data();
        frame_.cb = cb_.data();
        frame_.cr = cr_.data();
        frame_.y_stride = kWidth;
        frame_.cb_stride = kWidth / 2;
        frame_.cr_stride = kWidth / 2;
    }

    SvtIOFormat *GetFrame(uint32_t frame_index, bool zero_input = false) {
        if (zero_input) {
            std::fill(luma_.begin(), luma_.end(), 0);
            std::fill(cb_.begin(), cb_.end(), 0);
            std::fill(cr_.begin(), cr_.end(), 0);
            return &frame_;
        }
        for (size_t i = 0; i < luma_.size(); ++i)
            luma_[i] = static_cast<uint8_t>(
                (13 * i + 29 * frame_index + 17 * (i / kWidth)) & 0xff);
        for (size_t i = 0; i < cb_.size(); ++i) {
            cb_[i] =
                static_cast<uint8_t>((7 * i + 11 * frame_index + 53) & 0xff);
            cr_[i] =
                static_cast<uint8_t>((5 * i + 19 * frame_index + 101) & 0xff);
        }
        return &frame_;
    }

    uint32_t frame_size() const {
        return static_cast<uint32_t>(luma_.size() + cb_.size() + cr_.size());
    }

  private:
    std::vector<uint8_t> luma_;
    std::vector<uint8_t> cb_;
    std::vector<uint8_t> cr_;
    SvtIOFormat frame_{};
};

class EncoderInstance {
  public:
    ~EncoderInstance() {
        if (initialized_)
            svt_av2_enc_deinit(handle_);
        if (handle_)
            svt_av2_enc_deinit_handle(handle_);
    }

    SvtComponentType **handle_address() {
        return &handle_;
    }

    SvtComponentType *handle() const {
        return handle_;
    }

    void MarkInitialized() {
        initialized_ = true;
    }

    void Shutdown() {
        ShutdownExpecting(SVT_ErrorNone);
    }

    void ShutdownExpecting(SvtErrorType expected_status) {
        EXPECT_EQ(expected_status, svt_av2_enc_deinit(handle_));
        initialized_ = false;
        const SvtErrorType status = svt_av2_enc_deinit_handle(handle_);
        handle_ = nullptr;
        ASSERT_EQ(SVT_ErrorNone, status);
    }

  private:
    SvtComponentType *handle_ = nullptr;
    bool initialized_ = false;
};

struct EncodeCase {
    EncodeCase(PredStructure prediction_structure, uint32_t frames)
        : pred_structure(prediction_structure), frame_count(frames) {
    }

    PredStructure pred_structure;
    uint32_t frame_count;
    uint32_t hierarchical_levels = kHierarchicalLevels;
    uint8_t enc_mode = 13;
    uint8_t rate_control_mode = SVT_AV2_RC_MODE_CQP_OR_CRF;
    uint32_t qp = 32;
    uint8_t enable_tf = 0;
    bool enable_overlays = false;
    uint32_t scene_change_detection = 0;
    uint8_t screen_content_mode = 0;
    bool enable_dg = false;
    uint32_t look_ahead_distance = 0;
    int32_t intra_period_length = -1;
    bool drain_during_send = true;
    bool zero_input = false;
    uint64_t use_cpu_flags = SVT_CPU_FLAGS_ALL;
    const char *name = nullptr;
};

EncodeCase MakeStressCase(const char *name, PredStructure pred_structure,
                          uint32_t frame_count, uint32_t hierarchical_levels,
                          uint8_t enc_mode, uint8_t rate_control_mode,
                          uint8_t enable_tf, bool enable_overlays,
                          uint32_t scene_change_detection,
                          uint8_t screen_content_mode, bool enable_dg,
                          uint32_t look_ahead_distance, bool drain_during_send,
                          uint64_t use_cpu_flags = SVT_CPU_FLAGS_ALL) {
    EncodeCase test_case{pred_structure, frame_count};
    test_case.hierarchical_levels = hierarchical_levels;
    test_case.enc_mode = enc_mode;
    test_case.rate_control_mode = rate_control_mode;
    test_case.enable_tf = enable_tf;
    test_case.enable_overlays = enable_overlays;
    test_case.scene_change_detection = scene_change_detection;
    test_case.screen_content_mode = screen_content_mode;
    test_case.enable_dg = enable_dg;
    test_case.look_ahead_distance = look_ahead_distance;
    test_case.intra_period_length = pred_structure == RANDOM_ACCESS ? 31 : -1;
    test_case.drain_during_send = drain_during_send;
    test_case.use_cpu_flags = use_cpu_flags;
    test_case.name = name;
    return test_case;
}

EncodeCase MakeRaMultiMiniGopEosCase() {
    EncodeCase test_case = MakeStressCase("RaHl4FastMultiMiniGopEos",
                                          RANDOM_ACCESS,
                                          22,
                                          4,
                                          11,
                                          SVT_AV2_RC_MODE_CQP_OR_CRF,
                                          0,
                                          false,
                                          0,
                                          0,
                                          false,
                                          0,
                                          true);
    test_case.zero_input = true;
    test_case.qp = 140;
    return test_case;
}

void ConfigureEncoder(EncoderInstance *encoder, PredStructure pred_structure,
                      uint32_t level_of_parallelism, bool recon_enabled = false,
                      const EncodeCase *encode_case = nullptr,
                      uint32_t tile_rows = 0, uint32_t tile_columns = 0) {
    SvtAv2EncConfiguration config{};
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_init_handle(encoder->handle_address(), &config));

    config.source_width = kWidth;
    config.source_height = kHeight;
    config.frame_rate_numerator = 30;
    config.frame_rate_denominator = 1;
    const EncodeCase default_case{pred_structure, 0};
    const EncodeCase &settings = encode_case ? *encode_case : default_case;

    config.encoder_bit_depth = 8;
    config.encoder_color_format = SVT_YUV420;
    config.use_cpu_flags = settings.use_cpu_flags;
    config.enc_mode = settings.enc_mode;
    config.tune = 1;
    config.intra_period_length = settings.intra_period_length;
    config.hierarchical_levels = settings.hierarchical_levels;
    config.pred_structure = pred_structure;
    config.rate_control_mode = settings.rate_control_mode;
    if (settings.rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF)
        config.target_bit_rate = 200000;
    config.qp = settings.qp;
    config.look_ahead_distance = settings.look_ahead_distance;
    config.recode_loop = 0;
    config.enable_tf = settings.enable_tf;
    config.enable_overlays = settings.enable_overlays;
    config.scene_change_detection = settings.scene_change_detection;
    config.screen_content_mode = settings.screen_content_mode;
    config.enable_dg = settings.enable_dg;
    config.level_of_parallelism = level_of_parallelism;
    config.recon_enabled = recon_enabled;
    config.tile_rows = tile_rows;
    config.tile_columns = tile_columns;

    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_set_parameter(encoder->handle(), &config));
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(encoder->handle()));
    encoder->MarkInitialized();
}

SvtBufferHeaderType MakeInput(TestVideoSource *source, uint32_t frame_index,
                              bool zero_input = false) {
    SvtBufferHeaderType input{};
    input.size = sizeof(input);
    input.p_buffer =
        reinterpret_cast<uint8_t *>(source->GetFrame(frame_index, zero_input));
    input.n_filled_len = source->frame_size();
    input.pts = frame_index;
    input.pic_type = SVT_AV2_INVALID_PICTURE;
    return input;
}

void AppendPacket(const SvtBufferHeaderType &packet,
                  std::vector<uint8_t> *output) {
    if (packet.n_filled_len > 0) {
        output->insert(output->end(),
                       packet.p_buffer,
                       packet.p_buffer + packet.n_filled_len);
    }
}

void Encode(const EncodeCase &test_case, uint32_t level_of_parallelism,
            std::vector<uint8_t> *output) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             test_case.pred_structure,
                                             level_of_parallelism,
                                             /*recon_enabled=*/false,
                                             &test_case));

    TestVideoSource source;
    for (uint32_t frame_index = 0; frame_index < test_case.frame_count;
         ++frame_index) {
        SvtBufferHeaderType input =
            MakeInput(&source, frame_index, test_case.zero_input);
        ASSERT_EQ(SVT_ErrorNone,
                  svt_av2_enc_send_picture(encoder.handle(), &input));

        if (!test_case.drain_during_send)
            continue;

        if (test_case.pred_structure == LOW_DELAY) {
            SvtBufferHeaderType *packet = nullptr;
            const SvtErrorType status = svt_av2_enc_get_packet(
                encoder.handle(), &packet, /*pic_send_done=*/0);
            if (status != SVT_ErrorNone && packet)
                svt_av2_enc_release_out_buffer(&packet);
            ASSERT_EQ(SVT_ErrorNone, status);
            ASSERT_NE(nullptr, packet);
            EXPECT_EQ(0U, packet->flags & SVT_BUFFERFLAG_EOS);
            AppendPacket(*packet, output);
            svt_av2_enc_release_out_buffer(&packet);
        } else {
            for (;;) {
                SvtBufferHeaderType *packet = nullptr;
                const SvtErrorType status = svt_av2_enc_get_packet(
                    encoder.handle(), &packet, /*pic_send_done=*/0);
                if (status == SVT_NoErrorEmptyQueue) {
                    if (packet)
                        svt_av2_enc_release_out_buffer(&packet);
                    break;
                }
                if (status != SVT_ErrorNone && packet)
                    svt_av2_enc_release_out_buffer(&packet);
                ASSERT_EQ(SVT_ErrorNone, status);
                ASSERT_NE(nullptr, packet);
                EXPECT_EQ(0U, packet->flags & SVT_BUFFERFLAG_EOS);
                AppendPacket(*packet, output);
                svt_av2_enc_release_out_buffer(&packet);
            }
        }
    }

    SvtBufferHeaderType eos{};
    eos.size = sizeof(eos);
    eos.flags = SVT_BUFFERFLAG_EOS;
    eos.pic_type = SVT_AV2_INVALID_PICTURE;
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_send_picture(encoder.handle(), &eos));

    bool received_eos = false;
    while (!received_eos) {
        SvtBufferHeaderType *packet = nullptr;
        const SvtErrorType status = svt_av2_enc_get_packet(
            encoder.handle(), &packet, /*pic_send_done=*/1);
        if (status != SVT_ErrorNone && packet)
            svt_av2_enc_release_out_buffer(&packet);
        ASSERT_EQ(SVT_ErrorNone, status);
        ASSERT_NE(nullptr, packet);
        AppendPacket(*packet, output);
        received_eos = (packet->flags & SVT_BUFFERFLAG_EOS) != 0;
        svt_av2_enc_release_out_buffer(&packet);
    }

    EXPECT_TRUE(received_eos);
    encoder.Shutdown();
}

class SingleThreadDispatchTest : public ::testing::TestWithParam<EncodeCase> {};

TEST_P(SingleThreadDispatchTest, Lp1MatchesLp2Output) {
    std::vector<uint8_t> lp1_output;
    std::vector<uint8_t> lp2_output;

    ASSERT_NO_FATAL_FAILURE(Encode(GetParam(), 1, &lp1_output));
    ASSERT_NO_FATAL_FAILURE(Encode(GetParam(), 2, &lp2_output));

    if (GetParam().frame_count > 0) {
        ASSERT_FALSE(lp1_output.empty());
        ASSERT_FALSE(lp2_output.empty());
    }
    EXPECT_EQ(lp1_output, lp2_output);
}

TEST(SingleThreadStressTest, VbrCompletesWithLp1AndLp2) {
    const EncodeCase test_case = MakeStressCase("RaHl4MediumVbrTfDynamicGop",
                                                RANDOM_ACCESS,
                                                33,
                                                4,
                                                6,
                                                SVT_AV2_RC_MODE_VBR,
                                                1,
                                                false,
                                                0,
                                                0,
                                                true,
                                                16,
                                                false);
    std::vector<uint8_t> lp1_output;
    std::vector<uint8_t> lp2_output;

    ASSERT_NO_FATAL_FAILURE(Encode(test_case, 1, &lp1_output));
    ASSERT_NO_FATAL_FAILURE(Encode(test_case, 2, &lp2_output));
    EXPECT_FALSE(lp1_output.empty());
    EXPECT_FALSE(lp2_output.empty());
}

#if CONFIG_SINGLE_THREAD_KERNEL
EncHandle *GetPrivateHandle(const EncoderInstance &encoder) {
    return static_cast<EncHandle *>(encoder.handle()->p_component_private);
}

class ExhaustedPool {
  public:
    explicit ExhaustedPool(SystemResource *resource,
                           uint32_t leave_available = 0)
        : ExhaustedPool(resource->empty_queue, leave_available) {
    }

    explicit ExhaustedPool(MuxingQueue *queue, uint32_t leave_available = 0)
        : queue_(queue->object_queue) {
        EXPECT_LE(leave_available, queue_->current_count);
        const uint32_t reserve_count = queue_->current_count - leave_available;
        for (uint32_t count = 0; count < reserve_count; ++count) {
            EXPECT_NE(nullptr, queue_->array_ptr[queue_->head_index]);
            entries_.push_back(queue_->array_ptr[queue_->head_index]);
            queue_->array_ptr[queue_->head_index] = nullptr;
            queue_->head_index =
                (queue_->head_index + 1) % queue_->buffer_total_count;
            --queue_->current_count;
        }
    }

    ~ExhaustedPool() {
        Restore();
    }

    bool empty() const {
        return entries_.empty();
    }

    size_t size() const {
        return entries_.size();
    }

    void Restore() {
        for (void *entry : entries_) {
            EXPECT_EQ(nullptr, queue_->array_ptr[queue_->tail_index]);
            queue_->array_ptr[queue_->tail_index] = entry;
            queue_->tail_index =
                (queue_->tail_index + 1) % queue_->buffer_total_count;
            ++queue_->current_count;
        }
        entries_.clear();
    }

  private:
    CircularBuffer *queue_;
    std::vector<void *> entries_;
};

void ExpectWorkerHandles(const EncHandle &handle, bool present) {
    if (present) {
        EXPECT_NE(nullptr, handle.resource_coordination_thread_handle);
        EXPECT_NE(nullptr, handle.picture_analysis_thread_handle_array);
        EXPECT_NE(nullptr, handle.picture_decision_thread_handle);
        EXPECT_NE(nullptr, handle.motion_estimation_thread_handle_array);
        EXPECT_NE(nullptr, handle.initial_rate_control_thread_handle);
        EXPECT_NE(nullptr, handle.source_based_operations_thread_handle_array);
        EXPECT_NE(nullptr, handle.tpl_disp_thread_handle_array);
        EXPECT_NE(nullptr, handle.picture_manager_thread_handle);
        EXPECT_NE(nullptr, handle.rate_control_thread_handle);
        EXPECT_NE(nullptr,
                  handle.mode_decision_configuration_thread_handle_array);
        EXPECT_NE(nullptr, handle.enc_dec_thread_handle_array);
        EXPECT_NE(nullptr, handle.dlf_thread_handle_array);
        EXPECT_NE(nullptr, handle.cdef_thread_handle_array);
        EXPECT_NE(nullptr, handle.rest_thread_handle_array);
        EXPECT_NE(nullptr, handle.entropy_coding_thread_handle_array);
        EXPECT_NE(nullptr, handle.packetization_thread_handle);
    } else {
        EXPECT_EQ(nullptr, handle.resource_coordination_thread_handle);
        EXPECT_EQ(nullptr, handle.picture_analysis_thread_handle_array);
        EXPECT_EQ(nullptr, handle.picture_decision_thread_handle);
        EXPECT_EQ(nullptr, handle.motion_estimation_thread_handle_array);
        EXPECT_EQ(nullptr, handle.initial_rate_control_thread_handle);
        EXPECT_EQ(nullptr, handle.source_based_operations_thread_handle_array);
        EXPECT_EQ(nullptr, handle.tpl_disp_thread_handle_array);
        EXPECT_EQ(nullptr, handle.picture_manager_thread_handle);
        EXPECT_EQ(nullptr, handle.rate_control_thread_handle);
        EXPECT_EQ(nullptr,
                  handle.mode_decision_configuration_thread_handle_array);
        EXPECT_EQ(nullptr, handle.enc_dec_thread_handle_array);
        EXPECT_EQ(nullptr, handle.dlf_thread_handle_array);
        EXPECT_EQ(nullptr, handle.cdef_thread_handle_array);
        EXPECT_EQ(nullptr, handle.rest_thread_handle_array);
        EXPECT_EQ(nullptr, handle.entropy_coding_thread_handle_array);
        EXPECT_EQ(nullptr, handle.packetization_thread_handle);
    }
}

TEST(SingleThreadActivationTest, Lp1HasOrderedDispatcherAndNoWorkers) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, RANDOM_ACCESS, /*level_of_parallelism=*/1));

    const EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->input_cmd_resource_ptr);
    ASSERT_TRUE(
        handle->input_cmd_resource_ptr->empty_queue->single_thread_mode);
    const SvtKernelDispatcher *dispatcher =
        handle->input_cmd_resource_ptr->empty_queue->dispatcher;
    ASSERT_NE(nullptr, dispatcher);

    constexpr std::array<const char *, 16> kExpectedKernelNames = {
        "Resource Coordination",
        "Picture Analysis",
        "Picture Decision",
        "ME",
        "Initial RC",
        "Source Ops",
        "TPL",
        "Picture Manager",
        "RC",
        "MD Config",
        "EncDec",
        "DLF",
        "CDEF",
        "Restoration",
        "EC",
        "Packetization"};
    ASSERT_EQ(kExpectedKernelNames.size(), dispatcher->num_kernels);
    for (size_t index = 0; index < kExpectedKernelNames.size(); ++index)
        EXPECT_STREQ(kExpectedKernelNames[index],
                     dispatcher->kernels[index].name);

    ExpectWorkerHandles(*handle, false);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, Lp2HasWorkersAndNoDispatcher) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, RANDOM_ACCESS, /*level_of_parallelism=*/2));

    const EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->input_cmd_resource_ptr);
    EXPECT_FALSE(
        handle->input_cmd_resource_ptr->empty_queue->single_thread_mode);
    EXPECT_EQ(nullptr, handle->input_cmd_resource_ptr->empty_queue->dispatcher);
    EXPECT_EQ(0U, handle->kernel_dispatcher.num_kernels);
    ExpectWorkerHandles(*handle, true);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     ExhaustedInputCommandPoolDoesNotEnterPipelineOrMutateState) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, RANDOM_ACCESS, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    MuxingQueue *const command_queue =
        handle->input_cmd_resource_ptr->empty_queue;
    ASSERT_NE(nullptr, command_queue);
    ASSERT_NE(nullptr, command_queue->object_queue);
    const bool original_single_thread_mode = command_queue->single_thread_mode;
    SvtKernelDispatcher *const original_dispatcher = command_queue->dispatcher;
    const uint32_t head_index = command_queue->object_queue->head_index;
    void *const original_entry =
        command_queue->object_queue->array_ptr[head_index];

    command_queue->single_thread_mode = true;
    command_queue->dispatcher = nullptr;
    command_queue->object_queue->array_ptr[head_index] = nullptr;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_send_picture(encoder.handle(), &input));
    EXPECT_FALSE(handle->frame_received);
    EXPECT_FALSE(handle->eos_received);
    EXPECT_FALSE(handle->eos_sent);

    command_queue->object_queue->array_ptr[head_index] = original_entry;
    command_queue->dispatcher = original_dispatcher;
    command_queue->single_thread_mode = original_single_thread_mode;
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, ExhaustedInputCommandPoolDoesNotRecordEos) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, RANDOM_ACCESS, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    MuxingQueue *const command_queue =
        handle->input_cmd_resource_ptr->empty_queue;
    ASSERT_NE(nullptr, command_queue);
    ASSERT_NE(nullptr, command_queue->object_queue);
    const bool original_single_thread_mode = command_queue->single_thread_mode;
    SvtKernelDispatcher *const original_dispatcher = command_queue->dispatcher;
    const uint32_t head_index = command_queue->object_queue->head_index;
    void *const original_entry =
        command_queue->object_queue->array_ptr[head_index];

    command_queue->single_thread_mode = true;
    command_queue->dispatcher = nullptr;
    command_queue->object_queue->array_ptr[head_index] = nullptr;

    SvtBufferHeaderType eos{};
    eos.size = sizeof(eos);
    eos.flags = SVT_BUFFERFLAG_EOS;
    eos.pic_type = SVT_AV2_INVALID_PICTURE;
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_send_picture(encoder.handle(), &eos));
    EXPECT_FALSE(handle->frame_received);
    EXPECT_FALSE(handle->eos_received);
    EXPECT_FALSE(handle->eos_sent);

    command_queue->object_queue->array_ptr[head_index] = original_entry;
    command_queue->dispatcher = original_dispatcher;
    command_queue->single_thread_mode = original_single_thread_mode;
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, ImplicitEosDuringDeinitCompletes) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(encoder.handle(), &input));
    encoder.Shutdown();
}

SvtErrorType FailDispatchedCommand(void *) {
    return SVT_ErrorMax;
}

SvtKernelDesc *FindKernel(EncHandle *handle, const char *name) {
    for (uint32_t index = 0; index < handle->kernel_dispatcher.num_kernels;
         ++index) {
        SvtKernelDesc *kernel = &handle->kernel_dispatcher.kernels[index];
        if (std::string(kernel->name) == name)
            return kernel;
    }
    return nullptr;
}

using OutputResourceSelector = SystemResource *(*)(EncHandle *);

SystemResource *DlfOutputResource(EncHandle *handle) {
    return handle->dlf_results_resource_ptr;
}

SystemResource *CdefOutputResource(EncHandle *handle) {
    return handle->cdef_results_resource_ptr;
}

SystemResource *RestOutputResource(EncHandle *handle) {
    return handle->rest_results_resource_ptr;
}

SystemResource *EntropyOutputResource(EncHandle *handle) {
    return handle->entropy_coding_results_resource_ptr;
}

PictureControlSet *GetQueuedStagePcs(EncHandle *handle,
                                     const char *stage_name) {
    SystemResource *input_resource = nullptr;
    ObjectWrapper *pcs_wrapper = nullptr;
    const std::string stage(stage_name);
    if (stage == "DLF") {
        input_resource = handle->enc_dec_results_resource_ptr;
    } else if (stage == "CDEF") {
        input_resource = handle->dlf_results_resource_ptr;
    } else if (stage == "Restoration") {
        input_resource = handle->cdef_results_resource_ptr;
    } else if (stage == "EC") {
        input_resource = handle->rest_results_resource_ptr;
    }
    if (!input_resource)
        return nullptr;

    Fifo *const input_fifo =
        input_resource->full_queue->process_fifo_ptr_array[0];
    if (!input_fifo || !input_fifo->first_ptr)
        return nullptr;
    if (stage == "DLF") {
        pcs_wrapper =
            static_cast<EncDecResults *>(input_fifo->first_ptr->object_ptr)
                ->pcs_wrapper;
    } else if (stage == "CDEF") {
        pcs_wrapper =
            static_cast<DlfResults *>(input_fifo->first_ptr->object_ptr)
                ->pcs_wrapper;
    } else if (stage == "Restoration") {
        pcs_wrapper =
            static_cast<CdefResults *>(input_fifo->first_ptr->object_ptr)
                ->pcs_wrapper;
    } else {
        pcs_wrapper =
            static_cast<RestResults *>(input_fifo->first_ptr->object_ptr)
                ->pcs_wrapper;
    }
    return static_cast<PictureControlSet *>(pcs_wrapper->object_ptr);
}

void ExpectStageOutputReservationRetry(const char *stage_name,
                                       OutputResourceSelector select_resource) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    SvtKernelDesc *kernel = FindKernel(handle, stage_name);
    ASSERT_NE(nullptr, kernel);
    SvtKernelIterFn const original_iter = kernel->iter_fn;
    kernel->iter_fn = FailDispatchedCommand;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    const SvtErrorType send_status =
        svt_av2_enc_send_picture(encoder.handle(), &input);
    kernel->iter_fn = original_iter;
    ASSERT_EQ(SVT_ErrorMax, send_status);

    PictureControlSet *const pcs = GetQueuedStagePcs(handle, stage_name);
    ASSERT_NE(nullptr, pcs);
    const uint32_t cdef_count_before = pcs->tot_seg_searched_cdef;
    const uint32_t rest_count_before = pcs->tot_seg_searched_rest;
    const bool entropy_reset_before = pcs->entropy_coding_pic_reset_flag;

    SystemResource *resource = select_resource(handle);
    ASSERT_NE(nullptr, resource);
    CircularBuffer *const empty_queue = resource->empty_queue->object_queue;
    ASSERT_NE(nullptr, empty_queue);
    const uint32_t available_before = empty_queue->current_count;
    ASSERT_GT(available_before, 0U);

    ExhaustedPool exhausted(resource);
    ASSERT_FALSE(exhausted.empty());
    ASSERT_EQ(0U, empty_queue->current_count);

    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    EXPECT_EQ(0U, empty_queue->current_count);
    EXPECT_EQ(cdef_count_before, pcs->tot_seg_searched_cdef);
    EXPECT_EQ(rest_count_before, pcs->tot_seg_searched_rest);
    EXPECT_EQ(entropy_reset_before, pcs->entropy_coding_pic_reset_flag);

    exhausted.Restore();
    EXPECT_EQ(available_before, empty_queue->current_count);
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);
    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     ClosedLoopStagesRetryAfterOutputReservationFailure) {
    ExpectStageOutputReservationRetry("DLF", DlfOutputResource);
    ExpectStageOutputReservationRetry("CDEF", CdefOutputResource);
    ExpectStageOutputReservationRetry("Restoration", RestOutputResource);
    ExpectStageOutputReservationRetry("EC", EntropyOutputResource);
}

enum class TipReservationTarget { kEntropy, kRecon, kPictureDemux };

void ExpectTipReservationRetry(TipReservationTarget target) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             LOW_DELAY,
                                             /*level_of_parallelism=*/1,
                                             /*recon_enabled=*/true));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    SvtKernelDesc *ec_kernel = FindKernel(handle, "EC");
    ASSERT_NE(nullptr, ec_kernel);
    SvtKernelIterFn const original_iter = ec_kernel->iter_fn;
    ec_kernel->iter_fn = FailDispatchedCommand;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    const SvtErrorType send_status =
        svt_av2_enc_send_picture(encoder.handle(), &input);
    ec_kernel->iter_fn = original_iter;
    ASSERT_EQ(SVT_ErrorMax, send_status);

    Fifo *const ec_input_fifo = handle->rest_results_resource_ptr->full_queue
                                    ->process_fifo_ptr_array[0];
    ASSERT_NE(nullptr, ec_input_fifo);
    ASSERT_NE(nullptr, ec_input_fifo->first_ptr);
    auto *rest_results =
        static_cast<RestResults *>(ec_input_fifo->first_ptr->object_ptr);
    ASSERT_NE(nullptr, rest_results);
    auto *pcs =
        static_cast<PictureControlSet *>(rest_results->pcs_wrapper->object_ptr);
    ASSERT_NE(nullptr, pcs);
    ASSERT_TRUE(pcs->ppcs->av2_cm->seq_params.enable_tip);
    ASSERT_TRUE(pcs->ppcs->is_ref);

    SystemResource *const entropy_resource =
        handle->entropy_coding_results_resource_ptr;
    SystemResource *const recon_resource =
        handle->output_recon_buffer_resource_ptr;
    SystemResource *const demux_resource =
        handle->picture_demux_results_resource_ptr;
    ASSERT_NE(nullptr, entropy_resource);
    ASSERT_NE(nullptr, recon_resource);
    ASSERT_NE(nullptr, demux_resource);

    CircularBuffer *const entropy_queue =
        entropy_resource->empty_queue->object_queue;
    CircularBuffer *const recon_queue =
        recon_resource->empty_queue->object_queue;
    CircularBuffer *const demux_queue =
        demux_resource->empty_queue->object_queue;
    const uint32_t entropy_before = entropy_queue->current_count;
    const uint32_t recon_before = recon_queue->current_count;
    const uint32_t demux_before = demux_queue->current_count;
    ASSERT_GT(entropy_before, 0U);
    ASSERT_GT(recon_before, 0U);
    ASSERT_GT(demux_before, 0U);

    SystemResource *target_resource = nullptr;
    switch (target) {
    case TipReservationTarget::kEntropy:
        target_resource = entropy_resource;
        break;
    case TipReservationTarget::kRecon: target_resource = recon_resource; break;
    case TipReservationTarget::kPictureDemux:
        target_resource = demux_resource;
        break;
    }
    ASSERT_NE(nullptr, target_resource);
    ExhaustedPool exhausted(target_resource);
    ASSERT_FALSE(exhausted.empty());

    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    EXPECT_EQ(target == TipReservationTarget::kEntropy ? 0U : entropy_before,
              entropy_queue->current_count);
    EXPECT_EQ(target == TipReservationTarget::kRecon ? 0U : recon_before,
              recon_queue->current_count);
    EXPECT_EQ(target == TipReservationTarget::kPictureDemux ? 0U : demux_before,
              demux_queue->current_count);

    exhausted.Restore();
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);
    EXPECT_EQ(entropy_before, entropy_queue->current_count);
    EXPECT_EQ(demux_before, demux_queue->current_count);
    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);

    std::vector<uint8_t> recon_storage(kWidth * kHeight * 3 / 2);
    SvtBufferHeaderType recon{};
    recon.size = sizeof(recon);
    recon.p_buffer = recon_storage.data();
    recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
    EXPECT_EQ(SVT_ErrorNone, svt_av2_get_recon(encoder.handle(), &recon));
    EXPECT_EQ(recon_before, recon_queue->current_count);
    recon = {};
    recon.size = sizeof(recon);
    recon.p_buffer = recon_storage.data();
    recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_get_recon(encoder.handle(), &recon));
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, TipFinalTileReservationsRetryIndependently) {
    ExpectTipReservationRetry(TipReservationTarget::kEntropy);
    ExpectTipReservationRetry(TipReservationTarget::kRecon);
    ExpectTipReservationRetry(TipReservationTarget::kPictureDemux);
}

enum class RestorationReservationTarget { kRecon, kPictureDemux };

void ExpectNonTipRestorationReservationRetry(
    RestorationReservationTarget target) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             LOW_DELAY,
                                             /*level_of_parallelism=*/1,
                                             /*recon_enabled=*/true));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    SvtKernelDesc *rest_kernel = FindKernel(handle, "Restoration");
    ASSERT_NE(nullptr, rest_kernel);
    SvtKernelIterFn const original_iter = rest_kernel->iter_fn;
    rest_kernel->iter_fn = FailDispatchedCommand;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    const SvtErrorType send_status =
        svt_av2_enc_send_picture(encoder.handle(), &input);
    rest_kernel->iter_fn = original_iter;
    ASSERT_EQ(SVT_ErrorMax, send_status);

    PictureControlSet *const pcs = GetQueuedStagePcs(handle, "Restoration");
    ASSERT_NE(nullptr, pcs);
    pcs->ppcs->av2_cm->seq_params.enable_tip = 0;
    ASSERT_TRUE(pcs->ppcs->is_ref);
    ASSERT_FALSE(pcs->ppcs->is_alt_ref);

    SystemResource *const rest_resource = handle->rest_results_resource_ptr;
    SystemResource *const recon_resource =
        handle->output_recon_buffer_resource_ptr;
    SystemResource *const demux_resource =
        handle->picture_demux_results_resource_ptr;
    CircularBuffer *const rest_queue = rest_resource->empty_queue->object_queue;
    CircularBuffer *const recon_queue =
        recon_resource->empty_queue->object_queue;
    CircularBuffer *const demux_queue =
        demux_resource->empty_queue->object_queue;
    const uint32_t rest_before = rest_queue->current_count;
    const uint32_t recon_before = recon_queue->current_count;
    const uint32_t demux_before = demux_queue->current_count;
    const uint32_t rest_count_before = pcs->tot_seg_searched_rest;
    ASSERT_GT(rest_before, 0U);
    ASSERT_GT(recon_before, 0U);
    ASSERT_GT(demux_before, 0U);

    SystemResource *const target_resource =
        target == RestorationReservationTarget::kRecon ? recon_resource
                                                       : demux_resource;
    ExhaustedPool exhausted(target_resource);
    ASSERT_FALSE(exhausted.empty());

    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    EXPECT_EQ(rest_before, rest_queue->current_count);
    EXPECT_EQ(
        target == RestorationReservationTarget::kRecon ? 0U : recon_before,
        recon_queue->current_count);
    EXPECT_EQ(target == RestorationReservationTarget::kPictureDemux
                  ? 0U
                  : demux_before,
              demux_queue->current_count);
    EXPECT_EQ(rest_count_before, pcs->tot_seg_searched_rest);

    exhausted.Restore();
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);
    EXPECT_EQ(rest_before, rest_queue->current_count);
    EXPECT_EQ(demux_before, demux_queue->current_count);
    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);

    std::vector<uint8_t> recon_storage(kWidth * kHeight * 3 / 2);
    SvtBufferHeaderType recon{};
    recon.size = sizeof(recon);
    recon.p_buffer = recon_storage.data();
    recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
    EXPECT_EQ(SVT_ErrorNone, svt_av2_get_recon(encoder.handle(), &recon));
    EXPECT_EQ(recon_before, recon_queue->current_count);
    recon = {};
    recon.size = sizeof(recon);
    recon.p_buffer = recon_storage.data();
    recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_get_recon(encoder.handle(), &recon));
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     NonTipRestorationReservationsRetryIndependently) {
    ExpectNonTipRestorationReservationRetry(
        RestorationReservationTarget::kRecon);
    ExpectNonTipRestorationReservationRetry(
        RestorationReservationTarget::kPictureDemux);
}

TEST(SingleThreadActivationTest,
     MaxConfiguredTilePoolCoversRestorationReservationBound) {
    constexpr uint32_t kTileRowsLog2 = 6;
    constexpr uint32_t kTileColumnsLog2 = 1;
    constexpr uint32_t kConfiguredTileCount = 128;

    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             LOW_DELAY,
                                             /*level_of_parallelism=*/1,
                                             /*recon_enabled=*/false,
                                             /*encode_case=*/nullptr,
                                             kTileRowsLog2,
                                             kTileColumnsLog2));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_EQ(kConfiguredTileCount,
              handle->rest_results_resource_ptr->object_total_count);

    SvtKernelDesc *rest_kernel = FindKernel(handle, "Restoration");
    ASSERT_NE(nullptr, rest_kernel);
    SvtKernelIterFn const original_iter = rest_kernel->iter_fn;
    rest_kernel->iter_fn = FailDispatchedCommand;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    const SvtErrorType send_status =
        svt_av2_enc_send_picture(encoder.handle(), &input);
    rest_kernel->iter_fn = original_iter;
    ASSERT_EQ(SVT_ErrorMax, send_status);

    Fifo *const rest_input_fifo = handle->cdef_results_resource_ptr->full_queue
                                      ->process_fifo_ptr_array[0];
    ASSERT_NE(nullptr, rest_input_fifo);
    ASSERT_NE(nullptr, rest_input_fifo->first_ptr);
    auto *cdef_results =
        static_cast<CdefResults *>(rest_input_fifo->first_ptr->object_ptr);
    ASSERT_NE(nullptr, cdef_results);
    auto *pcs =
        static_cast<PictureControlSet *>(cdef_results->pcs_wrapper->object_ptr);
    ASSERT_NE(nullptr, pcs);
    const uint32_t actual_tile_count = pcs->ppcs->av1_cm->tiles_info.tile_rows *
                                       pcs->ppcs->av1_cm->tiles_info.tile_cols;
    ASSERT_EQ(1U, actual_tile_count);

    SystemResource *const resource = handle->rest_results_resource_ptr;
    CircularBuffer *const empty_queue = resource->empty_queue->object_queue;
    ASSERT_EQ(kConfiguredTileCount, empty_queue->current_count);
    ExhaustedPool exhausted(resource);
    ASSERT_EQ(kConfiguredTileCount, exhausted.size());

    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    EXPECT_EQ(0U, empty_queue->current_count);

    exhausted.Restore();
    EXPECT_EQ(kConfiguredTileCount, empty_queue->current_count);
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, DispatchFailureAfterPostKeepsCommittedState) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, RANDOM_ACCESS, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_EQ(16U, handle->kernel_dispatcher.num_kernels);

    SvtKernelIterFn const original_iter =
        handle->kernel_dispatcher.kernels[0].iter_fn;
    handle->kernel_dispatcher.kernels[0].iter_fn = FailDispatchedCommand;

    SvtBufferHeaderType eos{};
    eos.size = sizeof(eos);
    eos.flags = SVT_BUFFERFLAG_EOS;
    eos.pic_type = SVT_AV2_INVALID_PICTURE;
    EXPECT_EQ(SVT_ErrorMax, svt_av2_enc_send_picture(encoder.handle(), &eos));
    EXPECT_TRUE(handle->frame_received);
    EXPECT_TRUE(handle->eos_received);
    EXPECT_FALSE(handle->eos_sent);

    handle->kernel_dispatcher.kernels[0].iter_fn = original_iter;
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     ExhaustedOutputStreamPoolRetriesWithoutLosingPacketizationInput) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->output_stream_buffer_resource_ptr);

    MuxingQueue *const output_queue =
        handle->output_stream_buffer_resource_ptr->empty_queue;
    ASSERT_NE(nullptr, output_queue);
    ASSERT_NE(nullptr, output_queue->object_queue);
    const uint32_t head_index = output_queue->object_queue->head_index;
    const uint32_t current_count = output_queue->object_queue->current_count;
    void *const original_entry =
        output_queue->object_queue->array_ptr[head_index];
    output_queue->object_queue->array_ptr[head_index] = nullptr;

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_send_picture(encoder.handle(), &input));

    output_queue->object_queue->array_ptr[head_index] = original_entry;
    output_queue->object_queue->head_index = head_index;
    output_queue->object_queue->current_count = current_count;

    SvtBufferHeaderType *packet = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);

    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     ExhaustedInitialRateControlOutputRetriesCompletedInputOnce) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->initial_rate_control_context_ptr);
    auto *context = static_cast<InitialRateControlContext *>(
        handle->initial_rate_control_context_ptr->priv);
    ASSERT_NE(nullptr, context);

    ExhaustedPool exhausted(
        context->initialrate_control_results_output_fifo_ptr->queue_ptr);
    ASSERT_FALSE(exhausted.empty());

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    ASSERT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_send_picture(encoder.handle(), &input));

    exhausted.Restore();

    SvtBufferHeaderType *packet = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);

    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     ExhaustedPictureManagerOutputRetriesAppliedEventOnce) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->picture_manager_context_ptr);
    auto *context = static_cast<PictureManagerContext *>(
        handle->picture_manager_context_ptr->priv);
    ASSERT_NE(nullptr, context);

    ExhaustedPool exhausted(
        context->picture_manager_output_fifo_ptr->queue_ptr);
    ASSERT_FALSE(exhausted.empty());

    TestVideoSource source;
    SvtBufferHeaderType input = MakeInput(&source, 0);
    ASSERT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_send_picture(encoder.handle(), &input));

    exhausted.Restore();

    SvtBufferHeaderType *packet = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);

    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    EXPECT_EQ(nullptr, packet);
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest,
     LateEosReservationRetriesBeforeCommittingFinalPacket) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_GT(handle->kernel_dispatcher.num_kernels, 0U);

    TestVideoSource source;
    SvtBufferHeaderType first_input = MakeInput(&source, 0);
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(encoder.handle(), &first_input));

    SvtBufferHeaderType *held_packet = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &held_packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, held_packet);
    ASSERT_EQ(0U, held_packet->flags & SVT_BUFFERFLAG_EOS);

    SvtKernelDesc &packetization_kernel =
        handle->kernel_dispatcher
            .kernels[handle->kernel_dispatcher.num_kernels - 1];
    ASSERT_STREQ("Packetization", packetization_kernel.name);
    SvtKernelIterFn const packetization_iter = packetization_kernel.iter_fn;
    packetization_kernel.iter_fn = FailDispatchedCommand;

    SvtBufferHeaderType final_input = MakeInput(&source, 1);
    const SvtErrorType final_input_status =
        svt_av2_enc_send_picture(encoder.handle(), &final_input);
    packetization_kernel.iter_fn = packetization_iter;
    ASSERT_EQ(SVT_ErrorMax, final_input_status);

    class ScopedOutputReservations {
      public:
        explicit ScopedOutputReservations(CircularBuffer *queue)
            : queue_(queue) {
            const uint32_t count = queue_->current_count;
            for (uint32_t index = 0; index < count; ++index) {
                ObjectWrapper *wrapper = static_cast<ObjectWrapper *>(
                    queue_->array_ptr[queue_->head_index]);
                if (!wrapper) {
                    valid_ = false;
                    return;
                }
                wrappers_.push_back(wrapper);
                queue_->array_ptr[queue_->head_index] = nullptr;
                queue_->head_index =
                    (queue_->head_index + 1) % queue_->buffer_total_count;
                --queue_->current_count;
            }
        }

        ~ScopedOutputReservations() {
            Restore();
        }

        bool valid() const {
            return valid_;
        }

        void Restore() {
            for (ObjectWrapper *wrapper : wrappers_) {
                if (queue_->array_ptr[queue_->tail_index]) {
                    valid_ = false;
                    return;
                }
                queue_->array_ptr[queue_->tail_index] = wrapper;
                queue_->tail_index =
                    (queue_->tail_index + 1) % queue_->buffer_total_count;
                ++queue_->current_count;
            }
            wrappers_.clear();
        }

      private:
        CircularBuffer *queue_;
        bool valid_ = true;
        std::vector<ObjectWrapper *> wrappers_;
    };

    CircularBuffer *const output_queue =
        handle->output_stream_buffer_resource_ptr->empty_queue->object_queue;
    ASSERT_NE(nullptr, output_queue);
    ASSERT_GT(output_queue->current_count, 0U);
    ScopedOutputReservations exhausted(output_queue);
    ASSERT_TRUE(exhausted.valid());

    EncodeContext *const enc_ctx = handle->scs_instance->enc_ctx;
    enc_ctx->terminating_sequence_flag_received = true;
    enc_ctx->terminating_picture_number = 1;
    handle->eos_received = true;

    svt_av2_enc_release_out_buffer(&held_packet);
    ASSERT_EQ(SVT_ErrorInsufficientResources,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &held_packet,
                                     /*pic_send_done=*/1));
    EXPECT_EQ(nullptr, held_packet);
    EXPECT_EQ(1U, handle->scs_instance->enc_ctx->total_number_of_shown_frames);

    exhausted.Restore();

    SvtBufferHeaderType *packet = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/1));
    ASSERT_NE(nullptr, packet);
    EXPECT_EQ(0U, packet->flags & SVT_BUFFERFLAG_EOS);
    EXPECT_GT(packet->n_filled_len, 0U);
    svt_av2_enc_release_out_buffer(&packet);

    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/1));
    ASSERT_NE(nullptr, packet);
    EXPECT_NE(0U, packet->flags & SVT_BUFFERFLAG_EOS);
    EXPECT_EQ(0U, packet->n_filled_len);
    svt_av2_enc_release_out_buffer(&packet);

    EXPECT_EQ(SVT_NoErrorEmptyQueue,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/1));
    EXPECT_EQ(nullptr, packet);
    for (uint32_t index = 0; index < SV1_REF_FRAMES; ++index) {
        EXPECT_FALSE(enc_ctx->pd_dpb[index]->is_valid);
        EXPECT_EQ(nullptr, enc_ctx->pd_dpb[index]->input_object_ptr);
    }
    for (uint32_t index = 0; index < enc_ctx->ref_pic_list_length; ++index) {
        EXPECT_EQ(nullptr, enc_ctx->ref_pic_list[index]->reference_object_ptr);
        EXPECT_FALSE(enc_ctx->ref_pic_list[index]->reference_available);
    }
    encoder.Shutdown();
}

TEST(SingleThreadActivationTest, GetPacketDrainsQueuedOutputBeforePumping) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(
        ConfigureEncoder(&encoder, LOW_DELAY, /*level_of_parallelism=*/1));

    TestVideoSource source;
    SvtErrorType send_status = SVT_ErrorNone;
    uint32_t frame_index = 0;
    for (; frame_index < 128 && send_status == SVT_ErrorNone; ++frame_index) {
        SvtBufferHeaderType input = MakeInput(&source, frame_index);
        send_status = svt_av2_enc_send_picture(encoder.handle(), &input);
    }
    ASSERT_EQ(SVT_ErrorInsufficientResources, send_status);

    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_get_packet(encoder.handle(),
                                     &packet,
                                     /*pic_send_done=*/0));
    ASSERT_NE(nullptr, packet);
    svt_av2_enc_release_out_buffer(&packet);

    encoder.ShutdownExpecting(SVT_ErrorInsufficientResources);
}

TEST(SingleThreadActivationTest, GetReconDrainsQueuedOutputBeforePumping) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             LOW_DELAY,
                                             /*level_of_parallelism=*/1,
                                             /*recon_enabled=*/true));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);

    TestVideoSource source;
    SvtErrorType send_status = SVT_ErrorNone;
    uint32_t frame_index = 0;
    for (; frame_index < 128 && send_status == SVT_ErrorNone; ++frame_index) {
        SvtBufferHeaderType input = MakeInput(&source, frame_index);
        send_status = svt_av2_enc_send_picture(encoder.handle(), &input);
        if (send_status == SVT_ErrorNone) {
            SvtBufferHeaderType *packet = nullptr;
            ASSERT_EQ(SVT_ErrorNone,
                      svt_av2_enc_get_packet(encoder.handle(),
                                             &packet,
                                             /*pic_send_done=*/0));
            ASSERT_NE(nullptr, packet);
            svt_av2_enc_release_out_buffer(&packet);
        }
    }
    ASSERT_EQ(SVT_ErrorInsufficientResources, send_status);
    ASSERT_NE(nullptr,
              handle->output_recon_buffer_consumer_fifo_ptr->first_ptr);

    std::vector<uint8_t> recon_storage(kWidth * kHeight * 3 / 2);
    SvtBufferHeaderType recon{};
    recon.size = sizeof(recon);
    recon.p_buffer = recon_storage.data();
    recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
    EXPECT_EQ(SVT_ErrorNone, svt_av2_get_recon(encoder.handle(), &recon));

    encoder.ShutdownExpecting(SVT_ErrorInsufficientResources);
}

TEST(SingleThreadActivationTest, ReconPoolCoversReturnedParentsAndDrains) {
    EncoderInstance encoder;
    ASSERT_NO_FATAL_FAILURE(ConfigureEncoder(&encoder,
                                             RANDOM_ACCESS,
                                             /*level_of_parallelism=*/1,
                                             /*recon_enabled=*/true));
    EncHandle *handle = GetPrivateHandle(encoder);
    ASSERT_NE(nullptr, handle);
    ASSERT_NE(nullptr, handle->output_recon_buffer_resource_ptr);
    ASSERT_GE(handle->output_recon_buffer_resource_ptr->object_total_count,
              handle->scs_instance->scs->picture_control_set_pool_init_count);

    TestVideoSource source;
    for (uint32_t frame_index = 0; frame_index < kMiniGopSize; ++frame_index) {
        SvtBufferHeaderType input = MakeInput(&source, frame_index);
        ASSERT_EQ(SVT_ErrorNone,
                  svt_av2_enc_send_picture(encoder.handle(), &input));
    }

    SvtBufferHeaderType eos{};
    eos.size = sizeof(eos);
    eos.flags = SVT_BUFFERFLAG_EOS;
    eos.pic_type = SVT_AV2_INVALID_PICTURE;
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_send_picture(encoder.handle(), &eos));

    bool packet_eos = false;
    while (!packet_eos) {
        SvtBufferHeaderType *packet = nullptr;
        ASSERT_EQ(SVT_ErrorNone,
                  svt_av2_enc_get_packet(encoder.handle(),
                                         &packet,
                                         /*pic_send_done=*/1));
        ASSERT_NE(nullptr, packet);
        packet_eos = (packet->flags & SVT_BUFFERFLAG_EOS) != 0;
        svt_av2_enc_release_out_buffer(&packet);
    }

    std::vector<uint8_t> recon_storage(kWidth * kHeight * 3 / 2);
    uint32_t recon_frames = 0;
    bool recon_eos = false;
    while (!recon_eos) {
        SvtBufferHeaderType recon{};
        recon.size = sizeof(recon);
        recon.p_buffer = recon_storage.data();
        recon.n_alloc_len = static_cast<uint32_t>(recon_storage.size());
        const SvtErrorType status = svt_av2_get_recon(encoder.handle(), &recon);
        ASSERT_EQ(SVT_ErrorNone, status);
        recon_eos = (recon.flags & SVT_BUFFERFLAG_EOS) != 0;
        if (!recon_eos)
            ++recon_frames;
    }
    EXPECT_GT(recon_frames, 0U);
    EXPECT_LE(recon_frames, kMiniGopSize);
    encoder.Shutdown();
}
#endif  // CONFIG_SINGLE_THREAD_KERNEL

std::string CaseName(const ::testing::TestParamInfo<EncodeCase> &info) {
    if (info.param.name)
        return info.param.name;

    const char *prediction_structure =
        info.param.pred_structure == LOW_DELAY ? "LowDelay" : "RandomAccess";
    const char *length = nullptr;
    switch (info.param.frame_count) {
    case 0: length = "EosOnly"; break;
    case 1: length = "OneFrame"; break;
    case kShorterThanMiniGop: length = "ShorterThanMiniGop"; break;
    case kMiniGopSize: length = "ExactMiniGop"; break;
    default: length = "Other"; break;
    }
    return std::string(prediction_structure) + length;
}

// No overlays or scene change detection: they are rejected (not supported yet)
INSTANTIATE_TEST_SUITE_P(
    CurrentEncoderBehavior, SingleThreadDispatchTest,
    ::testing::Values(EncodeCase{LOW_DELAY, 0}, EncodeCase{LOW_DELAY, 1},
                      EncodeCase{LOW_DELAY, kShorterThanMiniGop},
                      EncodeCase{LOW_DELAY, kMiniGopSize},
                      EncodeCase{RANDOM_ACCESS, 0},
                      EncodeCase{RANDOM_ACCESS, 1},
                      EncodeCase{RANDOM_ACCESS, kShorterThanMiniGop},
                      EncodeCase{RANDOM_ACCESS, kMiniGopSize},
                      MakeStressCase("RaHl3SlowCrfTf", RANDOM_ACCESS, 9, 3, 0,
                                     SVT_AV2_RC_MODE_CQP_OR_CRF, 1, false, 0, 0,
                                     true, 16, true, kStressCaseCpuFlags),
                      MakeStressCase("RaHl4FastScreenContent", RANDOM_ACCESS, 7,
                                     4, 11, SVT_AV2_RC_MODE_CQP_OR_CRF, 0,
                                     false, 0, 1, false, 0, true),
                      MakeRaMultiMiniGopEosCase(),
                      MakeStressCase("LowDelayHl3FastDelayedDrain", LOW_DELAY,
                                     17, 3, 11, SVT_AV2_RC_MODE_CQP_OR_CRF, 0,
                                     false, 0, 0, false, 0, false),
                      MakeStressCase("LowDelayFlatCbr", LOW_DELAY, 17, 0, 11,
                                     SVT_AV2_RC_MODE_CBR, 0, false, 0, 0, false,
                                     0, true)),
    CaseName);

}  // namespace
