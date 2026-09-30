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

// One transform block of a plane: its 4x4-unit index (avm's block), its position in 4x4 units
// relative to the coding block, and its size - i.e. the arguments avm hands to a per-transform-block
// visitor such as av2_update_and_record_txb_context().
typedef struct TxbBlockInfo {
    int     block;
    int     blk_row;
    int     blk_col;
    TX_SIZE tx_size;
} TxbBlockInfo;

int svt_av2_get_txb_blocks(MACROBLOCKD* xd, const MB_MODE_INFO* mbmi, int plane, TxbBlockInfo* txbs, int max_txbs);
int svt_av2_get_txb_block_indices(MACROBLOCKD* xd, const MB_MODE_INFO* mbmi, int plane, int* blocks, int max_blocks);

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

void av2_write_sec_tx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, TX_TYPE tx_type, TX_SIZE tx_size,
                           uint16_t eob, avm_writer* w);
// Loop-restoration frame-filters header (defined in entropy_coding.c; called cross-file from avm_bitstream.c).
void write_wienerns_framefilters_hdr(AV2_COMMON* cm, int plane, struct avm_write_bit_buffer* wb);

#ifdef __cplusplus
}
#endif
#endif //entropy_coding_h
