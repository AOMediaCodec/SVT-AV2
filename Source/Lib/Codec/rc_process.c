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
#include <stdlib.h>
#include <string.h>

#include "definitions.h"
#include "enc_handle.h"
#include "rc_process.h"
#include "sequence_control_set.h"
#include "pcs.h"
#include "utility.h"

#include "rc_results.h"
#include "rc_tasks.h"

#include "svt_log.h"
#include "rd_cost.h"
#include "pass2_strategy.h"
#include "segmentation.h"

#include "pd_results.h"
#include "src_ops_process.h"
#include "enc_mode_config.h"

// Specifies the weights of the ref frame in calculating qindex of non base layer frames
const int svt_av2_non_base_qindex_weight_ref[SVT_MAX_TEMPORAL_LAYERS] = {100, 100, 100, 100, 100, 100};
// Specifies the weights of the worst quality in calculating qindex of non base layer frames
const int svt_av2_non_base_qindex_weight_wq[SVT_MAX_TEMPORAL_LAYERS] = {100, 100, 300, 100, 100, 100};

const double svt_av2_tpl_hl_islice_div_factor[SVT_MAX_TEMPORAL_LAYERS]     = {1, 2, 2, 1, 1, 0.7};
const double svt_av2_tpl_hl_base_frame_div_factor[SVT_MAX_TEMPORAL_LAYERS] = {1, 3, 3, 2, 1, 1};

const double svt_av2_r0_weight[3]                = {0.75 /* I_SLICE */, 0.9 /* BASE */, 1 /* NON-BASE */};
const double svt_av2_qp_scale_compress_weight[4] = {1, 1.125, 1.25, 1.375};

int svt_aom_frame_is_kf_gf_arf(PictureParentControlSet* ppcs) {
    return SV1_frame_is_intra_only(ppcs) || ppcs->update_type == SVT_AV2_ARF_UPDATE ||
        ppcs->update_type == SVT_AV2_GF_UPDATE;
}

static ReferenceObject* get_ref_obj(PictureControlSet* pcs, int ref) {
    return pcs->ref_pic_ptr_array[ref]->object_ptr;
}

// intra_perc will be set to the % of intra area in two nearest ref frames
static void get_ref_intra_percentage(PictureControlSet* pcs, uint8_t* intra_perc) {
    assert(intra_perc != NULL);
    if (pcs->slice_type == I_SLICE) {
        *intra_perc = 100;
        return;
    }

    uint8_t          iperc      = 0;
    uint8_t          ref_cnt    = 0;
    ReferenceObject* ref_obj_l0 = get_ref_obj(pcs, 0);
    if (ref_obj_l0->slice_type != I_SLICE) {
        iperc = ref_obj_l0->intra_coded_area;
        ref_cnt++;
    }
    if (pcs->slice_type == B_SLICE && pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
        ReferenceObject* ref_obj_l1 = get_ref_obj(pcs, 1);
        if (ref_obj_l1->slice_type != I_SLICE) {
            iperc += ref_obj_l1->intra_coded_area;
            ref_cnt++;
        }
    }

    if (ref_cnt) {
        *intra_perc = iperc / ref_cnt;
    } else {
        *intra_perc = 0;
    }
}

// far_usage will be set to the mean share (per mille) of the area that the references coded with a far reference. The
// pictures of the first mini-GOP after a key frame are not used: their references are all close to each other.
static void get_ref_far_usage(PictureControlSet* pcs, uint16_t* far_usage) {
    uint32_t sum = 0;
    uint32_t cnt = 0;
    if (pcs->slice_type != I_SLICE) {
        const uint64_t first = pcs->ppcs->last_idr_picture + ((uint64_t)1 << pcs->ppcs->hierarchical_levels);
        for (int ref = 0; ref < pcs->ppcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
            const ReferenceObject* ref_obj = get_ref_obj(pcs, ref);
            if (ref_obj->slice_type != I_SLICE && ref_obj->far_usage != (uint16_t)~0 && ref_obj->ref_poc > first) {
                sum += ref_obj->far_usage;
                cnt++;
            }
        }
    }
    *far_usage = cnt ? (uint16_t)(sum / cnt) : 0;
}

// skip_area will be set to the % of skipped area in two nearest ref frames
static void get_ref_skip_percentage(PictureControlSet* pcs, uint8_t* skip_area) {
    assert(skip_area != NULL);
    if (pcs->slice_type == I_SLICE) {
        *skip_area = 0;
        return;
    }

    uint8_t skip_perc = 0;

    ReferenceObject* ref_obj_l0 = get_ref_obj(pcs, 0);
    skip_perc += (ref_obj_l0->slice_type == I_SLICE) ? 0 : ref_obj_l0->skip_coded_area;
    if (pcs->slice_type == B_SLICE && pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
        ReferenceObject* ref_obj_l1 = get_ref_obj(pcs, 1);
        skip_perc += (ref_obj_l1->slice_type == I_SLICE) ? 0 : ref_obj_l1->skip_coded_area;

        // if have two frames, divide the skip_perc by 2 to get the avg skip area
        skip_perc >>= 1;
    }
    *skip_area = skip_perc;
}

// hp_area will be set to the % of hp area in two nearest ref frames
static void get_ref_hp_percentage(PictureControlSet* pcs, int16_t* hp_area) {
    assert(hp_area != NULL);
    if (pcs->slice_type == I_SLICE) {
        *hp_area = -1;
        return;
    }

    ReferenceObject* ref_obj_l0 = get_ref_obj(pcs, 0);
    int8_t           hp_perc_l0 = ref_obj_l0->slice_type == I_SLICE ? -1 : ref_obj_l0->hp_coded_area;

    int8_t hp_perc_l1 = -1;
    if (pcs->slice_type == B_SLICE && pcs->ppcs->av2_cm->ref_frames_info.num_total_refs > 1) {
        ReferenceObject* ref_obj_l1 = get_ref_obj(pcs, 1);
        hp_perc_l1                  = ref_obj_l1->slice_type == I_SLICE ? -1 : ref_obj_l1->hp_coded_area;
    }
    if (hp_perc_l0 == -1 && hp_perc_l1 == -1) {
        *hp_area = -1;
    } else if (hp_perc_l1 == -1) {
        *hp_area = hp_perc_l0;
    } else if (hp_perc_l0 == -1) {
        *hp_area = hp_perc_l1;
    } else {
        *hp_area = (hp_perc_l0 + hp_perc_l1) >> 1;
    }
}

static void free_private_data_list(SvtBufferHeaderType* p) {
    SvtPrivDataNode* p_node = (SvtPrivDataNode*)p->p_app_private;
    while (p_node) {
        if (p_node->node_type != PRIVATE_DATA && p_node->node_type != ROI_MAP_EVENT) {
            SVT_FREE(p_node->data);
        }
        SvtPrivDataNode* p_tmp = p_node;
        p_node                 = p_node->next;
        SVT_FREE(p_tmp);
    }
    p->p_app_private = NULL;
}

typedef struct RateControlContext {
    Fifo* rate_control_input_tasks_fifo_ptr;
    Fifo* rate_control_output_results_fifo_ptr;
} RateControlContext;

static void rate_control_context_dctor(Ptr p) {
    ThreadContext*      thread_ctx = (ThreadContext*)p;
    RateControlContext* obj        = (RateControlContext*)thread_ctx->priv;
    SVT_FREE_ARRAY(obj);
}

SvtErrorType svt_aom_rate_control_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr) {
    RateControlContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = rate_control_context_dctor;

    context_ptr->rate_control_input_tasks_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->rate_control_tasks_resource_ptr, 0);
    context_ptr->rate_control_output_results_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->rate_control_results_resource_ptr, 0);

    return SVT_ErrorNone;
}

double svt_av2_convert_qindex_to_q(int32_t qindex, SvtBitDepth bit_depth) {
    // Convert the index to a real Q value normalized for unitary transforms.
    switch (bit_depth) {
    case SVT_EIGHT_BIT:
        return av2_ac_quant_QTX(qindex, 0, 0, bit_depth) / (8.0 * (1 << QUANT_TABLE_BITS));
    case SVT_TEN_BIT:
        return av2_ac_quant_QTX(qindex, 0, 0, bit_depth) / (32.0 * (1 << QUANT_TABLE_BITS));
    case SVT_TWELVE_BIT:
        return av2_ac_quant_QTX(qindex, 0, 0, bit_depth) / (128.0 * (1 << QUANT_TABLE_BITS));

    default:
        assert(0 && "bit_depth should be SVT_EIGHT_BIT, SVT_TEN_BIT or SVT_TWELVE_BIT");
        return -1.0;
    }
}

static int av2_find_qindex(double desired_q, SvtBitDepth bit_depth, int best_qindex, int worst_qindex) {
    assert(best_qindex <= worst_qindex);
    int low  = best_qindex;
    int high = worst_qindex;
    while (low < high) {
        const int    mid   = (low + high) >> 1;
        const double mid_q = svt_av2_convert_qindex_to_q(mid, bit_depth);
        if (mid_q < desired_q) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    assert(low == high);
    assert(svt_av2_convert_qindex_to_q(low, bit_depth) >= desired_q || low == worst_qindex);
    return low;
}

int svt_av2_compute_qdelta(double qstart, double qtarget, int best_quality, int worst_quality, SvtBitDepth bit_depth) {
    const int start_index  = av2_find_qindex(qstart, bit_depth, best_quality, worst_quality);
    const int target_index = av2_find_qindex(qtarget, bit_depth, best_quality, worst_quality);
    return target_index - start_index;
}

// r0 (TPL rate ratio) is normally in (0, 1] but can be exactly 0 for a zero-distortion (flat/static)
// frame. Floor the divisor so factor/r0 stays finite: casting +inf to int is undefined behavior
// (UBSan: float-cast-overflow). 1e-6 keeps the largest boost well under INT_MAX.
#define R0_MIN_DIVISOR 1e-6

int svt_av2_get_cqp_kf_boost_from_r0(double r0, int frames_to_key, ResolutionRange input_resolution) {
    double factor;
    r0 = AOMMAX(r0, R0_MIN_DIVISOR);
    // when frames_to_key not available, it is set to -1. In this case the factor is set to average of min and max
    if (frames_to_key == -1) {
        factor = (10.0 + 4.0) / 2;
    } else {
        factor = sqrt((double)frames_to_key);
        factor = AOMMIN(factor, 10.0);
        factor = AOMMAX(factor, 4.0);
    }
    // calculate boost based on resolution
    return input_resolution <= INPUT_SIZE_720p_RANGE ? (int)rint(3 * (75.0 + 17.0 * factor) / r0)
                                                     : (int)rint(4 * (75.0 + 17.0 * factor) / r0);
}

int svt_av2_get_gfu_boost_from_r0_lap(double min_factor, double max_factor, double r0, int frames_to_key) {
    r0            = AOMMAX(r0, R0_MIN_DIVISOR);
    double factor = sqrt((double)frames_to_key);
    factor        = AOMMIN(factor, max_factor);
    factor        = AOMMAX(factor, min_factor);
    factor        = 200.0 + 10.0 * factor;
    return (int)rint(factor / r0);
}

static int avm_gfu_boost_fixed_offsets(PictureParentControlSet* ppcs) {
    const int gf_interval   = 1 << ppcs->hierarchical_levels;
    int       frames_to_key = INT32_MAX;
    if (ppcs->scs->static_config.intra_period_length >= 0) {
        frames_to_key = AOMMAX(ppcs->scs->static_config.intra_period_length + 1 -
                                   (int)(ppcs->temporal_unit_decode_order - ppcs->last_idr_picture),
                               0);
    }
    const int forward_frames = (frames_to_key - gf_interval >= gf_interval) ? gf_interval
                                                                            : AOMMAX(0, frames_to_key - gf_interval);
    return AOMMIN(AVM_MAX_GF_BOOST, (gf_interval + forward_frames) * AVM_GF_BOOST_SCALE);
}

static int avm_gfu_boost_from_tpl(int prior_boost, double r0, int gf_interval) {
    // avm's rc.num_stats_{used,required}_for_gfu_boost: only av2_calc_arf_boost() sets them and fixed-qp-offset Q
    // mode skips it, so both stay 0 (the prior gets no weight)
    const double min_boost_factor = sqrt((double)gf_interval);
    const int    num_stats        = 0;
    // get_gfu_boost_from_r0_lap()
    double factor       = sqrt((double)num_stats);
    factor              = AOMMIN(factor, MAX_GFUBOOST_FACTOR);
    factor              = AOMMAX(factor, min_boost_factor);
    factor              = 200.0 + 10.0 * factor;
    const int tpl_boost = (int)rint(factor / r0);
    // combine_prior_with_tpl_boost()
    double       w     = sqrt((double)num_stats);
    const double range = AVM_MAX_BOOST_COMBINE_FACTOR - min_boost_factor;
    w                  = AOMMIN(w, AVM_MAX_BOOST_COMBINE_FACTOR);
    w                  = AOMMAX(w, min_boost_factor);
    w -= min_boost_factor;
    return (int)((w * prior_boost + (range - w) * tpl_boost) / range);
}

static void set_avm_gfu_boost(PictureParentControlSet* ppcs) {
    if (ppcs->temporal_layer_index != 0) {
        return;
    }
    const int prior     = avm_gfu_boost_fixed_offsets(ppcs);
    const int boost     = (ppcs->r0_gen && ppcs->tpl_is_valid && ppcs->r0 > 0)
        ? avm_gfu_boost_from_tpl(prior, ppcs->r0, 1 << ppcs->hierarchical_levels)
        : prior;
    ppcs->avm_gfu_boost = AOMMAX(boost, 1);
    for (uint32_t i = 0; i < ppcs->tpl_group_size; ++i) {
        ppcs->tpl_group[i]->avm_gfu_boost = ppcs->avm_gfu_boost;
    }
}

// Set the per-frame inputs of av2_compute_rd_mult()
static void set_rd_mult_ctrls(PictureControlSet* pcs, SequenceControlSet* scs) {
    PictureParentControlSet* ppcs = pcs->ppcs;
    AV2_COMMON*              cm   = ppcs->av2_cm;

    cm->rd_mult_ctrls.key_freq_max  = scs->allintra ? 0 : 1;
    cm->rd_mult_ctrls.lag_in_frames = scs->static_config.pred_structure == LOW_DELAY ? 0 : 1;
    // AVM look-ahead: good quality, non-CBR, lag > 0. SVT2: fixed q offsets only, with SVT's adaptive (TPL) q
    // pyramid the factor counts the layer step twice and loses luma
    cm->rd_mult_ctrls.use_lap = cm->rd_mult_ctrls.lag_in_frames && !scs->static_config.rtc &&
        scs->enc_ctx->rc_cfg.mode != AOM_CBR && !scs->allintra && scs->static_config.use_fixed_qindex_offsets == 1;
    cm->rd_mult_ctrls.layer_depth = ppcs->is_highest_layer ? MAX_ARF_LAYERS : ppcs->temporal_layer_index + 1;
    cm->rd_mult_ctrls.gfu_boost   = DEFAULT_GF_BOOST;
    cm->rd_mult_ctrls.gfu_boost_tip = ppcs->avm_gfu_boost ? ppcs->avm_gfu_boost : avm_gfu_boost_fixed_offsets(ppcs);
}

int svt_av2_rc_bits_per_mb(FrameType frame_type, int qindex, double correction_factor, int bit_depth,
                           int is_screen_content_type) {
    double q = svt_av2_convert_qindex_to_q(qindex, bit_depth);
    int    enumerator;
    if (is_screen_content_type) {
        enumerator = (frame_type == KEY_FRAME) ? 1000000 : 750000;
    } else {
        enumerator = (frame_type == KEY_FRAME) ? 1400000 : 1000000;
    }
    assert(correction_factor <= MAX_BPB_FACTOR && correction_factor >= MIN_BPB_FACTOR);

    // q based adjustment to baseline enumerator
    return (int)(enumerator * correction_factor / q);
}

static int find_qindex_by_rate(int desired_bits_per_mb, int bit_depth, FrameType frame_type, int is_screen_content_type,
                               int best_qindex, int worst_qindex) {
    assert(best_qindex <= worst_qindex);
    int low  = best_qindex;
    int high = worst_qindex;
    while (low < high) {
        int mid             = (low + high) >> 1;
        int mid_bits_per_mb = svt_av2_rc_bits_per_mb(frame_type, mid, 1.0, bit_depth, is_screen_content_type);
        if (mid_bits_per_mb > desired_bits_per_mb) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    assert(low == high);
    assert(svt_av2_rc_bits_per_mb(frame_type, low, 1.0, bit_depth, is_screen_content_type) <= desired_bits_per_mb ||
           low == worst_qindex);
    return low;
}

int svt_av2_compute_qdelta_by_rate(RATE_CONTROL* rc, FrameType frame_type, int qindex, double rate_target_ratio,
                                   int bit_depth, int is_screen_content_type) {
    // Look up the current projected bits per block for the base index
    int base_bits_per_mb = svt_av2_rc_bits_per_mb(frame_type, qindex, 1.0, bit_depth, is_screen_content_type);

    // Find the target bits per mb based on the base value and given ratio.
    int target_bits_per_mb = (int)(rate_target_ratio * base_bits_per_mb);

    int target_index = find_qindex_by_rate(
        target_bits_per_mb, bit_depth, frame_type, is_screen_content_type, rc->best_quality, rc->worst_quality);
    return target_index - qindex;
}

const double svt_av2_rate_factor_deltas[RATE_FACTOR_LEVELS] = {
    1.00, // INTER_NORMAL
    1.00, // INTER_LOW
    1.00, // INTER_HIGH
    1.50, // GF_ARF_LOW
    2.00, // GF_ARF_STD
    2.00, // KF_STD
};

const rate_factor_level svt_av2_rate_factor_levels[SVT_AV2_FRAME_UPDATE_TYPES] = {
    KF_STD, // KF_UPDATE
    INTER_NORMAL, // LF_UPDATE
    GF_ARF_STD, // GF_UPDATE
    GF_ARF_STD, // ARF_UPDATE
    INTER_NORMAL, // OVERLAY_UPDATE
    INTER_NORMAL, // INTNL_OVERLAY_UPDATE
    GF_ARF_LOW, // INTNL_ARF_UPDATE
};

int svt_av2_get_q_index_from_qstep_ratio(int leaf_qindex, double qstep_ratio, int bit_depth) {
    const double leaf_qstep   = av2_dc_quant_QTX(leaf_qindex, 0, 0, bit_depth);
    double target_qstep = leaf_qstep * qstep_ratio;
    int    qindex;
    if (qstep_ratio < 1.0) {
        for (qindex = leaf_qindex; qindex > MINQ; --qindex) {
            const double qstep = av2_dc_quant_QTX(qindex, 0, 0, bit_depth);
            if (qstep <= target_qstep) {
                break;
            }
        }
    } else {
        const int max_qindex = MAXQ_FOR_GIVEN_BIT_DEPTH(bit_depth);
        for (qindex = leaf_qindex; qindex <= max_qindex; ++qindex) {
            const double qstep = av2_dc_quant_QTX(qindex, 0, 0, bit_depth);
            if (qstep >= target_qstep) {
                break;
            }
        }
    }
    return qindex;
}

void svt_av2_rc_init(SequenceControlSet* scs) {
    EncodeContext*  enc_ctx = scs->enc_ctx;
    RATE_CONTROL*   rc      = &enc_ctx->rc;
    RateControlCfg* rc_cfg  = &enc_ctx->rc_cfg;
    int             i;
    if (rc_cfg->mode == AOM_CBR) {
        rc->avg_frame_qindex[KEY_FRAME]   = rc_cfg->worst_allowed_q;
        rc->avg_frame_qindex[INTER_FRAME] = rc_cfg->worst_allowed_q;
        rc->last_q[KEY_FRAME]             = rc_cfg->worst_allowed_q;
        rc->last_q[INTER_FRAME]           = rc_cfg->worst_allowed_q;
    } else {
        rc->avg_frame_qindex[KEY_FRAME]   = (rc_cfg->worst_allowed_q + rc_cfg->best_allowed_q) / 2;
        rc->avg_frame_qindex[INTER_FRAME] = (rc_cfg->worst_allowed_q + rc_cfg->best_allowed_q) / 2;
        rc->last_q[KEY_FRAME]             = (rc_cfg->worst_allowed_q + rc_cfg->best_allowed_q) / 2;
        rc->last_q[INTER_FRAME]           = (rc_cfg->worst_allowed_q + rc_cfg->best_allowed_q) / 2;
    }
    rc->buffer_level    = rc->starting_buffer_level;
    rc->bits_off_target = rc->starting_buffer_level;

    rc->rolling_target_bits = rc->avg_frame_bandwidth;
    rc->rolling_actual_bits = rc->avg_frame_bandwidth;
    rc->total_actual_bits   = 0;
    rc->total_target_bits   = 0;

    rc->frames_since_key      = 8; // Sensible default for first frame.
    rc->this_key_frame_forced = 0;
    for (i = 0; i < MAX_TEMPORAL_LAYERS + 1; ++i) {
        rc->rate_correction_factors[i] = 0.7;
    }
    if (rc_cfg->mode != AOM_CBR) {
        rc->rate_correction_factors[KF_STD] = 1.0;
    }
    memset(rc->cbr_layer_last_bits, 0, sizeof(rc->cbr_layer_last_bits));
    rc->baseline_gf_interval = 1 << scs->static_config.hierarchical_levels;

    // Set absolute upper and lower quality limits
    rc->worst_quality = rc_cfg->worst_allowed_q;
    rc->best_quality  = rc_cfg->best_allowed_q;
    if (rc_cfg->mode != AOM_Q) {
        double frame_rate = (double)scs->static_config.frame_rate_numerator /
            (double)scs->static_config.frame_rate_denominator;
        // Each frame can have a different duration, as the frame rate in the source
        // isn't guaranteed to be constant. The frame rate prior to the first frame
        // encoded in the second pass is a guess. However, the sum duration is not.
        // It is calculated based on the actual durations of all frames from the
        // first pass.
        svt_av2_new_framerate(scs, frame_rate);
    }
    // current and previous average base layer ME distortion
    rc->cur_avg_base_me_dist  = 0;
    rc->prev_avg_base_me_dist = 0;
    rc->avg_frame_low_motion  = 0;
}

/*********************************************************************************************
* Reset rate_control_param into default values
***********************************************************************************************/
static void rc_param_reset(RateControlIntervalParamContext* rc_param) {
    rc_param->size                     = -1;
    rc_param->processed_frame_number   = 0;
    rc_param->vbr_bits_off_target      = 0;
    rc_param->vbr_bits_off_target_fast = 0;
    rc_param->rate_error_estimate      = 0;
    rc_param->total_actual_bits        = 0;
    rc_param->total_target_bits        = 0;
    rc_param->extend_minq              = 0;
    rc_param->extend_maxq              = 0;
    rc_param->extend_minq_fast         = 0;
}

void svt_aom_update_rc_counts(PictureParentControlSet* ppcs) {
    SequenceControlSet* scs     = ppcs->scs;
    EncodeContext*      enc_ctx = scs->enc_ctx;
    RATE_CONTROL*       rc      = &enc_ctx->rc;
    if (ppcs->frm_hdr.showable_frame) {
        // If this is a show_existing_frame with a source other than altref,
        // or if it is not a displayed forward keyframe, the keyframe update
        // counters were incremented when it was originally encoded.
        rc->frames_since_key++;
        rc->frames_to_key--;
    }
}

/****************************************************************************************
* reset_rc_param
* reset RC related variable in PPCS
*****************************************************************************************/
void reset_rc_param(PictureParentControlSet* ppcs) {
    ppcs->loop_count      = 0;
    ppcs->overshoot_seen  = 0;
    ppcs->undershoot_seen = 0;
}

/******************************************************
 * rc_init_frame_stats
 * Initializes frame statistics for rate control:
 * - Generates r0/beta values
 * - Initializes cyclic refresh
 * - Calculates reference frame statistics
 * - Calculates ME distortion
 * - Sets rate averaging period
 ******************************************************/
static void rc_init_frame_stats(PictureControlSet* pcs, SequenceControlSet* scs) {
    RATE_CONTROL*            rc   = &scs->enc_ctx->rc;
    PictureParentControlSet* ppcs = pcs->ppcs;
    // Get r0
    if (ppcs->r0_gen) {
        svt_aom_generate_r0beta(ppcs);
    }
    set_avm_gfu_boost(ppcs);

    if (scs->static_config.aq_mode && scs->super_block_size == 64 && scs->enc_ctx->rc_cfg.mode == AOM_CBR) {
        svt_aom_cyclic_refresh_init(ppcs);
    }

    // Get reference frame statistics
    get_ref_intra_percentage(pcs, &pcs->ref_intra_percentage);
    get_ref_skip_percentage(pcs, &pcs->ref_skip_percentage);
    get_ref_far_usage(pcs, &pcs->ref_far_usage);
    get_ref_hp_percentage(pcs, &pcs->ref_hp_percentage);

    // Set rate averaging period
    if (scs->passes > 1 && scs->static_config.max_bit_rate) {
        rc->rate_average_periodin_frames = (uint64_t)scs->twopass.stats_buf_ctx->total_stats->count;
    } else {
        rc->rate_average_periodin_frames = 60;
    }
    rc->rate_average_periodin_frames = MIN(rc->rate_average_periodin_frames, MAX_RATE_AVG_PERIOD);

    // Store the avg ME distortion
    if (ppcs->slice_type != I_SLICE) {
        rc->prev_avg_base_me_dist = rc->cur_avg_base_me_dist;
        uint64_t avg_me_dist      = 0;
        for (int b64_idx = 0; b64_idx < ppcs->b64_total_count; ++b64_idx) {
            avg_me_dist += ppcs->me_64x64_distortion[b64_idx];
        }
        avg_me_dist /= ppcs->b64_total_count;
        rc->cur_avg_base_me_dist = (uint32_t)avg_me_dist;
    }
}

/******************************************************
 * rc_init_dependent_view
 * Rate control input of a dependent view (view > 0, multi-view): the picture takes the q-index of the view-0 picture
 * of its time instant, plus the configured offset. That picture completed its rate control input before: the picture
 * manager starts a dependent picture only after it, and rate control processes its input in order. The fields read
 * from it are written by rate control only. Only the picture's own reference statistics are computed; the shared
 * rate control state and the boosts follow view 0, so view 0 is coded as with a single view.
 ******************************************************/
static void rc_init_dependent_view(PictureControlSet* pcs, SequenceControlSet* scs) {
    PictureParentControlSet*  ppcs          = pcs->ppcs;
    PictureParentControlSet*  base          = ppcs->multiview_base_ppcs;
    QuantizationParams*       q_params      = &ppcs->frm_hdr.quantization_params;
    const QuantizationParams* base_q_params = &base->frm_hdr.quantization_params;

    // Get reference frame statistics
    get_ref_intra_percentage(pcs, &pcs->ref_intra_percentage);
    get_ref_skip_percentage(pcs, &pcs->ref_skip_percentage);
    get_ref_far_usage(pcs, &pcs->ref_far_usage);
    get_ref_hp_percentage(pcs, &pcs->ref_hp_percentage);

    // The q-index and chroma deltas of view 0; the other quantization fields are set per picture
    q_params->base_q_idx = (uint16_t)CLIP3((int32_t)scs->static_config.min_qp_allowed,
                                           (int32_t)scs->static_config.max_qp_allowed,
                                           (int32_t)base_q_params->base_q_idx + scs->multiview.dep_qindex_offset);
    memcpy(q_params->delta_q_dc, base_q_params->delta_q_dc, sizeof(q_params->delta_q_dc));
    memcpy(q_params->delta_q_ac, base_q_params->delta_q_ac, sizeof(q_params->delta_q_ac));
    ppcs->avm_gfu_boost = base->avm_gfu_boost;

    // Release the live count picture decision took on the view-0 picture for this picture
    ppcs->multiview_base_ppcs = NULL;
    svt_release_object(base->p_pcs_wrapper_ptr);
}

// Calculate the number of bits to assign to boosted frames in a group.
int svt_av2_calculate_boost_bits(int frame_count, int boost, int64_t total_group_bits) {
    int allocation_chunks;

    // return 0 for invalid inputs (could arise e.g. through rounding errors)
    if (!boost || (total_group_bits <= 0)) {
        return 0;
    }

    if (frame_count <= 0) {
        return (int)(AOMMIN(total_group_bits, INT_MAX));
    }

    allocation_chunks = (frame_count * 100) + boost;

    // Prevent overflow.
    if (boost > 1023) {
        int divisor = boost >> 10;
        boost /= divisor;
        allocation_chunks /= divisor;
    }

    // Calculate the number of extra bits for use in the boosted frame or frames.
    return AOMMAX((int)(((int64_t)boost * total_group_bits) / allocation_chunks), 0);
}

// Process packetization feedback: update RC parameters and release resources.
static void rc_process_packetization_feedback(PictureParentControlSet* ppcs,
                                              const ObjectWrapper*     rate_control_tasks_wrapper_ptr) {
    SequenceControlSet* scs      = ppcs->scs;
    RateControlTasks*   rc_tasks = (RateControlTasks*)rate_control_tasks_wrapper_ptr->object_ptr;

    // Prevent double counting frames with overlay. The interval counts time instants: only view 0 is counted.
    if (!ppcs->is_overlay && ppcs->view_id == 0) {
        svt_block_on_mutex(scs->enc_ctx->rc_param_queue_mutex);
        ppcs->rate_control_param_ptr->processed_frame_number++;

        // check if all the frames in the interval have arrived
        if (ppcs->rate_control_param_ptr->size == ppcs->rate_control_param_ptr->processed_frame_number) {
            rc_param_reset(ppcs->rate_control_param_ptr);
        }
        svt_release_mutex(scs->enc_ctx->rc_param_queue_mutex);
    }

    if (scs->enc_ctx->rc_cfg.mode == AOM_Q) {
        // Queue variables
        if (scs->static_config.max_bit_rate) {
            svt_av2_coded_frames_stat_calc(ppcs);
        }
    } else {
        if (scs->static_config.gop_constraint_rc) {
            svt_av2_rc_postencode_update_gop_const(ppcs);
            // Qindex calculating
            if (scs->enc_ctx->rc_cfg.mode == AOM_VBR) {
                svt_av2_twopass_postencode_update_gop_const(ppcs);
            }
        } else {
            svt_av2_rc_postencode_update(ppcs);
            // Qindex calculating
            if (scs->enc_ctx->rc_cfg.mode == AOM_VBR) {
                svt_av2_twopass_postencode_update(ppcs);
            }
        }
        svt_aom_update_rc_counts(ppcs);
    }

    // Release the ParentPictureControlSet
    if (ppcs->y8b_wrapper) {
        // y8b needs to get decremented at the same time of regular input
        svt_release_object(ppcs->y8b_wrapper);
    }

    // free private data list before release input picture buffer
    free_private_data_list((SvtBufferHeaderType*)ppcs->input_pic_wrapper->object_ptr);

    svt_release_object(ppcs->input_pic_wrapper);
    svt_release_object(ppcs->scs_wrapper);
    svt_release_object(rc_tasks->pcs_wrapper);
}

static void generate_sb_qindex(PictureControlSet* pcs) {
    PictureParentControlSet* ppcs = pcs->ppcs;
    SequenceControlSet*      scs  = pcs->scs;

    svt_av2_rc_init_sb_qindex(pcs, scs);

    if (ppcs->av2_cm->delta_q_info.delta_q_present_flag && ppcs->av2_cm->delta_q_info.delta_q_res != 1) {
        // adjust delta q res and normalize superblock delta q values to reduce signaling overhead
        svt_av2_normalize_sb_delta_q(pcs);
    }
}

SvtErrorType svt_aom_rate_control_kernel_iter(void* context) {
    RateControlContext*      context_ptr = (RateControlContext*)context;
    SequenceControlSet*      scs;
    PictureControlSet*       pcs;
    PictureParentControlSet* ppcs;

    // Get RateControl Task
    ObjectWrapper*     rate_control_tasks_wrapper_ptr;
    const SvtErrorType status = svt_get_full_object(context_ptr->rate_control_input_tasks_fifo_ptr,
                                                    &rate_control_tasks_wrapper_ptr);
    if (status == SVT_NoErrorFifoShutdown) {
        return status;
    }

        RateControlTasks*    rc_tasks  = (RateControlTasks*)rate_control_tasks_wrapper_ptr->object_ptr;
        RateControlTaskTypes task_type = rc_tasks->task_type;
        ObjectWrapper*       rc_results_wrapper = NULL;

        if (task_type == RC_INPUT) {
            const SvtErrorType output_status = svt_get_empty_object(context_ptr->rate_control_output_results_fifo_ptr,
                                                                    &rc_results_wrapper);
            if (output_status != SVT_ErrorNone) {
                return svt_handle_input_backpressure(
                    context_ptr->rate_control_input_tasks_fifo_ptr, rate_control_tasks_wrapper_ptr, output_status);
            }
        } else if (task_type != RC_PACKETIZATION_FEEDBACK_RESULT) {
            svt_release_object(rate_control_tasks_wrapper_ptr);
            return SVT_ErrorBadParameter;
        }

        // Modify these for different temporal layers later
        switch (task_type) {
        case RC_INPUT:
            pcs  = (PictureControlSet*)rc_tasks->pcs_wrapper->object_ptr;
            ppcs = pcs->ppcs;
            scs  = pcs->scs;

            if (ppcs->view_id > 0) {
                rc_init_dependent_view(pcs, scs);
            } else {
                rc_init_frame_stats(pcs, scs);
            }
            ppcs->blk_lambda_tuning = false;
            reset_rc_param(ppcs);

            if (ppcs->view_id > 0) {
                // dependent view: qindex taken from view 0 by rc_init_dependent_view()
                svt_aom_setup_segmentation(pcs, scs);
            } else if (ppcs->is_overlay) {
                // overlay: qindex has been updated by altref RC_INPUT
            } else {
                if (scs->enc_ctx->rc_cfg.mode == AOM_Q) {
                    svt_av2_rc_calc_qindex_crf_cqp(pcs, scs);
                    svt_aom_setup_segmentation(pcs, scs);
                } else {
                    svt_av2_rc_process_rate_allocation(pcs, scs);
                    svt_av2_rc_calc_qindex_rate_control(pcs, scs);
                }
            }
            set_rd_mult_ctrls(pcs, scs);

            if (ppcs->is_alt_ref) {
                // overlay use the same QP with alt_ref, to align with
                // rate_control_param_queue update code in below RC_PACKETIZATION_FEEDBACK_RESULT.
                PictureParentControlSet* overlay_ppcs     = ppcs->overlay_ppcs_ptr;
                overlay_ppcs->frm_hdr.quantization_params = ppcs->frm_hdr.quantization_params;
            }

            generate_sb_qindex(pcs);

            // Update AV2 struct with proper base_qindex
            pcs->ppcs->av2_cm->quant_params.base_qindex = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;

            RateControlResults* rc_results = (RateControlResults*)rc_results_wrapper->object_ptr;
            rc_results->pcs_wrapper        = rc_tasks->pcs_wrapper;

            // Post Full Rate Control Results
            svt_post_full_object(rc_results_wrapper);

            // Release Rate Control Tasks
            svt_release_object(rate_control_tasks_wrapper_ptr);

            break;

        case RC_PACKETIZATION_FEEDBACK_RESULT:
            ppcs = (PictureParentControlSet*)rc_tasks->pcs_wrapper->object_ptr;
            scs  = ppcs->scs;

            rc_process_packetization_feedback(ppcs, rate_control_tasks_wrapper_ptr);

            // Release Rate Control Tasks
            svt_release_object(rate_control_tasks_wrapper_ptr);
            break;

        default:
            assert(0 && "invalid rate control task type");
            break;
    }

    return SVT_ErrorNone;
}

void* svt_aom_rate_control_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_rate_control_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
