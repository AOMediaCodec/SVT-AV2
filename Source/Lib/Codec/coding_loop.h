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

#ifndef coding_loop_h
#define coding_loop_h

#include "coding_unit.h"
#include "sequence_control_set.h"
#include "md_process.h"
#include "enc_dec_process.h"

#ifdef __cplusplus
extern "C" {
#endif
/*******************************************
     * ModeDecisionSb
     *   performs CL (SB)
     *******************************************/
void svt_aom_init_sb_data(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx);
bool svt_aom_pick_partition(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree,
                            int mi_row, int mi_col);

// Builds an AV2-shaped PC_TREE_AV2 from MD's AV1-shaped PC_TREE (see svt_aom_pick_partition's
// output); pass the result to svt_aom_encode_sb instead of the AV1-shaped pc_tree, then free it
// with svt_aom_free_pc_tree_av2 once svt_aom_encode_sb returns.
PC_TREE_AV2* svt_aom_convert_pc_tree_av1_to_av2(PictureControlSet* pcs, const PC_TREE* pc_tree);
void         svt_aom_free_pc_tree_av2(PC_TREE_AV2* tree);

void svt_aom_encode_sb(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx, SuperBlock* sb_ptr,
                       PC_TREE_AV2* pc_tree, PARTITION_TREE* ptree, int mi_row, int mi_col);

void svt_aom_store16bit_input_src(PictureBufferDesc* input_sample16bit_buffer, PictureControlSet* pcs, uint32_t sb_x,
                                  uint32_t sb_y, uint32_t sb_w, uint32_t sb_h);

void svt_aom_residual_kernel(uint8_t* input, uint32_t input_offset, uint32_t input_stride, uint8_t* pred,
                             uint32_t pred_offset, uint32_t pred_stride, int16_t* residual, uint32_t residual_offset,
                             uint32_t residual_stride, bool hbd, uint32_t area_width, uint32_t area_height);

void svt_aom_move_blk_data(PictureControlSet* pcs, EncDecContext* ed_ctx, BlkStruct* src_cu, EcBlkStruct* dst_cu);
#ifdef __cplusplus
}
#endif
#endif // coding_loop_h
