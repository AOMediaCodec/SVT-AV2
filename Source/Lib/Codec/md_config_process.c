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
#include "deblocking_filter.h"
#include "global_me.h"
#include "aom_dsp_rtcd.h"
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/pred_common.h"

void        av2_enc_setup_tip_frame(AV2_COMMON* const cm, PictureBufferDesc* source_pic, int one_sided_all);
void        enc_setup_mi(CommonModeInfoParams* mi_params);
void svt_av2_build_quantizer(SvtBitDepth bit_depth, int32_t y_dc_delta_q,
                             int32_t u_dc_delta_q, int32_t u_ac_delta_q, int32_t v_dc_delta_q, int32_t v_ac_delta_q,
                             int base_y_dc_delta_q, int base_uv_dc_delta_q,
                             Quants* const quants, SV1_Dequants* const deq) {
    int32_t i, q, quant_qtx;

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

// Set the frame MV precision: QTR-pel from 4K (from 1080p with the screen content tools) with flex MV; else 1/8-pel at
// low qindex, or when the ref frames use many 1/8-pel MVs; else QTR-pel
static void set_frame_mv_precision(SequenceControlSet* scs, PictureControlSet* pcs) {
    AV2_COMMON* cm       = pcs->ppcs->av2_cm;
    const int   qindex   = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;
    const bool  qtr_only = cm->seq_params.enable_flex_mvres &&
        (scs->input_resolution >= INPUT_SIZE_4K_RANGE ||
         (scs->input_resolution >= INPUT_SIZE_1080p_RANGE && cm->features.allow_screen_content_tools));
    const bool use_eighth_pel = !qtr_only &&
        (qindex < HIGH_PRECISION_MV_QTHRESH_0 ||
         (pcs->ref_hp_percentage > HIGH_PRECISION_REF_PERC_TH && qindex < HIGH_PRECISION_MV_QTHRESH_1));

    if (cm->features.cur_frame_force_integer_mv) {
        cm->features.fr_mv_precision     = MV_PRECISION_ONE_PEL;
        cm->features.use_pb_mv_precision = 0;
    } else {
        cm->features.fr_mv_precision = use_eighth_pel ? MV_PRECISION_ONE_EIGHTH_PEL : MV_PRECISION_QTR_PEL;
        // Normative: derived by the decoder from the sequence flag (not signaled per frame), so it can not depend on
        // the encoder flex MV level; the level only controls the lower precision candidates
        cm->features.use_pb_mv_precision = cm->seq_params.enable_flex_mvres;
    }
    cm->features.most_probable_fr_mv_precision = cm->features.fr_mv_precision;
}

// Initialize the rate cost tables for the frame
static void init_frame_rate_tables(PictureControlSet* pcs) {
    MdRateEstimationContext* md_rate_est_ctx = pcs->md_rate_est_ctx;
    AV2_COMMON*              cm              = pcs->ppcs->av2_cm;

    // Get the frame cdf contexts
    if (cm->features.primary_ref_frame == PRIMARY_REF_NONE ||
        cm->features.cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED) {
        cm->fc = &pcs->md_frame_context;
        svt_av2_set_default_frame_contexts(cm);
    } else {
        ReferenceObject* ref = (ReferenceObject*)pcs->ref_pic_ptr_array[cm->features.primary_ref_frame]->object_ptr;
        svt_memcpy(&pcs->md_frame_context, &ref->frame_context, sizeof(FRAME_CONTEXT));
        cm->fc = &pcs->md_frame_context;

        // see get_primary_ref_frame_buf
        int ref_frame_used = PRIMARY_REF_NONE;
        int map_idx        = INVALID_IDX; // map_idx is the dpb_idx
        get_secondary_reference_frame_idx(cm, &ref_frame_used, &map_idx);
        if (ref_frame_used != PRIMARY_REF_NONE) {
            ref = (ReferenceObject*)pcs->ref_pic_ptr_array[ref_frame_used]->object_ptr;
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
    const int rdmult      = av2_compute_rd_mult_bit_depth(cm,
                                                          pcs->ppcs->frm_hdr.quantization_params.base_q_idx,
                                                          pcs->scs->allintra ? 0 : 1,
                                                          pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
                                                          pcs->scs->static_config.encoder_bit_depth);
    int errorperbit = rdmult >> RD_EPB_SHIFT;
    errorperbit += (errorperbit == 0);
    md_rate_est_ctx->mv_costs.errorperbit = errorperbit;
    if (cm->features.allow_intrabc) {
        svt_av2_fill_dv_costs(&md_rate_est_ctx->dv_costs, &pcs->md_frame_context, &md_rate_est_ctx->mv_costs);
    }

    // Initial Rate Estimation of the quantized coefficients
    svt_av2_fill_coeff_costs(&md_rate_est_ctx->coeff_costs, &pcs->md_frame_context, av2_num_planes(cm));
}

// Perform initializations needed for MD
void mdc_init_qp_update(PictureControlSet* pcs) {
    pcs->intra_coded_area   = 0;
    pcs->skip_coded_area    = 0;
    pcs->hp_coded_area      = 0;
    pcs->avg_cnt_zeromv     = 0;
    pcs->bawp_eligible_area = 0;
    pcs->bawp_used_area     = 0;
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

int32_t svt_aom_noise_log1p_fp16(int32_t noise_level_fp16);

// avm should_prune_bawp_by_gop_usage(), with the GOP state taken from a reference of the same GOP
static bool should_prune_bawp_by_gop_usage(PictureControlSet* pcs) {
    const AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    if (frame_is_intra_only(cm) || pcs->temporal_layer_index == 0) {
        pcs->bawp_gop_id = pcs->picture_number;
        return false;
    }
    for (int r = 0; r < cm->ref_frames_info.num_total_refs; r++) {
        const ReferenceObject* ref = (const ReferenceObject*)pcs->ref_pic_ptr_array[r]->object_ptr;
        if (ref->bawp_gop_id > pcs->picture_number && (pcs->bawp_gop_id == 0 || ref->bawp_gop_usage[1] >= 0)) {
            pcs->bawp_gop_id       = ref->bawp_gop_id;
            pcs->bawp_gop_usage[0] = ref->bawp_gop_usage[0];
            pcs->bawp_gop_usage[1] = ref->bawp_gop_usage[1];
        }
    }
    if (pcs->temporal_layer_index < 2) {
        return false;
    }
    if (pcs->bawp_gop_usage[0] < 0 || pcs->bawp_gop_usage[1] < 0) {
        return false;
    }
    return pcs->bawp_gop_usage[0] + pcs->bawp_gop_usage[1] <= 1.0;
}

static void generate_ibc_data(PictureControlSet* pcs) {
    const int pic_width  = pcs->ppcs->aligned_width;
    const int pic_height = pcs->ppcs->aligned_height;

    const uint8_t max_sb_size = pcs->ppcs->intrabc_ctrls.max_block_size_hash;
    const int      part_lvl    = pcs->scs->allintra ? get_partition_level_allintra(pcs->enc_mode)
        : pcs->scs->static_config.rtc ? get_partition_level_rtc(pcs->enc_mode)
                                      : get_partition_level_default(pcs->enc_mode, pcs->ppcs->input_resolution, 1);
    PartitionCtrls part_ctrls  = {0};
    set_partition_ctrls(NULL, &part_ctrls, part_lvl, NULL);
    const uint8_t enable_4x4 = part_ctrls.enable_4xN_blocks;

    // --- AVM IBC hash dictionary (24-bit CRC). ---
    // Drives the libavm passes (dual hash + same-info filter), on the 16-bit input_frame16bit.
    // The table is stored on pcs; the per-context query CRC/scratch is wired separately (md_process).
    // Dims are aligned so the position indexing is consistent with the block origins used at query time.
    {
        IntraBCHashInfo* info   = &pcs->intrabc_hash_info;
        const uint16_t*  y16    = (const uint16_t*)pcs->input_frame16bit->y_buffer; // picture (0,0)
        const int        stride = pcs->input_frame16bit->y_stride;
        const int        cw     = pic_width;
        const int        ch     = pic_height;

        av2_hash_table_init(info); // init the two 24-bit CRCs (once per pcs) + null the table
        av2_hash_table_create(&info->intrabc_hash_table);

        // Updated in place: each output position only reads the same or later positions.
        uint32_t* avm_hash[2];
        int8_t*   avm_same[3];
        for (int hj = 0; hj < 2; hj++) {
            SVT_MALLOC_ARRAY_NO_CHECK(avm_hash[hj], cw * ch);
        }
        for (int sj = 0; sj < 3; sj++) {
            SVT_MALLOC_ARRAY_NO_CHECK(avm_same[sj], cw * ch);
        }

        av2_generate_block_2x2_hash_value(info, y16, stride, cw, ch, avm_hash, avm_same);
        for (int size = 4; size <= max_sb_size; size <<= 1) {
            av2_generate_block_hash_value(info, cw, ch, size, avm_hash, avm_hash, avm_same, avm_same);
            if (size >= pcs->ppcs->intrabc_ctrls.min_block_size_hash && (size != 4 || enable_4x4)) {
                av2_add_to_hash_map_by_row_with_precal_data(
                    &info->intrabc_hash_table, avm_hash, avm_same[2], cw, ch, size);
            }
        }

        for (int hj = 0; hj < 2; hj++) {
            SVT_FREE_ARRAY(avm_hash[hj]);
        }
        for (int sj = 0; sj < 3; sj++) {
            SVT_FREE_ARRAY(avm_same[sj]);
        }
    }
}

// The coeff level thresholds come from SVT-AV1 and are tuned for its 0..63 qp: bring the q-index (minus the bit-depth
// offset) to that scale
static uint64_t coeff_lvl_qp(const SequenceControlSet* scs) {
    const int32_t qindex_8bit = (int32_t)scs->static_config.qp -
        svt_av2_get_qindex_bit_depth_offset(scs->static_config.encoder_bit_depth);
    return (uint64_t)MAX(1, qindex_8bit >> 2);
}

static void derive_intra_coeff_level(PictureControlSet* pcs) {
    uint64_t cmplx = pcs->ppcs->pic_avg_variance / coeff_lvl_qp(pcs->scs);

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
    uint64_t cmplx               = pcs->ppcs->norm_me_dist / coeff_lvl_qp(pcs->scs);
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
            ReferenceObject* ref_obj_l0 = (ReferenceObject*)pcs->ref_pic_ptr_array[0]->object_ptr;
            for (uint8_t fs = 0; fs < ref_obj_l0->ref_cdef_strengths_num; fs++) {
                if (ref_obj_l0->ref_cdef_strengths[0][fs] < lowest_sg) {
                    lowest_sg = ref_obj_l0->ref_cdef_strengths[0][fs];
                }
                if (ref_obj_l0->ref_cdef_strengths[0][fs] > highest_sg) {
                    highest_sg = ref_obj_l0->ref_cdef_strengths[0][fs];
                }
            }
            if (pcs->slice_type == B_SLICE && pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
                // Add filter from list1
                ReferenceObject* ref_obj_l1 = (ReferenceObject*)pcs->ref_pic_ptr_array[1]->object_ptr;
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
            // Set cdef to off if pred is.
            if ((cdef_ctrls->pred_y_f == 0) && (cdef_ctrls->pred_uv_f == 0)) {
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

    if (average_me_sad < use_zero_strength_th) {
        return true;
    }
    return false;
}

/******************************************************
 * Prepare Input Picture 16b
 *  Convert the 8-bit input picture to 16-bit format
 ******************************************************/
static void prepare_input_picture16b(SequenceControlSet* scs, PictureControlSet* pcs, PictureBufferDesc* input_pic_8bit,
                                     PictureBufferDesc* input_pic_16bit) {
    (void)pcs;

    const bool is_hbd = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    // svt_compressed_packmsb consumes (width / 4) bytes of the 2-bit plane per row, so round the
    // packed width up to a multiple of 4. The extra (<4) columns fall inside the border region that
    // the padding step below overwrites, so no stale samples remain inside [0, width).
    const uint32_t y_w  = is_hbd ? ((input_pic_8bit->width + 3) & ~3u) : input_pic_8bit->width;
    const uint32_t uv_w = is_hbd ? (((input_pic_8bit->width >> 1) + 3) & ~3u) : (input_pic_8bit->width >> 1);

    // Convert Y plane (luma)
    uint8_t*  buf_8bit_y  = input_pic_8bit->y_buffer;
    uint16_t* buf_16bit_y = (uint16_t*)input_pic_16bit->y_buffer;
    if (is_hbd) {
        svt_aom_compressed_pack_sb(buf_8bit_y,
                                   input_pic_8bit->y_stride,
                                   input_pic_8bit->y_buffer_bit_inc,
                                   input_pic_8bit->y_stride / 4,
                                   buf_16bit_y,
                                   input_pic_16bit->y_stride,
                                   y_w,
                                   input_pic_8bit->height);
    } else {
        svt_convert_8bit_to_16bit(
            buf_8bit_y, input_pic_8bit->y_stride, buf_16bit_y, input_pic_16bit->y_stride, y_w, input_pic_8bit->height);
    }

    // Generate padding separately in case input_pic_8bit/input_pic_16bit have different border sizes
    svt_aom_generate_padding16_bit(buf_16bit_y,
                                   input_pic_16bit->y_stride,
                                   input_pic_16bit->width,
                                   input_pic_16bit->height,
                                   input_pic_16bit->border,
                                   input_pic_16bit->border);

    // Convert U plane (Cb chroma)
    uint8_t*  buf_8bit_u  = input_pic_8bit->u_buffer;
    uint16_t* buf_16bit_u = (uint16_t*)input_pic_16bit->u_buffer;
    if (is_hbd) {
        svt_aom_compressed_pack_sb(buf_8bit_u,
                                   input_pic_8bit->u_stride,
                                   input_pic_8bit->u_buffer_bit_inc,
                                   input_pic_8bit->u_stride / 4,
                                   buf_16bit_u,
                                   input_pic_16bit->u_stride,
                                   uv_w,
                                   input_pic_8bit->height >> 1);
    } else {
        svt_convert_8bit_to_16bit(buf_8bit_u,
                                  input_pic_8bit->u_stride,
                                  buf_16bit_u,
                                  input_pic_16bit->u_stride,
                                  uv_w,
                                  input_pic_8bit->height >> 1);
    }

    // Generate padding separately in case input_pic_8bit/input_pic_16bit have different border sizes
    svt_aom_generate_padding16_bit(buf_16bit_u,
                                   input_pic_16bit->u_stride,
                                   input_pic_16bit->width >> 1,
                                   input_pic_16bit->height >> 1,
                                   input_pic_16bit->border >> 1,
                                   input_pic_16bit->border >> 1);

    // Convert V plane (Cr chroma)
    uint8_t*  buf_8bit_v  = input_pic_8bit->v_buffer;
    uint16_t* buf_16bit_v = (uint16_t*)input_pic_16bit->v_buffer;
    if (is_hbd) {
        svt_aom_compressed_pack_sb(buf_8bit_v,
                                   input_pic_8bit->v_stride,
                                   input_pic_8bit->v_buffer_bit_inc,
                                   input_pic_8bit->v_stride / 4,
                                   buf_16bit_v,
                                   input_pic_16bit->v_stride,
                                   uv_w,
                                   input_pic_8bit->height >> 1);
    } else {
        svt_convert_8bit_to_16bit(buf_8bit_v,
                                  input_pic_8bit->v_stride,
                                  buf_16bit_v,
                                  input_pic_16bit->v_stride,
                                  uv_w,
                                  input_pic_8bit->height >> 1);
    }

    // Generate padding separately in case input_pic_8bit/input_pic_16bit have different border sizes
    svt_aom_generate_padding16_bit(buf_16bit_v,
                                   input_pic_16bit->v_stride,
                                   input_pic_16bit->width >> 1,
                                   input_pic_16bit->height >> 1,
                                   input_pic_16bit->border >> 1,
                                   input_pic_16bit->border >> 1);
}

/*!\brief Set the primary reference frame before encoding a frame.
 *
 * \ingroup high_level_algo
 */
static void set_primary_ref_frame(AV2_COMMON* const cm) {
    cm->features.signal_primary_ref_frame = 0;
    // Got the derived_primary_ref_frame.
    int tmp_ref_frame[2] = {0};
    choose_primary_secondary_ref_frame(cm, tmp_ref_frame, 0);
    cm->features.derived_primary_ref_frame   = tmp_ref_frame[0];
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
SvtErrorType svt_aom_mode_decision_configuration_kernel_iter(void* context) {
    // Context & SCS & PCS
    ModeDecisionConfigurationContext* context_ptr = (ModeDecisionConfigurationContext*)context;
    // Input
    ObjectWrapper* rc_results_wrapper = NULL;

    // Output
    ObjectWrapper* enc_dec_tasks_wrapper = NULL;

    // Get RateControl Results
    const SvtErrorType status = svt_get_full_object(context_ptr->rate_control_input_fifo_ptr, &rc_results_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

        RateControlResults* rc_results = (RateControlResults*)rc_results_wrapper->object_ptr;
        PictureControlSet*  pcs        = (PictureControlSet*)rc_results->pcs_wrapper->object_ptr;
        SequenceControlSet* scs        = pcs->scs;
        pcs->min_me_clpx               = 0;
        pcs->max_me_clpx               = 0;
        pcs->avg_me_clpx               = 0;

        enc_setup_mi(&pcs->ppcs->av2_cm->mi_params);
        av2_setup_skip_mode_allowed(pcs->ppcs->av2_cm);
        //CHKN note: avm also shut skip mode for one sided references
        //CHKN TODO: if MD would not choose skip mode, then we can disable it
        pcs->ppcs->av2_cm->current_frame.skip_mode_info.skip_mode_flag =
            pcs->ppcs->av2_cm->current_frame.skip_mode_info.skip_mode_allowed;

        // Set the primary/secondary ref frame(s)
        // Moved here from pic_mgr b/c pri/sec derivations depend on QP, which isn't derived in pic_mgr
        set_primary_ref_frame(pcs->ppcs->av2_cm);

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
        } else if (!scs->static_config.rtc && pcs->slice_type != I_SLICE) {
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

        // Update frame TCQ mode from picture-level controls
        AV2_COMMON* tcq_cm = pcs->ppcs->av2_cm;
        assert(tcq_cm->seq_params.enable_tcq != TCQ_8ST || pcs->tcq_level != 0);
        tcq_cm->features.tcq_mode =
            tcq_cm->seq_params.enable_tcq != TCQ_DISABLE && pcs->tcq_level != 0 ? TCQ_8ST : TCQ_DISABLE;
        tcq_cm->features.allow_parity_hiding =
            tcq_cm->seq_params.enable_parity_hiding && tcq_cm->features.tcq_mode == TCQ_DISABLE;

        pcs->bawp_gop_id       = 0;
        pcs->bawp_gop_usage[0] = pcs->bawp_gop_usage[1] = -1.0;
        if (pcs->prune_bawp_by_gop_usage && should_prune_bawp_by_gop_usage(pcs)) {
            pcs->ppcs->av2_cm->features.enable_bawp = 0;
        }
        // Set the frame MV precision (the block MV precisions derive from it)
        if (pcs->slice_type != I_SLICE) {
            set_frame_mv_precision(scs, pcs);
        }

        // av2_setup_ref_frame_sides() is called unconditionally first.
        // Pinned to the fully-sampled step (not -1) since av2_fill_tpl_mvs_sample_gap,
        // needed for step == 2, isn't ported here.
        pcs->ppcs->av2_cm->tmvp_sample_step   = 1;
        pcs->ppcs->av2_cm->tmvp_sample_stepl2 = 0;
        av2_setup_ref_frame_sides(pcs->ppcs->av2_cm);
        if (pcs->slice_type != I_SLICE && pcs->ppcs->av2_cm->features.allow_ref_frame_mvs) {
            av2_setup_motion_field(pcs->ppcs->av2_cm);
        }

        av2_enc_setup_tip_frame(pcs->ppcs->av2_cm, pcs->input_frame16bit, scs->tip_ctrls.one_sided_all);
        // TIP-first: decide whether the normal encode is skipped
        svt_av2_tip_first_decide(pcs);
        if (pcs->tip_first_skip) {
            // Coded as TIP direct output, which has no in-loop filters (svt_av2_finalize_tip_mode turns them off)
            pcs->ppcs->dlf_ctrls.enabled  = 0;
            pcs->ppcs->cdef_level         = 0;
            pcs->ppcs->ccso_ctrls.enabled = 0;
            pcs->ppcs->enable_restoration = 0;
            pcs->ppcs->gdf_ctrls.enabled  = 0;
        }

        pcs->intra_coded_area   = 0;
        pcs->skip_coded_area    = 0;
        pcs->hp_coded_area      = 0;
        pcs->avg_cnt_zeromv     = 0;
        pcs->bawp_eligible_area = 0;
        pcs->bawp_used_area     = 0;
        // Init block selection
        svt_av2_qm_init(pcs->ppcs);
        // Initialize the rate estimation tables for the frame
        init_frame_rate_tables(pcs);
        if (pcs->ppcs->av2_cm->features.allow_intrabc) {
            IntrabcCtrls* intraBC_ctrls = &(pcs->ppcs->intrabc_ctrls);
            // Generate hash table for intra-Bc if max block size is set
            if (intraBC_ctrls->max_block_size_hash) {
                generate_ibc_data(pcs);
            }

            // Initialize search sites for diamond/3-step search for intra-Bc
            svt_av2_init3smotion_compensation(&pcs->ss_cfg, pcs->ppcs->enhanced_pic->y_stride);
        }
        CdefSearchControls* cdef_ctrls = &pcs->ppcs->cdef_search_ctrls;
        const uint8_t       skip_perc  = pcs->ref_skip_percentage;
        if (me_based_cdef_skip(pcs) || (skip_perc > 75 && cdef_ctrls->use_skip_detector) ||
            (scs->vq_ctrls.sharpness_ctrls.cdef && pcs->ppcs->is_noise_level)) {
            pcs->ppcs->cdef_level = 0;
        } else if (cdef_ctrls->use_reference_cdef_fs) {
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
            pcs->ppcs->av2_cm->delta_q_info.delta_q_present_flag = 0;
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

        // The following shortcuts are necessary to enforce the use of BLOCK_4X4, BLOCK_8X8, and SV1_TX_4X4,
        // these cannot be controlled at the block level, so they are invoked even if only one segment is marked as lossless
        if (frm_hdr
                ->coded_lossless /*|| (frm_hdr->segmentation_params.segmentation_enabled && has_lossless_segment)*/) {
            pcs->mimic_only_tx_4x4                      = 1;
            frm_hdr->tx_mode                            = TX_MODE_SELECT;
            pcs->pic_depth_removal_level                = 0;
            pcs->pic_bypass_encdec = scs->static_config.encoder_bit_depth != SVT_EIGHT_BIT ? 0 : pcs->pic_bypass_encdec;
        }
        // Deblock-aware partition search: needs the frame deblocked (DLF on) to be meaningful
        pcs->md_dlk_rd = svt_av2_get_md_dlk_rd(pcs->enc_mode) && pcs->ppcs->dlf_ctrls.enabled;
        if (pcs->md_dlk_rd) {
            svt_av2_dlf_init_for_md(pcs);
        }
        // Post the results to the MD processes
        uint16_t tg_count = pcs->ppcs->tile_group_cols * pcs->ppcs->tile_group_rows;
        for (uint16_t tile_group_idx = 0; tile_group_idx < tg_count; tile_group_idx++) {
            enc_dec_tasks_wrapper     = NULL;
            SvtErrorType return_error = svt_get_empty_object(context_ptr->mode_decision_configuration_output_fifo_ptr,
                                                             &enc_dec_tasks_wrapper);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(rc_results_wrapper);
                return return_error;
            }

            EncDecTasks* enc_dec_tasks      = (EncDecTasks*)enc_dec_tasks_wrapper->object_ptr;
            enc_dec_tasks->pcs_wrapper      = rc_results->pcs_wrapper;
            enc_dec_tasks->input_type       = ENCDEC_TASKS_MDC_INPUT;
            enc_dec_tasks->tile_group_index = tile_group_idx;

            // Post the Full Results Object
            return_error = svt_post_full_object(enc_dec_tasks_wrapper);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(enc_dec_tasks_wrapper);
                svt_release_object(rc_results_wrapper);
                return return_error;
            }
        }
        // Release Rate Control Results
        svt_release_object(rc_results_wrapper);
        return SVT_ErrorNone;
}

void* svt_aom_mode_decision_configuration_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_mode_decision_configuration_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
