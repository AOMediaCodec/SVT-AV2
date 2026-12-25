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
 * - supported configurations: svt_multiview_check_config()
 * - DPB plan and hierarchy cap: svt_multiview_build_plan(),
 * svt_multiview_cap_hierarchy(), svt_multiview_config_hierarchy_cap(),
 * svt_multiview_check_hierarchy()
 * - decoder-output model, slot allocator, storage and references of the
 *   dependent pictures: svt_multiview_dpb_apply(), svt_multiview_dpb_matches(),
 *   svt_multiview_alloc_slot(), svt_multiview_dep_storage(),
 * svt_multiview_build_dep_refs(), and a replay of multi-view streams against a
 * transcription of the output process of the decoder
 *
 * The OBUs are parsed back with C++ copies of the readers of the AV2 v1.0.0
 * reference decoder (AVM v1.0.0 av2/common/obu_util.c, av2/decoder/obu.c,
 * obu_lcr.c and decodeframe.c).
 ******************************************************************************/

#ifdef _WIN32
// windows.h, which the encoder headers include, defines min and max macros
#define NOMINMAX
#endif
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "avm_bitstream.h"
#include "bitstream_unit.h"
#include "ec_object.h"
#include "multiview.h"
#include "sequence_control_set.h"

extern "C" {
#include "pd_process.h"
}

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
                      c.width, c.height, c.fps, c.num_views, REF_FRAMES, 0))
            << c.width << "x" << c.height << "@" << c.fps
            << " N=" << static_cast<int>(c.num_views);
    }
    // The decoder counts the tile area in whole superblocks: 3840x2400 is
    // 9216000 samples (within level 6.0) but 15 x 10 SB256 = 150 SBs, above
    // the 144 of level 6.0
    EXPECT_EQ(SEQ_LEVEL_6_0,
              svt_multiview_select_level(3840, 2400, 24, 2, REF_FRAMES, 0));
    EXPECT_GT(svt_multiview_select_level(3840, 2400, 24, 2, REF_FRAMES, 256),
              SEQ_LEVEL_6_0);
    EXPECT_EQ(SEQ_LEVEL_6_0,
              svt_multiview_select_level(3840, 2400, 24, 2, REF_FRAMES, 128));
}

/* A single view takes its level from the same selection with N = 1: every
 * Annex A limit, not only the picture size and rate. The 8 reference slots are
 * passed as 8 when intra-only frames can use global IntraBC (whose frame the
 * selection keeps a slot for), 7 otherwise. */
TEST(MultiviewLevelTest, SingleViewLevel) {
    // MaxHSize: 1920 > 1720 (level 3.1), 720 > 640 (level 2.0)
    EXPECT_EQ(SEQ_LEVEL_4_0,
              svt_multiview_select_level(1920, 544, 30, 1, 8, 64));
    EXPECT_EQ(SEQ_LEVEL_2_1,
              svt_multiview_select_level(720, 200, 30, 1, 8, 64));
    // MaxHeaderRate: 200 > 150 (levels 2.x and 3.x)
    EXPECT_EQ(SEQ_LEVEL_4_0,
              svt_multiview_select_level(320, 240, 200, 1, 8, 64));
    // Tile area x header rate above 547430400 (tile area scale 4)
    EXPECT_EQ(SEQ_LEVEL_7_0,
              svt_multiview_select_level(3840, 2160, 120, 1, 8, 128));
    // DPB: 8 slots and the global IntraBC reserve do not fit level 2.0 at
    // 512x288
    EXPECT_EQ(SEQ_LEVEL_2_1,
              svt_multiview_select_level(512, 288, 30, 1, 8, 64));
    EXPECT_EQ(SEQ_LEVEL_2_0,
              svt_multiview_select_level(512, 288, 30, 1, 7, 64));
    EXPECT_EQ(SEQ_LEVEL_4_0,
              svt_multiview_select_level(1920, 1080, 30, 1, 8, 128));
    // Frame width or height below 16: no defined level
    EXPECT_EQ(SEQ_LEVEL_MAX, svt_multiview_select_level(8, 64, 30, 1, 8, 64));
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

    // The check counts the tile area in the superblocks of the SB size, as
    // the selection does: 2 views of 3840x2400 fit level 6.0 with SB128 but
    // not with SB256 (150 SBs, above the 144 of level 6.0)
    TestScs sb128(2, 3840, 2400, 24, 60);
    sb128.get()->super_block_size = 128;
    EXPECT_EQ(SVT_ErrorNone, svt_multiview_check_level(sb128.get()));
    svt_multiview_init(sb128.get());
    EXPECT_EQ(SEQ_LEVEL_6_0, sb128.get()->multiview.level);
    TestScs sb256(2, 3840, 2400, 24, 60);
    sb256.get()->super_block_size = 256;
    EXPECT_EQ(SVT_ErrorBadParameter, svt_multiview_check_level(sb256.get()));

    // No defined level allows 8 views at 240 fps: the level is unconstrained.
    // (Low delay: the DPB plan of random access does not hold 8 views.)
    TestScs unconstrained(8, 64, 64, 240);
    unconstrained.get()->static_config.pred_structure = LOW_DELAY;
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

/******************************************************************************
 * Supported configurations
 ******************************************************************************/

/* Multi-view coding supports 2 to 4 views in random access with CQP or CRF,
 * from 8- or 10-bit 4:2:0 input. Every other mode or feature of the rejection
 * list is an error on its own. */
TEST(MultiviewConfigTest, SupportedScope) {
    for (uint8_t views = 2; views <= SVT_AV2_MAX_NUM_VIEWS; views++) {
        TestScs scs(views, 464, 264, 60);
        EXPECT_EQ(views <= 4 ? SVT_ErrorNone : SVT_ErrorBadParameter,
                  svt_multiview_check_config(scs.get()))
            << static_cast<int>(views);
    }

    typedef void (*Setting)(SequenceControlSet*);
    // 10-bit input, CRF (TestScs codes CQP: aq-mode 0), and the switch frame
    // modes that change nothing without switch frames
    const Setting accepted[] = {
        [](SequenceControlSet* s) { s->static_config.encoder_bit_depth = 10; },
        [](SequenceControlSet* s) { s->static_config.aq_mode = 2; },
        [](SequenceControlSet* s) {
            s->static_config.sframe_mode = SFRAME_STRICT_BASE;
        },
        [](SequenceControlSet* s) {
            s->static_config.sframe_mode = SFRAME_NEAREST_BASE;
        },
    };
    for (size_t i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
        TestScs scs(2, 464, 264, 60);
        accepted[i](scs.get());
        EXPECT_EQ(SVT_ErrorNone, svt_multiview_check_config(scs.get())) << i;
    }

    static uint64_t sframe_positions[1];
    static AomFilmGrain film_grain_table;
    static uint8_t stats[1];
    const Setting rejected[] = {
        [](SequenceControlSet* s) {
            s->allintra = true;
            s->static_config.pred_structure = ALL_INTRA;
        },
        [](SequenceControlSet* s) {
            s->static_config.pred_structure = LOW_DELAY;
        },
        [](SequenceControlSet* s) {
            s->static_config.rate_control_mode = SVT_AV2_RC_MODE_VBR;
        },
        [](SequenceControlSet* s) {
            s->static_config.rate_control_mode = SVT_AV2_RC_MODE_CBR;
        },
        [](SequenceControlSet* s) { s->static_config.max_bit_rate = 1000; },
        [](SequenceControlSet* s) { s->static_config.pass = ENC_SECOND_PASS; },
        [](SequenceControlSet* s) {
            s->static_config.rc_stats_buffer.buf = stats;
        },
        [](SequenceControlSet* s) { s->static_config.rtc = true; },
        [](SequenceControlSet* s) { s->use_flat_ipp = 1; },
        [](SequenceControlSet* s) {
            s->static_config.intra_refresh_type = SVT_AV2_FWDKF_REFRESH;
        },
        [](SequenceControlSet* s) { s->static_config.sframe_dist = 16; },
        [](SequenceControlSet* s) {
            s->static_config.sframe_posi.sframe_posis = sframe_positions;
        },
        // These modes change the mini-GOPs without switch frames too
        [](SequenceControlSet* s) {
            s->static_config.sframe_mode = SFRAME_FLEXIBLE_BASE;
        },
        [](SequenceControlSet* s) {
            s->static_config.sframe_mode = SFRAME_DEC_POSI_BASE;
        },
        [](SequenceControlSet* s) { s->static_config.enable_overlays = true; },
        [](SequenceControlSet* s) {
            s->static_config.resize_mode = RESIZE_FIXED;
        },
        [](SequenceControlSet* s) { s->static_config.aq_mode = 1; },
        [](SequenceControlSet* s) {
            s->static_config.film_grain_denoise_strength = 8;
        },
        [](SequenceControlSet* s) {
            s->static_config.fgs_table = &film_grain_table;
        },
        [](SequenceControlSet* s) { s->static_config.lossless = true; },
        [](SequenceControlSet* s) { s->static_config.use_qp_file = true; },
        [](SequenceControlSet* s) { s->static_config.enable_roi_map = true; },
        [](SequenceControlSet* s) {
            s->static_config.encoder_color_format = SVT_YUV422;
        },
        [](SequenceControlSet* s) {
            s->static_config.encoder_color_format = SVT_YUV444;
        },
        [](SequenceControlSet* s) { s->static_config.encoder_bit_depth = 12; },
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
        TestScs scs(2, 464, 264, 60);
        rejected[i](scs.get());
        EXPECT_EQ(SVT_ErrorBadParameter, svt_multiview_check_config(scs.get()))
            << i;
    }
}

/******************************************************************************
 * DPB plan and hierarchy cap
 ******************************************************************************/

uint16_t pool_mask(const MultiviewConfig& multiview, int view) {
    return static_cast<uint16_t>(((1 << multiview.pool_size[view]) - 1)
                                 << multiview.pool_first[view]);
}

/* The plans of the default random-access configurations: 2 views at M3
 * (referencing scheme 1) and at M8 (referencing scheme 0) below 1080p, 2 views
 * at M8 from 1080p (4 levels), 3 and 4 views at their capped hierarchies */
TEST(MultiviewPlanTest, ResultingPlans) {
    const struct {
        uint8_t num_views;
        uint8_t referencing_scheme;
        uint8_t hierarchical_levels;
        uint16_t base_slot_mask;
        int scratch_slot;
        int pool[3][2];  // first and last slot of the pools of views 1 to 3
    } rows[] = {
        {2, 1, 5, 0xFF, 8, {{9, 15}}},
        {2, 0, 5, 0xFF, 8, {{9, 15}}},
        {2, 0, 4, 0x7F, 7, {{8, 15}}},
        {3, 1, 3, 0x7F, -1, {{7, 11}, {12, 15}}},
        {3, 0, 3, 0x3F, 6, {{7, 11}, {12, 15}}},
        {4, 1, 2, 0x3F, -1, {{6, 9}, {10, 12}, {13, 15}}},
        {4, 0, 2, 0x1F, 5, {{6, 9}, {10, 12}, {13, 15}}},
    };
    for (const auto& r : rows) {
        SCOPED_TRACE(testing::Message()
                     << "N=" << static_cast<int>(r.num_views)
                     << " rs=" << static_cast<int>(r.referencing_scheme)
                     << " hl=" << static_cast<int>(r.hierarchical_levels));
        MultiviewConfig multiview{};
        EXPECT_TRUE(svt_multiview_build_plan(&multiview,
                                             r.num_views,
                                             RANDOM_ACCESS,
                                             r.hierarchical_levels,
                                             r.referencing_scheme));
        EXPECT_EQ(REF_FRAMES, multiview.ref_frames);
        EXPECT_EQ(r.base_slot_mask, multiview.base_slot_mask);
        EXPECT_EQ(r.base_slot_mask, multiview.vis[0]);
        EXPECT_EQ(r.scratch_slot, multiview.scratch_slot);
        int vis = r.base_slot_mask;
        if (r.scratch_slot >= 0)
            vis |= 1 << r.scratch_slot;
        for (int v = 1; v < r.num_views; v++) {
            EXPECT_EQ(r.pool[v - 1][0], multiview.pool_first[v]) << v;
            EXPECT_EQ(r.pool[v - 1][1] - r.pool[v - 1][0] + 1,
                      multiview.pool_size[v])
                << v;
            // The hidden pictures of the hierarchy and an anchor
            EXPECT_GE(multiview.pool_size[v], r.hierarchical_levels + 1) << v;
            vis |= pool_mask(multiview, v);
            EXPECT_EQ(vis, multiview.vis[v]) << v;
        }
        EXPECT_EQ(0xFFFF, vis);
        EXPECT_EQ(r.hierarchical_levels,
                  svt_multiview_cap_hierarchy(r.num_views,
                                              RANDOM_ACCESS,
                                              r.hierarchical_levels,
                                              r.referencing_scheme));
    }
}

/* Every random-access plan of 2 to 4 views. The base slot set is the set of
 * slots av1_generate_rps_info() refreshes: the layer-0 ring {0, 1, 2}, {3, 4}
 * for layer 1, 5, 6 and 7 for layers 2, 3 and 4, the top layer only with
 * referencing scheme 1 (and never with 5 levels). The scratch slot follows it
 * when the top layer is not stored, and the pools split the other slots, the
 * slots left over going to the lowest views. A plan fits when every pool holds
 * hierarchical_levels + 1 pictures. */
TEST(MultiviewPlanTest, RandomAccessGrid) {
    const struct {
        uint8_t num_views;
        uint8_t referencing_scheme;
        uint8_t hierarchical_levels;
        uint16_t base_slot_mask;
        int scratch_slot;
        int pool[3][2];  // first and last slot of the pools of views 1 to 3
        bool fits;
    } rows[] = {
        {2, 0, 1, 0x07, 3, {{4, 15}}, true},
        {2, 0, 2, 0x1F, 5, {{6, 15}}, true},
        {2, 0, 3, 0x3F, 6, {{7, 15}}, true},
        {2, 0, 4, 0x7F, 7, {{8, 15}}, true},
        {2, 0, 5, 0xFF, 8, {{9, 15}}, true},
        {2, 1, 1, 0x1F, -1, {{5, 15}}, true},
        {2, 1, 2, 0x3F, -1, {{6, 15}}, true},
        {2, 1, 3, 0x7F, -1, {{7, 15}}, true},
        {2, 1, 4, 0xFF, -1, {{8, 15}}, true},
        {2, 1, 5, 0xFF, 8, {{9, 15}}, true},
        {3, 0, 1, 0x07, 3, {{4, 9}, {10, 15}}, true},
        {3, 0, 2, 0x1F, 5, {{6, 10}, {11, 15}}, true},
        {3, 0, 3, 0x3F, 6, {{7, 11}, {12, 15}}, true},
        {3, 0, 4, 0x7F, 7, {{8, 11}, {12, 15}}, false},
        {3, 0, 5, 0xFF, 8, {{9, 12}, {13, 15}}, false},
        {3, 1, 1, 0x1F, -1, {{5, 10}, {11, 15}}, true},
        {3, 1, 2, 0x3F, -1, {{6, 10}, {11, 15}}, true},
        {3, 1, 3, 0x7F, -1, {{7, 11}, {12, 15}}, true},
        {3, 1, 4, 0xFF, -1, {{8, 11}, {12, 15}}, false},
        {3, 1, 5, 0xFF, 8, {{9, 12}, {13, 15}}, false},
        {4, 0, 1, 0x07, 3, {{4, 7}, {8, 11}, {12, 15}}, true},
        {4, 0, 2, 0x1F, 5, {{6, 9}, {10, 12}, {13, 15}}, true},
        {4, 0, 3, 0x3F, 6, {{7, 9}, {10, 12}, {13, 15}}, false},
        {4, 0, 4, 0x7F, 7, {{8, 10}, {11, 13}, {14, 15}}, false},
        {4, 0, 5, 0xFF, 8, {{9, 11}, {12, 13}, {14, 15}}, false},
        {4, 1, 1, 0x1F, -1, {{5, 8}, {9, 12}, {13, 15}}, true},
        {4, 1, 2, 0x3F, -1, {{6, 9}, {10, 12}, {13, 15}}, true},
        {4, 1, 3, 0x7F, -1, {{7, 9}, {10, 12}, {13, 15}}, false},
        {4, 1, 4, 0xFF, -1, {{8, 10}, {11, 13}, {14, 15}}, false},
        {4, 1, 5, 0xFF, 8, {{9, 11}, {12, 13}, {14, 15}}, false},
    };
    for (const auto& r : rows) {
        SCOPED_TRACE(testing::Message()
                     << "N=" << static_cast<int>(r.num_views)
                     << " rs=" << static_cast<int>(r.referencing_scheme)
                     << " hl=" << static_cast<int>(r.hierarchical_levels));
        // Every plan field is written
        MultiviewConfig multiview;
        std::memset(&multiview, 0xAA, sizeof(multiview));
        EXPECT_EQ(r.fits,
                  svt_multiview_build_plan(&multiview,
                                           r.num_views,
                                           RANDOM_ACCESS,
                                           r.hierarchical_levels,
                                           r.referencing_scheme));
        EXPECT_EQ(REF_FRAMES, multiview.ref_frames);
        EXPECT_EQ(r.base_slot_mask, multiview.base_slot_mask);
        EXPECT_EQ(r.base_slot_mask, multiview.vis[0]);
        EXPECT_EQ(r.scratch_slot, multiview.scratch_slot);
        for (int v = 1; v < r.num_views; v++) {
            const int first = r.pool[v - 1][0];
            const int last = r.pool[v - 1][1];
            EXPECT_EQ(first, multiview.pool_first[v]) << v;
            EXPECT_EQ(last - first + 1, multiview.pool_size[v]) << v;
            // The pool of the view and every slot below it
            EXPECT_EQ((1 << (last + 1)) - 1, multiview.vis[v]) << v;
        }
        for (int v = r.num_views; v < SVT_AV2_MAX_NUM_VIEWS; v++) {
            EXPECT_EQ(0, multiview.pool_first[v]) << v;
            EXPECT_EQ(0, multiview.pool_size[v]) << v;
            EXPECT_EQ(0, multiview.vis[v]) << v;
        }
    }
}

/* Low delay: view 0 keeps slots 0 to 7 (layer-0 ring, the other layers, the
 * long-term slot 7 and the buffer release masks of ld_reduce_ref_buffs), and a
 * view needs one slot */
TEST(MultiviewPlanTest, LowDelay) {
    for (uint8_t n = 2; n <= SVT_AV2_MAX_NUM_VIEWS; n++) {
        for (uint8_t rs = 0; rs <= 1; rs++) {
            for (uint8_t hl = 0; hl <= 5; hl++) {
                SCOPED_TRACE(testing::Message()
                             << "N=" << static_cast<int>(n)
                             << " rs=" << static_cast<int>(rs)
                             << " hl=" << static_cast<int>(hl));
                MultiviewConfig multiview{};
                EXPECT_TRUE(
                    svt_multiview_build_plan(&multiview, n, LOW_DELAY, hl, rs));
                EXPECT_EQ(0xFF, multiview.base_slot_mask);
                EXPECT_EQ(0xFF, multiview.vis[0]);
                const bool non_ref = hl > 0 && (rs == 0 || hl == 5);
                EXPECT_EQ(non_ref ? 8 : -1, multiview.scratch_slot);
                int next = non_ref ? 9 : 8;
                for (int v = 1; v < n; v++) {
                    EXPECT_EQ(next, multiview.pool_first[v]) << v;
                    EXPECT_GE(multiview.pool_size[v], 1) << v;
                    EXPECT_LE(multiview.pool_size[v], multiview.pool_size[1])
                        << v;
                    next += multiview.pool_size[v];
                    EXPECT_EQ((1 << next) - 1, multiview.vis[v]) << v;
                }
                EXPECT_EQ(REF_FRAMES, next);
                EXPECT_EQ(hl,
                          svt_multiview_cap_hierarchy(n, LOW_DELAY, hl, rs));
            }
        }
    }
}

/* The hierarchy cap of random access: none for 2 views at the default
 * hierarchies, 3 levels for 3 views, 2 levels for 4 views, 1 level for 5 and 6
 * views. The caps of referencing schemes 0 and 1 differ only from 7 views on;
 * the cap of a configuration, whose scheme is not set yet, is the lower one.
 * Low delay (one slot per view) has no cap. */
TEST(MultiviewPlanTest, HierarchyCap) {
    // By number of views (1 to 8) and referencing scheme
    const uint8_t cap[SVT_AV2_MAX_NUM_VIEWS][2] = {
        {5, 5}, {5, 5}, {3, 3}, {2, 2}, {1, 1}, {1, 1}, {1, 0}, {0, 0}};
    for (uint8_t n = 1; n <= SVT_AV2_MAX_NUM_VIEWS; n++) {
        for (uint8_t hl = 0; hl <= 5; hl++) {
            SCOPED_TRACE(testing::Message() << "N=" << static_cast<int>(n)
                                            << " hl=" << static_cast<int>(hl));
            for (uint8_t rs = 0; rs <= 1; rs++) {
                EXPECT_EQ(std::min(hl, cap[n - 1][rs]),
                          svt_multiview_cap_hierarchy(n, RANDOM_ACCESS, hl, rs))
                    << "rs=" << static_cast<int>(rs);
            }
            EXPECT_EQ(std::min(hl, std::min(cap[n - 1][0], cap[n - 1][1])),
                      svt_multiview_config_hierarchy_cap(n, RANDOM_ACCESS, hl));
            EXPECT_EQ(hl, svt_multiview_config_hierarchy_cap(n, LOW_DELAY, hl));
        }
    }
}

/* A configured hierarchy above the cap of its views is an error. The cap
 * itself is accepted, low delay has no cap, and hierarchies that are not
 * supported at all are left to the general check. */
TEST(MultiviewPlanTest, CheckHierarchy) {
    for (uint32_t hl = 0; hl <= 5; hl++) {
        SCOPED_TRACE(hl);
        TestScs two(2, 464, 264, 60, 0, hl);
        EXPECT_EQ(SVT_ErrorNone, svt_multiview_check_hierarchy(two.get()));
        TestScs three(3, 448, 264, 60, 0, hl);
        EXPECT_EQ(hl <= 3 ? SVT_ErrorNone : SVT_ErrorBadParameter,
                  svt_multiview_check_hierarchy(three.get()));
        TestScs four(4, 432, 264, 60, 0, hl);
        EXPECT_EQ(hl <= 2 ? SVT_ErrorNone : SVT_ErrorBadParameter,
                  svt_multiview_check_hierarchy(four.get()));
        TestScs low_delay(8, 64, 64, 30, 0, hl);
        low_delay.get()->static_config.pred_structure = LOW_DELAY;
        EXPECT_EQ(SVT_ErrorNone,
                  svt_multiview_check_hierarchy(low_delay.get()));
    }
    TestScs unsupported(3, 448, 264, 60, 0, 6);
    EXPECT_EQ(SVT_ErrorNone, svt_multiview_check_hierarchy(unsupported.get()));
}

// A single view: the 8 slots of the single-view structure, all seen by view 0
TEST(MultiviewPlanTest, SingleView) {
    MultiviewConfig multiview;
    std::memset(&multiview, 0xAA, sizeof(multiview));
    EXPECT_TRUE(svt_multiview_build_plan(&multiview, 1, RANDOM_ACCESS, 3, 0));
    EXPECT_EQ(SV1_REF_FRAMES, multiview.ref_frames);
    EXPECT_EQ(0xFF, multiview.base_slot_mask);
    EXPECT_EQ(0xFF, multiview.vis[0]);
    EXPECT_EQ(-1, multiview.scratch_slot);
    for (int v = 1; v < SVT_AV2_MAX_NUM_VIEWS; v++) {
        EXPECT_EQ(0, multiview.pool_first[v]) << v;
        EXPECT_EQ(0, multiview.pool_size[v]) << v;
        EXPECT_EQ(0, multiview.vis[v]) << v;
    }
}

/* svt_multiview_init() builds the plan of the configured prediction structure
 * with the referencing scheme of the MRP level, for hierarchies within the cap
 * of that scheme */
TEST(MultiviewPlanTest, Init) {
    TestScs m8(3, 448, 264, 60, 0, 3);  // referencing scheme 0
    svt_multiview_init(m8.get());
    const MultiviewConfig& multiview8 = m8.get()->multiview;
    EXPECT_EQ(3,
              svt_multiview_cap_hierarchy(
                  3, RANDOM_ACCESS, MAX_HIERARCHICAL_LEVEL - 1, 0));
    EXPECT_EQ(REF_FRAMES, multiview8.ref_frames);
    EXPECT_EQ(0x3F, multiview8.base_slot_mask);
    EXPECT_EQ(6, multiview8.scratch_slot);
    EXPECT_EQ(7, multiview8.pool_first[1]);
    EXPECT_EQ(5, multiview8.pool_size[1]);
    EXPECT_EQ(12, multiview8.pool_first[2]);
    EXPECT_EQ(4, multiview8.pool_size[2]);
    EXPECT_EQ(0xFFFF, multiview8.vis[2]);

    TestScs m3(3, 448, 264, 60, 0, 3);
    m3.get()->mrp_ctrls.referencing_scheme = 1;
    svt_multiview_init(m3.get());
    EXPECT_EQ(3,
              svt_multiview_cap_hierarchy(
                  3, RANDOM_ACCESS, MAX_HIERARCHICAL_LEVEL - 1, 1));
    EXPECT_EQ(0x7F, m3.get()->multiview.base_slot_mask);
    EXPECT_EQ(-1, m3.get()->multiview.scratch_slot);

    TestScs two(2, 464, 264, 60, 0, 5);
    svt_multiview_init(two.get());
    EXPECT_EQ(5,
              svt_multiview_cap_hierarchy(
                  2, RANDOM_ACCESS, MAX_HIERARCHICAL_LEVEL - 1, 0));
    EXPECT_EQ(0xFF, two.get()->multiview.base_slot_mask);
    EXPECT_EQ(8, two.get()->multiview.scratch_slot);
    EXPECT_EQ(9, two.get()->multiview.pool_first[1]);
    EXPECT_EQ(7, two.get()->multiview.pool_size[1]);

    TestScs single(1, 448, 264, 60, 0, 3);
    svt_multiview_init(single.get());
    const MultiviewConfig& multiview1 = single.get()->multiview;
    EXPECT_EQ(MAX_HIERARCHICAL_LEVEL - 1,
              svt_multiview_cap_hierarchy(
                  1, RANDOM_ACCESS, MAX_HIERARCHICAL_LEVEL - 1, 0));
    EXPECT_EQ(SV1_REF_FRAMES, multiview1.ref_frames);
    EXPECT_EQ(0xFF, multiview1.base_slot_mask);
    EXPECT_EQ(0xFF, multiview1.vis[0]);
    EXPECT_EQ(-1, multiview1.scratch_slot);
}

/******************************************************************************
 * Decoder-output model
 ******************************************************************************/

MultiviewDpbPic dpb_pic(uint64_t t, uint8_t view, uint64_t decode_order,
                        uint8_t tl, bool show, uint16_t refresh,
                        bool key = false) {
    MultiviewDpbPic pic;
    pic.picture_number = t;
    pic.decode_order = decode_order;
    pic.view_id = view;
    pic.temporal_layer = tl;
    pic.key_frame = key;
    pic.show_frame = show;
    pic.refresh_mask = refresh;
    return pic;
}

bool apply(MultiviewDpbModel* model, MultiviewDpbPic pic) {
    return svt_multiview_dpb_apply(model, &pic);
}

/* A hidden picture stays pending until the shown picture that precedes it in
 * output order is output with all its views: the output order interleaves the
 * views of each time instant */
TEST(MultiviewDpbModelTest, ImplicitOutput) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    // Key frame of time 0, stored in the first refreshed slot only
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(m.slot[0].valid);
    EXPECT_FALSE(m.slot[0].out_pending);
    for (int s = 1; s < REF_FRAMES; s++)
        EXPECT_FALSE(m.slot[s].valid) << s;
    EXPECT_TRUE(apply(&m, dpb_pic(0, 1, 1, 0, true, 1 << 9)));
    // Hidden pictures of times 4 and 2
    EXPECT_TRUE(apply(&m, dpb_pic(4, 0, 2, 0, false, 1 << 1)));
    EXPECT_TRUE(apply(&m, dpb_pic(4, 1, 3, 0, false, 1 << 10)));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 0, 4, 1, false, 1 << 3)));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 1, 5, 1, false, 1 << 11)));
    for (int s : {1, 3, 10, 11})
        EXPECT_TRUE(m.slot[s].out_pending) << s;
    // View 0 of time 1 is output; view 1 of time 1 is not decoded yet
    EXPECT_TRUE(apply(&m, dpb_pic(1, 0, 6, 2, true, 0)));
    for (int s : {1, 3, 10, 11})
        EXPECT_TRUE(m.slot[s].out_pending) << s;
    // View 1 of time 1 is output, followed by the two views of time 2. Time 3
    // is not decoded yet, so time 4 stays pending.
    EXPECT_TRUE(apply(&m, dpb_pic(1, 1, 7, 2, true, 1 << 12)));
    EXPECT_FALSE(m.slot[3].out_pending);
    EXPECT_FALSE(m.slot[11].out_pending);
    EXPECT_TRUE(m.slot[1].out_pending);
    EXPECT_TRUE(m.slot[10].out_pending);
    EXPECT_FALSE(m.slot[12].out_pending);
    EXPECT_EQ(1u, m.slot[12].picture_number);
    EXPECT_EQ(1, m.slot[12].view_id);
    EXPECT_EQ(7u, m.slot[12].decode_order);
    EXPECT_EQ(2, m.slot[12].temporal_layer);
    // Time 3: view 0 alone outputs nothing more, view 1 outputs time 4
    EXPECT_TRUE(apply(&m, dpb_pic(3, 0, 8, 2, true, 0)));
    EXPECT_TRUE(m.slot[1].out_pending);
    EXPECT_TRUE(apply(&m, dpb_pic(3, 1, 9, 2, true, 0)));
    EXPECT_FALSE(m.slot[1].out_pending);
    EXPECT_FALSE(m.slot[10].out_pending);
}

// A shown picture first outputs the pending pictures that precede it in output
// order, even when a gap separates them from it
TEST(MultiviewDpbModelTest, OutputOfPrecedingPictures) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 0, 2, 0, false, 1 << 1)));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 1, 3, 0, false, 1 << 10)));
    EXPECT_TRUE(apply(&m, dpb_pic(5, 0, 4, 0, false, 1 << 2)));
    EXPECT_TRUE(apply(&m, dpb_pic(3, 0, 6, 1, true, 0)));
    EXPECT_FALSE(m.slot[1].out_pending);
    EXPECT_FALSE(m.slot[10].out_pending);
    EXPECT_TRUE(m.slot[2].out_pending);
}

/* A key frame outputs every pending picture and empties the DPB; it is stored
 * in the first slot it refreshes */
TEST(MultiviewDpbModelTest, KeyFrame) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(apply(&m, dpb_pic(0, 1, 1, 0, true, 1 << 7)));
    EXPECT_TRUE(apply(&m, dpb_pic(0, 2, 2, 0, true, 1 << 12)));
    EXPECT_TRUE(apply(&m, dpb_pic(4, 0, 3, 0, false, 1 << 1)));
    EXPECT_TRUE(apply(&m, dpb_pic(4, 1, 4, 0, false, 1 << 8)));
    EXPECT_TRUE(m.slot[1].out_pending);
    EXPECT_TRUE(apply(&m, dpb_pic(5, 0, 6, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(m.slot[0].valid);
    EXPECT_FALSE(m.slot[0].out_pending);
    EXPECT_EQ(5u, m.slot[0].picture_number);
    for (int s = 1; s < REF_FRAMES; s++)
        EXPECT_FALSE(m.slot[s].valid) << s;
    // With short refresh flags the key frame refreshes slot 0 only: the other
    // slots are emptied all the same
    EXPECT_TRUE(apply(&m, dpb_pic(5, 1, 7, 0, true, 1 << 7)));
    EXPECT_TRUE(apply(&m, dpb_pic(6, 0, 9, 0, true, 1 << 0, true)));
    EXPECT_EQ(6u, m.slot[0].picture_number);
    for (int s = 1; s < REF_FRAMES; s++)
        EXPECT_FALSE(m.slot[s].valid) << s;
}

// A picture of view 0 refreshing several slots (low-delay buffer release
// masks) is stored in all of them and output from all of them
TEST(MultiviewDpbModelTest, MultiSlotRefresh) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(apply(&m, dpb_pic(1, 0, 2, 0, true, 0xF1)));
    for (int s : {0, 4, 5, 6, 7}) {
        EXPECT_TRUE(m.slot[s].valid) << s;
        EXPECT_EQ(1u, m.slot[s].picture_number) << s;
        EXPECT_FALSE(m.slot[s].out_pending) << s;
    }
    EXPECT_TRUE(apply(&m, dpb_pic(3, 0, 4, 0, false, (1 << 2) | (1 << 3))));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 0, 6, 1, true, 0)));
    EXPECT_TRUE(m.slot[2].out_pending);
    EXPECT_TRUE(m.slot[3].out_pending);
    EXPECT_TRUE(apply(&m, dpb_pic(2, 1, 7, 1, true, 0)));
    EXPECT_FALSE(m.slot[2].out_pending);
    EXPECT_FALSE(m.slot[3].out_pending);
}

/* The output rules: refreshing the slot of a pending picture, which the
 * decoder would output early, and a hidden picture that is not stored are
 * reported */
TEST(MultiviewDpbModelTest, OutputRuleViolations) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_TRUE(apply(&m, dpb_pic(2, 0, 2, 0, false, 1 << 1)));
    EXPECT_FALSE(apply(&m, dpb_pic(1, 0, 4, 1, true, 1 << 1)));

    svt_multiview_dpb_init(&m, 2);
    EXPECT_TRUE(apply(&m, dpb_pic(0, 0, 0, 0, true, 0xFFFF, true)));
    EXPECT_FALSE(apply(&m, dpb_pic(2, 0, 2, 0, false, 0)));
    // A shown picture need not be stored
    EXPECT_TRUE(apply(&m, dpb_pic(1, 0, 4, 1, true, 0)));
}

// svt_aom_update_dpb() of pd_process.c on the DPB array of picture decision:
// every refreshed slot takes the picture, and a key frame validates the first
// one only
void update_pd_dpb(DpbEntry* dpb, const MultiviewDpbPic& pic) {
    bool first = true;
    for (int s = 0; s < REF_FRAMES; s++) {
        if (!((pic.refresh_mask >> s) & 1))
            continue;
        dpb[s].picture_number = pic.picture_number;
        dpb[s].view_id = pic.view_id;
        dpb[s].decode_order = pic.decode_order;
        dpb[s].temporal_layer_index = pic.temporal_layer;
        dpb[s].ref_valid = pic.key_frame ? first : true;
        first = false;
    }
}

/* The model holds the pictures the DPB array of picture decision holds when
 * both get the same pictures. A key frame leaves its picture in the slots it
 * empties, which are not compared. */
TEST(MultiviewDpbModelTest, MatchesPictureDecisionDpb) {
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    DpbEntry dpb[REF_FRAMES];
    std::memset(dpb, 0, sizeof(dpb));  // the context is calloc'ed
    const MultiviewDpbPic pics[] = {
        dpb_pic(0, 0, 0, 0, true, 0xFFFF, true),
        dpb_pic(0, 1, 1, 0, true, 1 << 9),
        dpb_pic(4, 0, 2, 0, false, 1 << 1),
        dpb_pic(4, 1, 3, 0, false, 1 << 10),
        dpb_pic(2, 0, 4, 1, true, 1 << 3),
        dpb_pic(8, 0, 6, 0, true, 0xFFFF, true),
    };
    for (const MultiviewDpbPic& pic : pics) {
        EXPECT_TRUE(svt_multiview_dpb_apply(&m, &pic));
        update_pd_dpb(dpb, pic);
        EXPECT_TRUE(svt_multiview_dpb_matches(&m, dpb)) << pic.decode_order;
    }
    EXPECT_EQ(8u, dpb[9].picture_number);
    EXPECT_FALSE(dpb[9].ref_valid);
    // Any compared field of a valid slot
    dpb[0].picture_number = 7;
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
    dpb[0].picture_number = 8;
    dpb[0].decode_order = 5;
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
    dpb[0].decode_order = 6;
    dpb[0].temporal_layer_index = 1;
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
    dpb[0].temporal_layer_index = 0;
    // The view: a picture of view 1 is not the picture of view 0 of the same
    // time, even with the same decode order and temporal layer
    dpb[0].view_id = 1;
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
    dpb[0].view_id = 0;
    EXPECT_TRUE(svt_multiview_dpb_matches(&m, dpb));
    // A picture applied to one of them only
    const MultiviewDpbPic dep = dpb_pic(8, 1, 7, 0, true, 1 << 9);
    update_pd_dpb(dpb, dep);
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
    EXPECT_TRUE(svt_multiview_dpb_apply(&m, &dep));
    EXPECT_TRUE(svt_multiview_dpb_matches(&m, dpb));
    // A key frame refreshing slot 0 only empties every slot of the decoder but
    // leaves the other slots of picture decision valid, so the key frames of
    // picture decision must refresh every slot
    const MultiviewDpbPic key = dpb_pic(9, 0, 8, 0, true, 1 << 0, true);
    EXPECT_TRUE(svt_multiview_dpb_apply(&m, &key));
    update_pd_dpb(dpb, key);
    EXPECT_FALSE(svt_multiview_dpb_matches(&m, dpb));
}

/******************************************************************************
 * Slot allocator and storage of dependent pictures
 ******************************************************************************/

void set_slot(MultiviewDpbModel* model, int s, uint64_t t, uint8_t view,
              uint64_t decode_order, uint8_t tl, bool pending) {
    MultiviewDpbSlot* slot = &model->slot[s];
    slot->valid = true;
    slot->out_pending = pending;
    slot->view_id = view;
    slot->temporal_layer = tl;
    slot->picture_number = t;
    slot->decode_order = decode_order;
}

/* Preference of the allocator: an empty slot, a picture whose time view 0
 * holds no more, the oldest unprotected picture, the oldest protected picture
 * (the two newest layer-0 pictures and the newest layer-1 picture); never a
 * pending picture */
TEST(MultiviewAllocatorTest, Preference) {
    // 4 views, 2 levels, referencing scheme 0: base slots 0-4, pool of view 1:
    // slots 6-9
    MultiviewConfig multiview{};
    ASSERT_TRUE(svt_multiview_build_plan(&multiview, 4, RANDOM_ACCESS, 2, 0));
    ASSERT_EQ(6, multiview.pool_first[1]);
    ASSERT_EQ(4, multiview.pool_size[1]);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 4);
    // View 0 holds times 0, 4, 8 (layer 0) and 2, 6 (layer 1)
    set_slot(&m, 0, 0, 0, 0, 0, false);
    set_slot(&m, 1, 4, 0, 4, 0, false);
    set_slot(&m, 2, 8, 0, 12, 0, false);
    set_slot(&m, 3, 2, 0, 8, 1, false);
    set_slot(&m, 4, 6, 0, 16, 1, false);
    EXPECT_EQ(6, svt_multiview_alloc_slot(&m, &multiview, 1));
    set_slot(&m, 6, 0, 1, 1, 0, false);
    EXPECT_EQ(7, svt_multiview_alloc_slot(&m, &multiview, 1));
    set_slot(&m, 7, 4, 1, 5, 0, false);
    set_slot(&m, 8, 2, 1, 9, 1, false);
    set_slot(&m, 9, 8, 1, 13, 0, false);
    // Protected: times 8 and 4 (layer 0), time 2 (layer 1)
    EXPECT_EQ(6, svt_multiview_alloc_slot(&m, &multiview, 1));
    // Pending pictures are never replaced: the oldest protected picture
    m.slot[6].out_pending = true;
    EXPECT_EQ(7, svt_multiview_alloc_slot(&m, &multiview, 1));
    // View 0 no longer holds time 2: no later picture references it
    set_slot(&m, 3, 10, 0, 20, 1, false);
    EXPECT_EQ(8, svt_multiview_alloc_slot(&m, &multiview, 1));
    // Every slot pending
    for (int s = 6; s < 10; s++)
        m.slot[s].out_pending = true;
    EXPECT_EQ(-1, svt_multiview_alloc_slot(&m, &multiview, 1));
}

// Among unprotected pictures, the oldest in decode order
TEST(MultiviewAllocatorTest, OldestUnprotected) {
    // 2 views, 3 levels, referencing scheme 0: pool of view 1: slots 7-15
    MultiviewConfig multiview{};
    ASSERT_TRUE(svt_multiview_build_plan(&multiview, 2, RANDOM_ACCESS, 3, 0));
    ASSERT_EQ(7, multiview.pool_first[1]);
    ASSERT_EQ(9, multiview.pool_size[1]);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 2);
    const struct {
        int slot;
        uint64_t t;
        uint64_t decode_order;
        uint8_t tl;
    } pics[] = {
        {7, 8, 30, 0},
        {8, 16, 50, 0},
        {9, 24, 70, 0},
        {10, 12, 60, 1},
        {11, 20, 80, 1},
        {12, 10, 64, 2},
    };
    for (const auto& p : pics) {
        // View 0 holds the time in base slot 0-5
        set_slot(&m, p.slot - 7, p.t, 0, p.decode_order - 1, p.tl, false);
        set_slot(&m, p.slot, p.t, 1, p.decode_order, p.tl, false);
    }
    // Pending pictures of higher layers in the other slots of the pool
    set_slot(&m, 13, 26, 1, 92, 2, true);
    set_slot(&m, 14, 25, 1, 94, 3, true);
    set_slot(&m, 15, 27, 1, 96, 3, true);
    // Protected: times 24 and 16 (layer 0), 20 (layer 1). The oldest other
    // picture is time 8, then 12, then 10.
    EXPECT_EQ(7, svt_multiview_alloc_slot(&m, &multiview, 1));
    m.slot[7].out_pending = true;
    EXPECT_EQ(10, svt_multiview_alloc_slot(&m, &multiview, 1));
    m.slot[10].out_pending = true;
    EXPECT_EQ(12, svt_multiview_alloc_slot(&m, &multiview, 1));
    m.slot[12].out_pending = true;
    // Only protected pictures left: the oldest of them
    EXPECT_EQ(8, svt_multiview_alloc_slot(&m, &multiview, 1));
}

/* Storage rule: at a reference instant in the pool of the view (a reference),
 * at a non-reference instant in the scratch slot when a higher view follows
 * (inter-view only), otherwise not stored */
TEST(MultiviewAllocatorTest, StorageRule) {
    // 3 views, 3 levels, referencing scheme 0: scratch slot 6, pools 7-11 and
    // 12-15
    MultiviewConfig multiview{};
    ASSERT_TRUE(svt_multiview_build_plan(&multiview, 3, RANDOM_ACCESS, 3, 0));
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    bool is_ref = false;
    bool iv_ref = false;
    EXPECT_EQ(
        7,
        svt_multiview_dep_storage(&m, &multiview, 1, true, &is_ref, &iv_ref));
    EXPECT_TRUE(is_ref);
    EXPECT_FALSE(iv_ref);
    EXPECT_EQ(
        12,
        svt_multiview_dep_storage(&m, &multiview, 2, true, &is_ref, &iv_ref));
    EXPECT_TRUE(is_ref);
    EXPECT_EQ(
        6,
        svt_multiview_dep_storage(&m, &multiview, 1, false, &is_ref, &iv_ref));
    EXPECT_FALSE(is_ref);
    EXPECT_TRUE(iv_ref);
    EXPECT_EQ(
        -1,
        svt_multiview_dep_storage(&m, &multiview, 2, false, &is_ref, &iv_ref));
    EXPECT_FALSE(is_ref);
    EXPECT_FALSE(iv_ref);
    // A pool of pending pictures: not stored
    for (int s = 7; s < 12; s++)
        set_slot(&m, s, 8, 1, 2 * s, 0, true);
    EXPECT_EQ(
        -1,
        svt_multiview_dep_storage(&m, &multiview, 1, true, &is_ref, &iv_ref));
    EXPECT_FALSE(is_ref);
    EXPECT_FALSE(iv_ref);

    // 2 views: view 1 is the highest view
    MultiviewConfig multiview2{};
    ASSERT_TRUE(svt_multiview_build_plan(&multiview2, 2, RANDOM_ACCESS, 5, 1));
    MultiviewDpbModel m2;
    svt_multiview_dpb_init(&m2, 2);
    EXPECT_EQ(-1,
              svt_multiview_dep_storage(
                  &m2, &multiview2, 1, false, &is_ref, &iv_ref));
    EXPECT_EQ(
        9,
        svt_multiview_dep_storage(&m2, &multiview2, 1, true, &is_ref, &iv_ref));
}

/******************************************************************************
 * References of dependent pictures
 ******************************************************************************/

MultiviewConfig dep_plan(uint8_t num_views, uint8_t hl, uint8_t rs) {
    MultiviewConfig multiview{};
    EXPECT_TRUE(
        svt_multiview_build_plan(&multiview, num_views, RANDOM_ACCESS, hl, rs));
    multiview.max_iv_refs = 2;
    multiview.dep_iv_first = true;
    return multiview;
}

std::vector<int> ref_slots(const MultiviewDepRefs& refs) {
    return std::vector<int>(refs.slot, refs.slot + refs.count);
}

/* svt_multiview_build_dep_refs() on a reference list that holds garbage: the
 * entries from count on must repeat the first reference, as
 * svt_aom_finalize_rps() reads all INTER_REFS_PER_FRAME entries */
MultiviewDepRefs build_refs(const MultiviewDpbModel& m,
                            const MultiviewConfig& multiview, uint8_t view,
                            uint64_t t, const uint64_t* base_ref_time,
                            int base_ref_count, int max_refs,
                            bool inter_view = true) {
    MultiviewDepRefs refs;
    std::memset(&refs, 0xAA, sizeof(refs));
    svt_multiview_build_dep_refs(&m,
                                 &multiview,
                                 view,
                                 t,
                                 base_ref_time,
                                 base_ref_count,
                                 max_refs,
                                 inter_view,
                                 &refs);
    for (int i = refs.count; i < INTER_REFS_PER_FRAME; i++) {
        EXPECT_EQ(refs.slot[0], refs.slot[i]) << i;
        EXPECT_EQ(refs.view_id[0], refs.view_id[i]) << i;
        EXPECT_EQ(refs.picture_number[0], refs.picture_number[i]) << i;
    }
    return refs;
}

/* Priority order: the lower view of the time instant, then the pictures of the
 * view at the times of the references of view 0, with view 0 of the instant
 * after the first of them (views >= 2). The lower view is never left out. */
TEST(MultiviewDepRefsTest, PriorityOrder) {
    // 3 views, 3 levels, referencing scheme 0: base slots 0-5, scratch slot 6,
    // pools 7-11 and 12-15
    MultiviewConfig multiview = dep_plan(3, 3, 0);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    // Times 0 and 8 are decoded; view 0 and view 1 of time 16 are decoded
    set_slot(&m, 0, 0, 0, 0, 0, false);
    set_slot(&m, 1, 8, 0, 3, 0, false);
    set_slot(&m, 2, 16, 0, 6, 0, true);
    set_slot(&m, 7, 0, 1, 1, 0, false);
    set_slot(&m, 8, 8, 1, 4, 0, false);
    set_slot(&m, 9, 16, 1, 7, 0, true);
    set_slot(&m, 12, 0, 2, 2, 0, false);
    set_slot(&m, 13, 8, 2, 5, 0, false);
    const uint64_t base_refs[] = {8, 0};
    MultiviewDepRefs refs = build_refs(m, multiview, 2, 16, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{9, 13, 2, 12}), ref_slots(refs));
    const uint8_t views[] = {1, 2, 0, 2};
    const uint64_t times[] = {16, 8, 16, 0};
    for (int i = 0; i < 4; i++) {
        EXPECT_EQ(views[i], refs.view_id[i]) << i;
        EXPECT_EQ(times[i], refs.picture_number[i]) << i;
    }
    // The unused entries repeat the first reference
    for (int i = 4; i < INTER_REFS_PER_FRAME; i++) {
        EXPECT_EQ(9, refs.slot[i]) << i;
        EXPECT_EQ(1, refs.view_id[i]) << i;
        EXPECT_EQ(16u, refs.picture_number[i]) << i;
    }
    // Capped
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 2);
    EXPECT_EQ((std::vector<int>{9, 13}), ref_slots(refs));
    // The nearest temporal reference first, the inter-view reference second
    multiview.dep_iv_first = false;
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{13, 9, 2, 12}), ref_slots(refs));
    // Room for one reference: the inter-view reference, in either order
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 1);
    EXPECT_EQ((std::vector<int>{9}), ref_slots(refs));
    multiview.dep_iv_first = true;
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 1);
    EXPECT_EQ((std::vector<int>{9}), ref_slots(refs));
    // A reference time of view 0 that the pool does not hold is skipped
    const uint64_t base_refs_3[] = {4, 8, 0};
    refs = build_refs(m, multiview, 2, 16, base_refs_3, 3, 7);
    EXPECT_EQ((std::vector<int>{9, 13, 2, 12}), ref_slots(refs));
    // One inter-view reference
    multiview.max_iv_refs = 1;
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{9, 13, 12}), ref_slots(refs));
    multiview.max_iv_refs = 2;
    // View 1 before view 1 of time 16 is stored: view 0 of the instant and the
    // pictures of view 1, no second inter-view reference
    m.slot[9].valid = false;
    refs = build_refs(m, multiview, 1, 16, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{2, 8, 7}), ref_slots(refs));
}

/* Key temporal unit: the key frame is the only picture of view 0, the lower
 * views of the instant are the only references */
TEST(MultiviewDepRefsTest, KeyTemporalUnit) {
    MultiviewConfig multiview = dep_plan(3, 3, 0);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    set_slot(&m, 0, 32, 0, 96, 0, false);
    MultiviewDepRefs refs = build_refs(m, multiview, 1, 32, nullptr, 0, 7);
    EXPECT_EQ((std::vector<int>{0}), ref_slots(refs));
    set_slot(&m, 7, 32, 1, 97, 0, false);
    refs = build_refs(m, multiview, 2, 32, nullptr, 0, 7);
    EXPECT_EQ((std::vector<int>{7, 0}), ref_slots(refs));
    multiview.dep_iv_first = false;
    refs = build_refs(m, multiview, 2, 32, nullptr, 0, 7);
    EXPECT_EQ((std::vector<int>{7, 0}), ref_slots(refs));
}

/* Without the inter-view references: a picture that has temporal references
 * gets them only, in priority order and capped; a picture without one (in a
 * key temporal unit) keeps the lower views */
TEST(MultiviewDepRefsTest, WithoutInterView) {
    // The instant of the PriorityOrder test
    MultiviewConfig multiview = dep_plan(3, 3, 0);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    set_slot(&m, 0, 0, 0, 0, 0, false);
    set_slot(&m, 1, 8, 0, 3, 0, false);
    set_slot(&m, 2, 16, 0, 6, 0, true);
    set_slot(&m, 7, 0, 1, 1, 0, false);
    set_slot(&m, 8, 8, 1, 4, 0, false);
    set_slot(&m, 9, 16, 1, 7, 0, true);
    set_slot(&m, 12, 0, 2, 2, 0, false);
    set_slot(&m, 13, 8, 2, 5, 0, false);
    const uint64_t base_refs[] = {8, 0};
    MultiviewDepRefs refs =
        build_refs(m, multiview, 2, 16, base_refs, 2, 7, false);
    EXPECT_EQ((std::vector<int>{13, 12}), ref_slots(refs));
    for (int i = 0; i < refs.count; i++) {
        EXPECT_EQ(2, refs.view_id[i]) << i;
    }
    // Capped: the nearest temporal reference
    refs = build_refs(m, multiview, 2, 16, base_refs, 2, 1, false);
    EXPECT_EQ((std::vector<int>{13}), ref_slots(refs));
    // The same with the inter-view reference second, for view 1
    multiview.dep_iv_first = false;
    refs = build_refs(m, multiview, 1, 16, base_refs, 2, 7, false);
    EXPECT_EQ((std::vector<int>{8, 7}), ref_slots(refs));
    // Key temporal unit: no temporal reference, the lower view stays
    MultiviewDpbModel key;
    svt_multiview_dpb_init(&key, 3);
    set_slot(&key, 0, 32, 0, 96, 0, false);
    refs = build_refs(key, multiview, 1, 32, nullptr, 0, 7, false);
    EXPECT_EQ((std::vector<int>{0}), ref_slots(refs));
}

/* Non-reference instant of 3 views: view 1 predicts from view 0 in the scratch
 * slot and replaces it there; view 2 predicts from view 1 in the scratch slot.
 * When the lower view is not stored, the nearest stored lower view is used. */
TEST(MultiviewDepRefsTest, ScratchSlot) {
    MultiviewConfig multiview = dep_plan(3, 3, 0);
    MultiviewDpbModel m;
    svt_multiview_dpb_init(&m, 3);
    set_slot(&m, 0, 0, 0, 0, 0, false);
    set_slot(&m, 1, 8, 0, 3, 0, false);
    set_slot(&m, 7, 0, 1, 1, 0, false);
    set_slot(&m, 8, 8, 1, 4, 0, false);
    set_slot(&m, 12, 0, 2, 2, 0, false);
    set_slot(&m, 13, 8, 2, 5, 0, false);
    // View 0 of time 7, not a reference, in the scratch slot
    set_slot(&m, 6, 7, 0, 30, 3, false);
    const uint64_t base_refs[] = {8, 0};
    MultiviewDepRefs refs = build_refs(m, multiview, 1, 7, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{6, 8, 7}), ref_slots(refs));
    set_slot(&m, 6, 7, 1, 31, 3, false);
    refs = build_refs(m, multiview, 2, 7, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{6, 13, 12}), ref_slots(refs));
    EXPECT_EQ(1, refs.view_id[0]);
    // View 1 of time 7 not stored: view 2 predicts from view 0 of time 7
    set_slot(&m, 6, 7, 0, 30, 3, false);
    refs = build_refs(m, multiview, 2, 7, base_refs, 2, 7);
    EXPECT_EQ((std::vector<int>{6, 13, 12}), ref_slots(refs));
    EXPECT_EQ(0, refs.view_id[0]);
}

/******************************************************************************
 * Replay of multi-view streams against the output process of the decoder
 ******************************************************************************/

/* Line-by-line transcription of the output process of the AV2 v1.0.0 decoder
 * for one extended layer: flush_remaining_frames(),
 * check_and_update_output_doh(), av2_output_frame_buffers() and
 * update_frame_buffers() of av2/decoder/decoder.c, the flush by a closed-loop
 * key frame that starts a temporal unit (obu.c), the slots that key frame
 * empties and the rule that a hidden frame refreshes a slot
 * (decodeframe.c). Every frame is an implicit output frame. Frames are
 * numbered in decode order. Evicting a pending frame is legal for the decoder
 * but outputs it early: it is counted. */
class DecoderOutput {
  public:
    explicit DecoderOutput(int num_views)
        : max_mlayer_id_(num_views - 1), cur_frame_(-1), evictions_(0) {
        for (int i = 0; i < REF_FRAMES; i++)
            ref_frame_map_[i] = -1;
        for (int i = 0; i < MAX_NUM_MLAYERS; i++)
            last_output_doh_[i] = -1;
    }

    void decode(uint64_t display_order_hint, int mlayer_id,
                bool closed_loop_key, uint16_t refresh_frame_flags,
                bool immediate_output_picture) {
        if (closed_loop_key) {
            // obu.c: first VCL OBU of the temporal unit
            flush_remaining_frames();
            for (int ml = 0; ml < MAX_NUM_MLAYERS; ml++)
                last_output_doh_[ml] = -1;
            // decodeframe.c
            for (int ref_pos = 0; ref_pos < ref_frames_; ref_pos++) {
                if (!((refresh_frame_flags >> ref_pos) & 1u))
                    ref_frame_map_[ref_pos] = -1;
            }
        }
        // decodeframe.c
        if (immediate_output_picture == 0 && refresh_frame_flags == 0)
            errors_.push_back("hidden frame with refresh_frame_flags 0");
        Frame frame = {display_order_hint, mlayer_id, true, false};
        frames_.push_back(frame);
        cur_frame_ = static_cast<int>(frames_.size()) - 1;
        update_frame_buffers(
            closed_loop_key, refresh_frame_flags, immediate_output_picture);
    }

    // End of the stream
    void flush() {
        flush_remaining_frames();
    }

    int frame_in_slot(int slot) const {
        return ref_frame_map_[slot];
    }
    uint64_t frame_doh(int frame) const {
        return frames_[frame].display_order_hint;
    }
    int frame_mlayer(int frame) const {
        return frames_[frame].mlayer_id;
    }
    bool frame_pending(int frame) const {
        return is_frame_eligible_for_output(frame);
    }
    uint64_t output_order(int frame) const {
        return derive_output_order_idx(frame);
    }
    int frame_count() const {
        return static_cast<int>(frames_.size());
    }
    const std::vector<int>& output_frames() const {
        return output_frames_;
    }
    const std::vector<std::string>& errors() const {
        return errors_;
    }
    int evictions() const {
        return evictions_;
    }

  private:
    struct Frame {
        uint64_t display_order_hint;
        int mlayer_id;
        bool implicit_output_picture;
        bool frame_output_done;
    };

    // av2_common_int.h
    uint64_t derive_output_order_idx(int buf) const {
        const uint64_t max_mlayer_id = max_mlayer_id_;
        return (max_mlayer_id + 1) * frames_[buf].display_order_hint +
               frames_[buf].mlayer_id;
    }

    // decoder.h
    bool is_frame_eligible_for_output(int buf) const {
        return buf >= 0 && !frames_[buf].frame_output_done &&
               frames_[buf].implicit_output_picture;
    }

    void assign_output_frame_buffer(int buf) {
        output_frames_.push_back(buf);
    }

    void flush_remaining_frames() {
        int output_candidate;
        do {
            output_candidate = -1;
            for (int i = 0; i < REF_FRAMES; i++) {
                const int buf = ref_frame_map_[i];
                if (buf < 0)
                    continue;
                if (!is_frame_eligible_for_output(buf))
                    continue;
                if (output_candidate < 0 ||
                    derive_output_order_idx(buf) <=
                        derive_output_order_idx(output_candidate)) {
                    output_candidate = buf;
                }
            }
            if (output_candidate >= 0) {
                assign_output_frame_buffer(output_candidate);
                frames_[output_candidate].frame_output_done = true;
            }
        } while (output_candidate >= 0);
    }

    int check_and_update_output_doh(int frame) {
        const int ml = frames_[frame].mlayer_id;
        const int64_t doh =
            static_cast<int64_t>(frames_[frame].display_order_hint);
        const int64_t last_doh = last_output_doh_[ml];
        if (doh <= last_doh)
            return 1;
        last_output_doh_[ml] = doh;
        return 0;
    }

    int av2_output_frame_buffers(int ref_idx) {
        int doh_error = 0;
        const int trigger_frame =
            (ref_idx >= 0) ? ref_frame_map_[ref_idx] : cur_frame_;
        int output_candidate;
        do {
            output_candidate = trigger_frame;
            for (int i = 0; i < ref_frames_; i++) {
                if (is_frame_eligible_for_output(ref_frame_map_[i]) &&
                    derive_output_order_idx(ref_frame_map_[i]) <
                        derive_output_order_idx(output_candidate)) {
                    output_candidate = ref_frame_map_[i];
                }
            }
            if (output_candidate != trigger_frame) {
                doh_error |= check_and_update_output_doh(output_candidate);
                assign_output_frame_buffer(output_candidate);
                frames_[output_candidate].frame_output_done = true;
            }
        } while (output_candidate != trigger_frame);

        doh_error |= check_and_update_output_doh(trigger_frame);
        assign_output_frame_buffer(trigger_frame);
        frames_[trigger_frame].frame_output_done = true;

        const uint64_t trigger_frame_output_order =
            derive_output_order_idx(trigger_frame);
        int successive_output = 1;
        for (int k = 1; k <= ref_frames_ && successive_output > 0; k++) {
            const uint64_t next_frame_output_order =
                trigger_frame_output_order + k;
            successive_output = 0;
            for (int i = 0; i < ref_frames_; i++) {
                if (is_frame_eligible_for_output(ref_frame_map_[i]) &&
                    derive_output_order_idx(ref_frame_map_[i]) ==
                        next_frame_output_order) {
                    doh_error |= check_and_update_output_doh(ref_frame_map_[i]);
                    assign_output_frame_buffer(ref_frame_map_[i]);
                    frames_[ref_frame_map_[i]].frame_output_done = true;
                    successive_output++;
                }
            }
        }
        return doh_error;
    }

    void update_frame_buffers(bool key_frame, uint16_t refresh_frame_flags,
                              bool immediate_output_picture) {
        int doh_error = 0;
        // av2_frame_clears_multiple_inserted_in_one()
        int first_ref_index = -1;
        int refresh_count = 0;
        for (int i = 0; i < REF_FRAMES; i++) {
            if ((refresh_frame_flags >> i) & 1) {
                if (refresh_count++ == 0)
                    first_ref_index = i;
            }
        }
        const bool clear_multiple_insert_in_one =
            key_frame && refresh_count > 1;

        int ref_index = 0;
        for (int mask = refresh_frame_flags; mask; mask >>= 1) {
            if (mask & 1) {
                if (is_frame_eligible_for_output(ref_frame_map_[ref_index])) {
                    evictions_++;
                    doh_error |= av2_output_frame_buffers(ref_index);
                }
                // av2_skip_reference_buffer_update()
                if (clear_multiple_insert_in_one &&
                    ref_index != first_ref_index) {
                    ref_frame_map_[ref_index] = -1;
                } else {
                    ref_frame_map_[ref_index] = cur_frame_;
                }
            }
            ++ref_index;
        }
        if (immediate_output_picture &&
            !frames_[cur_frame_].frame_output_done) {
            doh_error |= av2_output_frame_buffers(-1);
        }
        if (doh_error)
            errors_.push_back("display order hint of an output not unique");
    }

    static const int ref_frames_ = REF_FRAMES;  // seq_params.ref_frames
    const int max_mlayer_id_;
    int ref_frame_map_[REF_FRAMES];
    int64_t last_output_doh_[MAX_NUM_MLAYERS];
    std::vector<Frame> frames_;
    int cur_frame_;
    std::vector<int> output_frames_;
    std::vector<std::string> errors_;
    int evictions_;
};

// Picture of view 0, in decode order
struct BasePic {
    uint64_t t;  // display time
    uint8_t tl;  // temporal layer
    bool key;
    bool show;
    bool is_ref;
    uint16_t refresh;  // slots of the single-view reference structure
};

/* View 0 of a multi-view stream: the decode order of the single-view
 * prediction structures and the slots av1_generate_rps_info() refreshes for
 * each picture (pd_process.c). Random access: the layer-0 ring {0, 1, 2}, the
 * layer-1 ring {3, 4}, slots 5, 6, 7 for layers 2, 3, 4, the top layer only
 * when it is a reference. Low delay: the layer-0 ring or the buffer release
 * masks of ld_reduce_ref_buffs, the ring {3, 4, 5} or {1, 2, 3} or slot 1 for
 * the reference pictures of the other layers, the long-term slot 7 every 128
 * pictures. */
class ViewZeroStream {
  public:
    ViewZeroStream(uint8_t referencing_scheme, int ld_reduce_ref_buffs)
        : rs_(referencing_scheme),
          ld_reduce_(ld_reduce_ref_buffs),
          lay0_(0),
          lay1_(0),
          next_t_(0),
          key_t_(0),
          last_long_base_(0) {
    }

    // Key frame (closed GOP)
    void key() {
        const BasePic pic = {next_t_, 0, true, true, true, 0};
        pics_.push_back(pic);
        key_t_ = next_t_++;
        lay0_ = 0;
        lay1_ = 0;
    }

    // Complete random-access mini-GOP of 2^hl pictures: layer 0 first, then
    // the middle picture of each interval, hidden below the top layer
    void mini_gop(uint8_t hl) {
        const uint64_t t0 = next_t_ - 1;
        const uint32_t size = 1u << hl;
        add(t0 + size, hl, size, false, false);
        split(t0, hl, 0, size);
        next_t_ += size;
    }

    // Pictures of a random-access mini-GOP cut short by a key frame or by the
    // end of the stream: coded in display order and shown
    void cut_short(uint8_t hl, uint32_t pictures) {
        for (uint32_t p = 1; p <= pictures; p++)
            add(next_t_ - 1 + p, hl, p, true, false);
        next_t_ += pictures;
    }

    // Window of at most 2^hl pictures ending with a key frame (key_at_end), or
    // of fewer pictures at the end of the stream
    // (initialize_mini_gop_activity_array() and
    // handle_incomplete_picture_window_map()): complete mini-GOPs of 16, 8, 4
    // and 2 pictures while they fit, none ending on the key frame, then the
    // remaining picture cut short and the key frame
    void incomplete(uint8_t hl, uint32_t pictures, bool key_at_end) {
        uint32_t left = pictures;
        for (int h = hl - 1; h >= 1; h--) {
            const uint32_t size = 1u << h;
            if (left >= size && !(left == size && key_at_end)) {
                mini_gop(static_cast<uint8_t>(h));
                left -= size;
            }
        }
        cut_short(1, key_at_end ? left - 1 : left);
        if (key_at_end)
            key();
    }

    // Low delay: display order, layer 0 every 2^hl pictures
    void low_delay(uint8_t hl, uint32_t pictures) {
        for (uint32_t i = 0; i < pictures; i++) {
            const uint64_t t = next_t_ + i;
            const uint32_t position =
                static_cast<uint32_t>((t - key_t_ - 1) % (1ULL << hl)) + 1;
            add(t, hl, position, true, true);
        }
        next_t_ += pictures;
    }

    const std::vector<BasePic>& pics() const {
        return pics_;
    }

  private:
    static uint8_t layer(uint8_t hl, uint32_t position) {
        uint8_t zeros = 0;
        while (zeros < hl && !((position >> zeros) & 1))
            zeros++;
        return static_cast<uint8_t>(hl - zeros);
    }

    // svt_aom_is_pic_used_as_ref() with referencing scheme 0 or 1
    bool is_ref(uint8_t hl, uint8_t tl) const {
        return tl < hl || hl == 0 || (hl < 5 && rs_ == 1);
    }

    uint16_t refresh_ra(uint8_t tl, bool ref) {
        if (tl == 0) {
            lay0_ = (lay0_ + 1) % 3;
            return static_cast<uint16_t>(1 << lay0_);
        }
        if (tl == 1) {
            lay1_ ^= 1;
            return ref ? static_cast<uint16_t>(1 << (3 + lay1_)) : 0;
        }
        return ref ? static_cast<uint16_t>(1 << (3 + tl)) : 0;
    }

    uint16_t refresh_ld(uint64_t t, uint8_t tl, bool ref) {
        int mask = 0;
        if (tl == 0) {
            if (ld_reduce_ == 2) {
                mask = 1 << lay0_ | 0xFC;
            } else if (ld_reduce_ == 1) {
                mask = 1 << lay0_ | 0xF0;
            } else {
                lay0_ = (lay0_ + 1) % 3;
                mask = 1 << lay0_;
            }
            if (t - last_long_base_ >= 128) {
                mask |= 1 << 7;
                last_long_base_ = t;
            }
        } else if (ref) {
            if (ld_reduce_ == 2) {
                mask = 1 << 1;
            } else {
                lay1_ = (lay1_ + 1) % 3;
                mask = 1 << ((ld_reduce_ ? 1 : 3) + lay1_);
            }
        }
        return static_cast<uint16_t>(mask);
    }

    void add(uint64_t t, uint8_t hl, uint32_t position, bool show,
             bool low_delay) {
        const uint8_t tl = layer(hl, position);
        const bool ref = is_ref(hl, tl);
        const BasePic pic = {
            t,
            tl,
            false,
            show,
            ref,
            low_delay ? refresh_ld(t, tl, ref) : refresh_ra(tl, ref)};
        pics_.push_back(pic);
    }

    void split(uint64_t t0, uint8_t hl, uint32_t lo, uint32_t hi) {
        if (hi - lo < 2)
            return;
        const uint32_t mid = (lo + hi) / 2;
        add(t0 + mid, hl, mid, layer(hl, mid) == hl, false);
        split(t0, hl, lo, mid);
        split(t0, hl, mid, hi);
    }

    const uint8_t rs_;
    const int ld_reduce_;
    int lay0_;
    int lay1_;
    uint64_t next_t_;
    uint64_t key_t_;
    uint64_t last_long_base_;
    std::vector<BasePic> pics_;
};

/* Random access: a startup mini-GOP, complete mini-GOPs, a mini-GOP with fewer
 * levels (dynamic GOP), a key frame inside a window (scene change), a key frame
 * ending a window (closed GOP, delayed intra), a long run of cut-short
 * pictures before a key frame and a window cut short by the end of the
 * stream */
std::vector<BasePic> random_access_stream(uint8_t hl, uint8_t rs) {
    ViewZeroStream s(rs, 0);
    const uint8_t fewer = hl > 1 ? static_cast<uint8_t>(hl - 1) : hl;
    const uint32_t size = 1u << hl;
    s.key();
    s.mini_gop(fewer);
    s.mini_gop(hl);
    s.mini_gop(hl);
    s.mini_gop(fewer);
    s.mini_gop(hl);
    s.incomplete(hl, size > 4 ? size - 3 : 1, true);
    s.mini_gop(fewer);
    s.mini_gop(hl);
    s.incomplete(hl, size, true);
    s.mini_gop(hl);
    s.cut_short(hl, size - 1);
    s.key();
    s.mini_gop(hl);
    s.mini_gop(hl);
    s.incomplete(hl, size - 1, false);
    return s.pics();
}

// Low delay with a key frame inside the stream; the long-term slot is
// refreshed twice
std::vector<BasePic> low_delay_stream(uint8_t hl, uint8_t rs, int ld_reduce) {
    ViewZeroStream s(rs, ld_reduce);
    s.key();
    s.low_delay(hl, 150);
    s.key();
    s.low_delay(hl, 140);
    return s.pics();
}

struct ReplayConfig {
    uint8_t num_views;
    PredStructure pred_structure;
    uint8_t hierarchical_levels;  // of the DPB plan
    uint8_t referencing_scheme;
    int base_ref_count;  // MRP reference counts
    int non_base_ref_count;
    bool dep_iv_first;
};

/* References of a picture of view 0: the display times its slots hold,
 * nearest first, capped like the MRP reference count */
std::vector<uint64_t> base_refs(const MultiviewDpbModel& model,
                                const MultiviewConfig& multiview, uint64_t t,
                                int max_refs) {
    std::vector<uint64_t> times;
    for (int s = 0; s < REF_FRAMES; s++) {
        if (!((multiview.vis[0] >> s) & 1) || !model.slot[s].valid)
            continue;
        const uint64_t time = model.slot[s].picture_number;
        if (std::find(times.begin(), times.end(), time) == times.end())
            times.push_back(time);
    }
    std::sort(times.begin(), times.end(), [t](uint64_t a, uint64_t b) {
        const uint64_t dist_a = a > t ? a - t : t - a;
        const uint64_t dist_b = b > t ? b - t : t - b;
        return dist_a != dist_b ? dist_a < dist_b : a < b;
    });
    if (static_cast<int>(times.size()) > max_refs)
        times.resize(max_refs);
    return times;
}

// The model holds what the DPB of the decoder holds, with the same pending
// pictures
void expect_same_dpb(const MultiviewDpbModel& model,
                     const DecoderOutput& decoder) {
    for (int s = 0; s < REF_FRAMES; s++) {
        const int frame = decoder.frame_in_slot(s);
        ASSERT_EQ(frame >= 0, model.slot[s].valid) << "slot " << s;
        if (frame < 0)
            continue;
        ASSERT_EQ(decoder.frame_doh(frame), model.slot[s].picture_number)
            << "slot " << s;
        ASSERT_EQ(decoder.frame_mlayer(frame), model.slot[s].view_id)
            << "slot " << s;
        ASSERT_EQ(decoder.frame_pending(frame), model.slot[s].out_pending)
            << "slot " << s;
    }
}

/* Codes the views > 0 of a view-0 stream with the plan, the decoder-output
 * model, the storage rule, the allocator and the reference builder, and checks
 * every picture against the transcription of the decoder and against the DPB
 * array of picture decision. The structures the functions fill start out as
 * fill bytes. The decisions, with every entry of the reference lists, are
 * appended to digest. */
void replay(const ReplayConfig& c, const std::vector<BasePic>& stream,
            uint8_t fill, std::vector<uint64_t>* digest) {
    const int n = c.num_views;
    MultiviewConfig multiview;
    std::memset(&multiview, fill, sizeof(multiview));
    ASSERT_TRUE(svt_multiview_build_plan(&multiview,
                                         c.num_views,
                                         c.pred_structure,
                                         c.hierarchical_levels,
                                         c.referencing_scheme));
    multiview.max_iv_refs = 2;
    multiview.dep_iv_first = c.dep_iv_first;
    MultiviewDpbModel model;
    std::memset(&model, fill, sizeof(model));
    svt_multiview_dpb_init(&model, c.num_views);
    DpbEntry dpb[REF_FRAMES];
    std::memset(dpb, 0, sizeof(dpb));  // the context is calloc'ed
    DecoderOutput decoder(n);
    uint64_t temporal_unit_decode_order = 0;
    int iv_refs = 0;
    int temporal_refs = 0;
    for (const BasePic& b : stream) {
        SCOPED_TRACE(testing::Message() << "t=" << b.t);
        // View 0: the single-view refresh, inside the base slot set. A
        // picture that is not a reference is stored in the scratch slot.
        uint16_t refresh = 0xFFFF;
        if (!b.key) {
            ASSERT_EQ(0, b.refresh & ~multiview.base_slot_mask);
            refresh = b.refresh;
            if (!b.is_ref) {
                ASSERT_EQ(0, b.refresh);
                ASSERT_GE(multiview.scratch_slot, 0);
                refresh = static_cast<uint16_t>(1 << multiview.scratch_slot);
            }
        }
        const int max_refs =
            b.tl == 0 ? c.base_ref_count : c.non_base_ref_count;
        const std::vector<uint64_t> refs =
            b.key ? std::vector<uint64_t>()
                  : base_refs(model, multiview, b.t, max_refs);
        ASSERT_TRUE(b.key || !refs.empty());
        const uint64_t base_decode_order = temporal_unit_decode_order++ * n;
        const MultiviewDpbPic base = {
            b.t, base_decode_order, 0, b.tl, b.key, b.show, refresh};
        ASSERT_TRUE(svt_multiview_dpb_apply(&model, &base));
        update_pd_dpb(dpb, base);
        ASSERT_TRUE(svt_multiview_dpb_matches(&model, dpb));
        decoder.decode(b.t, 0, b.key, refresh, b.show);
        ASSERT_NO_FATAL_FAILURE(expect_same_dpb(model, decoder));
        digest->push_back(refresh);

        for (int v = 1; v < n; v++) {
            SCOPED_TRACE(testing::Message() << "view " << v);
            const uint8_t view = static_cast<uint8_t>(v);
            MultiviewDepRefs dep_refs;
            std::memset(&dep_refs, fill, sizeof(dep_refs));
            svt_multiview_build_dep_refs(&model,
                                         &multiview,
                                         view,
                                         b.t,
                                         refs.data(),
                                         static_cast<int>(refs.size()),
                                         max_refs,
                                         true,
                                         &dep_refs);
            ASSERT_GE(dep_refs.count, 1);
            ASSERT_LE(dep_refs.count, std::min(max_refs, INTER_REFS_PER_FRAME));
            for (int i = 0; i < dep_refs.count; i++) {
                const int slot = dep_refs.slot[i];
                ASSERT_TRUE((multiview.vis[v] >> slot) & 1) << slot;
                // The slot of the decoder holds the picture
                const int frame = decoder.frame_in_slot(slot);
                ASSERT_GE(frame, 0) << slot;
                ASSERT_EQ(decoder.frame_doh(frame), dep_refs.picture_number[i]);
                ASSERT_EQ(decoder.frame_mlayer(frame), dep_refs.view_id[i]);
                // A lower view at the same time instant, or the view at
                // another time: no diagonal reference
                ASSERT_LE(dep_refs.view_id[i], v);
                if (dep_refs.view_id[i] < v) {
                    ASSERT_EQ(b.t, dep_refs.picture_number[i]);
                    iv_refs++;
                } else {
                    ASSERT_NE(b.t, dep_refs.picture_number[i]);
                    temporal_refs++;
                }
                for (int j = 0; j < i; j++)
                    ASSERT_NE(dep_refs.slot[j], slot);
            }
            // The inter-view reference first, or second after the nearest
            // temporal reference. A lower view of the time instant is always
            // stored (view 0 in a base slot, in the scratch slot or in slot
            // 0), so it is never left out.
            const int iv_index =
                !c.dep_iv_first && dep_refs.view_id[0] == v ? 1 : 0;
            ASSERT_LT(iv_index, dep_refs.count);
            ASSERT_LT(dep_refs.view_id[iv_index], v);
            // Every entry is set: the unused ones repeat the first reference
            for (int i = 0; i < INTER_REFS_PER_FRAME; i++) {
                const int used = i < dep_refs.count ? i : 0;
                ASSERT_EQ(dep_refs.slot[used], dep_refs.slot[i]) << i;
                ASSERT_EQ(dep_refs.view_id[used], dep_refs.view_id[i]) << i;
                ASSERT_EQ(dep_refs.picture_number[used],
                          dep_refs.picture_number[i])
                    << i;
                digest->push_back(dep_refs.slot[i]);
                digest->push_back(dep_refs.view_id[i]);
                digest->push_back(dep_refs.picture_number[i]);
            }
            digest->push_back(dep_refs.count);

            bool is_ref = false;
            bool iv_ref = false;
            const int slot = svt_multiview_dep_storage(
                &model, &multiview, view, b.is_ref, &is_ref, &iv_ref);
            // A dependent picture of a reference instant always finds a slot
            ASSERT_EQ(b.is_ref, is_ref);
            ASSERT_EQ(!b.is_ref && slot >= 0, iv_ref);
            if (slot >= 0) {
                ASSERT_TRUE(((pool_mask(multiview, v) >> slot) & 1) ||
                            slot == multiview.scratch_slot)
                    << slot;
            }
            const uint16_t dep_refresh =
                slot >= 0 ? static_cast<uint16_t>(1 << slot) : 0;
            const MultiviewDpbPic dep = {b.t,
                                         base_decode_order + v,
                                         view,
                                         b.tl,
                                         false,
                                         b.show,
                                         dep_refresh};
            ASSERT_TRUE(svt_multiview_dpb_apply(&model, &dep));
            update_pd_dpb(dpb, dep);
            ASSERT_TRUE(svt_multiview_dpb_matches(&model, dpb));
            decoder.decode(b.t, v, false, dep_refresh, b.show);
            ASSERT_NO_FATAL_FAILURE(expect_same_dpb(model, decoder));
            digest->push_back(slot + 1);
        }
    }
    decoder.flush();
    ASSERT_TRUE(decoder.errors().empty()) << decoder.errors()[0];
    ASSERT_EQ(0, decoder.evictions());
    // Every frame is output once, in the order of num_views * display time +
    // view: the display order hint of every layer strictly increases
    const std::vector<int>& out = decoder.output_frames();
    ASSERT_EQ(decoder.frame_count(), static_cast<int>(out.size()));
    std::vector<bool> output(out.size(), false);
    std::vector<int64_t> last_doh(n, -1);
    for (size_t i = 0; i < out.size(); i++) {
        ASSERT_FALSE(output[out[i]]) << "frame " << out[i];
        output[out[i]] = true;
        if (i) {
            ASSERT_LT(decoder.output_order(out[i - 1]),
                      decoder.output_order(out[i]));
        }
        const int layer = decoder.frame_mlayer(out[i]);
        ASSERT_LT(last_doh[layer],
                  static_cast<int64_t>(decoder.frame_doh(out[i])));
        last_doh[layer] = static_cast<int64_t>(decoder.frame_doh(out[i]));
    }
    EXPECT_GT(iv_refs, 0);
    // With one reference per picture, the inter-view reference is the only one
    if (std::max(c.base_ref_count, c.non_base_ref_count) > 1) {
        EXPECT_GT(temporal_refs, 0);
    } else {
        EXPECT_EQ(0, temporal_refs);
    }
}

/* Random access, 2 to 4 views, at the hierarchies 1 to 5 capped to the plans:
 * M3 (referencing scheme 1, 7 references), M8 (scheme 0, 5 references) and
 * fewer references with the temporal reference first. The decisions do not
 * depend on what the structures the functions fill held before (zero and
 * 0xFF fills). */
TEST(MultiviewReplayTest, RandomAccess) {
    const struct {
        uint8_t referencing_scheme;
        int base_ref_count;
        int non_base_ref_count;
        bool dep_iv_first;
    } mrp[] = {{1, 7, 7, true}, {0, 5, 5, true}, {0, 4, 2, false}};
    for (uint8_t n = 2; n <= 4; n++) {
        for (const auto& m : mrp) {
            for (uint8_t hl = 1; hl <= 5; hl++) {
                const uint8_t levels = svt_multiview_cap_hierarchy(
                    n, RANDOM_ACCESS, hl, m.referencing_scheme);
                SCOPED_TRACE(testing::Message()
                             << "N=" << static_cast<int>(n)
                             << " rs=" << static_cast<int>(m.referencing_scheme)
                             << " refs=" << m.non_base_ref_count
                             << " hl=" << static_cast<int>(levels));
                const ReplayConfig c = {n,
                                        RANDOM_ACCESS,
                                        levels,
                                        m.referencing_scheme,
                                        m.base_ref_count,
                                        m.non_base_ref_count,
                                        m.dep_iv_first};
                const std::vector<BasePic> stream =
                    random_access_stream(levels, m.referencing_scheme);
                std::vector<uint64_t> zero_fill;
                std::vector<uint64_t> ff_fill;
                replay(c, stream, 0x00, &zero_fill);
                if (HasFatalFailure())
                    return;
                replay(c, stream, 0xFF, &ff_fill);
                EXPECT_EQ(zero_fill, ff_fill);
            }
        }
    }
}

/* Low delay, 2 to 8 views, 1 to 5 levels: M3 (referencing scheme 1), M8
 * (scheme 0), the buffer release masks of 4 and 2 references, and one
 * reference with the temporal reference first (M10 and up). The decisions do
 * not depend on what the structures the functions fill held before. */
TEST(MultiviewReplayTest, LowDelay) {
    const struct {
        uint8_t referencing_scheme;
        int base_ref_count;
        int non_base_ref_count;
        int ld_reduce_ref_buffs;
        bool dep_iv_first;
    } mrp[] = {{1, 7, 7, 0, true},
               {0, 5, 5, 0, true},
               {0, 4, 4, 1, true},
               {0, 2, 2, 2, true},
               {0, 1, 1, 2, false}};
    for (uint8_t n = 2; n <= SVT_AV2_MAX_NUM_VIEWS; n++) {
        for (const auto& m : mrp) {
            for (uint8_t hl = 1; hl <= 5; hl++) {
                SCOPED_TRACE(testing::Message()
                             << "N=" << static_cast<int>(n)
                             << " rs=" << static_cast<int>(m.referencing_scheme)
                             << " refs=" << m.non_base_ref_count
                             << " ld_reduce=" << m.ld_reduce_ref_buffs
                             << " hl=" << static_cast<int>(hl));
                const ReplayConfig c = {n,
                                        LOW_DELAY,
                                        hl,
                                        m.referencing_scheme,
                                        m.base_ref_count,
                                        m.non_base_ref_count,
                                        m.dep_iv_first};
                const std::vector<BasePic> stream = low_delay_stream(
                    hl, m.referencing_scheme, m.ld_reduce_ref_buffs);
                std::vector<uint64_t> zero_fill;
                std::vector<uint64_t> ff_fill;
                replay(c, stream, 0x00, &zero_fill);
                if (HasFatalFailure())
                    return;
                replay(c, stream, 0xFF, &ff_fill);
                EXPECT_EQ(zero_fill, ff_fill);
            }
        }
    }
}

}  // namespace
