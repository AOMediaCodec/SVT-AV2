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

SvtErrorType svt_aom_simple_luma_unipred(SequenceControlSet* scs, ScaleFactors sf_identity, uint32_t interp_filters,
                                         BlkStruct* blk_ptr, Mv mv, uint16_t pu_origin_x, uint16_t pu_origin_y,
                                         uint8_t bwidth, uint8_t bheight, PictureBufferDesc* ref_pic_list0,
                                         PictureBufferDesc* prediction_ptr, uint16_t dst_origin_x,
                                         uint16_t dst_origin_y, uint8_t bit_depth, uint8_t subsampling_shift);
SvtErrorType svt_aom_inter_prediction(SequenceControlSet* scs, PictureControlSet* pcs, BlockModeInfo* block_mi,
                                      WarpedMotionParams* wm_params_0, WarpedMotionParams* wm_params_1,
                                      BlkStruct* blk_ptr, const BlockSize bsize, const Part shape,
                                      bool use_precomputed_ii, struct ModeDecisionContext* ctx,
                                      NeighborArrayUnit* recon_neigh_y, NeighborArrayUnit* recon_neigh_cb,
                                      NeighborArrayUnit* recon_neigh_cr, PictureBufferDesc* ref_pic_0,
                                      PictureBufferDesc* ref_pic_1, uint16_t ref_origin_x, uint16_t ref_origin_y,
                                      PictureBufferDesc* pred_pic, uint16_t dst_origin_x, uint16_t dst_origin_y,
                                      uint32_t component_mask, uint8_t bit_depth, uint8_t is_16bit_pipeline);
void         svt_aom_search_compound_diff_wedge(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                                ModeDecisionCandidate* cand);
bool         svt_aom_calc_pred_masked_compound(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                               ModeDecisionCandidate* cand);
MD_COMP_TYPE svt_aom_determine_best_compound_type(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                                  MD_COMP_TYPE tot_comp_types);

SvtErrorType svt_aom_inter_pu_prediction_av1(uint8_t hbd_md, struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                             ModeDecisionCandidateBuffer* cand_bf);

int64_t pick_wedge_fixed_sign(PictureControlSet* pcs, struct ModeDecisionContext* ctx, const BlockSize bsize,
                              const int16_t* const residual1, const int16_t* const diff10, const int8_t wedge_sign,
                              int8_t* const best_wedge_index);

void svt_aom_enc_make_inter_predictor(SequenceControlSet* scs, uint8_t* src_ptr, uint8_t* src_ptr_2b, uint8_t* dst_ptr,
                                      int16_t pre_y, int16_t pre_x, Mv mv, const struct ScaleFactors* const sf,
                                      ConvolveParams* conv_params, InterpFilters interp_filters,
                                      const InterInterCompoundData* const interinter_comp, uint8_t* seg_mask,
                                      uint16_t frame_width, uint16_t frame_height, uint8_t blk_width,
                                      uint8_t blk_height, BlockSize bsize, MacroBlockD* av1xd, int32_t src_stride,
                                      int32_t dst_stride, uint8_t plane, const uint32_t ss_y, const uint32_t ss_x,
                                      uint8_t bit_depth, uint8_t use_intrabc, uint8_t is_masked_compound,
                                      uint8_t is16bit, bool is_wm, WarpedMotionParams* wm_params);

PictureBufferDesc* svt_aom_get_ref_pic_buffer(PictureControlSet* pcs, MvReferenceFrame rf);
// 16-bit (uint16_t per sample) copy of the reference, which the AVM prediction and sub-pel
// search kernels require regardless of the encoder bit depth.
PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MvReferenceFrame rf);
void               svt_aom_get_recon_pic(PictureControlSet* pcs, PictureBufferDesc** recon_ptr, bool is_highbd);

void svt_aom_ibc_get_recon_ref16(PictureControlSet* pcs, struct ModeDecisionContext* ctx, uint16_t** mirror_y,
                                 uint16_t** mirror_u, uint16_t** mirror_v, int* y_stride, int* u_stride, int* v_stride,
                                 int* width, int* height);

#ifdef __cplusplus
}
#endif
#endif //enc_inter_prediction_h
