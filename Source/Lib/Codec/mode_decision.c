/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

/***************************************
* Includes
***************************************/
#include <stdlib.h>
#include <limits.h>

#include "svt_av2_debug_macros.h"
#include "common_utils.h"
#include "definitions.h"
#include "sequence_control_set.h"
#include "mode_decision.h"
#include "md_process.h"
#include "avm_compat/av2/encoder/motion_search_facade.h"
#include "motion_estimation.h"

#include "av1me.h"
#include "hash.h"
#include "enc_inter_prediction.h"
#include "rd_cost.h"
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "resize.h"
#include "mcomp.h"
#include "ac_bias.h"
#include "src_ops_process.h"
#include "utility.h"
#include "adaptive_mv_pred.h"
#include "recon_intra.h"
#include "entropy_coding.h"
#include "avm_compat/av2/encoder/rdopt.h"

#include "av1me.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/pred_common.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/common/warp_motion2.h"
#include "avm_compat/av2/encoder/encodemv.h" // av2_find_best_ref_mv_from_stack (IBC DRL predictor pick)
#include "avm_compat/av2/encoder/rdopt.h" // av2_copy_usable_ref_mv_stack_and_weight
#include "avm_compat/av2/encoder/encoder_utils.h"
#include "avm_compat/av2/encoder/encodemv.h"
#include "avm_compat/av2/encoder/palette.h"
#include "avm_compat/av2/encoder/mcomp2.h"
#include "avm_compat/avm_dsp/variance.h"

PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MvReferenceFrame rf);
void               get_y_intra_mode_set(MB_MODE_INFO* mi, MACROBLOCKD* const xd);
void               get_uv_intra_mode_set(MB_MODE_INFO* mi);
void               av2_set_y_mode_and_delta_angle(const int mode_idx, MB_MODE_INFO* const mbmi);
int                get_uv_mode_idx_from_intra_list(const uint8_t* uv_intra_mode_list, UV_PREDICTION_MODE uv_mode);
MV_REFERENCE_FRAME svt2_get_ref_frame_type(uint8_t list, uint8_t ref_idx);

static int get_drl_refmv_count(int max_drl_bits, const MACROBLOCK* const x, const MV_REFERENCE_FRAME* ref_frame,
                               PREDICTION_MODE mode, int ref_idx, int has_second_drl, int use_amvd) {
    //MB_MODE_INFO_EXT *const mbmi_ext = x->mbmi_ext;
    //CHKN: there is too much memory reduandcy in mbmi_ext , xd, and  mbmi_ext_frame,
    //      for now there is no need to port mbmi_ext to svt

    int has_drl = have_drl_index(mode);
    if (!has_drl) {
        assert(mode == GLOBALMV || mode == GLOBAL_GLOBALMV || mode == WARPMV);
        return 1;
    }

    //MB_MODE_INFO* mbmi = x->e_mbd.mi[0];
    //if (has_second_drl(mbmi)) {
    if (has_second_drl) {
        return AVMMIN(max_drl_bits + 1, x->e_mbd.ref_mv_count[ref_frame[ref_idx]]);
    }

    const int8_t ref_frame_type = av2_ref_frame_type(ref_frame);

    int ref_mv_count = ref_frame_type > NONE_FRAME ? x->e_mbd.ref_mv_count[ref_frame_type] : 0;

    if (mode == NEWMV && use_amvd) {
        ref_mv_count = AVMMIN(ref_mv_count, 4);
    }

    if (x->e_mbd.mi[0]->skip_mode) {
        ref_mv_count = x->e_mbd.skip_mvp_candidate_list.ref_mv_count;
    }

    return AVMMIN(max_drl_bits + 1, ref_mv_count);
}

// cleanup TODO: candidate for WmCtrls beside warpmv_mvd_refs / warpmv_mvd_fullpel; avm hardcodes
// 16 at every speed for this call (reduce_search_range only affects the NEWMV one), so a control
// would deviate from upstream but is the only lever left for the full-pel stage's cost.
#define WARPMV_MVD_SEARCH_RANGE 16

#define INC_MD_CAND_CNT(cnt, max_can_count)                  \
    MULTI_LINE_MACRO_BEGIN                                   \
    if (cnt + 1 < max_can_count)                             \
        cnt++;                                               \
    else                                                     \
        SVT_ERROR("Mode decision candidate count exceeded"); \
    MULTI_LINE_MACRO_END

bool svt_av2_is_lossless_segment(PictureControlSet* pcs, int8_t segment_id) {
    FrameHeader* frm_hdr = &pcs->ppcs->frm_hdr;
    if (frm_hdr->segmentation_params.segmentation_enabled) {
        return pcs->lossless[segment_id];
    } else {
        return pcs->lossless[0];
    }
}

static bool check_mv_validity(int16_t x_mv, int16_t y_mv, uint8_t need_shift) {
    //go to 1/8th if input is 1/4pel
    int y = y_mv << need_shift;
    int x = x_mv << need_shift;
    /* AV2 limits
      -65536 < MV_x_in_1/8 or MV_y_in_1/8 < 65536
      which means in full pel:
      -4096 < MV_x_in_full_pel or MV_y_in_full_pel < 4096
    */
    return (y > MV_LOW && y < MV_UPP && x > MV_LOW && x < MV_UPP);
}

int svt_is_interintra_allowed(uint8_t enable_inter_intra, BlockSize bsize, PredictionMode mode,
                              const MvReferenceFrame ref_frame[2]) {
    return enable_inter_intra && svt_aom_is_interintra_allowed_bsize((const BlockSize)bsize) &&
        svt_aom_is_interintra_allowed_mode(mode) && svt_aom_is_interintra_allowed_ref(ref_frame);
}

// returns the max inter-inter compound type based on settings and block size
static MD_COMP_TYPE get_tot_comp_types_bsize(MD_COMP_TYPE tot_comp_types, BlockSize bsize) {
    return (svt_aom_get_wedge_params_bits(bsize) == 0) ? MIN(tot_comp_types, MD_COMP_WEDGE) : tot_comp_types;
}

/*
Get the ME offset for a given block (the offset used to locate the PA MVs from the parent PCS).
*/
uint32_t svt_aom_get_me_block_offset(const uint32_t org_x, const uint32_t org_y, const BlockSize bsize,
                                     const uint8_t enable_me_8x8, const uint8_t enable_me_16x16) {
    const int      bwidth     = SV1_block_size_wide[bsize];
    const int      bheight    = SV1_block_size_high[bsize];
    const uint32_t max_length = MIN(bwidth, bheight);

    uint32_t me_idx = 0;
    switch (max_length) {
    case 4:
    case 8:
        me_idx++;
        if (org_x & 8) { // (org_x % 16) / 8
            me_idx += 1;
        }
        if (org_y & 8) { // (org_y % 16) / 8
            me_idx += 2;
        }
        AOM_FALLTHROUGH_INTENDED;
    case 16:
        me_idx++;
        if (org_x & 16) { // (org_x % 32) / 16
            me_idx += 5;
        }
        if (org_y & 16) { // (org_y % 32) / 16
            me_idx += 10;
        }
        AOM_FALLTHROUGH_INTENDED;
    case 32:
        me_idx++;
        if (org_x & 32) { // (org_x % 64) / 32
            me_idx += 21;
        }
        if (org_y & 32) { // (org_y % 64) / 32
            me_idx += 42;
        }
        break;
    default:
        // me_idx = 0;
        break;
    }

    uint32_t me_block_offset = me_idx_85[me_idx]; // convert idx to me_idx

    if (!enable_me_8x8) {
        if (me_block_offset >= MAX_SB64_PU_COUNT_NO_8X8) {
            me_block_offset = me_idx_85_8x8_to_16x16_conversion[me_block_offset - MAX_SB64_PU_COUNT_NO_8X8];
        }
        assert(me_block_offset < 21);
        if (!enable_me_16x16) {
            if (me_block_offset >= MAX_SB64_PU_COUNT_WO_16X16) {
                assert(me_block_offset < 21);
                me_block_offset = me_idx_16x16_to_parent_32x32_conversion[me_block_offset - MAX_SB64_PU_COUNT_WO_16X16];
            }
        }
    }

    return me_block_offset;
}

//Given one reference frame identified by the pair (list_index,ref_index)
//indicate if ME data is valid
uint8_t svt_aom_is_me_data_present(uint32_t me_block_offset, uint32_t me_cand_offset, const MeSbResults* me_results,
                                   uint8_t list_idx, uint8_t ref_idx) {
    uint8_t            total_me_cnt     = me_results->total_me_candidate_index[me_block_offset];
    const MeCandidate* me_block_results = &me_results->me_candidate_array[me_cand_offset];
    for (uint32_t me_cand_i = 0; me_cand_i < total_me_cnt; ++me_cand_i) {
        const MeCandidate* me_cand = &me_block_results[me_cand_i];
        assert(me_cand->direction <= 2);
        if (me_cand->direction == 0 || me_cand->direction == 2) {
            if (list_idx == me_cand->ref0_list && ref_idx == me_cand->ref_idx_l0) {
                return 1;
            }
        }
        if (me_cand->direction == 1 || me_cand->direction == 2) {
            if (list_idx == me_cand->ref1_list && ref_idx == me_cand->ref_idx_l1) {
                return 1;
            }
        }
    }
    return 0;
}

#if CONFIG_NEW_INTER_MODES
int32_t svt_aom_have_newmv_in_inter_mode(PredictionMode mode) {
    return (mode == SV1_NEWMV || mode == SV1_NEW_NEWMV || mode == SV1_NEAR_NEWMV || mode == SV1_NEW_NEARMV);
}
#else
//static uint32_t  AntiContouringIntraMode[11] = { EB_INTRA_PLANAR, EB_INTRA_DC, EB_INTRA_HORIZONTAL, EB_INTRA_VERTICAL,
//EB_INTRA_MODE_2, EB_INTRA_MODE_6, EB_INTRA_MODE_14, EB_INTRA_MODE_18, EB_INTRA_MODE_22, EB_INTRA_MODE_30, EB_INTRA_MODE_34 };
int32_t svt_aom_have_newmv_in_inter_mode(PredictionMode mode) {
    return (mode == SV1_NEWMV || mode == SV1_NEW_NEWMV || mode == SV1_NEAREST_NEWMV || mode == SV1_NEW_NEARESTMV ||
            mode == SV1_NEAR_NEWMV || mode == SV1_NEW_NEARMV);
}
#endif

static MvReferenceFrame to_ref_frame[2][4] = {{SV1_LAST_FRAME, SV1_LAST2_FRAME, SV1_LAST3_FRAME, SV1_GOLDEN_FRAME},
                                              {SV1_BWDREF_FRAME, SV1_ALTREF2_FRAME, SV1_ALTREF_FRAME, INVALID_REF}};

MvReferenceFrame svt_get_ref_frame_type(uint8_t list, uint8_t ref_idx) {
    return to_ref_frame[list][ref_idx];
};

#if CONFIG_NEW_INTER_MODES
uint8_t svt_aom_get_max_drl_index(uint8_t refmvCnt, PredictionMode mode) {
    uint8_t max_drl = 0;

    if (mode == SV1_NEWMV || mode == SV1_NEW_NEWMV || mode == SV1_NEARMV || mode == SV1_NEAR_NEARMV ||
        mode == SV1_NEAR_NEWMV || mode == SV1_NEW_NEARMV) {
        max_drl = AOMMIN(refmvCnt, DEF_MAX_DRL_REFMVS);
    }

    return max_drl;
}
#else
uint8_t svt_aom_get_max_drl_index(uint8_t refmvCnt, PredictionMode mode) {
    uint8_t max_drl = 0;

    if (mode == SV1_NEWMV || mode == SV1_NEW_NEWMV) {
        if (refmvCnt < 2) {
            max_drl = 1;
        } else if (refmvCnt == 2) {
            max_drl = 2;
        } else {
            max_drl = 3;
        }
    }

    if (mode == SV1_NEARMV || mode == SV1_NEAR_NEARMV || mode == SV1_NEAR_NEWMV || mode == SV1_NEW_NEARMV) {
        if (refmvCnt < 3) {
            max_drl = 1;
        } else if (refmvCnt == 3) {
            max_drl = 2;
        } else {
            max_drl = 3;
        }
    }

    return max_drl;
}
#endif

#if CONFIG_REMOVE_DIST_WTD_COMP
static COMPOUND_TYPE to_av1_compound_lut[] = {COMPOUND_AVERAGE, COMPOUND_DIFFWTD, COMPOUND_WEDGE};
#else
static COMPOUND_TYPE to_av1_compound_lut[] = {COMPOUND_AVERAGE, COMPOUND_DISTWTD, COMPOUND_DIFFWTD, COMPOUND_WEDGE};
#endif

static void determine_compound_mode(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                    MD_COMP_TYPE cur_type) {
    BlockModeInfo* block_mi        = &cand->block_mi;
    block_mi->interinter_comp.type = to_av1_compound_lut[cur_type];
    switch (cur_type) {
    case MD_COMP_AVG:
        block_mi->comp_group_idx = 0;
#if !CONFIG_REMOVE_DIST_WTD_COMP
        block_mi->compound_idx = 1;
#endif
        break;
#if !CONFIG_REMOVE_DIST_WTD_COMP
    case MD_COMP_DIST:
        block_mi->comp_group_idx = 0;
        block_mi->compound_idx   = 0;
        break;
#endif
    case MD_COMP_DIFF0:
        block_mi->comp_group_idx = 1;
#if !CONFIG_REMOVE_DIST_WTD_COMP
        block_mi->compound_idx = 1;
#endif
        block_mi->interinter_comp.mask_type = 55;
        svt_aom_search_compound_diff_wedge(pcs, ctx, cand);
        break;
    case MD_COMP_WEDGE:
        block_mi->comp_group_idx = 1;
#if !CONFIG_REMOVE_DIST_WTD_COMP
        block_mi->compound_idx = 1;
#endif
        svt_aom_search_compound_diff_wedge(pcs, ctx, cand);
        break;
    default:
        SVT_ERROR("not used comp type\n");
        assert(0);
        break;
    }
}

int av2_choose_best_mvref(ModeDecisionContext* ctx, MB_MODE_INFO* mbmi, int idx) {
    //CHKN simple mv cost for now
    int                bestDrlIndex = 0;
    MACROBLOCK* const  x            = ctx->av2x;
    MACROBLOCKD* const xd2          = &x->e_mbd;

    int_mv             mv           = mbmi->mv[idx];
    MV_REFERENCE_FRAME ref[2]       = {mbmi->ref_frame[0], mbmi->ref_frame[1]};
    uint32_t           best_mv_cost = 0xFFFFFFFF;

    int32_t max_drl = get_drl_refmv_count(
        ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, ref, mbmi->mode, idx, has_second_drl(mbmi), 0);

    for (uint8_t drli = 0; drli < max_drl; drli++) {
        int_mv         mvref      = xd2->ref_mv_stack[ref[idx]][drli].this_mv;
        const uint32_t absmvdiffx = ABS(mv.as_mv.col - mvref.as_mv.col);
        const uint32_t absmvdiffy = ABS(mv.as_mv.row - mvref.as_mv.row);
        const uint32_t mv_rate    = absmvdiffx + absmvdiffy;
        if (mv_rate < best_mv_cost) {
            best_mv_cost = mv_rate;
            bestDrlIndex = drli;
        }
    }
    return bestDrlIndex;
}

static void mode_decision_cand_bf_dctor(Ptr p) {
    ModeDecisionCandidateBuffer* obj = (ModeDecisionCandidateBuffer*)p;
    SVT_DELETE(obj->pred);
    SVT_DELETE(obj->rec_coeff);
    SVT_DELETE(obj->quant);
#if TEMP_NO_RECON
    SVT_DELETE(obj->recon);
#endif
}

static void mode_decision_scratch_cand_bf_dctor(Ptr p) {
    ModeDecisionCandidateBuffer* obj = (ModeDecisionCandidateBuffer*)p;
    SVT_DELETE(obj->pred);
    SVT_DELETE(obj->residual);
    SVT_DELETE(obj->rec_coeff);
    SVT_DELETE(obj->recon);
    SVT_DELETE(obj->quant);
}

/***************************************
* Mode Decision Candidate Ctor
***************************************/
SvtErrorType svt_aom_mode_decision_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, SvtBitDepth max_bitdepth,
                                                uint8_t sb_size, uint32_t buffer_desc_mask,
                                                PictureBufferDesc* temp_residual, PictureBufferDesc* temp_recon_ptr,
                                                uint64_t* fast_cost, uint64_t* full_cost, uint64_t* full_cost_ssim) {
    PictureBufferDescInitData picture_buffer_desc_init_data;

    PictureBufferDescInitData thirty_two_width_picture_buffer_desc_init_data;

    buffer_ptr->dctor = mode_decision_cand_bf_dctor;

    // Init Picture Data
    picture_buffer_desc_init_data.max_width          = sb_size;
    picture_buffer_desc_init_data.max_height         = sb_size;
    picture_buffer_desc_init_data.bit_depth          = max_bitdepth;
    picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    picture_buffer_desc_init_data.buffer_enable_mask = buffer_desc_mask;
    picture_buffer_desc_init_data.border             = 0;
    picture_buffer_desc_init_data.split_mode         = false;
    picture_buffer_desc_init_data.is_16bit_pipeline  = max_bitdepth > SVT_EIGHT_BIT;

    thirty_two_width_picture_buffer_desc_init_data.max_width          = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.max_height         = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.bit_depth          = SVT_THIRTYTWO_BIT;
    thirty_two_width_picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    thirty_two_width_picture_buffer_desc_init_data.buffer_enable_mask = buffer_desc_mask;
    thirty_two_width_picture_buffer_desc_init_data.border             = 0;
    thirty_two_width_picture_buffer_desc_init_data.split_mode         = false;
    thirty_two_width_picture_buffer_desc_init_data.is_16bit_pipeline  = true;

    // Candidate Ptr
    buffer_ptr->cand = NULL;

    buffer_ptr->pred_stride16 = MAX_SB_SIZE;
    // Video Buffers
    SVT_NEW(buffer_ptr->pred, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
    // Reuse the residual_ptr memory in MD context
    buffer_ptr->residual = temp_residual;
    SVT_NEW(buffer_ptr->rec_coeff, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
    SVT_NEW(buffer_ptr->quant, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
#if TEMP_NO_RECON
    UNUSED(temp_recon_ptr);
    SVT_NEW(buffer_ptr->recon, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
#else
    // Reuse the recon_ptr memory in MD context
    buffer_ptr->recon = temp_recon_ptr;
#endif

    // Costs
    buffer_ptr->fast_cost      = fast_cost;
    buffer_ptr->full_cost      = full_cost;
    buffer_ptr->full_cost_ssim = full_cost_ssim;
    return SVT_ErrorNone;
}

SvtErrorType svt_aom_mode_decision_scratch_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, uint8_t sb_size,
                                                        SvtBitDepth max_bitdepth) {
    PictureBufferDescInitData picture_buffer_desc_init_data;
    PictureBufferDescInitData double_width_picture_buffer_desc_init_data;
    PictureBufferDescInitData thirty_two_width_picture_buffer_desc_init_data;

    buffer_ptr->dctor = mode_decision_scratch_cand_bf_dctor;

    // Init Picture Data
    picture_buffer_desc_init_data.max_width                           = sb_size;
    picture_buffer_desc_init_data.max_height                          = sb_size;
    picture_buffer_desc_init_data.bit_depth                           = max_bitdepth;
    picture_buffer_desc_init_data.color_format                        = SVT_YUV420;
    picture_buffer_desc_init_data.buffer_enable_mask                  = PICTURE_BUFFER_DESC_FULL_MASK;
    picture_buffer_desc_init_data.border                              = 0;
    picture_buffer_desc_init_data.split_mode                          = false;
    picture_buffer_desc_init_data.is_16bit_pipeline                   = max_bitdepth > SVT_EIGHT_BIT;
    double_width_picture_buffer_desc_init_data.max_width              = sb_size;
    double_width_picture_buffer_desc_init_data.max_height             = sb_size;
    double_width_picture_buffer_desc_init_data.bit_depth              = SVT_SIXTEEN_BIT;
    double_width_picture_buffer_desc_init_data.color_format           = SVT_YUV420;
    double_width_picture_buffer_desc_init_data.buffer_enable_mask     = PICTURE_BUFFER_DESC_FULL_MASK;
    double_width_picture_buffer_desc_init_data.border                 = 0;
    double_width_picture_buffer_desc_init_data.split_mode             = false;
    double_width_picture_buffer_desc_init_data.is_16bit_pipeline      = true;
    thirty_two_width_picture_buffer_desc_init_data.max_width          = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.max_height         = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.bit_depth          = SVT_THIRTYTWO_BIT;
    thirty_two_width_picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    thirty_two_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    thirty_two_width_picture_buffer_desc_init_data.border             = 0;
    thirty_two_width_picture_buffer_desc_init_data.split_mode         = false;
    thirty_two_width_picture_buffer_desc_init_data.is_16bit_pipeline  = true;

    // Candidate Ptr
    buffer_ptr->cand = NULL;

    // Video Buffers
    SVT_NEW(buffer_ptr->pred, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
    SVT_NEW(buffer_ptr->residual, svt_picture_buffer_desc_ctor, (Ptr)&double_width_picture_buffer_desc_init_data);
    SVT_NEW(buffer_ptr->rec_coeff, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);
    SVT_NEW(buffer_ptr->quant, svt_picture_buffer_desc_ctor, (Ptr)&thirty_two_width_picture_buffer_desc_init_data);

    SVT_NEW(buffer_ptr->recon, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data);
    return SVT_ErrorNone;
}

/***************************************
* return true if the MV candidate is already injected
***************************************/
static bool mv_is_already_injected(ModeDecisionContext* ctx, Mv mv0, Mv mv1, uint8_t ref_type) {
    MvReferenceFrame rf[2];
    av1_set_ref_frame(rf, ref_type);

    // Unipred Candidate
    if (rf[1] <= SV1_INTRA_FRAME) {
        // First check the validity of the candidate MV, and exit if invalid MV
        if (ctx->corrupted_mv_check && !check_mv_validity(mv0.x, mv0.y, 0)) {
            return true;
        }

        for (int cand_idx = 0; cand_idx < ctx->injected_mv_count; cand_idx++) {
            if (ctx->injected_ref_types[cand_idx] == ref_type && ctx->injected_mvs[cand_idx][0].as_int == mv0.as_int) {
                return true;
            }
        }
    } else { // Bipred Candidate
        // First check the validity of the candidate MV, and exit if invalid MV
        if (ctx->corrupted_mv_check && (!check_mv_validity(mv0.x, mv0.y, 0) || !check_mv_validity(mv1.x, mv1.y, 0))) {
            return true;
        }

        RedundantCandCtrls* redund_ctrls = &ctx->cand_reduction_ctrls.redundant_cand_ctrls;
        if (redund_ctrls->score_th) {
            uint8_t is_high_mag = (ABS(mv0.x) > redund_ctrls->mag_th) && (ABS(mv0.y) > redund_ctrls->mag_th) &&
                (ABS(mv1.x) > redund_ctrls->mag_th) && (ABS(mv1.y) > redund_ctrls->mag_th);
            for (int cand_idx = 0; cand_idx < ctx->injected_mv_count; cand_idx++) {
                if (ctx->injected_ref_types[cand_idx] == ref_type) {
                    int score = ABS(ctx->injected_mvs[cand_idx][0].x - mv0.x) +
                        ABS(ctx->injected_mvs[cand_idx][0].y - mv0.y) + ABS(ctx->injected_mvs[cand_idx][1].x - mv1.x) +
                        ABS(ctx->injected_mvs[cand_idx][1].y - mv1.y);

                    if (score == 0 || (score < redund_ctrls->score_th && is_high_mag)) {
                        return true;
                    }
                }
            }
        } else {
            for (int cand_idx = 0; cand_idx < ctx->injected_mv_count; cand_idx++) {
                if (ctx->injected_ref_types[cand_idx] == ref_type &&
                    ctx->injected_mvs[cand_idx][0].as_int == mv0.as_int &&
                    ctx->injected_mvs[cand_idx][1].as_int == mv1.as_int) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool svt_aom_is_valid_unipred_ref(ModeDecisionContext* ctx, uint8_t inter_cand_group, uint8_t list_idx,
                                  uint8_t ref_idx) {
    if (!ctx->ref_pruning_ctrls.enabled) {
        return true;
    }
    if (!ctx->ref_filtering_res[inter_cand_group][list_idx][ref_idx].do_ref &&
        (ref_idx || !ctx->ref_pruning_ctrls.closest_refs[inter_cand_group])) {
        return false;
    } else {
        return true;
    }
}

// Determine if the MV-to-MVP difference satisfies the mv_diff restriction
static bool is_valid_mv_diff(Mv best_pred_mv[2], Mv mv0, Mv mv1, uint8_t is_compound) {
    const uint8_t mv_diff_max_bit = MV_IN_USE_BITS;

    if (abs(mv0.x - best_pred_mv[0].x) > (1 << mv_diff_max_bit) ||
        abs(mv0.y - best_pred_mv[0].y) > (1 << mv_diff_max_bit)) {
        return false;
    }

    if (is_compound) {
        if (abs(mv1.x - best_pred_mv[1].x) > (1 << mv_diff_max_bit) ||
            abs(mv1.y - best_pred_mv[1].y) > (1 << mv_diff_max_bit)) {
            return false;
        }
    }
    return true;
}

static bool is_valid_bipred_ref(ModeDecisionContext* ctx, uint8_t inter_cand_group, uint8_t list_idx_0,
                                uint8_t ref_idx_0, uint8_t list_idx_1, uint8_t ref_idx_1) {
    if (!ctx->ref_pruning_ctrls.enabled) {
        return true;
    }
    // Both ref should be 1 for bipred refs to be valid: if 1 is not best_refs then there is a chance to exit the injection
    if (!ctx->ref_filtering_res[inter_cand_group][list_idx_0][ref_idx_0].do_ref ||
        !ctx->ref_filtering_res[inter_cand_group][list_idx_1][ref_idx_1].do_ref) {
        // Check whether we should check the closest, if no then there no need to move forward and return false
        if (!ctx->ref_pruning_ctrls.closest_refs[inter_cand_group]) {
            return false;
        }

        // Else check if ref are LAST and BWD, if not then return false
        if (ref_idx_0 || ref_idx_1) {
            return false;
        }
    }
    return true;
}

#define BIPRED_3x3_REFINMENT_POSITIONS 8

static int8_t allow_refinement_flag[BIPRED_3x3_REFINMENT_POSITIONS] = {1, 0, 1, 0, 1, 0, 1, 0};
static int8_t bipred_3x3_x_pos[BIPRED_3x3_REFINMENT_POSITIONS]      = {-1, -1, 0, 1, 1, 1, 0, -1};
static int8_t bipred_3x3_y_pos[BIPRED_3x3_REFINMENT_POSITIONS]      = {0, 1, 1, 1, 0, -1, -1, -1};

// Determines if inter MVP compound modes should be skipped based on info from neighbouring blocks/ref frame types.
static bool skip_compound_on_ref_types(ModeDecisionContext* ctx, MvReferenceFrame rf[2]) {
    if (!ctx->inter_comp_ctrls.skip_on_ref_info) {
        return false;
    }

    MacroBlockD* xd = ctx->blk_ptr->av1xd;

    // If both references are from the same list, skip compound
    const uint8_t list_idx_0 = get_list_idx(rf[0]);
    const uint8_t list_idx_1 = get_list_idx(rf[1]);
    if (list_idx_0 == list_idx_1) {
        return true;
    }

    // Skip compound unless neighbours selected the ref frames
    bool skip_comp = true;
    if (!xd->left_available && !xd->up_available) {
        return false;
    }

    if (xd->left_available) {
        const BlockModeInfo* const left_mi = &xd->left_mbmi->block_mi;
        if ((SV1_is_inter_singleref_mode(left_mi->mode) &&
             (left_mi->ref_frame[0] == rf[0] || left_mi->ref_frame[0] == rf[1])) ||
            (SV1_is_inter_compound_mode(left_mi->mode) &&
             (left_mi->ref_frame[0] == rf[0] && left_mi->ref_frame[1] == rf[1]))) {
            return false;
        }
    }
    if (xd->up_available) {
        const BlockModeInfo* const above_mi = &xd->above_mbmi->block_mi;
        if ((SV1_is_inter_singleref_mode(above_mi->mode) &&
             (above_mi->ref_frame[0] == rf[0] || above_mi->ref_frame[0] == rf[1])) ||
            (SV1_is_inter_compound_mode(above_mi->mode) &&
             (above_mi->ref_frame[0] == rf[0] && above_mi->ref_frame[1] == rf[1]))) {
            return false;
        }
    }

    return skip_comp;
}

// Inject inter-inter compound types (DIST, DIFF, WEDGE) for a bipred AVG candidate
//
// total_cand_count is the index to ctx->fast_cand_array for the next candidate injected (which is the
// same as the number of candidates injected so far).  It is assumed the AVG candidate to base
// the other candidtes on is the previously injected candidate (at index total_cand_count - 1).
static void inj_comp_modes(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* total_cand_count) {
    // index of MD_COMP_AVG candidate (to be used to copy cand info for other modes)
    // assumes the avg cand is the previously injected candidate
    const uint32_t         avg_cand_idx = *total_cand_count - 1;
    ModeDecisionCandidate* avg_cand     = &ctx->fast_cand_array[avg_cand_idx];

    // Get allowable compound types based on settings and block size
    MD_COMP_TYPE tot_comp_types = get_tot_comp_types_bsize(ctx->inter_comp_ctrls.tot_comp_types, ctx->blk_geom->bsize);
#if CONFIG_REMOVE_DIST_WTD_COMP
    if (tot_comp_types == (MD_COMP_AVG + 1)) {
        return;
    }
#else
    if (tot_comp_types == MD_COMP_DIST) {
        return;
    }
#endif

    // Distortion-based ref pruning for compound types
    const uint8_t ref_idx_0  = get_ref_frame_idx(avg_cand->block_mi.ref_frame[0]);
    const uint8_t ref_idx_1  = get_ref_frame_idx(avg_cand->block_mi.ref_frame[1]);
    const uint8_t list_idx_0 = get_list_idx(avg_cand->block_mi.ref_frame[0]);
    const uint8_t list_idx_1 = get_list_idx(avg_cand->block_mi.ref_frame[1]);
    if (!is_valid_bipred_ref(ctx, INTER_COMP_GROUP, list_idx_0, ref_idx_0, list_idx_1, ref_idx_1)) {
        return;
    }

    // Skip compound on neighbour info
    if (skip_compound_on_ref_types(ctx, avg_cand->block_mi.ref_frame)) {
        return;
    }

    // Skip compound on MV length
    if (ctx->inter_comp_ctrls.max_mv_length) {
        const uint16_t max_mv_length = ctx->inter_comp_ctrls.max_mv_length;
        if (abs(avg_cand->block_mi.mv[0].x) > max_mv_length || abs(avg_cand->block_mi.mv[0].y) > max_mv_length ||
            abs(avg_cand->block_mi.mv[1].x) > max_mv_length || abs(avg_cand->block_mi.mv[1].y) > max_mv_length) {
            return;
        }
    }
    // If compound modes are to be tested for this block, generate the buffers that will be used in the DIFF/WEDGE search.
    // Even if DIFF/WEDGE are not used, still call the function because it is needed for pred0_to_pred1_mult to work.
#if CONFIG_REMOVE_DIST_WTD_COMP
    if (tot_comp_types > MD_COMP_AVG) {
#else
    if (tot_comp_types > MD_COMP_DIST) {
#endif
        if (svt_aom_calc_pred_masked_compound(pcs, ctx, avg_cand)) {
            return;
        }
    }

    // The candidate count to be used to track number of inj cands, and the index of fast_cand_array for new candidates
    uint32_t cand_count = *total_cand_count;
#if CONFIG_REMOVE_DIST_WTD_COMP
    for (MD_COMP_TYPE cur_type = MD_COMP_DIFF0; cur_type < tot_comp_types; cur_type++) {
#else
    for (MD_COMP_TYPE cur_type = MD_COMP_DIST; cur_type < tot_comp_types; cur_type++) {
        if (ctx->inter_comp_ctrls.no_sym_dist && cur_type == MD_COMP_DIST && ref_idx_0 == 0 && ref_idx_1 == 0) {
            continue;
        }
#endif
        ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_count];
        svt_memcpy(cand, &ctx->fast_cand_array[avg_cand_idx], sizeof(ModeDecisionCandidate));
        cand->skip_mode_allowed = false;
        determine_compound_mode(pcs, ctx, cand, cur_type);
        INC_MD_CAND_CNT(cand_count, pcs->ppcs->max_can_count);
    }
    *total_cand_count = cand_count;
}

static void av2_inject_cwp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                      const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;

    if (!ctx->cwp_ctrls.enabled || !cm->features.enable_cwp || !is_cwp_allowed(&base_cand->mbmi)) {
        return;
    }

    if (ctx->cwp_ctrls.first_drl_only && (base_cand->mbmi.ref_mv_idx[0] > 0 || base_cand->mbmi.ref_mv_idx[1] > 0)) {
        return;
    }

    MACROBLOCK* const  x        = ctx->av2x;
    MACROBLOCKD* const xd       = &x->e_mbd;
    PictureBufferDesc* ref_pic0 = svt_aom_get_ref_pic16b_buffer(pcs, base_cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic1 = svt_aom_get_ref_pic16b_buffer(pcs, base_cand->block_mi.ref_frame[1]);
    if (!ref_pic0 || !ref_pic1) {
        return;
    }

    const MB_MODE_INFO        saved_mi   = *xd->mi[0];
    struct macroblockd_plane* pd         = &xd->plane[0];
    const struct buf_2d       saved_pre0 = pd->pre[0];
    const struct buf_2d       saved_pre1 = pd->pre[1];

    *xd->mi[0] = base_cand->mbmi;

    pd->pre[0].buf0        = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].buf         = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].stride      = (int)ref_pic0->y_stride;
    pd->pre[0].width       = (int)ref_pic0->width;
    pd->pre[0].height      = (int)ref_pic0->height;
    pd->pre[0].crop_width  = (int)ref_pic0->width;
    pd->pre[0].crop_height = (int)ref_pic0->height;
    pd->pre[1].buf0        = (uint16_t*)ref_pic1->y_buffer;
    pd->pre[1].buf         = (uint16_t*)ref_pic1->y_buffer;
    pd->pre[1].stride      = (int)ref_pic1->y_stride;
    pd->pre[1].width       = (int)ref_pic1->width;
    pd->pre[1].height      = (int)ref_pic1->height;
    pd->pre[1].crop_width  = (int)ref_pic1->width;
    pd->pre[1].crop_height = (int)ref_pic1->height;

    const BLOCK_SIZE bsize                        = av1_to_av2_bsize[ctx->blk_geom->bsize];
    int              cwp_search_mask[MAX_CWP_NUM] = {0};
    set_cwp_search_mask(cm,
                        x,
                        bsize,
                        x->comp_rd_buffer.pred0,
                        x->comp_rd_buffer.pred1,
                        x->comp_rd_buffer.residual1,
                        x->comp_rd_buffer.diff10,
                        block_size_wide[bsize],
                        cwp_search_mask);

    *xd->mi[0] = saved_mi;
    pd->pre[0] = saved_pre0;
    pd->pre[1] = saved_pre1;

    const int same_side = is_ref_frame_same_side(cm, &base_cand->mbmi);
    for (int cwp_search_idx = 1; cwp_search_idx < MAX_CWP_NUM; cwp_search_idx++) {
        const int8_t cwp_idx = cwp_weighting_factor[same_side][cwp_search_idx];
        if (cwp_idx == -1) {
            break;
        }
        if (cwp_search_mask[cwp_search_idx] == 0) {
            continue;
        }
        if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
            break;
        }
        ModeDecisionCandidate* cand     = &cand_array[cand_idx];
        *cand                           = *base_cand;
        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
        cand->mbmi.comp_group_idx       = 0;
        cand->mbmi.motion_mode          = SIMPLE_TRANSLATION;
        cand->mbmi.cwp_idx              = cwp_idx;
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }

    *cand_total_cnt = cand_idx;
}

static void av2_inject_near_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                       const bool allow_bipred) {
    BlkStruct*             blk_ptr    = ctx->blk_ptr;
    uint32_t               cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    MacroBlockD*           xd         = blk_ptr->av1xd;

    MACROBLOCK* const  x   = ctx->av2x;
    MACROBLOCKD* const xd2 = &x->e_mbd;

    Mv nearmv[2], ref_mv[2];

    //all of ref pairs: (1)single-ref List0  (2)single-ref List1  (3)compound Bi-Dir List0-List1  (4)compound Uni-Dir List0-List0  (5)compound Uni-Dir List1-List1
    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);

        //single ref/list
        if (rf[1] == SV1_NONE_FRAME) {
            MvReferenceFrame frame_type = rf[0];
            uint8_t          list_idx   = get_list_idx(rf[0]);
            uint8_t          ref_idx    = get_ref_frame_idx(rf[0]);
            // Always consider the 2 closet ref frames (i.e. ref_idx=0) @ MVP cand generation
            if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEAR_GROUP), list_idx, ref_idx)) {
                continue;
            }

            //NEAR
            const uint8_t max_drl_index     = svt_aom_get_max_drl_index(xd->ref_mv_count[frame_type], SV1_NEARMV);
            uint8_t       cap_max_drl_index = 0;
            if (ctx->cand_reduction_ctrls.near_count_ctrls.enabled) {
                cap_max_drl_index = MIN(ctx->cand_reduction_ctrls.near_count_ctrls.near_count, max_drl_index);
            }

            uint8_t            to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);
            MV_REFERENCE_FRAME av2_rf[2]           = {to_inject_ref_type2, NONE_FRAME};

            cap_max_drl_index = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, av2_rf, NEARMV, 0, 0, 0);

            for (uint8_t drli = 0; drli < cap_max_drl_index; drli++) {
#if CONFIG_NEW_INTER_MODES
                svt_aom_get_av1_mv_pred_drl(ctx, blk_ptr, frame_type, 0, SV1_NEARMV, drli, nearmv, ref_mv);
#else
                svt_aom_get_av1_mv_pred_drl(ctx, blk_ptr, frame_type, 0, SV1_NEARMV, drli, nearestmv, nearmv, ref_mv);
#endif

                Mv to_inj_mv;
                to_inj_mv.x = xd2->ref_mv_stack[to_inject_ref_type2][drli].this_mv.as_mv.col;
                to_inj_mv.y = xd2->ref_mv_stack[to_inject_ref_type2][drli].this_mv.as_mv.row;

                if ((ctx->injected_mv_count == 0 ||
                     mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, frame_type) == false)) {
                    assert(list_idx == 0 || list_idx == 1);
                    ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                    cand->block_mi.mode               = SV1_NEARMV;
                    cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                    cand->block_mi.use_intrabc        = 0;
                    cand->skip_mode_allowed           = false;
                    cand->block_mi.ref_frame[0]       = rf[0];
                    cand->block_mi.ref_frame[1]       = rf[1];
                    cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                    cand->block_mi.is_interintra_used = 0;
                    cand->block_mi.num_proj_ref       = ctx->wm_sample_info[frame_type].num;

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.mode            = NEARMV;
                    cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                    cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                    cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
                    cand->mbmi.ref_frame[1]    = NONE_FRAME;

                    cand->mbmi.ref_mv_idx[0] = drli;

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        } else if (allow_bipred) {
            const uint8_t ref_idx_0 = get_ref_frame_idx(rf[0]);
            const uint8_t ref_idx_1 = get_ref_frame_idx(rf[1]);

            const uint8_t list_idx_0 = get_list_idx(rf[0]);
            const uint8_t list_idx_1 = get_list_idx(rf[1]);

            //avoid non allowed ref combinations
            if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
                continue;
            }

            MV_REFERENCE_FRAME     to_inject_ref0 = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
            MV_REFERENCE_FRAME     to_inject_ref1 = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);
            const MvReferenceFrame refs[2]        = {to_inject_ref0, to_inject_ref1};

            ctx->cmp_store.pred0_cnt = 0;
            ctx->cmp_store.pred1_cnt = 0;

            // Always consider the 2 closet ref frames (i.e. ref_idx=0) @ MVP cand generation
            if (!is_valid_bipred_ref(ctx, NRST_NEAR_GROUP, list_idx_0, ref_idx_0, list_idx_1, ref_idx_1)) {
                continue;
            }

            //NEAR_NEAR
            //const uint8_t max_drl_index     = svt_aom_get_max_drl_index(xd->ref_mv_count[ref_pair], SV1_NEAR_NEARMV);
            const uint8_t max_drl_index0 = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, refs, NEAR_NEARMV, 0, 1, 0);
            uint8_t cap_max_drl_index0 = 0;
            if (ctx->cand_reduction_ctrls.near_count_ctrls.enabled) {
                cap_max_drl_index0 = MIN(ctx->cand_reduction_ctrls.near_count_ctrls.near_near_count, max_drl_index0);
            }

            const uint8_t max_drl_index1 = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, refs, NEAR_NEARMV, 1, 1, 0);
            uint8_t cap_max_drl_index1 = 0;
            if (ctx->cand_reduction_ctrls.near_count_ctrls.enabled) {
                cap_max_drl_index1 = MIN(ctx->cand_reduction_ctrls.near_count_ctrls.near_near_count, max_drl_index1);
            }

            for (uint8_t drli0 = 0; drli0 < cap_max_drl_index0; drli0++) {
                for (uint8_t drli1 = 0; drli1 < cap_max_drl_index1; drli1++) {
#if CONFIG_NEW_INTER_MODES
                    svt_aom_get_av1_mv_pred_drl(ctx, blk_ptr, ref_pair, 1, SV1_NEAR_NEARMV, drli0, nearmv, ref_mv);
#else
                    svt_aom_get_av1_mv_pred_drl(
                        ctx, blk_ptr, ref_pair, 1, SV1_NEAR_NEARMV, drli0, nearestmv, nearmv0, ref_mv);
#endif

                    MV nearmv0 = xd2->ref_mv_stack[to_inject_ref0][drli0].this_mv.as_mv;
                    MV nearmv1 = xd2->ref_mv_stack[to_inject_ref1][drli1].this_mv.as_mv;

                    Mv to_inj_mv0, to_inj_mv1;
                    //to_inj_mv0.as_int = nearmv[0].as_int;
                    //to_inj_mv1.as_int = nearmv[1].as_int;

                    to_inj_mv0.x = nearmv0.col;
                    to_inj_mv0.y = nearmv0.row;
                    to_inj_mv1.x = nearmv1.col;
                    to_inj_mv1.y = nearmv1.row;

                    if ((ctx->injected_mv_count == 0 ||
                         mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_pair) == false)) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                        cand->block_mi.mode               = SV1_NEAR_NEARMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        if (ctx->inter_comp_ctrls.do_near_near) {
                            // Don't reset ctx->cmp_store.pred0_cnt for MVP
                            inj_comp_modes(pcs, ctx, &cand_idx);
                        }

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode          = NEAR_NEARMV;
                        cand->mbmi.mv[0].as_mv   = nearmv0;
                        cand->mbmi.mv[1].as_mv   = nearmv1;
                        cand->mbmi.ref_frame[0]  = to_inject_ref0;
                        cand->mbmi.ref_frame[1]  = to_inject_ref1;
                        cand->mbmi.ref_mv_idx[0] = drli0;
                        cand->mbmi.ref_mv_idx[1] = drli1;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

                        av2_inject_cwp_candidates(pcs, ctx, cand, &cand_idx);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = ref_pair;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        }
    }
    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

static void av2_inject_skip_mode_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                            uint32_t* cand_total_cnt) {
    uint32_t               cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    MB_MODE_INFO*          mbmi       = xd->mi[0];

    const AV2_COMMON* const   cm             = pcs->ppcs->av2_cm;
    const SkipModeInfo* const skip_mode_info = &cm->current_frame.skip_mode_info;
    if (skip_mode_info->ref_frame_idx_0 == INVALID_IDX || skip_mode_info->ref_frame_idx_1 == INVALID_IDX) {
        return;
    }
    MV_REFERENCE_FRAME ref_frames[2] = {skip_mode_info->ref_frame_idx_0, skip_mode_info->ref_frame_idx_1};
    set_skip_mode_ref_frame(cm, xd, ref_frames);
    const uint8_t ref_frame_type = av2_ref_frame_type(ref_frames);
    mbmi->mode                   = NEAR_NEARMV;
    mbmi->skip_mode              = 1;
    av2_find_mv_refs(pcs->ppcs->av2_cm,
                     xd,
                     mbmi,
                     ref_frame_type,
                     NULL, //xd->ref_mv_count,
                     NULL, //xd->ref_mv_stack,
                     NULL, //xd->weight,
                     NULL,
                     NULL,
                     NULL,
                     0,
                     NULL);

    int ref_set = get_drl_refmv_count(cm->features.max_drl_bits, x, ref_frames, NEAR_NEARMV, 0, 0, 0);

    for (int ref_mv_idx = 0; ref_mv_idx < ref_set; ref_mv_idx++) {
        MV nearmv0 = xd->skip_mvp_candidate_list.ref_mv_stack[ref_mv_idx].this_mv.as_mv;
        MV nearmv1 = xd->skip_mvp_candidate_list.ref_mv_stack[ref_mv_idx].comp_mv.as_mv;
        //TODO: clamp_and_check_mv(cur_mv, this_mv, cm, x);
        Mv to_inj_mv0, to_inj_mv1;
        to_inj_mv0.x              = nearmv0.col;
        to_inj_mv0.y              = nearmv0.row;
        to_inj_mv1.x              = nearmv1.col;
        to_inj_mv1.y              = nearmv1.row;
        MvReferenceFrame ref_pair = av1_ref_frame_type(ref_frames); //TODO: use av2

        if ((ctx->injected_mv_count == 0 || mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_pair) == false)) {
            ModeDecisionCandidate* cand       = &cand_array[cand_idx];
            cand->block_mi.mode               = SV1_NEAR_NEARMV;
            cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
            cand->block_mi.is_interintra_used = 0;
            cand->block_mi.use_intrabc        = 0;
            cand->skip_mode_allowed           = false;
            cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
            cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
            cand->block_mi.ref_frame[0]       = ref_frames[0] + SV1_LAST_FRAME;
            cand->block_mi.ref_frame[1]       = ref_frames[1] + SV1_LAST_FRAME;
            determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.skip_mode     = 1;
            cand->mbmi.mode          = NEAR_NEARMV;
            cand->mbmi.interp_fltr   = MULTITAP_SHARP;
            cand->mbmi.mv[0].as_mv   = nearmv0;
            cand->mbmi.mv[1].as_mv   = nearmv1;
            cand->mbmi.ref_frame[0]  = ref_frames[0];
            cand->mbmi.ref_frame[1]  = ref_frames[1];
            cand->mbmi.ref_mv_idx[0] = ref_mv_idx;
            cand->mbmi.ref_mv_idx[1] = 0;

            // Infer the index of compound weighted prediction from DRL list
            cand->mbmi.cwp_idx = xd->skip_mvp_candidate_list.ref_mv_stack[cand->mbmi.ref_mv_idx[0]].cwp_idx;

            cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
            ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
            ctx->injected_ref_types[ctx->injected_mv_count]     = ref_pair;
            ++ctx->injected_mv_count;
        }
    }

    //restore default fields
    mbmi->skip_mode = 0;

    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

static void av2_inject_new_near_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_tot_cnt) {
    uint32_t               cand_idx   = *cand_tot_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
#if CONFIG_NEW_INTER_MODES
    Mv nearmv[2], ref_mv[2];
#else
    Mv nearestmv[2], nearmv[2], ref_mv[2];
#endif

    MACROBLOCK* const  x   = ctx->av2x;
    MACROBLOCKD* const xd2 = &x->e_mbd;

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) { //TODO use av2 equivalent
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);
        if (rf[1] != SV1_NONE_FRAME) {
            const uint8_t ref_idx_0  = get_ref_frame_idx(rf[0]);
            const uint8_t ref_idx_1  = get_ref_frame_idx(rf[1]);
            const uint8_t list_idx_0 = get_list_idx(rf[0]);
            const uint8_t list_idx_1 = get_list_idx(rf[1]);
            if (list_idx_0 != INVALID_REF) {
                if (!svt_aom_is_valid_unipred_ref(
                        ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEW_NEAR_GROUP), list_idx_0, ref_idx_0)) {
                    continue;
                }
            }
            if (list_idx_1 != INVALID_REF) {
                if (!svt_aom_is_valid_unipred_ref(
                        ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEW_NEAR_GROUP), list_idx_1, ref_idx_1)) {
                    continue;
                }
            }

            //avoid non allowed ref combinations
            if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
                continue;
            }

            MV_REFERENCE_FRAME     to_inject_ref0 = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
            MV_REFERENCE_FRAME     to_inject_ref1 = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);
            const MvReferenceFrame refs[2]        = {to_inject_ref0, to_inject_ref1};

            //NEW_NEARMV
            if (1) {
                //const uint8_t max_drl_index = svt_aom_get_max_drl_index(xd->ref_mv_count[ref_pair], SV1_NEW_NEARMV);

                const uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                    ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, refs, NEW_NEARMV, 0, 0, 0);
                const int8_t ref_frame_type = av2_ref_frame_type(refs);

                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
#if CONFIG_NEW_INTER_MODES
                    svt_aom_get_av1_mv_pred_drl(ctx, ctx->blk_ptr, ref_pair, 1, SV1_NEW_NEARMV, drli, nearmv, ref_mv);
#else
                    svt_aom_get_av1_mv_pred_drl(
                        ctx, ctx->blk_ptr, ref_pair, 1, SV1_NEW_NEARMV, drli, nearestmv, nearmv, ref_mv);
#endif

                    //NEW_NEARMV
                    const MeSbResults* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
                    Mv                 to_inj_mv0 = ctx->sb_me_mv[list_idx_0][ref_idx_0];
                    Mv                 to_inj_mv1; //= {.as_int = nearmv[1].as_int};

                    MV refmv      = xd2->ref_mv_stack[ref_frame_type][drli].this_mv.as_mv;
                    MV av2_nearmv = xd2->ref_mv_stack[ref_frame_type][drli].comp_mv.as_mv;

                    to_inj_mv1.x = av2_nearmv.col;
                    to_inj_mv1.y = av2_nearmv.row;

                    uint8_t inj_mv = (ctx->injected_mv_count == 0 ||
                                      mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_pair) == false);
                    inj_mv         = inj_mv &&
                        svt_aom_is_me_data_present(ctx->me_block_offset, ctx->me_cand_offset, me_results, 0, ref_idx_0);
                    if (inj_mv) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                        cand->block_mi.mode               = SV1_NEW_NEARMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[0].as_int           = ref_mv[0].as_int;
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        if (ctx->inter_comp_ctrls.do_nearest_near_new) {
                            ctx->cmp_store.pred0_cnt = 0;
                            ctx->cmp_store.pred1_cnt = 0;
                            inj_comp_modes(pcs, ctx, &cand_idx);
                        }

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode            = NEW_NEARMV;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv0.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv0.y;
                        cand->mbmi.mv[1].as_mv     = av2_nearmv;
                        cand->mbmi.ref_frame[0]    = to_inject_ref0;
                        cand->mbmi.ref_frame[1]    = to_inject_ref1;
                        cand->mbmi.ref_mv_idx[0]   = drli;
                        cand->av2_pred_mv[0].as_mv = refmv;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = ref_pair;
                        ++ctx->injected_mv_count;
                    }
                }
            }

            {
                //uint8_t max_drl_index = svt_aom_get_max_drl_index(xd->ref_mv_count[ref_pair], SV1_NEAR_NEWMV);
                uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                    ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, refs, NEAR_NEWMV, 0, 1, 0);

                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
#if CONFIG_NEW_INTER_MODES
                    svt_aom_get_av1_mv_pred_drl(ctx, ctx->blk_ptr, ref_pair, 1, SV1_NEAR_NEWMV, drli, nearmv, ref_mv);
#else
                    svt_aom_get_av1_mv_pred_drl(
                        ctx, ctx->blk_ptr, ref_pair, 1, SV1_NEAR_NEWMV, drli, nearestmv, nearmv, ref_mv);
#endif

                    MV av2_nearmv = xd2->ref_mv_stack[to_inject_ref0][drli].this_mv.as_mv;

                    //NEAR_NEWMV
                    const MeSbResults* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
                    Mv                 to_inj_mv0;
                    to_inj_mv0.x       = av2_nearmv.col;
                    to_inj_mv0.y       = av2_nearmv.row;
                    Mv      to_inj_mv1 = ctx->sb_me_mv[list_idx_1][ref_idx_1];
                    uint8_t inj_mv     = (ctx->injected_mv_count == 0 ||
                                          mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_pair) == false);
                    inj_mv             = inj_mv &&
                        svt_aom_is_me_data_present(
                                 ctx->me_block_offset, ctx->me_cand_offset, me_results, list_idx_1, ref_idx_1);

                    if (inj_mv) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                        cand->block_mi.mode               = SV1_NEAR_NEWMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[1].as_int           = ref_mv[1].as_int;
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        if (ctx->inter_comp_ctrls.do_nearest_near_new) {
                            ctx->cmp_store.pred0_cnt = 0;
                            ctx->cmp_store.pred1_cnt = 0;
                            inj_comp_modes(pcs, ctx, &cand_idx);
                        }

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode        = NEAR_NEWMV;
                        cand->mbmi.mv[0].as_mv = av2_nearmv;

                        cand->mbmi.mv[1].as_mv.col = to_inj_mv1.x;
                        cand->mbmi.mv[1].as_mv.row = to_inj_mv1.y;

                        cand->mbmi.ref_frame[0]  = to_inject_ref0;
                        cand->mbmi.ref_frame[1]  = to_inject_ref1;
                        cand->mbmi.ref_mv_idx[0] = drli; //which NEAR - first drl
                        int mvp_idx = av2_choose_best_mvref(ctx, &cand->mbmi, 1); //which mvp for NEW - second drl
                        cand->mbmi.ref_mv_idx[1]   = mvp_idx;
                        cand->av2_pred_mv[1].as_mv = xd2->ref_mv_stack[to_inject_ref1][mvp_idx].this_mv.as_mv;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = ref_pair;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        }
    }
    //update tot Candidate count
    *cand_tot_cnt = cand_idx;
}

static INLINE void SV1_setup_pred_plane(Buf2D* dst, BlockSize bsize, uint8_t* src, int width, int height, int stride,
                                        int mi_row, int mi_col, int subsampling_x, int subsampling_y) {
    // Offset the buffer pointer
    if (subsampling_y && (mi_row & 0x01) && (SV1_mi_size_high[bsize] == 1)) {
        mi_row -= 1;
    }
    if (subsampling_x && (mi_col & 0x01) && (SV1_mi_size_wide[bsize] == 1)) {
        mi_col -= 1;
    }

    const int x = (MI_SIZE * mi_col) >> subsampling_x;
    const int y = (MI_SIZE * mi_row) >> subsampling_y;
    dst->buf    = src + (y * stride + x); // scaled_buffer_offset(x, y, stride, scale);
    dst->buf0   = src;
    dst->width  = width;
    dst->height = height;
    dst->stride = stride;
}

void svt_av2_setup_pred_block(BlockSize bsize, Buf2D dst[MAX_PLANES], const Yv12BufferConfig* src, int mi_row,
                              int mi_col) {
    dst[0].buf    = src->y_buffer;
    dst[0].stride = src->y_stride;
    dst[1].buf    = src->u_buffer;
    dst[2].buf    = src->v_buffer;
    dst[1].stride = dst[2].stride = src->uv_stride;

    SV1_setup_pred_plane(
        dst, bsize, dst[0].buf, src->y_crop_width, src->y_crop_height, dst[0].stride, mi_row, mi_col, 0, 0);
}

static int sad_per_bit_lut_8[QINDEX_RANGE];
static int sad_per_bit_lut_10[QINDEX_RANGE];

// Get the sad per bit for the relevant qindex and bit depth
int svt_aom_get_sad_per_bit(int qidx, SvtBitDepth is_hbd) {
    return is_hbd ? sad_per_bit_lut_10[qidx] : sad_per_bit_lut_8[qidx];
}

static void init_me_luts_bd(int* bit16lut, int range, SvtBitDepth bit_depth) {
    int i;
    // Initialize the sad lut tables using a formulaic calculation for now.
    // This is to make it easier to resolve the impact of experimental changes
    // to the quantizer tables.
    for (i = 0; i < range; i++) {
        const double q = svt_av2_convert_qindex_to_q(i, bit_depth);
        bit16lut[i]    = (int)(0.0418 * q + 2.4107);
    }
}

void svt_av2_init_me_luts(void) {
    init_me_luts_bd(sad_per_bit_lut_8, QINDEX_RANGE, SVT_EIGHT_BIT);
    init_me_luts_bd(sad_per_bit_lut_10, QINDEX_RANGE, SVT_TEN_BIT);
}

// For subpel precision MVs, ensure the MV can be signaled with the set precision, based
// on the ref_mv. If not, adjust the MV so it can be signaled.  For example, (11, 5) could
// not be signaled with ref_mv (10, 4) using quarter-pel precision. For fullpel (or lower)
// precision, the ref_mvs will have their precision reduced via lower_mv_precision when
// constructing the MVs at the decoder, so this padding is unnecessary (spec 5.20.7.13).
static INLINE void make_mv_precision_compliant(MB_MODE_INFO* mbmi, int_mv ref_mv, int idx) {
    // Ensure the current MV can be signaled with the selected MV precision.
    if (mbmi->pb_mv_precision >= MV_PRECISION_HALF_PEL) {
        MV sub_mv_offset = {0, 0};
        get_phase_from_mv(ref_mv.as_mv, &sub_mv_offset, mbmi->pb_mv_precision);
        mbmi->mv[idx].as_mv.row += sub_mv_offset.row;
        mbmi->mv[idx].as_mv.col += sub_mv_offset.col;
    } else {
        lower_mv_precision(&mbmi->mv[idx].as_mv, mbmi->pb_mv_precision);
        svt_aom_assert_err(is_this_mv_precision_compliant(mbmi->mv[idx].as_mv, mbmi->pb_mv_precision),
                           "Invalid MV precision");
    }
}

static int svt2_choose_best_warp_mvref(PictureControlSet* pcs, ModeDecisionContext* ctx, MB_MODE_INFO* mbmi) {
    AV2_COMMON* const  cm     = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x      = ctx->av2x;
    MACROBLOCKD* const xd     = &x->e_mbd;
    MV_REFERENCE_FRAME ref[2] = {mbmi->ref_frame[0], mbmi->ref_frame[1]};

    const int max_drl = get_drl_refmv_count(cm->features.max_drl_bits, x, ref, mbmi->mode, 0, has_second_drl(mbmi), 0);

    const ModeCosts* mode_costs      = &ctx->md_rate_est_ctx->mode_costs;
    const MvCosts*   mv_costs        = &ctx->md_rate_est_ctx->mv_costs;
    const int        is_adaptive_mvd = enable_adaptive_mvd_resolution(cm, mbmi);

    const int    saved_idx = mbmi->ref_mv_idx[0];
    const int_mv saved_mv  = mbmi->mv[0];

    int best_idx  = saved_idx;
    int best_cost = INT_MAX;
    for (int drli = 0; drli < max_drl; drli++) {
        mbmi->ref_mv_idx[0] = drli;
        if (mbmi->motion_mode == WARP_EXTEND) {
            CANDIDATE_MV* neighbor = &xd->ref_mv_stack[ref[0]][drli];
            POSITION      base_pos = {0, 0};
            if (!get_extend_base_pos(cm, xd, mbmi, neighbor->row_offset, neighbor->col_offset, &base_pos)) {
                continue;
            }
        }
        const int_mv ref_mv = xd->ref_mv_stack[ref[0]][drli].this_mv;
        mbmi->mv[0]         = saved_mv;
        make_mv_precision_compliant(mbmi, ref_mv, 0);
        const int cost =
            get_drl_cost(ctx, cm->features.max_drl_bits, mbmi, mode_costs) +
            av2_mv_bit_cost(
                &mbmi->mv[0].as_mv, &ref_mv.as_mv, mbmi->pb_mv_precision, mv_costs, MV_COST_WEIGHT, is_adaptive_mvd);
        if (cost < best_cost) {
            best_cost = cost;
            best_idx  = drli;
        }
    }

    mbmi->ref_mv_idx[0] = saved_idx;
    mbmi->mv[0]         = saved_mv;
    return best_idx;
}

static bool svt2_setup_subpel_ms_params(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        const ModeDecisionCandidate* cand, const MV* ref_mv, BLOCK_SIZE bsize,
                                        SUBPEL_MOTION_SEARCH_PARAMS* ms_params, struct buf_2d* src_struct);

// Adds the non-SIMPLE_TRANSLATION motion modes, templated on the simple translation candidate.
static void av2_inj_non_simple_modes(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    if (!ctx->wm_ctrls.enabled || !ctx->wm_ctrls.warp_causal) {
        return;
    }
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    AV2_COMMON*            cm         = pcs->ppcs->av2_cm;
    MACROBLOCKD* const     xd         = &ctx->av2x->e_mbd;
    MB_MODE_INFO*          mi0org     = xd->mi[0];
    const int              mi_row     = xd->mi_row;
    const int              mi_col     = xd->mi_col;
    const BLOCK_SIZE       bsize      = mi0org->sb_type[xd->tree_type == CHROMA_PART];

    // The simple translation candidate is the previously injected one
    const ModeDecisionCandidate* const simple_trans_cand = &cand_array[*cand_total_cnt - 1];
    uint32_t                           cand_count        = *cand_total_cnt;

    // INJECT WARP_CAUSAL
    ModeDecisionCandidate* cand = &cand_array[cand_count];
    svt_memcpy(cand, simple_trans_cand, sizeof(ModeDecisionCandidate));
    xd->mi[0] = &cand->mbmi;

    const int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand->mbmi);
    if (allowed_motion_modes & (1 << WARP_CAUSAL)) {
        assert(has_second_ref(&cand->mbmi));
        cand->mbmi.motion_mode                     = WARP_CAUSAL;
        const struct scale_factors* sf             = NULL;
        int                         total_proj_ref = 0;

        int pts[2][SAMPLES_ARRAY_SIZE], pts_inref[2][SAMPLES_ARRAY_SIZE];
        int total_samples[2];

        for (int ref = 0; ref < 2; ref++) {
            // Collect projection samples used in least squares approximation of
            // the warped motion parameters if WARP_CAUSAL is going to be searched.
            const uint8_t num_proj_ref        = av2_findSamples(cm, xd, pts[ref], pts_inref[ref], ref);
            cand->mbmi.num_proj_ref[ref]      = num_proj_ref;
            total_samples[ref]                = num_proj_ref;
            cand->mbmi.wm_params[ref].wmtype  = DEFAULT_WMTYPE;
            cand->mbmi.wm_params[ref].invalid = 1;
            total_proj_ref += num_proj_ref;
            if (num_proj_ref == 0) {
                continue;
            }

            av2_find_projection(num_proj_ref,
                                pts[ref],
                                pts_inref[ref],
                                bsize,
                                cand->mbmi.mv[ref].as_mv,
                                &cand->mbmi.wm_params[ref],
                                mi_row,
                                mi_col,
                                sf);
        }

        if (ctx->wm_ctrls.refinement_iterations > 0 && !cand->mbmi.wm_params[0].invalid &&
            !cand->mbmi.wm_params[1].invalid) {
            for (int ref = 0; ref < 2; ref++) {
                if (ref == 0 && cand->mbmi.pb_mv_precision < MV_PRECISION_ONE_PEL) {
                    continue;
                }
                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                struct buf_2d               src_struct;
                if (svt2_setup_subpel_ms_params(
                        pcs, ctx, cand, &cand->av2_pred_mv[ref].as_mv, bsize, &ms_params, &src_struct) &&
                    av2_is_subpelmv_in_range(&ms_params.mv_limits, cand->mbmi.mv[ref].as_mv)) {
                    // Refine MV in a small range.
                    av2_refine_warped_mv(xd,
                                         cm,
                                         &ms_params,
                                         bsize,
                                         pts[ref],
                                         pts_inref[ref],
                                         total_samples[ref],
                                         (int8_t)ref,
                                         ctx->wm_ctrls.warp_search_method,
                                         ctx->wm_ctrls.refinement_iterations);
                    cand->block_mi.mv[ref].x = cand->mbmi.mv[ref].as_mv.col;
                    cand->block_mi.mv[ref].y = cand->mbmi.mv[ref].as_mv.row;
                }
            }
        }

        for (int ref = 0; ref < 2; ref++) {
            if (!cand->mbmi.wm_params[ref].invalid) {
                assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[ref], mi_row, mi_col, ref);
            }
        }

        if (total_proj_ref != 0) {
            INC_MD_CAND_CNT(cand_count, pcs->ppcs->max_can_count);
        }
    }

    xd->mi[0] = mi0org;

    *cand_total_cnt = cand_count;
}

static void av2_inject_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* candidate_total_cnt,
                                      const bool allow_bipred) {
    const uint32_t         me_sb_addr       = ctx->me_sb_addr;
    const uint32_t         me_block_offset  = ctx->me_block_offset;
    ModeDecisionCandidate* cand_array       = ctx->fast_cand_array;
    Mv                     best_pred_mv[2]  = {{{0}}, {{0}}};
    uint32_t               cand_total_cnt   = (*candidate_total_cnt);
    const MeSbResults*     me_results       = pcs->ppcs->pa_me_data->me_results[me_sb_addr];
    const uint8_t          total_me_cnt     = me_results->total_me_candidate_index[me_block_offset];
    const MeCandidate*     me_block_results = &me_results->me_candidate_array[ctx->me_cand_offset];
    MACROBLOCKD* const     xd               = &ctx->av2x->e_mbd;
    MB_MODE_INFO*          mi0org           = xd->mi[0];

    for (uint8_t me_candidate_index = 0; me_candidate_index < total_me_cnt; ++me_candidate_index) {
        const MeCandidate* me_block_results_ptr = &me_block_results[me_candidate_index];
        const uint8_t      inter_direction      = me_block_results_ptr->direction;
        const uint8_t      list0_ref_index      = me_block_results_ptr->ref_idx_l0;
        const uint8_t      list1_ref_index      = me_block_results_ptr->ref_idx_l1;

        if (ctx->cand_reduction_ctrls.reduce_unipred_candidates) {
            if ((total_me_cnt > 3) && (inter_direction != 2)) {
                continue;
            }
        }

        /**************
            SV1_NEWMV unipred
        ************* */
        if (inter_direction < BI_PRED) {
            const uint8_t list_idx = inter_direction;
            const uint8_t ref_idx  = list_idx == REF_LIST_0 ? list0_ref_index : list1_ref_index;
            if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, PA_ME_GROUP), list_idx, ref_idx)) {
                continue;
            }
            Mv to_inj_mv = ctx->sb_me_mv[list_idx][ref_idx];

            uint8_t to_inject_ref_type = svt_get_ref_frame_type(list_idx, ref_idx);
            if ((ctx->injected_mv_count == 0 ||
                 mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, to_inject_ref_type) == false)) {
                if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv, to_inj_mv, 0)) {
                    ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                    cand->block_mi.use_intrabc        = 0;
                    cand->skip_mode_allowed           = false;
                    cand->block_mi.mode               = SV1_NEWMV;
                    cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                    cand->block_mi.ref_frame[0]       = to_inject_ref_type;
                    cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
                    cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                    cand->block_mi.is_interintra_used = 0;
                    cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                    cand->block_mi.num_proj_ref       = ctx->wm_sample_info[to_inject_ref_type].num;

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.mode             = NEWMV;
                    cand->mbmi.mv[0].as_mv.col  = to_inj_mv.x;
                    cand->mbmi.mv[0].as_mv.row  = to_inj_mv.y;
                    uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);
                    cand->mbmi.ref_frame[0]     = to_inject_ref_type2;
                    cand->mbmi.ref_frame[1]     = NONE_FRAME;
                    cand->mbmi.ref_mv_idx[0]    = av2_choose_best_mvref(ctx, &cand->mbmi, 0);

                    int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                    cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                    // Ensure the current MV can be signaled with the MV precision
                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                    ++ctx->injected_mv_count;
                }
            }
        } else if (allow_bipred &&
                   !(ctx->is_intra_bordered && ctx->cand_reduction_ctrls.use_neighbouring_mode_ctrls.enabled)) {
            assert(inter_direction == BI_PRED);
            /**************
               SV1_NEW_NEWMV
            ************* */
            if (!is_valid_bipred_ref(ctx,
                                     PA_ME_GROUP,
                                     me_block_results_ptr->ref0_list,
                                     list0_ref_index,
                                     me_block_results_ptr->ref1_list,
                                     list1_ref_index)) {
                continue;
            }

            //avoid non allowed ref combinations
            if ((me_block_results_ptr->ref0_list == 0 && list0_ref_index > 2) ||
                (me_block_results_ptr->ref0_list == 1 && me_block_results_ptr->ref1_list == 1)) {
                continue;
            }

            Mv      to_inj_mv0         = ctx->sb_me_mv[me_block_results_ptr->ref0_list][list0_ref_index];
            Mv      to_inj_mv1         = ctx->sb_me_mv[me_block_results_ptr->ref1_list][list1_ref_index];
            uint8_t to_inject_ref_type = av1_ref_frame_type(
                (const MvReferenceFrame[]){svt_get_ref_frame_type(me_block_results_ptr->ref0_list, list0_ref_index),
                                           svt_get_ref_frame_type(me_block_results_ptr->ref1_list, list1_ref_index)});
            if ((ctx->injected_mv_count == 0 ||
                 mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, to_inject_ref_type) == false)) {
                if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv0, to_inj_mv1, 1)) {
                    MvReferenceFrame rf[2] = {svt_get_ref_frame_type(me_block_results_ptr->ref0_list, list0_ref_index),
                                              svt_get_ref_frame_type(me_block_results_ptr->ref1_list, list1_ref_index)};

                    ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                    cand->block_mi.use_intrabc        = 0;
                    cand->skip_mode_allowed           = false;
                    cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                    cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                    cand->block_mi.mode               = SV1_NEW_NEWMV;
                    cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                    cand->block_mi.is_interintra_used = 0;
                    cand->block_mi.ref_frame[0]       = rf[0];
                    cand->block_mi.ref_frame[1]       = rf[1];
                    cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                    cand->pred_mv[1].as_int           = best_pred_mv[1].as_int;

                    determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                    // if (ctx->inter_comp_ctrls.do_me) {
                    //     ctx->cmp_store.pred0_cnt = 0;
                    //     ctx->cmp_store.pred1_cnt = 0;
                    //     inj_comp_modes(pcs, ctx, &cand_total_cnt);
                    // }

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    xd->mi[0]       = &cand->mbmi;
                    cand->mbmi.mode = NEW_NEWMV;

                    cand->mbmi.mv[0].as_mv.col  = to_inj_mv0.x;
                    cand->mbmi.mv[0].as_mv.row  = to_inj_mv0.y;
                    uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(me_block_results_ptr->ref0_list,
                                                                          list0_ref_index);
                    cand->mbmi.ref_frame[0]     = to_inject_ref_type2;
                    cand->mbmi.ref_frame[1] = svt2_get_ref_frame_type(me_block_results_ptr->ref1_list, list1_ref_index);

                    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(ctx, &cand->mbmi, 0);
                    cand->mbmi.ref_mv_idx[1] = 0;

                    int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                    cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                    // Ensure the current MV can be signaled with the MV precision
                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                    cand->mbmi.mv[1].as_mv.col = to_inj_mv1.x;
                    cand->mbmi.mv[1].as_mv.row = to_inj_mv1.y;

                    mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[1]][cand->mbmi.ref_mv_idx[0]].this_mv;
                    cand->av2_pred_mv[1].as_mv = mvref.as_mv;

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(&cand->mbmi, mvref, 1);
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;

                    cand->mbmi.motion_mode = SIMPLE_TRANSLATION;

                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    xd->mi[0] = mi0org;

                    av2_inj_non_simple_modes(pcs, ctx, &cand_total_cnt);

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
    }
    xd->mi[0] = mi0org;
    // update the total number of candidates injected
    (*candidate_total_cnt) = cand_total_cnt;
}

static bool svt2_setup_subpel_ms_params(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        const ModeDecisionCandidate* cand, const MV* ref_mv, BLOCK_SIZE bsize,
                                        SUBPEL_MOTION_SEARCH_PARAMS* ms_params, struct buf_2d* src_struct) {
    AV2_COMMON*        cm = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd = &ctx->av2x->e_mbd;

    PictureBufferDesc*        ref_pic0 = svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[0]);
    struct macroblockd_plane* pd       = &xd->plane[0];
    pd->pre[0].buf0                    = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].buf                     = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].stride                  = (int)ref_pic0->y_stride;
    pd->pre[0].width                   = (int)ref_pic0->width;
    pd->pre[0].height                  = (int)ref_pic0->height;
    pd->pre[0].crop_width              = (int)ref_pic0->width;
    pd->pre[0].crop_height             = (int)ref_pic0->height;
    if (has_second_ref(&cand->mbmi)) {
        PictureBufferDesc* ref_pic1 = svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[1]);
        if (!ref_pic1) {
            return false;
        }
        pd->pre[1].buf0        = (uint16_t*)ref_pic1->y_buffer;
        pd->pre[1].buf         = (uint16_t*)ref_pic1->y_buffer;
        pd->pre[1].stride      = (int)ref_pic1->y_stride;
        pd->pre[1].width       = (int)ref_pic1->width;
        pd->pre[1].height      = (int)ref_pic1->height;
        pd->pre[1].crop_width  = (int)ref_pic1->width;
        pd->pre[1].crop_height = (int)ref_pic1->height;
    }
    // Destination buffer (16-bit pred_buf16). ctx->pred_buf16 is a flat [MAX_SB_SQUARE]
    // array, so its row stride is MAX_SB_SIZE; ctx->pred_stride16 is never assigned.
    pd->dst.buf    = ctx->pred_buf16[0];
    pd->dst.stride = MAX_SB_SIZE;

    PictureBufferDesc* input_pic = pcs->input_frame16bit;
    if (!input_pic) {
        return false;
    }
    const uint32_t input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    src_struct->buf                   = ((uint16_t*)input_pic->y_buffer) + input_origin_index;
    src_struct->buf0                  = (uint16_t*)input_pic->y_buffer;
    src_struct->width                 = input_pic->width;
    src_struct->height                = input_pic->height;
    src_struct->crop_width            = input_pic->width;
    src_struct->crop_height           = input_pic->height;
    src_struct->stride                = input_pic->y_stride;

    ctx->av2x->plane[0].src = *src_struct;

    // Buffers/limits are set up above; fill ms_params exactly the way avm does.
    av2_make_default_subpel_ms_params(ms_params, cm, ctx->av2x, bsize, ref_mv, cand->mbmi.pb_mv_precision, 0, NULL);
    return ms_params->var_params.vfp != NULL;
}

static void av2_inject_jmvd_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    MB_MODE_INFO* const    mi0org     = xd->mi[0];
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;
    const BLOCK_SIZE       bsize      = av1_to_av2_bsize[ctx->blk_geom->bsize];

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);
        if (rf[1] == SV1_NONE_FRAME) {
            continue;
        }

        const uint8_t list_idx_0 = get_list_idx(rf[0]);
        const uint8_t ref_idx_0  = get_ref_frame_idx(rf[0]);
        const uint8_t list_idx_1 = get_list_idx(rf[1]);
        const uint8_t ref_idx_1  = get_ref_frame_idx(rf[1]);
        if (!is_valid_bipred_ref(ctx, PA_ME_GROUP, list_idx_0, ref_idx_0, list_idx_1, ref_idx_1)) {
            continue;
        }
        // avoid non allowed ref combinations
        if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
            continue;
        }
        const MV_REFERENCE_FRAME to_inject_ref0 = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
        const MV_REFERENCE_FRAME to_inject_ref1 = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);
        const MV_REFERENCE_FRAME refs[2]        = {to_inject_ref0, to_inject_ref1};
        const int8_t             ref_frame_type = av2_ref_frame_type(refs);

        MB_MODE_INFO base_mbmi         = *mi0org;
        base_mbmi.mode                 = JOINT_NEWMV;
        base_mbmi.motion_mode          = SIMPLE_TRANSLATION;
        base_mbmi.ref_frame[0]         = to_inject_ref0;
        base_mbmi.ref_frame[1]         = to_inject_ref1;
        base_mbmi.ref_mv_idx[0]        = 0;
        base_mbmi.ref_mv_idx[1]        = 0;
        base_mbmi.use_amvd             = 0;
        base_mbmi.jmvd_scale_mode      = 0;
        base_mbmi.cwp_idx              = CWP_EQUAL;
        base_mbmi.interinter_comp.type = COMPOUND_AVERAGE;
        base_mbmi.comp_group_idx       = 0;
        base_mbmi.max_mv_precision     = cm->features.fr_mv_precision;
        base_mbmi.pb_mv_precision      = cm->features.fr_mv_precision;
        set_precision_set(NULL, NULL, &base_mbmi, NOT_USED_VALUE, NULL);
        set_most_probable_mv_precision(NULL, &base_mbmi, NOT_USED_VALUE);
        base_mbmi.refinemv_flag = get_default_refinemv_flag(cm, &base_mbmi);

        if (is_ref_frame_same_side(cm, &base_mbmi) || !is_ref_frame_same_dist(cm, &base_mbmi)) {
            continue;
        }
        const int jmvd_base_ref_list = get_joint_mvd_base_ref_list(cm, &base_mbmi);

        const uint8_t      base_list_idx = jmvd_base_ref_list ? list_idx_1 : list_idx_0;
        const uint8_t      base_ref_idx  = jmvd_base_ref_list ? ref_idx_1 : ref_idx_0;
        const MeSbResults* me_results    = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
        if (!svt_aom_is_me_data_present(
                ctx->me_block_offset, ctx->me_cand_offset, me_results, base_list_idx, base_ref_idx)) {
            continue;
        }

        const uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
            cm->features.max_drl_bits, x, refs, JOINT_NEWMV, 0, 0, 0);
        const uint8_t cap_max_drl_index = MIN(ctx->jmvd_ctrls.max_drl, max_drl_index);

        for (uint8_t drli = 0; drli < cap_max_drl_index; drli++) {
            const int_mv ref_mvs[2] = {xd->ref_mv_stack[ref_frame_type][drli].this_mv,
                                       xd->ref_mv_stack[ref_frame_type][drli].comp_mv};

            for (uint8_t scale_mode = 0; scale_mode < JOINT_NEWMV_SCALE_FACTOR_CNT; scale_mode++) {
                if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
                    SVT_ERROR("Mode decision candidate count exceeded");
                    break;
                }
                ModeDecisionCandidate* cand = &cand_array[cand_idx];

                cand->mbmi                 = base_mbmi;
                cand->mbmi.ref_mv_idx[0]   = drli;
                cand->mbmi.jmvd_scale_mode = scale_mode;
                cand->av2_pred_mv[0]       = ref_mvs[0];
                cand->av2_pred_mv[1]       = ref_mvs[1];

                cand->block_mi.mode               = SV1_NEW_NEWMV;
                cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                cand->block_mi.use_intrabc        = 0;
                cand->block_mi.is_interintra_used = 0;
                cand->block_mi.ref_frame[0]       = rf[0];
                cand->block_mi.ref_frame[1]       = rf[1];
                cand->block_mi.num_proj_ref       = ctx->wm_sample_info[rf[0]].num;
                cand->pred_mv[0].as_int           = 0;
                cand->pred_mv[1].as_int           = 0;
                cand->skip_mode_allowed           = false;

                int_mv cur_mv[2];
                cur_mv[0].as_mv.col = ctx->sb_me_mv[list_idx_0][ref_idx_0].x;
                cur_mv[0].as_mv.row = ctx->sb_me_mv[list_idx_0][ref_idx_0].y;
                cur_mv[1].as_mv.col = ctx->sb_me_mv[list_idx_1][ref_idx_1].x;
                cur_mv[1].as_mv.row = ctx->sb_me_mv[list_idx_1][ref_idx_1].y;

                xd->mi[0] = &cand->mbmi;

                const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
                const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
                SUBPEL_MOTION_SEARCH_PARAMS ms_params;
                struct buf_2d               src_struct;
                if (!svt2_setup_subpel_ms_params(
                        pcs, ctx, cand, &ref_mvs[jmvd_base_ref_list].as_mv, bsize, &ms_params, &src_struct)) {
                    xd->plane[0].pre[0] = saved_pre0;
                    xd->plane[0].pre[1] = saved_pre1;
                    xd->mi[0]           = mi0org;
                    continue;
                }

                struct buf_2d* const base_pre = &xd->plane[0].pre[jmvd_base_ref_list];
                base_pre->buf = base_pre->buf0 + (ptrdiff_t)ctx->blk_org_y * base_pre->stride + ctx->blk_org_x;

                int rate_mv = 0;
                av2_compound_single_motion_search_interinter(
                    cm, x, bsize, cur_mv, NULL, 0, &rate_mv, jmvd_base_ref_list);

                MV        other_mv        = kZeroMv;
                const int is_adaptive_mvd = enable_adaptive_mvd_resolution(cm, &cand->mbmi);
                const int valid           = get_othermv_for_jointmv_mode(cm,
                                                                         bsize,
                                                                         x,
                                                                         &cand->mbmi,
                                                                         cur_mv[jmvd_base_ref_list].as_mv,
                                                                         &other_mv,
                                                                         cand->mbmi.pb_mv_precision,
                                                                         is_adaptive_mvd,
                                                                         jmvd_base_ref_list);

                xd->plane[0].pre[0] = saved_pre0;
                xd->plane[0].pre[1] = saved_pre1;

                int accept = valid;
                if (accept) {
                    cand->mbmi.mv[jmvd_base_ref_list]           = cur_mv[jmvd_base_ref_list];
                    cand->mbmi.mv[1 - jmvd_base_ref_list].as_mv = other_mv;
                    accept                                      = av2_check_newmv_joint_nonzero(cm, x);
                }
                xd->mi[0] = mi0org;

                if (!accept) {
                    continue;
                }

                cand->block_mi.mv[0].x = cand->mbmi.mv[0].as_mv.col;
                cand->block_mi.mv[0].y = cand->mbmi.mv[0].as_mv.row;
                cand->block_mi.mv[1].x = cand->mbmi.mv[1].as_mv.col;
                cand->block_mi.mv[1].y = cand->mbmi.mv[1].as_mv.row;

                determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            }
        }
    }

    xd->mi[0]       = mi0org;
    *cand_total_cnt = cand_idx;
}

static void av2_inject_amvd_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                       bool allow_bipred) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    MB_MODE_INFO* const    mi0org     = xd->mi[0];
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;
    const BLOCK_SIZE       bsize      = av1_to_av2_bsize[ctx->blk_geom->bsize];
    const MeSbResults*     me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);
        if (rf[1] == SV1_NONE_FRAME) {
            const uint8_t list_idx = get_list_idx(rf[0]);
            const uint8_t ref_idx  = get_ref_frame_idx(rf[0]);
            if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, PA_ME_GROUP), list_idx, ref_idx)) {
                continue;
            }
            if (!svt_aom_is_me_data_present(ctx->me_block_offset, ctx->me_cand_offset, me_results, list_idx, ref_idx)) {
                continue;
            }

            uint8_t to_inject_ref_type  = svt_get_ref_frame_type(list_idx, ref_idx);
            uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);
            if (ctx->amvd_ctrls.inj_new) {
                const MV_REFERENCE_FRAME refs[2]       = {to_inject_ref_type2, NONE_FRAME};
                const int                max_drl_index = get_drl_refmv_count(
                    pcs->ppcs->av2_cm->features.max_drl_bits, ctx->av2x, refs, NEWMV, 0, 0, 1);
                for (int drl = 0; drl < max_drl_index; drl++) {
                    ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                    cand->block_mi.use_intrabc        = 0;
                    cand->skip_mode_allowed           = false;
                    cand->block_mi.mode               = SV1_NEWMV;
                    cand->block_mi.ref_frame[0]       = to_inject_ref_type;
                    cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
                    cand->block_mi.is_interintra_used = 0;
                    cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                    cand->block_mi.num_proj_ref       = ctx->wm_sample_info[to_inject_ref_type].num;

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.mode            = NEWMV;
                    cand->mbmi.mv[0].as_mv.col = 0;
                    cand->mbmi.mv[0].as_mv.row = 0;
                    cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
                    cand->mbmi.ref_frame[1]    = NONE_FRAME;
                    cand->mbmi.ref_mv_idx[0]   = drl;
                    cand->mbmi.ref_mv_idx[1]   = 0;
                    cand->mbmi.use_amvd        = 1;

                    int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                    cand->av2_pred_mv[0].as_mv = mvref.as_mv;
                    cand->pred_mv[0].x         = mvref.as_mv.col;
                    cand->pred_mv[0].y         = mvref.as_mv.row;

                    // Ensure the current MV can be signaled with the MV precision
                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                    xd->mi[0] = &cand->mbmi;

                    const struct buf_2d         saved_pre = xd->plane[0].pre[0];
                    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
                    struct buf_2d               src_struct;
                    bool                        ok = false;
                    if (svt2_setup_subpel_ms_params(pcs,
                                                    ctx,
                                                    cand,
                                                    &mvref.as_mv,
                                                    xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART],
                                                    &ms_params,
                                                    &src_struct)) {
                        xd->plane[0].pre[0].buf = xd->plane[0].pre[0].buf0 +
                            (ptrdiff_t)ctx->blk_org_y * xd->plane[0].pre[0].stride + ctx->blk_org_x;
                        assert(cand->mbmi.pb_mv_precision == cand->mbmi.max_mv_precision);
                        int_mv best_mv;
                        best_mv.as_int = INVALID_MV;
                        int rate_mv    = 0;
                        av2_amvd_single_motion_search(pcs->ppcs->av2_cm,
                                                      ctx->av2x,
                                                      xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART],
                                                      &best_mv.as_mv,
                                                      &rate_mv,
                                                      0);
                        if (best_mv.as_int != INVALID_MV) {
                            cand->mbmi.mv[0]       = best_mv;
                            cand->block_mi.mv[0].x = best_mv.as_mv.col;
                            cand->block_mi.mv[0].y = best_mv.as_mv.row;
                            ok                     = true;
                        }
                    }
                    xd->plane[0].pre[0] = saved_pre;
                    xd->mi[0]           = mi0org;

                    // TODO: Should AMVD injection be gated by previously injected candidates and should they
                    // be considered when skipping future cands
                    if (ok /*&&
                        (ctx->injected_mv_count == 0 ||
                            mv_is_already_injected(ctx, cand->block_mi.mv[0], cand->block_mi.mv[0], to_inject_ref_type) == false)*/) {
                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        //ctx->injected_mvs[ctx->injected_mv_count][0].as_int = cand->block_mi.mv[0].as_int;
                        //ctx->injected_ref_types[ctx->injected_mv_count] = to_inject_ref_type;
                        //++ctx->injected_mv_count;
                    }
                }
            }
        } else if (allow_bipred) {
            const uint8_t list_idx_0 = get_list_idx(rf[0]);
            const uint8_t ref_idx_0  = get_ref_frame_idx(rf[0]);
            const uint8_t list_idx_1 = get_list_idx(rf[1]);
            const uint8_t ref_idx_1  = get_ref_frame_idx(rf[1]);

            // avoid non allowed ref combinations
            if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
                continue;
            }

            if (ctx->amvd_ctrls.inj_near_new) {
                if (!svt_aom_is_valid_unipred_ref(
                        ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEW_NEAR_GROUP), list_idx_0, ref_idx_0)) {
                    continue;
                }
                if (!svt_aom_is_valid_unipred_ref(
                        ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEW_NEAR_GROUP), list_idx_1, ref_idx_1)) {
                    continue;
                }

                const MV_REFERENCE_FRAME to_inject_ref0 = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
                const MV_REFERENCE_FRAME to_inject_ref1 = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);
                const MV_REFERENCE_FRAME refs[2]        = {to_inject_ref0, to_inject_ref1};
                const int8_t             ref_frame_type = av2_ref_frame_type(refs);

                for (uint8_t new_ref_idx = 0; new_ref_idx < 2; new_ref_idx++) {
                    const int             near_ref_idx = 1 - new_ref_idx;
                    const PREDICTION_MODE mode         = new_ref_idx ? NEAR_NEWMV : NEW_NEARMV;
                    if (!svt_aom_is_me_data_present(ctx->me_block_offset,
                                                    ctx->me_cand_offset,
                                                    me_results,
                                                    new_ref_idx ? list_idx_0 : list_idx_1,
                                                    new_ref_idx ? ref_idx_0 : ref_idx_1)) {
                        continue;
                    }
                    const uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                        cm->features.max_drl_bits, x, refs, mode, 0, new_ref_idx, 1);
                    // NEAR_NEWMV has a second drl
                    const uint8_t max_drl_index_2nd = new_ref_idx
                        ? (uint8_t)get_drl_refmv_count(cm->features.max_drl_bits, x, refs, mode, 1, new_ref_idx, 1)
                        : 1;

                    for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                        for (uint8_t drli2 = 0; drli2 < max_drl_index_2nd; drli2++) {
                            ModeDecisionCandidate* cand = &cand_array[cand_idx];

                            const MV near_mv = new_ref_idx ? xd->ref_mv_stack[to_inject_ref0][drli].this_mv.as_mv
                                                           : xd->ref_mv_stack[ref_frame_type][drli].comp_mv.as_mv;

                            memcpy(&cand->mbmi, mi0org, sizeof(MB_MODE_INFO));
                            cand->mbmi.mode                   = mode;
                            cand->mbmi.motion_mode            = SIMPLE_TRANSLATION;
                            cand->mbmi.ref_frame[0]           = to_inject_ref0;
                            cand->mbmi.ref_frame[1]           = to_inject_ref1;
                            cand->mbmi.ref_mv_idx[0]          = drli;
                            cand->mbmi.ref_mv_idx[1]          = drli2;
                            cand->mbmi.use_amvd               = 1;
                            cand->mbmi.jmvd_scale_mode        = 0;
                            cand->mbmi.cwp_idx                = CWP_EQUAL;
                            cand->mbmi.interinter_comp.type   = COMPOUND_AVERAGE;
                            cand->mbmi.comp_group_idx         = 0;
                            cand->mbmi.mv[near_ref_idx].as_mv = near_mv;

                            cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
                            cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
                            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                            cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

                            cand->block_mi.mode               = new_ref_idx ? SV1_NEAR_NEWMV : SV1_NEW_NEARMV;
                            cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                            cand->block_mi.use_intrabc        = 0;
                            cand->block_mi.is_interintra_used = 0;
                            cand->block_mi.ref_frame[0]       = rf[0];
                            cand->block_mi.ref_frame[1]       = rf[1];
                            cand->block_mi.num_proj_ref       = ctx->wm_sample_info[rf[0]].num;
                            cand->pred_mv[0].as_int           = 0;
                            cand->pred_mv[1].as_int           = 0;
                            cand->skip_mode_allowed           = false;

                            xd->mi[0] = &cand->mbmi;

                            const int_mv ref_mv                   = av2_get_ref_mv(x, new_ref_idx);
                            cand->av2_pred_mv[new_ref_idx]        = ref_mv;
                            cand->av2_pred_mv[near_ref_idx].as_mv = near_mv;

                            const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
                            const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
                            SUBPEL_MOTION_SEARCH_PARAMS ms_params;
                            struct buf_2d               src_struct;
                            if (!svt2_setup_subpel_ms_params(
                                    pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct)) {
                                xd->plane[0].pre[0] = saved_pre0;
                                xd->plane[0].pre[1] = saved_pre1;
                                xd->mi[0]           = mi0org;
                                continue;
                            }

                            struct buf_2d* const search_pre = &xd->plane[0].pre[new_ref_idx];
                            search_pre->buf = search_pre->buf0 + (ptrdiff_t)ctx->blk_org_y * search_pre->stride +
                                ctx->blk_org_x;

                            int_mv cur_mv[2];
                            cur_mv[new_ref_idx].as_int = 0;
                            cur_mv[near_ref_idx].as_mv = near_mv;

                            int rate_mv = 0;
                            av2_compound_single_motion_search_interinter(
                                cm, x, bsize, cur_mv, NULL, 0, &rate_mv, new_ref_idx);

                            xd->plane[0].pre[0] = saved_pre0;
                            xd->plane[0].pre[1] = saved_pre1;

                            int accept = cur_mv[new_ref_idx].as_int != INVALID_MV;
                            if (accept) {
                                cand->mbmi.mv[new_ref_idx] = cur_mv[new_ref_idx];
                                accept                     = av2_check_newmv_joint_nonzero(cm, x);
                            }
                            xd->mi[0] = mi0org;

                            if (!accept) {
                                continue;
                            }

                            cand->block_mi.mv[0].x = cand->mbmi.mv[0].as_mv.col;
                            cand->block_mi.mv[0].y = cand->mbmi.mv[0].as_mv.row;
                            cand->block_mi.mv[1].x = cand->mbmi.mv[1].as_mv.col;
                            cand->block_mi.mv[1].y = cand->mbmi.mv[1].as_mv.row;

                            determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                            // TODO: Should AMVD injection be gated by previously injected candidates and should they
                            // be considered when skipping future cands
                            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        }
                    }
                }
            }
        }
    }

    xd->mi[0]       = mi0org;
    *cand_total_cnt = cand_idx;
}

uint8_t av2_amvd_cwp_weights(PictureControlSet* pcs, ModeDecisionContext* ctx, const ModeDecisionCandidate* equal_arm,
                             int8_t* weights) {
    AV2_COMMON* const cm = pcs->ppcs->av2_cm;

    if (!ctx->cwp_ctrls.enabled || !cm->features.enable_cwp || !is_cwp_allowed(&equal_arm->mbmi)) {
        return 0;
    }
    if (ctx->cwp_ctrls.first_drl_only && (equal_arm->mbmi.ref_mv_idx[0] > 0 || equal_arm->mbmi.ref_mv_idx[1] > 0)) {
        return 0;
    }

    MACROBLOCK* const  x        = ctx->av2x;
    MACROBLOCKD* const xd       = &x->e_mbd;
    PictureBufferDesc* ref_pic0 = svt_aom_get_ref_pic16b_buffer(pcs, equal_arm->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic1 = svt_aom_get_ref_pic16b_buffer(pcs, equal_arm->block_mi.ref_frame[1]);
    if (!ref_pic0 || !ref_pic1) {
        return 0;
    }

    const MB_MODE_INFO        saved_mi   = *xd->mi[0];
    struct macroblockd_plane* pd         = &xd->plane[0];
    const struct buf_2d       saved_pre0 = pd->pre[0];
    const struct buf_2d       saved_pre1 = pd->pre[1];

    *xd->mi[0] = equal_arm->mbmi;

    pd->pre[0].buf0        = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].buf         = (uint16_t*)ref_pic0->y_buffer;
    pd->pre[0].stride      = (int)ref_pic0->y_stride;
    pd->pre[0].width       = (int)ref_pic0->width;
    pd->pre[0].height      = (int)ref_pic0->height;
    pd->pre[0].crop_width  = (int)ref_pic0->width;
    pd->pre[0].crop_height = (int)ref_pic0->height;
    pd->pre[1].buf0        = (uint16_t*)ref_pic1->y_buffer;
    pd->pre[1].buf         = (uint16_t*)ref_pic1->y_buffer;
    pd->pre[1].stride      = (int)ref_pic1->y_stride;
    pd->pre[1].width       = (int)ref_pic1->width;
    pd->pre[1].height      = (int)ref_pic1->height;
    pd->pre[1].crop_width  = (int)ref_pic1->width;
    pd->pre[1].crop_height = (int)ref_pic1->height;

    const BLOCK_SIZE bsize                        = av1_to_av2_bsize[ctx->blk_geom->bsize];
    int              cwp_search_mask[MAX_CWP_NUM] = {0};
    set_cwp_search_mask(cm,
                        x,
                        bsize,
                        x->comp_rd_buffer.pred0,
                        x->comp_rd_buffer.pred1,
                        x->comp_rd_buffer.residual1,
                        x->comp_rd_buffer.diff10,
                        block_size_wide[bsize],
                        cwp_search_mask);

    *xd->mi[0] = saved_mi;
    pd->pre[0] = saved_pre0;
    pd->pre[1] = saved_pre1;

    const int same_side = is_ref_frame_same_side(cm, &equal_arm->mbmi);
    uint8_t   cnt       = 0;
    for (int cwp_search_idx = 1; cwp_search_idx < MAX_CWP_NUM; cwp_search_idx++) {
        const int8_t cwp_idx = cwp_weighting_factor[same_side][cwp_search_idx];
        if (cwp_idx == -1) {
            break;
        }
        if (cwp_search_mask[cwp_search_idx] == 0) {
            continue;
        }
        weights[cnt++] = cwp_idx;
    }
    return cnt;
}

static void av2_inject_global_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                         const bool allow_bipred) {
    uint32_t                cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      xd         = &ctx->av2x->e_mbd;

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);

        //single ref/list
        if (rf[1] == SV1_NONE_FRAME) {
            const MvReferenceFrame frame_type = rf[0];
            const uint8_t          list_idx   = get_list_idx(rf[0]);
            const uint8_t          ref_idx    = get_ref_frame_idx(rf[0]);
            if (!svt_aom_is_valid_unipred_ref(ctx, GLOBAL_GROUP, list_idx, ref_idx)) {
                continue;
            }

            const uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);
            const int_mv  gmv                 = xd->global_mvs[to_inject_ref_type2];

            Mv to_inj_mv;
            to_inj_mv.x = gmv.as_mv.col;
            to_inj_mv.y = gmv.as_mv.row;

            assert(list_idx == 0 || list_idx == 1);
            ModeDecisionCandidate* cand       = &cand_array[cand_idx];
            cand->block_mi.mode               = SV1_GLOBALMV;
            cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
            cand->block_mi.use_intrabc        = 0;
            cand->skip_mode_allowed           = false;
            cand->block_mi.ref_frame[0]       = rf[0];
            cand->block_mi.ref_frame[1]       = rf[1];
            cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
            cand->block_mi.is_interintra_used = 0;
            cand->block_mi.num_proj_ref       = ctx->wm_sample_info[frame_type].num;
            // svt_aom_product_full_mode_decision copies wm_params_l0/l1 for every winning GLOBALMV
            // block; fast_cand_array is not zero-initialised, so seed them rather than read garbage.
            cand->wm_params_l0 = cm->global_motion[to_inject_ref_type2];
            cand->wm_params_l1 = cm->global_motion[to_inject_ref_type2];

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.mode            = GLOBALMV;
            cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
            cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
            cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
            cand->mbmi.ref_frame[1]    = NONE_FRAME;
            // GLOBALMV carries no DRL index (get_drl_refmv_count returns 1 for it).
            cand->mbmi.ref_mv_idx[0] = 0;
            cand->mbmi.wm_params[0]  = cm->global_motion[to_inject_ref_type2];
            cand->mbmi.wm_params[1]  = cm->global_motion[to_inject_ref_type2];

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            // Deliberately NOT recorded in ctx->injected_mvs: AVM evaluates GLOBALMV and NEWMV
            // independently (skip_repeated_mv only ever arbitrates GLOBALMV against NEARMV), and
            // with an identity model gmv is (0,0), which would otherwise suppress the very common
            // NEWMV (0,0) in av2_inject_new_candidates and everything it seeds.
        } else if (allow_bipred) {
            const uint8_t ref_idx_0  = get_ref_frame_idx(rf[0]);
            const uint8_t ref_idx_1  = get_ref_frame_idx(rf[1]);
            const uint8_t list_idx_0 = get_list_idx(rf[0]);
            const uint8_t list_idx_1 = get_list_idx(rf[1]);

            //avoid non allowed ref combinations
            if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
                continue;
            }
            if (!is_valid_bipred_ref(ctx, GLOBAL_GROUP, list_idx_0, ref_idx_0, list_idx_1, ref_idx_1)) {
                continue;
            }

            const MV_REFERENCE_FRAME to_inject_ref0 = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
            const MV_REFERENCE_FRAME to_inject_ref1 = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);

            const int_mv gmv0 = xd->global_mvs[to_inject_ref0];
            const int_mv gmv1 = xd->global_mvs[to_inject_ref1];

            Mv to_inj_mv0, to_inj_mv1;
            to_inj_mv0.x = gmv0.as_mv.col;
            to_inj_mv0.y = gmv0.as_mv.row;
            to_inj_mv1.x = gmv1.as_mv.col;
            to_inj_mv1.y = gmv1.as_mv.row;

            ctx->cmp_store.pred0_cnt = 0;
            ctx->cmp_store.pred1_cnt = 0;

            ModeDecisionCandidate* cand       = &cand_array[cand_idx];
            cand->block_mi.mode               = SV1_GLOBAL_GLOBALMV;
            cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
            cand->block_mi.is_interintra_used = 0;
            cand->block_mi.use_intrabc        = 0;
            cand->skip_mode_allowed           = false;
            cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
            cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
            cand->block_mi.ref_frame[0]       = rf[0];
            cand->block_mi.ref_frame[1]       = rf[1];
            cand->wm_params_l0                = cm->global_motion[to_inject_ref0];
            cand->wm_params_l1                = cm->global_motion[to_inject_ref1];
            determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.mode          = GLOBAL_GLOBALMV;
            cand->mbmi.mv[0].as_mv   = gmv0.as_mv;
            cand->mbmi.mv[1].as_mv   = gmv1.as_mv;
            cand->mbmi.ref_frame[0]  = to_inject_ref0;
            cand->mbmi.ref_frame[1]  = to_inject_ref1;
            cand->mbmi.ref_mv_idx[0] = 0;
            cand->mbmi.ref_mv_idx[1] = 0;
            cand->mbmi.wm_params[0]  = cm->global_motion[to_inject_ref0];
            cand->mbmi.wm_params[1]  = cm->global_motion[to_inject_ref1];

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            // inj_comp_modes clones this candidate wholesale, so cand->mbmi must already be final.
            if (ctx->inter_comp_ctrls.do_global) {
                inj_comp_modes(pcs, ctx, &cand_idx);
            }
            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            // Not recorded in ctx->injected_mvs - see the single-ref branch.
        }
    }
    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

static void av2_inject_warp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    if (!ctx->wm_ctrls.warpmv) {
        return;
    }
    uint32_t               cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    AV2_COMMON*            cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    MB_MODE_INFO*          mi0org     = xd->mi[0];
    int                    mi_row     = xd->mi_row;
    int                    mi_col     = xd->mi_col;
    BLOCK_SIZE             bsize      = mi0org->sb_type[xd->tree_type == CHROMA_PART];

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);

        //single ref/list
        if (rf[1] == SV1_NONE_FRAME) {
            MvReferenceFrame frame_type = rf[0];
            uint8_t          list_idx   = get_list_idx(rf[0]);
            uint8_t          ref_idx    = get_ref_frame_idx(rf[0]);
            // Always consider the 2 closet ref frames (i.e. ref_idx=0) @ MVP cand generation
            if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, NRST_NEAR_GROUP), list_idx, ref_idx)) {
                continue;
            }

            uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);

            {
                assert(list_idx == 0 || list_idx == 1);

                int max_warp_ref_idx = xd->valid_num_warp_candidates[to_inject_ref_type2];
                for (int warp_ref_idx = 0; warp_ref_idx < max_warp_ref_idx; warp_ref_idx++) {
                    const int mvd_refs = ctx->wm_ctrls.warpmv_mvd_refs;
                    for (int mvd_flag = 0; mvd_flag < 1 + (warp_ref_idx < mvd_refs); mvd_flag++) {
                        ModeDecisionCandidate* cand = &cand_array[cand_idx];
                        cand->block_mi.mode         = SV1_NEARMV;
                        cand->block_mi.motion_mode  = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.use_intrabc  = 0;
                        cand->skip_mode_allowed     = false;
                        cand->block_mi.ref_frame[0] = rf[0];
                        cand->block_mi.ref_frame[1] = rf[1];

                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.num_proj_ref       = ctx->wm_sample_info[frame_type].num;

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        xd->mi[0]                       = &cand->mbmi;
                        cand->mbmi.mode                 = WARPMV;
                        cand->mbmi.motion_mode          = WARP_DELTA;
                        cand->mbmi.ref_frame[0]         = to_inject_ref_type2;
                        cand->mbmi.ref_frame[1]         = NONE_FRAME;
                        cand->mbmi.ref_mv_idx[0]        = 0;
                        cand->mbmi.ref_mv_idx[1]        = 0;
                        cand->mbmi.warpmv_with_mvd_flag = 0;
                        cand->mbmi.warp_inter_intra     = 0;

                        cand->mbmi.max_num_warp_candidates   = MAX_WARP_REF_CANDIDATES;
                        cand->mbmi.warp_ref_idx              = warp_ref_idx;
                        cand->mbmi.six_param_warp_model_flag = 0;
                        if (mvd_flag && !allow_warpmv_with_mvd_coding(cm, &cand->mbmi)) {
                            continue;
                        }
                        if (mvd_flag) {
                            cand->mbmi.warpmv_with_mvd_flag = 1;
                            cand->mbmi.max_mv_precision     = cm->features.fr_mv_precision;
                            cand->mbmi.pb_mv_precision      = cm->features.fr_mv_precision;
                            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        }
                        cand->mbmi.wm_params[0] =
                            xd->warp_param_stack[to_inject_ref_type2][cand->mbmi.warp_ref_idx].wm_params;
                        WarpedMotionParams* ref_warp_model = &cand->mbmi.wm_params[0];
                        cand->mbmi.mv[0]                   = get_mv_from_wrl(
                            xd,
                            ref_warp_model,
                            !cand->mbmi.warpmv_with_mvd_flag ? MV_PRECISION_ONE_EIGHTH_PEL : cand->mbmi.pb_mv_precision,
                            bsize,
                            xd->mi_col,
                            xd->mi_row);

                        if (!is_warp_candidate_inside_of_frame(cm, xd, cand->mbmi.mv[0])) {
                            continue;
                        }

                        Mv to_inj_mv; //we are getting the mv from the WRL model
                        to_inj_mv.x                 = cand->mbmi.mv[0].as_mv.col;
                        to_inj_mv.y                 = cand->mbmi.mv[0].as_mv.row;
                        cand->block_mi.mv[0].as_int = to_inj_mv.as_int;
                        //if (ctx->injected_mv_count == 0 ||
                        //     mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, frame_type) == false)
                        {
                            if (mvd_flag) {
                                cand->av2_pred_mv[0] = cand->mbmi.mv[0];

                                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                                struct buf_2d               src_struct;
                                if (!svt2_setup_subpel_ms_params(
                                        pcs, ctx, cand, &cand->av2_pred_mv[0].as_mv, bsize, &ms_params, &src_struct)) {
                                    cand->mbmi.warpmv_with_mvd_flag = 0;
                                    continue;
                                }
                                if (ctx->wm_ctrls.warpmv_mvd_fullpel) {
                                    int           seed_rate_mv = 0;
                                    struct buf_2d saved_pre    = xd->plane[0].pre[0];
                                    xd->plane[0].pre[0].buf    = saved_pre.buf0 +
                                        (ptrdiff_t)ctx->blk_org_y * saved_pre.stride + ctx->blk_org_x;
                                    av2_single_motion_search(
                                        cm,
                                        svt_get_avm_search_sites(
                                            ctx->av2_search_sites, &ctx->av2_search_sites_stride, src_struct.stride),
                                        ctx->av2x,
                                        bsize,
                                        0,
                                        &seed_rate_mv,
                                        WARPMV_MVD_SEARCH_RANGE,
                                        NULL,
                                        &cand->mbmi.mv[0],
                                        &cand->av2_pred_mv[0]);
                                    xd->plane[0].pre[0] = saved_pre;
                                }
                                if (!av2_refine_mv_for_base_param_warp_model(cm,
                                                                             xd,
                                                                             &cand->mbmi,
                                                                             &ms_params,
                                                                             ctx->wm_ctrls.warp_search_method,
                                                                             ctx->wm_ctrls.refinement_iterations)) {
                                    cand->mbmi.warpmv_with_mvd_flag = 0;
                                    continue;
                                }
                                to_inj_mv.x                 = cand->mbmi.mv[0].as_mv.col;
                                to_inj_mv.y                 = cand->mbmi.mv[0].as_mv.row;
                                cand->block_mi.mv[0].as_int = to_inj_mv.as_int;
                            } else {
                                av2_reduce_warp_model(ref_warp_model);
                                av2_get_shear_params(ref_warp_model, NULL);
                                ref_warp_model->invalid = 0;
                                av2_set_warp_translation(mi_row, mi_col, bsize, cand->mbmi.mv[0].as_mv, ref_warp_model);
                            }
                            assign_warpmv(cm, xd->submi, bsize, ref_warp_model, mi_row, mi_col, 0);

                            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                            xd->mi[0] = mi0org;
                            //ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                            //ctx->injected_ref_types[ctx->injected_mv_count]     = frame_type;
                            //++ctx->injected_mv_count;
                        }
                    }
                }
            }
        }
    }
    xd->mi[0] = mi0org;
    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

static void av2_inject_warp_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           uint32_t* candidate_total_cnt) {
    if (!ctx->wm_ctrls.warp_newmv) {
        return;
    }
    const uint32_t         me_sb_addr       = ctx->me_sb_addr;
    const uint32_t         me_block_offset  = ctx->me_block_offset;
    ModeDecisionCandidate* cand_array       = ctx->fast_cand_array;
    Mv                     best_pred_mv[2]  = {{{0}}, {{0}}};
    uint32_t               cand_total_cnt   = (*candidate_total_cnt);
    const MeSbResults*     me_results       = pcs->ppcs->pa_me_data->me_results[me_sb_addr];
    const uint8_t          total_me_cnt     = me_results->total_me_candidate_index[me_block_offset];
    const MeCandidate*     me_block_results = &me_results->me_candidate_array[ctx->me_cand_offset];

    AV2_COMMON*        cm     = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd     = &ctx->av2x->e_mbd;
    MB_MODE_INFO*      mi0org = xd->mi[0];
    int                mi_row = xd->mi_row;
    int                mi_col = xd->mi_col;
    BLOCK_SIZE         bsize  = mi0org->sb_type[xd->tree_type == CHROMA_PART];

    // Source pass 0 injects the PA-ME MVs, pass 1 the PME MVs
    const uint32_t num_mv_src = 2;
    for (uint32_t src_it = 0; src_it < (uint32_t)total_me_cnt * num_mv_src; ++src_it) {
        const uint32_t     mv_src               = src_it / total_me_cnt;
        const uint8_t      me_candidate_index   = (uint8_t)(src_it % total_me_cnt);
        const MeCandidate* me_block_results_ptr = &me_block_results[me_candidate_index];
        const uint8_t      inter_direction      = me_block_results_ptr->direction;
        const uint8_t      list0_ref_index      = me_block_results_ptr->ref_idx_l0;
        const uint8_t      list1_ref_index      = me_block_results_ptr->ref_idx_l1;

        if (inter_direction >= BI_PRED) {
            continue;
        }

        const uint8_t list_idx = inter_direction;
        const uint8_t ref_idx  = list_idx == REF_LIST_0 ? list0_ref_index : list1_ref_index;
        if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, PA_ME_GROUP), list_idx, ref_idx)) {
            continue;
        }

        Mv to_inj_mv;
        if (mv_src == 0) {
            to_inj_mv = ctx->sb_me_mv[list_idx][ref_idx];
        } else {
            if (!ctx->updated_enable_pme || !ctx->valid_pme_mv[list_idx][ref_idx]) {
                continue;
            }
            to_inj_mv = ctx->best_pme_mv[list_idx][ref_idx];
            if (to_inj_mv.as_int == ctx->sb_me_mv[list_idx][ref_idx].as_int) {
                continue;
            }
        }
        const uint8_t to_inject_ref_type  = svt_get_ref_frame_type(list_idx, ref_idx);
        const uint8_t to_inject_ref_type2 = svt2_get_ref_frame_type(list_idx, ref_idx);

        if (ctx->corrupted_mv_check && !is_valid_mv_diff(best_pred_mv, to_inj_mv, to_inj_mv, 0)) {
            continue;
        }

        if (ctx->wm_ctrls.warp_causal) {
            ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
            cand->block_mi.use_intrabc        = 0;
            cand->skip_mode_allowed           = false;
            cand->block_mi.mode               = SV1_NEWMV;
            cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
            cand->block_mi.ref_frame[0]       = to_inject_ref_type;
            cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
            cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
            cand->block_mi.is_interintra_used = 0;
            cand->block_mi.motion_mode        = SV1_WARPED_CAUSAL;

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            xd->mi[0] = &cand->mbmi;

            cand->mbmi.mode            = WARP_NEWMV;
            cand->mbmi.motion_mode     = WARP_CAUSAL;
            cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
            cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
            cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
            cand->mbmi.ref_frame[1]    = NONE_FRAME;

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
            cand->mbmi.ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, &cand->mbmi);

            int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand->mbmi);
            if ((allowed_motion_modes & (1 << WARP_CAUSAL))) {
                int pts0[SAMPLES_ARRAY_SIZE], pts_inref0[SAMPLES_ARRAY_SIZE];

                // Collect projection samples used in least squares approximation of
                // the warped motion parameters if WARP_CAUSAL is going to be searched.
                cand->mbmi.num_proj_ref[0] = av2_findSamples(cm, xd, pts0, pts_inref0, 0);
                if (cand->mbmi.num_proj_ref[0] == 0) { //CHKN to check
                    continue;
                }
                const int total_samples0   = cand->mbmi.num_proj_ref[0];
                cand->mbmi.num_proj_ref[1] = 0;

                cand->mbmi.wm_params[0].wmtype  = DEFAULT_WMTYPE;
                cand->mbmi.wm_params[1].wmtype  = DEFAULT_WMTYPE;
                cand->mbmi.wm_params[0].invalid = 1;
                cand->mbmi.wm_params[1].invalid = 1;

                int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                // make_mv_precision_compliant may shift mv[0], and the refinement below
                // evaluates wm_params[0] at mv[0], so project from the compliant MV.
                MV mv0 = cand->mbmi.mv[0].as_mv;

                const struct scale_factors* sf[2];
                sf[0] = 0; //get_ref_scale_factors(cm, cand->mbmi.ref_frame[0]);
                sf[1] = 0; //get_ref_scale_factors(cm, cand->mbmi.ref_frame[1]);

                if (cand->mbmi.num_proj_ref[0] > 0) {
                    av2_find_projection(cand->mbmi.num_proj_ref[0],
                                        pts0,
                                        pts_inref0,
                                        bsize,
                                        mv0,
                                        &cand->mbmi.wm_params[0],
                                        mi_row,
                                        mi_col,
                                        sf[0]);
                    cand->mbmi.wm_params[0].invalid = 0;
                }

                if (ctx->wm_ctrls.refinement_iterations > 0 && !cand->mbmi.wm_params[0].invalid &&
                    cand->mbmi.pb_mv_precision >= MV_PRECISION_ONE_PEL) {
                    SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                    struct buf_2d               src_struct;
                    if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct) &&
                        av2_is_subpelmv_in_range(&ms_params.mv_limits,
                                                 cand->mbmi.mv[0].as_mv)) { // Refine MV in a small range.
                        av2_refine_warped_mv(xd,
                                             cm,
                                             &ms_params,
                                             bsize,
                                             pts0,
                                             pts_inref0,
                                             total_samples0,
                                             0,
                                             ctx->wm_ctrls.warp_search_method,
                                             ctx->wm_ctrls.refinement_iterations);
                        cand->block_mi.mv[0].x = cand->mbmi.mv[0].as_mv.col;
                        cand->block_mi.mv[0].y = cand->mbmi.mv[0].as_mv.row;
                    }
                }

                if (!cand->mbmi.wm_params[0].invalid) {
                    assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                }
                INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
            }
        }

        if (ctx->wm_ctrls.warp_newmv_delta) {
            ModeDecisionCandidate* cand0       = &cand_array[cand_total_cnt];
            cand0->block_mi.use_intrabc        = 0;
            cand0->skip_mode_allowed           = false;
            cand0->block_mi.mode               = SV1_NEWMV;
            cand0->block_mi.mv[0].as_int       = to_inj_mv.as_int;
            cand0->block_mi.ref_frame[0]       = to_inject_ref_type;
            cand0->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
            cand0->pred_mv[0].as_int           = best_pred_mv[0].as_int;
            cand0->block_mi.is_interintra_used = 0;
            cand0->block_mi.motion_mode        = SV1_WARPED_CAUSAL;

            memcpy(&cand0->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            xd->mi[0] = &cand0->mbmi;

            cand0->mbmi.mode            = WARP_NEWMV;
            cand0->mbmi.motion_mode     = WARP_DELTA;
            cand0->mbmi.mv[0].as_mv.col = to_inj_mv.x;
            cand0->mbmi.mv[0].as_mv.row = to_inj_mv.y;
            cand0->mbmi.ref_frame[0]    = to_inject_ref_type2;
            cand0->mbmi.ref_frame[1]    = NONE_FRAME;
            cand0->mbmi.ref_mv_idx[0]   = 0; //av2_choose_best_mvref(ctx, &cand->mbmi, 0);

            int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand0->mbmi);
            if ((allowed_motion_modes & (1 << WARP_DELTA))) {
                const int ref_frame_type   = av2_ref_frame_type(cand0->mbmi.ref_frame);
                int       max_warp_ref_idx = xd->valid_num_warp_candidates[ref_frame_type];

                //int warp_ref_idx = min(1, max_warp_ref_idx-1); //TODO: try 0 and 1
                //int warp_precision_idx =0; //TODO:try 0 and 1
                for (int warp_ref_idx = 0; warp_ref_idx < max_warp_ref_idx; warp_ref_idx++) {
                    for (int warp_precision_idx = 0; warp_precision_idx < NUM_WARP_PRECISION_MODES;
                         warp_precision_idx++) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mode               = SV1_NEWMV;
                        cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                        cand->block_mi.ref_frame[0]       = to_inject_ref_type;
                        cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
                        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.motion_mode        = SV1_WARPED_CAUSAL;

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        xd->mi[0] = &cand->mbmi;

                        cand->mbmi.mode            = WARP_NEWMV;
                        cand->mbmi.motion_mode     = WARP_DELTA;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                        cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
                        cand->mbmi.ref_frame[1]    = NONE_FRAME;

                        cand->mbmi.motion_mode               = WARP_DELTA;
                        cand->mbmi.warp_ref_idx              = warp_ref_idx;
                        cand->mbmi.max_num_warp_candidates   = MAX_WARP_REF_CANDIDATES;
                        cand->mbmi.warpmv_with_mvd_flag      = 0;
                        cand->mbmi.warp_inter_intra          = 0;
                        cand->mbmi.six_param_warp_model_flag = 0;
                        cand->mbmi.warp_precision_idx        = warp_precision_idx;
                        if (cand->mbmi.warp_precision_idx && !allow_warp_parameter_signaling(cm, &cand->mbmi)) {
                            continue;
                        }

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        cand->mbmi.ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, &cand->mbmi);

                        int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                        make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                        int valid = 0;

                        if (!allow_warp_parameter_signaling(cm, &cand->mbmi)) {
                            if (cand->mbmi.warp_precision_idx) {
                                continue;
                            }
                            // Default parameters are not searched if the delta is not
                            // signalled
                            if (xd->warp_param_stack[ref_frame_type][cand->mbmi.warp_ref_idx].proj_type ==
                                PROJ_DEFAULT) {
                                continue;
                            }

                            SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                            struct buf_2d               src_struct;
                            if (svt2_setup_subpel_ms_params(
                                    pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct)) {
                                valid = av2_refine_mv_for_base_param_warp_model(cm,
                                                                                xd,
                                                                                &cand->mbmi,
                                                                                //const MB_MODE_INFO_EXT *mbmi_ext,
                                                                                &ms_params,
                                                                                ctx->wm_ctrls.warp_search_method,
                                                                                ctx->wm_ctrls.refinement_iterations);
                            }
                        } else {
                            cand->mbmi.six_param_warp_model_flag = ctx->wm_ctrls.six_param_warp_delta
                                ? get_default_six_param_flag(cm, &cand->mbmi)
                                : 0;

                            SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                            //av2_make_default_subpel_ms_params(&ms_params, cpi, x, bsize,
                            //                           mvref.as_mv,
                            //                           cand->mbmi.pb_mv_precision, 0, NULL);
                            struct buf_2d src_struct;
                            if (svt2_setup_subpel_ms_params(
                                    pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct)) {
                                valid = av2_pick_warp_delta(
                                    cm,
                                    xd,
                                    &cand->mbmi,
                                    &ms_params,
                                    &ctx->md_rate_est_ctx->mode_costs, /*&prev_best_models,*/
                                    xd->warp_param_stack[av2_ref_frame_type(cand->mbmi.ref_frame)]);
                            }
                        }

                        if (!valid) {
                            continue;
                        }

                        assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                        xd->mi[0] = mi0org;
                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    }
                }
            }
        }

        if (ctx->wm_ctrls.warp_extend) {
            ModeDecisionCandidate* cand0       = &cand_array[cand_total_cnt];
            cand0->block_mi.use_intrabc        = 0;
            cand0->skip_mode_allowed           = false;
            cand0->block_mi.mode               = SV1_NEWMV;
            cand0->block_mi.mv[0].as_int       = to_inj_mv.as_int;
            cand0->block_mi.ref_frame[0]       = to_inject_ref_type;
            cand0->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
            cand0->pred_mv[0].as_int           = best_pred_mv[0].as_int;
            cand0->block_mi.is_interintra_used = 0;
            cand0->block_mi.motion_mode        = SV1_WARPED_CAUSAL;

            memcpy(&cand0->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            xd->mi[0] = &cand0->mbmi;

            cand0->mbmi.mode            = WARP_NEWMV;
            cand0->mbmi.motion_mode     = WARP_EXTEND;
            cand0->mbmi.mv[0].as_mv.col = to_inj_mv.x;
            cand0->mbmi.mv[0].as_mv.row = to_inj_mv.y;
            cand0->mbmi.ref_frame[0]    = to_inject_ref_type2;
            cand0->mbmi.ref_frame[1]    = NONE_FRAME;
            cand0->mbmi.ref_mv_idx[0]   = 0; //av2_choose_best_mvref(ctx, &cand->mbmi, 0);

            int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand0->mbmi);
            if ((allowed_motion_modes & (1 << WARP_EXTEND))) {
                ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                cand->block_mi.use_intrabc        = 0;
                cand->skip_mode_allowed           = false;
                cand->block_mi.mode               = SV1_NEWMV;
                cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                cand->block_mi.ref_frame[0]       = to_inject_ref_type;
                cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
                cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                cand->block_mi.is_interintra_used = 0;
                cand->block_mi.motion_mode        = SV1_WARPED_CAUSAL;

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                MB_MODE_INFO* mbmi = &cand->mbmi;
                xd->mi[0]          = &cand->mbmi;

                cand->mbmi.mode            = WARP_NEWMV;
                cand->mbmi.motion_mode     = WARP_EXTEND;
                cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                cand->mbmi.ref_frame[0]    = to_inject_ref_type2;
                cand->mbmi.ref_frame[1]    = NONE_FRAME;

                cand->mbmi.motion_mode               = WARP_EXTEND;
                cand->mbmi.warp_ref_idx              = NOT_USED_VALUE;
                cand->mbmi.max_num_warp_candidates   = MAX_WARP_REF_CANDIDATES;
                cand->mbmi.warpmv_with_mvd_flag      = 0;
                cand->mbmi.warp_inter_intra          = 0;
                cand->mbmi.six_param_warp_model_flag = 0;
                cand->mbmi.warp_precision_idx        = 0;

                cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, &cand->mbmi);

                int_mv mvref = xd->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                if (cand->mbmi.pb_mv_precision < MV_PRECISION_ONE_PEL) {
                    // Don't bother with warp modes for MV precisions >1px
                    continue;
                }

                CANDIDATE_MV* neighbor = &xd->ref_mv_stack[mbmi->ref_frame[0]][mbmi->ref_mv_idx[0]];
                POSITION      base_pos = {0, 0};
                if (!get_extend_base_pos(cm, xd, mbmi, neighbor->row_offset, neighbor->col_offset, &base_pos)) {
                    continue;
                }
                const MB_MODE_INFO* neighbor_mi = xd->mi[base_pos.row * xd->mi_stride + base_pos.col];

                assert(!is_tip_ref_frame(neighbor_mi->ref_frame[0]));

                assert(mbmi->mode == WARP_NEWMV);

                bool neighbor_is_above = xd->up_available && (base_pos.row == -1 && base_pos.col >= 0);

                WarpedMotionParams neighbor_params;
                av2_get_neighbor_warp_model(cm, xd, neighbor_mi, &neighbor_params);

                const int_mv                ref_mv    = mvref; //av2_get_ref_mv(x, 0);
                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                //   av2_make_default_subpel_ms_params(&ms_params, cpi, x, bsize,
                //                                     &ref_mv.as_mv,
                //                                     mbmi->pb_mv_precision, 0, NULL);
                struct buf_2d src_struct;
                if (!svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct)) {
                    continue;
                }
                const SubpelMvLimits* mv_limits = &ms_params.mv_limits;

                // Note: The warp filter is only able to accept small deviations
                // from the identity transform, up to 1/4 pel of shift per
                // pixel. Especially for small blocks, it is likely that the
                // motion vector estimated by the newmv search will be too
                // distant from the neighbor's motion vectors for the warp
                // filter to be applied. However, we don't want to give up the
                // benefits of a good initial MV in the cases where a suitable
                // one has already been found.
                //
                // To get the best of both worlds, we run an initial test to see
                // if the motion vector found by newmv search gives a valid
                // motion model. If so, we use that as the starting point for
                // refinement. Otherwise, we use the MV which is predicted by
                // the neighbor's warp model
                // TODO(rachelbarker): Do we need this logic?

                // Backup initial motion vector and resulting warp params
                int_mv             mv0 = mbmi->mv[0];
                WarpedMotionParams wm_params0;
                if (!av2_extend_warp_model(neighbor_is_above,
                                           bsize,
                                           &mbmi->mv[0].as_mv,
                                           mi_row,
                                           mi_col,
                                           &neighbor_params,
                                           &wm_params0,
                                           NULL /* get_ref_scale_factors_const(cm, mbmi->ref_frame[0]) */
                                           )) {
                    // NEWMV search produced a valid model
                    mbmi->wm_params[0] = wm_params0;
                } else {
                    // NEWMV search did not produce a valid model, so fall back to
                    // starting with the motion vector predicted by the neighbor's
                    // warp model (if any)
                    mbmi->mv[0] = get_warp_motion_vector(
                        xd, &neighbor_params, mbmi->pb_mv_precision, bsize, mi_col, mi_row);

                    if (mbmi->pb_mv_precision >= MV_PRECISION_HALF_PEL) {
                        FULLPEL_MV tmp_full_mv   = get_fullmv_from_mv(&mbmi->mv[0].as_mv);
                        MV         tmp_sub_mv    = get_mv_from_fullmv(&tmp_full_mv);
                        MV         sub_mv_offset = {0, 0};
                        get_phase_from_mv(ref_mv.as_mv, &sub_mv_offset, mbmi->pb_mv_precision);
                        mbmi->mv[0].as_mv.col = tmp_sub_mv.col + sub_mv_offset.col;
                        mbmi->mv[0].as_mv.row = tmp_sub_mv.row + sub_mv_offset.row;
                    }
                    // Check that the prediction is in range
                    if (!av2_is_subpelmv_in_range(mv_limits, mbmi->mv[0].as_mv)) {
                        continue;
                    }

                    // Regenerate model with this new MV
                    //
                    // Note: This should be very close to the neighbor's warp
                    // model, but may be slightly different due to rounding. So it
                    // may be invalid even if the neighbor's warp model is valid.
                    // Because an exact copy will already have been tried using
                    // the NEARMV mode, we can just detect an invalid model and
                    // bail out.
                    //
                    // TODO(rachelbarker): Is it worth trying to search anyway in
                    // this case, in order to try to find a valid model?
                    if (av2_extend_warp_model(neighbor_is_above,
                                              bsize,
                                              &mbmi->mv[0].as_mv,
                                              mi_row,
                                              mi_col,
                                              &neighbor_params,
                                              &mbmi->wm_params[0],
                                              NULL /* get_ref_scale_factors_const(cm, mbmi->ref_frame[0]) */
                                              )) {
                        continue;
                    }
                }

                // Check that the prediction is in range
                if (!av2_is_subpelmv_in_range(mv_limits, mbmi->mv[0].as_mv)) {
                    continue;
                }

                // Refine motion vector. The final choice of MV and warp model
                // are stored directly into `mbmi`
                av2_refine_mv_for_warp_extend(cm,
                                              xd,
                                              &ms_params,
                                              neighbor_is_above,
                                              bsize,
                                              &neighbor_params,
                                              ctx->wm_ctrls.warp_search_method,
                                              ctx->wm_ctrls.refinement_iterations);

                // If we changed the MV, update costs
                if (mv0.as_int != mbmi->mv[0].as_int) {
                    // Keep the refined MV and WM parameters.
                    // tmp_rate_mv = av2_mv_bit_cost(
                    //     &mbmi->mv[0].as_mv, &ref_mv.as_mv, mbmi->pb_mv_precision,
                    //     &x->mv_costs, MV_COST_WEIGHT,
                    //     ms_params.mv_cost_params.is_adaptive_mvd);
                    // tmp_rate2 = rate2_nocoeff - rate_mv0 + tmp_rate_mv;
                } else {
                    // Restore the old MV and WM parameters.
                    mbmi->mv[0]        = mv0;
                    mbmi->wm_params[0] = wm_params0;
                }
                cand->block_mi.mv[0].x = cand->mbmi.mv[0].as_mv.col;
                cand->block_mi.mv[0].y = cand->mbmi.mv[0].as_mv.row;

                assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                xd->mi[0] = mi0org;
                INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
            }
        }
    }
    *candidate_total_cnt = cand_total_cnt;
    xd->mi[0]            = mi0org;
}

static void av2_unipred_3x3_candidates_injection(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                 uint32_t* candidate_total_cnt) {
    uint32_t               cand_total_cnt          = (*candidate_total_cnt);
    AV2_COMMON* const      cm                      = pcs->ppcs->av2_cm;
    const uint8_t          allow_high_precision_mv = cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL;
    MeSbResults*           me_results              = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    const uint8_t          total_me_cnt            = me_results->total_me_candidate_index[ctx->me_block_offset];
    const MeCandidate*     me_block_results        = &me_results->me_candidate_array[ctx->me_cand_offset];
    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    MACROBLOCK* const      x                       = ctx->av2x;
    MACROBLOCKD* const     xd2                     = &x->e_mbd;

    for (uint8_t me_candidate_index = 0; me_candidate_index < total_me_cnt; ++me_candidate_index) {
        const MeCandidate* me_block_results_ptr = &me_block_results[me_candidate_index];
        const uint8_t      inter_direction      = me_block_results_ptr->direction;
        const uint8_t      list0_ref_index      = me_block_results_ptr->ref_idx_l0;
        const uint8_t      list1_ref_index      = me_block_results_ptr->ref_idx_l1;
        if (inter_direction == BI_PRED) {
            continue;
        }
        assert(inter_direction == 0 || inter_direction == 1);
        const uint8_t list_idx = inter_direction;
        const uint8_t ref_idx  = list_idx == REF_LIST_0 ? list0_ref_index : list1_ref_index;
        if (!svt_aom_is_valid_unipred_ref(ctx, MIN(TOT_INTER_GROUP - 1, UNI_3x3_GROUP), list_idx, ref_idx)) {
            continue;
        }
        for (int unipred_index = 0; unipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++unipred_index) {
            if (ctx->unipred3x3_injection >= 2) {
                if (allow_refinement_flag[unipred_index] == 0) {
                    continue;
                }
            }
            Mv to_inj_mv = ctx->sb_me_mv[list_idx][ref_idx];
            to_inj_mv.x += (bipred_3x3_x_pos[unipred_index] << !allow_high_precision_mv);
            to_inj_mv.y += (bipred_3x3_y_pos[unipred_index] << !allow_high_precision_mv);
            const uint8_t    to_inject_ref_type = svt_get_ref_frame_type(list_idx, ref_idx);
            MvReferenceFrame rf[2]              = {to_inject_ref_type, SV1_NONE_FRAME};
            if ((ctx->injected_mv_count == 0 ||
                 mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, to_inject_ref_type) == false)) {
                Mv best_pred_mv[2] = {{{0}}, {{0}}};

                if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv, to_inj_mv, 0)) {
                    ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                    cand->block_mi.use_intrabc        = 0;
                    cand->skip_mode_allowed           = false;
                    cand->block_mi.mode               = SV1_NEWMV;
                    cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                    cand->block_mi.is_interintra_used = 0;
                    cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                    cand->block_mi.ref_frame[0]       = rf[0];
                    cand->block_mi.ref_frame[1]       = rf[1];
                    cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                    cand->block_mi.num_proj_ref       = ctx->wm_sample_info[to_inject_ref_type].num;

                    // Set AV2 mbmi on the primary candidate inline.
                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.mode            = NEWMV;
                    cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                    cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                    cand->mbmi.ref_frame[0]    = svt2_get_ref_frame_type(list_idx, ref_idx);
                    cand->mbmi.ref_frame[1]    = NONE_FRAME;
                    cand->mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(ctx, &cand->mbmi, 0);
                    int_mv mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                    cand->av2_pred_mv[0].as_mv  = mvref.as_mv;
                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
    }

    (*candidate_total_cnt) = cand_total_cnt;
}

static void av2_bipred_3x3_candidates_injection(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                uint32_t* candidate_total_cnt) {
    uint32_t               cand_total_cnt          = (*candidate_total_cnt);
    AV2_COMMON* const      cm                      = pcs->ppcs->av2_cm;
    const uint8_t          allow_high_precision_mv = cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL;
    const MeSbResults*     me_results              = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    const uint8_t          total_me_cnt            = me_results->total_me_candidate_index[ctx->me_block_offset];
    const MeCandidate*     me_block_results        = &me_results->me_candidate_array[ctx->me_cand_offset];
    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    Mv                     best_pred_mv[2]         = {{{0}}, {{0}}};
    MACROBLOCK* const      x                       = ctx->av2x;
    MACROBLOCKD* const     xd2                     = &x->e_mbd;

    for (uint8_t me_candidate_index = 0; me_candidate_index < total_me_cnt; ++me_candidate_index) {
        const MeCandidate* me_block_results_ptr = &me_block_results[me_candidate_index];
        const uint8_t      inter_direction      = me_block_results_ptr->direction;
        const uint8_t      list0_ref_index      = me_block_results_ptr->ref_idx_l0;
        const uint8_t      list1_ref_index      = me_block_results_ptr->ref_idx_l1;
        if (inter_direction < BI_PRED) {
            continue;
        }
        assert(inter_direction == BI_PRED);

        const uint8_t ref0_list = me_block_results_ptr->ref0_list;
        const uint8_t ref1_list = me_block_results_ptr->ref1_list;

        //avoid non allowed ref combinations
        if ((ref0_list == 0 && list0_ref_index > 2) || (ref0_list == 1 && ref1_list == 1)) {
            continue;
        }

        if (!is_valid_bipred_ref(ctx, BI_3x3_GROUP, ref0_list, list0_ref_index, ref1_list, list1_ref_index)) {
            continue;
        }

        int8_t best_list = -1;
        // 64-bit: (cost0 - cost1) * 100 can overflow int
        int64_t diff = ((int64_t)ctx->post_subpel_me_mv_cost[ref0_list][list0_ref_index] -
                        (int64_t)ctx->post_subpel_me_mv_cost[ref1_list][list1_ref_index]) *
            100;

        if (ctx->bipred3x3_ctrls.use_l0_l1_dev != (uint8_t)~0) {
            if (llabs(diff) > ((int64_t)ctx->bipred3x3_ctrls.use_l0_l1_dev *
                               (int)ctx->post_subpel_me_mv_cost[ref0_list][list0_ref_index])) {
                return;
            }
        }

        if (ctx->bipred3x3_ctrls.use_best_list) {
            best_list = ref0_list;
            if (diff > 0) {
                best_list = ref1_list;
            }
        }

        MvReferenceFrame rf[2]              = {svt_get_ref_frame_type(ref0_list, list0_ref_index),
                                               svt_get_ref_frame_type(ref1_list, list1_ref_index)};
        const uint8_t    to_inject_ref_type = av1_ref_frame_type(rf);
        if (best_list == -1 || best_list == ref0_list) {
            // (Best_L0, 8 Best_L1 neighbors)
            for (uint32_t bipred_index = 0; bipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++bipred_index) {
                if (!ctx->bipred3x3_ctrls.search_diag) {
                    if (allow_refinement_flag[bipred_index] == 0) {
                        continue;
                    }
                }
                Mv to_inj_mv0 = ctx->sb_me_mv[ref0_list][list0_ref_index];
                Mv to_inj_mv1 = ctx->sb_me_mv[ref1_list][list1_ref_index];
                to_inj_mv1.x += (bipred_3x3_x_pos[bipred_index] * (1 << !allow_high_precision_mv));
                to_inj_mv1.y += (bipred_3x3_y_pos[bipred_index] * (1 << !allow_high_precision_mv));
                if ((ctx->injected_mv_count == 0 ||
                     mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, to_inject_ref_type) == false)) {
                    if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv0, to_inj_mv1, 1)) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.mode               = SV1_NEW_NEWMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                        cand->pred_mv[1].as_int           = best_pred_mv[1].as_int;
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        // Set AV2 mbmi on the primary candidate inline.
                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode            = NEW_NEWMV;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv0.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv0.y;
                        cand->mbmi.mv[1].as_mv.col = to_inj_mv1.x;
                        cand->mbmi.mv[1].as_mv.row = to_inj_mv1.y;
                        cand->mbmi.ref_frame[0]    = svt2_get_ref_frame_type(ref0_list, list0_ref_index);
                        cand->mbmi.ref_frame[1]    = svt2_get_ref_frame_type(ref1_list, list1_ref_index);
                        cand->mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(ctx, &cand->mbmi, 0);
                        cand->mbmi.ref_mv_idx[1]   = 0;
                        int_mv mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[0].as_mv  = mvref.as_mv;
                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        make_mv_precision_compliant(&cand->mbmi, mvref, 0);
                        mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[1]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[1].as_mv = mvref.as_mv;
                        make_mv_precision_compliant(&cand->mbmi, mvref, 1);
                        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                        cand->mbmi.comp_group_idx       = 0;

                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        }
        if (best_list == -1 || best_list == ref1_list) {
            // (8 Best_L0 neighbors, Best_L1)
            for (uint32_t bipred_index = 0; bipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++bipred_index) {
                if (!ctx->bipred3x3_ctrls.search_diag) {
                    if (allow_refinement_flag[bipred_index] == 0) {
                        continue;
                    }
                }
                Mv to_inj_mv0 = ctx->sb_me_mv[ref0_list][list0_ref_index];
                to_inj_mv0.x += (bipred_3x3_x_pos[bipred_index] * (1 << !allow_high_precision_mv));
                to_inj_mv0.y += (bipred_3x3_y_pos[bipred_index] * (1 << !allow_high_precision_mv));
                Mv to_inj_mv1 = ctx->sb_me_mv[ref1_list][list1_ref_index];
                if ((ctx->injected_mv_count == 0 ||
                     mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, to_inject_ref_type) == false)) {
                    if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv0, to_inj_mv1, 1)) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.mode               = SV1_NEW_NEWMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                        cand->pred_mv[1].as_int           = best_pred_mv[1].as_int;
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        // Set AV2 mbmi on the primary candidate inline.
                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode            = NEW_NEWMV;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv0.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv0.y;
                        cand->mbmi.mv[1].as_mv.col = to_inj_mv1.x;
                        cand->mbmi.mv[1].as_mv.row = to_inj_mv1.y;
                        cand->mbmi.ref_frame[0]    = svt2_get_ref_frame_type(ref0_list, list0_ref_index);
                        cand->mbmi.ref_frame[1]    = svt2_get_ref_frame_type(ref1_list, list1_ref_index);
                        cand->mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(ctx, &cand->mbmi, 0);
                        cand->mbmi.ref_mv_idx[1]   = 0;
                        int_mv mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[0].as_mv  = mvref.as_mv;
                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        make_mv_precision_compliant(&cand->mbmi, mvref, 0);
                        mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[1]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[1].as_mv = mvref.as_mv;
                        make_mv_precision_compliant(&cand->mbmi, mvref, 1);
                        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                        cand->mbmi.comp_group_idx       = 0;

                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        }
    }

    (*candidate_total_cnt) = cand_total_cnt;
}

static void av2_inject_pme_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* candidate_total_cnt,
                                      const bool allow_bipred) {
    ModeDecisionCandidate* cand_array      = ctx->fast_cand_array;
    Mv                     best_pred_mv[2] = {{{0}}, {{0}}};
    uint32_t               cand_total_cnt  = (*candidate_total_cnt);
    MACROBLOCK* const      x               = ctx->av2x;
    MACROBLOCKD* const     xd2             = &x->e_mbd;

    for (uint32_t ref_it = 0; ref_it < ctx->tot_ref_frame_types; ++ref_it) {
        MvReferenceFrame ref_pair = ctx->ref_frame_type_arr[ref_it];
        MvReferenceFrame rf[2];
        av1_set_ref_frame(rf, ref_pair);

        // single ref/list
        if (rf[1] == SV1_NONE_FRAME) {
            MvReferenceFrame frame_type = rf[0];
            uint8_t          list_idx   = get_list_idx(rf[0]);
            uint8_t          ref_idx    = get_ref_frame_idx(rf[0]);

            if (ctx->valid_pme_mv[list_idx][ref_idx]) {
                Mv to_inj_mv = ctx->best_pme_mv[list_idx][ref_idx];
                if ((ctx->injected_mv_count == 0 ||
                     mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, frame_type) == false)) {
                    if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv, to_inj_mv, 0)) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mode               = SV1_NEWMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.mv[0].as_int       = to_inj_mv.as_int;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                        cand->block_mi.num_proj_ref       = ctx->wm_sample_info[frame_type].num;

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode            = NEWMV;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                        cand->mbmi.ref_frame[0]    = svt2_get_ref_frame_type(list_idx, ref_idx);
                        cand->mbmi.ref_frame[1]    = NONE_FRAME;
                        cand->mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(ctx, &cand->mbmi, 0);

                        int_mv mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = frame_type;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        } else if (allow_bipred) {
            uint8_t ref_idx_0  = get_ref_frame_idx(rf[0]);
            uint8_t ref_idx_1  = get_ref_frame_idx(rf[1]);
            uint8_t list_idx_0 = get_list_idx(rf[0]);
            uint8_t list_idx_1 = get_list_idx(rf[1]);

            //avoid non allowed ref combinations
            if ((list_idx_0 == 0 && ref_idx_0 > 2) || (list_idx_0 == 1 && list_idx_1 == 1)) {
                continue;
            }

            if (ctx->valid_pme_mv[list_idx_0][ref_idx_0] && ctx->valid_pme_mv[list_idx_1][ref_idx_1]) {
                Mv            to_inj_mv0         = ctx->best_pme_mv[list_idx_0][ref_idx_0];
                Mv            to_inj_mv1         = ctx->best_pme_mv[list_idx_1][ref_idx_1];
                const uint8_t to_inject_ref_type = av1_ref_frame_type((const MvReferenceFrame[]){
                    svt_get_ref_frame_type(list_idx_0, ref_idx_0),
                    svt_get_ref_frame_type(list_idx_1, ref_idx_1),
                });
                if ((ctx->injected_mv_count == 0 ||
                     mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, to_inject_ref_type) == false)) {
                    if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, to_inj_mv0, to_inj_mv1, 1)) {
                        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
                        cand->block_mi.use_intrabc        = 0;
                        cand->skip_mode_allowed           = false;
                        cand->block_mi.mv[0].as_int       = to_inj_mv0.as_int;
                        cand->block_mi.mv[1].as_int       = to_inj_mv1.as_int;
                        cand->block_mi.mode               = SV1_NEW_NEWMV;
                        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
                        cand->block_mi.is_interintra_used = 0;
                        cand->block_mi.ref_frame[0]       = rf[0];
                        cand->block_mi.ref_frame[1]       = rf[1];
                        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
                        cand->pred_mv[1].as_int           = best_pred_mv[1].as_int;
                        determine_compound_mode(pcs, ctx, cand, MD_COMP_AVG);

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.mode            = NEW_NEWMV;
                        cand->mbmi.mv[0].as_mv.col = to_inj_mv0.x;
                        cand->mbmi.mv[0].as_mv.row = to_inj_mv0.y;
                        cand->mbmi.mv[1].as_mv.col = to_inj_mv1.x;
                        cand->mbmi.mv[1].as_mv.row = to_inj_mv1.y;
                        cand->mbmi.ref_frame[0]    = svt2_get_ref_frame_type(list_idx_0, ref_idx_0);
                        cand->mbmi.ref_frame[1]    = svt2_get_ref_frame_type(list_idx_1, ref_idx_1);
                        cand->mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(ctx, &cand->mbmi, 0);
                        cand->mbmi.ref_mv_idx[1]   = 0;

                        int_mv mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[0]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[0].as_mv = mvref.as_mv;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        make_mv_precision_compliant(&cand->mbmi, mvref, 0);

                        mvref = xd2->ref_mv_stack[cand->mbmi.ref_frame[1]][cand->mbmi.ref_mv_idx[0]].this_mv;
                        cand->av2_pred_mv[1].as_mv = mvref.as_mv;
                        make_mv_precision_compliant(&cand->mbmi, mvref, 1);
                        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                        cand->mbmi.comp_group_idx       = 0;

                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = to_inject_ref_type;
                        ++ctx->injected_mv_count;
                    }
                }
            }
        }
    }
    (*candidate_total_cnt) = cand_total_cnt;
}

static const TxType g_intra_mode_to_tx_type[SV1_INTRA_MODES] = {
    DCT_DCT, // DC
    ADST_DCT, // V
    DCT_ADST, // H
    DCT_DCT, // D45
    ADST_ADST, // D135
    ADST_DCT, // D117
    DCT_ADST, // D153
    DCT_ADST, // D207
    ADST_DCT, // D63
    ADST_ADST, // SMOOTH
    ADST_DCT, // SMOOTH_V
    DCT_ADST, // SMOOTH_H
    ADST_ADST, // PAETH
};

static INLINE TxType SV1_intra_mode_to_tx_type(PredictionMode pred_mode, UvPredictionMode pred_mode_uv,
                                               PlaneType plane_type) {
    const PredictionMode mode = (plane_type == PLANE_TYPE_Y) ? pred_mode : SV1_get_uv_mode(pred_mode_uv);
    assert(mode < SV1_INTRA_MODES);
    return g_intra_mode_to_tx_type[mode];
}

/* For intra prediction, the chroma transform type may not follow the luma type.
This function will return the intra chroma TX type to be used, which is based on TX size and chroma mode.
Refer to section 5.11.40 of the AV1 spec (compute_tx_type). */
TxType svt_aom_get_intra_uv_tx_type(UvPredictionMode pred_mode_uv, TxSize tx_size, int32_t reduced_tx_set) {
    if (SV1_txsize_sqr_up_map[tx_size] > SV1_TX_32X32) {
        return DCT_DCT;
    }

    // In intra mode, uv planes don't share the same prediction mode as y
    // plane, so the tx_type should not be shared. Pass SV1_DC_PRED as luma mode because the argument
    // will not be used.
    TxType tx_type = SV1_intra_mode_to_tx_type(SV1_DC_PRED, pred_mode_uv, PLANE_TYPE_UV);
    assert(tx_type < TX_TYPES);
    const SV1_TxSetType tx_set_type = get_ext_tx_set_type(tx_size, /*is_inter*/ 0, reduced_tx_set);
    return !av1_ext_tx_used[tx_set_type][tx_type] ? DCT_DCT : tx_type;
}

static INLINE int mv_check_bounds(const MvLimits* mv_limits, const Mv* mv) {
    return GET_MV_RAWPEL(mv->y) < mv_limits->row_min || GET_MV_RAWPEL(mv->y) > mv_limits->row_max ||
        GET_MV_RAWPEL(mv->x) < mv_limits->col_min || GET_MV_RAWPEL(mv->x) > mv_limits->col_max;
}

/*
Picks the RD-best DRL predictor index for an already-found integer BV, so the BV can be signalled as
(drl_idx + MVD) instead of an absolute vector. The picker is AVM's av2_pick_ref_bv (mcomp2.c); it expects
its inputs on a FULLPEL_MOTION_SEARCH_PARAMS rather than as arguments, so this function packs the few fields
AVM reads into a minimal params struct, runs the search, and returns its result:
  1. point the params at the AVM handles (x / xd / cm) and the block position (mi_row, mi_col);
  2. copy the current (zone, direction) search window into params->mv_limits so AVM's in-range test matches the decoder;
  3. set the DRL candidate count and seed the IBC mv-cost model (integer precision, is_ibc);
  4. run av2_pick_ref_bv over the ref-BV stack; it writes intrabc_drl_idx / ref_bv for the best in-range entry;
  5. return that RD cost with the chosen drl_idx / ref_bv, or INT_MAX (nothing written) when no entry is in range, so the caller skips this BV.
*/
static int ibc_pick_ref_bv(ModeDecisionContext* ctx, const AV2_COMMON* av2cm, MACROBLOCK* av2x,
                           const IntraBcContext* ibc_ctx, int mi_row, int mi_col, int ref_bv_cnt, int max_drl_bits,
                           const MV* dv_ref_mv, const Mv* fullpel_mv, uint8_t* out_drl, int_mv* out_refbv) {
    MACROBLOCKD* const      xd                    = &av2x->e_mbd;
    MB_MODE_INFO*           mbmi                  = xd->mi[0];
    const MvSubpelPrecision saved_pb_mv_precision = mbmi->pb_mv_precision;
    const uint8_t           saved_intrabc_mode    = mbmi->intrabc_mode;
    const uint8_t           saved_intrabc_drl_idx = mbmi->intrabc_drl_idx;
    const int_mv            saved_ref_bv          = mbmi->ref_bv;

    mbmi->pb_mv_precision = MV_PRECISION_ONE_PEL;

    FULLPEL_MOTION_SEARCH_PARAMS ms_params;
    memset(&ms_params, 0, sizeof(ms_params));
    ms_params.x          = av2x;
    ms_params.xd         = xd;
    ms_params.cm         = av2cm;
    ms_params.mi_row     = mi_row;
    ms_params.mi_col     = mi_col;
    ms_params.ref_bv_cnt = ref_bv_cnt;
    // TODO: The following are different structs that happen to have the same entries
    memcpy(&ms_params.mv_limits, &ibc_ctx->mv_limits, sizeof(ms_params.mv_limits));
    init_mv_cost_params(&ms_params.mv_cost_params,
                        &ctx->md_rate_est_ctx->mv_costs,
                        0 /*is_adaptive_mvd*/,
                        dv_ref_mv,
                        MV_PRECISION_ONE_PEL,
                        1 /*is_ibc*/);

    FULLPEL_MV bmv      = {(MV_COMP_DATA_TYPE)fullpel_mv->y, (MV_COMP_DATA_TYPE)fullpel_mv->x};
    const int  drl_cost = av2_pick_ref_bv(&bmv, max_drl_bits, &ms_params);

    int result = INT_MAX;
    if (drl_cost != INT_MAX) {
        *out_drl   = (uint8_t)mbmi->intrabc_drl_idx;
        *out_refbv = mbmi->ref_bv;
        result     = drl_cost;
    }
    mbmi->pb_mv_precision = saved_pb_mv_precision;
    mbmi->intrabc_mode    = saved_intrabc_mode;
    mbmi->intrabc_drl_idx = saved_intrabc_drl_idx;
    mbmi->ref_bv          = saved_ref_bv;
    return result;
}

/*
Refines an already-found integer BV to sub-pixel (QTR-pel) and picks that refined BV's DRL predictor,
so a between-pixel copy can be signalled when it matches better. The refine and pick are AVM's
(av2_refine_low_precision_intraBC_dv + av2_pick_ref_bv_subpel); AVM expects its inputs on params/xd
rather than as arguments, so this function prepares the floor, runs the two AVM calls, and returns the result:
  1. copy the current (zone, direction) search window into the fullpel + sub-pel params;
  2. seed the IBC mv-cost model and the sub-pel search params at QTR precision;
  3. start MV = the integer BV as 1/8-pel, lowered to QTR (AVM's precision contract);
  4. run av2_refine_low_precision_intraBC_dv (reads av2x's 16-bit IBC-reference buffers wired by intra_bc_search); INT_MAX -> no sub-pel BV -> return 0;
  5. run av2_pick_ref_bv_subpel for the refined BV; INT_MAX -> no in-range DRL entry -> return 0;
  6. on success, write out_bv (1/8-pel) / out_drl / out_refbv and return 1.
*/
static int ibc_pick_subpel_candidate(ModeDecisionContext* ctx, const AV2_COMMON* av2cm, MACROBLOCK* av2x,
                                     const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize_av2,
                                     int ref_bv_cnt, int max_drl_bits, const MV* dv_ref_mv, const Mv* fullpel_mv,
                                     MV* out_bv, uint8_t* out_drl, int_mv* out_refbv) {
    MACROBLOCKD* const xd   = &av2x->e_mbd;
    MB_MODE_INFO*      mbmi = xd->mi[0];
    mbmi->pb_mv_precision   = MV_PRECISION_QTR_PEL; // PW: why qtr_pel? normative?

    FullMvLimits zone;
    memcpy(&zone, &ibc_ctx->mv_limits, sizeof(zone));

    FULLPEL_MOTION_SEARCH_PARAMS ms_params;
    memset(&ms_params, 0, sizeof(ms_params));
    ms_params.x          = av2x;
    ms_params.xd         = xd;
    ms_params.cm         = av2cm;
    ms_params.mi_row     = mi_row;
    ms_params.mi_col     = mi_col;
    ms_params.ref_bv_cnt = ref_bv_cnt;
    ms_params.mv_limits  = zone;
    init_mv_cost_params(&ms_params.mv_cost_params,
                        &ctx->md_rate_est_ctx->mv_costs,
                        0 /*is_adaptive_mvd*/,
                        dv_ref_mv,
                        MV_PRECISION_QTR_PEL,
                        1 /*is_ibc*/);

    SUBPEL_MOTION_SEARCH_PARAMS subpel_ms_params;
    av2_make_default_subpel_ms_params(
        &subpel_ms_params, av2cm, av2x, bsize_av2, dv_ref_mv, MV_PRECISION_QTR_PEL, 1 /*is_ibc_cost*/, NULL);
    av2_set_subpel_mv_search_range(&subpel_ms_params.mv_limits, &zone, dv_ref_mv, MV_PRECISION_QTR_PEL);

    MV start_mv = {(MV_COMP_DATA_TYPE)GET_MV_SUBPEL(fullpel_mv->y), (MV_COMP_DATA_TYPE)GET_MV_SUBPEL(fullpel_mv->x)};
    lower_mv_precision(&start_mv, MV_PRECISION_QTR_PEL);

    MV           best_mv          = start_mv;
    int          refine_dist      = 0;
    unsigned int refine_sse       = 0;
    FullMvLimits refine_fp_limits = zone;
    int          subpel_err       = av2_refine_low_precision_intraBC_dv(
        xd, av2cm, &subpel_ms_params, start_mv, &best_mv, &refine_dist, &refine_sse, &refine_fp_limits, bsize_av2);
    if (subpel_err == INT_MAX) {
        return 0;
    }

    const int drl_cost = av2_pick_ref_bv_subpel(
        av2cm, &ctx->md_rate_est_ctx->mv_costs, bsize_av2, best_mv, max_drl_bits, &ms_params);
    if (drl_cost == INT_MAX) {
        return 0;
    }

    *out_bv    = best_mv;
    *out_drl   = (uint8_t)mbmi->intrabc_drl_idx;
    *out_refbv = mbmi->ref_bv;
    return 1;
}

// Appends the sub-pel (QTR-pel) variant of an integer BV via ibc_pick_subpel_candidate, only when
// sub-pel is active, the candidate list has room, and the refined BV differs from the integer one.
static void ibc_try_emit_subpel(ModeDecisionContext* ctx, const AV2_COMMON* av2cm, MACROBLOCK* av2x,
                                const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize_av2,
                                int ref_bv_cnt, int max_drl_bits, int prec_active, const MV* dv_ref_mv,
                                const Mv* fullpel_mv, Mv* dv_cand, uint8_t* drl_cand, int_mv* refbv_cand,
                                uint8_t* prec_cand, uint8_t* num_dv_cand) {
    if (!prec_active || *num_dv_cand >= 8) {
        return;
    }
    MV      sub_bv    = {0, 0};
    uint8_t sub_drl   = 0;
    int_mv  sub_refbv = {0};
    if (!ibc_pick_subpel_candidate(ctx,
                                   av2cm,
                                   av2x,
                                   ibc_ctx,
                                   mi_row,
                                   mi_col,
                                   bsize_av2,
                                   ref_bv_cnt,
                                   max_drl_bits,
                                   dv_ref_mv,
                                   fullpel_mv,
                                   &sub_bv,
                                   &sub_drl,
                                   &sub_refbv)) {
        return;
    }

    if (sub_bv.col == GET_MV_SUBPEL(fullpel_mv->x) && sub_bv.row == GET_MV_SUBPEL(fullpel_mv->y)) {
        return;
    }
    dv_cand[*num_dv_cand].x  = (int16_t)sub_bv.col;
    dv_cand[*num_dv_cand].y  = (int16_t)sub_bv.row;
    drl_cand[*num_dv_cand]   = sub_drl;
    refbv_cand[*num_dv_cand] = sub_refbv;
    prec_cand[*num_dv_cand]  = MV_PRECISION_QTR_PEL;
    (*num_dv_cand)++;
}

// Emit a found integer BV as a candidate: pick its DRL predictor (skip if none in range), append the
// integer candidate, then also try its QTR-pel sub-pel variant.
static void ibc_emit_candidate(ModeDecisionContext* ctx, const AV2_COMMON* av2cm, MACROBLOCK* av2x,
                               const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize_av2,
                               int ref_bv_cnt, int max_drl_bits, int prec_active, const MV* dv_ref_mv,
                               const Mv* fullpel_bv, Mv* dv_cand, uint8_t* drl_cand, int_mv* refbv_cand,
                               uint8_t* prec_cand, uint8_t* num_dv_cand) {
    if (ibc_pick_ref_bv(ctx,
                        av2cm,
                        av2x,
                        ibc_ctx,
                        mi_row,
                        mi_col,
                        ref_bv_cnt,
                        max_drl_bits,
                        dv_ref_mv,
                        fullpel_bv,
                        &drl_cand[*num_dv_cand],
                        &refbv_cand[*num_dv_cand]) == INT_MAX) {
        return;
    }
    dv_cand[*num_dv_cand].x = (int16_t)(fullpel_bv->x * 8);
    dv_cand[*num_dv_cand].y = (int16_t)(fullpel_bv->y * 8);
    prec_cand[*num_dv_cand] = MV_PRECISION_ONE_PEL;
    (*num_dv_cand)++;
    ibc_try_emit_subpel(ctx,
                        av2cm,
                        av2x,
                        ibc_ctx,
                        mi_row,
                        mi_col,
                        bsize_av2,
                        ref_bv_cnt,
                        max_drl_bits,
                        prec_active,
                        dv_ref_mv,
                        fullpel_bv,
                        dv_cand,
                        drl_cand,
                        refbv_cand,
                        prec_cand,
                        num_dv_cand);
}

/*
IntraBC search: find the block vectors (BVs) that copy this block from an already-coded region of the
current frame, and return them (with their DRL predictor + precision) for MD to turn into candidates.
AVM signals a BV as (DRL predictor index + MVD), so for each BV found we also pick its predictor and,
when enabled, a sub-pel refinement. SVT's hash / full-pixel kernels do the searching; the AVM functions
build the predictor stack and enforce decoder-exact legality:
  1. set up the SVT search context (cost model, full-frame MV limits, hash scratch) and the AVM handles;
  2. build the DRL predictor stack (av2_find_mv_refs) and pick dv_ref exactly as the decoder will
     (av2_find_best_ref_mv_from_stack, fallback svt_aom_find_ref_dv);
  3. wire the search reference buffers: the current frame (source) for the hash/full-pel search, and the
     16-bit recon mirror at the block origin for the AVM sub-pel refine;
  4. loop the AVM search zones (GLOBAL / LOCAL) across directions (above / left), computing each zone's BV window;
  5. per zone: hash-search for an exact copy; if none, fall back to the full-pixel SAD search and validate
     the result with the decoder-exact av2_is_dv_valid;
  6. for each valid BV, pick its RD-best DRL predictor and emit it as an integer candidate plus, when
     sub-pel is enabled, a QTR-pel refinement (ibc_emit_candidate -> ibc_pick_ref_bv / ibc_try_emit_subpel);
  7. free the hash scratch.
*/
static void intra_bc_search(PictureControlSet* pcs, ModeDecisionContext* ctx, const SequenceControlSet* scs,
                            BlkStruct* blk_ptr, Mv* dv_cand, uint8_t* num_dv_cand, uint8_t* drl_cand,
                            int_mv* refbv_cand, uint8_t* prec_cand) {
    // (1) Search setup: block geometry + frame handles.
    BlockSize bsize = ctx->blk_geom->bsize;
    assert(bsize < SV1_BLOCK_SIZES_ALL);
    FrameHeader*           frm_hdr    = &pcs->ppcs->frm_hdr;
    const Av1Common* const cm         = pcs->ppcs->av1_cm;
    const int              num_planes = 3;
    MacroBlockD*           xd         = blk_ptr->av1xd;
    const SV1_TileInfo*    tile       = &xd->tile;
    const int              mi_row     = -xd->mb_to_top_edge / (8 * MI_SIZE);
    const int              mi_col     = -xd->mb_to_left_edge / (8 * MI_SIZE);
    const int              w          = SV1_block_size_wide[bsize];
    const int              h          = SV1_block_size_high[bsize];
    const int              sb_row     = mi_row >> scs->seq_header.sb_size_log2;
    const int              sb_col     = mi_col >> scs->seq_header.sb_size_log2;
    const int              mi_width   = SV1_mi_size_wide[bsize];
    const int              mi_height  = SV1_mi_size_high[bsize];

    // (1) Search setup: SVT search context - state, cost model, full-frame MV limits, hash scratch.
    IntraBcContext  ibc_ctx_st;
    IntraBcContext* ibc_ctx     = &ibc_ctx_st;
    uint32_t        full_lambda = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    svt_memcpy(&ibc_ctx->crc_calculator, &pcs->crc_calculator, sizeof(pcs->crc_calculator));
    ibc_ctx->approx_inter_rate = ctx->approx_inter_rate;
    ibc_ctx->xd                = blk_ptr->av1xd;
    ibc_ctx->nmv_vec_cost      = NULL;
    ibc_ctx->mv_cost_stack     = NULL;
    ibc_ctx->sadperbit16       = svt_aom_get_sad_per_bit(frm_hdr->quantization_params.base_q_idx, 0);
    ibc_ctx->errorperbit       = full_lambda >> RD_EPB_SHIFT;
    ibc_ctx->errorperbit += (ibc_ctx->errorperbit == 0);
    ibc_ctx->mv_limits.row_min = -(((mi_row + mi_height) * MI_SIZE) + AOM_INTERP_EXTEND);
    ibc_ctx->mv_limits.col_min = -(((mi_col + mi_width) * MI_SIZE) + AOM_INTERP_EXTEND);
    ibc_ctx->mv_limits.row_max = (cm->mi_rows - mi_row) * MI_SIZE + AOM_INTERP_EXTEND;
    ibc_ctx->mv_limits.col_max = (cm->mi_cols - mi_col) * MI_SIZE + AOM_INTERP_EXTEND;
    for (int i = 0; i < 2; i++) {
        SVT_MALLOC_ARRAY_NO_CHECK(ibc_ctx->hash_value_buffer[i], AOM_BUFFER_SIZE_FOR_BLOCK_HASH);
    }

    // (1) Search setup: AVM handles.
    MACROBLOCK* const  av2x    = ctx->av2x;
    MACROBLOCKD* const av2xd   = &av2x->e_mbd;
    MB_MODE_INFO*      av2mbmi = av2xd->mi[0];
    const AV2_COMMON*  av2cm   = pcs->ppcs->av2_cm;
    MB_MODE_INFO_EXT   mbmi_ext;

    // (2) Build the DRL predictor stack, then pick dv_ref exactly as the decoder will.
    // (chroma-base set so av2_is_dv_valid's chroma-edge check uses the real position, not a stale 0.)
    av2mbmi->chroma_ref_info.mi_row_chroma_base = mi_row;
    av2mbmi->chroma_ref_info.mi_col_chroma_base = mi_col;

    av2mbmi->use_intrabc[av2xd->tree_type == CHROMA_PART] = 1;
    av2_find_mv_refs(av2cm,
                     av2xd,
                     av2mbmi,
                     INTRA_FRAME,
                     mbmi_ext.ref_mv_count,
                     av2xd->ref_mv_stack,
                     av2xd->weight,
                     NULL,
                     mbmi_ext.global_mvs,
                     NULL,
                     0,
                     NULL);
    av2mbmi->use_intrabc[av2xd->tree_type == CHROMA_PART] = 0;
    av2_copy_usable_ref_mv_stack_and_weight(av2xd, &mbmi_ext, INTRA_FRAME);

    Mv dv_ref;
    dv_ref.as_int = av2_find_best_ref_mv_from_stack(&mbmi_ext, av2mbmi, INTRA_FRAME, av2mbmi->pb_mv_precision).as_int;
    if (dv_ref.as_int == SV1_INVALID_MV) {
        dv_ref.as_int = 0;
    }
    if (dv_ref.as_int == 0) {
        svt_aom_find_ref_dv(&dv_ref, tile, scs->seq_header.sb_mi_size, mi_row, mi_col);
    }

    assert((dv_ref.x & 7) == 0);
    assert((dv_ref.y & 7) == 0);
    ctx->ref_mv_stack[SV1_INTRA_FRAME][0].this_mv = dv_ref;

    const int ibc_ref_bv_cnt   = mbmi_ext.ref_mv_count[INTRA_FRAME];
    const int ibc_max_drl_bits = av2cm->features.max_bvp_drl_bits;
    const MV  dv_ref_mv        = {(MV_COMP_DATA_TYPE)dv_ref.y, (MV_COMP_DATA_TYPE)dv_ref.x};

    const int        ibc_prec_active = is_intraBC_bv_precision_active(av2cm, 0 /*intrabc_mode*/);
    const BLOCK_SIZE ibc_bsize_av2   = av1_to_av2_bsize[bsize];

    // (3) Wire the search reference buffers: current frame (source) for the hash/full-pel search.
    Yv12BufferConfig cur_buf;
    svt_aom_link_eb_to_aom_buffer_desc_8bit(pcs->ppcs->enhanced_pic, &cur_buf);
    struct Buf2D yv12_mb[MAX_PLANES];
    svt_av2_setup_pred_block(bsize, yv12_mb, &cur_buf, mi_row, mi_col);
    for (int i = 0; i < num_planes; ++i) {
        ibc_ctx->xdplane[i].pre[0] = yv12_mb[i];
    }

    ibc_ctx->plane[0].src = ibc_ctx->xdplane[0].pre[0];

    // (3) Bind the 16-bit reconstruction mirror at the block origin as the reference for the AVM sub-pel refinement.
    uint16_t *mir_y = NULL, *mir_u = NULL, *mir_v = NULL;
    int       mys = 0, mus = 0, mvs = 0, mw = 0, mh = 0;
    svt_aom_ibc_get_recon_ref16(pcs, ctx, &mir_y, &mir_u, &mir_v, &mys, &mus, &mvs, &mw, &mh);
    PictureBufferDesc* ibc_in16 = pcs->input_frame16bit;
    if (ibc_in16) {
        const uint32_t            ibc_org = (ctx->blk_org_y) * ibc_in16->y_stride + (ctx->blk_org_x);
        struct macroblockd_plane* av2pd   = &av2x->e_mbd.plane[0];
        uint16_t*                 ref_y   = mir_y ? mir_y : (uint16_t*)ibc_in16->y_buffer;
        const int                 ref_ys  = mir_y ? mys : (int)ibc_in16->y_stride;
        const int                 ref_w   = mir_y ? mw : (int)ibc_in16->width;
        const int                 ref_h   = mir_y ? mh : (int)ibc_in16->height;
        av2pd->pre[0].buf0                = ref_y;
        av2pd->pre[0].buf                 = ref_y + (size_t)ctx->blk_org_y * ref_ys + ctx->blk_org_x;
        av2pd->pre[0].stride              = ref_ys;
        av2pd->pre[0].width               = ref_w;
        av2pd->pre[0].height              = ref_h;
        av2pd->pre[0].crop_width          = ref_w;
        av2pd->pre[0].crop_height         = ref_h;
        av2x->plane[0].src.buf0           = (uint16_t*)ibc_in16->y_buffer;
        av2x->plane[0].src.buf            = ((uint16_t*)ibc_in16->y_buffer) + ibc_org;
        av2x->plane[0].src.stride         = (int)ibc_in16->y_stride;
        av2x->plane[0].src.width          = (int)ibc_in16->width;
        av2x->plane[0].src.height         = (int)ibc_in16->height;
        av2x->plane[0].src.crop_width     = (int)ibc_in16->width;
        av2x->plane[0].src.crop_height    = (int)ibc_in16->height;
    }

    // (4) Loop the AVM search zones (GLOBAL / LOCAL) across directions (above / left); each pass sets its BV window.
    enum IntrabcMotionDirection max_dir = IBC_MOTION_DIRECTIONS;

    int ibc_loop_start = (frame_is_intra_only(av2cm) && av2cm->features.allow_global_intrabc) ? 0 : 1;
    int ibc_loop_end   = av2cm->features.allow_local_intrabc ? 2 : 1;
    if (ibc_loop_start >= ibc_loop_end) {
        ibc_loop_start = 0;
        ibc_loop_end   = 1;
    }
    for (int ibc_loop = ibc_loop_start; ibc_loop < ibc_loop_end; ++ibc_loop) {
        for (enum IntrabcMotionDirection dir = IBC_MOTION_ABOVE; dir < max_dir; ++dir) {
            const MvLimits tmp_mv_limits = ibc_ctx->mv_limits;

            if (ibc_loop == 0) {
                switch (dir) {
                case IBC_MOTION_ABOVE:
                    ibc_ctx->mv_limits.col_min = (tile->mi_col_start - mi_col) * MI_SIZE;
                    ibc_ctx->mv_limits.col_max = (tile->mi_col_end - mi_col) * MI_SIZE - w;
                    ibc_ctx->mv_limits.row_min = (tile->mi_row_start - mi_row) * MI_SIZE;
                    ibc_ctx->mv_limits.row_max = (sb_row * scs->seq_header.sb_mi_size - mi_row) * MI_SIZE - h;
                    break;
                case IBC_MOTION_LEFT: {
                    ibc_ctx->mv_limits.col_min = (tile->mi_col_start - mi_col) * MI_SIZE;
                    ibc_ctx->mv_limits.col_max = (sb_col * scs->seq_header.sb_mi_size - mi_col) * MI_SIZE - w;
                    ibc_ctx->mv_limits.row_min = (tile->mi_row_start - mi_row) * MI_SIZE;
                    int bottom_coded_mi_edge   = AOMMIN((sb_row + 1) * scs->seq_header.sb_mi_size, tile->mi_row_end);
                    ibc_ctx->mv_limits.row_max = (bottom_coded_mi_edge - mi_row) * MI_SIZE - h;
                    break;
                }
                default:
                    assert(0);
                }
            } else {
                const int mib         = scs->seq_header.sb_mi_size;
                const int mib_log2    = scs->seq_header.sb_size_log2;
                const int num_left_sb = (INTRABC_BUFFER_NUM * (1 << (2 * INTRABC_BUFFER_SIZE_LOG2)) +
                                         (1 << (2 * (mib_log2 + MI_SIZE_LOG2))) - 1) >>
                    (2 * (mib_log2 + MI_SIZE_LOG2));
                const int num_left_active_sb   = num_left_sb;
                const int left_coded_mi_edge   = AOMMAX((sb_col - num_left_active_sb) * mib, tile->mi_col_start);
                const int right_coded_mi_edge  = AOMMIN((sb_col + 1) * mib, tile->mi_col_end);
                const int up_coded_mi_edge     = AOMMAX(sb_row * mib, tile->mi_row_start);
                const int bottom_coded_mi_edge = AOMMIN((sb_row + 1) * mib, tile->mi_row_end);
                switch (dir) {
                case IBC_MOTION_ABOVE:
                    ibc_ctx->mv_limits.col_min = (left_coded_mi_edge - mi_col) * MI_SIZE;
                    ibc_ctx->mv_limits.col_max = (right_coded_mi_edge - mi_col) * MI_SIZE - w;
                    ibc_ctx->mv_limits.row_min = (up_coded_mi_edge - mi_row) * MI_SIZE;
                    ibc_ctx->mv_limits.row_max = -h;
                    break;
                case IBC_MOTION_LEFT:
                    ibc_ctx->mv_limits.col_min = (left_coded_mi_edge - mi_col) * MI_SIZE;
                    ibc_ctx->mv_limits.col_max = -w;
                    ibc_ctx->mv_limits.row_min = (up_coded_mi_edge - mi_row) * MI_SIZE;
                    ibc_ctx->mv_limits.row_max = (bottom_coded_mi_edge - mi_row) * MI_SIZE - h;
                    break;
                default:
                    assert(0);
                }
            }
            svt_aom_assert_err(ibc_ctx->mv_limits.col_min >= tmp_mv_limits.col_min,
                               "IBC mv_limits col_min out of range");
            svt_aom_assert_err(ibc_ctx->mv_limits.col_max <= tmp_mv_limits.col_max,
                               "IBC mv_limits col_max out of range");
            svt_aom_assert_err(ibc_ctx->mv_limits.row_min >= tmp_mv_limits.row_min,
                               "IBC mv_limits row_min out of range");
            svt_aom_assert_err(ibc_ctx->mv_limits.row_max <= tmp_mv_limits.row_max,
                               "IBC mv_limits row_max out of range");

            svt_av2_set_mv_search_range(&ibc_ctx->mv_limits, &dv_ref);

            if (ibc_ctx->mv_limits.col_max < ibc_ctx->mv_limits.col_min ||
                ibc_ctx->mv_limits.row_max < ibc_ctx->mv_limits.row_min) {
                ibc_ctx->mv_limits = tmp_mv_limits;
                continue;
            }
            Mv mvp_full = dv_ref;
            mvp_full.x >>= 3;
            mvp_full.y >>= 3;
            ibc_ctx->best_mv.as_int = 0;

            // (5) Per zone: hash-search for an exact copy; if none, fall back to the full-pixel SAD search.
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[bsize];

            int best_hash_cost = INT_MAX;
            Mv  best_hash_mv   = {{0, 0}};

            svt_av2_intrabc_hash_search(pcs,
                                        ibc_ctx,
                                        bsize,
                                        mi_col * MI_SIZE,
                                        mi_row * MI_SIZE,
                                        &dv_ref,
                                        1 /*intra*/,
                                        fn_ptr,
                                        &best_hash_cost,
                                        &best_hash_mv,
                                        av2cm,
                                        av2xd);

            if (best_hash_cost < INT_MAX) {
                // (6) Valid BV -> pick its RD-best DRL predictor and emit integer (+ sub-pel) candidate.
                ibc_emit_candidate(ctx,
                                   av2cm,
                                   av2x,
                                   ibc_ctx,
                                   mi_row,
                                   mi_col,
                                   ibc_bsize_av2,
                                   ibc_ref_bv_cnt,
                                   ibc_max_drl_bits,
                                   ibc_prec_active,
                                   &dv_ref_mv,
                                   &best_hash_mv,
                                   dv_cand,
                                   drl_cand,
                                   refbv_cand,
                                   prec_cand,
                                   num_dv_cand);
                ibc_ctx->best_mv = best_hash_mv;
            } else {
                svt_av2_full_pixel_search(pcs, ibc_ctx, bsize, &mvp_full, 0, ibc_ctx->sadperbit16, NULL, &dv_ref);

                Mv dv = {{ibc_ctx->best_mv.x * 8, ibc_ctx->best_mv.y * 8}};

                const MV dv_av2 = {(MV_COMP_DATA_TYPE)dv.y, (MV_COMP_DATA_TYPE)dv.x};
                if (!mv_check_bounds(&ibc_ctx->mv_limits, &dv) &&
                    av2_is_dv_valid(
                        dv_av2, av2cm, av2xd, mi_row, mi_col, av1_to_av2_bsize[bsize], av2cm->mib_size_log2)) {
                    const Mv fullpel_mv = {{ibc_ctx->best_mv.x, ibc_ctx->best_mv.y}};
                    ibc_emit_candidate(ctx,
                                       av2cm,
                                       av2x,
                                       ibc_ctx,
                                       mi_row,
                                       mi_col,
                                       ibc_bsize_av2,
                                       ibc_ref_bv_cnt,
                                       ibc_max_drl_bits,
                                       ibc_prec_active,
                                       &dv_ref_mv,
                                       &fullpel_mv,
                                       dv_cand,
                                       drl_cand,
                                       refbv_cand,
                                       prec_cand,
                                       num_dv_cand);
                }
            }

            ibc_ctx->mv_limits = tmp_mv_limits;
        }
    }

    // (7) Free the hash scratch.
    for (int i = 0; i < 2; i++) {
        SVT_FREE_ARRAY(ibc_ctx->hash_value_buffer[i]);
    }
}

/*
Turn each block vector found by intra_bc_search into an MD candidate. Per BV: fill the SVT candidate
template (DC_PRED / INTRA_FRAME / the BV + its DRL predictor), then mirror it into cand->mbmi (the AVM
struct the entropy coder reads) with the IBC fields (use_intrabc, ref_bv, drl_idx, precision). When
morph/BAWP is allowed and the BV is valid for it, also emit a second candidate with morph_pred=1; MD
then RD-picks among them.
*/
static void inject_intra_bc_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, const SequenceControlSet* scs,
                                       BlkStruct* blk_ptr, uint32_t* cand_cnt) {
    Mv      dv_cand[8];
    uint8_t num_dv_cand   = 0;
    uint8_t drl_cand[8]   = {0};
    int_mv  refbv_cand[8] = {{0}};
    uint8_t prec_cand[8]  = {0};

    intra_bc_search(pcs, ctx, scs, blk_ptr, dv_cand, &num_dv_cand, drl_cand, refbv_cand, prec_cand);

    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;

    const AV2_COMMON* const av2cm     = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      av2xd     = &ctx->av2x->e_mbd;
    MacroBlockD* const      xd_sv     = blk_ptr->av1xd;
    const int               mi_row    = -xd_sv->mb_to_top_edge / (8 * MI_SIZE);
    const int               mi_col    = -xd_sv->mb_to_left_edge / (8 * MI_SIZE);
    const BLOCK_SIZE        bsize_av2 = av1_to_av2_bsize[ctx->blk_geom->bsize];

    for (uint32_t dv_i = 0; dv_i < num_dv_cand; dv_i++) {
        ModeDecisionCandidate* cand               = &cand_array[*cand_cnt];
        cand->block_mi.use_intrabc                = 1;
        cand->block_mi.angle_delta[PLANE_TYPE_Y]  = 0;
        cand->block_mi.angle_delta[PLANE_TYPE_UV] = 0;
        cand->block_mi.uv_mode                    = UV_DC_PRED;
        cand->block_mi.cfl_alpha_signs            = 0;
        cand->block_mi.cfl_alpha_idx              = 0;
        cand->transform_type[0]                   = DCT_DCT;
        cand->transform_type_uv                   = DCT_DCT;
        cand->block_mi.ref_frame[0]               = SV1_INTRA_FRAME;
        cand->block_mi.ref_frame[1]               = SV1_NONE_FRAME;
        cand->block_mi.mode                       = SV1_DC_PRED;
        cand->block_mi.motion_mode                = SV1_SIMPLE_TRANSLATION;
        cand->block_mi.is_interintra_used         = 0;
        cand->skip_mode_allowed                   = false;
        cand->block_mi.mv[0].as_int               = dv_cand[dv_i].as_int;
        cand->pred_mv[0].as_int                   = refbv_cand[dv_i].as_int;
        cand->block_mi.interp_filters             = av1_broadcast_interp_filter(BILINEAR);

        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
        cand->mbmi.use_intrabc[PLANE_TYPE_Y]  = 1;
        cand->mbmi.use_intrabc[PLANE_TYPE_UV] = 1;
        cand->mbmi.mode                       = DC_PRED;
        cand->mbmi.uv_mode                    = UV_DC_PRED;
        cand->mbmi.ref_frame[0]               = INTRA_FRAME;
        cand->mbmi.ref_frame[1]               = NONE_FRAME;
        cand->mbmi.motion_mode                = SIMPLE_TRANSLATION;
        cand->mbmi.mv[0].as_mv.row            = (MV_COMP_DATA_TYPE)dv_cand[dv_i].y;
        cand->mbmi.mv[0].as_mv.col            = (MV_COMP_DATA_TYPE)dv_cand[dv_i].x;
        cand->mbmi.ref_bv.as_int              = refbv_cand[dv_i].as_int;
        cand->mbmi.intrabc_drl_idx            = drl_cand[dv_i];
        cand->mbmi.intrabc_mode               = 0;
        cand->mbmi.pb_mv_precision            = prec_cand[dv_i];
        cand->mbmi.morph_pred                 = 0;
        INC_MD_CAND_CNT((*cand_cnt), pcs->ppcs->max_can_count);

        if (av2_allow_intrabc_morph_pred(av2cm)) {
            const MV bv_mv = {(MV_COMP_DATA_TYPE)dv_cand[dv_i].y, (MV_COMP_DATA_TYPE)dv_cand[dv_i].x};
            if (is_bv_valid_for_morph(bv_mv, av2cm, av2xd, mi_row, mi_col, bsize_av2)) {
                ModeDecisionCandidate* mcand = &cand_array[*cand_cnt];
                *mcand                       = *cand;
                mcand->mbmi.morph_pred       = 1;
                INC_MD_CAND_CNT((*cand_cnt), pcs->ppcs->max_can_count);
            }
        }
    }
}

static void inject_intra_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, const bool dc_cand_only_flag,
                                    uint32_t* candidate_total_cnt) {
    // TODO: properly wire dc_cand_only_flag
    UNUSED(dc_cand_only_flag);
    uint32_t               cand_total_cnt = *candidate_total_cnt;
    ModeDecisionCandidate* cand_array     = ctx->fast_cand_array;
    ModeDecisionCandidate* cand           = &cand_array[cand_total_cnt];

    // Some mbmi partitioning-related fields are set in set_offsets(). Those bsize settings
    // are the same for all candidates of this block, so they must be copied/updated for
    // every candidate. They include mbmi.sb_type[PLANE_TYPE_Y], mbmi.sb_type[PLANE_TYPE_UV],
    // and mbmi.chroma_ref_info.bsize_base. More may be updated/added in the future.
    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
    cand->mbmi.ref_frame[0] = INTRA_FRAME;
    cand->mbmi.ref_frame[1] = NONE_FRAME;
    cand->mbmi.skip_txfm[0] = 0;
    cand->mbmi.skip_txfm[1] = 0;
    cand->mbmi.skip_mode    = 0;

    // Set generic fields in the AV1 struct for all intra candidates
    cand->skip_mode_allowed                   = false;
    cand->block_mi.mode                       = 0;
    cand->block_mi.use_intrabc                = 0;
    cand->block_mi.angle_delta[PLANE_TYPE_Y]  = 0;
    cand->block_mi.uv_mode                    = 0;
    cand->block_mi.angle_delta[PLANE_TYPE_UV] = 0;
    cand->block_mi.cfl_alpha_signs            = 0;
    cand->block_mi.cfl_alpha_idx              = 0;
    cand->transform_type[0]                   = DCT_DCT;
    cand->transform_type_uv                   = DCT_DCT;
    cand->block_mi.ref_frame[0]               = SV1_INTRA_FRAME;
    cand->block_mi.ref_frame[1]               = SV1_NONE_FRAME;
    cand->block_mi.motion_mode                = SV1_SIMPLE_TRANSLATION;
    cand->block_mi.is_interintra_used         = 0;

    MB_MODE_INFO mbmi = cand_array[0].mbmi;
    MACROBLOCKD* xd   = &ctx->av2x->e_mbd;
    get_y_intra_mode_set(&mbmi, xd);
    get_uv_intra_mode_set(&mbmi);
    for (int mode_idx = INTRA_MODE_START; mode_idx < LUMA_MODE_COUNT; ++mode_idx) {
        mbmi.y_mode_idx               = mode_idx;
        mbmi.joint_y_mode_delta_angle = mbmi.y_intra_mode_list[mode_idx];
        // the below function changes the mbmi->mode based on the mode_idx
        av2_set_y_mode_and_delta_angle(mbmi.joint_y_mode_delta_angle, &mbmi);
        get_uv_intra_mode_set(&mbmi);

        if (mbmi.mode == DC_PRED) {
            cand_array[cand_total_cnt]                               = cand_array[0];
            cand_array[cand_total_cnt].mbmi.y_mode_idx               = mbmi.y_mode_idx;
            cand_array[cand_total_cnt].mbmi.joint_y_mode_delta_angle = mbmi.joint_y_mode_delta_angle;
            cand_array[cand_total_cnt].mbmi.mode                     = DC_PRED;
            cand_array[cand_total_cnt].mbmi.uv_mode                  = UV_DC_PRED;
            cand_array[cand_total_cnt].mbmi.uv_mode_idx              = get_uv_mode_idx_from_intra_list(
                mbmi.uv_intra_mode_list, cand_array[cand_total_cnt].mbmi.uv_mode);
            cand_array[cand_total_cnt].mbmi.tx_partition_type[0] = TX_PARTITION_NONE;
            cand_array[cand_total_cnt].mbmi.mrl_index            = 0;
            cand_array[cand_total_cnt].mbmi.multi_line_mrl       = 0;
            INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
        } else if (mbmi.mode >= SMOOTH_PRED && mbmi.mode <= ctx->intra_ctrls.intra_mode_end) {
            cand_array[cand_total_cnt]                               = cand_array[0];
            cand_array[cand_total_cnt].mbmi.y_mode_idx               = mbmi.y_mode_idx;
            cand_array[cand_total_cnt].mbmi.joint_y_mode_delta_angle = mbmi.joint_y_mode_delta_angle;
            cand_array[cand_total_cnt].mbmi.mode                     = mbmi.mode;
            // uv_mode is only actually coded/read for chroma-reference blocks. For a
            // has_uv=false (non-chroma-ref, e.g. narrow-luma-only) block, forcing UV_DC_PRED
            // (rather than mirroring the luma mode) keeps this candidate's committed mbmi
            // consistent with what a decoder derives for such a position (never signaled,
            // stays at its default) - otherwise the leaked non-default uv_mode is read back as
            // neighbor context (e.g. by get_cfl_ctx()) by later blocks, desyncing encoder and
            // decoder CDF context selection.
            cand_array[cand_total_cnt].mbmi.uv_mode     = ctx->has_uv ? (UV_PREDICTION_MODE)mbmi.mode : UV_DC_PRED;
            cand_array[cand_total_cnt].mbmi.uv_mode_idx = get_uv_mode_idx_from_intra_list(
                mbmi.uv_intra_mode_list, cand_array[cand_total_cnt].mbmi.uv_mode);
            cand_array[cand_total_cnt].mbmi.tx_partition_type[0] = TX_PARTITION_NONE;
            cand_array[cand_total_cnt].mbmi.mrl_index            = 0;
            cand_array[cand_total_cnt].mbmi.multi_line_mrl       = 0;
            INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
        } else if (av2_is_directional_mode(mbmi.mode)) {
            cand_array[cand_total_cnt]                               = cand_array[0];
            cand_array[cand_total_cnt].mbmi.y_mode_idx               = mbmi.y_mode_idx;
            cand_array[cand_total_cnt].mbmi.joint_y_mode_delta_angle = mbmi.joint_y_mode_delta_angle;
            cand_array[cand_total_cnt].mbmi.mode                     = mbmi.mode;
            // See comment above (SMOOTH_PRED branch) - same has_uv gating applies here.
            cand_array[cand_total_cnt].mbmi.uv_mode     = ctx->has_uv ? (UV_PREDICTION_MODE)mbmi.mode : UV_DC_PRED;
            cand_array[cand_total_cnt].mbmi.uv_mode_idx = get_uv_mode_idx_from_intra_list(
                mbmi.uv_intra_mode_list, cand_array[cand_total_cnt].mbmi.uv_mode);
            cand_array[cand_total_cnt].mbmi.tx_partition_type[0]       = TX_PARTITION_NONE;
            cand_array[cand_total_cnt].mbmi.angle_delta[PLANE_TYPE_Y]  = mbmi.angle_delta[PLANE_TYPE_Y];
            cand_array[cand_total_cnt].mbmi.angle_delta[PLANE_TYPE_UV] = ctx->has_uv ? mbmi.angle_delta[PLANE_TYPE_Y]
                                                                                     : 0;
            cand_array[cand_total_cnt].mbmi.mrl_index                  = 0;
            cand_array[cand_total_cnt].mbmi.multi_line_mrl             = 0;
            INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
            if (ctx->mrls_ctrls.enabled) {
                const bool     is_4x4                = ctx->blk_geom->bwidth == 4 && ctx->blk_geom->bheight == 4;
                const int      mrl_index_end         = ctx->mrls_ctrls.max_mrls_idx;
                const bool     allow_multi_line_mrls = ctx->mrls_ctrls.allow_multi_line_mrls;
                const uint32_t mrl_base_idx          = cand_total_cnt - 1;
                for (int mrl_index = 1; mrl_index < mrl_index_end; mrl_index++) {
                    const int multi_line_end = (allow_multi_line_mrls && !is_4x4) ? 2 : 1;
                    for (int multi_line_mrl = 0; multi_line_mrl < multi_line_end; multi_line_mrl++) {
                        cand_array[cand_total_cnt]                     = cand_array[mrl_base_idx];
                        cand_array[cand_total_cnt].mbmi.mrl_index      = (uint8_t)mrl_index;
                        cand_array[cand_total_cnt].mbmi.multi_line_mrl = multi_line_mrl;
                        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    }
                }
            }
        } else {
            continue;
        }
    }

    // update the total number of candidates injected
    (*candidate_total_cnt) = cand_total_cnt;

    return;
}

static void inject_palette_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    ModeDecisionCandidate* const cand_array = ctx->fast_cand_array;
    AV2_COMMON* const            cm         = pcs->ppcs->av2_cm;
    MACROBLOCKD* const           xd         = &ctx->av2x->e_mbd;
    const BLOCK_SIZE             bsize      = av1_to_av2_bsize[ctx->blk_geom->bsize];
    const ModeDecisionCandidate* dc_cand    = NULL;
    PictureBufferDesc* const     in         = pcs->ppcs->enhanced_pic;
    const uint8_t* const         src        = in->y_buffer + (uint32_t)ctx->blk_org_y * in->y_stride + ctx->blk_org_x;
    PALETTE_MODE_INFO* const     pmi        = ctx->palette_cand_pmi;
    for (uint32_t cand_i = 0; cand_i < *cand_total_cnt; ++cand_i) {
        if (is_intra_mode(cand_array[cand_i].block_mi.mode) && cand_array[cand_i].mbmi.mode == DC_PRED &&
            !cand_array[cand_i].block_mi.use_intrabc) {
            dc_cand = &cand_array[cand_i];
            break;
        }
    }
    if (dc_cand == NULL || ctx->palette_cand_map == NULL || ctx->palette_kmeans_data == NULL ||
        ctx->palette_cand_pmi == NULL) {
        return;
    }

    const uint32_t n_cands = svt_av2_search_palette_luma(src,
                                                         in->y_stride,
                                                         xd,
                                                         bsize,
                                                         cm->seq_params.bit_depth,
                                                         pcs->ppcs->palette_ctrls.dominant_color_step,
                                                         pcs->ppcs->palette_ctrls.kmean_color_step,
                                                         pcs->ppcs->palette_ctrls.coarse_sweep,
                                                         ctx->palette_kmeans_data,
                                                         ctx->palette_cand_map,
                                                         MAX_PALETTE_SQUARE,
                                                         pmi,
                                                         MAX_PAL_CAND);

    for (uint32_t cand_i = 0; cand_i < n_cands; ++cand_i) {
        ModeDecisionCandidate* const cand    = &cand_array[*cand_total_cnt];
        *cand                                = *dc_cand;
        cand->mbmi.palette_mode_info         = pmi[cand_i];
        cand->palette_map_idx                = (uint8_t)cand_i;
        cand->mbmi.angle_delta[PLANE_TYPE_Y] = 0;
        // av2_predict_intra_block()'s palette branch returns before its own reset; stale values change the TX set
        for (int i = 0; i < MAX_TX_PARTITIONS; ++i) {
            cand->mbmi.is_wide_angle[0][i]     = 0;
            cand->mbmi.mapped_intra_mode[0][i] = DC_PRED;
        }
        INC_MD_CAND_CNT((*cand_total_cnt), pcs->ppcs->max_can_count);
    }
}

static INLINE void eliminate_candidate_based_on_pme_me_results(ModeDecisionContext* ctx, uint8_t* dc_cand_only_flag) {
    if (ctx->md_pme_dist != (uint32_t)~0 || ctx->md_me_dist != (uint32_t)~0) {
        uint32_t th = ctx->cand_reduction_ctrls.cand_elimination_ctrls.dc_only_th;
        th *= ctx->blk_geom->bheight * ctx->blk_geom->bwidth;
        const uint32_t best_me_distotion = MIN(ctx->md_pme_dist, ctx->md_me_dist);
        if (best_me_distotion < th) {
            *dc_cand_only_flag = 1;
        }
    }
}

static bool valid_ref_frame_type(MvReferenceFrame rf[2], const MvReferenceFrame ref_frame_type_arr[],
                                 uint8_t tot_ref_frame_types) {
    // SV1_INTRA_FRAME is added in candidates sometimes, skip validation
    if (rf[0] == SV1_INTRA_FRAME) {
        return true;
    }

    for (uint8_t i = 0; i < tot_ref_frame_types; i++) {
        MvReferenceFrame rf_in_arr[2];
        av1_set_ref_frame(rf_in_arr, ref_frame_type_arr[i]);
        if (rf[0] == rf_in_arr[0] && rf[1] == rf_in_arr[1]) {
            return true;
        }
    }
    return false;
}

// refer to inject_zz_backup_candidate, but use BWD ref instead of LAST
static void inject_sframe_backup_candidate(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           uint32_t* candidate_total_cnt) {
    ModeDecisionCandidate* cand_array      = ctx->fast_cand_array;
    Mv                     best_pred_mv[2] = {{{0}}, {{0}}};
    uint32_t               cand_total_cnt  = (*candidate_total_cnt);

    if (!ctx->corrupted_mv_check || is_valid_mv_diff(best_pred_mv, (Mv){{0, 0}}, (Mv){{0, 0}}, 0)) {
        ModeDecisionCandidate* cand       = &cand_array[cand_total_cnt];
        cand->block_mi.use_intrabc        = 0;
        cand->skip_mode_allowed           = false;
        cand->block_mi.mode               = SV1_NEWMV;
        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
        cand->block_mi.mv[0]              = (Mv){{0, 0}};
        cand->block_mi.ref_frame[0]       = svt_get_ref_frame_type(REF_LIST_1, 0);
        cand->block_mi.ref_frame[1]       = SV1_NONE_FRAME;
        cand->transform_type[0]           = DCT_DCT;
        cand->transform_type_uv           = DCT_DCT;
        cand->pred_mv[0].as_int           = best_pred_mv[0].as_int;
        cand->block_mi.is_interintra_used = 0;
        cand->block_mi.motion_mode        = SV1_SIMPLE_TRANSLATION;
        cand->block_mi.num_proj_ref       = ctx->wm_sample_info[svt_get_ref_frame_type(REF_LIST_1, 0)].num;
        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
        // update the total number of candidates injected
        (*candidate_total_cnt) = cand_total_cnt;
    }
}

// in MD stage 0, candidates are injected by different tools, but for S-Frame in RA mode
// the ref frame types in ref_list0 has be pruned in PD for the reversed direction of ref MVs
// here to check and reject the candidates if mismatches the available frame types array
static uint32_t reject_candidate_sframe(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t cand_total_cnt) {
    for (uint32_t i = 0; i < cand_total_cnt;) {
        if (!valid_ref_frame_type(
                ctx->fast_cand_array[i].block_mi.ref_frame, ctx->ref_frame_type_arr, ctx->tot_ref_frame_types)) {
            for (uint32_t j = i; j < cand_total_cnt; j++) {
                memcpy(&ctx->fast_cand_array[j], &ctx->fast_cand_array[j + 1], sizeof(ModeDecisionCandidate));
            }
            cand_total_cnt--;
            continue;
        }
        i++;
    }
    // zero candidate in fast cand array risks in md stage 0, add a candidate from ref list1 as backup
    if (cand_total_cnt == 0) {
        inject_sframe_backup_candidate(pcs, ctx, &cand_total_cnt);
    }
    assert(cand_total_cnt > 0);
    return cand_total_cnt;
}

SvtErrorType generate_md_stage_0_cand(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* const pc_tree,
                                      uint32_t* candidate_total_count_ptr) {
    const AV2_COMMON* const cm             = pcs->ppcs->av2_cm;
    MACROBLOCKD*            xd             = &ctx->av2x->e_mbd;
    const SliceType         slice_type     = pcs->slice_type;
    uint32_t                cand_total_cnt = 0;
    // Reset duplicates variables
    ctx->injected_mv_count = 0;
    ctx->inject_new_me     = 1;
    ctx->inject_new_pme    = 1;

    // Some mbmi partitioning-related fields are set in set_offsets(). Those bsize settings
    // are the same for all candidates of this block, so they must be copied/updated for
    // every candidate. They include mbmi.sb_type[PLANE_TYPE_Y], mbmi.sb_type[PLANE_TYPE_UV],
    // and mbmi.chroma_ref_info.bsize_base. More may be updated/added in the future.
    // Set other fields to be copied to mbmi of all candidates from xd->mi[0].
    xd->mi[0]->tx_partition_type[0] = TX_PARTITION_NONE;
    xd->mi[0]->skip_txfm[0]         = 0;
    xd->mi[0]->skip_txfm[1]         = 0;
    xd->mi[0]->skip_mode            = 0;
    // get_cfl_ctx will check if the neighbour blocks have uv_mode == UV_CFL_PRED. Therefore, set
    // uv_mode for all candidates (even for inter).
    xd->mi[0]->uv_mode = UV_DC_PRED;
    // Setting mrl_index and multi_line_mrl for all candidates
    xd->mi[0]->mrl_index      = 0;
    xd->mi[0]->multi_line_mrl = 0;
    xd->mi[0]->use_intrabc[0] = 0;
    xd->mi[0]->use_intrabc[1] = 0;

    //----------------------
    // Intra
    int is_intra_mode_allowed = 1;
    if (xd->mi[0]->tree_type == SHARED_PART && xd->mi[0]->region_type == MIXED_INTER_INTRA_REGION &&
        xd->mi[0]->chroma_ref_info.offset_started) {
        is_intra_mode_allowed = 0;
    }
    if (is_intra_mode_allowed && ctx->intra_ctrls.enable_intra) {
        uint8_t dc_cand_only_flag = ctx->intra_ctrls.intra_mode_end == SV1_DC_PRED;
        if (ctx->cand_reduction_ctrls.cand_elimination_ctrls.enabled) {
            eliminate_candidate_based_on_pme_me_results(ctx, &dc_cand_only_flag);
        }
        if (ctx->blk_geom->sq_size < 128) {
            inject_intra_candidates(pcs, ctx, dc_cand_only_flag, &cand_total_cnt);
        } else {
            assert(slice_type != I_SLICE);
        }

        // TODO: skip sub-8x8 (4xN/Nx4) blocks (NOT a normative restriction), just unsupported
        // yet (sub-8x8 chroma prediction (AVM build_inter_predictors_sub8x8) isn't ported).
        if (ctx->md_allow_intrabc && ctx->blk_geom->bwidth >= 8 && ctx->blk_geom->bheight >= 8 &&
            av2_allow_intrabc(pcs->ppcs->av2_cm, &ctx->av2x->e_mbd, av1_to_av2_bsize[ctx->blk_geom->bsize])) {
            inject_intra_bc_candidates(pcs, ctx, pcs->scs, ctx->blk_ptr, &cand_total_cnt);
        }
    }

    if (pcs->ppcs->sframe_ref_pruned) {
        cand_total_cnt = reject_candidate_sframe(pcs, ctx, cand_total_cnt);
    }

    if (slice_type != I_SLICE && MAX(block_size_wide[pc_tree->bsize], block_size_high[pc_tree->bsize]) > 4) {
        const bool allow_bipred = cm->current_frame.reference_mode == REFERENCE_MODE_SELECT &&
            is_comp_ref_allowed(xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART]);
        if (allow_bipred) {
            av2_inject_skip_mode_candidates(pcs, ctx, &cand_total_cnt);
        }
        av2_inject_near_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        if (ctx->global_mv_injection) {
            av2_inject_global_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        if (ctx->amvd_ctrls.enabled && cm->seq_params.enable_adaptive_mvd) {
            av2_inject_amvd_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        if (allow_bipred) {
            av2_inject_new_near_candidates(pcs, ctx, &cand_total_cnt);
        }
        av2_inject_new_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        if (allow_bipred && ctx->jmvd_ctrls.enabled && cm->seq_params.enable_joint_mvd) {
            av2_inject_jmvd_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->wm_ctrls.enabled && is_warpmv_allowed_bsize(pc_tree->bsize)) {
            av2_inject_warp_candidates(pcs, ctx, &cand_total_cnt);
            av2_inject_warp_new_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (allow_bipred && ctx->bipred3x3_ctrls.enabled) {
            av2_bipred_3x3_candidates_injection(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->unipred3x3_injection) {
            av2_unipred_3x3_candidates_injection(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->inject_new_pme && ctx->updated_enable_pme) {
            av2_inject_pme_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
    }

    // a candidate slot that carried a palette in an earlier block must not resurface as one here
    for (uint32_t cand_i = 0; cand_i < cand_total_cnt; ++cand_i) {
        ctx->fast_cand_array[cand_i].mbmi.palette_mode_info.palette_size[0] = 0;
        ctx->fast_cand_array[cand_i].mbmi.palette_mode_info.palette_size[1] = 0;
    }
    if (!ctx->hbd_md && ctx->md_palette_level &&
        av2_allow_palette(
            PLANE_TYPE_Y, cm->features.allow_screen_content_tools, av1_to_av2_bsize[ctx->blk_geom->bsize])) {
        inject_palette_candidates(pcs, ctx, &cand_total_cnt);
    }

    *candidate_total_count_ptr = cand_total_cnt;

    memset(ctx->md_stage_0_count, 0, CAND_CLASS_TOTAL * sizeof(uint32_t));

    for (uint32_t cand_i = 0; cand_i < cand_total_cnt; cand_i++) {
        ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_i];
        if (is_intra_mode(cand->block_mi.mode)) {
            // Intra prediction
            if (cand->mbmi.palette_mode_info.palette_size[0] == 0 && cand->block_mi.use_intrabc == 0) {
                cand->cand_class = CAND_CLASS_0;
                ctx->md_stage_0_count[CAND_CLASS_0]++;
            } else if (cand->block_mi.use_intrabc == 0) {
                // Palette Prediction
                cand->cand_class = CAND_CLASS_3;
                ctx->md_stage_0_count[CAND_CLASS_3]++;
            } else {
                // Intra-BC Prediction
                cand->cand_class = CAND_CLASS_4;
                ctx->md_stage_0_count[CAND_CLASS_4]++;
            }
        } else { // INTER
            if (cand->block_mi.mode == SV1_NEWMV || cand->block_mi.mode == SV1_NEW_NEWMV) {
                // MV Prediction
                cand->cand_class = CAND_CLASS_2;
                ctx->md_stage_0_count[CAND_CLASS_2]++;
            } else {
                //MVP Prediction
                cand->cand_class = CAND_CLASS_1;
                ctx->md_stage_0_count[CAND_CLASS_1]++;
            }
        }
    }
    assert(cand_total_cnt > 0);
    if (ctx->blk_geom->sq_size >= 128) {
        assert(ctx->md_stage_0_count[CAND_CLASS_0] == 0);
        assert(ctx->md_stage_0_count[CAND_CLASS_3] == 0);
        assert(ctx->md_stage_0_count[CAND_CLASS_4] == 0);
        assert(ctx->md_stage_0_count[CAND_CLASS_1] > 0 || ctx->md_stage_0_count[CAND_CLASS_2] > 0);
    }
    return SVT_ErrorNone;
}

#if !CONFIG_NEW_INTER_MODES
uint8_t av1_drl_ctx(const CandidateMv* ref_mv_stack, int32_t ref_idx);
#endif

static INLINE double derive_ssim_threshold_factor_for_full_md(SequenceControlSet* scs) {
    return scs->input_resolution >= INPUT_SIZE_1080p_RANGE ? 1.02 : 1.03;
}

/***************************************
* Full Mode Decision
***************************************/
uint32_t svt_aom_product_full_mode_decision(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                            ModeDecisionCandidateBuffer** buffer_ptr_array,
                                            uint32_t candidate_total_count, uint32_t* best_candidate_index_array) {
    SequenceControlSet* scs                = pcs->scs;
    BlkStruct*          blk_ptr            = ctx->blk_ptr;
    uint32_t            lowest_cost_index  = best_candidate_index_array[0];
    const bool          use_ssim_full_cost = ctx->tune_ssim_level > SSIM_LVL_0 ? true : false;

    // Find the candidate with the lowest cost
    // Only need to sort if have multiple candidates
    if (ctx->md_stage_3_total_count > 1) {
        if (use_ssim_full_cost) {
            // Pass one: find candidate with the lowest SSD cost
            uint64_t ssd_lowest_cost = 0xFFFFFFFFFFFFFFFFull;
            for (uint32_t i = 0; i < candidate_total_count; ++i) {
                uint32_t cand_index = best_candidate_index_array[i];
                uint64_t cost       = *(buffer_ptr_array[cand_index]->full_cost);
                if (cost < ssd_lowest_cost) {
                    lowest_cost_index = cand_index;
                    ssd_lowest_cost   = cost;
                }
            }

            // Pass two: among the candidates with SSD cost not greater than the threshold, find the one with the lowest SSIM cost
            const double   threshold_factor   = derive_ssim_threshold_factor_for_full_md(scs);
            const uint64_t ssd_cost_threshold = (uint64_t)(threshold_factor * ssd_lowest_cost);
            uint64_t       ssim_lowest_cost   = 0xFFFFFFFFFFFFFFFFull;
            for (uint32_t i = 0; i < candidate_total_count; ++i) {
                uint32_t cand_index = best_candidate_index_array[i];

                uint64_t ssim_cost = *(buffer_ptr_array[cand_index]->full_cost_ssim);
                uint64_t ssd_cost  = *(buffer_ptr_array[cand_index]->full_cost);
                if (ssim_cost < ssim_lowest_cost) {
                    if (ssd_cost <= ssd_cost_threshold) {
                        lowest_cost_index = cand_index;
                        ssim_lowest_cost  = ssim_cost;
                        ssd_lowest_cost   = ssd_cost;
                    }
                } else if (ssim_cost == ssim_lowest_cost) {
                    // if two candidates have the same ssim cost, choose the one with lower ssd cost
                    if (ssd_cost < ssd_lowest_cost) {
                        lowest_cost_index = cand_index;
                        ssim_lowest_cost  = ssim_cost;
                        ssd_lowest_cost   = ssd_cost;
                    }
                }
            }
        } else { // fallback to SSD based RD cost
            uint64_t lowest_cost = 0xFFFFFFFFFFFFFFFFull;
            for (uint32_t i = 0; i < candidate_total_count; ++i) {
                uint32_t cand_index = best_candidate_index_array[i];

                uint64_t cost = *(buffer_ptr_array[cand_index]->full_cost);

                if (cost < lowest_cost) {
                    lowest_cost_index = cand_index;
                    lowest_cost       = cost;
                }
            }
        }
    }
    ModeDecisionCandidateBuffer* cand_bf = buffer_ptr_array[lowest_cost_index];
    ModeDecisionCandidate*       cand    = cand_bf->cand;
    blk_ptr->total_rate                  = cand_bf->total_rate;
    if (!ctx->fixed_partition) {
        // When lambda tuning is on, lambda of each block is set separately, however at interdepth decision the sb lambda is used
        uint32_t full_lambda    = ctx->hbd_md ? ctx->rdmult_sb[SVT_10_BIT_MD] : ctx->rdmult_sb[SVT_8_BIT_MD];
        ctx->blk_ptr->cost      = RDCOST(full_lambda, cand_bf->total_rate, cand_bf->full_dist);
        ctx->blk_ptr->full_dist = cand_bf->full_dist;
    }

    // Set common signals (INTER/INTRA)
    svt_memcpy(&blk_ptr->block_mi, &cand->block_mi, sizeof(BlockModeInfo));
    svt_memcpy(&blk_ptr->mbmi, &cand->mbmi, sizeof(MB_MODE_INFO));
    if (blk_ptr->mbmi.mode != WARPMV) {
        blk_ptr->mbmi.warpmv_with_mvd_flag = 0;
    }

    // Set INTER mode signals
    // INTER signals set first b/c INTER shuts Palette, so INTRA must overwrite if Palette + intrabc is used
    if (SV1_is_inter_block(&blk_ptr->block_mi)) {
#if CONFIG_REMOVE_DIST_WTD_COMP
        assert(IMPLIES(SV1_is_inter_compound_mode(cand->block_mi.mode) &&
                           blk_ptr->block_mi.interinter_comp.type == COMPOUND_AVERAGE,
                       blk_ptr->block_mi.comp_group_idx == 0));
#else
        assert(IMPLIES(SV1_is_inter_compound_mode(cand->block_mi.mode) &&
                           blk_ptr->block_mi.interinter_comp.type == COMPOUND_AVERAGE,
                       (blk_ptr->block_mi.comp_group_idx == 0 && blk_ptr->block_mi.compound_idx == 1)));
#endif

        // Set MVs
        blk_ptr->predmv[0].as_int = cand->pred_mv[0].as_int;
        if (SV1_has_second_ref(&blk_ptr->block_mi)) {
            blk_ptr->predmv[1].as_int = cand->pred_mv[1].as_int;
        }
        if (blk_ptr->block_mi.motion_mode == SV1_WARPED_CAUSAL ||
            (cand->block_mi.mode == SV1_GLOBALMV || cand->block_mi.mode == SV1_GLOBAL_GLOBALMV)) {
            svt_memcpy(&ctx->blk_ptr->wm_params_l0, &cand->wm_params_l0, sizeof(WarpedMotionParams));
            svt_memcpy(&ctx->blk_ptr->wm_params_l1, &cand->wm_params_l1, sizeof(WarpedMotionParams));
        }

        {
            MACROBLOCKD* const      xd             = &ctx->av2x->e_mbd;
            MB_MODE_INFO* const     mbmi           = &blk_ptr->mbmi;
            MB_MODE_INFO_EXT_FRAME* mbmi_ext_frame = &blk_ptr->mbmi_ext_frame;

            memset(mbmi_ext_frame->ref_mv_stack[0], 0, sizeof(mbmi_ext_frame->ref_mv_stack[0]));
            memset(mbmi_ext_frame->ref_mv_stack[1], 0, sizeof(mbmi_ext_frame->ref_mv_stack[1]));
            mbmi_ext_frame->ref_mv_count[0] = 0;
            mbmi_ext_frame->ref_mv_count[1] = 0;

            const MV_REFERENCE_FRAME rf[2]          = {mbmi->ref_frame[0], mbmi->ref_frame[1]};
            const int8_t             ref_frame_type = av2_ref_frame_type(rf);
            mbmi_ext_frame->mode_context            = mbmi->skip_mode ? 0 : ctx->mode_context[ref_frame_type];
            memcpy(mbmi_ext_frame->global_mvs, xd->global_mvs, sizeof(mbmi_ext_frame->global_mvs));

            if (has_second_drl(mbmi)) {
                memcpy(
                    mbmi_ext_frame->ref_mv_stack[0], xd->ref_mv_stack[rf[0]], sizeof(mbmi_ext_frame->ref_mv_stack[0]));
                mbmi_ext_frame->ref_mv_count[0] = xd->ref_mv_count[rf[0]];
                memcpy(
                    mbmi_ext_frame->ref_mv_stack[1], xd->ref_mv_stack[rf[1]], sizeof(mbmi_ext_frame->ref_mv_stack[1]));
                mbmi_ext_frame->ref_mv_count[1] = xd->ref_mv_count[rf[1]];
            } else {
                memcpy(mbmi_ext_frame->ref_mv_stack[0],
                       xd->ref_mv_stack[ref_frame_type],
                       sizeof(mbmi_ext_frame->ref_mv_stack[0]));
                mbmi_ext_frame->ref_mv_count[0] = xd->ref_mv_count[ref_frame_type];
            }

            if (is_intrabc_block(mbmi, xd->tree_type)) {
                mbmi_ext_frame->ref_mv_stack[0][0].this_mv = mbmi->ref_bv;
            }

            for (int warp_idx = 0; warp_idx < MAX_WARP_REF_CANDIDATES; ++warp_idx) {
                mbmi_ext_frame->warp_param_stack[warp_idx].wm_params = default_warp_params;
                mbmi_ext_frame->warp_param_stack[warp_idx].proj_type = PROJ_DEFAULT;
            }
            memcpy(mbmi_ext_frame->warp_param_stack,
                   xd->warp_param_stack[ref_frame_type],
                   sizeof(mbmi_ext_frame->warp_param_stack));

#if !CONFIG_NEW_INTER_MODES
            // Store drl_ctx in blk to avoid storing final_ref_mv_stack for EC
            if (blk_ptr->block_mi.mode == SV1_NEWMV || blk_ptr->block_mi.mode == SV1_NEW_NEWMV) {
                for (uint8_t idx = 0; idx < 2; ++idx) {
                    if (blk_ptr->av1xd->ref_mv_count[ref_frame_type] > idx + 1) {
                        blk_ptr->drl_ctx[idx] = av1_drl_ctx(ctx->ref_mv_stack[ref_frame_type], idx);
                    } else {
                        blk_ptr->drl_ctx[idx] = -1;
                    }
                }
            }

            if (SV1_have_nearmv_in_inter_mode(blk_ptr->block_mi.mode)) {
                // TODO(jingning): Temporary solution to compensate the SV1_NEARESTMV offset.
                for (uint8_t idx = 1; idx < 3; ++idx) {
                    if (blk_ptr->av1xd->ref_mv_count[ref_frame_type] > idx + 1) {
                        blk_ptr->drl_ctx_near[idx - 1] = av1_drl_ctx(ctx->ref_mv_stack[ref_frame_type], idx);
                    } else {
                        blk_ptr->drl_ctx_near[idx - 1] = -1;
                    }
                }
            }
#endif
        }
    }

    // Set INTRA mode signals
    if (is_intra_mode(blk_ptr->block_mi.mode)) {
        // tokenize the winner's color map here, where xd and x->mode_costs are valid
        // allow_update_cdf is 0 because EC owns the CDF update, via avm_write_symbol() in pack_map_tokens()
        if (blk_ptr->mbmi.palette_mode_info.palette_size[0] > 0 && blk_ptr->palette_tok != NULL) {
            MACROBLOCK* const  x  = ctx->av2x;
            MACROBLOCKD* const xd = &x->e_mbd;
            // The winner's map lives in the per-candidate array; move it onto the block, which is what
            // the EC-side copy reads.
            if (blk_ptr->color_index_map != NULL && ctx->palette_cand_map != NULL) {
                int plane_width, plane_height, rows, cols;
                av2_get_block_dimensions(
                    blk_ptr->mbmi.sb_type[PLANE_TYPE_Y], 0, xd, &plane_width, &plane_height, &rows, &cols);
                svt_memcpy(blk_ptr->color_index_map,
                           ctx->palette_cand_map + (size_t)cand->palette_map_idx * MAX_PALETTE_SQUARE,
                           (size_t)plane_width * plane_height);
            }
            svt_memcpy(xd->mi[0], &blk_ptr->mbmi, sizeof(MB_MODE_INFO));
            xd->plane[0].color_index_map  = blk_ptr->color_index_map;
            xd->color_index_map_offset[0] = 0;
            TokenExtra* t                 = blk_ptr->palette_tok;
            av2_tokenize_color_map(x,
                                   0,
                                   &t,
                                   blk_ptr->mbmi.sb_type[PLANE_TYPE_Y],
                                   blk_ptr->mbmi.tx_size,
                                   PALETTE_MAP,
                                   0 /*allow_update_cdf*/,
                                   NULL);
        }

        if (blk_ptr->block_mi.use_intrabc == 0) {
            cand->skip_mode_allowed = false;
        }
    }

    // Set TX and coeff-related data
    blk_ptr->block_has_coeff   = ((cand_bf->block_has_coeff) > 0) ? true : false;
    ctx->blk_ptr->cnt_nz_coeff = cand_bf->cnt_nz_coeff;

    // If skip_mode is allowed, and block has no coeffs, use skip_mode
    if (cand->skip_mode_allowed == true) {
        blk_ptr->block_mi.skip_mode |= !blk_ptr->block_has_coeff;
    }

    assert(IMPLIES(pcs->ppcs->av2_cm->features.interp_filter == SWITCHABLE && blk_ptr->block_mi.skip_mode,
                   cand->block_mi.interp_filters == 0));
    if (blk_ptr->block_mi.skip_mode) {
        blk_ptr->block_has_coeff = 0;
        cand_bf->y_has_coeff     = 0;
        cand_bf->u_has_coeff     = 0;
        cand_bf->v_has_coeff     = 0;
    }

    blk_ptr->block_mi.skip = !blk_ptr->block_has_coeff;
    blk_ptr->y_has_coeff   = cand_bf->y_has_coeff;
    blk_ptr->u_has_coeff   = cand_bf->u_has_coeff;
    blk_ptr->v_has_coeff   = cand_bf->v_has_coeff;
    svt_memcpy(blk_ptr->tx_type, cand->transform_type, sizeof(TxType) * MAX_TXB_COUNT);
    blk_ptr->tx_type_uv = cand->transform_type_uv;
    svt_memcpy(&blk_ptr->quant_dc, &cand_bf->quant_dc, sizeof(QuantDcData));
    svt_memcpy(&blk_ptr->eob, &cand_bf->eob, sizeof(EobData));

    // If bypassing EncDec, save recon/coeff
    if (ctx->bypass_encdec) {
        const uint16_t  tu_total_count = tx_blocks_per_depth[ctx->blk_geom->bsize][blk_ptr->block_mi.tx_depth];
        int32_t         txb_1d_offset = 0, txb_1d_offset_uv = 0;
        const TxSize    tx_size        = tx_depth_to_tx_size[blk_ptr->block_mi.tx_depth][ctx->blk_geom->bsize];
        const int       tx_width       = SV1_tx_size_wide[tx_size];
        const int       tx_height      = SV1_tx_size_high[tx_size];
        const BlockSize bsize_base_av1 = av2_to_av1_bsize[blk_ptr->mbmi.chroma_ref_info.bsize_base];
        const TxSize    tx_size_uv     = svt_av2_get_max_uv_txsize(bsize_base_av1, 1, 1);
        const int       tx_width_uv    = SV1_tx_size_wide[tx_size_uv];
        const int       tx_height_uv   = SV1_tx_size_high[tx_size_uv];
        for (uint16_t txb_itr = 0; txb_itr < tu_total_count; txb_itr++) {
            const bool uv_pass = (txb_itr == 0);

            int32_t* src_ptr = &(((int32_t*)cand_bf->quant->y_buffer)[txb_1d_offset]);
            int32_t* dst_ptr = &(((int32_t*)ctx->blk_ptr->coeff_tmp->y_buffer)[txb_1d_offset]);

            if (ctx->fixed_partition) {
                dst_ptr = ((int32_t*)pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index]->y_buffer) +
                    ctx->coded_area_sb;
                ctx->coded_area_sb += tx_width * tx_height;
            }

            if (blk_ptr->y_has_coeff & (1 << txb_itr)) {
                svt_memcpy(dst_ptr, src_ptr, tx_width * tx_height * sizeof(int32_t));
            }

            txb_1d_offset += tx_width * tx_height;

            if (ctx->has_uv && uv_pass) {
                // Cb
                src_ptr = &(((int32_t*)cand_bf->quant->u_buffer)[txb_1d_offset_uv]);
                dst_ptr = &(((int32_t*)ctx->blk_ptr->coeff_tmp->u_buffer)[txb_1d_offset_uv]);

                if (ctx->fixed_partition) {
                    dst_ptr = ((int32_t*)pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index]->u_buffer) +
                        ctx->coded_area_sb_uv;
                }

                if (blk_ptr->u_has_coeff & (1 << txb_itr)) {
                    svt_memcpy(dst_ptr, src_ptr, tx_width_uv * tx_height_uv * sizeof(int32_t));
                }

                // Cr
                src_ptr = &(((int32_t*)cand_bf->quant->v_buffer)[txb_1d_offset_uv]);
                dst_ptr = &(((int32_t*)ctx->blk_ptr->coeff_tmp->v_buffer)[txb_1d_offset_uv]);

                if (ctx->fixed_partition) {
                    dst_ptr = ((int32_t*)pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index]->v_buffer) +
                        ctx->coded_area_sb_uv;
                    ctx->coded_area_sb_uv += tx_width_uv * tx_height_uv;
                }

                if (blk_ptr->v_has_coeff & (1 << txb_itr)) {
                    svt_memcpy(dst_ptr, src_ptr, tx_width_uv * tx_height_uv * sizeof(int32_t));
                }

                txb_1d_offset_uv += tx_width_uv * tx_height_uv;
            }
        }

#if TEMP_NO_RECON
        //CHKN revisit after creating the iTxfm function
        {
            // Copy reconstruction pixels from cand_bf->recon -> ctx->blk_ptr->recon_tmp or recon_pic
            const int y_w = ctx->blk_geom->bwidth;
            const int y_h = ctx->blk_geom->bheight;

            uint32_t           rec_luma_offset  = 0;
            uint32_t           rec_cb_offset    = 0;
            uint32_t           rec_cr_offset    = 0;
            PictureBufferDesc* dst_recon_buffer = NULL;
            // recon_tmp must also be populated for CfL/MHCCP (it fills the 2-D recon-frame buffer used
            // for the MHCCP neighbor template), even when encdec isn't bypassed. The bypass path is
            // unchanged (bypass_encdec => condition true regardless).
            if ((ctx->bypass_encdec || pcs->ppcs->av2_cm->seq_params.enable_cfl_intra ||
                 pcs->ppcs->av2_cm->seq_params.enable_mhccp)) {
                if (ctx->fixed_partition) {
                    svt_aom_get_recon_pic(pcs, &dst_recon_buffer, ctx->hbd_md);
                    rec_luma_offset                     = ctx->blk_org_y * dst_recon_buffer->y_stride + ctx->blk_org_x;
                    const CHROMA_REF_INFO* cri          = &blk_ptr->mbmi.chroma_ref_info;
                    uint32_t               chroma_org_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
                    uint32_t               chroma_org_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
                    rec_cb_offset = (((chroma_org_y) >> 1) * dst_recon_buffer->u_stride) + ((chroma_org_x) >> 1);
                    rec_cr_offset = (((chroma_org_y) >> 1) * dst_recon_buffer->v_stride) + ((chroma_org_x) >> 1);
                } else {
                    dst_recon_buffer = ctx->blk_ptr->recon_tmp;
                    rec_luma_offset  = 0;
                    rec_cb_offset    = 0;
                    rec_cr_offset    = 0;
                }
            }

            // Copy Y plane recon
            MACROBLOCK* const  x  = ctx->av2x;
            MACROBLOCKD* const xd = &x->e_mbd;
            assert(IMPLIES(!is_inter_block(&cand_bf->cand->mbmi, xd->tree_type),
                           !cand_bf->cand->mbmi.skip_txfm[xd->tree_type == CHROMA_PART]));
            PictureBufferDesc* cand_recon = cand_bf->cand->mbmi.skip_txfm[xd->tree_type == CHROMA_PART]
                ? cand_bf->pred
                : cand_bf->recon;
            for (int row = 0; row < y_h; ++row) {
                svt_memcpy(dst_recon_buffer->y_buffer + rec_luma_offset + row * dst_recon_buffer->y_stride,
                           cand_recon->y_buffer + row * cand_recon->y_stride,
                           y_w * sizeof(uint8_t));
            }

            if (ctx->has_uv) {
                const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
                const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, 1, 1);
                const int              uv_w           = block_size_wide[plane_bsize_uv];
                const int              uv_h           = block_size_high[plane_bsize_uv];
                // Copy U plane recon
                for (int row = 0; row < uv_h; ++row) {
                    svt_memcpy(dst_recon_buffer->u_buffer + rec_cb_offset + row * dst_recon_buffer->u_stride,
                               cand_recon->u_buffer + row * cand_recon->u_stride,
                               uv_w * sizeof(uint8_t));
                }
                // Copy V plane recon
                for (int row = 0; row < uv_h; ++row) {
                    svt_memcpy(dst_recon_buffer->v_buffer + rec_cr_offset + row * dst_recon_buffer->v_stride,
                               cand_recon->v_buffer + row * cand_recon->v_stride,
                               uv_w * sizeof(uint8_t));
                }
            }
        }
#endif
    }

    return lowest_cost_index;
}

void aom_av1_set_ssim_rdmult(ModeDecisionContext* ctx, PictureControlSet* pcs, const int mi_row, const int mi_col) {
    const Av1Common* const cm    = pcs->ppcs->av1_cm;
    BlockSize              bsize = ctx->blk_geom->bsize;

    const int bsize_base = SV1_BLOCK_16X16;
    const int num_mi_w   = SV1_mi_size_wide[bsize_base];
    const int num_mi_h   = SV1_mi_size_high[bsize_base];
    const int num_cols   = (cm->mi_cols + num_mi_w - 1) / num_mi_w;
    const int num_rows   = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    const int num_bcols  = (SV1_mi_size_wide[bsize] + num_mi_w - 1) / num_mi_w;
    const int num_brows  = (SV1_mi_size_high[bsize] + num_mi_h - 1) / num_mi_h;
    int       row, col;
    double    num_of_mi          = 0.0;
    double    geom_mean_of_scale = 1.0;
    for (row = mi_row / num_mi_w; row < num_rows && row < mi_row / num_mi_w + num_brows; ++row) {
        for (col = mi_col / num_mi_h; col < num_cols && col < mi_col / num_mi_h + num_bcols; ++col) {
            const int index = row * num_cols + col;
            geom_mean_of_scale *= pcs->ppcs->pa_me_data->ssim_rdmult_scaling_factors[index];
            num_of_mi += 1.0;
        }
    }
    geom_mean_of_scale = pow(geom_mean_of_scale, (1.0 / num_of_mi));
    if (!pcs->ppcs->blk_lambda_tuning) {
        ctx->rdmult[SVT_8_BIT_MD]  = (uint32_t)((double)ctx->ed_ctx->pic_rdmult[SVT_8_BIT_MD] * geom_mean_of_scale +
                                                0.5);
        ctx->rdmult[SVT_10_BIT_MD] = (uint32_t)((double)ctx->ed_ctx->pic_rdmult[SVT_10_BIT_MD] * geom_mean_of_scale +
                                                0.5);
    } else {
        ctx->rdmult[SVT_8_BIT_MD]  = (uint32_t)((double)ctx->rdmult[SVT_8_BIT_MD] * geom_mean_of_scale + 0.5);
        ctx->rdmult[SVT_10_BIT_MD] = (uint32_t)((double)ctx->rdmult[SVT_10_BIT_MD] * geom_mean_of_scale + 0.5);
    }
}

void svt_aom_set_tuned_blk_lambda(ModeDecisionContext* ctx, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs = pcs->ppcs;
    Av1Common*               cm   = ppcs->av1_cm;

    BlockSize bsize  = ctx->blk_geom->bsize;
    int       mi_row = ctx->blk_org_y / 4;
    int       mi_col = ctx->blk_org_x / 4;

    const int mi_col_sr         = mi_col;
    const int mi_cols_sr        = ((ppcs->enhanced_unscaled_pic->width + 15) / 16) << 2; // picture column boundary
    const int block_mi_width_sr = SV1_mi_size_wide[bsize];
    const int bsize_base        = ppcs->tpl_ctrls.synth_blk_size == 32 ? SV1_BLOCK_32X32 : SV1_BLOCK_16X16;
    const int num_mi_w          = SV1_mi_size_wide[bsize_base];
    const int num_mi_h          = SV1_mi_size_high[bsize_base];
    const int num_cols          = (mi_cols_sr + num_mi_w - 1) / num_mi_w;
    const int num_rows          = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    const int num_bcols         = (block_mi_width_sr + num_mi_w - 1) / num_mi_w;
    const int num_brows         = (SV1_mi_size_high[bsize] + num_mi_h - 1) / num_mi_h;

    int     row, col;
    int32_t base_block_count   = 0;
    double  geom_mean_of_scale = 0.0;
    for (row = mi_row / num_mi_w; row < num_rows && row < mi_row / num_mi_w + num_brows; ++row) {
        for (col = mi_col_sr / num_mi_h; col < num_cols && col < mi_col_sr / num_mi_h + num_bcols; ++col) {
            const int index = row * num_cols + col;
            geom_mean_of_scale += log(ppcs->pa_me_data->tpl_sb_rdmult_scaling_factors[index]);
            ++base_block_count;
        }
    }

    geom_mean_of_scale = exp(geom_mean_of_scale / base_block_count);

    ctx->rdmult[SVT_8_BIT_MD]  = (uint32_t)((double)ctx->ed_ctx->pic_rdmult[SVT_8_BIT_MD] * geom_mean_of_scale + 0.5);
    ctx->rdmult[SVT_10_BIT_MD] = (uint32_t)((double)ctx->ed_ctx->pic_rdmult[SVT_10_BIT_MD] * geom_mean_of_scale + 0.5);

    if (ppcs->scs->static_config.tune == TUNE_SSIM || ppcs->scs->static_config.tune == TUNE_IQ ||
        ppcs->scs->static_config.tune == TUNE_MS_SSIM) {
        aom_av1_set_ssim_rdmult(ctx, pcs, mi_row, mi_col);
    }
}

double similarity(uint32_t sum_s, uint32_t sum_r, uint32_t sum_sq_s, uint32_t sum_sq_r, uint32_t sum_sxr, int count,
                  uint32_t bd);

double svt_ssim_4x4_c(const uint8_t* s, uint32_t sp, const uint8_t* r, uint32_t rp) {
    const int32_t count = 4 * 4;

    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    uint32_t i, j;
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            sum_s += s[j];
            sum_r += r[j];
            sum_sq_s += s[j] * s[j];
            sum_sq_r += r[j] * r[j];
            sum_sxr += s[j] * r[j];
        }

        s += sp;
        r += rp;
    }

    //
    // similarity
    //
    double score = similarity(sum_s, sum_r, sum_sq_s, sum_sq_r, sum_sxr, count, 8);
    return score;
}

double svt_ssim_8x8_c(const uint8_t* s, uint32_t sp, const uint8_t* r, uint32_t rp) {
    const int32_t count = 8 * 8;

    //
    // is similar to svt_aom_ssim_parms_8x8_c, but supports MxN block size
    //
    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    uint32_t i, j;
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 8; j++) {
            sum_s += s[j];
            sum_r += r[j];
            sum_sq_s += s[j] * s[j];
            sum_sq_r += r[j] * r[j];
            sum_sxr += s[j] * r[j];
        }

        s += sp;
        r += rp;
    }

    //
    // similarity
    //
    double score = similarity(sum_s, sum_r, sum_sq_s, sum_sq_r, sum_sxr, count, 8);
    return score;
}

double svt_ssim_4x4_hbd_c(const uint16_t* s, uint32_t sp, const uint16_t* r, uint32_t rp) {
    const int32_t count = 4 * 4;

    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    uint32_t i, j;
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            sum_s += s[j];
            sum_r += r[j];
            sum_sq_s += s[j] * s[j];
            sum_sq_r += r[j] * r[j];
            sum_sxr += s[j] * r[j];
        }

        s += sp;
        r += rp;
    }

    //
    // similarity
    //
    double score = similarity(sum_s, sum_r, sum_sq_s, sum_sq_r, sum_sxr, count, 10);
    return score;
}

double svt_ssim_8x8_hbd_c(const uint16_t* s, uint32_t sp, const uint16_t* r, uint32_t rp) {
    const int32_t count = 8 * 8;

    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    uint32_t i, j;
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 8; j++) {
            sum_s += s[j];
            sum_r += r[j];
            sum_sq_s += s[j] * s[j];
            sum_sq_r += r[j] * r[j];
            sum_sxr += s[j] * r[j];
        }

        s += sp;
        r += rp;
    }

    //
    // similarity
    //
    double score = similarity(sum_s, sum_r, sum_sq_s, sum_sq_r, sum_sxr, count, 10);
    return score;
}

static double ssim_8x8_blocks(const uint8_t* s, uint32_t sp, const uint8_t* r, uint32_t rp, uint32_t width,
                              uint32_t height) {
    uint32_t i, j;
    int      samples    = 0;
    double   ssim_total = 0;

    // sample point start with each 4x4 location
    for (i = 0; i <= height - 8; i += 8, s += sp * 8, r += rp * 8) {
        for (j = 0; j <= width - 8; j += 8) {
            double v = svt_ssim_8x8(s + j, sp, r + j, rp);
            v        = CLIP3(0, 1, v);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    assert(ssim_total <= 1.0 && ssim_total >= 0);
    return ssim_total;
}

static double ssim_4x4_blocks(const uint8_t* s, uint32_t sp, const uint8_t* r, uint32_t rp, uint32_t width,
                              uint32_t height) {
    uint32_t i, j;
    int      samples    = 0;
    double   ssim_total = 0;

    // sample point start with each 2x2 location
    for (i = 0; i <= height - 4; i += 4, s += sp * 4, r += rp * 4) {
        for (j = 0; j <= width - 4; j += 4) {
            double v = svt_ssim_4x4(s + j, sp, r + j, rp);
            v        = CLIP3(0, 1, v);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    assert(ssim_total <= 1.0 && ssim_total >= 0);
    return ssim_total;
}

static double ssim(const uint8_t* s, uint32_t sp, const uint8_t* r, uint32_t rp, uint32_t width, uint32_t height) {
    assert((width % 4) == 0 && (height % 4) == 0);
    if ((width % 8) == 0 && (height % 8) == 0) {
        return ssim_8x8_blocks(s, sp, r, rp, width, height);
    } else {
        return ssim_4x4_blocks(s, sp, r, rp, width, height);
    }
}

static double ssim_8x8_blocks_hbd(const uint16_t* s, uint32_t sp, const uint16_t* r, uint32_t rp, uint32_t width,
                                  uint32_t height) {
    uint32_t i, j;
    int      samples    = 0;
    double   ssim_total = 0;

    // sample point start with each 4x4 location
    for (i = 0; i <= height - 8; i += 8, s += sp * 8, r += rp * 8) {
        for (j = 0; j <= width - 8; j += 8) {
            double v = svt_ssim_8x8_hbd(s + j, sp, r + j, rp);
            v        = CLIP3(0, 1, v);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    assert(ssim_total <= 1.0 && ssim_total >= 0);
    return ssim_total;
}

static double ssim_4x4_blocks_hbd(const uint16_t* s, uint32_t sp, const uint16_t* r, uint32_t rp, uint32_t width,
                                  uint32_t height) {
    uint32_t i, j;
    int      samples    = 0;
    double   ssim_total = 0;

    // sample point start with each 2x2 location
    for (i = 0; i <= height - 4; i += 4, s += sp * 4, r += rp * 4) {
        for (j = 0; j <= width - 4; j += 4) {
            double v = svt_ssim_4x4_hbd(s + j, sp, r + j, rp);
            v        = CLIP3(0, 1, v);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    assert(ssim_total <= 1.0 && ssim_total >= 0);
    return ssim_total;
}

static double ssim_hbd(const uint16_t* s, uint32_t sp, const uint16_t* r, uint32_t rp, uint32_t width,
                       uint32_t height) {
    assert((width % 4) == 0 && (height % 4) == 0);
    if ((width % 8) == 0 && (height % 8) == 0) {
        return ssim_8x8_blocks_hbd(s, sp, r, rp, width, height);
    } else {
        return ssim_4x4_blocks_hbd(s, sp, r, rp, width, height);
    }
}

uint64_t svt_spatial_full_distortion_ssim_kernel(uint8_t* input, uint32_t input_offset, uint32_t input_stride,
                                                 uint8_t* recon, int32_t recon_offset, uint32_t recon_stride,
                                                 uint32_t area_width, uint32_t area_height, bool hbd, double ac_bias) {
    uint8_t        m     = 1;
    const uint32_t count = area_width * area_height;

    // SSIM
    uint64_t spatial_distortion;
    double   ssim_score;

    // AC SAD
    uint64_t psy_distortion = 0;

    if (!hbd) {
        ssim_score = ssim(
            input + input_offset, input_stride, recon + recon_offset, recon_stride, area_width, area_height);
        if (ac_bias) {
            uint64_t ac_distortion = svt_psy_distortion(
                input + input_offset, input_stride, recon + recon_offset, recon_stride, area_width, area_height);
            psy_distortion = (uint64_t)(ac_distortion * ac_bias);
        }
    } else {
        m          = 8;
        ssim_score = ssim_hbd((uint16_t*)input + input_offset,
                              input_stride,
                              (uint16_t*)recon + recon_offset,
                              recon_stride,
                              area_width,
                              area_height);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
        if (ac_bias) {
            uint64_t ac_distortion = svt_psy_distortion_hbd((uint16_t*)input + input_offset,
                                                            input_stride,
                                                            (uint16_t*)recon + recon_offset,
                                                            recon_stride,
                                                            area_width,
                                                            area_height);
            psy_distortion         = (uint64_t)(ac_distortion * ac_bias);
        }
#endif
    }

    spatial_distortion        = (uint64_t)((1 - ssim_score) * count * 100 * 7 * m);
    uint64_t total_distortion = spatial_distortion + psy_distortion;

    return total_distortion;
}
