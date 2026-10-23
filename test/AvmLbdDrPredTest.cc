/*
 * Copyright(c) 2026 Intel Corporation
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
 * @file AvmLbdDrPredTest.cc
 *
 * @brief Unit test for the 8-bit AV2 IDIF directional intra predictors:
 * - av2_dr_prediction_z{1, 2, 3}_idif_c
 *
 * Test strategy:
 * The 8-bit predictor must produce exactly the samples of its
 * av2_highbd_dr_prediction_z*_idif twin at bd = 8, which is what the encoder
 * runs today for 8-bit content. Both get the same random (and extreme) 8-bit
 * neighbours, for every block size, every angle of the zone and every MRL
 * index.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using LbdDrFunc = void (*)(uint8_t *dst, ptrdiff_t stride, int bw, int bh,
                           const uint8_t *above, const uint8_t *left, int dx,
                           int dy, int mrl_index);
using HbdDrFunc = void (*)(uint16_t *dst, ptrdiff_t stride, int bw, int bh,
                           const uint16_t *above, const uint16_t *left, int dx,
                           int dy, int bd, int mrl_index);

using AvmLbdDrPredParam = std::tuple<int,        /**< zone (1, 2, 3) */
                                     int,        /**< width */
                                     int,        /**< height */
                                     HbdDrFunc,  /**< reference */
                                     LbdDrFunc>; /**< test function */

// The AV2 dr_intra_derivative table (av2_common_int.h)
static const int16_t kDrIntraDerivative[90] = {
    0,   4096, 2048, 1365, 1024, 819, 682, 585, 512, 455, 409, 409, 409,
    372, 341,  292,  273,  256,  227, 215, 204, 186, 178, 170, 157, 151,
    146, 136,  132,  128,  117,  110, 107, 99,  97,  97,  93,  87,  83,
    81,  77,   74,   73,   69,   66,  64,  62,  59,  56,  55,  53,  50,
    49,  47,   44,   42,   42,   41,  38,  37,  35,  32,  31,  30,  28,
    27,  26,   24,   23,   22,   20,  19,  18,  16,  15,  14,  12,  11,
    10,  10,   10,   9,    8,    7,   6,   5,   4,   3,   2,   1};

// The predictors read the neighbours from index -2 - mrl_index up to
// (bw + bh) + 2 * mrl_index + 1.
static const int kNbrOffset = 16;
static const int kNbrSize = kNbrOffset + 2 * 64 + 64;
static const int kDstStride = 72;
static const int kMaxSize = 64;

class AvmLbdDrPredTest : public ::testing::TestWithParam<AvmLbdDrPredParam> {
  public:
    AvmLbdDrPredTest()
        : rnd_(8, false),
          zone_(TEST_GET_PARAM(0)),
          width_(TEST_GET_PARAM(1)),
          height_(TEST_GET_PARAM(2)),
          ref_func_(TEST_GET_PARAM(3)),
          tst_func_(TEST_GET_PARAM(4)) {
    }

    void SetUp() override {
        svt_aom_setup_common_rtcd_internal(svt_aom_get_cpu_flags_to_use());
    }

    void fill_random() {
        for (int i = 0; i < kNbrSize; ++i) {
            above8_[i] = (uint8_t)rnd_.random();
            left8_[i] = (uint8_t)rnd_.random();
        }
    }

    void fill_const(uint8_t above_val, uint8_t left_val) {
        memset(above8_, above_val, sizeof(above8_));
        memset(left8_, left_val, sizeof(left8_));
    }

    void check(int angle, int mrl_index) {
        int dx, dy;
        if (zone_ == 1) {
            dx = kDrIntraDerivative[angle];
            dy = 1;
        } else if (zone_ == 2) {
            dx = kDrIntraDerivative[180 - angle];
            dy = kDrIntraDerivative[angle - 90];
        } else {
            dx = 1;
            dy = kDrIntraDerivative[270 - angle];
        }
        for (int i = 0; i < kNbrSize; ++i) {
            above16_[i] = above8_[i];
            left16_[i] = left8_[i];
        }
        memset(dst8_, 0, sizeof(dst8_));
        memset(dst16_, 0, sizeof(dst16_));
        ref_func_(dst16_,
                  kDstStride,
                  width_,
                  height_,
                  above16_ + kNbrOffset,
                  left16_ + kNbrOffset,
                  dx,
                  dy,
                  8,
                  mrl_index);
        tst_func_(dst8_,
                  kDstStride,
                  width_,
                  height_,
                  above8_ + kNbrOffset,
                  left8_ + kNbrOffset,
                  dx,
                  dy,
                  mrl_index);
        for (int r = 0; r < height_; ++r) {
            for (int c = 0; c < width_; ++c) {
                ASSERT_EQ(dst16_[r * kDstStride + c], dst8_[r * kDstStride + c])
                    << "zone " << zone_ << " " << width_ << "x" << height_
                    << " angle " << angle << " mrl " << mrl_index
                    << " mismatch at (" << r << ", " << c << ")";
            }
        }
    }

    // Every angle of the zone with a derivative, for every MRL index
    void run_angles(int times, bool extreme) {
        const int start = zone_ == 1 ? 0 : zone_ == 2 ? 90 : 180;
        for (int angle = start + 1; angle < start + 90; ++angle) {
            if ((zone_ == 1 && !kDrIntraDerivative[angle]) ||
                (zone_ == 2 && (!kDrIntraDerivative[180 - angle] ||
                                !kDrIntraDerivative[angle - 90])) ||
                (zone_ == 3 && !kDrIntraDerivative[270 - angle]))
                continue;
            for (int mrl_index = 0; mrl_index < 4; ++mrl_index) {
                if (extreme) {
                    static const uint8_t kVals[] = {0, 255};
                    for (uint8_t a : kVals) {
                        for (uint8_t l : kVals) {
                            fill_const(a, l);
                            check(angle, mrl_index);
                        }
                    }
                } else {
                    for (int i = 0; i < times; ++i) {
                        fill_random();
                        check(angle, mrl_index);
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int zone_;
    const int width_;
    const int height_;
    const HbdDrFunc ref_func_;
    const LbdDrFunc tst_func_;
    uint8_t above8_[kNbrSize];
    uint8_t left8_[kNbrSize];
    uint16_t above16_[kNbrSize];
    uint16_t left16_[kNbrSize];
    uint8_t dst8_[kDstStride * kMaxSize];
    uint16_t dst16_[kDstStride * kMaxSize];
};

TEST_P(AvmLbdDrPredTest, MatchTest) {
    run_angles(20, false);
}

TEST_P(AvmLbdDrPredTest, ExtremeTest) {
    run_angles(0, true);
}

// The 25 AV2 TX sizes
#define DR_SIZES(P, zone, ref, tst)                           \
    P(zone, 4, 4, ref, tst), P(zone, 8, 8, ref, tst),         \
        P(zone, 16, 16, ref, tst), P(zone, 32, 32, ref, tst), \
        P(zone, 64, 64, ref, tst), P(zone, 4, 8, ref, tst),   \
        P(zone, 8, 4, ref, tst), P(zone, 8, 16, ref, tst),    \
        P(zone, 16, 8, ref, tst), P(zone, 16, 32, ref, tst),  \
        P(zone, 32, 16, ref, tst), P(zone, 32, 64, ref, tst), \
        P(zone, 64, 32, ref, tst), P(zone, 4, 16, ref, tst),  \
        P(zone, 16, 4, ref, tst), P(zone, 8, 32, ref, tst),   \
        P(zone, 32, 8, ref, tst), P(zone, 16, 64, ref, tst),  \
        P(zone, 64, 16, ref, tst), P(zone, 4, 32, ref, tst),  \
        P(zone, 32, 4, ref, tst), P(zone, 8, 64, ref, tst),   \
        P(zone, 64, 8, ref, tst), P(zone, 4, 64, ref, tst),   \
        P(zone, 64, 4, ref, tst)

#define DR_PARAM(zone, w, h, ref, tst) std::make_tuple(zone, w, h, ref, tst)

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdDrPredTest,
    ::testing::Values(DR_SIZES(DR_PARAM, 1, av2_highbd_dr_prediction_z1_idif_c,
                               av2_dr_prediction_z1_idif_c),
                      DR_SIZES(DR_PARAM, 2, av2_highbd_dr_prediction_z2_idif_c,
                               av2_dr_prediction_z2_idif_c),
                      DR_SIZES(DR_PARAM, 3, av2_highbd_dr_prediction_z3_idif_c,
                               av2_dr_prediction_z3_idif_c)));

}  // namespace
