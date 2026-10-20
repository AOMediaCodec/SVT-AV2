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
 * @file intrapred_dr_test.cc
 *
 * @brief Unit test for intra directional prediction :
 * - svt_av2_dr_prediction_z{1, 2, 3}_avx2
 * - av2_highbd_dr_prediction_z{1, 2, 3}_idif_neon
 *
 * @author Cidana-Wenyao
 *
 ******************************************************************************/

#include <chrono>
#include <vector>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "common_utils.h"
#include "intra_prediction.h"
#include "random.h"
#include "util.h"

namespace {
using svt_av2_test_tool::SVTRandom;

// copied from EbIntraPrediction.c
const uint16_t dr_intra_derivative[90] = {
    // More evenly spread out angles and limited to 10-bit
    // Values that are 0 will never be used
    //                    Approx angle
    0,    0, 0,        //
    1023, 0, 0,        // 3, ...
    547,  0, 0,        // 6, ...
    372,  0, 0, 0, 0,  // 9, ...
    273,  0, 0,        // 14, ...
    215,  0, 0,        // 17, ...
    178,  0, 0,        // 20, ...
    151,  0, 0,        // 23, ... (113 & 203 are base angles)
    132,  0, 0,        // 26, ...
    116,  0, 0,        // 29, ...
    102,  0, 0, 0,     // 32, ...
    90,   0, 0,        // 36, ...
    80,   0, 0,        // 39, ...
    71,   0, 0,        // 42, ...
    64,   0, 0,        // 45, ... (45 & 135 are base angles)
    57,   0, 0,        // 48, ...
    51,   0, 0,        // 51, ...
    45,   0, 0, 0,     // 54, ...
    40,   0, 0,        // 58, ...
    35,   0, 0,        // 61, ...
    31,   0, 0,        // 64, ...
    27,   0, 0,        // 67, ... (67 & 157 are base angles)
    23,   0, 0,        // 70, ...
    19,   0, 0,        // 73, ...
    15,   0, 0, 0, 0,  // 76, ...
    11,   0, 0,        // 81, ...
    7,    0, 0,        // 84, ...
    3,    0, 0,        // 87, ...
};

static INLINE uint16_t get_dy(int32_t angle) {
    if (angle > 90 && angle < 180) {
        return dr_intra_derivative[angle - 90];
    } else if (angle > 180 && angle < 270) {
        return dr_intra_derivative[270 - angle];
    } else {
        // In this case, we are not really going to use dy. We may return any
        // value.
        return 1;
    }
}
// Get the shift (up-scaled by 256) in X w.r.t a unit change in Y.
// If angle > 0 && angle < 90, dx = -((int32_t)(256 / t));
// If angle > 90 && angle < 180, dx = (int32_t)(256 / t);
// If angle > 180 && angle < 270, dx = 1;
static INLINE uint16_t get_dx(int32_t angle) {
    if (angle > 0 && angle < 90) {
        return dr_intra_derivative[angle];
    } else if (angle > 90 && angle < 180) {
        return dr_intra_derivative[180 - angle];
    } else {
        // In this case, we are not really going to use dx. We may return any
        // value.
        return 1;
    }
}

// define the function types
using Z1_LBD = void (*)(uint8_t *dst, ptrdiff_t stride, int bw, int bh,
                        const uint8_t *above, const uint8_t *left,
                        int upsample_above, int dx, int dy);

using Z2_LBD = void (*)(uint8_t *dst, ptrdiff_t stride, int bw, int bh,
                        const uint8_t *above, const uint8_t *left,
                        int upsample_above, int upsample_left, int dx, int dy);

using Z3_LBD = void (*)(uint8_t *dst, ptrdiff_t stride, int bw, int bh,
                        const uint8_t *above, const uint8_t *left,
                        int upsample_left, int dx, int dy);

using Z1_LbdPredParam = std::tuple<Z1_LBD, int>;
using Z2_LbdPredParam = std::tuple<Z2_LBD, int>;
using Z3_LbdPredParam = std::tuple<Z3_LBD, int>;

/**
 * @brief Unit test for intra directional prediction:
 * - svt_av2_dr_prediction_z{1, 2, 3}_avx2
 *
 * Test strategy:
 * Verify this assembly code by comparing with reference c implementation.
 * Feed the same data and check test output and reference output.
 * Define a templete class to handle the common process, and
 * declare sub class to handle different bitdepth and function types.
 *
 * Expect result:
 * Output from assemble functions should be the same with output from c.
 *
 * Test coverage:
 * Test cases:
 * Neighbor pixel buffer: Fill with random values
 * TxSize: all the TxSize.
 * BitDepth: 8bit
 *
 */
template <typename Sample, typename FuncType>
class DrPredTest {
  public:
    static const int num_tests = 10;
    static const int pred_buf_size = MAX_TX_SQUARE;
    static const int start_offset = 16;
    static const int neighbor_buf_size = ((2 * MAX_TX_SIZE) << 1) + 16;
    static const int z1_start_angle = 0;
    static const int z2_start_angle = 90;
    static const int z3_start_angle = 180;

    DrPredTest() {
        start_angle_ = 0;
        stop_angle_ = 0 + 90;
        ref_func_ = tst_func_ = nullptr;
        bd_ = 8;
        common_init();
    }

    virtual ~DrPredTest() {
    }

    void RunAllTest() {
        for (int angle = start_angle_; angle < stop_angle_; ++angle) {
            dx_ = get_dx(angle);
            dy_ = get_dy(angle);
            if (dx_ & dy_)
                RunTest(angle);
        }
    }

  protected:
    void common_init() {
        bw_ = bh_ = 0;
        dx_ = dy_ = 1;
        dst_ref_ = &dst_ref_data_[0];
        dst_tst_ = &dst_tst_data_[0];
        dst_stride_ = MAX_TX_SIZE;
        above_ = &above_data_[start_offset];
        left_ = &left_data_[start_offset];
    }

    virtual void Predict() {
    }

    void prepare_neighbor_pixel(SVTRandom &rnd, int cnt) {
        if (cnt == 0) {
            for (int i = 0; i < neighbor_buf_size; ++i)
                above_data_[i] = left_data_[i] = (1 << bd_) - 1;
        } else {
            for (int i = 0; i < neighbor_buf_size; ++i) {
                above_data_[i] = (Sample)rnd.random();
                left_data_[i] = (Sample)rnd.random();
            }
        }
    }

    void clear_output_pixel() {
        for (int i = 0; i < pred_buf_size; ++i)
            dst_ref_[i] = 0;

        for (int i = 0; i < pred_buf_size; ++i)
            dst_tst_[i] = 0;
    }

    void RunTest(int angle) {
        SVTRandom rnd(0, (1 << bd_) - 1);
        for (int cnt = 0; cnt < num_tests; ++cnt) {
            prepare_neighbor_pixel(rnd, cnt);
            for (int tx = 0; tx < SV1_TX_SIZES_ALL; ++tx) {
                // clear the output for each tx
                clear_output_pixel();
                bw_ = tx_size_wide[tx];
                bh_ = tx_size_high[tx];

                if (enable_upsample_) {
                    upsample_above_ = svt_aom_use_intra_edge_upsample(
                        bw_, bh_, angle - 90, 0);
                    upsample_left_ = svt_aom_use_intra_edge_upsample(
                        bw_, bh_, angle - 180, 0);
                } else {
                    upsample_above_ = upsample_left_ = 0;
                }

                Predict();

                // check the result
                for (int r = 0; r < bh_; ++r) {
                    for (int c = 0; c < bw_; ++c) {
                        ASSERT_EQ(dst_ref_[r * dst_stride_ + c],
                                  dst_tst_[r * dst_stride_ + c])
                            << bw_ << "x" << bh_ << " r: " << r << " c: " << c
                            << " dx: " << dx_ << " dy: " << dy_
                            << " upsample_above: " << upsample_above_
                            << " upsample_left: " << upsample_left_;
                    }
                }
            }
        }
    }

    Sample dst_ref_data_[pred_buf_size];
    Sample dst_tst_data_[pred_buf_size];

    Sample left_data_[neighbor_buf_size];
    Sample above_data_[neighbor_buf_size];

    Sample *dst_ref_;
    Sample *dst_tst_;
    Sample *above_;
    Sample *left_;
    int dst_stride_;

    int upsample_above_;
    int upsample_left_;
    int enable_upsample_;
    int bw_;
    int bh_;
    int dx_;
    int dy_;
    int bd_;

    int start_angle_;
    int stop_angle_;

    FuncType ref_func_;
    FuncType tst_func_;
};

class LowbdZ1PredTest : public DrPredTest<uint8_t, Z1_LBD>,
                        public ::testing::TestWithParam<Z1_LbdPredParam> {
  public:
    LowbdZ1PredTest() {
        start_angle_ = z1_start_angle;
        stop_angle_ = start_angle_ + 90;
        ref_func_ = svt_av2_dr_prediction_z1_c;
        tst_func_ = TEST_GET_PARAM(0);
        enable_upsample_ = TEST_GET_PARAM(1);
        bd_ = 8;

        common_init();
    }

  protected:
    void Predict() override {
        ref_func_(dst_ref_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_above_,
                  dx_,
                  dy_);
        tst_func_(dst_tst_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_above_,
                  dx_,
                  dy_);
    }
};

TEST_P(LowbdZ1PredTest, MatchTest) {
    RunAllTest();
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, LowbdZ1PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z1_avx2),
                       ::testing::Values(0, 1)));
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, LowbdZ1PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z1_neon),
                       ::testing::Values(0, 1)));
#endif  // ARCH_AARCH64

class LowbdZ2PredTest : public DrPredTest<uint8_t, Z2_LBD>,
                        public ::testing::TestWithParam<Z2_LbdPredParam> {
  public:
    LowbdZ2PredTest() {
        start_angle_ = z2_start_angle;
        stop_angle_ = start_angle_ + 90;
        ref_func_ = svt_av2_dr_prediction_z2_c;
        tst_func_ = TEST_GET_PARAM(0);
        enable_upsample_ = TEST_GET_PARAM(1);
        bd_ = 8;

        common_init();
    }

  protected:
    void Predict() override {
        ref_func_(dst_ref_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_above_,
                  upsample_left_,
                  dx_,
                  dy_);
        tst_func_(dst_tst_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_above_,
                  upsample_left_,
                  dx_,
                  dy_);
    }
};

TEST_P(LowbdZ2PredTest, MatchTest) {
    RunAllTest();
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, LowbdZ2PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z2_avx2),
                       ::testing::Values(0, 1)));

#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, LowbdZ2PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z2_neon),
                       ::testing::Values(0, 1)));
#endif  // ARCH_AARCH64

class LowbdZ3PredTest : public DrPredTest<uint8_t, Z3_LBD>,
                        public ::testing::TestWithParam<Z3_LbdPredParam> {
  public:
    LowbdZ3PredTest() {
        start_angle_ = z3_start_angle;
        stop_angle_ = start_angle_ + 90;
        ref_func_ = svt_av2_dr_prediction_z3_c;
        tst_func_ = TEST_GET_PARAM(0);
        enable_upsample_ = TEST_GET_PARAM(1);
        bd_ = 8;

        common_init();
    }

  protected:
    void Predict() override {
        ref_func_(dst_ref_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_left_,
                  dx_,
                  dy_);
        tst_func_(dst_tst_,
                  dst_stride_,
                  bw_,
                  bh_,
                  above_,
                  left_,
                  upsample_left_,
                  dx_,
                  dy_);
    }
};

TEST_P(LowbdZ3PredTest, MatchTest) {
    RunAllTest();
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, LowbdZ3PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z3_avx2),
                       ::testing::Values(0, 1)));
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, LowbdZ3PredTest,
    ::testing::Combine(::testing::Values(svt_av2_dr_prediction_z3_neon),
                       ::testing::Values(0, 1)));
#endif  // ARCH_AARCH64

// Intra derivative table used by the high bit depth predictors (indexed by
// angle, entry 0 unused).
const int16_t hbd_dr_intra_derivative[90] = {
    0,   4096, 2048, 1365, 1024, 819, 682, 585, 512, 455, 409, 409, 409,
    372, 341,  292,  273,  256,  227, 215, 204, 186, 178, 170, 157, 151,
    146, 136,  132,  128,  117,  110, 107, 99,  97,  97,  93,  87,  83,
    81,  77,   74,   73,   69,   66,  64,  62,  59,  56,  55,  53,  50,
    49,  47,   44,   42,   42,   41,  38,  37,  35,  32,  31,  30,  28,
    27,  26,   24,   23,   22,   20,  19,  18,  16,  15,  14,  12,  11,
    10,  10,   10,   9,    8,    7,   6,   5,   4,   3,   2,   1};

static int hbd_get_dx(int angle) {
    if (angle > 0 && angle < 90)
        return hbd_dr_intra_derivative[angle];
    if (angle > 90 && angle < 180)
        return hbd_dr_intra_derivative[180 - angle];
    return 1;
}

static int hbd_get_dy(int angle) {
    if (angle > 90 && angle < 180)
        return hbd_dr_intra_derivative[angle - 90];
    if (angle > 180 && angle < 270)
        return hbd_dr_intra_derivative[270 - angle];
    return 1;
}

using HbdDrIdifFunc = void (*)(uint16_t *dst, ptrdiff_t stride, int bw, int bh,
                               const uint16_t *above, const uint16_t *left,
                               int dx, int dy, int bd, int mrl_index);

struct HbdDrIdifParam {
    int zone;
    HbdDrIdifFunc ref_func;
    HbdDrIdifFunc tst_func;
};

static const int kHbdDrSizes[] = {4, 8, 16, 32, 64};
static const int kHbdDrBitDepths[] = {8, 10, 12};

/**
 * @brief Unit test for high bit depth directional prediction with the 4-tap
 * interpolation filter:
 * - av2_highbd_dr_prediction_z{1, 2, 3}_idif_neon
 *
 * Test strategy:
 * Compare against the C reference for every block size from 4x4 to 64x64,
 * every angle of the zone (dx/dy as used by the encoder), mrl_index 0-3 and
 * bit depths 8/10/12. The edges are filled with random samples, all 0, all
 * max, alternating 0/max and random 0/max samples (the last two drive the
 * filter outside the pixel range). The edge buffers hold exactly the samples
 * the C code reads, and the whole destination buffer (including the area
 * around the block) is compared.
 */
class HbdDrIdifPredTest : public ::testing::TestWithParam<HbdDrIdifParam> {
  public:
    HbdDrIdifPredTest() : param_(GetParam()) {
    }

  protected:
    static const int kStride = 2 * MAX_TX_SIZE + 8;
    static const int kDstSize = kStride * MAX_TX_SIZE;
    static const int kNumPatterns = 5;

    int start_angle() const {
        return (param_.zone - 1) * 90;
    }

    // Edge index ranges [lo, hi] read by the C code.
    void edge_ranges(int bw, int bh, int mrl, int *a_lo, int *a_hi, int *l_lo,
                     int *l_hi) const {
        const int max_base = bw + bh - 1 + (mrl << 1);
        *a_lo = *l_lo = 0;
        *a_hi = *l_hi = -1;
        if (param_.zone == 1) {
            *a_lo = -1;
            *a_hi = max_base + 2;
        } else if (param_.zone == 2) {
            *a_lo = *l_lo = -2 - mrl;
            *a_hi = bw;
            *l_hi = bh;
        } else {
            *l_lo = -1;
            *l_hi = max_base + 2;
        }
    }

    static void fill_edge(std::vector<uint16_t> &buf, int pattern, int bd,
                          SVTRandom &rnd) {
        const int max = (1 << bd) - 1;
        for (size_t i = 0; i < buf.size(); ++i) {
            const int v = rnd.random();
            switch (pattern) {
            case 0: buf[i] = (uint16_t)(v & max); break;
            case 1: buf[i] = (uint16_t)max; break;
            case 2: buf[i] = 0; break;
            case 3: buf[i] = (i & 1) ? (uint16_t)max : 0; break;
            default: buf[i] = (v & 1) ? (uint16_t)max : 0; break;
            }
        }
    }

    void RunMatchTest() {
        SVTRandom rnd(0, 65535);
        for (int angle = start_angle() + 1; angle < start_angle() + 90;
             ++angle) {
            const int dx = hbd_get_dx(angle);
            const int dy = hbd_get_dy(angle);
            for (int bd : kHbdDrBitDepths) {
                for (int mrl = 0; mrl < 4; ++mrl) {
                    for (int bw : kHbdDrSizes) {
                        for (int bh : kHbdDrSizes) {
                            for (int pattern = 0; pattern < kNumPatterns;
                                 ++pattern) {
                                RunOne(bw, bh, dx, dy, bd, mrl, pattern, rnd);
                                if (HasFatalFailure())
                                    return;
                            }
                        }
                    }
                }
            }
        }
    }

    void RunOne(int bw, int bh, int dx, int dy, int bd, int mrl, int pattern,
                SVTRandom &rnd) {
        int a_lo, a_hi, l_lo, l_hi;
        edge_ranges(bw, bh, mrl, &a_lo, &a_hi, &l_lo, &l_hi);
        std::vector<uint16_t> above_buf(a_hi - a_lo + 1);
        std::vector<uint16_t> left_buf(l_hi - l_lo + 1);
        fill_edge(above_buf, pattern, bd, rnd);
        fill_edge(left_buf, pattern, bd, rnd);
        const uint16_t *above =
            above_buf.empty() ? nullptr : above_buf.data() - a_lo;
        const uint16_t *left =
            left_buf.empty() ? nullptr : left_buf.data() - l_lo;

        for (int i = 0; i < kDstSize; ++i)
            dst_ref_[i] = dst_tst_[i] = (uint16_t)rnd.random();

        param_.ref_func(
            dst_ref_, kStride, bw, bh, above, left, dx, dy, bd, mrl);
        param_.tst_func(
            dst_tst_, kStride, bw, bh, above, left, dx, dy, bd, mrl);

        for (int r = 0; r < MAX_TX_SIZE; ++r) {
            for (int c = 0; c < kStride; ++c) {
                ASSERT_EQ(dst_ref_[r * kStride + c], dst_tst_[r * kStride + c])
                    << "zone " << param_.zone << " " << bw << "x" << bh << " r "
                    << r << " c " << c << " dx " << dx << " dy " << dy << " bd "
                    << bd << " mrl " << mrl << " pattern " << pattern;
            }
        }
    }

    void RunSpeedTest() {
        SVTRandom rnd(0, 65535);
        const int bd_list[] = {8, 10};
        printf("zone %d          C(us)   NEON(us)  speedup\n", param_.zone);
        for (int bd : bd_list) {
            double total_c = 0, total_o = 0;
            for (int bw : kHbdDrSizes) {
                for (int bh : kHbdDrSizes) {
                    if (bw * 4 < bh || bh * 4 < bw)
                        continue;
                    int a_lo, a_hi, l_lo, l_hi;
                    edge_ranges(bw, bh, 0, &a_lo, &a_hi, &l_lo, &l_hi);
                    std::vector<uint16_t> above_buf(a_hi - a_lo + 1);
                    std::vector<uint16_t> left_buf(l_hi - l_lo + 1);
                    fill_edge(above_buf, 0, bd, rnd);
                    fill_edge(left_buf, 0, bd, rnd);
                    const uint16_t *above =
                        above_buf.empty() ? nullptr : above_buf.data() - a_lo;
                    const uint16_t *left =
                        left_buf.empty() ? nullptr : left_buf.data() - l_lo;
                    const int iters = (1 << 20) / (bw * bh);
                    double t[2];
                    for (int k = 0; k < 2; ++k) {
                        const HbdDrIdifFunc fn =
                            k ? param_.tst_func : param_.ref_func;
                        uint16_t *dst = k ? dst_tst_ : dst_ref_;
                        const auto start = std::chrono::steady_clock::now();
                        for (int it = 0; it < iters; ++it) {
                            for (int angle = start_angle() + 3;
                                 angle < start_angle() + 90;
                                 angle += 3) {
                                fn(dst,
                                   kStride,
                                   bw,
                                   bh,
                                   above,
                                   left,
                                   hbd_get_dx(angle),
                                   hbd_get_dy(angle),
                                   bd,
                                   0);
                            }
                        }
                        const auto end = std::chrono::steady_clock::now();
                        t[k] = std::chrono::duration<double, std::micro>(end -
                                                                         start)
                                   .count();
                    }
                    total_c += t[0];
                    total_o += t[1];
                    printf("bd%-2d %2dx%-2d  %10.0f %10.0f  %6.2fx\n",
                           bd,
                           bw,
                           bh,
                           t[0],
                           t[1],
                           t[0] / t[1]);
                }
            }
            printf("bd%-2d total  %10.0f %10.0f  %6.2fx\n",
                   bd,
                   total_c,
                   total_o,
                   total_c / total_o);
        }
    }

    HbdDrIdifParam param_;
    uint16_t dst_ref_[kDstSize];
    uint16_t dst_tst_[kDstSize];
};

TEST_P(HbdDrIdifPredTest, MatchTest) {
    RunMatchTest();
}

TEST_P(HbdDrIdifPredTest, DISABLED_Speed) {
    RunSpeedTest();
}

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, HbdDrIdifPredTest,
    ::testing::Values(HbdDrIdifParam{1,
                                     av2_highbd_dr_prediction_z1_idif_c,
                                     av2_highbd_dr_prediction_z1_idif_neon},
                      HbdDrIdifParam{2,
                                     av2_highbd_dr_prediction_z2_idif_c,
                                     av2_highbd_dr_prediction_z2_idif_neon},
                      HbdDrIdifParam{3,
                                     av2_highbd_dr_prediction_z3_idif_c,
                                     av2_highbd_dr_prediction_z3_idif_neon}));
#endif  // ARCH_AARCH64
}  // namespace
