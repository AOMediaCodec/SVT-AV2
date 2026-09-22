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

#include <cstdint>
#include <string>
#include <vector>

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

    SvtIOFormat *GetFrame(uint32_t frame_index) {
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
        ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_deinit(handle_));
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
    PredStructure pred_structure;
    uint32_t frame_count;
};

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
    SvtAv2EncConfiguration config{};
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_init_handle(encoder.handle_address(), &config));

    config.source_width = kWidth;
    config.source_height = kHeight;
    config.frame_rate_numerator = 30;
    config.frame_rate_denominator = 1;
    config.encoder_bit_depth = 8;
    config.encoder_color_format = SVT_YUV420;
    config.enc_mode = 13;
    config.tune = 1;
    config.intra_period_length = -1;
    config.hierarchical_levels = kHierarchicalLevels;
    config.pred_structure = test_case.pred_structure;
    config.rate_control_mode = SVT_AV2_RC_MODE_CQP_OR_CRF;
    config.qp = 32;
    config.look_ahead_distance = 0;
    config.recode_loop = 0;
    config.enable_tf = 0;
    config.enable_overlays = false;
    config.scene_change_detection = 0;
    config.level_of_parallelism = level_of_parallelism;

    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_set_parameter(encoder.handle(), &config));
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(encoder.handle()));
    encoder.MarkInitialized();

    TestVideoSource source;
    for (uint32_t frame_index = 0; frame_index < test_case.frame_count;
         ++frame_index) {
        SvtBufferHeaderType input{};
        input.size = sizeof(input);
        input.p_buffer =
            reinterpret_cast<uint8_t *>(source.GetFrame(frame_index));
        input.n_filled_len = source.frame_size();
        input.pts = frame_index;
        input.pic_type = SVT_AV2_INVALID_PICTURE;
        ASSERT_EQ(SVT_ErrorNone,
                  svt_av2_enc_send_picture(encoder.handle(), &input));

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

std::string CaseName(const ::testing::TestParamInfo<EncodeCase> &info) {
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
                      EncodeCase{RANDOM_ACCESS, kMiniGopSize}),
    CaseName);

}  // namespace
