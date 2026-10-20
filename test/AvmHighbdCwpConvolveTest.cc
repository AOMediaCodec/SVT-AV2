/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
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
 * @file AvmHighbdCwpConvolveTest.cc
 *
 * @brief Unit test for the high bit depth compound (CWP) convolutions against
 * the C reference:
 * - av2_highbd_cwp_convolve_2d_neon
 * - av2_highbd_cwp_convolve_x_neon
 * - av2_highbd_cwp_convolve_y_neon
 * - av2_highbd_cwp_convolve_2d_copy_neon
 * Both the conv buffer and the output buffer are compared in full, margins
 * included, to catch stray writes.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <vector>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/convolve2.h"
#include "av2/common/filter.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using Cwp2dFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                           int dst_stride, int w, int h,
                           const InterpFilterParams *filter_params_x,
                           const InterpFilterParams *filter_params_y,
                           const int subpel_x_qn, const int subpel_y_qn,
                           ConvolveParams *conv_params, int bd);
using Cwp1dFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                           int dst_stride, int w, int h,
                           const InterpFilterParams *filter_params,
                           const int subpel_qn, ConvolveParams *conv_params,
                           int bd);
using CwpCopyFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                             int dst_stride, int w, int h,
                             ConvolveParams *conv_params, int bd);

struct CwpFuncs {
    Cwp2dFunc conv_2d;
    Cwp1dFunc conv_x;
    Cwp1dFunc conv_y;
    CwpCopyFunc copy;
    SvtCpuFlags required;
};

enum Kernel { K_2D, K_X, K_Y, K_COPY, K_COUNT };
static const char *const kKernelName[K_COUNT] = {"2d", "x", "y", "copy"};

enum Pattern {
    P_RANDOM,
    P_MAX,
    P_ZERO,
    P_CHECKER,
    P_BINARY,
    P_NEAR_EXTREME,
    P_COUNT
};

// Forward weights of CWP and TIP; the backward weight is 16 - fwd. 8 is the
// even average.
static const int kFwd[] = {8, 12, 4, 10, 6, 20, -4, 16, 18};
static const int kNumFwd = (int)(sizeof(kFwd) / sizeof(kFwd[0]));
static const int kBd[] = {8, 10, 12};
static const int kWidth[] = {2, 4, 6, 8, 12, 16, 20, 24, 32, 64, 128, 256};
static const int kHeight[] = {1, 2, 3, 4, 6, 8, 16, 32, 64, 128, 256};

static const int kMargin = 8;
static const int kMaxDim = MAX_SB_SIZE;
static const int kSrcStride = kMaxDim + 2 * kMargin + 13;
static const int kSrcRows = kMaxDim + 2 * kMargin;
static const int kOutStride = kMaxDim + 2 * kMargin + 5;
static const int kOutRows = kMaxDim + 2 * kMargin;

// All kernels the encoder may pass: the regular list (including the 12-tap
// encoder-only kernel) and the 4-tap list used for blocks 4 wide or less.
static std::vector<const InterpFilterParams *> all_filters() {
    std::vector<const InterpFilterParams *> f;
    for (int i = 0; i < INTERP_FILTERS_ALL; ++i) {
        f.push_back(&av2_interp_filter_params_list[i]);
    }
    for (int i = 0; i < SWITCHABLE_FILTERS + 1; ++i) {
        f.push_back(&av2_interp_4tap[i]);
    }
    return f;
}

struct CwpCase {
    Kernel kernel;
    int bd;
    int w;
    int h;
    const InterpFilterParams *fx;
    const InterpFilterParams *fy;
    int sx;
    int sy;
    int do_average;
    int fwd;
    int is_compound;
    Pattern pattern;
    int real_ref;  // conv buffer from a first prediction, else random
};

class AvmHighbdCwpConvolveTest : public ::testing::TestWithParam<CwpFuncs> {
  public:
    AvmHighbdCwpConvolveTest() : rnd_(0, 0x7fffffff), f_(GetParam()) {
        src_ = alloc(kSrcStride * kSrcRows);
        src2_ = alloc(kSrcStride * kSrcRows);
        d16_ref_ = alloc(kOutStride * kOutRows);
        d16_tst_ = alloc(kOutStride * kOutRows);
        dst_ref_ = alloc(kOutStride * kOutRows);
        dst_tst_ = alloc(kOutStride * kOutRows);
        memset(src_, 0, kSrcStride * kSrcRows * sizeof(uint16_t));
        memset(src2_, 0, kSrcStride * kSrcRows * sizeof(uint16_t));
        memset(d16_ref_, 0, kOutStride * kOutRows * sizeof(uint16_t));
        memset(dst_ref_, 0, kOutStride * kOutRows * sizeof(uint16_t));
    }

    ~AvmHighbdCwpConvolveTest() {
        free(src_);
        free(src2_);
        free(d16_ref_);
        free(d16_tst_);
        free(dst_ref_);
        free(dst_tst_);
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & f_.required) != f_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    static uint16_t *alloc(int n) {
        return (uint16_t *)malloc(n * sizeof(uint16_t));
    }

    int rand_int(int n) {
        return rnd_.random() % n;
    }

    // Fills the block and its margins (everything a kernel may read).
    void fill_src(uint16_t *buf, int bd, Pattern p, int w, int h) {
        const int max = (1 << bd) - 1;
        for (int r = 0; r < h + 2 * kMargin; ++r) {
            for (int c = 0; c < w + 2 * kMargin; ++c) {
                int v;
                switch (p) {
                case P_RANDOM: v = rnd_.random() & max; break;
                case P_MAX: v = max; break;
                case P_ZERO: v = 0; break;
                case P_CHECKER: v = ((r + c) & 1) ? max : 0; break;
                case P_BINARY: v = (rnd_.random() & 1) ? max : 0; break;
                default: {
                    const int d = rnd_.random() & 3;
                    v = (rnd_.random() & 1) ? max - d : d;
                    break;
                }
                }
                buf[r * kSrcStride + c] = (uint16_t)v;
            }
        }
    }

    // Random values in the block and its margins; the rest of the buffer keeps
    // older contents.
    void fill_random(uint16_t *buf, int w, int h) {
        for (int r = 0; r < h + 2 * kMargin; ++r) {
            for (int c = 0; c < w + 2 * kMargin; ++c) {
                buf[r * kOutStride + c] = (uint16_t)rnd_.random();
            }
        }
    }

    void call(const CwpCase &t, bool ref, const uint16_t *src, uint16_t *dst,
              ConvolveParams *cp) {
        const uint16_t *s = src + kMargin * kSrcStride + kMargin;
        uint16_t *d = dst + kMargin * kOutStride + kMargin;
        switch (t.kernel) {
        case K_2D:
            (ref ? av2_highbd_cwp_convolve_2d_c : f_.conv_2d)(s,
                                                              kSrcStride,
                                                              d,
                                                              kOutStride,
                                                              t.w,
                                                              t.h,
                                                              t.fx,
                                                              t.fy,
                                                              t.sx,
                                                              t.sy,
                                                              cp,
                                                              t.bd);
            break;
        case K_X:
            (ref ? av2_highbd_cwp_convolve_x_c : f_.conv_x)(
                s, kSrcStride, d, kOutStride, t.w, t.h, t.fx, t.sx, cp, t.bd);
            break;
        case K_Y:
            (ref ? av2_highbd_cwp_convolve_y_c : f_.conv_y)(
                s, kSrcStride, d, kOutStride, t.w, t.h, t.fy, t.sy, cp, t.bd);
            break;
        default:
            (ref ? av2_highbd_cwp_convolve_2d_copy_c : f_.copy)(
                s, kSrcStride, d, kOutStride, t.w, t.h, cp, t.bd);
            break;
        }
    }

    ConvolveParams conv_params(const CwpCase &t, uint16_t *d16,
                               int do_average) {
        // do_average is set afterwards: get_conv_params_no_round() asserts that
        // it implies is_compound, and the kernels do not look at is_compound.
        ConvolveParams cp =
            get_conv_params_no_round(0,
                                     0,
                                     d16 + kMargin * kOutStride + kMargin,
                                     kOutStride,
                                     t.is_compound,
                                     t.bd);
        cp.do_average = do_average;
        if (do_average) {
            cp.fwd_offset = t.fwd;
            cp.bck_offset = (1 << DIST_PRECISION_BITS) - t.fwd;
        }
        return cp;
    }

    void run_case(const CwpCase &t) {
        fill_src(src_, t.bd, t.pattern, t.w, t.h);
        fill_random(d16_ref_, t.w, t.h);
        fill_random(dst_ref_, t.w, t.h);
        if (t.do_average && t.real_ref) {
            // Conv buffer holds a first prediction made from another source.
            fill_src(src2_, t.bd, (Pattern)rand_int(P_COUNT), t.w, t.h);
            ConvolveParams cp0 = conv_params(t, d16_ref_, 0);
            call(t, true, src2_, dst_ref_, &cp0);
        }
        memcpy(d16_tst_, d16_ref_, kOutStride * kOutRows * sizeof(uint16_t));
        memcpy(dst_tst_, dst_ref_, kOutStride * kOutRows * sizeof(uint16_t));

        ConvolveParams cp_ref = conv_params(t, d16_ref_, t.do_average);
        ConvolveParams cp_tst = conv_params(t, d16_tst_, t.do_average);
        call(t, true, src_, dst_ref_, &cp_ref);
        call(t, false, src_, dst_tst_, &cp_tst);

        const size_t bytes = kOutStride * kOutRows * sizeof(uint16_t);
        if (!memcmp(d16_ref_, d16_tst_, bytes) &&
            !memcmp(dst_ref_, dst_tst_, bytes)) {
            return;
        }
        for (int i = 0; i < kOutStride * kOutRows; ++i) {
            if (d16_ref_[i] != d16_tst_[i] || dst_ref_[i] != dst_tst_[i]) {
                const bool d16 = d16_ref_[i] != d16_tst_[i];
                FAIL() << kKernelName[t.kernel] << " mismatch in "
                       << (d16 ? "conv buffer" : "dst") << " at row "
                       << i / kOutStride - kMargin << " col "
                       << i % kOutStride - kMargin << ": ref "
                       << (d16 ? d16_ref_[i] : dst_ref_[i]) << " tst "
                       << (d16 ? d16_tst_[i] : dst_tst_[i]) << " | bd " << t.bd
                       << " " << t.w << "x" << t.h << " filters "
                       << (t.fx ? (int)t.fx->interp_filter : -1) << "/"
                       << (t.fx ? t.fx->taps : 0) << ","
                       << (t.fy ? (int)t.fy->interp_filter : -1) << "/"
                       << (t.fy ? t.fy->taps : 0) << " subpel " << t.sx << ","
                       << t.sy << " avg " << t.do_average << " fwd " << t.fwd
                       << " compound " << t.is_compound << " pattern "
                       << t.pattern << " real_ref " << t.real_ref;
            }
        }
    }

    // Whether the C reference is defined for this case.
    static bool valid(const CwpCase &t) {
        // The x kernel needs round_1 <= FILTER_BITS, i.e. compound rounding.
        if (t.kernel == K_X && !t.is_compound) {
            return false;
        }
        // The C 2-D intermediate buffer holds MAX_SB_SIZE + 7 rows.
        if (t.kernel == K_2D &&
            t.h + t.fy->taps - 1 > MAX_SB_SIZE + MAX_FILTER_TAP - 1) {
            return false;
        }
        return true;
    }

    CwpCase random_case(Kernel k, int bd, int w, int h) {
        static const std::vector<const InterpFilterParams *> filters =
            all_filters();
        CwpCase t;
        t.kernel = k;
        t.bd = bd;
        t.w = w;
        t.h = h;
        t.fx = filters[rand_int((int)filters.size())];
        t.fy = filters[rand_int((int)filters.size())];
        t.sx = rand_int(SUBPEL_SHIFTS);
        t.sy = rand_int(SUBPEL_SHIFTS);
        t.do_average = rand_int(2);
        t.fwd = kFwd[rand_int(kNumFwd)];
        t.is_compound = rand_int(4) != 0;
        t.pattern = (Pattern)rand_int(P_COUNT);
        t.real_ref = rand_int(2);
        return t;
    }

    SVTRandom rnd_;
    CwpFuncs f_;
    uint16_t *src_;
    uint16_t *src2_;
    uint16_t *d16_ref_;
    uint16_t *d16_tst_;
    uint16_t *dst_ref_;
    uint16_t *dst_tst_;
};

// Every kernel table at every phase, small blocks, all output modes.
TEST_P(AvmHighbdCwpConvolveTest, AllFiltersAllPhases) {
    static const int kSizes[][2] = {{4, 4},
                                    {8, 8},
                                    {16, 8},
                                    {4, 16},
                                    {8, 4},
                                    {12, 8},
                                    {16, 16},
                                    {32, 8},
                                    {4, 8}};
    const std::vector<const InterpFilterParams *> filters = all_filters();
    int n = 0;
    for (int bd : kBd) {
        for (int k = K_2D; k <= K_Y; ++k) {
            for (const InterpFilterParams *fx : filters) {
                for (const InterpFilterParams *fy : filters) {
                    // Only the 2-D kernel uses both.
                    if ((k == K_X && fy != filters[0]) ||
                        (k == K_Y && fx != filters[0])) {
                        continue;
                    }
                    for (int sx = 0; sx < SUBPEL_SHIFTS; ++sx) {
                        for (int sy = 0; sy < SUBPEL_SHIFTS; ++sy) {
                            if ((k == K_Y && sx) || (k == K_X && sy)) {
                                continue;
                            }
                            const int *sz = kSizes[n % (sizeof(kSizes) /
                                                        sizeof(kSizes[0]))];
                            CwpCase t =
                                random_case((Kernel)k, bd, sz[0], sz[1]);
                            t.fx = fx;
                            t.fy = fy;
                            t.sx = sx;
                            t.sy = sy;
                            // cycle store, even average and every weight
                            const int m = n % (kNumFwd + 1);
                            t.do_average = m != 0;
                            t.fwd = m ? kFwd[m - 1] : 8;
                            t.is_compound = k == K_X || n % 5 != 0;
                            ++n;
                            if (!valid(t)) {
                                continue;
                            }
                            run_case(t);
                            if (HasFatalFailure() || HasFailure()) {
                                return;
                            }
                        }
                    }
                }
            }
        }
    }
}

// Every block size, every output mode and weight, compound and non-compound
// rounding.
TEST_P(AvmHighbdCwpConvolveTest, AllSizesAllModes) {
    for (int bd : kBd) {
        for (int w : kWidth) {
            for (int h : kHeight) {
                for (int k = 0; k < K_COUNT; ++k) {
                    for (int m = 0; m <= kNumFwd; ++m) {
                        for (int is_compound = 0; is_compound < 2;
                             ++is_compound) {
                            CwpCase t = random_case((Kernel)k, bd, w, h);
                            t.do_average = m != 0;
                            t.fwd = m ? kFwd[m - 1] : 8;
                            t.is_compound = is_compound;
                            if (!valid(t)) {
                                continue;
                            }
                            run_case(t);
                            if (HasFatalFailure() || HasFailure()) {
                                return;
                            }
                        }
                    }
                }
            }
        }
    }
}

// Saturated and alternating inputs, which reach the ends of the intermediate
// ranges, with every 8-tap kernel and phase.
TEST_P(AvmHighbdCwpConvolveTest, ExtremeValues) {
    const std::vector<const InterpFilterParams *> filters = all_filters();
    static const int kSizes[][2] = {{16, 16}, {4, 4}, {8, 32}, {12, 4}};
    int n = 0;
    for (int bd : kBd) {
        for (int p = P_MAX; p < P_COUNT; ++p) {
            for (const InterpFilterParams *f : filters) {
                if (f->taps != SUBPEL_TAPS) {
                    continue;
                }
                for (int sx = 0; sx < SUBPEL_SHIFTS; ++sx) {
                    for (int sy = 0; sy < SUBPEL_SHIFTS; ++sy) {
                        for (int k = 0; k < K_COUNT; ++k) {
                            const int *sz = kSizes[n % 4];
                            CwpCase t =
                                random_case((Kernel)k, bd, sz[0], sz[1]);
                            t.fx = t.fy = f;
                            t.sx = sx;
                            t.sy = sy;
                            t.pattern = (Pattern)p;
                            const int m = n % (kNumFwd + 1);
                            t.do_average = m != 0;
                            t.fwd = m ? kFwd[m - 1] : 8;
                            ++n;
                            if (!valid(t)) {
                                continue;
                            }
                            run_case(t);
                            if (HasFatalFailure() || HasFailure()) {
                                return;
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST_P(AvmHighbdCwpConvolveTest, RandomCases) {
    for (int i = 0; i < 20000; ++i) {
        CwpCase t = random_case(
            (Kernel)rand_int(K_COUNT),
            kBd[rand_int(3)],
            kWidth[rand_int((int)(sizeof(kWidth) / sizeof(kWidth[0])))],
            kHeight[rand_int((int)(sizeof(kHeight) / sizeof(kHeight[0])))]);
        if (!valid(t)) {
            continue;
        }
        run_case(t);
        if (HasFatalFailure() || HasFailure()) {
            return;
        }
    }
}

// Speed of each kernel against C on the block sizes the encoder uses most
// (8x8 and 4x4 dominate), regular and sharp kernels, phases 1..15.
TEST_P(AvmHighbdCwpConvolveTest, DISABLED_Speed) {
    static const int kSizes[][2] = {
        {4, 4}, {8, 8}, {16, 16}, {32, 32}, {64, 64}};
    static const char *const kMode[] = {"store", "avg", "wtd_avg"};
    for (int bd : {8, 10}) {
        for (int k = 0; k < K_COUNT; ++k) {
            for (int avg = 0; avg < 3; ++avg) {
                double tot_c = 0, tot_n = 0;
                printf("%-4s bd%-2d %-7s", kKernelName[k], bd, kMode[avg]);
                for (const auto &sz : kSizes) {
                    CwpCase t = random_case((Kernel)k, bd, sz[0], sz[1]);
                    t.is_compound = 1;
                    t.do_average = avg != 0;
                    t.fwd = avg == 2 ? 12 : 8;
                    fill_src(src_, bd, P_RANDOM, sz[0], sz[1]);
                    fill_random(d16_ref_, sz[0], sz[1]);
                    for (int i = 0; i < kOutStride * kOutRows; ++i) {
                        d16_ref_[i] &= 0x7fff;
                    }
                    memcpy(d16_tst_,
                           d16_ref_,
                           kOutStride * kOutRows * sizeof(uint16_t));
                    const int iters = (1 << 21) / (sz[0] * sz[1]);
                    ConvolveParams cp_ref =
                        conv_params(t, d16_ref_, t.do_average);
                    ConvolveParams cp_tst =
                        conv_params(t, d16_tst_, t.do_average);
                    if (!t.do_average) {
                        // keep the conv buffer contents fixed across runs
                        cp_ref.dst = cp_tst.dst =
                            dst_tst_ + kMargin * kOutStride + kMargin;
                    }
                    double us[2];
                    for (int v = 0; v < 2; ++v) {
                        const auto start = std::chrono::steady_clock::now();
                        for (int it = 0; it < iters; ++it) {
                            const int filter =
                                (it & 64) ? MULTITAP_SHARP : EIGHTTAP_REGULAR;
                            t.fx = t.fy =
                                sz[0] <= 4
                                    ? &av2_interp_4tap[filter]
                                    : &av2_interp_filter_params_list[filter];
                            t.sx = 1 + it % 15;
                            t.sy = 1 + (it / 15) % 15;
                            call(t,
                                 v == 0,
                                 src_,
                                 dst_ref_,
                                 v == 0 ? &cp_ref : &cp_tst);
                        }
                        us[v] = std::chrono::duration<double, std::micro>(
                                    std::chrono::steady_clock::now() - start)
                                    .count();
                    }
                    tot_c += us[0];
                    tot_n += us[1];
                    printf("  %dx%d %6.1f/%5.1f=x%-5.2f",
                           sz[0],
                           sz[1],
                           us[0] / iters * 1000,
                           us[1] / iters * 1000,
                           us[0] / us[1]);
                }
                printf("  total x%.2f (ns per call C/test)\n", tot_c / tot_n);
            }
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdCwpConvolveTest);

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmHighbdCwpConvolveTest,
                         ::testing::Values(CwpFuncs{
                             av2_highbd_cwp_convolve_2d_neon,
                             av2_highbd_cwp_convolve_x_neon,
                             av2_highbd_cwp_convolve_y_neon,
                             av2_highbd_cwp_convolve_2d_copy_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
