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
 * @file SvtAv2EncMultiviewApiTest.cc
 *
 * @brief API tests of multi-view coding (num_views > 1), where the views of
 * each time instant are coded as the embedded layers of one stream:
 * - the configurations svt_av2_enc_set_parameter() rejects, the cap on the
 *   hierarchical levels and the configured level
 * - the frame sizes and the level the sequence header signals
 * - the end of stream after a complete temporal unit, and the changes on the
 *   fly that svt_av2_enc_send_picture() rejects
 * - the stream header, which holds the sequence header only
 * - the packets and the recon pictures of a two-view encode, with a quality
 *   request on view 0
 * - a single view ignores the multi-view settings
 * The encodes use small synthetic pictures, and the streams are checked by
 * parsing their OBUs. test/multiview has the tools that check a stream
 * further and compare its decoding with the recon pictures.
 ******************************************************************************/

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "svt_av2_enc.h"
#include "gtest/gtest.h"

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 64;
// An encode that does not end in this time is reported as hung
constexpr int kTimeoutSec = 60;

// obu_type of the OBU header
constexpr uint8_t kObuSequenceHeader = 1;
constexpr uint8_t kObuTemporalDelimiter = 2;
constexpr uint8_t kObuClosedLoopKey = 4;
constexpr uint8_t kObuRegularTileGroup = 7;
constexpr uint8_t kObuRegularTip = 14;
constexpr uint8_t kObuLayerConfigurationRecord = 16;

// seq_profile_idc: the profile allows the number of embedded layers
constexpr uint32_t kProfileOneLayer = 0;
constexpr uint32_t kProfileTwoLayers = 1;
// seq_max_level_idx
constexpr uint32_t kLevel2_0 = 0;
constexpr uint32_t kLevel4_0 = 4;
constexpr uint32_t kLevel5_1 = 7;
constexpr uint32_t kLevel6_0 = 10;
constexpr uint32_t kLevel7_0 = 14;

/******************************************************************************
 * Synthetic pictures
 ******************************************************************************/

uint32_t triangle(uint32_t a, uint32_t period) {
    const uint32_t r = a % period;
    return r < period / 2 ? r : period - r;
}

/* 8-bit 4:2:0 pictures of a moving scene seen by several cameras: view v of
 * time instant t shows the scene of time t shifted by 3 * v pixels, so the
 * views predict well from each other */
class MultiviewSource {
  public:
    MultiviewSource(uint32_t width, uint32_t height)
        : width_(width),
          height_(height),
          luma_(width * height),
          cb_(chroma_width() * chroma_height()),
          cr_(chroma_width() * chroma_height()) {
        picture_.luma = luma_.data();
        picture_.cb = cb_.data();
        picture_.cr = cr_.data();
        picture_.y_stride = width_;
        picture_.cb_stride = chroma_width();
        picture_.cr_stride = chroma_width();
    }

    static uint8_t luma(uint32_t t, uint32_t v, uint32_t x, uint32_t y) {
        return static_cast<uint8_t>(16 + 6 * triangle(x + 3 * v + 2 * t, 32) +
                                    4 * triangle(y + t, 48));
    }
    static uint8_t cb(uint32_t t, uint32_t v, uint32_t x, uint32_t y) {
        return static_cast<uint8_t>(112 + triangle(2 * x + 3 * v + t, 64) / 2 +
                                    y % 4);
    }
    static uint8_t cr(uint32_t t, uint32_t v, uint32_t x, uint32_t y) {
        return static_cast<uint8_t>(144 - triangle(2 * y + t, 64) / 2 +
                                    (x + v) % 4);
    }

    uint32_t chroma_width() const {
        return (width_ + 1) / 2;
    }
    uint32_t chroma_height() const {
        return (height_ + 1) / 2;
    }
    uint32_t frame_size() const {
        return width_ * height_ + 2 * chroma_width() * chroma_height();
    }

    // Input buffer holding view v of time instant t, with pts t
    SvtBufferHeaderType input(uint32_t t, uint32_t v) {
        for (uint32_t y = 0; y < height_; ++y)
            for (uint32_t x = 0; x < width_; ++x)
                luma_[y * width_ + x] = luma(t, v, x, y);
        for (uint32_t y = 0; y < chroma_height(); ++y) {
            for (uint32_t x = 0; x < chroma_width(); ++x) {
                cb_[y * chroma_width() + x] = cb(t, v, x, y);
                cr_[y * chroma_width() + x] = cr(t, v, x, y);
            }
        }
        SvtBufferHeaderType header{};
        header.size = sizeof(header);
        header.p_buffer = reinterpret_cast<uint8_t*>(&picture_);
        header.n_filled_len = frame_size();
        header.pts = t;
        header.pic_type = SVT_AV2_INVALID_PICTURE;
        return header;
    }

    // Sums of squared errors of a recon picture of view v of time instant t
    void sse(const Bytes& recon, uint32_t t, uint32_t v, uint64_t* luma_sse,
             uint64_t* cb_sse, uint64_t* cr_sse) const {
        *luma_sse = *cb_sse = *cr_sse = 0;
        size_t i = 0;
        for (uint32_t y = 0; y < height_; ++y) {
            for (uint32_t x = 0; x < width_; ++x, ++i) {
                const int d = recon[i] - luma(t, v, x, y);
                *luma_sse += static_cast<uint64_t>(d * d);
            }
        }
        const size_t chroma =
            static_cast<size_t>(chroma_width()) * chroma_height();
        for (uint32_t y = 0; y < chroma_height(); ++y) {
            for (uint32_t x = 0; x < chroma_width(); ++x, ++i) {
                const int d_cb = recon[i] - cb(t, v, x, y);
                const int d_cr = recon[i + chroma] - cr(t, v, x, y);
                *cb_sse += static_cast<uint64_t>(d_cb * d_cb);
                *cr_sse += static_cast<uint64_t>(d_cr * d_cr);
            }
        }
    }

  private:
    uint32_t width_;
    uint32_t height_;
    Bytes luma_;
    Bytes cb_;
    Bytes cr_;
    SvtIOFormat picture_{};
};

/******************************************************************************
 * OBUs and sequence header
 ******************************************************************************/

/* An OBU of a stream: obu_size (leb128 of the size of the header and the
 * payload), the OBU header with the extension byte of the embedded layers
 * > 0, the payload */
struct Obu {
    uint8_t type;
    uint8_t tlayer;
    bool extension;
    uint8_t mlayer;
    uint8_t xlayer;
    Bytes payload;
};

// Splits a stream into its OBUs. Returns false if it is not a whole number of
// OBUs.
bool split_obus(const Bytes& stream, std::vector<Obu>* obus) {
    size_t pos = 0;
    while (pos < stream.size()) {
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
        Obu obu{};
        const uint8_t header = stream[pos];
        obu.extension = (header >> 7) != 0;
        obu.type = (header >> 2) & 0x1f;
        obu.tlayer = header & 3;
        size_t header_size = 1;
        if (obu.extension) {
            if (size < 2)
                return false;
            obu.mlayer = stream[pos + 1] >> 5;
            obu.xlayer = stream[pos + 1] & 0x1f;
            header_size = 2;
        }
        obu.payload.assign(stream.begin() + pos + header_size,
                           stream.begin() + pos + size);
        obus->push_back(obu);
        pos += size;
    }
    return true;
}

/* Bit reader of an OBU payload, most significant bit first. Reading past the
 * end returns zero bits and sets overrun(). */
class BitReader {
  public:
    explicit BitReader(const Bytes& data) : data_(data) {
    }
    uint32_t bit() {
        if (pos_ >= 8 * data_.size()) {
            overrun_ = true;
            return 0;
        }
        const uint32_t b = (data_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1;
        ++pos_;
        return b;
    }
    uint32_t literal(int bits) {
        uint32_t value = 0;
        for (int i = 0; i < bits; ++i)
            value = (value << 1) | bit();
        return value;
    }
    // Leading zeros, a one, then as many bits
    uint32_t uvlc() {
        int leading_zeros = 0;
        while (!bit()) {
            if (overrun_ || ++leading_zeros == 32) {
                overrun_ = true;
                return 0;
            }
        }
        return (1u << leading_zeros) - 1 + literal(leading_zeros);
    }
    bool overrun() const {
        return overrun_;
    }

  private:
    const Bytes& data_;
    size_t pos_ = 0;
    bool overrun_ = false;
};

/* The fields of a sequence header the tests check, which the configuration
 * sets: the start of the payload, up to the display model, in the order of the
 * sequence header syntax */
struct SequenceHeader {
    uint32_t profile;
    uint32_t level;
    uint32_t tier;
    uint32_t bit_depth_index;
    uint32_t lcr_id;
    uint32_t max_tlayer_id;
    uint32_t max_mlayer_id;
    uint32_t mlayer_count;
    uint32_t width;
    uint32_t height;
    bool display_model;
    uint32_t display_delay_minus_1;

    bool operator==(const SequenceHeader& o) const {
        return profile == o.profile && level == o.level && tier == o.tier &&
               bit_depth_index == o.bit_depth_index && lcr_id == o.lcr_id &&
               max_tlayer_id == o.max_tlayer_id &&
               max_mlayer_id == o.max_mlayer_id &&
               mlayer_count == o.mlayer_count && width == o.width &&
               height == o.height && display_model == o.display_model &&
               display_delay_minus_1 == o.display_delay_minus_1;
    }
};

bool read_sequence_header(const Bytes& payload, SequenceHeader* sh) {
    *sh = SequenceHeader{};
    BitReader br(payload);
    br.uvlc();  // seq_header_id
    sh->profile = br.literal(5);
    const bool single_picture = br.bit() != 0;
    sh->level = br.literal(5);
    if (sh->level >= kLevel4_0 && !single_picture)
        sh->tier = br.bit();
    br.uvlc();  // chroma format
    sh->bit_depth_index = br.uvlc();
    sh->mlayer_count = 1;
    if (!single_picture) {
        sh->lcr_id = br.literal(3);
        br.bit();  // still_picture
        sh->max_tlayer_id = br.literal(2);
        sh->max_mlayer_id = br.literal(3);
        if (sh->max_mlayer_id > 0) {
            int bits = 0;
            while ((1u << bits) < sh->max_mlayer_id + 1)
                ++bits;
            sh->mlayer_count = br.literal(bits) + 1;
        }
        br.bit();  // monotonic_output_order_flag
    }
    const int width_bits = static_cast<int>(br.literal(4)) + 1;
    const int height_bits = static_cast<int>(br.literal(4)) + 1;
    sh->width = br.literal(width_bits) + 1;
    sh->height = br.literal(height_bits) + 1;
    if (br.bit()) {  // conformance window
        for (int i = 0; i < 4; ++i)
            br.uvlc();
    }
    if (!single_picture) {
        sh->display_model = br.bit() != 0;
        if (sh->display_model)
            sh->display_delay_minus_1 = br.literal(4);
    }
    return !br.overrun();
}

// The stream header: one OBU, the sequence header
void get_stream_header(SvtComponentType* handle, Obu* sh_obu) {
    SvtBufferHeaderType* header = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_av2_enc_stream_header(handle, &header));
    ASSERT_NE(nullptr, header);
    const Bytes bytes(header->p_buffer,
                      header->p_buffer + header->n_filled_len);
    EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_stream_header_release(header));
    std::vector<Obu> obus;
    ASSERT_TRUE(split_obus(bytes, &obus));
    ASSERT_EQ(1u, obus.size());
    // Header byte 0x04: no extension, the sequence header type, layer 0
    EXPECT_EQ(0x04, bytes[bytes.size() - obus[0].payload.size() - 1]);
    EXPECT_EQ(kObuSequenceHeader, obus[0].type);
    EXPECT_FALSE(obus[0].extension);
    *sh_obu = obus[0];
}

void stream_header_fields(SvtComponentType* handle, SequenceHeader* sh) {
    Obu sh_obu;
    ASSERT_NO_FATAL_FAILURE(get_stream_header(handle, &sh_obu));
    ASSERT_TRUE(read_sequence_header(sh_obu.payload, sh));
}

/* Checks the temporal units of a stream of num_views views: a temporal
 * delimiter, then, in a key temporal unit (whose first frame is a closed-loop
 * key frame), the layer configuration record and the sequence header, then one
 * frame OBU per view in view order, the views > 0 with the extension byte of
 * their embedded layer. Returns the payloads of the sequence headers of the key
 * temporal units. */
void check_temporal_units(const Bytes& stream, uint8_t num_views,
                          size_t num_tus, std::vector<Bytes>* sh_payloads) {
    std::vector<Obu> obus;
    ASSERT_TRUE(split_obus(stream, &obus));
    ASSERT_FALSE(obus.empty());
    ASSERT_EQ(kObuTemporalDelimiter, obus[0].type);
    std::vector<std::vector<Obu>> tus;
    for (const Obu& obu : obus) {
        if (obu.type == kObuTemporalDelimiter)
            tus.emplace_back();
        tus.back().push_back(obu);
    }
    EXPECT_EQ(num_tus, tus.size());
    for (size_t t = 0; t < tus.size(); ++t) {
        SCOPED_TRACE(::testing::Message() << "temporal unit " << t);
        const std::vector<Obu>& tu = tus[t];
        size_t i = 1;
        bool key = false;
        if (i < tu.size() && tu[i].type == kObuLayerConfigurationRecord) {
            key = true;
            EXPECT_FALSE(tu[i].extension);
            ++i;
            ASSERT_LT(i, tu.size());
            EXPECT_EQ(kObuSequenceHeader, tu[i].type);
            EXPECT_FALSE(tu[i].extension);
            sh_payloads->push_back(tu[i].payload);
            ++i;
        }
        ASSERT_EQ(i + num_views, tu.size());
        for (uint8_t v = 0; v < num_views; ++v, ++i) {
            const Obu& frame = tu[i];
            SCOPED_TRACE(::testing::Message() << "view " << int(v));
            EXPECT_TRUE(frame.type == kObuClosedLoopKey ||
                        frame.type == kObuRegularTileGroup ||
                        frame.type == kObuRegularTip)
                << int(frame.type);
            EXPECT_EQ(v == 0 && key, frame.type == kObuClosedLoopKey);
            EXPECT_EQ(v > 0, frame.extension);
            EXPECT_EQ(v, frame.mlayer);
            EXPECT_EQ(0, frame.xlayer);
            EXPECT_EQ(0, frame.tlayer);
        }
    }
}

/******************************************************************************
 * Encoder
 ******************************************************************************/

/* An encoder handle with a small multi-view configuration: 2 views of 64x64 at
 * 30 fps, random access with CRF, a fast preset and one thread */
class Encoder {
  public:
    explicit Encoder(uint8_t num_views = 2) {
        EXPECT_EQ(SVT_ErrorNone, svt_av2_enc_init_handle(&handle_, &config));
        config.source_width = kWidth;
        config.source_height = kHeight;
        config.frame_rate_numerator = 30;
        config.frame_rate_denominator = 1;
        config.enc_mode = 5;
        config.level_of_parallelism = 1;
        config.num_views = num_views;
    }
    ~Encoder() {
        if (handle_) {
            // Also after svt_av2_enc_set_parameter() alone, as in the other
            // API tests: svt_av2_enc_deinit() frees what it allocated
            svt_av2_enc_deinit(handle_);
            svt_av2_enc_deinit_handle(handle_);
        }
    }
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;

    SvtComponentType* handle() const {
        return handle_;
    }
    SvtErrorType set_parameter() {
        return svt_av2_enc_set_parameter(handle_, &config);
    }
    // svt_av2_enc_set_parameter() and svt_av2_enc_init()
    SvtErrorType open() {
        const SvtErrorType err = set_parameter();
        return err != SVT_ErrorNone ? err : svt_av2_enc_init(handle_);
    }

    SvtAv2EncConfiguration config{};

  private:
    SvtComponentType* handle_ = nullptr;
};

struct Packet {
    Bytes bytes;
    int64_t pts;
    uint32_t flags;
    SvtAv2PictureType pic_type;
    uint64_t luma_sse;
    uint64_t cb_sse;
    uint64_t cr_sse;
    double luma_ssim;
};

struct ReconPicture {
    Bytes samples;
    int64_t pts;
    uint32_t flags;
};

/* Sends pictures and receives the output as the application does: after each
 * time instant up to one recon picture per view, then the packets. It never
 * calls svt_av2_enc_get_packet() with pic_send_done set, so an encode that
 * stops producing output fails the test instead of blocking it. */
class Session {
  public:
    Session(Encoder* encoder, MultiviewSource* source)
        : encoder_(encoder), source_(source) {
    }

    SvtErrorType send_view(uint32_t t, uint32_t v, uint32_t flags = 0,
                           SvtPrivDataNode* node = nullptr) {
        SvtBufferHeaderType input = source_->input(t, v);
        input.flags = flags;
        input.p_app_private = node;
        return svt_av2_enc_send_picture(encoder_->handle(), &input);
    }
    // All the views of time instant t, then the output available
    void send_instant(uint32_t t, SvtPrivDataNode* view0_node = nullptr) {
        for (uint32_t v = 0; v < encoder_->config.num_views; ++v) {
            ASSERT_EQ(SVT_ErrorNone,
                      send_view(t, v, 0, v == 0 ? view0_node : nullptr));
        }
        ASSERT_NO_FATAL_FAILURE(receive());
    }
    SvtErrorType send_eos() {
        SvtBufferHeaderType eos{};
        eos.size = sizeof(eos);
        eos.flags = SVT_BUFFERFLAG_EOS;
        eos.pic_type = SVT_AV2_INVALID_PICTURE;
        return svt_av2_enc_send_picture(encoder_->handle(), &eos);
    }
    // Receives the output up to the end of stream
    void finish() {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(kTimeoutSec);
        while (!done()) {
            const size_t received = packets.size() + recon.size();
            ASSERT_NO_FATAL_FAILURE(receive());
            if (packets.size() + recon.size() == received && !done()) {
                ASSERT_LT(std::chrono::steady_clock::now(), deadline)
                    << "the encoder stopped producing output";
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
    }
    Bytes stream() const {
        Bytes bytes;
        for (const Packet& packet : packets)
            bytes.insert(bytes.end(), packet.bytes.begin(), packet.bytes.end());
        return bytes;
    }

    std::vector<Packet> packets;  // without the end-of-stream packet
    bool packet_eos = false;
    std::vector<ReconPicture> recon;
    bool recon_eos = false;

  private:
    bool done() const {
        return packet_eos && (recon_eos || !encoder_->config.recon_enabled);
    }
    void receive() {
        SvtComponentType* const handle = encoder_->handle();
        if (encoder_->config.recon_enabled) {
            for (uint32_t v = 0; v < encoder_->config.num_views && !recon_eos;
                 ++v) {
                ReconPicture picture;
                picture.samples.resize(source_->frame_size());
                SvtBufferHeaderType buffer{};
                buffer.size = sizeof(buffer);
                buffer.p_buffer = picture.samples.data();
                buffer.n_alloc_len = source_->frame_size();
                const SvtErrorType err = svt_av2_get_recon(handle, &buffer);
                if (err == SVT_NoErrorEmptyQueue)
                    break;
                ASSERT_EQ(SVT_ErrorNone, err);
                ASSERT_EQ(source_->frame_size(), buffer.n_filled_len);
                picture.pts = buffer.pts;
                picture.flags = buffer.flags;
                recon_eos = (buffer.flags & SVT_BUFFERFLAG_EOS) != 0;
                recon.push_back(picture);
            }
        }
        while (!packet_eos) {
            SvtBufferHeaderType* buffer = nullptr;
            const SvtErrorType err = svt_av2_enc_get_packet(handle, &buffer, 0);
            if (err == SVT_NoErrorEmptyQueue)
                break;
            ASSERT_EQ(SVT_ErrorNone, err);
            ASSERT_NE(nullptr, buffer);
            if (buffer->flags & SVT_BUFFERFLAG_EOS) {
                packet_eos = true;
            } else {
                Packet packet;
                packet.bytes.assign(buffer->p_buffer,
                                    buffer->p_buffer + buffer->n_filled_len);
                packet.pts = buffer->pts;
                packet.flags = buffer->flags;
                packet.pic_type = buffer->pic_type;
                packet.luma_sse = buffer->luma_sse;
                packet.cb_sse = buffer->cb_sse;
                packet.cr_sse = buffer->cr_sse;
                packet.luma_ssim = buffer->luma_ssim;
                packets.push_back(packet);
            }
            svt_av2_enc_release_out_buffer(&buffer);
        }
    }

    Encoder* encoder_;
    MultiviewSource* source_;
};

/******************************************************************************
 * Supported configurations
 ******************************************************************************/

typedef void (*Setting)(SvtAv2EncConfiguration*);

struct RejectedCase {
    const char* name;
    Setting setting;
    // The configuration is valid with a single view. False also for the
    // features that SVT-AV2 rejects for any stream (rtc, switch frames,
    // overlays, resize, AQ mode 1, ROI maps, film grain, lossless)
    bool single_view;
};

/* Multi-view coding supports 2 to 4 views in random access with CQP or CRF,
 * from 8- or 10-bit 4:2:0 input. svt_av2_enc_set_parameter() rejects every
 * other mode or feature on its own; each such configuration is valid with a
 * single view, except the input formats no configuration supports. (Switch
 * frame positions need the switch frame modes 3 and 4, which are rejected on
 * their own.) */
TEST(MultiviewApiTest, RejectedConfigurations) {
    static AomFilmGrain film_grain_table;
    const RejectedCase cases[] = {
        {"all-intra prediction structure",
         [](SvtAv2EncConfiguration* c) { c->pred_structure = ALL_INTRA; },
         true},
        {"key frame interval 1",
         [](SvtAv2EncConfiguration* c) { c->intra_period_length = 0; },
         true},
        {"avif", [](SvtAv2EncConfiguration* c) { c->avif = true; }, true},
        {"low delay",
         [](SvtAv2EncConfiguration* c) { c->pred_structure = LOW_DELAY; },
         true},
        {"VBR",
         [](SvtAv2EncConfiguration* c) {
             c->rate_control_mode = SVT_AV2_RC_MODE_VBR;
             c->target_bit_rate = 500000;
         },
         true},
        {"CBR",
         [](SvtAv2EncConfiguration* c) {
             c->pred_structure = LOW_DELAY;
             c->rate_control_mode = SVT_AV2_RC_MODE_CBR;
             c->target_bit_rate = 500000;
         },
         true},
        {"capped CRF",
         [](SvtAv2EncConfiguration* c) { c->max_bit_rate = 500000; },
         true},
        {"first pass of a 2-pass encode",
         [](SvtAv2EncConfiguration* c) { c->pass = 1; },
         true},
        {"RTC with a flat prediction structure",
         [](SvtAv2EncConfiguration* c) {
             c->rtc = true;
             c->pred_structure = LOW_DELAY;
             c->hierarchical_levels = 0;
             c->rate_control_mode = SVT_AV2_RC_MODE_CBR;
             c->target_bit_rate = 500000;
         },
         false},
        {"forward key frames",
         [](SvtAv2EncConfiguration* c) {
             c->intra_refresh_type = SVT_AV2_FWDKF_REFRESH;
         },
         true},
        {"switch frames",
         [](SvtAv2EncConfiguration* c) { c->sframe_dist = 16; },
         false},
        {"switch frame mode 3",
         [](SvtAv2EncConfiguration* c) {
             c->sframe_mode = SFRAME_FLEXIBLE_BASE;
         },
         true},
        {"switch frame mode 4",
         [](SvtAv2EncConfiguration* c) {
             c->sframe_mode = SFRAME_DEC_POSI_BASE;
         },
         true},
        {"overlays",
         [](SvtAv2EncConfiguration* c) { c->enable_overlays = true; },
         false},
        {"resize",
         [](SvtAv2EncConfiguration* c) {
             c->resize_mode = RESIZE_FIXED;
             c->resize_denom = 16;
         },
         false},
        {"variance AQ",
         [](SvtAv2EncConfiguration* c) { c->aq_mode = 1; },
         false},
        {"film grain",
         [](SvtAv2EncConfiguration* c) { c->film_grain_denoise_strength = 8; },
         false},
        {"film grain table",
         [](SvtAv2EncConfiguration* c) { c->fgs_table = &film_grain_table; },
         false},
        {"lossless",
         [](SvtAv2EncConfiguration* c) { c->lossless = true; },
         false},
        {"q-index file",
         [](SvtAv2EncConfiguration* c) { c->use_qp_file = true; },
         true},
        {"ROI map",
         [](SvtAv2EncConfiguration* c) { c->enable_roi_map = true; },
         false},
        {"4:2:2",
         [](SvtAv2EncConfiguration* c) {
             c->encoder_color_format = SVT_YUV422;
         },
         false},
        {"4:4:4",
         [](SvtAv2EncConfiguration* c) {
             c->encoder_color_format = SVT_YUV444;
         },
         false},
        {"12-bit",
         [](SvtAv2EncConfiguration* c) { c->encoder_bit_depth = 12; },
         false},
    };
    for (const RejectedCase& c : cases) {
        SCOPED_TRACE(c.name);
        {
            Encoder encoder(2);
            c.setting(&encoder.config);
            EXPECT_EQ(SVT_ErrorBadParameter, encoder.set_parameter());
        }
        if (c.single_view) {
            Encoder encoder(1);
            c.setting(&encoder.config);
            EXPECT_EQ(SVT_ErrorNone, encoder.set_parameter());
        }
    }

    // Random access holds up to 4 views
    for (uint8_t views = 2; views <= SVT_AV2_MAX_NUM_VIEWS; ++views) {
        SCOPED_TRACE(::testing::Message() << int(views) << " views");
        Encoder encoder(views);
        EXPECT_EQ(views <= 4 ? SVT_ErrorNone : SVT_ErrorBadParameter,
                  encoder.set_parameter());
    }

    // 10-bit input and CQP are supported
    {
        Encoder encoder(2);
        encoder.config.encoder_bit_depth = 10;
        EXPECT_EQ(SVT_ErrorNone, encoder.set_parameter());
    }
    {
        Encoder encoder(2);
        encoder.config.aq_mode = 0;
        encoder.config.use_fixed_qindex_offsets = 1;
        EXPECT_EQ(SVT_ErrorNone, encoder.set_parameter());
    }
}

/* The DPB holds the hidden pictures of every view up to a number of
 * hierarchical levels: 5 with 2 views, 3 with 3 views and 2 with 4 views. A
 * configured number above it is rejected, an automatic one is lowered to it,
 * which the display delay of the sequence header shows: views * (hierarchical
 * levels + 1) - 1. */
TEST(MultiviewApiTest, HierarchyCap) {
    const struct {
        uint8_t views;
        uint32_t hierarchical_levels;
        SvtErrorType expected;
    } configured[] = {
        {2, 5, SVT_ErrorNone},
        {3, 3, SVT_ErrorNone},
        {3, 4, SVT_ErrorBadParameter},
        {3, 5, SVT_ErrorBadParameter},
        {4, 2, SVT_ErrorNone},
        {4, 3, SVT_ErrorBadParameter},
    };
    for (const auto& c : configured) {
        SCOPED_TRACE(::testing::Message()
                     << int(c.views) << " views, hierarchical levels "
                     << c.hierarchical_levels);
        Encoder encoder(c.views);
        encoder.config.hierarchical_levels = c.hierarchical_levels;
        EXPECT_EQ(c.expected, encoder.set_parameter());
    }

    // At M8 the automatic hierarchy of 64x64 has 5 levels
    const struct {
        uint8_t views;
        uint32_t display_delay_minus_1;
    } automatic[] = {{2, 2 * 6 - 1}, {3, 3 * 4 - 1}, {4, 4 * 3 - 1}};
    for (const auto& c : automatic) {
        SCOPED_TRACE(::testing::Message() << int(c.views) << " views");
        Encoder encoder(c.views);
        encoder.config.enc_mode = 5;
        ASSERT_EQ(SVT_ErrorNone, encoder.open());
        SequenceHeader sh;
        ASSERT_NO_FATAL_FAILURE(stream_header_fields(encoder.handle(), &sh));
        EXPECT_TRUE(sh.display_model);
        EXPECT_EQ(c.display_delay_minus_1, sh.display_delay_minus_1);
    }
}

/* The encoder selects the lowest level that allows all the views. A configured
 * level below it is rejected, one at or above it is signalled. 3 views of
 * 448x264 at 60 fps need level 4.0: 180 frame headers per second exceed the
 * 150 of the levels up to 3.1. */
TEST(MultiviewApiTest, ConfiguredLevel) {
    const struct {
        uint32_t level;  // major * 10 + minor, 0: automatic
        SvtErrorType expected;
        uint32_t signalled;
    } cases[] = {
        {31, SVT_ErrorBadParameter, 0},
        {0, SVT_ErrorNone, kLevel4_0},
        {40, SVT_ErrorNone, kLevel4_0},
        {51, SVT_ErrorNone, kLevel5_1},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(::testing::Message() << "level " << c.level);
        Encoder encoder(3);
        encoder.config.source_width = 448;
        encoder.config.source_height = 264;
        encoder.config.frame_rate_numerator = 60;
        encoder.config.level = c.level;
        ASSERT_EQ(c.expected, encoder.open());
        if (c.expected != SVT_ErrorNone)
            continue;
        SequenceHeader sh;
        ASSERT_NO_FATAL_FAILURE(stream_header_fields(encoder.handle(), &sh));
        EXPECT_EQ(c.signalled, sh.level);
    }
}

/* Small and large frames of 2 views initialize, and the sequence header
 * signals the level of the summed sample and frame header rates: a frame is
 * one tile, and up to level 6.3 the tile area times the frame header rate is
 * limited, so 2 views of 4K need level 6.0 up to 33 fps and 7.0 above. */
TEST(MultiviewApiTest, FrameSizes) {
    const struct {
        uint32_t width;
        uint32_t height;
        uint32_t fps;
        uint32_t level;
    } cases[] = {
        {64, 64, 30, kLevel2_0},
        {3840, 2160, 30, kLevel6_0},
        {3840, 2160, 60, kLevel7_0},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(::testing::Message() << c.width << "x" << c.height
                                          << " at " << c.fps << " fps");
        Encoder encoder(2);
        encoder.config.source_width = c.width;
        encoder.config.source_height = c.height;
        encoder.config.frame_rate_numerator = c.fps;
        ASSERT_EQ(SVT_ErrorNone, encoder.open());
        SequenceHeader sh;
        ASSERT_NO_FATAL_FAILURE(stream_header_fields(encoder.handle(), &sh));
        EXPECT_EQ(kProfileTwoLayers, sh.profile);
        EXPECT_EQ(c.level, sh.level);
        EXPECT_EQ(0u, sh.tier);
        EXPECT_EQ(c.width, sh.width);
        EXPECT_EQ(c.height, sh.height);
    }
}

/******************************************************************************
 * Input
 ******************************************************************************/

/* The end of stream is accepted only after a complete temporal unit. Sent
 * after view 0 alone, as a buffer of its own or as the flag of a picture, it
 * is refused and not consumed: the encoder still takes the missing view, then
 * the end of stream, and ends a stream of complete temporal units. */
TEST(MultiviewApiTest, EndOfStreamAfterCompleteTemporalUnit) {
    Encoder encoder(2);
    ASSERT_EQ(SVT_ErrorNone, encoder.open());
    MultiviewSource source(kWidth, kHeight);
    Session session(&encoder, &source);
    for (uint32_t t = 0; t < 3; ++t)
        ASSERT_NO_FATAL_FAILURE(session.send_instant(t));
    ASSERT_EQ(SVT_ErrorNone, session.send_view(3, 0));
    EXPECT_EQ(SVT_ErrorBadParameter, session.send_eos());
    EXPECT_EQ(SVT_ErrorBadParameter,
              session.send_view(3, 1, SVT_BUFFERFLAG_EOS));
    ASSERT_EQ(SVT_ErrorNone, session.send_view(3, 1));
    ASSERT_EQ(SVT_ErrorNone, session.send_eos());
    ASSERT_NO_FATAL_FAILURE(session.finish());

    ASSERT_EQ(4u, session.packets.size());
    for (size_t i = 0; i < session.packets.size(); ++i)
        EXPECT_EQ(static_cast<int64_t>(i), session.packets[i].pts);
    std::vector<Bytes> sh_payloads;
    ASSERT_NO_FATAL_FAILURE(
        check_temporal_units(session.stream(), 2, 4, &sh_payloads));
    EXPECT_EQ(1u, sh_payloads.size());
}

/* Resolution, rate, frame rate, reference scaling and ROI map changes on the
 * fly are refused with several views, before the picture is taken */
TEST(MultiviewApiTest, ChangesOnTheFlyRejected) {
    Encoder encoder(2);
    ASSERT_EQ(SVT_ErrorNone, encoder.open());
    MultiviewSource source(kWidth, kHeight);
    Session session(&encoder, &source);

    SvtAv2InputPicDef resolution{kWidth, kHeight, 0, 0};
    SvtAv2RateInfo rate{0, 0};
    SvtAv2FrameRateInfo frame_rate{30, 1};
    SvtRefFrameScale scaling{RESIZE_NONE, 8, 8};
    SvtAv2RoiMapEvt roi_event{};
    SvtAv2RoiMapEvt* roi = &roi_event;
    SvtPrivDataNode nodes[] = {
        {RES_CHANGE_EVENT, &resolution, sizeof(resolution), nullptr},
        {RATE_CHANGE_EVENT, &rate, sizeof(rate), nullptr},
        {FRAME_RATE_CHANGE_EVENT, &frame_rate, sizeof(frame_rate), nullptr},
        {REF_FRAME_SCALING_EVENT, &scaling, sizeof(scaling), nullptr},
        {ROI_MAP_EVENT, &roi, sizeof(roi), nullptr},
    };
    for (SvtPrivDataNode& node : nodes) {
        SCOPED_TRACE(::testing::Message() << "event " << int(node.node_type));
        EXPECT_EQ(SVT_ErrorBadParameter, session.send_view(0, 0, 0, &node));
    }

    ASSERT_NO_FATAL_FAILURE(session.send_instant(0));
    ASSERT_EQ(SVT_ErrorNone, session.send_eos());
    ASSERT_NO_FATAL_FAILURE(session.finish());
    ASSERT_EQ(1u, session.packets.size());
    std::vector<Bytes> sh_payloads;
    ASSERT_NO_FATAL_FAILURE(
        check_temporal_units(session.stream(), 2, 1, &sh_payloads));
}

/******************************************************************************
 * Output
 ******************************************************************************/

/* The stream header is the sequence header alone, one OBU, as the global
 * header of the reference encoder. The layer configuration record is written
 * in-band only, before the sequence header of every key temporal unit. The
 * stream header has the profile, level, layer and frame fields of the in-band
 * sequence header. (It is made before any picture is sent, so the tool flags
 * the encoder sets from the first picture, such as CDEF, loop restoration and
 * the CfL downsampling filter, can differ, as with a single view.) */
TEST(MultiviewApiTest, StreamHeader) {
    Encoder encoder(2);
    encoder.config.hierarchical_levels = 2;
    encoder.config.intra_period_length = 3;
    ASSERT_EQ(SVT_ErrorNone, encoder.open());

    Obu sh_obu;
    ASSERT_NO_FATAL_FAILURE(get_stream_header(encoder.handle(), &sh_obu));
    SequenceHeader sh;
    ASSERT_TRUE(read_sequence_header(sh_obu.payload, &sh));
    EXPECT_EQ(kProfileTwoLayers, sh.profile);
    EXPECT_EQ(kLevel2_0, sh.level);
    EXPECT_EQ(1u, sh.lcr_id);
    EXPECT_EQ(1u, sh.max_mlayer_id);
    EXPECT_EQ(2u, sh.mlayer_count);
    EXPECT_EQ(kWidth, sh.width);
    EXPECT_EQ(kHeight, sh.height);

    MultiviewSource source(kWidth, kHeight);
    Session session(&encoder, &source);
    const uint32_t num_tus = 9;
    for (uint32_t t = 0; t < num_tus; ++t)
        ASSERT_NO_FATAL_FAILURE(session.send_instant(t));
    ASSERT_EQ(SVT_ErrorNone, session.send_eos());
    ASSERT_NO_FATAL_FAILURE(session.finish());

    std::vector<Bytes> sh_payloads;
    ASSERT_NO_FATAL_FAILURE(
        check_temporal_units(session.stream(), 2, num_tus, &sh_payloads));
    // A key frame every 4 time instants, each with the same sequence header
    ASSERT_EQ(3u, sh_payloads.size());
    for (const Bytes& payload : sh_payloads)
        EXPECT_EQ(sh_payloads[0], payload);
    SequenceHeader in_band;
    ASSERT_TRUE(read_sequence_header(sh_payloads[0], &in_band));
    EXPECT_TRUE(sh == in_band);
}

struct PacketsCase {
    uint32_t level_of_parallelism;
};

class MultiviewPacketsApiTest : public ::testing::TestWithParam<PacketsCase> {};

/* A two-view encode with hidden time instants (hierarchical levels 2). The
 * output follows the single-view rules per time instant:
 * - one packet per time instant in display order (zero-size implicit-frame
 *   packets for the hidden ones), whose pts is the time instant; each temporal
 *   unit is a temporal delimiter followed by the frames of the views
 * - one recon picture per view of each time instant, with pts t * 2 + v, in
 *   any order, the end of stream flagged on the last one
 * The quality request of a COMPUTE_QUALITY_EVENT is an attribute of the time
 * instant taken from view 0: every packet of a time instant whose view 0
 * carries it has the summed SSE and the mean SSIM of all the views, and one
 * set on view 1 alone is ignored. */
TEST_P(MultiviewPacketsApiTest, PacketsAndRecon) {
    Encoder encoder(2);
    encoder.config.level_of_parallelism = GetParam().level_of_parallelism;
    encoder.config.hierarchical_levels = 2;
    encoder.config.intra_period_length = -1;
    encoder.config.enable_dg = false;
    encoder.config.qp = 60;
    encoder.config.recon_enabled = true;
    ASSERT_EQ(SVT_ErrorNone, encoder.open());

    MultiviewSource source(kWidth, kHeight);
    Session session(&encoder, &source);
    const uint32_t num_tus = 9;
    SvtAv2ComputeQualityInfo quality{true, true};
    const auto quality_on_view0 = [](uint32_t t) { return t != 3 && t != 6; };
    for (uint32_t t = 0; t < num_tus; ++t) {
        SvtPrivDataNode node{
            COMPUTE_QUALITY_EVENT, &quality, sizeof(quality), nullptr};
        if (t == 6) {
            ASSERT_EQ(SVT_ErrorNone, session.send_view(t, 0));
            ASSERT_EQ(SVT_ErrorNone, session.send_view(t, 1, 0, &node));
        } else {
            ASSERT_NO_FATAL_FAILURE(
                session.send_instant(t, quality_on_view0(t) ? &node : nullptr));
        }
    }
    ASSERT_EQ(SVT_ErrorNone, session.send_eos());
    ASSERT_NO_FATAL_FAILURE(session.finish());

    // Packets
    ASSERT_EQ(num_tus, session.packets.size());
    size_t implicit_frames = 0;
    for (size_t i = 0; i < session.packets.size(); ++i) {
        const Packet& packet = session.packets[i];
        SCOPED_TRACE(::testing::Message() << "packet " << i);
        EXPECT_EQ(static_cast<int64_t>(i), packet.pts);
        const bool implicit =
            (packet.flags & SVT_BUFFERFLAG_IMPLICIT_FRAME) != 0;
        EXPECT_EQ(implicit, packet.bytes.empty());
        implicit_frames += implicit;
    }
    EXPECT_GT(implicit_frames, 0u);
    EXPECT_EQ(SVT_AV2_KEY_PICTURE, session.packets[0].pic_type);
    std::vector<Bytes> sh_payloads;
    ASSERT_NO_FATAL_FAILURE(
        check_temporal_units(session.stream(), 2, num_tus, &sh_payloads));
    EXPECT_EQ(1u, sh_payloads.size());

    // Recon pictures
    ASSERT_EQ(2 * num_tus, session.recon.size());
    std::vector<const ReconPicture*> by_pts(2 * num_tus, nullptr);
    for (size_t i = 0; i < session.recon.size(); ++i) {
        const ReconPicture& picture = session.recon[i];
        SCOPED_TRACE(::testing::Message() << "recon picture " << i);
        EXPECT_EQ(i + 1 == session.recon.size(),
                  (picture.flags & SVT_BUFFERFLAG_EOS) != 0);
        ASSERT_GE(picture.pts, 0);
        ASSERT_LT(picture.pts, static_cast<int64_t>(2 * num_tus));
        const size_t pts = static_cast<size_t>(picture.pts);
        EXPECT_EQ(nullptr, by_pts[pts]) << "pts " << pts;
        by_pts[pts] = &picture;
    }

    // Quality
    for (const Packet& packet : session.packets) {
        const uint32_t t = static_cast<uint32_t>(packet.pts);
        SCOPED_TRACE(::testing::Message() << "time instant " << t);
        if (!quality_on_view0(t)) {
            EXPECT_EQ(0u, packet.luma_sse);
            EXPECT_EQ(0u, packet.cb_sse);
            EXPECT_EQ(0u, packet.cr_sse);
            EXPECT_EQ(0.0, packet.luma_ssim);
            continue;
        }
        uint64_t luma_sse = 0, cb_sse = 0, cr_sse = 0;
        for (uint32_t v = 0; v < 2; ++v) {
            const ReconPicture* picture = by_pts[2 * t + v];
            ASSERT_NE(nullptr, picture);
            uint64_t luma = 0, cb = 0, cr = 0;
            source.sse(picture->samples, t, v, &luma, &cb, &cr);
            EXPECT_GT(luma, 0u) << "view " << v;
            luma_sse += luma;
            cb_sse += cb;
            cr_sse += cr;
        }
        EXPECT_EQ(luma_sse, packet.luma_sse);
        EXPECT_EQ(cb_sse, packet.cb_sse);
        EXPECT_EQ(cr_sse, packet.cr_sse);
        // The mean of the SSIM of the views, each at most 1: above 0.5 only if
        // every view computed it
        EXPECT_GT(packet.luma_ssim, 0.75);
        EXPECT_LE(packet.luma_ssim, 1.0);
    }
}

// A named function, not a lambda: a lambda parameter would shadow the
// parameter of the function INSTANTIATE_TEST_SUITE_P defines (GCC -Wshadow)
static std::string PacketsCaseName(
    const ::testing::TestParamInfo<PacketsCase>& param_info) {
    return "Lp" + std::to_string(param_info.param.level_of_parallelism);
}

INSTANTIATE_TEST_SUITE_P(Multiview, MultiviewPacketsApiTest,
                         ::testing::Values(PacketsCase{1}, PacketsCase{2}),
                         PacketsCaseName);

/* With a single view the multi-view settings change nothing: the view type and
 * id, which a multi-view stream signals in its layer configuration record, and
 * the q-index offset of the views > 0 give the packets, recon pictures and
 * stream header of the defaults, and the stream header is one sequence header
 * OBU. */
TEST(MultiviewApiTest, SingleViewIgnoresMultiviewSettings) {
    struct Result {
        std::vector<Packet> packets;
        std::vector<ReconPicture> recon;
        Bytes stream_header;
    };
    Result results[2];
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(i ? "multi-view settings" : "defaults");
        Encoder encoder(1);
        encoder.config.recon_enabled = true;
        if (i) {
            encoder.config.multiview_view_types[0] = 2;  // left
            encoder.config.multiview_view_ids[0] = 9;
            encoder.config.multiview_dep_qindex_offset = -8;
        }
        ASSERT_EQ(SVT_ErrorNone, encoder.open());
        Obu sh_obu;
        ASSERT_NO_FATAL_FAILURE(get_stream_header(encoder.handle(), &sh_obu));
        SequenceHeader sh;
        ASSERT_TRUE(read_sequence_header(sh_obu.payload, &sh));
        EXPECT_EQ(kProfileOneLayer, sh.profile);
        EXPECT_EQ(0u, sh.lcr_id);
        EXPECT_EQ(0u, sh.max_mlayer_id);
        results[i].stream_header = sh_obu.payload;

        MultiviewSource source(kWidth, kHeight);
        Session session(&encoder, &source);
        for (uint32_t t = 0; t < 5; ++t)
            ASSERT_NO_FATAL_FAILURE(session.send_instant(t));
        ASSERT_EQ(SVT_ErrorNone, session.send_eos());
        ASSERT_NO_FATAL_FAILURE(session.finish());
        ASSERT_EQ(5u, session.packets.size());
        ASSERT_EQ(5u, session.recon.size());
        results[i].packets = session.packets;
        results[i].recon = session.recon;
    }
    EXPECT_EQ(results[0].stream_header, results[1].stream_header);
    for (size_t i = 0; i < results[0].packets.size(); ++i) {
        SCOPED_TRACE(::testing::Message() << "packet " << i);
        EXPECT_EQ(results[0].packets[i].bytes, results[1].packets[i].bytes);
        EXPECT_EQ(results[0].packets[i].pts, results[1].packets[i].pts);
        EXPECT_EQ(results[0].packets[i].flags, results[1].packets[i].flags);
    }
    for (size_t i = 0; i < results[0].recon.size(); ++i) {
        SCOPED_TRACE(::testing::Message() << "recon picture " << i);
        EXPECT_EQ(results[0].recon[i].pts, results[1].recon[i].pts);
        EXPECT_EQ(results[0].recon[i].samples, results[1].recon[i].samples);
    }
}

}  // namespace
