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
 * The frame OBUs of an embedded layer > 0 (multi-view) set the extension flag and add an
 * extension byte: obu_mlayer_id (bits 7-5) and obu_xlayer_id (bits 4-0, always 0).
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
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/cdef.h" // CDEF_STRENGTH_BITS for encode_cdef
#include "avm_compat/av2/common/tile_common.h"
#include "avm_compat/av2/common/quant_common.h"
#include "avm_compat/av2/common/ccso.h"
#include "avm_compat/av2/common/gdf.h"
#include "avm_compat/av2/common/pc_wiener_filters.h"
#include "avm_compat/av2/common/common.h"
#include "avm_compat/av2/common/txb_common.h"
#include "../avm_ports/bitops.h"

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

void av2_write_tx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, TX_TYPE tx_type, TX_SIZE tx_size,
                       avm_writer* w, const int plane, const int eob, const int dc_skip) {
    if (plane != PLANE_TYPE_Y || dc_skip) {
        return;
    }
    MB_MODE_INFO*   mbmi = xd->mi[0];
    PREDICTION_MODE intra_dir;
    intra_dir                          = get_intra_mode(mbmi, AVM_PLANE_Y);
    const FeatureFlags* const features = &cm->features;
    const int                 is_inter = is_inter_block(mbmi, xd->tree_type);
    if (xd->lossless[mbmi->segment_id]) {
        if (is_inter && tx_size == TX_4X4) {
            int lossless_inter_tx_type = tx_type.primary_tx == IDTX;
            avm_write_symbol(w, lossless_inter_tx_type, xd->tile_ctx->lossless_inter_tx_type_cdf, 2);
        }
        return;
    }
    if (mbmi->fsc_mode[xd->tree_type == CHROMA_PART]) {
        assert(!is_inter);
        return;
    }
    if (get_ext_tx_types(tx_size, is_inter, features->reduced_tx_set_used) > 1 &&
        !mbmi->skip_txfm[xd->tree_type == CHROMA_PART] &&
        !segfeature_active(&cm->seg, mbmi->segment_id, SEG_LVL_SKIP)) {
        FRAME_CONTEXT*  ec_ctx         = xd->tile_ctx;
        const TX_SIZE   tx_size_sqr_up = txsize_sqr_up_map[tx_size];
        const TX_SIZE   square_tx_size = txsize_sqr_map[tx_size];
        const TxSetType tx_set_type    = av2_get_ext_tx_set_type(tx_size, is_inter, features->reduced_tx_set_used);
        const int       eset           = get_ext_tx_set(tx_size, is_inter, features->reduced_tx_set_used);
        // eset == 0 should correspond to a set with only DCT_DCT and there
        // is no need to send the tx_type
        assert(eset > 0);
        const int size_info = av2_size_class[tx_size];
        if (!is_inter) {
            assert(av2_ext_tx_used[tx_set_type][tx_type.primary_tx]);
        }

        if (is_inter) {
            const int eob_tx_ctx = get_lp2tx_ctx(tx_size, get_txb_bwl(tx_size), eob);
            if (tx_set_type != EXT_TX_SET_LONG_SIDE_64 && tx_set_type != EXT_TX_SET_LONG_SIDE_32) {
                int tx_type_idx = av2_ext_tx_ind[tx_set_type][tx_type.primary_tx];
                if (eset == 1 || eset == 2) {
                    int tx_set = tx_type_idx < INTER_TX_TYPE_INDEX_COUNT ? 0 : 1;
                    avm_write_symbol(w, tx_set, ec_ctx->inter_tx_type_set[eset - 1][eob_tx_ctx][square_tx_size], 2);
                    if (tx_set == 0) {
                        avm_write_symbol(
                            w, tx_type_idx, ec_ctx->inter_tx_type_idx[eset - 1][eob_tx_ctx], INTER_TX_TYPE_INDEX_COUNT);
                    } else {
                        (eset == 1) ? avm_write_symbol(w,
                                                       tx_type_idx - INTER_TX_TYPE_INDEX_COUNT,
                                                       ec_ctx->inter_tx_type_offset_1[eob_tx_ctx],
                                                       INTER_TX_TYPE_OFFSET1_COUNT)
                                    : avm_write_symbol(w,
                                                       tx_type_idx - INTER_TX_TYPE_INDEX_COUNT,
                                                       ec_ctx->inter_tx_type_offset_2[eob_tx_ctx],
                                                       INTER_TX_TYPE_OFFSET2_COUNT);
                    }
                } else {
                    avm_write_symbol(w,
                                     tx_type_idx,
                                     ec_ctx->inter_ext_tx_cdf[eset][eob_tx_ctx][square_tx_size],
                                     av2_num_ext_tx_set[tx_set_type]);
                }
            } else {
                bool is_long_side_dct = is_dct_type(tx_size, tx_type.primary_tx);
                if (tx_size_sqr_up == TX_32X32) {
                    avm_write_symbol(w, is_long_side_dct, ec_ctx->tx_ext_32_cdf[is_inter], 2);
                }
                int tx_type_idx = get_idx_from_txtype_for_large_txfm(
                    tx_set_type,
                    tx_type.primary_tx,
                    is_long_side_dct); // 0: DCT_DCT, 1: ADST, 2: FLIPADST,
                // 3: Identity

                avm_write_symbol(w, tx_type_idx, ec_ctx->inter_ext_tx_short_side_cdf[eob_tx_ctx][square_tx_size], 4);
            }
        } else {
            if (cm->features.reduced_tx_set_used == 2) {
                assert(tx_type.primary_tx == DCT_DCT);
                return;
            }
            if (tx_set_type != EXT_TX_SET_LONG_SIDE_64 && tx_set_type != EXT_TX_SET_LONG_SIDE_32) {
                avm_write_symbol(
                    w,
                    av2_tx_type_to_idx(tx_type.primary_tx, tx_set_type, intra_dir, size_info),
                    ec_ctx->intra_ext_tx_cdf[eset + (features->reduced_tx_set_used ? 1 : 0)][square_tx_size],
                    features->reduced_tx_set_used ? av2_num_reduced_tx_set[features->reduced_tx_set_used - 1]
                                                  : av2_num_ext_tx_set_intra[tx_set_type]);
            } else {
                int is_long_side_dct = is_dct_type(tx_size, tx_type.primary_tx);
                if (tx_size_sqr_up == TX_32X32) {
                    avm_write_symbol(w, is_long_side_dct, ec_ctx->tx_ext_32_cdf[is_inter], 2);
                }

                int tx_type_idx = get_idx_from_txtype_for_large_txfm(
                    tx_set_type,
                    tx_type.primary_tx,
                    is_long_side_dct); // 0: DCT_DCT, 1: ADST, 2: FLIPADST,
                // 3: Identity
                avm_write_symbol(w, tx_type_idx, ec_ctx->intra_ext_tx_short_side_cdf[square_tx_size], 4);
            }
        }
    }
}

void av2_write_cctx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, CctxType cctx_type, TX_SIZE tx_size,
                         avm_writer* w) {
    MB_MODE_INFO* mbmi = xd->mi[0];
    assert(xd->is_chroma_ref);
    if (!mbmi->skip_txfm[xd->tree_type == CHROMA_PART] &&
        !segfeature_active(&cm->seg, mbmi->segment_id, SEG_LVL_SKIP)) {
        FRAME_CONTEXT* ec_ctx = xd->tile_ctx;
        (void)tx_size;
        avm_write_symbol(w, cctx_type, ec_ctx->cctx_type_cdf, CCTX_TYPES);
    }
}

/*
 * Write the AVM OBU header: 1 byte, followed by the extension byte for an OBU of an embedded layer > 0.
 * Mirrors av2_write_obu_header() in AVM v1.0.0 av2/encoder/bitstream.c, with extended layer 0 (the only one coded):
 * the layer byte (mlayer f(3), xlayer f(5)) is written when it is not 0, except for the temporal delimiter and the
 * multi-stream decoder operation, which belong to the global extended layer.
 * Returns the header size, 1 or 2 bytes.
 */
static uint32_t write_obu_header_avm(ObuType obu_type, int temporal_id, int mlayer_id, uint8_t* const dst) {
    const int obu_layer = mlayer_id << XLAYER_BITS; /* xlayer 0 */
    const int global    = obu_type == OBU_TEMPORAL_DELIMITER || obu_type == OBU_MULTI_STREAM_DECODER_OPERATION;
    assert(mlayer_id >= 0 && mlayer_id < MAX_NUM_MLAYERS);
    assert(IMPLIES(global, obu_layer == 0));
    const int ext_flag = !global && obu_layer != 0;

    struct avm_write_bit_buffer wb = {dst, 0};
    avm_wb_write_literal(&wb, ext_flag, 1); /* obu_header_extension_flag */
    avm_wb_write_literal(&wb, (int32_t)obu_type, 5); /* 5-bit AVM type field      */
    avm_wb_write_literal(&wb, temporal_id & 0x3, 2); /* 2-bit temporal layer      */
    if (ext_flag) {
        avm_wb_write_literal(&wb, obu_layer, 8); /* obu_mlayer_id, obu_xlayer_id */
    }
    return avm_wb_bytes_written(&wb);
}

uint32_t svt_avm_obu_header_bytes(ObuType obu_type, int temporal_id, int mlayer_id, uint8_t* dst) {
    return write_obu_header_avm(obu_type, temporal_id, mlayer_id, dst);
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
SvtErrorType svt_avm_encode_td(uint8_t* output_bitstream_ptr) {
    assert(output_bitstream_ptr != NULL);
    output_bitstream_ptr[0] = 0x01; // ULEB128(1) — size = 1 byte (header only, no payload)
    output_bitstream_ptr[1] = 0x08;
    return SVT_ErrorNone;
}

/* =========================================================================
 * AV2 sequence header OBU writer
 * Ported from avm-a/av2/encoder/bitstream.c
 * ========================================================================= */

/* ---- chroma format helpers ---- */
static int av2_get_chroma_format_idc_helper(int subsampling_x, int subsampling_y, int monochrome) {
    if (monochrome) {
        return CHROMA_FORMAT_400;
    }
    if (subsampling_x == 1 && subsampling_y == 1) {
        return CHROMA_FORMAT_420;
    }
    if (subsampling_x == 1 && subsampling_y == 0) {
        return CHROMA_FORMAT_422;
    }
    assert(subsampling_x == 0 && subsampling_y == 0);
    return CHROMA_FORMAT_444;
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
    assert(profile >= 0 && profile < MAX_PROFILES && !(profile >= RESERVED_PROFILES_START && profile < CONFIGURABLE));
    avm_wb_write_literal(wb, (int)profile, PROFILE_BITS);
}

static void write_bitstream_level(AV2_LEVEL seq_level_idx, struct avm_write_bit_buffer* wb) {
    assert(is_valid_seq_level_idx(seq_level_idx));
    avm_wb_write_literal(wb, (int)seq_level_idx, LEVEL_BITS);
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
    assert(seq_params->mib_size == mi_size_wide[seq_params->sb_size]);
    assert(seq_params->mib_size == 1 << seq_params->mib_size_log2);

    assert(seq_params->sb_size == BLOCK_256X256 || seq_params->sb_size == BLOCK_128X128 ||
           seq_params->sb_size == BLOCK_64X64);
    const bool is_256 = seq_params->sb_size == BLOCK_256X256;
    avm_wb_write_bit(wb, is_256);
    if (is_256) {
        return;
    }
    avm_wb_write_bit(wb, seq_params->sb_size == BLOCK_128X128);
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
    const int max_seg_num = seg_params->enable_ext_seg ? MAX_SEGMENTS : MAX_SEGMENTS_8;
    for (int i = 0; i < max_seg_num; i++) {
        for (int j = 0; j < SEG_LVL_MAX; j++) {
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
        assert((seq_enabled_motion_modes & (1 << SIMPLE_TRANSLATION)) != 0);
        uint8_t motion_mode_enabled = 0;
        uint8_t warp_delta_enabled  = 0;
        for (int motion_mode = INTERINTRA; motion_mode < MOTION_MODES; motion_mode++) {
            int enabled = (seq_enabled_motion_modes & (1 << motion_mode)) ? 1 : 0;
            avm_wb_write_bit(wb, enabled);
            motion_mode_enabled |= (uint8_t)enabled;
            if (motion_mode == WARP_DELTA && enabled) {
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
        avm_wb_write_literal(wb, seq_params->order_hint_info.order_hint_bits_minus_1, 4);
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
                                        (uint16_t)(MAX_MAX_DRL_BITS - MIN_MAX_DRL_BITS + 1),
                                        (uint16_t)(seq_params->def_max_drl_bits - MIN_MAX_DRL_BITS));
        avm_wb_write_bit(wb, seq_params->allow_frame_max_drl_bits);
    }
    avm_wb_write_primitive_quniform(wb,
                                    (uint16_t)(MAX_MAX_IBC_DRL_BITS - MIN_MAX_IBC_DRL_BITS + 1),
                                    (uint16_t)(seq_params->def_max_bvp_drl_bits - MIN_MAX_IBC_DRL_BITS));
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

    if (seq_params->single_picture_header_flag) {
        assert(seq_params->enable_avg_cdf == 1);
        assert(seq_params->avg_cdf_type == 1);
    } else {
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
    if (seq_params->enable_gdf && seq_params->sb_size != BLOCK_256X256 && seq_params->sb_size != BLOCK_128X128) {
        avm_wb_write_bit(wb, seq_params->gdf_unit_matches_sb_size);
    }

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

/* Forward declaration — defined later at wb_write_uniform. */
static AVM_INLINE void wb_write_uniform(struct avm_write_bit_buffer* wb, int n, int v);

static void write_tile_syntax_info(const TileInfoSyntax* tile_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, tile_params->allow_tile_info_change);
    const CommonTileParams* tiles          = &tile_params->tile_info;
    int                     tile_width_sb  = tiles->sb_cols;
    int                     tile_height_sb = tiles->sb_rows;
    avm_wb_write_bit(wb, tiles->uniform_spacing);

    if (tiles->uniform_spacing) {
        int ones = tiles->log2_cols - tiles->min_log2_cols;
        while (ones--) {
            avm_wb_write_bit(wb, 1);
        }
        if (tiles->log2_cols < tiles->max_log2_cols) {
            avm_wb_write_bit(wb, 0);
        }
        // rows
        ones = tiles->log2_rows - tiles->min_log2_rows;
        while (ones--) {
            avm_wb_write_bit(wb, 1);
        }
        if (tiles->log2_rows < tiles->max_log2_rows) {
            avm_wb_write_bit(wb, 0);
        }
    } else {
        // Explicit tiles with configurable tile widths and heights
        // columns
        for (int i = 0; i < tiles->cols; i++) {
            int size_sb = tiles->col_start_sb[i + 1] - tiles->col_start_sb[i];
            wb_write_uniform(wb, AVMMIN(tile_width_sb, tiles->max_width_sb), size_sb - 1);
            tile_width_sb -= size_sb;
        }
        assert(tile_width_sb == 0);
        // rows
        for (int i = 0; i < tiles->rows; i++) {
            int size_sb = tiles->row_start_sb[i + 1] - tiles->row_start_sb[i];
            wb_write_uniform(wb, AVMMIN(tile_height_sb, tiles->max_height_sb), size_sb - 1);
            tile_height_sb -= size_sb;
        }
        assert(tile_height_sb == 0);
    }
}

static void write_sequence_tile_config(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, seq_params->seq_tile_info_present_flag);
    if (seq_params->seq_tile_info_present_flag) {
        write_tile_syntax_info(&seq_params->tile_params, wb);
    }
}

static void write_sequence_header(const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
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
        avm_wb_write_literal(&wb, seq_params->max_tlayer_id, TLAYER_BITS);
        avm_wb_write_literal(&wb, seq_params->max_mlayer_id, MLAYER_BITS);
        if (seq_params->max_mlayer_id > 0) {
            int n = av2_seq_ceil_log2(seq_params->max_mlayer_id + 1);
            avm_wb_write_literal(&wb, seq_params->seq_max_mlayer_cnt - 1, n);
        }
        avm_wb_write_bit(&wb, seq_params->monotonic_output_order_flag);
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

    write_sequence_header(seq_params, &wb);

    avm_wb_write_bit(&wb, seq_params->film_grain_params_present);
    avm_wb_write_bit(&wb, seq_params->seq_extension_present_flag);
    assert(!seq_params->seq_extension_present_flag);
    av2_add_trailing_bits(&wb);

    return avm_wb_bytes_written(&wb);
}

/*
 * No TileConfig/AV2EncoderConfig needed: we construct a minimal local
 * config that results in log2_cols = log2_rows = 0 (tiles effectively off).
 *
  */
void av2_set_seq_tile_info(SequenceHeader* seq_params, int frame_width, int frame_height) {
    /* mib_size_log2 = 3 corresponds to 8×8 MI units per SB (SB64) */
    const int mib_size_log2 = seq_params->mib_size_log2 ? seq_params->mib_size_log2 : 3;

    TileInfoSyntax*   tile_params = &seq_params->tile_params;
    CommonTileParams* tiles       = &tile_params->tile_info;

    /* allow_tile_info_change = 0: decoder always reuses this config */
    tile_params->allow_tile_info_change = 0;

    av2_get_seq_tile_limits(tile_params, frame_height, frame_width, mib_size_log2);

    /* Uniform spacing, 1×1 grid (log2_cols = log2_rows = 0) */
    tiles->uniform_spacing = 1;
    tiles->log2_cols       = 0;
    tiles->log2_rows       = 0;

    av2_calculate_tile_cols(tiles);
    av2_calculate_tile_rows(tiles);

    seq_params->seq_tile_info_present_flag = 1;
}

void av2_fill_sequence_header_defaults(SequenceHeader* p, SequenceControlSet* scs);

/*
 * AV2 Sequence Header OBU.
 *
 */
SvtErrorType svt_avm_encode_sps(Bitstream* bitstream_ptr, SequenceControlSet* scs) {
    OutputBitstreamUnit* output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    uint8_t*             data                 = output_bitstream_ptr->buffer_av1;

    const uint32_t obu_header_size = write_obu_header_avm(OBU_SEQUENCE_HEADER, 0, 0, data);

    /* Build and write the AV2 sequence header payload */
    SequenceHeader seq_params;
    av2_fill_sequence_header_defaults(&seq_params, scs);

    /* Populate seq-level tile config (1×1 uniform grid, tiles effectively off)
     * and set seq_tile_info_present_flag = 1 so the decoder gets valid tile
     * geometry without needing per-frame tile syntax. */
    av2_set_seq_tile_info(&seq_params, seq_params.max_frame_width, seq_params.max_frame_height);

    const uint32_t obu_payload_size = av2_write_sequence_header_obu(&seq_params, data + obu_header_size);

    const size_t length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    if (write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data) != SVT_AOM_CODEC_OK) {
        assert(0);
        return SVT_ErrorBadParameter;
    }

    data += obu_header_size + obu_payload_size + length_field_size;
    output_bitstream_ptr->buffer_av1 = data;
    return SVT_ErrorNone;
}

/* =========================================================================
 * AV2 content interpretation OBU writer (color description and chroma sample position)
 * Ported from AVM v1.0.0 av2/encoder/bitstream_ci.c and av2/encoder/encoder.c
 * ========================================================================= */

/* Code of a common color description, 0 when the three values are coded explicitly */
static int get_color_description_idc(const SvtAv2EncConfiguration* cfg) {
    static const struct {
        uint8_t cp, tc, mc, idc;
    } color_descriptions[] = {
        {SVT_CICP_CP_BT_709, SVT_CICP_TC_BT_709, SVT_CICP_MC_BT_709, 1}, /* BT.709 SDR */
        {SVT_CICP_CP_BT_2020, SVT_CICP_TC_SMPTE_2084, SVT_CICP_MC_BT_2020_NCL, 2}, /* BT.2100 PQ */
        {SVT_CICP_CP_BT_2020, SVT_CICP_TC_HLG, SVT_CICP_MC_BT_2020_NCL, 3}, /* BT.2100 HLG */
        {SVT_CICP_CP_BT_709, SVT_CICP_TC_SRGB, SVT_CICP_MC_IDENTITY, 4}, /* sRGB */
        {SVT_CICP_CP_BT_709, SVT_CICP_TC_SRGB, SVT_CICP_MC_BT_470_B_G, 5}, /* sYCC */
    };

    for (size_t i = 0; i < sizeof(color_descriptions) / sizeof(color_descriptions[0]); i++) {
        if ((int)cfg->color_primaries == color_descriptions[i].cp &&
            (int)cfg->transfer_characteristics == color_descriptions[i].tc &&
            (int)cfg->matrix_coefficients == color_descriptions[i].mc) {
            return color_descriptions[i].idc;
        }
    }
    return 0;
}

/*
 * AV2 value of the chroma sample position, -1 when it is not signaled. The API uses the AV1 values. In AV2, 0 is left
 * and 2 is top left, which does not exist for 4:2:2.
 */
static int get_ci_chroma_sample_position(const SvtAv2EncConfiguration* cfg) {
    const bool is_420 = cfg->encoder_color_format == SVT_YUV420;
    if (!is_420 && cfg->encoder_color_format != SVT_YUV422) {
        return -1;
    }
    switch (cfg->chroma_sample_position) {
    case SVT_CSP_VERTICAL:
        return 0;
    case SVT_CSP_COLOCATED:
        return is_420 ? 2 : 0;
    default:
        return -1;
    }
}

/* Returns the number of bytes written, 0 when every value is the default and no OBU is needed */
static uint32_t write_content_interpretation_obu(const SvtAv2EncConfiguration* cfg, uint8_t* const dst) {
    const bool color_description_present = cfg->color_primaries != SVT_CICP_CP_UNSPECIFIED ||
        cfg->transfer_characteristics != SVT_CICP_TC_UNSPECIFIED ||
        cfg->matrix_coefficients != SVT_CICP_MC_UNSPECIFIED || cfg->color_range != SVT_CR_STUDIO_RANGE;
    const int chroma_sample_position = get_ci_chroma_sample_position(cfg);
    if (!color_description_present && chroma_sample_position < 0) {
        return 0;
    }

    struct avm_write_bit_buffer wb = {dst, 0};
    avm_wb_write_literal(&wb, 0, 2); /* ci_scan_type_idc: unspecified */
    avm_wb_write_bit(&wb, color_description_present);
    avm_wb_write_bit(&wb, chroma_sample_position >= 0);
    avm_wb_write_bit(&wb, 0); /* ci_aspect_ratio_info_present_flag */
    avm_wb_write_bit(&wb, 0); /* ci_timing_info_present_flag */
    avm_wb_write_literal(&wb, 0, 2); /* ci_reserved_2bit */

    if (color_description_present) {
        const int color_description_idc = get_color_description_idc(cfg);
        avm_wb_write_rice_golomb(&wb, (uint32_t)color_description_idc, 2);
        if (color_description_idc == 0) {
            avm_wb_write_literal(&wb, cfg->color_primaries, 8);
            avm_wb_write_literal(&wb, cfg->transfer_characteristics, 8);
            avm_wb_write_literal(&wb, cfg->matrix_coefficients, 8);
        }
        avm_wb_write_bit(&wb, cfg->color_range == SVT_CR_FULL_RANGE);
    }
    if (chroma_sample_position >= 0) {
        /* One value per field, as the scan type is not progressive (1) */
        avm_wb_write_uvlc(&wb, (uint32_t)chroma_sample_position);
        avm_wb_write_uvlc(&wb, (uint32_t)chroma_sample_position);
    }

    avm_wb_write_bit(&wb, 0); /* ci_extension_present_flag */
    av2_add_trailing_bits(&wb);
    return avm_wb_bytes_written(&wb);
}

SvtErrorType svt_avm_encode_ci(Bitstream* bitstream_ptr, SequenceControlSet* scs) {
    OutputBitstreamUnit* output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    uint8_t*             data                 = output_bitstream_ptr->buffer_av1;

    const uint32_t obu_header_size  = write_obu_header_avm(OBU_CONTENT_INTERPRETATION, 0, 0, data);
    const uint32_t obu_payload_size = write_content_interpretation_obu(&scs->static_config, data + obu_header_size);
    if (obu_payload_size == 0) {
        return SVT_ErrorNone;
    }

    const size_t length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    if (write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data) != SVT_AOM_CODEC_OK) {
        assert(0);
        return SVT_ErrorBadParameter;
    }

    data += obu_header_size + obu_payload_size + length_field_size;
    output_bitstream_ptr->buffer_av1 = data;
    return SVT_ErrorNone;
}

/* =========================================================================
 * AV2 layer configuration record OBU writer (local LCR)
 * Ported from the local LCR path of AVM v1.0.0 av2/encoder/bitstream_lcr.c
 * ========================================================================= */

static void write_lcr_seq_profile_tier_level_info(const LcrSeqProfileTierLevelInfo* ptl,
                                                  struct avm_write_bit_buffer*      wb) {
    avm_wb_write_literal(wb, ptl->lcr_seq_profile_idc, 5);
    avm_wb_write_literal(wb, ptl->lcr_max_level_idx, 5);
    avm_wb_write_bit(wb, ptl->lcr_tier_flag);
    avm_wb_write_literal(wb, ptl->lcr_max_mlayer_count, 3);
    avm_wb_write_literal(wb, ptl->lcr_reserved_2bits, 2);
}

static void write_lcr_xlayer_color_info(const LCRXLayerInfo* xlayer_info, struct avm_write_bit_buffer* wb) {
    const XLayerColorInfo* xlayer = &xlayer_info->xlayer_col_params;
    avm_wb_write_rice_golomb(wb, (uint32_t)xlayer->layer_color_description_idc, 2);
    if (xlayer->layer_color_description_idc == 0) {
        avm_wb_write_literal(wb, xlayer->layer_color_primaries, 8);
        avm_wb_write_literal(wb, xlayer->layer_transfer_characteristics, 8);
        avm_wb_write_literal(wb, xlayer->layer_matrix_coefficients, 8);
    }
    avm_wb_write_bit(wb, xlayer->layer_full_range_flag);
}

static void write_lcr_embedded_layer_info(const LCRXLayerInfo* xlayer_info, int atlas_id_present,
                                          struct avm_write_bit_buffer* wb) {
    const EmbeddedLayerInfo* mlayer_params = &xlayer_info->mlayer_params;
    avm_wb_write_literal(wb, mlayer_params->lcr_mlayer_map, MAX_NUM_MLAYERS);
    for (int i = 0; i < MAX_NUM_MLAYERS; i++) {
        if ((mlayer_params->lcr_mlayer_map & (1 << i))) {
            avm_wb_write_literal(wb, mlayer_params->lcr_tlayer_map[i], MAX_NUM_TLAYERS);
            if (atlas_id_present) {
                avm_wb_write_literal(wb, mlayer_params->lcr_layer_atlas_segment_id[i], 8);
                avm_wb_write_literal(wb, mlayer_params->lcr_priority_order[i], 8);
                avm_wb_write_literal(wb, mlayer_params->lcr_rendering_method[i], 8);
            }
            avm_wb_write_literal(wb, mlayer_params->lcr_layer_type[i], 8);
            if (mlayer_params->lcr_layer_type[i] == AUX_LAYER) {
                assert(mlayer_params->lcr_auxiliary_type[i] <= LCR_GAIN_MAP_AUX ||
                       (mlayer_params->lcr_auxiliary_type[i] >= LCR_AUX_TYPE_UNSPECIFIED_START &&
                        mlayer_params->lcr_auxiliary_type[i] <= LCR_AUX_TYPE_UNSPECIFIED_END));
                avm_wb_write_literal(wb, mlayer_params->lcr_auxiliary_type[i], 8);
            }

            avm_wb_write_literal(wb, mlayer_params->lcr_view_type[i], 8);

            if (mlayer_params->lcr_view_type[i] == VIEW_EXPLICIT) {
                avm_wb_write_literal(wb, mlayer_params->lcr_view_id[i], 8);
            }

            if (i > 0) {
                avm_wb_write_literal(wb, mlayer_params->lcr_dependent_layer_map[i], i);
            }
            avm_wb_write_bit(wb, mlayer_params->lcr_same_sh_max_resolution_flag[i]);
            if (!mlayer_params->lcr_same_sh_max_resolution_flag[i]) {
                avm_wb_write_uvlc(wb, (uint32_t)mlayer_params->lcr_max_expected_width[i]);
                avm_wb_write_uvlc(wb, (uint32_t)mlayer_params->lcr_max_expected_height[i]);
            }
            // Byte alignment
            const int remaining_bits = (int)(wb->bit_offset % 8);
            if (remaining_bits != 0) {
                avm_wb_write_literal(wb, 0, 8 - remaining_bits);
            }
        }
    }
}

static void write_lcr_rep_info(const LCRXLayerInfo* xlayer_info, struct avm_write_bit_buffer* wb) {
    const RepresentationInfo* rep_params = &xlayer_info->rep_params;
    const CroppingWindow*     crop_win   = &xlayer_info->crop_win;

    avm_wb_write_uvlc(wb, (uint32_t)rep_params->lcr_max_pic_width);
    avm_wb_write_uvlc(wb, (uint32_t)rep_params->lcr_max_pic_height);
    avm_wb_write_bit(wb, rep_params->lcr_format_info_present_flag);
    avm_wb_write_bit(wb, crop_win->crop_window_present_flag);

    if (rep_params->lcr_format_info_present_flag) {
        avm_wb_write_uvlc(wb, (uint32_t)rep_params->lcr_bit_depth_idc);
        avm_wb_write_uvlc(wb, (uint32_t)rep_params->lcr_chroma_format_idc);
    }

    if (crop_win->crop_window_present_flag) {
        avm_wb_write_uvlc(wb, (uint32_t)crop_win->crop_win_left_offset);
        avm_wb_write_uvlc(wb, (uint32_t)crop_win->crop_win_right_offset);
        avm_wb_write_uvlc(wb, (uint32_t)crop_win->crop_win_top_offset);
        avm_wb_write_uvlc(wb, (uint32_t)crop_win->crop_win_bottom_offset);
    }
}

/* is_global: the record is a global LCR (the encoder writes local LCRs only, so it is false) */
static void write_lcr_xlayer_info(const LCRXLayerInfo* xlayer_info, bool is_global, int atlas_id_present,
                                  struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, xlayer_info->lcr_rep_info_present_flag);
    avm_wb_write_bit(wb, xlayer_info->lcr_xlayer_purpose_present_flag);
    avm_wb_write_bit(wb, xlayer_info->lcr_xlayer_color_info_present_flag);
    avm_wb_write_bit(wb, xlayer_info->lcr_embedded_layer_info_present_flag);

    if (xlayer_info->lcr_rep_info_present_flag) {
        write_lcr_rep_info(xlayer_info, wb);
    }

    if (xlayer_info->lcr_xlayer_purpose_present_flag) {
        avm_wb_write_literal(wb, xlayer_info->lcr_xlayer_purpose_id, 7);
    }

    if (xlayer_info->lcr_xlayer_color_info_present_flag) {
        write_lcr_xlayer_color_info(xlayer_info, wb);
    }

    // Byte alignment
    avm_wb_write_literal(wb, 0, (int)((8 - wb->bit_offset % 8) % 8));

    // Add embedded layer information
    if (xlayer_info->lcr_embedded_layer_info_present_flag) {
        write_lcr_embedded_layer_info(xlayer_info, atlas_id_present, wb);
    } else {
        // If no embedded layer info present and if global LCR
        if (is_global && atlas_id_present) {
            avm_wb_write_literal(wb, xlayer_info->lcr_xlayer_atlas_segment_id, 8);
            avm_wb_write_literal(wb, xlayer_info->lcr_xlayer_priority_order, 8);
            avm_wb_write_literal(wb, xlayer_info->lcr_xlayer_rendering_method, 8);
        }
    }
}

static void write_lcr_local_info(const LayerConfigurationRecord* lcr_params, struct avm_write_bit_buffer* wb) {
    const LocalLayerConfigurationRecord* llcr = &lcr_params->local_lcr;

    assert(llcr->lcr_local_id != LCR_ID_UNSPECIFIED && "lcr_local_id must not be LCR_ID_UNSPECIFIED (0)");
    avm_wb_write_literal(wb, llcr->lcr_global_id, 3);
    avm_wb_write_literal(wb, llcr->lcr_local_id, 3);
    avm_wb_write_bit(wb, llcr->lcr_profile_tier_level_info_present_flag);
    avm_wb_write_bit(wb, llcr->lcr_local_atlas_id_present_flag);

    if (llcr->lcr_profile_tier_level_info_present_flag) {
        write_lcr_seq_profile_tier_level_info(&llcr->seq_ptl, wb);
    }

    if (llcr->lcr_local_atlas_id_present_flag) {
        avm_wb_write_literal(wb, llcr->lcr_local_atlas_id, 3);
    } else {
        avm_wb_write_literal(wb, llcr->lcr_reserved_zero_3bits, 3);
    }
    avm_wb_write_literal(wb, llcr->lcr_reserved_zero_5bits, 5);

    write_lcr_xlayer_info(&llcr->xlayer_info, false, llcr->lcr_local_atlas_id_present_flag, wb);
}

/*
 * write_layer_configuration_record_obu — write the payload of a local LCR OBU into dst.
 * Returns number of bytes written.
 */
static uint32_t write_layer_configuration_record_obu(const LayerConfigurationRecord* lcr_params, uint8_t* const dst) {
    struct avm_write_bit_buffer wb = {dst, 0};
    write_lcr_local_info(lcr_params, &wb);

    avm_wb_write_bit(&wb, lcr_params->lcr_extension_present_flag);
    assert(!lcr_params->lcr_extension_present_flag);
    av2_add_trailing_bits(&wb);
    return avm_wb_bytes_written(&wb);
}

/*
 * AV2 Layer Configuration Record OBU of a multi-view stream: the local LCR of
 * extended layer 0 held in scs->multiview.lcr (filled by svt_multiview_init()).
 */
SvtErrorType svt_avm_encode_lcr(Bitstream* bitstream_ptr, SequenceControlSet* scs) {
    OutputBitstreamUnit*            output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    uint8_t*                        data                 = output_bitstream_ptr->buffer_av1;
    const LayerConfigurationRecord* lcr                  = &scs->multiview.lcr;
    assert(lcr->valid && !lcr->is_global && lcr->xlayer_id == 0);

    const uint32_t obu_header_size  = write_obu_header_avm(OBU_LAYER_CONFIGURATION_RECORD, 0, 0, data);
    const uint32_t obu_payload_size = write_layer_configuration_record_obu(lcr, data + obu_header_size);

    const size_t length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    if (write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data) != SVT_AOM_CODEC_OK) {
        assert(0);
        return SVT_ErrorBadParameter;
    }

    data += obu_header_size + obu_payload_size + length_field_size;
    output_bitstream_ptr->buffer_av1 = data;
    return SVT_ErrorNone;
}

// Same function as write_uniform but writing to uncompresses header wb
static AVM_INLINE void wb_write_uniform(struct avm_write_bit_buffer* wb, int n, int v) {
    const int l = get_unsigned_bits(n);
    const int m = (1 << l) - n;
    if (l == 0) {
        return;
    }
    if (v < m) {
        avm_wb_write_literal(wb, v, l - 1);
    } else {
        avm_wb_write_literal(wb, m + ((v - m) >> 1), l - 1);
        avm_wb_write_literal(wb, (v - m) & 1, 1);
    }
}

static AVM_INLINE void write_tile_info_max_tile(const CommonTileParams* const tiles, struct avm_write_bit_buffer* wb) {
    int width_mi  = ALIGN_POWER_OF_TWO(tiles->mi_cols, tiles->mib_size_log2);
    int height_mi = ALIGN_POWER_OF_TWO(tiles->mi_rows, tiles->mib_size_log2);
    int width_sb  = width_mi >> tiles->mib_size_log2;
    int height_sb = height_mi >> tiles->mib_size_log2;

    avm_wb_write_bit(wb, tiles->uniform_spacing);

    if (tiles->uniform_spacing) {
        int ones = tiles->log2_cols - tiles->min_log2_cols;
        while (ones--) {
            avm_wb_write_bit(wb, 1);
        }
        if (tiles->log2_cols < tiles->max_log2_cols) {
            avm_wb_write_bit(wb, 0);
        }

        // rows
        ones = tiles->log2_rows - tiles->min_log2_rows;
        while (ones--) {
            avm_wb_write_bit(wb, 1);
        }
        if (tiles->log2_rows < tiles->max_log2_rows) {
            avm_wb_write_bit(wb, 0);
        }
    } else {
        // Explicit tiles with configurable tile widths and heights
        // columns
        for (int i = 0; i < tiles->cols; i++) {
            int size_sb = tiles->col_start_sb[i + 1] - tiles->col_start_sb[i];
            wb_write_uniform(wb, AVMMIN(width_sb, tiles->max_width_sb), size_sb - 1);
            width_sb -= size_sb;
        }
        assert(width_sb == 0);

        // rows
        for (int i = 0; i < tiles->rows; i++) {
            int size_sb = tiles->row_start_sb[i + 1] - tiles->row_start_sb[i];
            wb_write_uniform(wb, AVMMIN(height_sb, tiles->max_height_sb), size_sb - 1);
            height_sb -= size_sb;
        }
        assert(height_sb == 0);
    }
}

static int check_tile_equivalence(const TileInfoSyntax* const tile_params, const CommonTileParams* const tiles) {
    if (tile_params->tile_info.uniform_spacing != tiles->uniform_spacing) {
        return 0;
    }
    if (tile_params->tile_info.uniform_spacing) {
        if (tile_params->tile_info.log2_cols != tiles->log2_cols ||
            tile_params->tile_info.log2_rows != tiles->log2_rows) {
            return 0;
        }
    } else {
        for (int i = 0; i < tiles->cols; i++) {
            if (tile_params->tile_info.col_start_sb[i + 1] - tile_params->tile_info.col_start_sb[i] !=
                tiles->col_start_sb[i + 1] - tiles->col_start_sb[i]) {
                return 0;
            }
        }
        for (int i = 0; i < tiles->rows; i++) {
            if (tile_params->tile_info.row_start_sb[i + 1] - tile_params->tile_info.row_start_sb[i] !=
                tiles->row_start_sb[i + 1] - tiles->row_start_sb[i]) {
                return 0;
            }
        }
    }
    return 1;
}

static AVM_INLINE void write_tile_info(AV2_COMMON* const cm, struct avm_write_bit_buffer* saved_wb,
                                       struct avm_write_bit_buffer* wb) {
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    const TileInfoSyntax* const tile_params = find_effective_tile_params(cm);
    int                         reuse       = 0;
    if (tile_params && is_frame_tile_config_reuse_eligible(tile_params, &cm->tiles)) {
        if (tile_params->allow_tile_info_change) {
            reuse = check_tile_equivalence(tile_params, &cm->tiles);
            avm_wb_write_bit(wb, reuse);
        } else {
            reuse = 1;
        }
        assert(IMPLIES(reuse, check_tile_equivalence(tile_params, &cm->tiles)));
    }
    if (!reuse) {
        write_tile_info_max_tile(&cm->tiles, wb);
    }
    *saved_wb = *wb;
    if (cm->tiles.rows * cm->tiles.cols > 1 && cm->features.tip_frame_mode != TIP_FRAME_AS_OUTPUT) {
        if (!cm->seq_params.enable_avg_cdf || !cm->seq_params.avg_cdf_type) {
            // tile id used for cdf update
            avm_wb_write_literal(wb, 0, cm->tiles.log2_cols + cm->tiles.log2_rows);
        }
        // Number of bytes in tile size - 1
        avm_wb_write_literal(wb, 3, 2);
    }
}

static AVM_INLINE void encode_segmentation(AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    struct segmentation* seg = &cm->seg;
    avm_wb_write_bit(wb, seg->enabled);
    if (!seg->enabled) {
        return;
    }

    //const SegmentationInfoSyntax* seg_params = find_effective_seg_params(cm);
    //int reuse = 0;
    //if (seg_params && is_frame_seg_config_reuse_eligible(seg_params, seg)) {
    //    if (seg_params->allow_seg_info_change) {
    //        reuse = av2_check_seg_equivalence(seg_params, seg);
    //        avm_wb_write_bit(wb, reuse);
    //    }
    //    else {
    //        reuse = 1;
    //    }
    //}

    //if (!reuse) {
    //    write_seg_syntax_info_from_segmentation(seg, wb);
    //}

    //if (cm->features.derived_primary_ref_frame == PRIMARY_REF_NONE) {
    //    assert(seg->update_map == 1);
    //    seg->temporal_update = 0;
    //    assert(seg->update_data == 1);
    //}
    //else {
    //    avm_wb_write_bit(wb, seg->update_map);
    //    if (seg->update_map) {
    //        if (cm->current_frame.frame_type != S_FRAME)
    //            avm_wb_write_bit(wb, seg->temporal_update);
    //        int num_ref_frames_available = 0;
    //        for (int ref_idx = 0; ref_idx < cm->seq_params.ref_frames; ref_idx++) {
    //            if (cm->ref_frame_map[ref_idx] != NULL)
    //                num_ref_frames_available +=
    //                !cm->ref_frame_map[ref_idx]->is_restricted;
    //        }
    //        if (num_ref_frames_available == 0) assert(seg->temporal_update == 0);
    //    }
    //    seg->update_data = reuse ? 0 : 1;
    //}
}

static AVM_INLINE void encode_qm_params(AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    const CommonQuantParams* quant_params = &cm->quant_params;
    avm_wb_write_bit(wb, quant_params->using_qmatrix);
    if (quant_params->using_qmatrix) {
        if (cm->seg.enabled) {
            avm_wb_write_literal(wb, quant_params->pic_qm_num - 1, 2);
        } else if (quant_params->pic_qm_num > 1) {
            assert(0 &&
                   "The frame does not use segmentation but uses "
                   "per-segment quantizer matrices");
            //avm_internal_error(&cm->error, AVM_CODEC_ERROR,
            //    "The frame does not use segmentation but uses "
            //    "per-segment quantizer matrices");
        }
#if CONFIG_QM_DEBUG
        printf("[ENC-FRM] pic_qm_num: %d\n", quant_params->pic_qm_num);
#endif
        const int num_planes          = av2_num_planes(cm);
        bool      separate_uv_delta_q = cm->seq_params.separate_uv_delta_q;
        for (uint8_t i = 0; i < quant_params->pic_qm_num; i++) {
            avm_wb_write_literal(wb, quant_params->qm_y[i], QM_LEVEL_BITS);
            if (num_planes > 1) {
                const int qm_uv_same_as_y = (quant_params->qm_y[i] == quant_params->qm_u[i] &&
                                             quant_params->qm_u[i] == quant_params->qm_v[i]);
                avm_wb_write_bit(wb, qm_uv_same_as_y);
#if CONFIG_QM_DEBUG
                printf("[ENC-FRM] qm_uv_same_as_y: %d\n", qm_uv_same_as_y);
#endif
                if (!qm_uv_same_as_y) {
                    avm_wb_write_literal(wb, quant_params->qm_u[i], QM_LEVEL_BITS);
                    if (!separate_uv_delta_q) {
                        assert(quant_params->qm_u[i] == quant_params->qm_v[i]);
                    } else {
                        avm_wb_write_literal(wb, quant_params->qm_v[i], QM_LEVEL_BITS);
                    }
                }
            }
#if CONFIG_QM_DEBUG
            if (num_planes > 1) {
                printf("[ENC-FRM] qm_y/u/v[%d]: %d/%d/%d\n",
                       i,
                       quant_params->qm_y[i],
                       quant_params->qm_u[i],
                       separate_uv_delta_q ? quant_params->qm_v[i] : quant_params->qm_u[i]);
            } else {
                printf("[ENC-FRM] qm_y[%d]: %d\n", i, quant_params->qm_y[i]);
            }
#endif
        }
    }
}

static AVM_INLINE void encode_loopfilter(AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    assert(!cm->features.coded_lossless);
    CurrentFrame* const current_frame = &cm->current_frame;
    FeatureFlags* const features      = &cm->features;
    if (cm->bru.frame_inactive_flag || cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    const int          num_planes = av2_num_planes(cm);
    struct loopfilter* lf         = &cm->lf;
    if (current_frame->frame_type == INTER_FRAME) {
        if (cm->seq_params.enable_lf_sub_pu) {
            avm_wb_write_bit(wb, features->allow_lf_sub_pu);
        }
    }

    if (features->tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        if (cm->seq_params.enable_lf_sub_pu && features->allow_lf_sub_pu) {
            avm_wb_write_bit(wb, cm->lf.apply_deblocking_filter_tip);
        }
        return;
    }

    // Encode the loop filter level and type
    if (!cm->mfh_params[cm->cur_mfh_id].mfh_deblocking_filter_update_flag) {
        avm_wb_write_bit(wb, lf->apply_deblocking_filter[0]);

        avm_wb_write_bit(wb, lf->apply_deblocking_filter[1]);

        if (num_planes > 1) {
            if (lf->apply_deblocking_filter[0] || lf->apply_deblocking_filter[1]) {
                avm_wb_write_bit(wb, lf->apply_deblocking_filter_u);
                avm_wb_write_bit(wb, lf->apply_deblocking_filter_v);
            }
        }
    }
    const uint8_t df_par_bits   = cm->seq_params.df_par_bits_minus2 + 2;
    const uint8_t df_par_offset = 1 << (df_par_bits - 1);
    if (lf->apply_deblocking_filter[0]) {
        int luma_delta_q_flag = lf->delta_q_luma[0] != 0;

        avm_wb_write_bit(wb, luma_delta_q_flag);
        if (luma_delta_q_flag) {
            avm_wb_write_literal(wb, lf->delta_q_luma[0] + df_par_offset, df_par_bits);
        }
        assert(lf->delta_q_luma[0] == lf->delta_side_luma[0]);
    }

    if (lf->apply_deblocking_filter[1]) {
        int luma_delta_q_flag = lf->delta_q_luma[1] != lf->delta_q_luma[0];

        avm_wb_write_bit(wb, luma_delta_q_flag);
        if (luma_delta_q_flag) {
            avm_wb_write_literal(wb, lf->delta_q_luma[1] + df_par_offset, df_par_bits);
        }
        assert(lf->delta_q_luma[1] == lf->delta_side_luma[1]);
    }

    if (lf->apply_deblocking_filter_u) {
        int u_delta_q_flag = lf->delta_q_u != 0;

        avm_wb_write_bit(wb, u_delta_q_flag);
        if (u_delta_q_flag) {
            avm_wb_write_literal(wb, lf->delta_q_u + df_par_offset, df_par_bits);
        }
        assert(lf->delta_q_u == lf->delta_side_u);
    }

    if (lf->apply_deblocking_filter_v) {
        int v_delta_q_flag = lf->delta_q_v != 0;

        avm_wb_write_bit(wb, v_delta_q_flag);
        if (v_delta_q_flag) {
            avm_wb_write_literal(wb, lf->delta_q_v + df_par_offset, df_par_bits);
        }
        assert(lf->delta_q_v == lf->delta_side_v);
    }
}

static AVM_INLINE void encode_gdf(const AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    assert(!cm->features.coded_lossless);
    if (!cm->seq_params.enable_gdf || !is_allow_gdf(cm)) {
        return;
    }
    if (cm->bru.frame_inactive_flag || cm->bridge_frame_info.is_bridge_frame ||
        cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        return;
    }
    if (cm->seq_params.single_picture_header_flag) {
        assert(cm->gdf_info.gdf_mode > 0);
    } else {
        avm_wb_write_bit(wb, cm->gdf_info.gdf_mode == 0 ? 0 : 1);
    }
    if (cm->gdf_info.gdf_mode) {
        if (cm->gdf_info.gdf_block_num > 1) {
            avm_wb_write_bit(wb, cm->gdf_info.gdf_mode == 1 ? 0 : 1);
        }
        avm_wb_write_literal(wb, cm->gdf_info.gdf_pic_qp_idx, GDF_RDO_QP_NUM_LOG2);
        avm_wb_write_literal(wb, cm->gdf_info.gdf_pic_scale_idx, GDF_RDO_SCALE_NUM_LOG2);
    }
}

static AVM_INLINE void encode_cdef(const AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    assert(!cm->features.coded_lossless);
    if (!cm->seq_params.enable_cdef) {
        return;
    }
    const CdefInfo* const cdef_info = &cm->cdef_info;
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    if (cm->bru.frame_inactive_flag || cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        return;
    }
    if (cm->seq_params.single_picture_header_flag) {
        assert(cdef_info->cdef_frame_enable);
    } else {
        avm_wb_write_bit(wb, cdef_info->cdef_frame_enable);
    }
    if (!cdef_info->cdef_frame_enable) {
        return;
    }
    const int num_planes = av2_num_planes(cm);
    int       i;
    avm_wb_write_literal(wb, cdef_info->cdef_damping - 3, 2);
    avm_wb_write_literal(wb, cdef_info->nb_cdef_strengths - 1, 3);
    if (cm->seq_params.enable_cdef_on_skip_txfm == CDEF_ON_SKIP_TXFM_ADAPTIVE) {
        avm_wb_write_bit(wb, cdef_info->cdef_on_skip_txfm_frame_enable);
    }
    for (i = 0; i < cdef_info->nb_cdef_strengths; i++) {
        avm_wb_write_bit(wb, cdef_info->cdef_strengths[i] < 4);
        if (cdef_info->cdef_strengths[i] < 4) {
            avm_wb_write_literal(wb, cdef_info->cdef_strengths[i], 2);
        } else {
            avm_wb_write_literal(wb, cdef_info->cdef_strengths[i], CDEF_STRENGTH_BITS);
        }
        if (num_planes > 1) {
            avm_wb_write_bit(wb, cdef_info->cdef_uv_strengths[i] < 4);
            if (cdef_info->cdef_uv_strengths[i] < 4) {
                avm_wb_write_literal(wb, cdef_info->cdef_uv_strengths[i], 2);
            } else {
                avm_wb_write_literal(wb, cdef_info->cdef_uv_strengths[i], CDEF_STRENGTH_BITS);
            }
        }
    }
}

// Converts frame restoration type to a coded index depending on lr tools
// that are enabled for the frame for a given plane.
static int frame_restoration_type_to_index(const AV2_COMMON* const cm, int plane,
                                           RestorationType frame_restoration_type) {
    int ndx = 0;
    for (RestorationType r = RESTORE_NONE; r < frame_restoration_type; ++r) {
        if (((cm->features.lr_tools_disable_mask[plane] >> r) & 1) == 0) {
            ndx++;
        }
    }
    return ndx;
}

static AVM_INLINE void encode_restoration_mode(AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    assert(!cm->features.all_lossless);
    if (!cm->seq_params.enable_restoration) {
        return;
    }
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    if (cm->bru.frame_inactive_flag || cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        return;
    }
    const int num_planes = av2_num_planes(cm);
    int       luma_none = 1, chroma_none = 1;
    for (int p = 0; p < num_planes; ++p) {
        RestorationInfo* rsi           = &cm->rst_info[p];
        rsi->frame_filters_initialized = 0;
        if (cm->cur_frame) {
            cm->cur_frame->rst_info[p].frame_filters_on = 0;
        }
        assert(IMPLIES(!rsi->frame_filters_on, !rsi->temporal_pred_flag));
        if (rsi->frame_restoration_type != RESTORE_NONE) {
            luma_none &= p > 0;
            chroma_none &= p == 0;
        }
        assert(IMPLIES(cm->features.lr_tools_count[p] < 2, rsi->frame_restoration_type != RESTORE_SWITCHABLE));
        const int ndx = frame_restoration_type_to_index(cm, p, rsi->frame_restoration_type);
        wb_write_uniform(wb, cm->features.lr_frame_tools_count[p], ndx);
        const int is_wiener_nonsep_possible = rsi->frame_restoration_type == RESTORE_WIENER_NONSEP ||
            rsi->frame_restoration_type == RESTORE_SWITCHABLE;
        if (is_wiener_nonsep_possible) {
            rsi->frame_filters_initialized = 0;
            avm_wb_write_literal(wb, rsi->frame_filters_on, 1);
            if (rsi->frame_filters_on) {
                const int num_ref_frames = (frame_is_intra_only(cm) || frame_is_sframe(cm))
                    ? 0
                    // NOTE: at the encoder num_total_refs may not include
                    // restricted references
                    : cm->ref_frames_info.num_valid_refs_with_restricted_ref;

                if (num_ref_frames > 0) {
                    avm_wb_write_bit(wb, rsi->temporal_pred_flag);
                }
                if (rsi->temporal_pred_flag) {
                    assert(cm->ref_frames_info.num_total_refs > 0);
                }
                if (rsi->temporal_pred_flag && num_ref_frames > 1) {
                    avm_wb_write_literal(
                        wb, rsi->rst_ref_pic_idx, avm_ceil_log2(num_ref_frames)); // write_lr_reference_idx
                }
            }
            if (!rsi->temporal_pred_flag) {
                if (rsi->frame_filters_on && max_num_classes(p) > 1) {
                    avm_wb_write_literal(
                        wb, encode_num_filter_classes(rsi->num_filter_classes), NUM_FILTER_CLASSES_BITS);
                }
            }
            if (rsi->frame_filters_on && cm->cur_frame) {
                av2_copy_rst_frame_filters(&cm->cur_frame->rst_info[p], rsi);
            }
            if (rsi->temporal_pred_flag) {
                rsi->frame_filters_initialized = 1;
                if (!get_ref_frame_buf(cm, rsi->rst_ref_pic_idx)->rst_info[p].frame_filters_on) {
                    // Frame filters are on but no ref for plane p. Must be using
                    // filters from alternate plane.
                    const int alternate_plane = alternate_ref_plane(p);
                    (void)alternate_plane;
                    assert(get_ref_frame_buf(cm, rsi->rst_ref_pic_idx)->rst_info[alternate_plane].frame_filters_on);
                }
            }
        } else {
            rsi->temporal_pred_flag = 0;
        }
    }
    int size = RESTORATION_UNITSIZE_MAX;
    if (!luma_none) {
        avm_wb_write_bit(wb, cm->rst_info[0].restoration_unit_size == size >> 1);
        if (cm->rst_info[0].restoration_unit_size != size >> 1 && cm->mib_size != 64 // sb_size != 256
        ) {
            avm_wb_write_bit(wb, cm->rst_info[0].restoration_unit_size == size);
            if (cm->rst_info[0].restoration_unit_size != size && cm->mib_size != 32 // sb_size != 128
            ) {
                avm_wb_write_bit(wb, cm->rst_info[0].restoration_unit_size == size >> 2);
            }
        }
    }
    if (!chroma_none) {
        int s = AVMMAX(cm->seq_params.subsampling_x, cm->seq_params.subsampling_y);
        size  = RESTORATION_UNITSIZE_MAX >> s;
        avm_wb_write_bit(wb, cm->rst_info[1].restoration_unit_size == size >> 1);
        if (cm->rst_info[1].restoration_unit_size != size >> 1 && cm->mib_size != 64 // sb_size != 256
        ) {
            avm_wb_write_bit(wb, cm->rst_info[1].restoration_unit_size == size);
            if (cm->rst_info[1].restoration_unit_size != size && cm->mib_size != 32 // sb_size != 128
            ) {
                avm_wb_write_bit(wb, cm->rst_info[1].restoration_unit_size == size >> 2);
            }
        }
        assert(cm->rst_info[2].restoration_unit_size == cm->rst_info[1].restoration_unit_size);
    }
    for (int p = 0; p < num_planes; ++p) {
        if (to_readwrite_framefilters(&cm->rst_info[p], 0, 0)) {
            write_wienerns_framefilters_hdr(cm, p, wb);
        }
    }
    free_frame_filter_dictionary(cm);
}

// write CCSO offset idx using truncated unary coding
static AVM_INLINE void write_ccso_offset_idx(struct avm_write_bit_buffer* wb, int offset_idx) {
    for (int idx = 0; idx < 7; ++idx) {
        avm_wb_write_bit(wb, offset_idx != idx);
        if (offset_idx == idx) {
            break;
        }
    }
}

static AVM_INLINE void encode_ccso(const AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    if (cm->bru.frame_inactive_flag || cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        return;
    }
    const int ccso_offset[8] = {0, 1, -1, 3, -3, 7, -7, -10};
    const int ccso_scale[4]  = {1, 2, 3, 4};
    const int num_ref_frames = (frame_is_intra_only(cm) || frame_is_sframe(cm))
        ? 0
        // NOTE: at the encoder num_total_refs may not include restricted
        // references
        : cm->ref_frames_info.num_valid_refs_with_restricted_ref;
    if (!cm->bridge_frame_info.is_bridge_frame) {
        if (cm->seq_params.single_picture_header_flag) {
            assert(cm->ccso_info.ccso_frame_flag);
        } else {
            avm_wb_write_literal(wb, cm->ccso_info.ccso_frame_flag, 1);
        }
    }
    if (cm->ccso_info.ccso_frame_flag) {
        for (int plane = 0; plane < av2_num_planes(cm); plane++) {
            avm_wb_write_literal(wb, cm->ccso_info.ccso_enable[plane], 1);
            if (cm->ccso_info.ccso_enable[plane]) {
                if (!frame_is_intra_only(cm) && !frame_is_sframe(cm)) {
                    avm_wb_write_literal(wb, cm->ccso_info.reuse_ccso[plane], 1);
                    avm_wb_write_literal(wb, cm->ccso_info.sb_reuse_ccso[plane], 1);
                } else {
                    assert(cm->ccso_info.reuse_ccso[plane] == 0 && cm->ccso_info.sb_reuse_ccso[plane] == 0);
                }
                if (cm->ccso_info.reuse_ccso[plane] || cm->ccso_info.sb_reuse_ccso[plane]) {
                    if (num_ref_frames > 1) {
                        avm_wb_write_literal(wb, cm->ccso_info.ccso_ref_idx[plane], avm_ceil_log2(num_ref_frames));
                    }
                    //else {
                    //    if (cm->ref_frames_info.num_restricted_ref == 0)
                    //        assert(cm->ccso_info.ccso_ref_idx[plane] == 0);
                    //    else
                    //        assert(!get_ref_frame_buf(cm, cm->ccso_info.ccso_ref_idx[plane])
                    //            ->is_restricted);
                    //}
                    assert(cm->ccso_info.ccso_ref_idx[plane] < cm->ref_frames_info.num_total_refs);
                }
                if (!cm->ccso_info.reuse_ccso[plane]) {
                    avm_wb_write_literal(wb, cm->ccso_info.ccso_bo_only[plane], 1);
                    avm_wb_write_literal(wb, cm->ccso_info.scale_idx[plane], 2);
                    if (cm->ccso_info.ccso_bo_only[plane]) {
                        //assert(cm->ccso_info.max_band_log2[plane] <=
                        //    compute_log2(CCSO_BAND_NUM));
                        avm_wb_write_literal(wb, cm->ccso_info.max_band_log2[plane], 3);
                    } else {
                        avm_wb_write_literal(wb, cm->ccso_info.quant_idx[plane], 2);
                        avm_wb_write_literal(wb, cm->ccso_info.ext_filter_support[plane], 3);
                        if (quant_sz[cm->ccso_info.scale_idx[plane]][cm->ccso_info.quant_idx[plane]]) {
                            avm_wb_write_bit(wb, cm->ccso_info.edge_clf[plane]);
                        }
                        avm_wb_write_literal(wb, cm->ccso_info.max_band_log2[plane], 2);
                    }
                    const int max_band                  = 1 << cm->ccso_info.max_band_log2[plane];
                    const int edge_clf                  = cm->ccso_info.edge_clf[plane];
                    const int max_edge_interval         = edge_clf_to_edge_interval[edge_clf];
                    const int num_edge_offset_intervals = cm->ccso_info.ccso_bo_only[plane] ? 1 : max_edge_interval;
                    for (int d0 = 0; d0 < num_edge_offset_intervals; d0++) {
                        for (int d1 = 0; d1 < num_edge_offset_intervals; d1++) {
                            for (int band_num = 0; band_num < max_band; band_num++) {
                                const int lut_idx_ext = (band_num << 4) + (d0 << 2) + d1;
                                for (int offset_idx = 0; offset_idx < 8; offset_idx++) {
                                    if (cm->ccso_info.filter_offset[plane][lut_idx_ext] ==
                                        ccso_offset[offset_idx] * ccso_scale[cm->ccso_info.scale_idx[plane]]) {
                                        write_ccso_offset_idx(wb, offset_idx);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

static AVM_INLINE void write_delta_q(struct avm_write_bit_buffer* wb, int delta_q) {
    if (delta_q != 0) {
        avm_wb_write_bit(wb, 1);
        avm_wb_write_inv_signed_literal(wb, delta_q, 6);
    } else {
        avm_wb_write_bit(wb, 0);
    }
}

static AVM_INLINE void encode_quantization(const CommonQuantParams* const quant_params, int num_planes,
                                           const SequenceHeader* seq_params, struct avm_write_bit_buffer* wb) {
    const /*avm_bit_depth_t*/ int bit_depth           = seq_params->bit_depth;
    bool                          separate_uv_delta_q = seq_params->separate_uv_delta_q;
    avm_wb_write_literal(
        wb, quant_params->base_qindex, bit_depth == /*AVM_BITS_8*/ SVT_EIGHT_BIT ? QINDEX_BITS_UNEXT : QINDEX_BITS);

    if (seq_params->y_dc_delta_q_enabled) {
        write_delta_q(wb, quant_params->y_dc_delta_q);
    } else {
        assert(quant_params->y_dc_delta_q == 0);
    }
    if (num_planes > 1 && (seq_params->uv_dc_delta_q_enabled || seq_params->uv_ac_delta_q_enabled)) {
        int diff_uv_delta = (quant_params->u_dc_delta_q != quant_params->v_dc_delta_q) ||
            (quant_params->u_ac_delta_q != quant_params->v_ac_delta_q);
        if (separate_uv_delta_q) {
            avm_wb_write_bit(wb, diff_uv_delta);
        }
        if (!seq_params->equal_ac_dc_q) {
            if (seq_params->uv_dc_delta_q_enabled) {
                write_delta_q(wb, quant_params->u_dc_delta_q);
            } else {
                assert(quant_params->u_dc_delta_q == 0);
            }
        } else {
            assert(quant_params->u_dc_delta_q == quant_params->u_ac_delta_q);
        }
        if (seq_params->uv_ac_delta_q_enabled) {
            write_delta_q(wb, quant_params->u_ac_delta_q);
        } else {
            assert(quant_params->u_ac_delta_q == 0);
        }
        if (seq_params->equal_ac_dc_q) {
            assert(quant_params->u_dc_delta_q == quant_params->u_ac_delta_q);
        }
        if (diff_uv_delta) {
            if (!seq_params->equal_ac_dc_q) {
                if (seq_params->uv_dc_delta_q_enabled) {
                    write_delta_q(wb, quant_params->v_dc_delta_q);
                } else {
                    assert(quant_params->v_dc_delta_q == 0);
                }
            } else {
                assert(quant_params->v_dc_delta_q == quant_params->v_ac_delta_q);
            }
            if (seq_params->uv_ac_delta_q_enabled) {
                write_delta_q(wb, quant_params->v_ac_delta_q);
            } else {
                assert(quant_params->v_ac_delta_q == 0);
            }
            if (seq_params->equal_ac_dc_q) {
                assert(quant_params->v_dc_delta_q == quant_params->v_ac_delta_q);
            }
        }
    } else {
        assert(quant_params->u_dc_delta_q == 0);
        assert(quant_params->v_dc_delta_q == 0);
        assert(quant_params->u_ac_delta_q == 0);
        assert(quant_params->v_ac_delta_q == 0);
    }
}

static AVM_INLINE void encode_bru_active_info(AV2_COMMON* cm, struct avm_write_bit_buffer* wb) {
    if (cm->current_frame.frame_type != INTER_FRAME) {
        return;
    }
    if (cm->bru.frame_inactive_flag || cm->bridge_frame_info.is_bridge_frame) {
        cm->features.disable_cdf_update = 1;
    }
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    if (cm->seq_params.enable_bru) {
        avm_wb_write_bit(wb, cm->bru.enabled);

        if (cm->bru.enabled) {
            avm_wb_write_literal(wb,
                                 cm->bru.update_ref_idx,
                                 // Note that num_total_refs may not include
                                 //  restricted references  at the encoder side,
                                 avm_ceil_log2(cm->ref_frames_info.num_valid_refs_with_restricted_ref));
            avm_wb_write_bit(wb, cm->bru.frame_inactive_flag);
            if (!cm->immediate_output_picture) {
                assert(0 && "Invalid immediate_output_picture: BRU frame must be immediate_output_picture");
                //avm_internal_error(&cm->error, AVM_CODEC_ERROR,
                //    "Invalid immediate_output_picture: BRU frame must "
                //    "be immediate_output_picture");
            }
        }
    }
    return;
}

static AVM_INLINE void write_frame_size(const AV2_COMMON* cm, int frame_size_override,
                                        struct avm_write_bit_buffer* wb) {
    const int             coded_width     = cm->width - 1;
    const int             coded_height    = cm->height - 1;
    const SequenceHeader* seq_params      = &cm->seq_params;
    int                   num_bits_width  = seq_params->num_bits_width;
    int                   num_bits_height = seq_params->num_bits_height;
    if (cm->bridge_frame_info.is_bridge_frame) {
        avm_wb_write_literal(wb, cm->bridge_frame_info.bridge_frame_max_width - 1, num_bits_width);
        avm_wb_write_literal(wb, cm->bridge_frame_info.bridge_frame_max_height - 1, num_bits_height);
        return;
    }

    if (frame_size_override) {
        avm_wb_write_literal(wb, coded_width, num_bits_width);
        avm_wb_write_literal(wb, coded_height, num_bits_height);
    }

#if CONFIG_AV2_LCR_PROFILES
    check_lcr_frame_size_conformance_enc(cm, cm->width, cm->height);
#endif // CONFIG_AV2_LCR_PROFILES
}

static AVM_INLINE void write_screen_content_params(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    const SequenceHeader* const seq_params = &cm->seq_params;
    FeatureFlags* const         features   = &cm->features;
    if (seq_params->force_screen_content_tools == 2) {
        avm_wb_write_bit(wb, features->allow_screen_content_tools);
    } else {
        assert(features->allow_screen_content_tools == seq_params->force_screen_content_tools);
    }

    if (features->allow_screen_content_tools) {
        if (seq_params->force_integer_mv == 2) {
            avm_wb_write_bit(wb, features->cur_frame_force_integer_mv);
        } else {
            assert(features->cur_frame_force_integer_mv == seq_params->force_integer_mv);
        }
    } else {
        assert(features->cur_frame_force_integer_mv == 0);
    }
}

static void write_frame_max_bvp_drl_bits(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    FeatureFlags* const         features   = &cm->features;
    const SequenceHeader* const seq_params = &cm->seq_params;
    if (seq_params->allow_frame_max_bvp_drl_bits) {
        avm_wb_write_primitive_ref_quniform(wb,
                                            MAX_MAX_IBC_DRL_BITS - MIN_MAX_IBC_DRL_BITS + 1,
                                            seq_params->def_max_bvp_drl_bits - MIN_MAX_IBC_DRL_BITS,
                                            features->max_bvp_drl_bits - MIN_MAX_IBC_DRL_BITS);
    } else {
        assert(features->max_bvp_drl_bits == seq_params->def_max_bvp_drl_bits);
    }
}

static AVM_INLINE void write_intrabc_params(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    CurrentFrame* const current_frame = &cm->current_frame;
    FeatureFlags* const features      = &cm->features;
    avm_wb_write_bit(wb, features->allow_intrabc);
    if (features->allow_intrabc) {
        if (current_frame->frame_type == KEY_FRAME || current_frame->frame_type == INTRA_ONLY_FRAME) {
            avm_wb_write_bit(wb, features->allow_global_intrabc);
            if (features->allow_global_intrabc) {
                avm_wb_write_bit(wb, features->allow_local_intrabc);
            }
        }
        assert(features->max_bvp_drl_bits >= MIN_MAX_IBC_DRL_BITS &&
               features->max_bvp_drl_bits <= MAX_MAX_IBC_DRL_BITS);
        write_frame_max_bvp_drl_bits(cm, wb);
    }
}

static void write_frame_max_drl_bits(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    FeatureFlags* const         features   = &cm->features;
    const SequenceHeader* const seq_params = &cm->seq_params;
    if (seq_params->allow_frame_max_drl_bits) {
        avm_wb_write_primitive_ref_quniform(wb,
                                            MAX_MAX_DRL_BITS - MIN_MAX_DRL_BITS + 1,
                                            seq_params->def_max_drl_bits - MIN_MAX_DRL_BITS,
                                            features->max_drl_bits - MIN_MAX_DRL_BITS);
    } else {
        assert(features->max_drl_bits == seq_params->def_max_drl_bits);
    }
}

static AVM_INLINE void write_frame_interp_filter(InterpFilter filter, struct avm_write_bit_buffer* wb) {
    avm_wb_write_bit(wb, filter == SWITCHABLE);
    if (filter != SWITCHABLE) {
        avm_wb_write_literal(wb, filter, LOG_SWITCHABLE_FILTERS);
    }
}

static AVM_INLINE void encode_film_grain(const AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    UNUSED(cm);
    UNUSED(wb);
    assert(0 && "film grain not supported");
    //const avm_film_grain_t* const pars = &cm->cur_frame->film_grain_params;
    //if (cm->seq_params.single_picture_header_flag) {
    //    assert(pars->apply_grain);
    //} else {
    //    avm_wb_write_bit(wb, pars->apply_grain);
    //}
    //if (pars->apply_grain) {
    //    avm_wb_write_literal(wb, cm->fgm_id, FGM_ID_BITS);
    //    avm_wb_write_literal(wb, pars->random_seed, 16);
    //}
}

static AVM_INLINE void write_show_existing_frame(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    const SequenceHeader* const seq_params = &cm->seq_params;
    avm_wb_write_literal(wb, cm->sef_ref_fb_idx, cm->seq_params.ref_frames_log2);
    avm_wb_write_bit(wb, cm->derive_sef_order_hint);
    if (!cm->derive_sef_order_hint) {
        avm_wb_write_literal(wb, cm->current_frame.order_hint, seq_params->order_hint_info.order_hint_bits_minus_1 + 1);
    }
    if (seq_params->film_grain_params_present) {
        encode_film_grain(cm, wb);
    }

    return;
}

static AVM_INLINE void write_frame_opfl_refine_type(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    if (cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        return;
    }
    if (cm->seq_params.enable_opfl_refine == AVM_OPFL_REFINE_AUTO) {
        const int is_opfl_switchable = cm->features.opfl_refine_type == REFINE_SWITCHABLE;
        avm_wb_write_bit(wb, is_opfl_switchable);
        if (!is_opfl_switchable) {
            avm_wb_write_bit(wb, cm->features.opfl_refine_type == REFINE_ALL);
        }
    }
}

static AVM_INLINE void write_global_motion_params(const WarpedMotionParams* params,
                                                  const WarpedMotionParams* ref_params, struct avm_write_bit_buffer* wb,
                                                  MvSubpelPrecision precision) {
    const int precision_loss = get_gm_precision_loss(precision);
    (void)precision_loss;

    const TransformationType type = params->wmtype;

    avm_wb_write_bit(wb, type != IDENTITY);
    if (type != IDENTITY) {
        avm_wb_write_bit(wb, type == ROTZOOM);
        if (type != ROTZOOM) {
            assert(type == AFFINE);
        }
    }

    if (type >= ROTZOOM) {
        avm_wb_write_signed_primitive_refsubexpfin(
            wb,
            GM_ALPHA_MAX + 1,
            SUBEXPFIN_K,
            (ref_params->wmmat[2] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS),
            (params->wmmat[2] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS));
        avm_wb_write_signed_primitive_refsubexpfin(wb,
                                                   GM_ALPHA_MAX + 1,
                                                   SUBEXPFIN_K,
                                                   (ref_params->wmmat[3] >> GM_ALPHA_PREC_DIFF),
                                                   (params->wmmat[3] >> GM_ALPHA_PREC_DIFF));
    }

    if (type >= AFFINE) {
        avm_wb_write_signed_primitive_refsubexpfin(wb,
                                                   GM_ALPHA_MAX + 1,
                                                   SUBEXPFIN_K,
                                                   (ref_params->wmmat[4] >> GM_ALPHA_PREC_DIFF),
                                                   (params->wmmat[4] >> GM_ALPHA_PREC_DIFF));
        avm_wb_write_signed_primitive_refsubexpfin(
            wb,
            GM_ALPHA_MAX + 1,
            SUBEXPFIN_K,
            (ref_params->wmmat[5] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS),
            (params->wmmat[5] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS));
    }

    if (type >= TRANSLATION) {
        const int trans_prec_diff = GM_TRANS_PREC_DIFF;
        const int trans_max       = GM_TRANS_MAX;

        avm_wb_write_signed_primitive_refsubexpfin(wb,
                                                   trans_max + 1,
                                                   SUBEXPFIN_K,
                                                   (ref_params->wmmat[0] >> trans_prec_diff),
                                                   (params->wmmat[0] >> trans_prec_diff));
        avm_wb_write_signed_primitive_refsubexpfin(wb,
                                                   trans_max + 1,
                                                   SUBEXPFIN_K,
                                                   (ref_params->wmmat[1] >> trans_prec_diff),
                                                   (params->wmmat[1] >> trans_prec_diff));
    }
}

static AVM_INLINE void write_global_motion(AV2_COMMON* const cm, struct avm_write_bit_buffer* wb) {
    int num_total_refs = cm->ref_frames_info.num_total_refs;
    assert(cm->cur_frame->num_ref_frames == num_total_refs);
    int frame;

    const SequenceHeader* const seq_params = &cm->seq_params;
    if (!seq_params->enable_global_motion) {
        return;
    }

    bool use_global_motion = false;
    for (frame = 0; frame < num_total_refs; ++frame) {
        if (cm->global_motion[frame].wmtype != IDENTITY) {
            use_global_motion = true;
            break;
        }
    }

    avm_wb_write_bit(wb, use_global_motion);
    if (!use_global_motion) {
        return;
    }

    int our_ref   = /*cpi->*/ cm->gm_info.base_model_our_ref;
    int their_ref = /*cpi->*/ cm->gm_info.base_model_their_ref;
    assert(IMPLIES(frame_is_sframe(cm), our_ref == num_total_refs));
    if (!frame_is_sframe(cm)) {
        avm_wb_write_primitive_quniform(wb, num_total_refs + 1, our_ref);
    }
    if (our_ref >= num_total_refs) {
        // Special case: Use IDENTITY model
        // Nothing more to code
        assert(their_ref == -1);
    } else {
        RefCntBuffer* buf = get_ref_frame_buf(cm, our_ref);
        assert(buf);
        int their_num_refs = buf->num_ref_frames;
        if (their_num_refs == 0) {
            // Special case: if an intra/key frame is used as a ref, use an
            // IDENTITY model
            // Nothing more to code
            assert(their_ref == -1);
        } else {
            avm_wb_write_primitive_quniform(wb, their_num_refs, their_ref);
        }
    }

    for (frame = 0; frame < num_total_refs; ++frame) {
        int                       temporal_distance;
        const RefCntBuffer* const ref_buf = get_ref_frame_buf(cm, frame);
        if (ref_buf->is_restricted) {
            cm->global_motion[frame].invalid = 1;
            continue;
        }
        const int ref_order_hint = ref_buf->display_order_hint;
        const int cur_order_hint = cm->cur_frame->display_order_hint;
        temporal_distance        = get_relative_dist(&seq_params->order_hint_info, cur_order_hint, ref_order_hint);

        if (temporal_distance == 0) {
            // Don't code global motion for frames at the same temporal instant
            assert(cm->global_motion[frame].wmtype == IDENTITY);
            continue;
        }

        WarpedMotionParams ref_params_;
        av2_scale_warp_model(
            &cm->base_global_motion_model, cm->base_global_motion_distance, &ref_params_, temporal_distance);
        WarpedMotionParams* ref_params = &ref_params_;

        write_global_motion_params(&cm->global_motion[frame], ref_params, wb, cm->features.fr_mv_precision);
        // TODO(sarahparker, debargha): The logic in the commented out code below
        // does not work currently and causes mismatches when resize is on.
        // Fix it before turning the optimization back on.
        /*
        YV12_BUFFER_CONFIG *ref_buf = get_ref_frame_yv12_buf(cpi, frame);
        if (cpi->source->y_crop_width == ref_buf->y_crop_width &&
            cpi->source->y_crop_height == ref_buf->y_crop_height) {
          write_global_motion_params(&cm->global_motion[frame],
                                     &cm->prev_frame->global_motion[frame], wb,
                                     cm->features.allow_high_precision_mv);
        } else {
          assert(cm->global_motion[frame].wmtype == IDENTITY &&
                 "Invalid warp type for frames of different resolutions");
        }
        */
        /*
        printf("Frame %d/%d: Enc Ref %d: %d %d %d %d\n",
               cm->current_frame.frame_number, cm->immediate_output_picture, frame,
               cm->global_motion[frame].wmmat[0],
               cm->global_motion[frame].wmmat[1],
        cm->global_motion[frame].wmmat[2], cm->global_motion[frame].wmmat[3]);
               */
    }
}


// New function based on HLS R18
static AVM_INLINE void write_uncompressed_header(
    /*AV2_COMP* cpi*/ AV2_COMMON* const cm, ObuType obu_type, struct avm_write_bit_buffer* saved_wb,
    struct avm_write_bit_buffer* wb) {
    int is_ras_frame = 0;
    //AV2_COMMON* const cm = &cpi->common;
    const SequenceHeader* const seq_params   = &cm->seq_params;
    const CommonQuantParams*    quant_params = &cm->quant_params;
    //MACROBLOCKD* const xd = &cpi->td.mb.e_mbd;
    CurrentFrame* const current_frame = &cm->current_frame;
    FeatureFlags* const features      = &cm->features;
    cm->current_frame.print_obu_type  = obu_type;

    if (cm->bridge_frame_info.is_bridge_frame) {
        assert(cm->cur_mfh_id == 0);
        avm_wb_write_uvlc(wb, cm->seq_params.seq_header_id);
        avm_wb_write_literal(wb, cm->bridge_frame_info.bridge_frame_ref_idx, seq_params->ref_frames_log2);
    } else {
        avm_wb_write_uvlc(wb, cm->cur_mfh_id);
        if (cm->cur_mfh_id == 0) {
            avm_wb_write_uvlc(wb, cm->seq_params.seq_header_id);
        }
    }

    if (seq_params->still_picture) {
        assert(cm->immediate_output_picture == 1);
        assert(current_frame->frame_type == KEY_FRAME);
    }

    if (!seq_params->single_picture_header_flag) {
        if (obu_type == OBU_LEADING_SEF || obu_type == OBU_REGULAR_SEF) {
            write_show_existing_frame(cm, wb);
            return;
        }

        bool frame_type_signaled = true;
        frame_type_signaled &= (obu_type != OBU_CLOSED_LOOP_KEY && obu_type != OBU_OPEN_LOOP_KEY);
        frame_type_signaled &= (obu_type != OBU_SWITCH);
        frame_type_signaled &= (obu_type != OBU_LEADING_TIP && obu_type != OBU_REGULAR_TIP);
        frame_type_signaled &= (!cm->bridge_frame_info.is_bridge_frame);

        if (obu_type == OBU_RAS_FRAME || obu_type == OBU_SWITCH) {
            avm_wb_write_bit(wb, cm->restricted_prediction_switch);
        } else if (frame_type_signaled) {
            const int is_inter_frame = (current_frame->frame_type == INTER_FRAME);
            avm_wb_write_bit(wb, is_inter_frame);
        }

        if (current_frame->frame_type == KEY_FRAME) {
            // When long term id is not in use for the sequence coding,
            // long_term_id will be set as -1, and number_of_bits_for_lt_frame_id
            // will be 0.
            avm_wb_write_literal(wb, current_frame->long_term_id + 1, seq_params->number_of_bits_for_lt_frame_id);
        }
        //else if ((cpi->is_ras_frame == 1 || obu_type == OBU_OPEN_LOOP_KEY) &&
        //    seq_params->number_of_bits_for_lt_frame_id != 0) {
        //    avm_wb_write_literal(wb, cm->num_ref_key_frames, 3);
        //    for (int i = 0; i < cm->num_ref_key_frames; i++) {
        //        avm_wb_write_literal(wb, cm->ref_long_term_ids[i],
        //            seq_params->number_of_bits_for_lt_frame_id);
        //    }
        //}

        if (cm->bridge_frame_info.is_bridge_frame) {
            if (cm->immediate_output_picture) {
                assert(0 && "Bridge frame immediate_output_picture is 1");
                //avm_internal_error(&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
                //    "Bridge frame immediate_output_picture is 1");
            }
        } else if (obu_type != OBU_OPEN_LOOP_KEY) {
            avm_wb_write_bit(wb, cm->immediate_output_picture);
        }

        if (!cm->immediate_output_picture) {
            if (cm->bridge_frame_info.is_bridge_frame) {
                if (cm->implicit_output_picture) {
                    assert(0 && "Bridge frame implicit_output_picture is not 0");
                    //avm_internal_error(&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
                    //    "Bridge frame implicit_output_picture is not 0");
                }
            } else {
                avm_wb_write_bit(wb, cm->implicit_output_picture);
            }
        } else {
            cm->implicit_output_picture = 0;
        }
        //cm->cur_frame->immediate_output_picture = cm->immediate_output_picture;
        //cm->cur_frame->implicit_output_picture = cm->implicit_output_picture;
    }
    int frame_size_override_flag = 0;

    if (seq_params->single_picture_header_flag) {
        assert(cm->width == seq_params->max_frame_width && cm->height == seq_params->max_frame_height);
    } else {
        if (cm->width > seq_params->max_frame_width || cm->height > seq_params->max_frame_height) {
            assert(0 && "Frame dimensions are larger than the maximum values");
            //avm_internal_error(&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
            //    "Frame dimensions are larger than the maximum values");
        }

        if (cm->bridge_frame_info.is_bridge_frame) {
            //const RefCntBuffer* ref_buf = get_ref_frame_buf(
            //    cm, cm->bridge_frame_info.bridge_frame_ref_idx_remapped);
            //if (current_frame->order_hint != ref_buf->order_hint) {
            //    assert(0 && "Bridge frame order_hint is not equal to ref_buf order_hint");
            //    //avm_internal_error(
            //    //    &cm->error, AVM_CODEC_UNSUP_BITSTREAM,
            //    //    "Bridge frame order_hint is not equal to ref_buf order_hint");
            //}
            //if (current_frame->display_order_hint != ref_buf->display_order_hint) {
            //    assert(0 && "Bridge frame display_order_hint is not equal to "
            //        "ref_buf display_order_hint");
            //    //avm_internal_error(&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
            //    //    "Bridge frame display_order_hint is not equal to "
            //    //    "ref_buf display_order_hint");
            //}
            //if (current_frame->frame_number != ref_buf->order_hint) {
            //    assert(0 && "Bridge frame frame_number is not equal to ref_buf order_hint");
            //    //avm_internal_error(
            //    //    &cm->error, AVM_CODEC_UNSUP_BITSTREAM,
            //    //    "Bridge frame frame_number is not equal to ref_buf order_hint");
            //}
        } else {
            frame_size_override_flag = frame_is_sframe(cm)
                ? 1
                : (cm->width != seq_params->max_frame_width || cm->height != seq_params->max_frame_height);
            if (!frame_is_sframe(cm)) {
                avm_wb_write_bit(wb, frame_size_override_flag);
            }
            avm_wb_write_literal(
                wb, current_frame->order_hint, seq_params->order_hint_info.order_hint_bits_minus_1 + 1);
        }

        if (!frame_is_sframe(cm) && !frame_is_intra_only(cm)) {
            if (cm->bridge_frame_info.is_bridge_frame) {
                if (cm->features.signal_primary_ref_frame != 0) {
                    assert(0 && "Bridge frame signal_primary_ref_frame is not 0");
                    //avm_internal_error(&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
                    //    "Bridge frame signal_primary_ref_frame is not 0");
                }
            } else {
                int signal_primary_ref_frame = cm->features.signal_primary_ref_frame;
                avm_wb_write_literal(wb, signal_primary_ref_frame, 1);
                if (obu_type != OBU_REGULAR_TIP && obu_type != OBU_LEADING_TIP) {
                    avm_wb_write_bit(wb, features->cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED);
                }
                if (signal_primary_ref_frame) {
                    avm_wb_write_literal(wb, features->primary_ref_frame, PRIMARY_REF_BITS);
                }
                if (features->primary_ref_frame >= cm->ref_frames_info.num_total_refs &&
                    features->primary_ref_frame != PRIMARY_REF_NONE) {
                    assert(0 && "Invalid primary_ref_frame");
                    //avm_internal_error(&cm->error, AVM_CODEC_ERROR,
                    //    "Invalid primary_ref_frame");
                }
            }
        }
    }

    if (obu_type == OBU_OPEN_LOOP_KEY) {
        //cpi->olk_encountered = 1;
        cm->last_olk_disp_order_hint = cm->current_frame.display_order_hint;
        cm->last_olk_order_hint      = cm->current_frame.order_hint;
        // it needs to be this way since ref_frame_map is not updated yet here not
        // as update_frame_buffers()
        // In this encoder, the OLK updates only one reference slot
        cm->olk_refresh_frame_flags[cm->mlayer_id] = current_frame->refresh_frame_flags;
    }
    //else if (obu_type == OBU_CLOSED_LOOP_KEY ||
    //    (cm->is_leading_picture == 0 &&
    //        cpi->gf_group.update_type[cpi->gf_group.index] !=
    //        FWD_KF_OVERLAY_UPDATE &&
    //        cpi->gf_group.update_type[cpi->gf_group.index] !=
    //        FWD_KF_SUCCESSOR_UPDATE)) {  // first regular frame,
    //                                     // olk_encountered is set 0
    //    cpi->olk_encountered = 0;
    //    cm->olk_refresh_frame_flags[cm->mlayer_id] = INVALID_IDX;
    //    cm->olk_co_vcl_refresh_frame_flags[cm->mlayer_id] = INVALID_IDX;
    //    cm->prev_olk_co_vcl_refresh_frame_flags[cm->mlayer_id] = INVALID_IDX;
    //}
    //else if (cpi->olk_encountered && cm->current_frame.display_order_hint >=
    //    cm->last_olk_disp_order_hint) {
    //    // This is a frame within the same TU as the OLK. Cannot refresh it either.
    //    cm->olk_refresh_frame_flags[cm->mlayer_id] |=
    //        current_frame->refresh_frame_flags;
    //}

    if (obu_type == OBU_CLOSED_LOOP_KEY || obu_type == OBU_OPEN_LOOP_KEY) {
        int refresh_idx = -1;
        if (obu_type == OBU_CLOSED_LOOP_KEY && seq_params->max_mlayer_id == 0) {
            if (current_frame->refresh_frame_flags != ((1 << seq_params->ref_frames) - 1)) {
                assert(0 && "Invalid refresh_frame_flags for CLK");
                //avm_internal_error(
                //    &cm->error, AVM_CODEC_UNSUP_BITSTREAM,
                //    "CLK frame should have refresh_frame_flags equals to "
                //    "%d when max_mlayer_id = 0",
                //    ((1 << seq_params->ref_frames) - 1));
            }
        } else {
            if (cm->seq_params.enable_short_refresh_frame_flags) {
                for (int i = 0; i < cm->seq_params.ref_frames; ++i) {
                    if ((current_frame->refresh_frame_flags >> i) & 1) {
                        refresh_idx = i;
                        break;
                    }
                }
                avm_wb_write_literal(wb, refresh_idx, seq_params->ref_frames_log2);
            } else {
                avm_wb_write_literal(wb, current_frame->refresh_frame_flags, cm->seq_params.ref_frames);
            }
        }
    } else {
        if (cm->bridge_frame_info.is_bridge_frame) {
            avm_wb_write_literal(wb, cm->bridge_frame_info.bridge_frame_overwrite_flag, 1);

            if (!cm->bridge_frame_info.bridge_frame_overwrite_flag) {
                if (current_frame->refresh_frame_flags != (1 << cm->bridge_frame_info.bridge_frame_ref_idx)) {
                    assert(0 &&
                           "Bridge frame refresh_frame_flags is not equal to 1 "
                           "<< bridge_frame_ref_idx");
                    //avm_internal_error(
                    //&cm->error, AVM_CODEC_UNSUP_BITSTREAM,
                    //"Bridge frame refresh_frame_flags is not equal to 1 "
                    //"<< bridge_frame_ref_idx");
                }
            }
        }

        if (!cm->bridge_frame_info.is_bridge_frame || cm->bridge_frame_info.bridge_frame_overwrite_flag) {
            // Shown keyframes and switch-frames automatically refreshes all reference
            // frames.  For all other frame types, we need to write
            // refresh_frame_flags.
            // For RAS frames with max_mlayer_id == 0, the decoder derives the refresh
            // flags. Therefore, we do not signal them in the bitstream.
            const bool skip_refresh_flags_for_ras = (is_ras_frame == 1 && seq_params->max_mlayer_id == 0);
            const bool is_inter_or_sframe         = (current_frame->frame_type == INTER_FRAME ||
                                             current_frame->frame_type == S_FRAME);

            if ((is_inter_or_sframe && !skip_refresh_flags_for_ras) || current_frame->frame_type == INTRA_ONLY_FRAME) {
                if (cm->seq_params.enable_short_refresh_frame_flags &&
                    !(current_frame->frame_type == KEY_FRAME && !cm->immediate_output_picture) &&
                    !frame_is_sframe(cm)) {
                    const bool has_refresh_frame_flags = current_frame->refresh_frame_flags != 0;
                    assert(!(current_frame->refresh_frame_flags & (current_frame->refresh_frame_flags - 1)));
                    avm_wb_write_literal(wb, has_refresh_frame_flags, 1);
                    if (has_refresh_frame_flags) {
                        int refresh_idx = 0;
                        for (int i = 0; i < cm->seq_params.ref_frames; ++i) {
                            if ((current_frame->refresh_frame_flags >> i) & 1) {
                                refresh_idx = i;
                                break;
                            }
                        }
                        avm_wb_write_literal(wb, refresh_idx, seq_params->ref_frames_log2);
                    }
                } else {
                    avm_wb_write_literal(wb, current_frame->refresh_frame_flags, cm->seq_params.ref_frames);
                }
            }
        }
    }

    if (current_frame->frame_type == KEY_FRAME) {
        write_frame_size(cm, frame_size_override_flag, wb);
        write_screen_content_params(cm, wb);
        write_intrabc_params(cm, wb);
    } else {
        if (current_frame->frame_type == INTRA_ONLY_FRAME) {
            write_frame_size(cm, frame_size_override_flag, wb);
            write_screen_content_params(cm, wb);
            write_intrabc_params(cm, wb);
        } else if (current_frame->frame_type == INTER_FRAME || frame_is_sframe(cm)) {
            //MV_REFERENCE_FRAME ref_frame;
            // By default, no need to signal ref mapping indices in NRS because
            // decoder can derive them unless order_hint is not available. Explicit
            // signaling happens only when enabled by the command line flag or in
            // error resilient mode
            const int explicit_ref_frame_map = (is_ras_frame == 1 || frame_is_sframe(cm) ||
                                                (seq_params->enable_explicit_ref_frame_map &&
                                                 !cm->implicit_ref_frame_map)) &&
                !cm->bridge_frame_info.is_bridge_frame;
            if (!frame_is_intra_only(cm) && !frame_is_sframe(cm) && seq_params->enable_explicit_ref_frame_map &&
                !cm->bridge_frame_info.is_bridge_frame) {
                avm_wb_write_bit(wb, explicit_ref_frame_map);
            }
            if (explicit_ref_frame_map) {
                const int max_num_ref_frames = AVMMIN(seq_params->ref_frames, INTER_REFS_PER_FRAME);
                if (cm->ref_frames_info.num_total_refs < 0 || cm->ref_frames_info.num_total_refs > max_num_ref_frames) {
                    assert(0 && "Invalid num_total_refs");
                    //avm_internal_error(&cpi->common.error, AVM_CODEC_ERROR,
                    //    "Invalid num_total_refs");
                }
                avm_wb_write_literal(wb, cm->ref_frames_info.num_total_refs, MAX_REFS_PER_FRAME_LOG2);
                for (int i = 0; i < cm->ref_frames_info.num_total_refs; ++i) {
                    avm_wb_write_literal(wb, get_ref_frame_map_idx(cm, i), cm->seq_params.ref_frames_log2);
                }
            }

            if (!frame_is_sframe(cm) && frame_size_override_flag && !cm->bridge_frame_info.is_bridge_frame) {
                // TODO: Port this
                //write_frame_size_with_refs(cm, explicit_ref_frame_map, wb);
            } else {
                write_frame_size(cm, frame_size_override_flag, wb);
            }

            if (obu_type != OBU_REGULAR_TIP && obu_type != OBU_LEADING_TIP &&
                current_frame->frame_type == INTER_FRAME) {
                encode_bru_active_info(cm, wb);
            }
            if (cm->bru.frame_inactive_flag || cm->bridge_frame_info.is_bridge_frame) {
                cm->features.disable_cdf_update = 1;
            }
            //for (ref_frame = 0; ref_frame < cm->ref_frames_info.num_total_refs;
            //    ++ref_frame) {
            //    assert(get_ref_frame_map_idx(cm, ref_frame) != INVALID_IDX);
            //}

            if (frame_might_allow_ref_frame_mvs(cm)) {
                avm_wb_write_bit(wb, features->allow_ref_frame_mvs);
            } else {
                assert(features->allow_ref_frame_mvs == 0);
            }
            if (features->allow_ref_frame_mvs &&
                // NOTE: at the encoder side num_total_refs doesnot include
                // restricted reference
                cm->ref_frames_info.num_valid_refs_with_restricted_ref > 1) {
                // Write TMVP sampling mode
                if (block_size_high[seq_params->sb_size] > 64) {
                    assert(cm->tmvp_sample_step == 1 || cm->tmvp_sample_step == 2);
                    avm_wb_write_bit(wb, cm->tmvp_sample_step - 1);
                } else {
                    assert(cm->tmvp_sample_step == 1);
                }
            }

            if (cm->seq_params.enable_tip && features->allow_ref_frame_mvs &&
                cm->ref_frames_info.num_valid_refs_with_restricted_ref >= 2 && !cm->bridge_frame_info.is_bridge_frame &&
                !cm->bru.frame_inactive_flag) {
                if (cm->seq_params.enable_tip == 1) {
                    if (obu_type != OBU_LEADING_TIP && obu_type != OBU_REGULAR_TIP) {
                        avm_wb_write_bit(wb, features->tip_frame_mode == TIP_FRAME_AS_REF);
                    }
                } else {
                    avm_wb_write_bit(wb, features->tip_frame_mode == TIP_FRAME_AS_REF);
                }
                write_frame_opfl_refine_type(cm, wb);
                if (features->tip_frame_mode && cm->seq_params.enable_tip_hole_fill) {
                    avm_wb_write_bit(wb, features->allow_tip_hole_fill);
                }

                if (features->tip_frame_mode && is_unequal_weighted_tip_allowed(cm)) {
                    avm_wb_write_literal(wb, cm->tip_global_wtd_index, 3);
                }

                if (features->tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
                    avm_wb_write_bit(wb, cm->tip_global_motion.as_int == 0);
                    if (cm->tip_global_motion.as_int != 0) {
                        avm_wb_write_literal(wb, abs(cm->tip_global_motion.as_mv.row), 4);
                        avm_wb_write_literal(wb, abs(cm->tip_global_motion.as_mv.col), 4);
                        if (cm->tip_global_motion.as_mv.row != 0) {
                            avm_wb_write_bit(wb, cm->tip_global_motion.as_mv.row < 0);
                        }
                        if (cm->tip_global_motion.as_mv.col != 0) {
                            avm_wb_write_bit(wb, cm->tip_global_motion.as_mv.col < 0);
                        }
                    }
                    avm_wb_write_bit(wb, cm->tip_interp_filter == MULTITAP_SHARP);
                    if (cm->tip_interp_filter != MULTITAP_SHARP) {
                        avm_wb_write_bit(wb, cm->tip_interp_filter == EIGHTTAP_REGULAR);
                    }
                }
            } else {
                if (!cm->bru.frame_inactive_flag && !cm->bridge_frame_info.is_bridge_frame) {
                    write_frame_opfl_refine_type(cm, wb);
                }
            }

            if (!cm->bru.frame_inactive_flag && !cm->bridge_frame_info.is_bridge_frame &&
                (!cm->seq_params.enable_tip || features->tip_frame_mode != TIP_FRAME_AS_OUTPUT)) {
                write_screen_content_params(cm, wb);
                write_intrabc_params(cm, wb);
                write_frame_max_drl_bits(cm, wb);
                if (!features->cur_frame_force_integer_mv) {
                    avm_wb_write_bit(wb, features->fr_mv_precision == MV_PRECISION_QTR_PEL);
                    if (features->fr_mv_precision != MV_PRECISION_QTR_PEL) {
                        assert(features->fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL ||
                               features->fr_mv_precision == MV_PRECISION_HALF_PEL);
                        avm_wb_write_bit(wb, features->fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL);
                    }

                    assert(features->fr_mv_precision == features->most_probable_fr_mv_precision);
                }
#if CONFIG_DEBUG
                else {
                    assert(features->fr_mv_precision == MV_PRECISION_ONE_PEL);
                }
                assert(
                    IMPLIES(features->cur_frame_force_integer_mv, features->fr_mv_precision == MV_PRECISION_ONE_PEL));
#endif

                write_frame_interp_filter(features->interp_filter, wb);
                int seq_enabled_motion_modes   = seq_params->seq_enabled_motion_modes;
                int frame_enabled_motion_modes = features->enabled_motion_modes;
                assert((frame_enabled_motion_modes & (1 << SIMPLE_TRANSLATION)) != 0);

                if (cm->seq_params.seq_frame_motion_modes_present_flag) {
                    for (int motion_mode = INTERINTRA; motion_mode < MOTION_MODES; motion_mode++) {
                        if (seq_enabled_motion_modes & (1 << motion_mode)) {
                            int enabled = (frame_enabled_motion_modes & (1 << motion_mode)) != 0 ? 1 : 0;
                            avm_wb_write_bit(wb, enabled);
                        } else {
                            assert((frame_enabled_motion_modes & (1 << motion_mode)) == 0);
                        }
                    }
                }
                assert(IMPLIES(!cm->seq_params.seq_frame_motion_modes_present_flag,
                               features->enabled_motion_modes == cm->seq_params.seq_enabled_motion_modes));
            }
        }
    }

    if (cm->bru.frame_inactive_flag || cm->bridge_frame_info.is_bridge_frame) {
        if (seq_params->film_grain_params_present && (cm->immediate_output_picture || cm->implicit_output_picture)) {
            encode_film_grain(cm, wb);
        }

        // TODO: Add frame contexts
        //cm->cur_frame->frame_context = *cm->fc;

        return;
    }

    if (features->tip_frame_mode != TIP_FRAME_AS_OUTPUT) {
        avm_wb_write_bit(wb, features->disable_cdf_update);

        write_tile_info(cm, saved_wb, wb);

        encode_quantization(quant_params, av2_num_planes(cm), &cm->seq_params, wb);
        encode_segmentation(cm, wb);
        encode_qm_params(cm, wb);

        const DeltaQInfo* const delta_q_info = &cm->delta_q_info;
        if (delta_q_info->delta_q_present_flag) {
            assert(quant_params->base_qindex > 0);
        }
        if (quant_params->base_qindex > 0) {
            avm_wb_write_bit(wb, delta_q_info->delta_q_present_flag);
            if (delta_q_info->delta_q_present_flag) {
                avm_wb_write_literal(wb, get_msb(delta_q_info->delta_q_res), 2);
                //xd->current_base_qindex = quant_params->base_qindex;
            }
        }

        if (quant_params->using_qmatrix) {
            const struct segmentation* seg         = &cm->seg;
            const int                  max_seg_num = seg->enable_ext_seg ? MAX_SEGMENTS : MAX_SEGMENTS_8;
            for (int i = 0; i < max_seg_num; i++) {
                const int qindex = av2_get_qindex(seg, i, quant_params->base_qindex, cm->seq_params.bit_depth);

                bool lossless = qindex == 0 && (quant_params->y_dc_delta_q + cm->seq_params.base_y_dc_delta_q <= 0) &&
                    (quant_params->u_dc_delta_q + cm->seq_params.base_uv_dc_delta_q <= 0) &&
                    (quant_params->v_dc_delta_q + cm->seq_params.base_uv_dc_delta_q <= 0) &&
                    (quant_params->u_ac_delta_q + cm->seq_params.base_uv_ac_delta_q <= 0) &&
                    (quant_params->v_ac_delta_q + cm->seq_params.base_uv_ac_delta_q <= 0);

                if (!lossless && (quant_params->qm_index_bits > 0)) {
#if CONFIG_QM_DEBUG
                    printf("[ENC-FRM] qm_index[%d]: %d\n", i, quant_params->qm_index[i]);
#endif
                    avm_wb_write_literal(wb, quant_params->qm_index[i], quant_params->qm_index_bits);
                }
            }
        }

        // Encode adaptive frame-level TCQ flag, if applicable.
        // Basic frame-level strategy: enable for keyframes only.
        // This can be extended in other ways (e.g., include alt-ref).
        if (features->coded_lossless) {
            assert(features->tcq_mode == 0);
        } else if (seq_params->enable_tcq >= TCQ_8ST_FR) {
            avm_wb_write_bit(wb, features->tcq_mode != 0);
        } else {
            assert(features->tcq_mode == seq_params->enable_tcq);
        }

        if (features->coded_lossless || !cm->seq_params.enable_parity_hiding || features->tcq_mode) {
            assert(features->allow_parity_hiding == false);
        } else {
            avm_wb_write_bit(wb, features->allow_parity_hiding);
        }
    } else {
        if (cm->seq_params.enable_tip_explicit_qp) {
            avm_wb_write_literal(
                wb,
                quant_params->base_qindex,
                cm->seq_params.bit_depth == /*AVM_BITS_8*/ SVT_EIGHT_BIT ? QINDEX_BITS_UNEXT : QINDEX_BITS);
            if (av2_num_planes(cm) > 1 && cm->seq_params.uv_ac_delta_q_enabled) {
                const int diff_uv_delta = (quant_params->u_ac_delta_q != quant_params->v_ac_delta_q);
                if (cm->seq_params.separate_uv_delta_q) {
                    avm_wb_write_bit(wb, diff_uv_delta);
                }
                write_delta_q(wb, quant_params->u_ac_delta_q);
                if (diff_uv_delta) {
                    write_delta_q(wb, quant_params->v_ac_delta_q);
                }
            }
        }
    }

    if (features->all_lossless) {
    } else {
        if (!features->coded_lossless) {
            encode_loopfilter(cm, wb);

            encode_gdf(cm, wb);

            encode_cdef(cm, wb);
        }
        encode_restoration_mode(cm, wb);
        if (!features->coded_lossless && cm->seq_params.enable_ccso) {
            encode_ccso(cm, wb);
        }
    }
    if (features->tip_frame_mode == TIP_FRAME_AS_OUTPUT) {
        if (cm->seq_params.enable_lf_sub_pu && cm->features.allow_lf_sub_pu && cm->lf.apply_deblocking_filter_tip) {
            write_tile_info(cm, saved_wb, wb);
        }

        if (seq_params->film_grain_params_present && (cm->immediate_output_picture || cm->implicit_output_picture)) {
            encode_film_grain(cm, wb);
        }
        return;
    }

    // Write TX mode
    if (features->coded_lossless) {
        assert(features->tx_mode == ONLY_4X4);
    } else {
        avm_wb_write_bit(wb, features->tx_mode == TX_MODE_SELECT);
    }

    if (!frame_is_intra_only(cm)) {
        const int use_hybrid_pred = current_frame->reference_mode == REFERENCE_MODE_SELECT;

        avm_wb_write_bit(wb, use_hybrid_pred);
    }

    if (current_frame->skip_mode_info.skip_mode_allowed) {
        avm_wb_write_bit(wb, current_frame->skip_mode_info.skip_mode_flag);
    }

    if (!frame_is_intra_only(cm) && seq_params->enable_bawp) {
        avm_wb_write_bit(wb, features->enable_bawp);
    }

    if (!frame_is_intra_only(cm) && (features->enabled_motion_modes & (1 << WARP_DELTA)) != 0) {
        avm_wb_write_bit(wb, features->allow_warpmv_mode);
    } else {
        assert(IMPLIES(!frame_is_intra_only(cm), !features->allow_warpmv_mode));
    }

    avm_wb_write_literal(wb, features->reduced_tx_set_used, 2);

    if (!frame_is_intra_only(cm)) {
        write_global_motion(cm, wb);
    }

    if (seq_params->film_grain_params_present && (cm->immediate_output_picture || cm->implicit_output_picture)) {
        encode_film_grain(cm, wb);
    }
}

/* =========================================================================
 * write_tile_indices_in_tilegroup
 * Ported verbatim from avm-a/av2/encoder/bitstream.c.
 * With n_log2_tiles=0 (1×1 tile grid) this function writes nothing and
 * returns 0 immediately.
 * ========================================================================= */
static uint32_t write_tile_indices_in_tilegroup(const AV2_COMMON* const cm, struct avm_write_bit_buffer* wb,
                                                int start_tile, int end_tile, int tiles_log2,
                                                int tile_start_and_end_present_flag) {
    (void)cm;
    uint32_t size = 0;

    if (!tiles_log2) {
        return size;
    }

    avm_wb_write_bit(wb, tile_start_and_end_present_flag);

    if (tile_start_and_end_present_flag) {
        avm_wb_write_literal(wb, start_tile, tiles_log2);
        avm_wb_write_literal(wb, end_tile, tiles_log2);
    }
    /* AVM_FUTURE: BRU tile-active bitmap
    if (cm->bru.enabled) {
        const int num_tiles = cm->tiles.cols * cm->tiles.rows;
        if (num_tiles > 1) {
            for (int tile_idx = start_tile; tile_idx <= end_tile; tile_idx++) {
                const int active_bitmap_byte = tile_idx >> 3;
                const int active_bitmap_bit  = tile_idx & 7;
                const int tile_active_mode   =
                    (cm->tiles.tile_active_bitmap[active_bitmap_byte] >>
                     active_bitmap_bit) & 1;
                avm_wb_write_bit(wb, tile_active_mode);
            }
        }
    }
    */
    size = avm_wb_bytes_written(wb);
    return size;
}

/* =========================================================================
 * write_tilegroup_header
 * Ported from avm-a/av2/encoder/bitstream.c.
 *
 * Active path (OBU_CLOSED_LOOP_KEY, start=end=0, 1×1 grid):
 *   1. first_tile_group_in_frame  (1 bit = 1)
 *   2. write_uncompressed_header  (frame header bits)
 *   3. write_tile_indices_in_tilegroup  (writes nothing for n_log2_tiles=0)
 *
 * Returns byte count of the header (avm_wb_bytes_written rounds up),
 * which is the offset at which tile data must start.
 * ========================================================================= */
static uint32_t write_tilegroup_header(AV2_COMMON* cm, ObuType obu_type, struct avm_write_bit_buffer* saved_wb,
                                       uint8_t* const dst, int num_tilegroups, int start_tile_idx, int end_tile_idx) {
    struct avm_write_bit_buffer wb = {dst, 0};

    const int first_tile_group_in_frame = (start_tile_idx == 0) ? 1 : 0;

    bool send_first_tile_group_indication = true;
    send_first_tile_group_indication &= (obu_type != OBU_REGULAR_SEF);
    send_first_tile_group_indication &= (obu_type != OBU_LEADING_SEF);
    send_first_tile_group_indication &= (obu_type != OBU_REGULAR_TIP);
    send_first_tile_group_indication &= (obu_type != OBU_LEADING_TIP);
    send_first_tile_group_indication &= (obu_type != OBU_BRIDGE_FRAME);

    if (send_first_tile_group_indication) {
        avm_wb_write_bit(&wb, first_tile_group_in_frame);
    }

    const int send_uncompressed_header_flag = frame_is_sframe(cm);
    if (!first_tile_group_in_frame) {
        avm_wb_write_bit(&wb, send_uncompressed_header_flag);
    }

    if (first_tile_group_in_frame || send_uncompressed_header_flag) {
        write_uncompressed_header(cm, obu_type, saved_wb, &wb);
    }

    // AVM_FUTURE: skip_tile_indices path for SEF / TIP / bridge / BRU-inactive:
    bool skip_tile_indices = false;
    skip_tile_indices |= cm->bru.frame_inactive_flag;
    skip_tile_indices |= cm->bridge_frame_info.is_bridge_frame;
    skip_tile_indices |= (obu_type == OBU_LEADING_SEF || obu_type == OBU_REGULAR_SEF);
    skip_tile_indices |= (obu_type == OBU_LEADING_TIP || obu_type == OBU_REGULAR_TIP);
    if (skip_tile_indices) {
        av2_add_trailing_bits(&wb);
        return avm_wb_bytes_written(&wb);
    }

    const CommonTileParams* const tiles                           = &cm->tiles;
    const int                     n_log2_tiles                    = tiles->log2_rows + tiles->log2_cols;
    const int                     tile_start_and_end_present_flag = (num_tilegroups > 1);
    write_tile_indices_in_tilegroup(
        cm, &wb, start_tile_idx, end_tile_idx, n_log2_tiles, tile_start_and_end_present_flag);

    return avm_wb_bytes_written(&wb);
}

/* Forward declarations — av2_fill_common_from_svt2 and write_tilegroup_header
 * are defined at the bottom of this file, after write_uncompressed_header.  */
// static void av2_fill_common_from_svt2(AV2_COMMON* cm,
//     PictureParentControlSet* ppcs, SequenceControlSet* scs);
// static uint32_t write_tilegroup_header(AV2_COMMON* cm, ObuType obu_type,
//     struct avm_write_bit_buffer* saved_wb, uint8_t* const dst,
//     int num_tilegroups, int start_tile_idx, int end_tile_idx);

/*
 * svt_avm_write_frame_obu — AVM tile-group OBU for key and inter frames.
 *
 * Frame type dispatch:
 *   KEY_FRAME  → OBU_CLOSED_LOOP_KEY    (4)
 *   other      → OBU_REGULAR_TILE_GROUP (7)
 *
 * Tile-group OBU payload layout:
 *   [write_tilegroup_header]  first_tile_group_in_frame + frame_header + tile_indices
 *   [tile data]               tile_size_prefix? + entropy-coded tile bytes
 */
SvtErrorType svt_avm_write_frame_obu(Bitstream* bitstream_ptr, PictureControlSet* pcs, uint8_t show_existing) {
    OutputBitstreamUnit*     output_bitstream_ptr = (OutputBitstreamUnit*)bitstream_ptr->output_bitstream_ptr;
    PictureParentControlSet* ppcs                 = pcs->ppcs;
    Av1Common* const         cm                   = ppcs->av1_cm;
    const uint16_t           tile_cnt             = cm->tiles_info.tile_rows * cm->tiles_info.tile_cols;
    FrameHeader*             frm_hdr              = &ppcs->frm_hdr;

    const size_t offset = (size_t)(output_bitstream_ptr->buffer_av1 - output_bitstream_ptr->buffer_begin_av1);
    const size_t required_header_capacity = offset + svt_aom_get_out_buffer_size(pcs->frame_width, pcs->frame_height);
    if (required_header_capacity > UINT32_MAX) {
        return SVT_ErrorBadParameter;
    }
    if (required_header_capacity > output_bitstream_ptr->size) {
        const SvtErrorType err = svt_realloc_output_bitstream_unit(output_bitstream_ptr,
                                                                   (uint32_t)required_header_capacity);
        if (err != SVT_ErrorNone) {
            return err;
        }
    }
    uint8_t* data = output_bitstream_ptr->buffer_av1;

    /* Select AVM OBU type based on frame role. A show-existing output must be
     * emitted as SEF OBU, not as a regular tile-group OBU. */
    const bool    tip_output = !show_existing && ppcs->av2_cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT;
    const ObuType obu_type   = show_existing
        ? (ppcs->av2_cm->is_leading_picture ? OBU_LEADING_SEF : OBU_REGULAR_SEF)
        : (tip_output ? (ppcs->av2_cm->is_leading_picture ? OBU_LEADING_TIP : OBU_REGULAR_TIP)
                      : ((frm_hdr->frame_type == KEY_FRAME) ? OBU_CLOSED_LOOP_KEY : OBU_REGULAR_TILE_GROUP));

    if (show_existing) {
        /* Map AV1-style show_existing_frame index to AV2 SEF syntax fields. */
        ppcs->av2_cm->sef_ref_fb_idx        = frm_hdr->show_existing_frame;
        ppcs->av2_cm->derive_sef_order_hint = 1;
    }

    const uint32_t obu_header_size = write_obu_header_avm(obu_type, 0, ppcs->av2_cm->mlayer_id, data);
    size_t         curr_data_size  = obu_header_size;

    /* Tile-group header: first_tile_group_in_frame + frame header + tile indices */
    struct avm_write_bit_buffer saved_wb = {data, 0};

    curr_data_size += write_tilegroup_header(ppcs->av2_cm,
                                             obu_type,
                                             &saved_wb,
                                             data + curr_data_size,
                                             /*num_tilegroups=*/1,
                                             /*start_tile=*/0,
                                             /*end_tile=*/0);

    if (!show_existing && !tip_output) {
        for (int tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
            const int32_t tile_size = pcs->ec_info[tile_idx]->ec->ec_writer.pos;
            if (tile_size < 0) {
                return SVT_ErrorBadParameter;
            }
            uint8_t tile_size_bytes = 0;

            if (tile_idx != tile_cnt - 1 && tile_cnt > 1) {
                tile_size_bytes = pcs->tile_size_bytes_minus_1 + 1;
            }

            OutputBitstreamUnit* ec_output_bitstream_ptr =
                (OutputBitstreamUnit*)pcs->ec_info[tile_idx]->ec->ec_output_bitstream_ptr;

            /* Grow the OBU buffer before writing the tile size prefix or tile payload. */
            const size_t data_size = (size_t)tile_size + curr_data_size + tile_size_bytes +
                10 /* max ULEB128 length_field_size */ +
                (size_t)(output_bitstream_ptr->buffer_av1 - output_bitstream_ptr->buffer_begin_av1);
            if (data_size >= UINT32_MAX) {
                return SVT_ErrorBadParameter;
            }

            if (output_bitstream_ptr->size < data_size) {
                const SvtErrorType err = svt_realloc_output_bitstream_unit(output_bitstream_ptr,
                                                                           (uint32_t)data_size + 1);
                if (err != SVT_ErrorNone) {
                    return err;
                }
                data = output_bitstream_ptr->buffer_av1;
            }

            if (tile_size_bytes) {
                avm_mem_put_varsize(data + curr_data_size, tile_size_bytes, tile_size - 1);
            }
            svt_memcpy(data + curr_data_size + tile_size_bytes, ec_output_bitstream_ptr->buffer_begin_av1, tile_size);
            curr_data_size += tile_size + tile_size_bytes;
        }
    }

    if (curr_data_size - obu_header_size > UINT32_MAX) {
        return SVT_ErrorBadParameter;
    }
    const uint32_t obu_payload_size  = (uint32_t)(curr_data_size - obu_header_size);
    const size_t   length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    if (write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data) != SVT_AOM_CODEC_OK) {
        assert(0);
        return SVT_ErrorBadParameter;
    }

    curr_data_size += length_field_size;
    data += curr_data_size;

    output_bitstream_ptr->buffer_av1 = data;
    return SVT_ErrorNone;
}

int64_t get_tip_output_rate(const AV2_COMMON* cm, int_mv motion, InterpFilter filter) {
    if (!allow_tip_direct_output(cm) || !cm->cur_frame || abs(motion.as_mv.row) > 15 || abs(motion.as_mv.col) > 15 ||
        (unsigned int)filter > MULTITAP_SHARP) {
        return -1;
    }

    AV2_COMMON*   cm_tmp = (AV2_COMMON*)svt_aom_malloc(sizeof(*cm_tmp));
    RefCntBuffer* frame  = (RefCntBuffer*)svt_aom_malloc(sizeof(*frame));
    if (!cm_tmp || !frame) {
        svt_aom_free(cm_tmp);
        svt_aom_free(frame);
        return -1;
    }
    *cm_tmp           = *cm;
    *frame            = *cm->cur_frame;
    cm_tmp->cur_frame = frame;
    svt_av2_tip_prepare_output_state(cm_tmp);
    cm_tmp->features.coded_lossless = cm_tmp->features.all_lossless = 0;
    cm_tmp->tip_global_motion                                       = motion;
    cm_tmp->tip_interp_filter                                       = filter;

    // A TIP header has no tile data
    // 4 KiB comfortably bounds its fixed syntax and max references.
    uint8_t                     data[4096]  = {0};
    struct avm_write_bit_buffer saved_wb    = {data, 0};
    const ObuType               type        = cm_tmp->is_leading_picture ? OBU_LEADING_TIP : OBU_REGULAR_TIP;
    // The OBU header of an embedded layer > 0 has an extension byte
    const uint32_t header_size  = write_obu_header_avm(type, 0, cm->mlayer_id, data);
    const uint32_t payload_size = write_tilegroup_header(cm_tmp, type, &saved_wb, data + header_size, 1, 0, 0);
    const size_t   obu_size     = header_size + payload_size;
    const int64_t  rate         = (int64_t)(obu_size + avm_uleb_size_in_bytes(obu_size)) << 8;
    svt_aom_free(frame);
    svt_aom_free(cm_tmp);
    return rate;
}
