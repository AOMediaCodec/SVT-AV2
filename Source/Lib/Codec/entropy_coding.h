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
#ifdef __cplusplus
extern "C" {
#endif

/**************************************
 * Extern Function Declarations
 **************************************/
//void svt_avm_write_modes_sb(EntropyCodingContext* ec_ctx, SuperBlock* sb_ptr, PictureControlSet* pcs, uint16_t tile_idx,
//                            EntropyCoder* ec, PictureBufferDesc* coeff_ptr, struct PARTITION_TREE* ptree, int mi_row,
//                            int mi_col);
// ptree_luma: the parallel tree for SDP key frames (the chroma tree while writing the shared / luma tree, the luma
// tree while writing the chroma tree), NULL otherwise
void svt_avm_write_modes_sb(AV2_COMMON* cm, MACROBLOCK* x, EntropyCodingContext* ec_ctx,
                            /*SuperBlock* sb_ptr, */ PictureControlSet* pcs, uint16_t tile_idx, EntropyCoder* ec,
                            /*PictureBufferDesc* coeff_ptr,*/ PARTITION_TREE* ptree, PARTITION_TREE* ptree_luma,
                            int mi_row, int mi_col, BLOCK_SIZE bsize);

// Extended SDP: extended_sdp_allowed_flag of a partition-tree node, and whether its region_type is coded
void svt_av2_set_extended_sdp_allowed_flag(const AV2_COMMON* cm, const PARTITION_TREE* parent, int is_sb_root,
                                           int* flag);
// Extended SDP:  whether a partition-tree nodes region_type is coded
bool svt_av2_region_type_coded(const AV2_COMMON* cm, int is_sb_root, REGION_TYPE parent_region_type,
                               int extended_sdp_allowed_flag, BLOCK_SIZE bsize, PARTITION_TYPE partition, int mi_row,
                               int mi_col);
int  svt_av2_get_spatial_seg_prediction(PictureControlSet* pcs, MacroBlockD* xd, uint32_t blk_org_x, uint32_t blk_org_y,
                                        int* cdf_index);
void svt_av2_update_segmentation_map(PictureControlSet* pcs, BLOCK_SIZE bsize, uint32_t blk_org_x, uint32_t blk_org_y,
                                     uint8_t segment_id);

void update_seg_map(PictureControlSet* pcs, BlkStruct* blk_ptr, BLOCK_SIZE bsize, int blk_org_x, int blk_org_y);

// One transform block of a plane: its 4x4-unit index (avm's block), its position in 4x4 units
// relative to the coding block, and its size - i.e. the arguments avm hands to a per-transform-block
// visitor such as av2_update_and_record_txb_context().
typedef struct TxbBlockInfo {
    int     block;
    int     blk_row;
    int     blk_col;
    TX_SIZE tx_size;
    // Index of this transform block inside its TX partition. needed for luma intra mode the coefficient CDFs
    int txb_idx;
} TxbBlockInfo;

int svt_av2_get_txb_blocks(MACROBLOCKD* xd, const MB_MODE_INFO* mbmi, int plane, TxbBlockInfo* txbs, int max_txbs);
int svt_av2_get_txb_block_indices(MACROBLOCKD* xd, const MB_MODE_INFO* mbmi, int plane, int* blocks, int max_blocks);

//**********************************************************************************************************//
// onyxc_int.h
static INLINE int32_t SV1_frame_is_intra_only(const PictureParentControlSet* const pcs) {
    return pcs->frm_hdr.frame_type == KEY_FRAME || pcs->frm_hdr.frame_type == INTRA_ONLY_FRAME;
}

static INLINE uint8_t major_minor_to_seq_level_idx(BitstreamLevel bl) {
    assert(bl.major >= LEVEL_MAJOR_MIN && bl.major <= LEVEL_MAJOR_MAX);
    return ((bl.major - LEVEL_MAJOR_MIN) << LEVEL_MINOR_BITS) + bl.minor;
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

/*!\brief Writes a valid metadata object to the AV1 bitstream.
 * \param[in]    bitstream_ptr       AV1 bitstream
 * \param[in]    metadata            Metadata array object
 * \param[in]    type                Metadata type descriptor
 */
SvtErrorType svt_aom_write_metadata_av1(Bitstream* bitstream_ptr, SvtMetadataArrayT* metadata,
                                        const SvtAv2MetadataType type);

void av2_write_sec_tx_type(const AV2_COMMON* const cm, const MACROBLOCKD* xd, TX_TYPE tx_type, TX_SIZE tx_size,
                           uint16_t eob, avm_writer* w);
// Loop-restoration frame-filters header (defined in entropy_coding.c; called cross-file from avm_bitstream.c).
void write_wienerns_framefilters_hdr(AV2_COMMON* cm, int plane, struct avm_write_bit_buffer* wb);

#ifdef __cplusplus
}
#endif
#endif //entropy_coding_h
