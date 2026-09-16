/*
 * Copyright(c) 2019 Netflix, Inc.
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
 * @file SvtAv2E2EParamsTest.cc
 *
 * @brief Implementation of encoder parameter coverage test in E2E test
 *
 * @author Cidana-Edmond
 *
 ******************************************************************************/

#include <map>
#include <cmath>
#include "gtest/gtest.h"
#include "SvtAv2E2EFramework.h"
#include "../api_test/params.h"
#include "RefDecoder.h"
#include "utility.h"

/**
 * @brief SVT-AV2 encoder parameter coverage E2E test
 *
 * Test strategy:
 * Config SVT-AV2 encoder with individual parameter, run the
 * conformance test and analyze the Bitstream to check if the params
 * take effect.
 *
 * Expected result:
 * No error is reported in encoding progress. The reconstructed frame
 * data is same as the output frame from reference decoder.
 *
 * Test coverage:
 * Almost all the encoder parameters except frame_rate_numerator and
 * frame_rate_denominator.
 */

using namespace svt_av2_e2e_test;
using namespace svt_av2_e2e_test_vector;
using std::map;
using std::stoul;
using std::string;
using std::to_string;

/** AV2's QP config fields (min_qp_allowed/max_qp_allowed) are already
 *  expressed directly in q-index units (0-255), unlike legacy AV1 where
 *  QP (0-63) needed conversion to q-index via a lookup table. So this is
 *  now just an identity passthrough. */
static uint32_t get_qp(const int16_t qindex) {
    return static_cast<uint32_t>(qindex);
}

/* clang-format off */
static const std::vector<EncTestSetting> default_enc_settings = {
    // test intra period length
    {"IntraPeriodTest1", {{"IntraPeriod", "3"}}, default_test_vectors},

    // test different qp
    {"QpTest1",
     {{"RateControlMode", "0"}, {"QP", "80"}}, default_test_vectors},
    {"QpTest2",
     {{"RateControlMode", "0"}, {"QP", "128"}}, default_test_vectors},
    {"QpTest3",
     {{"RateControlMode", "0"}, {"QP", "176"}}, default_test_vectors},

    // test rc mode {2, 3}, with {1Mbps, 0.75Mbps, 0.5Mbps} setting with
    // 480p
    {"RcTest4",
     {{"RateControlMode", "1"}, {"TargetBitRate", "1000000"}},
     res_480p_test_vectors},
    {"RcTest5",
     {{"RateControlMode", "1"}, {"TargetBitRate", "750000"}},
     res_480p_test_vectors},
    {"RcTest6",
     {{"RateControlMode", "1"}, {"TargetBitRate", "500000"}},
     res_480p_test_vectors},

    // test high bitrate with big min_qp, or low bitrate with small max_qp
    {"RcQpTest4",
     {{"RateControlMode", "1"}, {"TargetBitRate", "1000000"}, {"MinQpAllowed", "80"}},
     res_480p_test_vectors},
    {"RcQpTest5",
     {{"RateControlMode", "1"}, {"TargetBitRate", "500000"}, {"MaxQpAllowed", "200"}},
     res_480p_test_vectors},
    {"RcQpTest6",
     {{"RateControlMode", "1"}, {"TargetBitRate", "750000"}, {"MaxQpAllowed", "200"}, {"MinQpAllowed", "80"}},
     res_480p_test_vectors},
};
/* clang-format on */

class CodingOptionTest : public SvtAv2E2ETestFramework {
  public:
    void config_test() override {
        enable_recon = true;
        enable_decoder = true;
        enable_analyzer = true;
        enable_config = true;
        SvtAv2E2ETestFramework::config_test();
    }

    void post_process() override {
        if (refer_dec_) {
            RefDecoder::StreamInfo *stream_info = refer_dec_->get_stream_info();
            validate_enc_setting(stream_info);
        }
    }

  protected:
    void validate_enc_setting(RefDecoder::StreamInfo *stream_info) {
        SvtAv2EncConfiguration *config = &av1enc_ctx_.enc_params;

        // check profile, level and tier
        EXPECT_EQ(config->profile, stream_info->profile)
            << "config profile: " << config->profile << "got "
            << stream_info->profile;

        // Verify bit depth
        EXPECT_EQ(config->encoder_bit_depth, stream_info->bit_depth)
            << "config bitdepth: " << config->encoder_bit_depth << " got "
            << stream_info->bit_depth;

        // verify the color format
        EXPECT_EQ(config->encoder_color_format,
                  setup_video_format(stream_info->format))
            << "color format is mismatch";

        if (config->intra_period_length > 0) {
            EXPECT_EQ(config->intra_period_length,
                      stream_info->max_intra_period)
                << "config intra period " << config->intra_period_length
                << " got " << stream_info->max_intra_period;
        }

        // verify QP Setting. The config fields are user facing, so shift them
        // into the internal q-index domain the bitstream is written in, and
        // resolve the bit-depth dependent minimum first.
        const int32_t qindex_offset =
            svt_av2_get_qindex_bit_depth_offset(config->encoder_bit_depth);
        const int32_t expect_min_qp =
            (config->min_qp_allowed == SVT_AV2_MIN_QP_AUTO
                 ? svt_av2_get_min_config_qindex(config->encoder_bit_depth)
                 : config->min_qp_allowed) +
            qindex_offset;
        const int32_t expect_max_qp = config->max_qp_allowed + qindex_offset;
        int32_t actual_min_qp = (int32_t)get_qp(stream_info->min_qindex);
        int32_t actual_max_qp = (int32_t)get_qp(stream_info->max_qindex);
        EXPECT_LE(expect_min_qp, actual_min_qp)
            << "Min qp allowd " << expect_min_qp << " actual " << actual_min_qp;
        EXPECT_GE(expect_max_qp, actual_max_qp)
            << "Max qp allowd " << expect_max_qp << " actual " << actual_max_qp;
        if (config->rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF) {
            EXPECT_EQ(actual_min_qp, actual_max_qp)
                << "QP fluctuate in const qp mode";
        }

        // verify tile row and tile column
        uint32_t expect_cols =
            (uint32_t)((video_src_->get_width_with_padding() >> 2) /
                       (1 << config->tile_columns));
        uint32_t expect_rows =
            (uint32_t)((video_src_->get_height_with_padding() >> 2) /
                       (1 << config->tile_rows));
        printf("expect_cols %d, expect_rows %d\n", expect_cols, expect_rows);
        printf("tile_cols %d, tile_rows %d\n",
               stream_info->tile_cols,
               stream_info->tile_rows);
        EXPECT_EQ(expect_cols, stream_info->tile_cols)
            << "Tile columns " << stream_info->tile_cols << " actual"
            << expect_cols;
        EXPECT_EQ(expect_rows, stream_info->tile_rows)
            << "Tile rows " << stream_info->tile_rows << " actual"
            << expect_rows;
    }
};

TEST_P(CodingOptionTest, DISABLED_CheckEncOptionsUsingBitstream) {
    run_death_test();
}

INSTANTIATE_TEST_SUITE_P(SvtAv2, CodingOptionTest,
                         ::testing::ValuesIn(default_enc_settings),
                         EncTestSetting::GetSettingName);
