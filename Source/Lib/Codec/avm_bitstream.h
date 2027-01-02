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
 * AVM/AV2 OBU construction layer.
 * Replaces the AV1 OBU writers (svt_aom_encode_td_av1, svt_aom_encode_sps_av1,
 * svt_aom_write_frame_header_av1).
 *
 * OBU types produced:
 *   OBU_TEMPORAL_DELIMITER  (2) — 2-byte leader per temporal unit
 *   OBU_SEQUENCE_HEADER     (1) — AVM sequence parameter set
 *   OBU_CLOSED_LOOP_KEY     (4) — keyframe tile-group OBU (contains frame header)
 *   OBU_REGULAR_TILE_GROUP  (7) — inter-frame tile-group OBU
 *   OBU_LAYER_CONFIGURATION_RECORD (16) — local LCR of a multi-view stream
 *   OBU_CONTENT_INTERPRETATION (24) — color description and chroma sample position
 */

#ifndef AvmBitstream_h
#define AvmBitstream_h

#include "definitions.h" /* SvtErrorType, uint8_t */
#include "entropy_coding.h" /* AomWriteBitBuffer, svt_aom_wb_*, Bitstream, scs, pcs types */
//#include "sequence_control_set.h" /*SequenceControlSet*/
//#include "pcs.h" /*PictureControlSet*/
//#include "ec_object.h" /*Bitstream*/

/* Forward declarations — full types pulled in by avm_bitstream.c via entropy_coding.h */
//typedef struct Bitstream          Bitstream;
//typedef struct SequenceControlSet SequenceControlSet;
//typedef struct PictureControlSet  PictureControlSet;

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Write a 2-byte AVM Temporal Delimiter OBU to dst.
 * Format: [ext=0|type=2|temporal=0] + 0x00 (zero-payload ULEB128)
 */
SvtErrorType svt_avm_encode_td(uint8_t* bitstream_ptr);

/*
 * Write an AVM Sequence Header OBU (OBU_SEQUENCE_HEADER = 1) into bitstream_ptr.
 * TODO: full av2_write_sequence_header_obu port — currently a structural stub.
 */
SvtErrorType svt_avm_encode_sps(Bitstream* bitstream_ptr, SequenceControlSet* scs);

/*
 * Write the AVM Content Interpretation OBU (OBU_CONTENT_INTERPRETATION = 24) of a key frame into bitstream_ptr, after
 * the sequence header. Nothing is written when all the values are the defaults.
 */
SvtErrorType svt_avm_encode_ci(Bitstream* bitstream_ptr, SequenceControlSet* scs);

/*
 * Write the AVM Layer Configuration Record OBU (OBU_LAYER_CONFIGURATION_RECORD = 16) of a
 * multi-view stream into bitstream_ptr: the local LCR held in scs->multiview.lcr.
 */
SvtErrorType svt_avm_encode_lcr(Bitstream* bitstream_ptr, SequenceControlSet* scs);

/*
 * Test hook: write the OBU header of an OBU of temporal layer temporal_id and embedded
 * layer mlayer_id (extended layer 0) to dst. Returns the header size (1 or 2 bytes).
 */
uint32_t svt_avm_obu_header_bytes(ObuType obu_type, int temporal_id, int mlayer_id, uint8_t* dst);

/*
 * Write an AVM frame tile-group OBU into bitstream_ptr.
 * Selects OBU_CLOSED_LOOP_KEY (KEY_FRAME) or OBU_REGULAR_TILE_GROUP (inter).
 * show_existing = 1 for show-existing companion frames.
 * TODO: embed write_tilegroup_header_avm (first_tile_group + uncompressed_header).
 */
SvtErrorType svt_avm_write_frame_obu(Bitstream* bitstream_ptr, PictureControlSet* pcs, uint8_t show_existing);

int64_t get_tip_output_rate(const AV2_COMMON* cm, int_mv motion, InterpFilter filter);

void av2_write_tx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, TX_TYPE tx_type, TX_SIZE tx_size,
                       avm_writer* w, const int plane, const int eob, const int dc_skip);

void av2_write_cctx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, CctxType cctx_type, TX_SIZE tx_size,
                         avm_writer* w);

#ifdef __cplusplus
}
#endif

#endif /* AvmBitstream_h */
