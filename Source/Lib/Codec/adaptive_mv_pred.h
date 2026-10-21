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

#ifndef adaptive_mv_pred_h
#define adaptive_mv_pred_h

#include "utility.h"
#include "pcs.h"
#include "coding_unit.h"
#include "neighbor_arrays.h"
#include "enc_warped_motion.h"
#include "md_process.h"

#ifdef __cplusplus
extern "C" {
#endif

struct ModeDecisionContext;
SvtErrorType clip_mv(uint32_t blk_org_x, uint32_t blk_org_y, int16_t* mv_x, int16_t* mv_y, uint32_t picture_width,
                     uint32_t picture_height, uint32_t tb_size);
void         svt_aom_init_xd(PictureControlSet* pcs, struct ModeDecisionContext* ctx, const PC_TREE* pc_tree);
void svt_aom_generate_av1_mvp_table(struct ModeDecisionContext* ctx, BlkStruct* blk_ptr, const BlockGeom* blk_geom,
                                    uint16_t blk_org_x, uint16_t blk_org_y, MvReferenceFrame* ref_frames,
                                    uint32_t tot_refs, PictureControlSet* pcs);

MbModeInfo* get_mbmi(PictureControlSet* pcs, uint32_t blk_org_x, uint32_t blk_org_y);
void        svt_aom_update_mi_map(PictureControlSet* pcs, struct ModeDecisionContext* ctx, PC_TREE* pc_tree);
// SDP: give each 4x4 mi of the SB/INTRA_REGION its own copy of the luma-tree mi, before the chroma-tree search
void svt_av2_sdp_copy_luma_mi_per_4x4(AV2_COMMON* cm, int mi_row, int mi_col, int mi_high, int mi_wide);
void svt_aom_restore_ref_mv_stack(MACROBLOCKD* xd, const MB_MODE_INFO_EXT_FRAME* mbmi_ext_frame,
                                  const MB_MODE_INFO* mbmi);

#ifdef __cplusplus
}
#endif
#endif // adaptive_mv_pred_h
