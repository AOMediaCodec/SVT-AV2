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

/******************************************************************************
 * @file MultiviewGainTest.cc
 *
 * @brief Guards the compression gain of multi-view coding over simulcast on
 * stereo content: the left and right views of a Big Buck Bunny 3D clip
 * (Blender Foundation, www.bigbuckbunny.org, CC BY 3.0; scene 03_01, frames
 * 60 to 91 of the PNG frames on media.xiph.org/BBB/bbb3d), the test vectors
 * bbb3d_0301_512x288_60_left.y4m and bbb3d_0301_512x288_60_right.y4m.
 * At each q-index of a fixed q-index random access configuration, the two
 * views are coded as one multi-view stream and each on its own (simulcast).
 * The test fails when
 * - the BD-rate of view 0 of the multi-view stream against its single-view
 *   encode leaves its limit (view 0 no longer costs about what it costs on its
 *   own), or
 * - the BD-rate of multi-view coding against simulcast rises above its limit,
 *   on the total bytes at the mean PSNR-Y of the views, or on the bytes of
 *   view 1 at its PSNR-Y.
 * It is skipped when the directory SVT_AV2_TEST_VECTOR_PATH names does not
 * hold the test vectors.
 ******************************************************************************/

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "svt_av2_enc.h"
#include "gtest/gtest.h"

namespace {

using Bytes = std::vector<uint8_t>;

const char* const kViewFiles[2] = {"bbb3d_0301_512x288_60_left.y4m",
                                   "bbb3d_0301_512x288_60_right.y4m"};
// Time instants coded
constexpr uint32_t kFrames = 16;
const char* const kPreset = "5";
const int kQindices[] = {110, 140, 170, 200};
/* Limits of the BD-rates (fractions of the simulcast bytes; negative: fewer
 * bytes). The encoder measures -0.31 total and -0.63 for view 1; the limits
 * leave room for coding tool changes that move both legs, but not for losing
 * inter-view prediction. */
constexpr double kMaxTotalBdRate = -0.12;
constexpr double kMaxView1BdRate = -0.30;
/* Limit of the BD-rate of view 0 against its single-view encode, either way.
 * View 0 is coded with the decisions of a single-view encode, but its frame
 * headers carry a few more bits (the larger DPB), which can change a decision
 * that depends on the size of the frame, and the stream headers of the views
 * count in view 0. */
constexpr double kMaxView0BdRate = 0.03;
// An encode that does not end in this time is reported as hung
constexpr int kTimeoutSec = 120;

/******************************************************************************
 * Test vectors
 ******************************************************************************/

// The first frames of an 8-bit 4:2:0 y4m file, each in I420
struct Clip {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<Bytes> frames;

    uint32_t chroma_width() const {
        return (width + 1) / 2;
    }
    uint32_t chroma_height() const {
        return (height + 1) / 2;
    }
    uint32_t frame_size() const {
        return width * height + 2 * chroma_width() * chroma_height();
    }
};

// A header line of a y4m file, without the newline. Returns false at the end
// of the file.
bool read_line(FILE* file, std::string* line) {
    line->clear();
    int c;
    while ((c = fgetc(file)) != EOF && c != '\n')
        line->push_back(static_cast<char>(c));
    return c != EOF;
}

bool read_y4m(const std::string& path, uint32_t max_frames, Clip* clip) {
#ifdef _WIN32
    FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "rb") != 0)
        return false;
#else
    FILE* file = fopen(path.c_str(), "rb");
    if (!file)
        return false;
#endif
    std::string line;
    bool ok = read_line(file, &line) && line.compare(0, 9, "YUV4MPEG2") == 0;
    for (size_t pos = line.find(' '); ok && pos != std::string::npos;
         pos = line.find(' ', pos + 1)) {
        const std::string token =
            line.substr(pos + 1, line.find(' ', pos + 1) - pos - 1);
        if (token[0] == 'W')
            clip->width = static_cast<uint32_t>(atoi(token.c_str() + 1));
        else if (token[0] == 'H')
            clip->height = static_cast<uint32_t>(atoi(token.c_str() + 1));
        else if (token[0] == 'C')
            ok = token == "C420" || token == "C420jpeg" ||
                 token == "C420mpeg2" || token == "C420paldv";
    }
    ok = ok && clip->width > 0 && clip->height > 0;
    while (ok && clip->frames.size() < max_frames && read_line(file, &line)) {
        Bytes frame(clip->frame_size());
        ok = line.compare(0, 5, "FRAME") == 0 &&
             fread(frame.data(), 1, frame.size(), file) == frame.size();
        if (ok)
            clip->frames.push_back(frame);
    }
    fclose(file);
    return ok && clip->frames.size() == max_frames;
}

/******************************************************************************
 * Streams
 ******************************************************************************/

/* Bytes of the OBUs of embedded layer (view) v of a stream: obu_size, the OBU
 * header with the extension byte of the layers > 0, the payload. The stream
 * headers count in view 0. Returns false if the stream is not a whole number
 * of OBUs. */
bool view_bytes(const Bytes& stream, uint8_t v, size_t* bytes) {
    *bytes = 0;
    size_t pos = 0;
    while (pos < stream.size()) {
        const size_t start = pos;
        uint64_t size = 0;
        for (int i = 0;; ++i) {
            if (i == 8 || pos >= stream.size())
                return false;
            const uint8_t byte = stream[pos++];
            size |= static_cast<uint64_t>(byte & 0x7f) << (7 * i);
            if (!(byte & 0x80))
                break;
        }
        if (size < 1 || size > stream.size() - pos)
            return false;
        const bool extension = (stream[pos] >> 7) != 0;
        if (extension && size < 2)
            return false;
        const uint8_t mlayer = extension ? stream[pos + 1] >> 5 : 0;
        pos += static_cast<size_t>(size);
        *bytes += mlayer == v ? pos - start : 0;
    }
    return true;
}

/******************************************************************************
 * Encodes
 ******************************************************************************/

// The stream of an encode, and the PSNR-Y of each recon picture of each view
struct Result {
    Bytes stream;
    std::vector<std::vector<double>> psnr;  // [view][time instant]

    double mean_psnr(uint32_t v) const {
        double sum = 0;
        for (const double p : psnr[v])
            sum += p;
        return sum / static_cast<double>(psnr[v].size());
    }
};

double psnr_y(const Clip& clip, const Bytes& source, const uint8_t* recon) {
    uint64_t sse = 0;
    for (uint32_t i = 0; i < clip.width * clip.height; ++i) {
        const int d = recon[i] - source[i];
        sse += static_cast<uint64_t>(d * d);
    }
    if (sse == 0)
        return 100.0;
    return 10.0 * std::log10(255.0 * 255.0 * clip.width * clip.height /
                             static_cast<double>(sse));
}

/* Codes the clips, one per view, at q-index qindex: random access, fixed
 * q-index offsets, one thread. Sends each time instant, then receives the
 * available recon pictures and packets, as the application does; it never
 * blocks in svt_av2_enc_get_packet(), so an encode that stops producing output
 * fails the test instead of blocking it. */
void encode(const std::vector<const Clip*>& views, int qindex, Result* result) {
    const Clip& clip = *views[0];
    const uint32_t num_views = static_cast<uint32_t>(views.size());
    SvtComponentType* handle = nullptr;
    SvtAv2EncConfiguration config{};
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init_handle(&handle, &config));
    struct Deinit {
        SvtComponentType* handle;
        ~Deinit() {
            svt_av2_enc_deinit(handle);
            svt_av2_enc_deinit_handle(handle);
        }
    } deinit{handle};
    config.source_width = clip.width;
    config.source_height = clip.height;
    config.frame_rate_numerator = 60;
    config.frame_rate_denominator = 1;
    config.recon_enabled = true;
    const std::string q = std::to_string(qindex);
    const std::string n = std::to_string(num_views);
    const char* const params[][2] = {{"preset", kPreset},
                                     {"lp", "1"},
                                     {"rc", "0"},
                                     {"aq-mode", "0"},
                                     {"use-fixed-qindex-offsets", "1"},
                                     {"q", q.c_str()},
                                     {"num-views", n.c_str()}};
    for (const auto& param : params) {
        ASSERT_EQ(SVT_ErrorNone,
                  svt_av2_enc_parse_parameter(&config, param[0], param[1]))
            << param[0];
    }
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_set_parameter(handle, &config));
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_init(handle));

    const uint32_t frames = static_cast<uint32_t>(clip.frames.size());
    result->psnr.assign(num_views, std::vector<double>(frames, -1.0));
    Bytes recon(clip.frame_size());
    bool packet_eos = false, recon_eos = false;
    const auto receive = [&]() {
        while (!recon_eos) {
            SvtBufferHeaderType buffer{};
            buffer.size = sizeof(buffer);
            buffer.p_buffer = recon.data();
            buffer.n_alloc_len = clip.frame_size();
            const SvtErrorType err = svt_av2_get_recon(handle, &buffer);
            if (err == SVT_NoErrorEmptyQueue)
                break;
            ASSERT_EQ(SVT_ErrorNone, err);
            ASSERT_EQ(clip.frame_size(), buffer.n_filled_len);
            // pts num_views * t + v
            ASSERT_GE(buffer.pts, 0);
            const uint32_t t = static_cast<uint32_t>(buffer.pts) / num_views;
            const uint32_t v = static_cast<uint32_t>(buffer.pts) % num_views;
            ASSERT_LT(t, frames);
            result->psnr[v][t] =
                psnr_y(clip, views[v]->frames[t], recon.data());
            recon_eos = (buffer.flags & SVT_BUFFERFLAG_EOS) != 0;
        }
        while (!packet_eos) {
            SvtBufferHeaderType* buffer = nullptr;
            const SvtErrorType err = svt_av2_enc_get_packet(handle, &buffer, 0);
            if (err == SVT_NoErrorEmptyQueue)
                break;
            ASSERT_EQ(SVT_ErrorNone, err);
            packet_eos = (buffer->flags & SVT_BUFFERFLAG_EOS) != 0;
            result->stream.insert(result->stream.end(),
                                  buffer->p_buffer,
                                  buffer->p_buffer + buffer->n_filled_len);
            svt_av2_enc_release_out_buffer(&buffer);
        }
    };

    for (uint32_t t = 0; t < frames; ++t) {
        for (uint32_t v = 0; v < num_views; ++v) {
            const Bytes& frame = views[v]->frames[t];
            SvtIOFormat picture{};
            picture.luma = const_cast<uint8_t*>(frame.data());
            picture.cb = picture.luma + clip.width * clip.height;
            picture.cr =
                picture.cb + clip.chroma_width() * clip.chroma_height();
            picture.y_stride = clip.width;
            picture.cb_stride = clip.chroma_width();
            picture.cr_stride = clip.chroma_width();
            SvtBufferHeaderType input{};
            input.size = sizeof(input);
            input.p_buffer = reinterpret_cast<uint8_t*>(&picture);
            input.n_filled_len = clip.frame_size();
            input.pts = t;
            input.pic_type = SVT_AV2_INVALID_PICTURE;
            ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_send_picture(handle, &input));
        }
        ASSERT_NO_FATAL_FAILURE(receive());
    }
    SvtBufferHeaderType eos{};
    eos.size = sizeof(eos);
    eos.flags = SVT_BUFFERFLAG_EOS;
    eos.pic_type = SVT_AV2_INVALID_PICTURE;
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_send_picture(handle, &eos));
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(kTimeoutSec);
    while (!packet_eos || !recon_eos) {
        ASSERT_NO_FATAL_FAILURE(receive());
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "the encoder stopped producing output";
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (uint32_t v = 0; v < num_views; ++v) {
        for (uint32_t t = 0; t < frames; ++t)
            ASSERT_GE(result->psnr[v][t], 0.0)
                << "no recon picture of view " << v << ", time instant " << t;
    }
}

/******************************************************************************
 * BD-rate
 ******************************************************************************/

// Least-squares cubic c[0] + c[1] x + c[2] x^2 + c[3] x^3 through the points
void fit_cubic(const std::vector<double>& x, const std::vector<double>& y,
               double c[4]) {
    double a[4][5] = {};
    for (size_t i = 0; i < x.size(); ++i) {
        double p[4] = {1, x[i], x[i] * x[i], x[i] * x[i] * x[i]};
        for (int r = 0; r < 4; ++r) {
            for (int k = 0; k < 4; ++k)
                a[r][k] += p[r] * p[k];
            a[r][4] += p[r] * y[i];
        }
    }
    // Gaussian elimination with partial pivoting
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r) {
            if (std::fabs(a[r][col]) > std::fabs(a[pivot][col]))
                pivot = r;
        }
        for (int k = 0; k < 5; ++k)
            std::swap(a[col][k], a[pivot][k]);
        for (int r = col + 1; r < 4; ++r) {
            const double f = a[r][col] / a[col][col];
            for (int k = col; k < 5; ++k)
                a[r][k] -= f * a[col][k];
        }
    }
    for (int r = 3; r >= 0; --r) {
        double s = a[r][4];
        for (int k = r + 1; k < 4; ++k)
            s -= a[r][k] * c[k];
        c[r] = s / a[r][r];
    }
}

double integral_cubic(const double c[4], double lo, double hi) {
    const auto f = [c](double x) {
        return x * (c[0] + x * (c[1] / 2 + x * (c[2] / 3 + x * c[3] / 4)));
    };
    return f(hi) - f(lo);
}

/* Bjontegaard delta rate of curve b against curve a, as a fraction of the
 * rate of a: the mean difference of the log rates over the PSNR range the
 * curves share, with the log rate of each curve a cubic of its PSNR */
double bd_rate(const std::vector<double>& rate_a,
               const std::vector<double>& psnr_a,
               const std::vector<double>& rate_b,
               const std::vector<double>& psnr_b) {
    std::vector<double> log_a, log_b;
    for (const double r : rate_a)
        log_a.push_back(std::log(r));
    for (const double r : rate_b)
        log_b.push_back(std::log(r));
    double ca[4], cb[4];
    fit_cubic(psnr_a, log_a, ca);
    fit_cubic(psnr_b, log_b, cb);
    const double lo = std::max(*std::min_element(psnr_a.begin(), psnr_a.end()),
                               *std::min_element(psnr_b.begin(), psnr_b.end()));
    const double hi = std::min(*std::max_element(psnr_a.begin(), psnr_a.end()),
                               *std::max_element(psnr_b.begin(), psnr_b.end()));
    EXPECT_GT(hi, lo) << "the curves share no PSNR range";
    if (hi <= lo)
        return 0;
    const double mean_diff =
        (integral_cubic(cb, lo, hi) - integral_cubic(ca, lo, hi)) / (hi - lo);
    return std::exp(mean_diff) - 1;
}

/******************************************************************************
 * Test
 ******************************************************************************/

TEST(MultiviewGainTest, BigBuckBunny3dStereo) {
#ifdef _WIN32
    char* dir = nullptr;
    size_t dir_size = 0;
    const errno_t result =
        _dupenv_s(&dir, &dir_size, "SVT_AV2_TEST_VECTOR_PATH");
    const std::string dir_path = result == 0 && dir ? dir : ".";
    free(dir);
#else
    const char* const dir = std::getenv("SVT_AV2_TEST_VECTOR_PATH");
    const std::string dir_path = dir ? dir : ".";
#endif
    Clip clips[2];
    for (uint32_t v = 0; v < 2; ++v) {
        const std::string path = dir_path + "/" + kViewFiles[v];
        if (!read_y4m(path, kFrames, &clips[v]))
            GTEST_SKIP() << "test vector not available: " << path;
    }
    ASSERT_EQ(clips[0].width, clips[1].width);
    ASSERT_EQ(clips[0].height, clips[1].height);

    // Rates (bytes) and PSNR-Y of simulcast (sc) and multi-view (multiview)
    // coding: in total (mean PSNR of the views) and of view 1
    std::vector<double> sc_rate, sc_psnr, multiview_rate, multiview_psnr;
    std::vector<double> sc0_rate, sc0_psnr, multiview0_rate, multiview0_psnr;
    std::vector<double> sc1_rate, sc1_psnr, multiview1_rate, multiview1_psnr;
    for (const int qindex : kQindices) {
        SCOPED_TRACE(::testing::Message() << "q-index " << qindex);
        Result multiview, sc[2];
        ASSERT_NO_FATAL_FAILURE(
            encode({&clips[0], &clips[1]}, qindex, &multiview));
        for (uint32_t v = 0; v < 2; ++v)
            ASSERT_NO_FATAL_FAILURE(encode({&clips[v]}, qindex, &sc[v]));

        size_t multiview0_bytes = 0;
        size_t multiview1_bytes = 0;
        ASSERT_TRUE(view_bytes(multiview.stream, 0, &multiview0_bytes));
        ASSERT_TRUE(view_bytes(multiview.stream, 1, &multiview1_bytes));
        sc0_rate.push_back(static_cast<double>(sc[0].stream.size()));
        sc0_psnr.push_back(sc[0].mean_psnr(0));
        multiview0_rate.push_back(static_cast<double>(multiview0_bytes));
        multiview0_psnr.push_back(multiview.mean_psnr(0));

        sc_rate.push_back(
            static_cast<double>(sc[0].stream.size() + sc[1].stream.size()));
        sc_psnr.push_back((sc[0].mean_psnr(0) + sc[1].mean_psnr(0)) / 2);
        multiview_rate.push_back(static_cast<double>(multiview.stream.size()));
        multiview_psnr.push_back(
            (multiview.mean_psnr(0) + multiview.mean_psnr(1)) / 2);
        sc1_rate.push_back(static_cast<double>(sc[1].stream.size()));
        sc1_psnr.push_back(sc[1].mean_psnr(0));
        multiview1_rate.push_back(static_cast<double>(multiview1_bytes));
        multiview1_psnr.push_back(multiview.mean_psnr(1));
    }

    const double total =
        bd_rate(sc_rate, sc_psnr, multiview_rate, multiview_psnr);
    const double view0 =
        bd_rate(sc0_rate, sc0_psnr, multiview0_rate, multiview0_psnr);
    const double view1 =
        bd_rate(sc1_rate, sc1_psnr, multiview1_rate, multiview1_psnr);
    printf(
        "multi-view vs simulcast BD-rate: total %.2f%%, view 0 %.2f%%, view 1 "
        "%.2f%%\n",
        100 * total,
        100 * view0,
        100 * view1);
    RecordProperty("bd_rate_total_percent", std::to_string(100 * total));
    RecordProperty("bd_rate_view0_percent", std::to_string(100 * view0));
    RecordProperty("bd_rate_view1_percent", std::to_string(100 * view1));
    EXPECT_LE(total, kMaxTotalBdRate);
    EXPECT_LE(std::fabs(view0), kMaxView0BdRate)
        << "view 0 is not coded about as in a single-view encode";
    EXPECT_LE(view1, kMaxView1BdRate);
}

}  // namespace
