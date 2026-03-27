/*
 * Copyright(c) 2019 Intel Corporation
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

/*
 * AVM/AV2 OBU construction — ported from avm-a/av2/encoder/bitstream.c
 *
 * AVM OBU header byte layout (1 byte, base layer):
 *   bit 7:     obu_header_extension_flag  (0 for base layer — no mlayer/tlayer ext)
 *   bits 6-2:  obu_type                   (5-bit field — wider than AV1's 4-bit)
 *   bits 1-0:  obu_temporal               (TLAYER_BITS = 2, temporal layer id)
 *
 * Wire format — Annex B (what avm_read_obu_header_and_size expects):
 *   [ULEB128(obu_header_size + obu_payload_size)][OBU_HEADER][payload]
 *
 *   The AVM encoder writes Section 5 internally then calls
 *   av2_convert_sect5obus_to_annexb() before emitting packets.
 *   SVT2 produces Annex B directly via obu_mem_move_avm() +
 *   write_uleb_obu_size_avm() which shift the entire OBU content
 *   (header + payload) right and prepend the ULEB at data[0].
 *
 * Key structural differences from AV1:
 *   - No forbidden bit, no obu_has_payload_length_field bit
 *   - Frame header is embedded INSIDE the tile-group OBU payload (not a separate OBU)
 *   - KEY_FRAME  → OBU_CLOSED_LOOP_KEY    (type = 4)
 *   - inter frame → OBU_REGULAR_TILE_GROUP (type = 7)
 */

#include "avm_bitstream.h"

#include "entropy_coding.h" /* AomWriteBitBuffer, svt_aom_wb_*, Bitstream, scs, pcs types */
#include "avm/avm_integer.h" /* avm_uleb_encode, avm_uleb_size_in_bytes */
#include "avm_compat/avm_dsp/bitwriter_buffer.h" /* struct avm_write_bit_buffer, avm_wb_*  */
#include "Av2SequenceHeader.h"

#include <string.h> /* memmove */
#include <assert.h>

/* Variable-width little-endian store — same as entropy_coding.c static */
static void avm_mem_put_varsize(uint8_t* const dst, const int sz, const int val) {
    switch (sz) {
    case 1:
        dst[0] = (uint8_t)(val & 0xff);
        break;
    case 2:
        mem_put_le16(dst, val);
        break;
    case 3:
        mem_put_le24(dst, val);
        break;
    case 4:
        mem_put_le32(dst, val);
        break;
    default:
        assert(0 && "avm_mem_put_varsize: invalid size");
        break;
    }
}

/*
 * Write the 1-byte AVM OBU header.
 * Returns 1 (base layer, no extension byte needed).
 */
static uint32_t write_obu_header_avm(ObuType obu_type, int temporal_id, uint8_t* const dst) {
    AomWriteBitBuffer wb = {dst, 0};
    svt_aom_wb_write_literal(&wb, 0, 1); /* ext_flag = 0 (base layer) */
    svt_aom_wb_write_literal(&wb, (int32_t)obu_type, 5); /* 5-bit AVM type field      */
    svt_aom_wb_write_literal(&wb, temporal_id & 0x3, 2); /* 2-bit temporal layer      */
    return svt_aom_wb_bytes_written(&wb); /* always 1 for base layer   */
}

/*
 * Write ULEB128(obu_header_size + obu_payload_size) at dest[0].
 *
 * Annex B format: ULEB encodes total OBU size INCLUDING the header bytes,
 * and is placed BEFORE the OBU header byte.
 * (contrast with AV1/Section-5 where ULEB comes after the header and
 *  encodes payload-only size)
 */
static int32_t write_uleb_obu_size_avm(uint32_t obu_header_size, uint32_t obu_payload_size, uint8_t* dest) {
    const uint32_t obu_size       = obu_header_size + obu_payload_size; /* total, including header */
    size_t         coded_obu_size = 0;
    if (avm_uleb_encode(obu_size, sizeof(obu_size), dest /* at data[0] */, &coded_obu_size) != 0) {
        return SVT_AOM_CODEC_ERROR;
    }
    return SVT_AOM_CODEC_OK;
}

/*
 * Shift the OBU header+payload right to make room for the ULEB128 at data[0].
 * Returns length_field_size (number of ULEB128 bytes prepended).
 *
 * Before: [HDR][payload]
 * After:  [gap][HDR][payload]   ← gap = length_field_size bytes at data[0]
 * Then write_uleb_obu_size_avm fills the gap.
 * Final:  [ULEB(hdr+payload)][HDR][payload]  — Annex B format
 */
static size_t obu_mem_move_avm(uint32_t obu_header_size, uint32_t obu_payload_size, uint8_t* data) {
    const uint32_t obu_size          = obu_header_size + obu_payload_size;
    const size_t   length_field_size = avm_uleb_size_in_bytes(obu_size);
    /* shift the ENTIRE OBU content (header + payload) right by length_field_size */
    memmove(data + length_field_size, data, obu_size);
    return length_field_size;
}

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */

/*
 * svt_avm_encode_td — 2-byte AVM Temporal Delimiter OBU.
 * Byte 0: [ext=0 | type=OBU_TEMPORAL_DELIMITER(2) | temporal=0] = 0x08
 * Byte 1: 0x00  (zero-payload ULEB128)
 */
EbErrorType svt_avm_encode_td(uint8_t* output_bitstream_ptr) {
    assert(output_bitstream_ptr != NULL);
    output_bitstream_ptr[0] = 0x01; // ULEB128(1) — size = 1 byte (header only, no payload)
    output_bitstream_ptr[1] = 0x08;
    return EB_ErrorNone;
}

/* =========================================================================
 * AV2 sequence header OBU writer
 * Ported from avm-a/av2/encoder/bitstream.c
 * ========================================================================= */

/* ---- chroma format helpers ---- */
static int av2_get_chroma_format_idc_helper(int subsampling_x, int subsampling_y, int monochrome) {
    if (monochrome) {
        return 0; /* CHROMA_FORMAT_400 */
    }
    if (subsampling_x == 1 && subsampling_y == 1) {
        return 0; /* CHROMA_FORMAT_420 */
    }
    if (subsampling_x == 1 && subsampling_y == 0) {
        return 1; /* CHROMA_FORMAT_422 */
    }
    return 2; /* CHROMA_FORMAT_444 */
}

static int av2_get_index_from_bitdepth_helper(int bit_depth) {
    switch (bit_depth) {
    case 10:
        return 0; /* AVM_BITDEPTH_0 */
    case 8:
        return 1; /* AVM_BITDEPTH_1 */
    case 12:
        return 2; /* AVM_BITDEPTH_2 */
    default:
        assert(0 && "unsupported bit_depth");
        return -1;
    }
}

/* ---- ceil_log2 (only needed for max_mlayer_id > 0 path) ---- */
static int av2_seq_ceil_log2(int n) {
    int r = 0;
    while ((1 << r) < n) {
        r++;
    }
    return r;
}

/* ---- trailing bits ---- */
static void av2_add_trailing_bits(struct avm_write_bit_buffer* wb) {
    if (avm_wb_is_byte_aligned(wb)) {
        avm_wb_write_literal(wb, 0x80, 8);
    } else {
        avm_wb_write_bit(wb, 1);
    }
}

/* ---- segmentation helpers (used only when feature_enabled != 0) ---- */
static int av2_seg_feature_data_max_helper(int feature) {
    /* AVM seg_feature_data_max = { MAXQ=255, 0, 0 } */
    return feature == 0 ? 255 : 0;
}

static int av2_is_segfeature_signed_helper(int feature) {
    /* AVM seg_feature_data_signed = { 1, 0, 0 } */
    return feature == 0;
}

static unsigned int av2_get_unsigned_bits_helper(unsigned int n) {
    unsigned int bits = 0;
    while (n) {
        n >>= 1;
        bits++;
    }
    return bits;
}

/* ---- profile & level ---- */
static void write_profile(BITSTREAM_PROFILE profile, struct avm_write_bit_buffer* wb) {
    avm_wb_write_literal(wb, (int)profile, AV2_PROFILE_BITS);
}

static void write_bitstream_level(AV2_LEVEL seq_level_idx, struct avm_write_bit_buffer* wb) {
    avm_wb_write_literal(wb, (int)seq_level_idx, AV2_LEVEL_BITS);
}

/* ---- chroma format + bitdepth ---- */
static void write_seq_chroma_format(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    uint32_t idc = (uint32_t)av2_get_chroma_format_idc_helper(
        seq_params->subsampling_x, seq_params->subsampling_y, seq_params->monochrome);
    avm_wb_write_uvlc(wb, idc);
}

static void write_bitdepth(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    int idx = av2_get_index_from_bitdepth_helper(seq_params->bit_depth);
    assert(idx >= 0);
    avm_wb_write_uvlc(wb, (uint32_t)idx);
}

static void write_chroma_format_bitdepth(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    write_seq_chroma_format(seq_params, wb);
    write_bitdepth(seq_params, wb);
}

/* ---- conformance window ---- */
static void av2_write_conformance_window(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    const CropWindow* conf = &seq_params->conf;
    avm_wb_write_bit(wb, conf->conf_win_enabled_flag ? 1 : 0);
    if (conf->conf_win_enabled_flag) {
        avm_wb_write_uvlc(wb, (uint32_t)conf->conf_win_left_offset);
        avm_wb_write_uvlc(wb, (uint32_t)conf->conf_win_right_offset);
        avm_wb_write_uvlc(wb, (uint32_t)conf->conf_win_top_offset);
        avm_wb_write_uvlc(wb, (uint32_t)conf->conf_win_bottom_offset);
    }
}

/* ---- layer dependency ---- */
static void av2_write_tlayer_dependency_info(struct avm_write_bit_buffer* wb, const SequenceHeader* seq) {
    const int max_ml   = seq->max_mlayer_id;
    const int max_tl   = seq->max_tlayer_id;
    const int multi_tl = seq->multi_tlayer_dependency_map_present_flag;
    for (int cm = 0; cm <= max_ml; cm++) {
        for (int ct = 1; ct <= max_tl; ct++) {
            for (int rt = ct; rt >= 0; rt--) {
                if (multi_tl > 0 || cm == 0) {
                    avm_wb_write_bit(wb, seq->tlayer_dependency_map[cm][ct][rt]);
                }
            }
        }
    }
}

static void av2_write_mlayer_dependency_info(struct avm_write_bit_buffer* wb, const SequenceHeader* seq) {
    const int max_ml = seq->max_mlayer_id;
    for (int cm = 1; cm <= max_ml; cm++) {
        for (int rm = cm; rm >= 0; rm--) {
            avm_wb_write_bit(wb, seq->mlayer_dependency_map[cm][rm]);
        }
    }
}

/* ===================================================================
 * Group tool flag functions
 * (mirrors avm-a/av2/encoder/bitstream.c write_sequence_*_group_tool_flags)
 * =================================================================== */

static void write_sb_size(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    //force 64x64 for now
    avm_wb_write_bit(wb, 0);
    avm_wb_write_bit(wb, 0);
}

static void write_sequence_partition_group_tool_flags(const SequenceHeader*        seq_params,
                                                      struct avm_write_bit_buffer* wb) {
    write_sb_size(seq_params, wb);
    if (!seq_params->monochrome) {
        avm_wb_write_bit(wb, seq_params->enable_sdp);
    }
    if (seq_params->enable_sdp) {
        if (seq_params->single_picture_header_flag) {
            assert(!seq_params->enable_extended_sdp);
        } else {
            avm_wb_write_bit(wb, seq_params->enable_extended_sdp);
        }
    }
    avm_wb_write_bit(wb, seq_params->enable_ext_partitions);
    if (seq_params->enable_ext_partitions) {
        avm_wb_write_bit(wb, seq_params->enable_uneven_4way_partitions);
    }
    avm_wb_write_bit(wb, seq_params->max_pb_aspect_ratio_log2_m1 < 2);
    if (seq_params->max_pb_aspect_ratio_log2_m1 < 2) {
        avm_wb_write_bit(wb, seq_params->max_pb_aspect_ratio_log2_m1);
    }
}

static void write_seg_syntax_info(const SegmentationInfoSyntax* seg_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seg_params->allow_seg_info_change);
    const int max_seg_num = seg_params->enable_ext_seg ? AV2_MAX_SEGMENTS : AV2_MAX_SEGMENTS_8;
    for (int i = 0; i < max_seg_num; i++) {
        for (int j = 0; j < AV2_SEG_LVL_MAX; j++) {
            int feature_enabled = (seg_params->feature_mask[i] & (1u << j)) ? 1 : 0;
            avm_wb_write_bit(wb, feature_enabled);
            if (feature_enabled) {
                const int data_max = av2_seg_feature_data_max_helper(j);
                const int data_min = -data_max;
                const int ubits    = (int)av2_get_unsigned_bits_helper((unsigned int)data_max);
                const int seg_data = seg_params->feature_data[i][j];
                const int data     = seg_data < data_min ? data_min : seg_data > data_max ? data_max : seg_data;
                if (av2_is_segfeature_signed_helper(j)) {
                    avm_wb_write_inv_signed_literal(wb, data, ubits);
                } else {
                    avm_wb_write_literal(wb, data, ubits);
                }
            }
        }
    }
}

static void write_sequence_segment_tool_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->enable_ext_seg);
    avm_wb_write_bit(wb, seq_params->seq_seg_info_present_flag);
    if (seq_params->seq_seg_info_present_flag) {
        write_seg_syntax_info(&seq_params->seg_params, wb);
    }
}

static void write_sequence_intra_group_tool_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->enable_intra_dip);
    avm_wb_write_bit(wb, seq_params->enable_intra_edge_filter);
    avm_wb_write_bit(wb, seq_params->enable_mrls);
    avm_wb_write_bit(wb, seq_params->enable_cfl_intra);
    if (!seq_params->monochrome) {
        avm_wb_write_literal(wb, seq_params->cfl_ds_filter_index, 2);
    }
    avm_wb_write_bit(wb, seq_params->enable_mhccp);
    avm_wb_write_bit(wb, seq_params->enable_ibp);
}

static void write_sequence_inter_group_tool_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    if (!seq_params->single_picture_header_flag) {
        int seq_enabled_motion_modes = seq_params->seq_enabled_motion_modes;
        assert((seq_enabled_motion_modes & (1 << AV2_SIMPLE_TRANSLATION)) != 0);
        uint8_t motion_mode_enabled = 0;
        uint8_t warp_delta_enabled  = 0;
        for (int motion_mode = AV2_INTERINTRA; motion_mode < AV2_MOTION_MODES; motion_mode++) {
            int enabled = (seq_enabled_motion_modes & (1 << motion_mode)) ? 1 : 0;
            avm_wb_write_bit(wb, enabled);
            motion_mode_enabled |= (uint8_t)enabled;
            if (motion_mode == AV2_WARP_DELTA && enabled) {
                warp_delta_enabled = 1;
            }
        }
        if (motion_mode_enabled) {
            avm_wb_write_bit(wb, seq_params->seq_frame_motion_modes_present_flag);
        }
        if (warp_delta_enabled) {
            avm_wb_write_bit(wb, seq_params->enable_six_param_warp_delta);
        }
        avm_wb_write_bit(wb, seq_params->enable_masked_compound);
        avm_wb_write_bit(wb, seq_params->order_hint_info.enable_ref_frame_mvs);
        if (seq_params->order_hint_info.enable_ref_frame_mvs) {
            avm_wb_write_bit(wb, seq_params->order_hint_info.reduced_ref_frame_mvs_mode);
        }
        avm_wb_write_literal(wb, seq_params->order_hint_info.order_hint_bits_minus_1, 3);
    }

    avm_wb_write_bit(wb, seq_params->enable_refmvbank);

    const int is_drl_reorder_disable = (seq_params->enable_drl_reorder == DRL_REORDER_DISABLED);
    avm_wb_write_bit(wb, is_drl_reorder_disable);
    if (!is_drl_reorder_disable) {
        avm_wb_write_bit(wb, seq_params->enable_drl_reorder == DRL_REORDER_CONSTRAINT);
    }

    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_explicit_ref_frame_map);
        const int signal_dpb_explicit = (seq_params->ref_frames != 8);
        avm_wb_write_bit(wb, signal_dpb_explicit);
        if (signal_dpb_explicit) {
            avm_wb_write_literal(wb, seq_params->ref_frames - 1, 4);
        }
        avm_wb_write_literal(wb, seq_params->number_of_bits_for_lt_frame_id, 3);
        avm_wb_write_primitive_quniform(wb,
                                        (uint16_t)(AV2_MAX_MAX_DRL_BITS - AV2_MIN_MAX_DRL_BITS + 1),
                                        (uint16_t)(seq_params->def_max_drl_bits - AV2_MIN_MAX_DRL_BITS));
        avm_wb_write_bit(wb, seq_params->allow_frame_max_drl_bits);
    }
    avm_wb_write_primitive_quniform(wb,
                                    (uint16_t)(AV2_MAX_MAX_IBC_DRL_BITS - AV2_MIN_MAX_IBC_DRL_BITS + 1),
                                    (uint16_t)(seq_params->def_max_bvp_drl_bits - AV2_MIN_MAX_IBC_DRL_BITS));
    avm_wb_write_bit(wb, seq_params->allow_frame_max_bvp_drl_bits);

    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_literal(wb, seq_params->num_same_ref_compound, 2);
        avm_wb_write_bit(wb, seq_params->enable_tip != 0);
    }
    if (seq_params->enable_tip) {
        avm_wb_write_bit(wb, seq_params->enable_tip != 1);
        avm_wb_write_bit(wb, seq_params->enable_tip_hole_fill);
    }
    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_mv_traj);
    }
    avm_wb_write_bit(wb, seq_params->enable_bawp);
    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_cwp);
        avm_wb_write_bit(wb, seq_params->enable_imp_msk_bld);
        avm_wb_write_bit(wb, seq_params->enable_lf_sub_pu);
    }
    if (seq_params->enable_tip == 1 && seq_params->enable_lf_sub_pu) {
        avm_wb_write_bit(wb, seq_params->enable_tip_explicit_qp);
    }
    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_literal(wb, seq_params->enable_opfl_refine, 2);
        avm_wb_write_bit(wb, seq_params->enable_refinemv);
    }
    if (seq_params->enable_tip != 0 && (seq_params->enable_opfl_refine != 0 || seq_params->enable_refinemv)) {
        avm_wb_write_bit(wb, seq_params->enable_tip_refinemv);
    }
    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_bru > 0);
        avm_wb_write_bit(wb, seq_params->enable_adaptive_mvd);
        avm_wb_write_bit(wb, seq_params->enable_mvd_sign_derive);
        avm_wb_write_bit(wb, seq_params->enable_flex_mvres);
        avm_wb_write_bit(wb, seq_params->enable_global_motion ? 1 : 0);
        avm_wb_write_bit(wb, seq_params->enable_short_refresh_frame_flags);
    }
}

static void write_sequence_scc_group_tool_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    if (!seq_params->single_picture_header_flag) {
        if (seq_params->force_screen_content_tools == 2) {
            avm_wb_write_bit(wb, 1);
        } else {
            avm_wb_write_bit(wb, 0);
            avm_wb_write_bit(wb, seq_params->force_screen_content_tools);
        }
        if (seq_params->force_screen_content_tools > 0) {
            if (seq_params->force_integer_mv == 2) {
                avm_wb_write_bit(wb, 1);
            } else {
                avm_wb_write_bit(wb, 0);
                avm_wb_write_bit(wb, seq_params->force_integer_mv);
            }
        } else {
            assert(seq_params->force_integer_mv == 2);
        }
    }
}

static void write_sequence_transform_quant_entropy_group_tool_flags(const SequenceHeader*        seq_params,
                                                                    struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->enable_fsc);
    if (!seq_params->enable_fsc) {
        avm_wb_write_bit(wb, seq_params->enable_idtx_intra);
    }
    avm_wb_write_bit(wb, seq_params->enable_ist);
    avm_wb_write_bit(wb, seq_params->enable_inter_ist);
    if (!seq_params->monochrome) {
        avm_wb_write_bit(wb, seq_params->enable_chroma_dctonly);
    }
    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_inter_ddt);
    }
    avm_wb_write_bit(wb, seq_params->reduced_tx_part_set);
    if (!seq_params->monochrome) {
        avm_wb_write_bit(wb, seq_params->enable_cctx);
    }

    int enable_tcq = seq_params->enable_tcq;
    avm_wb_write_bit(wb, enable_tcq != 0);
    if (enable_tcq) {
        int choose_tcq_per_frame = enable_tcq - 1;
        if (seq_params->single_picture_header_flag) {
            assert(!choose_tcq_per_frame);
        } else {
            avm_wb_write_literal(wb, choose_tcq_per_frame, 1);
        }
    }
    if (enable_tcq == TCQ_DISABLE || enable_tcq >= TCQ_8ST_FR) {
        avm_wb_write_bit(wb, seq_params->enable_parity_hiding);
    }

    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_bit(wb, seq_params->enable_avg_cdf);
        if (seq_params->enable_avg_cdf) {
            avm_wb_write_bit(wb, seq_params->avg_cdf_type);
        }
    }

    if (!seq_params->monochrome) {
        avm_wb_write_bit(wb, seq_params->separate_uv_delta_q);
    }

    avm_wb_write_bit(wb, seq_params->equal_ac_dc_q);
    if (!seq_params->equal_ac_dc_q) {
        assert((int)seq_params->base_y_dc_delta_q >= DELTA_DCQUANT_MIN);
        avm_wb_write_unsigned_literal(
            wb, (uint32_t)((int)seq_params->base_y_dc_delta_q - DELTA_DCQUANT_MIN), DELTA_DCQUANT_BITS);
        avm_wb_write_bit(wb, seq_params->y_dc_delta_q_enabled);
    }
    if (!seq_params->monochrome) {
        if (!seq_params->equal_ac_dc_q) {
            assert((int)seq_params->base_uv_dc_delta_q >= DELTA_DCQUANT_MIN);
            avm_wb_write_unsigned_literal(
                wb, (uint32_t)((int)seq_params->base_uv_dc_delta_q - DELTA_DCQUANT_MIN), DELTA_DCQUANT_BITS);
            avm_wb_write_bit(wb, seq_params->uv_dc_delta_q_enabled);
        }
        assert((int)seq_params->base_uv_ac_delta_q >= DELTA_DCQUANT_MIN);
        avm_wb_write_unsigned_literal(
            wb, (uint32_t)((int)seq_params->base_uv_ac_delta_q - DELTA_DCQUANT_MIN), DELTA_DCQUANT_BITS);
        avm_wb_write_bit(wb, seq_params->uv_ac_delta_q_enabled);
    }
}

static void write_sequence_filter_group_tool_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->disable_loopfilters_across_tiles);
    avm_wb_write_bit(wb, seq_params->enable_cdef);
    avm_wb_write_bit(wb, seq_params->enable_gdf);

    // if (seq_params->enable_gdf &&
    //     seq_params->sb_size != AV2_BLOCK_256X256 &&
    //     seq_params->sb_size != AV2_BLOCK_128X128)
    //     avm_wb_write_bit(wb, seq_params->gdf_unit_matches_sb_size);

    avm_wb_write_bit(wb, seq_params->enable_restoration);
    if (seq_params->enable_restoration) {
        for (int i = 1; i < RESTORE_SWITCHABLE_TYPES; ++i) {
            avm_wb_write_bit(wb, (seq_params->lr_tools_disable_mask[0] >> i) & 1);
        }
        const int uv_neq_y = (seq_params->lr_tools_disable_mask[1] !=
                              (seq_params->lr_tools_disable_mask[0] | DEF_UV_LR_TOOLS_DISABLE_MASK));
        avm_wb_write_bit(wb, uv_neq_y);
        if (uv_neq_y) {
            for (int i = 1; i < RESTORE_SWITCHABLE_TYPES; ++i) {
                if (DEF_UV_LR_TOOLS_DISABLE_MASK & (1 << i)) {
                    continue;
                }
                avm_wb_write_bit(wb, (seq_params->lr_tools_disable_mask[1] >> i) & 1);
            }
        }
    }
    avm_wb_write_bit(wb, seq_params->enable_ccso);
    if (seq_params->enable_ccso) {
        avm_wb_write_bit(wb, seq_params->ccso_unit_matches_sb_size);
    }

    if (seq_params->single_picture_header_flag) {
        assert(seq_params->enable_cdef_on_skip_txfm == CDEF_ON_SKIP_TXFM_ADAPTIVE);
    } else {
        const int is_cdef_on_skip_txfm_always_on = (seq_params->enable_cdef_on_skip_txfm ==
                                                    CDEF_ON_SKIP_TXFM_ALWAYS_ON);
        avm_wb_write_bit(wb, is_cdef_on_skip_txfm_always_on);
        if (!is_cdef_on_skip_txfm_always_on) {
            avm_wb_write_bit(wb, seq_params->enable_cdef_on_skip_txfm == CDEF_ON_SKIP_TXFM_DISABLED);
        }
    }
    avm_wb_write_literal(wb, seq_params->df_par_bits_minus2, 2);
}

static void write_sequence_tile_config(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->seq_tile_info_present_flag);
    if (seq_params->seq_tile_info_present_flag) {
        /* write_tile_syntax_info not yet ported — seq_tile_info_present_flag
         * must be 0 in current defaults. */
        assert(0 && "write_tile_syntax_info not yet ported");
    }
}

static void write_sequence_header_flags(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    write_sequence_partition_group_tool_flags(seq_params, wb);
    write_sequence_segment_tool_flags(seq_params, wb);
    write_sequence_intra_group_tool_flags(seq_params, wb);
    write_sequence_inter_group_tool_flags(seq_params, wb);
    write_sequence_scc_group_tool_flags(seq_params, wb);
    write_sequence_transform_quant_entropy_group_tool_flags(seq_params, wb);
    write_sequence_filter_group_tool_flags(seq_params, wb);
    write_sequence_tile_config(seq_params, wb);
}

/*
 * av2_write_sequence_header_obu — write AVM SPS payload into dst.
 * Returns number of bytes written.
 * Mirrors av2_write_sequence_header_obu() in avm-a/av2/encoder/bitstream.c.
 */
static uint32_t av2_write_sequence_header_obu(const SequenceHeader* seq_params, uint8_t* const dst) {
    struct avm_write_bit_buffer wb = {dst, 0};

    avm_wb_write_uvlc(&wb, (uint32_t)seq_params->seq_header_id);
    write_profile(seq_params->seq_profile_idc, &wb);
    avm_wb_write_bit(&wb, seq_params->single_picture_header_flag);

    write_bitstream_level(seq_params->seq_max_level_idx, &wb);
    if (seq_params->seq_max_level_idx >= SEQ_LEVEL_4_0 && !seq_params->single_picture_header_flag) {
        avm_wb_write_bit(&wb, seq_params->seq_tier);
    }
    write_chroma_format_bitdepth(seq_params, &wb);

    if (!seq_params->single_picture_header_flag) {
        avm_wb_write_literal(&wb, seq_params->seq_lcr_id, 3);
        avm_wb_write_bit(&wb, seq_params->still_picture);
        avm_wb_write_literal(&wb, seq_params->max_tlayer_id, 2);
        avm_wb_write_literal(&wb, seq_params->max_mlayer_id, 3);
        if (seq_params->max_mlayer_id > 0) {
            int n = av2_seq_ceil_log2(seq_params->max_mlayer_id + 1);
            avm_wb_write_literal(&wb, seq_params->seq_max_mlayer_cnt - 1, n);
        }
    }

    avm_wb_write_literal(&wb, seq_params->num_bits_width - 1, 4);
    avm_wb_write_literal(&wb, seq_params->num_bits_height - 1, 4);
    avm_wb_write_literal(&wb, seq_params->max_frame_width - 1, seq_params->num_bits_width);
    avm_wb_write_literal(&wb, seq_params->max_frame_height - 1, seq_params->num_bits_height);

    av2_write_conformance_window(seq_params, &wb);

    if (seq_params->single_picture_header_flag) {
        assert(seq_params->decoder_model_info_present_flag == 0);
        assert(seq_params->display_model_info_present_flag == 0);
    } else {
        avm_wb_write_bit(&wb, seq_params->seq_max_display_model_info_present_flag);
        if (seq_params->seq_max_display_model_info_present_flag) {
            avm_wb_write_literal(&wb, seq_params->seq_max_initial_display_delay_minus_1, 4);
        }
        avm_wb_write_bit(&wb, seq_params->decoder_model_info_present_flag);
        if (seq_params->decoder_model_info_present_flag) {
            avm_wb_write_unsigned_literal(&wb, seq_params->decoder_model_info.num_units_in_decoding_tick, 32);
            avm_wb_write_bit(&wb, seq_params->seq_max_decoder_model_present_flag);
            if (seq_params->seq_max_decoder_model_present_flag) {
                avm_wb_write_uvlc(&wb, (uint32_t)seq_params->seq_max_decoder_buffer_delay);
                avm_wb_write_uvlc(&wb, (uint32_t)seq_params->seq_max_encoder_buffer_delay);
                avm_wb_write_bit(&wb, seq_params->seq_max_low_delay_mode_flag);
            }
        }
    }

    if (seq_params->max_mlayer_id > 0) {
        avm_wb_write_bit(&wb, seq_params->mlayer_dependency_present_flag);
        if (seq_params->mlayer_dependency_present_flag) {
            av2_write_mlayer_dependency_info(&wb, seq_params);
        }
    }

    if (seq_params->max_tlayer_id > 0) {
        avm_wb_write_bit(&wb, seq_params->tlayer_dependency_present_flag);
        if (seq_params->tlayer_dependency_present_flag) {
            if (seq_params->max_mlayer_id > 0) {
                avm_wb_write_bit(&wb, seq_params->multi_tlayer_dependency_map_present_flag);
            }
            av2_write_tlayer_dependency_info(&wb, seq_params);
        }
    }

    write_sequence_header_flags(seq_params, &wb);

    avm_wb_write_bit(&wb, seq_params->film_grain_params_present);
    avm_wb_write_bit(&wb, seq_params->seq_extension_present_flag);
    assert(!seq_params->seq_extension_present_flag);
    av2_add_trailing_bits(&wb);

    return avm_wb_bytes_written(&wb);
}

/* =========================================================================
 * av2_fill_sequence_header_defaults — minimal AV2 config per spec.
 * All fields not listed below remain zero (memset).
 * ========================================================================= */
static inline void av2_fill_sequence_header_defaults(SequenceHeader* p) {
    memset(p, 0, sizeof(*p));

    p->seq_profile_idc                         = MAIN_420_10_IP0; /* 0 */
    p->seq_max_level_idx                       = SEQ_LEVEL_2_0; /* 0 */
    p->bit_depth                               = 8;
    p->subsampling_x                           = 1; /* 4:2:0 */
    p->subsampling_y                           = 1;
    p->num_bits_width                          = 8;
    p->num_bits_height                         = 8;
    p->max_frame_width                         = 256;
    p->max_frame_height                        = 256;
    p->sb_size                                 = 255; //NOT USED//AV2_BLOCK_64X64;
    p->ref_frames                              = 8;
    p->order_hint_info.order_hint_bits_minus_1 = 6;
    p->enable_drl_reorder                      = (uint8_t)DRL_REORDER_ALWAYS; /* 2 */
    p->def_max_drl_bits                        = 3;
    p->def_max_bvp_drl_bits                    = 3;
    p->num_same_ref_compound                   = 2;
    p->force_screen_content_tools              = 2; /* adaptive */
    p->force_integer_mv                        = 2; /* adaptive */
    //p->seq_seg_info_present_flag                = 1;
    p->enable_intra_edge_filter         = 1;
    p->cfl_ds_filter_index              = 2;
    p->max_pb_aspect_ratio_log2_m1      = 2;
    p->enable_cdef_on_skip_txfm         = (uint8_t)CDEF_ON_SKIP_TXFM_ALWAYS_ON;
    p->df_par_bits_minus2               = 1;
    p->equal_ac_dc_q                    = 1;
    p->enable_short_refresh_frame_flags = 1;
    p->number_of_bits_for_lt_frame_id   = 3;
    /* SIMPLE_TRANSLATION must be set to pass the assert in
     * write_sequence_inter_group_tool_flags; all other modes remain off. */
    p->seq_enabled_motion_modes = (1 << AV2_SIMPLE_TRANSLATION);
}

/*
 * svt_avm_encode_sps — AVM Sequence Header OBU.
 * Writes a fully formed AV2 SPS using av2_fill_sequence_header_defaults()
 * and av2_write_sequence_header_obu() ported from avm-a/av2/encoder/bitstream.c.
 */
EbErrorType svt_avm_encode_sps(Bitstream* bitstream_ptr, SequenceControlSet* scs) {
    (void)scs; /* reserved for future SCS-driven parameter overrides */

    OutputBitstreamUnit* output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    uint8_t*             data                 = output_bitstream_ptr->buffer_av1;

    const uint32_t obu_header_size = write_obu_header_avm(OBU_SEQUENCE_HEADER, 0, data);

    /* Build and write the AV2 sequence header payload */
    SequenceHeader seq_params;
    av2_fill_sequence_header_defaults(&seq_params);
    const uint32_t obu_payload_size = av2_write_sequence_header_obu(&seq_params, data + obu_header_size);

    const size_t length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data);

    data += obu_header_size + obu_payload_size + length_field_size;
    output_bitstream_ptr->buffer_av1 = data;
    return EB_ErrorNone;
}

/*
 * svt_avm_write_frame_obu — AVM tile-group OBU for key and inter frames.
 *
 * Frame type dispatch:
 *   KEY_FRAME  → OBU_CLOSED_LOOP_KEY    (4)
 *   other      → OBU_REGULAR_TILE_GROUP (7)
 *
 * TODO: Prepend write_tilegroup_header_avm() before the tile data:
 *         - first_tile_group_in_frame (1 bit)
 *         - write_uncompressed_header_avm() for CLK (frame size, QP, refresh_flags, …)
 *         - tile_start_and_end_present_flag + tile indices
 *         - byte alignment
 *       Until that is ported, the OBU payload contains only raw tile entropy data,
 *       which is enough for the encoder to produce output without crashing.
 */
EbErrorType svt_avm_write_frame_obu(Bitstream* bitstream_ptr, SequenceControlSet* scs, PictureControlSet* pcs,
                                    uint8_t show_existing) {
    (void)scs; /* will be used by write_uncompressed_header_avm when ported */

    OutputBitstreamUnit*     output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    PictureParentControlSet* ppcs                 = pcs->ppcs;
    Av1Common* const         cm                   = ppcs->av1_cm;
    const uint16_t           tile_cnt             = cm->tiles_info.tile_rows * cm->tiles_info.tile_cols;
    uint8_t*                 data                 = output_bitstream_ptr->buffer_av1;
    FrameHeader*             frm_hdr              = &ppcs->frm_hdr;

    /* Select AVM OBU type based on frame type */
    const ObuType obu_type = (frm_hdr->frame_type == KEY_FRAME) ? OBU_CLOSED_LOOP_KEY : OBU_REGULAR_TILE_GROUP;

    const uint32_t obu_header_size = write_obu_header_avm(obu_type, 0, data);
    int32_t        curr_data_size  = (int32_t)obu_header_size;

    /* TODO: curr_data_size += write_tilegroup_header_avm(scs, ppcs, data + curr_data_size,
     *                                                     obu_type, &saved_wb); */

    if (!show_existing) {
        for (int tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
            const int32_t tile_size       = pcs->ec_info[tile_idx]->ec->ec_writer.pos;
            uint8_t       tile_size_bytes = 0;

            if (tile_idx != tile_cnt - 1 && tile_cnt > 1) {
                /* Write tile size prefix for all tiles except the last */
                tile_size_bytes = pcs->tile_size_bytes_minus_1 + 1;
                avm_mem_put_varsize(data + curr_data_size, tile_size_bytes, tile_size - 1);
            }

            OutputBitstreamUnit* ec_output_bitstream_ptr =
                (OutputBitstreamUnit*)pcs->ec_info[tile_idx]->ec->ec_output_bitstream_ptr;

            /* Grow the OBU buffer if needed */
            const uint32_t data_size = (uint32_t)tile_size + (uint32_t)curr_data_size + tile_size_bytes +
                10 /* max ULEB128 length_field_size */ +
                (uint32_t)(output_bitstream_ptr->buffer_av1 - output_bitstream_ptr->buffer_begin_av1);

            if (output_bitstream_ptr->size < data_size) {
                svt_realloc_output_bitstream_unit(output_bitstream_ptr, data_size + 1);
                data = output_bitstream_ptr->buffer_av1;
            }

            svt_memcpy(data + curr_data_size + tile_size_bytes, ec_output_bitstream_ptr->buffer_begin_av1, tile_size);
            curr_data_size += tile_size + tile_size_bytes;
        }
    }

    const uint32_t obu_payload_size  = (uint32_t)curr_data_size - obu_header_size;
    const size_t   length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data);

    curr_data_size += (int32_t)length_field_size;
    data += curr_data_size;

    output_bitstream_ptr->buffer_av1 = data;
    return EB_ErrorNone;
}
