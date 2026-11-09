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

#ifndef enc_inter_prediction_h
#define enc_inter_prediction_h

#include "mode_decision.h"
#include "filter.h"
#include "convolve.h"
#include "inter_prediction.h"
#include "enc_intra_prediction.h"

#ifdef __cplusplus
extern "C" {
#endif

extern aom_highbd_convolve_fn_t svt_aom_convolveHbd[/*subX*/ 2][/*subY*/ 2][/*bi*/ 2];

bool         svt_aom_calc_pred_masked_compound(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                               ModeDecisionCandidate* cand);
// Returns the best compound type. For a masked type (DIFF/WEDGE), the mask parameters found by the
// search are written to best_comp
MD_COMP_TYPE svt_aom_determine_best_compound_type(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                                  MD_COMP_TYPE tot_comp_types, INTERINTER_COMPOUND_DATA* best_comp);

SvtErrorType svt_aom_inter_pu_prediction_av2(uint8_t hbd_md, struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                             ModeDecisionCandidateBuffer* cand_bf);

PictureBufferDesc* svt_aom_get_ref_pic_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf);
// 16-bit (uint16_t per sample) copy of the reference, which the AVM prediction and sub-pel
// search kernels require regardless of the encoder bit depth.
PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf);
// The 8-bit reference picture of rf (reference_picture16b is its 16-bit copy)
PictureBufferDesc* svt_aom_get_ref_pic8_buffer(PictureControlSet* pcs, MV_REFERENCE_FRAME rf);
// The 8-bit reference picture of a TIP reference
PictureBufferDesc* svt_aom_get_tip_ref_pic8_buffer(const RefCntBuffer* ref_buf);
void               svt_aom_get_recon_pic(PictureControlSet* pcs, PictureBufferDesc** recon_ptr, bool is_highbd);

// The 8-bit IntraBC mirror of the recon (8-bit encodes, NULL otherwise)
PictureBufferDesc* svt_aom_ibc_get_mirror8_pic(const PictureControlSet* pcs);
// Copies a finalized super-block of the 8-bit recon into the IntraBC mirror
void svt_aom_ibc_update_mirror8_sb(PictureControlSet* pcs, int sb_origin_x, int sb_origin_y);
// Copies one committed MD block of the 8-bit recon into the IntraBC mirror
void svt_aom_ibc_update_mirror8_blk(PictureControlSet* pcs, int x, int y, int w, int h, int x_uv, int y_uv, int w_uv,
                                    int h_uv, bool has_luma, bool has_chroma);
// The IntraBC mirror, its morph template refreshed for the block, for the IntraBC search (NULL when not allocated)
PictureBufferDesc* svt_aom_ibc_get_mirror8(PictureControlSet* pcs, struct ModeDecisionContext* ctx);

#ifdef __cplusplus
}
#endif
#endif //enc_inter_prediction_h
