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
#include "definitions.h"
#include "sequence_control_set.h"
#include "mode_decision.h"
#include "md_process.h"
#include "avm_compat/av2/encoder/motion_search_facade.h"
#include "motion_estimation.h"

#include "av1me.h"
#include "enc_inter_prediction.h"
#include "rd_cost.h"
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "resize.h"
#include "mcomp.h"
#include "src_ops_process.h"
#include "utility.h"
#include "adaptive_mv_pred.h"
#include "recon_intra.h"
#include "entropy_coding.h"
#include "avm_compat/av2/encoder/rdopt.h"
#include "avm_compat/av2/encoder/compound_type.h"
#include "avm_compat/av2/encoder/reconinter_enc.h"
#include "avm_compat/av2/encoder/rdopt_utils.h"
#include "avm_compat/av2/encoder/model_rd.h"
#include "enc_intra_prediction.h"

#include "av1me.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/pred_common.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/common/warp_motion2.h"
#include "avm_compat/av2/encoder/encodemv.h"
#include "avm_compat/av2/encoder/rdopt.h"
#include "avm_compat/av2/encoder/encoder_utils.h"
#include "avm_compat/av2/encoder/encodemv.h"
#include "avm_compat/av2/encoder/palette.h"
#include "avm_compat/av2/encoder/mcomp2.h"
#include "avm_compat/av2/encoder/model_rd.h"
#include "avm_compat/avm_dsp/variance.h"
#include "avm_compat/av2/common/intra_dip.h"
#include "enc_dec_process.h"

void get_y_intra_mode_set(MB_MODE_INFO* mi, MACROBLOCKD* const xd, uint8_t* y_intra_mode_list);
void get_uv_intra_mode_set(MB_MODE_INFO* mi, uint8_t* uv_intra_mode_list);
void av2_set_y_mode_and_delta_angle(const int mode_idx, MB_MODE_INFO* const mbmi);
int  get_uv_mode_idx_from_intra_list(const uint8_t* uv_intra_mode_list, UV_PREDICTION_MODE uv_mode);

// From rdopt.c
static INLINE int is_compound_mode_disallowed(PREDICTION_MODE mode, int ref_frame0, int ref_frame1) {
    if (ref_frame0 == ref_frame1 && (mode == NEW_NEARMV || mode == NEW_NEARMV_OPTFLOW)) {
        return 1;
    }

    return 0;
}

int get_drl_refmv_count(int max_drl_bits, const MACROBLOCK* const x, const MV_REFERENCE_FRAME* ref_frame,
                        PREDICTION_MODE mode, int ref_idx, int has_second_drl, int use_amvd, int skip_mode) {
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

    if (/*x->e_mbd.mi[0]->*/ skip_mode) {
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

/* AV2 limits
  -65536 < MV_x_in_1/8 or MV_y_in_1/8 < 65536
  which means in full pel:
  -4096 < MV_x_in_full_pel or MV_y_in_full_pel < 4096

  Passed MVs should be in 1/8-pel precision
*/
static bool check_mv_validity(int_mv mv) {
    return (mv.as_mv.col > MV_LOW && mv.as_mv.col < MV_UPP && mv.as_mv.row > MV_LOW && mv.as_mv.row < MV_UPP);
}

// returns the max inter-inter compound type based on settings and block size
static MD_COMP_TYPE get_tot_comp_types_bsize(const AV2_COMMON* cm, MD_COMP_TYPE tot_comp_types, BLOCK_SIZE bsize) {
    if (!is_any_masked_compound_used(bsize) || !cm->seq_params.enable_masked_compound) {
        return MIN(tot_comp_types, MD_COMP_AVG + 1);
    }
    return (get_wedge_types_lookup(bsize) == 0) ? MIN(tot_comp_types, MD_COMP_WEDGE) : tot_comp_types;
}

// Collapse a fine-grained ME block index (in MeBlockIdx space) up to the coarsest ME
// granularity enabled for the current config (8x8 -> 16x16 -> 32x32). Since MeBlockIdx
// is a recursive quad-tree index (parent = base + (child - child_base) / 4), no lookup
// table is needed to walk up to the enclosing parent block.
static INLINE uint32_t svt_aom_collapse_me_block_idx(uint32_t me_idx, uint8_t enable_me_8x8, uint8_t enable_me_16x16) {
    if (!enable_me_8x8) {
        if (me_idx >= ME_BLOCK_COUNT_NO_8X8) {
            me_idx = ME_BLOCK_16x16_0 + (me_idx - ME_BLOCK_COUNT_NO_8X8) / 4;
        }
        assert(me_idx < ME_BLOCK_COUNT_NO_8X8);
        if (!enable_me_16x16) {
            if (me_idx >= ME_BLOCK_COUNT_NO_16X16) {
                me_idx = ME_BLOCK_32x32_0 + (me_idx - ME_BLOCK_COUNT_NO_16X16) / 4;
            }
            assert(me_idx < ME_BLOCK_COUNT_NO_16X16);
        }
    }
    return me_idx;
}

/*
Get the ME offset for a given block (the offset used to locate the PA MVs from the parent PCS).

The returned value is a MeBlockIdx (see pcs.h): a recursive quad-tree index where, at every
recursion level, the quadrant occupied by the block within its parent is numbered in raster
order (TL = 0, TR = 1, BL = 2, BR = 3). This is the same index used to store/look-up ME search
results in me_ctx->p_sb_best_sad/p_sb_best_mv and in pcs->pa_me_data->me_results (see
construct_me_candidate_array), so no lookup table is needed to convert between index spaces.
*/
uint32_t svt_aom_get_me_block_offset(const uint32_t org_x, const uint32_t org_y, const BLOCK_SIZE bsize,
                                     const uint8_t enable_me_8x8, const uint8_t enable_me_16x16) {
    const int      bwidth     = block_size_wide[bsize];
    const int      bheight    = block_size_high[bsize];
    const uint32_t max_length = MIN(bwidth, bheight);

    // Quadrant occupied by the block within its parent, at each recursion level.
    const uint32_t quad_32x32 = ((org_y & 32) ? 2 : 0) + ((org_x & 32) ? 1 : 0);
    const uint32_t quad_16x16 = ((org_y & 16) ? 2 : 0) + ((org_x & 16) ? 1 : 0);
    const uint32_t quad_8x8   = ((org_y & 8) ? 2 : 0) + ((org_x & 8) ? 1 : 0);

    uint32_t me_idx;
    switch (max_length) {
    case 4:
    case 8:
        me_idx = ME_BLOCK_8x8_0 + quad_32x32 * 16 + quad_16x16 * 4 + quad_8x8;
        break;
    case 16:
        me_idx = ME_BLOCK_16x16_0 + quad_32x32 * 4 + quad_16x16;
        break;
    case 32:
        me_idx = ME_BLOCK_32x32_0 + quad_32x32;
        break;
    default:
        me_idx = ME_BLOCK_64x64;
        break;
    }

    return svt_aom_collapse_me_block_idx(me_idx, enable_me_8x8, enable_me_16x16);
}

// Given one reference frame, indicate if ME data is valid
bool svt_aom_is_me_data_present(uint32_t me_cand_offset, const MeCandidate* me_results, int ref) {
    const MeCandidate* me_block_results = &me_results[me_cand_offset];
    return svt_aom_me_cand_valid(&me_block_results[ref]);
}

bool svt_aom_has_exact_me_block(uint32_t org_x, uint32_t org_y, BLOCK_SIZE bsize, uint8_t enable_me_8x8,
                                uint8_t enable_me_16x16) {
    const uint32_t width  = block_size_wide[bsize];
    const uint32_t height = block_size_high[bsize];
    if (width != height || width < 8 || width > 64 || org_x % width || org_y % height) {
        return false;
    }
    return width >= 32 || (enable_me_16x16 && (width == 16 || enable_me_8x8));
}

// Max intra block dimension for a given intra_max_size_level
int svt_aom_get_intra_max_dim(uint8_t intra_max_size_level) {
    static const int intra_max_dim[3] = {64, 256, 128};
    assert(intra_max_size_level < 3);
    return intra_max_dim[intra_max_size_level];
}

void svt_aom_set_blk_cctx_type(MACROBLOCKD* xd, int row_offset, int col_offset, CctxType cctx_type) {
    const struct macroblockd_plane* const pd = &xd->plane[AVM_PLANE_U];
    const BLOCK_SIZE uv_bs = get_mb_plane_block_size(xd, xd->mi[0], AVM_PLANE_U, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    uv_tx = max_txsize_rect_lookup[uv_bs];
    const int        txw   = tx_size_wide_unit[uv_tx];
    const int        txh   = tx_size_high_unit[uv_tx];
    for (int r = 0; r < mi_size_high[uv_bs]; r += txh) {
        for (int c = 0; c < mi_size_wide[uv_bs]; c += txw) {
            update_cctx_array(xd, r, c, row_offset, col_offset, uv_tx, cctx_type);
        }
    }
}

void svt_aom_get_blk_cctx_types(const MACROBLOCKD* xd, CctxType cctx_types[MAX_TXB_COUNT_UV]) {
    const struct macroblockd_plane* const pd = &xd->plane[AVM_PLANE_U];
    const BLOCK_SIZE uv_bs = get_mb_plane_block_size(xd, xd->mi[0], AVM_PLANE_U, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    uv_tx = max_txsize_rect_lookup[uv_bs];
    const int        txw   = tx_size_wide_unit[uv_tx];
    const int        txh   = tx_size_high_unit[uv_tx];
    int              i     = 0;
    for (int r = 0; r < mi_size_high[uv_bs]; r += txh) {
        for (int c = 0; c < mi_size_wide[uv_bs]; c += txw) {
            assert(i < MAX_TXB_COUNT_UV);
            cctx_types[i++] = av2_get_cctx_type(xd, r, c);
        }
    }
}

void svt_aom_set_blk_cctx_types(MACROBLOCKD* xd, int row_offset, int col_offset,
                                const CctxType cctx_types[MAX_TXB_COUNT_UV]) {
    const struct macroblockd_plane* const pd = &xd->plane[AVM_PLANE_U];
    const BLOCK_SIZE uv_bs = get_mb_plane_block_size(xd, xd->mi[0], AVM_PLANE_U, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    uv_tx = max_txsize_rect_lookup[uv_bs];
    const int        txw   = tx_size_wide_unit[uv_tx];
    const int        txh   = tx_size_high_unit[uv_tx];
    int              i     = 0;
    for (int r = 0; r < mi_size_high[uv_bs]; r += txh) {
        for (int c = 0; c < mi_size_wide[uv_bs]; c += txw) {
            // More than MAX_TXB_COUNT_UV chroma TXs only in 4:2:2 / 4:4:4, for a chroma block of at least 64x64,
            // which CCTX does not allow
            update_cctx_array(
                xd, r, c, row_offset, col_offset, uv_tx, i < MAX_TXB_COUNT_UV ? cctx_types[i] : CCTX_NONE);
            ++i;
        }
    }
}

static void append_me_search_mv(Mv* mvs, uint8_t* count, uint8_t capacity, Mv mv) {
    for (uint8_t i = 0; i < *count; i++) {
        if (mvs[i].as_int == mv.as_int) {
            return;
        }
    }
    if (*count < capacity) {
        mvs[(*count)++] = mv;
    }
}

// Gather distinct candidate MVs from overlapping PA squares
uint8_t svt_aom_get_me_search_mvs(const PictureParentControlSet* ppcs, uint32_t org_x, uint32_t org_y, BLOCK_SIZE bsize,
                                  int ref, Mv inherited_mv, Mv mvs[MAX_MD_ME_SEARCH_MVS]) {
    const uint32_t width  = block_size_wide[bsize];
    const uint32_t height = block_size_high[bsize];
    // A 4x4 block uses the smallest enabled PA size: 8x8, otherwise 16x16 or 32x32.
    const uint32_t min_me_size = !ppcs->enable_me_16x16 ? 32 : !ppcs->enable_me_8x8 ? 16 : 8;
    // Capping seeds at 64 gives an aligned 128x128 block four PA 64x64 candidates.
    uint32_t seed_size = MIN(64, MAX(min_me_size, MIN(width, height)));
    uint8_t  count     = 0;
    // Keep the MV already copied from the PA block mapped to this MD block.
    append_me_search_mv(mvs, &count, MAX_MD_ME_SEARCH_MVS, inherited_mv);

    // Shrink to alignment: a shifted 32x32 at (0,16) uses four PA 16x16 squares when enabled.
    while (seed_size > min_me_size && (org_x % seed_size || org_y % seed_size)) {
        seed_size >>= 1;
    }

    const uint32_t end_x = MIN(org_x + width, ppcs->aligned_width);
    const uint32_t end_y = MIN(org_y + height, ppcs->aligned_height);
    if (org_x < end_x && org_y < end_y) {
        // Fall back to coarser overlapping squares when a contained tiling exceeds the seed budget.
        while (seed_size < 64 &&
               ((end_x - 1) / seed_size - org_x / seed_size + 1) * ((end_y - 1) / seed_size - org_y / seed_size + 1) >
                   MAX_MD_ME_SEARCH_MVS - 2) {
            seed_size <<= 1;
        }
        const BLOCK_SIZE            seed_bsize = seed_size == 8 ? BLOCK_8X8
            : seed_size == 16                                   ? BLOCK_16X16
            : seed_size == 32                                   ? BLOCK_32X32
                                                                : BLOCK_64X64;
        const uint32_t              b64_cols   = (ppcs->aligned_width + 63) / 64;
        const MotionEstimationData* me_data    = ppcs->pa_me_data;
        // If 8x8 is the minimum, shifted 8x8 at (4,0) uses PA squares at (0,0) and (8,0).
        for (uint32_t y = org_y / seed_size * seed_size; y < end_y; y += seed_size) {
            for (uint32_t x = org_x / seed_size * seed_size; x < end_x; x += seed_size) {
                const uint32_t b64_idx = (y / 64) * b64_cols + x / 64;
                const uint32_t me_idx  = svt_aom_get_me_block_offset(
                    x, y, seed_bsize, ppcs->enable_me_8x8, ppcs->enable_me_16x16);
                const uint32_t     cand_offset = me_idx * me_data->max_cand;
                const MeCandidate* me_results  = me_data->me_results[b64_idx];
                if (svt_aom_is_me_data_present(cand_offset, me_results, ref)) {
                    const Mv pa_mv = me_results[cand_offset + ref].mv;
                    Mv       mv;
                    mv.x = pa_mv.x * 8;
                    mv.y = pa_mv.y * 8;
                    append_me_search_mv(mvs, &count, MAX_MD_ME_SEARCH_MVS - 1, mv);
                }
            }
        }
    }
    const Mv zero_mv = {{0, 0}};
    append_me_search_mv(mvs, &count, MAX_MD_ME_SEARCH_MVS, zero_mv);
    return count;
}

static COMPOUND_TYPE to_av1_compound_lut[] = {COMPOUND_AVERAGE, COMPOUND_DIFFWTD, COMPOUND_WEDGE};

static void determine_compound_mode(ModeDecisionContext* ctx, ModeDecisionCandidate* cand, MD_COMP_TYPE cur_type,
                                    const INTERINTER_COMPOUND_DATA* comp) {
    MB_MODE_INFO* mbmi         = &cand->mbmi;
    mbmi->interinter_comp.type = to_av1_compound_lut[cur_type];
    switch (cur_type) {
    case MD_COMP_AVG:
        mbmi->comp_group_idx = 0;
        break;
    case MD_COMP_DIFF0:
        mbmi->comp_group_idx = 1;
        assert(comp);
        mbmi->interinter_comp.mask_type = comp->mask_type;
        break;
    case MD_COMP_WEDGE:
        mbmi->comp_group_idx = 1;
        assert(comp);
        mbmi->interinter_comp.wedge_sign  = comp->wedge_sign;
        mbmi->interinter_comp.wedge_index = comp->wedge_index;
        break;
    default:
        SVT_ERROR("not used comp type\n");
        assert(0);
        break;
    }
    mbmi->interinter_comp.wedge_boundary_index = get_wedge_boundary_type(ctx->blk_geom->bsize);
    mbmi->interinter_comp.seg_mask             = ctx->diffwtd_seg_mask;
}

// Move the MV to the closest position that has the phase of the ref_mv at a half-pel or finer precision (the MV may be
// on the precision grid, or compliant with the phase of another ref_mv)
static INLINE int snap_mv_comp_to_ref_mv_phase(int mv_comp, int ref_mv_comp, int radix) {
    int delta = ((ref_mv_comp - mv_comp) % radix + radix) % radix;
    if (delta > (radix >> 1)) {
        delta -= radix;
    }
    return mv_comp + delta;
}

static INLINE void snap_mv_to_ref_mv_phase(MV* mv, const MV ref_mv, MvSubpelPrecision pb_mv_precision) {
    assert(pb_mv_precision >= MV_PRECISION_HALF_PEL);
    const int radix = 1 << (MV_PRECISION_ONE_EIGHTH_PEL - pb_mv_precision);
    mv->row         = snap_mv_comp_to_ref_mv_phase(mv->row, ref_mv.row, radix);
    mv->col         = snap_mv_comp_to_ref_mv_phase(mv->col, ref_mv.col, radix);
}

// For subpel precision MVs, ensure the MV can be signaled with the set precision, based
// on the ref_mv. If not, adjust the MV so it can be signaled.  For example, (11, 5) could
// not be signaled with ref_mv (10, 4) using quarter-pel precision. For fullpel (or lower)
// precision, the ref_mvs will have their precision reduced via lower_mv_precision when
// constructing the MVs at the decoder, so this padding is unnecessary (spec 5.20.7.13).
static INLINE void make_mv_precision_compliant(MACROBLOCKD* xd, MB_MODE_INFO* mbmi, int idx) {
    const int    ref_mv_idx = get_ref_mv_idx(mbmi, idx);
    const int_mv ref_mv     = av2_get_ref_mv_from_stack(idx, mbmi->ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, mbmi);

    // Ensure the current MV can be signaled with the selected MV precision.
    if (mbmi->pb_mv_precision >= MV_PRECISION_HALF_PEL) {
        snap_mv_to_ref_mv_phase(&mbmi->mv[idx].as_mv, ref_mv.as_mv, mbmi->pb_mv_precision);
        svt_aom_assert_err(mbmi->use_amvd ||
                               is_this_mv_precision_compliant((MV){mbmi->mv[idx].as_mv.row - ref_mv.as_mv.row,
                                                                   mbmi->mv[idx].as_mv.col - ref_mv.as_mv.col},
                                                              mbmi->pb_mv_precision),
                           "Invalid MV precision");
    } else {
        lower_mv_precision(&mbmi->mv[idx].as_mv, mbmi->pb_mv_precision);
        svt_aom_assert_err(is_this_mv_precision_compliant(mbmi->mv[idx].as_mv, mbmi->pb_mv_precision),
                           "Invalid MV precision");
    }
}

// Returns the drl index corresponding to the lowest rate, determined by DRL rate + MV diff weight.
// All callers should have a mode with a NEWMV component. Ensure relevant fields in mbmi are set before
// calling this function.
//
// Performs a loop over possible DRL indices for the passed mbmi. For modes which signal a second DRL, the
// looping is done over idx 1 (corresponding to the DRL of the second reference). This will apply when
// called for NEAR_NEWMV (all other callers are expected to have only one DRL). When testing for the
// second DRL, the mbmi->ref_mv_idx[0] - which is the DRL of the first ref - must be set before
// calling this function.
int av2_choose_best_mvref(const AV2_COMMON* const cm, ModeDecisionContext* ctx, MB_MODE_INFO* mbmi) {
    // Ranking the DRL indices is rate work, and the stack it reads is not built when the fast rate is off
    // (svt2_generate_mvp_table). Take the first entry, the same choice inject_zz_backup_candidate makes.
    if (ctx->shut_fast_rate) {
        return 0;
    }
    MACROBLOCK* const  x              = ctx->av2x;
    MACROBLOCKD* const xd             = &x->e_mbd;
    const int          ref_mv_idx_idx = has_second_drl(mbmi) ? 1 : 0;
    const int          max_drl_bits   = cm->features.max_drl_bits;
    int                best_drli      = 0;
    int                best_rate      = INT32_MAX;

    const int max_drl = get_drl_refmv_count(max_drl_bits,
                                            x,
                                            mbmi->ref_frame,
                                            mbmi->mode,
                                            ref_mv_idx_idx,
                                            has_second_drl(mbmi),
                                            mbmi->use_amvd,
                                            mbmi->skip_mode);

    // At half-pel and quarter-pel precision, the MV is only compliant with the phase of the ref_mv
    // (make_mv_precision_compliant() is applied once the DRL entry is selected), so cost each DRL entry with its phase
    const int_mv saved_mv[2] = {mbmi->mv[0], mbmi->mv[1]};
    for (int drli = 0; drli < max_drl; drli++) {
        mbmi->ref_mv_idx[ref_mv_idx_idx] = drli;
        if (mbmi->pb_mv_precision >= MV_PRECISION_HALF_PEL && mbmi->pb_mv_precision < MV_PRECISION_ONE_EIGHTH_PEL) {
            for (int idx = 0; idx < 1 + has_second_ref(mbmi); idx++) {
                const int_mv ref_mv = av2_get_ref_mv_from_stack(
                    idx, mbmi->ref_frame, get_ref_mv_idx(mbmi, idx), /*x->mbmi_ext*/ xd, mbmi);
                mbmi->mv[idx] = saved_mv[idx];
                snap_mv_to_ref_mv_phase(&mbmi->mv[idx].as_mv, ref_mv.as_mv, mbmi->pb_mv_precision);
            }
        }
        int rate = get_drl_cost(ctx, max_drl_bits, mbmi, &ctx->md_rate_est_ctx->mode_costs);
        rate += get_mv_diff_cost(cm, xd, mbmi, &ctx->md_rate_est_ctx->mv_costs);

        if (rate < best_rate) {
            best_rate = rate;
            best_drli = drli;
        }
    }
    mbmi->mv[0] = saved_mv[0];
    mbmi->mv[1] = saved_mv[1];
    return best_drli;
}

static void mode_decision_cand_bf_dctor(Ptr p) {
    ModeDecisionCandidateBuffer* obj = (ModeDecisionCandidateBuffer*)p;
    obj->pred                        = NULL;
    obj->rec_coeff                   = NULL;
    obj->quant                       = NULL;
    obj->residual                    = NULL;
    obj->recon                       = NULL;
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
SvtErrorType svt_aom_mode_decision_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, PictureBufferDesc* pred,
                                                PictureBufferDesc* rec_coeff, PictureBufferDesc* quant,
                                                PictureBufferDesc* residual, PictureBufferDesc* recon,
                                                uint64_t* fast_cost, uint64_t* full_cost, uint64_t* full_cost_ssim) {
    buffer_ptr->dctor          = mode_decision_cand_bf_dctor;
    buffer_ptr->cand           = NULL;
    buffer_ptr->pred           = pred;
    buffer_ptr->rec_coeff      = rec_coeff;
    buffer_ptr->quant          = quant;
    buffer_ptr->residual       = residual;
    buffer_ptr->recon          = recon;
    buffer_ptr->fast_cost      = fast_cost;
    buffer_ptr->full_cost      = full_cost;
    buffer_ptr->full_cost_ssim = full_cost_ssim;
    return SVT_ErrorNone;
}

SvtErrorType svt_aom_mode_decision_scratch_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, uint16_t sb_size,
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
    double_width_picture_buffer_desc_init_data.max_width              = sb_size;
    double_width_picture_buffer_desc_init_data.max_height             = sb_size;
    double_width_picture_buffer_desc_init_data.bit_depth              = SVT_SIXTEEN_BIT;
    double_width_picture_buffer_desc_init_data.color_format           = SVT_YUV420;
    double_width_picture_buffer_desc_init_data.buffer_enable_mask     = PICTURE_BUFFER_DESC_FULL_MASK;
    double_width_picture_buffer_desc_init_data.border                 = 0;
    double_width_picture_buffer_desc_init_data.split_mode             = false;
    thirty_two_width_picture_buffer_desc_init_data.max_width          = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.max_height         = sb_size;
    thirty_two_width_picture_buffer_desc_init_data.bit_depth          = SVT_THIRTYTWO_BIT;
    thirty_two_width_picture_buffer_desc_init_data.color_format       = SVT_YUV420;
    thirty_two_width_picture_buffer_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    thirty_two_width_picture_buffer_desc_init_data.border             = 0;
    thirty_two_width_picture_buffer_desc_init_data.split_mode         = false;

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
static bool mv_is_already_injected(ModeDecisionContext* ctx, int_mv mv0, int_mv mv1, MV_REFERENCE_FRAME ref_type) {
    if (ctx->injected_mv_count == 0) {
        return false;
    }

    // Unipred Candidate
    if (ref_type < INTER_REFS_PER_FRAME) {
        // First check the validity of the candidate MV, and exit if invalid MV
        if (ctx->corrupted_mv_check && !check_mv_validity(mv0)) {
            return true;
        }

        for (int cand_idx = 0; cand_idx < ctx->injected_mv_count; cand_idx++) {
            if (ctx->injected_ref_types[cand_idx] == ref_type && ctx->injected_mvs[cand_idx][0].as_int == mv0.as_int) {
                return true;
            }
        }
    } else { // Bipred Candidate
        // First check the validity of the candidate MV, and exit if invalid MV
        if (ctx->corrupted_mv_check && (!check_mv_validity(mv0) || !check_mv_validity(mv1))) {
            return true;
        }

        for (int cand_idx = 0; cand_idx < ctx->injected_mv_count; cand_idx++) {
            if (ctx->injected_ref_types[cand_idx] == ref_type && ctx->injected_mvs[cand_idx][0].as_int == mv0.as_int &&
                ctx->injected_mvs[cand_idx][1].as_int == mv1.as_int) {
                return true;
            }
        }
    }
    return false;
}

bool svt_aom_is_valid_unipred_ref(ModeDecisionContext* ctx, uint8_t inter_cand_group, int ref) {
    if (!ctx->ref_pruning_ctrls.enabled) {
        return true;
    }
    if (!ctx->ref_filtering_res[inter_cand_group][ref].do_ref &&
        ((ref > 1) || !ctx->ref_pruning_ctrls.closest_refs[inter_cand_group])) {
        return false;
    } else {
        return true;
    }
}

// Determine if the MV-to-MVP difference satisfies the mv_diff restriction
static bool is_valid_mv_diff(ModeDecisionContext* ctx, const AV2_COMMON* const cm, MB_MODE_INFO* mbmi,
                             MACROBLOCKD* xd) {
    if (!ctx->corrupted_mv_check) {
        return true;
    }
    const uint8_t mv_diff_max_bit    = MV_IN_USE_BITS;
    const int     jmvd_base_ref_list = get_joint_mvd_base_ref_list(cm, mbmi);
    if ((mbmi->mode == WARPMV && mbmi->warpmv_with_mvd_flag) || have_newmv_in_each_reference(mbmi->mode) ||
        mbmi->mode == NEW_NEARMV || mbmi->mode == NEW_NEARMV_OPTFLOW ||
        (is_joint_mvd_coding_mode(mbmi->mode) && jmvd_base_ref_list == 0)) {
        // Get the ref_mv and compute the MV diff rate for the first ref
        const int ref_mv_idx = get_ref_mv_idx(mbmi, 0);
        int_mv    ref_mv     = av2_get_ref_mv_from_stack(0, mbmi->ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, mbmi);
        if (abs(mbmi->mv[0].as_mv.col - ref_mv.as_mv.col) > (1 << mv_diff_max_bit) ||
            abs(mbmi->mv[0].as_mv.row - ref_mv.as_mv.row) > (1 << mv_diff_max_bit)) {
            return false;
        }
    }
    if ((have_newmv_in_each_reference(mbmi->mode) && has_second_ref(mbmi)) || mbmi->mode == NEAR_NEWMV ||
        mbmi->mode == NEAR_NEWMV_OPTFLOW || (is_joint_mvd_coding_mode(mbmi->mode) && jmvd_base_ref_list == 1)) {
        // Get the ref_mv and compute the MV diff rate for the second ref
        const int ref_mv_idx = get_ref_mv_idx(mbmi, 1);
        int_mv    ref_mv     = av2_get_ref_mv_from_stack(1, mbmi->ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, mbmi);
        if (abs(mbmi->mv[1].as_mv.col - ref_mv.as_mv.col) > (1 << mv_diff_max_bit) ||
            abs(mbmi->mv[1].as_mv.row - ref_mv.as_mv.row) > (1 << mv_diff_max_bit)) {
            return false;
        }
    }
    return true;
}

// The view of a reference at its frame origin (buf / buf8 there too: the callers move them to the block). 8-bit
// encodes: the 8-bit reference only, the 16-bit view keeps its layout and no samples; 10-bit encodes: the 16-bit one.
// False when the reference does not exist.
static bool svt2_set_ref_view(PictureControlSet* pcs, const MACROBLOCKD* xd, struct buf_2d* pre,
                              MV_REFERENCE_FRAME rf) {
    const bool               lbd     = xd->bd == AVM_BITS_8;
    const PictureBufferDesc* ref_pic = lbd ? svt_aom_get_ref_pic_buffer(pcs, rf)
                                           : svt_aom_get_ref_pic16b_buffer(pcs, rf);
    if (!ref_pic) {
        return false;
    }
    pre->buf0        = lbd ? NULL : (uint16_t*)ref_pic->y_buffer;
    pre->buf         = pre->buf0;
    pre->stride      = (int)ref_pic->y_stride;
    pre->width       = (int)ref_pic->width;
    pre->height      = (int)ref_pic->height;
    pre->crop_width  = (int)ref_pic->width;
    pre->crop_height = (int)ref_pic->height;
    pre->buf8_0      = lbd ? ref_pic->y_buffer : NULL;
    pre->buf8        = pre->buf8_0;
    pre->stride8     = lbd ? (int)ref_pic->y_stride : 0;
    return true;
}

static bool svt2_setup_subpel_ms_params(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                        const ModeDecisionCandidate* cand, const MV* ref_mv, BLOCK_SIZE bsize,
                                        SUBPEL_MOTION_SEARCH_PARAMS* ms_params, struct buf_2d* src_struct) {
    AV2_COMMON*        cm = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd = &ctx->av2x->e_mbd;

    struct macroblockd_plane* pd = &xd->plane[0];
    if (is_tip_ref_frame(cand->mbmi.ref_frame[0])) {
        assert(cm->seq_params.enable_tip && cm->features.tip_frame_mode);
        assert(cm->tip_ref.tip_frame != NULL);
        if (!cm->seq_params.enable_tip || !cm->features.tip_frame_mode || !cm->tip_ref.tip_frame) {
            return false;
        }
        assert(!has_second_ref(&cand->mbmi));

        // Match AVM's setup_buffer_ref_mvs_inter() and prediction-reference
        // selection: search the generated TIP picture, not its two source refs.

        const YV12_BUFFER_CONFIG* tip_buf = &cm->tip_ref.tip_frame->buf;
        if (xd->bd == AVM_BITS_8) {
            // 8-bit encodes: the 8-bit TIP picture (there is no 16-bit one), at the block and at the frame origin
            // as the 16-bit one of 10-bit encodes; the 16-bit view keeps the layout only
            pd->pre[0].buf0        = NULL;
            pd->pre[0].buf         = NULL;
            pd->pre[0].width       = tip_buf->y_width;
            pd->pre[0].height      = tip_buf->y_height;
            pd->pre[0].crop_width  = tip_buf->y_crop_width;
            pd->pre[0].crop_height = tip_buf->y_crop_height;
            pd->pre[0].stride      = tip_buf->y_stride;
            pd->pre[0].buf8_0      = tip_buf->buffers8[0];
            pd->pre[0].buf8        = tip_buf->buffers8[0] + (ptrdiff_t)(MI_SIZE * xd->mi_row) * tip_buf->y_stride +
                MI_SIZE * xd->mi_col;
            pd->pre[0].stride8 = tip_buf->y_stride;
        } else {
            setup_pred_plane(&pd->pre[0],
                             tip_buf->y_buffer,
                             tip_buf->y_width,
                             tip_buf->y_height,
                             tip_buf->y_crop_width,
                             tip_buf->y_crop_height,
                             tip_buf->y_stride,
                             xd->mi_row,
                             xd->mi_col,
                             NULL,
                             0,
                             0,
                             NULL);
            pd->pre[0].buf8    = NULL;
            pd->pre[0].buf8_0  = NULL;
            pd->pre[0].stride8 = 0;
        }
    } else if (!svt2_set_ref_view(pcs, xd, &pd->pre[0], cand->mbmi.ref_frame[0])) {
        return false;
    }
    if (has_second_ref(&cand->mbmi) && !svt2_set_ref_view(pcs, xd, &pd->pre[1], cand->mbmi.ref_frame[1])) {
        return false;
    }
    // Destination buffer (16-bit pred_buf16). ctx->pred_buf16 is a flat [MAX_SB_SQUARE]
    // array, so its row stride is MAX_SB_SIZE; ctx->pred_stride16 is never assigned.
    pd->dst.buf    = ctx->pred_buf16[0];
    pd->dst.stride = MAX_SB_SIZE;
    // 8-bit encodes: the 8-bit destination of the warp searches, an 8-bit scratch in the same memory
    if (xd->bd == AVM_BITS_8) {
        pd->dst.buf8    = (uint8_t*)ctx->pred_buf16[0];
        pd->dst.stride8 = MAX_SB_SIZE;
    } else {
        pd->dst.buf8    = NULL;
        pd->dst.stride8 = 0;
    }

    // The source of the search: 8-bit encodes the 8-bit picture (the 8-bit views of the block are kept, the 16-bit
    // view keeps its layout and no samples), 10-bit encodes the 16-bit one
    const bool         lbd       = xd->bd == AVM_BITS_8;
    PictureBufferDesc* input_pic = lbd ? pcs->ppcs->enhanced_pic : pcs->input_frame16bit;
    if (!input_pic) {
        return false;
    }
    const uint32_t input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    *src_struct                       = ctx->av2x->plane[0].src;
    src_struct->buf                   = lbd ? NULL : ((uint16_t*)input_pic->y_buffer) + input_origin_index;
    src_struct->buf0                  = lbd ? NULL : (uint16_t*)input_pic->y_buffer;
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

// MV rate of the coded MVDs at mvs, without the sign that is derived
static int svt2_mvd_sign_mv_rate(ModeDecisionContext* ctx, const MV mvs[2], const MV ref_mvs[2], int start, int num_mvd,
                                 MvSubpelPrecision precision, const MvdSignState* s, int th) {
    const MvCosts* mv_costs = &ctx->md_rate_est_ctx->mv_costs;
    int            rate     = 0;
    for (int ref = start; ref < start + num_mvd; ref++) {
        rate += av2_mv_bit_cost(&mvs[ref], &ref_mvs[ref], precision, mv_costs, MV_COST_WEIGHT, 0);
    }
    if (s->num_nonzero >= th) {
        rate -= (int)ROUND_POWER_OF_TWO_64(
            (int64_t)mv_costs->nmv_sign_cost[s->last_comp][s->last_sign] * MV_COST_WEIGHT, 7);
    }
    return rate;
}

// Model RD of mbmi at mvs: luma prediction + curve-fit residual model + MV rate.
static int64_t svt2_mvd_sign_model_rd(PictureControlSet* pcs, ModeDecisionContext* ctx, MB_MODE_INFO* mbmi,
                                      const MV mvs[2], int mv_rate, bool have_pred) {
    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;
    if (!have_pred) {
        return RDCOST(x->rdmult, mv_rate, 0);
    }
    AV2_COMMON* const cm    = pcs->ppcs->av2_cm;
    const BLOCK_SIZE  bsize = ctx->blk_geom->bsize;
    mbmi->mv[0].as_mv       = mvs[0];
    mbmi->mv[1].as_mv       = mvs[1];
    int     rate_sum        = 0;
    int64_t dist_sum        = 0;
    // The prediction at the MD bit depth, in the destination of xd; the model RD compares it with the source views of
    // x at the same depth
    if (ctx->hbd_md) {
        const BUFFER_SET dst = {{ctx->pred_buf16[0], NULL, NULL}, {MAX_SB_SIZE, 0, 0}};
        av2_enc_build_inter_predictor(cm, xd, xd->mi_row, xd->mi_col, &dst, bsize, AVM_PLANE_Y, AVM_PLANE_Y);
        model_rd_for_sb_with_curvfit(cm, bsize, x, xd, 0, 0, &rate_sum, &dist_sum, NULL, NULL, NULL, NULL, NULL);
    } else {
        const BufferSetLbd dst = {{xd->plane[0].dst.buf8, NULL, NULL}, {xd->plane[0].dst.stride8, 0, 0}};
        av2_enc_build_inter_predictor_lbd(cm, xd, xd->mi_row, xd->mi_col, &dst, bsize, AVM_PLANE_Y, AVM_PLANE_Y);
        model_rd_for_sb_with_curvfit_lbd(cm, bsize, x, xd, 0, 0, &rate_sum, &dist_sum, NULL, NULL, NULL, NULL, NULL);
    }
    return RDCOST(x->rdmult, mv_rate + rate_sum, dist_sum);
}

/*
When MVD sign derivation (enable_mvd_sign_derive)applies, the decoder does not read the sign of the last non-zero
coded MVD component: it takes it from the parity of the MVD sum. If the candidate's MVD(s) do not satisfy that, adjust the MVD(s)
and keep the one with the lowest model RD: build the luma prediction,
estimate its residual rate/distortion with the curve-fit model, and add the MV rate without the derived sign.
- One coded MVD: each position of the 3x3 neighbourhood (-1/0/+1 step at pb_mv_precision in row and col) whose
  parity is valid. For JOINT_NEWMV(_OPTFLOW) the other MV is
  re-derived.
- Two coded MVDs (NEW_NEWMV(_OPTFLOW)): one component at a time, +1 then -1 step, in coding order (ref 0 row/col,
  ref 1 row/col).

This runs at injection. The candidate's MVs are only changed here, so no later predictor rebuild is needed.
Returns false when no valid position exists (the candidate must then not be injected).
*/
static bool svt2_mvd_sign_derive_adjust(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    const AV2_COMMON* const cm   = pcs->ppcs->av2_cm;
    MACROBLOCK* const       x    = ctx->av2x;
    MACROBLOCKD* const      xd   = &x->e_mbd;
    MB_MODE_INFO* const     mbmi = &cand->mbmi;

    if (!is_mvd_sign_derive_allowed(cm, xd, mbmi)) {
        return true;
    }
    MV        ref_mvs[2] = {kZeroMv, kZeroMv}, mvds[2] = {kZeroMv, kZeroMv};
    int       start   = 0;
    const int num_mvd = svt_av2_get_coded_mvds(cm, xd, mbmi, ref_mvs, mvds, &start);
    const int th      = get_derive_sign_nzero_th(mbmi);
    if (!num_mvd) {
        return true;
    }
    MvdSignState state;
    svt_av2_get_mvd_sign_state(mvds, start, num_mvd, mbmi->pb_mv_precision, &state);
    if (svt_av2_mvd_sign_is_derivable(&state, th)) {
        return true;
    }

    const BLOCK_SIZE        bsize       = ctx->blk_geom->bsize;
    const MvSubpelPrecision precision   = mbmi->pb_mv_precision;
    const int               is_adaptive = enable_adaptive_mvd_resolution(cm, mbmi);
    const int               is_compound = has_second_ref(mbmi);
    const int               num_refs    = 1 + is_compound;
    const bool              joint       = is_joint_mvd_coding_mode(mbmi->mode);
    const int               jmvd_base   = joint ? get_joint_mvd_base_ref_list(cm, mbmi) : 0;
    const int               mv_delta    = 1 << (MV_PRECISION_ONE_EIGHTH_PEL - precision);
    assert(!is_adaptive);

    MB_MODE_INFO* mi0org;
    SAVE_MI(mi0org, xd->mi[0]);
    SET_MI(xd->mi[0], mbmi);
    const struct buf_2d saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d saved_pre1 = xd->plane[0].pre[1];
    const struct buf_2d saved_dst  = xd->plane[0].dst;
    const struct buf_2d saved_src  = x->plane[0].src;

    // Ref MVs of both lists
    for (int ref = 0; ref < num_refs; ref++) {
        if (ref < start || ref >= start + num_mvd) {
            ref_mvs[ref] = av2_get_ref_mv_from_stack(ref, mbmi->ref_frame, get_ref_mv_idx(mbmi, ref), xd, mbmi).as_mv;
        }
    }
    // MV limits per reference and the source (x->plane[0].src), as for the other MD subpel searches
    SUBPEL_MOTION_SEARCH_PARAMS ms[2];
    struct buf_2d               src_struct;
    bool                        have_pred = true;
    for (int ref = 0; ref < num_refs && have_pred; ref++) {
        have_pred = svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mvs[ref], bsize, &ms[ref], &src_struct);
    }
    // Luma prediction setup, as the MD inter prediction: the references at the frame origin (the two TIP sources for a
    // TIP reference) and the destination, a scratch, through the views of the MD bit depth
    if (have_pred && ctx->hbd_md) {
        // The 10-bit MD: the 16-bit references and destination, no 8-bit view
        const TIP* const          tip_ref = &pcs->ppcs->av2_cm->tip_ref;
        const bool                is_tip  = is_tip_ref_frame(mbmi->ref_frame[0]);
        struct macroblockd_plane* pd      = &xd->plane[0];
        for (int ref = 0; ref < (is_tip ? 2 : num_refs); ref++) {
            if (is_tip) {
                const YV12_BUFFER_CONFIG* tip_buf = &tip_ref->ref_frame_buffer[ref]->buf;
                pd->pre[ref].buf0                 = tip_buf->buffers[0];
                pd->pre[ref].buf                  = tip_buf->buffers[0];
                pd->pre[ref].stride               = tip_buf->strides[0];
                pd->pre[ref].width                = tip_buf->widths[0];
                pd->pre[ref].height               = tip_buf->heights[0];
                pd->pre[ref].crop_width           = tip_buf->crop_widths[0];
                pd->pre[ref].crop_height          = tip_buf->crop_heights[0];
            } else {
                const PictureBufferDesc* ref_pic = svt_aom_get_ref_pic16b_buffer(pcs, cand->mbmi.ref_frame[ref]);
                if (!ref_pic) {
                    have_pred = false;
                    break;
                }
                pd->pre[ref].buf0   = (uint16_t*)ref_pic->buffer[0];
                pd->pre[ref].buf    = (uint16_t*)ref_pic->buffer[0];
                pd->pre[ref].stride = (int)ref_pic->stride[0];
                pd->pre[ref].width  = (int)ref_pic->width;
                pd->pre[ref].height = (int)ref_pic->height;
            }
            pd->pre[ref].buf8    = NULL;
            pd->pre[ref].stride8 = 0;
        }
        PictureBufferDesc* recon_pic = NULL;
        svt_aom_get_recon_pic(pcs, &recon_pic, true);
        pd->dst.buf     = ctx->pred_buf16[0];
        pd->dst.stride  = MAX_SB_SIZE;
        pd->dst.buf8    = NULL;
        pd->dst.stride8 = 0;
        pd->dst.width   = (int)recon_pic->width;
        pd->dst.height  = (int)recon_pic->height;
    } else if (have_pred) {
        // The 8-bit MD: the 8-bit references and destination (an 8-bit scratch in the memory of the 16-bit one), no
        // 16-bit buffer
        const TIP* const          tip_ref = &pcs->ppcs->av2_cm->tip_ref;
        const bool                is_tip  = is_tip_ref_frame(mbmi->ref_frame[0]);
        struct macroblockd_plane* pd      = &xd->plane[0];
        for (int ref = 0; ref < (is_tip ? 2 : num_refs); ref++) {
            if (is_tip) {
                const YV12_BUFFER_CONFIG* tip_buf = &tip_ref->ref_frame_buffer[ref]->buf;
                const PictureBufferDesc*  ref_pic = svt_aom_get_tip_ref_pic8_buffer(tip_ref->ref_frame_buffer[ref]);
                pd->pre[ref].buf8                 = ref_pic->buffer[0];
                pd->pre[ref].stride8              = ref_pic->stride[0];
                pd->pre[ref].width                = tip_buf->widths[0];
                pd->pre[ref].height               = tip_buf->heights[0];
                pd->pre[ref].crop_width           = tip_buf->crop_widths[0];
                pd->pre[ref].crop_height          = tip_buf->crop_heights[0];
            } else {
                const PictureBufferDesc* ref_pic = svt_aom_get_ref_pic8_buffer(pcs, cand->mbmi.ref_frame[ref]);
                if (!ref_pic) {
                    have_pred = false;
                    break;
                }
                pd->pre[ref].buf8    = ref_pic->buffer[0];
                pd->pre[ref].stride8 = ref_pic->stride[0];
                pd->pre[ref].width   = (int)ref_pic->width;
                pd->pre[ref].height  = (int)ref_pic->height;
            }
            pd->pre[ref].buf0   = NULL;
            pd->pre[ref].buf    = NULL;
            pd->pre[ref].stride = 0;
        }
        PictureBufferDesc* recon_pic = NULL;
        svt_aom_get_recon_pic(pcs, &recon_pic, false);
        pd->dst.buf8    = (uint8_t*)ctx->pred_buf16[0];
        pd->dst.stride8 = MAX_SB_SIZE;
        pd->dst.buf     = NULL;
        pd->dst.stride  = 0;
        pd->dst.width   = (int)recon_pic->width;
        pd->dst.height  = (int)recon_pic->height;
    }

    // Base MV of a coded list
    MV base_ref[2] = {ref_mvs[0], ref_mvs[1]};
    for (int ref = 0; ref < num_refs; ref++) {
        if (!is_adaptive && precision < MV_PRECISION_HALF_PEL) {
            lower_mv_precision(&base_ref[ref], precision);
        }
    }

    const MV init_mvs[2] = {mbmi->mv[0].as_mv, mbmi->mv[1].as_mv};
    MV       best_mvs[2] = {init_mvs[0], init_mvs[1]};
    int64_t  best_rd     = INT64_MAX;

    // Positions to try: lists of MVDs (at most 9)
    MV  pos_mvds[9][2];
    int num_pos = 0;
    if (num_mvd == 1) {
        // AVM av2_adjust_mvs_for_derive_sign_single_mvd(): the 3x3 neighbourhood of the coded MVD
        for (int r = -1; r <= 1; r++) {
            for (int c = -1; c <= 1; c++) {
                pos_mvds[num_pos][0] = mvds[0];
                pos_mvds[num_pos][1] = mvds[1];
                pos_mvds[num_pos][start].row += (int16_t)(r * mv_delta);
                pos_mvds[num_pos][start].col += (int16_t)(c * mv_delta);
                num_pos++;
            }
        }
    }

    for (int pos = 0; pos < num_pos; pos++) {
        MvdSignState s;
        svt_av2_get_mvd_sign_state(pos_mvds[pos], start, num_mvd, precision, &s);
        if (!svt_av2_mvd_sign_is_derivable(&s, th)) {
            continue;
        }
        MV this_mvs[2]      = {init_mvs[0], init_mvs[1]};
        this_mvs[start].row = base_ref[start].row + pos_mvds[pos][start].row;
        this_mvs[start].col = base_ref[start].col + pos_mvds[pos][start].col;
        if (have_pred && !av2_is_subpelmv_in_range(&ms[start].mv_limits, this_mvs[start])) {
            continue;
        }
        if (joint) {
            MV other_mv               = kZeroMv;
            mbmi->mv[jmvd_base].as_mv = this_mvs[jmvd_base];
            if (!get_othermv_for_jointmv_mode(
                    cm, bsize, x, mbmi, this_mvs[jmvd_base], &other_mv, precision, is_adaptive, jmvd_base)) {
                continue;
            }
            this_mvs[1 - jmvd_base] = other_mv;
        }
        const int     mv_rate = svt2_mvd_sign_mv_rate(ctx, this_mvs, ref_mvs, start, num_mvd, precision, &s, th);
        const int64_t rd      = svt2_mvd_sign_model_rd(pcs, ctx, mbmi, this_mvs, mv_rate, have_pred);
        if (rd < best_rd) {
            best_rd     = rd;
            best_mvs[0] = this_mvs[0];
            best_mvs[1] = this_mvs[1];
        }
    }

    if (num_mvd == 2) {
        // AVM av2_adjust_mvs_for_derive_sign() with two coded MVDs: change one component at a time by +1 then -1 step
        int init_last_pos = 0, init_last_sign = -1, init_num_nonzero = 0;
        for (int ref = start, cur = 0; ref < start + num_mvd; ref++) {
            for (int comp = 0; comp < 2; comp++, cur++) {
                const int c = comp == 0 ? mvds[ref].row : mvds[ref].col;
                if (c) {
                    init_last_pos  = cur;
                    init_last_sign = c < 0;
                    init_num_nonzero++;
                }
            }
        }
        assert(init_num_nonzero >= th);
        static const int offsets[2] = {1, -1};
        int              cur        = 0;
        for (int ref = start; ref < start + num_mvd; ref++) {
            for (int comp = 0; comp < 2; comp++, cur++) {
                if (cur > init_last_pos && best_rd != INT64_MAX) {
                    continue;
                }
                const int c = comp == 0 ? mvds[ref].row : mvds[ref].col;
                for (int it = 0; it < 2; it++) {
                    const int mod = c + mv_delta * offsets[it];
                    if (abs(mod) > MV_MAX) {
                        continue;
                    }
                    MV this_mvds[2] = {mvds[0], mvds[1]};
                    if (comp == 0) {
                        this_mvds[ref].row = (int16_t)mod;
                    } else {
                        this_mvds[ref].col = (int16_t)mod;
                    }
                    MvdSignState s;
                    svt_av2_get_mvd_sign_state(this_mvds, start, num_mvd, precision, &s);
                    if (!svt_av2_mvd_sign_is_derivable(&s, th)) {
                        continue;
                    }
                    // A component may not become 0 when the non-zero count is at the threshold, nor the last one
                    if (mod == 0 && (init_num_nonzero == th || cur == init_last_pos)) {
                        continue;
                    }
                    // The last non-zero component may not change sign
                    if (cur == init_last_pos && init_last_sign != (mod < 0)) {
                        continue;
                    }
                    MV this_mvs[2]    = {init_mvs[0], init_mvs[1]};
                    this_mvs[ref].row = base_ref[ref].row + this_mvds[ref].row;
                    this_mvs[ref].col = base_ref[ref].col + this_mvds[ref].col;
                    if (have_pred && !av2_is_subpelmv_in_range(&ms[ref].mv_limits, this_mvs[ref])) {
                        continue;
                    }
                    const int mv_rate = svt2_mvd_sign_mv_rate(
                        ctx, this_mvs, ref_mvs, start, num_mvd, precision, &s, th);
                    const int64_t rd = svt2_mvd_sign_model_rd(pcs, ctx, mbmi, this_mvs, mv_rate, have_pred);
                    if (rd < best_rd) {
                        best_rd     = rd;
                        best_mvs[0] = this_mvs[0];
                        best_mvs[1] = this_mvs[1];
                    }
                }
            }
        }
    }

    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;
    xd->plane[0].dst    = saved_dst;
    x->plane[0].src     = saved_src;
    if (best_rd == INT64_MAX) {
        mbmi->mv[0].as_mv = init_mvs[0];
        mbmi->mv[1].as_mv = init_mvs[1];
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }
    mbmi->mv[0].as_mv = best_mvs[0];
    if (is_compound) {
        mbmi->mv[1].as_mv = best_mvs[1];
    }
#ifndef NDEBUG
    {
        MV           chk_ref[2] = {kZeroMv, kZeroMv}, chk_mvd[2] = {kZeroMv, kZeroMv};
        int          chk_start = 0;
        const int    chk_num   = svt_av2_get_coded_mvds(cm, xd, mbmi, chk_ref, chk_mvd, &chk_start);
        MvdSignState chk;
        svt_av2_get_mvd_sign_state(chk_mvd, chk_start, chk_num, precision, &chk);
        assert(svt_av2_mvd_sign_is_derivable(&chk, th));
    }
#endif
    RESTORE_MI(xd->mi[0], mi0org);
    return true;
}

// is_valid_mv_diff() For an injected NEWMV-type candidate, check if it is valid after applying the MVD sign-derivation adjustment
static bool svt2_is_valid_new_mv(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    if (!svt2_mvd_sign_derive_adjust(pcs, ctx, cand)) {
        return false;
    }
    return is_valid_mv_diff(ctx, pcs->ppcs->av2_cm, &cand->mbmi, &ctx->av2x->e_mbd);
}

static bool is_valid_bipred_ref(ModeDecisionContext* ctx, uint8_t inter_cand_group, int ref_0, int ref_1) {
    if (!ctx->ref_pruning_ctrls.enabled) {
        return true;
    }
    // Both ref should be 1 for bipred refs to be valid: if 1 is not best_refs then there is a chance to exit the injection
    if (!ctx->ref_filtering_res[inter_cand_group][ref_0].do_ref ||
        !ctx->ref_filtering_res[inter_cand_group][ref_1].do_ref) {
        // Check whether we should check the closest, if no then there no need to move forward and return false
        if (!ctx->ref_pruning_ctrls.closest_refs[inter_cand_group]) {
            return false;
        }

        // Else check if ref are LAST and BWD, if not then return false
        if ((ref_0 > 1) || (ref_1 > 1)) {
            return false;
        }
    }
    return true;
}

// Compound reference pairs ranked by selection frequency
static const int comp_ref_priority[15][2] = {
    {0, 1},
    {0, 2},
    {0, 3},
    {1, 2},
    {0, 4},
    {0, 5},
    {2, 3},
    {1, 4},
    {1, 3},
    {1, 5},
    {2, 5},
    {0, 6},
    {1, 6},
    {2, 4},
    {2, 6},
};

// False if (ref_0, ref_1) should be pruned per reduce_comp_refs
static bool is_valid_comp_ref_priority(ModeDecisionContext* ctx, PREDICTION_MODE mode, int ref_0, int ref_1) {
    RefPruningControls* ref_pruning_ctrls = &ctx->ref_pruning_ctrls;
    const uint8_t       reduce_comp_refs  = ref_pruning_ctrls->reduce_comp_refs;
    if (!reduce_comp_refs || ref_0 == ref_1) {
        return true;
    }
    if (ctx->keep_far_refs && (ref_0 >= 2 || ref_1 >= 2)) {
        return true;
    }
    if (mode == NEAR_NEARMV && !ctx->reduce_comp_refs_near_near) {
        return true;
    }
    const int limit = AVMMIN(reduce_comp_refs, 15);
    for (int idx = 0; idx < limit; idx++) {
        if (comp_ref_priority[idx][0] == ref_0 && comp_ref_priority[idx][1] == ref_1) {
            return true;
        }
    }
    return false;
}

#if EN_3X3_INJECTION
#define BIPRED_3x3_REFINMENT_POSITIONS 8

static int8_t allow_refinement_flag[BIPRED_3x3_REFINMENT_POSITIONS] = {1, 0, 1, 0, 1, 0, 1, 0};
static int8_t bipred_3x3_x_pos[BIPRED_3x3_REFINMENT_POSITIONS]      = {-1, -1, 0, 1, 1, 1, 0, -1};
static int8_t bipred_3x3_y_pos[BIPRED_3x3_REFINMENT_POSITIONS]      = {0, 1, 1, 1, 0, -1, -1, -1};
#endif

// Determines if inter MVP compound modes should be skipped based on info from neighbouring blocks/ref frame types.
static bool skip_compound_on_ref_types(ModeDecisionContext* ctx, const MV_REFERENCE_FRAME rf[2]) {
    if (!ctx->inter_comp_ctrls.skip_on_ref_info) {
        return false;
    }

    const MACROBLOCKD* const xd = &ctx->av2x->e_mbd;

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
        const MB_MODE_INFO* const left_mi = xd->left_mbmi;
        if ((is_inter_singleref_mode(left_mi->mode) &&
             (left_mi->ref_frame[0] == rf[0] || left_mi->ref_frame[0] == rf[1])) ||
            (is_inter_compound_mode(left_mi->mode) &&
             (left_mi->ref_frame[0] == rf[0] && left_mi->ref_frame[1] == rf[1]))) {
            return false;
        }
    }
    if (xd->up_available) {
        const MB_MODE_INFO* const above_mi = xd->above_mbmi;
        if ((is_inter_singleref_mode(above_mi->mode) &&
             (above_mi->ref_frame[0] == rf[0] || above_mi->ref_frame[0] == rf[1])) ||
            (is_inter_compound_mode(above_mi->mode) &&
             (above_mi->ref_frame[0] == rf[0] && above_mi->ref_frame[1] == rf[1]))) {
            return false;
        }
    }

    return skip_comp;
}

static INLINE int skip_inter_mode_with_cached_mode(const ModeDecisionContext* ctx, PREDICTION_MODE mode,
                                                   const MV_REFERENCE_FRAME* ref_frame);

// skip_uncached_modes: true if filter_by_mode_cache() will drop this inter candidate, and with it all its variants of
// the same mode and references
static bool dropped_by_mode_cache(ModeDecisionContext* ctx, PREDICTION_MODE mode, const MV_REFERENCE_FRAME* rf,
                                  bool skip_mode) {
    if (!ctx->part_ctrls.skip_uncached_modes || !ctx->inter_mode_cache[0] || ctx->mode_cache_build_all || skip_mode ||
        is_tip_ref_frame(rf[0]) || mode == WARPMV || !skip_inter_mode_with_cached_mode(ctx, mode, rf)) {
        return false;
    }
    // av2_inject_optflow_candidates() copies the candidate into its optical-flow mode, which may be kept
    if (is_inter_ref_frame(rf[1]) && mode > NEAR_NEARMV && mode < NEAR_NEARMV_OPTFLOW && mode != GLOBAL_GLOBALMV &&
        mode != NEAR_NEWMV &&
        !skip_inter_mode_with_cached_mode(ctx, comp_idx_to_opfl_mode[opfl_get_comp_idx(mode)], rf)) {
        return false;
    }
    ctx->mode_cache_skipped = true;
    return true;
}

static bool base_cand_dropped_by_mode_cache(ModeDecisionContext* ctx, const MB_MODE_INFO* mbmi) {
    return dropped_by_mode_cache(ctx, mbmi->mode, mbmi->ref_frame, mbmi->skip_mode);
}

// Pick the best inter-inter compound type (AVG, DIFF or WEDGE) for a regular bipred AVG candidate. True if changed.
static bool pick_comp_type(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* avg_cand) {
    // Get allowable compound types based on settings and block size
    MD_COMP_TYPE tot_comp_types = get_tot_comp_types_bsize(
        pcs->ppcs->av2_cm, ctx->inter_comp_ctrls.tot_comp_types, ctx->blk_geom->bsize);
    if (tot_comp_types == (MD_COMP_AVG + 1)) {
        return false;
    }

    // Distortion-based ref pruning for compound types
    if (!is_valid_bipred_ref(ctx, INTER_COMP_GROUP, avg_cand->mbmi.ref_frame[0], avg_cand->mbmi.ref_frame[1])) {
        return false;
    }

    // Skip compound on neighbour info
    if (skip_compound_on_ref_types(ctx, avg_cand->mbmi.ref_frame)) {
        return false;
    }

    // Skip compound on MV length
    if (ctx->inter_comp_ctrls.max_mv_length) {
        const uint16_t            max_mv_length = ctx->inter_comp_ctrls.max_mv_length;
        const MB_MODE_INFO* const mbmi          = &avg_cand->mbmi;
        if (abs(mbmi->mv[0].as_mv.col) > max_mv_length || abs(mbmi->mv[0].as_mv.row) > max_mv_length ||
            abs(mbmi->mv[1].as_mv.col) > max_mv_length || abs(mbmi->mv[1].as_mv.row) > max_mv_length) {
            return false;
        }
    }
    // Generate the buffers that will be used in the DIFF/WEDGE search. Also applies the
    // pred0_to_pred1_mult early exit.
    if (svt_aom_calc_pred_masked_compound(pcs, ctx, avg_cand)) {
        return false;
    }

    INTERINTER_COMPOUND_DATA best_comp;
    memset(&best_comp, 0, sizeof(best_comp));
    const MD_COMP_TYPE best_type = svt_aom_determine_best_compound_type(pcs, ctx, tot_comp_types, &best_comp);
    if (best_type != MD_COMP_AVG) {
        determine_compound_mode(ctx, avg_cand, best_type, &best_comp);
        return true;
    }
    return false;
}

static void svt2_compound_new_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                        int new_idx, const uint8_t* mask, int mask_stride);

// The side(s) with a NEW MV of a compound mode, as new_idx of svt2_compound_new_mv_search(); -1: none, or a joint MVD
static INLINE int svt2_get_compound_new_idx(PREDICTION_MODE mode) {
    switch (mode) {
    case NEW_NEWMV:
        return 2;
    case NEW_NEARMV:
        return 0;
    case NEAR_NEWMV:
        return 1;
    default:
        return -1;
    }
}

static void inj_comp_modes(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* total_cand_count) {
    const InterCompCtrls* const ctrls = &ctx->inter_comp_ctrls;
    // Deferred: MDS0 sees AVG, the survivors are searched at their stage
    if (ctrls->search_stage != MD_STAGE_0) {
        return;
    }
    // assumes the avg cand is the previously injected candidate
    ModeDecisionCandidate* const avg_cand = &ctx->fast_cand_array[*total_cand_count - 1];
    if (base_cand_dropped_by_mode_cache(ctx, &avg_cand->mbmi)) {
        return;
    }
    if (!ctrls->inj_separate) {
        pick_comp_type(pcs, ctx, avg_cand);
        return;
    }
    // Keep the AVG candidate and inject the best DIFF/WEDGE after it (avm compares both by their rd)
    uint32_t cand_idx = *total_cand_count;
    if (cand_idx + 2 >= pcs->ppcs->max_can_count) {
        return;
    }
    ModeDecisionCandidate* const masked_cand = &ctx->fast_cand_array[cand_idx];
    *masked_cand                             = *avg_cand;
    if (!pick_comp_type(pcs, ctx, masked_cand)) {
        return;
    }
    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

    // avm interinter_compound_motion_search(): the NEW MVs searched again under the mask of the best wedge
    const int new_idx = svt2_get_compound_new_idx(masked_cand->mbmi.mode);
    if (ctrls->wedge_mv_search && new_idx >= 0 && masked_cand->mbmi.interinter_comp.type == COMPOUND_WEDGE) {
        const BLOCK_SIZE             bsize      = ctx->blk_geom->bsize;
        ModeDecisionCandidate* const wedge_cand = &ctx->fast_cand_array[cand_idx];
        *wedge_cand                             = *masked_cand;
        svt2_compound_new_mv_search(pcs,
                                    ctx,
                                    wedge_cand,
                                    new_idx,
                                    av2_get_compound_type_mask(&wedge_cand->mbmi.interinter_comp, bsize),
                                    block_size_wide[bsize]);
        if ((wedge_cand->mbmi.mv[0].as_int != masked_cand->mbmi.mv[0].as_int ||
             wedge_cand->mbmi.mv[1].as_int != masked_cand->mbmi.mv[1].as_int) &&
            svt2_is_valid_new_mv(pcs, ctx, wedge_cand)) {
            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
        }
    }
    *total_cand_count = cand_idx;
}

bool svt_aom_refine_masked_comp_candidate(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                          ModeDecisionCandidate* cand) {
    const InterCompCtrls* const ctrls = &ctx->inter_comp_ctrls;
    MB_MODE_INFO* const         mbmi  = &cand->mbmi;
    if (ctrls->search_stage == MD_STAGE_0 || !is_inter_mode(mbmi->mode) || !has_second_ref(mbmi) || mbmi->skip_mode ||
        mbmi->use_amvd || mbmi->interinter_comp.type != COMPOUND_AVERAGE || mbmi->cwp_idx != CWP_EQUAL ||
        mbmi->motion_mode != SIMPLE_TRANSLATION) {
        return false;
    }
    // The modes searched at injection
    bool searched_mode;
    switch (mbmi->mode) {
    case NEAR_NEARMV:
        searched_mode = ctrls->do_near_near;
        break;
    case NEW_NEARMV:
    case NEAR_NEWMV:
        searched_mode = ctrls->do_nearest_near_new;
        break;
    case NEW_NEWMV:
        searched_mode = ctrls->do_me || ctrls->do_pme || ctrls->do_3x3_bi;
        break;
    case GLOBAL_GLOBALMV:
        searched_mode = ctrls->do_global;
        break;
    default:
        searched_mode = false;
        break;
    }
    if (!searched_mode) {
        return false;
    }
    MdStage stage = ctrls->search_stage;
    assert(stage <= MD_STAGE_3);
    if (!ctx->perform_mds1) {
        stage = MD_STAGE_3;
    } else {
        if (stage == MD_STAGE_1 && ctx->bypass_md_stage_1) {
            stage = MD_STAGE_2;
        }
        if (stage == MD_STAGE_2 && ctx->bypass_md_stage_2) {
            stage = MD_STAGE_3;
        }
    }
    if (ctx->md_stage != stage) {
        return false;
    }

    MACROBLOCKD* const xd = &ctx->av2x->e_mbd;
    MB_MODE_INFO*      saved_mi;
    SAVE_MI(saved_mi, xd->mi[0]);
    SET_MI(xd->mi[0], mbmi);
    // Filters may differ from injection, so build fresh
    ctx->cmp_store.pred0_cnt = 0;
    ctx->cmp_store.pred1_cnt = 0;
    const bool changed       = pick_comp_type(pcs, ctx, cand);
    RESTORE_MI(xd->mi[0], saved_mi);
    return changed;
}

// The CWP weight search (set_cwp_search_mask()) of xd->mi[0], with pd->pre aimed at the 16-bit references: at 8 bits
// for 8-bit encodes, from the 8-bit source and references
static void cwp_search_mask_px(PictureControlSet* pcs, ModeDecisionContext* ctx, const MB_MODE_INFO* mbmi,
                               BLOCK_SIZE bsize, int* mask) {
    AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const x  = ctx->av2x;
    if (ctx->cwp_pred8[0] && !ctx->hbd_md) {
        // The 8-bit views of the references
        for (int ref = 0; ref < 2; ++ref) {
            const PictureBufferDesc* const ref_pic8      = svt_aom_get_ref_pic8_buffer(pcs, mbmi->ref_frame[ref]);
            x->e_mbd.plane[AVM_PLANE_Y].pre[ref].buf8    = ref_pic8->y_buffer;
            x->e_mbd.plane[AVM_PLANE_Y].pre[ref].stride8 = ref_pic8->y_stride;
        }
        set_cwp_search_mask_lbd(cm,
                                x,
                                bsize,
                                ctx->cwp_pred8[0],
                                ctx->cwp_pred8[1],
                                x->comp_rd_buffer.residual1,
                                x->comp_rd_buffer.diff10,
                                block_size_wide[bsize],
                                mask);
        return;
    }
    set_cwp_search_mask(cm,
                        x,
                        bsize,
                        x->comp_rd_buffer.pred0,
                        x->comp_rd_buffer.pred1,
                        x->comp_rd_buffer.residual1,
                        x->comp_rd_buffer.diff10,
                        block_size_wide[bsize],
                        mask);
}

static void av2_inject_cwp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                      const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;

    if (!ctx->cwp_ctrls.enabled || !cm->features.enable_cwp || !is_cwp_allowed(&base_cand->mbmi) ||
        base_cand_dropped_by_mode_cache(ctx, &base_cand->mbmi)) {
        return;
    }

    if (ctx->cwp_ctrls.first_drl_only && (base_cand->mbmi.ref_mv_idx[0] > 0 || base_cand->mbmi.ref_mv_idx[1] > 0)) {
        return;
    }

    MACROBLOCK* const         x          = ctx->av2x;
    MACROBLOCKD* const        xd         = &x->e_mbd;
    struct macroblockd_plane* pd         = &xd->plane[0];
    const struct buf_2d       saved_pre0 = pd->pre[0];
    const struct buf_2d       saved_pre1 = pd->pre[1];
    // The two references at the bit depth of the encode
    if (!svt2_set_ref_view(pcs, xd, &pd->pre[0], base_cand->mbmi.ref_frame[0]) ||
        !svt2_set_ref_view(pcs, xd, &pd->pre[1], base_cand->mbmi.ref_frame[1])) {
        pd->pre[0] = saved_pre0;
        pd->pre[1] = saved_pre1;
        return;
    }

    const MB_MODE_INFO saved_mi = *xd->mi[0];
    *xd->mi[0]                  = base_cand->mbmi;

    const BLOCK_SIZE bsize                        = ctx->blk_geom->bsize;
    int              cwp_search_mask[MAX_CWP_NUM] = {0};
    cwp_search_mask_px(pcs, ctx, &base_cand->mbmi, bsize, cwp_search_mask);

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

// Return true if a candidate with the same mode, motion mode, refs, MV precision and MVs is already injected at a lower
// MV precision
static bool svt2_is_flex_mv_cand_injected(const ModeDecisionCandidate* cand_array, uint32_t cand_cnt,
                                          const MB_MODE_INFO* mbmi) {
    for (uint32_t i = 0; i < cand_cnt; i++) {
        const MB_MODE_INFO* m = &cand_array[i].mbmi;
        if (m->mode == mbmi->mode && m->motion_mode == mbmi->motion_mode &&
            m->pb_mv_precision == mbmi->pb_mv_precision && m->ref_frame[0] == mbmi->ref_frame[0] &&
            m->ref_frame[1] == mbmi->ref_frame[1] && m->mv[0].as_int == mbmi->mv[0].as_int &&
            (!has_second_ref(mbmi) || m->mv[1].as_int == mbmi->mv[1].as_int) &&
            m->jmvd_scale_mode == mbmi->jmvd_scale_mode && m->interinter_comp.type == mbmi->interinter_comp.type &&
            m->cwp_idx == mbmi->cwp_idx && m->warp_ref_idx == mbmi->warp_ref_idx &&
            m->warp_precision_idx == mbmi->warp_precision_idx) {
            return true;
        }
    }
    return false;
}

// Return true if the MV precision (precision_dx of precision_def) is below the lower MV precisions injected
static INLINE bool svt2_skip_flex_mv_precision(const ModeDecisionContext* ctx, const PRECISION_SET* precision_def,
                                               int precision_dx) {
    const FlexMvCtrls* flex_mv_ctrls = &ctx->flex_mv_ctrls;
    return precision_def->precision[precision_dx] < flex_mv_ctrls->min_precision ||
        (flex_mv_ctrls->max_levels && precision_def->num_precisions - 1 - precision_dx > flex_mv_ctrls->max_levels);
}

static void av2_inject_bawp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                       const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt);
static void av2_inject_interintra_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                             const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt);

// Inject base_cand (a NEWMV-type candidate at the frame MV precision) at the MV precisions below the frame MV precision
// (flexible MV resolution). The MVDs are coded at the lower precision, so the coded MVs are rounded to it (no search).
static void av2_inject_flex_mv_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                          const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const       x          = ctx->av2x;
    MACROBLOCKD* const      xd         = &x->e_mbd;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;
    const MB_MODE_INFO*     base_mbmi  = &base_cand->mbmi;
    const BLOCK_SIZE        bsize      = ctx->blk_geom->bsize;
    uint32_t                cand_idx   = *cand_total_cnt;

    // The DRL (used to code the MVDs) is not built when the fast rate is off
    if (!ctx->flex_mv_ctrls.enabled || ctx->shut_fast_rate || base_mbmi->motion_mode != SIMPLE_TRANSLATION ||
        base_mbmi->pb_mv_precision != base_mbmi->max_mv_precision || !is_pb_mv_precision_active(cm, base_mbmi, bsize) ||
        base_cand_dropped_by_mode_cache(ctx, base_mbmi)) {
        return;
    }
    // TIP is not a ranked reference, so it has no entry in the ref-pruning tables
    if (!is_tip_ref_frame(base_mbmi->ref_frame[0])) {
        const bool valid_refs = has_second_ref(base_mbmi)
            ? is_valid_bipred_ref(ctx, FLEX_MV_RES_GROUP, base_mbmi->ref_frame[0], base_mbmi->ref_frame[1])
            : svt_aom_is_valid_unipred_ref(ctx, FLEX_MV_RES_GROUP, base_mbmi->ref_frame[0]);
        if (!valid_refs) {
            return;
        }
    }
    const bool is_joint_mvd       = is_joint_mvd_coding_mode(base_mbmi->mode);
    const int  jmvd_base_ref_list = is_joint_mvd ? get_joint_mvd_base_ref_list(cm, base_mbmi) : 0;
    const int  num_refs           = 1 + has_second_ref(base_mbmi);
    // The frame MV precision is the last one of the set (the base candidate)
    const PRECISION_SET* precision_def = &av2_mv_precision_sets[base_mbmi->mb_precision_set];
    assert(precision_def->precision[precision_def->num_precisions - 1] == base_mbmi->max_mv_precision);
    // With inj_separate, the DIFF/WEDGE of the base candidate is right after it: it is repeated at the lower precisions
    // too, as the base candidate is when DIFF/WEDGE replaces AVG
    const ModeDecisionCandidate* masked_cand = NULL;
    if (ctx->inter_comp_ctrls.inj_separate && num_refs == 2 && base_cand >= cand_array &&
        base_cand + 1 < cand_array + cand_idx) {
        const MB_MODE_INFO* next = &base_cand[1].mbmi;
        if (is_masked_compound_type(next->interinter_comp.type) && next->mode == base_mbmi->mode &&
            next->ref_frame[0] == base_mbmi->ref_frame[0] && next->ref_frame[1] == base_mbmi->ref_frame[1] &&
            next->mv[0].as_int == base_mbmi->mv[0].as_int && next->mv[1].as_int == base_mbmi->mv[1].as_int) {
            masked_cand = base_cand + 1;
        }
    }
    MB_MODE_INFO* mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    for (int precision_dx = precision_def->num_precisions - 2; precision_dx >= 0; precision_dx--) {
        if (svt2_skip_flex_mv_precision(ctx, precision_def, precision_dx) || cand_idx + 1 >= pcs->ppcs->max_can_count) {
            break;
        }
        ModeDecisionCandidate* cand = &cand_array[cand_idx];
        *cand                       = *base_cand;
        MB_MODE_INFO* mbmi          = &cand->mbmi;
        mbmi->pb_mv_precision       = precision_def->precision[precision_dx];
        SET_MI(xd->mi[0], mbmi);

        if (is_joint_mvd) {
            // Round the coded MV (same DRL entry); the other MV is derived from its MVD
            make_mv_precision_compliant(xd, mbmi, jmvd_base_ref_list);
            MV other_mv = kZeroMv;
            if (!get_othermv_for_jointmv_mode(cm,
                                              bsize,
                                              x,
                                              mbmi,
                                              mbmi->mv[jmvd_base_ref_list].as_mv,
                                              &other_mv,
                                              mbmi->pb_mv_precision,
                                              enable_adaptive_mvd_resolution(cm, mbmi),
                                              jmvd_base_ref_list)) {
                continue;
            }
            mbmi->mv[1 - jmvd_base_ref_list].as_mv = other_mv;
        } else {
            // The MVs coded with an MVD (as in get_mv_diff_cost()); the NEAR MV stays the ref MV at full precision
            const bool mvd_coded[2] = {have_newmv_in_each_reference(mbmi->mode) || mbmi->mode == NEW_NEARMV ||
                                           mbmi->mode == NEW_NEARMV_OPTFLOW,
                                       (have_newmv_in_each_reference(mbmi->mode) && has_second_ref(mbmi)) ||
                                           mbmi->mode == NEAR_NEWMV || mbmi->mode == NEAR_NEWMV_OPTFLOW};

            // Below half-pel the coded MVs are on the precision grid
            if (mbmi->pb_mv_precision < MV_PRECISION_HALF_PEL) {
                for (int idx = 0; idx < num_refs; idx++) {
                    if (mvd_coded[idx]) {
                        lower_mv_precision(&mbmi->mv[idx].as_mv, mbmi->pb_mv_precision);
                    }
                }
            }
            // Select the DRL entry of the coded MVs (the NEAR MV of NEW_NEARMV and its DRL entry are kept)
            if (mbmi->mode == NEWMV || mbmi->mode == NEW_NEWMV) {
                mbmi->ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, mbmi);
            } else if (mbmi->mode == NEAR_NEWMV) {
                mbmi->ref_mv_idx[1] = av2_choose_best_mvref(cm, ctx, mbmi);
            }
            for (int idx = 0; idx < num_refs; idx++) {
                if (mvd_coded[idx]) {
                    make_mv_precision_compliant(xd, mbmi, idx);
                }
            }
        }

        // If MV diff is not valid, don't inject the candidate because it will not be conformant
        if (!svt2_is_valid_new_mv(pcs, ctx, cand) || !av2_check_newmv_joint_nonzero(cm, x) ||
            svt2_is_flex_mv_cand_injected(cand_array, cand_idx, mbmi)) {
            continue;
        }
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
        if (masked_cand && cand_idx + 1 < pcs->ppcs->max_can_count) {
            // The same MVs with the mask found at the frame MV precision
            ModeDecisionCandidate* const low_masked_cand = &cand_array[cand_idx];
            *low_masked_cand                             = *cand;
            low_masked_cand->mbmi.interinter_comp        = masked_cand->mbmi.interinter_comp;
            low_masked_cand->mbmi.comp_group_idx         = masked_cand->mbmi.comp_group_idx;
            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
        }
        av2_inject_bawp_candidates(pcs, ctx, cand, &cand_idx);
        av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
    }
    RESTORE_MI(xd->mi[0], mi0org);
    *cand_total_cnt = cand_idx;
}

// avm evaluates the optical-flow compound modes (NEAR_NEARMV_OPTFLOW .. JOINT_NEWMV_OPTFLOW) as separate entries of
// its mode list and reuses the MVs found for the base mode (reuse_comp_mv_for_opfl). Mirror that by appending, for
// every injected compound-average candidate that may signal use_optflow, a copy carrying the optical-flow mode.
static void av2_inject_optflow_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    const AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    if (cm->features.opfl_refine_type != REFINE_SWITCHABLE) {
        return;
    }
    const MACROBLOCKD* const xd         = &ctx->av2x->e_mbd;
    const BLOCK_SIZE         bsize      = ctx->blk_geom->bsize;
    ModeDecisionCandidate*   cand_array = ctx->fast_cand_array;
    uint32_t                 cand_idx   = *cand_total_cnt;
    const uint32_t           base_cnt   = cand_idx;

    for (uint32_t i = 0; i < base_cnt; i++) {
        const ModeDecisionCandidate* base_cand = &cand_array[i];
        const MB_MODE_INFO*          mbmi      = &base_cand->mbmi;
        if (!is_inter_mode(mbmi->mode) || mbmi->skip_mode) {
            continue;
        }
        if (mbmi->use_amvd && !ctx->amvd_ctrls.inj_opfl) {
            continue;
        }
        // Only the explicit compound-average, equal-weight, translational modes have an optical-flow variant
        // NEAR_NEARMV and NEAR_NEWMV signal a second DRL index that their optical-flow variants do not have, so
        // those variants are built from the compound MV stack in their injectors instead of copied here
        if (!has_second_ref(mbmi) || is_tip_ref_frame(mbmi->ref_frame[0]) || mbmi->mode < NEAR_NEARMV ||
            mbmi->mode >= NEAR_NEARMV_OPTFLOW || mbmi->mode == GLOBAL_GLOBALMV || mbmi->mode == NEAR_NEARMV ||
            mbmi->mode == NEAR_NEWMV) {
            continue;
        }
        if (!is_valid_bipred_ref(ctx, OPTFLOW_GROUP, mbmi->ref_frame[0], mbmi->ref_frame[1])) {
            continue;
        }
        if (mbmi->interinter_comp.type != COMPOUND_AVERAGE || mbmi->cwp_idx != CWP_EQUAL ||
            mbmi->motion_mode != SIMPLE_TRANSLATION) {
            continue;
        }
        const PREDICTION_MODE opfl_mode = comp_idx_to_opfl_mode[opfl_get_comp_idx(mbmi->mode)];
        if (!opfl_allowed_cur_refs_bsize(cm, xd, mbmi) ||
            !is_translational_refinement_allowed(cm, bsize, xd, opfl_mode)) {
            continue;
        }
        if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
            break;
        }
        ModeDecisionCandidate* cand = &cand_array[cand_idx];
        *cand                       = *base_cand;
        cand->mbmi.mode             = opfl_mode;
        cand->mbmi.refinemv_flag    = get_default_refinemv_flag(cm, &cand->mbmi);
        // Same MVDs as the base candidate (already adjusted); re-check under the OPTFLOW mode
        if (!svt2_mvd_sign_derive_adjust(pcs, ctx, cand)) {
            continue;
        }
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }
    *cand_total_cnt = cand_idx;
}

static void av2_inject_bawp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                       const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;
    MACROBLOCKD* const     xd         = &ctx->av2x->e_mbd;

    if (!ctx->bawp_ctrls.enabled || !cm->features.enable_bawp ||
        !av2_allow_bawp(cm, &base_cand->mbmi, xd->mi_row, xd->mi_col) ||
        base_cand_dropped_by_mode_cache(ctx, &base_cand->mbmi)) {
        return;
    }

    const int max_bawp_flag = av2_allow_explicit_bawp(&base_cand->mbmi) ? 3 : 1;

    for (int bawp_flag = 1; bawp_flag <= max_bawp_flag; bawp_flag++) {
        if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
            break;
        }
        ModeDecisionCandidate* cand = &cand_array[cand_idx];
        *cand                       = *base_cand;
        cand->mbmi.bawp_flag[0]     = bawp_flag;
        cand->mbmi.bawp_flag[1]     = 0;
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }

    *cand_total_cnt = cand_idx;
}

static bool newmv_already_injected(const ModeDecisionContext* ctx, uint32_t cand_total_cnt, const MB_MODE_INFO* mbmi) {
    for (uint32_t i = 0; i < cand_total_cnt; ++i) {
        const MB_MODE_INFO* m = &ctx->fast_cand_array[i].mbmi;
        if (m->mode == NEWMV && !m->use_amvd && m->ref_frame[0] == mbmi->ref_frame[0] &&
            m->ref_frame[1] == NONE_FRAME && m->mv[0].as_int == mbmi->mv[0].as_int) {
            return true;
        }
    }
    return false;
}

static void av2_inject_interintra_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                             const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    const InterIntraCompCtrls* ii_ctrls = &ctx->inter_intra_comp_ctrls;
    const BLOCK_SIZE           bsize    = ctx->blk_geom->bsize;
    if (!ii_ctrls->enabled || !is_interintra_allowed_bsize(bsize) ||
        base_cand_dropped_by_mode_cache(ctx, &base_cand->mbmi)) {
        return;
    }
    const AV2_COMMON* const   cm        = pcs->ppcs->av2_cm;
    MACROBLOCK* const         x         = ctx->av2x;
    MACROBLOCKD* const        xd        = &x->e_mbd;
    const MB_MODE_INFO* const base_mbmi = &base_cand->mbmi;
    if (!is_inter_mode(base_mbmi->mode) || is_intrabc_block(base_mbmi, xd->tree_type) || base_mbmi->skip_mode) {
        return;
    }
    // TIP allows no inter-intra (is_interintra_allowed_ref()) and has no entry in the ref-pruning tables
    if (is_tip_ref_frame(base_mbmi->ref_frame[0]) ||
        !svt_aom_is_valid_unipred_ref(ctx, INTER_INTRA_GROUP, base_mbmi->ref_frame[0])) {
        return;
    }
    const int is_warpmv = base_mbmi->mode == WARPMV;
    uint32_t  cand_idx  = *cand_total_cnt;
    if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
        return;
    }
    // 8-bit encodes search at 8 bits, from the 8-bit source and reference (BAWP is never inter-intra:
    // is_interintra_allowed())
    const bool         lbd     = !ctx->hbd_md && ctx->encoder_bit_depth == SVT_EIGHT_BIT;
    PictureBufferDesc* ref_pic = lbd ? svt_aom_get_ref_pic_buffer(pcs, base_cand->mbmi.ref_frame[0])
                                     : svt_aom_get_ref_pic16b_buffer(pcs, base_cand->mbmi.ref_frame[0]);
    if (!ref_pic) {
        return;
    }
    ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_idx];
    MB_MODE_INFO* const    mbmi = &cand->mbmi;
    *cand                       = *base_cand;
    MB_MODE_INFO* mi0org;
    SAVE_MI(mi0org, xd->mi[0]);
    SET_MI(xd->mi[0], mbmi);
    const bool allowed = is_warpmv ? allow_warp_inter_intra(mbmi)
                                   : (motion_mode_allowed(cm, xd, NULL, mbmi) & (1 << INTERINTRA)) != 0;
    if (!allowed || !av2_check_newmv_joint_nonzero(cm, x)) {
        RESTORE_MI(xd->mi[0], mi0org);
        return;
    }

    struct macroblockd_plane* pd        = &xd->plane[0];
    const struct buf_2d       saved_pre = pd->pre[0];
    const struct buf_2d       saved_dst = pd->dst;
    const int                 bw        = block_size_wide[bsize];
    const int                 bh        = block_size_high[bsize];
    const BUFFER_SET          ii_dst    = {{ctx->ii_inter_pred, NULL, NULL}, {bw, 0, 0}};
    if (lbd) {
        // The 16-bit view keeps the layout of the reference and no samples
        pd->pre[0].buf0        = NULL;
        pd->pre[0].buf         = NULL;
        pd->pre[0].width       = (int)ref_pic->width;
        pd->pre[0].height      = (int)ref_pic->height;
        pd->pre[0].crop_width  = (int)ref_pic->width;
        pd->pre[0].crop_height = (int)ref_pic->height;
        pd->pre[0].stride      = (int)ref_pic->stride[0];
    } else {
        setup_pred_plane(&pd->pre[0],
                         (uint16_t*)ref_pic->buffer[0],
                         (int)ref_pic->width,
                         (int)ref_pic->height,
                         (int)ref_pic->width,
                         (int)ref_pic->height,
                         (int)ref_pic->stride[0],
                         xd->mi_row,
                         xd->mi_col,
                         NULL,
                         pd->subsampling_x,
                         pd->subsampling_y,
                         &mbmi->chroma_ref_info);
    }
    pd->dst.buf                = ctx->ii_inter_pred;
    pd->dst.stride             = bw;
    const uint8_t* src8        = NULL;
    int            src8_stride = 0;
    int64_t        sse;
    if (lbd) {
        const PictureBufferDesc* input_pic = pcs->ppcs->enhanced_pic;
        src8        = input_pic->y_buffer + (size_t)ctx->blk_org_y * input_pic->y_stride + ctx->blk_org_x;
        src8_stride = input_pic->y_stride;
        assert(!base_mbmi->bawp_flag[0]);
        const PictureBufferDesc* ref_pic8 = svt_aom_get_ref_pic8_buffer(pcs, base_cand->mbmi.ref_frame[0]);
        // The 8-bit views of the reference and of the destination
        pd->pre[0].buf8            = ref_pic8->y_buffer;
        pd->pre[0].stride8         = ref_pic8->y_stride;
        pd->dst.buf8               = ctx->ii_inter_pred8;
        pd->dst.stride8            = bw;
        const BufferSetLbd ii_dst8 = {{ctx->ii_inter_pred8, NULL, NULL}, {bw, 0, 0}};
        av2_enc_build_inter_predictor_lbd(cm, xd, xd->mi_row, xd->mi_col, &ii_dst8, bsize, AVM_PLANE_Y, AVM_PLANE_Y);
        sse = svt_aom_sse(src8, src8_stride, ctx->ii_inter_pred8, bw, bw, bh);
    } else {
        av2_enc_build_inter_predictor(cm, xd, xd->mi_row, xd->mi_col, &ii_dst, bsize, AVM_PLANE_Y, AVM_PLANE_Y);
        sse = calculate_sse(xd, &x->plane[0], &xd->plane[0], bw, bh);
    }
    const ModeCosts* const mode_costs  = x->mode_costs;
    int                    ii_off_rate = is_warpmv ? mode_costs->warp_interintra_cost[size_group_lookup[bsize]][0]
                                                   : mode_costs->interintra_cost[size_group_lookup[bsize]][0];
    const int64_t          ii_off_cost = RDCOST(x->rdmult, ii_off_rate, sse << 4);
    if (ii_ctrls->skip_ii_on_reg_th) {
        const int interintra_mode_cost = mode_costs->interintra_mode_cost[size_group_lookup[bsize]][0];
        int       wedge_off_rate       = av2_is_wedge_used(bsize) ? mode_costs->wedge_interintra_cost[0] : 0;
        int       ii_on_rate           = is_warpmv
            ? mode_costs->warp_interintra_cost[size_group_lookup[bsize]][1] + interintra_mode_cost + wedge_off_rate
            : mode_costs->interintra_cost[size_group_lookup[bsize]][1] + interintra_mode_cost + wedge_off_rate;
        if (ii_off_cost < RDCOST(x->rdmult, ii_on_rate, (bw * bh * ii_ctrls->skip_ii_on_reg_th) << 4)) {
            RESTORE_MI(xd->mi[0], mi0org);
            return;
        }
    }

    if (is_warpmv) {
        mbmi->interp_fltr      = av2_unswitchable_filter(cm->features.interp_filter);
        mbmi->warp_inter_intra = 1;
    } else {
        mbmi->warp_ref_idx            = 0;
        mbmi->max_num_warp_candidates = 0;
        mbmi->motion_mode             = INTERINTRA;
        mbmi->warpmv_with_mvd_flag    = 0;
        mbmi->warp_inter_intra        = 0;
        mbmi->warp_precision_idx      = 0;
    }
    mbmi->angle_delta[PLANE_TYPE_Y]  = 0;
    mbmi->angle_delta[PLANE_TYPE_UV] = 0;
    mbmi->use_dpcm_y                 = 0;
    mbmi->dpcm_mode_y                = 0;
    mbmi->use_dpcm_uv                = 0;
    mbmi->dpcm_mode_uv               = 0;
    mbmi->use_intra_dip              = 0;

    if (!ctx->ii_blk_ready) {
        if (lbd) {
            svt_av2_copy_interintra_neighbors_lbd(ctx, cm, xd);
        } else {
            svt_av2_copy_interintra_neighbors(ctx, cm, xd);
        }
        for (INTERINTRA_MODE mode = 0; mode < INTERINTRA_MODES; mode++) {
            mbmi->interintra_mode = mode;
            if (lbd) {
                av2_build_intra_predictors_for_interintra_lbd(cm,
                                                              xd,
                                                              0,
                                                              ctx->ii_intra_pred8[mode],
                                                              bw,
                                                              (uint8_t*)xd->interintra_top_neigh[0],
                                                              (uint8_t*)xd->interintra_left_neigh[0]);
            } else {
                av2_build_intra_predictors_for_interintra(cm,
                                                          xd,
                                                          0,
                                                          &ii_dst,
                                                          ctx->ii_intra_pred[mode],
                                                          bw,
                                                          xd->interintra_top_neigh[0],
                                                          xd->interintra_left_neigh[0]);
            }
        }
        ctx->ii_blk_ready = true;
    }

    pd->dst.buf              = ctx->ii_blend;
    pd->dst.stride           = bw;
    SvtInterIntraPick smooth = {0};
    SvtInterIntraPick wedge  = {0};
    if (lbd) {
        svt_av2_pick_interintra_lbd(cm,
                                    x,
                                    bsize,
                                    src8,
                                    src8_stride,
                                    ctx->ii_inter_pred8,
                                    ctx->ii_intra_pred8,
                                    ctx->ii_blend8,
                                    ii_ctrls->max_ii_mode,
                                    ii_ctrls->enable_interintra_wedge,
                                    ii_ctrls->wedge_test_best_reg_ii_only,
                                    &smooth,
                                    &wedge,
                                    ii_off_cost,
                                    ii_ctrls->skip_wedge_search_th);
    } else {
        svt_av2_pick_interintra(cm,
                                x,
                                bsize,
                                ctx->ii_inter_pred,
                                ctx->ii_intra_pred,
                                ii_ctrls->max_ii_mode,
                                ii_ctrls->enable_interintra_wedge,
                                ii_ctrls->wedge_test_best_reg_ii_only,
                                &smooth,
                                &wedge,
                                ii_off_cost,
                                ii_ctrls->skip_wedge_search_th);
    }
    pd->pre[0] = saved_pre;
    pd->dst    = saved_dst;

    // skip_ii_inj_level level 2 skips ii injection if ii off cost is better
    if (ctx->inter_intra_comp_ctrls.skip_ii_inj_level == 2 && ii_off_cost < smooth.rd && ii_off_cost < wedge.rd) {
        RESTORE_MI(xd->mi[0], mi0org);
        return;
    }
    // skip_ii_inj_level level injects only best of wedge/regular ii
    if (ctx->inter_intra_comp_ctrls.skip_ii_inj_level) {
        if (wedge.rd < smooth.rd) {
            smooth.rd = INT64_MAX;
        } else {
            wedge.rd = INT64_MAX;
        }
    }
    const ModeDecisionCandidate ii_cand = *cand;
    if (smooth.rd != INT64_MAX) {
        mbmi->use_wedge_interintra = 0;
        mbmi->interintra_mode      = smooth.mode;
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }
    if (wedge.rd != INT64_MAX && cand_idx + 1 < pcs->ppcs->max_can_count) {
        cand                              = &ctx->fast_cand_array[cand_idx];
        *cand                             = ii_cand;
        cand->mbmi.use_wedge_interintra   = 1;
        cand->mbmi.interintra_mode        = wedge.mode;
        cand->mbmi.interintra_wedge_index = wedge.wedge_index;
        cand->mbmi.wedge_boundary_index   = wedge.wedge_boundary_index;
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }
    RESTORE_MI(xd->mi[0], mi0org);
    *cand_total_cnt = cand_idx;
}

static void av2_inject_tip_near_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    uint32_t                cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;
    MACROBLOCK* const       x          = ctx->av2x;
    MACROBLOCKD* const      xd         = &x->e_mbd;

    if (!is_tip_allowed(cm, xd)) {
        return;
    }
    const MV_REFERENCE_FRAME rf[2] = {TIP_FRAME, NONE_FRAME};
    const int cap_max_drl_index    = get_drl_refmv_count(cm->features.max_drl_bits, x, rf, NEARMV, 0, 0, 0, 0);

    for (uint8_t drli = 0; drli < cap_max_drl_index; drli++) {
        const int_mv to_inj_mv = xd->ref_mv_stack[rf[0]][drli].this_mv;
        if (ctx->corrupted_mv_check && !check_mv_validity(to_inj_mv)) {
            continue;
        }

        ModeDecisionCandidate* cand = &cand_array[cand_idx];

        memcpy(&cand->mbmi, xd->mi[0], sizeof(MB_MODE_INFO));
        cand->mbmi.comp_group_idx       = 0;
        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
        cand->mbmi.mode                 = NEARMV;
        cand->mbmi.mv[0].as_int         = to_inj_mv.as_int;
        cand->mbmi.ref_frame[0]         = rf[0];
        cand->mbmi.ref_frame[1]         = NONE_FRAME;
        cand->mbmi.ref_mv_idx[0]        = drli;

        cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
        cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }
    *cand_total_cnt = cand_idx;
}

static void av2_inject_near_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                       const bool allow_bipred) {
    uint32_t               cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;

    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    // Loop over all ref frames (single ref and bipred)
    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];

        MV_REFERENCE_FRAME rf[2];
        av2_set_ref_frame(rf, ref_frame_type);

        //single ref/list
        if (rf[1] == NONE_FRAME) {
            if (!svt_aom_is_valid_unipred_ref(ctx, NEAR_GROUP, rf[0])) {
                continue;
            }

            //NEAR
            int cap_max_drl_index = get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, rf, NEARMV, 0, 0, 0, 0);
            if (ctx->near_drl_cap) {
                cap_max_drl_index = MIN(cap_max_drl_index, ctx->near_drl_cap);
            }

            for (uint8_t drli = 0; drli < cap_max_drl_index; drli++) {
                int_mv to_inj_mv = xd->ref_mv_stack[rf[0]][drli].this_mv;

                if (!mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, ref_frame_type)) {
                    assert(rf[0] < INTER_REFS_PER_FRAME);
                    ModeDecisionCandidate* cand = &cand_array[cand_idx];

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEARMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = NONE_FRAME;
                    cand->mbmi.ref_mv_idx[0]        = drli;

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                    av2_inject_bawp_candidates(pcs, ctx, cand, &cand_idx);
                    av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        } else if (allow_bipred) {
            ctx->cmp_store.pred0_cnt = 0;
            ctx->cmp_store.pred1_cnt = 0;

            if (!is_valid_bipred_ref(ctx, NEAR_GROUP, rf[0], rf[1])) {
                continue;
            }
            if (!is_valid_comp_ref_priority(ctx, NEAR_NEARMV, rf[0], rf[1])) {
                continue;
            }

            //NEAR_NEAR
            uint8_t max_drl_index0 = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, rf, NEAR_NEARMV, 0, 1, 0, 0);
            uint8_t max_drl_index1 = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, rf, NEAR_NEARMV, 1, 1, 0, 0);
            if (ctx->near_near_drl_cap) {
                max_drl_index0 = MIN(max_drl_index0, ctx->near_near_drl_cap);
                max_drl_index1 = MIN(max_drl_index1, ctx->near_near_drl_cap);
            }
            if (ctx->reduce_max_drl_refmvs) {
                if (max_drl_index0 > 1) {
                    max_drl_index0--;
                }
                if (max_drl_index1 > 1) {
                    max_drl_index1--;
                }
            }

            // For same-ref compound (rf[0] == rf[1]), the second drl idx must be greater than the first
            // for NEAR_NEARMV blocks. See write_drl_idx()
            const bool is_same_ref_compound = (rf[0] == rf[1]);
            for (uint8_t drli0 = 0; drli0 < max_drl_index0; drli0++) {
                const uint8_t drli1_start = is_same_ref_compound ? (uint8_t)(drli0 + 1) : 0;
                for (uint8_t drli1 = drli1_start; drli1 < max_drl_index1; drli1++) {
                    int_mv nearmv0 = xd->ref_mv_stack[rf[0]][drli0].this_mv;
                    int_mv nearmv1 = xd->ref_mv_stack[rf[1]][drli1].this_mv;

                    if (!mv_is_already_injected(ctx, nearmv0, nearmv1, ref_frame_type)) {
                        ModeDecisionCandidate* cand = &cand_array[cand_idx];
                        determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                        cand->mbmi.comp_group_idx       = 0;
                        cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                        cand->mbmi.mode                 = NEAR_NEARMV;
                        cand->mbmi.mv[0].as_int         = nearmv0.as_int;
                        cand->mbmi.mv[1].as_int         = nearmv1.as_int;
                        cand->mbmi.ref_frame[0]         = rf[0];
                        cand->mbmi.ref_frame[1]         = rf[1];
                        cand->mbmi.ref_mv_idx[0]        = drli0;
                        cand->mbmi.ref_mv_idx[1]        = drli1;

                        cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                        set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                        set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                        cand->mbmi.refinemv_flag = get_default_refinemv_flag(pcs->ppcs->av2_cm, &cand->mbmi);

                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

                        if (ctx->inter_comp_ctrls.do_near_near) {
                            inj_comp_modes(pcs, ctx, &cand_idx);
                        }

                        av2_inject_cwp_candidates(pcs, ctx, cand, &cand_idx);
                        ctx->injected_mvs[ctx->injected_mv_count][0].as_int = nearmv0.as_int;
                        ctx->injected_mvs[ctx->injected_mv_count][1].as_int = nearmv1.as_int;
                        ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                        ++ctx->injected_mv_count;
                    }
                }
            }
            // NEAR_NEARMV_OPTFLOW: as in the avm mode list, the MVs come from the compound MV stack with a single DRL
            // index (has_second_drl() is false for the optical-flow modes); no masked/weighted variants are allowed
            if (pcs->ppcs->av2_cm->features.opfl_refine_type == REFINE_SWITCHABLE &&
                is_valid_bipred_ref(ctx, OPTFLOW_GROUP, rf[0], rf[1])) {
                const AV2_COMMON* const cm            = pcs->ppcs->av2_cm;
                const BLOCK_SIZE        bsize         = ctx->blk_geom->bsize;
                const uint8_t           max_drl_index = (uint8_t)get_drl_refmv_count(
                    cm->features.max_drl_bits, x, rf, NEAR_NEARMV_OPTFLOW, 0, 0, 0, 0);
                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                    const int_mv           nearmv0 = xd->ref_mv_stack[ref_frame_type][drli].this_mv;
                    const int_mv           nearmv1 = xd->ref_mv_stack[ref_frame_type][drli].comp_mv;
                    ModeDecisionCandidate* cand    = &cand_array[cand_idx];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.cwp_idx              = CWP_EQUAL;
                    cand->mbmi.mode                 = NEAR_NEARMV_OPTFLOW;
                    cand->mbmi.mv[0].as_int         = nearmv0.as_int;
                    cand->mbmi.mv[1].as_int         = nearmv1.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];
                    cand->mbmi.ref_mv_idx[0]        = drli;
                    cand->mbmi.ref_mv_idx[1]        = 0;
                    if (!opfl_allowed_cur_refs_bsize(cm, xd, &cand->mbmi) ||
                        !is_translational_refinement_allowed(cm, bsize, xd, NEAR_NEARMV_OPTFLOW)) {
                        break;
                    }
                    cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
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
    MV_REFERENCE_FRAME rf[2] = {skip_mode_info->ref_frame_idx_0, skip_mode_info->ref_frame_idx_1};
    set_skip_mode_ref_frame(cm, xd, rf);
    const MV_REFERENCE_FRAME ref_frame_type = av2_ref_frame_type(rf);
    mbmi->mode                              = NEAR_NEARMV;
    mbmi->skip_mode                         = 1;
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

    int ref_set = get_drl_refmv_count(cm->features.max_drl_bits, x, rf, NEAR_NEARMV, 0, 0, 0, 1);

    for (int ref_mv_idx = 0; ref_mv_idx < ref_set; ref_mv_idx++) {
        int_mv nearmv0 = xd->skip_mvp_candidate_list.ref_mv_stack[ref_mv_idx].this_mv;
        int_mv nearmv1 = xd->skip_mvp_candidate_list.ref_mv_stack[ref_mv_idx].comp_mv;
        //TODO: clamp_and_check_mv(cur_mv, this_mv, cm, x);

        if (!mv_is_already_injected(ctx, nearmv0, nearmv1, ref_frame_type)) {
            ModeDecisionCandidate* cand = &cand_array[cand_idx];
            determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.comp_group_idx       = 0;
            cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
            cand->mbmi.skip_mode            = 1;
            cand->mbmi.mode                 = NEAR_NEARMV;
            cand->mbmi.interp_fltr          = MULTITAP_SHARP;
            cand->mbmi.mv[0].as_int         = nearmv0.as_int;
            cand->mbmi.mv[1].as_int         = nearmv1.as_int;
            cand->mbmi.ref_frame[0]         = rf[0];
            cand->mbmi.ref_frame[1]         = rf[1];
            cand->mbmi.ref_mv_idx[0]        = ref_mv_idx;
            cand->mbmi.ref_mv_idx[1]        = 0;

            // Infer the index of compound weighted prediction from DRL list
            cand->mbmi.cwp_idx = xd->skip_mvp_candidate_list.ref_mv_stack[cand->mbmi.ref_mv_idx[0]].cwp_idx;

            cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            // Skip mode is not registered in injected_mvs: as in avm, the regular NEAR_NEARMV with the same MVs is
            // a different (separately signalled) candidate and must still be evaluated
            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
        }
    }

    //restore default fields
    mbmi->skip_mode = 0;

    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

// Points a reference at the block origin, its 8-bit view too for 8-bit encodes. 8-bit encodes have no 16-bit
// reference (NULL), which is left as is.
static INLINE void set_ref_at_block(struct buf_2d* pre, bool lbd, int blk_org_y, int blk_org_x) {
    if (pre->buf0) {
        pre->buf = pre->buf0 + (ptrdiff_t)blk_org_y * pre->stride + blk_org_x;
    }
    if (lbd) {
        pre->buf8 = pre->buf8_0 + (ptrdiff_t)blk_org_y * pre->stride8 + blk_org_x;
    }
}

// Refine the NEW MV(s) of a compound candidate against the other reference's prediction: new_idx 0 / 1 searches
// that side only, 2 searches both jointly. The candidate keeps its MVs if the result can not be signalled.
// mask: the compound mask of the candidate (NULL: average)
static void svt2_compound_new_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                        int new_idx, const uint8_t* mask, int mask_stride) {
    if (new_idx != 2 && ctx->comp_mv_search_ctrls.reuse_single_newmv) {
        return;
    }
    AV2_COMMON* const  cm    = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x     = ctx->av2x;
    MACROBLOCKD* const xd    = &x->e_mbd;
    const BLOCK_SIZE   bsize = ctx->blk_geom->bsize;
    MB_MODE_INFO*      mi0org;
    SAVE_MI(mi0org, xd->mi[0]);
    SET_MI(xd->mi[0], &cand->mbmi);

    const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
    const int_mv                ref_mv     = av2_get_ref_mv(x, new_idx == 1);
    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    struct buf_2d               src_struct;
    if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct)) {
        // The searched references at the block; 8-bit encodes move their 8-bit views too
        const bool lbd = xd->bd == AVM_BITS_8;
        for (int i = 0; i < 2; i++) {
            if (new_idx == 2 || i == new_idx) {
                set_ref_at_block(&xd->plane[0].pre[i], lbd, ctx->blk_org_y, ctx->blk_org_x);
            }
        }
        const int_mv start_mv[2] = {cand->mbmi.mv[0], cand->mbmi.mv[1]};
        int_mv       cur_mv[2]   = {start_mv[0], start_mv[1]};
        int          rate_mv     = 0;
        // avm clamp_mv_in_range(): the searched MVs start inside their search range
        for (int i = 0; i < 2; i++) {
            if (new_idx == 2 || i == new_idx) {
                const int_mv   i_ref_mv = av2_get_ref_mv(x, i);
                SubpelMvLimits mv_limits;
                av2_set_subpel_mv_search_range(&mv_limits, &x->mv_limits, &i_ref_mv.as_mv, cand->mbmi.pb_mv_precision);
                clamp_mv(&cur_mv[i].as_mv, &mv_limits);
            }
        }
        if (new_idx == 2) {
            joint_motion_search_fp* const joint_motion_search = lbd ? av2_joint_motion_search_lbd
                                                                    : av2_joint_motion_search;
            joint_motion_search(cm, x, bsize, cur_mv, mask, mask_stride, &rate_mv);
        } else {
            compound_single_motion_search_interinter_fp* const compound_single_motion_search = lbd
                ? av2_compound_single_motion_search_interinter_lbd
                : av2_compound_single_motion_search_interinter;
            compound_single_motion_search(cm, x, bsize, cur_mv, mask, mask_stride, &rate_mv, new_idx);
        }
        cand->mbmi.mv[0] = cur_mv[0];
        cand->mbmi.mv[1] = cur_mv[1];
        if (cur_mv[0].as_int == INVALID_MV || cur_mv[1].as_int == INVALID_MV ||
            !is_valid_mv_diff(ctx, cm, &cand->mbmi, xd) || !av2_check_newmv_joint_nonzero(cm, x)) {
            cand->mbmi.mv[0] = start_mv[0];
            cand->mbmi.mv[1] = start_mv[1];
        }
    }
    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;
    RESTORE_MI(xd->mi[0], mi0org);
}

static void av2_inject_new_near_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_tot_cnt) {
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    uint32_t                cand_idx   = *cand_tot_cnt;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;

    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[1] == NONE_FRAME) {
            continue;
        }
        if (!is_valid_bipred_ref(ctx, NEW_NEAR_GROUP, rf[0], rf[1])) {
            continue;
        }
        if (!is_valid_comp_ref_priority(ctx, NEW_NEARMV, rf[0], rf[1])) {
            continue;
        }

        //NEW_NEARMV
        if (!is_compound_mode_disallowed(NEW_NEARMV, rf[0], rf[1])) {
            const uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, rf, NEW_NEARMV, 0, 0, 0, 0);

            for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                //NEW_NEARMV
                const MeCandidate* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
                int_mv             to_inj_mv0;
                to_inj_mv0.as_mv.col = ctx->sb_me_mv[rf[0]].x;
                to_inj_mv0.as_mv.row = ctx->sb_me_mv[rf[0]].y;

                int_mv av2_nearmv = xd->ref_mv_stack[ref_frame_type][drli].comp_mv;

                bool inj_mv = !mv_is_already_injected(ctx, to_inj_mv0, av2_nearmv, ref_frame_type) &&
                    svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0]);
                if (inj_mv) {
                    ModeDecisionCandidate* cand = &cand_array[cand_idx];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEW_NEARMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv0.as_int;
                    cand->mbmi.mv[1].as_int         = av2_nearmv.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];
                    cand->mbmi.ref_mv_idx[0]        = drli;

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);
                    if (ctx->comp_mv_search_ctrls.enabled) {
                        svt2_compound_new_mv_search(pcs, ctx, cand, 0, NULL, 0);
                    }

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

                    if (ctx->inter_comp_ctrls.do_nearest_near_new) {
                        ctx->cmp_store.pred0_cnt = 0;
                        ctx->cmp_store.pred1_cnt = 0;
                        inj_comp_modes(pcs, ctx, &cand_idx);
                    }
                    av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_idx);

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = cand->mbmi.mv[0].as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = av2_nearmv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        }

        // NEAR_NEWMV
        {
            uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                ctx->pcs->ppcs->av2_cm->features.max_drl_bits, x, rf, NEAR_NEWMV, 0, 1, 0, 0);
            if (ctx->reduce_max_drl_refmvs && max_drl_index > 1) {
                max_drl_index--;
            }

            for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                int_mv av2_nearmv = xd->ref_mv_stack[rf[0]][drli].this_mv;

                //NEAR_NEWMV
                const MeCandidate* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
                int_mv             to_inj_mv1;
                to_inj_mv1.as_mv.col = ctx->sb_me_mv[rf[1]].x;
                to_inj_mv1.as_mv.row = ctx->sb_me_mv[rf[1]].y;

                bool inj_mv = !mv_is_already_injected(ctx, av2_nearmv, to_inj_mv1, ref_frame_type) &&
                    svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1]);
                if (inj_mv) {
                    ModeDecisionCandidate* cand = &cand_array[cand_idx];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEAR_NEWMV;
                    cand->mbmi.mv[0].as_int         = av2_nearmv.as_int;
                    cand->mbmi.mv[1].as_int         = to_inj_mv1.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                    cand->mbmi.ref_mv_idx[0] = drli; //which NEAR - first drl
                    cand->mbmi.ref_mv_idx[1] = av2_choose_best_mvref(
                        cm, ctx, &cand->mbmi); //which mvp for NEW - second drl

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 1);
                    if (ctx->comp_mv_search_ctrls.enabled) {
                        svt2_compound_new_mv_search(pcs, ctx, cand, 1, NULL, 0);
                    }

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

                    if (ctx->inter_comp_ctrls.do_nearest_near_new) {
                        ctx->cmp_store.pred0_cnt = 0;
                        ctx->cmp_store.pred1_cnt = 0;
                        inj_comp_modes(pcs, ctx, &cand_idx);
                    }
                    av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_idx);

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = av2_nearmv.as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = cand->mbmi.mv[1].as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
        // NEAR_NEWMV_OPTFLOW: as in the avm mode list, the near MV comes from the compound MV stack with a single DRL
        // index (has_second_drl() is false for the optical-flow modes); the NEW MV is the ME MV of rf[1]
        if (cm->features.opfl_refine_type == REFINE_SWITCHABLE &&
            is_valid_bipred_ref(ctx, OPTFLOW_GROUP, rf[0], rf[1])) {
            const BLOCK_SIZE bsize         = ctx->blk_geom->bsize;
            const uint8_t    max_drl_index = (uint8_t)get_drl_refmv_count(
                cm->features.max_drl_bits, x, rf, NEAR_NEWMV_OPTFLOW, 0, 0, 0, 0);
            const MeCandidate* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
            int_mv             to_inj_mv1;
            to_inj_mv1.as_mv.col  = ctx->sb_me_mv[rf[1]].x;
            to_inj_mv1.as_mv.row  = ctx->sb_me_mv[rf[1]].y;
            const bool me_present = svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1]);

            for (uint8_t drli = 0; drli < max_drl_index && me_present; drli++) {
                const int_mv           av2_nearmv = xd->ref_mv_stack[ref_frame_type][drli].this_mv;
                ModeDecisionCandidate* cand       = &cand_array[cand_idx];
                determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                cand->mbmi.cwp_idx              = CWP_EQUAL;
                cand->mbmi.mode                 = NEAR_NEWMV_OPTFLOW;
                cand->mbmi.mv[0].as_int         = av2_nearmv.as_int;
                cand->mbmi.mv[1].as_int         = to_inj_mv1.as_int;
                cand->mbmi.ref_frame[0]         = rf[0];
                cand->mbmi.ref_frame[1]         = rf[1];
                cand->mbmi.ref_mv_idx[0]        = drli;
                cand->mbmi.ref_mv_idx[1]        = 0;
                if (!opfl_allowed_cur_refs_bsize(cm, xd, &cand->mbmi) ||
                    !is_translational_refinement_allowed(cm, bsize, xd, NEAR_NEWMV_OPTFLOW)) {
                    break;
                }
                cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

                // Ensure the current MV can be signaled with the MV precision
                make_mv_precision_compliant(xd, &cand->mbmi, 1);
                if (ctx->comp_mv_search_ctrls.enabled) {
                    svt2_compound_new_mv_search(pcs, ctx, cand, 1, NULL, 0);
                }

                INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            }
        }
    }
    //update tot Candidate count
    *cand_tot_cnt = cand_idx;
}

static INLINE void SV1_setup_pred_plane(Buf2D* dst, BLOCK_SIZE bsize, uint8_t* src, int width, int height, int stride,
                                        int mi_row, int mi_col, int subsampling_x, int subsampling_y) {
    // Offset the buffer pointer
    if (subsampling_y && (mi_row & 0x01) && (mi_size_high[bsize] == 1)) {
        mi_row -= 1;
    }
    if (subsampling_x && (mi_col & 0x01) && (mi_size_wide[bsize] == 1)) {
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

void svt_av2_setup_pred_block(BLOCK_SIZE bsize, Buf2D dst[MAX_PLANES], const Yv12BufferConfig* src, int mi_row,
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
    // to the quantizer tables. Same formula as libavm (av2/encoder/rd.c).
    for (i = 0; i < range; i++) {
        const double q = svt_av2_convert_qindex_to_q(i, bit_depth);
        bit16lut[i]    = (int)(0.0836 * q + 2.4107);
    }
}

void svt_av2_init_me_luts(void) {
    init_me_luts_bd(sad_per_bit_lut_8, QINDEX_RANGE, SVT_EIGHT_BIT);
    init_me_luts_bd(sad_per_bit_lut_10, QINDEX_RANGE, SVT_TEN_BIT);
}

static int svt2_choose_best_warp_mvref(PictureControlSet* pcs, ModeDecisionContext* ctx, MB_MODE_INFO* mbmi) {
    AV2_COMMON* const  cm     = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x      = ctx->av2x;
    MACROBLOCKD* const xd     = &x->e_mbd;
    MV_REFERENCE_FRAME ref[2] = {mbmi->ref_frame[0], mbmi->ref_frame[1]};

    const int max_drl = get_drl_refmv_count(
        cm->features.max_drl_bits, x, ref, mbmi->mode, 0, has_second_drl(mbmi), mbmi->use_amvd, mbmi->skip_mode);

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
        make_mv_precision_compliant(xd, mbmi, 0);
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

// Adds the non-SIMPLE_TRANSLATION motion modes, templated on the simple translation candidate.
static void av2_inj_non_simple_modes(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t simple_idx,
                                     uint32_t* cand_total_cnt) {
    if (!ctx->wm_ctrls.enabled || ctx->wm_ctrls.causal_refinement_stage == WARP_STAGE_OFF) {
        return;
    }
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    AV2_COMMON*            cm         = pcs->ppcs->av2_cm;
    MACROBLOCKD* const     xd         = &ctx->av2x->e_mbd;
    MB_MODE_INFO*          mi0org     = xd->mi[0];
    const int              mi_row     = xd->mi_row;
    const int              mi_col     = xd->mi_col;
    const BLOCK_SIZE       bsize      = mi0org->sb_type[xd->tree_type == CHROMA_PART];

    // The simple translation candidate, before its DIFF/WEDGE candidates if they are injected separately
    const ModeDecisionCandidate* const simple_trans_cand = &cand_array[simple_idx];
    uint32_t                           cand_count        = *cand_total_cnt;

    if (base_cand_dropped_by_mode_cache(ctx, &simple_trans_cand->mbmi)) {
        return;
    }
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

        if (ctx->wm_ctrls.causal_refinement_stage == MD_STAGE_0 && ctx->wm_ctrls.refinement_iterations > 0 &&
            !cand->mbmi.wm_params[0].invalid && !cand->mbmi.wm_params[1].invalid) {
            for (int ref = 0; ref < 2; ref++) {
                if (ref == 0 && cand->mbmi.pb_mv_precision < MV_PRECISION_ONE_PEL) {
                    continue;
                }
                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                struct buf_2d               src_struct;
                const int                   ref_mv_idx = get_ref_mv_idx(&cand->mbmi, ref);
                int_mv                      ref_mv     = av2_get_ref_mv_from_stack(
                    ref, cand->mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, &cand->mbmi);
                if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct) &&
                    av2_is_subpelmv_in_range(&ms_params.mv_limits, cand->mbmi.mv[ref].as_mv)) {
                    // Refine MV in a small range.
                    refine_warped_mv_fp* const refine_warped_mv = xd->bd == AVM_BITS_8 ? av2_refine_warped_mv_lbd
                                                                                       : av2_refine_warped_mv;

                    refine_warped_mv(xd,
                                     cm,
                                     &ms_params,
                                     bsize,
                                     pts[ref],
                                     pts_inref[ref],
                                     total_samples[ref],
                                     (int8_t)ref,
                                     ctx->wm_ctrls.warp_search_method,
                                     ctx->wm_ctrls.refinement_iterations,
                                     ctx->wm_ctrls.refine_early_term);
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

static void av2_inject_tip_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    uint32_t                cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;
    MACROBLOCKD* const      xd         = &ctx->av2x->e_mbd;

    if (!is_tip_allowed(cm, xd)) {
        return;
    }
    MB_MODE_INFO*            mi0org = xd->mi[0];
    const BLOCK_SIZE         bsize  = mi0org->sb_type[xd->tree_type == CHROMA_PART];
    const MV_REFERENCE_FRAME rf[2]  = {TIP_FRAME, NONE_FRAME};
    ModeDecisionCandidate*   cand   = &cand_array[cand_idx];

    memcpy(&cand->mbmi, mi0org, sizeof(MB_MODE_INFO));
    cand->mbmi.comp_group_idx       = 0;
    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
    cand->mbmi.mode                 = NEWMV;
    cand->mbmi.mv[0].as_int         = 0;
    cand->mbmi.ref_frame[0]         = rf[0];
    cand->mbmi.ref_frame[1]         = NONE_FRAME;

    cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
    cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
    cand->mbmi.ref_mv_idx[0] = 0;

    SET_MI(xd->mi[0], &cand->mbmi);
    //CHKN_TIP_TODO: check more dli
    int drli = 0;
    // The stack is not built when the fast rate is off (svt2_generate_mvp_table), so the search below is
    // seeded with a zero MV rather than with whatever the entry holds from another block.
    int_mv refmv = {.as_int = 0};
    if (!ctx->shut_fast_rate) {
        refmv = xd->ref_mv_stack[rf[0]][drli].this_mv;
    }

    SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
    struct buf_2d               src_struct;
    if (!svt2_setup_subpel_ms_params(pcs, ctx, cand, &refmv.as_mv, bsize, &ms_params, &src_struct)) {
        cand->mbmi.warpmv_with_mvd_flag = 0;
        RESTORE_MI(xd->mi[0], mi0org);
        return;
    }
    {
        int                      seed_rate_mv   = 0;
        struct macroblockd_plane saved_xd_plane = xd->plane[0];

        // 8-bit encodes search the 8-bit TIP picture, 10-bit encodes the 16-bit one
        const bool                     lbd                  = xd->bd == AVM_BITS_8;
        single_motion_search_fp* const single_motion_search = lbd ? av2_single_motion_search_lbd
                                                                  : av2_single_motion_search;
        single_motion_search(cm,
                             svt_get_avm_search_sites(ctx->av2_search_sites,
                                                      &ctx->av2_search_sites_stride,
                                                      lbd ? xd->plane[0].pre[0].stride8 : xd->plane[0].pre[0].stride),
                             ctx->av2x,
                             bsize,
                             0,
                             &seed_rate_mv,
                             pcs->scs->tip_ctrls.newmv_search_range,
                             NULL,
                             &cand->mbmi.mv[0],
                             &refmv);
        xd->plane[0] = saved_xd_plane;
    }
    RESTORE_MI(xd->mi[0], mi0org);

    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);
    make_mv_precision_compliant(xd, &cand->mbmi, 0);
    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
        return;
    }
    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_idx);
    *cand_total_cnt = cand_idx;
}

static void av2_inject_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* candidate_total_cnt,
                                      const bool allow_bipred) {
    const AV2_COMMON* const cm             = pcs->ppcs->av2_cm;
    ModeDecisionCandidate*  cand_array     = ctx->fast_cand_array;
    uint32_t                cand_total_cnt = (*candidate_total_cnt);
    const MeCandidate*      me_results     = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    MACROBLOCKD* const      xd             = &ctx->av2x->e_mbd;
    MB_MODE_INFO*           mi0org         = xd->mi[0];

    SAVE_MI(mi0org, xd->mi[0]);

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);

        if (rf[1] == NONE_FRAME) {
            if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0])) {
                continue;
            }
            if (!svt_aom_is_valid_unipred_ref(ctx, PA_ME_GROUP, rf[0])) {
                continue;
            }
            int_mv to_inj_mv    = {0};
            to_inj_mv.as_mv.col = ctx->sb_me_mv[rf[0]].x;
            to_inj_mv.as_mv.row = ctx->sb_me_mv[rf[0]].y;

            const bool mv_injected = mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, ref_frame_type);
            if (!mv_injected || (ctx->bawp_ctrls.enabled && cm->features.enable_bawp)) {
                ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                cand->mbmi.mode                 = NEWMV;
                cand->mbmi.mv[0].as_int         = to_inj_mv.as_int;
                cand->mbmi.ref_frame[0]         = rf[0];
                cand->mbmi.ref_frame[1]         = NONE_FRAME;

                // Ensure the current MV can be signaled with the MV precision
                cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);

                // Ensure the current MV can be signaled with the MV precision
                make_mv_precision_compliant(xd, &cand->mbmi, 0);

                // If MV diff is not valid, don't inject the candidate because it will not be conformant
                if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                    continue;
                }
                if (mv_injected) {
                    SET_MI(xd->mi[0], &cand->mbmi);
                    const bool mvd_nonzero = av2_check_newmv_joint_nonzero(cm, ctx->av2x);
                    RESTORE_MI(xd->mi[0], mi0org);
                    if (mvd_nonzero && !newmv_already_injected(ctx, cand_total_cnt, &cand->mbmi)) {
                        const ModeDecisionCandidate base_cand = *cand;
                        av2_inject_bawp_candidates(pcs, ctx, &base_cand, &cand_total_cnt);
                    }
                    continue;
                }
                INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_total_cnt);
                av2_inject_bawp_candidates(pcs, ctx, cand, &cand_total_cnt);
                av2_inject_interintra_candidates(pcs, ctx, cand, &cand_total_cnt);
                ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                ++ctx->injected_mv_count;
            }
        } else if (allow_bipred) {
            if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0]) ||
                !svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1])) {
                continue;
            }
            if (!is_valid_bipred_ref(ctx, PA_ME_GROUP, rf[0], rf[1])) {
                continue;
            }
            if (!is_valid_comp_ref_priority(ctx, NEW_NEWMV, rf[0], rf[1])) {
                continue;
            }

            int_mv to_inj_mv0;
            to_inj_mv0.as_mv.col = ctx->sb_me_mv[rf[0]].x;
            to_inj_mv0.as_mv.row = ctx->sb_me_mv[rf[0]].y;
            int_mv to_inj_mv1;
            to_inj_mv1.as_mv.col = ctx->sb_me_mv[rf[1]].x;
            to_inj_mv1.as_mv.row = ctx->sb_me_mv[rf[1]].y;
            if (!mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_frame_type)) {
                ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                xd->mi[0]                       = &cand->mbmi;
                cand->mbmi.mode                 = NEW_NEWMV;

                cand->mbmi.mv[0].as_int = to_inj_mv0.as_int;
                cand->mbmi.mv[1].as_int = to_inj_mv1.as_int;
                cand->mbmi.ref_frame[0] = rf[0];
                cand->mbmi.ref_frame[1] = rf[1];

                cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);
                cand->mbmi.ref_mv_idx[1] = 0;

                // Ensure the current MV can be signaled with the MV precision
                make_mv_precision_compliant(xd, &cand->mbmi, 0);
                make_mv_precision_compliant(xd, &cand->mbmi, 1);

                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.motion_mode          = SIMPLE_TRANSLATION;
                if (ctx->comp_mv_search_ctrls.enabled) {
                    svt2_compound_new_mv_search(pcs, ctx, cand, 2, NULL, 0);
                }

                // If MV diff is not valid, don't inject the candidate because it will not be conformant
                if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                    continue;
                }

                const uint32_t simple_idx = cand_total_cnt;
                INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                if (ctx->inter_comp_ctrls.do_me) {
                    ctx->cmp_store.pred0_cnt = 0;
                    ctx->cmp_store.pred1_cnt = 0;
                    inj_comp_modes(pcs, ctx, &cand_total_cnt);
                }

                xd->mi[0] = mi0org;

                av2_inj_non_simple_modes(pcs, ctx, simple_idx, &cand_total_cnt);
                av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_total_cnt);

                ctx->injected_mvs[ctx->injected_mv_count][0].as_int = cand->mbmi.mv[0].as_int;
                ctx->injected_mvs[ctx->injected_mv_count][1].as_int = cand->mbmi.mv[1].as_int;
                ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                ++ctx->injected_mv_count;
            }
        }
    }

    xd->mi[0] = mi0org;
    // update the total number of candidates injected
    (*candidate_total_cnt) = cand_total_cnt;
}

static void inject_zz_backup_candidate(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    const AV2_COMMON* const cm       = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      xd       = &ctx->av2x->e_mbd;
    uint32_t                cand_idx = *cand_total_cnt;
    // Ref 0 is the highest-ranked reference, and num_total_refs > 0 outside I_SLICE
    const MV_REFERENCE_FRAME rf = 0;

    ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_idx];

    memcpy(&cand->mbmi, xd->mi[0], sizeof(MB_MODE_INFO));
    cand->mbmi.comp_group_idx       = 0;
    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
    cand->mbmi.mode                 = NEWMV;
    cand->mbmi.mv[0].as_int         = 0;
    cand->mbmi.ref_frame[0]         = rf;
    cand->mbmi.ref_frame[1]         = NONE_FRAME;
    // Take the first DRL entry rather than av2_choose_best_mvref(): the point here is a candidate that
    // always exists, not the cheapest way to code it
    cand->mbmi.ref_mv_idx[0] = 0;

    cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
    cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
    make_mv_precision_compliant(xd, &cand->mbmi, 0);

    // MVD sign derivation never applies at the frame MV precision (it needs pb_mv_precision < QTR_PEL), so the
    // zero MV needs no sign adjustment
    assert(!is_mvd_sign_derive_allowed(cm, xd, &cand->mbmi));

    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
    *cand_total_cnt = cand_idx;
}

// The JMVD base-reference MV search, its validity checks and the compound setup for one
// candidate. The weight in cand->mbmi.cwp_idx is live throughout, so the search returns the MV
// that suits that weight, as avm's handle_newmv() does. False when the candidate does not survive.
static bool svt2_jmvd_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                const int_mv* ref_mvs, int jmvd_base_ref_list, BLOCK_SIZE bsize,
                                const MV_REFERENCE_FRAME* rf, MB_MODE_INFO* mi0org) {
    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    int_mv cur_mv[2];
    cur_mv[0].as_mv.col = ctx->sb_me_mv[rf[0]].x;
    cur_mv[0].as_mv.row = ctx->sb_me_mv[rf[0]].y;
    cur_mv[1].as_mv.col = ctx->sb_me_mv[rf[1]].x;
    cur_mv[1].as_mv.row = ctx->sb_me_mv[rf[1]].y;

    SET_MI(xd->mi[0], &cand->mbmi);

    const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    struct buf_2d               src_struct;
    if (!svt2_setup_subpel_ms_params(
            pcs, ctx, cand, &ref_mvs[jmvd_base_ref_list].as_mv, bsize, &ms_params, &src_struct)) {
        xd->plane[0].pre[0] = saved_pre0;
        xd->plane[0].pre[1] = saved_pre1;
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }

    // The searched reference at the block; 8-bit encodes move its 8-bit view too and search at 8 bits
    const bool lbd = xd->bd == AVM_BITS_8;
    set_ref_at_block(&xd->plane[0].pre[jmvd_base_ref_list], lbd, ctx->blk_org_y, ctx->blk_org_x);

    int rate_mv = 0;

    compound_single_motion_search_interinter_fp* const compound_single_motion_search = lbd
        ? av2_compound_single_motion_search_interinter_lbd
        : av2_compound_single_motion_search_interinter;
    compound_single_motion_search(cm, x, bsize, cur_mv, NULL, 0, &rate_mv, jmvd_base_ref_list);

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
    // MVD sign derivation may move the coded MVD (and re-derive the other MV)
    if (accept) {
        accept = svt2_mvd_sign_derive_adjust(pcs, ctx, cand) && av2_check_newmv_joint_nonzero(cm, x);
    }
    RESTORE_MI(xd->mi[0], mi0org);

    if (!accept) {
        return false;
    }

    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);
    return true;
}

static void av2_inject_jmvd_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;
    const BLOCK_SIZE       bsize      = ctx->blk_geom->bsize;
    MB_MODE_INFO*          mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[1] == NONE_FRAME) {
            continue;
        }

        // jmvd not valid when each ref is the same
        if (rf[0] == rf[1]) {
            continue;
        }
        if (!is_valid_bipred_ref(ctx, JMVD_GROUP, rf[0], rf[1])) {
            continue;
        }
        if (!is_valid_comp_ref_priority(ctx, JOINT_NEWMV, rf[0], rf[1])) {
            continue;
        }
        {
            // Generate an estimate of the MVD signalling cost
            MV_COST_PARAMS mv_cost_params;
            MV             ref_mv      = kZeroMv;
            MV             mv_dist_est = {.row = 4, .col = 4};
            init_mv_cost_params(&mv_cost_params, x->mv_costs, 0, &ref_mv, cm->features.fr_mv_precision, 0);
            int      mv_cost    = av2_get_mv_err_cost(&mv_dist_est, &mv_cost_params);
            uint32_t distortion = MAX(ctx->best_fp_mvp_dist[rf[0]], ctx->best_fp_mvp_dist[rf[1]]);

            // Skip this ref pair if the MVD rate estimate is too high to justify the potential improvement in distortion
            if (distortion < (uint32_t)mv_cost * ctx->jmvd_ctrls.dist_vs_mvd_th) {
                continue;
            }
            // Skip this ref pair if the MVP distortion is "good enough"
            if (distortion < block_size_wide[bsize] * block_size_high[bsize] * ctx->jmvd_ctrls.mvp_dist_th) {
                continue;
            }
        }

        MB_MODE_INFO base_mbmi         = *mi0org;
        base_mbmi.mode                 = JOINT_NEWMV;
        base_mbmi.motion_mode          = SIMPLE_TRANSLATION;
        base_mbmi.ref_frame[0]         = rf[0];
        base_mbmi.ref_frame[1]         = rf[1];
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

        const uint8_t      base_ref   = jmvd_base_ref_list ? rf[1] : rf[0];
        const MeCandidate* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
        if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, base_ref)) {
            continue;
        }

        const uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
            cm->features.max_drl_bits, x, rf, JOINT_NEWMV, 0, 0, 0, 0);
        const uint8_t cap_max_drl_index = MIN(ctx->jmvd_ctrls.max_drl, max_drl_index);

        for (uint8_t drli = 0; drli < cap_max_drl_index; drli++) {
            const int_mv ref_mvs[2] = {
                av2_get_ref_mv_from_stack(0, base_mbmi.ref_frame, drli, /*x->mbmi_ext*/ xd, &base_mbmi),
                av2_get_ref_mv_from_stack(1, base_mbmi.ref_frame, drli, /*x->mbmi_ext*/ xd, &base_mbmi)};

            for (uint8_t scale_mode = 0; scale_mode < JOINT_NEWMV_SCALE_FACTOR_CNT; scale_mode++) {
                if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
                    SVT_ERROR("Mode decision candidate count exceeded");
                    break;
                }
                ModeDecisionCandidate* cand = &cand_array[cand_idx];

                cand->mbmi                 = base_mbmi;
                cand->mbmi.ref_mv_idx[0]   = drli;
                cand->mbmi.jmvd_scale_mode = scale_mode;

                if (!svt2_jmvd_mv_search(pcs, ctx, cand, ref_mvs, jmvd_base_ref_list, bsize, rf, mi0org)) {
                    continue;
                }
                INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                av2_inject_cwp_candidates(pcs, ctx, cand, &cand_idx);
                av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_idx);
            }
        }
    }

    RESTORE_MI(xd->mi[0], mi0org);
    *cand_total_cnt = cand_idx;
}

// The AMVD NEAR_NEWMV / NEW_NEARMV single-side MV search, its validity checks and the compound
// setup for one candidate. The weight in cand->mbmi.cwp_idx is live throughout the search.
static bool svt2_amvd_near_new_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                         BLOCK_SIZE bsize, MB_MODE_INFO* mi0org, int new_ref_idx, int near_ref_idx,
                                         MV near_mv) {
    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    SET_MI(xd->mi[0], &cand->mbmi);

    const int_mv ref_mv = av2_get_ref_mv(x, new_ref_idx);

    const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    struct buf_2d               src_struct;
    if (!svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct)) {
        xd->plane[0].pre[0] = saved_pre0;
        xd->plane[0].pre[1] = saved_pre1;
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }

    // The searched reference at the block; 8-bit encodes move its 8-bit view too and search
    // at 8 bits
    const bool lbd = xd->bd == AVM_BITS_8;
    set_ref_at_block(&xd->plane[0].pre[new_ref_idx], lbd, ctx->blk_org_y, ctx->blk_org_x);

    int_mv cur_mv[2];
    cur_mv[new_ref_idx].as_int = 0;
    cur_mv[near_ref_idx].as_mv = near_mv;

    int rate_mv = 0;

    compound_single_motion_search_interinter_fp* const compound_single_motion_search = lbd
        ? av2_compound_single_motion_search_interinter_lbd
        : av2_compound_single_motion_search_interinter;
    compound_single_motion_search(cm, x, bsize, cur_mv, NULL, 0, &rate_mv, new_ref_idx);

    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;

    int accept = cur_mv[new_ref_idx].as_int != INVALID_MV;
    if (accept) {
        cand->mbmi.mv[new_ref_idx] = cur_mv[new_ref_idx];
        accept                     = av2_check_newmv_joint_nonzero(cm, x);
    }
    RESTORE_MI(xd->mi[0], mi0org);

    if (!accept) {
        return false;
    }

    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);
    return true;
}

// The AMVD NEW_NEWMV joint search, which produces both MVs. The weight in cand->mbmi.cwp_idx is
// live throughout the search.
static bool svt2_amvd_joint_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                      BLOCK_SIZE bsize, MB_MODE_INFO* mi0org) {
    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    SET_MI(xd->mi[0], &cand->mbmi);

    const int_mv ref_mv = av2_get_ref_mv(x, 0);

    const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    struct buf_2d               src_struct;
    if (!svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct)) {
        xd->plane[0].pre[0] = saved_pre0;
        xd->plane[0].pre[1] = saved_pre1;
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }

    // The joint search alternates the searched ref, so both refs are needed at the block origin;
    // 8-bit encodes move their 8-bit views too and search at 8 bits
    const bool lbd = xd->bd == AVM_BITS_8;
    for (int ref = 0; ref < 2; ref++) {
        set_ref_at_block(&xd->plane[0].pre[ref], lbd, ctx->blk_org_y, ctx->blk_org_x);
    }

    int_mv cur_mv[2];
    int    rate_mv = 0;
    assert(cand->mbmi.pb_mv_precision == cand->mbmi.max_mv_precision);

    amvd_joint_motion_search_fp* const amvd_joint_motion_search = lbd ? av2_amvd_joint_motion_search_lbd
                                                                      : av2_amvd_joint_motion_search;
    amvd_joint_motion_search(cm, x, bsize, cur_mv, NULL, 0, &rate_mv);

    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;

    // The search leaves an MV at its ref MV when no better AMVD position exists; then no MVD exists
    cand->mbmi.mv[0] = cur_mv[0];
    cand->mbmi.mv[1] = cur_mv[1];
    const int accept = av2_check_newmv_joint_nonzero(cm, x);
    RESTORE_MI(xd->mi[0], mi0org);

    if (!accept) {
        return false;
    }

    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);
    return true;
}

// The AMVD joint-MVD base-reference search, with the other MV derived from the coded MVD as the
// decoder does. The weight in cand->mbmi.cwp_idx is live throughout the search.
static bool svt2_amvd_jmvd_mv_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand,
                                     BLOCK_SIZE bsize, MB_MODE_INFO* mi0org, int jmvd_base_ref_list) {
    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x  = ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    SET_MI(xd->mi[0], &cand->mbmi);

    // The AMVD search starts from the ref MVs (the other MV is reset to its ref MV by the search)
    int_mv cur_mv[2] = {av2_get_ref_mv(x, 0), av2_get_ref_mv(x, 1)};

    const struct buf_2d         saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d         saved_pre1 = xd->plane[0].pre[1];
    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    struct buf_2d               src_struct;
    if (!svt2_setup_subpel_ms_params(
            pcs, ctx, cand, &cur_mv[jmvd_base_ref_list].as_mv, bsize, &ms_params, &src_struct)) {
        xd->plane[0].pre[0] = saved_pre0;
        xd->plane[0].pre[1] = saved_pre1;
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }

    // The searched reference at the block; 8-bit encodes move its 8-bit view too and search at
    // 8 bits
    const bool lbd = xd->bd == AVM_BITS_8;
    set_ref_at_block(&xd->plane[0].pre[jmvd_base_ref_list], lbd, ctx->blk_org_y, ctx->blk_org_x);

    int rate_mv = 0;

    compound_single_motion_search_interinter_fp* const compound_single_motion_search = lbd
        ? av2_compound_single_motion_search_interinter_lbd
        : av2_compound_single_motion_search_interinter;
    compound_single_motion_search(cm, x, bsize, cur_mv, NULL, 0, &rate_mv, jmvd_base_ref_list);

    // Derive the other MV from the coded MVD as the decoder does
    MV  other_mv = kZeroMv;
    int accept   = cur_mv[jmvd_base_ref_list].as_int != INVALID_MV &&
        get_othermv_for_jointmv_mode(cm,
                                     bsize,
                                     x,
                                     &cand->mbmi,
                                     cur_mv[jmvd_base_ref_list].as_mv,
                                     &other_mv,
                                     cand->mbmi.pb_mv_precision,
                                     enable_adaptive_mvd_resolution(cm, &cand->mbmi),
                                     jmvd_base_ref_list);

    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;

    if (accept) {
        cand->mbmi.mv[jmvd_base_ref_list]           = cur_mv[jmvd_base_ref_list];
        cand->mbmi.mv[1 - jmvd_base_ref_list].as_mv = other_mv;
        accept                                      = av2_check_newmv_joint_nonzero(cm, x);
    }
    RESTORE_MI(xd->mi[0], mi0org);

    if (!accept) {
        return false;
    }

    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);
    return true;
}

static void av2_inject_amvd_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                       bool allow_bipred) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    uint32_t               cand_idx   = *cand_total_cnt;
    const BLOCK_SIZE       bsize      = ctx->blk_geom->bsize;
    const MeCandidate*     me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    MB_MODE_INFO*          mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[1] == NONE_FRAME) {
            if (!svt_aom_is_valid_unipred_ref(ctx, AMVD_GROUP, rf[0])) {
                continue;
            }
            if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0])) {
                continue;
            }

            {
                // Generate an estimate of the MVD signalling cost
                MV_COST_PARAMS mv_cost_params;
                MV             ref_mv      = kZeroMv;
                MV             mv_dist_est = {.row = 0, .col = 4};
                init_mv_cost_params(&mv_cost_params, x->mv_costs, 1, &ref_mv, cm->features.fr_mv_precision, 0);
                int      mv_cost    = av2_get_mv_err_cost(&mv_dist_est, &mv_cost_params);
                uint32_t distortion = ctx->best_fp_mvp_dist[rf[0]];

                // Skip this ref pair if the MVD rate estimate is too high to justify the potential improvement in distortion
                if (distortion < (uint32_t)mv_cost * ctx->amvd_ctrls.dist_vs_mvd_th) {
                    continue;
                }
            }
            if (ctx->amvd_ctrls.inj_new && !dropped_by_mode_cache(ctx, NEWMV, rf, false)) {
                int max_drl_index = get_drl_refmv_count(
                    pcs->ppcs->av2_cm->features.max_drl_bits, ctx->av2x, rf, NEWMV, 0, 0, 1, 0);
                max_drl_index = MIN(ctx->amvd_ctrls.max_drl, max_drl_index);
                for (int drl = 0; drl < max_drl_index; drl++) {
                    ModeDecisionCandidate* cand = &cand_array[cand_idx];

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEWMV;
                    cand->mbmi.mv[0].as_mv.col      = 0;
                    cand->mbmi.mv[0].as_mv.row      = 0;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = NONE_FRAME;
                    cand->mbmi.ref_mv_idx[0]        = drl;
                    cand->mbmi.ref_mv_idx[1]        = 0;
                    cand->mbmi.use_amvd             = 1;

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);

                    SET_MI(xd->mi[0], &cand->mbmi);

                    int    ref_mv_idx = get_ref_mv_idx(&cand->mbmi, 0);
                    int_mv mvref      = av2_get_ref_mv_from_stack(
                        0, cand->mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, &cand->mbmi);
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
                        // The searched reference at the block; 8-bit encodes move its 8-bit view too and search at
                        // 8 bits
                        const bool lbd = xd->bd == AVM_BITS_8;
                        set_ref_at_block(&xd->plane[0].pre[0], lbd, ctx->blk_org_y, ctx->blk_org_x);
                        assert(cand->mbmi.pb_mv_precision == cand->mbmi.max_mv_precision);
                        int_mv best_mv;
                        best_mv.as_int = INVALID_MV;
                        int rate_mv    = 0;

                        amvd_single_motion_search_fp* const amvd_single_motion_search = lbd
                            ? av2_amvd_single_motion_search_lbd
                            : av2_amvd_single_motion_search;
                        amvd_single_motion_search(pcs->ppcs->av2_cm,
                                                  ctx->av2x,
                                                  xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART],
                                                  &best_mv.as_mv,
                                                  &rate_mv,
                                                  0);
                        if (best_mv.as_int != INVALID_MV) {
                            cand->mbmi.mv[0] = best_mv;
                            ok               = true;
                        }
                    }
                    xd->plane[0].pre[0] = saved_pre;
                    RESTORE_MI(xd->mi[0], mi0org);

                    // TODO: Should AMVD injection be gated by previously injected candidates and should they
                    // be considered when skipping future cands
                    if (ok /*&&
                        (!mv_is_already_injected(ctx, cand->mbmi.mv[0], cand->mbmi.mv[0], ref_frame_type))*/) {
                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        av2_inject_bawp_candidates(pcs, ctx, cand, &cand_idx);
                        av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
                        //ctx->injected_mvs[ctx->injected_mv_count][0].as_int = cand->mbmi.mv[0].as_int;
                        //ctx->injected_ref_types[ctx->injected_mv_count] = ref_frame_type;
                        //++ctx->injected_mv_count;
                    }
                }
            }
        } else if (allow_bipred) {
            if (!is_valid_bipred_ref(ctx, AMVD_GROUP, rf[0], rf[1])) {
                continue;
            }
            {
                // Generate an estimate of the MVD signalling cost
                MV_COST_PARAMS mv_cost_params;
                MV             ref_mv      = kZeroMv;
                MV             mv_dist_est = {.row = 0, .col = 4};
                init_mv_cost_params(&mv_cost_params, x->mv_costs, 1, &ref_mv, cm->features.fr_mv_precision, 0);
                int      mv_cost    = av2_get_mv_err_cost(&mv_dist_est, &mv_cost_params);
                uint32_t distortion = MAX(ctx->best_fp_mvp_dist[rf[0]], ctx->best_fp_mvp_dist[rf[1]]);

                // Skip this ref pair if the MVD rate estimate is too high to justify the potential improvement in distortion
                if (distortion < (uint32_t)mv_cost * ctx->amvd_ctrls.dist_vs_mvd_th) {
                    continue;
                }
            }
            if (ctx->amvd_ctrls.inj_near_new) {
                if (!is_valid_comp_ref_priority(ctx, NEW_NEARMV, rf[0], rf[1])) {
                    continue;
                }

                for (uint8_t new_ref_idx = 0; new_ref_idx < 2; new_ref_idx++) {
                    const int             near_ref_idx = 1 - new_ref_idx;
                    const PREDICTION_MODE mode         = new_ref_idx ? NEAR_NEWMV : NEW_NEARMV;
                    if (is_compound_mode_disallowed(mode, rf[0], rf[1])) {
                        continue;
                    }
                    if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, new_ref_idx ? rf[0] : rf[1])) {
                        continue;
                    }
                    if (dropped_by_mode_cache(ctx, mode, rf, false)) {
                        continue;
                    }
                    uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                        cm->features.max_drl_bits, x, rf, mode, 0, new_ref_idx, 1, 0);
                    // NEAR_NEWMV has a second drl
                    uint8_t max_drl_index_2nd = new_ref_idx
                        ? (uint8_t)get_drl_refmv_count(cm->features.max_drl_bits, x, rf, mode, 1, new_ref_idx, 1, 0)
                        : 1;
                    if (ctx->reduce_max_drl_refmvs && new_ref_idx) {
                        if (max_drl_index > 1) {
                            max_drl_index--;
                        }
                        if (max_drl_index_2nd > 1) {
                            max_drl_index_2nd--;
                        }
                    }
                    max_drl_index     = MIN(ctx->amvd_ctrls.max_drl, max_drl_index);
                    max_drl_index_2nd = MIN(ctx->amvd_ctrls.max_drl, max_drl_index_2nd);
                    for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                        for (uint8_t drli2 = 0; drli2 < max_drl_index_2nd; drli2++) {
                            ModeDecisionCandidate* cand = &cand_array[cand_idx];

                            const MV near_mv = new_ref_idx ? xd->ref_mv_stack[rf[0]][drli].this_mv.as_mv
                                                           : xd->ref_mv_stack[ref_frame_type][drli].comp_mv.as_mv;

                            memcpy(&cand->mbmi, mi0org, sizeof(MB_MODE_INFO));
                            cand->mbmi.mode                   = mode;
                            cand->mbmi.motion_mode            = SIMPLE_TRANSLATION;
                            cand->mbmi.ref_frame[0]           = rf[0];
                            cand->mbmi.ref_frame[1]           = rf[1];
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

                            if (!svt2_amvd_near_new_mv_search(
                                    pcs, ctx, cand, bsize, mi0org, new_ref_idx, near_ref_idx, near_mv)) {
                                continue;
                            }
                            // TODO: Should AMVD injection be gated by previously injected candidates and should they
                            // be considered when skipping future cands
                            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        }
                    }
                }
            }
            // NEW_NEWMV AMVD: as in avm's handle_newmv(), both MVs come from av2_amvd_joint_motion_search(), an AMVD
            // search that alternates between the two refs starting from the ref MVs. NEW_NEWMV_OPTFLOW reuses these
            // MVs (avm's reuse_comp_mv_for_opfl) and is copied from this cand by av2_inject_optflow_candidates
            if (ctx->amvd_ctrls.inj_new_new && is_valid_comp_ref_priority(ctx, NEW_NEWMV, rf[0], rf[1]) &&
                !dropped_by_mode_cache(ctx, NEW_NEWMV, rf, false) &&
                svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0]) &&
                svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1])) {
                uint8_t max_drl_index = (uint8_t)get_drl_refmv_count(
                    cm->features.max_drl_bits, x, rf, NEW_NEWMV, 0, 0, 1, 0);

                max_drl_index = MIN(ctx->amvd_ctrls.max_drl, max_drl_index);
                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                    ModeDecisionCandidate* cand = &cand_array[cand_idx];

                    memcpy(&cand->mbmi, mi0org, sizeof(MB_MODE_INFO));
                    cand->mbmi.mode                 = NEW_NEWMV;
                    cand->mbmi.motion_mode          = SIMPLE_TRANSLATION;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];
                    cand->mbmi.ref_mv_idx[0]        = drli;
                    cand->mbmi.ref_mv_idx[1]        = 0;
                    cand->mbmi.use_amvd             = 1;
                    cand->mbmi.jmvd_scale_mode      = 0;
                    cand->mbmi.cwp_idx              = CWP_EQUAL;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;

                    cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

                    if (!svt2_amvd_joint_mv_search(pcs, ctx, cand, bsize, mi0org)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                }
            }
            // JOINT_NEWMV AMVD: as in avm's handle_newmv(), the base-ref MV comes from
            // av2_compound_single_motion_search_interinter(), whose joint AMVD branch (av2_joint_amvd_motion_search)
            // starts from the ref MVs and moves the other MV with the projected and scaled MVD. Only the first
            // JOINT_AMVD_SCALE_FACTOR_CNT scale modes are valid with AMVD. JOINT_NEWMV_OPTFLOW reuses these MVs and is
            // copied from this cand by av2_inject_optflow_candidates
            bool joint_gated = false;
            if (ctx->jmvd_ctrls.dist_vs_mvd_th || ctx->jmvd_ctrls.mvp_dist_th) {
                // JMVD gates (as in av2_inject_jmvd_candidates)
                MV_COST_PARAMS mv_cost_params;
                MV             ref_mv      = kZeroMv;
                MV             mv_dist_est = {.row = 0, .col = 4};
                init_mv_cost_params(&mv_cost_params, x->mv_costs, 1, &ref_mv, cm->features.fr_mv_precision, 0);
                int      mv_cost    = av2_get_mv_err_cost(&mv_dist_est, &mv_cost_params);
                uint32_t distortion = MAX(ctx->best_fp_mvp_dist[rf[0]], ctx->best_fp_mvp_dist[rf[1]]);
                joint_gated         = distortion < (uint32_t)mv_cost * ctx->jmvd_ctrls.dist_vs_mvd_th ||
                    distortion < block_size_wide[bsize] * block_size_high[bsize] * ctx->jmvd_ctrls.mvp_dist_th;
            }
            if (ctx->amvd_ctrls.inj_joint_new && !joint_gated && rf[0] != rf[1] &&
                !dropped_by_mode_cache(ctx, JOINT_NEWMV, rf, false) &&
                is_valid_comp_ref_priority(ctx, JOINT_NEWMV, rf[0], rf[1])) {
                MB_MODE_INFO base_mbmi         = *mi0org;
                base_mbmi.mode                 = JOINT_NEWMV;
                base_mbmi.motion_mode          = SIMPLE_TRANSLATION;
                base_mbmi.ref_frame[0]         = rf[0];
                base_mbmi.ref_frame[1]         = rf[1];
                base_mbmi.ref_mv_idx[0]        = 0;
                base_mbmi.ref_mv_idx[1]        = 0;
                base_mbmi.use_amvd             = 1;
                base_mbmi.jmvd_scale_mode      = 0;
                base_mbmi.cwp_idx              = CWP_EQUAL;
                base_mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                base_mbmi.comp_group_idx       = 0;
                base_mbmi.max_mv_precision     = cm->features.fr_mv_precision;
                base_mbmi.pb_mv_precision      = cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &base_mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &base_mbmi, NOT_USED_VALUE);
                base_mbmi.refinemv_flag = get_default_refinemv_flag(cm, &base_mbmi);

                const bool jmvd_valid = !is_ref_frame_same_side(cm, &base_mbmi) &&
                    is_ref_frame_same_dist(cm, &base_mbmi);
                const int     jmvd_base_ref_list = jmvd_valid ? get_joint_mvd_base_ref_list(cm, &base_mbmi) : 0;
                const uint8_t base_ref           = jmvd_base_ref_list ? rf[1] : rf[0];
                uint8_t       max_drl_index      = jmvd_valid &&
                        svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, base_ref)
                    ? (uint8_t)get_drl_refmv_count(cm->features.max_drl_bits, x, rf, JOINT_NEWMV, 0, 0, 1, 0)
                    : 0;

                max_drl_index = MIN(ctx->amvd_ctrls.max_drl, max_drl_index);
                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                    for (uint8_t scale_mode = 0; scale_mode < JOINT_AMVD_SCALE_FACTOR_CNT; scale_mode++) {
                        if (cand_idx + 1 >= pcs->ppcs->max_can_count) {
                            SVT_ERROR("Mode decision candidate count exceeded");
                            break;
                        }
                        ModeDecisionCandidate* cand = &cand_array[cand_idx];

                        cand->mbmi                 = base_mbmi;
                        cand->mbmi.ref_mv_idx[0]   = drli;
                        cand->mbmi.jmvd_scale_mode = scale_mode;

                        if (!svt2_amvd_jmvd_mv_search(pcs, ctx, cand, bsize, mi0org, jmvd_base_ref_list)) {
                            continue;
                        }
                        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                        av2_inject_cwp_candidates(pcs, ctx, cand, &cand_idx);
                    }
                }
            }
            // NEAR_NEWMV_OPTFLOW AMVD: av2_inject_optflow_candidates does not copy NEAR_NEWMV (its optical-flow
            // variant has no second DRL), so the cand is built here. The near MV and the NEW ref MV come from the
            // compound MV stack with a single DRL index; the NEW MV is searched around its ref MV as for NEAR_NEWMV
            if (ctx->amvd_ctrls.inj_near_new_opfl && cm->features.opfl_refine_type == REFINE_SWITCHABLE &&
                !dropped_by_mode_cache(ctx, NEAR_NEWMV_OPTFLOW, rf, false) &&
                is_valid_bipred_ref(ctx, OPTFLOW_GROUP, rf[0], rf[1]) &&
                is_valid_comp_ref_priority(ctx, NEAR_NEWMV_OPTFLOW, rf[0], rf[1]) &&
                svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1])) {
                const PREDICTION_MODE mode          = NEAR_NEWMV_OPTFLOW;
                const int             new_ref_idx   = 1;
                uint8_t               max_drl_index = (uint8_t)get_drl_refmv_count(
                    cm->features.max_drl_bits, x, rf, mode, 0, 0, 1, 0);

                max_drl_index = MIN(ctx->amvd_ctrls.max_drl, max_drl_index);
                for (uint8_t drli = 0; drli < max_drl_index; drli++) {
                    ModeDecisionCandidate* cand    = &cand_array[cand_idx];
                    const MV               near_mv = xd->ref_mv_stack[ref_frame_type][drli].this_mv.as_mv;

                    memcpy(&cand->mbmi, mi0org, sizeof(MB_MODE_INFO));
                    cand->mbmi.mode                 = mode;
                    cand->mbmi.motion_mode          = SIMPLE_TRANSLATION;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];
                    cand->mbmi.ref_mv_idx[0]        = drli;
                    cand->mbmi.ref_mv_idx[1]        = 0;
                    cand->mbmi.use_amvd             = 1;
                    cand->mbmi.jmvd_scale_mode      = 0;
                    cand->mbmi.cwp_idx              = CWP_EQUAL;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.mv[0].as_mv          = near_mv;
                    if (!opfl_allowed_cur_refs_bsize(cm, xd, &cand->mbmi) ||
                        !is_translational_refinement_allowed(cm, bsize, xd, mode)) {
                        break;
                    }

                    cand->mbmi.max_mv_precision = cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.refinemv_flag = get_default_refinemv_flag(cm, &cand->mbmi);

                    if (!svt2_amvd_near_new_mv_search(
                            pcs, ctx, cand, bsize, mi0org, new_ref_idx, /*near_ref_idx=*/0, near_mv)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                }
            }
        }
    }

    RESTORE_MI(xd->mi[0], mi0org);
    *cand_total_cnt = cand_idx;
}

static void av2_inject_global_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt,
                                         const bool allow_bipred) {
    uint32_t                cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate*  cand_array = ctx->fast_cand_array;
    const AV2_COMMON* const cm         = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      xd         = &ctx->av2x->e_mbd;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);

        //single ref/list
        if (rf[1] == NONE_FRAME) {
            assert(rf[0] < INTER_REFS_PER_FRAME);
            if (!svt_aom_is_valid_unipred_ref(ctx, GLOBAL_GROUP, rf[0])) {
                continue;
            }
            const int_mv gmv = xd->global_mvs[rf[0]];

            ModeDecisionCandidate* cand = &cand_array[cand_idx];
            // svt_aom_product_full_mode_decision copies wm_params_l0/l1 for every winning GLOBALMV
            // block; fast_cand_array is not zero-initialised, so seed them rather than read garbage.
            cand->wm_params_l0 = cm->global_motion[rf[0]];
            cand->wm_params_l1 = cm->global_motion[rf[0]];

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.comp_group_idx       = 0;
            cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
            cand->mbmi.mode                 = GLOBALMV;
            cand->mbmi.mv[0].as_int         = gmv.as_int;
            cand->mbmi.ref_frame[0]         = rf[0];
            cand->mbmi.ref_frame[1]         = NONE_FRAME;
            // GLOBALMV carries no DRL index (get_drl_refmv_count returns 1 for it).
            cand->mbmi.ref_mv_idx[0] = 0;
            cand->mbmi.wm_params[0]  = cm->global_motion[rf[0]];
            cand->mbmi.wm_params[1]  = cm->global_motion[rf[0]];

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
            av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
            // Deliberately NOT recorded in ctx->injected_mvs: AVM evaluates GLOBALMV and NEWMV
            // independently (skip_repeated_mv only ever arbitrates GLOBALMV against NEARMV), and
            // with an identity model gmv is (0,0), which would otherwise suppress the very common
            // NEWMV (0,0) in av2_inject_new_candidates and everything it seeds.
        } else if (allow_bipred) {
            if (!is_valid_bipred_ref(ctx, GLOBAL_GROUP, rf[0], rf[1])) {
                continue;
            }
            if (!is_valid_comp_ref_priority(ctx, GLOBAL_GLOBALMV, rf[0], rf[1])) {
                continue;
            }

            const int_mv gmv0 = xd->global_mvs[rf[0]];
            const int_mv gmv1 = xd->global_mvs[rf[1]];

            ctx->cmp_store.pred0_cnt = 0;
            ctx->cmp_store.pred1_cnt = 0;

            ModeDecisionCandidate* cand = &cand_array[cand_idx];
            cand->wm_params_l0          = cm->global_motion[rf[0]];
            cand->wm_params_l1          = cm->global_motion[rf[1]];
            determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
            cand->mbmi.comp_group_idx       = 0;
            cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
            cand->mbmi.mode                 = GLOBAL_GLOBALMV;
            cand->mbmi.mv[0].as_mv          = gmv0.as_mv;
            cand->mbmi.mv[1].as_mv          = gmv1.as_mv;
            cand->mbmi.ref_frame[0]         = rf[0];
            cand->mbmi.ref_frame[1]         = rf[1];
            cand->mbmi.ref_mv_idx[0]        = 0;
            cand->mbmi.ref_mv_idx[1]        = 0;
            cand->mbmi.wm_params[0]         = cm->global_motion[rf[0]];
            cand->mbmi.wm_params[1]         = cm->global_motion[rf[1]];

            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);

            INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);

            // inj_comp_modes clones this candidate wholesale, so cand->mbmi must already be final.
            if (ctx->inter_comp_ctrls.do_global) {
                inj_comp_modes(pcs, ctx, &cand_idx);
            }
            // Not recorded in ctx->injected_mvs - see the single-ref branch.
        }
    }
    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

// Build the base warp model without refinement.
static void set_warp_base_model(const AV2_COMMON* cm, MACROBLOCKD* xd, MB_MODE_INFO* mbmi) {
    int_mv center_mv;
    av2_get_warp_base_params(
        cm, mbmi, &mbmi->wm_params[0], &center_mv, xd->warp_param_stack[av2_ref_frame_type(mbmi->ref_frame)]);
    av2_set_warp_translation(xd->mi_row, xd->mi_col, mbmi->sb_type[PLANE_TYPE_Y], center_mv.as_mv, &mbmi->wm_params[0]);
    av2_get_shear_params(&mbmi->wm_params[0], NULL);
    mbmi->wm_params[0].invalid = 0;
}

static void av2_inject_warp_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    uint32_t               cand_idx   = *cand_total_cnt;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    AV2_COMMON*            cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    int                    mi_row     = xd->mi_row;
    int                    mi_col     = xd->mi_col;
    BLOCK_SIZE             bsize      = xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART];
    MB_MODE_INFO*          mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    static const uint8_t max_pyr_mvd[5] = {0, UINT8_MAX, UINT8_MAX, 4, 3};
    const int            prune_level    = ctx->wm_ctrls.prune_warp_delta_modes;
    const int            pyramid_level  = pcs->ppcs->temporal_layer_index + 1;
    int                  mvd_refs       = ctx->wm_ctrls.warpmv_mvd_refs;
    if (ctx->wm_ctrls.warpmv_mvd_refinement_stage == WARP_STAGE_OFF) {
        mvd_refs = 0;
    }
    if (prune_level) {
        mvd_refs = pyramid_level >= max_pyr_mvd[prune_level] ? 0 : MIN(mvd_refs, 2);
    }

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);

        //single ref/list
        if (rf[1] != NONE_FRAME) {
            continue;
        }
        assert(rf[0] < INTER_REFS_PER_FRAME);
        if (!svt_aom_is_valid_unipred_ref(ctx, WARP_GROUP, rf[0])) {
            continue;
        }

        int max_warp_ref_idx = xd->valid_num_warp_candidates[rf[0]];
        for (int warp_ref_idx = 0; warp_ref_idx < max_warp_ref_idx; warp_ref_idx++) {
            if (xd->warp_param_stack[rf[0]][warp_ref_idx].proj_type == PROJ_DEFAULT) {
                continue;
            }
            for (int mvd_flag = 0; mvd_flag < 1 + (warp_ref_idx < mvd_refs); mvd_flag++) {
                ModeDecisionCandidate* cand = &cand_array[cand_idx];

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                SET_MI(xd->mi[0], &cand->mbmi);
                cand->mbmi.mode             = WARPMV;
                cand->mbmi.motion_mode      = WARP_DELTA;
                cand->mbmi.ref_frame[0]     = rf[0];
                cand->mbmi.ref_frame[1]     = NONE_FRAME;
                cand->mbmi.ref_mv_idx[0]    = 0;
                cand->mbmi.ref_mv_idx[1]    = 0;
                cand->mbmi.warp_inter_intra = 0;

                cand->mbmi.max_num_warp_candidates   = MAX_WARP_REF_CANDIDATES;
                cand->mbmi.warp_ref_idx              = warp_ref_idx;
                cand->mbmi.six_param_warp_model_flag = 0;
                if (mvd_flag && !allow_warpmv_with_mvd_coding(cm, &cand->mbmi)) {
                    RESTORE_MI(xd->mi[0], mi0org);
                    continue;
                }
                cand->mbmi.warpmv_with_mvd_flag = mvd_flag;
                cand->mbmi.max_mv_precision     = cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision      = cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.wm_params[0]            = xd->warp_param_stack[rf[0]][cand->mbmi.warp_ref_idx].wm_params;
                WarpedMotionParams* ref_warp_model = &cand->mbmi.wm_params[0];
                cand->mbmi.mv[0]                   = get_mv_from_wrl(
                    xd,
                    ref_warp_model,
                    !cand->mbmi.warpmv_with_mvd_flag ? MV_PRECISION_ONE_EIGHTH_PEL : cand->mbmi.pb_mv_precision,
                    bsize,
                    xd->mi_col,
                    xd->mi_row);

                if (!is_warp_candidate_inside_of_frame(cm, xd, cand->mbmi.mv[0])) {
                    RESTORE_MI(xd->mi[0], mi0org);
                    continue;
                }

                //if (!mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, frame_type))
                {
                    if (mvd_flag && ctx->wm_ctrls.warpmv_mvd_refinement_stage == MD_STAGE_0) {
                        int_mv refmv = cand->mbmi.mv[0];

                        SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                        struct buf_2d               src_struct;
                        if (!svt2_setup_subpel_ms_params(
                                pcs, ctx, cand, &refmv.as_mv, bsize, &ms_params, &src_struct)) {
                            cand->mbmi.warpmv_with_mvd_flag = 0;
                            RESTORE_MI(xd->mi[0], mi0org);
                            continue;
                        }
                        if (ctx->wm_ctrls.warpmv_mvd_fullpel) {
                            int           seed_rate_mv = 0;
                            struct buf_2d saved_pre    = xd->plane[0].pre[0];
                            // The search reads the reference at the block: 8-bit encodes search on the 8-bit view,
                            // 10-bit encodes on the 16-bit one
                            const bool lbd = xd->bd == AVM_BITS_8;
                            if (lbd) {
                                xd->plane[0].pre[0].buf8 = saved_pre.buf8 +
                                    (ptrdiff_t)ctx->blk_org_y * saved_pre.stride8 + ctx->blk_org_x;
                            } else {
                                xd->plane[0].pre[0].buf = saved_pre.buf0 +
                                    (ptrdiff_t)ctx->blk_org_y * saved_pre.stride + ctx->blk_org_x;
                            }
                            single_motion_search_fp* const single_motion_search = lbd ? av2_single_motion_search_lbd
                                                                                      : av2_single_motion_search;
                            single_motion_search(cm,
                                                 svt_get_avm_search_sites(ctx->av2_search_sites,
                                                                          &ctx->av2_search_sites_stride,
                                                                          lbd ? saved_pre.stride8 : saved_pre.stride),
                                                 ctx->av2x,
                                                 bsize,
                                                 0,
                                                 &seed_rate_mv,
                                                 WARPMV_MVD_SEARCH_RANGE,
                                                 NULL,
                                                 &cand->mbmi.mv[0],
                                                 &refmv);
                            xd->plane[0].pre[0] = saved_pre;
                        }
                        refine_mv_for_base_param_warp_model_fp* const refine_mv_for_base_param_warp_model = xd->bd ==
                                AVM_BITS_8
                            ? av2_refine_mv_for_base_param_warp_model_lbd
                            : av2_refine_mv_for_base_param_warp_model;

                        if (!refine_mv_for_base_param_warp_model(cm,
                                                                 xd,
                                                                 &cand->mbmi,
                                                                 &ms_params,
                                                                 ctx->wm_ctrls.warp_search_method,
                                                                 ctx->wm_ctrls.refinement_iterations,
                                                                 ctx->wm_ctrls.refine_early_term)) {
                            cand->mbmi.warpmv_with_mvd_flag = 0;
                            RESTORE_MI(xd->mi[0], mi0org);
                            continue;
                        }
                    } else if (mvd_flag) {
                        set_warp_base_model(cm, xd, &cand->mbmi);
                    } else {
                        av2_reduce_warp_model(ref_warp_model);
                        av2_get_shear_params(ref_warp_model, NULL);
                        ref_warp_model->invalid = 0;
                        av2_set_warp_translation(mi_row, mi_col, bsize, cand->mbmi.mv[0].as_mv, ref_warp_model);
                    }
                    assign_warpmv(cm, xd->submi, bsize, ref_warp_model, mi_row, mi_col, 0);

                    INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
                    RESTORE_MI(xd->mi[0], mi0org);
                    av2_inject_interintra_candidates(pcs, ctx, cand, &cand_idx);
                    //ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    //ctx->injected_ref_types[ctx->injected_mv_count]     = frame_type;
                    //++ctx->injected_mv_count;
                }
            }
        }
    }
    RESTORE_MI(xd->mi[0], mi0org);
    //update tot Candidate count
    *cand_total_cnt = cand_idx;
}

// The cand gets the WARP_DELTA param search
bool svt_aom_is_warp_delta_cand(const AV2_COMMON* cm, const MB_MODE_INFO* mbmi) {
    return mbmi->mode == WARP_NEWMV && mbmi->motion_mode == WARP_DELTA && allow_warp_parameter_signaling(cm, mbmi);
}

// The WARP_DELTA param search of this cand is left to a later stage
static bool is_warp_delta_deferred(const ModeDecisionContext* ctx, const AV2_COMMON* cm, const MB_MODE_INFO* mbmi) {
    return (ctx->wm_ctrls.delta_refinement_stage != MD_STAGE_0 || ctx->wm_ctrls.delta_winner_cands) &&
        svt_aom_is_warp_delta_cand(cm, mbmi);
}

// Search stage of the warp mode of the cand
static MdStage get_warp_refinement_stage(const WmCtrls* wm_ctrls, const AV2_COMMON* cm, const MB_MODE_INFO* mbmi) {
    if (mbmi->mode == WARPMV) {
        return wm_ctrls->warpmv_mvd_refinement_stage;
    }
    if (mbmi->motion_mode == WARP_DELTA) {
        return svt_aom_is_warp_delta_cand(cm, mbmi) ? wm_ctrls->delta_refinement_stage
                                                    : wm_ctrls->delta_base_refinement_stage;
    }
    return mbmi->motion_mode == WARP_EXTEND ? wm_ctrls->extend_refinement_stage : wm_ctrls->causal_refinement_stage;
}

// The model av2_pick_warp_delta() starts its search from, i.e. its result with no refinement
static void set_warp_delta_start_model(const AV2_COMMON* cm, MACROBLOCKD* xd, MB_MODE_INFO* mbmi,
                                       const WARP_CANDIDATE* warp_param_stack) {
    WarpedMotionParams* params = &mbmi->wm_params[0];
    WarpedMotionParams  base_params;
    int_mv              center_mv;
    av2_get_warp_base_params(cm, mbmi, &base_params, &center_mv, warp_param_stack);
    params->wmtype   = mbmi->six_param_warp_model_flag ? AFFINE : ROTZOOM;
    params->wmmat[2] = base_params.wmmat[2];
    params->wmmat[3] = base_params.wmmat[3];
    if (mbmi->six_param_warp_model_flag) {
        params->wmmat[4] = base_params.wmmat[4];
        params->wmmat[5] = base_params.wmmat[5];
    } else {
        params->wmmat[4] = -params->wmmat[3];
        params->wmmat[5] = params->wmmat[2];
    }
    av2_reduce_warp_model(params);
    av2_get_shear_params(params, NULL);
    params->invalid = 0;
    av2_set_warp_translation(xd->mi_row, xd->mi_col, mbmi->sb_type[PLANE_TYPE_Y], center_mv.as_mv, params);
}

// evaluate_motion_mode_for_winner_candidates: run the deferred delta search; false keeps the start model
bool svt_aom_warp_delta_winner_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    AV2_COMMON* const  cm   = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd   = &ctx->av2x->e_mbd;
    MB_MODE_INFO*      mbmi = &cand->mbmi;
    MB_MODE_INFO*      mi0org;
    SAVE_MI(mi0org, xd->mi[0]);
    SET_MI(xd->mi[0], mbmi);
    const BLOCK_SIZE         bsize          = mbmi->sb_type[PLANE_TYPE_Y];
    const MV_REFERENCE_FRAME ref_frame_type = av2_ref_frame_type(mbmi->ref_frame);
    const WarpedMotionParams start_wm       = mbmi->wm_params[0];
    const int_mv             start_mv       = mbmi->mv[0];
    int_mv                   mvref = av2_get_ref_mv_from_stack(0, mbmi->ref_frame, get_ref_mv_idx(mbmi, 0), xd, mbmi);
    SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
    struct buf_2d               src_struct;
    int                         valid = 0;
    if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct)) {
        const WarpDeltaSearchCtrls warp_delta_ctrls = {
            .fast_decoupled_search                = ctx->wm_ctrls.fast_warp_delta_decoupled_search,
            .early_term_warp_delta_refine_th_perc = ctx->wm_ctrls.early_term_warp_delta_refine_th_perc};
        pick_warp_delta_fp* const pick_warp_delta = xd->bd == AVM_BITS_8 ? av2_pick_warp_delta_lbd
                                                                         : av2_pick_warp_delta;

        valid = pick_warp_delta(cm,
                                xd,
                                mbmi,
                                &ms_params,
                                &ctx->md_rate_est_ctx->mode_costs,
                                xd->warp_param_stack[ref_frame_type],
                                &warp_delta_ctrls);
    }
    if (!valid || !is_valid_mv_diff(ctx, cm, mbmi, xd)) {
        mbmi->wm_params[0] = start_wm;
        mbmi->mv[0]        = start_mv;
        RESTORE_MI(xd->mi[0], mi0org);
        return false;
    }
    assign_warpmv(cm, xd->submi, bsize, &mbmi->wm_params[0], xd->mi_row, xd->mi_col, 0);
    RESTORE_MI(xd->mi[0], mi0org);
    return true;
}

// Refine survivors once at the selected stage, using current neighbor data.
bool svt_aom_refine_warp_candidate(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    AV2_COMMON* const   cm   = pcs->ppcs->av2_cm;
    MACROBLOCK* const   x    = ctx->av2x;
    MACROBLOCKD* const  xd   = &x->e_mbd;
    MB_MODE_INFO* const mbmi = &cand->mbmi;
    if (!is_warp_mode(mbmi->motion_mode) || (mbmi->mode == WARPMV && !mbmi->warpmv_with_mvd_flag)) {
        return false;
    }
    MdStage refinement_stage = get_warp_refinement_stage(&ctx->wm_ctrls, cm, mbmi);
    assert(refinement_stage >= MD_STAGE_0 && refinement_stage <= MD_STAGE_3);
    if (refinement_stage == MD_STAGE_0) {
        return false;
    }
    // If the selected stage is skipped, use the next active stage, as IFS does.
    if (!ctx->perform_mds1) {
        refinement_stage = MD_STAGE_3;
    } else {
        if (refinement_stage == MD_STAGE_1 && ctx->bypass_md_stage_1) {
            refinement_stage = MD_STAGE_2;
        }
        if (refinement_stage == MD_STAGE_2 && ctx->bypass_md_stage_2) {
            refinement_stage = MD_STAGE_3;
        }
    }
    if (ctx->md_stage != refinement_stage) {
        return false;
    }
    const bool delta_search   = mbmi->motion_mode == WARP_DELTA && allow_warp_parameter_signaling(cm, mbmi);
    const bool fullpel_search = mbmi->mode == WARPMV && mbmi->warpmv_with_mvd_flag && ctx->wm_ctrls.warpmv_mvd_fullpel;
    if (!delta_search && !fullpel_search && !ctx->wm_ctrls.refinement_iterations) {
        return false;
    }

    MB_MODE_INFO start;
    memcpy(&start, mbmi, sizeof(start));
    MB_MODE_INFO* const saved_mi   = xd->mi[0];
    const struct buf_2d saved_pre0 = xd->plane[0].pre[0];
    const struct buf_2d saved_pre1 = xd->plane[0].pre[1];
    const struct buf_2d saved_dst  = xd->plane[0].dst;
    const struct buf_2d saved_src  = x->plane[0].src;
    SET_MI(xd->mi[0], mbmi);
    const BLOCK_SIZE bsize    = mbmi->sb_type[PLANE_TYPE_Y];
    const int        num_refs = 1 + has_second_ref(mbmi);
    const bool       lbd      = xd->bd == AVM_BITS_8;
    bool             valid    = true;

    if (mbmi->motion_mode == WARP_CAUSAL) {
        // Compound refinement requires two valid models.
        if (mbmi->wm_params[0].invalid || (num_refs == 2 && mbmi->wm_params[1].invalid)) {
            valid = false;
        } else {
            for (int ref = 0; ref < num_refs; ++ref) {
                if (ref == 0 && mbmi->pb_mv_precision < MV_PRECISION_ONE_PEL) {
                    continue;
                }
                int       pts[SAMPLES_ARRAY_SIZE], pts_inref[SAMPLES_ARRAY_SIZE];
                const int num_samples = av2_findSamples(cm, xd, pts, pts_inref, ref);
                if (!num_samples) {
                    continue;
                }
                const int_mv ref_mv = av2_get_ref_mv_from_stack(
                    ref, mbmi->ref_frame, get_ref_mv_idx(mbmi, ref), xd, mbmi);
                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                struct buf_2d               src_struct;
                if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct) &&
                    av2_is_subpelmv_in_range(&ms_params.mv_limits, mbmi->mv[ref].as_mv)) {
                    refine_warped_mv_fp* const refine_warped_mv = lbd ? av2_refine_warped_mv_lbd : av2_refine_warped_mv;
                    refine_warped_mv(xd,
                                     cm,
                                     &ms_params,
                                     bsize,
                                     pts,
                                     pts_inref,
                                     num_samples,
                                     (int8_t)ref,
                                     ctx->wm_ctrls.warp_search_method,
                                     ctx->wm_ctrls.refinement_iterations,
                                     ctx->wm_ctrls.refine_early_term);
                }
            }
        }
    } else {
        // Use the WRL MV for WARPMV, or the DRL MV for WARP_NEWMV.
        int_mv                      ref_mv    = mbmi->mode == WARPMV
            ? mbmi->mv[0]
            : av2_get_ref_mv_from_stack(0, mbmi->ref_frame, get_ref_mv_idx(mbmi, 0), xd, mbmi);
        SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
        struct buf_2d               src_struct;
        valid = svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct);
        if (valid && fullpel_search) {
            int                 seed_rate_mv = 0;
            const struct buf_2d pre          = xd->plane[0].pre[0];
            if (lbd) {
                xd->plane[0].pre[0].buf8 = pre.buf8 + (ptrdiff_t)ctx->blk_org_y * pre.stride8 + ctx->blk_org_x;
            } else {
                xd->plane[0].pre[0].buf = pre.buf0 + (ptrdiff_t)ctx->blk_org_y * pre.stride + ctx->blk_org_x;
            }
            single_motion_search_fp* const single_motion_search = lbd ? av2_single_motion_search_lbd
                                                                      : av2_single_motion_search;
            single_motion_search(
                cm,
                svt_get_avm_search_sites(
                    ctx->av2_search_sites, &ctx->av2_search_sites_stride, lbd ? pre.stride8 : pre.stride),
                x,
                bsize,
                0,
                &seed_rate_mv,
                WARPMV_MVD_SEARCH_RANGE,
                NULL,
                &mbmi->mv[0],
                &ref_mv);
            xd->plane[0].pre[0] = pre;
        }
        if (valid) {
            valid = av2_is_subpelmv_in_range(&ms_params.mv_limits, mbmi->mv[0].as_mv);
        }
        if (valid && mbmi->motion_mode == WARP_DELTA) {
            if (delta_search) {
                const WarpDeltaSearchCtrls ctrls = {
                    .fast_decoupled_search                = ctx->wm_ctrls.fast_warp_delta_decoupled_search,
                    .early_term_warp_delta_refine_th_perc = ctx->wm_ctrls.early_term_warp_delta_refine_th_perc};
                pick_warp_delta_fp* const pick_warp_delta = lbd ? av2_pick_warp_delta_lbd : av2_pick_warp_delta;
                valid = pick_warp_delta(cm,
                                        xd,
                                        mbmi,
                                        &ms_params,
                                        &ctx->md_rate_est_ctx->mode_costs,
                                        xd->warp_param_stack[av2_ref_frame_type(mbmi->ref_frame)],
                                        &ctrls);
            } else {
                refine_mv_for_base_param_warp_model_fp* const refine_mv_for_base_param_warp_model = lbd
                    ? av2_refine_mv_for_base_param_warp_model_lbd
                    : av2_refine_mv_for_base_param_warp_model;
                valid = refine_mv_for_base_param_warp_model(cm,
                                                            xd,
                                                            mbmi,
                                                            &ms_params,
                                                            ctx->wm_ctrls.warp_search_method,
                                                            ctx->wm_ctrls.refinement_iterations,
                                                            ctx->wm_ctrls.refine_early_term);
            }
        } else if (valid && mbmi->motion_mode == WARP_EXTEND) {
            const CANDIDATE_MV* neighbor = &xd->ref_mv_stack[mbmi->ref_frame[0]][mbmi->ref_mv_idx[0]];
            POSITION            base_pos = {0, 0};
            valid = get_extend_base_pos(cm, xd, mbmi, neighbor->row_offset, neighbor->col_offset, &base_pos);
            if (valid) {
                const MB_MODE_INFO* neighbor_mi       = xd->mi[base_pos.row * xd->mi_stride + base_pos.col];
                const bool          neighbor_is_above = xd->up_available && base_pos.row == -1 && base_pos.col >= 0;
                WarpedMotionParams  neighbor_params;
                av2_get_neighbor_warp_model(cm, xd, neighbor_mi, &neighbor_params);
                refine_mv_for_warp_extend_fp* const refine_mv_for_warp_extend = lbd ? av2_refine_mv_for_warp_extend_lbd
                                                                                    : av2_refine_mv_for_warp_extend;
                refine_mv_for_warp_extend(cm,
                                          xd,
                                          &ms_params,
                                          neighbor_is_above,
                                          bsize,
                                          &neighbor_params,
                                          ctx->wm_ctrls.warp_search_method,
                                          ctx->wm_ctrls.refinement_iterations,
                                          ctx->wm_ctrls.refine_early_term);
            }
        }
    }

    valid = valid && is_valid_mv_diff(ctx, cm, mbmi, xd) && av2_check_newmv_joint_nonzero(cm, x);
    for (int ref = 0; ref < num_refs; ++ref) {
        valid = valid && !mbmi->wm_params[ref].invalid;
    }
    if (!valid) {
        memcpy(mbmi, &start, sizeof(start));
    }
    const bool changed = valid && memcmp(mbmi, &start, sizeof(start)) != 0;
    for (int ref = 0; ref < num_refs; ++ref) {
        // Restore subblock MVs even if refinement was rejected.
        if (!mbmi->wm_params[ref].invalid) {
            assign_warpmv(cm, xd->submi, bsize, &mbmi->wm_params[ref], xd->mi_row, xd->mi_col, ref);
        }
    }
    xd->plane[0].pre[0] = saved_pre0;
    xd->plane[0].pre[1] = saved_pre1;
    xd->plane[0].dst    = saved_dst;
    x->plane[0].src     = saved_src;
    RESTORE_MI(xd->mi[0], saved_mi);
    return changed;
}

// Inject base_cand (WARP_NEWMV) at the lower MV precisions, down to 1-pel (flexible MV resolution). The warp model
// depends on the MV, so it is rebuilt from the rounded MV at each precision.
static void av2_inject_flex_mv_warp_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                   const ModeDecisionCandidate* base_cand, uint32_t* cand_total_cnt) {
    AV2_COMMON* const      cm         = pcs->ppcs->av2_cm;
    MACROBLOCK* const      x          = ctx->av2x;
    MACROBLOCKD* const     xd         = &x->e_mbd;
    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;
    const MB_MODE_INFO*    base_mbmi  = &base_cand->mbmi;
    const BLOCK_SIZE       bsize      = ctx->blk_geom->bsize;
    const int              mi_row     = xd->mi_row;
    const int              mi_col     = xd->mi_col;
    uint32_t               cand_idx   = *cand_total_cnt;

    // The DRL (used to code the MVD) is not built when the fast rate is off
    if (!ctx->flex_mv_ctrls.enabled || ctx->shut_fast_rate || base_mbmi->mode != WARP_NEWMV ||
        base_mbmi->pb_mv_precision != base_mbmi->max_mv_precision || !is_pb_mv_precision_active(cm, base_mbmi, bsize) ||
        base_cand_dropped_by_mode_cache(ctx, base_mbmi)) {
        return;
    }
    // TIP is not a ranked reference, so it has no entry in the ref-pruning tables
    if (!is_tip_ref_frame(base_mbmi->ref_frame[0])) {
        const bool valid_refs = has_second_ref(base_mbmi)
            ? is_valid_bipred_ref(ctx, FLEX_MV_RES_GROUP, base_mbmi->ref_frame[0], base_mbmi->ref_frame[1])
            : svt_aom_is_valid_unipred_ref(ctx, FLEX_MV_RES_GROUP, base_mbmi->ref_frame[0]);
        if (!valid_refs) {
            return;
        }
    }
    const int8_t ref_frame_type = av2_ref_frame_type(base_mbmi->ref_frame);
    // The frame MV precision is the last one of the set (the base candidate)
    const PRECISION_SET* precision_def = &av2_mv_precision_sets[base_mbmi->mb_precision_set];
    assert(precision_def->precision[precision_def->num_precisions - 1] == base_mbmi->max_mv_precision);
    MB_MODE_INFO* mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    for (int precision_dx = precision_def->num_precisions - 2; precision_dx >= 0; precision_dx--) {
        const MvSubpelPrecision pb_mv_precision = precision_def->precision[precision_dx];
        if (pb_mv_precision < MV_PRECISION_ONE_PEL || svt2_skip_flex_mv_precision(ctx, precision_def, precision_dx) ||
            cand_idx + 1 >= pcs->ppcs->max_can_count) {
            break;
        }
        ModeDecisionCandidate* cand = &cand_array[cand_idx];
        *cand                       = *base_cand;
        MB_MODE_INFO* mbmi          = &cand->mbmi;
        mbmi->pb_mv_precision       = pb_mv_precision;
        SET_MI(xd->mi[0], mbmi);

        // Select the DRL entry, and move the MV to the precision grid
        mbmi->ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, mbmi);
        make_mv_precision_compliant(xd, mbmi, 0);

        const int_mv ref_mv = av2_get_ref_mv_from_stack(0, mbmi->ref_frame, mbmi->ref_mv_idx[0], xd, mbmi);
        SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
        struct buf_2d               src_struct;
        if (!svt2_setup_subpel_ms_params(pcs, ctx, cand, &ref_mv.as_mv, bsize, &ms_params, &src_struct) ||
            !av2_is_subpelmv_in_range(&ms_params.mv_limits, mbmi->mv[0].as_mv)) {
            continue;
        }

        // Rebuild the warp model from the MV at this precision
        bool valid = false;
        if (mbmi->motion_mode == WARP_CAUSAL) {
            // Least squares projection of the neighbor samples, then the MV refinement
            int pts[SAMPLES_ARRAY_SIZE], pts_inref[SAMPLES_ARRAY_SIZE];
            mbmi->num_proj_ref[0] = av2_findSamples(cm, xd, pts, pts_inref, 0);
            if (mbmi->num_proj_ref[0] > 0) {
                mbmi->wm_params[0].wmtype = DEFAULT_WMTYPE;
                av2_find_projection(mbmi->num_proj_ref[0],
                                    pts,
                                    pts_inref,
                                    bsize,
                                    mbmi->mv[0].as_mv,
                                    &mbmi->wm_params[0],
                                    mi_row,
                                    mi_col,
                                    NULL);
                mbmi->wm_params[0].invalid = 0;
                if (ctx->wm_ctrls.causal_refinement_stage == MD_STAGE_0 && ctx->wm_ctrls.refinement_iterations > 0) {
                    refine_warped_mv_fp* const refine_warped_mv = xd->bd == AVM_BITS_8 ? av2_refine_warped_mv_lbd
                                                                                       : av2_refine_warped_mv;

                    refine_warped_mv(xd,
                                     cm,
                                     &ms_params,
                                     bsize,
                                     pts,
                                     pts_inref,
                                     mbmi->num_proj_ref[0],
                                     0,
                                     ctx->wm_ctrls.warp_search_method,
                                     ctx->wm_ctrls.refinement_iterations,
                                     ctx->wm_ctrls.refine_early_term);
                }
                valid = true;
            }
        } else if (mbmi->motion_mode == WARP_DELTA) {
            // Same model search as av2_inject_warp_new_candidates()
            if (!allow_warp_parameter_signaling(cm, mbmi)) {
                if (ctx->wm_ctrls.delta_base_refinement_stage != MD_STAGE_0) {
                    set_warp_base_model(cm, xd, mbmi);
                    valid = true;
                } else {
                    refine_mv_for_base_param_warp_model_fp* const refine_mv_for_base_param_warp_model = xd->bd ==
                            AVM_BITS_8
                        ? av2_refine_mv_for_base_param_warp_model_lbd
                        : av2_refine_mv_for_base_param_warp_model;
                    valid = refine_mv_for_base_param_warp_model(cm,
                                                                xd,
                                                                mbmi,
                                                                &ms_params,
                                                                ctx->wm_ctrls.warp_search_method,
                                                                ctx->wm_ctrls.refinement_iterations,
                                                                ctx->wm_ctrls.refine_early_term);
                }
            } else if (is_warp_delta_deferred(ctx, cm, mbmi)) {
                set_warp_delta_start_model(cm, xd, mbmi, xd->warp_param_stack[ref_frame_type]);
                valid = true;
            } else {
                const WarpDeltaSearchCtrls warp_delta_ctrls = {
                    .fast_decoupled_search                = ctx->wm_ctrls.fast_warp_delta_decoupled_search,
                    .early_term_warp_delta_refine_th_perc = ctx->wm_ctrls.early_term_warp_delta_refine_th_perc};
                pick_warp_delta_fp* const pick_warp_delta = xd->bd == AVM_BITS_8 ? av2_pick_warp_delta_lbd
                                                                                 : av2_pick_warp_delta;

                valid = pick_warp_delta(cm,
                                        xd,
                                        mbmi,
                                        &ms_params,
                                        &ctx->md_rate_est_ctx->mode_costs,
                                        xd->warp_param_stack[ref_frame_type],
                                        &warp_delta_ctrls);
            }
        } else if (mbmi->motion_mode == WARP_EXTEND) {
            // Extend the warp model of the neighbor of the DRL entry to the MV (or to the MV predicted by the neighbor warp
            // model when it is not valid), then the MV refinement, as av2_inject_warp_new_candidates()
            const CANDIDATE_MV* neighbor = &xd->ref_mv_stack[mbmi->ref_frame[0]][mbmi->ref_mv_idx[0]];
            POSITION            base_pos = {0, 0};
            if (get_extend_base_pos(cm, xd, mbmi, neighbor->row_offset, neighbor->col_offset, &base_pos)) {
                const MB_MODE_INFO* neighbor_mi       = xd->mi[base_pos.row * xd->mi_stride + base_pos.col];
                const bool          neighbor_is_above = xd->up_available && (base_pos.row == -1 && base_pos.col >= 0);
                WarpedMotionParams  neighbor_params;
                av2_get_neighbor_warp_model(cm, xd, neighbor_mi, &neighbor_params);

                const int_mv       mv0 = mbmi->mv[0];
                WarpedMotionParams wm_params0;
                memset(&wm_params0, 0, sizeof(wm_params0));
                bool model_valid = true;
                if (!av2_extend_warp_model(neighbor_is_above,
                                           bsize,
                                           &mbmi->mv[0].as_mv,
                                           mi_row,
                                           mi_col,
                                           &neighbor_params,
                                           &wm_params0,
                                           NULL)) {
                    mbmi->wm_params[0] = wm_params0;
                } else {
                    mbmi->mv[0] = get_warp_motion_vector(
                        xd, &neighbor_params, mbmi->pb_mv_precision, bsize, mi_col, mi_row);
                    if (mbmi->pb_mv_precision >= MV_PRECISION_HALF_PEL) {
                        const FULLPEL_MV full_mv       = get_fullmv_from_mv(&mbmi->mv[0].as_mv);
                        const MV         sub_mv        = get_mv_from_fullmv(&full_mv);
                        MV               sub_mv_offset = {0, 0};
                        get_phase_from_mv(ref_mv.as_mv, &sub_mv_offset, mbmi->pb_mv_precision);
                        mbmi->mv[0].as_mv.col = sub_mv.col + sub_mv_offset.col;
                        mbmi->mv[0].as_mv.row = sub_mv.row + sub_mv_offset.row;
                    }
                    model_valid = av2_is_subpelmv_in_range(&ms_params.mv_limits, mbmi->mv[0].as_mv) &&
                        !av2_extend_warp_model(neighbor_is_above,
                                               bsize,
                                               &mbmi->mv[0].as_mv,
                                               mi_row,
                                               mi_col,
                                               &neighbor_params,
                                               &mbmi->wm_params[0],
                                               NULL);
                }
                if (model_valid && av2_is_subpelmv_in_range(&ms_params.mv_limits, mbmi->mv[0].as_mv)) {
                    if (ctx->wm_ctrls.extend_refinement_stage == MD_STAGE_0) {
                        refine_mv_for_warp_extend_fp* const refine_mv_for_warp_extend = xd->bd == AVM_BITS_8
                            ? av2_refine_mv_for_warp_extend_lbd
                            : av2_refine_mv_for_warp_extend;
                        refine_mv_for_warp_extend(cm,
                                                  xd,
                                                  &ms_params,
                                                  neighbor_is_above,
                                                  bsize,
                                                  &neighbor_params,
                                                  ctx->wm_ctrls.warp_search_method,
                                                  ctx->wm_ctrls.refinement_iterations,
                                                  ctx->wm_ctrls.refine_early_term);
                        // Keep the refined MV and model only if the MV changed
                        if (mbmi->mv[0].as_int == mv0.as_int) {
                            mbmi->mv[0]        = mv0;
                            mbmi->wm_params[0] = wm_params0;
                        }
                    }
                    valid = true;
                }
            }
        }

        // If MV diff is not valid, don't inject the candidate because it will not be conformant
        if (!valid || !is_valid_mv_diff(ctx, cm, mbmi, xd) || !av2_check_newmv_joint_nonzero(cm, x) ||
            svt2_is_flex_mv_cand_injected(cand_array, cand_idx, mbmi)) {
            continue;
        }
        if (!mbmi->wm_params[0].invalid) {
            assign_warpmv(cm, xd->submi, bsize, &mbmi->wm_params[0], mi_row, mi_col, 0);
        }
        INC_MD_CAND_CNT(cand_idx, pcs->ppcs->max_can_count);
    }
    RESTORE_MI(xd->mi[0], mi0org);
    *cand_total_cnt = cand_idx;
}

static void av2_inject_warp_new_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           uint32_t* candidate_total_cnt) {
    ModeDecisionCandidate* cand_array     = ctx->fast_cand_array;
    uint32_t               cand_total_cnt = (*candidate_total_cnt);
    const MeCandidate*     me_results     = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];

    AV2_COMMON*        cm     = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd     = &ctx->av2x->e_mbd;
    int                mi_row = xd->mi_row;
    int                mi_col = xd->mi_col;
    BLOCK_SIZE         bsize  = xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART];
    MB_MODE_INFO*      mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    // Source pass 0 injects the PA-ME MVs, pass 1 the PME MVs
    const int num_mv_src = 2;
    for (int mv_src = 0; mv_src < num_mv_src; mv_src++) {
        for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
            const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
            MV_REFERENCE_FRAME       rf[2];
            av2_set_ref_frame(rf, ref_frame_type);
            if (rf[1] != NONE_FRAME) {
                continue;
            }
            if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0])) {
                continue;
            }
            if (!svt_aom_is_valid_unipred_ref(ctx, WARP_GROUP, rf[0])) {
                continue;
            }
            if (dropped_by_mode_cache(ctx, WARP_NEWMV, rf, false)) {
                continue;
            }

            Mv to_inj_mv;
            if (mv_src == 0) {
                to_inj_mv = ctx->sb_me_mv[rf[0]];
            } else {
                if (!ctx->updated_enable_pme || !ctx->valid_pme_mv[rf[0]]) {
                    continue;
                }
                to_inj_mv = ctx->best_pme_mv[rf[0]];
                if (to_inj_mv.as_int == ctx->sb_me_mv[rf[0]].as_int) {
                    continue;
                }
            }

            if (ctx->wm_ctrls.causal_refinement_stage != WARP_STAGE_OFF) {
                ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                SET_MI(xd->mi[0], &cand->mbmi);

                cand->mbmi.mode            = WARP_NEWMV;
                cand->mbmi.motion_mode     = WARP_CAUSAL;
                cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                cand->mbmi.ref_frame[0]    = rf[0];
                cand->mbmi.ref_frame[1]    = NONE_FRAME;

                cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, &cand->mbmi);

                // If MV diff is not valid, don't inject the candidate because it will not be conformant
                if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                    continue;
                }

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

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);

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

                    if (ctx->wm_ctrls.causal_refinement_stage == MD_STAGE_0 &&
                        ctx->wm_ctrls.refinement_iterations > 0 && !cand->mbmi.wm_params[0].invalid &&
                        cand->mbmi.pb_mv_precision >= MV_PRECISION_ONE_PEL) {
                        SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                        struct buf_2d               src_struct;
                        int                         ref_mv_idx = get_ref_mv_idx(&cand->mbmi, 0);
                        int_mv                      mvref      = av2_get_ref_mv_from_stack(
                            0, cand->mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, &cand->mbmi);
                        if (svt2_setup_subpel_ms_params(pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct) &&
                            av2_is_subpelmv_in_range(&ms_params.mv_limits,
                                                     cand->mbmi.mv[0].as_mv)) { // Refine MV in a small range.
                            refine_warped_mv_fp* const refine_warped_mv = xd->bd == AVM_BITS_8
                                ? av2_refine_warped_mv_lbd
                                : av2_refine_warped_mv;

                            refine_warped_mv(xd,
                                             cm,
                                             &ms_params,
                                             bsize,
                                             pts0,
                                             pts_inref0,
                                             total_samples0,
                                             0,
                                             ctx->wm_ctrls.warp_search_method,
                                             ctx->wm_ctrls.refinement_iterations,
                                             ctx->wm_ctrls.refine_early_term);
                        }
                    }

                    if (!cand->mbmi.wm_params[0].invalid) {
                        assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                    }
                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    av2_inject_flex_mv_warp_new_candidates(pcs, ctx, cand, &cand_total_cnt);
                }
            }

            if ((ctx->wm_ctrls.delta_refinement_stage != WARP_STAGE_OFF ||
                 ctx->wm_ctrls.delta_base_refinement_stage != WARP_STAGE_OFF) &&
                !(ctx->wm_ctrls.prune_warp_delta_by_ref_idx && rf[0] > 2)) {
                ModeDecisionCandidate* cand0 = &cand_array[cand_total_cnt];

                memcpy(&cand0->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                SET_MI(xd->mi[0], &cand0->mbmi);

                cand0->mbmi.mode            = WARP_NEWMV;
                cand0->mbmi.motion_mode     = WARP_DELTA;
                cand0->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                cand0->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                cand0->mbmi.ref_frame[0]    = rf[0];
                cand0->mbmi.ref_frame[1]    = NONE_FRAME;
                cand0->mbmi.ref_mv_idx[0]   = 0; //av2_choose_best_mvref(ctx, &cand->mbmi, 0);

                int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand0->mbmi);
                if ((allowed_motion_modes & (1 << WARP_DELTA))) {
                    int                  max_warp_ref_idx = xd->valid_num_warp_candidates[ref_frame_type];
                    static const uint8_t max_pyr_prec1[5] = {0, UINT8_MAX, UINT8_MAX, 3, 2};
                    const int            prune_level      = ctx->wm_ctrls.prune_warp_delta_modes;
                    const int            pyramid_level    = pcs->ppcs->temporal_layer_index + 1;

                    //int warp_ref_idx = min(1, max_warp_ref_idx-1); //TODO: try 0 and 1
                    //int warp_precision_idx =0; //TODO:try 0 and 1
                    for (int warp_ref_idx = 0; warp_ref_idx < max_warp_ref_idx; warp_ref_idx++) {
                        for (int warp_precision_idx = 0; warp_precision_idx < NUM_WARP_PRECISION_MODES;
                             warp_precision_idx++) {
                            if (prune_level && warp_precision_idx &&
                                (warp_ref_idx >= 2 || pyramid_level >= max_pyr_prec1[prune_level])) {
                                continue;
                            }
                            ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                            memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                            cand->mbmi.comp_group_idx       = 0;
                            cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                            SET_MI(xd->mi[0], &cand->mbmi);

                            cand->mbmi.mode            = WARP_NEWMV;
                            cand->mbmi.motion_mode     = WARP_DELTA;
                            cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                            cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                            cand->mbmi.ref_frame[0]    = rf[0];
                            cand->mbmi.ref_frame[1]    = NONE_FRAME;

                            cand->mbmi.motion_mode             = WARP_DELTA;
                            cand->mbmi.warp_ref_idx            = warp_ref_idx;
                            cand->mbmi.max_num_warp_candidates = MAX_WARP_REF_CANDIDATES;
                            cand->mbmi.warpmv_with_mvd_flag    = 0;
                            cand->mbmi.warp_inter_intra        = 0;
                            // six_param_warp_model_flag is bitstream-inferred (both encoder and decoder
                            // derive it independently via get_default_six_param_flag()), never a free
                            // encoder choice: it must never be gated by an encoder-only speed feature
                            // like wm_ctrls.six_param_warp_delta. If the search isn't configured to
                            // explore six-param deltas, skip the candidate outright instead of
                            // mis-flagging it (see project_svt_av2_warp_delta_conformance_bug memory).
                            if (get_default_six_param_flag(cm, &cand->mbmi) && !ctx->wm_ctrls.six_param_warp_delta) {
                                continue;
                            }
                            cand->mbmi.six_param_warp_model_flag = get_default_six_param_flag(cm, &cand->mbmi);
                            cand->mbmi.warp_precision_idx        = warp_precision_idx;
                            if (cand->mbmi.warp_precision_idx && !allow_warp_parameter_signaling(cm, &cand->mbmi)) {
                                continue;
                            }

                            cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                            cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                            set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                            set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                            cand->mbmi.ref_mv_idx[0] = svt2_choose_best_warp_mvref(pcs, ctx, &cand->mbmi);

                            // Ensure the current MV can be signaled with the MV precision
                            make_mv_precision_compliant(xd, &cand->mbmi, 0);

                            int    ref_mv_idx = get_ref_mv_idx(&cand->mbmi, 0);
                            int_mv mvref      = av2_get_ref_mv_from_stack(
                                0, cand->mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, &cand->mbmi);
                            const MdStage delta_stage = allow_warp_parameter_signaling(cm, &cand->mbmi)
                                ? ctx->wm_ctrls.delta_refinement_stage
                                : ctx->wm_ctrls.delta_base_refinement_stage;
                            if (delta_stage == WARP_STAGE_OFF) {
                                continue;
                            }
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
                                    if (ctx->wm_ctrls.delta_base_refinement_stage != MD_STAGE_0) {
                                        set_warp_base_model(cm, xd, &cand->mbmi);
                                        valid = 1;
                                    } else {
                                        refine_mv_for_base_param_warp_model_fp* const
                                            refine_mv_for_base_param_warp_model = xd->bd == AVM_BITS_8
                                            ? av2_refine_mv_for_base_param_warp_model_lbd
                                            : av2_refine_mv_for_base_param_warp_model;
                                        valid = refine_mv_for_base_param_warp_model(cm,
                                                                                    xd,
                                                                                    &cand->mbmi,
                                                                                    //const MB_MODE_INFO_EXT *mbmi_ext,
                                                                                    &ms_params,
                                                                                    ctx->wm_ctrls.warp_search_method,
                                                                                    ctx->wm_ctrls.refinement_iterations,
                                                                                    ctx->wm_ctrls.refine_early_term);
                                    }
                                }
                            } else if (is_warp_delta_deferred(ctx, cm, &cand->mbmi)) {
                                // avm: no delta search here; inject the start model, searched if it wins
                                set_warp_delta_start_model(cm, xd, &cand->mbmi, xd->warp_param_stack[ref_frame_type]);
                                valid = 1;
                            } else {
                                // six_param_warp_model_flag already set correctly (and unconditionally)
                                // above, right after warp_ref_idx was assigned.

                                SUBPEL_MOTION_SEARCH_PARAMS ms_params = {0};
                                //av2_make_default_subpel_ms_params(&ms_params, cpi, x, bsize,
                                //                           mvref.as_mv,
                                //                           cand->mbmi.pb_mv_precision, 0, NULL);
                                struct buf_2d src_struct;
                                if (svt2_setup_subpel_ms_params(
                                        pcs, ctx, cand, &mvref.as_mv, bsize, &ms_params, &src_struct)) {
                                    const WarpDeltaSearchCtrls warp_delta_ctrls = {
                                        .fast_decoupled_search = ctx->wm_ctrls.fast_warp_delta_decoupled_search,
                                        .early_term_warp_delta_refine_th_perc =
                                            ctx->wm_ctrls.early_term_warp_delta_refine_th_perc};
                                    pick_warp_delta_fp* const pick_warp_delta = xd->bd == AVM_BITS_8
                                        ? av2_pick_warp_delta_lbd
                                        : av2_pick_warp_delta;

                                    valid = pick_warp_delta(cm,
                                                            xd,
                                                            &cand->mbmi,
                                                            &ms_params,
                                                            &ctx->md_rate_est_ctx->mode_costs, /*&prev_best_models,*/
                                                            xd->warp_param_stack[ref_frame_type],
                                                            &warp_delta_ctrls);
                                }
                            }

                            if (!valid) {
                                continue;
                            }

                            // If MV diff is not valid, don't inject the candidate because it will not be conformant
                            if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                                continue;
                            }
                            assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                            RESTORE_MI(xd->mi[0], mi0org);
                            INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                            av2_inject_flex_mv_warp_new_candidates(pcs, ctx, cand, &cand_total_cnt);
                        }
                    }
                }
            }

            if (ctx->wm_ctrls.extend_refinement_stage != WARP_STAGE_OFF) {
                ModeDecisionCandidate* cand0 = &cand_array[cand_total_cnt];

                memcpy(&cand0->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                SET_MI(xd->mi[0], &cand0->mbmi);

                cand0->mbmi.mode            = WARP_NEWMV;
                cand0->mbmi.motion_mode     = WARP_EXTEND;
                cand0->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                cand0->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                cand0->mbmi.ref_frame[0]    = rf[0];
                cand0->mbmi.ref_frame[1]    = NONE_FRAME;
                cand0->mbmi.ref_mv_idx[0]   = 0; //av2_choose_best_mvref(ctx, &cand->mbmi, 0);

                int allowed_motion_modes = motion_mode_allowed(cm, xd, NULL, &cand0->mbmi);
                if ((allowed_motion_modes & (1 << WARP_EXTEND))) {
                    ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    MB_MODE_INFO* mbmi              = &cand->mbmi;
                    SET_MI(xd->mi[0], &cand->mbmi);

                    cand->mbmi.mode            = WARP_NEWMV;
                    cand->mbmi.motion_mode     = WARP_EXTEND;
                    cand->mbmi.mv[0].as_mv.col = to_inj_mv.x;
                    cand->mbmi.mv[0].as_mv.row = to_inj_mv.y;
                    cand->mbmi.ref_frame[0]    = rf[0];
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

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);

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

                    int          ref_mv_idx = get_ref_mv_idx(&cand->mbmi, 0);
                    const int_mv ref_mv     = av2_get_ref_mv_from_stack(
                        0, cand->mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd, &cand->mbmi);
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
                    // Zero the padding too: it is copied into mbmi, which svt_aom_refine_warp_candidate() memcmp()s
                    memset(&wm_params0, 0, sizeof(wm_params0));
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
                    if (ctx->wm_ctrls.extend_refinement_stage == MD_STAGE_0) {
                        refine_mv_for_warp_extend_fp* const refine_mv_for_warp_extend = xd->bd == AVM_BITS_8
                            ? av2_refine_mv_for_warp_extend_lbd
                            : av2_refine_mv_for_warp_extend;
                        refine_mv_for_warp_extend(cm,
                                                  xd,
                                                  &ms_params,
                                                  neighbor_is_above,
                                                  bsize,
                                                  &neighbor_params,
                                                  ctx->wm_ctrls.warp_search_method,
                                                  ctx->wm_ctrls.refinement_iterations,
                                                  ctx->wm_ctrls.refine_early_term);

                        if (mv0.as_int == mbmi->mv[0].as_int) {
                            mbmi->mv[0]        = mv0;
                            mbmi->wm_params[0] = wm_params0;
                        }
                    }

                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    assign_warpmv(cm, xd->submi, bsize, &cand->mbmi.wm_params[0], mi_row, mi_col, 0);
                    RESTORE_MI(xd->mi[0], mi0org);
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    av2_inject_flex_mv_warp_new_candidates(pcs, ctx, cand, &cand_total_cnt);
                }
            }
        }
    }

    *candidate_total_cnt = cand_total_cnt;
    RESTORE_MI(xd->mi[0], mi0org);
}

void svt_refinemv_rebuild_subblock_mvs(PictureControlSet* pcs, ModeDecisionContext* ctx, BlkStruct* blk_ptr) {
    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd = &ctx->av2x->e_mbd;
    MB_MODE_INFO*      mi0org;
    SAVE_MI(mi0org, xd->mi[0]);

    // Predict luma only through the MD prediction path, using the first candidate buffer as scratch
    ModeDecisionCandidateBuffer* const cand_bf    = ctx->cand_bf_ptr_array[0];
    ModeDecisionCandidate* const       saved_cand = cand_bf->cand;
    ModeDecisionCandidate              cand;
    memset(&cand, 0, sizeof(cand));
    cand.mbmi     = blk_ptr->mbmi;
    cand_bf->cand = &cand;
    SET_MI(xd->mi[0], &cand.mbmi);

    // xd still describes the last block MD tried; give it this block's geometry (the TIP path walks the block
    // through xd->width/height)
    const BLOCK_SIZE bsize  = cand.mbmi.sb_type[PLANE_TYPE_Y];
    const int        mi_row = ctx->blk_org_y >> MI_SIZE_LOG2;
    const int        mi_col = ctx->blk_org_x >> MI_SIZE_LOG2;
    const int        bw     = mi_size_wide[bsize];
    const int        bh     = mi_size_high[bsize];
    xd->mi_row              = mi_row;
    xd->mi_col              = mi_col;
    xd->width               = bw;
    xd->height              = bh;
    xd->mb_to_top_edge      = -GET_MV_SUBPEL(mi_row * MI_SIZE);
    xd->mb_to_bottom_edge   = GET_MV_SUBPEL((cm->mi_params.mi_rows - bh - mi_row) * MI_SIZE);
    xd->mb_to_left_edge     = -GET_MV_SUBPEL(mi_col * MI_SIZE);
    xd->mb_to_right_edge    = GET_MV_SUBPEL((cm->mi_params.mi_cols - bw - mi_col) * MI_SIZE);
    xd->is_chroma_ref       = cand.mbmi.chroma_ref_info.is_chroma_ref;
    set_plane_n4(xd, bw, bh, av2_num_planes(cm), &cand.mbmi.chroma_ref_info);

    const bool saved_do_chroma = ctx->mds_do_chroma;
    const bool saved_do_ifs    = ctx->mds_do_ifs;
    const bool saved_skip_opfl = ctx->mds_skip_opfl;
    ctx->mds_do_chroma         = 0;
    ctx->mds_do_ifs            = 0;
    ctx->mds_skip_opfl         = 0;
    ctx->tmvp_rebuild          = true;
    svt_aom_inter_pu_prediction_av2(ctx->hbd_md, ctx, pcs, cand_bf);
    ctx->tmvp_rebuild  = false;
    ctx->mds_do_chroma = saved_do_chroma;
    ctx->mds_do_ifs    = saved_do_ifs;
    ctx->mds_skip_opfl = saved_skip_opfl;
    cand_bf->cand      = saved_cand;
    RESTORE_MI(xd->mi[0], mi0org);
}

#if EN_3X3_INJECTION
static void av2_inject_unipred3x3_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                             uint32_t* candidate_total_cnt) {
    uint32_t               cand_total_cnt          = (*candidate_total_cnt);
    AV2_COMMON* const      cm                      = pcs->ppcs->av2_cm;
    const uint8_t          allow_high_precision_mv = cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL;
    MeCandidate*           me_results              = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    MACROBLOCK* const      x                       = ctx->av2x;
    MACROBLOCKD* const     xd                      = &x->e_mbd;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[1] != NONE_FRAME) {
            continue;
        }
        if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0])) {
            continue;
        }
        if (!svt_aom_is_valid_unipred_ref(ctx, UNI_3x3_GROUP, rf[0])) {
            continue;
        }
        for (int unipred_index = 0; unipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++unipred_index) {
            if (ctx->unipred3x3_injection >= 2) {
                if (allow_refinement_flag[unipred_index] == 0) {
                    continue;
                }
            }
            int_mv to_inj_mv;
            to_inj_mv.as_mv.col = ctx->sb_me_mv[rf[0]].x;
            to_inj_mv.as_mv.row = ctx->sb_me_mv[rf[0]].y;
            to_inj_mv.as_mv.col += (bipred_3x3_x_pos[unipred_index] << !allow_high_precision_mv);
            to_inj_mv.as_mv.row += (bipred_3x3_y_pos[unipred_index] << !allow_high_precision_mv);
            if (!mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, ref_frame_type)) {
                ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                // Set AV2 mbmi on the primary candidate inline.
                memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                cand->mbmi.comp_group_idx       = 0;
                cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                cand->mbmi.mode                 = NEWMV;
                cand->mbmi.mv[0].as_int         = to_inj_mv.as_int;
                cand->mbmi.ref_frame[0]         = rf[0];
                cand->mbmi.ref_frame[1]         = NONE_FRAME;

                cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);

                // Ensure the current MV can be signaled with the MV precision
                make_mv_precision_compliant(xd, &cand->mbmi, 0);

                // If MV diff is not valid, don't inject the candidate because it will not be conformant
                if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                    continue;
                }
                INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                av2_inject_bawp_candidates(pcs, ctx, cand, &cand_total_cnt);
                av2_inject_interintra_candidates(pcs, ctx, cand, &cand_total_cnt);

                ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                ++ctx->injected_mv_count;
            }
        }
    }

    (*candidate_total_cnt) = cand_total_cnt;
}

static void av2_inject_bipred3x3_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                            uint32_t* candidate_total_cnt) {
    uint32_t               cand_total_cnt          = (*candidate_total_cnt);
    AV2_COMMON* const      cm                      = pcs->ppcs->av2_cm;
    const uint8_t          allow_high_precision_mv = cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL;
    const MeCandidate*     me_results              = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    MACROBLOCK* const      x                       = ctx->av2x;
    MACROBLOCKD* const     xd                      = &x->e_mbd;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[1] == NONE_FRAME) {
            continue;
        }
        if (!svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[0]) ||
            !svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, rf[1])) {
            continue;
        }
        if (!is_valid_bipred_ref(ctx, BI_3x3_GROUP, rf[0], rf[1])) {
            continue;
        }
        if (!is_valid_comp_ref_priority(ctx, NEW_NEWMV, rf[0], rf[1])) {
            continue;
        }

        int best_ref = -1;
        // 64-bit: (cost0 - cost1) * 100 can overflow int
        int64_t diff = ((int64_t)ctx->post_subpel_me_mv_cost[rf[0]] - (int64_t)ctx->post_subpel_me_mv_cost[rf[1]]) *
            100;

        if (ctx->bipred3x3_ctrls.use_l0_l1_dev != (uint8_t)~0) {
            if (llabs(diff) > ((int64_t)ctx->bipred3x3_ctrls.use_l0_l1_dev * (int)ctx->post_subpel_me_mv_cost[rf[0]])) {
                return;
            }
        }

        if (ctx->bipred3x3_ctrls.use_best_ref) {
            // If diff > 0, rf[0] has higher cost, so best_ref is 1
            best_ref = (diff > 0);
        }

        if (best_ref == -1 || best_ref == 0) {
            // (Best_L0, 8 Best_L1 neighbors)
            for (uint32_t bipred_index = 0; bipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++bipred_index) {
                if (!ctx->bipred3x3_ctrls.search_diag) {
                    if (allow_refinement_flag[bipred_index] == 0) {
                        continue;
                    }
                }
                int_mv to_inj_mv0;
                to_inj_mv0.as_mv.col = ctx->sb_me_mv[rf[0]].x;
                to_inj_mv0.as_mv.row = ctx->sb_me_mv[rf[0]].y;
                int_mv to_inj_mv1;
                to_inj_mv1.as_mv.col = ctx->sb_me_mv[rf[1]].x;
                to_inj_mv1.as_mv.row = ctx->sb_me_mv[rf[1]].y;
                to_inj_mv1.as_mv.col += (bipred_3x3_x_pos[bipred_index] * (1 << !allow_high_precision_mv));
                to_inj_mv1.as_mv.row += (bipred_3x3_y_pos[bipred_index] * (1 << !allow_high_precision_mv));
                if (!mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_frame_type)) {
                    ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    // Set AV2 mbmi on the primary candidate inline.
                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEW_NEWMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv0.as_int;
                    cand->mbmi.mv[1].as_int         = to_inj_mv1.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);
                    cand->mbmi.ref_mv_idx[1] = 0;

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);
                    make_mv_precision_compliant(xd, &cand->mbmi, 1);

                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;

                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                    if (ctx->inter_comp_ctrls.do_3x3_bi) {
                        ctx->cmp_store.pred0_cnt = 0;
                        ctx->cmp_store.pred1_cnt = 0;
                        inj_comp_modes(pcs, ctx, &cand_total_cnt);
                    }

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
        if (best_ref == -1 || best_ref == 1) {
            // (8 Best_L0 neighbors, Best_L1)
            for (uint32_t bipred_index = 0; bipred_index < BIPRED_3x3_REFINMENT_POSITIONS; ++bipred_index) {
                if (!ctx->bipred3x3_ctrls.search_diag) {
                    if (allow_refinement_flag[bipred_index] == 0) {
                        continue;
                    }
                }
                int_mv to_inj_mv0;
                to_inj_mv0.as_mv.col = ctx->sb_me_mv[rf[0]].x;
                to_inj_mv0.as_mv.row = ctx->sb_me_mv[rf[0]].y;
                to_inj_mv0.as_mv.col += (bipred_3x3_x_pos[bipred_index] * (1 << !allow_high_precision_mv));
                to_inj_mv0.as_mv.row += (bipred_3x3_y_pos[bipred_index] * (1 << !allow_high_precision_mv));
                int_mv to_inj_mv1;
                to_inj_mv1.as_mv.col = ctx->sb_me_mv[rf[1]].x;
                to_inj_mv1.as_mv.row = ctx->sb_me_mv[rf[1]].y;
                if (!mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_frame_type)) {
                    ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    // Set AV2 mbmi on the primary candidate inline.
                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEW_NEWMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv0.as_int;
                    cand->mbmi.mv[1].as_int         = to_inj_mv1.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);
                    cand->mbmi.ref_mv_idx[1] = 0;

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);
                    make_mv_precision_compliant(xd, &cand->mbmi, 1);

                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;

                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                    if (ctx->inter_comp_ctrls.do_3x3_bi) {
                        ctx->cmp_store.pred0_cnt = 0;
                        ctx->cmp_store.pred1_cnt = 0;
                        inj_comp_modes(pcs, ctx, &cand_total_cnt);
                    }

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
    }

    (*candidate_total_cnt) = cand_total_cnt;
}
#endif

static void av2_inject_pme_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* candidate_total_cnt,
                                      const bool allow_bipred) {
    const AV2_COMMON* const cm             = pcs->ppcs->av2_cm;
    ModeDecisionCandidate*  cand_array     = ctx->fast_cand_array;
    uint32_t                cand_total_cnt = (*candidate_total_cnt);
    MACROBLOCK* const       x              = ctx->av2x;
    MACROBLOCKD* const      xd             = &x->e_mbd;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = ctx->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);

        // single ref/list
        if (rf[1] == NONE_FRAME) {
            if (ctx->valid_pme_mv[rf[0]]) {
                int_mv to_inj_mv;
                to_inj_mv.as_mv.col = ctx->best_pme_mv[rf[0]].x;
                to_inj_mv.as_mv.row = ctx->best_pme_mv[rf[0]].y;
                if (!mv_is_already_injected(ctx, to_inj_mv, to_inj_mv, ref_frame_type)) {
                    ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEWMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = NONE_FRAME;

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);

                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                    av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_total_cnt);
                    av2_inject_bawp_candidates(pcs, ctx, cand, &cand_total_cnt);
                    av2_inject_interintra_candidates(pcs, ctx, cand, &cand_total_cnt);

                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        } else if (allow_bipred) {
            if (!is_valid_comp_ref_priority(ctx, NEW_NEWMV, rf[0], rf[1])) {
                continue;
            }
            if (ctx->valid_pme_mv[rf[0]] && ctx->valid_pme_mv[rf[1]]) {
                int_mv to_inj_mv0;
                to_inj_mv0.as_mv.col = ctx->best_pme_mv[rf[0]].x;
                to_inj_mv0.as_mv.row = ctx->best_pme_mv[rf[0]].y;
                int_mv to_inj_mv1;
                to_inj_mv1.as_mv.col = ctx->best_pme_mv[rf[1]].x;
                to_inj_mv1.as_mv.row = ctx->best_pme_mv[rf[1]].y;

                if (!mv_is_already_injected(ctx, to_inj_mv0, to_inj_mv1, ref_frame_type)) {
                    ModeDecisionCandidate* cand = &cand_array[cand_total_cnt];
                    determine_compound_mode(ctx, cand, MD_COMP_AVG, NULL);

                    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
                    cand->mbmi.comp_group_idx       = 0;
                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.mode                 = NEW_NEWMV;
                    cand->mbmi.mv[0].as_int         = to_inj_mv0.as_int;
                    cand->mbmi.mv[1].as_int         = to_inj_mv1.as_int;
                    cand->mbmi.ref_frame[0]         = rf[0];
                    cand->mbmi.ref_frame[1]         = rf[1];

                    cand->mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    cand->mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                    set_precision_set(NULL, NULL, &cand->mbmi, NOT_USED_VALUE, NULL);
                    set_most_probable_mv_precision(NULL, &cand->mbmi, NOT_USED_VALUE);
                    cand->mbmi.ref_mv_idx[0] = av2_choose_best_mvref(cm, ctx, &cand->mbmi);
                    cand->mbmi.ref_mv_idx[1] = 0;

                    // Ensure the current MV can be signaled with the MV precision
                    make_mv_precision_compliant(xd, &cand->mbmi, 0);
                    make_mv_precision_compliant(xd, &cand->mbmi, 1);

                    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
                    cand->mbmi.comp_group_idx       = 0;

                    // If MV diff is not valid, don't inject the candidate because it will not be conformant
                    if (!svt2_is_valid_new_mv(pcs, ctx, cand)) {
                        continue;
                    }
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

                    if (ctx->inter_comp_ctrls.do_pme) {
                        ctx->cmp_store.pred0_cnt = 0;
                        ctx->cmp_store.pred1_cnt = 0;
                        inj_comp_modes(pcs, ctx, &cand_total_cnt);
                    }

                    av2_inject_flex_mv_candidates(pcs, ctx, cand, &cand_total_cnt);
                    ctx->injected_mvs[ctx->injected_mv_count][0].as_int = to_inj_mv0.as_int;
                    ctx->injected_mvs[ctx->injected_mv_count][1].as_int = to_inj_mv1.as_int;
                    ctx->injected_ref_types[ctx->injected_mv_count]     = ref_frame_type;
                    ++ctx->injected_mv_count;
                }
            }
        }
    }
    (*candidate_total_cnt) = cand_total_cnt;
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
                                     const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize,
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
        &subpel_ms_params, av2cm, av2x, bsize, dv_ref_mv, MV_PRECISION_QTR_PEL, 1 /*is_ibc_cost*/, NULL);
    av2_set_subpel_mv_search_range(&subpel_ms_params.mv_limits, &zone, dv_ref_mv, MV_PRECISION_QTR_PEL);

    MV start_mv = {(MV_COMP_DATA_TYPE)GET_MV_SUBPEL(fullpel_mv->y), (MV_COMP_DATA_TYPE)GET_MV_SUBPEL(fullpel_mv->x)};
    lower_mv_precision(&start_mv, MV_PRECISION_QTR_PEL);

    MV           best_mv          = start_mv;
    int          refine_dist      = 0;
    unsigned int refine_sse       = 0;
    FullMvLimits refine_fp_limits = zone;

    refine_low_precision_intraBC_dv_fp* const refine_low_precision_intraBC_dv = xd->bd == AVM_BITS_8
        ? av2_refine_low_precision_intraBC_dv_lbd
        : av2_refine_low_precision_intraBC_dv;

    int subpel_err = refine_low_precision_intraBC_dv(
        xd, av2cm, &subpel_ms_params, start_mv, &best_mv, &refine_dist, &refine_sse, &refine_fp_limits, bsize);
    if (subpel_err == INT_MAX) {
        return 0;
    }

    const int drl_cost = av2_pick_ref_bv_subpel(
        av2cm, &ctx->md_rate_est_ctx->mv_costs, bsize, best_mv, max_drl_bits, &ms_params);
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
                                const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize, int ref_bv_cnt,
                                int max_drl_bits, int prec_active, const MV* dv_ref_mv, const Mv* fullpel_mv,
                                Mv* dv_cand, uint8_t* drl_cand, int_mv* refbv_cand, uint8_t* prec_cand,
                                uint8_t* num_dv_cand) {
    if (!prec_active || *num_dv_cand >= 16) {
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
                                   bsize,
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
                               const IntraBcContext* ibc_ctx, int mi_row, int mi_col, BLOCK_SIZE bsize, int ref_bv_cnt,
                               int max_drl_bits, int prec_active, const MV* dv_ref_mv, const Mv* fullpel_bv,
                               Mv* dv_cand, uint8_t* drl_cand, int_mv* refbv_cand, uint8_t* prec_cand,
                               uint8_t* num_dv_cand) {
    if (*num_dv_cand >= 16) {
        return;
    }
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
                        bsize,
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
IntraBC search: find block vectors (BVs) that copy this block from an already-coded part of the current
frame, and hand them to MD as candidates. A BV is signalled as (DRL predictor index + MVD), so per BV we
also pick its predictor and, when enabled, a sub-pel refinement. SVT's hash / full-pixel kernels do the
searching; AVM's functions build the predictor stack and enforce decoder-exact legality.
Follow the numbered comments below:
  1. set up the search context (geometry, cost model, MV limits) + the AV2 handles;
  2. build the DRL predictor stack (av2_find_mv_refs) and pick dv_ref as the decoder will;
  3. wire the reference buffers: current frame (source) for the search, 16-bit recon mirror for sub-pel;
  4. loop the AV2 search zones (GLOBAL / LOCAL) x directions (above / left), each setting its BV window;
  5. per zone: build the shared full-pixel search params `ms`;
  6. search - hash for an exact copy, else diamond full-pixel; validate with av2_is_dv_valid, then emit
     each valid BV (with its DRL predictor + optional sub-pel) via ibc_emit_candidate.
*/
static void intra_bc_search(PictureControlSet* pcs, ModeDecisionContext* ctx, BlkStruct* blk_ptr, Mv* dv_cand,
                            uint8_t* num_dv_cand, uint8_t* drl_cand, int_mv* refbv_cand, uint8_t* prec_cand,
                            uint8_t* mode_cand, uint8_t* rank_cand) {
    // (1) Setup: block geometry + frame handles.
    BLOCK_SIZE bsize = ctx->blk_geom->bsize;
    assert(bsize < BLOCK_SIZES_ALL);
    FrameHeader*           frm_hdr    = &pcs->ppcs->frm_hdr;
    const Av1Common* const cm         = pcs->ppcs->av1_cm;
    const int              num_planes = 3;
    MacroBlockD*           xd         = blk_ptr->av1xd;
    const SV1_TileInfo*    tile       = &xd->tile;
    const int              mi_row     = -xd->mb_to_top_edge / (8 * MI_SIZE);
    const int              mi_col     = -xd->mb_to_left_edge / (8 * MI_SIZE);
    const int              w          = block_size_wide[bsize];
    const int              h          = block_size_high[bsize];
    const int              sb_row     = mi_row >> pcs->ppcs->av2_cm->mib_size_log2;
    const int              sb_col     = mi_col >> pcs->ppcs->av2_cm->mib_size_log2;
    const int              mi_width   = mi_size_wide[bsize];
    const int              mi_height  = mi_size_high[bsize];

    // (1) Setup: search context - state, cost model, full-frame MV limits.
    IntraBcContext  ibc_ctx_st;
    IntraBcContext* ibc_ctx     = &ibc_ctx_st;
    uint32_t        full_lambda = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    ibc_ctx->approx_inter_rate  = ctx->approx_inter_rate;
    ibc_ctx->xd                 = blk_ptr->av1xd;
    ibc_ctx->nmv_vec_cost       = NULL;
    ibc_ctx->mv_cost_stack      = NULL;
    ibc_ctx->sadperbit16        = svt_aom_get_sad_per_bit(frm_hdr->quantization_params.base_q_idx, 0);
    ibc_ctx->errorperbit        = (int)(full_lambda >> RD_EPB_SHIFT);
    ibc_ctx->errorperbit += (ibc_ctx->errorperbit == 0);
    ibc_ctx->mv_limits.row_min = -(((mi_row + mi_height) * MI_SIZE) + AOM_INTERP_EXTEND);
    ibc_ctx->mv_limits.col_min = -(((mi_col + mi_width) * MI_SIZE) + AOM_INTERP_EXTEND);
    ibc_ctx->mv_limits.row_max = (cm->mi_rows - mi_row) * MI_SIZE + AOM_INTERP_EXTEND;
    ibc_ctx->mv_limits.col_max = (cm->mi_cols - mi_col) * MI_SIZE + AOM_INTERP_EXTEND;

    // (1) Setup: AV2 handles.
    MACROBLOCK* const  av2x    = ctx->av2x;
    MACROBLOCKD* const av2xd   = &av2x->e_mbd;
    MB_MODE_INFO*      av2mbmi = av2xd->mi[0];
    const AV2_COMMON*  av2cm   = pcs->ppcs->av2_cm;
    MB_MODE_INFO_EXT   mbmi_ext;

    // (2) Build the DRL predictor stack (av2_find_mv_refs), then pick dv_ref as the decoder will.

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

    av2xd->ref_mv_count[INTRA_FRAME] = mbmi_ext.ref_mv_count[INTRA_FRAME];
    av2_copy_usable_ref_mv_stack_and_weight(av2xd, &mbmi_ext, INTRA_FRAME);

    // CHKN: the round to one-pel is needed to produce full pel mv, passing the assert below
    int_mv dv;
    dv.as_int = av2_find_best_ref_mv_from_stack(&mbmi_ext, av2mbmi, INTRA_FRAME, MV_PRECISION_ONE_PEL).as_int;
    if (dv.as_int == INVALID_MV) {
        dv.as_int = 0;
    }
    Mv dv_ref = {{(int16_t)dv.as_mv.col, (int16_t)dv.as_mv.row}};
    if (dv_ref.as_int == 0) {
        svt_aom_find_ref_dv(&dv_ref, tile, pcs->ppcs->av2_cm->mib_size, mi_row, mi_col);
    }

    assert((dv_ref.x & 7) == 0);
    assert((dv_ref.y & 7) == 0);

    const int ibc_ref_bv_cnt   = mbmi_ext.ref_mv_count[INTRA_FRAME];
    const int ibc_max_drl_bits = av2cm->features.max_bvp_drl_bits;
    const MV  dv_ref_mv        = {(MV_COMP_DATA_TYPE)dv_ref.y, (MV_COMP_DATA_TYPE)dv_ref.x};

    const int ibc_prec_active = is_intraBC_bv_precision_active(av2cm, 0 /*intrabc_mode*/);

    // (3) Wire the reference buffers: current frame (source) for the hash/full-pel search.
    Yv12BufferConfig cur_buf;
    svt_aom_link_eb_to_aom_buffer_desc_8bit(pcs->ppcs->enhanced_pic, &cur_buf);
    struct Buf2D yv12_mb[MAX_PLANES];
    svt_av2_setup_pred_block(bsize, yv12_mb, &cur_buf, mi_row, mi_col);
    for (int i = 0; i < num_planes; ++i) {
        ibc_ctx->xdplane[i].pre[0] = yv12_mb[i];
    }

    ibc_ctx->plane[0].src = ibc_ctx->xdplane[0].pre[0];

    // (3) ...and the recon as the reference for the full-pel search and the sub-pel refine, at the block origin (the
    // source when it is not available). 8-bit encodes search at 8 bits: the 8-bit recon and the 8-bit view of the
    // source block (set at the start of the block); 10-bit encodes on the 16-bit recon and source.
    const bool                      lbd     = av2xd->bd == AVM_BITS_8;
    struct macroblockd_plane* const av2pd   = &av2x->e_mbd.plane[0];
    bool                            has_ref = false;
    if (lbd) {
        PictureBufferDesc* recon8 = NULL;
        svt_aom_get_recon_pic(pcs, &recon8, false);
        const PictureBufferDesc* const ref8 = recon8 ? recon8 : pcs->ppcs->enhanced_pic;
        av2pd->pre[0].buf8_0                = ref8->y_buffer;
        av2pd->pre[0].buf8                  = ref8->y_buffer + (size_t)ctx->blk_org_y * ref8->y_stride + ctx->blk_org_x;
        av2pd->pre[0].stride8               = ref8->y_stride;
        av2pd->pre[0].width                 = (int)ref8->width;
        av2pd->pre[0].height                = (int)ref8->height;
        av2pd->pre[0].crop_width            = (int)ref8->width;
        av2pd->pre[0].crop_height           = (int)ref8->height;
        has_ref                             = recon8 != NULL;
    } else {
        PictureBufferDesc* recon16 = NULL;
        svt_aom_get_recon_pic(pcs, &recon16, true);
        uint16_t* const    mir_y    = recon16 && recon16->y_buffer ? (uint16_t*)recon16->y_buffer : NULL;
        PictureBufferDesc* ibc_in16 = pcs->input_frame16bit;
        if (ibc_in16) {
            const uint32_t ibc_org         = (ctx->blk_org_y) * ibc_in16->y_stride + (ctx->blk_org_x);
            uint16_t*      ref_y           = mir_y ? mir_y : (uint16_t*)ibc_in16->y_buffer;
            const int      ref_ys          = mir_y ? (int)recon16->y_stride : (int)ibc_in16->y_stride;
            const int      ref_w           = mir_y ? (int)recon16->width : (int)ibc_in16->width;
            const int      ref_h           = mir_y ? (int)recon16->height : (int)ibc_in16->height;
            av2pd->pre[0].buf0             = ref_y;
            av2pd->pre[0].buf              = ref_y + (size_t)ctx->blk_org_y * ref_ys + ctx->blk_org_x;
            av2pd->pre[0].stride           = ref_ys;
            av2pd->pre[0].width            = ref_w;
            av2pd->pre[0].height           = ref_h;
            av2pd->pre[0].crop_width       = ref_w;
            av2pd->pre[0].crop_height      = ref_h;
            av2x->plane[0].src.buf0        = (uint16_t*)ibc_in16->y_buffer;
            av2x->plane[0].src.buf         = ((uint16_t*)ibc_in16->y_buffer) + ibc_org;
            av2x->plane[0].src.stride      = (int)ibc_in16->y_stride;
            av2x->plane[0].src.width       = (int)ibc_in16->width;
            av2x->plane[0].src.height      = (int)ibc_in16->height;
            av2x->plane[0].src.crop_width  = (int)ibc_in16->width;
            av2x->plane[0].src.crop_height = (int)ibc_in16->height;
        }
        has_ref = mir_y != NULL && ibc_in16 != NULL;
    }

    // Diamond/mesh step table for the full-pixel search
    const search_site_config* ibc_search_sites = svt_get_avm_search_sites(
        ctx->av2_search_sites,
        &ctx->av2_search_sites_stride,
        lbd ? av2x->plane[0].src.stride8 : av2x->plane[0].src.stride);

    // (4) Loop the AVM search zones (GLOBAL / LOCAL) across directions (above / left); each pass sets its BV window.
    enum IntrabcMotionDirection max_dir = IBC_MOTION_DIRECTIONS;
    // Searched BVs (one per hash/NSTEP result) with their search cost, for search_cands_level
    int     grp_cost[8];
    int8_t  cand_grp[16];
    uint8_t ngrp = 0;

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
                    ibc_ctx->mv_limits.row_max = (sb_row * pcs->ppcs->av2_cm->mib_size - mi_row) * MI_SIZE - h;
                    break;
                case IBC_MOTION_LEFT: {
                    ibc_ctx->mv_limits.col_min = (tile->mi_col_start - mi_col) * MI_SIZE;
                    ibc_ctx->mv_limits.col_max = (sb_col * pcs->ppcs->av2_cm->mib_size - mi_col) * MI_SIZE - w;
                    ibc_ctx->mv_limits.row_min = (tile->mi_row_start - mi_row) * MI_SIZE;
                    int bottom_coded_mi_edge   = AOMMIN((sb_row + 1) * pcs->ppcs->av2_cm->mib_size, tile->mi_row_end);
                    ibc_ctx->mv_limits.row_max = (bottom_coded_mi_edge - mi_row) * MI_SIZE - h;
                    break;
                }
                default:
                    assert(0);
                }
            } else {
                const int mib         = pcs->ppcs->av2_cm->mib_size;
                const int mib_log2    = pcs->ppcs->av2_cm->mib_size_log2;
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
            // (5) Build the full-pixel search params `ms`, shared by the hash and diamond searches:
            //     AV2 defaults + IBC fields, search reference = SOURCE (source-vs-source),
            //     this zone's mv_limits, and a non-adaptive mv cost model (as AV2 does per zone).
            FULLPEL_MOTION_SEARCH_PARAMS ms;
            av2_make_default_fullpel_ms_params(
                &ms, av2cm, av2x, bsize, &dv_ref_mv, MV_PRECISION_ONE_PEL, 1 /*is_ibc*/, ibc_search_sites, 0);
            if (pcs->ppcs->intrabc_ctrls.use_nstep) {
                av2_set_mv_search_method(&ms, ibc_search_sites, NSTEP);
            }
            ms.is_intra_mode  = 1;
            ms.cm             = av2cm;
            ms.xd             = av2xd;
            ms.mib_size_log2  = av2cm->mib_size_log2;
            ms.mi_row         = mi_row;
            ms.mi_col         = mi_col;
            ms.x              = av2x;
            ms.ref_bv_cnt     = ibc_ref_bv_cnt;
            ms.ms_buffers.ref = &av2x->plane[0].src;
            // Full-pel search on the reconstruction
            if (has_ref) {
                ms.ms_buffers.ref = &av2x->e_mbd.plane[0].pre[0];
            }
            memcpy(&ms.mv_limits, &ibc_ctx->mv_limits, sizeof(ms.mv_limits));
            av2_set_mv_search_range(&ms.mv_limits, &dv_ref_mv, MV_PRECISION_ONE_PEL);
            init_mv_cost_params(&ms.mv_cost_params,
                                av2x->mv_costs,
                                0 /*is_adaptive_mvd*/,
                                &dv_ref_mv,
                                MV_PRECISION_ONE_PEL,
                                1 /*is_ibc*/);
            ms.mesh_patterns[0]  = (const struct MESH_PATTERN*)pcs->ppcs->intrabc_ctrls.mesh_patterns;
            ms.mesh_patterns[1]  = (const struct MESH_PATTERN*)pcs->ppcs->intrabc_ctrls.mesh_patterns;
            ms.force_mesh_thresh = (int)pcs->ppcs->intrabc_ctrls.exhaustive_mesh_thresh;
            ms.prune_mesh_search = pcs->ppcs->intrabc_ctrls.mesh_search_mv_diff_threshold > 0
                ? pcs->ppcs->intrabc_ctrls.mesh_search_mv_diff_threshold
                : 0;

            // Sub-8x8 mesh: a 4-row block needs w <= mesh_max_w_h4, a 4-column block h <= mesh_max_h_w4
            if ((h == 4 && w > pcs->ppcs->intrabc_ctrls.mesh_max_w_h4) ||
                (w == 4 && h > pcs->ppcs->intrabc_ctrls.mesh_max_h_w4)) {
                ms.prune_mesh_search = INT_MAX;
            }

            // (6) Search: hash for an exact copy (av2_intrabc_hash_search), else (or also, per hash_hit_search) the
            //     NSTEP/mesh search; both emit via ibc_emit_candidate (DRL + sub-pel there). Share this frame's AVM
            //     dictionary into the per-context info by table POINTER only (CRC + buffers stay ctx-local).
            ctx->intrabc_hash_info.intrabc_hash_table = pcs->intrabc_hash_info.intrabc_hash_table;
            FULLPEL_MV best_hash_mv                   = {0, 0};

            intrabc_hash_search_fp* const intrabc_hash_search = lbd ? av2_intrabc_hash_search_lbd
                                                                    : av2_intrabc_hash_search;

            const int best_hash_cost = w < pcs->ppcs->intrabc_ctrls.min_block_size_hash
                ? INT_MAX
                : intrabc_hash_search(&ms, &ctx->intrabc_hash_info, &best_hash_mv);

            // NSTEP (+ mesh) on a hash miss, or also after a hash hit when hash_hit_search > 0
            const uint8_t hash_hit_search = pcs->ppcs->intrabc_ctrls.hash_hit_search;
            const bool    hash_hit        = best_hash_cost < INT_MAX;
            int_mv        best;
            best.as_int = 0;
            int sme     = INT_MAX;
            // The diamond and mesh searches compute the distortion of every position of the zone, also of the ones
            // that are not valid references. Above the SB row, the SBs after the above-right one may still be being
            // coded by other threads: keep the search out of them, so that it only reads final samples
            if (ibc_loop == 0 && dir == IBC_MOTION_ABOVE) {
                const int coded_col_max = ((sb_col + 2) * pcs->ppcs->av2_cm->mib_size - mi_col) * MI_SIZE - w;
                ms.mv_limits.col_max    = AOMMIN(ms.mv_limits.col_max, coded_col_max);
            }
            if ((!hash_hit || hash_hit_search) && ms.mv_limits.col_max >= ms.mv_limits.col_min) {
                const FULLPEL_MV            start_mv          = get_fullmv_from_mv(&dv_ref_mv);
                full_pixel_search_fp* const full_pixel_search = lbd ? av2_full_pixel_search_lbd : av2_full_pixel_search;

                sme                = full_pixel_search(start_mv, &ms, 0 /*step_param*/, NULL, &best.as_fullmv, NULL);
                const MV   dv_av2  = get_mv_from_fullmv(&best.as_fullmv);
                const bool same_bv = hash_hit && best.as_fullmv.row == best_hash_mv.row &&
                    best.as_fullmv.col == best_hash_mv.col;
                if (sme < INT_MAX &&
                    (same_bv || !av2_is_dv_valid(dv_av2, av2cm, av2xd, mi_row, mi_col, bsize, av2cm->mib_size_log2))) {
                    sme = INT_MAX;
                }
            }
            // hash_hit_search 1: keep only the cheaper of the two by search cost; 2: send both to MD
            const bool keep_one   = hash_hit_search == 1 && hash_hit && sme < INT_MAX;
            const bool emit_hash  = hash_hit && !(keep_one && sme < best_hash_cost);
            const bool emit_nstep = sme < INT_MAX && !(keep_one && best_hash_cost <= sme);
            for (int e = 0; e < 2; ++e) {
                if (!(e == 0 ? emit_hash : emit_nstep)) {
                    continue;
                }
                const FULLPEL_MV fmv        = e == 0 ? best_hash_mv : best.as_fullmv;
                const Mv         fullpel_mv = {{fmv.col, fmv.row}}; // Mv{{x,y}} = {col,row}
                const uint8_t    first_cand = *num_dv_cand;
                ibc_emit_candidate(ctx,
                                   av2cm,
                                   av2x,
                                   ibc_ctx,
                                   mi_row,
                                   mi_col,
                                   bsize,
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
                if (*num_dv_cand > first_cand) {
                    grp_cost[ngrp] = e == 0 ? best_hash_cost : sme;
                    for (uint8_t k = first_cand; k < *num_dv_cand; ++k) {
                        cand_grp[k] = (int8_t)ngrp;
                    }
                    ngrp++;
                }
            }

            ibc_ctx->mv_limits = tmp_mv_limits;
        }
    }

    // Rank the searched BVs by search cost (1 = cheapest; used by morph_cands_level). search_cands_level keeps the
    // best 4 - search_cands_level of them (with their 1/4-pel variants), in search order
    {
        const uint8_t search_cands_level = pcs->ppcs->intrabc_ctrls.search_cands_level;
        const uint8_t keep               = search_cands_level ? 4 - search_cands_level : UINT8_MAX;
        uint8_t       grp_rank[8];
        for (uint8_t g = 0; g < ngrp; ++g) {
            grp_rank[g] = 1;
            for (uint8_t o = 0; o < ngrp; ++o) {
                if (grp_cost[o] < grp_cost[g] || (grp_cost[o] == grp_cost[g] && o < g)) {
                    grp_rank[g]++;
                }
            }
        }
        uint8_t n = 0;
        for (uint8_t k = 0; k < *num_dv_cand; ++k) {
            const uint8_t rank = grp_rank[cand_grp[k]];
            if (rank > keep) {
                continue;
            }
            dv_cand[n]    = dv_cand[k];
            drl_cand[n]   = drl_cand[k];
            refbv_cand[n] = refbv_cand[k];
            prec_cand[n]  = prec_cand[k];
            mode_cand[n]  = mode_cand[k];
            rank_cand[n]  = rank;
            n++;
        }
        *num_dv_cand = n;
    }

    // (7) Emit intrabc_mode=1 (no-MVD) candidates from the DRL predictors.
    {
        const MvSubpelPrecision mode1_prec = av2cm->features.cur_frame_force_integer_mv
            ? MV_PRECISION_ONE_PEL
            : av2_intraBc_precision_sets.precision[av2_intraBc_precision_sets.num_precisions - 1];
        const int               drl_end    = AOMMIN(ibc_ref_bv_cnt, ibc_max_drl_bits + 1);
        for (int didx = 0; didx < drl_end && *num_dv_cand < 16; ++didx) {
            const int_mv pred = av2xd->ref_mv_stack[INTRA_FRAME][didx].this_mv;
            if (pred.as_int == 0 || pred.as_int == INVALID_MV) {
                continue;
            }
            if (!av2_is_dv_valid(pred.as_mv, av2cm, av2xd, mi_row, mi_col, bsize, av2cm->mib_size_log2)) {
                continue;
            }
            int dup = 0;
            for (uint8_t k = 0; k < *num_dv_cand; ++k) {
                if (mode_cand[k] && drl_cand[k] == (uint8_t)didx) {
                    dup = 1;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            dv_cand[*num_dv_cand].x  = pred.as_mv.col;
            dv_cand[*num_dv_cand].y  = pred.as_mv.row;
            refbv_cand[*num_dv_cand] = pred;
            drl_cand[*num_dv_cand]   = (uint8_t)didx;
            prec_cand[*num_dv_cand]  = (uint8_t)mode1_prec;
            mode_cand[*num_dv_cand]  = 1;
            rank_cand[*num_dv_cand]  = 0;
            (*num_dv_cand)++;
        }
    }
}

// morph_cands_level: which IBC candidates also get a morph copy (rank 0 = DRL-only candidate)
static bool ibc_morph_allowed(uint8_t morph_cands_level, uint8_t is_drl_only, uint8_t drl_idx, uint8_t rank) {
    switch (morph_cands_level) {
    case 0:
        return true;
    case 1:
        return is_drl_only || rank <= 2;
    case 2:
        return is_drl_only || rank <= 1;
    case 3:
        return is_drl_only;
    case 4:
        return is_drl_only && drl_idx <= 1;
    default:
        return false;
    }
}

/*
Turn each block vector found by intra_bc_search into an MD candidate. Per BV: fill cand->mbmi as a
DC_PRED / INTRA_FRAME block with the BV and the IBC fields (use_intrabc, ref_bv, drl_idx, precision). When
morph/BAWP is allowed and the BV is valid for it, also emit a second candidate with morph_pred=1; MD
then RD-picks among them.
*/
static void inject_intra_bc_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, BlkStruct* blk_ptr,
                                       uint32_t* cand_cnt) {
    Mv      dv_cand[16];
    uint8_t num_dv_cand    = 0;
    uint8_t drl_cand[16]   = {0};
    int_mv  refbv_cand[16] = {{0}};
    uint8_t prec_cand[16]  = {0};
    uint8_t mode_cand[16]  = {0};
    uint8_t rank_cand[16]  = {0};

    intra_bc_search(pcs, ctx, blk_ptr, dv_cand, &num_dv_cand, drl_cand, refbv_cand, prec_cand, mode_cand, rank_cand);

    ModeDecisionCandidate* cand_array = ctx->fast_cand_array;

    const AV2_COMMON* const av2cm  = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      av2xd  = &ctx->av2x->e_mbd;
    MacroBlockD* const      xd_sv  = blk_ptr->av1xd;
    const int               mi_row = -xd_sv->mb_to_top_edge / (8 * MI_SIZE);
    const int               mi_col = -xd_sv->mb_to_left_edge / (8 * MI_SIZE);
    const BLOCK_SIZE        bsize  = ctx->blk_geom->bsize;

    for (uint32_t dv_i = 0; dv_i < num_dv_cand; dv_i++) {
        ModeDecisionCandidate* cand = &cand_array[*cand_cnt];
        memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
        // IntraBC is signaled on the luma/shared tree only; the decoder keeps the chroma flag at 0
        cand->mbmi.use_intrabc[PLANE_TYPE_Y]  = 1;
        cand->mbmi.use_intrabc[PLANE_TYPE_UV] = 0;
        cand->mbmi.mode                       = DC_PRED;
        cand->mbmi.uv_mode                    = UV_DC_PRED;
        cand->mbmi.ref_frame[0]               = INTRA_FRAME;
        cand->mbmi.ref_frame[1]               = NONE_FRAME;
        cand->mbmi.motion_mode                = SIMPLE_TRANSLATION;
        cand->mbmi.mv[0].as_mv.row            = (MV_COMP_DATA_TYPE)dv_cand[dv_i].y;
        cand->mbmi.mv[0].as_mv.col            = (MV_COMP_DATA_TYPE)dv_cand[dv_i].x;
        cand->mbmi.ref_bv.as_int              = refbv_cand[dv_i].as_int;
        cand->mbmi.intrabc_drl_idx            = drl_cand[dv_i];
        cand->mbmi.intrabc_mode               = mode_cand[dv_i];
        cand->mbmi.pb_mv_precision            = prec_cand[dv_i];
        cand->mbmi.morph_pred                 = 0;
        INC_MD_CAND_CNT((*cand_cnt), pcs->ppcs->max_can_count);

        if (av2_allow_intrabc_morph_pred(av2cm) &&
            ibc_morph_allowed(
                pcs->ppcs->intrabc_ctrls.morph_cands_level, mode_cand[dv_i], drl_cand[dv_i], rank_cand[dv_i])) {
            const MV bv_mv = {(MV_COMP_DATA_TYPE)dv_cand[dv_i].y, (MV_COMP_DATA_TYPE)dv_cand[dv_i].x};
            if (is_bv_valid_for_morph(bv_mv, av2cm, av2xd, mi_row, mi_col, bsize)) {
                ModeDecisionCandidate* mcand = &cand_array[*cand_cnt];
                *mcand                       = *cand;
                mcand->mbmi.morph_pred       = 1;
                INC_MD_CAND_CNT((*cand_cnt), pcs->ppcs->max_can_count);
            }
        }
    }
}

// Inject the MRLS candidates (mrl_index != 0) of the default-reference-line candidate at base_idx
void svt_av2_inject_mrl_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t base_idx,
                                   uint32_t* cand_total_cnt) {
    ModeDecisionCandidate*        cand_array            = ctx->fast_cand_array;
    const bool                    is_4x4                = ctx->blk_geom->bwidth == 4 && ctx->blk_geom->bheight == 4;
    const int                     mrl_index_end         = ctx->mrls_ctrls.max_mrls_idx;
    const bool                    allow_multi_line_mrls = ctx->mrls_ctrls.allow_multi_line_mrls;
    uint32_t                      cand_cnt              = *cand_total_cnt;
    const MdModeCacheEntry* const cached_mi = ctx->mode_cache_intra_only ? get_reusable_intra_mode_cache(ctx) : NULL;
    for (int mrl_index = 1; mrl_index < mrl_index_end; mrl_index++) {
        if (cached_mi && mrl_index != cached_mi->mrl_index) {
            continue;
        }
        const int multi_line_end = (allow_multi_line_mrls && !is_4x4) ? 2 : 1;
        for (int multi_line_mrl = 0; multi_line_mrl < multi_line_end; multi_line_mrl++) {
            cand_array[cand_cnt]                     = cand_array[base_idx];
            cand_array[cand_cnt].mbmi.mrl_index      = (uint8_t)mrl_index;
            cand_array[cand_cnt].mbmi.multi_line_mrl = multi_line_mrl;
            INC_MD_CAND_CNT(cand_cnt, pcs->ppcs->max_can_count);
        }
    }
    *cand_total_cnt = cand_cnt;
}

// Return true if the directional mode / angle delta is not searched at angular_pred_level
static INLINE bool skip_directional_mode(uint8_t angular_pred_level, PREDICTION_MODE mode, int angle_delta) {
    switch (angular_pred_level) {
    case 0:
        return true;
    case 1:
        return false;
    case 2:
        return abs(angle_delta) == 1 || abs(angle_delta) == 2;
    case 3:
        return angle_delta != 0;
    case 4:
        return angle_delta != 0 || (mode != V_PRED && mode != H_PRED);
    default:
        assert(0);
        return false;
    }
}

static void inject_intra_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* candidate_total_cnt) {
    uint32_t               cand_total_cnt = *candidate_total_cnt;
    ModeDecisionCandidate* cand_array     = ctx->fast_cand_array;
    ModeDecisionCandidate* cand           = &cand_array[cand_total_cnt];

    // Some mbmi partitioning-related fields are set in set_offsets(). Those bsize settings
    // are the same for all candidates of this block, so they must be copied/updated for
    // every candidate. They include mbmi.sb_type[PLANE_TYPE_Y], mbmi.sb_type[PLANE_TYPE_UV],
    // and mbmi.chroma_ref_info.bsize_base. More may be updated/added in the future.
    memcpy(&cand->mbmi, ctx->av2x->e_mbd.mi[0], sizeof(MB_MODE_INFO));
    cand->mbmi.comp_group_idx       = 0;
    cand->mbmi.interinter_comp.type = COMPOUND_AVERAGE;
    cand->mbmi.ref_frame[0]         = INTRA_FRAME;
    cand->mbmi.ref_frame[1]         = NONE_FRAME;

    MB_MODE_INFO mbmi = cand_array[0].mbmi;
    MACROBLOCKD* xd   = &ctx->av2x->e_mbd;
    // Re-ordered y / uv mode lists of the block
    uint8_t y_intra_mode_list[LUMA_MODE_COUNT];
    uint8_t uv_intra_mode_list[UV_INTRA_MODES];
    get_y_intra_mode_set(&mbmi, xd, y_intra_mode_list);
    get_uv_intra_mode_set(&mbmi, uv_intra_mode_list);
    // The uv mode list depends only on the luma mode: built once per luma mode
    uint8_t          uv_mode_lists[INTRA_MODES][UV_INTRA_MODES];
    bool             uv_mode_list_valid[INTRA_MODES] = {false};
    const BLOCK_SIZE bsize                           = ctx->blk_geom->bsize;
    for (int mode_idx = INTRA_MODE_START; mode_idx < LUMA_MODE_COUNT; ++mode_idx) {
        mbmi.y_mode_idx               = mode_idx;
        mbmi.joint_y_mode_delta_angle = y_intra_mode_list[mode_idx];
        // the below function changes the mbmi->mode based on the mode_idx
        av2_set_y_mode_and_delta_angle(mbmi.joint_y_mode_delta_angle, &mbmi);
        if (!uv_mode_list_valid[mbmi.mode]) {
            get_uv_intra_mode_set(&mbmi, uv_mode_lists[mbmi.mode]);
            uv_mode_list_valid[mbmi.mode] = true;
        }
        memcpy(uv_intra_mode_list, uv_mode_lists[mbmi.mode], sizeof(uv_intra_mode_list));

        // TODO: intra_mode_end should be AV2 type. It should probably be changed to be max_y_mode_idx instead
        // b/c modes can be re-ordered, so a fixed max may not be optimal.
        if (mbmi.mode > ctx->intra_ctrls.intra_mode_end) {
            continue;
        }
        if (av2_is_directional_mode(mbmi.mode) &&
            skip_directional_mode(ctx->intra_ctrls.angular_pred_level, mbmi.mode, mbmi.angle_delta[PLANE_TYPE_Y])) {
            continue;
        }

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
            uv_intra_mode_list, cand_array[cand_total_cnt].mbmi.uv_mode);
        cand_array[cand_total_cnt].mbmi.tx_partition_type[0]       = TX_PARTITION_NONE;
        cand_array[cand_total_cnt].mbmi.angle_delta[PLANE_TYPE_Y]  = mbmi.angle_delta[PLANE_TYPE_Y];
        cand_array[cand_total_cnt].mbmi.angle_delta[PLANE_TYPE_UV] = ctx->has_uv ? mbmi.angle_delta[PLANE_TYPE_Y] : 0;
        cand_array[cand_total_cnt].mbmi.mrl_index                  = 0;
        cand_array[cand_total_cnt].mbmi.multi_line_mrl             = 0;
        cand_array[cand_total_cnt].mbmi.use_intra_dip              = 0;
        cand_array[cand_total_cnt].mbmi.intra_dip_mode             = 0;
        INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);

        // Inject DIP candidates if enabled and valid for the current mode
        if (ctx->dip_ctrls.enabled && mbmi.mode == DC_PRED && av2_intra_dip_allowed_bsize(pcs->ppcs->av2_cm, bsize)) {
            const int      n_modes      = ctx->dip_ctrls.max_intra_dip_modes;
            const int      n_transpose  = ctx->dip_ctrls.allow_intra_dip_transpose ? 2 : 1;
            const uint32_t dip_cand_idx = cand_total_cnt - 1;
            for (int transpose = 0; transpose < n_transpose; ++transpose) {
                for (int dip_mode = 0; dip_mode < n_modes; ++dip_mode) {
                    cand_array[cand_total_cnt]                     = cand_array[dip_cand_idx];
                    cand_array[cand_total_cnt].mbmi.use_intra_dip  = 1;
                    cand_array[cand_total_cnt].mbmi.intra_dip_mode = (uint8_t)((transpose << 4) | dip_mode);
                    INC_MD_CAND_CNT(cand_total_cnt, pcs->ppcs->max_can_count);
                }
            }
        }

        // Inject MRLS candidates if enabled and valid for the current mode
        if (ctx->mrls_ctrls.enabled && av2_is_directional_mode(mbmi.mode) &&
            mrl_injected_with_mode(&ctx->mrls_ctrls, mbmi.y_mode_idx)) {
            svt_av2_inject_mrl_candidates(pcs, ctx, cand_total_cnt - 1, &cand_total_cnt);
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
    const BLOCK_SIZE             bsize      = ctx->blk_geom->bsize;
    const ModeDecisionCandidate* dc_cand    = NULL;
    PictureBufferDesc* const     in         = pcs->ppcs->enhanced_pic;
    const uint8_t* const         src        = in->y_buffer + (uint32_t)ctx->blk_org_y * in->y_stride + ctx->blk_org_x;
    PALETTE_MODE_INFO* const     pmi        = ctx->palette_cand_pmi;
    for (uint32_t cand_i = 0; cand_i < *cand_total_cnt; ++cand_i) {
        if (cand_array[cand_i].mbmi.mode == DC_PRED && !is_intrabc_block(&cand_array[cand_i].mbmi, xd->tree_type)) {
            dc_cand = &cand_array[cand_i];
            break;
        }
    }
    if (dc_cand == NULL || ctx->palette_cand_map == NULL || ctx->palette_kmeans_data == NULL ||
        ctx->palette_cand_pmi == NULL) {
        return;
    }

    uint32_t n_cands;
    if (ctx->hbd_md) {
        PictureBufferDesc* const in16  = pcs->input_frame16bit;
        const uint16_t* const    src16 = (const uint16_t*)in16->y_buffer + (uint32_t)ctx->blk_org_y * in16->y_stride +
            ctx->blk_org_x;
        n_cands = svt_av2_search_palette_luma_hbd(src16,
                                                  in16->y_stride,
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
    } else {
        n_cands = svt_av2_search_palette_luma(src,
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
    }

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

static INLINE int is_ref_frame_same_as_cache(const MdModeCacheEntry* cached_mi2, const MV_REFERENCE_FRAME* ref_frame,
                                             int this_mode_is_single) {
    const int cached_mode_is_single = is_inter_singleref_mode(cached_mi2->mode);
    if (ref_frame[0] == cached_mi2->ref_frame[0]) {
        return 1;
    }
    if (!cached_mode_is_single && (ref_frame[0] == cached_mi2->ref_frame[1])) {
        return 1;
    }
    if (!this_mode_is_single) {
        if (ref_frame[1] == cached_mi2->ref_frame[0]) {
            return 1;
        }
        if (!cached_mode_is_single && (ref_frame[1] == cached_mi2->ref_frame[1])) {
            return 1;
        }
    }
    return 0;
}

// reuse_mode_cache (avm skip_inter_mode_with_cached_mode): 0 to keep an inter candidate, 1 to skip it. avm's third
// value (2: keep only the simple-translation form of a single-reference candidate that the cached compound mode
// builds on) is not ported yet.
static INLINE int skip_inter_mode_with_cached_mode(const ModeDecisionContext* ctx, PREDICTION_MODE mode,
                                                   const MV_REFERENCE_FRAME* ref_frame) {
    const MdModeCacheEntry* cached_mi = ctx->inter_mode_cache[0];
    if (!cached_mi) {
        return 0;
    }
    const int this_mode_is_single = is_inter_singleref_mode(mode);
    for (int k = 0; k < MD_NUM_CACHED_MODES; k++) {
        const MdModeCacheEntry* cached_mi2 = ctx->inter_mode_cache[k];
        if (cached_mi2 && cached_mi2->mode >= INTRA_MODE_END) {
            if (mode == cached_mi2->mode) {
                return 0;
            }
            if (is_ref_frame_same_as_cache(cached_mi2, ref_frame, this_mode_is_single)) {
                return 0;
            }
        }
    }
    const PREDICTION_MODE cached_mode           = (PREDICTION_MODE)cached_mi->mode;
    const int8_t*         cached_frame          = cached_mi->ref_frame;
    const int             cached_mode_is_single = is_inter_singleref_mode(cached_mode);
    if (cached_mode < INTRA_MODE_END) {
        return 1;
    }
    if (cached_mode_is_single) {
        if (mode != cached_mode || ref_frame[0] != cached_frame[0]) {
            return 1;
        }
    } else {
        if (this_mode_is_single) {
            return 1;
        }
        if (mode != cached_mode || ref_frame[0] != cached_frame[0] || ref_frame[1] != cached_frame[1]) {
            return 1;
        }
    }
    return 0;
}

static bool keep_intra_only_cand(const MdModeCacheEntry* cached_mi, const MB_MODE_INFO* mbmi, int tree_idx) {
    if (cached_mi->mode >= INTRA_MODE_END) {
        return true;
    }
    if (mbmi->use_intrabc[tree_idx]) {
        return cached_mi->use_intrabc;
    }
    if (mbmi->palette_mode_info.palette_size[0] > 0) {
        return cached_mi->palette_y;
    }
    if (mbmi->use_intra_dip) {
        return cached_mi->use_intra_dip;
    }
    if (mbmi->mrl_index != cached_mi->mrl_index && mbmi->mrl_index != 0) {
        return false;
    }
    if (mbmi->mode != cached_mi->mode && mbmi->mode != DC_PRED) {
        return false;
    }
    return mbmi->mode != cached_mi->mode || mbmi->angle_delta[PLANE_TYPE_Y] == cached_mi->angle_delta_y ||
        mbmi->angle_delta[PLANE_TYPE_Y] == 0;
}

static uint32_t filter_by_mode_cache(ModeDecisionContext* ctx, uint32_t cand_total_cnt) {
    const MdModeCacheEntry* cached_mi = ctx->inter_mode_cache[0];
    const int               tree_idx  = ctx->av2x->e_mbd.tree_type == CHROMA_PART;
    uint32_t                kept      = 0;
    for (uint32_t i = 0; i < cand_total_cnt; i++) {
        const ModeDecisionCandidate* cand = &ctx->fast_cand_array[i];
        bool                         keep = true;
        if (!is_inter_mode(cand->mbmi.mode)) {
            if (ctx->mode_cache_intra_only) {
                keep = keep_intra_only_cand(cached_mi, &cand->mbmi, tree_idx);
            } else if (!cand->mbmi.use_intrabc[tree_idx]) {
                keep = cached_mi->mode < INTRA_MODE_END && cand->mbmi.mode == cached_mi->mode;
                if (cand->mbmi.palette_mode_info.palette_size[0] > 0 &&
                    !(cached_mi->mode == DC_PRED && cached_mi->palette_y)) {
                    keep = false;
                }
            }
        } else if (!cand->mbmi.skip_mode && !is_tip_ref_frame(cand->mbmi.ref_frame[0]) && cand->mbmi.mode != WARPMV) {
            keep = skip_inter_mode_with_cached_mode(ctx, cand->mbmi.mode, cand->mbmi.ref_frame) == 0;
        }
        if (keep) {
            if (kept != i) {
                ctx->fast_cand_array[kept] = *cand;
            }
            kept++;
        }
    }
    return kept;
}

void generate_md_stage_0_cand(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* const pc_tree,
                              uint32_t* candidate_total_count_ptr) {
    const AV2_COMMON* const cm             = pcs->ppcs->av2_cm;
    MACROBLOCKD*            xd             = &ctx->av2x->e_mbd;
    const SliceType         slice_type     = pcs->slice_type;
    uint32_t                cand_total_cnt = 0;
    ctx->mode_cache_skipped                = false;
    // Reset duplicates variables
    ctx->injected_mv_count  = 0;
    ctx->inject_new_me      = 1;
    ctx->inject_new_pme     = 1;
    ctx->ii_blk_ready       = false;
    xd->mi[0]->bawp_flag[0] = 0;
    xd->mi[0]->bawp_flag[1] = 0;

    //----------------------
    // Intra
    int is_intra_mode_allowed = 1;
    if (xd->mi[0]->tree_type == SHARED_PART && xd->mi[0]->region_type == MIXED_INTER_INTRA_REGION &&
        xd->mi[0]->chroma_ref_info.offset_started) {
        is_intra_mode_allowed = 0;
    }
    if (is_intra_mode_allowed && ctx->intra_ctrls.enable_intra) {
        if (MAX(ctx->blk_geom->bwidth, ctx->blk_geom->bheight) <=
            svt_aom_get_intra_max_dim(pcs->intra_max_size_level)) {
            inject_intra_candidates(pcs, ctx, &cand_total_cnt);
        }

        if (ctx->md_palette_level &&
            av2_allow_palette(PLANE_TYPE_Y, cm->features.allow_screen_content_tools, ctx->blk_geom->bsize)) {
            inject_palette_candidates(pcs, ctx, &cand_total_cnt);
        }

        // Skip-gate (AVM's best_skip2 analog): on inter frames, skip the IBC search when the block is already
        // well-predicted by inter (low best ME/PME distortion), which means IBC will not win there (so, it is pure cost).
        int            skip_inter_ibc     = 0;
        const uint16_t inter_skip_dist_th = pcs->ppcs->intrabc_ctrls.inter_skip_dist_th;
        if (slice_type != I_SLICE && inter_skip_dist_th) {
            const uint32_t area = ctx->blk_geom->bwidth * ctx->blk_geom->bheight;
            skip_inter_ibc      = area && (MIN(ctx->md_me_dist, ctx->md_pme_dist) / area) < inter_skip_dist_th;
        }
        // Sub-8x8 (4x4/4xN/Nx4) IBC is enabled.
        if (ctx->md_allow_intrabc && !skip_inter_ibc &&
            av2_allow_intrabc(pcs->ppcs->av2_cm, &ctx->av2x->e_mbd, ctx->blk_geom->bsize)) {
            inject_intra_bc_candidates(pcs, ctx, ctx->blk_ptr, &cand_total_cnt);
        }
    }

    // Extended SDP: an intra region codes intra blocks only
    if (slice_type != I_SLICE && xd->mi[0]->region_type != INTRA_REGION &&
        MAX(block_size_wide[pc_tree->bsize], block_size_high[pc_tree->bsize]) > 4) {
        const bool allow_bipred = cm->current_frame.reference_mode == REFERENCE_MODE_SELECT &&
            is_comp_ref_allowed(xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART]);
        if (ctx->skip_mode_injection && allow_bipred) {
            av2_inject_skip_mode_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->near_injection) {
            av2_inject_near_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        if (ctx->tip_injection) {
            av2_inject_tip_near_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->global_mv_injection) {
            av2_inject_global_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        if (ctx->amvd_ctrls.enabled && cm->seq_params.enable_adaptive_mvd) {
            av2_inject_amvd_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        if (ctx->new_near_injection && allow_bipred) {
            av2_inject_new_near_candidates(pcs, ctx, &cand_total_cnt);
        }
        av2_inject_new_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        if (ctx->tip_injection) {
            av2_inject_tip_new_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->jmvd_ctrls.enabled && cm->seq_params.enable_joint_mvd && allow_bipred) {
            av2_inject_jmvd_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->wm_ctrls.enabled && is_warpmv_allowed_bsize(pc_tree->bsize)) {
            av2_inject_warp_candidates(pcs, ctx, &cand_total_cnt);
            if (ctx->wm_ctrls.causal_refinement_stage != WARP_STAGE_OFF ||
                ctx->wm_ctrls.extend_refinement_stage != WARP_STAGE_OFF ||
                ctx->wm_ctrls.delta_refinement_stage != WARP_STAGE_OFF ||
                ctx->wm_ctrls.delta_base_refinement_stage != WARP_STAGE_OFF) {
                av2_inject_warp_new_candidates(pcs, ctx, &cand_total_cnt);
            }
        }
#if EN_3X3_INJECTION
        if (ctx->bipred3x3_ctrls.enabled && allow_bipred) {
            av2_inject_bipred3x3_candidates(pcs, ctx, &cand_total_cnt);
        }
        if (ctx->unipred3x3_injection) {
            av2_inject_unipred3x3_candidates(pcs, ctx, &cand_total_cnt);
        }
#endif
        if (ctx->inject_new_pme && ctx->updated_enable_pme) {
            av2_inject_pme_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
        }
        av2_inject_optflow_candidates(pcs, ctx, &cand_total_cnt);
        // NEAR is always available except when the fast rate is shut off
        if (cand_total_cnt == 0) {
            if (ctx->shut_fast_rate) {
                inject_zz_backup_candidate(pcs, ctx, &cand_total_cnt);
            } else {
                av2_inject_near_candidates(pcs, ctx, &cand_total_cnt, allow_bipred);
            }
        }
    }

    // TODO: AV1 ref frame based pruning was removed. When support for S frames is added, need to re-check this
    //if (pcs->ppcs->sframe_ref_pruned) {
    //    cand_total_cnt = reject_candidate_sframe(pcs, ctx, cand_total_cnt);
    //}

    if (ctx->inter_mode_cache[0] && cand_total_cnt) {
        const uint32_t kept = filter_by_mode_cache(ctx, cand_total_cnt);
        if (kept) {
            cand_total_cnt = kept;
        } else if (ctx->mode_cache_skipped) {
            // No candidate matches the cached modes: all are kept, so build all their variants as well
            ctx->mode_cache_build_all = true;
            generate_md_stage_0_cand(pcs, ctx, pc_tree, candidate_total_count_ptr);
            ctx->mode_cache_build_all = false;
            return;
        }
    }
    *candidate_total_count_ptr = cand_total_cnt;

    memset(ctx->md_stage_0_count, 0, CAND_CLASS_TOTAL * sizeof(uint32_t));

    for (uint32_t cand_i = 0; cand_i < cand_total_cnt; cand_i++) {
        ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_i];
        memset(cand->cctx_type, CCTX_NONE, sizeof(cand->cctx_type));
        if (!is_inter_mode(cand->mbmi.mode)) {
            // Intra prediction
            if (cand->mbmi.palette_mode_info.palette_size[0] == 0 &&
                cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART] == 0) {
                const CandClass cand_class = cand->mbmi.mrl_index ? CAND_CLASS_5 : CAND_CLASS_0;
                cand->cand_class           = cand_class;
                ctx->md_stage_0_count[cand_class]++;
            } else if (cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART] == 0) {
                // Palette Prediction
                cand->cand_class = CAND_CLASS_3;
                ctx->md_stage_0_count[CAND_CLASS_3]++;
            } else {
                // Intra-BC Prediction
                cand->cand_class = CAND_CLASS_4;
                ctx->md_stage_0_count[CAND_CLASS_4]++;
            }
        } else { // INTER
            if (have_newmv_in_inter_mode(cand->mbmi.mode)) {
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
}

static INLINE double derive_ssim_threshold_factor_for_full_md(SequenceControlSet* scs) {
    return scs->input_resolution >= INPUT_SIZE_1080p_RANGE ? 1.02 : 1.03;
}

// True when at least one transform block of the plane has coefficients
static INLINE bool plane_has_eob(const uint16_t* eobs) {
    for (int i = 0; i < MAX_TXBS_PER_BLOCK; i++) {
        if (eobs[i]) {
            return true;
        }
    }
    return false;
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
    svt_memcpy(&blk_ptr->mbmi, &cand->mbmi, sizeof(MB_MODE_INFO));

    if (blk_ptr->mbmi.mode != WARPMV) {
        blk_ptr->mbmi.warpmv_with_mvd_flag = 0;
    }

    // Set INTER mode signals
    // INTER signals set first b/c INTER shuts Palette, so INTRA must overwrite if Palette + intrabc is used
    if (is_inter_block(&blk_ptr->mbmi, ctx->av2x->e_mbd.tree_type)) {
        assert(IMPLIES(
            is_inter_compound_mode(blk_ptr->mbmi.mode) && blk_ptr->mbmi.interinter_comp.type == COMPOUND_AVERAGE,
            blk_ptr->mbmi.comp_group_idx == 0));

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
            // The warp reference lists exist for the single inter references only (not for compound, intra or TIP)
            if (ref_frame_type >= 0 && ref_frame_type < INTER_REFS_PER_FRAME) {
                memcpy(mbmi_ext_frame->warp_param_stack,
                       xd->warp_param_stack[ref_frame_type],
                       sizeof(mbmi_ext_frame->warp_param_stack));
            }
        }
    }

    // Set INTRA mode signals
    if (!is_inter_mode(blk_ptr->mbmi.mode)) {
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
    }

    // Set TX and coeff-related data
    blk_ptr->block_has_coeff = cand_bf->block_has_coeff;

    svt_memcpy(blk_ptr->cctx_type, cand->cctx_type, sizeof(blk_ptr->cctx_type[0]) * MAX_TXB_COUNT_UV);
    // The map is packed with stride = block width in 4x4 units; only the block's own entries are set.
    svt_memcpy(blk_ptr->tx_type_map,
               cand_bf->tx_type_map,
               (size_t)(ctx->blk_geom->bwidth >> 2) * (ctx->blk_geom->bheight >> 2) * sizeof(blk_ptr->tx_type_map[0]));
    svt_memcpy(blk_ptr->eob_per_tx, cand_bf->eob_per_tx, sizeof(blk_ptr->eob_per_tx));
    // update_ctx_na_from_blk() and publish_dc_sign_neighbor_arrays() both run long after this
    // block's decision, so the entropy context it hands to the neighbor arrays has to live on the
    // block.
    svt_memcpy(&blk_ptr->ent_ctx, &cand_bf->ent_ctx, sizeof(EntropyCtxData));

    // If bypassing EncDec, save recon/coeff
    if (ctx->bypass_encdec) {
        const uint32_t         y_area         = ctx->blk_geom->bwidth * ctx->blk_geom->bheight;
        const CHROMA_REF_INFO* cri_coeff      = &blk_ptr->mbmi.chroma_ref_info;
        const BLOCK_SIZE       bsize_uv_coeff = get_plane_block_size(
            cri_coeff->bsize_base, get_chroma_ssx(ctx->color_format), get_chroma_ssy(ctx->color_format));
        const uint32_t uv_area = ctx->has_uv
            ? (uint32_t)block_size_wide[bsize_uv_coeff] * (uint32_t)block_size_high[bsize_uv_coeff]
            : 0;

        int32_t* src_y = (int32_t*)cand_bf->quant->y_buffer;
        int32_t* src_u = (int32_t*)cand_bf->quant->u_buffer;
        int32_t* src_v = (int32_t*)cand_bf->quant->v_buffer;
        int32_t* dst_y = (int32_t*)ctx->blk_ptr->coeff_tmp->y_buffer;
        int32_t* dst_u = (int32_t*)ctx->blk_ptr->coeff_tmp->u_buffer;
        int32_t* dst_v = (int32_t*)ctx->blk_ptr->coeff_tmp->v_buffer;

        // The coefficients of a plane are read back only for the transform blocks with a non-zero eob
        if (plane_has_eob(blk_ptr->eob_per_tx[AVM_PLANE_Y])) {
            svt_memcpy(dst_y, src_y, y_area * sizeof(int32_t));
        }
        if (ctx->has_uv && uv_area) {
            if (plane_has_eob(blk_ptr->eob_per_tx[AVM_PLANE_U])) {
                svt_memcpy(dst_u, src_u, uv_area * sizeof(int32_t));
            }
            if (plane_has_eob(blk_ptr->eob_per_tx[AVM_PLANE_V])) {
                svt_memcpy(dst_v, src_v, uv_area * sizeof(int32_t));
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
                 pcs->ppcs->av2_cm->seq_params.enable_mhccp || svt_av2_md_dlk_rd_recon(pcs, ctx))) {
                if (ctx->fixed_partition) {
                    svt_aom_invalidate_recon_map(ctx);
                    svt_aom_get_recon_pic(pcs, &dst_recon_buffer, ctx->hbd_md);
                    rec_luma_offset                     = ctx->blk_org_y * dst_recon_buffer->y_stride + ctx->blk_org_x;
                    const CHROMA_REF_INFO* cri          = &blk_ptr->mbmi.chroma_ref_info;
                    uint32_t               chroma_org_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
                    uint32_t               chroma_org_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
                    const int              ss_x         = get_chroma_ssx(ctx->color_format);
                    const int              ss_y         = get_chroma_ssy(ctx->color_format);
                    rec_cb_offset = ((chroma_org_y >> ss_y) * dst_recon_buffer->u_stride) + (chroma_org_x >> ss_x);
                    rec_cr_offset = ((chroma_org_y >> ss_y) * dst_recon_buffer->v_stride) + (chroma_org_x >> ss_x);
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
            // cand_bf->pred/recon, recon_tmp and the recon pic are all allocated at the enc bit depth
            const size_t bps = ctx->hbd_md ? sizeof(uint16_t) : sizeof(uint8_t);
            for (int row = 0; row < y_h; ++row) {
                svt_memcpy(dst_recon_buffer->y_buffer +
                               ((size_t)rec_luma_offset + (size_t)row * dst_recon_buffer->y_stride) * bps,
                           cand_recon->y_buffer + (size_t)row * cand_recon->y_stride * bps,
                           (size_t)y_w * bps);
            }

            if (ctx->has_uv) {
                const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
                const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(
                    cri->bsize_base, get_chroma_ssx(ctx->color_format), get_chroma_ssy(ctx->color_format));
                const int uv_w = block_size_wide[plane_bsize_uv];
                const int uv_h = block_size_high[plane_bsize_uv];
                // Copy U plane recon
                for (int row = 0; row < uv_h; ++row) {
                    svt_memcpy(dst_recon_buffer->u_buffer +
                                   ((size_t)rec_cb_offset + (size_t)row * dst_recon_buffer->u_stride) * bps,
                               cand_recon->u_buffer + (size_t)row * cand_recon->u_stride * bps,
                               (size_t)uv_w * bps);
                }
                // Copy V plane recon
                for (int row = 0; row < uv_h; ++row) {
                    svt_memcpy(dst_recon_buffer->v_buffer +
                                   ((size_t)rec_cr_offset + (size_t)row * dst_recon_buffer->v_stride) * bps,
                               cand_recon->v_buffer + (size_t)row * cand_recon->v_stride * bps,
                               (size_t)uv_w * bps);
                }
            }
        }
#endif
    }

    return lowest_cost_index;
}

void aom_av1_set_ssim_rdmult(ModeDecisionContext* ctx, PictureControlSet* pcs, const int mi_row, const int mi_col) {
    const Av1Common* const cm    = pcs->ppcs->av1_cm;
    BLOCK_SIZE             bsize = ctx->blk_geom->bsize;

    const int bsize_base = BLOCK_16X16;
    const int num_mi_w   = mi_size_wide[bsize_base];
    const int num_mi_h   = mi_size_high[bsize_base];
    const int num_cols   = (cm->mi_cols + num_mi_w - 1) / num_mi_w;
    const int num_rows   = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    const int num_bcols  = (mi_size_wide[bsize] + num_mi_w - 1) / num_mi_w;
    const int num_brows  = (mi_size_high[bsize] + num_mi_h - 1) / num_mi_h;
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

    BLOCK_SIZE bsize  = ctx->blk_geom->bsize;
    int        mi_row = ctx->blk_org_y / 4;
    int        mi_col = ctx->blk_org_x / 4;

    const int mi_col_sr         = mi_col;
    const int mi_cols_sr        = ((ppcs->enhanced_unscaled_pic->width + 15) / 16) << 2; // picture column boundary
    const int block_mi_width_sr = mi_size_wide[bsize];
    const int bsize_base        = ppcs->tpl_ctrls.synth_blk_size == 32 ? BLOCK_32X32 : BLOCK_16X16;
    const int num_mi_w          = mi_size_wide[bsize_base];
    const int num_mi_h          = mi_size_high[bsize_base];
    const int num_cols          = (mi_cols_sr + num_mi_w - 1) / num_mi_w;
    const int num_rows          = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    const int num_bcols         = (block_mi_width_sr + num_mi_w - 1) / num_mi_w;
    const int num_brows         = (mi_size_high[bsize] + num_mi_h - 1) / num_mi_h;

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
