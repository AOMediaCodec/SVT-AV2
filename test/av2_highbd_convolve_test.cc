/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#include <chrono>
#include <cstring>
#include <ostream>
#include <set>
#include <vector>

#include "acm_random.h"
#include "av2/common/common_data.h"
#include "config/av2_rtcd.h"
#include "gtest/gtest.h"

namespace {

// Do not test the 12-tap filter because no optimized implementation exists.
#undef INTERP_FILTERS_ALL
#define INTERP_FILTERS_ALL 4

class BlockSize {
  public:
    BlockSize(int w, int h) : width_(w), height_(h) {
    }

    int Width() const {
        return width_;
    }
    int Height() const {
        return height_;
    }

    bool operator<(const BlockSize &other) const {
        if (Width() == other.Width()) {
            return Height() < other.Height();
        }
        return Width() < other.Width();
    }

    bool operator==(const BlockSize &other) const {
        return Width() == other.Width() && Height() == other.Height();
    }

  private:
    int width_;
    int height_;
};

// Block size / bit depth / test function used to parameterize the tests.
template <typename T>
class TestParam {
  public:
    TestParam(const BlockSize &block, int bd, T test_func)
        : block_(block), bd_(bd), test_func_(test_func) {
    }

    const BlockSize &Block() const {
        return block_;
    }
    int BitDepth() const {
        return bd_;
    }
    T TestFunction() const {
        return test_func_;
    }

    bool operator==(const TestParam &other) const {
        return Block() == other.Block() && BitDepth() == other.BitDepth() &&
               TestFunction() == other.TestFunction();
    }

  private:
    BlockSize block_;
    int bd_;
    T test_func_;
};

template <typename T>
std::ostream &operator<<(std::ostream &os, const TestParam<T> &test_arg) {
    return os << "TestParam { width:" << test_arg.Block().Width()
              << " height:" << test_arg.Block().Height()
              << " bd:" << test_arg.BitDepth() << " }";
}

// AV2ConvolveTest is the base class that all convolve tests should derive from.
// It provides storage/methods for generating randomized buffers for both
// low bit-depth and high bit-depth, and setup/teardown methods for clearing
// system state. Implementors can get the bit-depth / block-size /
// test function by calling GetParam().
template <typename T>
class AV2ConvolveTest : public ::testing::TestWithParam<TestParam<T>> {
  public:
    void SetUp() override {
        rnd_.Reset(12345);
    }

    // Randomizes the 8-bit input buffer and returns a pointer to it. Note that
    // the pointer is safe to use with an 8-tap filter. The stride can range
    // from width to (width + kPadding). Also note that the pointer is to the
    // same memory location.
    static constexpr int kInputPadding = 8;

    // Get a pointer to a buffer with stride == width. Note that we must have
    // the test param passed in explicitly -- the gtest framework does not
    // support calling GetParam() within a templatized class.
    // Note that FirstRandomInput8 always returns the same pointer -- if two
    // inputs are needed, also use SecondRandomInput8.
    const uint8_t *FirstRandomInput8(const TestParam<T> &param) {
        // Note we can't call GetParam() directly -- gtest does not support
        // this for parameterized types.
        return RandomInput8(input8_1_, param);
    }

    const uint8_t *SecondRandomInput8(const TestParam<T> &param) {
        return RandomInput8(input8_2_, param);
    }

    // Some of the intrinsics perform writes in 32 byte chunks. Moreover, some
    // of the instrinsics assume that the stride is also a multiple of 32.
    // To satisfy these constraints and also remain simple, output buffer
    // strides are assumed MAX_SB_SIZE.
    static constexpr int kOutputStride = MAX_SB_SIZE;

    // Check that two 8-bit output buffers are identical.
    void AssertOutputBufferEq(const uint8_t *p1, const uint8_t *p2, int width,
                              int height) {
        ASSERT_TRUE(p1 != p2)
            << "Buffers must be at different memory locations";
        for (int j = 0; j < height; ++j) {
            if (memcmp(p1, p2, sizeof(*p1) * width) == 0) {
                p1 += kOutputStride;
                p2 += kOutputStride;
                continue;
            }
            for (int i = 0; i < width; ++i) {
                ASSERT_EQ(p1[i], p2[i])
                    << width << "x" << height << " Pixel mismatch at (" << i
                    << ", " << j << ")";
            }
        }
    }

    // Note that the randomized values are capped by bit-depth.
    const uint16_t *FirstRandomInput12(const TestParam<T> &param) {
        return RandomInput12(input16_1_, param);
    }

    const uint16_t *SecondRandomInput12(const TestParam<T> &param) {
        return RandomInput12(input16_2_, param);
    }

    const uint16_t *FirstRandomInput16Extreme(const TestParam<T> &param) {
        return RandomInput16Extreme(input16_1_, param);
    }

    // Check that two 16-bit output buffers are identical.
    void AssertOutputBufferEq(const uint16_t *p1, const uint16_t *p2, int width,
                              int height) {
        ASSERT_TRUE(p1 != p2)
            << "Buffers must be in different memory locations";
        for (int j = 0; j < height; ++j) {
            if (memcmp(p1, p2, sizeof(*p1) * width) == 0) {
                p1 += kOutputStride;
                p2 += kOutputStride;
                continue;
            }
            for (int i = 0; i < width; ++i) {
                ASSERT_EQ(p1[i], p2[i])
                    << width << "x" << height << " Pixel mismatch at (" << i
                    << ", " << j << ")";
            }
        }
    }

  private:
    const uint8_t *RandomInput8(uint8_t *p, const TestParam<T> &param) {
        EXPECT_EQ(8, param.BitDepth());
        EXPECT_GE(MAX_SB_SIZE, param.Block().Width());
        EXPECT_GE(MAX_SB_SIZE, param.Block().Height());
        const int padded_width = param.Block().Width() + kInputPadding;
        const int padded_height = param.Block().Height() + kInputPadding;
        Randomize(p, padded_width * padded_height);
        return p + (kInputPadding / 2) * padded_width + kInputPadding / 2;
    }

    void Randomize(uint8_t *p, int size) {
        for (int i = 0; i < size; ++i) {
            p[i] = rnd_.Rand8();
        }
    }

    const uint16_t *RandomInput12(uint16_t *p, const TestParam<T> &param) {
        // Check that this is only called with high bit-depths up to 12.
        EXPECT_TRUE(param.BitDepth() == 8 || param.BitDepth() == 10 ||
                    param.BitDepth() == 12);
        EXPECT_GE(MAX_SB_SIZE, param.Block().Width());
        EXPECT_GE(MAX_SB_SIZE, param.Block().Height());
        const int padded_width = param.Block().Width() + kInputPadding;
        const int padded_height = param.Block().Height() + kInputPadding;
        Randomize12(p, padded_width * padded_height, param.BitDepth());
        return p + (kInputPadding / 2) * padded_width + kInputPadding / 2;
    }

    void Randomize12(uint16_t *p, int size, int bit_depth) {
        EXPECT_TRUE(bit_depth == 8 || bit_depth == 10 || bit_depth == 12);
        // Make sure bitdepth is capped in case error not triggered
        const int bd_capped = bit_depth >= 12 ? 12 : bit_depth;
        for (int i = 0; i < size; ++i) {
            p[i] = static_cast<uint16_t>(
                Clamp(rnd_.Rand12(), 0, (1 << bd_capped) - 1));
        }
    }

    int Clamp(int value, int low, int high) {
        return value < low ? low : (value > high ? high : value);
    }

    const uint16_t *RandomInput16Extreme(uint16_t *p,
                                         const TestParam<T> &param) {
        // Check that this is only called with high bit-depths.
        EXPECT_TRUE(param.BitDepth() == 10 || param.BitDepth() == 12);
        EXPECT_GE(MAX_SB_SIZE, param.Block().Width());
        EXPECT_GE(MAX_SB_SIZE, param.Block().Height());
        const int padded_width = param.Block().Width() + kInputPadding;
        const int padded_height = param.Block().Height() + kInputPadding;
        RandomizeExtreme(p, padded_width * padded_height, param.BitDepth());
        return p + (kInputPadding / 2) * padded_width + kInputPadding / 2;
    }

    void RandomizeExtreme(uint16_t *p, int size, int max_bit_range) {
        EXPECT_GE(12, max_bit_range);
        const int max_val = (1 << max_bit_range) - 1;
        for (int i = 0; i < size; ++i) {
            p[i] = static_cast<uint16_t>(RandBool() ? max_val : 0);
        }
    }

    int RandBool() {
        const uint32_t value = rnd_.Rand8();
        // There's a bit more entropy in the upper bits of this implementation.
        return (value >> 7) & 0x1;
    }

    static constexpr int kInputStride = MAX_SB_SIZE + kInputPadding;

    libaom_test::ACMRandom rnd_;
    // Statically allocate all the memory that is needed for the tests. Note
    // that we cannot allocate output memory here. It must use DECLARE_ALIGNED,
    // which is a C99 feature and interacts badly with C++ member variables.
    uint8_t input8_1_[kInputStride * kInputStride];
    uint8_t input8_2_[kInputStride * kInputStride];
    uint16_t input16_1_[kInputStride * kInputStride];
    uint16_t input16_2_[kInputStride * kInputStride];
};

///////////////////////////////////////////////////////
// Single reference convolve functions (high bit-depth)
///////////////////////////////////////////////////////

typedef void (*highbd_convolve_2d_func)(
    const uint16_t *src, int src_stride, uint16_t *dst, int dst_stride, int w,
    int h, const InterpFilterParams *filter_params_x,
    const InterpFilterParams *filter_params_y, const int subpel_x_qn,
    const int subpel_y_qn, ConvolveParams *conv_params, int bd);

typedef void (*highbd_convolve_x_func)(
    const uint16_t *src, int src_stride, uint16_t *dst, int dst_stride, int w,
    int h, const InterpFilterParams *filter_params_x, const int subpel_x_qn,
    ConvolveParams *conv_params, int bd);

// Test the test-parameters generators work as expected.
class AV2ConvolveParametersTest : public ::testing::Test {};

// Generate the list of all luma and chroma block sizes that need to be tested
// for the given bit-depths. The test function is the same for all generated
// parameters.
template <typename T>
std::vector<TestParam<T>> GetTestParams(std::initializer_list<int> bit_depths,
                                        T test_func) {
    std::set<BlockSize> sizes;
    for (int b = BLOCK_4X4; b < BLOCK_SIZES_ALL; ++b) {
        const int w = block_size_wide[b];
        const int h = block_size_high[b];
        sizes.insert(BlockSize(w, h));
        // Add in smaller chroma sizes as well.
        if (w == 4 || h == 4) {
            sizes.insert(BlockSize(w / 2, h / 2));
        }
    }
    sizes.insert(BlockSize(24, 24));
    // Widths and heights of 12 and 20 take the C fallback.
    sizes.insert(BlockSize(12, 12));
    sizes.insert(BlockSize(20, 20));
    sizes.insert(BlockSize(12, 20));
    sizes.insert(BlockSize(20, 12));

    std::vector<TestParam<T>> result;
    for (const BlockSize &block : sizes) {
        for (int bd : bit_depths) {
            result.push_back(TestParam<T>(block, bd, test_func));
        }
    }
    return result;
}

template <typename T>
std::vector<TestParam<T>> GetHighbdTestParams(T test_func) {
    return GetTestParams({10}, test_func);
}

template <typename T>
::testing::internal::ParamGenerator<TestParam<T>> BuildHighbdParams(
    T test_func) {
    return ::testing::ValuesIn(GetHighbdTestParams(test_func));
}

TEST_F(AV2ConvolveParametersTest, GetHighbdTestParams) {
    auto v = GetHighbdTestParams(av2_highbd_convolve_x_sr_c);
    ASSERT_EQ(41U, v.size());
    for (const auto &p : v) {
        ASSERT_EQ(10, p.BitDepth());
        bool same_fn = av2_highbd_convolve_x_sr_c == p.TestFunction();
        ASSERT_TRUE(same_fn);
    }
}

// Single reference convolve-x functions (high bit-depth)
class AV2ConvolveXHighbdTest : public AV2ConvolveTest<highbd_convolve_x_func> {
  public:
    void RunTest() {
        for (int sub_x = 0; sub_x < 16; ++sub_x) {
            for (int f = EIGHTTAP_REGULAR; f < INTERP_FILTERS_ALL; ++f) {
                TestConvolve(sub_x, static_cast<InterpFilter>(f));
            }
        }
    }

  private:
    void TestConvolve(const int sub_x, const InterpFilter filter) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();
        const int bit_depth = GetParam().BitDepth();
        const InterpFilterParams *filter_params_x =
            av2_get_interp_filter_params_with_block_size(filter, width);
        ConvolveParams conv_params1 =
            get_conv_params_no_round(0, 0, NULL, 0, 0, bit_depth);
        const uint16_t *input = FirstRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        av2_highbd_convolve_x_sr_c(input,
                                   width,
                                   reference,
                                   kOutputStride,
                                   width,
                                   height,
                                   filter_params_x,
                                   sub_x,
                                   &conv_params1,
                                   bit_depth);

        ConvolveParams conv_params2 =
            get_conv_params_no_round(0, 0, NULL, 0, 0, bit_depth);
        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        GetParam().TestFunction()(input,
                                  width,
                                  test,
                                  kOutputStride,
                                  width,
                                  height,
                                  filter_params_x,
                                  sub_x,
                                  &conv_params2,
                                  bit_depth);

        AssertOutputBufferEq(reference, test, width, height);
    }
};

TEST_P(AV2ConvolveXHighbdTest, RunTest) {
    RunTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2ConvolveXHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_x_sr_c));

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AV2ConvolveXHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_x_sr_neon));
#endif

#if HAVE_SVE
INSTANTIATE_TEST_SUITE_P(SVE, AV2ConvolveXHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_x_sr_sve));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, AV2ConvolveXHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_x_sr_ssse3));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AV2ConvolveXHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_x_sr_avx2));
#endif

// Single reference convolve-y functions (high bit-depth)
typedef void (*highbd_convolve_y_func)(
    const uint16_t *src, int src_stride, uint16_t *dst, int dst_stride, int w,
    int h, const InterpFilterParams *filter_params_y, const int subpel_y_qn,
    int bd);

class AV2ConvolveYHighbdTest : public AV2ConvolveTest<highbd_convolve_y_func> {
  public:
    void RunTest() {
        for (int sub_y = 0; sub_y < 16; ++sub_y) {
            for (int f = EIGHTTAP_REGULAR; f < INTERP_FILTERS_ALL; ++f) {
                TestConvolve(sub_y, static_cast<InterpFilter>(f));
            }
        }
    }

  private:
    void TestConvolve(const int sub_y, const InterpFilter filter) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();
        const int bit_depth = GetParam().BitDepth();
        const InterpFilterParams *filter_params_y =
            av2_get_interp_filter_params_with_block_size(filter, height);
        const uint16_t *input = FirstRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        av2_highbd_convolve_y_sr_c(input,
                                   width,
                                   reference,
                                   kOutputStride,
                                   width,
                                   height,
                                   filter_params_y,
                                   sub_y,
                                   bit_depth);

        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        GetParam().TestFunction()(input,
                                  width,
                                  test,
                                  kOutputStride,
                                  width,
                                  height,
                                  filter_params_y,
                                  sub_y,
                                  bit_depth);

        AssertOutputBufferEq(reference, test, width, height);
    }
};

TEST_P(AV2ConvolveYHighbdTest, RunTest) {
    RunTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2ConvolveYHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_y_sr_c));

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AV2ConvolveYHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_y_sr_neon));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, AV2ConvolveYHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_y_sr_ssse3));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AV2ConvolveYHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_y_sr_avx2));
#endif

// Single reference convolve-2d functions (high bit-depth)
class AV2Convolve2DHighbdTest
    : public AV2ConvolveTest<highbd_convolve_2d_func> {
  public:
    void RunTest() {
        for (int sub_x = 0; sub_x < 16; ++sub_x) {
            for (int sub_y = 0; sub_y < 16; ++sub_y) {
                for (int h_f = EIGHTTAP_REGULAR; h_f <= BILINEAR; ++h_f) {
                    for (int v_f = EIGHTTAP_REGULAR; v_f <= BILINEAR; ++v_f) {
                        TestConvolve(static_cast<InterpFilter>(h_f),
                                     static_cast<InterpFilter>(v_f),
                                     sub_x,
                                     sub_y);
                    }
                }
            }
        }
    }

    void SpeedTest() {
        for (int h_f = EIGHTTAP_REGULAR; h_f <= BILINEAR; ++h_f) {
            for (int v_f = EIGHTTAP_REGULAR; v_f <= BILINEAR; ++v_f) {
                TestConvolveSpeed(static_cast<InterpFilter>(h_f),
                                  static_cast<InterpFilter>(v_f),
                                  50000,
                                  8,
                                  8);
            }
        }
    }

  private:
    void TestConvolve(const InterpFilter h_f, const InterpFilter v_f,
                      const int sub_x, const int sub_y) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();
        const int bit_depth = GetParam().BitDepth();
        const InterpFilterParams *filter_params_x =
            av2_get_interp_filter_params_with_block_size(h_f, width);
        const InterpFilterParams *filter_params_y =
            av2_get_interp_filter_params_with_block_size(v_f, height);
        const uint16_t *input = FirstRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        ConvolveParams conv_params1 =
            get_conv_params_no_round(0, 0, NULL, 0, 0, bit_depth);
        av2_highbd_convolve_2d_sr_c(input,
                                    width,
                                    reference,
                                    kOutputStride,
                                    width,
                                    height,
                                    filter_params_x,
                                    filter_params_y,
                                    sub_x,
                                    sub_y,
                                    &conv_params1,
                                    bit_depth);

        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        ConvolveParams conv_params2 =
            get_conv_params_no_round(0, 0, NULL, 0, 0, bit_depth);
        GetParam().TestFunction()(input,
                                  width,
                                  test,
                                  kOutputStride,
                                  width,
                                  height,
                                  filter_params_x,
                                  filter_params_y,
                                  sub_x,
                                  sub_y,
                                  &conv_params2,
                                  bit_depth);

        AssertOutputBufferEq(reference, test, width, height);
    }

    void TestConvolveSpeed(const InterpFilter h_f, const InterpFilter v_f,
                           int num_iters, int sub_x, int sub_y) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();
        const int bit_depth = GetParam().BitDepth();
        const InterpFilterParams *filter_params_x =
            av2_get_interp_filter_params_with_block_size(h_f, width);
        const InterpFilterParams *filter_params_y =
            av2_get_interp_filter_params_with_block_size(v_f, height);

        const uint16_t *input = FirstRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        ConvolveParams conv_params1 =
            get_conv_params_no_round(0, 0, nullptr, 0, 0, bit_depth);
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < num_iters; ++i) {
            av2_highbd_convolve_2d_sr_c(input,
                                        width,
                                        reference,
                                        kOutputStride,
                                        width,
                                        height,
                                        filter_params_x,
                                        filter_params_y,
                                        sub_x,
                                        sub_y,
                                        &conv_params1,
                                        bit_depth);
        }
        const int time1 = static_cast<int>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start)
                .count());

        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        ConvolveParams conv_params2 =
            get_conv_params_no_round(0, 0, nullptr, 0, 0, bit_depth);
        start = std::chrono::steady_clock::now();
        for (int i = 0; i < num_iters; ++i) {
            GetParam().TestFunction()(input,
                                      width,
                                      test,
                                      kOutputStride,
                                      width,
                                      height,
                                      filter_params_x,
                                      filter_params_y,
                                      sub_x,
                                      sub_y,
                                      &conv_params2,
                                      bit_depth);
        }
        const int time2 = static_cast<int>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start)
                .count());

        printf("%d - %d %3dx%-3d bd: %d ref: %d mod: %d (%3.2f)\n",
               h_f,
               v_f,
               width,
               height,
               bit_depth,
               time1,
               time2,
               (double)time1 / time2);
        AssertOutputBufferEq(reference, test, width, height);
    }
};

TEST_P(AV2Convolve2DHighbdTest, RunTest) {
    RunTest();
}
TEST_P(AV2Convolve2DHighbdTest, DISABLED_Speed) {
    SpeedTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2Convolve2DHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_2d_sr_c));

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AV2Convolve2DHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_2d_sr_neon));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, AV2Convolve2DHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_2d_sr_ssse3));
#endif

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AV2Convolve2DHighbdTest,
                         BuildHighbdParams(av2_highbd_convolve_2d_sr_avx2));
#endif

// The compound functions do not work for chroma block sizes. Provide
// a function to generate test parameters for just luma block sizes.
template <typename T>
std::vector<TestParam<T>> GetLumaTestParams(
    std::initializer_list<int> bit_depths, T test_func) {
    std::set<BlockSize> sizes;
    for (int b = BLOCK_4X4; b < BLOCK_SIZES_ALL; ++b) {
        const int w = block_size_wide[b];
        const int h = block_size_high[b];
        sizes.insert(BlockSize(w, h));
    }
    std::vector<TestParam<T>> result;
    for (int bit_depth : bit_depths) {
        for (const auto &block : sizes) {
            result.push_back(TestParam<T>(block, bit_depth, test_func));
        }
    }
    return result;
}

template <typename T>
std::vector<TestParam<T>> GetHighbdLumaTestParams(T test_func) {
    return GetLumaTestParams({8, 10}, test_func);
}

TEST_F(AV2ConvolveParametersTest, GetHighbdLumaTestParams) {
    auto v = GetHighbdLumaTestParams(av2_highbd_cwp_convolve_x_c);
    ASSERT_EQ(static_cast<size_t>(BLOCK_SIZES_ALL * 2), v.size());
    int num_8 = 0;
    int num_10 = 0;
    for (const auto &e : v) {
        ASSERT_TRUE(8 == e.BitDepth() || 10 == e.BitDepth());
        bool same_fn = av2_highbd_cwp_convolve_x_c == e.TestFunction();
        ASSERT_TRUE(same_fn);
        if (e.BitDepth() == 8) {
            ++num_8;
        } else {
            ++num_10;
        }
    }
    ASSERT_EQ(num_8, num_10);
}

template <typename T>
::testing::internal::ParamGenerator<TestParam<T>> BuildHighbdLumaParams(
    T test_func) {
    return ::testing::ValuesIn(GetHighbdLumaTestParams(test_func));
}

// Compound cases also need to test different frame offsets and weightings.
class CompoundParam {
  public:
    CompoundParam(int fwd_offset, int bck_offset)
        : fwd_offset_(fwd_offset), bck_offset_(bck_offset) {
    }

    bool UseWtdCompAvg() const {
        return bck_offset_ != (1 << (DIST_PRECISION_BITS - 1)) ||
               fwd_offset_ != (1 << (DIST_PRECISION_BITS - 1));
    }
    int FwdOffset() const {
        return fwd_offset_;
    }
    int BckOffset() const {
        return bck_offset_;
    }

  private:
    int fwd_offset_;
    int bck_offset_;
};

std::vector<CompoundParam> GetCompoundParams() {
    std::vector<CompoundParam> result;
    for (const auto &weights : cwp_weighting_factor) {
        for (int weight : weights) {
            result.push_back(
                CompoundParam(weight, (1 << CWP_WEIGHT_BITS) - weight));
        }
    }
    return result;
}

TEST_F(AV2ConvolveParametersTest, GetCompoundParams) {
    auto v = GetCompoundParams();
    ASSERT_EQ(2U * MAX_CWP_NUM, v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        ASSERT_EQ(i % MAX_CWP_NUM != 0, v[i].UseWtdCompAvg());
    }
}

ConvolveParams GetConvolveParams(int do_average, CONV_BUF_TYPE *conv_buf,
                                 int width, int bit_depth,
                                 const CompoundParam &compound) {
    ConvolveParams conv_params =
        get_conv_params_no_round(do_average, 0, conv_buf, width, 1, bit_depth);
    conv_params.fwd_offset = compound.FwdOffset();
    conv_params.bck_offset = compound.BckOffset();
    return conv_params;
}

/////////////////////////////////////////////////
// Compound convolve-x functions (high bit-depth)
/////////////////////////////////////////////////

class AV2ConvolveXHighbdCompoundTest
    : public AV2ConvolveTest<highbd_convolve_x_func> {
  public:
    void RunTest() {
        auto compound_params = GetCompoundParams();
        for (int sub_pix = 0; sub_pix < 16; ++sub_pix) {
            for (int f = EIGHTTAP_REGULAR; f < INTERP_FILTERS_ALL; ++f) {
                for (const auto &c : compound_params) {
                    TestConvolve(sub_pix, static_cast<InterpFilter>(f), c);
                }
            }
        }
    }

  protected:
    virtual const InterpFilterParams *FilterParams(
        InterpFilter f, const BlockSize &block) const {
        return av2_get_interp_filter_params_with_block_size(f, block.Width());
    }

    virtual highbd_convolve_x_func ReferenceFunc() const {
        return av2_highbd_cwp_convolve_x_c;
    }

  private:
    void TestConvolve(const int sub_pix, const InterpFilter filter,
                      const CompoundParam &compound) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();

        const uint16_t *input1 = FirstRandomInput12(GetParam());
        const uint16_t *input2 = SecondRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        DECLARE_ALIGNED(32, CONV_BUF_TYPE, reference_conv_buf[MAX_SB_SQUARE]);
        Convolve(ReferenceFunc(),
                 input1,
                 input2,
                 reference,
                 reference_conv_buf,
                 compound,
                 sub_pix,
                 filter);

        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        DECLARE_ALIGNED(32, CONV_BUF_TYPE, test_conv_buf[MAX_SB_SQUARE]);
        Convolve(GetParam().TestFunction(),
                 input1,
                 input2,
                 test,
                 test_conv_buf,
                 compound,
                 sub_pix,
                 filter);

        AssertOutputBufferEq(reference_conv_buf, test_conv_buf, width, height);
        AssertOutputBufferEq(reference, test, width, height);
    }

    void Convolve(highbd_convolve_x_func test_func, const uint16_t *src1,
                  const uint16_t *src2, uint16_t *dst, CONV_BUF_TYPE *conv_buf,
                  const CompoundParam &compound, const int sub_pix,
                  const InterpFilter filter) {
        const int width = GetParam().Block().Width();
        const int height = GetParam().Block().Height();
        const int bit_depth = GetParam().BitDepth();
        const InterpFilterParams *filter_params =
            FilterParams(filter, GetParam().Block());
        ConvolveParams conv_params =
            GetConvolveParams(0, conv_buf, kOutputStride, bit_depth, compound);
        test_func(src1,
                  width,
                  dst,
                  kOutputStride,
                  width,
                  height,
                  filter_params,
                  sub_pix,
                  &conv_params,
                  bit_depth);
        conv_params =
            GetConvolveParams(1, conv_buf, kOutputStride, bit_depth, compound);
        test_func(src2,
                  width,
                  dst,
                  kOutputStride,
                  width,
                  height,
                  filter_params,
                  sub_pix,
                  &conv_params,
                  bit_depth);
    }
};

TEST_P(AV2ConvolveXHighbdCompoundTest, RunTest) {
    RunTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2ConvolveXHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_x_c));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSE4_1, AV2ConvolveXHighbdCompoundTest,
    BuildHighbdLumaParams(av2_highbd_cwp_convolve_x_sse4_1));

INSTANTIATE_TEST_SUITE_P(AVX2, AV2ConvolveXHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_x_avx2));
#endif

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AV2ConvolveXHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_x_neon));
#if HAVE_SVE
INSTANTIATE_TEST_SUITE_P(SVE, AV2ConvolveXHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_x_sve));
#endif  // HAVE_SVE
#endif

/////////////////////////////////////////////////
// Compound convolve-y functions (high bit-depth)
/////////////////////////////////////////////////

// Again, the X and Y convolve functions have the same type signature and logic.
class AV2ConvolveYHighbdCompoundTest : public AV2ConvolveXHighbdCompoundTest {
    highbd_convolve_x_func ReferenceFunc() const override {
        return av2_highbd_cwp_convolve_y_c;
    }
    const InterpFilterParams *FilterParams(
        InterpFilter f, const BlockSize &block) const override {
        return av2_get_interp_filter_params_with_block_size(f, block.Height());
    }
};

TEST_P(AV2ConvolveYHighbdCompoundTest, RunTest) {
    RunTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2ConvolveYHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_y_c));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSE4_1, AV2ConvolveYHighbdCompoundTest,
    BuildHighbdLumaParams(av2_highbd_cwp_convolve_y_sse4_1));

INSTANTIATE_TEST_SUITE_P(AVX2, AV2ConvolveYHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_y_avx2));
#endif

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AV2ConvolveYHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_y_neon));
#if HAVE_SVE
INSTANTIATE_TEST_SUITE_P(SVE, AV2ConvolveYHighbdCompoundTest,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_y_sve));
#endif  // HAVE_SVE
#endif

//////////////////////////////////////////////////
// Compound convolve-2d functions (high bit-depth)
//////////////////////////////////////////////////

class AV2Convolve2DHighbdCompoundTestLarge
    : public AV2ConvolveTest<highbd_convolve_2d_func> {
  public:
    void RunTest() {
        auto compound_params = GetCompoundParams();
        for (int h_f = EIGHTTAP_REGULAR; h_f < INTERP_FILTERS_ALL; ++h_f) {
            for (int v_f = EIGHTTAP_REGULAR; v_f < INTERP_FILTERS_ALL; ++v_f) {
                for (int sub_x = 0; sub_x < 16; ++sub_x) {
                    for (int sub_y = 0; sub_y < 16; ++sub_y) {
                        for (const auto &compound : compound_params) {
                            TestConvolve(static_cast<InterpFilter>(h_f),
                                         static_cast<InterpFilter>(v_f),
                                         sub_x,
                                         sub_y,
                                         compound);
                        }
                    }
                }
            }
        }
    }

  private:
    void TestConvolve(const InterpFilter h_f, const InterpFilter v_f,
                      const int sub_x, const int sub_y,
                      const CompoundParam &compound) {
        const BlockSize &block = GetParam().Block();
        const int width = block.Width();
        const int height = block.Height();
        const uint16_t *input1 = FirstRandomInput12(GetParam());
        const uint16_t *input2 = SecondRandomInput12(GetParam());
        DECLARE_ALIGNED(32, uint16_t, reference[MAX_SB_SQUARE]);
        DECLARE_ALIGNED(32, CONV_BUF_TYPE, reference_conv_buf[MAX_SB_SQUARE]);
        Convolve(av2_highbd_cwp_convolve_2d_c,
                 input1,
                 input2,
                 reference,
                 reference_conv_buf,
                 compound,
                 h_f,
                 v_f,
                 sub_x,
                 sub_y);

        DECLARE_ALIGNED(32, uint16_t, test[MAX_SB_SQUARE]);
        DECLARE_ALIGNED(32, CONV_BUF_TYPE, test_conv_buf[MAX_SB_SQUARE]);
        Convolve(GetParam().TestFunction(),
                 input1,
                 input2,
                 test,
                 test_conv_buf,
                 compound,
                 h_f,
                 v_f,
                 sub_x,
                 sub_y);

        AssertOutputBufferEq(reference_conv_buf, test_conv_buf, width, height);
        AssertOutputBufferEq(reference, test, width, height);
    }

    void Convolve(highbd_convolve_2d_func test_func, const uint16_t *src1,
                  const uint16_t *src2, uint16_t *dst, uint16_t *conv_buf,
                  const CompoundParam &compound, const InterpFilter h_f,
                  const InterpFilter v_f, const int sub_x, const int sub_y) {
        const BlockSize &block = GetParam().Block();
        const int width = block.Width();
        const int height = block.Height();

        const InterpFilterParams *filter_params_x =
            av2_get_interp_filter_params_with_block_size(h_f, width);
        const InterpFilterParams *filter_params_y =
            av2_get_interp_filter_params_with_block_size(v_f, height);
        const int bit_depth = GetParam().BitDepth();
        ConvolveParams conv_params =
            GetConvolveParams(0, conv_buf, kOutputStride, bit_depth, compound);
        test_func(src1,
                  width,
                  dst,
                  kOutputStride,
                  width,
                  height,
                  filter_params_x,
                  filter_params_y,
                  sub_x,
                  sub_y,
                  &conv_params,
                  bit_depth);

        conv_params =
            GetConvolveParams(1, conv_buf, kOutputStride, bit_depth, compound);
        test_func(src2,
                  width,
                  dst,
                  kOutputStride,
                  width,
                  height,
                  filter_params_x,
                  filter_params_y,
                  sub_x,
                  sub_y,
                  &conv_params,
                  bit_depth);
    }
};

TEST_P(AV2Convolve2DHighbdCompoundTestLarge, RunTest) {
    RunTest();
}

INSTANTIATE_TEST_SUITE_P(C, AV2Convolve2DHighbdCompoundTestLarge,
                         BuildHighbdLumaParams(av2_highbd_cwp_convolve_2d_c));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AV2Convolve2DHighbdCompoundTestLarge,
    BuildHighbdLumaParams(av2_highbd_cwp_convolve_2d_avx2));
#endif

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AV2Convolve2DHighbdCompoundTestLarge,
    BuildHighbdLumaParams(av2_highbd_cwp_convolve_2d_neon));
#if HAVE_SVE2
INSTANTIATE_TEST_SUITE_P(
    SVE2, AV2Convolve2DHighbdCompoundTestLarge,
    BuildHighbdLumaParams(av2_highbd_cwp_convolve_2d_sve2));
#endif  // HAVE_SVE2
#endif

}  // namespace
