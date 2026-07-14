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

#include <stdlib.h>

#include "enc_handle.h"
#include "utility.h"
#include "pcs.h"
#include "md_config_process.h"
#include "rc_results.h"
#include "enc_dec_tasks.h"
#include "reference_object.h"
#include "md_process.h"
#include "av1me.h"
#include "q_matrices.h"
#include "svt_log.h"
#include "coefficients.h"
#include "common_utils.h"
#include "resize.h"
#include "inv_transforms.h"
#include "enc_mode_config.h"
#include "global_me.h"
#include "aom_dsp_rtcd.h"
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/pred_common.h"
#define SV1_MAX_OFFSET_WIDTH 64
#define SV1_MAX_OFFSET_HEIGHT 0
#define MFMV_STACK_SIZE 3

void        enc_setup_mi(CommonModeInfoParams* mi_params);
static void set_global_motion_field(PictureControlSet* pcs) {
    // Init Global Motion Vector
    uint8_t frame_index;
    for (frame_index = SV1_INTRA_FRAME; frame_index <= SV1_ALTREF_FRAME; ++frame_index) {
        pcs->ppcs->global_motion[frame_index].wmtype   = SV1_IDENTITY;
        pcs->ppcs->global_motion[frame_index].alpha    = 0;
        pcs->ppcs->global_motion[frame_index].beta     = 0;
        pcs->ppcs->global_motion[frame_index].delta    = 0;
        pcs->ppcs->global_motion[frame_index].gamma    = 0;
        pcs->ppcs->global_motion[frame_index].invalid  = 0;
        pcs->ppcs->global_motion[frame_index].wmmat[0] = 0;
        pcs->ppcs->global_motion[frame_index].wmmat[1] = 0;
        pcs->ppcs->global_motion[frame_index].wmmat[2] = (1 << WARPEDMODEL_PREC_BITS);
        pcs->ppcs->global_motion[frame_index].wmmat[3] = 0;
        pcs->ppcs->global_motion[frame_index].wmmat[4] = 0;
        pcs->ppcs->global_motion[frame_index].wmmat[5] = (1 << WARPEDMODEL_PREC_BITS);
    }

    //Update MV
    PictureParentControlSet* ppcs = pcs->ppcs;
    for (frame_index = SV1_INTRA_FRAME; frame_index <= SV1_ALTREF_FRAME; ++frame_index) {
        const uint8_t list_idx = get_list_idx(frame_index);
        const uint8_t ref_idx  = get_ref_frame_idx(frame_index);
        if (!ppcs->is_global_motion[list_idx][ref_idx]) {
            continue;
        }
        ppcs->global_motion[frame_index] = ppcs->global_motion_estimation[list_idx][ref_idx];
        uint8_t sf = ppcs->gm_downsample_level == GM_DOWN ? 2 : ppcs->gm_downsample_level == GM_DOWN16 ? 4 : 1;
        svt_aom_upscale_wm_params(&ppcs->global_motion[frame_index], sf);
        if (ppcs->global_motion[frame_index].wmtype == SV1_TRANSLATION) {
            // The offset to derive the translation is different when the wmtype is SV1_TRANSLATION. Therefore,
            // for translation convert the param to the correct offset.
            ppcs->global_motion[frame_index].wmmat[0] =
                convert_to_trans_prec(ppcs->frm_hdr.allow_high_precision_mv, ppcs->global_motion[frame_index].wmmat[0])
                << GM_TRANS_ONLY_PREC_DIFF;
            ppcs->global_motion[frame_index].wmmat[1] =
                convert_to_trans_prec(ppcs->frm_hdr.allow_high_precision_mv, ppcs->global_motion[frame_index].wmmat[1])
                << GM_TRANS_ONLY_PREC_DIFF;

            // For SV1_TRANSLATION type global motion models, svt_aom_gm_get_motion_vector_enc() gives
            // the wrong motion vector due to an AV1 spec bug.
            //
            // gm->wmmat[0] is supposed to be the horizontal translation, and so should
            // go into res.as_mv.col, and gm->wmmat[1] is supposed to be the vertical
            // translation and so should go into res.as_mv.row
            //
            // However, in the spec, these assignments are accidentally reversed, and so
            // we must keep this incorrect logic to match the spec.
            //
            // See also: https://crbug.com/aomedia/3328
            //
            // To deal with this bug, reverse the translation model entries, since the model was generated with wmmat[0]
            // being x and wmmat[1] being y
            const int32_t temp_wm1                    = ppcs->global_motion[frame_index].wmmat[1];
            ppcs->global_motion[frame_index].wmmat[1] = ppcs->global_motion[frame_index].wmmat[0];
            ppcs->global_motion[frame_index].wmmat[0] = temp_wm1;
        }
    }
}

#if CONFIG_EXTQUANT
void svt_av2_build_quantizer(SvtBitDepth bit_depth, int32_t y_dc_delta_q,
#else
void svt_av2_build_quantizer(PictureParentControlSet* pcs, SvtBitDepth bit_depth, int32_t y_dc_delta_q,
#endif
                             int32_t u_dc_delta_q, int32_t u_ac_delta_q, int32_t v_dc_delta_q, int32_t v_ac_delta_q,
#if CONFIG_EXTQUANT
                             int base_y_dc_delta_q, int base_uv_dc_delta_q,
#endif
                             Quants* const quants, SV1_Dequants* const deq) {
    int32_t i, q, quant_qtx;

#if CONFIG_EXTQUANT
    int qindex_range = (bit_depth == SVT_EIGHT_BIT     ? QINDEX_RANGE_8_BITS
                            : bit_depth == SVT_TEN_BIT ? QINDEX_RANGE_10_BITS
                                                       : QINDEX_RANGE);
    for (q = 0; q < qindex_range; q++) {
        const int qrounding_factor = q == 0 ? 64 : 48;
        const int qzbin_factor     = svt_aom_get_qzbin_factor(q, base_y_dc_delta_q, bit_depth);
        for (i = 0; i < 2; ++i) {
            int qrounding_factor_fp = 64;
            // y quantizer with TX scale
            quant_qtx = i == 0 ? svt_aom_dc_quant_qtx(q, y_dc_delta_q, base_y_dc_delta_q, bit_depth)
                               : svt_aom_ac_quant_qtx(q, 0, bit_depth);
            svt_aom_invert_quant(&quants->y_quant[q][i], &quants->y_quant_shift[q][i], quant_qtx);
            quants->y_quant_fp[q][i] = (1 << (16 + QUANT_FP_BITS + QUANT_TABLE_BITS)) / quant_qtx;
            quants->y_round_fp[q][i] = (qrounding_factor_fp * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            quants->y_zbin[q][i]     = ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, (7 + QUANT_TABLE_BITS));
            quants->y_round[q][i]    = (qrounding_factor * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            deq->y_dequant_qtx[q][i] = quant_qtx;

            // u quantizer with TX scale
            quant_qtx = i == 0 ? svt_aom_dc_quant_qtx(q, u_dc_delta_q, base_uv_dc_delta_q, bit_depth)
                               : svt_aom_ac_quant_qtx(q, u_ac_delta_q, bit_depth);
            svt_aom_invert_quant(&quants->u_quant[q][i], &quants->u_quant_shift[q][i], quant_qtx);
            quants->u_quant_fp[q][i] = (1 << (16 + QUANT_FP_BITS + QUANT_TABLE_BITS)) / quant_qtx;
            quants->u_round_fp[q][i] = (qrounding_factor_fp * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            quants->u_zbin[q][i]     = ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, (7 + QUANT_TABLE_BITS));
            quants->u_round[q][i]    = (qrounding_factor * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            deq->u_dequant_qtx[q][i] = quant_qtx;

            // v quantizer with TX scale
            quant_qtx = i == 0 ? svt_aom_dc_quant_qtx(q, v_dc_delta_q, base_uv_dc_delta_q, bit_depth)
                               : svt_aom_ac_quant_qtx(q, v_ac_delta_q, bit_depth);
            svt_aom_invert_quant(&quants->v_quant[q][i], &quants->v_quant_shift[q][i], quant_qtx);
            quants->v_quant_fp[q][i] = (1 << (16 + QUANT_FP_BITS + QUANT_TABLE_BITS)) / quant_qtx;
            quants->v_round_fp[q][i] = (qrounding_factor_fp * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            quants->v_zbin[q][i]     = ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, (7 + QUANT_TABLE_BITS));
            quants->v_round[q][i]    = (qrounding_factor * quant_qtx) >> (7 + QUANT_TABLE_BITS);
            deq->v_dequant_qtx[q][i] = quant_qtx;
        }
        for (i = 2; i < 8; i++) { // 8: SIMD width
            quants->y_quant[q][i]       = quants->y_quant[q][1];
            quants->y_quant_fp[q][i]    = quants->y_quant_fp[q][1];
            quants->y_round_fp[q][i]    = quants->y_round_fp[q][1];
            quants->y_quant_shift[q][i] = quants->y_quant_shift[q][1];
            quants->y_zbin[q][i]        = quants->y_zbin[q][1];
            quants->y_round[q][i]       = quants->y_round[q][1];
            deq->y_dequant_qtx[q][i]    = deq->y_dequant_qtx[q][1];

            quants->u_quant[q][i]       = quants->u_quant[q][1];
            quants->u_quant_fp[q][i]    = quants->u_quant_fp[q][1];
            quants->u_round_fp[q][i]    = quants->u_round_fp[q][1];
            quants->u_quant_shift[q][i] = quants->u_quant_shift[q][1];
            quants->u_zbin[q][i]        = quants->u_zbin[q][1];
            quants->u_round[q][i]       = quants->u_round[q][1];
            deq->u_dequant_qtx[q][i]    = deq->u_dequant_qtx[q][1];
            quants->v_quant[q][i]       = quants->u_quant[q][1];
            quants->v_quant_fp[q][i]    = quants->v_quant_fp[q][1];
            quants->v_round_fp[q][i]    = quants->v_round_fp[q][1];
            quants->v_quant_shift[q][i] = quants->v_quant_shift[q][1];
            quants->v_zbin[q][i]        = quants->v_zbin[q][1];
            quants->v_round[q][i]       = quants->v_round[q][1];
            deq->v_dequant_qtx[q][i]    = deq->v_dequant_qtx[q][1];
        }
    }
#else
    for (q = 0; q < QINDEX_RANGE; q++) {
        int32_t qzbin_factor     = svt_aom_get_qzbin_factor(q, bit_depth);
        int32_t qrounding_factor = q == 0 ? 64 : 48;
        //  diff: q-range diff based on current quantizer
        int           diff          = q - pcs->frm_hdr.quantization_params.base_q_idx;
        const int32_t sharpness_val = pcs->scs->static_config.sharpness;

        // cppcheck claims that the second condition is always false, giving the deduction that diff is always < 1.
        // However, it bases it off `q=0` (and I presume it's deduction would also apply to `q=1`) and ignores the loop
        // over all q's.
        // cppcheck-suppress knownConditionTrueFalse
        if ((sharpness_val > 0 && diff < 0) || (sharpness_val < 0 && diff > 0)) {
            int32_t offset = sharpness_val > 0 ? MAX(sharpness_val << 1, abs(diff))
                                               : MIN(abs(sharpness_val) << 1, diff);
            qzbin_factor += (sharpness_val > 0) ? -offset : offset;
            qrounding_factor += (sharpness_val > 0) ? offset : -offset;
            qzbin_factor     = CLIP3(1, 256, qzbin_factor);
            qrounding_factor = CLIP3(1, 256, qrounding_factor);
        }

        for (i = 0; i < 2; ++i) {
            int32_t qrounding_factor_fp = 64;
            quant_qtx                   = i == 0 ? svt_aom_dc_quant_qtx(q, y_dc_delta_q, bit_depth)
                                                 : svt_aom_ac_quant_qtx(q, 0, bit_depth);
            svt_aom_invert_quant(&quants->y_quant[q][i], &quants->y_quant_shift[q][i], quant_qtx);
            quants->y_quant_fp[q][i] = (int16_t)((1 << 16) / quant_qtx);
            quants->y_round_fp[q][i] = (int16_t)((qrounding_factor_fp * quant_qtx) >> 7);
            quants->y_zbin[q][i]     = (int16_t)ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, 7);
            quants->y_round[q][i]    = (int16_t)((qrounding_factor * quant_qtx) >> 7);
            deq->y_dequant_qtx[q][i] = (int16_t)quant_qtx;
            quant_qtx                = i == 0 ? svt_aom_dc_quant_qtx(q, u_dc_delta_q, bit_depth)
                                              : svt_aom_ac_quant_qtx(q, u_ac_delta_q, bit_depth);
            svt_aom_invert_quant(&quants->u_quant[q][i], &quants->u_quant_shift[q][i], quant_qtx);
            quants->u_quant_fp[q][i] = (int16_t)((1 << 16) / quant_qtx);
            quants->u_round_fp[q][i] = (int16_t)((qrounding_factor_fp * quant_qtx) >> 7);
            quants->u_zbin[q][i]     = (int16_t)ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, 7);
            quants->u_round[q][i]    = (int16_t)((qrounding_factor * quant_qtx) >> 7);
            deq->u_dequant_qtx[q][i] = (int16_t)quant_qtx;
            quant_qtx                = i == 0 ? svt_aom_dc_quant_qtx(q, v_dc_delta_q, bit_depth)
                                              : svt_aom_ac_quant_qtx(q, v_ac_delta_q, bit_depth);
            svt_aom_invert_quant(&quants->v_quant[q][i], &quants->v_quant_shift[q][i], quant_qtx);
            quants->v_quant_fp[q][i] = (int16_t)((1 << 16) / quant_qtx);
            quants->v_round_fp[q][i] = (int16_t)((qrounding_factor_fp * quant_qtx) >> 7);
            quants->v_zbin[q][i]     = (int16_t)ROUND_POWER_OF_TWO(qzbin_factor * quant_qtx, 7);
            quants->v_round[q][i]    = (int16_t)((qrounding_factor * quant_qtx) >> 7);
            deq->v_dequant_qtx[q][i] = (int16_t)quant_qtx;
        }

        for (i = 2; i < 8; i++) { // 8: SIMD width
            quants->y_quant[q][i]       = quants->y_quant[q][1];
            quants->y_quant_fp[q][i]    = quants->y_quant_fp[q][1];
            quants->y_round_fp[q][i]    = quants->y_round_fp[q][1];
            quants->y_quant_shift[q][i] = quants->y_quant_shift[q][1];
            quants->y_zbin[q][i]        = quants->y_zbin[q][1];
            quants->y_round[q][i]       = quants->y_round[q][1];
            deq->y_dequant_qtx[q][i]    = deq->y_dequant_qtx[q][1];

            quants->u_quant[q][i]       = quants->u_quant[q][1];
            quants->u_quant_fp[q][i]    = quants->u_quant_fp[q][1];
            quants->u_round_fp[q][i]    = quants->u_round_fp[q][1];
            quants->u_quant_shift[q][i] = quants->u_quant_shift[q][1];
            quants->u_zbin[q][i]        = quants->u_zbin[q][1];
            quants->u_round[q][i]       = quants->u_round[q][1];
            deq->u_dequant_qtx[q][i]    = deq->u_dequant_qtx[q][1];
            quants->v_quant[q][i]       = quants->u_quant[q][1];
            quants->v_quant_fp[q][i]    = quants->v_quant_fp[q][1];
            quants->v_round_fp[q][i]    = quants->v_round_fp[q][1];
            quants->v_quant_shift[q][i] = quants->v_quant_shift[q][1];
            quants->v_zbin[q][i]        = quants->v_zbin[q][1];
            quants->v_round[q][i]       = quants->v_round[q][1];
            deq->v_dequant_qtx[q][i]    = deq->v_dequant_qtx[q][1];
        }
    }
#endif
}

// Reduce the large number of quantizers to a smaller number of levels for which
// different matrices may be defined
static INLINE int aom_get_qmlevel(int qindex, int first, int last) {
    // mapping qindex(0, 255) to QM level(first, last)
    return first + (qindex * (last + 1 - first)) / QINDEX_RANGE;
}

// Polynomial to determine QM levels tuned for still images
static INLINE int svt_av2_still_get_qmlevel(int qindex, int min, int max) {
    // Polynomial coefficients
    static const double coeffs[] = {1.10464272e-14,
                                    -9.78597634e-12,
                                    3.46261763e-09,
                                    -6.26759877e-07,
                                    6.10876647e-05,
                                    -3.04942759e-03,
                                    4.79930113e-02,
                                    9.86922373e+00};
    // Degree of the polynomial
    const int degree = 7;

    double result  = 0.0;
    double q_power = 1.0;
    for (int coeff_idx = degree; coeff_idx >= 0; coeff_idx--) {
        result += coeffs[coeff_idx] * q_power;
        q_power *= qindex;
    }

    const int qm_level = (int)round(result);

    // Clamp the result to the (min, max)
    return CLIP3(min, max, qm_level);
}

static void svt_av2_qm_init(PictureParentControlSet* pcs) {
    const uint8_t num_planes = 3; // MAX_PLANES;// NM- No monochroma
    uint8_t       q, c, t;
#if CONFIG_ENABLE_QUANT_MATRIX
    int32_t current;
    for (q = 0; q < NUM_QM_LEVELS; ++q) {
        for (c = 0; c < num_planes; ++c) {
            current = 0;
            for (t = 0; t < SV1_TX_SIZES_ALL; ++t) {
                const int32_t size       = SV1_tx_size_2d[t];
                const TxSize  qm_tx_size = av1_get_adjusted_tx_size(t);
                if (q == NUM_QM_LEVELS - 1) {
                    pcs->gqmatrix[q][c][t]  = NULL;
                    pcs->giqmatrix[q][c][t] = NULL;
                } else if (t != qm_tx_size) { // Reuse matrices for 'qm_tx_size'
                    pcs->gqmatrix[q][c][t]  = pcs->gqmatrix[q][c][qm_tx_size];
                    pcs->giqmatrix[q][c][t] = pcs->giqmatrix[q][c][qm_tx_size];
                } else {
                    assert(current + size <= QM_TOTAL_SIZE);
                    pcs->gqmatrix[q][c][t]  = &wt_matrix_ref[q][c >= 1][current];
                    pcs->giqmatrix[q][c][t] = &iwt_matrix_ref[q][c >= 1][current];
                    current += size;
                }
            }
        }
    }
#else
    for (q = 0; q < NUM_QM_LEVELS; ++q) {
        for (c = 0; c < num_planes; ++c) {
            for (t = 0; t < SV1_TX_SIZES_ALL; ++t) {
                pcs->gqmatrix[q][c][t]  = NULL;
                pcs->giqmatrix[q][c][t] = NULL;
            }
        }
    }
#endif // CONFIG_ENABLE_QUANT_MATRIX

    if (pcs->frm_hdr.quantization_params.using_qmatrix) {
        const int32_t min_qmlevel        = pcs->scs->static_config.min_qm_level;
        const int32_t max_qmlevel        = pcs->scs->static_config.max_qm_level;
        const int32_t min_chroma_qmlevel = pcs->scs->static_config.min_chroma_qm_level;
        const int32_t max_chroma_qmlevel = pcs->scs->static_config.max_chroma_qm_level;
        const int32_t base_qindex        = pcs->frm_hdr.quantization_params.base_q_idx;

        switch (pcs->scs->static_config.tune) {
        case TUNE_IQ:
        case TUNE_MS_SSIM:
            pcs->frm_hdr.quantization_params.qm[PLANE_Y] = svt_av2_still_get_qmlevel(
                base_qindex, min_qmlevel, max_qmlevel);
            pcs->frm_hdr.quantization_params.qm[PLANE_U] = svt_av2_still_get_qmlevel(
                base_qindex + pcs->frm_hdr.quantization_params.delta_q_ac[PLANE_U],
                min_chroma_qmlevel,
                max_chroma_qmlevel);
            pcs->frm_hdr.quantization_params.qm[PLANE_V] = svt_av2_still_get_qmlevel(
                base_qindex + pcs->frm_hdr.quantization_params.delta_q_ac[PLANE_V],
                min_chroma_qmlevel,
                max_chroma_qmlevel);
            break;
        default:
            pcs->frm_hdr.quantization_params.qm[PLANE_Y] = aom_get_qmlevel(base_qindex, min_qmlevel, max_qmlevel);
            pcs->frm_hdr.quantization_params.qm[PLANE_U] = aom_get_qmlevel(
                base_qindex + pcs->frm_hdr.quantization_params.delta_q_ac[PLANE_U],
                min_chroma_qmlevel,
                max_chroma_qmlevel);
            pcs->frm_hdr.quantization_params.qm[PLANE_V] = aom_get_qmlevel(
                base_qindex + pcs->frm_hdr.quantization_params.delta_q_ac[PLANE_V],
                min_chroma_qmlevel,
                max_chroma_qmlevel);
            break;
        }
#if DEBUG_QM_LEVEL
        SVT_LOG("\n[svt_av2_qm_init] Frame %d - qindex %d, qmlevel %d %d %d\n",
                (int)pcs->picture_number,
                base_qindex,
                pcs->frm_hdr.quantization_params.qm[PLANE_Y],
                pcs->frm_hdr.quantization_params.qm[PLANE_U],
                pcs->frm_hdr.quantization_params.qm[PLANE_V]);
#endif
    }
}

// Initialize the rate cost tables for the frame
static void init_frame_rate_tables(PictureControlSet* pcs) {
    PictureParentControlSet* ppcs            = pcs->ppcs;
    MdRateEstimationContext* md_rate_est_ctx = pcs->md_rate_est_ctx;
    AV2_COMMON*              cm              = pcs->ppcs->av2_cm;

    // Get the frame cdf contexts
    if (cm->features.primary_ref_frame == PRIMARY_REF_NONE ||
        cm->features.cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED) {
        cm->fc = &pcs->md_frame_context;
        svt_av2_set_default_frame_contexts(cm);
    } else {
        // primary ref stored as REF_FRAME_MINUS1, while get_list_idx/get_ref_frame_idx take arg of ref frame
        // Therefore, add 1 to the primary ref frame (e.g. LAST --> SV1_LAST_FRAME)
        uint8_t list_idx = get_list_idx(cm->features.primary_ref_frame + 1);
        uint8_t ref_idx = get_ref_frame_idx(cm->features.primary_ref_frame + 1);
        ReferenceObject* ref = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;
        svt_memcpy(&pcs->md_frame_context, &ref->frame_context, sizeof(FRAME_CONTEXT));
        cm->fc = &pcs->md_frame_context;

        // see get_primary_ref_frame_buf
        int ref_frame_used = PRIMARY_REF_NONE;
        int map_idx = INVALID_IDX; // map_idx is the dpb_idx
        get_secondary_reference_frame_idx(cm, &ref_frame_used, &map_idx);
        if (ref_frame_used != PRIMARY_REF_NONE) {
            list_idx = get_list_idx(ref_frame_used + 1); // offset b/c LAST --> SV1_LAST_FRAME
            ref_idx = get_ref_frame_idx(ref_frame_used + 1);
            ref = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;
            avg_primary_secondary_references(cm, ref_frame_used, &ref->frame_context);
        }
    }

    // Derive rate costs based on cdf probabilities
    // Initial Rate Estimation of the syntax elements
    svt_av2_fill_mode_rates(cm, &md_rate_est_ctx->mode_costs, &pcs->md_frame_context);

    // Initial Rate Estimation of restoration signalling
    svt_av2_fill_lr_rates(&md_rate_est_ctx->mode_costs, &pcs->md_frame_context);

    // Initial Rate Estimation of the Motion vectors
    svt_av2_fill_mv_costs(&pcs->md_frame_context,
                          cm->features.cur_frame_force_integer_mv,
                          cm->features.fr_mv_precision,
                          &md_rate_est_ctx->mv_costs);
    if (cm->features.allow_intrabc) {
        svt_av2_fill_dv_costs(&md_rate_est_ctx->dv_costs, &pcs->md_frame_context, &md_rate_est_ctx->mv_costs);
    }

    // Initial Rate Estimation of the quantized coefficients
    svt_av2_fill_coeff_costs(&md_rate_est_ctx->coeff_costs, &pcs->md_frame_context, av2_num_planes(cm));

#if USE_AV2_RDOQ
    // AV2 uses v_txb_skip_cdf for the V plane — a separate CDF designed for
    // cross-chroma transform (CCTX) where V is nearly always zero. With CCTX
    // disabled, the default v_txb_skip priors have ~95% skip bias, causing the
    // RDOQ trellis to aggressively zero V coefficients. Override with the
    // regular (intra) txb_skip costs so V gets balanced RD decisions.
    if (!cm->seq_params.enable_cctx) {
        for (int tx_size = 0; tx_size < TX_SIZES; ++tx_size) {
            for (int pt = 0; pt < PLANE_TYPES; ++pt) {
                LV_MAP_COEFF_COST* pcost = &md_rate_est_ctx->coeff_costs.coeff_costs[tx_size][pt];
                for (int ctx = 0; ctx < V_TXB_SKIP_CONTEXTS; ++ctx) {
                    int base_ctx                   = ctx % V_TXB_SKIP_CONTEXT_OFFSET;
                    pcost->v_txb_skip_cost[ctx][0] = pcost->txb_skip_cost[0][base_ctx][0];
                    pcost->v_txb_skip_cost[ctx][1] = pcost->txb_skip_cost[0][base_ctx][1];
                }
            }
        }
    }
#endif
}

// Perform initializations needed for MD
void mdc_init_qp_update(PictureControlSet* pcs) {
    pcs->intra_coded_area = 0;
    pcs->skip_coded_area  = 0;
    pcs->hp_coded_area    = 0;
    pcs->avg_cnt_zeromv   = 0;
    // TODO: do we need to update the GM fields?
    set_global_motion_field(pcs);

    svt_av2_qm_init(pcs->ppcs);

    // Initialize the frame rate estimation tables
    init_frame_rate_tables(pcs);
}

/******************************************************
 * Compute Tc, and Beta offsets for a given picture
 ******************************************************/

static void mode_decision_configuration_context_dctor(Ptr p) {
    ThreadContext*                    thread_ctx = (ThreadContext*)p;
    ModeDecisionConfigurationContext* obj        = (ModeDecisionConfigurationContext*)thread_ctx->priv;

    SVT_FREE_ARRAY(obj);
}

/******************************************************
 * Mode Decision Configuration Context Constructor
 ******************************************************/
SvtErrorType svt_aom_mode_decision_configuration_context_ctor(ThreadContext*   thread_ctx,
                                                              const EncHandle* enc_handle_ptr, int input_index,
                                                              int output_index) {
    ModeDecisionConfigurationContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = mode_decision_configuration_context_dctor;

    // Input/Output System Resource Manager FIFOs
    context_ptr->rate_control_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->rate_control_results_resource_ptr, input_index);
    context_ptr->mode_decision_configuration_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->enc_dec_tasks_resource_ptr, output_index);
    return SVT_ErrorNone;
}

/******************************************************
* Derive Mode Decision Config Settings for first pass
Input   : encoder mode and tune
Output  : EncDec Kernel signal(s)
******************************************************/
static INLINE int SV1_get_relative_dist(const SV1_OrderHintInfo* oh, int a, int b) {
    if (!oh->enable_order_hint) {
        return 0;
    }

    const int bits = oh->order_hint_bits;

    assert(bits >= 1);
    assert(a >= 0 && a < (1 << bits));
    assert(b >= 0 && b < (1 << bits));

    int       diff = a - b;
    const int m    = 1 << (bits - 1);
    diff           = (diff & (m - 1)) - (diff & m);
    return diff;
}

static int get_block_position(Av1Common* cm, int* mi_r, int* mi_c, int blk_row, int blk_col, Mv mv, int sign_bias) {
    const int base_blk_row = (blk_row >> 3) << 3;
    const int base_blk_col = (blk_col >> 3) << 3;

    const int row_offset = (mv.y >= 0) ? (mv.y >> (4 + MI_SIZE_LOG2)) : -((-mv.y) >> (4 + MI_SIZE_LOG2));

    const int col_offset = (mv.x >= 0) ? (mv.x >> (4 + MI_SIZE_LOG2)) : -((-mv.x) >> (4 + MI_SIZE_LOG2));

    const int row = (sign_bias == 1) ? blk_row - row_offset : blk_row + row_offset;
    const int col = (sign_bias == 1) ? blk_col - col_offset : blk_col + col_offset;

    if (row < 0 || row >= (cm->mi_rows >> 1) || col < 0 || col >= (cm->mi_cols >> 1)) {
        return 0;
    }

    if (row < base_blk_row - (SV1_MAX_OFFSET_HEIGHT >> 3) || row >= base_blk_row + 8 + (SV1_MAX_OFFSET_HEIGHT >> 3) ||
        col < base_blk_col - (SV1_MAX_OFFSET_WIDTH >> 3) || col >= base_blk_col + 8 + (SV1_MAX_OFFSET_WIDTH >> 3)) {
        return 0;
    }

    *mi_r = row;
    *mi_c = col;

    return 1;
}

#if CONFIG_TMVP_IMPROVEMENT
static int motion_field_projection_bwd(Av1Common* cm, PictureControlSet* pcs, MvReferenceFrame start_frame, int dir) {
    TPL_MV_REF* tpl_mvs_base               = pcs->tpl_mvs;
    int         ref_offset[SV1_REF_FRAMES] = {0};

    uint8_t list_idx0, ref_idx_l0;
    list_idx0                        = get_list_idx(start_frame);
    ref_idx_l0                       = get_ref_frame_idx(start_frame);
    ReferenceObject* start_frame_buf = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx0][ref_idx_l0]->object_ptr;
    if (start_frame_buf == NULL) {
        return 0;
    }

    if (start_frame_buf->frame_type == KEY_FRAME || start_frame_buf->frame_type == INTRA_ONLY_FRAME) {
        return 0;
    }

    if (start_frame_buf->mi_rows != cm->mi_rows || start_frame_buf->mi_cols != cm->mi_cols) {
        return 0;
    }

    const int                 start_frame_order_hint        = start_frame_buf->order_hint;
    const unsigned int* const ref_order_hints               = &start_frame_buf->ref_order_hint[0];
    const int                 cur_order_hint                = pcs->ppcs->cur_order_hint;
    int                       start_to_current_frame_offset = SV1_get_relative_dist(
        &pcs->ppcs->scs->seq_header.order_hint_info, start_frame_order_hint, cur_order_hint);

    for (MvReferenceFrame rf = SV1_LAST_FRAME; rf <= INTER_REFS_PER_FRAME; ++rf) {
        ref_offset[rf] = SV1_get_relative_dist(
            &pcs->ppcs->scs->seq_header.order_hint_info, start_frame_order_hint, ref_order_hints[rf - SV1_LAST_FRAME]);
    }

    if (dir == 2) {
        start_to_current_frame_offset = -start_to_current_frame_offset;
    }

    MV_REF*   mv_ref_base = start_frame_buf->mvs;
    const int mvs_rows    = (cm->mi_rows + 1) >> 1;
    const int mvs_cols    = (cm->mi_cols + 1) >> 1;

    for (int blk_row = 0; blk_row < mvs_rows; ++blk_row) {
        for (int blk_col = 0; blk_col < mvs_cols; ++blk_col) {
            MV_REF* mv_ref = &mv_ref_base[blk_row * mvs_cols + blk_col];
            Mv      fwd_mv = mv_ref->mv;

            if (mv_ref->ref_frame > SV1_INTRA_FRAME) {
                Mv  this_mv;
                int mi_r, mi_c;
                int ref_frame_offset = ref_offset[mv_ref->ref_frame];

                int pos_valid = abs(ref_frame_offset) <= MAX_FRAME_DISTANCE && ref_frame_offset < 0 &&
                    abs(start_to_current_frame_offset) <= MAX_FRAME_DISTANCE;

                if (pos_valid) {
                    ref_frame_offset = -ref_frame_offset;
                    SV1_get_mv_projection(&this_mv, fwd_mv, start_to_current_frame_offset, ref_frame_offset);
                    pos_valid = get_block_position(cm, &mi_r, &mi_c, blk_row, blk_col, this_mv, 0);
                }

                if (pos_valid) {
                    fwd_mv.y            = -fwd_mv.y;
                    fwd_mv.x            = -fwd_mv.x;
                    const int mi_offset = mi_r * (cm->mi_stride >> 1) + mi_c;
                    if (tpl_mvs_base[mi_offset].mfmv0.as_int == SV1_INVALID_MV) {
                        tpl_mvs_base[mi_offset].mfmv0.y          = fwd_mv.y;
                        tpl_mvs_base[mi_offset].mfmv0.x          = fwd_mv.x;
                        tpl_mvs_base[mi_offset].ref_frame_offset = ref_frame_offset;
                    }
                }
            }
        }
    }
    return 1;
}
#endif // CONFIG_TMVP_IMPROVEMENT

// Note: motion_filed_projection finds motion vectors of current frame's
// reference frame, and projects them to current frame. To make it clear,
// let's call current frame's reference frame as start frame.
// Call Start frame's reference frames as reference frames.
// Call ref_offset as frame distances between start frame and its reference
// frames.
static int motion_field_projection(Av1Common* cm, PictureControlSet* pcs, MvReferenceFrame start_frame, int dir) {
    TPL_MV_REF* tpl_mvs_base               = pcs->tpl_mvs;
    int         ref_offset[SV1_REF_FRAMES] = {0};

    uint8_t list_idx0, ref_idx_l0;
    list_idx0                        = get_list_idx(start_frame);
    ref_idx_l0                       = get_ref_frame_idx(start_frame);
    ReferenceObject* start_frame_buf = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx0][ref_idx_l0]->object_ptr;

    if (start_frame_buf == NULL) {
        return 0;
    }

    if (start_frame_buf->frame_type == KEY_FRAME || start_frame_buf->frame_type == INTRA_ONLY_FRAME) {
        return 0;
    }

    // MFMV is not applied when the reference picture is of a different spatial resolution
    // (described in the AV1 spec section 7.9.2.)
    if (start_frame_buf->mi_rows != cm->mi_rows || start_frame_buf->mi_cols != cm->mi_cols) {
        return 0;
    }

    const int                 start_frame_order_hint        = start_frame_buf->order_hint;
    const unsigned int* const ref_order_hints               = &start_frame_buf->ref_order_hint[0];
    int                       start_to_current_frame_offset = SV1_get_relative_dist(
        &pcs->ppcs->scs->seq_header.order_hint_info, start_frame_order_hint, pcs->ppcs->cur_order_hint);

    for (int i = SV1_LAST_FRAME; i <= INTER_REFS_PER_FRAME; ++i) {
        ref_offset[i] = SV1_get_relative_dist(
            &pcs->ppcs->scs->seq_header.order_hint_info, start_frame_order_hint, ref_order_hints[i - SV1_LAST_FRAME]);
    }

    if (dir == 2) {
        start_to_current_frame_offset = -start_to_current_frame_offset;
    }

    const MV_REF* const mv_ref_base = start_frame_buf->mvs;
    const int           mvs_rows    = (cm->mi_rows + 1) >> 1;
    const int           mvs_cols    = (cm->mi_cols + 1) >> 1;

    for (int blk_row = 0; blk_row < mvs_rows; ++blk_row) {
        for (int blk_col = 0; blk_col < mvs_cols; ++blk_col) {
            const MV_REF* const mv_ref = &mv_ref_base[blk_row * mvs_cols + blk_col];
            Mv                  fwd_mv = mv_ref->mv;

            if (mv_ref->ref_frame > SV1_INTRA_FRAME) {
                Mv        this_mv;
                int       mi_r, mi_c;
                const int ref_frame_offset = ref_offset[mv_ref->ref_frame];

                int pos_valid = abs(ref_frame_offset) <= MAX_FRAME_DISTANCE && ref_frame_offset > 0 &&
                    abs(start_to_current_frame_offset) <= MAX_FRAME_DISTANCE;

                if (pos_valid) {
                    SV1_get_mv_projection(&this_mv, fwd_mv, start_to_current_frame_offset, ref_frame_offset);
                    pos_valid = get_block_position(cm, &mi_r, &mi_c, blk_row, blk_col, this_mv, dir >> 1);
                }

                if (pos_valid) {
                    const int mi_offset = mi_r * (cm->mi_stride >> 1) + mi_c;

#if CONFIG_TMVP_IMPROVEMENT
                    if (tpl_mvs_base[mi_offset].mfmv0.as_int == SV1_INVALID_MV) {
#endif
                        tpl_mvs_base[mi_offset].mfmv0.as_int     = fwd_mv.as_int;
                        tpl_mvs_base[mi_offset].ref_frame_offset = ref_frame_offset;
#if CONFIG_TMVP_IMPROVEMENT
                    }
#endif
                }
            }
        }
    }

    return 1;
}

static void av1_setup_motion_field(Av1Common* cm, PictureControlSet* pcs) {
    const SV1_OrderHintInfo* const order_hint_info = &pcs->ppcs->scs->seq_header.order_hint_info;
    memset(pcs->ref_frame_side, 0, sizeof(pcs->ref_frame_side));
    if (!order_hint_info->enable_order_hint) {
        return;
    }

    TPL_MV_REF* tpl_mvs_base = pcs->tpl_mvs;
    int         size         = ((cm->mi_rows + MAX_MIB_SIZE) >> 1) * (cm->mi_stride >> 1);

    const int              cur_order_hint = pcs->ppcs->cur_order_hint;
    const ReferenceObject* ref_buf[INTER_REFS_PER_FRAME];
    int                    ref_order_hint[INTER_REFS_PER_FRAME];
#if CONFIG_TMVP_IMPROVEMENT
    int has_bwd_ref = 0;
#endif

    for (int ref_frame = SV1_LAST_FRAME; ref_frame <= SV1_ALTREF_FRAME; ref_frame++) {
        const int ref_idx    = ref_frame - SV1_LAST_FRAME;
        int       order_hint = 0;
        uint8_t   list_idx0, ref_idx_l0;
        list_idx0            = get_list_idx(ref_frame);
        ref_idx_l0           = get_ref_frame_idx(ref_frame);
        ReferenceObject* buf = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx0][ref_idx_l0]->object_ptr;

        if (buf != NULL) {
            order_hint = buf->order_hint;
        }

        ref_buf[ref_idx]        = buf;
        ref_order_hint[ref_idx] = order_hint;
#if CONFIG_SMVP_IMPROVEMENT
        const int relative_dist                 = SV1_get_relative_dist(order_hint_info, order_hint, cur_order_hint);
        pcs->ref_frame_relative_dist[ref_frame] = abs(relative_dist);
        if (relative_dist > 0) {
#else
        if (SV1_get_relative_dist(order_hint_info, order_hint, cur_order_hint) > 0) {
#endif
            pcs->ref_frame_side[ref_frame] = 1;
#if CONFIG_TMVP_IMPROVEMENT
            has_bwd_ref = 1;
#endif
        } else if (order_hint == cur_order_hint) {
            pcs->ref_frame_side[ref_frame] = -1;
        }
    }

    //for a frame based mfmv, we need to keep computing the ref_frame_side regardless mfmv is used or no
    if (!pcs->ppcs->frm_hdr.use_ref_frame_mvs) {
        return;
    }

    for (int idx = 0; idx < size; ++idx) {
        tpl_mvs_base[idx].mfmv0.as_int     = SV1_INVALID_MV;
        tpl_mvs_base[idx].ref_frame_offset = 0;
    }

    int ref_stamp = MFMV_STACK_SIZE - 1;
#if CONFIG_TMVP_IMPROVEMENT
    if (has_bwd_ref) {
        if (ref_buf[0 /*SV1_LAST_FRAME - SV1_LAST_FRAME*/] != NULL) {
            const int alt_of_lst_order_hint =
                ref_buf[0 /* SV1_LAST_FRAME - SV1_LAST_FRAME*/]->ref_order_hint[SV1_ALTREF_FRAME - SV1_LAST_FRAME];

            const int is_lst_overlay = (alt_of_lst_order_hint == ref_order_hint[SV1_GOLDEN_FRAME - SV1_LAST_FRAME]);
            if (!is_lst_overlay) {
                motion_field_projection_bwd(cm, pcs, SV1_LAST_FRAME, 2);
            }
        }
    }
#else
    if (ref_buf[0 /*SV1_LAST_FRAME - SV1_LAST_FRAME*/] != NULL) {
        const int alt_of_lst_order_hint =
            ref_buf[0 /*SV1_LAST_FRAME - SV1_LAST_FRAME*/]->ref_order_hint[SV1_ALTREF_FRAME - SV1_LAST_FRAME];
        const int is_lst_overlay = (alt_of_lst_order_hint == ref_order_hint[SV1_GOLDEN_FRAME - SV1_LAST_FRAME]);
        if (!is_lst_overlay) {
            motion_field_projection(cm, pcs, SV1_LAST_FRAME, 2);
        }

        --ref_stamp;
    }
#endif

    if (SV1_get_relative_dist(order_hint_info, ref_order_hint[SV1_BWDREF_FRAME - SV1_LAST_FRAME], cur_order_hint) > 0) {
        if (motion_field_projection(cm, pcs, SV1_BWDREF_FRAME, 0)) {
            --ref_stamp;
        }
    }

    if (SV1_get_relative_dist(order_hint_info, ref_order_hint[SV1_ALTREF2_FRAME - SV1_LAST_FRAME], cur_order_hint) >
        0) {
        if (motion_field_projection(cm, pcs, SV1_ALTREF2_FRAME, 0)) {
            --ref_stamp;
        }
    }

#if CONFIG_TMVP_IMPROVEMENT
    if (ref_buf[0 /*SV1_LAST_FRAME - SV1_LAST_FRAME*/] != NULL) {
        const int alt_of_lst_order_hint =
            ref_buf[0 /*SV1_LAST_FRAME - SV1_LAST_FRAME*/]->ref_order_hint[SV1_ALTREF_FRAME - SV1_LAST_FRAME];

        const int is_lst_overlay = (alt_of_lst_order_hint == ref_order_hint[SV1_GOLDEN_FRAME - SV1_LAST_FRAME]);
        if (!is_lst_overlay) {
            motion_field_projection(cm, pcs, SV1_LAST_FRAME, 2);
        }
        --ref_stamp;
    }
#endif

    if (SV1_get_relative_dist(order_hint_info, ref_order_hint[SV1_ALTREF_FRAME - SV1_LAST_FRAME], cur_order_hint) > 0 &&
        ref_stamp >= 0) {
        if (motion_field_projection(cm, pcs, SV1_ALTREF_FRAME, 0)) {
            --ref_stamp;
        }
    }

#if CONFIG_TMVP_IMPROVEMENT
    if (has_bwd_ref && ref_stamp >= 0) {
        motion_field_projection_bwd(cm, pcs, SV1_LAST2_FRAME, 2);
    }
#endif

    if (ref_stamp >= 0) {
        motion_field_projection(cm, pcs, SV1_LAST2_FRAME, 2);
    }
}

#if CONFIG_SMVP_IMPROVEMENT
static void av1_setup_ref_frame_sides(PictureControlSet* pcs) {
    const SV1_OrderHintInfo* const order_hint_info = &pcs->ppcs->scs->seq_header.order_hint_info;

    memset(pcs->ref_frame_side, 0, sizeof(pcs->ref_frame_side));
    if (!order_hint_info->enable_order_hint) {
        return;
    }

    const int cur_order_hint = pcs->ppcs->cur_order_hint;

    for (int ref_frame = SV1_LAST_FRAME; ref_frame <= SV1_ALTREF_FRAME; ref_frame++) {
        int     order_hint = 0;
        uint8_t list_idx0, ref_idx_l0;
        list_idx0            = get_list_idx(ref_frame);
        ref_idx_l0           = get_ref_frame_idx(ref_frame);
        ReferenceObject* buf = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx0][ref_idx_l0]->object_ptr;

        if (buf != NULL) {
            order_hint = buf->order_hint;
        }
        const int relative_dist = SV1_get_relative_dist(order_hint_info, order_hint, cur_order_hint);
        if (relative_dist > 0) {
            pcs->ref_frame_side[ref_frame] = 1;
        } else if (order_hint == cur_order_hint) {
            pcs->ref_frame_side[ref_frame] = -1;
        }
        pcs->ref_frame_relative_dist[ref_frame] = abs(relative_dist);
    }
}
#endif // CONFIG_SMVP_IMPROVEMENT

SvtErrorType svt_av2_hash_table_create(HashTable* p_hash_table);
int32_t      svt_aom_noise_log1p_fp16(int32_t noise_level_fp16);

static void generate_ibc_data(PictureControlSet* pcs) {
    const int pic_width  = pcs->ppcs->aligned_width;
    const int pic_height = pcs->ppcs->aligned_height;

    uint32_t* block_hash_values[2];
    int       j;

    for (j = 0; j < 2; j++) {
        SVT_MALLOC_ARRAY_NO_CHECK(block_hash_values[j], pic_width * pic_height);
    }
    svt_aom_rtime_alloc_svt_av2_hash_table_create(&pcs->hash_table);
    Yv12BufferConfig cpi_source;
    svt_aom_link_eb_to_aom_buffer_desc_8bit(pcs->ppcs->enhanced_pic, &cpi_source);
    svt_av2_crc32c_calculator_init(&pcs->crc_calculator);
    svt_av2_generate_block_2x2_hash_value(&cpi_source, block_hash_values[0], pcs);
    uint8_t       src_idx     = 0;
    const uint8_t max_sb_size = pcs->ppcs->intrabc_ctrls.max_block_size_hash;
    for (int size = 4; size <= max_sb_size; size <<= 1, src_idx = !src_idx) {
        const uint8_t dst_idx = !src_idx;
        svt_av2_generate_block_hash_value(
            &cpi_source, size, block_hash_values[src_idx], block_hash_values[dst_idx], pcs);
        if (size != 4 || !pcs->pic_disallow_4x4) {
            svt_aom_rtime_alloc_svt_av2_add_to_hash_map_by_row_with_precal_data(
                &pcs->hash_table,
                block_hash_values[dst_idx],
                pic_width,
                pic_height,
                size,
                pcs->ppcs->intrabc_ctrls.max_cand_per_bucket);
        }
    }
    for (j = 0; j < 2; j++) {
        SVT_FREE_ARRAY(block_hash_values[j]);
    }
}

static void derive_intra_coeff_level(PictureControlSet* pcs) {
    uint64_t cmplx = pcs->ppcs->pic_avg_variance / MAX(1, pcs->scs->static_config.qp);

    uint64_t coeff_vlow_level_th = COEFF_LVL_INTRA_TH_0;
    uint64_t coeff_low_level_th  = COEFF_LVL_INTRA_TH_1;
    uint64_t coeff_high_level_th = COEFF_LVL_INTRA_TH_2;

    if (pcs->ppcs->input_resolution == INPUT_SIZE_240p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.7);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.7);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.7);
    } else if (pcs->ppcs->input_resolution <= INPUT_SIZE_480p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.3);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.3);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.3);
    } else if (pcs->ppcs->input_resolution <= INPUT_SIZE_720p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.2);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.2);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.2);
    }

    pcs->coeff_lvl = NORMAL_LVL;
    if (cmplx < coeff_vlow_level_th) {
        pcs->coeff_lvl = VLOW_LVL;
    } else if (cmplx < coeff_low_level_th) {
        pcs->coeff_lvl = LOW_LVL;
    } else if (cmplx > coeff_high_level_th) {
        pcs->coeff_lvl = HIGH_LVL;
    }
}

static void derive_inter_coeff_level(PictureControlSet* pcs) {
    // Derive the input nois level
    PictureBufferDesc* input_pic = pcs->ppcs->enhanced_pic;

    Byte y_buffer = input_pic->y_buffer;

    int32_t noise_level_fp16 = svt_estimate_noise_fp16(y_buffer, // Y
                                                       input_pic->width,
                                                       input_pic->height,
                                                       input_pic->y_stride);

    noise_level_fp16             = svt_aom_noise_log1p_fp16(noise_level_fp16);
    uint64_t cmplx               = pcs->ppcs->norm_me_dist / MAX(1, pcs->scs->static_config.qp);
    uint64_t coeff_vlow_level_th = COEFF_LVL_INTER_TH_0;
    uint64_t coeff_low_level_th  = COEFF_LVL_INTER_TH_1;
    uint64_t coeff_high_level_th = COEFF_LVL_INTER_TH_2;
    if (pcs->ppcs->input_resolution == INPUT_SIZE_240p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.7);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.7);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.7);
    } else if (pcs->ppcs->input_resolution <= INPUT_SIZE_480p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.3);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.3);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.3);
    } else if (pcs->ppcs->input_resolution <= INPUT_SIZE_720p_RANGE) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.2);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.2);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.2);
    }

    if (noise_level_fp16 < 26572 /*FLOAT2FP(log1p(0.5), 16, int32_t)*/) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 0.7);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 0.7);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 0.7);
    } else if (noise_level_fp16 > 45426 /*FLOAT2FP(log1p(1.0), 16, int32_t)*/) {
        coeff_vlow_level_th = (uint64_t)((double)coeff_vlow_level_th * 1.05);
        coeff_low_level_th  = (uint64_t)((double)coeff_low_level_th * 1.05);
        coeff_high_level_th = (uint64_t)((double)coeff_high_level_th * 1.05);
    }

    pcs->coeff_lvl = NORMAL_LVL;
    if (cmplx < coeff_vlow_level_th) {
        pcs->coeff_lvl = VLOW_LVL;
    } else if (cmplx < coeff_low_level_th) {
        pcs->coeff_lvl = LOW_LVL;
    } else if (cmplx > coeff_high_level_th) {
        pcs->coeff_lvl = HIGH_LVL;
    }
}

// When the relevant speed features are used, update the filters to use/test for CDEF
// based on the ref pics' filters.
static void update_cdef_filters_on_ref_info(PictureControlSet* pcs) {
    CdefSearchControls* cdef_ctrls = &pcs->ppcs->cdef_search_ctrls;
    if (cdef_ctrls->use_reference_cdef_fs) {
        if (pcs->slice_type != I_SLICE) {
            uint8_t lowest_sg  = TOTAL_STRENGTHS - 1;
            uint8_t highest_sg = 0;
            // Determine luma pred filter
            // Add filter from list0
            ReferenceObject* ref_obj_l0 = (ReferenceObject*)pcs->ref_pic_ptr_array[REF_LIST_0][0]->object_ptr;
            for (uint8_t fs = 0; fs < ref_obj_l0->ref_cdef_strengths_num; fs++) {
                if (ref_obj_l0->ref_cdef_strengths[0][fs] < lowest_sg) {
                    lowest_sg = ref_obj_l0->ref_cdef_strengths[0][fs];
                }
                if (ref_obj_l0->ref_cdef_strengths[0][fs] > highest_sg) {
                    highest_sg = ref_obj_l0->ref_cdef_strengths[0][fs];
                }
            }
            if (pcs->slice_type == B_SLICE && pcs->ppcs->ref_list1_count_try) {
                // Add filter from list1
                ReferenceObject* ref_obj_l1 = (ReferenceObject*)pcs->ref_pic_ptr_array[REF_LIST_1][0]->object_ptr;
                for (uint8_t fs = 0; fs < ref_obj_l1->ref_cdef_strengths_num; fs++) {
                    if (ref_obj_l1->ref_cdef_strengths[0][fs] < lowest_sg) {
                        lowest_sg = ref_obj_l1->ref_cdef_strengths[0][fs];
                    }
                    if (ref_obj_l1->ref_cdef_strengths[0][fs] > highest_sg) {
                        highest_sg = ref_obj_l1->ref_cdef_strengths[0][fs];
                    }
                }
            }
            int8_t mid_filter                      = MIN(63, (lowest_sg + highest_sg) / 2);
            cdef_ctrls->pred_y_f                   = mid_filter;
            cdef_ctrls->pred_uv_f                  = 0;
            cdef_ctrls->first_pass_fs_num          = 0;
            cdef_ctrls->default_second_pass_fs_num = 0;
            // Set cdef to off if pred is.
            if ((cdef_ctrls->pred_y_f == 0) && (cdef_ctrls->pred_uv_f == 0)) {
                pcs->ppcs->cdef_level = 0;
            }
        }
    } else if (cdef_ctrls->search_best_ref_fs) {
        if (pcs->slice_type != I_SLICE) {
            cdef_ctrls->first_pass_fs_num          = 1;
            cdef_ctrls->default_second_pass_fs_num = 0;

            // Add filter from list0, if not the same as the default
            ReferenceObject* ref_obj_l0 = (ReferenceObject*)pcs->ref_pic_ptr_array[REF_LIST_0][0]->object_ptr;
            if (ref_obj_l0->ref_cdef_strengths[0][0] != cdef_ctrls->default_first_pass_fs[0]) {
                cdef_ctrls->default_first_pass_fs[1] = ref_obj_l0->ref_cdef_strengths[0][0];
                (cdef_ctrls->first_pass_fs_num)++;
            }

            if (pcs->slice_type == B_SLICE && pcs->ppcs->ref_list1_count_try) {
                ReferenceObject* ref_obj_l1 = (ReferenceObject*)pcs->ref_pic_ptr_array[REF_LIST_1][0]->object_ptr;
                // Add filter from list1, if different from default filter and list0 filter
                if (ref_obj_l1->ref_cdef_strengths[0][0] != cdef_ctrls->default_first_pass_fs[0] &&
                    ref_obj_l1->ref_cdef_strengths[0][0] !=
                        cdef_ctrls->default_first_pass_fs[cdef_ctrls->first_pass_fs_num - 1]) {
                    cdef_ctrls->default_first_pass_fs[cdef_ctrls->first_pass_fs_num] =
                        ref_obj_l1->ref_cdef_strengths[0][0];
                    (cdef_ctrls->first_pass_fs_num)++;

                    // Chroma
                    if (ref_obj_l0->ref_cdef_strengths[1][0] == cdef_ctrls->default_first_pass_fs_uv[0] &&
                        ref_obj_l1->ref_cdef_strengths[1][0] == cdef_ctrls->default_first_pass_fs_uv[0]) {
                        cdef_ctrls->default_first_pass_fs_uv[0] = -1;
                        cdef_ctrls->default_first_pass_fs_uv[1] = -1;
                    }
                }
                // if list0/list1 filters are the same, skip CDEF search, and use the filter selected by the ref frames
                else if (cdef_ctrls->first_pass_fs_num == 2 &&
                         ref_obj_l0->ref_cdef_strengths[0][0] == ref_obj_l1->ref_cdef_strengths[0][0]) {
                    cdef_ctrls->use_reference_cdef_fs = 1;

                    cdef_ctrls->pred_y_f  = ref_obj_l0->ref_cdef_strengths[0][0];
                    cdef_ctrls->pred_uv_f = MIN(
                        63, MAX(0, (ref_obj_l0->ref_cdef_strengths[1][0] + ref_obj_l1->ref_cdef_strengths[1][0]) / 2));
                    cdef_ctrls->first_pass_fs_num          = 0;
                    cdef_ctrls->default_second_pass_fs_num = 0;
                }
            }
            // Chroma
            else if (ref_obj_l0->ref_cdef_strengths[1][0] == cdef_ctrls->default_first_pass_fs_uv[0]) {
                cdef_ctrls->default_first_pass_fs_uv[0] = -1;
                cdef_ctrls->default_first_pass_fs_uv[1] = -1;
            }

            // Set cdef to off if pred luma is.
            if (cdef_ctrls->first_pass_fs_num == 1) {
                pcs->ppcs->cdef_level = 0;
            }
        }
    }
}

static const uint32_t disable_cdef_th[4][INPUT_SIZE_COUNT] = {{0, 0, 0, 0, 0, 0, 0},
                                                              {100, 200, 500, 800, 1000, 1000, 1000},
                                                              {900, 1000, 2000, 3000, 4000, 4000, 4000},
                                                              {6000, 7000, 8000, 9000, 10000, 10000, 10000}};

// Return true if CDEF can be skipped, false if it should be performed
static bool me_based_cdef_skip(PictureControlSet* pcs) {
    if (pcs->slice_type == I_SLICE) {
        return false;
    }

    const uint8_t  in_res = pcs->ppcs->input_resolution;
    const uint32_t use_zero_strength_th =
        disable_cdef_th[pcs->ppcs->cdef_recon_ctrls.zero_filter_strength_lvl][in_res] * (pcs->temporal_layer_index + 1);
    if (!use_zero_strength_th) {
        return false;
    }

    uint32_t total_me_sad = 0;
    for (uint16_t b64_index = 0; b64_index < pcs->b64_total_count; ++b64_index) {
        total_me_sad += pcs->ppcs->rc_me_distortion[b64_index];
    }
    const uint32_t average_me_sad = total_me_sad / pcs->b64_total_count;

    const uint16_t prev_cdef_dist_th = pcs->ppcs->cdef_recon_ctrls.prev_cdef_dist_th;
    int32_t        prev_cdef_dist    = 0;
    if (prev_cdef_dist_th) {
        int32_t tot_refs = 0;
        for (uint32_t ref_it = 0; ref_it < pcs->ppcs->tot_ref_frame_types; ++ref_it) {
            MvReferenceFrame ref_pair = pcs->ppcs->ref_frame_type_arr[ref_it];
            MvReferenceFrame rf[2];
            av1_set_ref_frame(rf, ref_pair);

            if (rf[1] == SV1_NONE_FRAME) {
                uint8_t          list_idx = get_list_idx(rf[0]);
                uint8_t          ref_idx  = get_ref_frame_idx(rf[0]);
                ReferenceObject* ref_obj  = pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;

                if (ref_obj->cdef_dist_dev >= 0 && ref_obj->tmp_layer_idx <= pcs->temporal_layer_index) {
                    prev_cdef_dist += ref_obj->cdef_dist_dev;
                    tot_refs++;
                }
            }
        }
        if (tot_refs) {
            prev_cdef_dist /= tot_refs;
        }
    }

    if (!prev_cdef_dist_th || (prev_cdef_dist < prev_cdef_dist_th * (pcs->temporal_layer_index + 1))) {
        if (average_me_sad < use_zero_strength_th) {
            return true;
        }
    }
    return false;
}

/******************************************************
 * Prepare Input Picture 16b
 *  Convert the 8-bit input picture to 16-bit format
 ******************************************************/
static void prepare_input_picture16b(SequenceControlSet* scs, PictureControlSet* pcs, PictureBufferDesc* input_pic_8bit,
                                     PictureBufferDesc* input_pic_16bit) {
    (void)scs;
    (void)pcs;

    // Convert Y plane (luma)
    uint8_t*  buf_8bit_y  = input_pic_8bit->y_buffer;
    uint16_t* buf_16bit_y = (uint16_t*)input_pic_16bit->y_buffer;
    svt_convert_8bit_to_16bit(buf_8bit_y,
                              input_pic_8bit->y_stride,
                              buf_16bit_y,
                              input_pic_16bit->y_stride,
                              input_pic_8bit->width,
                              input_pic_8bit->height);

    // Convert U plane (Cb chroma)
    uint8_t*  buf_8bit_u  = input_pic_8bit->u_buffer;
    uint16_t* buf_16bit_u = (uint16_t*)input_pic_16bit->u_buffer;
    svt_convert_8bit_to_16bit(buf_8bit_u,
                              input_pic_8bit->u_stride,
                              buf_16bit_u,
                              input_pic_16bit->u_stride,
                              input_pic_8bit->width >> 1,
                              input_pic_8bit->height >> 1);

    // Convert V plane (Cr chroma)
    uint8_t*  buf_8bit_v  = input_pic_8bit->v_buffer;
    uint16_t* buf_16bit_v = (uint16_t*)input_pic_16bit->v_buffer;
    svt_convert_8bit_to_16bit(buf_8bit_v,
                              input_pic_8bit->v_stride,
                              buf_16bit_v,
                              input_pic_16bit->v_stride,
                              input_pic_8bit->width >> 1,
                              input_pic_8bit->height >> 1);
}

/*!\brief Set the primary reference frame before encoding a frame.
 *
 * \ingroup high_level_algo
 */
static void set_primary_ref_frame(AV2_COMMON* const cm) {
    cm->features.signal_primary_ref_frame = 0;
    // Got the derived_primary_ref_frame.
    int tmp_ref_frame[2] = { 0 };
    choose_primary_secondary_ref_frame(cm, tmp_ref_frame, 0);
    cm->features.derived_primary_ref_frame = tmp_ref_frame[0];
    cm->features.derived_secondary_ref_frame = tmp_ref_frame[1];
    // The primary_ref_frame can be set to other refs other than the derived
    // one. If that is needed, disable primary_ref_frame search.
    cm->features.primary_ref_frame = cm->features.derived_primary_ref_frame;
    //if (cpi->ext_flags.use_primary_ref_none) {
    //    cm->features.primary_ref_frame = PRIMARY_REF_NONE;
    //}

    // Set primary reference frame while the error resilience mode is turned on.
    //set_primary_ref_frame_for_error_resilient(cpi);

    //if (cm->features.primary_ref_frame == PRIMARY_REF_NONE &&
    //    cm->features.derived_primary_ref_frame != PRIMARY_REF_NONE) {
    //    cm->features.signal_primary_ref_frame = 1;
    //    choose_primary_secondary_ref_frame(cm, tmp_ref_frame, 1);
    //    cm->features.derived_primary_ref_frame = tmp_ref_frame[0];
    //    cm->features.derived_secondary_ref_frame = tmp_ref_frame[1];
    //}
}

/* Mode Decision Configuration Kernel */

/*********************************************************************************
 *
 * @brief
 *  The Mode Decision Configuration Process involves a number of initialization steps,
 *  setting flags for a number of features, and determining the blocks to be considered
 *  in subsequent MD stages.
 *
 * @par Description:
 *  The Mode Decision Configuration Process involves a number of initialization steps,
 *  setting flags for a number of features, and determining the blocks to be considered
 *  in subsequent MD stages. Examples of flags that are set are the flags for filter intra,
 *  eighth-pel and warped motion and flags for updating the cumulative density functions
 *  Examples of initializations include initializations for picture chroma QP offsets,
 *  CDEF strength, self-guided restoration filter parameters, quantization parameters,
 *  lambda arrays, mv and coefficient rate estimation arrays.
 *
 *  The set of blocks to be processed in subsequent MD stages is decided in this process as a
 *  function of the picture depth mode (pic_depth_mode).
 *
 * @param[in] Configurations
 *  Configuration flags that are to be set
 *
 * @param[out] Initializations
 *  Initializations for various flags and variables
 *
 ********************************************************************************/
void* svt_aom_mode_decision_configuration_kernel(void* input_ptr) {
    // Context & SCS & PCS
    ThreadContext*                    thread_ctx  = (ThreadContext*)input_ptr;
    ModeDecisionConfigurationContext* context_ptr = (ModeDecisionConfigurationContext*)thread_ctx->priv;
    // Input
    ObjectWrapper* rc_results_wrapper;

    // Output
    ObjectWrapper* enc_dec_tasks_wrapper;

    for (;;) {
        // Get RateControl Results
        SVT_GET_FULL_OBJECT(context_ptr->rate_control_input_fifo_ptr, &rc_results_wrapper);

        RateControlResults* rc_results = (RateControlResults*)rc_results_wrapper->object_ptr;
        PictureControlSet*  pcs        = (PictureControlSet*)rc_results->pcs_wrapper->object_ptr;
        SequenceControlSet* scs        = pcs->scs;
        pcs->min_me_clpx               = 0;
        pcs->max_me_clpx               = 0;
        pcs->avg_me_clpx               = 0;

        enc_setup_mi(&pcs->ppcs->av2_cm->mi_params);

        // Set the primary/secondary ref frame(s)
        // Moved here from pic_mgr b/c pri/sec derivations depend on QP, which isn't derived in pic_mgr
        set_primary_ref_frame(pcs->ppcs->av2_cm);
        pcs->ppcs->av2_cm->features.cross_frame_context = CROSS_FRAME_CONTEXT_FORWARD;

        //CHKN TODO Revisit after aving 8bit prediction path
        prepare_input_picture16b(scs, pcs, pcs->ppcs->enhanced_pic, pcs->input_frame16bit);

        if (pcs->slice_type != I_SLICE) {
            uint32_t b64_idx;
            uint64_t avg_me_clpx = 0;
            uint64_t min_dist    = (uint64_t)~0;
            uint64_t max_dist    = 0;

            for (b64_idx = 0; b64_idx < pcs->ppcs->b64_total_count; ++b64_idx) {
                avg_me_clpx += pcs->ppcs->me_8x8_cost_variance[b64_idx];
                min_dist = MIN(pcs->ppcs->me_8x8_cost_variance[b64_idx], min_dist);
                max_dist = MAX(pcs->ppcs->me_8x8_cost_variance[b64_idx], max_dist);
            }
            pcs->min_me_clpx = min_dist;
            pcs->max_me_clpx = max_dist;
            pcs->avg_me_clpx = avg_me_clpx / pcs->ppcs->b64_total_count;
        }
        pcs->coeff_lvl = INVALID_LVL;
        if (scs->allintra) {
            derive_intra_coeff_level(pcs);
        } else if (!scs->static_config.rtc && pcs->slice_type != I_SLICE && !pcs->ppcs->sc_class1) {
            derive_inter_coeff_level(pcs);
        }
        // -------
        // Scale references if resolution of the reference is different than the input
        // reference scaling resizes reference frame to different size, need check each reference frame for scaling
        // -------
        if ((scs->static_config.resize_mode != RESIZE_NONE) && pcs->slice_type != I_SLICE) {
            if (pcs->ppcs->is_ref == true && pcs->ppcs->ref_pic_wrapper != NULL) {
                // update mi_rows and mi_cols for the reference pic wrapper (used in mfmv for other
                // pictures)
                ReferenceObject* ref_object = pcs->ppcs->ref_pic_wrapper->object_ptr;
                ref_object->mi_rows         = pcs->ppcs->aligned_height >> MI_SIZE_LOG2;
                ref_object->mi_cols         = pcs->ppcs->aligned_width >> MI_SIZE_LOG2;
            }

            svt_aom_scale_rec_references(pcs, pcs->ppcs->enhanced_pic);
        }

        FrameHeader* frm_hdr = &pcs->ppcs->frm_hdr;
        // Mode Decision Configuration Kernel Signal(s) derivation
        if (scs->allintra) {
            svt_aom_sig_deriv_mode_decision_config_allintra(scs, pcs);
        } else if (scs->static_config.rtc) {
            svt_aom_sig_deriv_mode_decision_config_rtc(scs, pcs);
        } else {
            svt_aom_sig_deriv_mode_decision_config_default(scs, pcs);
        }

#if CONFIG_SMVP_IMPROVEMENT
        if (pcs->slice_type != I_SLICE) {
            if (scs->mfmv_enabled) {
                av1_setup_motion_field(pcs->ppcs->av1_cm, pcs);
            } else {
                av1_setup_ref_frame_sides(pcs);
            }
        }
#else
        if (pcs->slice_type != I_SLICE && scs->mfmv_enabled) {
            av1_setup_motion_field(pcs->ppcs->av1_cm, pcs);
        }
        // TODO: After implementing AV2 MFMV, this only needs to be called when MFMV is disabled
        av2_setup_ref_frame_sides(pcs->ppcs->av2_cm, pcs);
#endif

        pcs->intra_coded_area = 0;
        pcs->skip_coded_area  = 0;
        pcs->hp_coded_area    = 0;
        pcs->avg_cnt_zeromv   = 0;
        // Init block selection
        set_global_motion_field(pcs);

        svt_av2_qm_init(pcs->ppcs);
        // Initialize the rate estimation tables for the frame
        init_frame_rate_tables(pcs);
        if (frm_hdr->allow_intrabc) {
            IntrabcCtrls* intraBC_ctrls = &(pcs->ppcs->intrabc_ctrls);
            // Generate hash table for intra-Bc if max block size is set
            if (intraBC_ctrls->max_block_size_hash) {
                generate_ibc_data(pcs);
            }

            // Initialize search sites for diamond/3-step search for intra-Bc
            svt_av2_init3smotion_compensation(&pcs->ss_cfg, pcs->ppcs->enhanced_pic->y_stride);

            if (intraBC_ctrls->mesh_qp_scaling) {
                // QP-scaled thresholds
                uint32_t q_weight, q_weight_denom;
                svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.intra_bc_mesh_qp_scaling,
                                                        &q_weight,
                                                        &q_weight_denom,
                                                        pcs->scs->static_config.qp);

                MeshPattern* mesh_patterns = intraBC_ctrls->mesh_patterns;

                for (int i = 0; i < MAX_MESH_STEP; i++) {
                    mesh_patterns[i].range = DIVIDE_AND_ROUND(mesh_patterns[i].range * q_weight, q_weight_denom);
                }
            }
        }
        CdefSearchControls* cdef_ctrls = &pcs->ppcs->cdef_search_ctrls;
        const uint8_t       skip_perc  = pcs->ref_skip_percentage;
        if (me_based_cdef_skip(pcs) || (skip_perc > 75 && cdef_ctrls->use_skip_detector) ||
            (scs->vq_ctrls.sharpness_ctrls.cdef && pcs->ppcs->is_noise_level)) {
            pcs->ppcs->cdef_level = 0;
        } else if (cdef_ctrls->use_reference_cdef_fs || cdef_ctrls->search_best_ref_fs) {
            update_cdef_filters_on_ref_info(pcs);
        }

        if (scs->vq_ctrls.sharpness_ctrls.restoration && pcs->ppcs->is_noise_level) {
            pcs->ppcs->enable_restoration = 0;
        }

        pcs->mimic_only_tx_4x4 = 0;
        if (frm_hdr->segmentation_params.segmentation_enabled) {
            bool has_lossless_segment = 0;
            // Loop through each segment to determine if it is coded losslessly
            for (int segment_id = 0; segment_id < MAX_SEGMENTS; segment_id++) {
                pcs->lossless[segment_id] = 0;
                pcs->lossless[segment_id] =
                    ((int16_t)((int16_t)pcs->ppcs->frm_hdr.quantization_params.base_q_idx +
                               pcs->ppcs->frm_hdr.segmentation_params.feature_data[segment_id][SEG_LVL_ALT_Q])) <= 0;
                has_lossless_segment = has_lossless_segment || pcs->lossless[segment_id];
            }
            // Derive coded_lossless; true if the frame is fully lossless at the coded resolution.
            frm_hdr->coded_lossless = 1;
            for (int segment_id = 0; segment_id < MAX_SEGMENTS; segment_id++) {
                if (!pcs->lossless[segment_id]) {
                    frm_hdr->coded_lossless = 0;
                    break;
                }
            }
            // To Do: fix the case of lossy and lossless segments in the same frame
            if (!frm_hdr->coded_lossless && has_lossless_segment) {
                frm_hdr->segmentation_params.segmentation_enabled = 0;
            }
        }
        if (!frm_hdr->segmentation_params.segmentation_enabled) {
            frm_hdr->coded_lossless = pcs->lossless[0] = !pcs->ppcs->frm_hdr.quantization_params.base_q_idx;
        }

        // Derive all_lossless (equals coded_lossless).
        frm_hdr->all_lossless = frm_hdr->coded_lossless;

        if (frm_hdr->coded_lossless) {
            pcs->ppcs->frm_hdr.delta_q_params.delta_q_present = 0;
            frm_hdr->quantization_params.delta_q_dc[PLANE_Y]  = 0;
            frm_hdr->quantization_params.delta_q_ac[PLANE_U]  = 0;
            frm_hdr->quantization_params.delta_q_dc[PLANE_U]  = 0;
            frm_hdr->quantization_params.delta_q_ac[PLANE_V]  = 0;
            frm_hdr->quantization_params.delta_q_dc[PLANE_V]  = 0;
            pcs->ppcs->dlf_ctrls.enabled                      = 0;
            pcs->ppcs->cdef_level                             = 0;
        }

        if (frm_hdr->all_lossless) {
            pcs->ppcs->enable_restoration = 0;
        }

        // The following shortcuts are necessary to enforce the use of SV1_BLOCK_4X4, SV1_BLOCK_8X8, and SV1_TX_4X4,
        // these cannot be controlled at the block level, so they are invoked even if only one segment is marked as lossless
        if (frm_hdr
                ->coded_lossless /*|| (frm_hdr->segmentation_params.segmentation_enabled && has_lossless_segment)*/) {
            pcs->mimic_only_tx_4x4                      = 1;
            frm_hdr->tx_mode                            = TX_MODE_SELECT;
            pcs->pic_depth_removal_level                = 0;
            pcs->pic_block_based_depth_refinement_level = 0;
            pcs->pic_bypass_encdec = scs->static_config.encoder_bit_depth != SVT_EIGHT_BIT ? 0 : pcs->pic_bypass_encdec;
        }
        // Post the results to the MD processes
        uint16_t tg_count = pcs->ppcs->tile_group_cols * pcs->ppcs->tile_group_rows;
        for (uint16_t tile_group_idx = 0; tile_group_idx < tg_count; tile_group_idx++) {
            svt_get_empty_object(context_ptr->mode_decision_configuration_output_fifo_ptr, &enc_dec_tasks_wrapper);

            EncDecTasks* enc_dec_tasks      = (EncDecTasks*)enc_dec_tasks_wrapper->object_ptr;
            enc_dec_tasks->pcs_wrapper      = rc_results->pcs_wrapper;
            enc_dec_tasks->input_type       = ENCDEC_TASKS_MDC_INPUT;
            enc_dec_tasks->tile_group_index = tile_group_idx;

            // Post the Full Results Object
            svt_post_full_object(enc_dec_tasks_wrapper);
        }
        // Release Rate Control Results
        svt_release_object(rc_results_wrapper);
    }

    return NULL;
}
