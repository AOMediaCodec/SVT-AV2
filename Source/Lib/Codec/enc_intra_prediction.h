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

#ifndef enc_intra_prediction_h
#define enc_intra_prediction_h

#include <stdint.h>
#include "me_process.h"
#include "md_process.h"
#include "mode_decision.h"
#include "intra_prediction.h"

#ifdef __cplusplus
extern "C" {
#endif

// clang-format off
static const IntraSize svt_aom_intra_unit[] =
{
    /*Note: e.g for V: there are case where we need the first
            pixel from left to pad the ref array */
    {1,1},//SV1_DC_PRED
    {1,1},//SV1_V_PRED
    {1,1},//SV1_H_PRED
    {2,1},//SV1_D45_PRED
    {1,1},//SV1_D135_PRED
    {1,1},//SV1_D113_PRED
    {1,1},//SV1_D157_PRED
    {1,2},//SV1_D203_PRED
    {2,1},//SV1_D67_PRED
    {1,1},//SV1_SMOOTH_PRED
    {1,1},//SV1_SMOOTH_V_PRED
    {1,1},//SV1_SMOOTH_H_PRED
    {2,2} //SV1_PAETH_PRED
};
// clang-format on

// Read one sample from a recon plane that is 8-bit or 16-bit depending on the MD bit depth.
// 16-bit picture buffers keep their strides in samples but expose a byte-typed pointer.
static INLINE uint16_t recon_sample(const uint8_t* plane, uint32_t stride, uint32_t x, uint32_t y, bool hbd) {
    return hbd ? ((const uint16_t*)plane)[(size_t)y * stride + x] : plane[(size_t)y * stride + x];
}

SvtErrorType svt_av2_intra_prediction(uint8_t hbd_md, struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                      ModeDecisionCandidateBuffer* cand_bf);
struct AV2Common;
void         copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd);
void         svt2_build_av2_intra_prediction(struct ModeDecisionContext* ctx, struct AV2Common* cm, MACROBLOCKD* xd,
                                             ModeDecisionCandidateBuffer* cand_bf);
void svt_av2_copy_recon_neighbors(struct ModeDecisionContext* ctx, int plane, int blk_org_x, int blk_org_y, int bwidth,
                                  int bheight, uint16_t* top_neigh_array, uint16_t* left_neigh_array);
SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb(uint8_t use_top_righ_bottom_left,
                                                                uint8_t update_top_neighbor, uint8_t* above_ref,
                                                                uint8_t* left_ref, PictureBufferDesc* input_ptr,
                                                                uint32_t stride, uint32_t srcOriginX,
                                                                uint32_t srcOriginY, uint8_t bwidth, uint8_t bheight);
SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb_recon(uint8_t use_top_righ_bottom_left,
                                                                      uint8_t update_top_neighbor, uint8_t* above_ref,
                                                                      uint8_t* left_ref, uint8_t* recon_ptr,
                                                                      uint32_t stride, uint32_t src_origin_x,
                                                                      uint32_t src_origin_y, uint8_t bwidth,
                                                                      uint8_t bheight, uint32_t width, uint32_t height);

void svt_aom_predict_intra_block(MacroBlockD* xd, BLOCK_SIZE bsize, TxSize tx_size, PredictionMode mode,
                                 int32_t angle_delta, uint8_t* top_neigh_array, uint8_t* left_neigh_array,
                                 PictureBufferDesc* recon_buffer, int32_t col_off, int32_t row_off, int32_t plane,
                                 Part shape, uint32_t dst_offset_x, uint32_t dst_offset_y, SeqHeader* seq_header_ptr,
                                 SvtBitDepth bit_depth);
void svt_aom_precompute_intra_pred_for_inter_intra(PictureControlSet* pcs, struct ModeDecisionContext* ctx);

#ifdef __cplusplus
}
#endif
#endif // enc_intra_prediction_h
