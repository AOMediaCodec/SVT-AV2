/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef entropy_coding_h
#define entropy_coding_h

#include "definitions.h"
#include "ec_process.h"
#include "coding_unit.h"
#include "pic_buffer_desc.h"
#include "sequence_control_set.h"
#include "pcs.h"
#include "mode_decision.h"
#include "enc_intra_prediction.h"
#include "bitstream_unit.h"
#include "packetization_process.h"
#include "avm_compat/avm_dsp/bitwriter_buffer.h"
#include "md_process.h"
#include "inter_prediction.h"
#include "svt_av2_metadata.h"
#include "common_utils.h"
#ifdef __cplusplus
extern "C" {
#endif

// Temporary, until AV1 bsize type is removed
static const BlockSize av2_to_av1_bsize[BLOCK_SIZES_ALL] = {
    SV1_BLOCK_4X4,     SV1_BLOCK_4X8,     SV1_BLOCK_8X4,     SV1_BLOCK_8X8,     SV1_BLOCK_8X16,    SV1_BLOCK_16X8,
    SV1_BLOCK_16X16,   SV1_BLOCK_16X32,   SV1_BLOCK_32X16,   SV1_BLOCK_32X32,   SV1_BLOCK_32X64,   SV1_BLOCK_64X32,
    SV1_BLOCK_64X64,   SV1_BLOCK_64X128,  SV1_BLOCK_128X64,  SV1_BLOCK_128X128, SV1_BLOCK_INVALID, SV1_BLOCK_INVALID,
    SV1_BLOCK_INVALID, SV1_BLOCK_4X16,    SV1_BLOCK_16X4,    SV1_BLOCK_8X32,    SV1_BLOCK_32X8,    SV1_BLOCK_16X64,
    SV1_BLOCK_64X16,   SV1_BLOCK_INVALID, SV1_BLOCK_INVALID, SV1_BLOCK_INVALID, SV1_BLOCK_INVALID};

/**************************************
 * Extern Function Declarations
 **************************************/
//void svt_avm_write_modes_sb(EntropyCodingContext* ec_ctx, SuperBlock* sb_ptr, PictureControlSet* pcs, uint16_t tile_idx,
//                            EntropyCoder* ec, PictureBufferDesc* coeff_ptr, struct PARTITION_TREE* ptree, int mi_row,
//                            int mi_col);
void svt_avm_write_modes_sb(AV2_COMMON* cm, MACROBLOCK* x, EntropyCodingContext* ec_ctx,
                            /*SuperBlock* sb_ptr, */ PictureControlSet* pcs, uint16_t tile_idx, EntropyCoder* ec,
                            /*PictureBufferDesc* coeff_ptr,*/ PARTITION_TREE* ptree, int mi_row, int mi_col,
                            BLOCK_SIZE bsize);

int svt_aom_get_wedge_params_bits(BlockSize bsize);

SvtErrorType svt_aom_txb_estimate_coeff_bits(ModeDecisionContext* ctx, uint8_t allow_update_cdf, FRAME_CONTEXT* ec_ctx,
                                             PictureControlSet* pcs, ModeDecisionCandidateBuffer* cand_bf,
                                             uint32_t txb_origin_index, uint32_t txb_chroma_origin_index,
                                             PictureBufferDesc* coeff_buffer_sb, uint32_t y_eob, uint32_t cb_eob,
                                             uint32_t cr_eob, uint64_t* y_txb_coeff_bits, uint64_t* cb_txb_coeff_bits,
                                             uint64_t* cr_txb_coeff_bits, TxSize txsize, TxSize txsize_uv,
                                             TxType tx_type, TxType tx_type_uv, COMPONENT_TYPE component_type);

//**********************************************************************************************************//
// onyxc_int.h
static INLINE int32_t SV1_frame_is_intra_only(const PictureParentControlSet* const pcs) {
    return pcs->frm_hdr.frame_type == KEY_FRAME || pcs->frm_hdr.frame_type == INTRA_ONLY_FRAME;
}

static INLINE int32_t SV1_frame_is_sframe(const PictureParentControlSet* pcs) {
    return pcs->frm_hdr.frame_type == S_FRAME;
}

// Returns 1 if this frame might allow mvs from some reference frame.

static INLINE int32_t SV1_frame_might_allow_ref_frame_mvs(const PictureParentControlSet* pcs, SequenceControlSet* scs) {
    return !pcs->frm_hdr.error_resilient_mode && scs->seq_header.order_hint_info.enable_ref_frame_mvs &&
        scs->seq_header.order_hint_info.enable_order_hint && !SV1_frame_is_intra_only(pcs);
}

// Returns 1 if this frame might use warped_motion
static INLINE int32_t frame_might_allow_warped_motion(const PictureParentControlSet* pcs, SequenceControlSet* scs) {
    return !pcs->frm_hdr.error_resilient_mode && !SV1_frame_is_intra_only(pcs) && scs->seq_header.enable_warped_motion;
}

static INLINE uint8_t major_minor_to_seq_level_idx(BitstreamLevel bl) {
    assert(bl.major >= LEVEL_MAJOR_MIN && bl.major <= LEVEL_MAJOR_MAX);
    return ((bl.major - LEVEL_MAJOR_MIN) << LEVEL_MINOR_BITS) + bl.minor;
}

static INLINE void SV1_set_dc_sign(int32_t* cul_level, int32_t dc_val) {
    if (dc_val < 0) {
        *cul_level |= 1 << COEFF_CONTEXT_BITS;
    } else if (dc_val > 0) {
        *cul_level += 2 << COEFF_CONTEXT_BITS;
    }
}

extern const uint8_t SV1_eob_to_pos_small[33];
extern const int16_t eob_group_start[12];
extern const int16_t svt_aom_eob_offset_bits[12];
extern const uint8_t SV1_eob_to_pos_large[17];

static INLINE int SV1_get_eob_pos_token(const int eob, int* const extra) {
    int t;

    if (eob < 33) {
        t = SV1_eob_to_pos_small[eob];
    } else {
        const int e = MIN((eob - 1) >> 5, 16);
        t           = SV1_eob_to_pos_large[e];
    }

    *extra = eob - eob_group_start[t];

    return t;
}

//**********************************************************************************************************//
//encoder.h
static INLINE int32_t SV1_get_ref_frame_map_idx(const PictureParentControlSet* pcs, MvReferenceFrame ref_frame) {
    return pcs->av1_ref_signal.ref_dpb_index[ref_frame - SV1_LAST_FRAME]; //LAST-LAST2-LAST3-GOLDEN-BWD-ALT2-ALT
}

static INLINE TxSize SV1_get_txsize_entropy_ctx(TxSize txsize) {
    return (TxSize)((SV1_txsize_sqr_map[txsize] + SV1_txsize_sqr_up_map[txsize] + 1) >> 1);
}

//*******************************************************************************************//
// blockd.h
// blockd.h

void svt_aom_get_txb_ctx(PictureControlSet* pcs, const int32_t plane,
                         NeighborArrayUnit* dc_sign_level_coeff_neighbor_array, uint32_t blk_org_x, uint32_t blk_org_y,
                         const BlockSize plane_bsize, const TxSize tx_size, int16_t* const txb_skip_ctx,
                         int16_t* const dc_sign_ctx);

void svt_aom_collect_neighbors_ref_counts_new(MacroBlockD* const xd);

/*!\brief Writes a valid metadata object to the AV1 bitstream.
 * \param[in]    bitstream_ptr       AV1 bitstream
 * \param[in]    metadata            Metadata array object
 * \param[in]    type                Metadata type descriptor
 */
SvtErrorType svt_aom_write_metadata_av1(Bitstream* bitstream_ptr, SvtMetadataArrayT* metadata,
                                        const SvtAv2MetadataType type);

int svt_aom_is_masked_compound_type(COMPOUND_TYPE type);

int     svt_aom_get_comp_index_context_enc(PictureParentControlSet* pcs, int cur_frame_index, int bck_frame_index,
                                           int fwd_frame_index, const MacroBlockD* xd);
int     svt_aom_get_pred_context_switchable_interp(MvReferenceFrame rf0, MvReferenceFrame rf1, const MacroBlockD* xd,
                                                   int dir);
int     svt_aom_is_nontrans_global_motion(const BlockModeInfo* block_mi, const BlockSize bsize,
                                          PictureParentControlSet* pcs);
void    av2_write_sec_tx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, TX_TYPE tx_type, TX_SIZE tx_size,
                              uint16_t eob, avm_writer* w);
// Loop-restoration frame-filters header (defined in entropy_coding.c; called cross-file from avm_bitstream.c).
void write_wienerns_framefilters_hdr(AV2_COMMON* cm, int plane, struct avm_write_bit_buffer* wb);

#if CONFIG_NEW_INTER_MODES
#endif
#ifdef __cplusplus
}
#endif
#endif //entropy_coding_h
