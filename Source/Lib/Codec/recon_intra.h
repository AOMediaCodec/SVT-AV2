/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

/*
 * recon_intra.h — AVM intra-prediction compat layer for SVT2.
 *
 * Ported from avm-a/av2/common/reconintra.h + reconintra.c.
 * Only the DC_PRED path is active.  All other modes are deferred.
 *
 * Key design:
 *   Av2MacroBlockD  replaces AVM's MACROBLOCKD.  Fields with identical names
 *   in SVT2's MacroBlockD are copied directly; the rest are filled locally at
 *   the call site.
 */

#ifndef SVT2_RECON_INTRA_H_
#define SVT2_RECON_INTRA_H_

#include <stdint.h>
#include "definitions.h" /* TxSize, TX_SIZES_ALL, PredictionMode, MI_SIZE_LOG2 */
#include "coding_unit.h" /* MacroBlockDPlane, MacroBlockD */

#ifdef __cplusplus
extern "C" {
#endif

int get_y_mode_idx_ctx(MACROBLOCKD* const xd);

static AVM_INLINE void set_have_top_and_left(int* have_top, int* have_left, const MACROBLOCKD* xd, int row_off,
                                             int col_off, int plane) {
    *have_top  = row_off || (plane ? xd->chroma_up_available : xd->up_available);
    *have_left = col_off || (plane ? xd->chroma_left_available : xd->left_available);
}

/* -------------------------------------------------------------------------
 * Function pointer type for highbd intra predictors (matches AVM).
 * ----------------------------------------------------------------------- */
typedef void (*intra_high_pred_fn)(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                   int bd);

/* DC predictor dispatch tables — indexed [has_left][has_top][tx_size].
 * Defined in recon_intra.c; filled by av2_init_intra_predictors(). */
extern intra_high_pred_fn dc_pred_high[2][2][TX_SIZES_ALL];

/* -------------------------------------------------------------------------
 * Forward declarations for the AVM-compat _c predictor functions.
 * These are defined in avm_compat/avm_dsp/intrapred.c.
 * ----------------------------------------------------------------------- */

/* TX_4X4 */
void avm_highbd_dc_128_predictor_4x4_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                       int bd);
void avm_highbd_dc_top_predictor_4x4_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                       int bd);
void avm_highbd_dc_left_predictor_4x4_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                        int bd);
void avm_highbd_dc_predictor_4x4_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                   int bd);

/* TX_8X8 */
void avm_highbd_dc_128_predictor_8x8_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                       int bd);
void avm_highbd_dc_top_predictor_8x8_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                       int bd);
void avm_highbd_dc_left_predictor_8x8_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                        int bd);
void avm_highbd_dc_predictor_8x8_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                   int bd);

/* TX_16X16 (chroma) */
void avm_highbd_dc_128_predictor_16x16_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_top_predictor_16x16_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_left_predictor_16x16_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                          int bd);
void avm_highbd_dc_predictor_16x16_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                     int bd);

/* TX_32X32 (luma) */
void avm_highbd_dc_128_predictor_32x32_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_top_predictor_32x32_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_left_predictor_32x32_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                          int bd);
void avm_highbd_dc_predictor_32x32_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                     int bd);

/* TX_64X64 (luma large block) */
void avm_highbd_dc_128_predictor_64x64_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_top_predictor_64x64_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                         int bd);
void avm_highbd_dc_left_predictor_64x64_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                          int bd);
void avm_highbd_dc_predictor_64x64_c(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                     int bd);

/* -------------------------------------------------------------------------
 * Public API
 * ----------------------------------------------------------------------- */

/*! @brief Populate the dc_pred_high dispatch tables. *

 */
void av2_init_intra_predictors(void);

/*! @brief Perform AV2 intra prediction for one highbd transform block.
 *
 */
void av2_predict_intra_block_facade(AV2_COMMON* cm, const MACROBLOCKD* xd, int plane, int blk_col, int blk_row,
                                    TxSize tx_size, uint16_t* top_neigh_array, uint16_t* left_neigh_array);

static INLINE int use_inter_fsc(const AV2_COMMON* const cm, PLANE_TYPE plane_type, TX_TYPE tx_type, int is_inter) {
    bool allow_fsc = cm->seq_params.enable_fsc && plane_type == PLANE_TYPE_Y && is_inter && tx_type == IDTX;
    return allow_fsc;
}

#ifdef __cplusplus
}
#endif

#endif /* SVT2_RECON_INTRA_H_ */
