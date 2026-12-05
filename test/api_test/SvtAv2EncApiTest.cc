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
 * @file SvtAv2EncApiTest.cc
 *
 * @brief SVT-AV2 encoder api test, check invalid input
 *
 * @author Cidana-Edmond, Cidana-Ryan, Cidana-Wenyao
 *
 ******************************************************************************/
#include <vector>

#include "svt_av2_enc.h"
#include "gtest/gtest.h"
#include "SvtAv2EncApiTest.h"

using namespace svt_av2_test;

namespace {

/** @brief set_parameter_null_pointer is a death test case
 * EncApiDeathTest.set_parameter_null_pointer is a test case for reporting a
 * death condition lead to ececptions or signals
 *
 * Test strategy: <br>
 * Report a death caused by set a null pointer to function
 * svt_av2_enc_set_parameter, which should not happen <br>
 *
 * Expected result: <br>
 * Capture a signal of death in function svt_av2_enc_set_parameter <br>
 *
 * Test coverage:
 * svt_av2_enc_set_parameter.
 */
TEST(EncApiDeathTest, set_parameter_null_pointer) {
    // death tests: TODO: alert, fix me! fix me!! fix me!!!
    ::testing::FLAGS_gtest_death_test_style = "threadsafe";
    SvtAv2Context context{};

    // initialize encoder and get handle
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_init_handle(&context.enc_handle, nullptr));
    // watch out, function down
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_set_parameter(context.enc_handle, nullptr));
    // destroy encoder handle
    EXPECT_EQ(SVT_ErrorInvalidComponent, svt_av2_enc_deinit_handle(nullptr));
    SUCCEED();
}

/** @brief check_null_pointer is a api test case
 * EncApiTest.check_null_pointer is a api test case for checking null pointer
 * parameters setting into api functions and expect report for a
 * SVT_ErrorBadParameter return
 *
 * Test strategy: <br>
 * Input nullptr to the encoder API and check the return value.
 *
 * Expected result: <br>
 * Encoder API should not crash and report SVT_ErrorBadParameter.
 *
 * Test coverage:
 * All the encoder parameters.
 */
TEST(EncApiTest, check_null_pointer) {
    SvtAv2Context context{};

    // initialize encoder and with all null pointer
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_init_handle(nullptr, nullptr));
    // initialize encoder and with all null pointer and get handle
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_init_handle(&context.enc_handle, nullptr));
    // setup encoder parameters with null pointer
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_set_parameter(nullptr, nullptr));
    // open encoder with null pointer
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_init(nullptr));
    // send a picture, get a packet and get a recon picture with null pointers
    SvtBufferHeaderType buffer{};
    SvtBufferHeaderType *packet = nullptr;
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(nullptr, nullptr));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(nullptr, &buffer));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_get_packet(nullptr, nullptr, 0));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_get_packet(nullptr, &packet, 0));
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_get_recon(nullptr, nullptr));
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_get_recon(nullptr, &buffer));
    // No return value, just feed nullptr as parameter. release output buffer
    // with null pointer, and with a pointer to a null packet
    svt_av2_enc_release_out_buffer(nullptr);
    svt_av2_enc_release_out_buffer(&packet);
    // close encoder with null pointer
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_deinit(nullptr));
    // destroy encoder handle with null pointer
    EXPECT_EQ(SVT_ErrorInvalidComponent, svt_av2_enc_deinit_handle(nullptr));
    SUCCEED();
}

/** @brief calls_out_of_sequence is a api test case
 * EncApiTest.calls_out_of_sequence is a api test case for the calls that are
 * made at the wrong time or with missing buffers.
 *
 * Test strategy: <br>
 * Encode three small pictures and make each wrong call on the way: a call
 * that needs a running encoder before svt_av2_enc_init() and after
 * svt_av2_enc_deinit(), a second init, set_parameter after the init, a picture
 * without planes or without buffer, a picture after the EOS, a second deinit.
 *
 * Expected result: <br>
 * Each wrong call returns SVT_ErrorBadParameter, without a crash or a hang,
 * and the encode itself is not disturbed.
 */
TEST(EncApiTest, calls_out_of_sequence) {
    const uint32_t width = 64;
    const uint32_t height = 64;
    SvtAv2Context context{};
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_av2_enc_init_handle(&context.enc_handle, &context.enc_params));
    context.enc_params.source_width = width;
    context.enc_params.source_height = height;
    context.enc_params.encoder_bit_depth = 8;
    context.enc_params.encoder_color_format = SVT_YUV420;
    context.enc_params.level_of_parallelism = 1;
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_set_parameter(context.enc_handle, nullptr));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_av2_enc_set_parameter(context.enc_handle, &context.enc_params));

    std::vector<uint8_t> luma(width * height, 128);
    std::vector<uint8_t> chroma(width * height / 4, 128);
    SvtIOFormat input_pic{};
    input_pic.luma = luma.data();
    input_pic.cb = chroma.data();
    input_pic.cr = chroma.data();
    input_pic.y_stride = width;
    input_pic.cb_stride = width / 2;
    input_pic.cr_stride = width / 2;
    SvtBufferHeaderType input_buf{};
    input_buf.size = sizeof(SvtBufferHeaderType);
    input_buf.p_buffer = reinterpret_cast<uint8_t *>(&input_pic);
    input_buf.n_filled_len = width * height * 3 / 2;
    input_buf.n_alloc_len = input_buf.n_filled_len;
    input_buf.pic_type = SVT_AV2_INVALID_PICTURE;
    SvtBufferHeaderType eos_buf{};
    eos_buf.size = sizeof(SvtBufferHeaderType);
    eos_buf.flags = SVT_BUFFERFLAG_EOS;
    eos_buf.pic_type = SVT_AV2_INVALID_PICTURE;
    SvtBufferHeaderType *packet = nullptr;
    SvtBufferHeaderType *header = nullptr;

    // before the init: nothing that needs the pipeline
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_stream_header(context.enc_handle, &header));
    EXPECT_EQ(nullptr, header);
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_get_packet(context.enc_handle, &packet, 0));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_get_recon(context.enc_handle, &input_buf));

    // one init, and no set_parameter after it
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(context.enc_handle));
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_init(context.enc_handle));
    EXPECT_EQ(
        SVT_ErrorBadParameter,
        svt_av2_enc_set_parameter(context.enc_handle, &context.enc_params));
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_stream_header(context.enc_handle, &header));
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_stream_header_release(header));

    // a picture needs a buffer with its three planes
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, nullptr));
    input_pic.luma = nullptr;
    input_buf.pts = 1;
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    input_pic.luma = luma.data();
    input_buf.p_buffer = nullptr;
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    input_buf.p_buffer = reinterpret_cast<uint8_t *>(&input_pic);
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    input_buf.pts = 2;
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));

    // nothing but an EOS after the EOS
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(context.enc_handle, &eos_buf));
    input_buf.pts = 3;
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));

    // the three pictures and the EOS come out
    int pictures = 0;
    bool eos = false;
    while (!eos) {
        const SvtErrorType ret =
            svt_av2_enc_get_packet(context.enc_handle, &packet, 1);
        if (ret == SVT_NoErrorEmptyQueue)
            continue;
        ASSERT_EQ(SVT_ErrorNone, ret);
        ASSERT_NE(nullptr, packet);
        eos = (packet->flags & SVT_BUFFERFLAG_EOS) != 0;
        pictures += packet->n_filled_len > 0;
        svt_av2_enc_release_out_buffer(&packet);
        packet = nullptr;
    }
    EXPECT_GE(pictures, 1);

    // one deinit, and nothing that needs the pipeline after it
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_deinit(context.enc_handle));
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_deinit(context.enc_handle));
    EXPECT_EQ(SVT_ErrorBadParameter, svt_av2_enc_init(context.enc_handle));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_send_picture(context.enc_handle, &input_buf));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_av2_enc_get_packet(context.enc_handle, &packet, 0));
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_deinit_handle(context.enc_handle));
}

/** @brief check_normal_setup is a api test case
 * EncApiTest.check_normal_setup is a api test case with a normal setup
 * parameters into api functions and expect report for return SVT_ErrorNone
 *
 * Test strategy: <br>
 * Input normal parameters to the encoder API and check the return value.
 *
 * Expected result: <br>
 * Encoder API should not crash and report SVT_ErrorNone.
 *
 * Test coverage:
 * All the encoder parameters.
 *
 * Comments:
 * Disabled for it will hang after test report, might be thread can not exit
 * only happens without in IDE debugging mode.
 */
TEST(EncApiTest, DISABLED_check_normal_setup) {
    SvtAv2Context context{};

    const int width = 1280;
    const int height = 720;

    // initialize encoder and get handle
    EXPECT_EQ(SVT_ErrorNone,
              svt_av2_enc_init_handle(&context.enc_handle, &context.enc_params))
        << "svt_av2_enc_init_handle failed";
    // setup source width/height with default value
    context.enc_params.source_width = width;
    context.enc_params.source_height = height;
    // setup encoder parameters with all default
    EXPECT_EQ(
        SVT_ErrorNone,
        svt_av2_enc_set_parameter(context.enc_handle, &context.enc_params))
        << "svt_av2_enc_set_parameter failed";
    // open encoder
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_init(context.enc_handle))
        << "svt_av2_enc_init failed";
    // close encoder
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_deinit(context.enc_handle))
        << "svt_av2_enc_deinit failed";
    // destroy encoder
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_deinit_handle(context.enc_handle))
        << "svt_av2_enc_deinit_handle failed";
}

/** @brief repeat_normal_setup is a api test case
 * EncApiTest.repeat_normal_setup is a api test case of repeating test with a
 * default normal setup to check for a resource or memory leak
 *
 * Test strategy: <br>
 * Input normal parameters to the encoder API and repeat the processing of
 * initialize and destroy encoder handle and check the return value.
 *
 * Expected result: <br>
 * Encoder can initialize normally without any error reported.
 *
 * Test coverage:
 * Initialize and destroy APIs.
 *
 * Comments:
 * Disabled for it causes memory leak, and lead to effect other tests
 */
TEST(EncApiTest, DISABLED_repeat_normal_setup) {
    SvtAv2Context context{};

    const int width = 1280;
    const int height = 720;

    for (size_t i = 0; i < 500; ++i) {
        // initialize encoder and get handle
        ASSERT_EQ(
            SVT_ErrorNone,
            svt_av2_enc_init_handle(&context.enc_handle, &context.enc_params))
            << "svt_av2_enc_init_handle failed at " << i << " times";
        // setup source width/height with default value
        context.enc_params.source_width = width;
        context.enc_params.source_height = height;
        // setup encoder parameters with all default
        ASSERT_EQ(
            SVT_ErrorNone,
            svt_av2_enc_set_parameter(context.enc_handle, &context.enc_params))
            << "svt_av2_enc_set_parameter failed at " << i << " times";
        // TODO:if not calls svt_av2_enc_deinit, there is huge memory leak, fix
        // me
        // ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_deinit(context.enc_handle))
        //    << "svt_av2_enc_deinit failed";
        // destroy encoder
        ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_deinit_handle(context.enc_handle))
            << "svt_av2_enc_deinit_handle failed at " << i << " times";
    }
}

}  // namespace

/**
 * @brief Small resolution encoding tests
 *
 * Test strategy:
 * Initialize encoder with small resolutions, send a dummy frame,
 * retrieve output, and verify no crashes or hangs occur.
 *
 * Covers: 1x1, 3x3, 4x4, 64x1, 65x1, 360x1, 1x360
 * These test the minimum dimension support and the segment count
 * fix for non-square small images.
 */

struct SmallResParam {
    uint32_t width;
    uint32_t height;
};

using SmallResEncodeTest = ::testing::TestWithParam<SmallResParam>;

TEST_P(SmallResEncodeTest, encode_one_frame) {
    const SmallResParam &p = GetParam();
    svt_av2_test::SvtAv2Context ctxt{};

    // init handle
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_init_handle(&ctxt.enc_handle, &ctxt.enc_params));

    // configure for small resolution AVIF-style encoding
    ctxt.enc_params.source_width = p.width;
    ctxt.enc_params.source_height = p.height;
    ctxt.enc_params.encoder_bit_depth = 8;
    ctxt.enc_params.encoder_color_format = SVT_YUV420;
    ctxt.enc_params.pred_structure = ALL_INTRA;

    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_set_parameter(ctxt.enc_handle, &ctxt.enc_params));

    // open encoder
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(ctxt.enc_handle));

    // allocate and send a dummy input frame (all zeros)
    SvtBufferHeaderType input_buf{};
    input_buf.size = sizeof(SvtBufferHeaderType);

    SvtIOFormat input_pic{};

    const uint32_t luma_size = p.width * p.height;
    const uint32_t chroma_w = (p.width + 1) / 2;
    const uint32_t chroma_h = (p.height + 1) / 2;
    const uint32_t chroma_size = chroma_w * chroma_h;

    std::vector<uint8_t> luma(luma_size, 128);
    std::vector<uint8_t> cb(chroma_size, 128);
    std::vector<uint8_t> cr(chroma_size, 128);

    input_pic.luma = luma.data();
    input_pic.cb = cb.data();
    input_pic.cr = cr.data();
    input_pic.y_stride = p.width;
    input_pic.cb_stride = chroma_w;
    input_pic.cr_stride = chroma_w;

    input_buf.p_buffer = reinterpret_cast<uint8_t *>(&input_pic);
    input_buf.n_filled_len = luma_size + 2 * chroma_size;
    input_buf.pts = 0;
    input_buf.pic_type = SVT_AV2_INVALID_PICTURE;

    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(ctxt.enc_handle, &input_buf));

    // send EOS
    SvtBufferHeaderType eos_buf{};
    eos_buf.size = sizeof(SvtBufferHeaderType);
    eos_buf.flags = SVT_BUFFERFLAG_EOS;
    ASSERT_EQ(SVT_ErrorNone,
              svt_av2_enc_send_picture(ctxt.enc_handle, &eos_buf));

    // get output — drain until EOS
    bool got_eos = false;
    bool got_data = false;
    while (!got_eos) {
        SvtBufferHeaderType *out = nullptr;
        SvtErrorType ret =
            svt_av2_enc_get_packet(ctxt.enc_handle, &out, /*pic_send_done=*/1);
        if (ret == SVT_ErrorNone && out != nullptr) {
            if (out->n_filled_len > 0)
                got_data = true;
            if (out->flags & SVT_BUFFERFLAG_EOS)
                got_eos = true;
            svt_av2_enc_release_out_buffer(&out);
        } else {
            break;
        }
    }
    EXPECT_TRUE(got_eos) << "Did not receive EOS for " << p.width << "x"
                         << p.height;
    EXPECT_TRUE(got_data) << "No encoded data for " << p.width << "x"
                          << p.height;

    // cleanup
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_deinit(ctxt.enc_handle));
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_deinit_handle(ctxt.enc_handle));
}

INSTANTIATE_TEST_SUITE_P(
    SmallResolutions, SmallResEncodeTest,
    ::testing::Values(SmallResParam{1, 1},    // minimum possible
                      SmallResParam{2, 2},    // sub-MI size
                      SmallResParam{3, 3},    // odd sub-MI size
                      SmallResParam{4, 4},    // 1 MI unit
                      SmallResParam{8, 8},    // 1 MIN_BLOCK_SIZE
                      SmallResParam{64, 1},   // single SB width, minimal height
                      SmallResParam{65, 1},   // multi-SB width, minimal height
                      SmallResParam{65, 4},   // multi-SB width, small height
                      SmallResParam{128, 1},  // 2 SB width, minimal height
                      SmallResParam{360, 1},  // wide strip, minimal height
                      SmallResParam{1, 64},   // minimal width, single SB height
                      SmallResParam{1, 65},   // minimal width, multi-SB height
                      SmallResParam{1, 360}   // tall strip, minimal width
                      ));
