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
#include "enc_handle.h"
#include "kernel_dispatch.h"
#endif

namespace {

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 64;
constexpr uint32_t kHierarchicalLevels = 4;
constexpr uint32_t kMiniGopSize = 1U << kHierarchicalLevels;
constexpr uint32_t kShorterThanMiniGop = 7;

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
                      const EncodeCase *encode_case = nullptr) {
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
                                                1,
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

INSTANTIATE_TEST_SUITE_P(
    CurrentEncoderBehavior, SingleThreadDispatchTest,
    ::testing::Values(EncodeCase{LOW_DELAY, 0}, EncodeCase{LOW_DELAY, 1},
                      EncodeCase{LOW_DELAY, kShorterThanMiniGop},
                      EncodeCase{LOW_DELAY, kMiniGopSize},
                      EncodeCase{RANDOM_ACCESS, 0},
                      EncodeCase{RANDOM_ACCESS, 1},
                      EncodeCase{RANDOM_ACCESS, kShorterThanMiniGop},
                      EncodeCase{RANDOM_ACCESS, kMiniGopSize},
                      MakeStressCase("RaHl3SlowCrfTfOverlay", RANDOM_ACCESS, 9,
                                     3, 0, SVT_AV2_RC_MODE_CQP_OR_CRF, 1, true,
                                     1, 0, true, 16, true,
                                     /*use_cpu_flags=*/0),
                      MakeStressCase("RaHl4FastScreenContent", RANDOM_ACCESS, 7,
                                     4, 11, SVT_AV2_RC_MODE_CQP_OR_CRF, 0,
                                     false, 0, 1, false, 0, true),
                      MakeRaMultiMiniGopEosCase(),
                      MakeStressCase("LowDelayHl3FastDelayedDrain", LOW_DELAY,
                                     17, 3, 11, SVT_AV2_RC_MODE_CQP_OR_CRF, 0,
                                     false, 0, 0, false, 0, false)),
    CaseName);

}  // namespace
