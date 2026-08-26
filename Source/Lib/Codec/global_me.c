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

#include "global_me.h"
#include "reference_object.h"
#include "me_process.h"
#include "warped_motion.h"
#include "utility.h"
#include "global_motion.h"
#include "corner_detect.h"
#include "aom_dsp_rtcd.h"
#include "avm_compat/av2/common/cost.h"
#include "avm_compat/avm_dsp/binary_codes_writer.h"
// Normalized distortion-based thresholds
#define GMV_ME_SAD_TH_0 1
#define GMV_ME_SAD_TH_1 5
#define GMV_ME_SAD_TH_2 10
#define GMV_PIC_VAR_TH 750

static void compute_global_motion(PictureParentControlSet* pcs, int* frm_corners, int num_frm_corners,
                                  PictureBufferDesc* det_input_pic, //src frame for detection
                                  PictureBufferDesc* det_ref_pic, //ref frame for detection
                                  PictureBufferDesc* input_pic, //src frame for refinement
                                  PictureBufferDesc* ref_pic, //ref frame for refinement
                                  uint8_t            sf, //downsacle factor between det and refinement
                                  uint8_t chess_refn, WarpedMotionParams* best_wm, MvSubpelPrecision precision,
                                  uint8_t list_idx, uint8_t ref_idx);

static int svt_aom_gm_get_params_cost(const WarpedMotionParams* gm, const WarpedMotionParams* ref_gm,
                                      MvSubpelPrecision precision) {
    const int precision_loss = get_gm_precision_loss(precision);
    (void)precision_loss;
    int       params_cost     = 0;
    const int trans_bits      = GM_ABS_TRANS_BITS;
    const int trans_prec_diff = GM_TRANS_PREC_DIFF;
    const int trans_max       = (1 << trans_bits) - 1;

    switch (gm->wmtype) {
    case AFFINE:
    case ROTZOOM:
        params_cost += avm_count_signed_primitive_refsubexpfin(
            GM_ALPHA_MAX + 1,
            SUBEXPFIN_K,
            (ref_gm->wmmat[2] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS),
            (gm->wmmat[2] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS));
        params_cost += avm_count_signed_primitive_refsubexpfin(GM_ALPHA_MAX + 1,
                                                               SUBEXPFIN_K,
                                                               (ref_gm->wmmat[3] >> GM_ALPHA_PREC_DIFF),
                                                               (gm->wmmat[3] >> GM_ALPHA_PREC_DIFF));
        if (gm->wmtype >= AFFINE) {
            params_cost += avm_count_signed_primitive_refsubexpfin(GM_ALPHA_MAX + 1,
                                                                   SUBEXPFIN_K,
                                                                   (ref_gm->wmmat[4] >> GM_ALPHA_PREC_DIFF),
                                                                   (gm->wmmat[4] >> GM_ALPHA_PREC_DIFF));
            params_cost += avm_count_signed_primitive_refsubexpfin(
                GM_ALPHA_MAX + 1,
                SUBEXPFIN_K,
                (ref_gm->wmmat[5] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS),
                (gm->wmmat[5] >> GM_ALPHA_PREC_DIFF) - (1 << GM_ALPHA_PREC_BITS));
        }
        params_cost += avm_count_signed_primitive_refsubexpfin(
            trans_max + 1, SUBEXPFIN_K, (ref_gm->wmmat[0] >> trans_prec_diff), (gm->wmmat[0] >> trans_prec_diff));
        params_cost += avm_count_signed_primitive_refsubexpfin(
            trans_max + 1, SUBEXPFIN_K, (ref_gm->wmmat[1] >> trans_prec_diff), (gm->wmmat[1] >> trans_prec_diff));
        AOM_FALLTHROUGH_INTENDED;
    case IDENTITY:
        break;
    default:
        assert(0);
    }
    return (params_cost << AV2_PROB_COST_SHIFT);
}

//gm pre-processing pass, is an analysis pass done at the same time TF to detect any GM activity in
//the clip. in case of detection in this pre-processing phase, a second GM detection pass is invoked.
MV_REFERENCE_FRAME svt2_get_ref_frame_type(uint8_t list, uint8_t ref_idx);

void svt_aom_gm_pre_processor(PictureParentControlSet* pcs, PictureParentControlSet** pcs_list) {
    uint8_t            detect_refn_scale_factor;
    PictureBufferDesc *input_detection, *ref_detection, *input_refinement, *ref_refinement;
    WarpedMotionParams wm_tmp[MAX_NUM_OF_REF_PIC_LIST];

    //fill gm controls to be used locally for the preprocessor gm pass.
    //final gm controls will be set later for the final gm detection pass.
    pcs->gm_ctrls.enabled                 = 1;
    pcs->gm_ctrls.identiy_exit            = 1;
    pcs->gm_ctrls.search_start_model      = ROTZOOM;
    pcs->gm_ctrls.search_end_model        = ROTZOOM;
    pcs->gm_ctrls.bypass_based_on_me      = 1;
    pcs->gm_ctrls.params_refinement_steps = 2;
    pcs->gm_ctrls.downsample_level        = GM_FULL;
    pcs->gm_ctrls.corners                 = 2;
    pcs->gm_ctrls.chess_rfn               = 1;
    pcs->gm_ctrls.match_sz                = 7;
    pcs->gm_ctrls.rfn_early_exit          = 1;
    pcs->gm_ctrls.correspondence_method   = CORNERS;

    PictureParentControlSet* ref_pcs_list[2];
    PictureParentControlSet* cur_pcs   = pcs_list[0];
    uint8_t                  list_size = pcs->past_altref_nframes + pcs->future_altref_nframes + 1;
    ref_pcs_list[0]                    = list_size > 0 ? pcs_list[1] : NULL;
    ref_pcs_list[1]                    = list_size > 5 ? pcs_list[5] : list_size > 2 ? pcs_list[list_size - 1] : NULL;

    PaReferenceObject* src_object = (PaReferenceObject*)cur_pcs->pa_ref_pic_wrapper->object_ptr;
    PictureBufferDesc* input_pic  = src_object->input_padded_pic;
    PictureBufferDesc* quart_pic  = src_object->quarter_downsampled_picture_ptr;
    PictureBufferDesc* sixt_pic   = src_object->sixteenth_downsampled_picture_ptr;

    if (pcs->gm_ctrls.downsample_level == GM_DOWN16) {
        input_detection  = sixt_pic;
        input_refinement = sixt_pic;
    } else if (pcs->gm_ctrls.downsample_level == GM_DOWN) {
        input_detection  = quart_pic;
        input_refinement = quart_pic;
    } else {
        input_detection  = input_pic;
        input_refinement = input_pic;
    }

    int frm_corners[2 * MAX_CORNERS];
    int num_frm_corners = svt_av2_fast_corner_detect(input_detection->y_buffer,
                                                     input_detection->width,
                                                     input_detection->height,
                                                     input_detection->y_stride,
                                                     frm_corners,
                                                     MAX_CORNERS);

    for (uint32_t ref_idx = 0; ref_idx < 2; ++ref_idx) {
        if (ref_pcs_list[ref_idx] == NULL || ref_pcs_list[ref_idx] == pcs /*as curr might have TF underway*/) {
            continue;
        }
        PaReferenceObject* ref_obj       = ref_pcs_list[ref_idx]->pa_ref_pic_wrapper->object_ptr;
        PictureBufferDesc* ref_pic       = ref_obj->input_padded_pic;
        PictureBufferDesc* quart_ref_pic = ref_obj->quarter_downsampled_picture_ptr;
        PictureBufferDesc* sixt_ref_pic  = ref_obj->sixteenth_downsampled_picture_ptr;

        if (pcs->gm_ctrls.downsample_level == GM_DOWN16) {
            ref_detection            = sixt_ref_pic;
            ref_refinement           = sixt_ref_pic;
            detect_refn_scale_factor = 1;
        } else if (pcs->gm_ctrls.downsample_level == GM_DOWN) {
            ref_detection            = quart_ref_pic;
            ref_refinement           = quart_ref_pic;
            detect_refn_scale_factor = 1;
        } else {
            ref_detection            = ref_pic;
            ref_refinement           = ref_pic;
            detect_refn_scale_factor = 1;
        }

        compute_global_motion(
            pcs,
            frm_corners,
            num_frm_corners,
            input_detection,
            ref_detection,
            input_refinement,
            ref_refinement,
            detect_refn_scale_factor,
            pcs->gm_ctrls.chess_rfn,
            &wm_tmp[0],
            pcs->av2_cm->features.fr_mv_precision,
            0, //list_idx/ref_idx used for generating correspondences when correspondence_method is MV-based. That is incompatable with pp, so just send 0; it won't be used
            0);

        if (wm_tmp[0].wmtype != IDENTITY) {
            pcs->gm_pp_detected = true;
            break;
        }
    }
}

void svt_aom_global_motion_estimation(PictureParentControlSet* pcs, PictureBufferDesc* input_pic) {
    // Get downsampled pictures with a downsampling factor of 2 in each dimension
    PaReferenceObject* pa_reference_object   = (PaReferenceObject*)pcs->pa_ref_pic_wrapper->object_ptr;
    PictureBufferDesc* quarter_picture_ptr   = pa_reference_object->quarter_downsampled_picture_ptr;
    PictureBufferDesc* sixteenth_picture_ptr = pa_reference_object->sixteenth_downsampled_picture_ptr;
    WarpedMotionParams gm_params[ME_NUM_REFS];
    // Initilize wmtype to be IDENTITY for all references frames
    for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ++ref) {
        gm_params[ref].wmtype = IDENTITY;
    }
    // Derive total_me_sad
    uint32_t total_me_sad = 0;
    uint32_t total_gm_sbs = 0;
    for (uint16_t b64_index = 0; b64_index < pcs->b64_total_count; ++b64_index) {
        total_me_sad += pcs->rc_me_distortion[b64_index];
        total_gm_sbs += pcs->rc_me_allow_gm[b64_index];
    }
    uint32_t average_me_sad = total_me_sad / (input_pic->width * input_pic->height);
    // Derive global_motion_estimation level

    uint8_t global_motion_estimation_level;
    // 0: skip GMV params derivation
    // 1: use up to 1 ref per list @ the GMV params derivation
    // 2: use up to 2 ref per list @ the GMV params derivation
    // 3: all refs @ the GMV params derivation
    if (average_me_sad < (GMV_ME_SAD_TH_0)) {
        global_motion_estimation_level = 0;
    } else if (average_me_sad < (GMV_ME_SAD_TH_1)) {
        global_motion_estimation_level = 1;
    } else if (average_me_sad < (GMV_ME_SAD_TH_2)) {
        global_motion_estimation_level = 2;
    } else {
        global_motion_estimation_level = 3;
    }

    if (pcs->gm_ctrls.downsample_level == GM_ADAPT_0) {
        pcs->gm_downsample_level = (average_me_sad < GMV_ME_SAD_TH_1) ? GM_DOWN : GM_FULL;
    } else if (pcs->gm_ctrls.downsample_level == GM_ADAPT_1) {
        pcs->gm_downsample_level = (average_me_sad < GMV_ME_SAD_TH_2) ? GM_DOWN16 : GM_DOWN;
    } else {
        pcs->gm_downsample_level = pcs->gm_ctrls.downsample_level;
    }

    if (pcs->gm_ctrls.bypass_based_on_me) {
        if ((total_gm_sbs < (uint32_t)(pcs->b64_total_count >> 1))) {
            global_motion_estimation_level = 0;
        }
    }
    if (global_motion_estimation_level) {
        PictureBufferDesc *input_detection, *input_refinement;
        if (pcs->gm_downsample_level == GM_DOWN16) {
            input_detection  = sixteenth_picture_ptr;
            input_refinement = sixteenth_picture_ptr;
        } else if (pcs->gm_downsample_level == GM_DOWN) {
            input_detection  = quarter_picture_ptr;
            input_refinement = quarter_picture_ptr;
        } else {
            input_detection  = input_pic;
            input_refinement = input_pic;
        }

        int frm_corners[2 * MAX_CORNERS];
        int num_frm_corners = 0;
        // If generating the correspondences from corners, search for the current frame's corners outside the loop over all ref pics
        if (pcs->gm_ctrls.correspondence_method == CORNERS) {
            num_frm_corners = svt_av2_fast_corner_detect(input_detection->y_buffer,
                                                         input_detection->width,
                                                         input_detection->height,
                                                         input_detection->y_stride,
                                                         frm_corners,
                                                         MAX_CORNERS);
        }
        for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ++ref) {
            uint32_t list_index    = ref / MAX_REF_IDX;
            uint32_t ref_pic_index = ref % MAX_REF_IDX;

            // After finishing list0, decide whether to skip list1 entirely (matches the original
            // "if (list_index == 0) { ...; break; }" check that ran once, right after list0's loop).
            if (list_index == 1 && ref_pic_index == 0 && pcs->gm_ctrls.identiy_exit) {
                if (gm_params[ME_REF_IDX(0, 0)].wmtype == IDENTITY) {
                    break;
                }
            }

            uint32_t num_of_ref_pic_to_search = list_index == REF_LIST_0 ? pcs->ref_list0_count_try
                                                                         : pcs->ref_list1_count_try;
            if (global_motion_estimation_level == 1) {
                num_of_ref_pic_to_search = MIN(num_of_ref_pic_to_search, 1);
            } else if (global_motion_estimation_level == 2) {
                num_of_ref_pic_to_search = MIN(num_of_ref_pic_to_search, 2);
            }

            if (pcs->temporal_layer_index > 0 && pcs->gm_ctrls.ref_idx0_only) {
                num_of_ref_pic_to_search = MIN(num_of_ref_pic_to_search, 1);
            }

            if (ref_pic_index >= num_of_ref_pic_to_search) {
                continue;
            }

            // Ref Picture Loop
            {
                PaReferenceObject* ref_object =
                    (PaReferenceObject*)pcs->ref_pa_pic_ptr_array[ME_REF_IDX(list_index, ref_pic_index)]->object_ptr;

                uint8_t            detect_refine_scale_factor;
                PictureBufferDesc *ref_detection, *ref_refinement;
                uint8_t            chess_refn;
                PictureBufferDesc* ref_picture_ptr       = ref_object->input_padded_pic;
                PictureBufferDesc* quarter_ref_pic_ptr   = ref_object->quarter_downsampled_picture_ptr;
                PictureBufferDesc* sixteenth_ref_pic_ptr = ref_object->sixteenth_downsampled_picture_ptr;

                if (pcs->gm_downsample_level == GM_DOWN16) {
                    input_detection = sixteenth_picture_ptr;
                    ref_detection   = sixteenth_ref_pic_ptr;

                    input_refinement = sixteenth_picture_ptr;
                    ref_refinement   = sixteenth_ref_pic_ptr;

                    detect_refine_scale_factor = 1;
                    chess_refn                 = 0;
                } else if (pcs->gm_downsample_level == GM_DOWN) {
                    input_detection = quarter_picture_ptr;
                    ref_detection   = quarter_ref_pic_ptr;

                    input_refinement = quarter_picture_ptr;
                    ref_refinement   = quarter_ref_pic_ptr;

                    detect_refine_scale_factor = 1;
                    chess_refn                 = GM_ADAPT_1 ? pcs->gm_ctrls.chess_rfn : 0;
                } else {
                    input_detection = input_pic;
                    ref_detection   = ref_picture_ptr;

                    input_refinement = input_pic;
                    ref_refinement   = ref_picture_ptr;

                    detect_refine_scale_factor = 1;
                    chess_refn                 = pcs->gm_ctrls.chess_rfn;
                }
                compute_global_motion(pcs,
                                      frm_corners,
                                      num_frm_corners,
                                      input_detection,
                                      ref_detection,
                                      input_refinement,
                                      ref_refinement,
                                      detect_refine_scale_factor,
                                      chess_refn,
                                      &gm_params[ME_REF_IDX(list_index, ref_pic_index)],
                                      pcs->av2_cm->features.fr_mv_precision,
                                      list_index,
                                      ref_pic_index);
            }
        }
    }

    for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ++ref) {
        uint32_t       list_index               = ref / MAX_REF_IDX;
        uint32_t       ref_pic_index            = ref % MAX_REF_IDX;
        const uint32_t num_of_ref_pic_to_search = list_index == REF_LIST_0 ? pcs->ref_list0_count
                                                                           : pcs->ref_list1_count;
        if (ref_pic_index >= num_of_ref_pic_to_search) {
            continue;
        }
        // Ref Picture Loop
        {
            if (gm_params[ME_REF_IDX(list_index, ref_pic_index)].wmtype == IDENTITY) {
                continue;
            }

            const MV_REFERENCE_FRAME ref_frame = svt2_get_ref_frame_type((uint8_t)list_index, (uint8_t)ref_pic_index);
            if (ref_frame >= INTER_REFS_PER_FRAME) {
                continue;
            }
            WarpedMotionParams model = gm_params[ME_REF_IDX(list_index, ref_pic_index)];
            const uint8_t sf = pcs->gm_downsample_level == GM_DOWN ? 2 : pcs->gm_downsample_level == GM_DOWN16 ? 4 : 1;
            svt_aom_upscale_wm_params(&model, sf);

            WarpedMotionParams* const gm = &pcs->av2_cm->global_motion[ref_frame];
            *gm                          = default_warp_params;
            for (int i = 0; i < MAX_PARAMDIM; ++i) {
                gm->wmmat[i] = model.wmmat[i];
            }
            gm->wmtype  = (TransformationType)model.wmtype;
            gm->invalid = model.invalid;
            av2_get_shear_params(gm, NULL);
        }
    }
}

void svt_aom_upscale_wm_params(WarpedMotionParams* wm_params, uint8_t scale_factor) {
    // Upscale the translation parameters by 2 or 4,
    // because the search is done on a down-sampled
    // version of the source picture
    if (scale_factor > 1) {
        wm_params->wmmat[0] = (int32_t)clamp(wm_params->wmmat[0] * scale_factor,
                                             GM_TRANS_MIN * GM_TRANS_DECODE_FACTOR,
                                             GM_TRANS_MAX * GM_TRANS_DECODE_FACTOR);

        wm_params->wmmat[1] = (int32_t)clamp(wm_params->wmmat[1] * scale_factor,
                                             GM_TRANS_MIN * GM_TRANS_DECODE_FACTOR,
                                             GM_TRANS_MAX * GM_TRANS_DECODE_FACTOR);
    }
}

static void compute_global_motion(PictureParentControlSet* pcs, int* frm_corners, int num_frm_corners,
                                  PictureBufferDesc* det_input_pic, //src frame for detection
                                  PictureBufferDesc* det_ref_pic, //ref frame for detection
                                  PictureBufferDesc* input_pic, //src frame for refinement
                                  PictureBufferDesc* ref_pic, //ref frame for refinement
                                  uint8_t            sf, //downsacle factor between det and refinement
                                  uint8_t chess_refn, WarpedMotionParams* best_wm, MvSubpelPrecision precision,
                                  uint8_t list_idx, uint8_t ref_idx) {
    WarpedMotionParams        global_motion = default_warp_params;
    const WarpedMotionParams* ref_params    = &default_warp_params;
    unsigned char*            frm_buffer    = input_pic->y_buffer;
    unsigned char*            ref_buffer    = ref_pic->y_buffer;

    const uint32_t ref_sad_error = svt_nxm_sad_kernel(
        ref_buffer, ref_pic->y_stride, frm_buffer, input_pic->y_stride, input_pic->height, input_pic->width);

    if (ref_sad_error == 0) {
        *best_wm = global_motion;
        return;
    }

    unsigned char* det_frm_buffer = det_input_pic->y_buffer;
    unsigned char* det_ref_buffer = det_ref_pic->y_buffer;

    int size_correspondence = num_frm_corners;
    if (pcs->gm_ctrls.correspondence_method < CORNERS) {
        const int mv_search_lvl     = pcs->gm_ctrls.correspondence_method;
        const int blocks_per_line   = 1 << mv_search_lvl;
        const int num_blocks_per_sb = blocks_per_line * blocks_per_line;
        size_correspondence         = num_blocks_per_sb * pcs->b64_total_count;
    }
    int             num_correspondences = 0;
    Correspondence* correspondences;
    SVT_MALLOC_ARRAY_NO_CHECK(correspondences, size_correspondence);
    gm_compute_correspondence(pcs,
                              det_frm_buffer,
                              det_input_pic->width,
                              det_input_pic->height,
                              det_input_pic->y_stride,
                              frm_corners,
                              num_frm_corners,
                              det_ref_buffer,
                              det_ref_pic->y_stride,
                              correspondences,
                              &num_correspondences,
                              list_idx,
                              ref_idx);

    MotionModel params_by_motion[RANSAC_NUM_MOTIONS];
    for (int m = 0; m < RANSAC_NUM_MOTIONS; m++) {
        memset(&params_by_motion[m], 0, sizeof(params_by_motion[m]));
        SVT_MALLOC_ARRAY_NO_CHECK(params_by_motion[m].inliers, 2 * size_correspondence);
    }

    assert(pcs->gm_ctrls.search_start_model > IDENTITY);
    assert(pcs->gm_ctrls.search_end_model <= AFFINE);
    assert(pcs->gm_ctrls.search_start_model <= pcs->gm_ctrls.search_end_model);
    for (TransformationType model = pcs->gm_ctrls.search_start_model; model <= pcs->gm_ctrls.search_end_model;
         ++model) {
        int64_t best_warp_error = INT64_MAX;

        // Take the pre-computed correspondences (between cur frame/ref frame) and
        // determine the parameters for the current GM model
        determine_gm_params(model, params_by_motion, RANSAC_NUM_MOTIONS, correspondences, num_correspondences);

        for (unsigned i = 0; i < RANSAC_NUM_MOTIONS; ++i) {
            if (params_by_motion[i].num_inliers == 0) {
                continue;
            }
            WarpedMotionParams tmp_wm_params;
            svt_av2_convert_model_to_params(params_by_motion[i].params, &tmp_wm_params);

            //upscale the param before doing refinement
            svt_aom_upscale_wm_params(&tmp_wm_params, sf);
            if (tmp_wm_params.wmtype != IDENTITY) {
                const int params_cost = svt_aom_gm_get_params_cost(&tmp_wm_params, ref_params, precision);

                const int64_t warp_error = svt_av2_refine_integerized_param(&pcs->gm_ctrls,
                                                                            &tmp_wm_params,
                                                                            tmp_wm_params.wmtype,
                                                                            ref_buffer,
                                                                            ref_pic->width,
                                                                            ref_pic->height,
                                                                            ref_pic->y_stride,
                                                                            frm_buffer,
                                                                            input_pic->width,
                                                                            input_pic->height,
                                                                            input_pic->y_stride,
                                                                            pcs->gm_ctrls.params_refinement_steps,
                                                                            chess_refn,
                                                                            best_warp_error,
                                                                            ref_sad_error,
                                                                            params_cost);
                if (warp_error < best_warp_error) {
                    best_warp_error = warp_error;
                    // Save the wm_params modified by
                    // svt_av2_refine_integerized_param() rather than motion index to
                    // avoid rerunning refine() below.
                    svt_memcpy(&global_motion, &tmp_wm_params, sizeof(WarpedMotionParams));
                }
            }
        }

        if (!svt_get_shear_params(&global_motion) || global_motion.wmtype != model) {
            global_motion = default_warp_params;
        }

        if (global_motion.wmtype == IDENTITY) {
            continue;
        }

        // If the best error advantage found doesn't meet the threshold for
        // this motion type, revert to IDENTITY.
        if (!svt_av2_is_enough_erroradvantage((double)best_warp_error / ref_sad_error,
                                              svt_aom_gm_get_params_cost(&global_motion, ref_params, precision),
                                              GM_ERRORADV_TR_0)) {
            global_motion = default_warp_params;
        }
        if (global_motion.wmtype != IDENTITY) {
            break;
        }
    }

    *best_wm = global_motion;

    for (int m = 0; m < RANSAC_NUM_MOTIONS; m++) {
        SVT_FREE(params_by_motion[m].inliers);
    }
    SVT_FREE(correspondences);
}
