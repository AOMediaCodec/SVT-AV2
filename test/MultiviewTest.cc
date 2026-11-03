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
 * @file MultiviewTest.cc
 *
 * @brief Unit tests of the high-level syntax of multi-view streams, whose
 * views are the embedded layers of one stream:
 * - OBU header with the extension byte of the embedded layers > 0
 * - local layer configuration record: svt_multiview_fill_lcr(),
 * svt_avm_encode_lcr()
 * - layer fields of the sequence header: svt_multiview_init(),
 * svt_avm_encode_sps()
 * - profile and level: svt_multiview_profile(), svt_multiview_select_level(),
 *   svt_multiview_check_level()
 *
 * The OBUs are parsed back with C++ copies of the readers of the AV2 v1.0.0
 * reference decoder (AVM v1.0.0 av2/common/obu_util.c, av2/decoder/obu.c,
 * obu_lcr.c and decodeframe.c).
 ******************************************************************************/

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "avm_bitstream.h"
#include "bitstream_unit.h"
#include "ec_object.h"
#include "multiview.h"
#include "sequence_control_set.h"

extern "C" void av2_fill_sequence_header_defaults(SequenceHeader* p,
                                                  SequenceControlSet* scs);

namespace {

using Bytes = std::vector<uint8_t>;

Bytes unhex(const char* hex) {
    Bytes bytes;
    for (const char* p = hex; *p;) {
        if (*p == ' ') {
            p++;
            continue;
        }
        bytes.push_back(static_cast<uint8_t>(
            std::strtoul(std::string(p, 2).c_str(), nullptr, 16)));
        p += 2;
    }
    return bytes;
}

/* Bit reader with the semantics of avm_dsp/bitreader_buffer.c (most
 * significant bit first). Reading past the end returns zero bits and sets
 * error(), where the decoder reports a truncated packet. */
class BitReader {
  public:
    explicit BitReader(const Bytes& data) : data_(data) {
    }

    int read_bit() {
        if ((offset_ >> 3) >= data_.size()) {
            error_ = true;
            return 0;
        }
        const int bit = (data_[offset_ >> 3] >> (7 - (offset_ & 7))) & 1;
        offset_++;
        return bit;
    }

    int read_literal(int bits) {
        int value = 0;
        for (int bit = bits - 1; bit >= 0; bit--)
            value |= read_bit() << bit;
        return value;
    }

    uint32_t read_unsigned_literal(int bits) {
        uint32_t value = 0;
        for (int bit = bits - 1; bit >= 0; bit--)
            value |= static_cast<uint32_t>(read_bit()) << bit;
        return value;
    }

    uint32_t read_uvlc() {
        int leading_zeros = 0;
        while (leading_zeros < 32 && !read_bit())
            ++leading_zeros;
        if (leading_zeros == 32) {
            error_ = true;
            return UINT32_MAX;
        }
        const uint32_t base = (1u << leading_zeros) - 1;
        return base + read_unsigned_literal(leading_zeros);
    }

    uint32_t read_rice_golomb(int k) {
        uint32_t quotient = 0;
        while (quotient < 32 && read_bit() != 0)
            quotient++;
        if (quotient == 32) {
            error_ = true;
            return UINT32_MAX;
        }
        return quotient * (1u << k) + read_unsigned_literal(k);
    }

    // av2_check_trailing_bits()
    bool check_trailing_bits() {
        const int bits_before_alignment = 8 - static_cast<int>(offset_ % 8);
        const int trailing = read_literal(bits_before_alignment);
        return trailing == (1 << (bits_before_alignment - 1));
    }

    size_t bit_offset() const {
        return offset_;
    }

    bool error() const {
        return error_;
    }

  private:
    const Bytes& data_;
    size_t offset_ = 0;
    bool error_ = false;
};

/* An OBU: obu_size (leb128 of the header and payload size), the OBU header
 * and the payload, as avm_read_obu_header_and_size() reads it. */
struct Obu {
    int extension_flag = 0;
    int type = 0;
    int tlayer = 0;
    int mlayer = 0;
    int xlayer = 0;
    size_t header_size = 0;
    Bytes payload;
};

// read_obu_header() of AVM v1.0.0 av2/common/obu_util.c
size_t read_obu_header(const uint8_t* data, size_t size, Obu* obu) {
    if (size < 1)
        return 0;
    obu->extension_flag = data[0] >> 7;
    obu->type = (data[0] >> 2) & 31;
    obu->tlayer = data[0] & 3;
    if (!obu->extension_flag) {
        obu->mlayer = 0;
        obu->xlayer = (obu->type == OBU_MULTI_STREAM_DECODER_OPERATION ||
                       obu->type == OBU_TEMPORAL_DELIMITER)
                          ? GLOBAL_XLAYER_ID
                          : 0;
        return 1;
    }
    if (size < 2)
        return 0;
    obu->mlayer = data[1] >> XLAYER_BITS;
    obu->xlayer = data[1] & ((1 << XLAYER_BITS) - 1);
    return 2;
}

// Parses the single OBU that data holds
bool parse_obu(const Bytes& data, Obu* obu) {
    uint64_t obu_size = 0;
    size_t length_field_size = 0;
    for (; length_field_size < 8 && length_field_size < data.size();) {
        const uint8_t byte = data[length_field_size];
        obu_size |= static_cast<uint64_t>(byte & 0x7f)
                    << (7 * length_field_size);
        length_field_size++;
        if (!(byte & 0x80))
            break;
    }
    if (length_field_size + obu_size != data.size())
        return false;
    obu->header_size = read_obu_header(
        data.data() + length_field_size, data.size() - length_field_size, obu);
    if (!obu->header_size || obu->header_size > obu_size)
        return false;
    obu->payload.assign(data.begin() + length_field_size + obu->header_size,
                        data.end());
    return true;
}

/* C++ copy of the local LCR reader of AVM v1.0.0 av2/decoder/obu_lcr.c:
 * av2_read_layer_configuration_record_obu() for a local LCR and the functions
 * it calls. The decoder state is replaced by the parsed record, and the
 * decoder errors by a list of messages. */
class LcrReader {
  public:
    explicit LcrReader(BitReader* rb) : rb_(rb) {
    }

    std::vector<std::string> errors;

    void validate_lcr_auxiliary_type(int lcr_aux_type, int layer_id) {
        if ((lcr_aux_type >= LCR_AUX_TYPE_RESERVED_START &&
             lcr_aux_type <= LCR_AUX_TYPE_RESERVED_END) ||
            (lcr_aux_type >= LCR_AUX_TYPE_RESERVED2_START &&
             lcr_aux_type <= LCR_AUX_TYPE_RESERVED2_END)) {
            errors.push_back("Reserved lcr_auxiliary_type for embedded layer " +
                             std::to_string(layer_id));
        }
    }

    void read_lcr_seq_profile_tier_level_info(LcrSeqProfileTierLevelInfo* ptl) {
        ptl->lcr_seq_profile_idc = rb_->read_literal(PROFILE_BITS);
        ptl->lcr_max_level_idx = rb_->read_literal(LEVEL_BITS);
        ptl->lcr_tier_flag = rb_->read_bit();
        ptl->lcr_max_mlayer_count = rb_->read_literal(3);
        ptl->lcr_reserved_2bits = rb_->read_literal(2);
    }

    void read_lcr_xlayer_color_info(LCRXLayerInfo* xlayer_info) {
        XLayerColorInfo* xlayer = &xlayer_info->xlayer_col_params;
        xlayer->layer_color_description_idc =
            static_cast<int>(rb_->read_rice_golomb(2));
        // AVM_COLOR_DESC_IDC_EXPLICIT
        if (xlayer->layer_color_description_idc == 0) {
            xlayer->layer_color_primaries = rb_->read_literal(8);
            xlayer->layer_transfer_characteristics = rb_->read_literal(8);
            xlayer->layer_matrix_coefficients = rb_->read_literal(8);
        }
        xlayer->layer_full_range_flag = rb_->read_bit();
    }

    void read_lcr_embedded_layer_info(LCRXLayerInfo* xlayer_info,
                                      int atlas_id_present) {
        EmbeddedLayerInfo* mlayer_params = &xlayer_info->mlayer_params;
        mlayer_params->MLayerCount = 0;
        mlayer_params->lcr_mlayer_map = rb_->read_literal(MAX_NUM_MLAYERS);
        for (int i = 0; i < MAX_NUM_MLAYERS; i++) {
            if ((mlayer_params->lcr_mlayer_map & (1 << i))) {
                mlayer_params->LcrMlayerID[mlayer_params->MLayerCount] = i;
                mlayer_params->lcr_tlayer_map[i] =
                    rb_->read_literal(MAX_NUM_TLAYERS);

                mlayer_params->TLayerCount[i] = 0;
                for (int k = 0; k < MAX_NUM_TLAYERS; k++) {
                    if ((mlayer_params->lcr_tlayer_map[i] & (1 << k))) {
                        mlayer_params
                            ->LcrTlayerID[mlayer_params->TLayerCount[i]] = k;
                        mlayer_params->TLayerCount[i]++;
                    }
                }
                if (atlas_id_present) {
                    mlayer_params->lcr_layer_atlas_segment_id[i] =
                        rb_->read_literal(8);
                    mlayer_params->lcr_priority_order[i] = rb_->read_literal(8);
                    mlayer_params->lcr_rendering_method[i] =
                        rb_->read_literal(8);
                }
                mlayer_params->lcr_layer_type[i] = rb_->read_literal(8);

                if (mlayer_params->lcr_layer_type[i] == AUX_LAYER) {
                    mlayer_params->lcr_auxiliary_type[i] = rb_->read_literal(8);
                    validate_lcr_auxiliary_type(
                        mlayer_params->lcr_auxiliary_type[i], i);
                }

                mlayer_params->lcr_view_type[i] = rb_->read_literal(8);

                if (mlayer_params->lcr_view_type[i] == VIEW_EXPLICIT) {
                    mlayer_params->lcr_view_id[i] = rb_->read_literal(8);
                }
                if (i > 0) {
                    mlayer_params->lcr_dependent_layer_map[i] =
                        rb_->read_literal(i);
                }

                mlayer_params->lcr_same_sh_max_resolution_flag[i] =
                    rb_->read_bit();
                if (!mlayer_params->lcr_same_sh_max_resolution_flag[i]) {
                    mlayer_params->lcr_max_expected_width[i] =
                        static_cast<int>(rb_->read_uvlc());
                    mlayer_params->lcr_max_expected_height[i] =
                        static_cast<int>(rb_->read_uvlc());
                }
                // Byte alignment
                const int remaining_bits =
                    static_cast<int>(rb_->bit_offset() % 8);
                if (remaining_bits != 0) {
                    rb_->read_literal(8 - remaining_bits);
                }
                mlayer_params->MLayerCount++;
            }
        }
    }

    void read_lcr_rep_info(LCRXLayerInfo* xlayer_info) {
        RepresentationInfo* rep_params = &xlayer_info->rep_params;
        CroppingWindow* crop_win = &xlayer_info->crop_win;

        rep_params->lcr_max_pic_width = static_cast<int>(rb_->read_uvlc());
        rep_params->lcr_max_pic_height = static_cast<int>(rb_->read_uvlc());
        rep_params->lcr_format_info_present_flag = rb_->read_bit();

        crop_win->crop_window_present_flag = rb_->read_bit();

        if (rep_params->lcr_format_info_present_flag) {
            rep_params->lcr_bit_depth_idc = static_cast<int>(rb_->read_uvlc());
            rep_params->lcr_chroma_format_idc =
                static_cast<int>(rb_->read_uvlc());
        }
        if (crop_win->crop_window_present_flag) {
            crop_win->crop_win_left_offset = static_cast<int>(rb_->read_uvlc());
            crop_win->crop_win_right_offset =
                static_cast<int>(rb_->read_uvlc());
            crop_win->crop_win_top_offset = static_cast<int>(rb_->read_uvlc());
            crop_win->crop_win_bottom_offset =
                static_cast<int>(rb_->read_uvlc());
        }
    }

    void read_lcr_xlayer_info(LCRXLayerInfo* xlayer_info, bool is_global,
                              int atlas_id_present) {
        xlayer_info->lcr_rep_info_present_flag = rb_->read_bit();
        xlayer_info->lcr_xlayer_purpose_present_flag = rb_->read_bit();
        xlayer_info->lcr_xlayer_color_info_present_flag = rb_->read_bit();
        xlayer_info->lcr_embedded_layer_info_present_flag = rb_->read_bit();

        if (xlayer_info->lcr_rep_info_present_flag)
            read_lcr_rep_info(xlayer_info);

        if (xlayer_info->lcr_xlayer_purpose_present_flag)
            xlayer_info->lcr_xlayer_purpose_id = rb_->read_literal(7);

        if (xlayer_info->lcr_xlayer_color_info_present_flag)
            read_lcr_xlayer_color_info(xlayer_info);

        // Byte alignment
        rb_->read_literal(static_cast<int>((8 - rb_->bit_offset() % 8) % 8));

        if (xlayer_info->lcr_embedded_layer_info_present_flag) {
            read_lcr_embedded_layer_info(xlayer_info, atlas_id_present);
        } else {
            if (is_global && atlas_id_present) {
                xlayer_info->lcr_xlayer_atlas_segment_id = rb_->read_literal(8);
                xlayer_info->lcr_xlayer_priority_order = rb_->read_literal(8);
                xlayer_info->lcr_xlayer_rendering_method = rb_->read_literal(8);
            }
        }
    }

    void read_lcr_local_info(LocalLayerConfigurationRecord* llcr) {
        // lcr_global_id == LCR_ID_UNSPECIFIED (0) is valid and means no Global
        // LCR is associated with this Local LCR.
        llcr->lcr_global_id = rb_->read_literal(3);
        llcr->lcr_local_id = rb_->read_literal(3);
        if (llcr->lcr_local_id == LCR_ID_UNSPECIFIED) {
            errors.push_back(
                "Invalid lcr_local_id: LCR_ID_UNSPECIFIED (0) is not a valid "
                "LCR ID.");
        }

        llcr->lcr_profile_tier_level_info_present_flag = rb_->read_bit();
        llcr->lcr_local_atlas_id_present_flag = rb_->read_bit();

        if (llcr->lcr_profile_tier_level_info_present_flag)
            read_lcr_seq_profile_tier_level_info(&llcr->seq_ptl);

        if (llcr->lcr_local_atlas_id_present_flag)
            llcr->lcr_local_atlas_id = rb_->read_literal(3);
        else
            llcr->lcr_reserved_zero_3bits = rb_->read_literal(3);
        llcr->lcr_reserved_zero_5bits = rb_->read_literal(5);

        read_lcr_xlayer_info(
            &llcr->xlayer_info, false, llcr->lcr_local_atlas_id_present_flag);
    }

    // av2_read_layer_configuration_record_obu() for a local LCR. The
    // extension bits are not skipped: the encoder writes none.
    void read_local_lcr_obu(LocalLayerConfigurationRecord* llcr) {
        read_lcr_local_info(llcr);
        const int lcr_extension_present_flag = rb_->read_bit();
        if (lcr_extension_present_flag)
            errors.push_back("lcr_extension_present_flag is 1");
        if (!rb_->check_trailing_bits())
            errors.push_back("Invalid trailing bits");
        if (rb_->error())
            errors.push_back("Truncated packet");
    }

  private:
    BitReader* rb_;
};

/* The fields of a sequence header OBU payload up to the DPB size, read as
 * read_sequence_header_obu() (AVM v1.0.0 av2/decoder/obu.c) and the group
 * readers of av2_read_sequence_header() (decodeframe.c) read them. The
 * sequence-level segmentation info, which the encoder never codes, is not
 * read. */
struct ShFields {
    uint32_t seq_header_id = 0;
    int seq_profile_idc = 0;
    int single_picture_header_flag = 0;
    int seq_max_level_idx = 0;
    int seq_tier = 0;
    uint32_t chroma_format_idc = 0;
    uint32_t bit_depth_idc = 0;
    int seq_lcr_id = 0;
    int still_picture = 0;
    int max_tlayer_id = 0;
    int max_mlayer_id = 0;
    int seq_max_mlayer_cnt = 0;
    int monotonic_output_order_flag = 0;
    int max_frame_width = 0;
    int max_frame_height = 0;
    int seq_max_display_model_info_present_flag = 0;
    int seq_max_initial_display_delay_minus_1 = 0;
    int decoder_model_info_present_flag = 0;
    int mlayer_dependency_present_flag = 0;
    int mlayer_dependency_map[MAX_NUM_MLAYERS][MAX_NUM_MLAYERS] = {};
    int tlayer_dependency_present_flag = 0;
    int seq_seg_info_present_flag = 0;
    int enable_explicit_ref_frame_map = 0;
    int ref_frames = 0;
    std::vector<std::string> errors;
};

int ceil_log2(int n) {
    int r = 0;
    while ((1 << r) < n)
        r++;
    return r;
}

ShFields read_sh_fields(BitReader* rb) {
    ShFields f;
    f.seq_header_id = rb->read_uvlc();
    f.seq_profile_idc = rb->read_literal(PROFILE_BITS);
    f.single_picture_header_flag = rb->read_bit();
    f.seq_max_level_idx = rb->read_literal(LEVEL_BITS);
    if (f.seq_max_level_idx >= SEQ_LEVEL_4_0 && !f.single_picture_header_flag)
        f.seq_tier = rb->read_bit();
    f.chroma_format_idc = rb->read_uvlc();
    f.bit_depth_idc = rb->read_uvlc();
    const bool monochrome = f.chroma_format_idc == 1;  // CHROMA_FORMAT_400
    if (f.single_picture_header_flag) {
        f.still_picture = 1;
        f.seq_max_mlayer_cnt = 1;
        f.monotonic_output_order_flag = 1;
    } else {
        f.seq_lcr_id = rb->read_literal(3);
        f.still_picture = rb->read_bit();
        f.max_tlayer_id = rb->read_literal(TLAYER_BITS);
        f.max_mlayer_id = rb->read_literal(MLAYER_BITS);
        if (f.max_mlayer_id > 0) {
            const int seq_max_mlayer_cnt_minus_1 =
                rb->read_literal(ceil_log2(f.max_mlayer_id + 1));
            if (seq_max_mlayer_cnt_minus_1 > f.max_mlayer_id)
                f.errors.push_back(
                    "seq_max_mlayer_cnt_minus_1 is greater than max_mlayer_id");
            f.seq_max_mlayer_cnt = seq_max_mlayer_cnt_minus_1 + 1;
        } else {
            f.seq_max_mlayer_cnt = 1;
        }
        f.monotonic_output_order_flag = rb->read_bit();
    }

    const int num_bits_width = rb->read_literal(4) + 1;
    const int num_bits_height = rb->read_literal(4) + 1;
    f.max_frame_width = rb->read_literal(num_bits_width) + 1;
    f.max_frame_height = rb->read_literal(num_bits_height) + 1;

    // av2_read_conformance_window()
    if (rb->read_bit()) {
        for (int i = 0; i < 4; i++)
            rb->read_uvlc();
    }

    if (!f.single_picture_header_flag) {
        f.seq_max_display_model_info_present_flag = rb->read_bit();
        if (f.seq_max_display_model_info_present_flag)
            f.seq_max_initial_display_delay_minus_1 = rb->read_literal(4);
        f.decoder_model_info_present_flag = rb->read_bit();
        if (f.decoder_model_info_present_flag) {
            rb->read_unsigned_literal(32);
            if (rb->read_bit()) {
                rb->read_uvlc();
                rb->read_uvlc();
                rb->read_bit();
            }
        }
    }

    // setup_default_embedded_layer_dependency_structure()
    for (int curr = 0; curr <= f.max_mlayer_id; curr++)
        for (int ref = 0; ref <= curr; ref++)
            f.mlayer_dependency_map[curr][ref] = 1;
    if (f.max_mlayer_id > 0) {
        f.mlayer_dependency_present_flag = rb->read_bit();
        // av2_read_mlayer_dependency_info()
        if (f.mlayer_dependency_present_flag) {
            for (int curr = 1; curr <= f.max_mlayer_id; curr++)
                for (int ref = curr; ref >= 0; ref--)
                    f.mlayer_dependency_map[curr][ref] = rb->read_bit();
        }
    }
    if (f.max_tlayer_id > 0) {
        f.tlayer_dependency_present_flag = rb->read_bit();
        if (f.tlayer_dependency_present_flag)
            f.errors.push_back("tlayer dependency info is not read");
        return f;
    }

    // read_sequence_partition_group_tool_flags()
    if (!rb->read_bit())  // setup_seq_sb_size()
        rb->read_bit();
    const int enable_sdp = monochrome ? 0 : rb->read_bit();
    if (enable_sdp && !f.single_picture_header_flag)
        rb->read_bit();  // enable_extended_sdp
    if (rb->read_bit())  // enable_ext_partitions
        rb->read_bit();  // enable_uneven_4way_partitions
    if (rb->read_bit())
        rb->read_bit();  // max_pb_aspect_ratio_log2_m1

    // read_sequence_segment_tool_flags()
    rb->read_bit();  // enable_ext_seg
    f.seq_seg_info_present_flag = rb->read_bit();
    if (f.seq_seg_info_present_flag) {
        f.errors.push_back("sequence segmentation info is not read");
        return f;
    }

    // read_sequence_intra_group_tool_flags()
    rb->read_literal(4);  // intra_dip, intra_edge_filter, mrls, cfl_intra
    if (!monochrome)
        rb->read_literal(2);  // cfl_ds_filter_index
    rb->read_literal(2);      // mhccp, ibp

    // read_sequence_inter_group_tool_flags() up to the DPB size
    if (!f.single_picture_header_flag) {
        int motion_mode_enabled = 0;
        int warp_delta_enabled = 0;
        for (int motion_mode = INTERINTRA; motion_mode < MOTION_MODES;
             motion_mode++) {
            const int enabled = rb->read_bit();
            motion_mode_enabled |= enabled;
            if (motion_mode == WARP_DELTA && enabled)
                warp_delta_enabled = 1;
        }
        if (motion_mode_enabled)
            rb->read_bit();  // seq_frame_motion_modes_present_flag
        if (warp_delta_enabled)
            rb->read_bit();   // enable_six_param_warp_delta
        rb->read_bit();       // enable_masked_compound
        if (rb->read_bit())   // enable_ref_frame_mvs
            rb->read_bit();   // reduced_ref_frame_mvs_mode
        rb->read_literal(4);  // order_hint_bits_minus_1
    }
    rb->read_bit();       // enable_refmvbank
    if (!rb->read_bit())  // drl reorder disabled
        rb->read_bit();   // drl reorder constrained
    if (f.single_picture_header_flag) {
        f.ref_frames = 2;
    } else {
        f.enable_explicit_ref_frame_map = rb->read_bit();
        f.ref_frames = rb->read_bit() ? rb->read_literal(4) + 1 : 8;
    }
    if (rb->error())
        f.errors.push_back("Truncated packet");
    return f;
}

// Output buffer of an OBU writer of avm_bitstream.c
class TestBitstream {
  public:
    TestBitstream() : buffer_(4096, 0) {
        unit_.size = static_cast<uint32_t>(buffer_.size());
        unit_.buffer_begin_av1 = buffer_.data();
        unit_.buffer_av1 = buffer_.data();
        bitstream_.output_bitstream_ptr = &unit_;
    }

    Bitstream* get() {
        return &bitstream_;
    }

    Bytes bytes() const {
        return Bytes(buffer_.begin(),
                     buffer_.begin() + (unit_.buffer_av1 - buffer_.data()));
    }

  private:
    Bytes buffer_;
    OutputBitstreamUnit unit_{};
    Bitstream bitstream_{};
};

/* A sequence control set holding the configuration fields the multi-view
 * state and the sequence header are derived from: random access, M8, 8-bit
 * 4:2:0, every view explicit with id = view index. */
class TestScs {
  public:
    TestScs(uint8_t num_views, uint16_t width, uint16_t height, double fps,
            uint32_t level = 0, uint32_t hierarchical_levels = 2)
        : scs_(static_cast<SequenceControlSet*>(
              std::calloc(1, sizeof(SequenceControlSet)))) {
        SvtAv2EncConfiguration* config = &scs_->static_config;
        config->num_views = num_views;
        for (int v = 0; v < SVT_AV2_MAX_NUM_VIEWS; v++) {
            config->multiview_view_types[v] = VIEW_EXPLICIT;
            config->multiview_view_ids[v] = static_cast<uint8_t>(v);
        }
        config->level = level;
        config->enc_mode = ENC_M8;
        config->encoder_bit_depth = 8;
        config->encoder_color_format = SVT_YUV420;
        config->pred_structure = RANDOM_ACCESS;
        config->hierarchical_levels = hierarchical_levels;
        config->intra_refresh_type = SVT_AV2_KF_REFRESH;
        // as set_param_based_on_input() sets them for 4:2:0
        scs_->subsampling_x = 1;
        scs_->subsampling_y = 1;
        scs_->seq_header.max_frame_width = width;
        scs_->seq_header.max_frame_height = height;
        scs_->frame_rate = fps;
        scs_->super_block_size = 64;
    }

    ~TestScs() {
        std::free(scs_);
    }

    TestScs(const TestScs&) = delete;
    TestScs& operator=(const TestScs&) = delete;

    SequenceControlSet* get() {
        return scs_;
    }

  private:
    SequenceControlSet* scs_;
};

/******************************************************************************
 * OBU header
 ******************************************************************************/

// Golden OBU header bytes: obu_header_extension_flag, obu_type and
// obu_tlayer_id, then obu_mlayer_id << 5 in the extension byte of embedded
// layers > 0
TEST(MultiviewObuHeaderTest, GoldenBytes) {
    const struct {
        ObuType type;
        int mlayer;
        const char* hex;
    } cases[] = {
        {OBU_SEQUENCE_HEADER, 0, "04"},
        {OBU_LAYER_CONFIGURATION_RECORD, 0, "40"},
        {OBU_CLOSED_LOOP_KEY, 0, "10"},
        {OBU_REGULAR_TILE_GROUP, 0, "1C"},
        {OBU_REGULAR_TILE_GROUP, 1, "9C 20"},
        {OBU_REGULAR_TIP, 1, "B8 20"},
        {OBU_REGULAR_TILE_GROUP, 3, "9C 60"},
    };
    for (const auto& c : cases) {
        uint8_t dst[3] = {0xAA, 0xAA, 0xAA};
        const Bytes expected = unhex(c.hex);
        const uint32_t size =
            svt_avm_obu_header_bytes(c.type, 0, c.mlayer, dst);
        ASSERT_EQ(expected.size(), size) << c.hex;
        EXPECT_EQ(expected, Bytes(dst, dst + size)) << c.hex;
        EXPECT_EQ(0xAA, dst[size]) << c.hex;
    }
}

// Embedded layer 0: the single byte of the single-view writer, for every OBU
// type and temporal layer
TEST(MultiviewObuHeaderTest, BaseLayerHasNoExtension) {
    for (int type = OBU_SEQUENCE_HEADER; type < NUM_OBU_TYPES; type++) {
        for (int tlayer = 0; tlayer < MAX_NUM_TLAYERS; tlayer++) {
            uint8_t dst[2] = {0, 0xAA};
            ASSERT_EQ(1u,
                      svt_avm_obu_header_bytes(
                          static_cast<ObuType>(type), tlayer, 0, dst));
            EXPECT_EQ(type << 2 | tlayer, dst[0]);
            EXPECT_EQ(0xAA, dst[1]);
        }
    }
}

// Embedded layers > 0: the extension byte carries the embedded layer and
// extended layer 0, and the reader of the decoder gets them back
TEST(MultiviewObuHeaderTest, ExtensionByteOfEveryLayer) {
    const ObuType types[] = {OBU_CLOSED_LOOP_KEY,
                             OBU_LEADING_TILE_GROUP,
                             OBU_REGULAR_TILE_GROUP,
                             OBU_LEADING_SEF,
                             OBU_REGULAR_SEF,
                             OBU_LEADING_TIP,
                             OBU_REGULAR_TIP};
    for (const ObuType type : types) {
        for (int mlayer = 1; mlayer < MAX_NUM_MLAYERS; mlayer++) {
            uint8_t dst[2] = {0, 0};
            ASSERT_EQ(2u, svt_avm_obu_header_bytes(type, 0, mlayer, dst));
            Obu obu;
            ASSERT_EQ(2u, read_obu_header(dst, 2, &obu));
            EXPECT_EQ(1, obu.extension_flag);
            EXPECT_EQ(type, obu.type);
            EXPECT_EQ(0, obu.tlayer);
            EXPECT_EQ(mlayer, obu.mlayer);
            EXPECT_EQ(0, obu.xlayer);
        }
    }
}

/******************************************************************************
 * Layer configuration record
 ******************************************************************************/

struct LcrCase {
    const char* name;
    std::vector<uint8_t> view_type;
    std::vector<uint8_t> view_id;
    uint8_t profile;
    uint8_t level;
    int purpose;
    const char* hex;  // the complete OBU: obu_size, header, payload
};

// The local LCR written by the encoder: golden bytes, and every coded field
// read back by the reader of the decoder
TEST(MultiviewLcrTest, WriteAndParse) {
    const LcrCase cases[] = {
        // Golden local LCR OBUs (explicit view types, ids 0..N-1)
        {"N2",
         {4, 4},
         {0, 1},
         1,
         2,
         MULTIVIEW_PLAYBACK,
         "11 40 06 08 88 00 50 c0 03 10 00 40 08 10 00 40 1c 40"},
        {"N3",
         {4, 4, 4},
         {0, 1, 2},
         2,
         3,
         MULTIVIEW_PLAYBACK,
         "15 40 06 10 cc 00 50 c0 07 10 00 40 08 10 00 40 1c 10 00 40 2e 40"},
        // 8 views: lcr_max_mlayer_count (3 bits) cannot hold 8, no PTL info
        {"N8",
         {4, 4, 4, 4, 4, 4, 4, 4},
         {0, 1, 2, 3, 4, 5, 6, 7},
         31,
         SEQ_LEVEL_7_0,
         MULTIVIEW_PLAYBACK,
         "2b 40 04 00 50 c0 ff 10 00 40 08 10 00 40 1c 10 00 40 2e 10 00 40 3f "
         "10 00 40 4f 80 10 00 40 5f c0 10 00 40 6f e0 10 00 40 7f f0 40"},
        // A left and a right view are a stereo pair; view ids are only coded
        // for explicit view types
        {"N2_left_right",
         {VIEW_LEFT, VIEW_RIGHT},
         {9, 9},
         1,
         2,
         STEREOSCOPIC_VIEWPORTS,
         "0f 40 06 08 88 00 50 20 03 10 00 28 10 00 3c 40"},
        {"N4_mixed",
         {VIEW_CENTER, VIEW_EXPLICIT, VIEW_UNSPECIFIED, VIEW_EXPLICIT},
         {5, 7, 5, 200},
         31,
         SEQ_LEVEL_4_0,
         MULTIVIEW_PLAYBACK,
         "17 40 06 f9 10 00 50 c0 0f 10 00 18 10 00 40 7c 10 00 0e 10 00 4c 8f "
         "40"},
    };
    for (const LcrCase& c : cases) {
        SCOPED_TRACE(c.name);
        const int num_views = static_cast<int>(c.view_type.size());
        TestScs scs(static_cast<uint8_t>(num_views), 464, 264, 60);
        svt_multiview_fill_lcr(&scs.get()->multiview.lcr,
                               static_cast<uint8_t>(num_views),
                               c.view_type.data(),
                               c.view_id.data(),
                               c.profile,
                               c.level);
        TestBitstream bitstream;
        ASSERT_EQ(SVT_ErrorNone,
                  svt_avm_encode_lcr(bitstream.get(), scs.get()));
        const Bytes obu_bytes = bitstream.bytes();
        EXPECT_EQ(unhex(c.hex), obu_bytes);

        Obu obu;
        ASSERT_TRUE(parse_obu(obu_bytes, &obu));
        EXPECT_EQ(OBU_LAYER_CONFIGURATION_RECORD, obu.type);
        EXPECT_EQ(0, obu.extension_flag);
        EXPECT_EQ(0, obu.tlayer);
        EXPECT_EQ(0, obu.xlayer);

        BitReader rb(obu.payload);
        LcrReader reader(&rb);
        LocalLayerConfigurationRecord llcr{};
        reader.read_local_lcr_obu(&llcr);
        EXPECT_TRUE(reader.errors.empty())
            << (reader.errors.empty() ? "" : reader.errors[0]);
        EXPECT_EQ(obu.payload.size() * 8, rb.bit_offset());

        EXPECT_EQ(LCR_ID_UNSPECIFIED, llcr.lcr_global_id);
        EXPECT_EQ(1, llcr.lcr_local_id);
        EXPECT_EQ(0, llcr.lcr_local_atlas_id_present_flag);
        EXPECT_EQ(0, llcr.lcr_reserved_zero_3bits);
        EXPECT_EQ(0, llcr.lcr_reserved_zero_5bits);
        EXPECT_EQ(num_views <= 7,
                  llcr.lcr_profile_tier_level_info_present_flag);
        if (num_views <= 7) {
            EXPECT_EQ(c.profile, llcr.seq_ptl.lcr_seq_profile_idc);
            EXPECT_EQ(c.level, llcr.seq_ptl.lcr_max_level_idx);
            EXPECT_EQ(0, llcr.seq_ptl.lcr_tier_flag);
            EXPECT_EQ(num_views, llcr.seq_ptl.lcr_max_mlayer_count);
            EXPECT_EQ(0, llcr.seq_ptl.lcr_reserved_2bits);
        }

        const LCRXLayerInfo& xlayer = llcr.xlayer_info;
        EXPECT_EQ(0, xlayer.lcr_rep_info_present_flag);
        EXPECT_EQ(1, xlayer.lcr_xlayer_purpose_present_flag);
        EXPECT_EQ(c.purpose, xlayer.lcr_xlayer_purpose_id);
        EXPECT_EQ(0, xlayer.lcr_xlayer_color_info_present_flag);
        EXPECT_EQ(1, xlayer.lcr_embedded_layer_info_present_flag);

        const EmbeddedLayerInfo& mlayers = xlayer.mlayer_params;
        EXPECT_EQ((1 << num_views) - 1, mlayers.lcr_mlayer_map);
        EXPECT_EQ(num_views, mlayers.MLayerCount);
        for (int v = 0; v < num_views; v++) {
            SCOPED_TRACE(v);
            EXPECT_EQ(v, mlayers.LcrMlayerID[v]);
            EXPECT_EQ(1, mlayers.lcr_tlayer_map[v]);
            EXPECT_EQ(1, mlayers.TLayerCount[v]);
            EXPECT_EQ(TEXTURE_LAYER, mlayers.lcr_layer_type[v]);
            EXPECT_EQ(c.view_type[v], mlayers.lcr_view_type[v]);
            EXPECT_EQ(c.view_type[v] == VIEW_EXPLICIT ? c.view_id[v] : 0,
                      mlayers.lcr_view_id[v]);
            // Every lower view, consistent with the default map of the
            // sequence header
            EXPECT_EQ((1 << v) - 1, mlayers.lcr_dependent_layer_map[v]);
            EXPECT_EQ(1, mlayers.lcr_same_sh_max_resolution_flag[v]);
        }
    }
}

/******************************************************************************
 * Sequence header
 ******************************************************************************/

// The layer fields of the multi-view sequence header, written by the encoder's
// sequence header writer and read back by the reader of the decoder
TEST(MultiviewSequenceHeaderTest, LayerFields) {
    const struct {
        uint8_t num_views;
        uint16_t width;
        uint16_t height;
        uint32_t hierarchical_levels;
        int profile;
        int level;
    } cases[] = {
        {2, 464, 264, 5, MAIN_420_10_IP1, SEQ_LEVEL_3_0},
        {3, 448, 264, 3, MAIN_420_10_IP2, SEQ_LEVEL_4_0},
        {4, 432, 264, 2, CONFIGURABLE, SEQ_LEVEL_4_0},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(static_cast<int>(c.num_views));
        TestScs scs(
            c.num_views, c.width, c.height, 60, 0, c.hierarchical_levels);
        svt_multiview_init(scs.get());
        const MultiviewConfig& multiview = scs.get()->multiview;
        EXPECT_EQ(c.profile, multiview.profile);
        EXPECT_EQ(c.level, multiview.level);
        EXPECT_EQ(REF_FRAMES, multiview.ref_frames);

        TestBitstream bitstream;
        ASSERT_EQ(SVT_ErrorNone,
                  svt_avm_encode_sps(bitstream.get(), scs.get()));
        Obu obu;
        ASSERT_TRUE(parse_obu(bitstream.bytes(), &obu));
        EXPECT_EQ(OBU_SEQUENCE_HEADER, obu.type);
        EXPECT_EQ(0, obu.extension_flag);
        EXPECT_EQ(0, obu.tlayer);

        BitReader rb(obu.payload);
        const ShFields sh = read_sh_fields(&rb);
        EXPECT_TRUE(sh.errors.empty())
            << (sh.errors.empty() ? "" : sh.errors[0]);
        EXPECT_EQ(0u, sh.seq_header_id);
        EXPECT_EQ(c.profile, sh.seq_profile_idc);
        EXPECT_EQ(0, sh.single_picture_header_flag);
        EXPECT_EQ(c.level, sh.seq_max_level_idx);
        EXPECT_EQ(0, sh.seq_tier);
        EXPECT_EQ(0u, sh.chroma_format_idc);  // CHROMA_FORMAT_420
        EXPECT_EQ(1u, sh.bit_depth_idc);      // AVM_BITDEPTH_1: 8 bits
        // The sequence header activates the local LCR
        EXPECT_EQ(multiview.lcr.local_lcr.lcr_local_id, sh.seq_lcr_id);
        EXPECT_EQ(0, sh.still_picture);
        EXPECT_EQ(0, sh.max_tlayer_id);
        EXPECT_EQ(c.num_views - 1, sh.max_mlayer_id);
        EXPECT_EQ(c.num_views, sh.seq_max_mlayer_cnt);
        EXPECT_EQ(0, sh.monotonic_output_order_flag);
        EXPECT_EQ(c.width, sh.max_frame_width);
        EXPECT_EQ(c.height, sh.max_frame_height);
        // Random access: N * (hierarchical_levels + 1) frames before the first
        // displayed one
        EXPECT_EQ(1, sh.seq_max_display_model_info_present_flag);
        EXPECT_EQ(
            static_cast<int>(c.num_views * (c.hierarchical_levels + 1)) - 1,
            sh.seq_max_initial_display_delay_minus_1);
        EXPECT_EQ(0, sh.decoder_model_info_present_flag);
        EXPECT_EQ(0, sh.mlayer_dependency_present_flag);
        EXPECT_EQ(1, sh.enable_explicit_ref_frame_map);
        EXPECT_EQ(REF_FRAMES, sh.ref_frames);
        // annexA.c: the profile allows the embedded layers
        const int max_mlayer_cnt =
            c.profile == CONFIGURABLE ? MAX_NUM_MLAYERS : c.profile + 1;
        EXPECT_LE(sh.seq_max_mlayer_cnt, max_mlayer_cnt);

        // The LCR has the profile and level of the sequence header
        EXPECT_EQ(c.profile,
                  multiview.lcr.local_lcr.seq_ptl.lcr_seq_profile_idc);
        EXPECT_EQ(c.level, multiview.lcr.local_lcr.seq_ptl.lcr_max_level_idx);
        EXPECT_EQ(c.num_views,
                  multiview.lcr.local_lcr.seq_ptl.lcr_max_mlayer_count);

        // The sequence header of the frames: default dependency map (every
        // view depends on itself and the lower views), 16 slots
        SequenceHeader seq;
        av2_fill_sequence_header_defaults(&seq, scs.get());
        EXPECT_EQ(c.num_views, seq.seq_max_mlayer_cnt);
        EXPECT_EQ(0, seq.mlayer_dependency_present_flag);
        for (int curr = 0; curr < MAX_NUM_MLAYERS; curr++) {
            for (int ref = 0; ref < MAX_NUM_MLAYERS; ref++) {
                EXPECT_EQ(curr < c.num_views && ref <= curr ? 1 : 0,
                          seq.mlayer_dependency_map[curr][ref])
                    << curr << " " << ref;
            }
        }
        EXPECT_EQ(REF_FRAMES, seq.ref_frames);
        EXPECT_EQ(4, seq.ref_frames_log2);
        EXPECT_EQ(1, seq.enable_explicit_ref_frame_map);
    }
}

/******************************************************************************
 * Profile and level
 ******************************************************************************/

TEST(MultiviewLevelTest, Profile) {
    EXPECT_EQ(MAIN_420_10_IP1, svt_multiview_profile(2));
    EXPECT_EQ(MAIN_420_10_IP2, svt_multiview_profile(3));
    for (uint8_t n = 4; n <= SVT_AV2_MAX_NUM_VIEWS; n++)
        EXPECT_EQ(CONFIGURABLE, svt_multiview_profile(n))
            << static_cast<int>(n);
}

/* Level selection: worked cases, including the header-rate, DPB-size and tile
 * limits. The expected levels follow from the tables and rules of Annex A of
 * the AV2 v1.0.0 specification, tier 0, every frame one tile of the frame size
 * rounded up to a multiple of 8. */
TEST(MultiviewLevelTest, SelectLevel) {
    const struct {
        uint32_t width;
        uint32_t height;
        double fps;
        uint8_t num_views;
        int level;
    } cases[] = {
        {464, 264, 60, 2, SEQ_LEVEL_3_0},
        // N * fps exceeds the header rate (150) of the levels up to 3.1
        {448, 264, 60, 3, SEQ_LEVEL_4_0},
        {432, 264, 60, 4, SEQ_LEVEL_4_0},
        // N * fps = 150 is the header rate of level 3.0, 152 exceeds it
        {464, 264, 75, 2, SEQ_LEVEL_3_0},
        {464, 264, 76, 2, SEQ_LEVEL_4_0},
        {640, 360, 60, 2, SEQ_LEVEL_3_1},
        // Level 3.0 allows floor(8 * 665856 / (W * H)) slots: 17 at 640x488,
        // 16 at 640x500, one of which a global IntraBC frame takes
        {640, 488, 30, 2, SEQ_LEVEL_3_0},
        {640, 500, 30, 2, SEQ_LEVEL_3_1},
        {1280, 720, 30, 2, SEQ_LEVEL_4_0},
        // Levels 4.x allow 9 slots at 1080p, 8 with the global IntraBC reserve
        {1920, 1080, 60, 2, SEQ_LEVEL_5_0},
        {1920, 1080, 30, 2, SEQ_LEVEL_5_0},
        {1904, 1080, 30, 2, SEQ_LEVEL_5_0},
        {3840, 2160, 30, 2, SEQ_LEVEL_6_0},
        // The tile area times N * fps is at most 547430400 up to level 6.3,
        // twice that at the levels 7.x: 2 views of 4K reach it at 33 fps
        {3840, 2160, 33, 2, SEQ_LEVEL_6_0},
        {3840, 2160, 34, 2, SEQ_LEVEL_7_0},
        {3840, 2160, 60, 2, SEQ_LEVEL_7_0},
        {2560, 1440, 120, 2, SEQ_LEVEL_7_0},
        {3840, 2160, 120, 2, SEQ_LEVEL_8_0},
        // The tile, 3848x2160, exceeds it where 3842x2154 would not
        {3842, 2154, 33, 2, SEQ_LEVEL_7_0},
        // The tile area is at most 4096 * 2304 up to level 6.3, twice that at
        // the levels 7.x: the tile of 4088x2308 is 4088x2312
        {4088, 2308, 24, 2, SEQ_LEVEL_7_0},
        {4096, 4800, 24, 2, SEQ_LEVEL_8_0},
        // The tile width is at most 4096 up to level 7.3, 8192 for 8.x
        {4096, 2160, 24, 2, SEQ_LEVEL_6_0},
        {4098, 2160, 24, 2, SEQ_LEVEL_8_0},
        {7680, 4320, 30, 2, SEQ_LEVEL_8_0},
        {8200, 4320, 24, 2, SEQ_LEVEL_MAX},
        // N * fps = 480 exceeds the header rate (300) of the levels below 7.0
        {464, 264, 60, 8, SEQ_LEVEL_7_0},
        // N * fps = 1920 exceeds the header rate of every level
        {64, 64, 240, 8, SEQ_LEVEL_MAX},
        // Beyond the sample rates of every level
        {16384, 8704, 240, 8, SEQ_LEVEL_MAX},
    };
    for (const auto& c : cases) {
        EXPECT_EQ(c.level,
                  svt_multiview_select_level(
                      c.width, c.height, c.fps, c.num_views, REF_FRAMES))
            << c.width << "x" << c.height << "@" << c.fps
            << " N=" << static_cast<int>(c.num_views);
    }
}

/* A configured level below the selected one is an error, one at or above it is
 * signalled. With a single view the configured level is not used. */
TEST(MultiviewLevelTest, ConfiguredLevel) {
    // 3 views of 448x264 at 60 fps need level 4.0
    const struct {
        uint32_t level;  // major * 10 + minor, 0: auto
        SvtErrorType check;
        int signalled;
    } cases[] = {
        {0, SVT_ErrorNone, SEQ_LEVEL_4_0},
        {31, SVT_ErrorBadParameter, -1},
        {40, SVT_ErrorNone, SEQ_LEVEL_4_0},
        {51, SVT_ErrorNone, SEQ_LEVEL_5_1},
        {93, SVT_ErrorNone, SEQ_LEVEL_MAX},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.level);
        TestScs scs(3, 448, 264, 60, c.level);
        EXPECT_EQ(c.check, svt_multiview_check_level(scs.get()));
        if (c.check != SVT_ErrorNone)
            continue;
        svt_multiview_init(scs.get());
        EXPECT_EQ(c.signalled, scs.get()->multiview.level);
        EXPECT_EQ(c.signalled,
                  scs.get()->multiview.lcr.local_lcr.seq_ptl.lcr_max_level_idx);
    }

    // No defined level allows 8 views at 240 fps: the level is unconstrained
    TestScs unconstrained(8, 64, 64, 240);
    EXPECT_EQ(SVT_ErrorNone, svt_multiview_check_level(unconstrained.get()));
    svt_multiview_init(unconstrained.get());
    EXPECT_EQ(SEQ_LEVEL_MAX, unconstrained.get()->multiview.level);
    EXPECT_EQ(CONFIGURABLE, unconstrained.get()->multiview.profile);

    TestScs single(1, 448, 264, 60, 20);
    svt_multiview_init(single.get());
    const MultiviewConfig& multiview = single.get()->multiview;
    EXPECT_EQ(0, multiview.profile);
    EXPECT_EQ(0, multiview.level);
    EXPECT_EQ(SV1_REF_FRAMES, multiview.ref_frames);
    EXPECT_EQ(0, multiview.lcr.valid);
}

}  // namespace
