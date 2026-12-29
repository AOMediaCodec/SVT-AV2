#include "enc_mode_config.h"
#include "svt_av2_debug_macros.h"
#include <stdlib.h>

#include "rd_cost.h"
#include "aom_dsp_rtcd.h"
#include "mode_decision.h"
#include "coding_loop.h"
#include "utility.h"
#include "avm_compat/av2/encoder/pickcdef.h"
#include "avm_compat/av2/common/intra_dip.h"

#define LOW_8x8_DIST_VAR_TH 25000
#define HIGH_8x8_DIST_VAR_TH 50000
#define MAX_LDP0_LVL 8 // Max supported ldp0 levels
#define MAX_INTRA_LEVEL 5

// Some MD heuristics were tuned against the legacy 0..63 QP scale. Normalize EXTQUANT qindex to
// the 8-bit qindex domain before using qindex / 4 as a legacy-QP approximation.
uint32_t normalize_qindex_to_8bit(uint32_t qindex, uint32_t bit_depth) {
    const int32_t qindex_offset = bit_depth > SVT_EIGHT_BIT ? MAXQ_OFFSET * ((int32_t)bit_depth - SVT_EIGHT_BIT) : 0;
    return (uint32_t)CLIP3(MINQ, MAXQ_8_BITS, (int32_t)qindex - qindex_offset);
}

void svt_aom_get_qp_based_th_scaling_factors(bool enable_qp_based_th_scaling, uint32_t* ret_q_weight,
                                             uint32_t* ret_q_weight_denom, uint32_t qindex,
                                             uint32_t encoder_bit_depth) {
    if (!enable_qp_based_th_scaling) {
        *ret_q_weight       = 1;
        *ret_q_weight_denom = 1;
        return;
    }
    uint32_t qp = normalize_qindex_to_8bit(qindex, encoder_bit_depth);

    // limit scaling for low QPs to avoid extreme actions.
    uint32_t q_weight       = MAX(40, qp);
    uint32_t q_weight_denom = MAXQ_8_BITS;
    // The QP boundary where we change from exponential to linear scaling was chosen so that the scaling will
    // be more aggressive for lower QP and so there would not be a large jump between the two methods.
    // Scaling(QP=188) = 188/255 = 0.737
    // Scaling(QP=189) = 1.05 - exp(-(189-140)/35) = 0.743
    // Therefore, the scaling for QP 189 is about the same as QP 188, and there is not a large jump in behaviour
    // when switching between the two methods.
    if (qp >= 189) {
        double ex           = -((double)qp - 140) / 45;
        double q_weight_int = exp(ex);
        q_weight_int        = 1.08 - q_weight_int;
        q_weight_int *= 10000;

        q_weight       = (uint32_t)q_weight_int;
        q_weight_denom = 10000;
    }
    *ret_q_weight       = q_weight;
    *ret_q_weight_denom = q_weight_denom;
}

/*
* Get the equivalent ME distortion/variance for the SB, based on the ME data stored in 64x64 granularity.
*
* The equivalent values are stored in me_64x64_dist, me_32x32_dist, me_16x16_dist, me_8x8_dist, me_8x8_cost_var.
* The distortion metrics will be averaged (sum of 64x64 dists/num 64x64 blocks in the SB), while the variance
* will be the maximum of the 64x64 variances.
*/
static void get_sb_me_data(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* me_64x64_dist,
                           uint32_t* me_32x32_dist, uint32_t* me_16x16_dist, uint32_t* me_8x8_dist,
                           uint32_t* me_8x8_cost_var) {
    const uint32_t me_sb_size          = pcs->scs->b64_size;
    const uint32_t me_pic_width_in_sb  = (pcs->ppcs->aligned_width + me_sb_size - 1) / me_sb_size;
    const uint32_t me_pic_height_in_sb = (pcs->ppcs->aligned_height + me_sb_size - 1) / me_sb_size;
    const uint32_t me_sb_x             = (ctx->sb_origin_x / me_sb_size);
    const uint32_t me_sb_y             = (ctx->sb_origin_y / me_sb_size);

    const uint32_t sb_size    = block_size_wide[svt_aom_get_frame_sb_bsize(pcs->scs, pcs->slice_type)];
    const uint32_t b64_per_sb = MAX(sb_size / me_sb_size, 1);

    const uint32_t end_x = MIN(me_sb_x + b64_per_sb, me_pic_width_in_sb);
    const uint32_t end_y = MIN(me_sb_y + b64_per_sb, me_pic_height_in_sb);

    uint64_t dist_64 = 0, dist_32 = 0, dist_16 = 0, dist_8 = 0;
    uint32_t me_8x8_cost_variance = 0;
    int      count                = 0;
    for (uint32_t y = me_sb_y; y < end_y; y++) {
        for (uint32_t x = me_sb_x; x < end_x; x++) {
            const uint32_t me_sb_addr = x + y * me_pic_width_in_sb;
            dist_64 += pcs->ppcs->me_64x64_distortion[me_sb_addr];
            dist_32 += pcs->ppcs->me_32x32_distortion[me_sb_addr];
            dist_16 += pcs->ppcs->me_16x16_distortion[me_sb_addr];
            dist_8 += pcs->ppcs->me_8x8_distortion[me_sb_addr];
            me_8x8_cost_variance = MAX(me_8x8_cost_variance, pcs->ppcs->me_8x8_cost_variance[me_sb_addr]);
            count++;
        }
    }
    assert(count > 0);

    *me_64x64_dist   = (uint32_t)(dist_64 / count);
    *me_32x32_dist   = (uint32_t)(dist_32 / count);
    *me_16x16_dist   = (uint32_t)(dist_16 / count);
    *me_8x8_dist     = (uint32_t)(dist_8 / count);
    *me_8x8_cost_var = me_8x8_cost_variance;
}

// use this function to set the enable_me_8x8 level
uint8_t svt_aom_get_enable_me_8x8(EncMode enc_mode, ResolutionRange input_resolution, const bool rtc_tune,
                                  const bool flat_rtc_tune) {
    uint8_t enable_me_8x8 = 0;
    if (enc_mode <= ENC_M6) {
        enable_me_8x8 = 1;
    } else if ((!rtc_tune && enc_mode <= ENC_M8) || (rtc_tune && !flat_rtc_tune && enc_mode <= ENC_M10) ||
               (rtc_tune && flat_rtc_tune && enc_mode <= ENC_M9)) {
        if (input_resolution <= INPUT_SIZE_720p_RANGE) {
            enable_me_8x8 = 1;
        } else {
            enable_me_8x8 = 0;
        }
    } else {
        enable_me_8x8 = 0;
    }

    return enable_me_8x8;
}

uint8_t svt_aom_get_enable_me_16x16(EncMode enc_mode) {
    UNUSED(enc_mode);
    uint8_t enable_me_16x16 = 1;
    return enable_me_16x16;
}

uint8_t svt_aom_get_gm_core_level(EncMode enc_mode) {
    uint8_t gm_level = 0;
    if (enc_mode <= ENC_MRVS) {
        gm_level = 3;
    } else {
        gm_level = 0;
    }
    return gm_level;
}

uint8_t svt_aom_derive_gm_level(PictureParentControlSet* pcs, bool resize_off) {
    uint8_t       gm_level  = 0;
    const EncMode enc_mode  = pcs->enc_mode;
    const uint8_t is_islice = pcs->slice_type == I_SLICE;

    // disable global motion when reference scaling enabled,
    // even if current pic is not scaled, because its reference
    // pics might be scaled in different size
    if (!is_islice && resize_off && pcs->av2_cm->seq_params.enable_global_motion) {
        gm_level = svt_aom_get_gm_core_level(enc_mode);
    }
    return gm_level;
}

/************************************************
 * Set ME/HME Params from Config
 ************************************************/
/************************************************
 * Set HME Search area parameters
 ************************************************/
static void set_hme_search_params(PictureParentControlSet* pcs, MeContext* me_ctx, ResolutionRange input_resolution) {
    const bool rtc_tune = pcs->scs->static_config.rtc;
    // Set number of HME level 0 search regions to use
    me_ctx->num_hme_sa_w = 2;
    me_ctx->num_hme_sa_h = 2;
    // Set HME level 0 min and max search areas
    if (pcs->enc_mode <= ENC_M2) {
        if (input_resolution < INPUT_SIZE_4K_RANGE) {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){32, 32};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
        } else {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){240, 240};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){480, 480};
        }
    } else if (pcs->enc_mode <= ENC_M5) {
        me_ctx->hme_l0_sa.sa_min = (SearchArea){32, 32};
        me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
    } else if (pcs->enc_mode <= ENC_M6) {
        me_ctx->hme_l0_sa.sa_min = (SearchArea){32, 32};
        me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
    } else if (!rtc_tune && pcs->enc_mode <= ENC_M7) {
        if (input_resolution >= INPUT_SIZE_4K_RANGE) {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){32, 32};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
        } else {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){16, 16};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
        }
    } else if (pcs->enc_mode <= ENC_M8) {
        me_ctx->hme_l0_sa.sa_min = (SearchArea){16, 16};
        me_ctx->hme_l0_sa.sa_max = (SearchArea){192, 192};
    } else {
        if (input_resolution < INPUT_SIZE_4K_RANGE) {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){8, 8};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){96, 96};
        } else {
            me_ctx->hme_l0_sa.sa_min = (SearchArea){16, 16};
            me_ctx->hme_l0_sa.sa_max = (SearchArea){96, 96};
        }
    }
    // Modulate the HME search-area using qp
    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.hme_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            pcs->scs->static_config.qp,
                                            pcs->scs->static_config.encoder_bit_depth);
    me_ctx->hme_l0_sa.sa_min.width  = MAX(8,
                                          DIVIDE_AND_ROUND(me_ctx->hme_l0_sa.sa_min.width * q_weight, q_weight_denom));
    me_ctx->hme_l0_sa.sa_min.height = MAX(8,
                                          DIVIDE_AND_ROUND(me_ctx->hme_l0_sa.sa_min.height * q_weight, q_weight_denom));
    me_ctx->hme_l0_sa.sa_max.width  = MAX(96,
                                          DIVIDE_AND_ROUND(me_ctx->hme_l0_sa.sa_max.width * q_weight, q_weight_denom));
    me_ctx->hme_l0_sa.sa_max.height = MAX(96,
                                          DIVIDE_AND_ROUND(me_ctx->hme_l0_sa.sa_max.height * q_weight, q_weight_denom));
    // Set the HME Level 1 and Level 2 refinement areas
    if (pcs->enc_mode <= ENC_MR) {
        me_ctx->hme_l1_sa = (SearchArea){16, 16};
        me_ctx->hme_l2_sa = (SearchArea){16, 16};
    } else {
        me_ctx->hme_l1_sa = (SearchArea){8, 3};
        me_ctx->hme_l2_sa = (SearchArea){8, 3};
    }
}

/************************************************
 * Set ME Search area parameters
 ************************************************/
static void set_me_search_params(SequenceControlSet* scs, PictureParentControlSet* pcs, MeContext* me_ctx,
                                 ResolutionRange input_resolution) {
    const EncMode enc_mode = pcs->enc_mode;
    const bool    rtc_tune = scs->static_config.rtc;
    // Set the min and max ME search area
    if (rtc_tune) {
        if ((!scs->use_flat_ipp && enc_mode <= ENC_M9) || (scs->use_flat_ipp && enc_mode <= ENC_M10)) {
            if (input_resolution < INPUT_SIZE_1080p_RANGE) {
                me_ctx->me_sa.sa_min = (SearchArea){24, 16};
                me_ctx->me_sa.sa_max = (SearchArea){32, 16};
            } else {
                me_ctx->me_sa.sa_min = (SearchArea){16, 9};
                me_ctx->me_sa.sa_max = (SearchArea){16, 9};
            }
        } else if (!scs->use_flat_ipp && enc_mode <= ENC_M10) {
            if (input_resolution < INPUT_SIZE_1080p_RANGE) {
                me_ctx->me_sa.sa_min = (SearchArea){12, 4};
                me_ctx->me_sa.sa_max = (SearchArea){16, 9};
            } else {
                me_ctx->me_sa.sa_min = (SearchArea){16, 9};
                me_ctx->me_sa.sa_max = (SearchArea){16, 9};
            }
        } else if ((scs->use_flat_ipp && enc_mode <= ENC_M11) || (!scs->use_flat_ipp && enc_mode <= ENC_M10)) {
            if (input_resolution < INPUT_SIZE_720p_RANGE) {
                me_ctx->me_sa.sa_min = (SearchArea){12, 4};
                me_ctx->me_sa.sa_max = (SearchArea){16, 9};
            } else if (input_resolution < INPUT_SIZE_1080p_RANGE) {
                me_ctx->me_sa.sa_min = (SearchArea){12, 1};
                me_ctx->me_sa.sa_max = (SearchArea){16, 7};
            } else if (input_resolution < INPUT_SIZE_4K_RANGE) {
                me_ctx->me_sa.sa_min = (SearchArea){8, 1};
                me_ctx->me_sa.sa_max = (SearchArea){8, 7};
            } else {
                me_ctx->me_sa.sa_min = (SearchArea){8, 1};
                me_ctx->me_sa.sa_max = (SearchArea){8, 1};
            }
        } else {
            me_ctx->me_sa.sa_min = (SearchArea){8, 1};
            me_ctx->me_sa.sa_max = (SearchArea){8, 1};
        }
    } else if (enc_mode <= ENC_MRVS) {
        me_ctx->me_sa.sa_min = (SearchArea){96, 96};
        me_ctx->me_sa.sa_max = (SearchArea){256, 256};
    } else if (enc_mode <= ENC_M1) {
        me_ctx->me_sa.sa_min = (SearchArea){84, 84};
        me_ctx->me_sa.sa_max = (SearchArea){224, 224};
    } else if (enc_mode <= ENC_M5) {
        me_ctx->me_sa.sa_min = (SearchArea){24, 24};
        me_ctx->me_sa.sa_max = (SearchArea){88, 88};
    } else if (enc_mode <= ENC_M6) {
        me_ctx->me_sa.sa_min = (SearchArea){24, 12};
        me_ctx->me_sa.sa_max = (SearchArea){48, 32};
    } else if (enc_mode <= ENC_M7) {
        me_ctx->me_sa.sa_min = (SearchArea){24, 9};
        me_ctx->me_sa.sa_max = (SearchArea){24, 12};
    } else if (enc_mode <= ENC_M8) {
        me_ctx->me_sa.sa_min = (SearchArea){16, 6};
        me_ctx->me_sa.sa_max = (SearchArea){24, 12};
    } else if (enc_mode <= ENC_M11) {
        if (input_resolution < INPUT_SIZE_720p_RANGE) {
            me_ctx->me_sa.sa_min = (SearchArea){12, 4};
            me_ctx->me_sa.sa_max = (SearchArea){16, 9};
        } else if (input_resolution < INPUT_SIZE_1080p_RANGE) {
            me_ctx->me_sa.sa_min = (SearchArea){12, 1};
            me_ctx->me_sa.sa_max = (SearchArea){16, 7};
        } else if (input_resolution < INPUT_SIZE_4K_RANGE) {
            me_ctx->me_sa.sa_min = (SearchArea){8, 1};
            me_ctx->me_sa.sa_max = (SearchArea){8, 7};
        } else {
            me_ctx->me_sa.sa_min = (SearchArea){8, 1};
            me_ctx->me_sa.sa_max = (SearchArea){8, 1};
        }
    } else {
        me_ctx->me_sa.sa_min = (SearchArea){8, 1};
        me_ctx->me_sa.sa_max = (SearchArea){8, 1};
    }
    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(scs->qp_based_th_scaling_ctrls.me_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            scs->static_config.qp,
                                            scs->static_config.encoder_bit_depth);
    me_ctx->me_sa.sa_min.width  = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_min.width * q_weight, q_weight_denom));
    me_ctx->me_sa.sa_min.height = MAX(3, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_min.height * q_weight, q_weight_denom));
    me_ctx->me_sa.sa_max.width  = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_max.width * q_weight, q_weight_denom));
    me_ctx->me_sa.sa_max.height = MAX(3, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_max.height * q_weight, q_weight_denom));
}

static void svt_aom_set_me_hme_ref_prune_ctrls(MeContext* me_ctx, uint8_t prune_level) {
    MeHmeRefPruneCtrls* me_hme_prune_ctrls = &me_ctx->me_hme_prune_ctrls;

    switch (prune_level) {
    case 0:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 0;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = (uint16_t)~0;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = (uint16_t)~0;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;
    case 1:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 80;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = (uint16_t)~0;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;
    case 2:

        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 50;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = (uint16_t)~0;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;

    case 3:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 30;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = (uint16_t)~0;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;
    case 4:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 15;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = 60;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;

    case 5:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 5;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = 60;

        me_hme_prune_ctrls->zz_sad_th    = 0;
        me_hme_prune_ctrls->zz_sad_pct   = 0;
        me_hme_prune_ctrls->phme_sad_th  = 0;
        me_hme_prune_ctrls->phme_sad_pct = 0;
        break;
    case 6:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 5;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = 60;

        me_hme_prune_ctrls->zz_sad_th    = 20 * 64 * 64;
        me_hme_prune_ctrls->zz_sad_pct   = 5;
        me_hme_prune_ctrls->phme_sad_th  = 10 * 64 * 64;
        me_hme_prune_ctrls->phme_sad_pct = 5;
        break;
    case 7:
        me_hme_prune_ctrls->enable_me_hme_ref_pruning               = 1;
        me_hme_prune_ctrls->prune_ref_if_hme_sad_dev_bigger_than_th = 5;
        me_hme_prune_ctrls->prune_ref_if_me_sad_dev_bigger_than_th  = 40;

        me_hme_prune_ctrls->zz_sad_th    = 40 * 64 * 64;
        me_hme_prune_ctrls->zz_sad_pct   = 5;
        me_hme_prune_ctrls->phme_sad_th  = 20 * 64 * 64;
        me_hme_prune_ctrls->phme_sad_pct = 5;
        break;
    default:
        assert(0);
        break;
    }
}

static void svt_aom_set_mv_based_sa_ctrls(MeContext* me_ctx, uint8_t mv_sa_adj_level) {
    MvBasedSearchAdj* mv_sa_adj_ctrls = &me_ctx->mv_based_sa_adj;

    switch (mv_sa_adj_level) {
    case 0:
        mv_sa_adj_ctrls->enabled = 0;
        break;
    case 1:
        mv_sa_adj_ctrls->enabled          = 1;
        mv_sa_adj_ctrls->nearest_ref_only = 0;
        mv_sa_adj_ctrls->mv_size_th       = 25;
        mv_sa_adj_ctrls->sa_multiplier    = 2;
        break;
    case 2:
        mv_sa_adj_ctrls->enabled          = 1;
        mv_sa_adj_ctrls->nearest_ref_only = 1;
        mv_sa_adj_ctrls->mv_size_th       = 25;
        mv_sa_adj_ctrls->sa_multiplier    = 2;
        break;
    default:
        assert(0);
        break;
    }
}

static void svt_aom_set_me_sr_adjustment_ctrls(MeContext* me_ctx, uint8_t sr_adjustment_level) {
    MeSrCtrls* me_sr_adjustment_ctrls = &me_ctx->me_sr_adjustment_ctrls;

    switch (sr_adjustment_level) {
    case 0:
        me_sr_adjustment_ctrls->enable_me_sr_adjustment = 0;
        break;
    case 1:
        me_sr_adjustment_ctrls->enable_me_sr_adjustment              = 1;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_mv_length_th   = 4;
        me_sr_adjustment_ctrls->stationary_hme_sad_abs_th            = 12000;
        me_sr_adjustment_ctrls->stationary_me_sr_divisor             = 8;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th = 6000;
        me_sr_adjustment_ctrls->me_sr_divisor_for_low_hme_sad        = 8;
        me_sr_adjustment_ctrls->distance_based_hme_resizing          = 0;
        break;
    case 2:
        me_sr_adjustment_ctrls->enable_me_sr_adjustment              = 1;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_mv_length_th   = 4;
        me_sr_adjustment_ctrls->stationary_hme_sad_abs_th            = 12000;
        me_sr_adjustment_ctrls->stationary_me_sr_divisor             = 8;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th = 6000;
        me_sr_adjustment_ctrls->me_sr_divisor_for_low_hme_sad        = 8;
        me_sr_adjustment_ctrls->distance_based_hme_resizing          = 1;
        break;
    case 3:
        me_sr_adjustment_ctrls->enable_me_sr_adjustment              = 1;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_mv_length_th   = 4;
        me_sr_adjustment_ctrls->stationary_hme_sad_abs_th            = 12000;
        me_sr_adjustment_ctrls->stationary_me_sr_divisor             = 8;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th = 12000;
        me_sr_adjustment_ctrls->me_sr_divisor_for_low_hme_sad        = 8;
        me_sr_adjustment_ctrls->distance_based_hme_resizing          = 1;
        break;
    case 4:
        me_sr_adjustment_ctrls->enable_me_sr_adjustment              = 2;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_mv_length_th   = 16;
        me_sr_adjustment_ctrls->stationary_hme_sad_abs_th            = 20000;
        me_sr_adjustment_ctrls->stationary_me_sr_divisor             = 8;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th = 20000;
        me_sr_adjustment_ctrls->me_sr_divisor_for_low_hme_sad        = 8;
        me_sr_adjustment_ctrls->distance_based_hme_resizing          = 1;
        break;

    case 5:

        me_sr_adjustment_ctrls->enable_me_sr_adjustment              = 2;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_mv_length_th   = 20;
        me_sr_adjustment_ctrls->stationary_hme_sad_abs_th            = 24000;
        me_sr_adjustment_ctrls->stationary_me_sr_divisor             = 8;
        me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th = 24000;
        me_sr_adjustment_ctrls->me_sr_divisor_for_low_hme_sad        = 8;
        me_sr_adjustment_ctrls->distance_based_hme_resizing          = 1;

        break;

    default:
        assert(0);
        break;
    }
    if (me_ctx->enable_hme_level2_flag == 0) {
        if (me_ctx->enable_hme_level1_flag == 1) {
            me_sr_adjustment_ctrls->stationary_hme_sad_abs_th = me_sr_adjustment_ctrls->stationary_hme_sad_abs_th / 4;
            me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th =
                me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th / 4;
        } else {
            me_sr_adjustment_ctrls->stationary_hme_sad_abs_th = me_sr_adjustment_ctrls->stationary_hme_sad_abs_th / 16;
            me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th =
                me_sr_adjustment_ctrls->reduce_me_sr_based_on_hme_sad_abs_th / 16;
        }
    }
}

static void svt_aom_set_me_8x8_var_ctrls(MeContext* me_ctx, uint8_t level) {
    Me8x8VarCtrls* me_8x8_var_ctrls = &me_ctx->me_8x8_var_ctrls;

    switch (level) {
    case 0:
        me_8x8_var_ctrls->enabled = 0;
        break;
    case 1:
        me_8x8_var_ctrls->enabled        = 1;
        me_8x8_var_ctrls->me_sr_div4_th  = 0;
        me_8x8_var_ctrls->me_sr_div2_th  = 0;
        me_8x8_var_ctrls->me_sr_mult2_th = 900000;
        break;
    case 2:
        me_8x8_var_ctrls->enabled        = 1;
        me_8x8_var_ctrls->me_sr_div4_th  = 80000;
        me_8x8_var_ctrls->me_sr_div2_th  = 150000;
        me_8x8_var_ctrls->me_sr_mult2_th = (uint32_t)~0;
        break;
    default:
        assert(0);
    }
}

/*configure PreHme control*/
static void svt_aom_set_prehme_ctrls(MeContext* me_ctx, uint8_t level) {
    PreHmeCtrls* ctrl = &me_ctx->prehme_ctrl;

    switch (level) {
    case 0:
        ctrl->enable = 0;
        break;
    case 1:
        ctrl->enable = 1;
        // vertical shape search region
        ctrl->prehme_sa_cfg[0].sa_min = (SearchArea){8, 144};
        ctrl->prehme_sa_cfg[0].sa_max = (SearchArea){8, 496};
        // horizontal shape search region
        ctrl->prehme_sa_cfg[1].sa_min = (SearchArea){144, 3};
        ctrl->prehme_sa_cfg[1].sa_max = (SearchArea){496, 3};
        ctrl->skip_search_line        = 0;
        break;
    case 2:
        ctrl->enable = 1;
        // vertical shape search region
        ctrl->prehme_sa_cfg[0].sa_min = (SearchArea){8, 100};
        ctrl->prehme_sa_cfg[0].sa_max = (SearchArea){8, 400};
        // horizontal shape search region
        ctrl->prehme_sa_cfg[1].sa_min = (SearchArea){96, 3};
        ctrl->prehme_sa_cfg[1].sa_max = (SearchArea){384, 3};
        ctrl->skip_search_line        = 0;
        break;
    case 3:
        ctrl->enable = 1;
        // vertical shape search region
        ctrl->prehme_sa_cfg[0].sa_min = (SearchArea){8, 100};
        ctrl->prehme_sa_cfg[0].sa_max = (SearchArea){8, 350};
        // horizontal shape search region
        ctrl->prehme_sa_cfg[1].sa_min = (SearchArea){32, 7};
        ctrl->prehme_sa_cfg[1].sa_max = (SearchArea){128, 7};
        ctrl->skip_search_line        = 1;
        break;
    default:
        assert(0);
        break;
    }
}

/************************************************
 * Set ME/HME Params for Altref Temporal Filtering
 ************************************************/
static void tf_set_me_hme_params_oq(MeContext* me_ctx, PictureParentControlSet* pcs) {
    switch (pcs->tf_ctrls.hme_me_level) {
    case 0:
        me_ctx->num_hme_sa_w                = 2;
        me_ctx->num_hme_sa_h                = 2;
        me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){30, 30};
        me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){60, 60};
        me_ctx->hme_l1_sa                   = (SearchArea){16, 16};
        me_ctx->hme_l2_sa                   = (SearchArea){16, 16};
        me_ctx->me_sa.sa_min                = (SearchArea){60, 60};
        me_ctx->me_sa.sa_max                = (SearchArea){120, 120};
        break;

    case 1:
        me_ctx->num_hme_sa_w                = 2;
        me_ctx->num_hme_sa_h                = 2;
        me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){16, 16};
        me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){32, 32};
        me_ctx->hme_l1_sa                   = (SearchArea){16, 16};
        me_ctx->hme_l2_sa                   = (SearchArea){16, 16};
        me_ctx->me_sa.sa_min                = (SearchArea){16, 16};
        me_ctx->me_sa.sa_max                = (SearchArea){32, 32};
        break;

    case 2:
        me_ctx->num_hme_sa_w = 2;
        me_ctx->num_hme_sa_h = 2;
        if (pcs->scs->input_resolution <= INPUT_SIZE_360p_RANGE) {
            me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){8, 8};
            me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){8, 8};
            me_ctx->hme_l1_sa                   = (SearchArea){8, 8};
        } else if (pcs->scs->input_resolution <= INPUT_SIZE_480p_RANGE) {
            me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){8, 8};
            me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){16, 16};
            me_ctx->hme_l1_sa                   = (SearchArea){8, 8};
        } else {
            me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){16, 16};
            me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){32, 32};
            me_ctx->hme_l1_sa                   = (SearchArea){16, 16};
        }
        me_ctx->hme_l2_sa    = (SearchArea){16, 16};
        me_ctx->me_sa.sa_min = (SearchArea){8, 8};
        me_ctx->me_sa.sa_max = (SearchArea){8, 8};
        break;
    case 3:
        me_ctx->num_hme_sa_w                = 2;
        me_ctx->num_hme_sa_h                = 2;
        me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){8, 8};
        me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){8, 8};
        me_ctx->hme_l1_sa                   = (SearchArea){8, 8};
        me_ctx->hme_l2_sa                   = (SearchArea){8, 8};
        me_ctx->me_sa.sa_min                = (SearchArea){8, 8};
        me_ctx->me_sa.sa_max                = (SearchArea){8, 8};
        break;
    case 4:
        me_ctx->num_hme_sa_w                = 2;
        me_ctx->num_hme_sa_h                = 2;
        me_ctx->hme_l0_sa_default_tf.sa_min = (SearchArea){4, 4};
        me_ctx->hme_l0_sa_default_tf.sa_max = (SearchArea){4, 4};
        me_ctx->hme_l1_sa                   = (SearchArea){8, 8};
        me_ctx->hme_l2_sa                   = (SearchArea){8, 8};
        me_ctx->me_sa.sa_min                = (SearchArea){8, 8};
        me_ctx->me_sa.sa_max                = (SearchArea){8, 8};
        break;

    default:
        assert(0);
        break;
    }

    // Modulate the ME search-area using qp
    if (pcs->tf_ctrls.qp_opt) {
        uint32_t q_weight, q_weight_denom;
        svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.tf_me_qp_based_th_scaling,
                                                &q_weight,
                                                &q_weight_denom,
                                                pcs->scs->static_config.qp,
                                                pcs->scs->static_config.encoder_bit_depth);
        me_ctx->me_sa.sa_min.width  = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_min.width * q_weight, q_weight_denom));
        me_ctx->me_sa.sa_min.height = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_min.height * q_weight, q_weight_denom));
        me_ctx->me_sa.sa_max.width  = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_max.width * q_weight, q_weight_denom));
        me_ctx->me_sa.sa_max.height = MAX(8, DIVIDE_AND_ROUND(me_ctx->me_sa.sa_max.height * q_weight, q_weight_denom));
    }
};

/******************************************************
* Derive ME Settings for OQ
  Input   : encoder mode and tune
  Output  : ME Kernel signal(s)
******************************************************/
void svt_aom_sig_deriv_me(SequenceControlSet* scs, PictureParentControlSet* pcs, MeContext* me_ctx) {
    EncMode         enc_mode         = pcs->enc_mode;
    const uint8_t   sc_class1        = pcs->sc_class1;
    ResolutionRange input_resolution = scs->input_resolution;
    const bool      rtc_tune         = scs->static_config.rtc;
    const bool      is_base          = pcs->temporal_layer_index == 0;
    const bool      flat_rtc         = rtc_tune && scs->use_flat_ipp;
    // Set ME search area
    set_me_search_params(scs, pcs, me_ctx, input_resolution);

    // Set HME search area
    set_hme_search_params(pcs, me_ctx, input_resolution);

    // Set HME flags
    me_ctx->enable_hme_flag        = pcs->enable_hme_flag;
    me_ctx->enable_hme_level0_flag = pcs->enable_hme_level0_flag;
    me_ctx->enable_hme_level1_flag = pcs->enable_hme_level1_flag;
    me_ctx->enable_hme_level2_flag = pcs->enable_hme_level2_flag;
    // HME Search Method
    me_ctx->hme_search_method = SUB_SAD_SEARCH;
    me_ctx->me_search_method  = SUB_SAD_SEARCH;

    me_ctx->reduce_hme_l0_sr_th_min = 0;
    me_ctx->reduce_hme_l0_sr_th_max = 0;
    // Set pre-hme level
    uint8_t prehme_level = 0;
    if (flat_rtc) {
        if (enc_mode <= ENC_M8) {
            prehme_level = 2;
        } else if (enc_mode <= ENC_M11) {
            prehme_level = 3;
        } else {
            prehme_level = 0;
        }
    } else if (rtc_tune) {
        if (enc_mode <= ENC_M8) {
            prehme_level = 2;
        } else if (enc_mode <= ENC_M10) {
            prehme_level = 3;
        } else {
            prehme_level = 0;
        }
    } else {
        if (enc_mode <= ENC_M7) {
            prehme_level = 2;
        } else if (enc_mode <= ENC_M11) {
            prehme_level = 3;
        } else {
            prehme_level = 0;
        }
    }
    if (pcs->enable_hme_level1_flag == 0) {
        prehme_level = 0;
    }

    svt_aom_set_prehme_ctrls(me_ctx, prehme_level);

    // Set hme/me based reference pruning level
    uint8_t me_ref_prune_level = 0;
    if (enc_mode <= ENC_MRVS) {
        me_ref_prune_level = 0;
    } else if (enc_mode <= ENC_M3 || (sc_class1 && enc_mode <= ENC_M4)) {
        me_ref_prune_level = is_base ? 0 : 4;
    } else if (sc_class1 && enc_mode <= ENC_M5) {
        me_ref_prune_level = is_base ? 1 : 5;
    } else if ((!rtc_tune && enc_mode <= ENC_M8) || (!scs->use_flat_ipp && rtc_tune && enc_mode <= ENC_M7) ||
               (scs->use_flat_ipp && rtc_tune && enc_mode <= ENC_M6)) {
        me_ref_prune_level = is_base ? 1 : 7;
    } else {
        me_ref_prune_level = 7;
    }

    svt_aom_set_me_hme_ref_prune_ctrls(me_ctx, me_ref_prune_level);

    // Set hme-based me sr adjustment level
    uint8_t me_sr_adj_lvl = 0;
    if (enc_mode <= ENC_MRS) {
        me_sr_adj_lvl = 1;
    } else {
        me_sr_adj_lvl = 3;
    }
    svt_aom_set_me_sr_adjustment_ctrls(me_ctx, me_sr_adj_lvl);

    uint8_t mv_sa_adj_level = 0;
    if (enc_mode <= ENC_M5) {
        mv_sa_adj_level = 2;
    } else {
        mv_sa_adj_level = 0;
    }
    svt_aom_set_mv_based_sa_ctrls(me_ctx, mv_sa_adj_level);

    uint8_t me_8x8_var_lvl = 2;
    svt_aom_set_me_8x8_var_ctrls(me_ctx, me_8x8_var_lvl);

    bool me_mv_cost;
    if (enc_mode <= ENC_M0) {
        me_mv_cost = true;
    } else {
        me_mv_cost = false;
    }
    me_ctx->me_mv_sad_per_bit = me_mv_cost
        ? (uint16_t)svt_aom_get_sad_per_bit(
              normalize_qindex_to_8bit(scs->static_config.qp, scs->static_config.encoder_bit_depth), 0)
        : 0;
    if (sc_class1) {
        if (enc_mode <= ENC_M5) {
            me_ctx->prune_me_candidates_th = 0;
        } else {
            me_ctx->prune_me_candidates_th = 65;
        }
    } else {
        if (enc_mode <= ENC_M3) {
            me_ctx->prune_me_candidates_th = 0;
        } else if (enc_mode <= ENC_M4) {
            me_ctx->prune_me_candidates_th = is_base ? 0 : 65;
        } else {
            me_ctx->prune_me_candidates_th = 65;
        }
    }

    if (sc_class1) {
        if (enc_mode <= ENC_M3) {
            me_ctx->sc_class_me_boost = 1;
        } else if (enc_mode <= ENC_M6) {
            me_ctx->sc_class_me_boost = 2;
        } else {
            me_ctx->sc_class_me_boost = 0;
        }
    } else {
        me_ctx->sc_class_me_boost = 0;
    }
    if (enc_mode <= ENC_M4) {
        me_ctx->me_early_exit_th = 0;
    } else if ((!rtc_tune && enc_mode <= ENC_M10) || (rtc_tune && !scs->use_flat_ipp && enc_mode <= ENC_M9) ||
               (rtc_tune && scs->use_flat_ipp && enc_mode <= ENC_M10)) {
        me_ctx->me_early_exit_th = BLOCK_SIZE_64 * BLOCK_SIZE_64 * 8;
    } else {
        me_ctx->me_early_exit_th = BLOCK_SIZE_64 * BLOCK_SIZE_64 * 12;
    }

    me_ctx->me_safe_limit_zz_th = scs->mrp_ctrls.safe_limit_nref == 1 ? scs->mrp_ctrls.safe_limit_zz_th : 0;

#if OPT_ME_STATIC_B64
    // Complete ME bypass for static 64x64 blocks: if ref0 zero-MV SAD < threshold,
    // skip all HME + integer ME, set all MVs to (0,0), approximate sub-block SADs.
    // Unlike me_early_exit_th which only shrinks search range per-reference.
    // Non-RTC (M0/M1 random access included) gets 0, i.e. the bypass never fires.
    me_ctx->me_static_b64_th = rtc_tune ? BLOCK_SIZE_64 * BLOCK_SIZE_64 : 0;
#endif

    me_ctx->prev_me_stage_based_exit_th = 0;
};

/******************************************************
* Derive ME Settings for OQ for Altref Temporal Filtering
  Input   : encoder mode and tune
  Output  : ME Kernel signal(s)
******************************************************/
void svt_aom_sig_deriv_me_tf(PictureParentControlSet* pcs, MeContext* me_ctx) {
    // Set ME/HME search regions
    tf_set_me_hme_params_oq(me_ctx, pcs);
    // Set HME flags
    me_ctx->enable_hme_flag        = pcs->tf_enable_hme_flag;
    me_ctx->enable_hme_level0_flag = pcs->tf_enable_hme_level0_flag;
    me_ctx->enable_hme_level1_flag = pcs->tf_enable_hme_level1_flag;
    me_ctx->enable_hme_level2_flag = pcs->tf_enable_hme_level2_flag;
    if (pcs->tf_ctrls.hme_me_level <= 2) {
        // HME Search Method
        me_ctx->hme_search_method = FULL_SAD_SEARCH;
        // ME Search Method
        me_ctx->me_search_method = FULL_SAD_SEARCH;
    } else {
        // HME Search Method
        me_ctx->hme_search_method = SUB_SAD_SEARCH;
        // ME Search Method
        me_ctx->me_search_method = SUB_SAD_SEARCH;
    }

    uint8_t prehme_level = 0;
    svt_aom_set_prehme_ctrls(me_ctx, prehme_level);

    // Set hme/me based reference pruning level
    // Ref pruning is disallowed for TF in motion_estimate_sb()
    svt_aom_set_me_hme_ref_prune_ctrls(me_ctx, 0);

    // Set hme-based me sr adjustment level
    // ME SR adjustment is disallowed for TF in motion_estimate_sb()
    svt_aom_set_me_sr_adjustment_ctrls(me_ctx, 0);

    svt_aom_set_mv_based_sa_ctrls(me_ctx, 0);

    svt_aom_set_me_8x8_var_ctrls(me_ctx, 0);

    me_ctx->me_mv_sad_per_bit = 0;

    me_ctx->sc_class_me_boost           = 0;
    me_ctx->me_early_exit_th            = pcs->tf_ctrls.hme_me_level <= 1 ? 0 : BLOCK_SIZE_64 * BLOCK_SIZE_64 * 4;
    me_ctx->me_safe_limit_zz_th         = 0;
    me_ctx->reduce_hme_l0_sr_th_min     = 0;
    me_ctx->reduce_hme_l0_sr_th_max     = 0;
    me_ctx->prev_me_stage_based_exit_th = pcs->tf_ctrls.hme_me_level <= 1 ? 0 : BLOCK_SIZE_64 * BLOCK_SIZE_64 * 4;
};

static void set_cdef_search_controls(PictureParentControlSet* pcs, uint8_t cdef_search_level) {
    CdefSearchControls* cdef_ctrls = &pcs->cdef_search_ctrls;
    // 0 = off, 1 = full search, 2-3 = fast searches. --enable-cdef / cdef_level selects these levels directly.
    switch (cdef_search_level) {
    case 0: // OFF
        cdef_ctrls->enabled               = 0;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->ref_strength_cands    = false;
        cdef_ctrls->sec0_only             = false;
        cdef_ctrls->best_ref_fs           = false;
        break;
    case 1: // full search, no shortcuts
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FULL_SEARCH;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = false;
        cdef_ctrls->sec0_only             = false;
        cdef_ctrls->best_ref_fs           = false;
        break;
    case 2:
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL1;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = false;
        cdef_ctrls->sec0_only             = false;
        cdef_ctrls->best_ref_fs           = false;
        break;
    case 3:
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL3;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = false;
        cdef_ctrls->sec0_only             = false;
        cdef_ctrls->best_ref_fs           = false;
        break;
    case 4:
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL3;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = true;
        cdef_ctrls->sec0_only             = false;
        cdef_ctrls->best_ref_fs           = false;
        break;
    case 5:
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL3;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = false;
        cdef_ctrls->sec0_only             = true;
        cdef_ctrls->best_ref_fs           = true;
        break;
    case 6:
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL3;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 0;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = true;
        cdef_ctrls->sec0_only             = true;
        cdef_ctrls->best_ref_fs           = true;
        break;
    case 7: // level 6 + CDEF off when most of the nearest references is skip
        cdef_ctrls->enabled               = 1;
        cdef_ctrls->cdef_pick_method      = CDEF_FAST_SEARCH_LVL3;
        cdef_ctrls->use_reference_cdef_fs = 0;
        cdef_ctrls->use_skip_detector     = 1;
        cdef_ctrls->use_qp_strength       = false;
        cdef_ctrls->ref_strength_cands    = true;
        cdef_ctrls->sec0_only             = true;
        cdef_ctrls->best_ref_fs           = true;
        break;
    default:
        assert(0);
        break;
    }
}

static void set_cdef_recon_controls(PictureParentControlSet* pcs, uint8_t cdef_recon_level) {
    CdefReconControls* cdef_ctrls = &pcs->cdef_recon_ctrls;
    switch (cdef_recon_level) {
    case 0: // OFF
        cdef_ctrls->zero_filter_strength_lvl = 0;
        break;
    case 1:
        cdef_ctrls->zero_filter_strength_lvl = 2;
        break;
    case 2:
        cdef_ctrls->zero_filter_strength_lvl = 3;
        break;
    case 3: // level 2 with 2x the ME-distortion thresholds
    default: // the all intra and rtc level tables can go above 3; use the strongest defined level
        cdef_ctrls->zero_filter_strength_lvl = 4;
        break;
    }
}

static void svt_aom_set_wn_filter_ctrls(PictureParentControlSet* ppcs, uint8_t wn_filter_lvl) {
    WnFilterCtrls* ctrls = &ppcs->wn_filter_ctrls;

    switch (wn_filter_lvl) {
    case 0:
        ctrls->enabled                            = 0; // WN off
        ctrls->avm_search_chroma                  = 0;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 0;
        ctrls->avm_reduce_ru_size_by_pyr          = 0;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 0;
        ctrls->avm_fast_frame_filter_opt          = 0;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 1:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 1;
        ctrls->avm_forced_ru_size                 = 0;
        ctrls->avm_reduce_ru_size_by_pyr          = 0;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 0;
        ctrls->avm_fast_frame_filter_opt          = 0;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 2:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 0;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 3:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 128;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 4:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 5:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 1;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 0;
        break;
    case 6:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 3;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 1;
        break;
    case 7:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 3;
        ctrls->avm_use_ref_frame_filters          = 1;
        ctrls->avm_chroma_base_only               = 1;
        ctrls->avm_stat_merge_eval                = 1;
        ctrls->avm_stat_class_search              = 1;
        break;
    case 8:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 0;
        ctrls->skip_top_layers                    = 0;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 1;
        break;
    case 9:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 1;
        ctrls->avm_use_ref_frame_filters          = 0;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 0;
        ctrls->avm_stat_class_search              = 1;
        break;
    case 10:
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 1;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 4;
        ctrls->avm_use_ref_frame_filters          = 1;
        ctrls->avm_chroma_base_only               = 1;
        ctrls->avm_stat_merge_eval                = 1;
        ctrls->avm_stat_class_search              = 1;
        break;
    case 11: // level 10 without chroma restoration (no wiener_uv in the decoder)
        ctrls->enabled                            = 1;
        ctrls->avm_search_chroma                  = 0;
        ctrls->avm_refine_iters                   = 0;
        ctrls->avm_forced_ru_size                 = 256;
        ctrls->avm_reduce_ru_size_by_pyr          = 1;
        ctrls->avm_reduce_ru_size_by_pyr_drop_low = 1;
        ctrls->avm_fast_frame_filter_opt          = 1;
        ctrls->avm_skip_frame_filter_rounding     = 1;
        ctrls->skip_top_layers                    = 4;
        ctrls->avm_use_ref_frame_filters          = 1;
        ctrls->avm_chroma_base_only               = 0;
        ctrls->avm_stat_merge_eval                = 1;
        ctrls->avm_stat_class_search              = 1;
        break;
    default:
        assert(0);
        break;
    }
    // No search on the top skip_top_layers temporal layers
    if (ctrls->skip_top_layers && ppcs->hierarchical_levels &&
        ppcs->temporal_layer_index + ctrls->skip_top_layers > ppcs->hierarchical_levels) {
        *ctrls = (WnFilterCtrls){0};
    }
}

static void svt_aom_set_ccso_ctrls(PictureParentControlSet* ppcs, uint8_t ccso_lvl) {
    CcsoCtrls* ctrls = &ppcs->ccso_ctrls;

    switch (ccso_lvl) {
    case 0:
        ctrls->enabled = 0; // CCSO off
        break;
    case 1:
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 0; // nested search only
        ctrls->ccso_luma_bypass                        = 0; // nested search only
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 0; // nested search only
        ctrls->skip_top_layers                         = 0;
        ctrls->ccso_ranked_search                      = 1; // search the parameters in the ranked order
        ctrls->ccso_terminate_search_luma_pass_count   = 16;
        ctrls->ccso_terminate_search_chroma_pass_count = 32;
        ctrls->ccso_eo_band_mask                       = 15; // every edge offset band count
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    case 2:
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 0; // nested search only
        ctrls->ccso_luma_bypass                        = 0; // nested search only
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 0; // nested search only
        ctrls->skip_top_layers                         = 0;
        ctrls->ccso_ranked_search                      = 1; // search the parameters in the ranked order
        ctrls->ccso_terminate_search_luma_pass_count   = 8;
        ctrls->ccso_terminate_search_chroma_pass_count = 16;
        ctrls->ccso_eo_band_mask                       = 9; // edge offset bands 1 and 8
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    case 3:
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 1; // enable CCSO search early termination
        ctrls->ccso_luma_bypass                        = 1; // enable CCSO luma search skip based on chroma decision
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 32;
        ctrls->skip_top_layers                         = 0;
        ctrls->ccso_ranked_search                      = 0;
        ctrls->ccso_terminate_search_luma_pass_count   = 0;
        ctrls->ccso_terminate_search_chroma_pass_count = 0;
        ctrls->ccso_eo_band_mask                       = 15; // every edge offset band count
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    case 4:
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 2; // enable CCSO search early termination
        ctrls->ccso_luma_bypass                        = 1; // enable CCSO luma search skip based on chroma decision
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 32;
        ctrls->skip_top_layers                         = 0;
        ctrls->ccso_ranked_search                      = 0;
        ctrls->ccso_terminate_search_luma_pass_count   = 0;
        ctrls->ccso_terminate_search_chroma_pass_count = 0;
        ctrls->ccso_eo_band_mask                       = 15; // every edge offset band count
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    case 5:
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 2; // enable CCSO search early termination
        ctrls->ccso_luma_bypass                        = 1; // enable CCSO luma search skip based on chroma decision
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 8;
        ctrls->skip_top_layers                         = 2;
        ctrls->ccso_ranked_search                      = 0;
        ctrls->ccso_terminate_search_luma_pass_count   = 0;
        ctrls->ccso_terminate_search_chroma_pass_count = 0;
        ctrls->ccso_eo_band_mask                       = 15; // every edge offset band count
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    case 6: // level 5 with no search on the top 3 temporal layers
        ctrls->enabled                                 = 1; // CCSO on
        ctrls->ccso_early_termination                  = 2; // enable CCSO search early termination
        ctrls->ccso_luma_bypass                        = 1; // enable CCSO luma search skip based on chroma decision
        ctrls->ccso_param_reuse                        = 1; // enable CCSO parameters reuse from a reference frame
        ctrls->ccso_reuse_bo_class_stats               = 1;
        ctrls->ccso_max_band_candidates                = 8;
        ctrls->skip_top_layers                         = 3;
        ctrls->ccso_ranked_search                      = 0;
        ctrls->ccso_terminate_search_luma_pass_count   = 0;
        ctrls->ccso_terminate_search_chroma_pass_count = 0;
        ctrls->ccso_eo_band_mask                       = 15; // every edge offset band count
        ctrls->ccso_dist_from_stats                    = 1;
        break;
    default:
        assert(0);
        break;
    }
    // No search on the top skip_top_layers temporal layers
    if (ctrls->skip_top_layers && ppcs->hierarchical_levels &&
        ppcs->temporal_layer_index + ctrls->skip_top_layers > ppcs->hierarchical_levels) {
        *ctrls = (CcsoCtrls){0};
    }
}

static void svt_aom_set_gdf_ctrls(PictureParentControlSet* ppcs, uint8_t gdf_level) {
    GdfCtrls* ctrls = &ppcs->gdf_ctrls;

    switch (gdf_level) {
    case 0:
        ctrls->enabled        = 0;
        ctrls->prune_qp_cands = 0;
        break;
    case 1:
        ctrls->enabled        = 1;
        ctrls->prune_qp_cands = ppcs->temporal_layer_index >= 3 ? 1 : 0;
        break;
    case 2:
        ctrls->enabled        = 1;
        ctrls->prune_qp_cands = 2;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_ccso_level_default(EncMode enc_mode, uint8_t is_base) {
#if SHUT_CCSO
    return 0;
#endif
    uint8_t ccso_lvl;
    if (enc_mode <= ENC_MR) {
        ccso_lvl = 1;
    } else if (enc_mode <= ENC_M0) {
        ccso_lvl = 2;
    } else if (enc_mode <= ENC_M2) {
        ccso_lvl = 4;
    } else if (enc_mode <= ENC_M4) {
        ccso_lvl = is_base ? 4 : 5;
    } else if (enc_mode <= ENC_M6) {
        ccso_lvl = 6;
    } else {
        ccso_lvl = 0;
    }

    return ccso_lvl;
}

uint8_t svt_aom_get_ccso_level_allintra(EncMode enc_mode) {
#if SHUT_CCSO
    return 0;
#endif
    uint8_t ccso_lvl;
    if (enc_mode <= ENC_M0) {
        ccso_lvl = 3;
    } else if (enc_mode <= ENC_M3) {
        ccso_lvl = 4;
    } else {
        ccso_lvl = 0;
    }

    return ccso_lvl;
}

uint8_t svt_aom_get_ccso_level_rtc(EncMode enc_mode) {
#if SHUT_CCSO
    return 0;
#endif
    uint8_t ccso_lvl;
    if (enc_mode <= ENC_MRVS) {
        ccso_lvl = 3;
    } else {
        ccso_lvl = 0;
    }

    return ccso_lvl;
}

uint8_t svt_aom_get_cfl_level_default(EncMode enc_mode) {
    uint8_t cfl_level;
    if (enc_mode <= ENC_M6) {
        cfl_level = 1;
    } else {
        cfl_level = 0;
    }
    return cfl_level;
}

uint8_t svt_aom_get_mhccp_level_default(EncMode enc_mode) {
    uint8_t mhccp_level;
    if (enc_mode <= ENC_M3) {
        mhccp_level = 1;
    } else {
        mhccp_level = 0;
    }
    return mhccp_level;
}

// Returns the level for Wiener restoration filter
static uint8_t svt_aom_get_wn_filter_level_default(EncMode enc_mode, uint8_t fast_decode, uint8_t input_resolution) {
    uint8_t wn_filter_lvl = 0;

    if (fast_decode <= 1 || input_resolution <= INPUT_SIZE_360p_RANGE) {
        if (enc_mode <= ENC_MR) {
            wn_filter_lvl = 1;
        } else if (enc_mode <= ENC_M0) {
            wn_filter_lvl = 8;
        } else if (enc_mode <= ENC_M2) {
            wn_filter_lvl = 9;
        } else if (enc_mode <= ENC_M5) {
            wn_filter_lvl = 7;
        } else if (enc_mode <= ENC_M6) {
            wn_filter_lvl = 10;
        } else {
            wn_filter_lvl = 0;
        }
    } else { // fast-decode 2
        wn_filter_lvl = 11;
    }
    // Disable wiener restoration for resolutions 8K and above, unless allintra coding is used (due to memory constraints)
    if (input_resolution >= INPUT_SIZE_8K_RANGE) {
        wn_filter_lvl = 0;
    }

    return wn_filter_lvl;
}

static uint8_t svt_aom_get_wn_filter_level_rtc(EncMode enc_mode, uint8_t input_resolution, bool is_not_last_layer) {
    uint8_t wn_filter_lvl = 0;

    if (enc_mode <= ENC_M6) {
        wn_filter_lvl = is_not_last_layer ? 5 : 0;
    } else {
        wn_filter_lvl = 0;
    }
    // Disable wiener restoration for resolutions 8K and above, unless allintra coding is used (due to memory constraints)
    if (input_resolution >= INPUT_SIZE_8K_RANGE) {
        wn_filter_lvl = 0;
    }

    return wn_filter_lvl;
}

static uint8_t svt_aom_get_wn_filter_level_allintra(EncMode enc_mode) {
    uint8_t wn_filter_lvl;
    if (enc_mode <= ENC_M3) {
        wn_filter_lvl = 3;
    } else if (enc_mode <= ENC_M6) {
        wn_filter_lvl = 4;
    } else if (enc_mode <= ENC_M7) {
        wn_filter_lvl = 5;
    } else {
        wn_filter_lvl = 0;
    }

    return wn_filter_lvl;
}

static void dlf_level_modulation(PictureControlSet* pcs, uint8_t* default_dlf_level, uint8_t modulation_mode) {
    uint8_t dlf_level = *default_dlf_level;

    if (modulation_mode == 1 || modulation_mode == 2) {
        if (pcs->ref_skip_percentage < 25) {
            dlf_level = dlf_level == 0 ? 6 : dlf_level > 5 ? MAX(5, dlf_level - 2) : dlf_level;
        } else if (pcs->ref_skip_percentage < 50) {
            dlf_level = dlf_level == 0 ? 7 : dlf_level > 5 ? dlf_level - 1 : dlf_level;
        }
    }

    if (modulation_mode == 2 || modulation_mode == 3) {
        if (dlf_level > 4) {
            if (pcs->ref_skip_percentage > 95) {
                dlf_level = dlf_level >= 6 ? 0 : dlf_level + 2;
            } else if (pcs->ref_skip_percentage > 75) {
                dlf_level = dlf_level == 7 ? 0 : dlf_level + 1;
            }
        }
    }

    *default_dlf_level = dlf_level;
}

static uint8_t get_dlf_level_default(PictureControlSet* pcs, EncMode enc_mode, uint8_t is_not_last_layer, int is_base) {
    uint8_t dlf_level       = 0;
    uint8_t modulation_mode = 0; // 0: off, 1: only towards bd-rate, 2: both sides; , 3: only towards speed

    if (pcs->scs->static_config.fast_decode <= 1 || pcs->ppcs->input_resolution <= INPUT_SIZE_360p_RANGE) {
        if (enc_mode <= ENC_M2) {
            dlf_level = 1;
        } else if (enc_mode <= ENC_M4) {
            dlf_level = is_not_last_layer ? 2 : 4;
        } else {
            dlf_level = is_base ? 3 : 4;
        }
    } else { // fast-decode 2: no deblocking on the highest temporal layer
        dlf_level = is_not_last_layer ? 2 : 0;
    }

    if (!is_base && dlf_level) {
        dlf_level_modulation(pcs, &dlf_level, modulation_mode);
    }

#if SHUT_DLF
    dlf_level = 0;
#endif
    return dlf_level;
}

static uint8_t get_dlf_level_rtc(PictureControlSet* pcs, EncMode enc_mode, uint8_t is_not_last_layer, int is_base) {
    uint8_t dlf_level       = 0;
    uint8_t modulation_mode = 0; // 0: off, 1: only towards bd-rate, 2: both sides; , 3: only towards speed

    if (pcs->scs->use_flat_ipp) {
        if (enc_mode <= ENC_M9) {
            dlf_level       = 6;
            modulation_mode = 3;
        } else if (enc_mode <= ENC_M10) {
            dlf_level       = is_not_last_layer ? 6 : 0;
            modulation_mode = 3;
        } else {
            dlf_level       = 0;
            modulation_mode = 3;
        }
    } else {
        if (enc_mode <= ENC_M7) {
            dlf_level       = 6;
            modulation_mode = 3;
        } else if (enc_mode <= ENC_M9) {
            dlf_level       = is_not_last_layer ? 6 : 0;
            modulation_mode = 3;
        } else {
            dlf_level       = 0;
            modulation_mode = 3;
        }
    }

    if (!is_base) {
        dlf_level_modulation(pcs, &dlf_level, modulation_mode);
    }

#if SHUT_DLF
    dlf_level = 0;
#endif
    return dlf_level;
}

static uint8_t get_dlf_level_allintra(EncMode enc_mode, uint8_t fast_decode, ResolutionRange resolution) {
    uint8_t dlf_level = 0;
    if (fast_decode <= 1 || resolution <= INPUT_SIZE_360p_RANGE) {
        if (enc_mode <= ENC_M3) {
            dlf_level = 1;
        } else if (enc_mode <= ENC_M5) {
            dlf_level = 2;
        } else {
            dlf_level = 5;
        }
    } else {
        if (enc_mode <= ENC_M7) {
            dlf_level = 0;
        } else {
            dlf_level = 5;
        }
    }

#if SHUT_DLF
    dlf_level = 0;
#endif
    return dlf_level;
}

static void svt_aom_set_dlf_controls(PictureParentControlSet* pcs, uint8_t dlf_level) {
    DlfCtrls* ctrls = &pcs->dlf_ctrls;

    switch (dlf_level) {
    case 0:
        ctrls->enabled = 0;
        break;
    case 1:
        ctrls->enabled                = 1;
        ctrls->early_exit_convergence = 0;
        ctrls->fast_search            = false;
        ctrls->pick_from_q            = false;
        break;
    case 2:
        ctrls->enabled                = 1;
        ctrls->early_exit_convergence = 1;
        ctrls->fast_search            = false;
        ctrls->pick_from_q            = false;
        break;
    case 3:
        ctrls->enabled                = 1;
        ctrls->early_exit_convergence = 1;
        ctrls->fast_search            = true;
        ctrls->pick_from_q            = false;
        break;
    case 4:
        ctrls->enabled                = 1;
        ctrls->early_exit_convergence = 1;
        ctrls->fast_search            = true;
        ctrls->pick_from_q            = true;
        break;
    default:
        assert(0);
        break;
    }
}

/*
    set controls for intra block copy
*/
static void set_intrabc_level(PictureParentControlSet* pcs, uint8_t ibc_level) {
    IntrabcCtrls* intrabc_ctrls = &pcs->intrabc_ctrls;

    switch (ibc_level) {
    case 0:
        intrabc_ctrls->enabled = 0;
        break;

    case 1:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 1;
        intrabc_ctrls->use_nstep                     = 1;
        intrabc_ctrls->mesh_max_w_h4                 = 32;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){256, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){256, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 0;
        break;

    case 2:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 0;
        intrabc_ctrls->use_nstep                     = 1;
        intrabc_ctrls->mesh_max_w_h4                 = 32;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){128, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){128, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 0;
        break;

    case 3:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 0;
        intrabc_ctrls->use_nstep                     = 1;
        intrabc_ctrls->mesh_max_w_h4                 = 8;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){128, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){128, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 0;
        break;

    case 4:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 0;
        intrabc_ctrls->use_nstep                     = 0;
        intrabc_ctrls->mesh_max_w_h4                 = 32;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 0;
        break;

    case 5:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 0;
        intrabc_ctrls->use_nstep                     = 0;
        intrabc_ctrls->mesh_max_w_h4                 = 32;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 64;
        break;

    case 6:
        intrabc_ctrls->enabled                       = 1;
        intrabc_ctrls->max_block_size_hash           = 32;
        intrabc_ctrls->min_block_size_hash           = 4;
        intrabc_ctrls->hash_hit_search               = 0;
        intrabc_ctrls->use_nstep                     = 0;
        intrabc_ctrls->mesh_max_w_h4                 = 32;
        intrabc_ctrls->mesh_max_h_w4                 = 32;
        intrabc_ctrls->exhaustive_mesh_thresh        = (1 << 20);
        intrabc_ctrls->mesh_search_mv_diff_threshold = 0;
        intrabc_ctrls->mesh_patterns[0]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[1]              = (MeshPattern){64, 1};
        intrabc_ctrls->mesh_patterns[2]              = (MeshPattern){0, 0};
        intrabc_ctrls->mesh_patterns[3]              = (MeshPattern){0, 0};
        intrabc_ctrls->search_cands_level            = 0;
        intrabc_ctrls->morph_cands_level             = 0;
        intrabc_ctrls->inter_skip_dist_th            = 96;
        break;

    default:
        assert(0);
        break;
    }
}

/*
    set controls for Palette prediction
*/
static void set_palette_level(PictureParentControlSet* pcs, uint8_t palette_level) {
    PaletteCtrls* palette_ctrls = &pcs->palette_ctrls;

    switch (palette_level) {
    case 0:
        palette_ctrls->enabled = 0;
        break;
    case 1:
        palette_ctrls->enabled             = 1;
        palette_ctrls->dominant_color_step = 1;
        palette_ctrls->kmean_color_step    = 1;
        palette_ctrls->coarse_sweep        = 0;
        break;
    case 2:
        palette_ctrls->enabled             = 1;
        palette_ctrls->dominant_color_step = 2;
        palette_ctrls->kmean_color_step    = 1;
        palette_ctrls->coarse_sweep        = 0;
        break;
    case 3:
        palette_ctrls->enabled             = 1;
        palette_ctrls->dominant_color_step = 1;
        palette_ctrls->kmean_color_step    = 1;
        palette_ctrls->coarse_sweep        = 1;
        break;
    case 4:
        palette_ctrls->enabled             = 1;
        palette_ctrls->dominant_color_step = (uint8_t)~0;
        palette_ctrls->kmean_color_step    = 1;
        palette_ctrls->coarse_sweep        = 1;
        break;
    default:
        assert(0);
        break;
    }
}

/*
* return the max canidate count for MDS0
  Used by candidate injection and memory allocation
*/
uint16_t svt_aom_get_max_can_count(EncMode enc_mode) {
    //NOTE: this is a memory feature and not a speed feature. it should not be have any speed/quality impact.
    uint16_t mem_max_can_count;
    if (enc_mode <= ENC_MR) {
        mem_max_can_count = 4000;
    } else if (enc_mode <= ENC_M5) {
        mem_max_can_count = 1225;
    } else if (enc_mode <= ENC_M6) {
        mem_max_can_count = 720;
    } else if (enc_mode <= ENC_M7) {
        mem_max_can_count = 576;
    } else if (enc_mode <= ENC_M8) {
        mem_max_can_count = 236;
    } else if (enc_mode <= ENC_M9) {
        mem_max_can_count = 190;
    } else {
        mem_max_can_count = 80;
    }
    return mem_max_can_count;
}

// Whether an I-frame that is not a closed-loop key frame may use global IntraBC: only CRAs are intra-only frames
// (--irefresh-type 1; all-intra and --irefresh-type 2 code every I-frame as a key frame), and IntraBC is on for the
// I-frames of screen content, and of any content at presets <= M2 (intrabc_level in
// svt_aom_sig_deriv_multi_processes_default(); never in RTC). Speed control may lower the preset of a picture
bool svt_aom_global_intrabc_on_intra_only(const SequenceControlSet* scs) {
    const SvtAv2EncConfiguration* cfg = &scs->static_config;
    return !scs->allintra && !cfg->rtc && cfg->intra_refresh_type == SVT_AV2_FWDKF_REFRESH &&
        (cfg->screen_content_mode != 0 || cfg->enc_mode <= ENC_M2 || scs->speed_control_flag);
}

/******************************************************
* Derive Multi-Processes Settings for OQ
Input   : encoder mode and tune
Output  : Multi-Processes signal(s)
******************************************************/
void svt_aom_sig_deriv_multi_processes_default(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    EncMode       enc_mode          = pcs->enc_mode;
    const uint8_t is_islice         = pcs->slice_type == I_SLICE;
    const uint8_t is_base           = pcs->temporal_layer_index == 0;
    const uint8_t sc_class1         = pcs->sc_class1;
    const uint8_t is_not_last_layer = !pcs->is_highest_layer;

    UNUSED(is_base);
    // Set GM ctrls assuming resize is off for gm-pp need
    svt_aom_set_gm_controls(pcs, svt_aom_derive_gm_level(pcs, true));

    // If enabled here, the hme enable flags should also be enabled in ResourceCoordinationProcess
    // to ensure that resources are allocated for the downsampled pictures used in HME
    pcs->enable_hme_flag        = 1;
    pcs->enable_hme_level0_flag = 1;
    if (sc_class1) {
        if (enc_mode <= ENC_M5) {
            pcs->enable_hme_level1_flag = 1;
            pcs->enable_hme_level2_flag = 1;
        } else {
            pcs->enable_hme_level1_flag = 1;
            pcs->enable_hme_level2_flag = 0;
        }
    } else if (enc_mode <= ENC_MR) {
        pcs->enable_hme_level1_flag = 1;
        pcs->enable_hme_level2_flag = 1;
    } else {
        pcs->enable_hme_level1_flag = 1;
        pcs->enable_hme_level2_flag = 0;
    }

    switch (pcs->tf_ctrls.hme_me_level) {
    case 0:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 1;
        pcs->tf_enable_hme_level2_flag = 1;
        break;

    case 1:
    case 2:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 1;
        pcs->tf_enable_hme_level2_flag = 0;
        break;
    case 3:
    case 4:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 0;
        pcs->tf_enable_hme_level2_flag = 0;
        break;

    default:
        assert(0);
        break;
    }
    // Set the Multi-Pass PD level (M2: off for SC only)
    if (enc_mode <= ENC_M0 || (sc_class1 && enc_mode <= ENC_M2)) {
        pcs->multi_pass_pd_level = MULTI_PASS_PD_OFF;
    } else {
        pcs->multi_pass_pd_level = MULTI_PASS_PD_ON;
    }

    // Set intra-bc level
    uint8_t intrabc_level = 0;
    if (sc_class1) {
        if (enc_mode <= ENC_MRVS) {
            intrabc_level = 1;
        } else if (enc_mode <= ENC_M0) {
            intrabc_level = is_islice ? 2 : is_base ? 5 : 6;
        } else if (enc_mode <= ENC_M2) {
            intrabc_level = is_islice                                        ? 2
                : is_base                                                    ? 5
                : (pcs->temporal_layer_index + 2 > pcs->hierarchical_levels) ? 0
                                                                             : 6;
        } else if (enc_mode <= ENC_M3) {
            intrabc_level = is_islice                                        ? 4
                : is_base                                                    ? 6
                : (pcs->temporal_layer_index + 3 > pcs->hierarchical_levels) ? 0
                                                                             : 6;
        } else if (enc_mode <= ENC_M5) {
            intrabc_level = is_islice                                        ? 4
                : is_base                                                    ? 6
                : (pcs->temporal_layer_index + 4 > pcs->hierarchical_levels) ? 0
                                                                             : 6;
        } else {
            intrabc_level = is_islice ? 4 : 0;
        }
    } else {
        if (enc_mode <= ENC_M0) {
            intrabc_level = is_islice ? 3 : 0;
        } else if (enc_mode <= ENC_M2) {
            intrabc_level = is_islice ? 4 : 0;
        } else {
            intrabc_level = 0;
        }
    }
    set_intrabc_level(pcs, intrabc_level);
    pcs->av2_cm->features.allow_intrabc = pcs->intrabc_ctrls.enabled;
    // IBC frame-header flags: global IBC on I-frames only (inter-frame IBC is local-only), default BV DRL size
    pcs->av2_cm->features.allow_global_intrabc = pcs->av2_cm->features.allow_intrabc && is_islice;
    pcs->av2_cm->features.allow_local_intrabc  = pcs->av2_cm->features.allow_intrabc;
    pcs->av2_cm->features.max_bvp_drl_bits     = pcs->av2_cm->seq_params.def_max_bvp_drl_bits;
    // IBC morph/BAWP: per-frame enable.
    pcs->av2_cm->features.enable_intra_bawp = pcs->av2_cm->features.allow_intrabc &&
        pcs->av2_cm->seq_params.enable_bawp;

    // Set palette level
    if (sc_class1 && (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT || enc_mode <= ENC_M1)) {
        if (enc_mode <= ENC_M0) {
            pcs->palette_level = 1;
        } else if (enc_mode <= ENC_M3) {
            pcs->palette_level = (is_islice || pcs->input_resolution > INPUT_SIZE_720p_RANGE) ? 1 : 0;
        } else if (enc_mode <= ENC_M5) {
            pcs->palette_level = (is_islice || pcs->input_resolution > INPUT_SIZE_720p_RANGE) ? 2 : 0;
        } else if (enc_mode <= ENC_M9) {
            pcs->palette_level = is_islice ? 2 : 0;
        } else {
            pcs->palette_level = 0;
        }
    } else {
        pcs->palette_level = 0;
    }

    set_palette_level(pcs, pcs->palette_level);

    pcs->av2_cm->features.allow_screen_content_tools = (pcs->palette_level || pcs->av2_cm->features.allow_intrabc);

    // Set CDEF level
    uint8_t cdef_search_level = 0;
    if (!scs->seq_header.cdef_level) {
        cdef_search_level = 0;
    } else if (scs->static_config.cdef_level != DEFAULT) {
        cdef_search_level = (int8_t)(scs->static_config.cdef_level);
    } else if (enc_mode <= ENC_MRVS) {
        cdef_search_level = 1;
    } else if (enc_mode <= ENC_MR) {
        cdef_search_level = pcs->temporal_layer_index >= 3 ? 3 : 2;
    } else if (enc_mode <= ENC_M5) {
        cdef_search_level = is_base ? 2 : 5;
    } else {
        cdef_search_level = 7;
    }
    // TUNE_VMAF: CDEF is off on the highest temporal layer
    if (scs->static_config.tune == TUNE_VMAF && scs->static_config.cdef_level == DEFAULT && !is_not_last_layer) {
        cdef_search_level = 0;
    }
    set_cdef_search_controls(pcs, cdef_search_level);
    pcs->cdef_level = cdef_search_level;

    uint8_t cdef_recon_level = 0;
    if (scs->static_config.fast_decode <= 1 || pcs->input_resolution <= INPUT_SIZE_360p_RANGE) {
        if (enc_mode <= ENC_M8) {
            cdef_recon_level = 0;
        } else if (enc_mode <= ENC_M9) {
            cdef_recon_level = 1;
        } else {
            cdef_recon_level = 2;
        }
    } else { // fast-decode 2
        cdef_recon_level = 3;
    }
    set_cdef_recon_controls(pcs, cdef_recon_level);

    uint8_t wn = 0;
    // If restoration filtering is enabled at the sequence level, derive the settings used for this frame
    if (scs->seq_header.enable_restoration) {
        // As allocation has already happened based on the initial input resolution/QP, the resolution/QP
        // changes should not impact enabling restoration. For some presets, restoration is off for 8K
        // and above and memory allocation is not performed. So, if we switch to smaller resolution, we need
        // to keep restoration off.
        ResolutionRange init_input_resolution;
        svt_aom_derive_input_resolution(&init_input_resolution,
                                        scs->max_initial_input_luma_width * scs->max_initial_input_luma_height);

        wn = svt_aom_get_wn_filter_level_default(enc_mode, scs->static_config.fast_decode, init_input_resolution);
    }

    svt_aom_set_wn_filter_ctrls(pcs, wn);

    uint8_t ccso_lvl  = svt_aom_get_ccso_level_default(enc_mode, is_base);
    uint8_t gdf_level = svt_aom_get_gdf_level_from_config(svt_aom_get_gdf_level_default(enc_mode),
                                                          (int8_t)scs->static_config.enable_gdf,
                                                          scs->static_config.fast_decode,
                                                          scs->input_resolution);
    // TUNE_VMAF: CCSO and GDF are off on the highest temporal layer
    if (scs->static_config.tune == TUNE_VMAF && !is_not_last_layer) {
        ccso_lvl  = 0;
        gdf_level = 0;
    }
    svt_aom_set_ccso_ctrls(pcs, ccso_lvl);
    svt_aom_set_gdf_ctrls(pcs, gdf_level);

    // Set whether restoration filtering is enabled for this frame
    pcs->enable_restoration = pcs->wn_filter_ctrls.enabled;

    if (scs->enable_hbd_mode_decision == DEFAULT) {
        if (enc_mode <= ENC_MRVS) {
            pcs->hbd_md = 1;
        } else if (enc_mode <= ENC_M6) {
            pcs->hbd_md = 1; //is_base ? 2 : 0;    //forcing full 10b for now
        } else {
            pcs->hbd_md = 1; // is_islice ? 2 : 0;
        }
    } else {
        pcs->hbd_md = scs->enable_hbd_mode_decision;
    }

    pcs->max_can_count = svt_aom_get_max_can_count(enc_mode);
}

void svt_aom_sig_deriv_multi_processes_rtc(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    EncMode       enc_mode          = pcs->enc_mode;
    const uint8_t is_islice         = pcs->slice_type == I_SLICE;
    const uint8_t is_base           = pcs->temporal_layer_index == 0;
    const uint8_t sc_class1         = pcs->sc_class1;
    const uint8_t is_not_last_layer = !pcs->is_highest_layer;
    const bool    flat_rtc          = scs->use_flat_ipp;
    // Set GM ctrls assuming resize is off for gm-pp need
    svt_aom_set_gm_controls(pcs, svt_aom_derive_gm_level(pcs, true));

    // If enabled here, the hme enable flags should also be enabled in ResourceCoordinationProcess
    // to ensure that resources are allocated for the downsampled pictures used in HME
    pcs->enable_hme_flag        = 1;
    pcs->enable_hme_level0_flag = 1;
    if (enc_mode <= ENC_MRVS) {
        pcs->enable_hme_level1_flag = 1;
        pcs->enable_hme_level2_flag = 1;
    } else if ((!flat_rtc && enc_mode <= ENC_M12) || (flat_rtc && enc_mode <= ENC_M11)) {
        pcs->enable_hme_level1_flag = 1;
        pcs->enable_hme_level2_flag = 0;
    } else {
        pcs->enable_hme_level1_flag = 0;
        pcs->enable_hme_level2_flag = 0;
    }

    switch (pcs->tf_ctrls.hme_me_level) {
    case 0:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 1;
        pcs->tf_enable_hme_level2_flag = 1;
        break;

    case 1:
    case 2:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 1;
        pcs->tf_enable_hme_level2_flag = 0;
        break;
    case 3:
    case 4:
        pcs->tf_enable_hme_flag        = 1;
        pcs->tf_enable_hme_level0_flag = 1;
        pcs->tf_enable_hme_level1_flag = 0;
        pcs->tf_enable_hme_level2_flag = 0;
        break;

    default:
        assert(0);
        break;
    }
    // Set the Multi-Pass PD level
    pcs->multi_pass_pd_level = MULTI_PASS_PD_ON;

    // Set intra-bc level
    uint8_t intrabc_level = 0;
    set_intrabc_level(pcs, intrabc_level);
    pcs->av2_cm->features.allow_intrabc = pcs->intrabc_ctrls.enabled;
    // IBC frame-header flags: global IBC on I-frames only (inter-frame IBC is local-only), default BV DRL size
    pcs->av2_cm->features.allow_global_intrabc = pcs->av2_cm->features.allow_intrabc && is_islice;
    pcs->av2_cm->features.allow_local_intrabc  = pcs->av2_cm->features.allow_intrabc;
    pcs->av2_cm->features.max_bvp_drl_bits     = pcs->av2_cm->seq_params.def_max_bvp_drl_bits;
    // IBC morph/BAWP: per-frame enable.
    pcs->av2_cm->features.enable_intra_bawp = pcs->av2_cm->features.allow_intrabc &&
        pcs->av2_cm->seq_params.enable_bawp;

    // Set palette level
    if (sc_class1 && (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT || enc_mode <= ENC_M0)) {
        pcs->palette_level = is_islice ? 3 : 0;
    } else {
        pcs->palette_level = 0;
    }

    set_palette_level(pcs, pcs->palette_level);

    pcs->av2_cm->features.allow_screen_content_tools = (pcs->palette_level || pcs->av2_cm->features.allow_intrabc);

    // Set CDEF level
    uint8_t cdef_search_level = 0;
    if (!scs->seq_header.cdef_level) {
        cdef_search_level = 0;
    } else if (scs->static_config.cdef_level != DEFAULT) {
        cdef_search_level = (int8_t)(scs->static_config.cdef_level);
    } else {
        if (enc_mode <= ENC_M8) {
            cdef_search_level = is_base ? 5 : 6;
        } else if (flat_rtc && enc_mode <= ENC_M11) {
            if (pcs->input_resolution <= INPUT_SIZE_360p_RANGE) {
                cdef_search_level = 6;
            } else {
                cdef_search_level = is_islice ? 5 : 8;
            }
        } else if (!flat_rtc && enc_mode <= ENC_M9) {
            if (pcs->input_resolution <= INPUT_SIZE_360p_RANGE) {
                cdef_search_level = 7;
            } else {
                cdef_search_level = is_islice ? 5 : 8;
            }
        } else {
            cdef_search_level = is_islice ? 5 : 8;
        }
    }

    set_cdef_search_controls(pcs, cdef_search_level);
    pcs->cdef_level = cdef_search_level;

    uint8_t cdef_recon_level = 0;
    set_cdef_recon_controls(pcs, cdef_recon_level);

    uint8_t wn = 0;
    // If restoration filtering is enabled at the sequence level, derive the settings used for this frame
    if (scs->seq_header.enable_restoration) {
        // As allocation has already happened based on the initial input resolution/QP, the resolution/QP
        // changes should not impact enabling restoration. For some presets, restoration is off for 8K
        // and above and memory allocation is not performed. So, if we switch to smaller resolution, we need
        // to keep restoration off.
        ResolutionRange init_input_resolution;
        svt_aom_derive_input_resolution(&init_input_resolution,
                                        scs->max_initial_input_luma_width * scs->max_initial_input_luma_height);

        wn = svt_aom_get_wn_filter_level_rtc(enc_mode, init_input_resolution, is_not_last_layer);
    }

    svt_aom_set_wn_filter_ctrls(pcs, wn);

    uint8_t ccso_lvl = svt_aom_get_ccso_level_rtc(enc_mode);
    svt_aom_set_ccso_ctrls(pcs, ccso_lvl);

    const uint8_t gdf_level = svt_aom_get_gdf_level_from_config(svt_aom_get_gdf_level_rtc(enc_mode),
                                                                (int8_t)scs->static_config.enable_gdf,
                                                                scs->static_config.fast_decode,
                                                                scs->input_resolution);
    svt_aom_set_gdf_ctrls(pcs, gdf_level);

    // Set whether restoration filtering is enabled for this frame
    pcs->enable_restoration = (wn > 0);

    // 8-bit: 8-bit MD. 10-bit: full 10-bit MD; other MD modes are untested for 10-bit.
    if (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
        pcs->hbd_md = 0;
    } else if (scs->enable_hbd_mode_decision == DEFAULT) {
        pcs->hbd_md = 1;
    } else {
        pcs->hbd_md = scs->enable_hbd_mode_decision;
    }

    pcs->max_can_count = svt_aom_get_max_can_count(enc_mode);
}

void svt_aom_sig_deriv_multi_processes_allintra(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    EncMode               enc_mode         = pcs->enc_mode;
    const ResolutionRange input_resolution = pcs->input_resolution;
    const uint8_t         fast_decode      = scs->static_config.fast_decode;
    const uint8_t         sc_class1        = pcs->sc_class1;

    // Set the Multi-Pass PD level
    pcs->multi_pass_pd_level = MULTI_PASS_PD_ON;

    // Set intra-bc level
    uint8_t intrabc_level;
    if (sc_class1) {
        if (enc_mode <= ENC_MRVS) {
            intrabc_level = 1;
        } else if (enc_mode <= ENC_M0) {
            intrabc_level = 2;
        } else {
            intrabc_level = 4;
        }
    } else {
        if (enc_mode <= ENC_M1) {
            intrabc_level = 4;
        } else {
            intrabc_level = 0;
        }
    }

    set_intrabc_level(pcs, intrabc_level);
    pcs->av2_cm->features.allow_intrabc = pcs->intrabc_ctrls.enabled;
    // IBC frame-header flags: all frames are intra here, so global and local IBC follow allow_intrabc
    pcs->av2_cm->features.allow_global_intrabc = pcs->av2_cm->features.allow_intrabc;
    pcs->av2_cm->features.allow_local_intrabc  = pcs->av2_cm->features.allow_intrabc;
    pcs->av2_cm->features.max_bvp_drl_bits     = pcs->av2_cm->seq_params.def_max_bvp_drl_bits;
    // IBC morph/BAWP: per-frame enable.
    pcs->av2_cm->features.enable_intra_bawp = pcs->av2_cm->features.allow_intrabc &&
        pcs->av2_cm->seq_params.enable_bawp;

    // Set palette level
    if (sc_class1 && (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT || enc_mode <= ENC_M0)) {
        if (enc_mode <= ENC_M5) {
            pcs->palette_level = 1;
        } else if (enc_mode <= ENC_M6) {
            pcs->palette_level = 2;
        } else if (enc_mode <= ENC_M7) {
            pcs->palette_level = 4;
        } else {
            pcs->palette_level = 0;
        }
    } else {
        pcs->palette_level = 0;
    }
    set_palette_level(pcs, pcs->palette_level);

    pcs->av2_cm->features.allow_screen_content_tools = (pcs->palette_level || pcs->av2_cm->features.allow_intrabc);

    // Set CDEF level
    uint8_t cdef_search_level = 0;
    if (!scs->seq_header.cdef_level) {
        cdef_search_level = 0;
    } else if (scs->static_config.cdef_level != DEFAULT) {
        cdef_search_level = (int8_t)(scs->static_config.cdef_level);
    } else {
        if ((fast_decode == 0 || input_resolution <= INPUT_SIZE_360p_RANGE)) {
            if (enc_mode <= ENC_M3) {
                cdef_search_level = 3;
            } else if (enc_mode <= ENC_M5) {
                cdef_search_level = 5;
            } else if (enc_mode <= ENC_M6) {
                cdef_search_level = 7;
            } else {
                // For fd1/fd2, disable CDEF search if fd0 uses level 9 or 0
                cdef_search_level = 9;
            }
        } else {
            if (enc_mode <= ENC_M3) {
                cdef_search_level = 3;
            } else if (enc_mode <= ENC_M5) {
                cdef_search_level = 5;
            } else if (enc_mode <= ENC_M7) {
                cdef_search_level = 7;
            } else {
                cdef_search_level = 0;
            }
        }
    }
    set_cdef_search_controls(pcs, cdef_search_level);
    pcs->cdef_level = cdef_search_level;

    uint8_t cdef_recon_level = 0;
    if ((fast_decode == 0 || input_resolution <= INPUT_SIZE_360p_RANGE)) {
        if (enc_mode <= ENC_M7) {
            cdef_recon_level = 0;
        } else {
            cdef_recon_level = 1;
        }
    } else if (fast_decode == 1) {
        if (enc_mode <= ENC_M7) {
            cdef_recon_level = 1;
        } else {
            cdef_recon_level = 3;
        }
    } else {
        cdef_recon_level = 3;
    }
    set_cdef_recon_controls(pcs, cdef_recon_level);

    uint8_t wn = 0;
    // If restoration filtering is enabled at the sequence level, derive the settings used for this frame
    if (scs->seq_header.enable_restoration) {
        // As allocation has already happened based on the initial input resolution/QP, the resolution/QP
        // changes should not impact enabling restoration. For some presets, restoration is off for 8K
        // and above and memory allocation is not performed. So, if we switch to smaller resolution, we need
        // to keep restoration off.
        ResolutionRange init_input_resolution;
        svt_aom_derive_input_resolution(&init_input_resolution,
                                        scs->max_initial_input_luma_width * scs->max_initial_input_luma_height);

        wn = svt_aom_get_wn_filter_level_allintra(enc_mode);
    }

    svt_aom_set_wn_filter_ctrls(pcs, wn);

    uint8_t ccso_lvl = svt_aom_get_ccso_level_allintra(enc_mode);
    svt_aom_set_ccso_ctrls(pcs, ccso_lvl);

    const uint8_t gdf_level = svt_aom_get_gdf_level_from_config(svt_aom_get_gdf_level_allintra(enc_mode),
                                                                (int8_t)scs->static_config.enable_gdf,
                                                                scs->static_config.fast_decode,
                                                                scs->input_resolution);
    svt_aom_set_gdf_ctrls(pcs, gdf_level);

    // Set whether restoration filtering is enabled for this frame
    pcs->enable_restoration = (wn > 0);

    // 8-bit: 8-bit MD. 10-bit: full 10-bit MD, as in the default path. Dual-bit MD does not support non-reference
    // pictures, and every all-intra picture is a non-reference picture.
    if (scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
        pcs->hbd_md = 0;
    } else if (scs->enable_hbd_mode_decision == DEFAULT) {
        pcs->hbd_md = 1;
    } else {
        pcs->hbd_md = scs->enable_hbd_mode_decision;
    }

    pcs->max_can_count = svt_aom_get_max_can_count(enc_mode);
}

/******************************************************
* GM controls
******************************************************/
void svt_aom_set_gm_controls(PictureParentControlSet* pcs, uint8_t gm_level) {
    GmControls* gm_ctrls = &pcs->gm_ctrls;
    switch (gm_level) {
    case 0:
        gm_ctrls->enabled    = 0;
        gm_ctrls->pp_enabled = 0;
        break;

    case 1:
        gm_ctrls->enabled                 = 1;
        gm_ctrls->max_ref_frames          = 2;
        gm_ctrls->search_start_model      = ROTZOOM;
        gm_ctrls->search_end_model        = AFFINE;
        gm_ctrls->bypass_based_on_me      = 0;
        gm_ctrls->params_refinement_steps = 5;
        gm_ctrls->downsample_level        = GM_FULL;
        gm_ctrls->corners                 = 4;
        gm_ctrls->chess_rfn               = 0;
        gm_ctrls->match_sz                = 13;
        gm_ctrls->pp_enabled              = 0;
        gm_ctrls->rfn_early_exit          = 0;
        gm_ctrls->correspondence_method   = CORNERS;
        break;
    case 2:
        gm_ctrls->enabled                 = 1;
        gm_ctrls->max_ref_frames          = 2;
        gm_ctrls->search_start_model      = ROTZOOM;
        gm_ctrls->search_end_model        = ROTZOOM;
        gm_ctrls->bypass_based_on_me      = 0;
        gm_ctrls->params_refinement_steps = 5;
        gm_ctrls->downsample_level        = GM_FULL;
        gm_ctrls->corners                 = 2;
        gm_ctrls->chess_rfn               = 0;
        gm_ctrls->match_sz                = 7;
        gm_ctrls->pp_enabled              = 1;
        gm_ctrls->rfn_early_exit          = 0;
        gm_ctrls->correspondence_method   = CORNERS;
        break;
    case 3:
        gm_ctrls->enabled                 = 1;
        gm_ctrls->max_ref_frames          = 2;
        gm_ctrls->search_start_model      = ROTZOOM;
        gm_ctrls->search_end_model        = ROTZOOM;
        gm_ctrls->bypass_based_on_me      = 1;
        gm_ctrls->params_refinement_steps = 5;
        gm_ctrls->downsample_level        = GM_FULL;
        gm_ctrls->corners                 = 2;
        gm_ctrls->chess_rfn               = 1;
        gm_ctrls->match_sz                = 7;
        gm_ctrls->pp_enabled              = 0;
        gm_ctrls->rfn_early_exit          = 1;
        gm_ctrls->correspondence_method   = pcs->input_resolution <= INPUT_SIZE_480p_RANGE ? MV_8x8
            : pcs->input_resolution <= INPUT_SIZE_1080p_RANGE                              ? MV_16x16
                                                                                           : MV_32x32;
        break;
    case 4:
        gm_ctrls->enabled                 = 1;
        gm_ctrls->max_ref_frames          = 2;
        gm_ctrls->search_start_model      = ROTZOOM;
        gm_ctrls->search_end_model        = ROTZOOM;
        gm_ctrls->bypass_based_on_me      = 1;
        gm_ctrls->params_refinement_steps = 5;
        gm_ctrls->downsample_level        = GM_FULL;
        gm_ctrls->corners                 = 2;
        gm_ctrls->chess_rfn               = 1;
        gm_ctrls->match_sz                = 7;
        gm_ctrls->pp_enabled              = 0;
        gm_ctrls->rfn_early_exit          = 1;
        gm_ctrls->correspondence_method   = pcs->input_resolution <= INPUT_SIZE_480p_RANGE ? MV_8x8
            : pcs->input_resolution <= INPUT_SIZE_1080p_RANGE                              ? MV_16x16
                                                                                           : MV_32x32;
        break;
    default:
        assert(0);
        break;
    }
    if (gm_ctrls->correspondence_method < CORNERS) {
        // MV-based correspondence methods rely on ME info, which is unavailable in pre-processor stage
        gm_ctrls->pp_enabled = 0;
    }
    if (gm_level) {
        assert((gm_ctrls->match_sz & 1) == 1);
    }
}

static void set_inter_comp_controls(InterCompCtrls* inter_comp_ctrls, uint8_t inter_comp_mode) {
    switch (inter_comp_mode) {
    case 0: //OFF (AVG only)
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = (MD_COMP_AVG + 1);
        inter_comp_ctrls->do_nearest_nearest    = 0;
        inter_comp_ctrls->do_near_near          = 0;
        inter_comp_ctrls->do_me                 = 0;
        inter_comp_ctrls->do_pme                = 0;
        inter_comp_ctrls->do_nearest_near_new   = 0;
        inter_comp_ctrls->do_3x3_bi             = 0;
        inter_comp_ctrls->do_global             = 0;
        inter_comp_ctrls->search_stage          = MD_STAGE_0;
        inter_comp_ctrls->inj_separate          = 0;
        inter_comp_ctrls->wedge_mv_search       = 0;
        break;
    case 1: //FULL
        inter_comp_ctrls->num_same_ref_compound = 1;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 1;
        inter_comp_ctrls->do_nearest_near_new   = 1;
        inter_comp_ctrls->do_3x3_bi             = 1;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 0;
        inter_comp_ctrls->use_rate            = 1;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 0;
        inter_comp_ctrls->max_mv_length       = 0;
        inter_comp_ctrls->search_stage        = MD_STAGE_0;
        inter_comp_ctrls->inj_separate        = 1;
        inter_comp_ctrls->wedge_mv_search     = 1;
        break;
    case 2: // level 1 without same-reference compound
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 1;
        inter_comp_ctrls->do_nearest_near_new   = 1;
        inter_comp_ctrls->do_3x3_bi             = 1;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 0;
        inter_comp_ctrls->use_rate            = 1;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 0;
        inter_comp_ctrls->max_mv_length       = 0;
        inter_comp_ctrls->search_stage        = MD_STAGE_0;
        inter_comp_ctrls->inj_separate        = 1;
        inter_comp_ctrls->wedge_mv_search     = 1;
        break;
    case 3: // level 2 with DIFF/WEDGE in place of AVG
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 1;
        inter_comp_ctrls->do_nearest_near_new   = 1;
        inter_comp_ctrls->do_3x3_bi             = 1;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 0;
        inter_comp_ctrls->use_rate            = 1;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 0;
        inter_comp_ctrls->max_mv_length       = 0;
        inter_comp_ctrls->search_stage        = MD_STAGE_0;
        inter_comp_ctrls->inj_separate        = 0;
        inter_comp_ctrls->wedge_mv_search     = 0;
        break;
    case 4:
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 1;
        inter_comp_ctrls->do_nearest_near_new   = 1;
        inter_comp_ctrls->do_3x3_bi             = 1;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 0;
        inter_comp_ctrls->use_rate            = 1;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 0;
        inter_comp_ctrls->max_mv_length       = 0;
        inter_comp_ctrls->search_stage        = MD_STAGE_1;
        inter_comp_ctrls->inj_separate        = 0;
        inter_comp_ctrls->wedge_mv_search     = 0;
        break;
    case 5:
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 0;
        inter_comp_ctrls->do_nearest_near_new   = 0;
        inter_comp_ctrls->do_3x3_bi             = 0;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 1;
        inter_comp_ctrls->use_rate            = 0;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 1;
        inter_comp_ctrls->max_mv_length       = 0;
        inter_comp_ctrls->search_stage        = MD_STAGE_1;
        inter_comp_ctrls->inj_separate        = 0;
        inter_comp_ctrls->wedge_mv_search     = 0;
        break;
    case 6:
        inter_comp_ctrls->num_same_ref_compound = 0;
        inter_comp_ctrls->tot_comp_types        = MD_COMP_TYPES;
        inter_comp_ctrls->do_nearest_nearest    = 1;
        inter_comp_ctrls->do_near_near          = 1;
        inter_comp_ctrls->do_me                 = 1;
        inter_comp_ctrls->do_pme                = 0;
        inter_comp_ctrls->do_nearest_near_new   = 0;
        inter_comp_ctrls->do_3x3_bi             = 0;
        inter_comp_ctrls->do_global             = 1;

        inter_comp_ctrls->skip_on_ref_info    = 1;
        inter_comp_ctrls->use_rate            = 0;
        inter_comp_ctrls->fast_wedge_sign     = 1;
        inter_comp_ctrls->use_8bit_search     = 1;
        inter_comp_ctrls->pred0_to_pred1_mult = 4;
        inter_comp_ctrls->max_mv_length       = 32;
        inter_comp_ctrls->search_stage        = MD_STAGE_1;
        inter_comp_ctrls->inj_separate        = 0;
        inter_comp_ctrls->wedge_mv_search     = 0;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_num_same_ref_compound(uint8_t inter_comp_mode) {
    InterCompCtrls inter_comp_ctrls = {0};
    set_inter_comp_controls(&inter_comp_ctrls, inter_comp_mode);
    return inter_comp_ctrls.num_same_ref_compound;
}

/*
* return true if restoration filtering is enabled; false otherwise
  Used by signal_derivation_pre_analysis_oq and memory allocation
*/
uint8_t svt_aom_get_enable_restoration_default(EncMode enc_mode, uint8_t fast_decode, int8_t config_enable_restoration,
                                               uint8_t input_resolution) {
    if (config_enable_restoration != DEFAULT) {
        return config_enable_restoration;
    }

    return svt_aom_get_wn_filter_level_default(enc_mode, fast_decode, input_resolution) > 0;
}

uint8_t svt_aom_get_enable_restoration_rtc(EncMode enc_mode, int8_t config_enable_restoration,
                                           uint8_t input_resolution) {
    if (config_enable_restoration != DEFAULT) {
        return config_enable_restoration;
    }

    uint8_t wn = 0;
    for (int is_ref = 0; is_ref < 2; is_ref++) {
        wn = svt_aom_get_wn_filter_level_rtc(enc_mode, input_resolution, is_ref);
        if (wn) {
            break;
        }
    }
    return (wn > 0);
}

uint8_t svt_aom_get_enable_restoration_allintra(EncMode enc_mode, int8_t config_enable_restoration) {
    if (config_enable_restoration != DEFAULT) {
        return config_enable_restoration;
    }

    uint8_t wn = 0;
    for (int is_ref = 0; is_ref < 2; is_ref++) {
        wn = svt_aom_get_wn_filter_level_allintra(enc_mode);
        if (wn) {
            break;
        }
    }
    return (wn > 0);
}

uint8_t svt_aom_get_gdf_level_default(EncMode enc_mode) {
    uint8_t gdf_level;
    if (enc_mode <= ENC_M2) {
        gdf_level = 1;
    } else if (enc_mode <= ENC_M6) {
        gdf_level = 2;
    } else {
        gdf_level = 0;
    }
    return gdf_level;
}

uint8_t svt_aom_get_gdf_level_rtc(EncMode enc_mode) {
    uint8_t gdf_level;
    if (enc_mode <= ENC_M4) {
        gdf_level = 1;
    } else {
        gdf_level = 0;
    }
    return gdf_level;
}

uint8_t svt_aom_get_gdf_level_allintra(EncMode enc_mode) {
    uint8_t gdf_level;
    if (enc_mode <= ENC_M4) {
        gdf_level = 1;
    } else {
        gdf_level = 0;
    }
    return gdf_level;
}

// Applies --enable-gdf and fast-decode on top of the preset GDF level
uint8_t svt_aom_get_gdf_level_from_config(uint8_t gdf_level, int8_t config_enable_gdf, uint8_t fast_decode,
                                          ResolutionRange input_resolution) {
#if SHUT_GDF
    return 0;
#endif
    if (config_enable_gdf != DEFAULT) {
        return config_enable_gdf > 0 ? (gdf_level ? gdf_level : 1) : 0;
    }
    // No GDF with fast-decode 1 and 2 above 360p
    if (fast_decode && input_resolution > INPUT_SIZE_360p_RANGE) {
        return 0;
    }
    return gdf_level;
}

/******************************************************
* Derive Pre-Analysis settings for OQ for pcs
Input   : encoder mode and tune
Output  : Pre-Analysis signal(s)
******************************************************/
void svt_aom_sig_deriv_pre_analysis_pcs(PictureParentControlSet* pcs) {
    // Derive HME Flag
    // Set here to allocate resources for the downsampled pictures used in HME (generated in PictureAnalysis)
    // Will be later updated for SC/NSC in PictureDecisionProcess
    pcs->enable_hme_flag        = 1;
    pcs->enable_hme_level0_flag = 1;
    pcs->enable_hme_level1_flag = 1;
    pcs->enable_hme_level2_flag = 1;
    // Set here to allocate resources for the downsampled pictures used in HME (generated in PictureAnalysis)
    // Will be later updated for SC/NSC in PictureDecisionProcess
    pcs->tf_enable_hme_flag        = 1;
    pcs->tf_enable_hme_level0_flag = 1;
    pcs->tf_enable_hme_level1_flag = 1;
    pcs->tf_enable_hme_level2_flag = 1;
}

/******************************************************
* Derive Pre-Analysis settings for OQ for scs
Input   : encoder mode and tune
Output  : Pre-Analysis signal(s)
******************************************************/
void svt_aom_sig_deriv_pre_analysis_scs(SequenceControlSet* scs, int8_t enc_mode) {
    const bool allintra = scs->allintra;
    const bool rtc_tune = scs->static_config.rtc;

#if SHUT_RESTORATION
    scs->seq_header.enable_restoration = 0;
#else
    if (scs->static_config.enable_restoration_filtering == DEFAULT) {
        // As allocation has already happened based on the initial input resolution, the resolution
        // changes should not impact enabling restoration. For some presets, restoration is off for 8K
        // and above and memory allocation is not performed. So, if we switch to smaller resolution, we need
        // to keep restoration off
        ResolutionRange init_input_resolution;
        svt_aom_derive_input_resolution(&init_input_resolution,
                                        scs->max_initial_input_luma_width * scs->max_initial_input_luma_height);
        scs->seq_header.enable_restoration = allintra
            ? svt_aom_get_enable_restoration_allintra(enc_mode, scs->static_config.enable_restoration_filtering)
            : rtc_tune ? svt_aom_get_enable_restoration_rtc(
                             enc_mode, scs->static_config.enable_restoration_filtering, init_input_resolution)
                       : svt_aom_get_enable_restoration_default(enc_mode,
                                                                scs->static_config.fast_decode,
                                                                scs->static_config.enable_restoration_filtering,
                                                                init_input_resolution);
    } else {
        ResolutionRange fr_res;
        svt_aom_derive_input_resolution(&fr_res,
                                        scs->max_initial_input_luma_width * scs->max_initial_input_luma_height);
        uint8_t auto_en;
        if (allintra) {
            auto_en = svt_aom_get_enable_restoration_allintra(enc_mode, DEFAULT);
        } else if (rtc_tune) {
            auto_en = svt_aom_get_enable_restoration_rtc(enc_mode, DEFAULT, fr_res);
        } else {
            auto_en = svt_aom_get_enable_restoration_default(enc_mode, scs->static_config.fast_decode, DEFAULT, fr_res);
        }
        scs->seq_header.enable_restoration = (scs->static_config.enable_restoration_filtering && auto_en) ? 1 : 0;
    }
#endif

#if SHUT_CDEF
    scs->seq_header.cdef_level = 0;
#else
    if (scs->static_config.cdef_level == DEFAULT) {
        scs->seq_header.cdef_level = 1;
    } else {
        scs->seq_header.cdef_level = (uint8_t)(scs->static_config.cdef_level > 0);
    }
#endif
}

/*
* check if the reference picture is in same frame size
* true -- in same frame size
* false -- reference picture not exist or in difference frame size
*/
static bool svt_aom_is_ref_same_size(PictureControlSet* pcs, MV_REFERENCE_FRAME ref) {
    if (ref >= pcs->ppcs->av2_cm->ref_frames_info.num_total_refs) {
        return false;
    }
    // skip the checking if reference scaling is disabled
    if (pcs->ppcs->is_not_scaled) {
        return true;
    }
    if (pcs->slice_type != B_SLICE) {
        return false;
    }
    if (pcs->ref_pic_ptr_array[ref] == NULL) {
        return false;
    }

    ReferenceObject* ref_obj = (ReferenceObject*)pcs->ref_pic_ptr_array[ref]->object_ptr;
    if (ref_obj == NULL || ref_obj->reference_picture == NULL) {
        return false;
    }

    return ref_obj->reference_picture->width == pcs->ppcs->frame_width &&
        ref_obj->reference_picture->height == pcs->ppcs->frame_height;
}

// Smallest square block size the references used in the co-located superblock (0 when not available)
uint16_t svt_aom_get_ref_sb_min_sq_size(PictureControlSet* pcs, uint32_t sb_index) {
    if (pcs->slice_type == I_SLICE || !svt_aom_is_ref_same_size(pcs, 0)) {
        return 0;
    }
    uint16_t min_sq_size = ((ReferenceObject*)pcs->ref_pic_ptr_array[0]->object_ptr)->sb_min_sq_size[sb_index];
    if (pcs->slice_type == B_SLICE && svt_aom_is_ref_same_size(pcs, 1)) {
        min_sq_size = MIN(min_sq_size,
                          ((ReferenceObject*)pcs->ref_pic_ptr_array[1]->object_ptr)->sb_min_sq_size[sb_index]);
    }
    return min_sq_size;
}

// Return true if the passed dimensions require 8x8 blocks for conformance.
// The function assumes the max block size is 64x64 because ISLICEs do not use 128x128 blocks,
// even when enabled at the sequence level. The function is not NSQ aware.
// The aligned width / height can be either the picture width / height or the SB width / height. For memory
// allocation, we should use the picture width / height.
static bool dimensions_require_8x8(const uint16_t aligned_width, const uint16_t aligned_height) {
    // start checking if 64x64 is allowed b/c we don't use 128x128 for ISLICE
    const uint16_t start_bsize     = 64;
    uint16_t       leftover_width  = (aligned_width % start_bsize);
    uint16_t       leftover_height = (aligned_height % start_bsize);
    for (uint16_t half_bsize = start_bsize >> 1; half_bsize >= 8; half_bsize >>= 1) {
        // If allowable block size is found, don't require 8x8
        if ((leftover_width == 0 || leftover_width > half_bsize) &&
            (leftover_height == 0 || leftover_height > half_bsize)) {
            return false;
        }
        leftover_width  = leftover_width % half_bsize;
        leftover_height = leftover_height % half_bsize;
    }
    // No allowable block size from 16x16-64x64 was found; therefore, require 8x8
    return true;
}

static void set_depth_removal_level_controls(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                             uint8_t depth_removal_level) {
    DepthRemovalCtrls* depth_removal_ctrls = &ctx->depth_removal_ctrls;
    if (pcs->slice_type == I_SLICE) {
        depth_removal_ctrls->enabled = 0;
    } else {
        uint32_t sb_size = 64 * 64;

        uint64_t disallow_4x4_cost_th_multiplier         = 0;
        uint64_t disallow_below_16x16_cost_th_multiplier = 0;
        uint64_t disallow_below_32x32_cost_th_multiplier = 0;
        uint64_t disallow_below_64x64_cost_th_multiplier = 0;

        int64_t dev_16x16_to_8x8_th   = MAX_SIGNED_VALUE;
        int64_t dev_32x32_to_16x16_th = MAX_SIGNED_VALUE;
        int64_t dev_32x32_to_8x8_th   = MAX_SIGNED_VALUE;

        int8_t qp_scale_factor = 0;

        uint16_t base_q_idx            = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;
        uint32_t normalized_base_q_idx = normalize_qindex_to_8bit(base_q_idx,
                                                                  pcs->scs->static_config.encoder_bit_depth);

        // modulate the depth-removal level using: (1) tpl-information, specifically the SB delta-qp, and (2) the high-freq information
        if (pcs->ppcs->av2_cm->delta_q_info.delta_q_present_flag || pcs->ppcs->r0_delta_qp_md) {
            // The AV2 quantizer step doubles every 24 q-index (~3% per step). -8 / -4 / -2 steps (a ~20% / ~10% / ~5%
            // smaller quantizer) match the -12 / -6 / -3 q-index thresholds SVT-AV1 uses at the test QPs.
            const int diff = (int)ctx->sb_ptr->qindex - (int)base_q_idx;

            if (diff <= -8) {
                depth_removal_level = MAX(0, (int)depth_removal_level - 4);
            } else if (diff <= -4) {
                depth_removal_level = MAX(0, (int)depth_removal_level - 3);
            } else if (diff <= -2) {
                depth_removal_level = MAX(0, (int)depth_removal_level - 2);
            } else if (diff < 0) {
                depth_removal_level = MAX(0, (int)depth_removal_level - 1);
            }
        }

        switch (depth_removal_level) {
        case 0:
            depth_removal_ctrls->enabled = 0;
            break;

        case 1:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 0;
            disallow_below_32x32_cost_th_multiplier = 0;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 0;
            dev_32x32_to_16x16_th                   = 0;
            qp_scale_factor                         = 1;
            break;

        case 2:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 0;
            disallow_below_32x32_cost_th_multiplier = 0;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 10;
            dev_32x32_to_16x16_th                   = 0;
            qp_scale_factor                         = 1;
            break;
        case 3:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 0;
            disallow_below_32x32_cost_th_multiplier = 0;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 20;
            dev_32x32_to_16x16_th                   = 0;
            qp_scale_factor                         = 1;
            break;
        case 4:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 0;
            disallow_below_32x32_cost_th_multiplier = 0;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 30;
            dev_32x32_to_16x16_th                   = 0;
            qp_scale_factor                         = 1;
            break;
        case 5:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 6;
            disallow_below_32x32_cost_th_multiplier = 6;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 40;
            dev_32x32_to_16x16_th                   = 0;
            qp_scale_factor                         = 1;
            break;
        case 6:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 6;
            disallow_below_32x32_cost_th_multiplier = 6;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 50;
            dev_32x32_to_16x16_th                   = 25;
            qp_scale_factor                         = 1;
            break;
        case 7:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 6;
            disallow_below_32x32_cost_th_multiplier = 6;
            disallow_below_64x64_cost_th_multiplier = 0;
            dev_16x16_to_8x8_th                     = 50;
            dev_32x32_to_16x16_th                   = 25;
            qp_scale_factor                         = 2;
            break;
        case 8:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 16;
            disallow_below_32x32_cost_th_multiplier = 8;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 100;
            dev_32x32_to_16x16_th                   = 50;
            qp_scale_factor                         = 3;
            break;
        case 9:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 32;
            disallow_below_32x32_cost_th_multiplier = 8;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 100;
            dev_32x32_to_16x16_th                   = 50;
            qp_scale_factor                         = 3;
            break;
        case 10:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 128;
            disallow_below_32x32_cost_th_multiplier = 8;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 200;
            dev_32x32_to_16x16_th                   = 75;
            qp_scale_factor                         = 3;
            break;
        case 11:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 128;
            disallow_below_32x32_cost_th_multiplier = 8;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 250;
            dev_32x32_to_16x16_th                   = 125;
            qp_scale_factor                         = 3;
            break;
        case 12:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 128;
            disallow_below_32x32_cost_th_multiplier = 16;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 250;
            dev_32x32_to_16x16_th                   = 150;
            qp_scale_factor                         = 4;
            break;
        case 13:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 256;
            disallow_below_32x32_cost_th_multiplier = 16;
            disallow_below_64x64_cost_th_multiplier = 8;
            dev_16x16_to_8x8_th                     = 250;
            dev_32x32_to_16x16_th                   = 150;
            qp_scale_factor                         = 4;
            break;
        case 14:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 256;
            disallow_below_32x32_cost_th_multiplier = 16;
            disallow_below_64x64_cost_th_multiplier = 16;
            dev_16x16_to_8x8_th                     = 250;
            dev_32x32_to_16x16_th                   = 150;
            qp_scale_factor                         = 4;
            break;
        case 15:
            depth_removal_ctrls->enabled            = 1;
            disallow_4x4_cost_th_multiplier         = 64;
            disallow_below_16x16_cost_th_multiplier = 384;
            disallow_below_32x32_cost_th_multiplier = 24;
            disallow_below_64x64_cost_th_multiplier = 24;
            dev_16x16_to_8x8_th                     = 300;
            dev_32x32_to_16x16_th                   = 200;
            qp_scale_factor                         = 4;
            break;
        }
        if (depth_removal_ctrls->enabled) {
            // Actual SB dimensions (SBs at the picture edges may be incomplete)
            const uint16_t sb_width  = get_visible_sb_width(pcs->ppcs, ctx->sb_origin_x);
            const uint16_t sb_height = get_visible_sb_height(pcs->ppcs, ctx->sb_origin_y);

            // Use info from ref. frames (if available)
            bool use_ref_info = true;
            if (use_ref_info) {
                const bool is_ref_l0_avail = svt_aom_is_ref_same_size(pcs, 0);
                const bool is_ref_l1_avail = svt_aom_is_ref_same_size(pcs, 1);

                if (pcs->slice_type != I_SLICE && is_ref_l0_avail) {
                    ReferenceObject* ref_obj_l0 = (ReferenceObject*)pcs->ref_pic_ptr_array[0]->object_ptr;

                    uint16_t sb_min_sq_size = (uint16_t)~0;

                    if (abs((int)(pcs->picture_number - ref_obj_l0->ref_poc)) <= 1) {
                        sb_min_sq_size = ref_obj_l0->sb_min_sq_size[ctx->sb_index];
                    }

                    if (pcs->slice_type == B_SLICE && is_ref_l1_avail) {
                        ReferenceObject* ref_obj_l1 = (ReferenceObject*)pcs->ref_pic_ptr_array[1]->object_ptr;

                        if (abs((int)(pcs->picture_number - ref_obj_l1->ref_poc)) <= 1) {
                            sb_min_sq_size = MIN(sb_min_sq_size, ref_obj_l1->sb_min_sq_size[ctx->sb_index]);
                        }
                    }

                    if (sb_min_sq_size != (uint16_t)~0) {
                        if (sb_min_sq_size >= 64) {
                            dev_32x32_to_16x16_th = dev_32x32_to_16x16_th + 5;
                            dev_16x16_to_8x8_th   = dev_16x16_to_8x8_th + 20;
                        } else if (sb_min_sq_size >= 32) {
                            dev_16x16_to_8x8_th = dev_16x16_to_8x8_th + 15;
                        }
                    }
                }
            }
            uint32_t dist_64, dist_32, dist_16, dist_8, me_8x8_cost_variance;
            if (pcs->scs->super_block_size == 64) {
                dist_64              = pcs->ppcs->me_64x64_distortion[ctx->sb_index];
                dist_32              = pcs->ppcs->me_32x32_distortion[ctx->sb_index];
                dist_16              = pcs->ppcs->me_16x16_distortion[ctx->sb_index];
                dist_8               = pcs->ppcs->me_8x8_distortion[ctx->sb_index];
                me_8x8_cost_variance = pcs->ppcs->me_8x8_cost_variance[ctx->sb_index];
            } else {
                get_sb_me_data(pcs, ctx, &dist_64, &dist_32, &dist_16, &dist_8, &me_8x8_cost_variance);
            }

            //dev_16x16_to_8x8_th , dev_32x32_to_16x16_th = f(me_8x8_cost_variance)
            // signed: 63 - (qp + 10) drops below 1 at high QP and must clamp to 1, not wrap around
            const int32_t qp_term = MAX(63 - ((int32_t)(normalized_base_q_idx >> 2) + 10), 1);
            me_8x8_cost_variance /= qp_term;
            if (me_8x8_cost_variance < LOW_8x8_DIST_VAR_TH) {
                dev_16x16_to_8x8_th = dev_16x16_to_8x8_th << 2;
            } else if (me_8x8_cost_variance < HIGH_8x8_DIST_VAR_TH) {
                dev_16x16_to_8x8_th   = dev_16x16_to_8x8_th << 1;
                dev_32x32_to_16x16_th = dev_32x32_to_16x16_th >> 1;
            } else {
                dev_16x16_to_8x8_th   = 0;
                dev_32x32_to_16x16_th = 0;
            }

            //dev_16x16_to_8x8_th , dev_32x32_to_16x16_th = f(QP)
            dev_16x16_to_8x8_th *= MAX(qp_term >> 4, 1) * qp_scale_factor;
            dev_32x32_to_16x16_th *= MAX(qp_term >> 4, 1) * qp_scale_factor;
            // dev_32x32_to_8x8_th = f(dev_32x32_to_16x16_th); a bit higher
            dev_32x32_to_8x8_th = (dev_32x32_to_16x16_th * ((1 << 2) + 1)) >> 2;

            // QP term of the thresholds: the SAD worth of 256 bits at the SB q-index (8-bit sad-per-bit, as the ME
            // distortions are 8-bit)
            const uint32_t sb_q8     = normalize_qindex_to_8bit(ctx->sb_ptr->qindex,
                                                                pcs->scs->static_config.encoder_bit_depth);
            const uint64_t lambda_th = (uint64_t)svt_aom_get_sad_per_bit(sb_q8, 0) << 8;
            uint64_t       disallow_below_16x16_cost_th = disallow_below_16x16_cost_th_multiplier
                ? (sb_size >> 3) * disallow_below_16x16_cost_th_multiplier + lambda_th
                : 0;
            uint64_t       disallow_below_32x32_cost_th = disallow_below_32x32_cost_th_multiplier
                ? (sb_size >> 3) * disallow_below_32x32_cost_th_multiplier + lambda_th
                : 0;
            uint64_t       disallow_below_64x64_cost_th = disallow_below_64x64_cost_th_multiplier
                ? (sb_size >> 3) * disallow_below_64x64_cost_th_multiplier + lambda_th
                : 0;

            uint64_t cost_64x64 = dist_64;
            uint64_t cost_32x32 = dist_32;
            uint64_t cost_16x16 = dist_16;
            uint64_t cost_8x8   = dist_8;

            int64_t dev_32x32_to_16x16 = (int64_t)(((int64_t)MAX(cost_32x32, 1) - (int64_t)MAX(cost_16x16, 1)) * 1000) /
                (int64_t)MAX(cost_16x16, 1);

            int64_t dev_32x32_to_8x8 = (int64_t)(((int64_t)MAX(cost_32x32, 1) - (int64_t)MAX(cost_8x8, 1)) * 1000) /
                (int64_t)MAX(cost_8x8, 1);

            int64_t dev_16x16_to_8x8 = (int64_t)(((int64_t)MAX(cost_16x16, 1) - (int64_t)MAX(cost_8x8, 1)) * 1000) /
                (int64_t)MAX(cost_8x8, 1);

            // Enable depth removal at a given depth if the entire SB can be covered by blocks of that size (to avoid
            // disallowing necessary blocks).
            depth_removal_ctrls->disallow_below_64x64 = (((sb_width % 64) == 0 || (sb_width % 64) > 32) &&
                                                         ((sb_height % 64) == 0 || (sb_height % 64) > 32))
                ? (depth_removal_ctrls->disallow_below_64x64 || cost_64x64 < disallow_below_64x64_cost_th)
                : 0;

            depth_removal_ctrls->disallow_below_32x32 = (((sb_width % 32) == 0 || (sb_width % 32) > 16) &&
                                                         ((sb_height % 32) == 0 || (sb_height % 32) > 16))
                ? (depth_removal_ctrls->disallow_below_32x32 || cost_32x32 < disallow_below_32x32_cost_th ||
                   (dev_32x32_to_16x16 < dev_32x32_to_16x16_th && dev_32x32_to_8x8 < dev_32x32_to_8x8_th))
                : 0;

            // Must check disallow_8x8 on an SB level. If a preset wants 8x8 off, it may still be required at the
            // picture edge if the SB width/height is <=8 (to ensure that there is a conformant block to encode
            // for those dimensions). Use the SB width/height so that 8x8 can still be skipped for all complete
            // SBs and used only for the incomplete blocks that require 8x8 for conformance.
            depth_removal_ctrls->disallow_below_16x16 = (!dimensions_require_8x8(sb_width, sb_height))
                ? (depth_removal_ctrls->disallow_below_16x16 || cost_16x16 < disallow_below_16x16_cost_th ||
                   dev_16x16_to_8x8 < dev_16x16_to_8x8_th)
                : 0;

            if (disallow_4x4_cost_th_multiplier) {
                uint64_t disallow_4x4_cost_th = (sb_size >> 1) * disallow_4x4_cost_th_multiplier + lambda_th;

                if (cost_8x8 < disallow_4x4_cost_th && me_8x8_cost_variance < LOW_8x8_DIST_VAR_TH) {
                    depth_removal_ctrls->disallow_below_8x8 = 1;
                }
            }
        }
    }
}

/*
 * Control MD ME refinement for blocks without an exact PA ME footprint.
 */
static void md_me_refinement_controls(ModeDecisionContext* ctx, uint8_t md_me_refinement_level) {
    MdMeRefinementCtrls* md_me_refinement_ctrls = &ctx->md_me_refinement_ctrls;

    switch (md_me_refinement_level) {
    case 0:
        md_me_refinement_ctrls->enabled = 0;
        break;
    case 1:
        md_me_refinement_ctrls->enabled                = 1;
        md_me_refinement_ctrls->dist_type              = VAR;
        md_me_refinement_ctrls->full_pel_search_width  = 32;
        md_me_refinement_ctrls->full_pel_search_height = 16;
        break;
    case 2:
        md_me_refinement_ctrls->enabled                = 1;
        md_me_refinement_ctrls->dist_type              = VAR;
        md_me_refinement_ctrls->full_pel_search_width  = 16;
        md_me_refinement_ctrls->full_pel_search_height = 8;
        break;
    case 3:
        md_me_refinement_ctrls->enabled                = 1;
        md_me_refinement_ctrls->dist_type              = VAR;
        md_me_refinement_ctrls->full_pel_search_width  = 8;
        md_me_refinement_ctrls->full_pel_search_height = 4;
        break;
    default:
        assert(0);
        break;
    }
}

void svt_aom_md_pme_search_controls(ModeDecisionContext* ctx, uint8_t md_pme_level) {
    MdPmeCtrls* md_pme_ctrls = &ctx->md_pme_ctrls;

    switch (md_pme_level) {
    case 0:
        md_pme_ctrls->enabled = 0;
        break;
    case 1:
        md_pme_ctrls->enabled                      = 1;
        md_pme_ctrls->dist_type                    = VAR;
        md_pme_ctrls->full_pel_search_width        = 9;
        md_pme_ctrls->full_pel_search_height       = 9;
        md_pme_ctrls->early_check_mv_th_multiplier = MIN_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_cost_th     = MAX_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_mv_th       = MIN_SIGNED_VALUE;
        md_pme_ctrls->post_fp_pme_to_me_cost_th    = MAX_SIGNED_VALUE;
        md_pme_ctrls->post_fp_pme_to_me_mv_th      = MIN_SIGNED_VALUE;
        md_pme_ctrls->sa_q_weight                  = 0;
        break;
    case 2:
        md_pme_ctrls->enabled                      = 1;
        md_pme_ctrls->dist_type                    = VAR;
        md_pme_ctrls->full_pel_search_width        = 9;
        md_pme_ctrls->full_pel_search_height       = 9;
        md_pme_ctrls->early_check_mv_th_multiplier = MIN_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_cost_th     = MAX_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_mv_th       = MIN_SIGNED_VALUE;
        md_pme_ctrls->post_fp_pme_to_me_cost_th    = MAX_SIGNED_VALUE;
        md_pme_ctrls->post_fp_pme_to_me_mv_th      = MIN_SIGNED_VALUE;
        md_pme_ctrls->sa_q_weight                  = 1;
        break;
    case 3:
        md_pme_ctrls->enabled                      = 1;
        md_pme_ctrls->dist_type                    = VAR;
        md_pme_ctrls->full_pel_search_width        = 9;
        md_pme_ctrls->full_pel_search_height       = 7;
        md_pme_ctrls->early_check_mv_th_multiplier = MIN_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_cost_th     = MAX_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_mv_th       = 16;
        md_pme_ctrls->post_fp_pme_to_me_cost_th    = 50;
        md_pme_ctrls->post_fp_pme_to_me_mv_th      = MIN_SIGNED_VALUE;
        md_pme_ctrls->sa_q_weight                  = 1;
        break;
    case 4:
        md_pme_ctrls->enabled                      = 1;
        md_pme_ctrls->dist_type                    = VAR;
        md_pme_ctrls->full_pel_search_width        = 7;
        md_pme_ctrls->full_pel_search_height       = 5;
        md_pme_ctrls->early_check_mv_th_multiplier = MIN_SIGNED_VALUE;
        md_pme_ctrls->pre_fp_pme_to_me_cost_th     = 25;
        md_pme_ctrls->pre_fp_pme_to_me_mv_th       = 16;
        md_pme_ctrls->post_fp_pme_to_me_cost_th    = 50;
        md_pme_ctrls->post_fp_pme_to_me_mv_th      = 32;
        md_pme_ctrls->sa_q_weight                  = 1;
        break;
    case 5:
        md_pme_ctrls->enabled                      = 1;
        md_pme_ctrls->dist_type                    = VAR;
        md_pme_ctrls->full_pel_search_width        = 7;
        md_pme_ctrls->full_pel_search_height       = 5;
        md_pme_ctrls->early_check_mv_th_multiplier = 64;
        md_pme_ctrls->pre_fp_pme_to_me_cost_th     = 25;
        md_pme_ctrls->pre_fp_pme_to_me_mv_th       = 16;
        md_pme_ctrls->post_fp_pme_to_me_cost_th    = 50;
        md_pme_ctrls->post_fp_pme_to_me_mv_th      = 32;
        md_pme_ctrls->sa_q_weight                  = 1;
        break;
    default:
        assert(0);
        break;
    }
}

/*
 * Control Subpel search of ME MV(s)
 */
static void md_subpel_me_controls(ModeDecisionContext* ctx, uint8_t md_subpel_me_level) {
    MdSubPelSearchCtrls* md_subpel_me_ctrls = &ctx->md_subpel_me_ctrls;

    switch (md_subpel_me_level) {
    case 0:
        md_subpel_me_ctrls->enabled = 0;
        break;
    case 1:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_8_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 2;
        md_subpel_me_ctrls->max_precision         = EIGHTH_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 0;
        break;
    case 2:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_8_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 2;
        md_subpel_me_ctrls->max_precision         = EIGHTH_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 1;
        break;
    case 3:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_4_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 2;
        md_subpel_me_ctrls->max_precision         = EIGHTH_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 1;
        break;
    case 4:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_4_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 2;
        md_subpel_me_ctrls->max_precision         = QUARTER_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 1;
        break;
    case 5:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_4_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 1;
        md_subpel_me_ctrls->max_precision         = QUARTER_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 1;
        break;
    case 6:
        md_subpel_me_ctrls->enabled               = 1;
        md_subpel_me_ctrls->subpel_search_type    = USE_4_TAPS;
        md_subpel_me_ctrls->subpel_iters_per_step = 1;
        md_subpel_me_ctrls->max_precision         = HALF_PEL;
        md_subpel_me_ctrls->skip_pruned_refs      = 1;
        break;
    default:
        assert(0);
        break;
    }
}

/*
 * Control Subpel search of PME MV(s)
 */
static void md_subpel_pme_controls(ModeDecisionContext* ctx, uint8_t md_subpel_pme_level) {
    MdSubPelSearchCtrls* md_subpel_pme_ctrls = &ctx->md_subpel_pme_ctrls;

    switch (md_subpel_pme_level) {
    case 0:
        md_subpel_pme_ctrls->enabled = 0;
        break;
    case 1:
        md_subpel_pme_ctrls->enabled               = 1;
        md_subpel_pme_ctrls->subpel_search_type    = USE_8_TAPS;
        md_subpel_pme_ctrls->subpel_iters_per_step = 2;
        md_subpel_pme_ctrls->max_precision         = EIGHTH_PEL;
        md_subpel_pme_ctrls->skip_pruned_refs      = 0;
        break;
    case 2:
        md_subpel_pme_ctrls->enabled               = 1;
        md_subpel_pme_ctrls->subpel_search_type    = USE_8_TAPS;
        md_subpel_pme_ctrls->subpel_iters_per_step = 2;
        md_subpel_pme_ctrls->max_precision         = QUARTER_PEL;
        md_subpel_pme_ctrls->skip_pruned_refs      = 0;
        break;
    case 3:
        md_subpel_pme_ctrls->enabled               = 1;
        md_subpel_pme_ctrls->subpel_search_type    = USE_8_TAPS;
        md_subpel_pme_ctrls->subpel_iters_per_step = 2;
        md_subpel_pme_ctrls->max_precision         = HALF_PEL;
        md_subpel_pme_ctrls->skip_pruned_refs      = 0;
        break;
    default:
        assert(0);
        break;
    }
}

/*
 * Control RDOQ
 */
static void set_rdoq_controls(ModeDecisionContext* ctx, uint8_t rdoq_level) {
    RdoqCtrls* rdoq_ctrls = &ctx->rdoq_ctrls;

    switch (rdoq_level) {
    case 0:
        rdoq_ctrls->enabled = 0;
        break;
    case 1:
        rdoq_ctrls->enabled = 1;
        break;
    default:
        assert(0);
        break;
    }
}

/*
 * Control TCQ
*/
static void set_tcq_controls(ModeDecisionContext* ctx, uint8_t tcq_level, uint32_t encoder_bit_depth) {
    TcqCtrls* tcq_ctrls = &ctx->tcq_ctrls;

    switch (tcq_level) {
    case 0:
        tcq_ctrls->enabled = 0;
        break;
    case 1:
        tcq_ctrls->enabled          = 1;
        tcq_ctrls->dead_zoning_q_th = 0;
        break;
    case 2:
        tcq_ctrls->enabled          = 1;
        tcq_ctrls->dead_zoning_q_th = 185;
        break;
    default:
        assert(0);
        break;
    }

    // Adjust the the th for 10b - Revist for  SVT_8_BIT_MD  CHKN_TODO_10B
    if (tcq_ctrls->enabled && tcq_ctrls->dead_zoning_q_th) {
        tcq_ctrls->dead_zoning_q_th += svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth);
    }
}

void svt_aom_set_txt_controls(ModeDecisionContext* ctx, uint8_t txt_level, uint32_t encoder_bit_depth) {
    TxtControls* txt_ctrls = &ctx->txt_ctrls;

    switch (txt_level) {
    case 0:
        txt_ctrls->enabled                   = 0;
        txt_ctrls->pre_trellis_exit_th_best  = 0;
        txt_ctrls->pre_trellis_exit_th_empty = 0;
        break;
    case 1:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 0;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 0;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 0;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 0;
        txt_ctrls->satd_early_exit_th_inter           = 0;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 2: // level 1 with the exits before the trellis
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 0;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 0;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 0;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 0;
        txt_ctrls->satd_early_exit_th_inter           = 0;
        txt_ctrls->pre_trellis_exit_th_best           = 25;
        txt_ctrls->pre_trellis_exit_th_empty          = 40;
        break;
    case 3: // level 4 with the exit before the trellis
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 5;
        txt_ctrls->satd_early_exit_th_inter           = 3;
        txt_ctrls->pre_trellis_exit_th_best           = 25;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 4:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 5;
        txt_ctrls->satd_early_exit_th_inter           = 3;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 5:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 5;
        txt_ctrls->satd_early_exit_th_inter           = 2;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 6:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 5;
        txt_ctrls->satd_early_exit_th_inter           = 1;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 7:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 0;
        txt_ctrls->eob_adapt_skip_tx_search           = 0;
        txt_ctrls->skip_tx_search_max_eob             = 0;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 4;
        txt_ctrls->satd_early_exit_th_inter           = 1;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    case 8:
        txt_ctrls->enabled                            = 1;
        txt_ctrls->skip_tx_search                     = 1;
        txt_ctrls->eob_adapt_skip_tx_search           = 1;
        txt_ctrls->skip_tx_search_max_eob             = 256;
        txt_ctrls->prune_ist_stx_zero_eob             = 1;
        txt_ctrls->intra_idtx_off                     = 1;
        txt_ctrls->skip_pixel_dist_calc_using_tx_dist = 1;
        txt_ctrls->use_tx_result_cache_qidx_th        = 210;
        txt_ctrls->skip_tx_search_prev_no_coeff       = 1;
        txt_ctrls->prune_tx_rd_eval_sec_tx_sse        = 1;
        txt_ctrls->inter_axis_search                  = 0;
        txt_ctrls->satd_early_exit_th_intra           = 4;
        txt_ctrls->satd_early_exit_th_inter           = 1;
        txt_ctrls->pre_trellis_exit_th_best           = 0;
        txt_ctrls->pre_trellis_exit_th_empty          = 0;
        break;
    default:
        assert(0);
        break;
    }

    if (txt_ctrls->use_tx_result_cache_qidx_th) {
        txt_ctrls->use_tx_result_cache_qidx_th += svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth);
    }
}

// Inter IST search speed level: 0 off, 1 DCT_DCT IST pruned by the primary RD
uint8_t svt_aom_get_inter_ist_level_default(EncMode enc_mode) {
    if (enc_mode <= ENC_MR) {
        return 0;
    } else {
        return 1;
    }
}

void svt_aom_set_ist_controls(ModeDecisionContext* ctx, uint8_t inter_ist_level) {
    IstCtrls* ist_ctrls = &ctx->ist_ctrls;

    ist_ctrls->inter_prune_by_dct_rd = inter_ist_level >= 1;
}

uint8_t svt_aom_get_cctx_level_default(EncMode enc_mode, uint8_t is_base) {
    uint8_t cctx_level;

    if (enc_mode <= ENC_M2) {
        cctx_level = 1;
    } else if (enc_mode <= ENC_M6) {
        cctx_level = is_base ? 1 : 0;
    } else {
        cctx_level = 0;
    }

    return cctx_level;
}

uint8_t svt_aom_get_cctx_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t cctx_level = 0;
    return cctx_level;
}

uint8_t svt_aom_get_cctx_level_allintra(EncMode enc_mode) {
    uint8_t cctx_level = 0;

    if (enc_mode <= ENC_M3) {
        cctx_level = 1;
    } else {
        cctx_level = 0;
    }
    return cctx_level;
}

void svt_aom_set_cctx_controls(ModeDecisionContext* ctx, uint8_t cctx_level) {
    CctxControls* cctx_ctrls = &ctx->cctx_ctrls;

    switch (cctx_level) {
    case 0:
        cctx_ctrls->enabled       = 0;
        cctx_ctrls->rot_rho_th    = 0;
        cctx_ctrls->rot_sign_only = false;
        break;
    case 1:
        // Level 1 with the rotations gated by the U/V coefficient correlation
        cctx_ctrls->enabled       = 1;
        cctx_ctrls->rot_rho_th    = 20;
        cctx_ctrls->rot_sign_only = true;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_txs_level_default(EncMode enc_mode, uint8_t is_base, uint8_t is_not_last_layer, int32_t qp,
                                      int32_t frame_qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod,
                                      uint8_t sc_class1) {
    uint8_t txs_level;

    if (enc_mode <= ENC_MRVS) {
        txs_level = 2;
    } else if (enc_mode <= ENC_MRS) {
        txs_level = 3;
    } else if (enc_mode <= ENC_MR) {
        txs_level = 4;
    } else if (enc_mode <= ENC_M0) {
        txs_level = is_not_last_layer ? 5 : 6;
    } else if (enc_mode <= ENC_M1) {
        txs_level = is_base ? 5 : 6;
    } else if (enc_mode <= ENC_M1 || (sc_class1 && enc_mode <= ENC_M4)) {
        txs_level = 8;
    } else if (enc_mode <= ENC_M5) {
        txs_level = sc_class1 ? 10 : 0;
    } else {
        txs_level = 0;
    }
    // QP-banding (not applied to screen content)
    if (seq_qp_mod && !sc_class1 && !(enc_mode <= ENC_MR)) {
        const int32_t qp_bd_offset = svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth);
        if (!(enc_mode <= ENC_M1) && qp <= 120 + qp_bd_offset) {
            txs_level = 0;
        } else if (frame_qp <= 113 + qp_bd_offset) {
            txs_level = txs_level ? MAX(7, txs_level) : txs_level;
        } else if (frame_qp <= 135 + qp_bd_offset) {
            txs_level = txs_level ? MAX(6, txs_level) : txs_level;
        }
    }

    return txs_level;
}

uint8_t svt_aom_get_txs_level_rtc(EncMode enc_mode) {
    uint8_t txs_level;

    if (enc_mode <= ENC_MRVS) {
        txs_level = 1;
    } else {
        txs_level = 0;
    }

    return txs_level;
}

uint8_t svt_aom_get_txs_level_allintra(EncMode enc_mode, int32_t qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod) {
    uint8_t txs_level;

    if (enc_mode <= ENC_MRVS) {
        txs_level = 1;
    } else if (enc_mode <= ENC_M1) {
        txs_level = 5;
    } else if (enc_mode <= ENC_M2) {
        txs_level = 8;
    } else {
        txs_level = 0;
    }
    // QP-banding
    if (seq_qp_mod && !(enc_mode <= ENC_MR)) {
        const int32_t qp_bd_offset = svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth);
        if (qp <= 120 + qp_bd_offset) {
            txs_level = 0;
        } else if (qp <= 135 + qp_bd_offset) {
            txs_level = txs_level ? MAX(7, txs_level) : txs_level;
        }
    }

    return txs_level;
}

static void set_interpolation_search_level_ctrls(ModeDecisionContext* ctx, uint8_t interpolation_search_level) {
    InterpolationSearchCtrls* ifs_ctrls = &ctx->ifs_ctrls;

    switch (interpolation_search_level) {
    case 0:
        ifs_ctrls->level = IFS_OFF;
        break;
    case 1:
        ifs_ctrls->level = IFS_MDS0;
        break;
    case 2:
        ifs_ctrls->level = IFS_MDS1;
        break;
    case 3:
        ifs_ctrls->level = IFS_MDS2;
        break;
    case 4:
        ifs_ctrls->level = IFS_MDS3;
        break;
    default:
        assert(0);
        break;
    }
}

#define MAX_WARP_LVL 8

uint8_t svt_aom_get_wm_level_default(EncMode enc_mode, uint8_t is_base, uint8_t is_not_last_layer, uint8_t sc_class1,
                                     int32_t qp, uint32_t encoder_bit_depth, uint8_t seq_qp_mod) {
    uint8_t wm_level;
    if (sc_class1) {
        if (enc_mode <= ENC_MRS) {
            wm_level = 1;
        } else if (enc_mode <= ENC_M0) {
            wm_level = 2;
        } else if (enc_mode <= ENC_M1) {
            wm_level = is_base ? 4 : is_not_last_layer ? 5 : 7;
        } else if (enc_mode <= ENC_M4) {
            wm_level = is_base ? 5 : 7;
        } else if (enc_mode <= ENC_M5) {
            wm_level = is_base ? 6 : 7;
        } else if (enc_mode <= ENC_M6) {
            wm_level = is_base ? 6 : is_not_last_layer ? 7 : 0;
        } else {
            wm_level = 0;
        }
    } else {
        if (enc_mode <= ENC_MRS) {
            wm_level = 1;
        } else if (enc_mode <= ENC_M0) {
            wm_level = is_not_last_layer ? 3 : 7;
        } else if (enc_mode <= ENC_M2) {
            wm_level = is_base ? 4 : is_not_last_layer ? 5 : 7;
        } else if (enc_mode <= ENC_M5) {
            wm_level = is_base ? 6 : is_not_last_layer ? 7 : 0;
        } else if (enc_mode <= ENC_M6) {
            wm_level = is_not_last_layer ? 7 : 0;
        } else {
            wm_level = 0;
        }
    }
    // QP-banding
    if (seq_qp_mod && !(enc_mode <= ENC_M0) && enc_mode <= ENC_M1 &&
        qp <= 190 + svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth)) {
        wm_level = wm_level ? MAX(5, wm_level) : wm_level;
    } else if (seq_qp_mod && !(enc_mode <= ENC_M2) &&
               qp <= 120 + svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth)) {
        wm_level = wm_level ? MAX(MAX_WARP_LVL, wm_level) : wm_level;
    }
    return wm_level;
}

uint8_t svt_aom_get_cwp_level_default(EncMode enc_mode, uint8_t sc_class1) {
    uint8_t cwp_level;

    if (sc_class1) {
        if (enc_mode <= ENC_M4) {
            cwp_level = 2;
        } else {
            cwp_level = 0;
        }
    } else {
        if (enc_mode <= ENC_MR) {
            cwp_level = 2;
        } else {
            cwp_level = 0;
        }
    }

    return cwp_level;
}

uint8_t svt_aom_get_cwp_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    // CWP is not used in the RTC path
    uint8_t cwp_level = 0;
    return cwp_level;
}

uint8_t svt_aom_get_cwp_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    // CWP is an inter tool, so it is not used in the all-intra path
    uint8_t cwp_level = 0;
    return cwp_level;
}

uint8_t svt_aom_get_tip_level(EncMode enc_mode) {
    uint8_t tip_level = 0;
    if (enc_mode <= ENC_M0) {
        tip_level = 2;
    } else if (enc_mode <= ENC_M3) {
        tip_level = 3;
    } else if (enc_mode <= ENC_M6) {
        tip_level = 5;
    } else {
        tip_level = 6;
    }
    return tip_level;
}

void set_tip_ctrls(TipCtrls* ctrls, uint8_t tip_level) {
    switch (tip_level) {
    case 0:
        ctrls->enabled                  = 0;
        ctrls->hole_fill                = 0;
        ctrls->newmv_search_range       = 0;
        ctrls->tip_refinemv             = 0;
        ctrls->output_early_term_margin = -1;
        ctrls->output_rank_band_period  = 0;
        ctrls->output_pre_check_margin  = -1;
        ctrls->tip_first_max_run        = 0;
        ctrls->tip_first_zero_offset    = 0;
        ctrls->output_reuse_ref_build   = 0;
        ctrls->tip_first_margin_pct     = 0;
        ctrls->tip_first_follow_parent  = 0;
        ctrls->unit_memo                = 0;
        ctrls->part_breakout            = 0;
        ctrls->one_sided_all            = 0;
        ctrls->md0_tip_frame_copy       = 0;
        ctrls->mds3_max_tip_delta       = 0;
        break;
    case 1:
        ctrls->enabled                  = 1;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = INT_MAX;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = -1;
        ctrls->output_rank_band_period  = 0;
        ctrls->output_pre_check_margin  = -1;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 0;
        ctrls->output_reuse_ref_build   = 0;
        ctrls->tip_first_margin_pct     = 1;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 0;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 0;
        ctrls->mds3_max_tip_delta       = 0;
        break;
    case 2:
        ctrls->enabled                  = 1;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = 4;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = -1;
        ctrls->output_rank_band_period  = 8;
        ctrls->output_pre_check_margin  = -1;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 0;
        ctrls->output_reuse_ref_build   = 0;
        ctrls->tip_first_margin_pct     = 1;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 1;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 0;
        ctrls->mds3_max_tip_delta       = 0;
        break;
    case 3:
        ctrls->enabled                  = 1;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = 4;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = 20;
        ctrls->output_rank_band_period  = 8;
        ctrls->output_pre_check_margin  = -1;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 0;
        ctrls->output_reuse_ref_build   = 0;
        ctrls->tip_first_margin_pct     = 1;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 1;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 0;
        ctrls->mds3_max_tip_delta       = 0;
        break;
    case 4:
        ctrls->enabled                  = 1;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = 4;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = 0;
        ctrls->output_rank_band_period  = 16;
        ctrls->output_pre_check_margin  = 20;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 1;
        ctrls->output_reuse_ref_build   = 1;
        ctrls->tip_first_margin_pct     = 1;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 1;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 0;
        ctrls->mds3_max_tip_delta       = 0;
        break;
    case 5:
        ctrls->enabled                  = 1;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = 0;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = 0;
        ctrls->output_rank_band_period  = 16;
        ctrls->output_pre_check_margin  = 20;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 1;
        ctrls->output_reuse_ref_build   = 1;
        ctrls->tip_first_margin_pct     = -40;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 1;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 2;
        ctrls->mds3_max_tip_delta       = 1;
        break;
    case 6:
        ctrls->enabled                  = 2;
        ctrls->hole_fill                = 1;
        ctrls->newmv_search_range       = 0;
        ctrls->tip_refinemv             = 1;
        ctrls->output_early_term_margin = 0;
        ctrls->output_rank_band_period  = 16;
        ctrls->output_pre_check_margin  = 20;
        ctrls->tip_first_max_run        = 99;
        ctrls->tip_first_zero_offset    = 1;
        ctrls->output_reuse_ref_build   = 1;
        ctrls->tip_first_margin_pct     = -40;
        ctrls->tip_first_follow_parent  = 1;
        ctrls->unit_memo                = 1;
        ctrls->part_breakout            = 1;
        ctrls->one_sided_all            = 1;
        ctrls->md0_tip_frame_copy       = 2;
        ctrls->mds3_max_tip_delta       = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_implicit_ref_level_default(EncMode enc_mode) {
    uint8_t implicit_ref_level;
    if (enc_mode <= ENC_M5) {
        implicit_ref_level = 1;
    } else {
        implicit_ref_level = 2;
    }
    return implicit_ref_level;
}

uint8_t svt_aom_get_implicit_ref_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t implicit_ref_level = 2;
    return implicit_ref_level;
}

uint8_t svt_aom_get_implicit_ref_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    // Implicit ref is an inter tool, so it is not used in the all-intra path
    uint8_t implicit_ref_level = 0;
    return implicit_ref_level;
}

void set_implicit_ref_ctrls(ImplicitRefCtrls* ctrls, uint8_t implicit_ref_level) {
    switch (implicit_ref_level) {
    case 0:
        ctrls->enabled     = 0;
        ctrls->ranked_refs = 0;
        break;
    case 1:
        ctrls->enabled     = 1;
        ctrls->ranked_refs = 1;
        break;
    case 2:
        ctrls->enabled     = 1;
        ctrls->ranked_refs = 0;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_opfl_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution) {
    uint8_t opfl_level;
    if (fast_decode == 0 || input_resolution <= INPUT_SIZE_360p_RANGE) {
        if (enc_mode <= ENC_M3) {
            opfl_level = 1;
        } else if (enc_mode <= ENC_M4) {
            opfl_level = 3;
        } else if (enc_mode <= ENC_M5) {
            opfl_level = input_resolution >= INPUT_SIZE_4K_RANGE ? 4 : 3;
        } else {
            opfl_level = 4;
        }
    } else { // fast-decode 1 && fast-decode 2
        opfl_level = 0;
    }
    return opfl_level;
}

void set_opfl_ctrls(OpflCtrls* ctrls, uint8_t opfl_level) {
    switch (opfl_level) {
    case 0:
        ctrls->refine         = 0;
        ctrls->md_start_stage = MD_STAGE_0;
        break;
    case 1:
        ctrls->refine         = 1;
        ctrls->md_start_stage = MD_STAGE_0;
        break;
    case 2:
        ctrls->refine         = 2;
        ctrls->md_start_stage = MD_STAGE_0;
        break;
    case 3:
        ctrls->refine         = 2;
        ctrls->md_start_stage = MD_STAGE_1;
        break;
    case 4:
        ctrls->refine         = 2;
        ctrls->md_start_stage = MD_STAGE_2;
        break;
    case 5:
        ctrls->refine         = 2;
        ctrls->md_start_stage = MD_STAGE_3;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_refinemv_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution) {
    (void)enc_mode;
    uint8_t refinemv_level;
    if (fast_decode <= 1 || input_resolution <= INPUT_SIZE_360p_RANGE) {
        refinemv_level = 1;
    } else { // fast-decode 2
        refinemv_level = 2;
    }
    return refinemv_level;
}

void set_refinemv_ctrls(RefinemvCtrls* ctrls, uint8_t refinemv_level) {
    switch (refinemv_level) {
    case 0:
        ctrls->enabled   = 0;
        ctrls->srch_bias = 0;
        ctrls->exit_bias = 0;
        break;
    case 1:
        ctrls->enabled   = 1;
        ctrls->srch_bias = 0;
        ctrls->exit_bias = 0;
        break;
    case 2:
        ctrls->enabled   = 1;
        ctrls->srch_bias = 5;
        ctrls->exit_bias = 2;
        break;
    default:
        assert(0);
        break;
    }
}

void set_mvd_sign_derive_ctrls(MVDsignCtrls* ctrls, uint8_t mvd_sign_derive_level) {
    switch (mvd_sign_derive_level) {
    case 0:
        ctrls->enabled = 0;
        break;
    case 1:
        ctrls->enabled = 1;
        break;
    default:
        assert(0);
        break;
    }
}

// SDP level per preset.
uint8_t svt_aom_get_sdp_level(EncMode enc_mode) {
    uint8_t sdp_level;
    if (enc_mode <= ENC_MRS) {
        sdp_level = 2;
    } else if (enc_mode <= ENC_MR) {
        sdp_level = 3;
    } else if (enc_mode <= ENC_M3) {
        sdp_level = 5;
    } else if (enc_mode <= ENC_M6) {
        sdp_level = 1;
    } else {
        sdp_level = 0;
    }
    return sdp_level;
}

void set_sdp_ctrls(SdpCtrls* ctrls, uint8_t sdp_level) {
    switch (sdp_level) {
    case 0:
        ctrls->intra_sdp           = 0;
        ctrls->ext_sdp             = 0;
        ctrls->max_region_size     = 0;
        ctrls->region_follow_tree  = 0;
        ctrls->region_cost_bound   = 0;
        ctrls->region_intra_margin = 0;
        ctrls->base_layer_only     = 0;
        break;
    case 1: // intra SDP with chroma-tree search
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 0;
        ctrls->max_region_size     = 0;
        ctrls->region_follow_tree  = 0;
        ctrls->region_cost_bound   = 0;
        ctrls->region_intra_margin = 0;
        ctrls->base_layer_only     = 0;
        break;
    case 2: // intra SDP with chroma-tree search and extended SDP for inter, with a full search of the intra regions
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 1;
        ctrls->max_region_size     = 64;
        ctrls->region_follow_tree  = 0;
        ctrls->region_cost_bound   = 0;
        ctrls->region_intra_margin = 0;
        ctrls->base_layer_only     = 0;
        break;
    case 3: // level 2 with the partition of the normal tree in the intra regions
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 1;
        ctrls->max_region_size     = 64;
        ctrls->region_follow_tree  = 1;
        ctrls->region_cost_bound   = 100;
        ctrls->region_intra_margin = 0;
        ctrls->base_layer_only     = 0;
        break;
    case 4: // level 3 with the intra region luma search bounded by the cost of the normal tree
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 1;
        ctrls->max_region_size     = 64;
        ctrls->region_follow_tree  = 1;
        ctrls->region_cost_bound   = 90;
        ctrls->region_intra_margin = 0;
        ctrls->base_layer_only     = 0;
        break;
    case 5: // level 4 skipping the intra region try where inter predicts the intra blocks about as well as intra
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 1;
        ctrls->max_region_size     = 64;
        ctrls->region_follow_tree  = 1;
        ctrls->region_cost_bound   = 90;
        ctrls->region_intra_margin = 50;
        ctrls->base_layer_only     = 0;
        break;
    case 6: // level 5 with the extended SDP search on base-layer frames only
        ctrls->intra_sdp           = 1;
        ctrls->ext_sdp             = 1;
        ctrls->max_region_size     = 64;
        ctrls->region_follow_tree  = 1;
        ctrls->region_cost_bound   = 90;
        ctrls->region_intra_margin = 50;
        ctrls->base_layer_only     = 1;
        break;
    default:
        assert(0);
        break;
    }
}

void svt_aom_set_cwp_controls(ModeDecisionContext* ctx, uint8_t cwp_level) {
    CwpCtrls* cwp_ctrls = &ctx->cwp_ctrls;

    switch (cwp_level) {
    case 0:
        cwp_ctrls->enabled        = 0;
        cwp_ctrls->first_drl_only = 0;
        break;
    case 1:
        cwp_ctrls->enabled        = 1;
        cwp_ctrls->first_drl_only = 0;
        break;
    case 2:
        cwp_ctrls->enabled        = 1;
        cwp_ctrls->first_drl_only = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_bawp_level_default(EncMode enc_mode, uint8_t sc_class1) {
    uint8_t bawp_level = 0;
    if (sc_class1) {
        if (enc_mode <= ENC_MRVS) {
            bawp_level = 1;
        } else if (enc_mode <= ENC_M5) {
            bawp_level = 2;
        } else {
            bawp_level = 0;
        }
    } else {
        if (enc_mode <= ENC_MRVS) {
            bawp_level = 1;
        } else if (enc_mode <= ENC_M3) {
            bawp_level = 2;
        } else {
            bawp_level = 0;
        }
    }
    return bawp_level;
}

uint8_t svt_aom_get_bawp_level_rtc(EncMode enc_mode) {
    UNUSED(enc_mode);
    uint8_t bawp_level = 0;
    return bawp_level;
}

uint8_t svt_aom_get_bawp_level_allintra(EncMode enc_mode) {
    UNUSED(enc_mode);
    uint8_t bawp_level = 0;
    return bawp_level;
}

static void set_bawp_controls(ModeDecisionContext* ctx, uint8_t bawp_level) {
    BawpCtrls* bawp_ctrls = &ctx->bawp_ctrls;

    switch (bawp_level) {
    case 0:
        bawp_ctrls->enabled   = 0;
        bawp_ctrls->uv_search = 0;
        break;
    case 1:
        bawp_ctrls->enabled   = 1;
        bawp_ctrls->uv_search = 1;
        break;
    case 2:
        bawp_ctrls->enabled   = 1;
        bawp_ctrls->uv_search = 1;
        break;
    default:
        assert(0);
        break;
    }
}

static void set_bawp_pic_controls(PictureControlSet* pcs, uint8_t bawp_level) {
    switch (bawp_level) {
    case 0:
        pcs->prune_bawp_by_gop_usage = 0;
        break;
    case 1:
        pcs->prune_bawp_by_gop_usage = 0;
        break;
    case 2:
        pcs->prune_bawp_by_gop_usage = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_mrls_level_default(EncMode enc_mode) {
    uint8_t mrls_level;

    if (enc_mode <= ENC_MRS) {
        mrls_level = 2;
    } else if (enc_mode <= ENC_M5) {
        mrls_level = 3;
    } else {
        mrls_level = 4;
    }
    return mrls_level;
}

uint8_t svt_aom_get_intra_max_size_level(EncMode enc_mode, const SequenceControlSet* scs) {
    uint8_t intra_max_size_level;

    if (enc_mode <= ENC_MRVS) {
        intra_max_size_level = scs->input_resolution < INPUT_SIZE_720p_RANGE ? 0 : 1;
    } else if (enc_mode <= ENC_M3) {
        intra_max_size_level = scs->input_resolution < INPUT_SIZE_720p_RANGE ? 0 : 2;
    } else {
        intra_max_size_level = 0;
    }
    return intra_max_size_level;
}

uint8_t svt_aom_get_mrls_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t mrls_level = 0;
    return mrls_level;
}

uint8_t svt_aom_get_mrls_level_allintra(EncMode enc_mode) {
    uint8_t mrls_level;

    if (enc_mode <= ENC_M0) {
        mrls_level = 3;
    } else {
        mrls_level = 0;
    }
    return mrls_level;
}

void svt_aom_set_mrls_controls(ModeDecisionContext* ctx, uint8_t mrls_level) {
    MrlCtrls* mrls_ctrls = &ctx->mrls_ctrls;

    switch (mrls_level) {
    case 0:
        mrls_ctrls->enabled               = 0;
        mrls_ctrls->max_mrls_idx          = 0;
        mrls_ctrls->allow_multi_line_mrls = 0;
        mrls_ctrls->first_list_modes      = 0;
        mrls_ctrls->mds0_prune_th         = -1;
        mrls_ctrls->rank_prune            = 0;
        mrls_ctrls->skip_if_reg_pruned    = 0;
        mrls_ctrls->mode_survived         = 0;
        mrls_ctrls->parent_survived       = 0;
        mrls_ctrls->mds3_exit_th          = -1;
        break;
    case 1:
        mrls_ctrls->enabled               = 1;
        mrls_ctrls->max_mrls_idx          = MRL_LINE_NUMBER;
        mrls_ctrls->allow_multi_line_mrls = 1;
        mrls_ctrls->first_list_modes      = 1;
        mrls_ctrls->mds0_prune_th         = -1;
        mrls_ctrls->rank_prune            = 0;
        mrls_ctrls->skip_if_reg_pruned    = 0;
        mrls_ctrls->mode_survived         = 0;
        mrls_ctrls->parent_survived       = 0;
        mrls_ctrls->mds3_exit_th          = -1;
        break;
    case 2:
        mrls_ctrls->enabled               = 1;
        mrls_ctrls->max_mrls_idx          = MRL_LINE_NUMBER;
        mrls_ctrls->allow_multi_line_mrls = 1;
        mrls_ctrls->first_list_modes      = 1;
        mrls_ctrls->mds0_prune_th         = -1;
        mrls_ctrls->rank_prune            = 1;
        mrls_ctrls->skip_if_reg_pruned    = 0;
        mrls_ctrls->mode_survived         = 1;
        mrls_ctrls->parent_survived       = 0;
        mrls_ctrls->mds3_exit_th          = 10;
        break;
    case 3:
        mrls_ctrls->enabled               = 1;
        mrls_ctrls->max_mrls_idx          = MRL_LINE_NUMBER;
        mrls_ctrls->allow_multi_line_mrls = 1;
        mrls_ctrls->first_list_modes      = 1;
        mrls_ctrls->mds0_prune_th         = 0;
        mrls_ctrls->rank_prune            = 1;
        mrls_ctrls->skip_if_reg_pruned    = 1;
        mrls_ctrls->mode_survived         = 1;
        mrls_ctrls->parent_survived       = 1;
        mrls_ctrls->mds3_exit_th          = 10;
        break;
    case 4:
        mrls_ctrls->enabled               = 1;
        mrls_ctrls->max_mrls_idx          = MRL_LINE_NUMBER;
        mrls_ctrls->allow_multi_line_mrls = 0;
        mrls_ctrls->first_list_modes      = 0;
        mrls_ctrls->mds0_prune_th         = 0;
        mrls_ctrls->rank_prune            = 1;
        mrls_ctrls->skip_if_reg_pruned    = 1;
        mrls_ctrls->mode_survived         = 1;
        mrls_ctrls->parent_survived       = 1;
        mrls_ctrls->mds3_exit_th          = 10;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_intra_dip_level_default(EncMode enc_mode) {
    uint8_t dip_level;

    if (enc_mode <= ENC_M5) {
        dip_level = 1;
    } else {
        dip_level = 0;
    }
    return dip_level;
}

uint8_t svt_aom_get_intra_dip_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t dip_level = 0;
    return dip_level;
}

uint8_t svt_aom_get_intra_dip_level_allintra(EncMode enc_mode) {
    uint8_t dip_level;

    if (enc_mode <= ENC_M2) {
        dip_level = 1;
    } else {
        dip_level = 0;
    }
    return dip_level;
}

void svt_aom_set_intra_dip_controls(ModeDecisionContext* ctx, uint8_t dip_level) {
    DipCtrls* dip_ctrls = &ctx->dip_ctrls;

    switch (dip_level) {
    case 0:
        dip_ctrls->enabled                   = 0;
        dip_ctrls->max_intra_dip_modes       = 0;
        dip_ctrls->allow_intra_dip_transpose = 0;
        break;
    case 1:
        dip_ctrls->enabled                   = 1;
        dip_ctrls->max_intra_dip_modes       = INTRA_DIP_MODE_CNT;
        dip_ctrls->allow_intra_dip_transpose = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_fsc_level_default(EncMode enc_mode) {
    uint8_t fsc_level = enc_mode <= ENC_M5 ? 1 : 0;
#if SHUT_FSC
    fsc_level = 0;
#endif
    return fsc_level;
}

uint8_t svt_aom_get_fsc_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t fsc_level = 1;
#if SHUT_FSC
    fsc_level = 0;
#endif
    return fsc_level;
}

uint8_t svt_aom_get_fsc_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t fsc_level = 1;
#if SHUT_FSC
    fsc_level = 0;
#endif
    return fsc_level;
}

void svt_aom_set_fsc_controls(ModeDecisionContext* ctx, uint8_t fsc_level) {
    FscCtrls* fsc_ctrls = &ctx->fsc_ctrls;

    switch (fsc_level) {
    case 0:
        fsc_ctrls->enabled           = 0;
        fsc_ctrls->allow_fsc_in_mds1 = 0;
        break;
    case 1:
        fsc_ctrls->enabled           = 1;
        fsc_ctrls->allow_fsc_in_mds1 = 1;
        break;
    case 2:
        fsc_ctrls->enabled           = 1;
        fsc_ctrls->allow_fsc_in_mds1 = 0;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_flex_mv_level_default(EncMode enc_mode, ResolutionRange input_resolution) {
    (void)input_resolution;
    uint8_t flex_mv_level;
    if (enc_mode <= ENC_M5) {
        flex_mv_level = 2;
    } else {
        flex_mv_level = 0;
    }
    return flex_mv_level;
}

uint8_t svt_aom_get_flex_mv_level_rtc(EncMode enc_mode) {
    uint8_t flex_mv_level;
    if (enc_mode <= ENC_M3) {
        flex_mv_level = 2;
    } else {
        flex_mv_level = 0;
    }
    return flex_mv_level;
}

uint8_t svt_aom_get_flex_mv_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t flex_mv_level = 0;
    return flex_mv_level;
}

void svt_aom_set_flex_mv_controls(ModeDecisionContext* ctx, uint8_t flex_mv_level) {
    FlexMvCtrls* flex_mv_ctrls = &ctx->flex_mv_ctrls;

    switch (flex_mv_level) {
    case 0:
        flex_mv_ctrls->enabled = 0;
        break;
    case 1:
        flex_mv_ctrls->enabled       = 1;
        flex_mv_ctrls->min_precision = MV_PRECISION_8_PEL;
        flex_mv_ctrls->max_levels    = 0;
        break;
    case 2:
        flex_mv_ctrls->enabled       = 1;
        flex_mv_ctrls->min_precision = MV_PRECISION_ONE_PEL;
        flex_mv_ctrls->max_levels    = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_jmvd_level_default(EncMode enc_mode, uint8_t is_base, ResolutionRange input_resolution) {
    UNUSED(input_resolution);
    uint8_t jmvd_level;

    if (enc_mode <= ENC_MRVS) {
        jmvd_level = 1;
    } else if (enc_mode <= ENC_MR) {
        jmvd_level = 2;
    } else if (enc_mode <= ENC_M1) {
        jmvd_level = is_base ? 2 : 0;
    } else {
        jmvd_level = 0;
    }

    return jmvd_level;
}

uint8_t svt_aom_get_jmvd_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t jmvd_level = 0;
    return jmvd_level;
}

uint8_t svt_aom_get_jmvd_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t jmvd_level = 0;
    return jmvd_level;
}

uint8_t svt_aom_get_mvd_sign_derive_level(EncMode enc_mode) {
    uint8_t mvd_sign_derive_level;

    if (enc_mode <= ENC_M1) {
        mvd_sign_derive_level = 1;
    } else {
        mvd_sign_derive_level = 0;
    }

    return mvd_sign_derive_level;
}

static void set_jmvd_controls(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t jmvd_level) {
    JmvdCtrls* jmvd_ctrls = &ctx->jmvd_ctrls;
    const int  max_drl    = pcs->ppcs->av2_cm->features.max_drl_bits + 1;

    switch (jmvd_level) {
    case 0:
        jmvd_ctrls->enabled        = 0;
        jmvd_ctrls->max_drl        = 0;
        jmvd_ctrls->mvp_dist_th    = 0;
        jmvd_ctrls->dist_vs_mvd_th = 0;
        break;
    case 1:
        jmvd_ctrls->enabled        = 1;
        jmvd_ctrls->max_drl        = max_drl;
        jmvd_ctrls->mvp_dist_th    = 0;
        jmvd_ctrls->dist_vs_mvd_th = 0;
        break;
    case 2:
        jmvd_ctrls->enabled        = 1;
        jmvd_ctrls->max_drl        = 1;
        jmvd_ctrls->mvp_dist_th    = 10;
        jmvd_ctrls->dist_vs_mvd_th = 20;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_aom_get_comp_mv_search_level_default(EncMode enc_mode) {
    uint8_t comp_mv_search_level;

    if (enc_mode <= ENC_MRVS) {
        comp_mv_search_level = 1;
    } else if (enc_mode <= ENC_M2) {
        comp_mv_search_level = 2;
    } else {
        comp_mv_search_level = 0;
    }

    return comp_mv_search_level;
}

uint8_t svt_aom_get_comp_mv_search_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t comp_mv_search_level = 0;
    return comp_mv_search_level;
}

uint8_t svt_aom_get_comp_mv_search_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t comp_mv_search_level = 0;
    return comp_mv_search_level;
}

static void set_comp_mv_search_controls(ModeDecisionContext* ctx, uint8_t comp_mv_search_level) {
    CompMvSearchCtrls* comp_mv_search_ctrls = &ctx->comp_mv_search_ctrls;

    switch (comp_mv_search_level) {
    case 0:
        comp_mv_search_ctrls->enabled            = 0;
        comp_mv_search_ctrls->reuse_single_newmv = 0;
        break;
    case 1:
        comp_mv_search_ctrls->enabled            = 1;
        comp_mv_search_ctrls->reuse_single_newmv = 0;
        break;
    case 2:
        comp_mv_search_ctrls->enabled            = 1;
        comp_mv_search_ctrls->reuse_single_newmv = 1;
        break;
    default:
        assert(0);
        break;
    }
}

uint8_t svt_av2_get_md_dlk_rd(EncMode enc_mode) {
    return enc_mode <= ENC_M2;
}

uint8_t svt_aom_get_amvd_level_default(EncMode enc_mode) {
    uint8_t amvd_level;
    if (enc_mode <= ENC_MRS) {
        amvd_level = 1;
    } else if (enc_mode <= ENC_M1) {
        amvd_level = 3;
    } else {
        amvd_level = 0;
    }
    return amvd_level;
}

uint8_t svt_aom_get_amvd_level_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t amvd_level = 0;
    return amvd_level;
}

uint8_t svt_aom_get_amvd_level_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t amvd_level = 0;
    return amvd_level;
}

// Sequence-level maximum number of DRL index bits (def_max_drl_bits)
uint8_t svt_aom_get_max_drl_bits_default(EncMode enc_mode) {
    uint8_t max_drl_bits;
    if (enc_mode <= ENC_M2) {
        max_drl_bits = 3;
    } else {
        max_drl_bits = 1;
    }
    return max_drl_bits;
}

uint8_t svt_aom_get_max_drl_bits_rtc(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t max_drl_bits = 3;
    return max_drl_bits;
}

uint8_t svt_aom_get_max_drl_bits_allintra(EncMode enc_mode) {
    (void)enc_mode;
    uint8_t max_drl_bits = 3;
    return max_drl_bits;
}

static void set_amvd_controls(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t amvd_level) {
    AmvdCtrls* amvd_ctrls = &ctx->amvd_ctrls;
    const int  max_drl    = pcs->ppcs->av2_cm->features.max_drl_bits + 1;

    switch (amvd_level) {
    case 0:
        amvd_ctrls->enabled           = 0;
        amvd_ctrls->inj_near_new      = 0;
        amvd_ctrls->inj_new           = 0;
        amvd_ctrls->inj_new_new       = 0;
        amvd_ctrls->inj_joint_new     = 0;
        amvd_ctrls->inj_near_new_opfl = 0;
        amvd_ctrls->inj_opfl          = 0;
        amvd_ctrls->max_drl           = max_drl;
        amvd_ctrls->dist_vs_mvd_th    = 0;
        break;
    case 1:
        amvd_ctrls->enabled           = 1;
        amvd_ctrls->inj_near_new      = 1;
        amvd_ctrls->inj_new           = 1;
        amvd_ctrls->inj_new_new       = 1;
        amvd_ctrls->inj_joint_new     = 1;
        amvd_ctrls->inj_near_new_opfl = 1;
        amvd_ctrls->inj_opfl          = 1;
        amvd_ctrls->max_drl           = max_drl;
        amvd_ctrls->dist_vs_mvd_th    = 0;
        break;
    case 2:
        amvd_ctrls->enabled           = 1;
        amvd_ctrls->inj_near_new      = 0;
        amvd_ctrls->inj_new           = 1;
        amvd_ctrls->inj_new_new       = 1;
        amvd_ctrls->inj_joint_new     = 1;
        amvd_ctrls->inj_near_new_opfl = 0;
        amvd_ctrls->inj_opfl          = 1;
        amvd_ctrls->max_drl           = 2;
        amvd_ctrls->dist_vs_mvd_th    = 0;
        break;
    case 3:
        amvd_ctrls->enabled           = 1;
        amvd_ctrls->inj_near_new      = 0;
        amvd_ctrls->inj_new           = 1;
        amvd_ctrls->inj_new_new       = 0;
        amvd_ctrls->inj_joint_new     = 1;
        amvd_ctrls->inj_near_new_opfl = 0;
        amvd_ctrls->inj_opfl          = 1;
        amvd_ctrls->max_drl           = 2;
        amvd_ctrls->dist_vs_mvd_th    = 0;
        break;
    default:
        assert(0);
        break;
    }
}

void svt_aom_set_wm_controls(ModeDecisionContext* ctx, uint8_t wm_level, uint8_t temporal_layer_index) {
    WmCtrls* wm_ctrls = &ctx->wm_ctrls;

    switch (wm_level) {
    case 0:
        wm_ctrls->enabled                              = 0;
        wm_ctrls->causal_refinement_stage              = WARP_STAGE_OFF;
        wm_ctrls->warpmv_mvd_refinement_stage          = WARP_STAGE_OFF;
        wm_ctrls->extend_refinement_stage              = WARP_STAGE_OFF;
        wm_ctrls->delta_refinement_stage               = WARP_STAGE_OFF;
        wm_ctrls->delta_base_refinement_stage          = WARP_STAGE_OFF;
        wm_ctrls->delta_winner_cands                   = 0;
        wm_ctrls->refinement_iterations                = 0;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_DIAMOND;
        wm_ctrls->warpmv_mvd_refs                      = 0;
        wm_ctrls->warpmv_mvd_fullpel                   = 0;
        wm_ctrls->six_param_warp_delta                 = 0;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 0;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 0;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 1:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_0;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_0;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_0;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_0;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_0;
        wm_ctrls->delta_winner_cands                   = 0;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 0;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 2:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_0;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_0;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_0;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_1;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_1;
        wm_ctrls->delta_winner_cands                   = 0;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 0;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 3:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_0;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_0;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_0;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_1;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_1;
        wm_ctrls->delta_winner_cands                   = 0;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 4:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_0;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_0;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_0;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_0;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_0;
        wm_ctrls->delta_winner_cands                   = 2;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 5:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_1;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_1;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_1;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_1;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_1;
        wm_ctrls->delta_winner_cands                   = 2;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 0;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 6:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_1;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_1;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_1;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_1;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_1;
        wm_ctrls->delta_winner_cands                   = 2;
        wm_ctrls->refinement_iterations                = 16;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_SQUARE;
        wm_ctrls->warpmv_mvd_refs                      = 4;
        wm_ctrls->warpmv_mvd_fullpel                   = 1;
        wm_ctrls->six_param_warp_delta                 = 1;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 1;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 0;
        break;
    case 7:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_1;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_1;
        wm_ctrls->extend_refinement_stage              = MD_STAGE_1;
        wm_ctrls->delta_refinement_stage               = MD_STAGE_1;
        wm_ctrls->delta_base_refinement_stage          = MD_STAGE_1;
        wm_ctrls->delta_winner_cands                   = 2;
        wm_ctrls->refinement_iterations                = 8;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_DIAMOND;
        wm_ctrls->warpmv_mvd_refs                      = 0;
        wm_ctrls->warpmv_mvd_fullpel                   = 0;
        wm_ctrls->six_param_warp_delta                 = 0;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 1;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 1;
        break;
    case MAX_WARP_LVL:
        wm_ctrls->enabled                              = 1;
        wm_ctrls->causal_refinement_stage              = MD_STAGE_1;
        wm_ctrls->warpmv_mvd_refinement_stage          = MD_STAGE_1;
        wm_ctrls->extend_refinement_stage              = WARP_STAGE_OFF;
        wm_ctrls->delta_refinement_stage               = WARP_STAGE_OFF;
        wm_ctrls->delta_base_refinement_stage          = WARP_STAGE_OFF;
        wm_ctrls->delta_winner_cands                   = 2;
        wm_ctrls->refinement_iterations                = 4;
        wm_ctrls->warp_search_method                   = WARP_SEARCH_DIAMOND;
        wm_ctrls->warpmv_mvd_refs                      = 0;
        wm_ctrls->warpmv_mvd_fullpel                   = 0;
        wm_ctrls->six_param_warp_delta                 = 0;
        wm_ctrls->fast_warp_delta_decoupled_search     = 0;
        wm_ctrls->early_term_warp_delta_refine_th_perc = 95;
        wm_ctrls->prune_warp_delta_by_ref_idx          = 1;
        wm_ctrls->prune_warp_delta_modes               = 3;
        wm_ctrls->refine_early_term                    = 1;
        break;
    default:
        assert(0);
        break;
    }
    // Warp MV refinement early termination only from temporal layer 2 (avm: pyramid level >= 3)
    if (temporal_layer_index < 2) {
        wm_ctrls->refine_early_term = 0;
    }
}

// Get the nic_level used for each preset (to be passed to setting function: svt_aom_set_nic_controls())
uint8_t svt_aom_get_nic_level_default(EncMode enc_mode, uint8_t is_base) {
    uint8_t nic_level;
    if (enc_mode <= ENC_MR) {
        nic_level = 3;
    } else if (enc_mode <= ENC_M1) {
        nic_level = is_base ? 3 : 5;
    } else if (enc_mode <= ENC_M2) {
        nic_level = is_base ? 4 : 6;
    } else if (enc_mode <= ENC_M4) {
        nic_level = is_base ? 6 : 9;
    } else {
        nic_level = is_base ? 7 : 9;
    }

    return nic_level;
}

uint8_t svt_aom_get_nic_level_rtc(EncMode enc_mode, bool use_flat_ipp) {
    uint8_t nic_level;

    if (use_flat_ipp) {
        if (enc_mode <= ENC_M7) {
            nic_level = 8;
        } else if (enc_mode <= ENC_M8) {
            nic_level = 9;
        } else {
            nic_level = 11;
        }
    } else {
        if (enc_mode <= ENC_M7) {
            nic_level = 8;
        } else if (enc_mode <= ENC_M9) {
            nic_level = 9;
        } else {
            nic_level = 11;
        }
    }
    return nic_level;
}

uint8_t svt_aom_get_nic_level_allintra(EncMode enc_mode) {
    uint8_t nic_level;
    if (enc_mode <= ENC_M0) {
        nic_level = 2;
    } else if (enc_mode <= ENC_M2) {
        nic_level = 3;
    } else if (enc_mode <= ENC_M4) {
        nic_level = 5;
    } else if (enc_mode <= ENC_M5) {
        nic_level = 6;
    } else if (enc_mode <= ENC_M6) {
        nic_level = 7;
    } else if (enc_mode <= ENC_M8) {
        nic_level = 9;
    } else {
        nic_level = 11;
    }

    return nic_level;
}

/*
* Set the NIC scaling and pruning controls.
*
* This function is used in MD to set the NIC controls and is also used at memory allocation
* to allocate the candidate buffers.  Therefore, the function returns the nic_scaling_level
* (index into MD_STAGE_NICS_SCAL_NUM array).
*
* When called at memory allocation, there is no context (it is passed as NULL) so the signals
* are not set.
*/
uint8_t svt_aom_set_nic_controls(ModeDecisionContext* ctx, uint8_t nic_level) {
    NicPruningCtrls* nic_pruning_ctrls = ctx ? &ctx->nic_ctrls.pruning_ctrls : NULL;
    uint8_t          nic_scaling_level = 0;
    uint8_t          md_staging_mode   = MD_STAGING_MODE_0;

    switch (nic_level) {
    case 0: // MAX NIC scaling; no pruning
        // NIC scaling level
        nic_scaling_level = 0;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th        = (uint64_t)~0;
            nic_pruning_ctrls->mds2_class_th        = (uint64_t)~0;
            nic_pruning_ctrls->mds3_class_th        = (uint64_t)~0;
            nic_pruning_ctrls->i_mds3_class_th_mult = 0;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = (uint64_t)~0;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = (uint64_t)~0;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = (uint64_t)~0;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = (uint64_t)~0;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;

    case 1:
        // NIC scaling level
        nic_scaling_level = 0;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = (uint64_t)~0;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 4;

            nic_pruning_ctrls->mds3_class_th        = 25;
            nic_pruning_ctrls->mds3_band_cnt        = 4;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = (uint64_t)~0;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = (uint64_t)~0;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = 50;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = 50;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;

    case 2:
        // NIC scaling level
        nic_scaling_level = 1;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = (uint64_t)~0;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 4;

            nic_pruning_ctrls->mds3_class_th        = 25;
            nic_pruning_ctrls->mds3_band_cnt        = 8;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 500;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = 30;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = 30;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;

    case 3:
        // NIC scaling level
        nic_scaling_level = 2;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = (uint64_t)~0;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 4;

            nic_pruning_ctrls->mds3_class_th        = 25;
            nic_pruning_ctrls->mds3_band_cnt        = 8;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 500;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = 30;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = 25;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;
    case 4:
        // NIC scaling level
        nic_scaling_level = 3;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = (uint64_t)~0;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 4;

            nic_pruning_ctrls->mds3_class_th        = 25;
            nic_pruning_ctrls->mds3_band_cnt        = 8;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 300;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = 20;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = 15;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;
    case 5:
        // NIC scaling level
        nic_scaling_level = 4;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 300;
            nic_pruning_ctrls->mds1_band_cnt = 4;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 15;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 300;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_cand_base_th        = 20;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 0;
            nic_pruning_ctrls->mds2_relative_dev_th     = 0;
            nic_pruning_ctrls->mds3_cand_base_th        = 15;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;
    case 6:
        // NIC scaling level
        nic_scaling_level = 6;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 300;
            nic_pruning_ctrls->mds1_band_cnt = 4;

            nic_pruning_ctrls->mds2_class_th = 25;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 15;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 300;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 15;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 15;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;
    case 7:
        // NIC scaling level
        nic_scaling_level = 8;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 200;
            nic_pruning_ctrls->mds1_band_cnt = 16;

            nic_pruning_ctrls->mds2_class_th = 10;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 5;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 0;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1200;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 300;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 15;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 15;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;
    case 8:
        // NIC scaling level
        nic_scaling_level = 13;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 200;
            nic_pruning_ctrls->mds1_band_cnt = 16;

            nic_pruning_ctrls->mds2_class_th = 10;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 5;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 1;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 300;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 300;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 3;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 3;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;

    case 9:
        // NIC scaling level
        nic_scaling_level = 14;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 200;
            nic_pruning_ctrls->mds1_band_cnt = 16;

            nic_pruning_ctrls->mds2_class_th = 10;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 5;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 1;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 100;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 100;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 1;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 1;
        }
        md_staging_mode = MD_STAGING_MODE_2;
        break;

    case 10:
        // NIC scaling level
        nic_scaling_level = 15;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 150;
            nic_pruning_ctrls->mds1_band_cnt = 16;

            nic_pruning_ctrls->mds2_class_th = 5;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 5;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 1;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 1;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 1;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 1;
        }
        md_staging_mode = MD_STAGING_MODE_1;
        break;

    case 11:
        // NIC scaling level
        nic_scaling_level = 15;

        if (nic_pruning_ctrls) {
            // Class pruning settings
            nic_pruning_ctrls->mds1_class_th = 75;
            nic_pruning_ctrls->mds1_band_cnt = 16;

            nic_pruning_ctrls->mds2_class_th = 0;
            nic_pruning_ctrls->mds2_band_cnt = 10;

            nic_pruning_ctrls->mds3_class_th        = 0;
            nic_pruning_ctrls->mds3_band_cnt        = 16;
            nic_pruning_ctrls->i_mds3_class_th_mult = 50;
            nic_pruning_ctrls->enable_skipping_mds1 = 1;

            // Cand pruning settings
            nic_pruning_ctrls->mds1_cand_base_th_intra  = 1;
            nic_pruning_ctrls->mds1_cand_base_th_inter  = 1;
            nic_pruning_ctrls->mds1_cand_th_rank_factor = 3;
            nic_pruning_ctrls->mds2_cand_base_th        = 1;
            nic_pruning_ctrls->mds2_cand_th_rank_factor = 1;
            nic_pruning_ctrls->mds2_relative_dev_th     = 5;
            nic_pruning_ctrls->mds3_cand_base_th        = 1;
        }
        md_staging_mode = MD_STAGING_MODE_1;
        break;
    default:
        assert(0);
        break;
    }
#if MDS0_3_ONLY
    md_staging_mode = MD_STAGING_MODE_0;
#endif

    if (ctx) {
        NicScalingCtrls* nic_scaling_ctrls    = &ctx->nic_ctrls.scaling_ctrls;
        nic_scaling_ctrls->stage1_scaling_num = MD_STAGE_NICS_SCAL_NUM[nic_scaling_level][MD_STAGE_1];
        nic_scaling_ctrls->stage2_scaling_num = MD_STAGE_NICS_SCAL_NUM[nic_scaling_level][MD_STAGE_2];
        nic_scaling_ctrls->stage3_scaling_num = MD_STAGE_NICS_SCAL_NUM[nic_scaling_level][MD_STAGE_3];
        ctx->nic_ctrls.md_staging_mode        = md_staging_mode;
    }
    // return NIC scaling level that can be used for memory allocation
    return nic_scaling_level;
}

void svt_aom_get_intra_mode_levels_default(EncMode enc_mode, bool is_base, bool is_not_last_layer, bool sc_class1,
                                           uint32_t* intra_level_ptr, uint32_t* dist_based_ang_intra_level_ptr) {
    uint32_t intra_level;
    uint32_t dist_based_ang_intra_level;

    if (sc_class1) {
        if (enc_mode <= ENC_M0) {
            intra_level                = 1;
            dist_based_ang_intra_level = 0;
        } else if (enc_mode <= ENC_M2) {
            intra_level                = 1;
            dist_based_ang_intra_level = is_not_last_layer ? 0 : 1;
        } else if (enc_mode <= ENC_M4) {
            intra_level                = 1;
            dist_based_ang_intra_level = is_base ? 0 : 1;
        } else if (enc_mode <= ENC_M5) {
            intra_level                = is_base ? 1 : 2;
            dist_based_ang_intra_level = is_base ? 0 : 1;
        } else {
            intra_level                = is_base ? 2 : 3;
            dist_based_ang_intra_level = is_base ? 0 : 1;
        }
    } else {
        if (enc_mode <= ENC_M0) {
            intra_level                = 1;
            dist_based_ang_intra_level = 0;
        } else if (enc_mode <= ENC_M2) {
            intra_level                = is_not_last_layer ? 1 : 2;
            dist_based_ang_intra_level = is_not_last_layer ? 0 : 1;
        } else if (enc_mode <= ENC_M3) {
            intra_level                = 2;
            dist_based_ang_intra_level = is_base ? 0 : 1;
        } else {
            intra_level                = is_base ? 2 : 3;
            dist_based_ang_intra_level = is_base ? 0 : 1;
        }
    }

    *intra_level_ptr                = intra_level;
    *dist_based_ang_intra_level_ptr = dist_based_ang_intra_level;
}

void svt_aom_get_intra_mode_levels_rtc(bool is_islice, int transition_present, uint32_t* intra_level_ptr,
                                       uint32_t* dist_based_ang_intra_level_ptr) {
    *intra_level_ptr                = (is_islice || transition_present == 1) ? 1 : 2;
    *dist_based_ang_intra_level_ptr = 1;
}

void svt_aom_get_intra_mode_levels_allintra(uint32_t* intra_level_ptr, uint32_t* dist_based_ang_intra_level_ptr) {
    *intra_level_ptr                = 1;
    *dist_based_ang_intra_level_ptr = 0;
}

static void set_inter_intra_ctrls(ModeDecisionContext* ctx, uint8_t inter_intra_level) {
    InterIntraCompCtrls* ii_ctrls = &ctx->inter_intra_comp_ctrls;

    switch (inter_intra_level) {
    case 0:
        ii_ctrls->enabled                     = 0;
        ii_ctrls->max_ii_mode                 = II_DC_PRED;
        ii_ctrls->enable_interintra_wedge     = 0;
        ii_ctrls->wedge_test_best_reg_ii_only = 0;
        ii_ctrls->skip_ii_on_reg_th           = 0;
        ii_ctrls->skip_ii_inj_level           = 0;
        ii_ctrls->skip_wedge_search_th        = 0;
        break;
    case 1:
        ii_ctrls->enabled                     = 1;
        ii_ctrls->max_ii_mode                 = II_SMOOTH_PRED;
        ii_ctrls->enable_interintra_wedge     = 1;
        ii_ctrls->wedge_test_best_reg_ii_only = 0;
        ii_ctrls->skip_ii_on_reg_th           = 0;
        ii_ctrls->skip_ii_inj_level           = 0;
        ii_ctrls->skip_wedge_search_th        = 0;
        break;
    case 2:
        ii_ctrls->enabled                     = 1;
        ii_ctrls->max_ii_mode                 = II_H_PRED; // no smooth
        ii_ctrls->enable_interintra_wedge     = 1;
        ii_ctrls->wedge_test_best_reg_ii_only = 1;
        ii_ctrls->skip_ii_on_reg_th           = 60;
        ii_ctrls->skip_ii_inj_level           = 2;
        ii_ctrls->skip_wedge_search_th        = 100;
        break;
    case 3:
        ii_ctrls->enabled                     = 1;
        ii_ctrls->max_ii_mode                 = II_H_PRED; // no smooth
        ii_ctrls->enable_interintra_wedge     = 1;
        ii_ctrls->wedge_test_best_reg_ii_only = 1;
        ii_ctrls->skip_ii_on_reg_th           = 120;
        ii_ctrls->skip_ii_inj_level           = 2;
        ii_ctrls->skip_wedge_search_th        = 200;
        break;
    default:
        assert(0);
        break;
    }
}

/*
 * Generate per-SB/per-PD MD settings
 */
#if EN_3X3_INJECTION
void svt_aom_set_bipred3x3_controls(ModeDecisionContext* ctx, uint8_t bipred3x3_injection) {
    Bipred3x3Controls* bipred3x3_ctrls = &ctx->bipred3x3_ctrls;

    switch (bipred3x3_injection) {
    case 0:
        bipred3x3_ctrls->enabled = 0;
        break;
    case 1:
        bipred3x3_ctrls->enabled       = 1;
        bipred3x3_ctrls->search_diag   = 1;
        bipred3x3_ctrls->use_best_ref  = 0;
        bipred3x3_ctrls->use_l0_l1_dev = (uint8_t)~0;
        break;
    case 2:
        bipred3x3_ctrls->enabled       = 1;
        bipred3x3_ctrls->search_diag   = 0;
        bipred3x3_ctrls->use_best_ref  = 0;
        bipred3x3_ctrls->use_l0_l1_dev = (uint8_t)~0;
        break;
    case 3:
        bipred3x3_ctrls->enabled       = 1;
        bipred3x3_ctrls->search_diag   = 0;
        bipred3x3_ctrls->use_best_ref  = 1;
        bipred3x3_ctrls->use_l0_l1_dev = (uint8_t)~0;
        break;
    case 4:
        bipred3x3_ctrls->enabled       = 1;
        bipred3x3_ctrls->search_diag   = 0;
        bipred3x3_ctrls->use_best_ref  = 1;
        bipred3x3_ctrls->use_l0_l1_dev = 20;
        break;
    default:
        assert(0);
        break;
    }
}
#endif

void svt_aom_set_dist_based_ref_pruning_controls(RefPruningControls* ref_pruning_ctrls,
                                                 uint8_t             dist_based_ref_pruning_level) {
    switch (dist_based_ref_pruning_level) {
    case 0:
        ref_pruning_ctrls->enabled             = 0;
        ref_pruning_ctrls->far_ref_near_err_th = 0;
        break;
    case 1:
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = (uint32_t)~0;

        ref_pruning_ctrls->use_tpl_info_offset      = 0;
        ref_pruning_ctrls->check_closest_multiplier = 0;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 1;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 1;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 1;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 1;

        ref_pruning_ctrls->far_ref_near_err_th = 0;
        ref_pruning_ctrls->far_ref_margin      = 0;
        ref_pruning_ctrls->far_ref_min_usage   = 0;
        break;
    case 2: // level 4 with the far reference probe
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = 60;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = 30;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = 30;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = 60;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = 60;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = 60;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = 60;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = 30;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = (uint32_t)~0;

        ref_pruning_ctrls->use_tpl_info_offset      = 0;
        ref_pruning_ctrls->check_closest_multiplier = 0;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 1;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 1;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 1;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 1;

        ref_pruning_ctrls->far_ref_near_err_th = 400;
        ref_pruning_ctrls->far_ref_margin      = 10;
        ref_pruning_ctrls->far_ref_min_usage   = 95;
        break;
    case 3: // level 5 with the far reference probe
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = 30;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = 0;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = 30;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = 30;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = 60;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = 0;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = 0;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = (uint32_t)~0;

        ref_pruning_ctrls->use_tpl_info_offset      = 20;
        ref_pruning_ctrls->check_closest_multiplier = 1;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 1;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 1;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 1;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 1;

        ref_pruning_ctrls->far_ref_near_err_th = 400;
        ref_pruning_ctrls->far_ref_margin      = 10;
        ref_pruning_ctrls->far_ref_min_usage   = 95;
        break;
    case 4:
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = 60;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = 30;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = 30;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = 60;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = 60;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = 60;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = 60;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = 30;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = (uint32_t)~0;

        ref_pruning_ctrls->use_tpl_info_offset      = 0;
        ref_pruning_ctrls->check_closest_multiplier = 0;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 1;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 1;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 1;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 1;

        ref_pruning_ctrls->far_ref_near_err_th = 0;
        ref_pruning_ctrls->far_ref_margin      = 0;
        ref_pruning_ctrls->far_ref_min_usage   = 0;
        break;
    case 5:
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = 30;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = 0;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = 30;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = 30;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = 60;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = (uint32_t)~0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = 30;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = 0;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = 0;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = 30;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = (uint32_t)~0;

        ref_pruning_ctrls->use_tpl_info_offset      = 20;
        ref_pruning_ctrls->check_closest_multiplier = 1;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 1;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 1;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 1;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 1;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 1;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 1;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 1;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 1;

        ref_pruning_ctrls->far_ref_near_err_th = 0;
        ref_pruning_ctrls->far_ref_margin      = 0;
        ref_pruning_ctrls->far_ref_min_usage   = 0;
        break;
    case 6:
        ref_pruning_ctrls->enabled          = 1;
        ref_pruning_ctrls->reduce_comp_refs = 2;

        ref_pruning_ctrls->max_dev_to_best[PA_ME_GROUP]       = 0;
        ref_pruning_ctrls->max_dev_to_best[UNI_3x3_GROUP]     = 0;
        ref_pruning_ctrls->max_dev_to_best[BI_3x3_GROUP]      = 0;
        ref_pruning_ctrls->max_dev_to_best[NEW_NEAR_GROUP]    = 0;
        ref_pruning_ctrls->max_dev_to_best[NEAR_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[PRED_ME_GROUP]     = 0;
        ref_pruning_ctrls->max_dev_to_best[GLOBAL_GROUP]      = 0;
        ref_pruning_ctrls->max_dev_to_best[WARP_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[INTER_INTRA_GROUP] = 0;
        ref_pruning_ctrls->max_dev_to_best[INTER_COMP_GROUP]  = 0;
        ref_pruning_ctrls->max_dev_to_best[AMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[JMVD_GROUP]        = 0;
        ref_pruning_ctrls->max_dev_to_best[FLEX_MV_RES_GROUP] = 0;
        ref_pruning_ctrls->max_dev_to_best[OPTFLOW_GROUP]     = 0;

        ref_pruning_ctrls->use_tpl_info_offset      = 20;
        ref_pruning_ctrls->check_closest_multiplier = 1;

        ref_pruning_ctrls->closest_refs[PA_ME_GROUP]       = 0;
        ref_pruning_ctrls->closest_refs[UNI_3x3_GROUP]     = 0;
        ref_pruning_ctrls->closest_refs[BI_3x3_GROUP]      = 0;
        ref_pruning_ctrls->closest_refs[NEW_NEAR_GROUP]    = 0;
        ref_pruning_ctrls->closest_refs[NEAR_GROUP]        = 0;
        ref_pruning_ctrls->closest_refs[PRED_ME_GROUP]     = 0;
        ref_pruning_ctrls->closest_refs[GLOBAL_GROUP]      = 0;
        ref_pruning_ctrls->closest_refs[WARP_GROUP]        = 0;
        ref_pruning_ctrls->closest_refs[INTER_INTRA_GROUP] = 0;
        ref_pruning_ctrls->closest_refs[INTER_COMP_GROUP]  = 0;
        ref_pruning_ctrls->closest_refs[AMVD_GROUP]        = 0;
        ref_pruning_ctrls->closest_refs[JMVD_GROUP]        = 0;
        ref_pruning_ctrls->closest_refs[FLEX_MV_RES_GROUP] = 0;
        ref_pruning_ctrls->closest_refs[OPTFLOW_GROUP]     = 0;

        ref_pruning_ctrls->far_ref_near_err_th = 0;
        ref_pruning_ctrls->far_ref_margin      = 0;
        ref_pruning_ctrls->far_ref_min_usage   = 0;
        break;
    default:
        assert(0);
        break;
    }
}

static void set_txs_controls(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t txs_level) {
    TxsControls* txs_ctrls = &ctx->txs_ctrls;
    // Intra TX partition search level: 0 off, 1 all frames, 2 base-layer frames only
    uint8_t intra_level = 0;

    if (pcs->mimic_only_tx_4x4) {
        txs_level = 1;
    }

    switch (txs_level) {
    case 0:
        txs_ctrls->inter_enabled = 0;
        intra_level              = 0;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 1:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 1;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 0;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 0;
        txs_ctrls->prune_tx_part_stationarity             = 0;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 0;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 0;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 0;
        txs_ctrls->tx_part_reuse_level                    = 0;
        txs_ctrls->early_mds_inter_level                  = -1;
        txs_ctrls->early_mds_intra_level                  = -1;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 2: // level 1 with the cost limits
        txs_ctrls->inter_enabled = 1;
        intra_level              = 1;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 0;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 0;
        txs_ctrls->prune_tx_part_stationarity             = 0;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 0;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 0;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 0;
        txs_ctrls->tx_part_reuse_level                    = 0;
        txs_ctrls->early_mds_inter_level                  = -1;
        txs_ctrls->early_mds_intra_level                  = -1;
        // cost limits
        txs_ctrls->mds3_inter_first       = 1;
        txs_ctrls->mds3_drop_on_luma_cost = 1;
        txs_ctrls->limit_intra_tx_part    = 1;
        txs_ctrls->limit_inter_tx_part    = 1;
        txs_ctrls->intra_tx_part_exit_th  = 20;
        txs_ctrls->fsc_tx_part_exit_th    = 12;
        break;
    case 3: // level 4 with the cost limits
        txs_ctrls->inter_enabled = 1;
        intra_level              = 1;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 0;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 0;
        txs_ctrls->prune_tx_part_stationarity             = 0;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 0;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 1;
        txs_ctrls->mds3_drop_on_luma_cost = 1;
        txs_ctrls->limit_intra_tx_part    = 1;
        txs_ctrls->limit_inter_tx_part    = 1;
        txs_ctrls->intra_tx_part_exit_th  = 20;
        txs_ctrls->fsc_tx_part_exit_th    = 12;
        break;
    case 4:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 1;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 0;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 0;
        txs_ctrls->prune_tx_part_stationarity             = 0;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 0;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 5:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 2;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 4;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 0;
        txs_ctrls->prune_tx_part_stationarity             = 0;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 0;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 6:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 2;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 2;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 0;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 1;
        txs_ctrls->prune_tx_part_stationarity             = 2;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 1;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 7:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 2;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 1;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 1;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 1;
        txs_ctrls->prune_tx_part_stationarity             = 2;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 1;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 8:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 2;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 1;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 2;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 1;
        txs_ctrls->prune_tx_part_stationarity             = 2;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 1;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 9:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 0;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 0;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 0;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 2;
        txs_ctrls->txb_split_cap                          = 1;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 1;
        txs_ctrls->prune_tx_part_stationarity             = 2;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 2;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    case 10:
        txs_ctrls->inter_enabled = 1;
        intra_level              = 2;
        // intra txs controls
        txs_ctrls->intra_restrict_tx_partition_type_search = 3;
        txs_ctrls->intra_prune_tx_part_rd_eval             = 1;
        txs_ctrls->intra_disable_multiway_tx_part          = 0;
        txs_ctrls->intra_dry_pass_tx_part_cap              = 0;
        txs_ctrls->intra_largest_tx_size_for_small_bsize   = 0;
        // inter txs controls
        txs_ctrls->restrict_tx_partition_type_search      = 3;
        txs_ctrls->txb_split_cap                          = 0;
        txs_ctrls->prune_inter_tx_part_rd_eval            = 1;
        txs_ctrls->prune_tx_part_stationarity             = 2;
        txs_ctrls->adaptive_tx_partition_type_search_idx  = 5;
        txs_ctrls->model_based_prune_tx_search_level      = 0;
        txs_ctrls->use_largest_tx_size_for_small_bsize    = 0;
        txs_ctrls->aspect_ratio_th                        = 4;
        txs_ctrls->disable_multiway_tx_part_in_rough_mode = 1;
        txs_ctrls->tx_part_reuse_level                    = 1;
        txs_ctrls->early_mds_inter_level                  = 3;
        txs_ctrls->early_mds_intra_level                  = 3;
        // cost limits
        txs_ctrls->mds3_inter_first       = 0;
        txs_ctrls->mds3_drop_on_luma_cost = 0;
        txs_ctrls->limit_intra_tx_part    = 0;
        txs_ctrls->limit_inter_tx_part    = 0;
        txs_ctrls->intra_tx_part_exit_th  = 0;
        txs_ctrls->fsc_tx_part_exit_th    = 0;
        break;
    default:
        assert(0);
        break;
    }

    txs_ctrls->intra_enabled = intra_level == 1 || (intra_level == 2 && pcs->temporal_layer_index == 0);
    // No inter TX partition RD prune on screen content (as avm)
    if (pcs->ppcs->av2_cm->features.allow_screen_content_tools) {
        txs_ctrls->prune_inter_tx_part_rd_eval = 0;
    }
}

static void set_cfl_ctrls(ModeDecisionContext* ctx, uint8_t cfl_level) {
    CflCtrls* ctrls = &ctx->cfl_ctrls;

    switch (cfl_level) {
    case 0:
        ctrls->enabled = 0;
        break;
    case 1:
        ctrls->enabled = 1;
        ctrls->cplx_th = 0;
        break;
    case 2:
        ctrls->enabled = 1;
        ctrls->cplx_th = 0;
        break;
    case 3:
        ctrls->enabled = 1;
        ctrls->cplx_th = 5;
        break;
    case 4:
        ctrls->enabled = 1;
        ctrls->cplx_th = 10;
        break;
    case 5:
        ctrls->enabled = 1;
        ctrls->cplx_th = 55;
        break;
    default:
        assert(0);
        break;
    }
}

// Chroma intra mode search (0: off, 1: on)
static void set_uv_mode_search_ctrls(ModeDecisionContext* ctx, uint8_t uv_mode_search_level) {
    UvModeSearchCtrls* ctrls = &ctx->uv_mode_search_ctrls;

    switch (uv_mode_search_level) {
    case 0:
        ctrls->enabled = 0;
        break;
    case 1:
        ctrls->enabled = 1;
        break;
    default:
        assert(0);
        break;
    }
}

static void set_mhccp_ctrls(ModeDecisionContext* ctx, uint8_t mhccp_level) {
    MhccpCtrls* ctrls = &ctx->mhccp_ctrls;

    switch (mhccp_level) {
    case 0:
        ctrls->enabled = 0;
        break;
    case 1:
        ctrls->enabled = 1;
        break;
    default:
        assert(0);
        break;
    }
}

static void set_rate_est_ctrls(ModeDecisionContext* ctx, uint8_t rate_est_level) {
    MdRateEstCtrls* ctrls = &ctx->rate_est_ctrls;

    switch (rate_est_level) {
    case 0:
        ctrls->update_skip_ctx_dc_sign_ctx = 0;
        ctrls->update_skip_coeff_ctx       = 0;
        ctrls->coeff_rate_est_lvl          = 0;
        break;
    case 1:
        ctrls->update_skip_ctx_dc_sign_ctx = 1;
        ctrls->update_skip_coeff_ctx       = 1;
        ctrls->coeff_rate_est_lvl          = 1;
        break;
    case 2:
        ctrls->update_skip_ctx_dc_sign_ctx = 1;
        ctrls->update_skip_coeff_ctx       = 0;
        ctrls->coeff_rate_est_lvl          = 1;
        break;
    case 3:
        ctrls->update_skip_ctx_dc_sign_ctx = 1;
        ctrls->update_skip_coeff_ctx       = 0;
        ctrls->coeff_rate_est_lvl          = 2;
        break;
    case 4:
        ctrls->update_skip_ctx_dc_sign_ctx = 0;
        ctrls->update_skip_coeff_ctx       = 0;
        ctrls->coeff_rate_est_lvl          = 2;
        break;
    default:
        assert(0);
        break;
    }
#if USE_AV2_RDOQ
    ctrls->update_skip_ctx_dc_sign_ctx = 1;
#endif
}

// Count the TPL blocks of the SB whose best mode is an intra mode. Returns false if no valid
// TPL intra data is available for the SB (TPL off, not ready, or intra not tested in TPL).
static bool get_sb_tpl_intra_count(PictureControlSet* pcs, ModeDecisionContext* ctx, int* sb_intra_count) {
    PictureParentControlSet* ppcs = pcs->ppcs;

    if (!ppcs->tpl_ctrls.enable || !ppcs->tpl_src_data_ready ||
        (pcs->temporal_layer_index >= ppcs->hierarchical_levels && ppcs->tpl_ctrls.disable_intra_pred_nref)) {
        return false;
    }
    const int      aligned16_width = (ppcs->aligned_width + 15) >> 4;
    const uint32_t mb_origin_x     = ctx->sb_origin_x;
    const uint32_t mb_origin_y     = ctx->sb_origin_y;
    const int      dispenser_lvl   = ppcs->tpl_ctrls.dispenser_search_level;
    const int      tpl_blk_size    = dispenser_lvl == 0 ? 16 : dispenser_lvl == 1 ? 32 : 64;
    // tpl_src_stats_buffer is always at 16x16 granularity, so step over it for larger TPL blocks
    const int tpl_blk_step = tpl_blk_size >> 4;
    // Visible SB size (incomplete SBs at the picture boundary)
    const int sb_cols = MAX(1, get_visible_sb_width(ppcs, mb_origin_x) / tpl_blk_size);
    const int sb_rows = MAX(1, get_visible_sb_height(ppcs, mb_origin_y) / tpl_blk_size);

    const TplSrcStats* sb_tpl_src_stats =
        &ppcs->pa_me_data->tpl_src_stats_buffer[(mb_origin_y >> 4) * aligned16_width + (mb_origin_x >> 4)];
    int intra_count = 0;
    for (int i = 0; i < sb_rows; i++) {
        const TplSrcStats* tpl_src_stats = sb_tpl_src_stats + i * tpl_blk_step * aligned16_width;
        for (int j = 0; j < sb_cols; j++) {
            intra_count += is_intra_mode(tpl_src_stats->best_mode);
            tpl_src_stats += tpl_blk_step;
        }
    }
    *sb_intra_count = intra_count;
    return true;
}

static void set_intra_ctrls(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t intra_level,
                            uint8_t dist_based_ang_intra_level) {
    IntraCtrls* ctrls = &ctx->intra_ctrls;

    // If intra is disallowed at the pic level, must disallow at SB level
    if (pcs->skip_intra) {
        intra_level = 0;
    }

    assert(IMPLIES(pcs->slice_type == I_SLICE, intra_level > 0));

    switch (intra_level) {
    case 0:
        ctrls->enable_intra            = 0;
        ctrls->intra_mode_end          = DC_PRED;
        ctrls->angular_pred_level      = 1;
        ctrls->tpl_no_intra_ang_off_th = 0;
        break;
    case 1:
        ctrls->enable_intra            = 1;
        ctrls->intra_mode_end          = PAETH_PRED;
        ctrls->angular_pred_level      = 1;
        ctrls->tpl_no_intra_ang_off_th = 0;
        break;
    case 2:
        ctrls->enable_intra            = 1;
        ctrls->intra_mode_end          = SMOOTH_H_PRED;
        ctrls->angular_pred_level      = 1;
        ctrls->tpl_no_intra_ang_off_th = 0;
        break;
    case 3:
        ctrls->enable_intra            = 1;
        ctrls->intra_mode_end          = SMOOTH_H_PRED;
        ctrls->angular_pred_level      = 4;
        ctrls->tpl_no_intra_ang_off_th = 30;
        break;
    case MAX_INTRA_LEVEL - 1: // DC only (PD0)
        ctrls->enable_intra            = 1;
        ctrls->intra_mode_end          = DC_PRED;
        ctrls->angular_pred_level      = 1;
        ctrls->tpl_no_intra_ang_off_th = 0;
        break;
    default:
        assert(0);
        break;
    }

    // No directional mode in the SB if TPL found no intra block in it and the refs have little intra
    if (ctrls->enable_intra && ctrls->tpl_no_intra_ang_off_th && ctrls->angular_pred_level &&
        pcs->ref_intra_percentage < ctrls->tpl_no_intra_ang_off_th) {
        int sb_intra_count;
        if (get_sb_tpl_intra_count(pcs, ctx, &sb_intra_count) && !sb_intra_count) {
            ctrls->angular_pred_level = 0;
        }
    }

    switch (dist_based_ang_intra_level) {
    case 0:
        ctrls->skip_angular_delta1_th = -1;
        ctrls->skip_angular_delta2_th = -1;
        ctrls->skip_angular_delta3_th = -1;
        break;
    case 1:
        ctrls->skip_angular_delta1_th = 25;
        ctrls->skip_angular_delta2_th = 25;
        ctrls->skip_angular_delta3_th = 25;
        break;
    default:
        assert(0);
        break;
    }
    /* For PD1, the ability to skip intra must be set at the pic level to ensure all SBs
    perform inverse TX and generate the recon. */
    ctx->skip_intra = pcs->skip_intra;
}

static void set_mds0_controls(ModeDecisionContext* ctx, uint8_t mds0_level) {
    Mds0Ctrls* ctrls = &ctx->mds0_ctrls;
    switch (mds0_level) {
    case 0:
        ctrls->pruning_method_th = 0;
        break;
    case 1:
        ctrls->pruning_method_th                       = 100;
        ctrls->per_class_dist_to_cost_th[CAND_CLASS_0] = 50;
        ctrls->per_class_dist_to_cost_th[CAND_CLASS_1] = 10;
        ctrls->per_class_dist_to_cost_th[CAND_CLASS_2] = 10;
        ctrls->per_class_dist_to_cost_th[CAND_CLASS_3] = 50;
        ctrls->per_class_dist_to_cost_th[CAND_CLASS_5] = 50;
        break;
    case 2:
        ctrls->pruning_method_th = (uint8_t)~0;
        ctrls->dist_to_cost_th   = 0;
        break;
    default:
        assert(0);
        break;
    }
}

// Multi-Pass PD: how far PD_PASS_1 may refine around the block PD_PASS_0 chose, and how close PD_PASS_0's
// own decision has to have been for it to be allowed that far (svt_aom_record_pd0_info). Level 0 replays
// PD_PASS_0's decision exactly.
// Returns th scaled by the QP-based weight. The never-deny sentinel is passed through untouched:
// scaling it would leave a real limit behind, and a level that asks for no limit means it.
static uint16_t scale_depth_refinement_th(uint16_t th, uint32_t q_weight, uint32_t q_weight_denom) {
    if (th == DEPTH_REFINE_MAX_DEVIATION_PCT) {
        return th;
    }

    return (uint16_t)DIVIDE_AND_ROUND(th * q_weight, q_weight_denom);
}

static void set_block_based_depth_refinement_controls(SequenceControlSet* scs, DepthRefinementCtrls* ctrls,
                                                      uint8_t depth_refinement_level) {
    // enc_mode can change mid-stream, so a threshold this level does not set could still hold the
    // value a previous level left, already scaled once. Start clean.
    *ctrls = (DepthRefinementCtrls){0};

    switch (depth_refinement_level) {
    case 0:
        ctrls->max_up               = 0;
        ctrls->max_down             = 0;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 0;
        ctrls->down_density_tl_step = 0;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 0;
        break;
    case 1:
        ctrls->max_up               = 3;
        ctrls->max_down             = 3;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 0;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->up_th_2              = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->up_th_3              = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->down_th_1            = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->down_th_2            = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->down_th_3            = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->q_weight             = 0;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 0;
        break;
    case 2:
        ctrls->max_up               = 2;
        ctrls->max_down             = 3;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 0;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->up_th_2              = 125;
        ctrls->down_th_1            = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->down_th_2            = 100;
        ctrls->down_th_3            = 50;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 0;
        break;
    case 3:
        ctrls->max_up               = 2;
        ctrls->max_down             = 3;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 20;
        ctrls->up_th_1              = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->up_th_2              = 125;
        ctrls->down_th_1            = DEPTH_REFINE_MAX_DEVIATION_PCT;
        ctrls->down_th_2            = 100;
        ctrls->down_th_3            = 50;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 0;
        break;
    case 4:
        ctrls->max_up               = 2;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 150;
        ctrls->up_th_2              = 125;
        ctrls->down_th_1            = 125;
        ctrls->down_th_2            = 100;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 0;
        break;
    case 5:
        ctrls->max_up               = 2;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 150;
        ctrls->up_th_2              = 125;
        ctrls->down_th_1            = 125;
        ctrls->down_th_2            = 100;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 0;
        ctrls->trust_skip_max_qp    = 0;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 0;
        ctrls->cost_band_th         = 50;
        break;
    case 6:
        ctrls->max_up               = 2;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 150;
        ctrls->up_th_2              = 125;
        ctrls->down_th_1            = 125;
        ctrls->down_th_2            = 100;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 7:
        ctrls->max_up               = 2;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 100;
        ctrls->up_th_2              = 75;
        ctrls->down_th_1            = 75;
        ctrls->down_th_2            = 50;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 8:
        ctrls->max_up               = 1;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 100;
        ctrls->up_th_2              = 75;
        ctrls->down_th_1            = 75;
        ctrls->down_th_2            = 50;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 9:
        ctrls->max_up               = 1;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 100;
        ctrls->up_th_2              = 75;
        ctrls->down_th_1            = 75;
        ctrls->down_th_2            = 25;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 10:
        ctrls->max_up               = 1;
        ctrls->max_down             = 2;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 100;
        ctrls->up_th_2              = 75;
        ctrls->down_th_1            = 75;
        ctrls->down_th_2            = 8;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 11:
        ctrls->max_up               = 1;
        ctrls->max_down             = 1;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 75;
        ctrls->down_th_1            = 50;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 50;
        break;
    case 12:
        ctrls->max_up               = 1;
        ctrls->max_down             = 1;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->up_th_1              = 40;
        ctrls->down_th_1            = 20;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 100;
        break;
    case 13:
        ctrls->max_up               = 0;
        ctrls->max_down             = 1;
        ctrls->down_density_th[0]   = 0;
        ctrls->down_density_th[1]   = 0;
        ctrls->down_density_th[2]   = 145;
        ctrls->down_density_tl_step = 0;
        ctrls->down_th_1            = 10;
        ctrls->q_weight             = 1;
        ctrls->trust_skip_min_size  = 32;
        ctrls->trust_skip_max_qp    = 200;
        ctrls->ref_min_sq_size_up   = 0;
        ctrls->ref_min_sq_size_down = 64;
        ctrls->cost_band_th         = 400;
        break;
    default:
        assert(0);
        break;
    }

    if (scs->static_config.qp >= ctrls->trust_skip_max_qp) {
        ctrls->trust_skip_min_size = 0;
    }

    // The weight only ever shrinks a threshold, and it shrinks it hardest at low QP, so refinement is
    // held close to PD_PASS_0's decision there and left wide at high QP, where PD_PASS_0 codes large
    // blocks and its choice is the least reliable.
    if (ctrls->q_weight) {
        uint32_t q_weight, q_weight_denom;
        svt_aom_get_qp_based_th_scaling_factors(scs->qp_based_th_scaling_ctrls.depths_qp_based_th_scaling,
                                                &q_weight,
                                                &q_weight_denom,
                                                scs->static_config.qp,
                                                scs->static_config.encoder_bit_depth);

        ctrls->up_th_1 = scale_depth_refinement_th(ctrls->up_th_1, q_weight, q_weight_denom);
        ctrls->up_th_2 = scale_depth_refinement_th(ctrls->up_th_2, q_weight, q_weight_denom);
        ctrls->up_th_3 = scale_depth_refinement_th(ctrls->up_th_3, q_weight, q_weight_denom);

        ctrls->down_th_1 = scale_depth_refinement_th(ctrls->down_th_1, q_weight, q_weight_denom);
        ctrls->down_th_2 = scale_depth_refinement_th(ctrls->down_th_2, q_weight, q_weight_denom);
        ctrls->down_th_3 = scale_depth_refinement_th(ctrls->down_th_3, q_weight, q_weight_denom);
    }
}

/*
 * Generate per-SB MD settings (do not change per-PD)
 */
void svt_aom_sig_deriv_enc_dec_common(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx) {
    EncMode       enc_mode          = pcs->enc_mode;
    const bool    rtc_tune          = scs->static_config.rtc;
    const bool    allintra          = scs->allintra;
    const int32_t sq_qp             = scs->static_config.qp;
    const uint8_t sc_class1         = pcs->ppcs->sc_class1;
    const uint8_t is_not_last_layer = !pcs->ppcs->is_highest_layer;

    // Multi-Pass PD: set depth_refinement_level.
    int depth_refinement_level;
    if (sc_class1) {
        if (enc_mode <= ENC_M1) {
            depth_refinement_level = is_not_last_layer ? 1 : 2;
        } else if (enc_mode <= ENC_M5) {
            depth_refinement_level = 2;
        } else {
            depth_refinement_level = 7;
        }
    } else {
        if (enc_mode <= ENC_M2) {
            depth_refinement_level = 3;
        } else if (enc_mode <= ENC_M4) {
            if (pcs->ppcs->input_resolution >= INPUT_SIZE_4K_RANGE) {
                if (pcs->coeff_lvl == HIGH_LVL || pcs->coeff_lvl == NORMAL_LVL) {
                    depth_refinement_level = is_not_last_layer ? 4 : 12;
                } else {
                    depth_refinement_level = is_not_last_layer ? 4 : 7;
                }
            } else {
                depth_refinement_level = is_not_last_layer ? 4 : 6;
            }
        } else if (enc_mode <= ENC_M6) {
            if (pcs->coeff_lvl == HIGH_LVL) {
                depth_refinement_level = 13;
            } else {
                depth_refinement_level = is_not_last_layer ? 7 : 12;
            }
        } else {
            depth_refinement_level = 13;
        }
    }
    // QP-banding (not applied to screen content, which keeps the levels set for it above: the levels of the low QP
    // band prune the depths that text and graphics need)
    const int32_t qp_bd_offset = svt_av2_get_qindex_bit_depth_offset(scs->static_config.encoder_bit_depth);
    if (sc_class1) {
    } else if (scs->seq_qp_mod && !(enc_mode <= ENC_MRVS) && enc_mode <= ENC_M1 && !rtc_tune && !allintra &&
               sq_qp <= 125 + qp_bd_offset) {
        depth_refinement_level = depth_refinement_level ? MAX(5, depth_refinement_level) : depth_refinement_level;
    } else if (scs->seq_qp_mod && !(enc_mode <= ENC_M1) && enc_mode <= ENC_M2 && !rtc_tune && !allintra &&
               sq_qp <= 170 + qp_bd_offset) {
        depth_refinement_level = depth_refinement_level ? MAX(5, depth_refinement_level) : depth_refinement_level;
    } else if (scs->seq_qp_mod && !(enc_mode <= ENC_M2) && enc_mode <= ENC_M4 && !rtc_tune && !allintra) {
        if (sq_qp <= 125 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(10, depth_refinement_level) : depth_refinement_level;
        } else if (sq_qp <= 150 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(9, depth_refinement_level) : depth_refinement_level;
        } else if (sq_qp <= 160 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(8, depth_refinement_level) : depth_refinement_level;
        } else if (sq_qp <= 170 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(6, depth_refinement_level) : depth_refinement_level;
        } else if (sq_qp <= 180 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(5, depth_refinement_level) : depth_refinement_level;
        }
    } else if (scs->seq_qp_mod && !(enc_mode <= ENC_M4) && enc_mode <= ENC_M5 && !rtc_tune && !allintra) {
        if (sq_qp <= 150 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(11, depth_refinement_level) : depth_refinement_level;
        } else if (sq_qp <= 170 + qp_bd_offset) {
            depth_refinement_level = depth_refinement_level ? MAX(8, depth_refinement_level) : depth_refinement_level;
        }
    } else if (scs->seq_qp_mod && !(enc_mode <= ENC_M5) && !rtc_tune && !allintra && sq_qp <= 125 + qp_bd_offset) {
        depth_refinement_level = depth_refinement_level ? MAX(13, depth_refinement_level) : depth_refinement_level;
    }

    set_block_based_depth_refinement_controls(scs, &ctx->depth_refinement_ctrls, depth_refinement_level);

    ctx->depth_removal_ctrls.disallow_below_64x64 = 0;
    ctx->depth_removal_ctrls.disallow_below_32x32 = 0;
    /*
    if disallow_below_16x16 is turned ON then enable_me_8x8 should be turned OFF for the same preset in order to save memory and cycles as that feature optimizes the me_candidate_array,
    me_mv_array and the total_me_candidate_index arrays when 8x8 blocks are not used

    if any check other than an I-SLICE check is used on disallow_below_16x16 then the enable_me_8x8 should be turned ON for the entire preset because without the 8x8 me data the non I-SLICE pictures
    that use 8x8 blocks will lose significant BD-Rate as the parent 16x16 me data will be used for the 8x8 blocks
    */
    ctx->depth_removal_ctrls.disallow_below_16x16 = 0;
    ctx->depth_removal_ctrls.disallow_below_8x8   = 0;
    set_depth_removal_level_controls(pcs, ctx, pcs->pic_depth_removal_level);

    if (scs->static_config.max_tx_size == 32) {
        // Ensure we allow at least 32x32 transforms
        ctx->depth_removal_ctrls.disallow_below_64x64 = false;
    }
}

int get_partition_level_default(EncMode enc_mode, ResolutionRange input_resolution, uint8_t is_not_last_layer) {
    int part_level = 0;
    if (enc_mode <= ENC_MRVS) {
        part_level = 2;
    } else if (enc_mode <= ENC_MRS) {
        part_level = input_resolution <= INPUT_SIZE_240p_RANGE ? 3 : 4;
    } else if (enc_mode <= ENC_MR) {
        part_level = input_resolution <= INPUT_SIZE_240p_RANGE ? 5 : 6;
    } else if (enc_mode <= ENC_M0) {
        part_level = input_resolution <= INPUT_SIZE_240p_RANGE ? 7 : 8;
    } else if (enc_mode <= ENC_M4) {
        part_level = is_not_last_layer ? 9 : 10;
    } else if (enc_mode <= ENC_M5) {
        part_level = 10;
    } else if (enc_mode <= ENC_M6) {
        part_level = 12;
    } else {
        part_level = 0;
    }
    return part_level;
}

int get_partition_level_rtc(EncMode enc_mode) {
    int part_level = 0;
    if (enc_mode <= ENC_MRVS) {
        part_level = 1;
    } else if (enc_mode <= ENC_M0) {
        part_level = 7;
    } else if (enc_mode <= ENC_M5) {
        part_level = 9;
    } else {
        part_level = 0;
    }
    return part_level;
}

int get_partition_level_allintra(EncMode enc_mode) {
    int part_level = 0;
    if (enc_mode <= ENC_MRVS) {
        part_level = 1;
    } else if (enc_mode <= ENC_M0) {
        part_level = 7;
    } else if (enc_mode <= ENC_M5) {
        part_level = 9;
    } else {
        part_level = 0;
    }
    return part_level;
}

void set_partition_ctrls(const PictureControlSet* pcs, PartitionCtrls* ctrls, uint8_t partition_level,
                         const TipCtrls* tip_ctrls) {
    switch (partition_level) {
    case 0:
        ctrls->use_sq_only                     = 1;
        ctrls->enable_3way_parts               = 0;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 0;
        ctrls->max_pb_aspect_ratio             = 4;
        ctrls->bslice_4xN_level                = 0;
        ctrls->current_depth_split_cost_th     = 50;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 50;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 0;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 0;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 0;
        ctrls->prune_part_4b_with_part_4a      = 0;
        ctrls->prune_4b_cost_th                = 0;
        ctrls->prune_part_4_with_part_3        = 0;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 0;
        ctrls->skip_4way_top_layer             = 0;
        ctrls->prune_4way_with_boundary        = 0;
        ctrls->reuse_prev_partition            = 0;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 0;
        ctrls->prune_ext_part_rect             = 0;
        ctrls->prune_part_3_with_rect          = 0;
        ctrls->prune_part_3_rect_loss_margin   = -1;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 0;
        ctrls->dist_exit_th                    = 2;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 15;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 1:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 1;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 0;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 0;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 0;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 0;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 0;
        ctrls->prune_part_4b_with_part_4a      = 0;
        ctrls->prune_4b_cost_th                = 0;
        ctrls->prune_part_4_with_part_3        = 0;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 0;
        ctrls->skip_4way_top_layer             = 0;
        ctrls->prune_4way_with_boundary        = 0;
        ctrls->reuse_prev_partition            = 0;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 0;
        ctrls->prune_ext_part_rect             = 0;
        ctrls->prune_part_3_with_rect          = 0;
        ctrls->prune_part_3_rect_loss_margin   = -1;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 0;
        ctrls->dist_exit_th                    = 0;
        ctrls->rate_exit_th                    = 0;
        ctrls->use_split_only                  = 0;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 0;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 0;
        ctrls->skip_breakout_split             = 0;
        break;
    case 2:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 1;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 0;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 1;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 1;
        ctrls->prune_ext_part_none             = 0;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 0;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 0;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 1;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 7;
        ctrls->reuse_searched_blks             = 1;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 0;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 1;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 0;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 3: // level 7 with less pruning of the split and of the 2-way, 3-way and 4-way shapes
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 1;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 0;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 1;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 1;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 1;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 7;
        ctrls->reuse_searched_blks             = 1;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 1;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 200;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 4: // level 8 with less pruning of the split and of the 2-way, 3-way and 4-way shapes
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 0;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 1;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 1;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 1;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 7;
        ctrls->reuse_searched_blks             = 1;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 1;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 200;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 5: // level 7 without use_split_only at high QPs and without prune_part_4_horz_or_vert
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 1;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 60;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 1;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 7;
        ctrls->reuse_searched_blks             = 1;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 200;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 6: // level 8 without use_split_only at high QPs and without prune_part_4_horz_or_vert
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 60;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 0;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 1;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 7;
        ctrls->reuse_searched_blks             = 1;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 200;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 7:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 1;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 60;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 0;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 8:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 1;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 8;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 60;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 110;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 16;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 0;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 60;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 1;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 0;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 0;
        break;
    case 9:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 0;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 4;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 50;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 100;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 30;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 1;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 50;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 2;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 150;
        ctrls->rate_exit_th                    = 2500;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 15;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 1;
        break;
    case 10:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 0;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 4;
        ctrls->bslice_4xN_level                = 1;
        ctrls->current_depth_split_cost_th     = 50;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 50;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 60;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 1;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 50;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 2;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 300;
        ctrls->rate_exit_th                    = 3000;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 15;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 1;
        break;
    case 11:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 0;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 4;
        ctrls->bslice_4xN_level                = 0;
        ctrls->current_depth_split_cost_th     = 50;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 50;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 60;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 1;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 50;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 2;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 450;
        ctrls->rate_exit_th                    = 4250;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 400;
        ctrls->part_rate_vs_none_rate_th_tip   = 15;
        ctrls->skip_breakout                   = 1;
        ctrls->skip_breakout_split             = 1;
        break;
    case 12:
        ctrls->use_sq_only                     = 0;
        ctrls->enable_3way_parts               = 0;
        ctrls->enable_4way_parts               = 0;
        ctrls->enable_4xN_blocks               = 1;
        ctrls->max_pb_aspect_ratio             = 4;
        ctrls->bslice_4xN_level                = 2;
        ctrls->current_depth_split_cost_th     = 50;
        ctrls->current_depth_early_exit_th     = 0;
        ctrls->parent_depth_split_cost_th      = 50;
        ctrls->parent_depth_early_exit_th      = 0;
        ctrls->H_vs_V_split_rate_th            = 90;
        ctrls->H_vs_V_keep_with_sub_split      = 0;
        ctrls->pd0_leaf_zero_res               = 1;
        ctrls->ext_part_rate_th                = 10;
        ctrls->ext_part_rate_qp_only           = 0;
        ctrls->prune_ext_part_none             = 1;
        ctrls->prune_part_4b_with_part_4a      = 1;
        ctrls->prune_4b_cost_th                = 50;
        ctrls->prune_part_4_with_part_3        = 1;
        ctrls->prune_part_4_horz_or_vert       = 1;
        ctrls->uneven_4way_recur_depth_level   = 1;
        ctrls->skip_4way_top_layer             = 1;
        ctrls->prune_4way_with_boundary        = 1;
        ctrls->reuse_prev_partition            = 1;
        ctrls->reuse_mode_cache                = 1;
        ctrls->skip_uncached_modes             = 0;
        ctrls->skip_revisit_by_rd_bound        = 1;
        ctrls->known_cost_exit_shift           = 0;
        ctrls->reuse_searched_blks             = 0;
        ctrls->adaptive_partition_search_order = 1;
        ctrls->prune_ext_part_rect             = 2;
        ctrls->prune_part_3_with_rect          = 2;
        ctrls->prune_part_3_rect_loss_margin   = 0;
        ctrls->keep_part_3_with_sub_split      = 0;
        ctrls->ext_recur_depth_level           = 1;
        ctrls->dist_exit_th                    = 300;
        ctrls->rate_exit_th                    = 3000;
        ctrls->use_split_only                  = 1;
        ctrls->use_split_only_off_qp           = 0;
        ctrls->part_rate_vs_none_rate_th       = 200;
        ctrls->part_rate_vs_none_rate_th_tip   = 15;
        ctrls->skip_breakout                   = 2;
        ctrls->skip_breakout_split             = 1;
        break;
    default:
        assert(0);
        break;
    }

    // If only using square blocks, don't skip testing H/V based on their relative rates
    // because only one should be tested anyway and skipping may result in some depths not
    // being properly tested
    if (ctrls->use_sq_only) {
        ctrls->H_vs_V_split_rate_th = 0;
    }
    // TIP levels without partition breakouts (tip_ctrls is NULL when only the partition shapes are needed)
    if (tip_ctrls && tip_ctrls->enabled && !tip_ctrls->part_breakout) {
        ctrls->skip_breakout                 = 0;
        ctrls->part_rate_vs_none_rate_th_tip = 0;
    }
#if DISALLOW_4X4
    ctrls->enable_4xN_blocks = 0;
#endif

    // pcs will be NULL when only the partition shapes are needed (e.g. @ memory allocation). Therefore, signals
    // that affect memory allocation should not use pcs to be set.
    if (pcs) {
        uint32_t q_weight, q_weight_denom;
        svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.partition_qp_based_th_scaling,
                                                &q_weight,
                                                &q_weight_denom,
                                                pcs->ppcs->scs->static_config.qp,
                                                pcs->ppcs->scs->static_config.encoder_bit_depth);
        int offset = MAX(0, (30 * ((int)q_weight_denom - (int)q_weight)) / (int)q_weight_denom);

        if (ctrls->current_depth_split_cost_th && ctrls->current_depth_split_cost_th > 30) {
            ctrls->current_depth_split_cost_th = MAX(ctrls->current_depth_split_cost_th - offset, 30);
        }
        if (ctrls->parent_depth_split_cost_th && ctrls->parent_depth_split_cost_th > 30) {
            ctrls->parent_depth_split_cost_th = MAX(ctrls->parent_depth_split_cost_th - offset, 30);
        }
        if (ctrls->H_vs_V_split_rate_th && ctrls->H_vs_V_split_rate_th < 60) {
            ctrls->H_vs_V_split_rate_th = MIN(ctrls->H_vs_V_split_rate_th + offset, 60);
        }
        // Inter frames with mostly intra references: later frames rarely copy their blocks, a better shape pays back less
        const bool mostly_intra_refs = pcs->slice_type != I_SLICE && pcs->ref_intra_percentage >= 50;
        if (ctrls->ext_part_rate_th && ctrls->ext_part_rate_th < 30) {
            const int base_th       = ctrls->ext_part_rate_qp_only && !mostly_intra_refs ? 0 : ctrls->ext_part_rate_th;
            ctrls->ext_part_rate_th = MIN(base_th + offset, 30);
        }
        if (pcs->slice_type == I_SLICE || mostly_intra_refs) {
            ctrls->H_vs_V_keep_with_sub_split = 0;
        }
        if (ctrls->use_split_only_off_qp &&
            normalize_qindex_to_8bit(pcs->scs->static_config.qp, pcs->scs->static_config.encoder_bit_depth) >=
                ctrls->use_split_only_off_qp) {
            ctrls->use_split_only = 0;
        }
        if (ctrls->prune_4b_cost_th && ctrls->prune_4b_cost_th > 30) {
            ctrls->prune_4b_cost_th = MAX(ctrls->prune_4b_cost_th - offset, 30);
        }
        if (ctrls->part_rate_vs_none_rate_th && ctrls->part_rate_vs_none_rate_th < 300) {
            ctrls->part_rate_vs_none_rate_th = MIN(ctrls->part_rate_vs_none_rate_th + 2 * offset, 300);
        }
    }
}

void svt_aom_sig_deriv_enc_dec_default(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    EncMode                  enc_mode          = pcs->enc_mode;
    PictureParentControlSet* ppcs              = pcs->ppcs;
    const bool               is_not_last_layer = !ppcs->is_highest_layer;
    const uint32_t           encoder_bit_depth = pcs->scs->static_config.encoder_bit_depth;

    PdPass pd_pass = ctx->pd_pass;

    int part_level = get_partition_level_default(enc_mode, ppcs->input_resolution, is_not_last_layer);
    set_partition_ctrls(pcs,
                        &ctx->part_ctrls,
                        pd_pass == PD_PASS_0 ? (part_level ? MAX(part_level, 12) : 0) : part_level,
                        &pcs->scs->tip_ctrls);
    if (ppcs->sc_class1 && enc_mode <= ENC_M0 && pd_pass != PD_PASS_0) {
        ctx->part_ctrls.ext_recur_depth_level = 0;
    }
    svt_aom_set_nic_controls(ctx, pd_pass == PD_PASS_0 ? 11 : pcs->nic_level);

    svt_aom_set_txt_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txt_level, encoder_bit_depth);
    svt_aom_set_ist_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->inter_ist_level);
    ctx->txt_ctrls.satd_early_exit_keep_idtx_1d = ppcs->sc_class1 && enc_mode <= ENC_M5;
    ctx->av2x->svt_omvs_early_term_off          = ppcs->sc_class1 && enc_mode <= ENC_M1;
    svt_aom_set_cctx_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cctx_level);

    set_interpolation_search_level_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->interpolation_search_level);

    ctx->chroma_blind = pd_pass == PD_PASS_0;
    set_cfl_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cfl_level);
    set_uv_mode_search_ctrls(ctx, pd_pass == PD_PASS_0 || enc_mode > ENC_MRVS ? 0 : 1);
    set_mhccp_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mhccp_level);

    ctx->global_mv_injection = pd_pass == PD_PASS_0 ? 0 : ppcs->gm_ctrls.enabled;
    ctx->skip_mode_injection = 1; // Skip mode injection is needed for PD_PASS_0
    ctx->near_injection      = pd_pass == PD_PASS_0 ? 0 : 1;
    // M1-M3: NEW_NEARMV / NEAR_NEWMV candidates on base pictures only; M4+: off
    ctx->new_near_injection = pd_pass == PD_PASS_0
        ? 0
        : (enc_mode <= ENC_M0 || (enc_mode <= ENC_M3 && pcs->temporal_layer_index == 0));
    // MR: TIP also in PD_PASS_0 (avm searches TIP in its partition dry pass)
    ctx->tip_injection = pd_pass == PD_PASS_0 && !(enc_mode <= ENC_MRVS) ? 0 : 1;

    ctx->reduce_comp_refs_near_near = !(enc_mode <= ENC_M0);
    ctx->reduce_max_drl_refmvs      = !(enc_mode <= ENC_MRS);
    if (pd_pass == PD_PASS_1 && enc_mode >= ENC_M5) {
        ctx->near_drl_cap      = 3;
        ctx->near_near_drl_cap = 2;
    } else {
        ctx->near_drl_cap      = 0;
        ctx->near_near_drl_cap = 0;
    }

    svt_aom_set_wm_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->wm_level, pcs->temporal_layer_index);
    svt_aom_set_cwp_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cwp_level);
    set_bawp_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->bawp_level);
    svt_aom_set_mrls_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mrls_level);
    svt_aom_set_intra_dip_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->dip_level);
    svt_aom_set_fsc_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->fsc_level);
    svt_aom_set_flex_mv_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->flex_mv_level);
    set_jmvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->jmvd_level);
    set_comp_mv_search_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->comp_mv_search_level);
    set_amvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->amvd_level);

#if EN_3X3_INJECTION
    ctx->unipred3x3_injection = pd_pass == PD_PASS_0 ? 0 : pcs->unipred3x3_injection;
    svt_aom_set_bipred3x3_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->bipred3x3_injection);
#endif
    set_inter_comp_controls(&ctx->inter_comp_ctrls, pd_pass == PD_PASS_0 ? 0 : pcs->inter_compound_mode);
    bool mrp_blind = pd_pass == PD_PASS_0 ? (enc_mode <= ENC_M0 ? false : true) : false;
    ctx->max_refs  = mrp_blind ? 2 /*use closest 2 refs only*/ : INTER_REFS_PER_FRAME;
    svt_aom_set_dist_based_ref_pruning_controls(&ctx->ref_pruning_ctrls, mrp_blind ? 0 : pcs->dist_based_ref_pruning);

    set_rdoq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->rdoq_level);
    set_tcq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->tcq_level, pcs->scs->static_config.encoder_bit_depth);
    set_inter_intra_ctrls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->inter_intra_level);
    set_txs_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txs_level);

    ctx->md_allow_intrabc = pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->av2_cm->features.allow_intrabc;
    ctx->md_palette_level = pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->palette_level;

    md_me_refinement_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->md_me_refinement_level);
    svt_aom_md_pme_search_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->md_pme_level);
    uint8_t me_subpel_level;
    if (pd_pass == PD_PASS_0) {
        if (enc_mode <= ENC_M0) {
            me_subpel_level = 1;
        } else if (enc_mode <= ENC_M5) {
            me_subpel_level = 6;
        } else {
            me_subpel_level = 0;
        }
    } else {
        if (enc_mode <= ENC_M5) {
            me_subpel_level = 1;
        } else if (enc_mode <= ENC_M6) {
            me_subpel_level = 2;
        } else if (enc_mode <= ENC_M8) {
            me_subpel_level = 4;
        } else {
            me_subpel_level = 6;
        }
    }
    md_subpel_me_controls(ctx, me_subpel_level);

    uint8_t pme_subpel_level;
    if (enc_mode <= ENC_M6) {
        pme_subpel_level = 1;
    } else {
        pme_subpel_level = 2;
    }
    md_subpel_pme_controls(ctx, pme_subpel_level);
    uint8_t rate_est_level = pcs->rate_est_level;
    set_rate_est_ctrls(ctx, rate_est_level);

    ctx->approx_inter_rate = pcs->approx_inter_rate;
    ctx->shut_fast_rate    = false;

    uint8_t intra_level                = pd_pass == PD_PASS_0 ? MAX_INTRA_LEVEL - 1 : pcs->intra_level;
    uint8_t dist_based_ang_intra_level = pcs->dist_based_ang_intra_level;
    set_intra_ctrls(pcs, ctx, intra_level, dist_based_ang_intra_level);

    set_mds0_controls(ctx, pcs->mds0_level);
    ctx->tune_ssim_level = SSIM_LVL_0;
}

void svt_aom_sig_deriv_enc_dec_rtc(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    EncMode                  enc_mode          = pcs->enc_mode;
    PictureParentControlSet* ppcs              = pcs->ppcs;
    const uint32_t           encoder_bit_depth = pcs->scs->static_config.encoder_bit_depth;

    PdPass pd_pass = ctx->pd_pass;

    int part_level = get_partition_level_rtc(enc_mode);

    set_partition_ctrls(pcs,
                        &ctx->part_ctrls,
                        pd_pass == PD_PASS_0 ? (part_level ? MAX(part_level, 12) : 0) : part_level,
                        &pcs->scs->tip_ctrls);
    svt_aom_set_nic_controls(ctx, pd_pass == PD_PASS_0 ? 11 : pcs->nic_level);

    svt_aom_set_txt_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txt_level, encoder_bit_depth);
    svt_aom_set_ist_controls(ctx, 0);
    svt_aom_set_cctx_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cctx_level);

    set_interpolation_search_level_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->interpolation_search_level);

    ctx->chroma_blind = pd_pass == PD_PASS_0;
    set_cfl_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cfl_level);
    set_uv_mode_search_ctrls(ctx, pd_pass == PD_PASS_0 || enc_mode > ENC_M0 ? 0 : 1);
    set_mhccp_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mhccp_level);

    ctx->global_mv_injection = pd_pass == PD_PASS_0 ? 0 : ppcs->gm_ctrls.enabled;

    ctx->skip_mode_injection = 1; // Skip mode injection is needed for PD_PASS_0
    ctx->near_injection      = pd_pass == PD_PASS_0 ? 0 : 1;
    ctx->new_near_injection  = pd_pass == PD_PASS_0 ? 0 : 1;
    ctx->tip_injection       = pd_pass == PD_PASS_0 ? 0 : 1;

    ctx->reduce_comp_refs_near_near = !(enc_mode <= ENC_M1);
    ctx->reduce_max_drl_refmvs      = !(enc_mode <= ENC_MR);
    ctx->near_drl_cap               = 0;
    ctx->near_near_drl_cap          = 0;

    svt_aom_set_wm_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->wm_level, pcs->temporal_layer_index);
    svt_aom_set_cwp_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cwp_level);
    set_bawp_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->bawp_level);
    svt_aom_set_mrls_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mrls_level);
    svt_aom_set_intra_dip_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->dip_level);
    svt_aom_set_fsc_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->fsc_level);
    svt_aom_set_flex_mv_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->flex_mv_level);
    set_jmvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->jmvd_level);
    set_comp_mv_search_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->comp_mv_search_level);
    set_amvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->amvd_level);

#if EN_3X3_INJECTION
    ctx->unipred3x3_injection = pd_pass == PD_PASS_0 ? 0 : pcs->unipred3x3_injection;
    svt_aom_set_bipred3x3_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->bipred3x3_injection);
#endif
    set_inter_comp_controls(&ctx->inter_comp_ctrls, pd_pass == PD_PASS_0 ? 0 : pcs->inter_compound_mode);
    bool mrp_blind = pd_pass == PD_PASS_0 ? (enc_mode <= ENC_M1 ? false : true) : false;
    ctx->max_refs  = mrp_blind ? 2 /*use closest 2 refs only*/ : INTER_REFS_PER_FRAME;
    svt_aom_set_dist_based_ref_pruning_controls(&ctx->ref_pruning_ctrls, mrp_blind ? 0 : pcs->dist_based_ref_pruning);

    set_rdoq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->rdoq_level);
    set_tcq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->tcq_level, pcs->scs->static_config.encoder_bit_depth);
    set_inter_intra_ctrls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->inter_intra_level);
    set_txs_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txs_level);

    ctx->md_allow_intrabc = ctx->pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->av2_cm->features.allow_intrabc;
    ctx->md_palette_level = ctx->pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->palette_level;

    md_me_refinement_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->md_me_refinement_level);
    svt_aom_md_pme_search_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->md_pme_level);
    uint8_t me_subpel_level;
    if (pd_pass == PD_PASS_0) {
        if (enc_mode <= ENC_M1) {
            me_subpel_level = 3;
        } else {
            me_subpel_level = 6;
        }
    } else {
        if (enc_mode <= ENC_M9) {
            me_subpel_level = 3;
        } else {
            me_subpel_level = 6;
        }
    }
    md_subpel_me_controls(ctx, me_subpel_level);

    uint8_t pme_subpel_level;
    if (enc_mode <= ENC_M5) {
        pme_subpel_level = 1;
    } else {
        pme_subpel_level = 2;
    }
    md_subpel_pme_controls(ctx, pme_subpel_level);
    uint8_t rate_est_level = pcs->rate_est_level;
    set_rate_est_ctrls(ctx, rate_est_level);

    ctx->approx_inter_rate = pcs->approx_inter_rate;
    ctx->shut_fast_rate    = false;

    uint8_t intra_level                = pd_pass == PD_PASS_0 ? MAX_INTRA_LEVEL - 1 : pcs->intra_level;
    uint8_t dist_based_ang_intra_level = pcs->dist_based_ang_intra_level;
    set_intra_ctrls(pcs, ctx, intra_level, dist_based_ang_intra_level);

    set_mds0_controls(ctx, pcs->mds0_level);
    ctx->tune_ssim_level = SSIM_LVL_0;
}

void svt_aom_sig_deriv_enc_dec_allintra(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    EncMode enc_mode = pcs->enc_mode;

    const uint32_t encoder_bit_depth = pcs->scs->static_config.encoder_bit_depth;

    PdPass pd_pass = ctx->pd_pass;

    int part_level = get_partition_level_allintra(enc_mode);

    set_partition_ctrls(pcs,
                        &ctx->part_ctrls,
                        pd_pass == PD_PASS_0 ? (part_level ? MAX(part_level, 12) : 0) : part_level,
                        &pcs->scs->tip_ctrls);
    ctx->max_refs = INTER_REFS_PER_FRAME;
    svt_aom_set_nic_controls(ctx, pd_pass == PD_PASS_0 ? 11 : pcs->nic_level);

    svt_aom_set_txt_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txt_level, encoder_bit_depth);
    svt_aom_set_ist_controls(ctx, 0);
    svt_aom_set_cctx_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cctx_level);

    set_interpolation_search_level_ctrls(ctx, 0);

    ctx->chroma_blind = pd_pass == PD_PASS_0;
    set_cfl_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->cfl_level);
    set_uv_mode_search_ctrls(ctx, pd_pass == PD_PASS_0 || enc_mode > ENC_M0 ? 0 : 1);
    set_mhccp_ctrls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mhccp_level);

    ctx->global_mv_injection = 0;
    ctx->skip_mode_injection = 0;
    ctx->near_injection      = 0;
    ctx->new_near_injection  = 0;
    ctx->near_drl_cap        = 0;
    ctx->near_near_drl_cap   = 0;
    ctx->tip_injection       = 0;
    svt_aom_set_wm_controls(ctx, 0, pcs->temporal_layer_index);
    svt_aom_set_cwp_controls(ctx, 0);
    set_bawp_controls(ctx, 0);
    svt_aom_set_mrls_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->mrls_level);
    svt_aom_set_intra_dip_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->dip_level);
    svt_aom_set_fsc_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->fsc_level);
    svt_aom_set_flex_mv_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->flex_mv_level);
    set_jmvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->jmvd_level);
    set_comp_mv_search_controls(ctx, pd_pass == PD_PASS_0 ? 0 : pcs->comp_mv_search_level);
    set_amvd_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->amvd_level);
#if EN_3X3_INJECTION
    ctx->unipred3x3_injection = 0;
    svt_aom_set_bipred3x3_controls(ctx, 0);
#endif
    set_inter_comp_controls(&ctx->inter_comp_ctrls, 0);
    svt_aom_set_dist_based_ref_pruning_controls(&ctx->ref_pruning_ctrls, 0);

    set_rdoq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->rdoq_level);
    set_tcq_controls(ctx, ctx->pd_pass == PD_PASS_0 ? 0 : pcs->tcq_level, pcs->scs->static_config.encoder_bit_depth);

    set_inter_intra_ctrls(ctx, 0);
    set_txs_controls(pcs, ctx, pd_pass == PD_PASS_0 ? 0 : pcs->txs_level);

    ctx->md_allow_intrabc = pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->av2_cm->features.allow_intrabc;
    ctx->md_palette_level = pd_pass == PD_PASS_0 ? 0 : pcs->ppcs->palette_level;

    md_me_refinement_controls(ctx, 0);
    svt_aom_md_pme_search_controls(ctx, 0);
    md_subpel_me_controls(ctx, 0);
    md_subpel_pme_controls(ctx, 0);

    uint8_t rate_est_level = pcs->rate_est_level;
    set_rate_est_ctrls(ctx, rate_est_level);

    ctx->approx_inter_rate = pcs->approx_inter_rate;
    ctx->shut_fast_rate    = false;

    uint8_t intra_level                = pd_pass == PD_PASS_0 ? MAX_INTRA_LEVEL - 1 : pcs->intra_level;
    uint8_t dist_based_ang_intra_level = pcs->dist_based_ang_intra_level;
    set_intra_ctrls(pcs, ctx, intra_level, dist_based_ang_intra_level);

    set_mds0_controls(ctx, pcs->mds0_level);
    ctx->tune_ssim_level = SSIM_LVL_0;
}

/*
* return by-pass encdec
*/
uint8_t svt_aom_get_bypass_encdec_default(EncMode enc_mode, uint8_t encoder_bit_depth) {
    uint8_t bypass_encdec = 1;
#if BYPASS_ENCDEC
    if (BYPASS_ENCDEC) {
        return bypass_encdec;
    }
#endif
    if (encoder_bit_depth == SVT_EIGHT_BIT) {
        // 8bit settings
        if (enc_mode <= ENC_M4) {
            bypass_encdec = 0;
        } else {
            bypass_encdec = 1;
        }
    } else {
        // 10bit settings
        if (enc_mode <= ENC_M7) {
            bypass_encdec = 0;
        } else {
            bypass_encdec = 1;
        }
    }
    return bypass_encdec;
}

uint8_t svt_aom_get_bypass_encdec_rtc(EncMode enc_mode, uint8_t encoder_bit_depth) {
    uint8_t bypass_encdec = 1;
#if BYPASS_ENCDEC
    if (BYPASS_ENCDEC) {
        return bypass_encdec;
    }
#endif
    if (encoder_bit_depth == SVT_EIGHT_BIT) {
        // 8bit settings
        if (enc_mode <= ENC_M2) {
            bypass_encdec = 0;
        } else {
            bypass_encdec = 1;
        }
    } else {
        // 10bit settings
        if (enc_mode <= ENC_M7) {
            bypass_encdec = 0;
        } else {
            bypass_encdec = 1;
        }
    }
    return bypass_encdec;
}

uint8_t svt_aom_get_bypass_encdec_allintra(EncMode enc_mode) {
    uint8_t bypass_encdec = 1;
#if BYPASS_ENCDEC
    if (BYPASS_ENCDEC) {
        return bypass_encdec;
    }
#endif
    if (enc_mode <= ENC_M3) {
        bypass_encdec = 0;
    } else {
        bypass_encdec = 1;
    }
    return bypass_encdec;
}

static void set_cdf_controls(PictureControlSet* pcs, uint8_t update_cdf_level) {
    CdfControls* ctrl = &pcs->cdf_ctrl;
    switch (update_cdf_level) {
    case 0:
        ctrl->update_se   = 0;
        ctrl->update_coef = 0;
        break;
    case 1:
        ctrl->update_se   = 1;
        ctrl->update_coef = 1;
        break;
    default:
        assert(0);
        break;
    }
    ctrl->enabled = ctrl->update_se | ctrl->update_coef;
}

/******************************************************
* Derive Mode Decision Config Settings for OQ
Input   : encoder mode and tune
Output  : EncDec Kernel signal(s)
******************************************************/
static SvtErrorType rtime_alloc_ec_ctx_array(PictureControlSet* pcs, uint16_t all_sb) {
    SVT_MALLOC_ARRAY(pcs->ec_ctx_array, all_sb);
    return SVT_ErrorNone;
}

uint8_t svt_aom_get_imp_msk_bld_level(EncMode enc_mode) {
    uint8_t imp_msk_bld_level;
    if (enc_mode <= ENC_M6) {
        imp_msk_bld_level = 1;
    } else {
        imp_msk_bld_level = 0;
    }
    return imp_msk_bld_level;
}

// CDEF on the blocks with skip_txfm = 1 (enable_cdef_on_skip_txfm); 0 never filters them, so the decoder skips CDEF
// on every 8x8 without coefficients
uint8_t svt_aom_get_cdef_on_skip_txfm_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution) {
    (void)enc_mode;
    uint8_t cdef_on_skip_txfm_level;
    if (fast_decode <= 1 || input_resolution <= INPUT_SIZE_360p_RANGE) {
        cdef_on_skip_txfm_level = 1;
    } else { // fast-decode 2
        cdef_on_skip_txfm_level = 0;
    }
    return cdef_on_skip_txfm_level;
}

// MV trajectory tracking in the MFMV projection (enable_mv_traj); 0 cuts the decoder's MFMV projection time
uint8_t svt_aom_get_mv_traj_level(EncMode enc_mode, uint8_t fast_decode, ResolutionRange input_resolution) {
    (void)enc_mode;
    uint8_t mv_traj_level;
    if (fast_decode <= 1 || input_resolution <= INPUT_SIZE_360p_RANGE) {
        mv_traj_level = 1;
    } else { // fast-decode 2
        mv_traj_level = 0;
    }
    return mv_traj_level;
}

uint8_t svt_aom_get_avg_cdf_level(EncMode enc_mode) {
    uint8_t avg_cdf_level;
    if (enc_mode <= ENC_M5) {
        avg_cdf_level = 1;
    } else {
        avg_cdf_level = 0;
    }
    return avg_cdf_level;
}

uint8_t svt_aom_get_refmvbank_level(EncMode enc_mode) {
    uint8_t refmvbank_level;
    if (enc_mode <= ENC_M5) {
        refmvbank_level = 1;
    } else {
        refmvbank_level = 0;
    }
    return refmvbank_level;
}

uint8_t svt_aom_get_update_cdf_level_default(EncMode enc_mode, ResolutionRange input_resolution, uint8_t sc_class1) {
    uint8_t update_cdf_level;
    if (sc_class1) {
        if (enc_mode <= ENC_M5) {
            update_cdf_level = 1;
        } else {
            update_cdf_level = 0;
        }
    } else {
        if (enc_mode <= ENC_M3) {
            update_cdf_level = 1;
        } else if (enc_mode <= ENC_M5) {
            if (input_resolution >= INPUT_SIZE_4K_RANGE) {
                update_cdf_level = 1;
            } else {
                update_cdf_level = 0;
            }
        } else {
            update_cdf_level = 0;
        }
    }
#if CDF_MD_EC_DBG
    update_cdf_level = 1;
#endif
    return update_cdf_level;
}

uint8_t svt_aom_get_update_cdf_level_rtc(EncMode enc_mode, SliceType is_islice, uint8_t is_base) {
    uint8_t update_cdf_level;
    if (enc_mode <= ENC_M0) {
        update_cdf_level = 1;
    } else if (enc_mode <= ENC_M3) {
        update_cdf_level = is_base ? 1 : 0;
    } else if (enc_mode <= ENC_M8) {
        update_cdf_level = is_islice ? 1 : 0;
    } else {
        update_cdf_level = 0;
    }
#if CDF_MD_EC_DBG
    update_cdf_level = 1;
#endif
    return update_cdf_level;
}

uint8_t svt_aom_get_update_cdf_level_allintra(EncMode enc_mode) {
    uint8_t update_cdf_level;
    if (enc_mode <= ENC_M3) {
        update_cdf_level = 1;
    } else {
        update_cdf_level = 0;
    }
#if CDF_MD_EC_DBG
    update_cdf_level = 1;
#endif
    return update_cdf_level;
}

uint8_t get_inter_compound_level(EncMode enc_mode, uint8_t sc_class1) {
    uint8_t comp_level;

    if (sc_class1) {
        if (enc_mode <= ENC_MRS) {
            comp_level = 1;
        } else if (enc_mode <= ENC_MR) {
            comp_level = 2;
        } else if (enc_mode <= ENC_M5) {
            comp_level = 3;
        } else {
            comp_level = 0;
        }
    } else {
        if (enc_mode <= ENC_MRS) {
            comp_level = 1;
        } else if (enc_mode <= ENC_MR) {
            comp_level = 2;
        } else if (enc_mode <= ENC_M2) {
            comp_level = 3;
        } else if (enc_mode <= ENC_M4) {
            comp_level = 4;
        } else {
            comp_level = 0;
        }
    }
    return comp_level;
}

// Sets the AV2 sequence bit for inter-intra, and the MD inter-intra controls through the SVT-AV1 sequence flag
uint8_t get_inter_compound_level_rtc(EncMode enc_mode) {
    uint8_t comp_level;

    if (enc_mode <= ENC_M2) {
        comp_level = 3;
    } else if (enc_mode <= ENC_M4) {
        comp_level = 4;
    } else {
        comp_level = 0;
    }

    return comp_level;
}

uint8_t svt_aom_get_inter_intra_level(EncMode enc_mode, uint8_t sc_class1, bool is_not_last_layer) {
    uint8_t ii_level = 0;
    if (sc_class1) {
        if (enc_mode <= ENC_MRVS) {
            ii_level = 1;
        } else if (enc_mode <= ENC_M1) {
            ii_level = 2;
        } else if (enc_mode <= ENC_M3) {
            ii_level = is_not_last_layer ? 2 : 3;
        } else {
            ii_level = 0;
        }
    } else {
        if (enc_mode <= ENC_MRS) {
            ii_level = 1;
        } else if (enc_mode <= ENC_M1) {
            ii_level = 2;
        } else {
            ii_level = 0;
        }
    }
    return ii_level;
}

static void mfmv_controls(PictureControlSet* pcs, uint8_t mfmv_level) {
    PictureParentControlSet* ppcs    = pcs->ppcs;
    const uint8_t            is_base = ppcs->temporal_layer_index == 0;
    double                   r0_th   = 0;
    AV2_COMMON*              cm      = ppcs->av2_cm;
    cm->features.allow_ref_frame_mvs = ppcs->scs->tpl ? 0 : 1;
    switch (mfmv_level) {
    case 0:
        cm->features.allow_ref_frame_mvs = 0;
        return;
    case 1:
        cm->features.allow_ref_frame_mvs = 1;
        return;
    case 2:
        r0_th = ppcs->scs->tpl ? 0.15 : 0;
        break;
    case 3:
        r0_th = ppcs->scs->tpl ? 0.13 : 0;
        break;
    case 4:
        r0_th = ppcs->scs->tpl ? 0.10 : 0;
        break;
    case 5:
        r0_th = ppcs->scs->tpl ? 0.07 : 0;
        break;
    case 6:
        r0_th = ppcs->scs->tpl ? 0.05 : 0;
        break;
    default:
        assert(0);
        break;
    }

    if (r0_th) {
        if (pcs->ppcs->r0_gen && is_base) {
            if (pcs->ppcs->r0 < r0_th) {
                cm->features.allow_ref_frame_mvs = 1;
            }
        }
        assert(pcs->slice_type != I_SLICE);
        // Maintain using mfmv if at least 1 of the closest refefrace frame(s) has mfmv enabled
        ReferenceObject* ref_obj_l0 = (ReferenceObject*)pcs->ref_pic_ptr_array[0]->object_ptr;
        if (ref_obj_l0->is_mfmv_used) {
            cm->features.allow_ref_frame_mvs = 1;
        }
        if (pcs->slice_type == B_SLICE && ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
            ReferenceObject* ref_obj_l1 = (ReferenceObject*)pcs->ref_pic_ptr_array[1]->object_ptr;
            if (ref_obj_l1->is_mfmv_used) {
                cm->features.allow_ref_frame_mvs = 1;
            }
        }
    }
}

// Warp usage of the nearest reference on the highest temporal layer
static uint16_t get_parent_warp_usage(const PictureControlSet* pcs) {
    const ReferenceObject* parent = pcs->ref_pic_ptr_array[0]->object_ptr;
    if (pcs->slice_type == B_SLICE && pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
        const ReferenceObject* ref1 = pcs->ref_pic_ptr_array[1]->object_ptr;
        if (ref1->tmp_layer_idx > parent->tmp_layer_idx) {
            parent = ref1;
        }
    }
    return parent->warp_usage;
}

void svt_aom_sig_deriv_mode_decision_config_default(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs               = pcs->ppcs;
    EncMode                  enc_mode           = pcs->enc_mode;
    const uint8_t            is_ref             = ppcs->is_ref;
    const uint8_t            is_base            = ppcs->temporal_layer_index == 0;
    const ResolutionRange    input_resolution   = ppcs->input_resolution;
    const uint8_t            is_islice          = pcs->slice_type == I_SLICE;
    const uint8_t            sc_class1          = ppcs->sc_class1;
    const uint8_t            fast_decode        = scs->static_config.fast_decode;
    const bool               transition_present = (ppcs->transition_present == 1);
    const bool               is_not_last_layer  = !ppcs->is_highest_layer;
    const int32_t            sq_qp              = scs->static_config.qp;
    AV2_COMMON*              av2_cm             = ppcs->av2_cm;

    //MFMV
    uint8_t mfmv_level = 0;
    if (is_islice || scs->mfmv_enabled == 0 || pcs->ppcs->frm_hdr.error_resilient_mode) {
        mfmv_level = 0;
    } else {
        if (fast_decode == 0 || input_resolution <= INPUT_SIZE_360p_RANGE) {
            if (enc_mode <= ENC_M2) {
                mfmv_level = 1;
            } else {
                mfmv_level = (input_resolution <= INPUT_SIZE_360p_RANGE) ? 1 : 4;
            }
        } else { // fast-decode 1 && fast-decode 2
            mfmv_level = 5;
        }
    }
    mfmv_controls(pcs, mfmv_level);

    uint8_t update_cdf_level = svt_aom_get_update_cdf_level_default(enc_mode, input_resolution, sc_class1);
    set_cdf_controls(pcs, update_cdf_level);

    pcs->pri_ref_search = enc_mode <= ENC_M3 ? 1 : 0;
    //if (pcs->cdf_ctrl.enabled) { xd->tile_ctx is wired to ec_ctx_array unconditionally
    const uint16_t picture_sb_w = ppcs->picture_sb_width;
    const uint16_t picture_sb_h = ppcs->picture_sb_height;
    const uint16_t all_sb       = picture_sb_w * picture_sb_h;
    rtime_alloc_ec_ctx_array(pcs, all_sb);
    //}

    FrameHeader* frm_hdr = &ppcs->frm_hdr;

    // Set Warped Motion level and enabled flag
    pcs->wm_level = 0;
    if (frm_hdr->frame_type == KEY_FRAME || frm_hdr->frame_type == INTRA_ONLY_FRAME || frm_hdr->error_resilient_mode ||
        pcs->ppcs->frame_resize_enabled ||
        (enc_mode >= ENC_M4 && ppcs->temporal_layer_index >= 3 && get_parent_warp_usage(pcs) < 60)) {
        pcs->wm_level = 0;
    } else {
        pcs->wm_level = svt_aom_get_wm_level_default(enc_mode,
                                                     is_base,
                                                     is_not_last_layer,
                                                     sc_class1,
                                                     sq_qp,
                                                     scs->static_config.encoder_bit_depth,
                                                     scs->seq_qp_mod);
    }
    pcs->cwp_level  = svt_aom_get_cwp_level_default(enc_mode, sc_class1);
    pcs->bawp_level = svt_aom_get_bawp_level_default(enc_mode, sc_class1);
    set_bawp_pic_controls(pcs, pcs->bawp_level);
    pcs->mrls_level           = svt_aom_get_mrls_level_default(enc_mode);
    pcs->intra_max_size_level = svt_aom_get_intra_max_size_level(enc_mode, scs);
    pcs->dip_level            = svt_aom_get_intra_dip_level_default(enc_mode);
    pcs->fsc_level            = svt_aom_get_fsc_level_default(enc_mode);
    // Set flexible MV resolution level
    pcs->flex_mv_level = frame_is_intra_only(av2_cm) ? 0
                                                     : svt_aom_get_flex_mv_level_default(enc_mode, input_resolution);
    pcs->jmvd_level    = svt_aom_get_jmvd_level_default(enc_mode, is_base, input_resolution);
    pcs->comp_mv_search_level = svt_aom_get_comp_mv_search_level_default(enc_mode);
    pcs->amvd_level           = svt_aom_get_amvd_level_default(enc_mode);

    av2_cm->fast_mv_search   = enc_mode >= ENC_MR && enc_mode <= ENC_M5 && !sc_class1;
    av2_cm->mv_search_method = av2_cm->fast_mv_search ? DIAMOND : NSTEP;
    if (MIN(av2_cm->width, av2_cm->height) >= 2160 && ppcs->temporal_layer_index + 1 < 3) {
        av2_cm->fast_mv_search = 0;
    }

    bool enable_wm = pcs->wm_level ? 1 : 0;
    if (av2_cm->seq_params.seq_frame_motion_modes_present_flag) {
        av2_cm->features.enabled_motion_modes = enable_wm
            ? av2_cm->seq_params.seq_enabled_motion_modes
            : (1 << SIMPLE_TRANSLATION) | (av2_cm->seq_params.seq_enabled_motion_modes & (1 << INTERINTRA));
    } else {
        av2_cm->features.enabled_motion_modes = av2_cm->seq_params.seq_enabled_motion_modes;
    }
    av2_cm->features.allow_warpmv_mode = enable_wm;

    if (enc_mode <= ENC_M9) {
        pcs->approx_inter_rate = 0;
    } else {
        pcs->approx_inter_rate = 1;
    }

    if (is_islice || transition_present) {
        pcs->skip_intra = 0;
    } else {
        if (enc_mode <= ENC_M5) {
            pcs->skip_intra = 0;
        } else {
            pcs->skip_intra = (is_ref || pcs->ref_intra_percentage > 50) ? 0 : 1;
        }
    }
    uint32_t intra_level                = 0;
    uint32_t dist_based_ang_intra_level = 0;

    svt_aom_get_intra_mode_levels_default(
        enc_mode, is_base, is_not_last_layer, sc_class1, &intra_level, &dist_based_ang_intra_level);

    pcs->intra_level                = intra_level;
    pcs->dist_based_ang_intra_level = dist_based_ang_intra_level;

    // Set the level for the txt search
    pcs->txt_level = 0;
    if (enc_mode <= ENC_MRS) {
        pcs->txt_level = 2;
    } else if (enc_mode <= ENC_MR) {
        pcs->txt_level = 3;
    } else if (enc_mode <= ENC_M2) {
        pcs->txt_level = 4;
    } else if (enc_mode <= ENC_M4) {
        pcs->txt_level = 5;
    } else {
        pcs->txt_level = 7;
    }

    pcs->inter_ist_level = svt_aom_get_inter_ist_level_default(enc_mode);

    pcs->cctx_level = svt_aom_get_cctx_level_default(enc_mode, is_base);

    // Set the level for the txt shortcut feature
    // Any tx_shortcut_level having the chroma detector off in REF frames should be reserved for M13+
    pcs->tx_shortcut_level = 0;

    if (enc_mode <= ENC_M4) {
        pcs->tx_shortcut_level = 0;
    } else if (enc_mode <= ENC_M9) {
        pcs->tx_shortcut_level = is_base ? 0 : 1;
    } else if (enc_mode <= ENC_M10) {
        pcs->tx_shortcut_level = is_base ? 1 : 2;
    } else {
        pcs->tx_shortcut_level = is_islice ? 1 : 3;
    }

    // Set RDOQ level
    pcs->rdoq_level = 1;

    // Set TCQ level
    if (enc_mode <= ENC_MRVS) {
        pcs->tcq_level = 1;
    } else if (enc_mode <= ENC_M3) {
        pcs->tcq_level = is_base ? 1 : 2;
    } else {
        pcs->tcq_level = 2;
    }

    pcs->rate_est_level = 1;

    // Set the level the interpolation search
    if (enc_mode <= ENC_MRVS) {
        pcs->interpolation_search_level = 2;
    } else {
        pcs->interpolation_search_level = 4;
    }

    pcs->ppcs->av2_cm->features.interp_filter = SWITCHABLE;

    // Set the level for cfl
    pcs->cfl_level = svt_aom_get_cfl_level_default(enc_mode);

    pcs->mhccp_level = svt_aom_get_mhccp_level_default(enc_mode);

#if EN_3X3_INJECTION
    // Set the level for unipred3x3 injection
    if (enc_mode <= ENC_MRVS) {
        pcs->unipred3x3_injection = 1;
    } else {
        pcs->unipred3x3_injection = 0;
    }

    // Set the level for bipred3x3 injection
    if (enc_mode <= ENC_MRVS) {
        pcs->bipred3x3_injection = 1;
    } else {
        pcs->bipred3x3_injection = 0;
    }
#endif

    // Set the level for inter-inter compound
    pcs->inter_compound_mode = get_inter_compound_level(enc_mode, sc_class1);

    // Set the level for the distance-based red pruning
    if (pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 2) {
        if (sc_class1) {
            if (enc_mode <= ENC_MRVS) {
                pcs->dist_based_ref_pruning = 0;
            } else if (enc_mode <= ENC_MR) {
                pcs->dist_based_ref_pruning = is_not_last_layer ? 0 : 3;
            } else if (enc_mode <= ENC_M0) {
                pcs->dist_based_ref_pruning = is_not_last_layer ? 0 : 5;
            } else if (enc_mode <= ENC_M1) {
                pcs->dist_based_ref_pruning = is_not_last_layer ? 4 : 5;
            } else if (enc_mode <= ENC_M5) {
                pcs->dist_based_ref_pruning = is_base ? 4 : 5;
            } else {
                pcs->dist_based_ref_pruning = 5;
            }
        } else {
            if (enc_mode <= ENC_MRVS) {
                pcs->dist_based_ref_pruning = 0;
            } else if (enc_mode <= ENC_MR) {
                pcs->dist_based_ref_pruning = is_base ? 2 : 3;
            } else if (enc_mode <= ENC_M5) {
                pcs->dist_based_ref_pruning = is_base ? 4 : 5;
            } else {
                pcs->dist_based_ref_pruning = 5;
            }
        }
    } else {
        pcs->dist_based_ref_pruning = 0;
    }

    // Set the level for inter-intra level
    if (!is_islice) {
        pcs->inter_intra_level = svt_aom_get_inter_intra_level(enc_mode, sc_class1, is_not_last_layer);
    } else {
        pcs->inter_intra_level = 0;
    }

    pcs->txs_level = svt_aom_get_txs_level_default(enc_mode,
                                                   is_base,
                                                   is_not_last_layer,
                                                   sq_qp,
                                                   frm_hdr->quantization_params.base_q_idx,
                                                   scs->static_config.encoder_bit_depth,
                                                   scs->seq_qp_mod,
                                                   sc_class1);

    // Set tx_mode for the frame header
    frm_hdr->tx_mode                    = pcs->txs_level ? TX_MODE_SELECT : TX_MODE_LARGEST;
    pcs->ppcs->av2_cm->features.tx_mode = frm_hdr->tx_mode;
    // Set the level for nic
    pcs->nic_level = svt_aom_get_nic_level_default(enc_mode, is_base);

    // Set the level for MD ME refinement
    if (enc_mode <= ENC_M0) {
        pcs->md_me_refinement_level = 1;
    } else {
        pcs->md_me_refinement_level = 3;
    }
    // Set the level for PME search
    if (enc_mode <= ENC_M0) {
        pcs->md_pme_level = 1;
    } else if (enc_mode <= ENC_M1) {
        pcs->md_pme_level = 2;
    } else if (enc_mode <= ENC_M6) {
        pcs->md_pme_level = 3;
    } else if (enc_mode <= ENC_M10) {
        pcs->md_pme_level = 4;
    } else {
        pcs->md_pme_level = 0;
    }
    // Set the level for mds0
    pcs->mds0_level = 0;
    if (enc_mode <= ENC_M1) {
        pcs->mds0_level = 0;
    } else if (enc_mode <= ENC_M3 || (enc_mode <= ENC_M5 && sc_class1)) {
        pcs->mds0_level = is_base ? 0 : 2;
    } else if (enc_mode <= ENC_M6) {
        pcs->mds0_level = is_base ? 1 : 2;
    } else if (enc_mode <= ENC_M10) {
        pcs->mds0_level = is_islice ? 1 : 2;
    } else {
        pcs->mds0_level = 2;
    }
    /*
    Bypassing EncDec
    */
    // This signal can only be modified per picture right now, not per SB.  Per SB requires
    // neighbour array updates at EncDec for all SBs, that are currently skipped if EncDec is bypassed.
    if (!ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        pcs->pic_bypass_encdec = svt_aom_get_bypass_encdec_default(enc_mode, scs->static_config.encoder_bit_depth);
    } else {
        pcs->pic_bypass_encdec = 0;
    }

    if (transition_present) {
        pcs->pic_depth_removal_level = 0;
    } else {
        // Set depth_removal_level_controls
        if (sc_class1) {
            if (enc_mode <= ENC_M7) {
                pcs->pic_depth_removal_level = 0;
            } else if (enc_mode <= ENC_M9) {
                pcs->pic_depth_removal_level = is_base ? 0 : 6;
            } else {
                pcs->pic_depth_removal_level = is_base ? 5 : 14;
            }
        } else {
            if (enc_mode <= ENC_M3) {
                pcs->pic_depth_removal_level = 0;
            } else if (enc_mode <= ENC_M5) {
                if (input_resolution <= INPUT_SIZE_360p_RANGE) {
                    if (pcs->coeff_lvl == HIGH_LVL) {
                        pcs->pic_depth_removal_level = 2;
                    } else {
                        pcs->pic_depth_removal_level = is_base ? 2 : 6;
                    }
                } else {
                    pcs->pic_depth_removal_level = 8;
                }
            } else if (enc_mode <= ENC_M6) {
                if (input_resolution <= INPUT_SIZE_360p_RANGE) {
                    if (pcs->coeff_lvl == HIGH_LVL) {
                        pcs->pic_depth_removal_level = is_base ? 2 : 7;
                    } else {
                        pcs->pic_depth_removal_level = is_base ? 2 : 6;
                    }
                } else {
                    pcs->pic_depth_removal_level = is_not_last_layer ? 11 : 15;
                }
            } else if (enc_mode <= ENC_M8) {
                if (input_resolution <= INPUT_SIZE_360p_RANGE) {
                    if (pcs->coeff_lvl == VLOW_LVL || pcs->coeff_lvl == LOW_LVL) {
                        pcs->pic_depth_removal_level = 5;
                    } else if (pcs->coeff_lvl == HIGH_LVL) {
                        pcs->pic_depth_removal_level = is_base ? 5 : 6;
                    } else {
                        pcs->pic_depth_removal_level = 5;
                    }
                } else if (input_resolution <= INPUT_SIZE_480p_RANGE) {
                    if (pcs->coeff_lvl == VLOW_LVL || pcs->coeff_lvl == LOW_LVL) {
                        pcs->pic_depth_removal_level = 6;
                    } else if (pcs->coeff_lvl == HIGH_LVL) {
                        pcs->pic_depth_removal_level = is_base ? 6 : 7;
                    } else {
                        pcs->pic_depth_removal_level = 6;
                    }
                } else {
                    if (pcs->coeff_lvl == VLOW_LVL || pcs->coeff_lvl == LOW_LVL) {
                        pcs->pic_depth_removal_level = is_base ? 6 : 8;
                    } else if (pcs->coeff_lvl == HIGH_LVL) {
                        pcs->pic_depth_removal_level = is_base ? 6 : 11;
                    } else {
                        pcs->pic_depth_removal_level = is_base ? 6 : 9;
                    }
                }
            } else {
                if (input_resolution <= INPUT_SIZE_360p_RANGE) {
                    pcs->pic_depth_removal_level = 7;
                } else if (input_resolution <= INPUT_SIZE_480p_RANGE) {
                    pcs->pic_depth_removal_level = is_base ? 9 : 11;
                } else {
                    pcs->pic_depth_removal_level = is_base ? 9 : 14;
                }
            }
        }
    }

    uint8_t dlf_level = 0;
    if (pcs->scs->static_config.enable_dlf_flag) {
        EncMode dlf_enc_mode = enc_mode;

        if (pcs->scs->static_config.enable_dlf_flag == 2) {
            // trade off more accurate deblocking for longer encode time
            // use dlf_mode as if were being set for 3 presets lower
            dlf_enc_mode = AOMMAX(ENC_MR, enc_mode - 3);
        }

        dlf_level = get_dlf_level_default(pcs, dlf_enc_mode, is_not_last_layer, (pcs->temporal_layer_index == 0));
    }
    svt_aom_set_dlf_controls(pcs->ppcs, dlf_level);
}

void svt_aom_sig_deriv_mode_decision_config_rtc(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs               = pcs->ppcs;
    EncMode                  enc_mode           = pcs->enc_mode;
    const uint8_t            is_ref             = ppcs->is_ref;
    const uint8_t            is_base            = ppcs->temporal_layer_index == 0;
    const ResolutionRange    input_resolution   = ppcs->input_resolution;
    const uint8_t            is_islice          = pcs->slice_type == I_SLICE;
    const uint8_t            fast_decode        = scs->static_config.fast_decode;
    const bool               transition_present = (ppcs->transition_present == 1);
    const bool               is_not_last_layer  = !ppcs->is_highest_layer;
    const bool               flat_rtc           = scs->use_flat_ipp;

    //MFMV
    uint8_t mfmv_level = 0;
    if (is_islice || scs->mfmv_enabled == 0 || pcs->ppcs->frm_hdr.error_resilient_mode) {
        mfmv_level = 0;
    } else {
        if (fast_decode == 0 || input_resolution <= INPUT_SIZE_360p_RANGE) {
            if (enc_mode <= ENC_M4) {
                mfmv_level = 1;
            } else {
                mfmv_level = 4;
            }
        } else {
            mfmv_level = 4;
        }
    }
    mfmv_controls(pcs, mfmv_level);

    uint8_t update_cdf_level = svt_aom_get_update_cdf_level_rtc(enc_mode, is_islice, is_base);
    set_cdf_controls(pcs, update_cdf_level);

    pcs->pri_ref_search = 0;
    //if (pcs->cdf_ctrl.enabled) { xd->tile_ctx is wired to ec_ctx_array unconditionally
    const uint16_t picture_sb_w = ppcs->picture_sb_width;
    const uint16_t picture_sb_h = ppcs->picture_sb_height;
    const uint16_t all_sb       = picture_sb_w * picture_sb_h;
    rtime_alloc_ec_ctx_array(pcs, all_sb);
    //}

    FrameHeader* frm_hdr = &ppcs->frm_hdr;
    // Set Warped Motion level and enabled flag
    pcs->wm_level = 0;

    pcs->cwp_level  = svt_aom_get_cwp_level_rtc(enc_mode);
    pcs->bawp_level = svt_aom_get_bawp_level_rtc(enc_mode);
    set_bawp_pic_controls(pcs, pcs->bawp_level);
    pcs->mrls_level           = svt_aom_get_mrls_level_rtc(enc_mode);
    pcs->intra_max_size_level = svt_aom_get_intra_max_size_level(enc_mode, scs);
    pcs->dip_level            = svt_aom_get_intra_dip_level_rtc(enc_mode);
    pcs->fsc_level            = svt_aom_get_fsc_level_rtc(enc_mode);
    // Set flexible MV resolution level
    pcs->flex_mv_level        = frame_is_intra_only(ppcs->av2_cm) ? 0 : svt_aom_get_flex_mv_level_rtc(enc_mode);
    pcs->jmvd_level           = svt_aom_get_jmvd_level_rtc(enc_mode);
    pcs->comp_mv_search_level = svt_aom_get_comp_mv_search_level_rtc(enc_mode);
    pcs->amvd_level           = svt_aom_get_amvd_level_rtc(enc_mode);

    if (enc_mode <= ENC_M8) {
        pcs->approx_inter_rate = 0;
    } else if ((!flat_rtc && enc_mode <= ENC_M11) || (flat_rtc && enc_mode <= ENC_M10)) {
        pcs->approx_inter_rate = 1;
    } else {
        pcs->approx_inter_rate = 2;
    }

    if (is_islice || transition_present) {
        pcs->skip_intra = 0;
    } else {
        if ((!flat_rtc && enc_mode <= ENC_M11) || (flat_rtc && enc_mode <= ENC_M10)) {
            pcs->skip_intra = 0;
        } else {
            pcs->skip_intra = (is_ref || pcs->ref_intra_percentage > 50) ? 0 : 1;
        }
    }
#if ALWAYS_USE_INTRA
    pcs->skip_intra = 0;
#endif
    uint32_t intra_level                = 0;
    uint32_t dist_based_ang_intra_level = 0;

    svt_aom_get_intra_mode_levels_rtc(is_islice, transition_present, &intra_level, &dist_based_ang_intra_level);

    pcs->intra_level                = intra_level;
    pcs->dist_based_ang_intra_level = dist_based_ang_intra_level;

    // Set the level for the txt search
    if (enc_mode <= ENC_M0) {
        pcs->txt_level = 1;
    } else {
        pcs->txt_level = 5;
    }

    pcs->cctx_level = svt_aom_get_cctx_level_rtc(enc_mode);

    // Set the level for the txt shortcut feature
    // Any tx_shortcut_level having the chroma detector off in REF frames should be reserved for M13+
    pcs->tx_shortcut_level = 0;
    if (flat_rtc) {
        if (enc_mode <= ENC_M7) {
            pcs->tx_shortcut_level = 0;
        } else if (enc_mode <= ENC_M11) {
            pcs->tx_shortcut_level = is_islice ? 0 : 3;
        } else {
            pcs->tx_shortcut_level = 3;
        }
    } else {
        if (enc_mode <= ENC_M7) {
            pcs->tx_shortcut_level = 0;
        } else if (enc_mode <= ENC_M9) {
            pcs->tx_shortcut_level = is_islice ? 0 : 3;
        } else {
            pcs->tx_shortcut_level = 3;
        }
    }

    // Set RDOQ level
    if ((!flat_rtc && enc_mode <= ENC_M8) || (flat_rtc && enc_mode <= ENC_M9)) {
        pcs->rdoq_level = 1;
    } else {
        pcs->rdoq_level = is_islice ? 1 : 0;
    }

    // Set TCQ level
    if (enc_mode <= ENC_M0) {
        pcs->tcq_level = 1;
    } else {
        pcs->tcq_level = 2;
    }

    pcs->rate_est_level = 1;

    // Set the level the interpolation search
    if (enc_mode <= ENC_MRVS) {
        pcs->interpolation_search_level = 2;
    } else {
        pcs->interpolation_search_level = 4;
    }

    pcs->ppcs->av2_cm->features.interp_filter = SWITCHABLE;

    // Set the level for cfl
    pcs->cfl_level = svt_aom_get_cfl_level_default(enc_mode);

    pcs->mhccp_level = svt_aom_get_mhccp_level_default(enc_mode);

#if EN_3X3_INJECTION
    // Set the level for unipred3x3 injection
    if (enc_mode <= ENC_MRVS) {
        pcs->unipred3x3_injection = 1;
    } else {
        pcs->unipred3x3_injection = 0;
    }

    // Set the level for bipred3x3 injection

    if (enc_mode <= ENC_M0) {
        pcs->bipred3x3_injection = 1;
    } else if (enc_mode <= ENC_M1) {
        pcs->bipred3x3_injection = 2;
    } else {
        pcs->bipred3x3_injection = 0;
    }
#endif

    // Set the level for inter-inter compound
    pcs->inter_compound_mode = get_inter_compound_level_rtc(enc_mode);

    // Set the level for the distance-based red pruning
    if (pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 2) {
        pcs->dist_based_ref_pruning = 5;
    } else {
        pcs->dist_based_ref_pruning = 0;
    }

    // Inter-intra is off in RTC
    pcs->inter_intra_level = 0;

    pcs->txs_level = svt_aom_get_txs_level_rtc(enc_mode);

    // Set tx_mode for the frame header
    frm_hdr->tx_mode                    = pcs->txs_level ? TX_MODE_SELECT : TX_MODE_LARGEST;
    pcs->ppcs->av2_cm->features.tx_mode = frm_hdr->tx_mode;
    // Set the level for nic
    pcs->nic_level = svt_aom_get_nic_level_rtc(enc_mode, scs->use_flat_ipp);

    // Set the level for MD ME refinement
    if (enc_mode <= ENC_M1) {
        pcs->md_me_refinement_level = 1;
    } else if (enc_mode <= ENC_M2) {
        pcs->md_me_refinement_level = 2;
    } else {
        pcs->md_me_refinement_level = 3;
    }
    // Set the level for PME search
    if (enc_mode <= ENC_MR) {
        pcs->md_pme_level = 1;
    } else if (enc_mode <= ENC_M0) {
        pcs->md_pme_level = 2;
    } else if (enc_mode <= ENC_M5) {
        pcs->md_pme_level = 3;
    } else if (enc_mode <= ENC_M8) {
        pcs->md_pme_level = 4;
    } else {
        pcs->md_pme_level = 0;
    }
    // Set the level for mds0
    pcs->mds0_level = 0;
    if (enc_mode <= ENC_M2) {
        pcs->mds0_level = 0;
    } else if (enc_mode <= ENC_M5) {
        pcs->mds0_level = is_base ? 0 : 1;
    } else if (enc_mode <= ENC_M10) {
        pcs->mds0_level = is_islice ? 0 : 2;
    } else {
        pcs->mds0_level = 2;
    }
    /*
    Bypassing EncDec
    */
    // This signal can only be modified per picture right now, not per SB.  Per SB requires
    // neighbour array updates at EncDec for all SBs, that are currently skipped if EncDec is bypassed.
    if (!ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        pcs->pic_bypass_encdec = svt_aom_get_bypass_encdec_rtc(enc_mode, scs->static_config.encoder_bit_depth);
    } else {
        pcs->pic_bypass_encdec = 0;
    }

    if (transition_present) {
        pcs->pic_depth_removal_level = 0;
    } else {
        // Set depth_removal_level_controls
        if ((!flat_rtc && enc_mode <= ENC_M8) || (flat_rtc && enc_mode <= ENC_M9)) {
            pcs->pic_depth_removal_level = 0;
        } else {
            pcs->pic_depth_removal_level = 5;
        }
    }

    uint8_t dlf_level = 0;
    if (pcs->scs->static_config.enable_dlf_flag) {
        EncMode dlf_enc_mode = enc_mode;

        if (pcs->scs->static_config.enable_dlf_flag == 2) {
            // trade off more accurate deblocking for longer encode time
            // use dlf_mode as if were being set for 3 presets lower
            dlf_enc_mode = AOMMAX(ENC_MR, enc_mode - 3);
        }

        // legacy levels: any non-zero = full search
        dlf_level = get_dlf_level_rtc(pcs, dlf_enc_mode, is_not_last_layer, (pcs->temporal_layer_index == 0)) ? 1 : 0;
    }
    svt_aom_set_dlf_controls(pcs->ppcs, dlf_level);
}

void svt_aom_sig_deriv_mode_decision_config_allintra(SequenceControlSet* scs, PictureControlSet* pcs) {
    PictureParentControlSet* ppcs             = pcs->ppcs;
    EncMode                  enc_mode         = pcs->enc_mode;
    const ResolutionRange    input_resolution = ppcs->input_resolution;
    const uint8_t            fast_decode      = scs->static_config.fast_decode;
    FrameHeader*             frm_hdr          = &ppcs->frm_hdr;
    const int32_t            sq_qp            = scs->static_config.qp;

    //MFMV
    mfmv_controls(pcs, 0);

    uint8_t update_cdf_level = svt_aom_get_update_cdf_level_allintra(enc_mode);
    set_cdf_controls(pcs, update_cdf_level);

    pcs->pri_ref_search = 0;
    //if (pcs->cdf_ctrl.enabled) { xd->tile_ctx is wired to ec_ctx_array unconditionally
    const uint16_t picture_sb_w = ppcs->picture_sb_width;
    const uint16_t picture_sb_h = ppcs->picture_sb_height;
    const uint16_t all_sb       = picture_sb_w * picture_sb_h;
    rtime_alloc_ec_ctx_array(pcs, all_sb);
    //}

    pcs->wm_level = 0;

    pcs->cwp_level  = svt_aom_get_cwp_level_allintra(enc_mode);
    pcs->bawp_level = svt_aom_get_bawp_level_allintra(enc_mode);
    set_bawp_pic_controls(pcs, pcs->bawp_level);
    pcs->mrls_level           = svt_aom_get_mrls_level_allintra(enc_mode);
    pcs->intra_max_size_level = svt_aom_get_intra_max_size_level(enc_mode, scs);
    pcs->dip_level            = svt_aom_get_intra_dip_level_allintra(enc_mode);
    pcs->fsc_level            = svt_aom_get_fsc_level_allintra(enc_mode);
    pcs->flex_mv_level        = svt_aom_get_flex_mv_level_allintra(enc_mode);
    pcs->jmvd_level           = svt_aom_get_jmvd_level_allintra(enc_mode);
    pcs->comp_mv_search_level = svt_aom_get_comp_mv_search_level_allintra(enc_mode);
    pcs->amvd_level           = svt_aom_get_amvd_level_allintra(enc_mode);

    pcs->approx_inter_rate = 0;

    pcs->skip_intra = 0;

    // Set the intra level
    uint32_t intra_level                = 0;
    uint32_t dist_based_ang_intra_level = 0;

    svt_aom_get_intra_mode_levels_allintra(&intra_level, &dist_based_ang_intra_level);

    pcs->intra_level                = intra_level;
    pcs->dist_based_ang_intra_level = dist_based_ang_intra_level;

    // Set the level for the txt search
    if (enc_mode <= ENC_M0) {
        pcs->txt_level = 1;
    } else {
        pcs->txt_level = 5;
    }

    pcs->cctx_level = svt_aom_get_cctx_level_allintra(enc_mode);

    // Set the level for the txt shortcut feature
    pcs->tx_shortcut_level = 0;

    // Set RDOQ level
    if (enc_mode <= ENC_M7) {
        pcs->rdoq_level = 1;
    } else if (pcs->coeff_lvl == HIGH_LVL) {
        pcs->rdoq_level = 0;
    } else {
        pcs->rdoq_level = 1;
    }

    // Set TCQ level (off at presets 8 and 9, where the sequence header signals no TCQ: see
    // av2_fill_sequence_header_defaults())
    if (enc_mode <= ENC_M0) {
        pcs->tcq_level = 1;
    } else if (enc_mode <= ENC_M7) {
        pcs->tcq_level = 2;
    } else {
        pcs->tcq_level = 0;
    }

    // Set the rate estimation level
    if (enc_mode <= ENC_M6) {
        pcs->rate_est_level = 1;
    } else if (enc_mode <= ENC_M8) {
        pcs->rate_est_level = 4;
    } else {
        pcs->rate_est_level = 0;
    }

    // Set the interpolation search level.
    // This could be avoided for all-intra coding, but only after ensuring
    // it is not used during MD, to avoid checking an uninitialized variable.
    pcs->interpolation_search_level = 0;

    // Set the level for cfl
    pcs->cfl_level = svt_aom_get_cfl_level_default(enc_mode);

    pcs->mhccp_level = svt_aom_get_mhccp_level_default(enc_mode);

#if EN_3X3_INJECTION
    // Set the level for unipred3x3 injection
    pcs->unipred3x3_injection = 0;

    // Set the level for bipred3x3 injection
    pcs->bipred3x3_injection = 0;
#endif

    // Set the level for inter-inter compound
    pcs->inter_compound_mode = 0;

    // Set the level for the distance-based red pruning
    pcs->dist_based_ref_pruning = 0;

    //set the txs level
    pcs->txs_level = svt_aom_get_txs_level_allintra(
        enc_mode, sq_qp, scs->static_config.encoder_bit_depth, scs->seq_qp_mod);

    // Set tx_mode for the frame header
    frm_hdr->tx_mode                    = pcs->txs_level ? TX_MODE_SELECT : TX_MODE_LARGEST;
    pcs->ppcs->av2_cm->features.tx_mode = frm_hdr->tx_mode;

    // Set the level for nic
    pcs->nic_level = svt_aom_get_nic_level_allintra(enc_mode);

    // Set the level for MD ME refinement
    pcs->md_me_refinement_level = 0;

    // Set the level for PME search
    pcs->md_pme_level = 0;

    // Set the level for mds0
    pcs->mds0_level = 0;
    /*
    Bypassing EncDec
    */
    // This signal can only be modified per picture right now, not per SB.  Per SB requires
    // neighbour array updates at EncDec for all SBs, that are currently skipped if EncDec is bypassed.
    if (!ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        pcs->pic_bypass_encdec = svt_aom_get_bypass_encdec_allintra(enc_mode);
    } else {
        pcs->pic_bypass_encdec = 0;
    }

    pcs->pic_depth_removal_level = 0;

    // Set the dlf level
    uint8_t dlf_level = 0;
    if (pcs->scs->static_config.enable_dlf_flag) {
        EncMode dlf_enc_mode = enc_mode;

        if (pcs->scs->static_config.enable_dlf_flag == 2) {
            // trade off more accurate deblocking for longer encode time
            // use dlf_mode as if were being set for 3 presets lower
            dlf_enc_mode = AOMMAX(ENC_MR, enc_mode - 3);
        }
        // legacy levels: any non-zero = full search
        dlf_level = get_dlf_level_allintra(dlf_enc_mode, fast_decode, input_resolution) ? 1 : 0;
    }
    svt_aom_set_dlf_controls(pcs->ppcs, dlf_level);
}

/****************************************************
* svt_aom_set_mfmv_config: enable/disable mfmv based on the enc_mode, input_res and pred_structure at sequence level
****************************************************/
void svt_aom_set_mfmv_config(SequenceControlSet* scs, int8_t enc_mode) {
    if (scs->static_config.enable_mfmv == DEFAULT) {
        const bool rtc_tune = scs->static_config.rtc;
        if (rtc_tune) {
            scs->mfmv_enabled = 0;
        } else {
            if (enc_mode <= ENC_M10) {
                scs->mfmv_enabled = 1;
            } else {
                scs->mfmv_enabled = 0;
            }
        }
    } else {
        scs->mfmv_enabled = scs->static_config.enable_mfmv;
    }
}
