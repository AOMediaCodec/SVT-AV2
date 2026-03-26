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



#include "entropy_coding.h"   /* AomWriteBitBuffer, svt_aom_wb_*, Bitstream, scs, pcs types */
#include "avm/avm_integer.h"  /* avm_uleb_encode, avm_uleb_size_in_bytes */

#include <string.h>           /* memmove */
#include <assert.h>

/* -------------------------------------------------------------------------
 * Local helpers (mirrors of statics in entropy_coding.c)
 * ---------------------------------------------------------------------- */

/* Variable-width little-endian store — same as entropy_coding.c static */
static void avm_mem_put_varsize(uint8_t *const dst, const int sz, const int val) {
    switch (sz) {
    case 1: dst[0] = (uint8_t)(val & 0xff);                                       break;
    case 2: mem_put_le16(dst, val);                                                 break;
    case 3: mem_put_le24(dst, val);                                                 break;
    case 4: mem_put_le32(dst, val);                                                 break;
    default: assert(0 && "avm_mem_put_varsize: invalid size");                      break;
    }
}

/*
 * Write the 1-byte AVM OBU header.
 * Returns 1 (base layer, no extension byte needed).
 */
static uint32_t write_obu_header_avm(ObuType obu_type, int temporal_id, uint8_t *const dst) {
    AomWriteBitBuffer wb = {dst, 0};
    svt_aom_wb_write_literal(&wb, 0,                  1); /* ext_flag = 0 (base layer) */
    svt_aom_wb_write_literal(&wb, (int32_t)obu_type,  5); /* 5-bit AVM type field      */
    svt_aom_wb_write_literal(&wb, temporal_id & 0x3,  2); /* 2-bit temporal layer      */
    return svt_aom_wb_bytes_written(&wb);                  /* always 1 for base layer   */
}

/*
 * Write ULEB128(obu_header_size + obu_payload_size) at dest[0].
 *
 * Annex B format: ULEB encodes total OBU size INCLUDING the header bytes,
 * and is placed BEFORE the OBU header byte.
 * (contrast with AV1/Section-5 where ULEB comes after the header and
 *  encodes payload-only size)
 */
static int32_t write_uleb_obu_size_avm(uint32_t obu_header_size, uint32_t obu_payload_size,
                                        uint8_t *dest) {
    const uint32_t obu_size = obu_header_size + obu_payload_size; /* total, including header */
    size_t coded_obu_size = 0;
    if (avm_uleb_encode(obu_size, sizeof(obu_size), dest /* at data[0] */, &coded_obu_size) != 0)
        return SVT_AOM_CODEC_ERROR;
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
static size_t obu_mem_move_avm(uint32_t obu_header_size, uint32_t obu_payload_size,
                                uint8_t *data) {
    const uint32_t obu_size        = obu_header_size + obu_payload_size;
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
EbErrorType svt_avm_encode_td(uint8_t *output_bitstream_ptr) {
    assert(output_bitstream_ptr != NULL);
    output_bitstream_ptr[0] = 0x01;  // ULEB128(1) — size = 1 byte (header only, no payload)
    output_bitstream_ptr[1] = 0x08;  
    return EB_ErrorNone;
}

/*
 * svt_avm_encode_sps — AVM Sequence Header OBU.
 *
 * TODO: Port av2_write_sequence_header_obu() from avm-a/av2/encoder/bitstream.c.
 *       The full port requires SeqHeader extensions (seq_header_id, chroma format,
 *       max_tlayer_id, max_mlayer_id, 8 tool-flag groups, conformance window, etc.)
 *       and is tracked as the next porting step.
 *
 * Current state: writes a structurally correct AVM OBU header with 3 dummy bytes payload.
 * This produces a parseable but semantically incomplete SPS.  Decoders will reject
 * the bitstream at the SPS level until the payload is filled in.
 */
EbErrorType svt_avm_encode_sps(Bitstream *bitstream_ptr, SequenceControlSet *scs) {
    (void)scs; /* suppress unused-parameter warning until payload is ported */

    OutputBitstreamUnit *output_bitstream_ptr =
        (OutputBitstreamUnit *)bitstream_ptr->output_bitstream_ptr;
    uint8_t *data = output_bitstream_ptr->buffer_av1;

    const uint32_t obu_header_size  = write_obu_header_avm(OBU_SEQUENCE_HEADER, 0, data);
    const uint32_t obu_payload_size = 3; /* TODO: replace with write_sequence_header_obu_avm() */
    data[obu_header_size + 0 ] = 16; 
    data[obu_header_size + 1 ] = 17; 
    data[obu_header_size + 2 ] = 18; 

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
EbErrorType svt_avm_write_frame_obu(Bitstream *bitstream_ptr, SequenceControlSet *scs,
                                     PictureControlSet *pcs, uint8_t show_existing) {
    (void)scs; /* will be used by write_uncompressed_header_avm when ported */

    OutputBitstreamUnit     *output_bitstream_ptr =
        (OutputBitstreamUnit *)bitstream_ptr->output_bitstream_ptr;
    PictureParentControlSet *ppcs     = pcs->ppcs;
    Av1Common *const         cm       = ppcs->av1_cm;
    const uint16_t           tile_cnt = cm->tiles_info.tile_rows * cm->tiles_info.tile_cols;
    uint8_t                 *data     = output_bitstream_ptr->buffer_av1;
    FrameHeader             *frm_hdr  = &ppcs->frm_hdr;

    /* Select AVM OBU type based on frame type */
    const ObuType obu_type = (frm_hdr->frame_type == KEY_FRAME)
                             ? OBU_CLOSED_LOOP_KEY
                             : OBU_REGULAR_TILE_GROUP;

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

            OutputBitstreamUnit *ec_output_bitstream_ptr =
                (OutputBitstreamUnit *)pcs->ec_info[tile_idx]->ec->ec_output_bitstream_ptr;

            /* Grow the OBU buffer if needed */
            const uint32_t data_size =
                (uint32_t)tile_size + (uint32_t)curr_data_size + tile_size_bytes +
                10 /* max ULEB128 length_field_size */ +
                (uint32_t)(output_bitstream_ptr->buffer_av1 - output_bitstream_ptr->buffer_begin_av1);

            if (output_bitstream_ptr->size < data_size) {
                svt_realloc_output_bitstream_unit(output_bitstream_ptr, data_size + 1);
                data = output_bitstream_ptr->buffer_av1;
            }

            svt_memcpy(data + curr_data_size + tile_size_bytes,
                       ec_output_bitstream_ptr->buffer_begin_av1,
                       tile_size);
            curr_data_size += tile_size + tile_size_bytes;
        }
    }

    const uint32_t obu_payload_size  = (uint32_t)curr_data_size - obu_header_size;
    const size_t   length_field_size = obu_mem_move_avm(obu_header_size, obu_payload_size, data);
    write_uleb_obu_size_avm(obu_header_size, obu_payload_size, data);

    curr_data_size += (int32_t)length_field_size;
    data           += curr_data_size;

    output_bitstream_ptr->buffer_av1 = data;
    return EB_ErrorNone;
}

