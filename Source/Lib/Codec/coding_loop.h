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
// max_recursion_depth: partition levels still allowed below pc_tree (INT_MAX at the superblock)
// rd_budget: rd cost left for pc_tree by its parent partition (INT64_MAX when none)
bool svt_av2_pick_partition(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree,
                            const struct PARTITION_TREE* ptree_luma, int mi_row, int mi_col, int parent_partition_rate,
                            int max_recursion_depth, int64_t rd_budget);

void svt_aom_encode_sb(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx, SuperBlock* sb_ptr,
                       PC_TREE* pc_tree, PARTITION_TREE* ptree, const PARTITION_TREE* ptree_luma, int mi_row,
                       int mi_col);

// Shared AV2 partition-geometry helpers
void svt_aom_get_av2_partition_subblock_info(int index, BLOCK_SIZE bsize, PARTITION_TYPE partition, int* mi_row_offset,
                                             int* mi_col_offset, BLOCK_SIZE* subsize);
int  svt_aom_num_av2_partition_subblocks(PARTITION_TYPE partition);
// Multi-Pass PD: copy the neighbour-array state for pc_tree's
void svt_aom_copy_neighbour_arrays(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t src_idx, uint32_t dst_idx,
                                   PC_TREE* pc_tree);
void svt_aom_md_load_sb_neighbor_arrays(PictureControlSet* pcs, ModeDecisionContext* ctx);
void svt_aom_md_publish_sb_neighbor_arrays(PictureControlSet* pcs, ModeDecisionContext* ctx);

// Multi-Pass PD: record PD_PASS_0's decision info in ctx->pd0_info for each
// 4x4 in the SB. Each entry stores the chosen block and how far PD_PASS_1 may
// refine around it.
void svt_aom_record_pd0_info(PictureControlSet* pcs, const AV2_COMMON* const cm, ModeDecisionContext* ctx,
                             const PC_TREE* pc_tree);

void svt_aom_store16bit_input_src(PictureBufferDesc* input_sample16bit_buffer, PictureControlSet* pcs, uint32_t sb_x,
                                  uint32_t sb_y, uint32_t sb_w, uint32_t sb_h);

void svt_aom_residual_kernel(uint8_t* input, uint32_t input_offset, uint32_t input_stride, uint8_t* pred,
                             uint32_t pred_offset, uint32_t pred_stride, int16_t* residual, uint32_t residual_offset,
                             uint32_t residual_stride, bool hbd, uint32_t area_width, uint32_t area_height);

// publish_tx_types: write the block's (luma) tx types into the frame map; not for SDP chroma-tree blocks
void svt_aom_move_blk_data(BlkStruct* src_cu, EcBlkStruct* dst_cu, AV2_COMMON* cm, int mi_row, int mi_col,
                           bool publish_tx_types);

void chroma_complexity_check_pred(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_buffer,
                                  PictureBufferDesc* input_pic, BlockLocation* loc, uint8_t use_var);
#ifdef __cplusplus
}
#endif
#endif // coding_loop_h
