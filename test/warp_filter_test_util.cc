/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */
#include "definitions.h"
#include "unit_test_utility.h"
#include "warped_motion.h"
#include "warp_filter_test_util.h"
#include "convolve.h"

using std::make_tuple;
using std::tuple;

namespace libaom_test {

static const int quant_dist_lookup_table[2][4][2] = {
    {{9, 7}, {11, 5}, {12, 4}, {13, 3}},
    {{7, 9}, {5, 11}, {4, 12}, {3, 13}},
};

int32_t random_warped_param(svt_av2_test_tool::SVTRandom *rnd, int bits) {
    // 1 in 8 chance of generating zero (arbitrarily chosen)
    if (((rnd->Rand8()) & 7) == 0)
        return 0;
    // Otherwise, enerate uniform values in the range
    // [-(1 << bits), 1] U [1, 1<<bits]
    int32_t v = 1 + (rnd->Rand16() & ((1 << bits) - 1));
    if ((rnd->Rand8()) & 1)
        return -v;
    return v;
}

void generate_warped_model(svt_av2_test_tool::SVTRandom *rnd, int32_t *mat,
                           int16_t *alpha, int16_t *beta, int16_t *gamma,
                           int16_t *delta, const int is_alpha_zero,
                           const int is_beta_zero, const int is_gamma_zero,
                           const int is_delta_zero) {
    while (1) {
        int rnd8 = rnd->Rand8() & 3;
        mat[0] = random_warped_param(rnd, WARPEDMODEL_PREC_BITS + 6);
        mat[1] = random_warped_param(rnd, WARPEDMODEL_PREC_BITS + 6);
        mat[2] = (random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3)) +
                 (1 << WARPEDMODEL_PREC_BITS);
        mat[3] = random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3);

        if (rnd8 <= 1) {
            // AFFINE
            mat[4] = random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3);
            mat[5] = (random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3)) +
                     (1 << WARPEDMODEL_PREC_BITS);
        } else if (rnd8 == 2) {
            mat[4] = -mat[3];
            mat[5] = mat[2];
        } else {
            mat[4] = random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3);
            mat[5] = (random_warped_param(rnd, WARPEDMODEL_PREC_BITS - 3)) +
                     (1 << WARPEDMODEL_PREC_BITS);
            if (is_alpha_zero == 1)
                mat[2] = 1 << WARPEDMODEL_PREC_BITS;
            if (is_beta_zero == 1)
                mat[3] = 0;
            if (is_gamma_zero == 1)
                mat[4] = 0;
            if (is_delta_zero == 1)
                mat[5] = (((int64_t)mat[3] * mat[4] + (mat[2] / 2)) / mat[2]) +
                         (1 << WARPEDMODEL_PREC_BITS);
        }

        // Calculate the derived parameters and check that they are suitable
        // for the warp filter.
        assert(mat[2] != 0);

        *alpha = static_cast<int16_t>(
            clamp(mat[2] - (1 << WARPEDMODEL_PREC_BITS), INT16_MIN, INT16_MAX));
        *beta = static_cast<int16_t>(clamp(mat[3], INT16_MIN, INT16_MAX));
        *gamma = static_cast<int16_t>(
            clamp(((int64_t)mat[4] * (1 << WARPEDMODEL_PREC_BITS)) / mat[2],
                  INT16_MIN,
                  INT16_MAX));
        *delta = static_cast<int16_t>(clamp(
            mat[5] - (((int64_t)mat[3] * mat[4] + (mat[2] / 2)) / mat[2]) -
                (1 << WARPEDMODEL_PREC_BITS),
            INT16_MIN,
            INT16_MAX));

        if ((4 * abs(*alpha) + 7 * abs(*beta) >=
             (1 << WARPEDMODEL_PREC_BITS)) ||
            (4 * abs(*gamma) + 4 * abs(*delta) >= (1 << WARPEDMODEL_PREC_BITS)))
            continue;

        *alpha = ROUND_POWER_OF_TWO_SIGNED(*alpha, WARP_PARAM_REDUCE_BITS) *
                 (1 << WARP_PARAM_REDUCE_BITS);
        *beta = ROUND_POWER_OF_TWO_SIGNED(*beta, WARP_PARAM_REDUCE_BITS) *
                (1 << WARP_PARAM_REDUCE_BITS);
        *gamma = ROUND_POWER_OF_TWO_SIGNED(*gamma, WARP_PARAM_REDUCE_BITS) *
                 (1 << WARP_PARAM_REDUCE_BITS);
        *delta = ROUND_POWER_OF_TWO_SIGNED(*delta, WARP_PARAM_REDUCE_BITS) *
                 (1 << WARP_PARAM_REDUCE_BITS);

        // We have a valid model, so finish
        return;
    }
}

namespace AV1WarpFilter {
::testing::internal::ParamGenerator<WarpTestParams> BuildParams(
    warp_affine_func filter) {
    WarpTestParam params[] = {
        make_tuple(4, 4, 50000, filter),
        make_tuple(8, 8, 50000, filter),
        make_tuple(64, 64, 1000, filter),
        make_tuple(4, 16, 20000, filter),
        make_tuple(32, 8, 10000, filter),
    };
    return ::testing::Combine(::testing::ValuesIn(params),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1));
}

AV1WarpFilterTest::~AV1WarpFilterTest() {
}
void AV1WarpFilterTest::SetUp() {
    rnd_ = new svt_av2_test_tool::SVTRandom(0, (1 << 8) - 1);
}

void AV1WarpFilterTest::TearDown() {
    delete rnd_;
}

void AV1WarpFilterTest::RunSpeedTest(warp_affine_func test_impl) {
    const int w = 128, h = 128;
    const int border = 16;
    const int stride = w + 2 * border;
    WarpTestParam params = TEST_GET_PARAM(0);
    const int out_w = std::get<0>(params), out_h = std::get<1>(params);
    const int is_alpha_zero = TEST_GET_PARAM(1);
    const int is_beta_zero = TEST_GET_PARAM(2);
    const int is_gamma_zero = TEST_GET_PARAM(3);
    const int is_delta_zero = TEST_GET_PARAM(4);
    int sub_x, sub_y;
    const int bd = 8;
    const int32_t ref = 0;

    uint8_t *input_ = new uint8_t[h * stride];
    uint8_t *input = input_ + border;

    // The warp functions always write rows with widths that are multiples of 8.
    // So to avoid a buffer overflow, we may need to pad rows to a multiple
    // of 8.
    int output_n = ((out_w + 7) & ~7) * out_h;
    uint8_t *output = new uint8_t[output_n];
    int32_t mat[8];
    int16_t alpha, beta, gamma, delta;
    ConvBufType *dsta = new ConvBufType[output_n];
    generate_warped_model(rnd_,
                          mat,
                          &alpha,
                          &beta,
                          &gamma,
                          &delta,
                          is_alpha_zero,
                          is_beta_zero,
                          is_gamma_zero,
                          is_delta_zero);

    for (int r = 0; r < h; ++r)
        for (int c = 0; c < w; ++c)
            input[r * stride + c] = rnd_->Rand8();
    for (int r = 0; r < h; ++r) {
        memset(input + r * stride - border, input[r * stride], border);
        memset(input + r * stride + w, input[r * stride + (w - 1)], border);
    }

    sub_x = 0;
    sub_y = 0;
    int do_average = 0;

    ConvolveParams conv_params =
        SV1_get_conv_params_no_round(ref, do_average, 0, dsta, out_w, 1, bd);
    conv_params.use_jnt_comp_avg = 0;

    const int num_loops = 1000000000 / (out_w + out_h);
    double elapsed_time;
    uint64_t start_time_seconds, start_time_useconds;
    uint64_t finish_time_seconds, finish_time_useconds;

    svt_av2_get_time(&start_time_seconds, &start_time_useconds);

    for (int i = 0; i < num_loops; ++i)
        test_impl(mat,
                  input,
                  w,
                  h,
                  stride,
                  output,
                  32,
                  32,
                  out_w,
                  out_h,
                  out_w,
                  sub_x,
                  sub_y,
                  &conv_params,
                  alpha,
                  beta,
                  gamma,
                  delta);

    svt_av2_get_time(&finish_time_seconds, &finish_time_useconds);
    elapsed_time =
        svt_av2_compute_overall_elapsed_time_ms(start_time_seconds,
                                                start_time_useconds,
                                                finish_time_seconds,
                                                finish_time_useconds);
    printf("warp %3dx%-3d: %7.2f ns\n",
           out_w,
           out_h,
           1000.0 * elapsed_time / num_loops);

    delete[] input_;
    delete[] output;
    delete[] dsta;
}

void AV1WarpFilterTest::RunCheckOutput(warp_affine_func test_impl) {
    const int w = 128, h = 128;
    const int border = 16;
    const int stride = w + 2 * border;
    WarpTestParam params = TEST_GET_PARAM(0);
    const int is_alpha_zero = TEST_GET_PARAM(1);
    const int is_beta_zero = TEST_GET_PARAM(2);
    const int is_gamma_zero = TEST_GET_PARAM(3);
    const int is_delta_zero = TEST_GET_PARAM(4);
    const int out_w = std::get<0>(params), out_h = std::get<1>(params);
    const int num_iters = std::get<2>(params);
    int i, j, sub_x, sub_y;
    const int bd = 8;
    const int32_t ref = 0;

    // The warp functions always write rows with widths that are multiples of 8.
    // So to avoid a buffer overflow, we may need to pad rows to a multiple
    // of 8.
    int output_n = ((out_w + 7) & ~7) * out_h;
    uint8_t *input_ = new uint8_t[h * stride];
    uint8_t *input = input_ + border;
    uint8_t *output = new uint8_t[output_n];
    uint8_t *output2 = new uint8_t[output_n];
    int32_t mat[8];
    int16_t alpha, beta, gamma, delta;
    ConvolveParams conv_params;
    ConvBufType *dsta = new ConvBufType[output_n];
    ConvBufType *dstb = new ConvBufType[output_n];
    for (i = 0; i < output_n; ++i) {
        output[i] = output2[i] = rnd_->Rand8();
        dsta[i] = dstb[i] = 0;
    }

    for (i = 0; i < num_iters; ++i) {
        // Generate an input block and extend its borders horizontally
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c)
                input[r * stride + c] = rnd_->Rand8();
        for (int r = 0; r < h; ++r) {
            memset(input + r * stride - border, input[r * stride], border);
            memset(input + r * stride + w, input[r * stride + (w - 1)], border);
        }
        const int use_no_round = rnd_->Rand8() & 1;
        for (sub_x = 0; sub_x < 2; ++sub_x)
            for (sub_y = 0; sub_y < 2; ++sub_y) {
                generate_warped_model(rnd_,
                                      mat,
                                      &alpha,
                                      &beta,
                                      &gamma,
                                      &delta,
                                      is_alpha_zero,
                                      is_beta_zero,
                                      is_gamma_zero,
                                      is_delta_zero);

                for (int ii = 0; ii < 2; ++ii) {
                    for (int jj = 0; jj < 5; ++jj) {
                        for (int do_average = 0; do_average <= 1;
                             ++do_average) {
                            if (use_no_round) {
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, do_average, 0, dsta, out_w, 1, bd);
                            } else {
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, 0, 0, NULL, 0, 0, bd);
                            }
                            if (jj >= 4) {
                                conv_params.use_jnt_comp_avg = 0;
                            } else {
                                conv_params.use_jnt_comp_avg = 1;
                                conv_params.fwd_offset =
                                    quant_dist_lookup_table[ii][jj][0];
                                conv_params.bck_offset =
                                    quant_dist_lookup_table[ii][jj][1];
                            }
                            svt_av2_warp_affine_c(mat,
                                                  input,
                                                  w,
                                                  h,
                                                  stride,
                                                  output,
                                                  32,
                                                  32,
                                                  out_w,
                                                  out_h,
                                                  out_w,
                                                  sub_x,
                                                  sub_y,
                                                  &conv_params,
                                                  alpha,
                                                  beta,
                                                  gamma,
                                                  delta);
                            if (use_no_round) {
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, do_average, 0, dstb, out_w, 1, bd);
                            }
                            if (jj >= 4) {
                                conv_params.use_jnt_comp_avg = 0;
                            } else {
                                conv_params.use_jnt_comp_avg = 1;
                                conv_params.fwd_offset =
                                    quant_dist_lookup_table[ii][jj][0];
                                conv_params.bck_offset =
                                    quant_dist_lookup_table[ii][jj][1];
                            }
                            test_impl(mat,
                                      input,
                                      w,
                                      h,
                                      stride,
                                      output2,
                                      32,
                                      32,
                                      out_w,
                                      out_h,
                                      out_w,
                                      sub_x,
                                      sub_y,
                                      &conv_params,
                                      alpha,
                                      beta,
                                      gamma,
                                      delta);
                            if (use_no_round) {
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(dsta[j], dstb[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(output[j], output2[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                            } else {
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(output[j], output2[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                            }
                        }
                    }
                }
            }
    }
    delete[] input_;
    delete[] output;
    delete[] output2;
    delete[] dsta;
    delete[] dstb;
}
}  // namespace AV1WarpFilter

namespace AV1HighbdWarpFilter {
::testing::internal::ParamGenerator<HighbdWarpTestParams> BuildParams(
    highbd_warp_affine_func filter) {
    const HighbdWarpTestParam params[] = {
        make_tuple(4, 4, 100, 8, filter),
        make_tuple(8, 8, 100, 8, filter),
        make_tuple(64, 64, 100, 8, filter),
        make_tuple(4, 16, 100, 8, filter),
        make_tuple(32, 8, 100, 8, filter),
        make_tuple(4, 4, 100, 10, filter),
        make_tuple(8, 8, 100, 10, filter),
        make_tuple(64, 64, 100, 10, filter),
        make_tuple(4, 16, 100, 10, filter),
        make_tuple(32, 8, 100, 10, filter),
    };
    return ::testing::Combine(::testing::ValuesIn(params),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1),
                              ::testing::Values(0, 1));
}

AV1HighbdWarpFilterTest::~AV1HighbdWarpFilterTest() {
}
void AV1HighbdWarpFilterTest::SetUp() {
    rnd_ = new svt_av2_test_tool::SVTRandom(0, (1 << 10) - 1);
}

void AV1HighbdWarpFilterTest::TearDown() {
    delete rnd_;
}

void AV1HighbdWarpFilterTest::RunSpeedTest(highbd_warp_affine_func test_impl) {
    const int w = 128, h = 128;
    const int border = 16;
    const int stride8b = w + 2 * border;
    const int stride2b = w + 2 * border;
    HighbdWarpTestParam param = TEST_GET_PARAM(0);
    const int is_alpha_zero = TEST_GET_PARAM(1);
    const int is_beta_zero = TEST_GET_PARAM(2);
    const int is_gamma_zero = TEST_GET_PARAM(3);
    const int is_delta_zero = TEST_GET_PARAM(4);
    const int out_w = std::get<0>(param), out_h = std::get<1>(param);
    const int bd = std::get<3>(param);
    const int32_t ref = 0;
    const int mask = (1 << bd) - 1;
    int sub_x, sub_y;

    // The warp functions always write rows with widths that are multiples of 8.
    // So to avoid a buffer overflow, we may need to pad rows to a multiple
    // of 8.
    int output_n = ((out_w + 7) & ~7) * out_h;
    uint8_t *input8b_ = new uint8_t[h * stride8b];
    uint8_t *input8b = input8b_ + border;
    uint8_t *input2b_ = new uint8_t[h * stride2b];
    uint8_t *input2b = input2b_ + border;
    uint16_t *output = new uint16_t[output_n];
    int32_t mat[8];
    int16_t alpha, beta, gamma, delta;
    ConvolveParams conv_params =
        SV1_get_conv_params_no_round(ref, 0, 0, NULL, 0, 0, bd);
    ConvBufType *dsta = new ConvBufType[output_n];

    generate_warped_model(rnd_,
                          mat,
                          &alpha,
                          &beta,
                          &gamma,
                          &delta,
                          is_alpha_zero,
                          is_beta_zero,
                          is_gamma_zero,
                          is_delta_zero);
    // Generate an input block and extend its borders horizontally
    for (int r = 0; r < h; ++r)
        for (int c = 0; c < w; ++c) {
            uint16_t val = rnd_->Rand16() & mask;
            input8b[r * stride8b + c] = val >> 2;
            input2b[r * stride2b + c] = (val & 3) << 6;
        }
    for (int r = 0; r < h; ++r) {
        for (int c = 0; c < border; ++c) {
            input8b[r * stride8b - border + c] = input8b[r * stride8b];
            input8b[r * stride8b + w + c] = input8b[r * stride8b + (w - 1)];
            input2b[r * stride2b - border + c] = input2b[r * stride2b];
            input2b[r * stride2b + w + c] = input2b[r * stride2b + (w - 1)];
        }
    }

    sub_x = 0;
    sub_y = 0;
    int do_average = 0;
    conv_params.use_jnt_comp_avg = 0;
    conv_params =
        SV1_get_conv_params_no_round(ref, do_average, 0, dsta, out_w, 1, bd);

    const int num_loops = 50000000 / (out_w * out_h);
    double elapsed_time_tst;
    double elapsed_time_ref;
    uint64_t start_time_seconds_tst, start_time_useconds_tst;
    uint64_t finish_time_seconds_tst, finish_time_useconds_tst;
    uint64_t start_time_seconds_ref, start_time_useconds_ref;
    uint64_t finish_time_seconds_ref, finish_time_useconds_ref;

    svt_av2_get_time(&start_time_seconds_tst, &start_time_useconds_tst);

    for (int i = 0; i < num_loops; ++i)
        test_impl(mat,
                  input8b,
                  input2b,
                  w,
                  h,
                  stride8b,
                  stride2b,
                  output,
                  32,
                  32,
                  out_w,
                  out_h,
                  out_w,
                  sub_x,
                  sub_y,
                  bd,
                  &conv_params,
                  alpha,
                  beta,
                  gamma,
                  delta);

    svt_av2_get_time(&finish_time_seconds_tst, &finish_time_useconds_tst);
    elapsed_time_tst =
        svt_av2_compute_overall_elapsed_time_ms(start_time_seconds_tst,
                                                start_time_useconds_tst,
                                                finish_time_seconds_tst,
                                                finish_time_useconds_tst);

    svt_av2_get_time(&start_time_seconds_ref, &start_time_useconds_ref);

    for (int i = 0; i < num_loops; ++i)
        svt_av2_highbd_warp_affine_c(mat,
                                     input8b,
                                     input2b,
                                     w,
                                     h,
                                     stride8b,
                                     stride2b,
                                     output,
                                     32,
                                     32,
                                     out_w,
                                     out_h,
                                     out_w,
                                     sub_x,
                                     sub_y,
                                     bd,
                                     &conv_params,
                                     alpha,
                                     beta,
                                     gamma,
                                     delta);

    svt_av2_get_time(&finish_time_seconds_ref, &finish_time_useconds_ref);
    elapsed_time_ref =
        svt_av2_compute_overall_elapsed_time_ms(start_time_seconds_ref,
                                                start_time_useconds_ref,
                                                finish_time_seconds_ref,
                                                finish_time_useconds_ref);

    printf("highbd warp %3dx%-3d: %7.2fx faster\n",
           out_w,
           out_h,
           elapsed_time_ref / elapsed_time_tst);

    delete[] input8b_;
    delete[] input2b_;
    delete[] output;
    delete[] dsta;
}

void AV1HighbdWarpFilterTest::RunCheckOutput(
    highbd_warp_affine_func test_impl) {
    const int w = 128, h = 128;
    const int border = 16;
    const int stride8b = w + 2 * border;
    const int stride2b = w + 2 * border;
    HighbdWarpTestParam param = TEST_GET_PARAM(0);
    const int is_alpha_zero = TEST_GET_PARAM(1);
    const int is_beta_zero = TEST_GET_PARAM(2);
    const int is_gamma_zero = TEST_GET_PARAM(3);
    const int is_delta_zero = TEST_GET_PARAM(4);
    const int out_w = std::get<0>(param), out_h = std::get<1>(param);
    const int bd = std::get<3>(param);
    const int32_t ref = 0;
    const int num_iters = std::get<2>(param);
    const int mask = (1 << bd) - 1;
    int i, j, sub_x, sub_y;

    // The warp functions always write rows with widths that are multiples of 8.
    // So to avoid a buffer overflow, we may need to pad rows to a multiple
    // of 8.
    int output_n = ((out_w + 7) & ~7) * out_h;
    uint8_t *input8b_ = new uint8_t[h * stride8b];
    uint8_t *input8b = input8b_ + border;
    uint8_t *input2b_ = new uint8_t[h * stride2b];
    uint8_t *input2b = input2b_ + border;
    uint16_t *output = new uint16_t[output_n];
    uint16_t *output2 = new uint16_t[output_n];
    int32_t mat[8];
    int16_t alpha, beta, gamma, delta;
    ConvolveParams conv_params;
    ConvBufType *dsta = new ConvBufType[output_n];
    ConvBufType *dstb = new ConvBufType[output_n];
    for (i = 0; i < output_n; ++i) {
        output[i] = output2[i] = rnd_->Rand16();
        dsta[i] = dstb[i] = 0;
    }

    for (i = 0; i < num_iters; ++i) {
        // Generate an input block and extend its borders horizontally
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c) {
                uint16_t val = rnd_->Rand16() & mask;
                input8b[r * stride8b + c] = val >> 2;
                input2b[r * stride2b + c] = (val & 3) << 6;
            }
        for (int r = 0; r < h; ++r) {
            for (int c = 0; c < border; ++c) {
                input8b[r * stride8b - border + c] = input8b[r * stride8b];
                input8b[r * stride8b + w + c] = input8b[r * stride8b + (w - 1)];
                input2b[r * stride2b - border + c] = input2b[r * stride2b];
                input2b[r * stride2b + w + c] = input2b[r * stride2b + (w - 1)];
            }
        }
        const int use_no_round = rnd_->Rand8() & 1;
        for (sub_x = 0; sub_x < 2; ++sub_x)
            for (sub_y = 0; sub_y < 2; ++sub_y) {
                generate_warped_model(rnd_,
                                      mat,
                                      &alpha,
                                      &beta,
                                      &gamma,
                                      &delta,
                                      is_alpha_zero,
                                      is_beta_zero,
                                      is_gamma_zero,
                                      is_delta_zero);
                for (int ii = 0; ii < 2; ++ii) {
                    for (int jj = 0; jj < 5; ++jj) {
                        for (int do_average = 0; do_average <= 1;
                             ++do_average) {
                            if (use_no_round) {
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, do_average, 0, dsta, out_w, 1, bd);
                            } else {
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, 0, 0, NULL, 0, 0, bd);
                            }
                            if (jj >= 4) {
                                conv_params.use_jnt_comp_avg = 0;
                            } else {
                                conv_params.use_jnt_comp_avg = 1;
                                conv_params.fwd_offset =
                                    quant_dist_lookup_table[ii][jj][0];
                                conv_params.bck_offset =
                                    quant_dist_lookup_table[ii][jj][1];
                            }

                            svt_av2_highbd_warp_affine_c(mat,
                                                         input8b,
                                                         input2b,
                                                         w,
                                                         h,
                                                         stride8b,
                                                         stride2b,
                                                         output,
                                                         32,
                                                         32,
                                                         out_w,
                                                         out_h,
                                                         out_w,
                                                         sub_x,
                                                         sub_y,
                                                         bd,
                                                         &conv_params,
                                                         alpha,
                                                         beta,
                                                         gamma,
                                                         delta);
                            if (use_no_round) {
                                // TODO(angiebird): Change this to test_impl
                                // once we have SIMD implementation
                                conv_params = SV1_get_conv_params_no_round(
                                    ref, do_average, 0, dstb, out_w, 1, bd);
                            }
                            if (jj >= 4) {
                                conv_params.use_jnt_comp_avg = 0;
                            } else {
                                conv_params.use_jnt_comp_avg = 1;
                                conv_params.fwd_offset =
                                    quant_dist_lookup_table[ii][jj][0];
                                conv_params.bck_offset =
                                    quant_dist_lookup_table[ii][jj][1];
                            }
                            test_impl(mat,
                                      input8b,
                                      input2b,
                                      w,
                                      h,
                                      stride8b,
                                      stride2b,
                                      output2,
                                      32,
                                      32,
                                      out_w,
                                      out_h,
                                      out_w,
                                      sub_x,
                                      sub_y,
                                      bd,
                                      &conv_params,
                                      alpha,
                                      beta,
                                      gamma,
                                      delta);

                            if (use_no_round) {
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(dsta[j], dstb[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(output[j], output2[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                            } else {
                                for (j = 0; j < out_w * out_h; ++j)
                                    ASSERT_EQ(output[j], output2[j])
                                        << "Pixel mismatch at index " << j
                                        << " = (" << (j % out_w) << ", "
                                        << (j / out_w) << ") on iteration "
                                        << i;
                            }
                        }
                    }
                }
            }
    }

    delete[] input8b_;
    delete[] input2b_;
    delete[] output;
    delete[] output2;
    delete[] dsta;
    delete[] dstb;
}
}  // namespace AV1HighbdWarpFilter

namespace AV2HighbdWarpFilter {

static const int kBlockDims[][2] = {
    {4, 4},     {4, 8},     {8, 4},   {4, 16},  {16, 4},  {8, 8},    {8, 16},
    {16, 8},    {8, 32},    {32, 8},  {16, 16}, {16, 32}, {32, 16},  {16, 64},
    {64, 16},   {32, 32},   {32, 64}, {64, 32}, {64, 64}, {64, 128}, {128, 64},
    {128, 128}, {256, 256}, {12, 20}, {24, 8},  {6, 10}};

::testing::internal::ParamGenerator<AV2HighbdWarpTestParam> BuildParams(
    av2_highbd_warp_affine_func filter) {
    std::vector<std::tuple<int, int>> dims;
    for (const auto &d : kBlockDims)
        dims.push_back(make_tuple(d[0], d[1]));
    return ::testing::Combine(::testing::ValuesIn(dims),
                              ::testing::Values(8, 10, 12),
                              ::testing::Values(filter));
}

// Uniform integer in [lo, hi].
static int rand_range(svt_av2_test_tool::SVTRandom *rnd, int lo, int hi) {
    const uint32_t r = ((uint32_t)rnd->Rand16() << 16) | rnd->Rand16();
    return lo + (int)(r % (uint32_t)(hi - lo + 1));
}

// Random shear parameter with |value| <= max_abs: zero, small, full range or
// extreme, usually a multiple of 1 << WARP_PARAM_REDUCE_BITS.
static int16_t rand_shear(svt_av2_test_tool::SVTRandom *rnd, int max_abs) {
    const int mode = rnd->Rand16() & 7;
    if (mode == 0)
        return 0;
    const int lim = mode <= 3 ? AOMMIN(max_abs, 1 << 12) : max_abs;
    int v = mode == 7 ? ((rnd->Rand16() & 1) ? lim : -lim)
                      : rand_range(rnd, -lim, lim);
    if ((rnd->Rand16() & 7) != 0)
        v = v / (1 << WARP_PARAM_REDUCE_BITS) * (1 << WARP_PARAM_REDUCE_BITS);
    return (int16_t)v;
}

// Shear parameters within the affine filter limits:
// 4 * |alpha| + 7 * |beta| < 3 << WARPEDMODEL_PREC_BITS and
// 4 * |gamma| + 4 * |delta| < 3 << WARPEDMODEL_PREC_BITS.
static void rand_shear_params(svt_av2_test_tool::SVTRandom *rnd, int16_t *alpha,
                              int16_t *beta, int16_t *gamma, int16_t *delta) {
    const int limit = (3 << WARPEDMODEL_PREC_BITS) - 1;
    if (rnd->Rand16() & 1) {
        *alpha = rand_shear(rnd, INT16_MAX);
        *beta =
            rand_shear(rnd, AOMMIN(INT16_MAX, (limit - 4 * abs(*alpha)) / 7));
    } else {
        *beta = rand_shear(rnd, AOMMIN(INT16_MAX, limit / 7));
        *alpha =
            rand_shear(rnd, AOMMIN(INT16_MAX, (limit - 7 * abs(*beta)) / 4));
    }
    if (rnd->Rand16() & 1) {
        *gamma = rand_shear(rnd, INT16_MAX);
        *delta =
            rand_shear(rnd, AOMMIN(INT16_MAX, (limit - 4 * abs(*gamma)) / 4));
    } else {
        *delta = rand_shear(rnd, INT16_MAX);
        *gamma =
            rand_shear(rnd, AOMMIN(INT16_MAX, (limit - 4 * abs(*delta)) / 4));
    }
}

static void rand_warp_mat(svt_av2_test_tool::SVTRandom *rnd, int32_t *mat,
                          int w, int h) {
    const int dev = 1 << (WARPEDMODEL_PREC_BITS - 3);
    mat[2] = (1 << WARPEDMODEL_PREC_BITS) + rand_range(rnd, -dev, dev);
    mat[3] = rand_range(rnd, -dev, dev);
    mat[4] = rand_range(rnd, -dev, dev);
    mat[5] = (1 << WARPEDMODEL_PREC_BITS) + rand_range(rnd, -dev, dev);
    // Mostly small translations; 1 in 8 lands far outside the frame.
    const int range = (rnd->Rand16() & 7) == 0 ? w + h + 64 : 64;
    mat[0] = rand_range(
        rnd, -(range << WARPEDMODEL_PREC_BITS), range << WARPEDMODEL_PREC_BITS);
    mat[1] = rand_range(
        rnd, -(range << WARPEDMODEL_PREC_BITS), range << WARPEDMODEL_PREC_BITS);
    mat[6] = mat[7] = 0;
}

// Fills a frame of w x h pixels inside a buffer whose padding holds 16-bit
// garbage, so any use of a sample outside the frame shows up as a mismatch.
static void fill_frame(svt_av2_test_tool::SVTRandom *rnd, uint16_t *buf,
                       int buf_size, uint16_t *frame, int w, int h, int stride,
                       int bd) {
    const int mask = (1 << bd) - 1;
    const int pattern = rnd->Rand16() & 3;
    for (int i = 0; i < buf_size; ++i)
        buf[i] = rnd->Rand16();
    for (int r = 0; r < h; ++r) {
        for (int c = 0; c < w; ++c) {
            uint16_t v;
            switch (pattern) {
            case 0: v = rnd->Rand16() & mask; break;
            case 1: v = mask; break;
            case 2: v = 0; break;
            default: v = (rnd->Rand16() & 1) ? mask : 0; break;
            }
            frame[r * stride + c] = v;
        }
    }
}

AV2HighbdWarpFilterTest::~AV2HighbdWarpFilterTest() {
}

void AV2HighbdWarpFilterTest::SetUp() {
    rnd_ = new svt_av2_test_tool::SVTRandom(0, 65535);
}

void AV2HighbdWarpFilterTest::TearDown() {
    delete rnd_;
}

void AV2HighbdWarpFilterTest::RunCheckOutput(
    av2_highbd_warp_affine_func test_impl) {
    const std::tuple<int, int> dims = TEST_GET_PARAM(0);
    const int out_w = std::get<0>(dims), out_h = std::get<1>(dims);
    const int bd = TEST_GET_PARAM(1);
    const int num_iters = AOMMAX(16, 80000 / (out_w * out_h));
    const int border = 24;
    const int max_frame = 200;
    const int max_ref_stride = max_frame + 2 * border + 7;
    const int ref_size = (max_frame + 2 * border) * max_ref_stride;
    const int max_out_stride = out_w + 8;
    const int out_size = (out_h + 2) * max_out_stride;

    std::vector<uint16_t> ref_buf(ref_size);
    std::vector<uint16_t> pred_init(out_size), pred_ref(out_size),
        pred_tst(out_size);
    std::vector<CONV_BUF_TYPE> dst_init(out_size), dst_ref(out_size),
        dst_tst(out_size);

    int w = 0, h = 0, stride = 0;
    uint16_t *frame = NULL;
    for (int iter = 0; iter < num_iters; ++iter) {
        if ((iter & 3) == 0) {
            w = rand_range(rnd_, 8, max_frame);
            h = rand_range(rnd_, 8, max_frame);
            stride = w + 2 * border + rand_range(rnd_, 0, 7);
            frame = ref_buf.data() + border * stride + border;
            fill_frame(rnd_, ref_buf.data(), ref_size, frame, w, h, stride, bd);
        }
        int32_t mat[8];
        int16_t alpha, beta, gamma, delta;
        rand_warp_mat(rnd_, mat, w, h);
        rand_shear_params(rnd_, &alpha, &beta, &gamma, &delta);
        const int p_col = rand_range(rnd_, 0, w - 1);
        const int p_row = rand_range(rnd_, 0, h - 1);
        const int sub_x = rnd_->Rand16() & 1;
        const int sub_y = rnd_->Rand16() & 1;
        const int p_stride = out_w + rand_range(rnd_, 0, 8);
        const int dst_stride = out_w + rand_range(rnd_, 0, 8);

        // 0: single prediction, 1: first compound prediction (writes dst),
        // 2: second compound prediction with equal weights, 3: second compound
        // prediction with distance weights.
        for (int mode = 0; mode < 4; ++mode) {
            const int is_compound = mode >= 1;
            const int do_average = mode >= 2;
            ConvolveParams conv_params = get_conv_params_no_round(
                do_average, 0, NULL, dst_stride, is_compound, bd);
            if (mode == 3) {
                const int ii = rnd_->Rand16() & 1, jj = rnd_->Rand16() & 3;
                conv_params.fwd_offset = quant_dist_lookup_table[ii][jj][0];
                conv_params.bck_offset = quant_dist_lookup_table[ii][jj][1];
            }
            // Occasionally use non-default rounding.
            if ((rnd_->Rand16() & 3) == 0) {
                conv_params.round_0 = rand_range(rnd_, AOMMAX(1, bd - 7), 6);
                conv_params.round_1 =
                    is_compound
                        ? rand_range(
                              rnd_,
                              5,
                              AOMMIN(8, 2 * FILTER_BITS - conv_params.round_0))
                        : 2 * FILTER_BITS - conv_params.round_0;
            }

            for (int i = 0; i < out_size; ++i) {
                pred_init[i] = rnd_->Rand16();
                dst_init[i] = rnd_->Rand16();
            }
            pred_ref = pred_init;
            pred_tst = pred_init;
            dst_ref = dst_init;
            dst_tst = dst_init;

            // One guard row above the block in both output buffers.
            ConvolveParams conv_ref = conv_params, conv_tst = conv_params;
            conv_ref.dst = is_compound ? dst_ref.data() + dst_stride : NULL;
            conv_tst.dst = is_compound ? dst_tst.data() + dst_stride : NULL;

            av2_highbd_warp_affine_c(mat,
                                     frame,
                                     w,
                                     h,
                                     stride,
                                     pred_ref.data() + p_stride,
                                     p_col,
                                     p_row,
                                     out_w,
                                     out_h,
                                     p_stride,
                                     sub_x,
                                     sub_y,
                                     bd,
                                     &conv_ref,
                                     alpha,
                                     beta,
                                     gamma,
                                     delta);
            test_impl(mat,
                      frame,
                      w,
                      h,
                      stride,
                      pred_tst.data() + p_stride,
                      p_col,
                      p_row,
                      out_w,
                      out_h,
                      p_stride,
                      sub_x,
                      sub_y,
                      bd,
                      &conv_tst,
                      alpha,
                      beta,
                      gamma,
                      delta);

            for (int i = 0; i < out_size; ++i) {
                ASSERT_EQ(pred_ref[i], pred_tst[i])
                    << "pred mismatch at index " << i << " iter " << iter
                    << " mode " << mode << " frame " << w << "x" << h
                    << " pos (" << p_col << "," << p_row << ") sub (" << sub_x
                    << "," << sub_y << ") shear (" << alpha << "," << beta
                    << "," << gamma << "," << delta << ") round ("
                    << conv_params.round_0 << "," << conv_params.round_1 << ")";
                ASSERT_EQ(dst_ref[i], dst_tst[i])
                    << "dst mismatch at index " << i << " iter " << iter
                    << " mode " << mode;
            }
        }
    }
}

void AV2HighbdWarpFilterTest::RunSpeedTest(
    av2_highbd_warp_affine_func test_impl) {
    const std::tuple<int, int> dims = TEST_GET_PARAM(0);
    const int out_w = std::get<0>(dims), out_h = std::get<1>(dims);
    const int bd = TEST_GET_PARAM(1);
    const int w = 352, h = 288, border = 24;
    const int stride = w + 2 * border;
    const int ref_size = (h + 2 * border) * stride;
    std::vector<uint16_t> ref_buf(ref_size);
    std::vector<uint16_t> pred(out_w * out_h);
    std::vector<CONV_BUF_TYPE> dst(out_w * out_h);
    uint16_t *frame = ref_buf.data() + border * stride + border;
    const int mask = (1 << bd) - 1;
    for (int i = 0; i < ref_size; ++i)
        ref_buf[i] = rnd_->Rand16() & mask;

    const int num_models = 64;
    int32_t mat[num_models][8];
    int16_t shear[num_models][4];
    for (int m = 0; m < num_models; ++m) {
        rand_warp_mat(rnd_, mat[m], w, h);
        mat[m][0] = rand_range(
            rnd_, -(8 << WARPEDMODEL_PREC_BITS), 8 << WARPEDMODEL_PREC_BITS);
        mat[m][1] = rand_range(
            rnd_, -(8 << WARPEDMODEL_PREC_BITS), 8 << WARPEDMODEL_PREC_BITS);
        // Typical small non-zero shears.
        for (int s = 0; s < 4; ++s) {
            int v = 0;
            while (v == 0)
                v = rand_range(rnd_, -2048, 2048) / 64 * 64;
            shear[m][s] = (int16_t)v;
        }
    }

    av2_highbd_warp_affine_func funcs[2] = {av2_highbd_warp_affine_c,
                                            test_impl};
    double elapsed[2];
    const int num_loops = AOMMAX(1, 20000000 / (out_w * out_h));
    for (int f = 0; f < 2; ++f) {
        ConvolveParams conv_params =
            get_conv_params_no_round(0, 0, dst.data(), out_w, 0, bd);
        uint64_t s_sec, s_usec, f_sec, f_usec;
        svt_av2_get_time(&s_sec, &s_usec);
        for (int i = 0; i < num_loops; ++i) {
            const int m = i & (num_models - 1);
            funcs[f](mat[m],
                     frame,
                     w,
                     h,
                     stride,
                     pred.data(),
                     64 + (i & 63),
                     64 + ((i >> 6) & 63),
                     out_w,
                     out_h,
                     out_w,
                     0,
                     0,
                     bd,
                     &conv_params,
                     shear[m][0],
                     shear[m][1],
                     shear[m][2],
                     shear[m][3]);
        }
        svt_av2_get_time(&f_sec, &f_usec);
        elapsed[f] = svt_av2_compute_overall_elapsed_time_ms(
            s_sec, s_usec, f_sec, f_usec);
    }
    printf(
        "av2 highbd warp %3dx%-3d bd%2d: C %8.1f ns, test %8.1f ns, %5.2fx\n",
        out_w,
        out_h,
        bd,
        1e6 * elapsed[0] / num_loops,
        1e6 * elapsed[1] / num_loops,
        elapsed[0] / elapsed[1]);
}
}  // namespace AV2HighbdWarpFilter
}  // namespace libaom_test
