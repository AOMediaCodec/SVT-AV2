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

#include <stdlib.h>
#include <string.h>

#include "enc_handle.h"
#include "sys_resource_manager.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "pic_buffer_desc.h"
#include "pic_operators.h"
#include "resource_coordination_process.h"
#include "resource_coordination_results.h"
#include "transforms.h"
#include "resize.h"
#include "svt_time.h"
#include "object.h"
#include "svt_log.h"
#include "pass2_strategy.h"
#include "common_dsp_rtcd.h"
#include "utility.h"
#include "metadata_handle.h"
#include "enc_mode_config.h"
#include "avm_compat/av2/common/level.h"
#include "avm_compat/av2/common/cfl.h"

typedef struct ResourceCoordinationContext {
    Fifo*                       input_cmd_fifo_ptr;
    Fifo*                       resource_coordination_results_output_fifo_ptr;
    Fifo*                       picture_control_set_fifo_ptr;
    SequenceControlSetInstance* scs_instance;
    ObjectWrapper*              scs_active;
    Fifo*                       scs_empty_fifo_ptr;
    Callback*                   app_callback_ptr;
    uint64_t                    picture_number;
    uint64_t                    average_enc_mod;
    uint8_t                     prev_enc_mod;
    int8_t                      prev_enc_mode_delta;
    uint8_t                     prev_change_cond;

    int64_t previous_mode_change_buffer;
    int64_t previous_mode_change_frame_in;
    int64_t previous_buffer_check1;
    int64_t previous_frame_in_check1;
    int64_t previous_frame_in_check2;
    int64_t previous_frame_in_check3;

    uint64_t cur_speed; // speed x 1000
    uint64_t prevs_time_seconds;
    uint64_t prevs_timeu_seconds;
    int64_t  prev_frame_out;

    uint64_t first_in_pic_arrived_time_seconds;
    uint64_t first_in_pic_arrived_timeu_seconds;
    bool     start_flag;

    // Sequence Parameter Change Flags
    bool seq_param_change;
    bool video_res_change;

    bool           end_of_sequence_flag;
    ObjectWrapper* prev_pcs_wrapper_ptr;

    // Multi-view random-access hold-back: the pictures of the last time instant, indexed by view (a ring in arrival
    // order, see svt_aom_resource_coordination_kernel_iter())
    ObjectWrapper* multiview_held_pcs_wrapper[SVT_AV2_MAX_NUM_VIEWS];
    // Multi-view: pts, pic_type (forced key frame request) and quality request (compute_psnr / compute_ssim) of the
    // view-0 picture of the current time instant
    int64_t           multiview_temporal_unit_pts;
    SvtAv2PictureType multiview_temporal_unit_pic_type;
    bool              multiview_temporal_unit_compute_psnr;
    bool              multiview_temporal_unit_compute_ssim;
    bool              multiview_metadata_warned; // the warning about the dropped metadata of views > 0 was printed
} ResourceCoordinationContext;

static void resource_coordination_context_dctor(Ptr p) {
    ThreadContext* thread_contxt_ptr = (ThreadContext*)p;
    if (thread_contxt_ptr->priv) {
        ResourceCoordinationContext* obj = (ResourceCoordinationContext*)thread_contxt_ptr->priv;
        SVT_FREE_ARRAY(obj);
    }
}

/************************************************
 * Resource Coordination Context Constructor
 ************************************************/
SvtErrorType svt_aom_resource_coordination_context_ctor(ThreadContext* thread_contxt_ptr, EncHandle* enc_handle_ptr) {
    ResourceCoordinationContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_contxt_ptr->priv  = context_ptr;
    thread_contxt_ptr->dctor = resource_coordination_context_dctor;

    //ResourceCoordination works with ParentPCS
    context_ptr->picture_control_set_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_parent_control_set_pool_ptr, 0);
    context_ptr->input_cmd_fifo_ptr = svt_system_resource_get_consumer_fifo(enc_handle_ptr->input_cmd_resource_ptr, 0);
    context_ptr->resource_coordination_results_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->resource_coordination_results_resource_ptr, 0);
    context_ptr->scs_instance                = enc_handle_ptr->scs_instance;
    context_ptr->scs_active                  = NULL;
    context_ptr->scs_empty_fifo_ptr          = svt_system_resource_get_producer_fifo(enc_handle_ptr->scs_pool_ptr, 0);
    context_ptr->app_callback_ptr            = enc_handle_ptr->app_callback_ptr;
    context_ptr->picture_number              = 0;
    context_ptr->prev_pcs_wrapper_ptr        = NULL;
    context_ptr->average_enc_mod             = 0;
    context_ptr->prev_enc_mod                = 0;
    context_ptr->prev_enc_mode_delta         = 0;
    context_ptr->cur_speed                   = 0; // speed x 1000
    context_ptr->previous_mode_change_buffer = 0;
    context_ptr->first_in_pic_arrived_time_seconds  = 0;
    context_ptr->first_in_pic_arrived_timeu_seconds = 0;
    context_ptr->previous_frame_in_check1           = 0;
    context_ptr->previous_frame_in_check2           = 0;
    context_ptr->previous_frame_in_check3           = 0;
    context_ptr->previous_mode_change_frame_in      = 0;
    context_ptr->prevs_time_seconds                 = 0;
    context_ptr->prevs_timeu_seconds                = 0;
    context_ptr->prev_frame_out                     = 0;
    context_ptr->start_flag                         = false;

    context_ptr->previous_buffer_check1 = 0;
    context_ptr->prev_change_cond       = 0;

    context_ptr->seq_param_change = 0;
    context_ptr->video_res_change = 0;
    return SVT_ErrorNone;
}

//******************************************************************************//
// Modify the Enc mode based on the buffer Status
// Inputs: TargetSpeed, Status of the SCbuffer
// Output: EncMod
//******************************************************************************//
void speed_buffer_control(ResourceCoordinationContext* context_ptr, PictureParentControlSet* pcs,
                          SequenceControlSet* scs) {
    uint64_t curs_time_seconds  = 0;
    uint64_t curs_time_useconds = 0;
    double   overall_duration   = 0.0;
    double   inst_duration      = 0.0;
    int8_t   encoder_mode_delta = 0;
    int64_t  input_frames_count = 0;
    int8_t   change_cond        = 0;
    int64_t  target_fps         = (60 >> 16);

    int64_t buffer_threshold_1 = SC_FRAMES_INTERVAL_T1;
    int64_t buffer_threshold_2 = SC_FRAMES_INTERVAL_T2;
    int64_t buffer_threshold_3 = MIN(target_fps * 3, SC_FRAMES_INTERVAL_T3);
    svt_block_on_mutex(scs->enc_ctx->sc_buffer_mutex);

    if (scs->enc_ctx->sc_frame_in == 0) {
        svt_av2_get_time(&context_ptr->first_in_pic_arrived_time_seconds,
                         &context_ptr->first_in_pic_arrived_timeu_seconds);
    } else if (scs->enc_ctx->sc_frame_in == SC_FRAMES_TO_IGNORE) {
        context_ptr->start_flag = true;
    }
    // Compute duration since the start of the encode and since the previous checkpoint
    svt_av2_get_time(&curs_time_seconds, &curs_time_useconds);

    overall_duration = svt_av2_compute_overall_elapsed_time_ms(context_ptr->first_in_pic_arrived_time_seconds,
                                                               context_ptr->first_in_pic_arrived_timeu_seconds,
                                                               curs_time_seconds,
                                                               curs_time_useconds);

    inst_duration = svt_av2_compute_overall_elapsed_time_ms(
        context_ptr->prevs_time_seconds, context_ptr->prevs_timeu_seconds, curs_time_seconds, curs_time_useconds);

    input_frames_count      = (int64_t)overall_duration * (60 >> 16) / 1000;
    scs->enc_ctx->sc_buffer = input_frames_count - scs->enc_ctx->sc_frame_in;

    encoder_mode_delta = 0;

    // Check every bufferTsshold1 for the changes (previous_frame_in_check1 variable)
    if ((scs->enc_ctx->sc_frame_in > context_ptr->previous_frame_in_check1 + buffer_threshold_1 &&
         scs->enc_ctx->sc_frame_in >= SC_FRAMES_TO_IGNORE)) {
        // Go to a slower mode based on the fullness and changes of the buffer
        if (scs->enc_ctx->sc_buffer < target_fps &&
            (context_ptr->prev_enc_mode_delta > -1 ||
             scs->enc_ctx->sc_frame_in > context_ptr->previous_mode_change_frame_in + target_fps * 2)) {
            if (context_ptr->previous_buffer_check1 > scs->enc_ctx->sc_buffer + buffer_threshold_1) {
                encoder_mode_delta += -1;
                change_cond = 2;
            } else if (context_ptr->previous_mode_change_buffer > buffer_threshold_1 + scs->enc_ctx->sc_buffer &&
                       scs->enc_ctx->sc_buffer < buffer_threshold_1) {
                encoder_mode_delta += -1;
                change_cond = 4;
            }
        }

        // Go to a faster mode based on the fullness and changes of the buffer
        if (scs->enc_ctx->sc_buffer > buffer_threshold_1 + context_ptr->previous_buffer_check1) {
            encoder_mode_delta += +1;
            change_cond = 1;
        } else if (scs->enc_ctx->sc_buffer > buffer_threshold_1 + context_ptr->previous_mode_change_buffer) {
            encoder_mode_delta += +1;
            change_cond = 3;
        }

        // Update the encode mode based on the fullness of the buffer
        // If previous ChangeCond was the same, double the threshold2
        if (scs->enc_ctx->sc_buffer > buffer_threshold_3 &&
            (context_ptr->prev_change_cond != 7 ||
             scs->enc_ctx->sc_frame_in > context_ptr->previous_mode_change_frame_in + buffer_threshold_2 * 2) &&
            scs->enc_ctx->sc_buffer > context_ptr->previous_mode_change_buffer) {
            encoder_mode_delta += 1;
            change_cond = 7;
        }
        encoder_mode_delta     = CLIP3(-1, 1, encoder_mode_delta);
        scs->enc_ctx->enc_mode = (EncMode)CLIP3(1, MAX_ENC_PRESET, (int8_t)scs->enc_ctx->enc_mode + encoder_mode_delta);

        // Update previous stats
        context_ptr->previous_frame_in_check1 = scs->enc_ctx->sc_frame_in;
        context_ptr->previous_buffer_check1   = scs->enc_ctx->sc_buffer;

        if (encoder_mode_delta) {
            context_ptr->previous_mode_change_buffer   = scs->enc_ctx->sc_buffer;
            context_ptr->previous_mode_change_frame_in = scs->enc_ctx->sc_frame_in;
            context_ptr->prev_enc_mode_delta           = encoder_mode_delta;
        }
    }

    // Check every buffer_threshold_2 for the changes (previous_frame_in_check2 variable)
    if ((scs->enc_ctx->sc_frame_in > context_ptr->previous_frame_in_check2 + buffer_threshold_2 &&
         scs->enc_ctx->sc_frame_in >= SC_FRAMES_TO_IGNORE)) {
        encoder_mode_delta = 0;

        // if no change in the encoder mode and buffer is low enough and level is not increasing,
        // switch to a slower encoder mode If previous ChangeCond was the same, double the
        // threshold2
        if (scs->enc_ctx->sc_frame_in > context_ptr->previous_mode_change_frame_in + buffer_threshold_2 &&
            (context_ptr->prev_change_cond != 8 ||
             scs->enc_ctx->sc_frame_in > context_ptr->previous_mode_change_frame_in + buffer_threshold_2 * 2) &&
            ((scs->enc_ctx->sc_buffer - context_ptr->previous_mode_change_buffer < (target_fps / 3)) ||
             context_ptr->previous_mode_change_buffer == 0) &&
            scs->enc_ctx->sc_buffer < buffer_threshold_3) {
            encoder_mode_delta = -1;
            change_cond        = 8;
        }

        encoder_mode_delta     = CLIP3(-1, 1, encoder_mode_delta);
        scs->enc_ctx->enc_mode = (EncMode)CLIP3(1, MAX_ENC_PRESET, (int8_t)scs->enc_ctx->enc_mode + encoder_mode_delta);

        // Update previous stats
        context_ptr->previous_frame_in_check2 = scs->enc_ctx->sc_frame_in;

        if (encoder_mode_delta) {
            context_ptr->previous_mode_change_buffer   = scs->enc_ctx->sc_buffer;
            context_ptr->previous_mode_change_frame_in = scs->enc_ctx->sc_frame_in;
            context_ptr->prev_enc_mode_delta           = encoder_mode_delta;
        }
    }
    // Check every SC_FRAMES_INTERVAL_SPEED frames for the speed calculation
    // (previous_frame_in_check3 variable)
    if (context_ptr->start_flag ||
        (scs->enc_ctx->sc_frame_in > context_ptr->previous_frame_in_check3 + SC_FRAMES_INTERVAL_SPEED &&
         scs->enc_ctx->sc_frame_in >= SC_FRAMES_TO_IGNORE)) {
        if (context_ptr->start_flag) {
            context_ptr->cur_speed = (uint64_t)(scs->enc_ctx->sc_frame_out - 0) * 1000 / (uint64_t)(overall_duration);
        } else {
            if (inst_duration != 0) {
                context_ptr->cur_speed = (uint64_t)(scs->enc_ctx->sc_frame_out - context_ptr->prev_frame_out) * 1000 /
                    (uint64_t)(inst_duration);
            }
        }
        context_ptr->start_flag = false;

        // Update previous stats
        context_ptr->previous_frame_in_check3 = scs->enc_ctx->sc_frame_in;
        context_ptr->prevs_time_seconds       = curs_time_seconds;
        context_ptr->prevs_timeu_seconds      = curs_time_useconds;
        context_ptr->prev_frame_out           = scs->enc_ctx->sc_frame_out;
    } else if (scs->enc_ctx->sc_frame_in < SC_FRAMES_TO_IGNORE && (overall_duration != 0)) {
        context_ptr->cur_speed = (uint64_t)(scs->enc_ctx->sc_frame_out - 0) * 1000 / (uint64_t)(overall_duration);
    }
    if (change_cond) {
        context_ptr->prev_change_cond = change_cond;
    }
    scs->enc_ctx->sc_frame_in++;
    if (scs->enc_ctx->sc_frame_in >= SC_FRAMES_TO_IGNORE) {
        context_ptr->average_enc_mod += scs->enc_ctx->enc_mode;
    } else {
        context_ptr->average_enc_mod = 0;
    }
    // Set the encoder level
    pcs->enc_mode = scs->enc_ctx->enc_mode;

    svt_release_mutex(scs->enc_ctx->sc_buffer_mutex);
    context_ptr->prev_enc_mod = scs->enc_ctx->enc_mode;
}

// Film grain (assigning the random-seed)
static void assign_film_grain_random_seed(PictureParentControlSet* pcs) {
    uint16_t* fgn_random_seed_ptr              = &pcs->scs->film_grain_random_seed;
    pcs->frm_hdr.film_grain_params.random_seed = *fgn_random_seed_ptr;
    *fgn_random_seed_ptr += 3381; // Changing random seed for film grain
    if (!(*fgn_random_seed_ptr)) { // Random seed should not be zero
        *fgn_random_seed_ptr += 7391;
    }
}

static uint8_t get_delta_q_res(int32_t qindex, bool enable_variance_boost) {
    uint8_t res = DEFAULT_DELTA_Q_RES;

    if (enable_variance_boost) {
        assert(qindex >= 0);
        // use the sequence q-index value to determine delta_q_res
        // determine delta_q_res based on qindex
        // delta q overhead becomes proportionally bigger the higher the qindex,
        // and qstep jumps between qindexes become bigger the lower the qindex
        // so dynamically increase delta_q_res granularity as qindex decreases
        if (qindex >= 160) {
            res = 8;
        } else if (qindex >= 120) {
            res = 4;
        } else if (qindex >= 80) {
            res = 2;
        } else {
            res = DEFAULT_DELTA_Q_RES;
        }
    }

    return res;
}

// Port of avm's av2_set_downsample_filter_options (av2/encoder/encoder.c) and its LOCAL
// helpers, kept under their avm names: per-filter source-domain CfL SAD sweep, argmin wins.
// SELECT_CFL_DS_FILTER: 0/1/2 = forced filter, 3 = auto (avm's default).
#define SELECT_CFL_DS_FILTER 3

// encoder.c's variant, not cfl.c's: the last arg is a pixel COUNT and the average is written back into src.
static void subtract_average_c(uint16_t* src, int16_t* dst, int width, int height, int round_offset, int num_pel) {
    int             sum   = round_offset;
    const uint16_t* recon = src;
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            sum += recon[i];
        }
        recon += CFL_BUF_LINE;
    }
    const int avg = sum / num_pel;
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            dst[i] = (int16_t)(src[i] - avg);
            src[i] = (uint16_t)avg;
        }
        src += CFL_BUF_LINE;
        dst += CFL_BUF_LINE;
    }
}

static int64_t compute_sad(const uint16_t* src, const uint16_t* src2, int width, int height, int round_offset,
                           int src2_stride) {
    int sad = round_offset;
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            sad += abs(src[i] - src2[i]);
        }
        src += CFL_BUF_LINE;
        src2 += src2_stride;
    }
    return sad;
}

static void av2_cfl_predict_hbd_pre_analysis(const int16_t* ac_buf_q3, uint16_t* dst, int dst_stride, int alpha_q3,
                                             int bit_depth, int width, int height) {
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            dst[i] = clip_pixel_highbd(get_scaled_luma_q0(alpha_q3, ac_buf_q3[i]) + dst[i], bit_depth);
        }
        dst += dst_stride;
        ac_buf_q3 += CFL_BUF_LINE;
    }
}

static void av2_cfl_predict_hbd_dc(const uint16_t* src, uint16_t* dst, int src_stride, int width, int height) {
    int             dc_val = 0;
    const uint16_t* chroma = src;
    for (int i = 0; i < width; ++i) {
        dc_val += src[i];
    }

    chroma += src_stride;
    for (int j = 0; j < height; ++j) {
        dc_val += chroma[-1];
        chroma += src_stride;
    }

    dc_val = dc_val / (width + height);
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            dst[i] = (uint16_t)dc_val;
        }
        dst += CFL_BUF_LINE;
    }
}

// Local copy shadowing cfl.c's file-static box kernel, exactly as avm encoder.c does.
static void cfl_luma_subsampling_420_hbd_c(const uint16_t* input, int input_stride, uint16_t* output_q3, int width,
                                           int height) {
    for (int j = 0; j < height; j += 2) {
        for (int i = 0; i < width; i += 2) {
            const int bot     = i + input_stride;
            output_q3[i >> 1] = (uint16_t)((input[i] + input[i + 1] + input[bot] + input[bot + 1]) << 1);
        }
        input += input_stride << 1;
        output_q3 += CFL_BUF_LINE;
    }
}

static uint8_t av2_set_downsample_filter_options(PictureParentControlSet* pcs) {
    const int sub_x = pcs->scs->subsampling_x;
    const int sub_y = pcs->scs->subsampling_y;
    // 4:4:4 does not downsample the luma: the index is still signaled, as 0
    if (!sub_x && !sub_y) {
        return 0;
    }
    if (SELECT_CFL_DS_FILTER < 3) {
        return (uint8_t)SELECT_CFL_DS_FILTER;
    }
    PictureBufferDesc* src_pic = pcs->enhanced_pic;
    if (!src_pic || !src_pic->u_buffer) {
        return 0;
    }
    const int width  = (int)src_pic->width;
    const int height = (int)src_pic->height;
    const int chroma_width  = width >> sub_x;
    const int chroma_height = height >> sub_y;
    const int bd            = (int)pcs->scs->static_config.encoder_bit_depth;
    const int blk_w = 16, blk_h = 16;
    if (width < blk_w + 4 || height < blk_h + 4) {
        return 0;
    }

    // Widen the source planes + block scratch (single allocation, freed below).
    const size_t y_sz  = (size_t)width * height;
    const size_t c_sz  = (size_t)chroma_width * chroma_height;
    const size_t sq_sz = (size_t)CFL_BUF_SQUARE;
    uint16_t*    y16;
    SVT_NO_THROW_MALLOC(y16, (y_sz + 2 * c_sz + 2 * sq_sz) * sizeof(uint16_t) + sq_sz * sizeof(int16_t));
    if (!y16) {
        return 0;
    }
    uint16_t* u16          = y16 + y_sz;
    uint16_t* v16          = u16 + c_sz;
    uint16_t* recon_buf_q3 = v16 + c_sz;
    uint16_t* dc_buf_q3    = recon_buf_q3 + sq_sz;
    int16_t*  ac_buf_q3    = (int16_t*)(dc_buf_q3 + sq_sz);
    if (bd > SVT_EIGHT_BIT) {
        assert(!(width & 7) && !(height & 7));
        svt_aom_compressed_pack_sb(src_pic->y_buffer,
                                   src_pic->y_stride,
                                   src_pic->y_buffer_bit_inc,
                                   src_pic->y_stride / 4,
                                   y16,
                                   width,
                                   width,
                                   height);
        svt_aom_compressed_pack_sb(src_pic->u_buffer,
                                   src_pic->u_stride,
                                   src_pic->u_buffer_bit_inc,
                                   src_pic->u_stride / 4,
                                   u16,
                                   chroma_width,
                                   chroma_width,
                                   chroma_height);
        svt_aom_compressed_pack_sb(src_pic->v_buffer,
                                   src_pic->v_stride,
                                   src_pic->v_buffer_bit_inc,
                                   src_pic->v_stride / 4,
                                   v16,
                                   chroma_width,
                                   chroma_width,
                                   chroma_height);
    } else {
        for (int r = 0; r < height; ++r) {
            for (int c = 0; c < width; ++c) {
                y16[r * width + c] = src_pic->y_buffer[r * src_pic->y_stride + c];
            }
        }
        for (int r = 0; r < chroma_height; ++r) {
            for (int c = 0; c < chroma_width; ++c) {
                u16[r * chroma_width + c] = src_pic->u_buffer[r * src_pic->u_stride + c];
                v16[r * chroma_width + c] = src_pic->v_buffer[r * src_pic->v_stride + c];
            }
        }
    }

    int64_t cost[3] = {0, 0, 0};
    for (int filter_type = 0; filter_type < 3; ++filter_type) {
        for (int comp = 0; comp < 2; ++comp) {
            for (int r = 2; r + blk_h <= height - 2; r += blk_h) {
                for (int c = 2; c + blk_w <= width - 2; c += blk_w) {
                    const uint16_t* this_src        = y16 + r * width + c;
                    const uint16_t* this_src_chroma = (comp ? v16 : u16) + (r >> sub_y) * chroma_width + (c >> sub_x);
                    int             alpha           = 0;
                    if (sub_x && !sub_y) {
                        cfl_adaptive_luma_subsampling_422_hbd_c(
                            this_src, width, recon_buf_q3, blk_w, blk_h, filter_type);
                    } else if (filter_type == 1) {
                        cfl_luma_subsampling_420_hbd_121_c(this_src, width, recon_buf_q3, blk_w, blk_h);
                    } else if (filter_type == 2) {
                        cfl_luma_subsampling_420_hbd_colocated_c(this_src, width, recon_buf_q3, blk_w, blk_h);
                    } else {
                        cfl_luma_subsampling_420_hbd_c(this_src, width, recon_buf_q3, blk_w, blk_h);
                    }
                    cfl_derive_block_implicit_scaling_factor(recon_buf_q3,
                                                             this_src_chroma,
                                                             blk_w >> sub_x,
                                                             blk_h >> sub_y,
                                                             CFL_BUF_LINE,
                                                             chroma_width,
                                                             &alpha);
                    subtract_average_c(recon_buf_q3,
                                       ac_buf_q3,
                                       blk_w >> sub_x,
                                       blk_h >> sub_y,
                                       4,
                                       (blk_w >> sub_x) * (blk_h >> sub_y));
                    av2_cfl_predict_hbd_dc(
                        this_src_chroma - chroma_width, dc_buf_q3, chroma_width, blk_w >> sub_x, blk_h >> sub_y);
                    av2_cfl_predict_hbd_pre_analysis(
                        ac_buf_q3, dc_buf_q3, CFL_BUF_LINE, alpha, bd, blk_w >> sub_x, blk_h >> sub_y);
                    cost[filter_type] += compute_sad(
                        dc_buf_q3, this_src_chroma, blk_w >> 1, blk_h >> 1, 2, chroma_width);
                }
            }
        }
    }
    SVT_FREE(y16);

    uint8_t best     = 0;
    int64_t min_cost = INT64_MAX;
    for (int i = 0; i < 3; ++i) {
        if (cost[i] < min_cost) {
            min_cost = cost[i];
            best     = (uint8_t)i;
        }
    }
    return best;
}

void av2_fill_sequence_header_defaults(SequenceHeader* p, SequenceControlSet* scs) {
    memset(p, 0, sizeof(*p));

    p->seq_profile_idc            = (BITSTREAM_PROFILE)scs->static_config.profile;
    p->single_picture_header_flag = 0;

    p->bit_depth     = (int)scs->static_config.encoder_bit_depth;
    p->subsampling_x = scs->subsampling_x;
    p->subsampling_y = scs->subsampling_y;
    //p->num_bits_width                          = 8;
    //p->num_bits_height                         = 8;
    p->max_frame_width  = (int)scs->seq_header.max_frame_width;
    p->max_frame_height = (int)scs->seq_header.max_frame_height;
    p->num_bits_width   = (p->max_frame_width > 1) ? get_msb(p->max_frame_width - 1) + 1 : 1;
    p->num_bits_height  = (p->max_frame_height > 1) ? get_msb(p->max_frame_height - 1) + 1 : 1;
    assert(p->num_bits_width <= 16);
    assert(p->num_bits_height <= 16);
    p->sb_size                                 = scs->super_block_size == 256 ? BLOCK_256X256
        : scs->super_block_size == 128                                        ? BLOCK_128X128
                                                                              : BLOCK_64X64;
    p->mib_size                                = mi_size_wide[p->sb_size];
    p->mib_size_log2                           = mi_size_wide_log2[p->sb_size];
    // The lowest level whose Annex A limits the stream meets (picture size, MaxHSize/MaxVSize, sample and frame header
    // rates, the tile limits of the one tile per frame, the DPB size): the multi-view level selection with one view. Its
    // DPB check keeps one slot more than the given number, for a frame that uses global IntraBC, which the decoder counts
    // unless it is a closed-loop key frame of a single-layer stream (av2_get_max_level_ref_frames() in AVM level.c): the
    // 8 reference slots are 7 + 1 without such frames. A multi-view stream signals the level of its views (below).
    p->seq_max_level_idx = (AV2_LEVEL)svt_multiview_select_level(p->max_frame_width,
                                                                 p->max_frame_height,
                                                                 scs->frame_rate,
                                                                 1,
                                                                 svt_aom_global_intrabc_on_intra_only(scs) ? 8 : 7,
                                                                 scs->super_block_size);
    p->ref_frames                              = 8;
    p->ref_frames_log2                         = 3;
    p->order_hint_info.order_hint_bits_minus_1 = 6;
    p->monotonic_output_order_flag             = 0;
    p->enable_drl_reorder                      = (uint8_t)DRL_REORDER_ALWAYS; /* 2 */
    p->def_max_drl_bits = scs->allintra ? svt_aom_get_max_drl_bits_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc        ? svt_aom_get_max_drl_bits_rtc(scs->static_config.enc_mode)
                                        : svt_aom_get_max_drl_bits_default(scs->static_config.enc_mode);
    p->def_max_bvp_drl_bits                    = 3;
    const uint8_t seq_amvd_level  = scs->allintra ? svt_aom_get_amvd_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc                  ? svt_aom_get_amvd_level_rtc(scs->static_config.enc_mode)
                                                  : svt_aom_get_amvd_level_default(scs->static_config.enc_mode);
    p->enable_adaptive_mvd        = !p->single_picture_header_flag && seq_amvd_level;
    const uint8_t seq_jmvd_level  = scs->allintra ? svt_aom_get_jmvd_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc
        ? svt_aom_get_jmvd_level_rtc(scs->static_config.enc_mode)
        : svt_aom_get_jmvd_level_default(scs->static_config.enc_mode, 1, scs->input_resolution);
    p->enable_joint_mvd           = seq_jmvd_level ? 1 : 0;
    p->force_screen_content_tools = 2; /* adaptive */
    p->force_integer_mv           = 2; /* adaptive */
    //p->seq_seg_info_present_flag                = 1;
    p->enable_intra_edge_filter = 1;
    if (svt_aom_get_cfl_level_default(scs->static_config.enc_mode)) {
        p->enable_cfl_intra = 1;
    } else {
        p->enable_cfl_intra = 0;
    }
    if (svt_aom_get_mhccp_level_default(scs->static_config.enc_mode)) {
        p->enable_mhccp = 1;
    } else {
        p->enable_mhccp = 0;
    }
    // CfL luma ds filter (0=box, 1=121, 2=colocated), auto-decided once and cached on scs
    // so every seq_params copy and the header OBU agree; force via SELECT_CFL_DS_FILTER.
    p->cfl_ds_filter_index = scs->cfl_ds_filter_decided ? scs->cfl_ds_filter_index_auto : 0;
    p->enable_cdef         = (uint8_t)(scs->seq_header.cdef_level != 0);
    p->enable_restoration  = scs->seq_header.enable_restoration;
    const uint8_t seq_gdf_level         = scs->allintra ? svt_aom_get_gdf_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc                        ? svt_aom_get_gdf_level_rtc(scs->static_config.enc_mode)
                                                        : svt_aom_get_gdf_level_default(scs->static_config.enc_mode);
    p->enable_gdf                       = svt_aom_get_gdf_level_from_config(seq_gdf_level,
                                                                            (int8_t)scs->static_config.enable_gdf,
                                                                            scs->static_config.fast_decode,
                                                                            scs->input_resolution) != 0;
    p->lr_tools_disable_mask[0]         = 0;
    p->lr_tools_disable_mask[1]         = DEF_UV_LR_TOOLS_DISABLE_MASK;
    p->enable_cdef_on_skip_txfm         = svt_aom_get_cdef_on_skip_txfm_level((EncMode)scs->static_config.enc_mode,
                                                                              scs->static_config.fast_decode,
                                                                              scs->input_resolution)
        ? (uint8_t)CDEF_ON_SKIP_TXFM_ALWAYS_ON
        : (uint8_t)CDEF_ON_SKIP_TXFM_DISABLED;
    p->df_par_bits_minus2               = 1;
    p->equal_ac_dc_q                    = 1;
    p->enable_short_refresh_frame_flags = scs->static_config.pred_structure == RANDOM_ACCESS && !scs->use_flat_ipp &&
        !scs->allintra && scs->static_config.intra_refresh_type == SVT_AV2_KF_REFRESH;
    p->enable_explicit_ref_frame_map    = 1;
    p->number_of_bits_for_lt_frame_id   = 3;
    /* SIMPLE_TRANSLATION must be set to pass the assert in
     * write_sequence_inter_group_tool_flags. AVM signals WARP_NEWMV through
     * the warp-mode path gated by WARP_DELTA, so keep both WARP_CAUSAL and
     * WARP_DELTA enabled when the port wants warped-newmv support. */
    p->seq_enabled_motion_modes = (1 << SIMPLE_TRANSLATION);
    const uint8_t seq_wm_level  = (scs->allintra || scs->static_config.rtc)
        ? 0
        : svt_aom_get_wm_level_default((EncMode)scs->static_config.enc_mode,
                                       1,
                                       1,
                                       scs->static_config.screen_content_mode != 0,
                                       scs->static_config.qp,
                                       scs->static_config.encoder_bit_depth,
                                       scs->seq_qp_mod);
    if (seq_wm_level) {
        p->seq_enabled_motion_modes |= (1 << WARP_CAUSAL) | (1 << WARP_DELTA) | (1 << WARP_EXTEND);
        p->enable_six_param_warp_delta         = 1;
        p->seq_frame_motion_modes_present_flag = 0;
    } else {
        p->enable_six_param_warp_delta         = 0;
        p->seq_frame_motion_modes_present_flag = 0;
    }
    const uint8_t seq_ii_level = (scs->allintra || scs->static_config.rtc)
        ? 0
        : svt_aom_get_inter_intra_level(
              (EncMode)scs->static_config.enc_mode, scs->static_config.screen_content_mode != 0, 1);
    if (seq_ii_level) {
        p->seq_enabled_motion_modes |= (1 << INTERINTRA);
    }
    uint8_t gm_level        = svt_aom_get_gm_core_level(scs->static_config.enc_mode);
    p->enable_global_motion = !p->single_picture_header_flag && gm_level;
    // The TX partition set is only signalled with TXS on; use the reduced set otherwise
    const uint8_t seq_txs_level = scs->allintra
        ? svt_aom_get_txs_level_allintra(
              scs->static_config.enc_mode, scs->static_config.qp, scs->static_config.encoder_bit_depth, scs->seq_qp_mod)
        : scs->static_config.rtc ? svt_aom_get_txs_level_rtc(scs->static_config.enc_mode)
                                 : svt_aom_get_txs_level_default(scs->static_config.enc_mode,
                                                                 1,
                                                                 1,
                                                                 scs->static_config.qp,
                                                                 scs->static_config.qp,
                                                                 scs->static_config.encoder_bit_depth,
                                                                 scs->seq_qp_mod,
                                                                 0);
    p->reduced_tx_part_set      = seq_txs_level ? false : true;
#if USE_FIXED_PTX_STX
    p->enable_ist       = 1;
    p->enable_inter_ist = 1;
#else
    p->enable_ist       = 0;
    p->enable_inter_ist = 0;
#endif
    const uint8_t seq_intra_dip_level = scs->allintra
        ? svt_aom_get_intra_dip_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc ? svt_aom_get_intra_dip_level_rtc(scs->static_config.enc_mode)
                                 : svt_aom_get_intra_dip_level_default(scs->static_config.enc_mode);
    p->enable_intra_dip               = seq_intra_dip_level ? 1 : 0;
    const uint8_t seq_fsc_level       = scs->allintra ? svt_aom_get_fsc_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc                      ? svt_aom_get_fsc_level_rtc(scs->static_config.enc_mode)
                                                      : svt_aom_get_fsc_level_default(scs->static_config.enc_mode);
    // enable_idtx_intra signals fsc_mode (IDTX-only intra luma); enable_fsc selects the FSC residual coder. The decoder
    // infers enable_idtx_intra=1 when enable_fsc=1 (AVM encoder.c / decodeframe.c).
    p->enable_idtx_intra              = seq_fsc_level ? 1 : 0;
    p->enable_fsc                     = p->enable_idtx_intra;
    const uint8_t seq_flex_mv_level   = scs->allintra ? svt_aom_get_flex_mv_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc
        ? svt_aom_get_flex_mv_level_rtc(scs->static_config.enc_mode)
        : svt_aom_get_flex_mv_level_default(scs->static_config.enc_mode, scs->input_resolution);
    p->enable_flex_mvres              = !p->single_picture_header_flag && seq_flex_mv_level;
    p->enable_inter_ddt               = !p->single_picture_header_flag;

    const uint8_t seq_cctx_level = scs->allintra ? svt_aom_get_cctx_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc                 ? svt_aom_get_cctx_level_rtc(scs->static_config.enc_mode)
                                                 : svt_aom_get_cctx_level_default(scs->static_config.enc_mode, 1);
    p->enable_cctx               = !p->monochrome && seq_cctx_level;

    // TCQ: enable 8-state trellis coded quantization (SVT-AV2 always uses TCQ_8ST;
    // lossless is not implemented and per-frame adaptive TCQ is not ported).
    p->enable_tcq = TCQ_8ST;
    // All-intra presets 8 and 9 turn RDOQ off on some pictures, and TCQ only runs with RDOQ: TCQ_8ST, which has no
    // per-frame flag, would make the decoder dequantize those pictures with TCQ, so TCQ is off at these presets
    if (scs->allintra && scs->static_config.enc_mode >= ENC_M8) {
        p->enable_tcq = TCQ_DISABLE;
    }
    // single_picture_header_flag would also force TCQ_8ST in AVM — not needed here.

    // Parity hiding and TCQ_8ST are mutually exclusive in AVM:
    //   if (enable_tcq == TCQ_DISABLE || enable_tcq >= TCQ_8ST_FR) -> PH on
    //   else (== TCQ_8ST, fixed per-frame)                         -> PH off
#if USE_AV2_PH
    if (p->enable_tcq == TCQ_DISABLE || p->enable_tcq >= TCQ_8ST_FR) {
        p->enable_parity_hiding = 1;
    } else {
        p->enable_parity_hiding = 0;
    }
#endif

    p->enable_avg_cdf = svt_aom_get_avg_cdf_level((EncMode)scs->static_config.enc_mode);
    p->avg_cdf_type   = 0;
    if (p->single_picture_header_flag) {
        p->enable_avg_cdf = 1;
        p->avg_cdf_type   = 1;
    }

    p->enable_ibp                           = 1;
    p->order_hint_info.enable_ref_frame_mvs = 1;
    p->enable_mv_traj                       = svt_aom_get_mv_traj_level(
        (EncMode)scs->static_config.enc_mode, scs->static_config.fast_decode, scs->input_resolution);
    const uint8_t seq_cwp_level = scs->allintra ? svt_aom_get_cwp_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc
        ? svt_aom_get_cwp_level_rtc(scs->static_config.enc_mode)
        : svt_aom_get_cwp_level_default(
              scs->static_config.enc_mode,
              scs->static_config.screen_content_mode == 1 ||
                  (scs->static_config.screen_content_mode != 0 && scs->static_config.enc_mode <= ENC_M3));
    p->enable_cwp                           = seq_cwp_level ? 1 : 0;
    p->enable_imp_msk_bld                   = svt_aom_get_imp_msk_bld_level((EncMode)scs->static_config.enc_mode);
    const uint8_t seq_compound_level        = get_inter_compound_level(scs->static_config.enc_mode,
                                                                       scs->static_config.screen_content_mode != 0);
    p->enable_masked_compound               = seq_compound_level ? 1 : 0;
    p->num_same_ref_compound                = p->single_picture_header_flag || scs->allintra || scs->static_config.rtc
        ? 0
        : svt_aom_get_num_same_ref_compound(seq_compound_level);
    // TODO: Set enable_ccso from get_ccso_level function
    const uint8_t seq_ccso_level = scs->allintra ? svt_aom_get_ccso_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc                 ? svt_aom_get_ccso_level_rtc(scs->static_config.enc_mode)
                                                 : svt_aom_get_ccso_level_default(scs->static_config.enc_mode, 1);
    p->enable_ccso               = seq_ccso_level ? 1 : 0;
    p->ccso_unit_matches_sb_size = 0; // Set to use default unit size
    const uint8_t seq_mrls_level = svt_aom_get_mrls_level_default(scs->static_config.enc_mode);
    p->enable_mrls               = seq_mrls_level ? 1 : 0;
    int part_level               = scs->allintra ? get_partition_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc ? get_partition_level_rtc(scs->static_config.enc_mode)
                                 : get_partition_level_default(scs->static_config.enc_mode, scs->input_resolution, 1);
    PartitionCtrls part_ctrls    = {0};
    set_partition_ctrls(NULL, &part_ctrls, part_level, NULL);
    p->enable_ext_partitions         = part_ctrls.enable_3way_parts ? 1 : 0;
    p->enable_uneven_4way_partitions = part_ctrls.enable_4way_parts ? 1 : 0;
    const int max_ratio              = scs->allintra || scs->static_config.rtc ? part_ctrls.max_pb_aspect_ratio
        : scs->static_config.screen_content_mode != 0 && scs->static_config.enc_mode <= ENC_M5
        ? 8
        : part_ctrls.max_pb_aspect_ratio;
    p->max_pb_aspect_ratio_log2_m1   = max_ratio == 2 ? 0 : (max_ratio == 4 ? 1 : 2);
    // Unless --scm 0, any picture can be screen content, so the sequence takes the screen content BAWP level. A
    // picture that cannot use BAWP clears the frame flag (md_config_process.c).
    const uint8_t seq_bawp_level     = scs->allintra ? svt_aom_get_bawp_level_allintra(scs->static_config.enc_mode)
        : scs->static_config.rtc
        ? svt_aom_get_bawp_level_rtc(scs->static_config.enc_mode)
        : svt_aom_get_bawp_level_default(scs->static_config.enc_mode, scs->static_config.screen_content_mode != 0);
    p->enable_bawp                   = seq_bawp_level ? 1 : 0;

    // Number of frames a decoder must buffer before the first one is displayable, so players
    // do not start audio ahead of video after a seek. A hierarchical TU holds one frame per
    // temporal layer plus the first displayable leaf, hence hierarchical_levels + 1.
    // Capped at 10: the field is 4 bits and carries delay - 1.
    //
    // Only signalled for prediction structures that actually reorder. Low delay and all intra
    // code in display order, one frame per temporal unit, so nothing has to be buffered ahead
    // of the first displayable frame. hierarchical_levels is not the reordering depth there --
    // RTC resolves it to a non-zero value for temporal layer assignment even when the
    // structure is flat -- so deriving a delay from it would signal a latency that is not real.
    if (!p->single_picture_header_flag && scs->static_config.pred_structure != LOW_DELAY &&
        scs->static_config.pred_structure != ALL_INTRA) {
        const uint32_t display_delay               = MIN(scs->static_config.hierarchical_levels + 1, 10);
        p->seq_max_display_model_info_present_flag = 1;
        p->seq_max_initial_display_delay_minus_1   = (int)(display_delay - 1);
    }

    p->enable_tip             = scs->tip_ctrls.enabled;
    p->enable_tip_hole_fill   = scs->tip_ctrls.hole_fill;
    p->enable_refinemv        = scs->refinemv_ctrls.enabled;
    p->enable_opfl_refine     = scs->opfl_ctrls.refine;
    p->enable_tip_refinemv    = (scs->refinemv_ctrls.enabled || scs->opfl_ctrls.refine) && scs->tip_ctrls.tip_refinemv;
    p->enable_refmvbank       = scs->allintra ? 0 : svt_aom_get_refmvbank_level((EncMode)scs->static_config.enc_mode);
    p->enable_mvd_sign_derive = scs->mvd_sign_derive_ctrls.enabled;
    p->enable_sdp             = !p->monochrome && scs->sdp_ctrls.intra_sdp;
    p->enable_extended_sdp    = p->enable_sdp && !p->single_picture_header_flag && scs->sdp_ctrls.ext_sdp;

    // Multi-view: view v is embedded layer v. The profile, the level and the layer configuration record are computed
    // once by svt_multiview_init(), so that every copy of the sequence header is identical.
    if (scs->static_config.num_views > 1) {
        p->seq_profile_idc    = (BITSTREAM_PROFILE)scs->multiview.profile;
        p->seq_max_level_idx  = (AV2_LEVEL)scs->multiview.level;
        p->seq_lcr_id         = scs->multiview.lcr.local_lcr.lcr_local_id;
        p->max_mlayer_id      = scs->multiview.num_views - 1;
        p->seq_max_mlayer_cnt = scs->multiview.num_views;
        // No mlayer dependency map is signalled (mlayer_dependency_present_flag = 0): every view depends on the lower
        // views, the default map
        setup_default_embedded_layer_dependency_structure(p);
        p->ref_frames      = scs->multiview.ref_frames;
        p->ref_frames_log2 = avm_ceil_log2(p->ref_frames);
        // Random access: every view of the hierarchy is decoded before the first frame can be displayed
        if (p->seq_max_display_model_info_present_flag) {
            const uint32_t display_delay = scs->multiview.num_views * (scs->static_config.hierarchical_levels + 1);
            p->seq_max_initial_display_delay_minus_1 = (int)(display_delay - 1);
            assert(display_delay <= 16);
        }
    }
}

void av2_set_seq_tile_info(SequenceHeader* seq_params, int frame_width, int frame_height);

static void av2_fill_common_from_svt2(AV2_COMMON* cm, PictureParentControlSet* ppcs, SequenceControlSet* scs) {
    //memset(cm, 0, sizeof(*cm));

    /* Sequence-level defaults (profile, level, tool flags, order-hint…
     * max_frame_width/height are set from scs inside this call). */
    av2_fill_sequence_header_defaults(&cm->seq_params, scs);

    // ppcs->av2_cm->mi_params is set to fields allocated in the child pcs in pic_manager_process
    // (to save memory). Set the fields to 0 to avoid accidental use in the open
    // loop before they are properly assigned.
    memset(&ppcs->av2_cm->mi_params, 0, sizeof(ppcs->av2_cm->mi_params));
    cm->sb_size       = cm->seq_params.sb_size;
    cm->mib_size      = cm->seq_params.mib_size;
    cm->mib_size_log2 = cm->seq_params.mib_size_log2;
    /* Frame dimensions — set equal to seq max so frame_size_override_flag = 0 */
    cm->width  = cm->seq_params.max_frame_width;
    cm->height = cm->seq_params.max_frame_height;

    av2_setup_scale_factors_for_frame(&cm->sf_identity, cm->width, cm->height, cm->width, cm->height);

    /* Current frame */
    cm->current_frame.frame_type = KEY_FRAME;
    cm->current_frame.order_hint = 0;
    /* CLK + max_mlayer_id=0: refresh_frame_flags is implicit, not written */
    cm->current_frame.refresh_frame_flags           = (1 << cm->seq_params.ref_frames) - 1;
    cm->current_frame.long_term_id                  = 0;
    cm->current_frame.skip_mode_info.skip_mode_flag = 0;
    // Multi-view: the embedded layer of the frame is its view
    if (scs->static_config.num_views > 1) {
        cm->current_frame.mlayer_id = ppcs->view_id;
        cm->mlayer_id               = ppcs->view_id;
    }

    /* Output/display flags */
    cm->immediate_output_picture = 1;
    cm->implicit_output_picture  = 0;

    /* Multi-frame header: single stream */
    cm->cur_mfh_id = 0;

    /* Tile grid: 1×1 — populate both seq_params.tile_params (for reuse check
     * in write_tile_info) and cm->tiles (for write_tile_indices / tile data). */
    av2_set_seq_tile_info(&cm->seq_params, cm->width, cm->height);
    cm->tiles = cm->seq_params.tile_params.tile_info;

    /* Quantisation */
    cm->quant_params.base_qindex = ppcs->frm_hdr.quantization_params.base_q_idx;

    /* Feature flags — all tools off for initial port */
    // Sequence-level default; svt_aom_sig_deriv_mode_decision_config_*() sets it per picture from pcs->txs_level
    const uint8_t seq_txs_level     = scs->allintra
        ? svt_aom_get_txs_level_allintra(
              scs->static_config.enc_mode, scs->static_config.qp, scs->static_config.encoder_bit_depth, scs->seq_qp_mod)
        : scs->static_config.rtc ? svt_aom_get_txs_level_rtc(scs->static_config.enc_mode)
                                 : svt_aom_get_txs_level_default(scs->static_config.enc_mode,
                                                                 1,
                                                                 1,
                                                                 scs->static_config.qp,
                                                                 scs->static_config.qp,
                                                                 scs->static_config.encoder_bit_depth,
                                                                 scs->seq_qp_mod,
                                                                 0);
    cm->features.tx_mode            = seq_txs_level ? TX_MODE_SELECT : TX_MODE_LARGEST;
    cm->features.disable_cdf_update = 0;
    cm->features.tip_frame_mode     = 0; /* not TIP_FRAME_AS_OUTPUT */
    // As av2_encode_frame() in avm for the non-AUTO case: the frame-level type follows the sequence flag
    cm->features.opfl_refine_type = cm->seq_params.enable_opfl_refine;
    cm->features.coded_lossless   = 0;
    cm->features.all_lossless     = 0;
    cm->features.tcq_mode         = (cm->seq_params.enable_tcq == TCQ_DISABLE) ? TCQ_DISABLE : TCQ_8ST;
    // allow_parity_hiding mirrors the seq-level flag: PH is off when TCQ_8ST is active.
    cm->features.allow_parity_hiding = cm->seq_params.enable_parity_hiding;
    cm->features.enable_cwp          = cm->seq_params.enable_cwp;
    cm->features.enable_imp_msk_bld  = cm->seq_params.enable_imp_msk_bld;
    cm->features.enable_bawp         = cm->seq_params.enable_bawp;
    cm->features.reduced_tx_set_used = 0;
    // IBC signals are derived per-frame in set_intrabc_level (signal derivation); zero/default-init here.
    cm->features.allow_intrabc        = 0;
    cm->features.allow_global_intrabc = 0;
    cm->features.allow_local_intrabc  = 0;
    cm->features.max_bvp_drl_bits     = cm->seq_params.def_max_bvp_drl_bits;
    cm->features.enable_intra_bawp    = 0;
    cm->features.max_drl_bits         = cm->seq_params.def_max_drl_bits;
    cm->features.fr_mv_precision      = cm->features.most_probable_fr_mv_precision =
        MV_PRECISION_ONE_EIGHTH_PEL; //MV_PRECISION_QTR_PEL;
    cm->features.cur_frame_force_integer_mv = 0;
    cm->features.use_pb_mv_precision        = 0;
    cm->features.enabled_motion_modes       = cm->seq_params.seq_enabled_motion_modes;
    cm->features.allow_ref_frame_mvs        = cm->seq_params.order_hint_info.enable_ref_frame_mvs;
    cm->features.allow_warpmv_mode          = (cm->features.enabled_motion_modes & (1 << WARP_DELTA)) != 0;

    // Always use CDFs from prev frames. If this will be disabled for multithreading, it
    // must be set before pic_mgr_process.
    cm->features.cross_frame_context             = CROSS_FRAME_CONTEXT_FORWARD;
    cm->cdef_info.cdef_frame_enable              = 0;
    cm->cdef_info.cdef_on_skip_txfm_frame_enable = (cm->seq_params.enable_cdef_on_skip_txfm ==
                                                    CDEF_ON_SKIP_TXFM_DISABLED)
        ? 0
        : 1;

    // Reset the CCSO header state, which the CCSO search may skip setting, to discard stale values from a recycled PCS.
    cm->ccso_info.ccso_frame_flag = false;
    for (int pli = 0; pli < CCSO_NUM_COMPONENTS; pli++) {
        cm->ccso_info.ccso_enable[pli]   = false;
        cm->ccso_info.reuse_ccso[pli]    = false;
        cm->ccso_info.sb_reuse_ccso[pli] = false;
    }

    cm->delta_q_info.delta_q_present_flag = 0;
    cm->delta_q_info.delta_q_res = get_delta_q_res(scs->static_config.qp, scs->static_config.enable_variance_boost);

    cm->bridge_frame_info.is_bridge_frame = 0;
    cm->bru.enabled                       = 0;
}

static SvtErrorType reset_pcs_av1(PictureParentControlSet* pcs) {
    FrameHeader* frm_hdr     = &pcs->frm_hdr;
    Av1Common*   cm          = pcs->av1_cm;
    pcs->filt_to_unfilt_diff = (uint32_t)~0;
    pcs->gm_pp_detected      = false;
    pcs->gm_pp_enabled       = false;
    pcs->gf_interval         = 0;
    pcs->avm_gfu_boost       = 0;

    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ++ref) {
        pcs->av2_cm->global_motion[ref] = default_warp_params;
    }
    pcs->av2_cm->base_global_motion_model    = default_warp_params;
    pcs->av2_cm->base_global_motion_distance = 1;

    pcs->reference_released                     = 0;
    frm_hdr->frame_type                         = KEY_FRAME;
    frm_hdr->show_frame                         = 1;
    frm_hdr->showable_frame                     = 1; // frame can be used as show existing frame in future

    /* profile settings */
#if CONFIG_ENTROPY_STATS
    int32_t coef_cdf_category;
#endif

    // Keep the q-index of the q-file, which the resource coordination kernel set before this reset: the CRF/CQP rate
    // control takes it as is when qp_on_the_fly is set
    if (!pcs->qp_on_the_fly) {
        frm_hdr->quantization_params.base_q_idx = 124;
    }
    frm_hdr->quantization_params.delta_q_ac[PLANE_Y] = 0;
    frm_hdr->quantization_params.delta_q_dc[PLANE_Y] = pcs->scs->static_config.luma_y_dc_qindex_offset;
    frm_hdr->quantization_params.delta_q_ac[PLANE_U] = pcs->scs->static_config.chroma_u_ac_qindex_offset;
    frm_hdr->quantization_params.delta_q_dc[PLANE_U] = pcs->scs->static_config.chroma_u_dc_qindex_offset;
    frm_hdr->quantization_params.delta_q_ac[PLANE_V] = pcs->scs->static_config.chroma_v_ac_qindex_offset;
    frm_hdr->quantization_params.delta_q_dc[PLANE_V] = pcs->scs->static_config.chroma_v_dc_qindex_offset;

    // Encoder
    frm_hdr->quantization_params.using_qmatrix = pcs->scs->static_config.enable_qm;
    frm_hdr->quantization_params.qm[PLANE_Y]   = 5;
    frm_hdr->quantization_params.qm[PLANE_U]   = 5;
    frm_hdr->quantization_params.qm[PLANE_V]   = 5;

    frm_hdr->all_lossless   = 0;
    frm_hdr->coded_lossless = 0;
    if (pcs->scs->static_config.rate_control_mode == SVT_AV2_RC_MODE_CBR &&
        pcs->scs->static_config.intra_period_length != -1) {
        pcs->frame_offset = pcs->picture_number % (pcs->scs->static_config.intra_period_length + 1);
    } else {
        pcs->frame_offset = pcs->picture_number;
    }
    frm_hdr->error_resilient_mode            = 0;
    cm->tiles_info.uniform_tile_spacing_flag = 1;

    pcs->av2_cm->cdef_info.nb_cdef_strengths = 1;

    pcs->me_data_wrapper               = NULL;
    pcs->downscaled_pic_wrapper        = NULL;
    pcs->ds_pics.picture_ptr           = NULL;
    pcs->ds_pics.quarter_picture_ptr   = NULL;
    pcs->ds_pics.sixteenth_picture_ptr = NULL;

    svt_aom_atomic_set_u32(&pcs->pa_me_done, 0);

    svt_create_cond_var(&pcs->me_ready);

    SequenceControlSet* scs           = pcs->scs;
    pcs->me_segments_completion_count = 0;
    pcs->me_segments_column_count     = (uint8_t)(scs->me_segment_col_count_array);
    pcs->me_segments_row_count        = (uint8_t)(scs->me_segment_row_count_array);

    pcs->me_segments_total_count = (uint16_t)(pcs->me_segments_column_count * pcs->me_segments_row_count);
    pcs->tpl_disp_coded_sb_count = 0;

    pcs->tpl_src_data_ready  = 0;
    pcs->tf_motion_direction = -1;

    // Assign the film-grain random-seed
    assign_film_grain_random_seed(pcs);

    // Decide the sequence CfL ds filter once, before av2_fill_common_from_svt2 fills cm->seq_params.
    if (!pcs->scs->cfl_ds_filter_decided) {
        pcs->scs->cfl_ds_filter_index_auto = av2_set_downsample_filter_options(pcs);
        pcs->scs->cfl_ds_filter_decided    = 1;
    }
    av2_fill_common_from_svt2(pcs->av2_cm, pcs, pcs->scs);

    return SVT_ErrorNone;
}

/***********************************************
**** Copy the input buffer from the
**** sample application to the library buffers
************************************************/
static SvtErrorType copy_frame_buffer_overlay(SequenceControlSet* scs, uint8_t* dst, uint8_t* src) {
    SvtAv2EncConfiguration* config       = &scs->static_config;
    SvtErrorType            return_error = SVT_ErrorNone;

    PictureBufferDesc* dst_picture_ptr = (PictureBufferDesc*)dst;
    PictureBufferDesc* src_picture_ptr = (PictureBufferDesc*)src;
    bool               is_16bit_input  = config->encoder_bit_depth > SVT_EIGHT_BIT;
    const uint16_t     ss_x            = scs->subsampling_x;
    const uint16_t     ss_y            = scs->subsampling_y;

    if (!is_16bit_input) {
        uint16_t luma_stride   = dst_picture_ptr->y_stride << is_16bit_input;
        uint16_t chroma_stride = dst_picture_ptr->u_stride << is_16bit_input;
        uint16_t luma_width    = (uint16_t)(dst_picture_ptr->width - scs->max_input_pad_right) << is_16bit_input;
        uint16_t chroma_width  = (luma_width >> ss_x) << is_16bit_input;
        uint16_t luma_height   = (uint16_t)(dst_picture_ptr->height - scs->max_input_pad_bottom);

        // Y
        for (uint16_t input_row_index = 0; input_row_index < luma_height; input_row_index++) {
            svt_memcpy((dst_picture_ptr->y_buffer + luma_stride * input_row_index),
                       (src_picture_ptr->y_buffer + luma_stride * input_row_index),
                       luma_width);
        }

        // U
        for (uint16_t input_row_index = 0; input_row_index < (luma_height >> ss_y); input_row_index++) {
            svt_memcpy((dst_picture_ptr->u_buffer + chroma_stride * input_row_index),
                       (src_picture_ptr->u_buffer + chroma_stride * input_row_index),
                       chroma_width);
        }

        // V
        for (uint16_t input_row_index = 0; input_row_index < (luma_height >> ss_y); input_row_index++) {
            svt_memcpy((dst_picture_ptr->v_buffer + chroma_stride * input_row_index),
                       (src_picture_ptr->v_buffer + chroma_stride * input_row_index),
                       chroma_width);
        }
    } else { // 10bit packed
        // buffer_y and the other buffers may not point to the same memory area, so don't copy with buffer_alloc
        svt_memcpy(
            dst_picture_ptr->y_buffer - (dst_picture_ptr->border + dst_picture_ptr->border * dst_picture_ptr->y_stride),
            src_picture_ptr->y_buffer - (src_picture_ptr->border + src_picture_ptr->border * src_picture_ptr->y_stride),
            src_picture_ptr->luma_size);

        svt_memcpy(
            dst_picture_ptr->u_buffer -
                ((dst_picture_ptr->border >> ss_x) + (dst_picture_ptr->border >> ss_y) * dst_picture_ptr->u_stride),
            src_picture_ptr->u_buffer -
                ((src_picture_ptr->border >> ss_x) + (src_picture_ptr->border >> ss_y) * src_picture_ptr->u_stride),
            src_picture_ptr->chroma_size);

        svt_memcpy(
            dst_picture_ptr->v_buffer -
                ((dst_picture_ptr->border >> ss_x) + (dst_picture_ptr->border >> ss_y) * dst_picture_ptr->v_stride),
            src_picture_ptr->v_buffer -
                ((src_picture_ptr->border >> ss_x) + (src_picture_ptr->border >> ss_y) * src_picture_ptr->v_stride),
            src_picture_ptr->chroma_size);

        svt_memcpy(dst_picture_ptr->y_buffer_bit_inc -
                       ((dst_picture_ptr->border + dst_picture_ptr->border * dst_picture_ptr->y_stride_bit_inc) >> 2),
                   src_picture_ptr->y_buffer_bit_inc -
                       ((src_picture_ptr->border + src_picture_ptr->border * src_picture_ptr->y_stride_bit_inc) >> 2),
                   src_picture_ptr->luma_size >> 2);

        svt_memcpy(dst_picture_ptr->u_buffer_bit_inc -
                       (((dst_picture_ptr->border >> ss_x) +
                         (dst_picture_ptr->border >> ss_y) * dst_picture_ptr->u_stride_bit_inc) >>
                        2),
                   src_picture_ptr->u_buffer_bit_inc -
                       (((src_picture_ptr->border >> ss_x) +
                         (src_picture_ptr->border >> ss_y) * src_picture_ptr->u_stride_bit_inc) >>
                        2),
                   src_picture_ptr->chroma_size >> 2);

        svt_memcpy(dst_picture_ptr->v_buffer_bit_inc -
                       (((dst_picture_ptr->border >> ss_x) +
                         (dst_picture_ptr->border >> ss_y) * dst_picture_ptr->v_stride_bit_inc) >>
                        2),
                   src_picture_ptr->v_buffer_bit_inc -
                       (((src_picture_ptr->border >> ss_x) +
                         (src_picture_ptr->border >> ss_y) * src_picture_ptr->v_stride_bit_inc) >>
                        2),
                   src_picture_ptr->chroma_size >> 2);
    }
    return return_error;
}

/* overlay specific version of copy_input_buffer without passes specializations */
static void copy_input_buffer_overlay(SequenceControlSet* sequenceControlSet, SvtBufferHeaderType* dst,
                                      SvtBufferHeaderType* src) {
    // Copy the higher level structure
    dst->n_alloc_len  = src->n_alloc_len;
    dst->n_filled_len = src->n_filled_len;
    dst->flags        = src->flags;
    dst->pts          = src->pts;
    dst->n_tick_count = src->n_tick_count;
    dst->size         = src->size;
    dst->qp           = src->qp;
    dst->pic_type     = src->pic_type;

    // Copy the metadata array
    if (svt_aom_copy_metadata_buffer(dst, src->metadata) != SVT_ErrorNone) {
        dst->metadata = NULL;
    }

    // Copy the picture buffer
    if (src->p_buffer != NULL) {
        copy_frame_buffer_overlay(sequenceControlSet, dst->p_buffer, src->p_buffer);
    }
}

/******************************************************
 * Read Stat from File
 ******************************************************/
void svt_aom_read_stat(SequenceControlSet* scs) {
    EncodeContext* enc_ctx = scs->enc_ctx;

    enc_ctx->rc_stats_buffer = scs->static_config.rc_stats_buffer;
}

void svt_aom_setup_two_pass(SequenceControlSet* scs) {
    EncodeContext* enc_ctx     = scs->enc_ctx;
    scs->twopass.passes        = scs->passes;
    scs->twopass.stats_buf_ctx = &enc_ctx->stats_buf_context;
    scs->twopass.stats_in      = scs->twopass.stats_buf_ctx->stats_in_start;
    if (scs->static_config.pass == ENC_SECOND_PASS) {
        const size_t packet_sz = sizeof(FIRSTPASS_STATS);
        const int    packets   = (int)(enc_ctx->rc_stats_buffer.sz / packet_sz);

        if (!scs->lap_rc) {
            /*Re-initialize to stats buffer, populated by application in the case of
             * two pass*/
            scs->twopass.stats_buf_ctx->stats_in_start     = enc_ctx->rc_stats_buffer.buf;
            scs->twopass.stats_in                          = scs->twopass.stats_buf_ctx->stats_in_start;
            scs->twopass.stats_buf_ctx->stats_in_end_write = &scs->twopass.stats_buf_ctx->stats_in_start[packets - 1];
            scs->twopass.stats_buf_ctx->stats_in_end       = &scs->twopass.stats_buf_ctx->stats_in_start[packets - 1];
            svt_av2_init_second_pass(scs);
            //less than 200 frames or gop_constraint_rc, used in VBR and set in multipass encode
            scs->is_short_clip = scs->twopass.stats_buf_ctx->total_stats->count < 200 ? 1 : scs->is_short_clip;
        }
    } else if (scs->lap_rc) {
        svt_av2_init_single_pass_lap(scs);
    } else if (scs->static_config.pass == ENC_FIRST_PASS) {
        svt_aom_set_rc_param(scs);
    }
}

static void retrieve_resize_event(SequenceControlSet* scs, uint64_t pic_num, bool* rc_reset_flag) {
    if (scs->static_config.resize_mode != RESIZE_RANDOM_ACCESS) {
        return;
    }
    const SvtAv2FrameScaleEvts* events = &scs->static_config.frame_scale_evts;
    for (uint32_t i = 0; i < events->evt_num; i++) {
        if (!events->start_frame_nums || pic_num != events->start_frame_nums[i]) {
            continue;
        }
        SvtRefFrameScale* target_evt = &scs->enc_ctx->resize_evt;
        // update scaling event for future pictures
        target_evt->scale_mode     = RESIZE_FIXED;
        target_evt->scale_denom    = events->resize_denoms ? events->resize_denoms[i] : 8;
        target_evt->scale_kf_denom = events->resize_kf_denoms ? events->resize_kf_denoms[i] : 8;
        // set reset flag of rate control
        *rc_reset_flag = true;
    }
}

/**************************************
* buffer_update_needed: check if updating the buffer needed based on the current width and height and the scs settings
**************************************/
bool buffer_update_needed(SvtBufferHeaderType* input_buffer, struct SequenceControlSet* scs) {
    uint32_t max_width = !(scs->max_input_luma_width % 8) ? scs->max_input_luma_width
                                                          : scs->max_input_luma_width + (scs->max_input_luma_width % 8);

    uint32_t max_height = !(scs->max_input_luma_height % 8)
        ? scs->max_input_luma_height
        : scs->max_input_luma_height + (scs->max_input_luma_height % 8);
    if (((PictureBufferDesc*)(input_buffer->p_buffer))->max_width != max_width ||
        ((PictureBufferDesc*)(input_buffer->p_buffer))->max_height != max_height) {
        return true;
    } else {
        return false;
    }
}

/**************************************
* svt_overlay_buffer_header_update: update the parameters in overlay_buffer_header for changing the resolution on the fly
**************************************/
static SvtErrorType svt_overlay_buffer_header_update(SvtBufferHeaderType* input_buffer, SequenceControlSet* scs,
                                                     bool noy8b) {
    PictureBufferDescInitData input_pic_buf_desc_init_data;
    SvtAv2EncConfiguration*   config   = &scs->static_config;
    uint8_t                   is_16bit = config->encoder_bit_depth > 8 ? 1 : 0;

    input_pic_buf_desc_init_data.max_width = !(scs->max_input_luma_width % 8)
        ? scs->max_input_luma_width
        : scs->max_input_luma_width + (scs->max_input_luma_width % 8);

    input_pic_buf_desc_init_data.max_height = !(scs->max_input_luma_height % 8)
        ? scs->max_input_luma_height
        : scs->max_input_luma_height + (scs->max_input_luma_height % 8);

    input_pic_buf_desc_init_data.bit_depth    = (SvtBitDepth)config->encoder_bit_depth;
    input_pic_buf_desc_init_data.color_format = (SvtColorFormat)config->encoder_color_format;

    input_pic_buf_desc_init_data.border = scs->border;

    input_pic_buf_desc_init_data.split_mode = is_16bit ? true : false;

    input_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;

    // Enhanced Picture Buffer
    if (!noy8b) {
        svt_picture_buffer_desc_update((PictureBufferDesc*)input_buffer->p_buffer, (Ptr)&input_pic_buf_desc_init_data);
    } else {
        svt_picture_buffer_desc_noy8b_update((PictureBufferDesc*)input_buffer->p_buffer,
                                             (Ptr)&input_pic_buf_desc_init_data);
    }

    return SVT_ErrorNone;
}

/***********************************************************************
* update_new_param: Update the parameters based on the on the fly changes
************************************************************************/
static void update_new_param(SequenceControlSet* scs, int8_t enc_mode) {
    uint16_t subsampling_x = scs->subsampling_x;
    uint16_t subsampling_y = scs->subsampling_y;
    // Update picture width, and picture height
    if (scs->max_input_luma_width % MIN_BLOCK_SIZE) {
        scs->max_input_pad_right  = MIN_BLOCK_SIZE - (scs->max_input_luma_width % MIN_BLOCK_SIZE);
        scs->max_input_luma_width = scs->max_input_luma_width + scs->max_input_pad_right;
    } else {
        scs->max_input_pad_right = 0;
    }

    if (scs->max_input_luma_height % MIN_BLOCK_SIZE) {
        scs->max_input_pad_bottom  = MIN_BLOCK_SIZE - (scs->max_input_luma_height % MIN_BLOCK_SIZE);
        scs->max_input_luma_height = scs->max_input_luma_height + scs->max_input_pad_bottom;
    } else {
        scs->max_input_pad_bottom = 0;
    }
    scs->chroma_width                = scs->max_input_luma_width >> subsampling_x;
    scs->chroma_height               = scs->max_input_luma_height >> subsampling_y;
    scs->static_config.source_width  = scs->max_input_luma_width;
    scs->static_config.source_height = scs->max_input_luma_height;
    scs->seq_header.max_frame_width  = scs->static_config.forced_max_frame_width > 0
        ? scs->static_config.forced_max_frame_width
        : scs->static_config.sframe_dist > 0 || scs->static_config.sframe_posi.sframe_posis ? 16384
                                                                                            : scs->max_input_luma_width;
    scs->seq_header.max_frame_height = scs->static_config.forced_max_frame_height > 0
        ? scs->static_config.forced_max_frame_height
        : scs->static_config.sframe_dist > 0 || scs->static_config.sframe_posi.sframe_posis
        ? 8704
        : scs->max_input_luma_height;

    svt_aom_derive_input_resolution(&scs->input_resolution, scs->max_input_luma_width * scs->max_input_luma_height);

    svt_aom_set_mfmv_config(scs, enc_mode);

    // Update the number of segments based on the new resolution
    set_segments_numbers(scs);
}

// Update the input picture definitions: resolution of the sequence
static void update_input_pic_def(ResourceCoordinationContext* ctx, SvtBufferHeaderType* input_ptr,
                                 SequenceControlSet* scs) {
    SvtPrivDataNode* node = (SvtPrivDataNode*)input_ptr->p_app_private;
    while (node) {
        if (node->node_type == RES_CHANGE_EVENT) {
            if (input_ptr->pic_type == SVT_AV2_KEY_PICTURE) {
                svt_aom_assert_err(node->size == sizeof(SvtAv2InputPicDef) && node->data,
                                   "invalid private data of type RES_CHANGE_EVENT");
                SvtAv2InputPicDef* input_pic_def = (SvtAv2InputPicDef*)node->data;
                // Check if a resolution change occurred
                scs->max_input_luma_width  = input_pic_def->input_luma_width;
                scs->max_input_luma_height = input_pic_def->input_luma_height;
                scs->max_input_pad_right   = input_pic_def->input_pad_right;
                scs->max_input_pad_bottom  = input_pic_def->input_pad_bottom;
                ctx->seq_param_change      = true;
                ctx->video_res_change      = true;
                const EncMode enc_mode = scs->speed_control_flag ? scs->enc_ctx->enc_mode : scs->static_config.enc_mode;
                update_new_param(scs, enc_mode);
            }
        }
        node = node->next;
    }
}

// Update the target rate, sequence QP...
static void update_rate_info(ResourceCoordinationContext* ctx, SvtBufferHeaderType* input_ptr,
                             SequenceControlSet* scs) {
    SvtPrivDataNode* node = (SvtPrivDataNode*)input_ptr->p_app_private;
    while (node) {
        if (node->node_type == RATE_CHANGE_EVENT) {
            svt_aom_assert_err(node->size == sizeof(SvtAv2RateInfo) && node->data,
                               "invalid private data of type RATE_CHANGE_EVENT");
            SvtAv2RateInfo* input_pic_def = (SvtAv2RateInfo*)node->data;
            if (input_pic_def->seq_qp != 0) {
                scs->static_config.qp = input_pic_def->seq_qp +
                    svt_av2_get_qindex_bit_depth_offset(scs->static_config.encoder_bit_depth);
            }
            if (input_pic_def->target_bit_rate != 0) {
                scs->static_config.target_bit_rate = input_pic_def->target_bit_rate;
            }
            ctx->seq_param_change = true;
        }
        node = node->next;
    }
}

// Update the target rate, sequence QP...
static void update_frame_rate_info(ResourceCoordinationContext* ctx, SvtBufferHeaderType* input_ptr,
                                   SequenceControlSet* scs) {
    SvtPrivDataNode* node = (SvtPrivDataNode*)input_ptr->p_app_private;
    while (node) {
        if (node->node_type == FRAME_RATE_CHANGE_EVENT) {
            svt_aom_assert_err(node->size == sizeof(SvtAv2FrameRateInfo) && node->data,
                               "invalid private data of type FRAME_RATE_CHANGE_EVENT");
            SvtAv2FrameRateInfo* input_pic_def        = (SvtAv2FrameRateInfo*)node->data;
            scs->static_config.frame_rate_numerator   = input_pic_def->frame_rate_numerator;
            scs->static_config.frame_rate_denominator = input_pic_def->frame_rate_denominator;
            scs->frame_rate                           = (double)scs->static_config.frame_rate_numerator /
                (double)scs->static_config.frame_rate_denominator;
            ctx->seq_param_change = true;
        }
        node = node->next;
    }
}

static void update_frame_event(PictureParentControlSet* pcs, uint64_t pic_num) {
    SequenceControlSet* scs  = pcs->scs;
    SvtPrivDataNode*    node = (SvtPrivDataNode*)pcs->input_ptr->p_app_private;
    while (node) {
        if (node->node_type == REF_FRAME_SCALING_EVENT) {
            // update resize denominator by input event
            svt_aom_assert_err(node->size == sizeof(SvtRefFrameScale),
                               "private data size mismatch of REF_FRAME_SCALING_EVENT");
            // update scaling event for future pictures
            scs->enc_ctx->resize_evt = *(SvtRefFrameScale*)node->data;
            // set reset flag of rate control
            pcs->rc_reset_flag = true;
        } else if (node->node_type == ROI_MAP_EVENT) {
            svt_aom_assert_err(node->size == sizeof(SvtAv2RoiMapEvt*) && node->data,
                               "invalid private data of type ROI_MAP_EVENT");
            scs->enc_ctx->roi_map_evt = (SvtAv2RoiMapEvt*)node->data;
        } else if (node->node_type == COMPUTE_QUALITY_EVENT) {
            svt_aom_assert_err(node->size == sizeof(SvtAv2ComputeQualityInfo) && node->data,
                               "invalid private data of type COMPUTE_QUALITY_EVENT");
            SvtAv2ComputeQualityInfo* quality_info = (SvtAv2ComputeQualityInfo*)node->data;
            pcs->compute_psnr                      = pcs->compute_psnr || quality_info->compute_psnr;
            pcs->compute_ssim                      = pcs->compute_ssim || quality_info->compute_ssim;
        }
        node = node->next;
    }
    retrieve_resize_event(pcs->scs, pic_num, &pcs->rc_reset_flag);
    // update current picture scaling event
    pcs->resize_evt = scs->enc_ctx->resize_evt;
    if (scs->static_config.enable_roi_map) {
        pcs->roi_map_evt = scs->enc_ctx->roi_map_evt;
    }
}

static void release_input_command(ObjectWrapper* command_wrapper, bool release_input_buffers) {
    if (!command_wrapper) {
        return;
    }

    if (release_input_buffers) {
        InputCommand* input_command = (InputCommand*)command_wrapper->object_ptr;
        if (input_command->y8b_wrapper) {
            svt_release_object(input_command->y8b_wrapper);
            input_command->y8b_wrapper = NULL;
        }
        if (input_command->eb_input_wrapper_ptr) {
            svt_release_object(input_command->eb_input_wrapper_ptr);
            input_command->eb_input_wrapper_ptr = NULL;
        }
    }
    svt_release_object(command_wrapper);
}

static void release_unposted_pcs(ObjectWrapper* pcs_wrapper, ObjectWrapper* pa_ref_wrapper, bool owns_input,
                                 bool owns_scs) {
    if (!pcs_wrapper) {
        return;
    }

    PictureParentControlSet* pcs = (PictureParentControlSet*)pcs_wrapper->object_ptr;
    if (pa_ref_wrapper) {
        pcs->pa_ref_pic_wrapper = NULL;
        svt_release_object(pa_ref_wrapper);
    }
    if (pcs->is_overlay && pcs->alt_ref_ppcs_ptr) {
        pcs->alt_ref_ppcs_ptr->overlay_ppcs_ptr = NULL;
    }
    if (owns_input) {
        if (pcs->y8b_wrapper) {
            svt_release_object(pcs->y8b_wrapper);
        }
        if (pcs->input_pic_wrapper) {
            svt_release_object(pcs->input_pic_wrapper);
        }
    }
    pcs->y8b_wrapper        = NULL;
    pcs->input_pic_wrapper  = NULL;
    pcs->pa_ref_pic_wrapper = NULL;
    pcs->p_pcs_wrapper_ptr  = NULL;
    if (owns_scs && pcs->scs_wrapper) {
        svt_release_object(pcs->scs_wrapper);
        pcs->scs_wrapper = NULL;
    }
    svt_release_object(pcs_wrapper);
}

// When the end of sequence received, there is no need to inject a new PCS.
// terminating_picture_number and terminating_sequence_flag_received are set. When all
// the pictures in the packetization queue are processed, EOS is signalled to the application.
static SvtErrorType set_eos_terminating_signals(PictureParentControlSet* pcs) {
    SequenceControlSet* scs     = pcs->scs;
    EncodeContext*      enc_ctx = scs->enc_ctx;
    SvtErrorType        status  = SVT_ErrorNone;

    svt_block_on_mutex(enc_ctx->total_number_of_shown_frames_mutex);
    enc_ctx->terminating_sequence_flag_received = true;
    enc_ctx->terminating_picture_number         = pcs->picture_number - 1;
    // if all the pictures are already processed, send the EOS signal to the app
    if (enc_ctx->total_number_of_shown_frames == enc_ctx->terminating_picture_number + 1) {
        ObjectWrapper* tmp_out_str_wrp = NULL;
        status                         = svt_get_empty_object(scs->enc_ctx->stream_output_fifo_ptr, &tmp_out_str_wrp);
        if (status != SVT_ErrorNone) {
            svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
            return status;
        }
        SvtBufferHeaderType* tmp_out_str = (SvtBufferHeaderType*)tmp_out_str_wrp->object_ptr;

        tmp_out_str->flags        = SVT_BUFFERFLAG_EOS;
        tmp_out_str->n_filled_len = 0;

        status = svt_post_full_object(tmp_out_str_wrp);
        if (status != SVT_ErrorNone) {
            svt_release_object(tmp_out_str_wrp);
            svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
            return status;
        }

        // if applicable, also need to signal recon EOS
        if (scs->static_config.recon_enabled) {
            ObjectWrapper* tmp_out_recon_wrp = NULL;
            status = svt_get_empty_object(scs->enc_ctx->recon_output_fifo_ptr, &tmp_out_recon_wrp);
            if (status != SVT_ErrorNone) {
                svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
                return status;
            }
            SvtBufferHeaderType* tmp_out_recon = (SvtBufferHeaderType*)tmp_out_recon_wrp->object_ptr;

            tmp_out_recon->flags        = SVT_BUFFERFLAG_EOS;
            tmp_out_recon->n_filled_len = 0;

            status = svt_post_full_object(tmp_out_recon_wrp);
            if (status != SVT_ErrorNone) {
                svt_release_object(tmp_out_recon_wrp);
                svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
                return status;
            }
        }

        release_references_eos(scs);
    }

    svt_release_mutex(enc_ctx->total_number_of_shown_frames_mutex);
    return SVT_ErrorNone;
}

// Multi-view random access (no overlays): posts the held picture of a view, if any, as the single-view hold-back posts
// its held picture, and empties the slot of the view. The picture ends the sequence if the input releasing it is EOS.
static SvtErrorType post_held_view(ResourceCoordinationContext* context_ptr, uint8_t view) {
    ObjectWrapper* held_wrapper = context_ptr->multiview_held_pcs_wrapper[view];
    if (held_wrapper == NULL) {
        return SVT_ErrorNone;
    }
    PictureParentControlSet* ppcs_out = (PictureParentControlSet*)held_wrapper->object_ptr;
    ppcs_out->end_of_sequence_flag    = context_ptr->end_of_sequence_flag;
    reset_pcs_av1(ppcs_out);

    ObjectWrapper* output_wrapper_ptr = NULL;
    SvtErrorType   status             = svt_get_empty_object(context_ptr->resource_coordination_results_output_fifo_ptr,
                                                             &output_wrapper_ptr);
    if (status != SVT_ErrorNone) {
        return status;
    }
    ((ResourceCoordinationResults*)output_wrapper_ptr->object_ptr)->pcs_wrapper = held_wrapper;
    // Post the finished Results Object
    status = svt_post_full_object(output_wrapper_ptr);
    if (status != SVT_ErrorNone) {
        svt_release_object(output_wrapper_ptr);
        return status;
    }
    context_ptr->multiview_held_pcs_wrapper[view] = NULL;
    return SVT_ErrorNone;
}

/* Resource Coordination Kernel */
/*********************************************************************************
 *
 * @brief
 *  The Resource Coordination Process is the first stage that input pictures
 *  this process is a single threaded, picture-based process that handles one picture at a time
 *  in display order
 *
 * @par Description:
 *  Input input picture samples are available once the input_buffer_fifo_ptr queue gets any items
 *  The Resource Coordination Process assembles the input information and creates
 *  the appropriate buffers that would travel with the input picture all along
 *  the encoding pipeline and passes this data along with the current encoder settings
 *  to the picture analysis process
 *  Encoder settings include, but are not limited to QPs, picture type, encoding
 *  parameters that change per picture sequence
 *
 * @param[in] SvtBufferHeaderType
 *  SvtBufferHeaderType containing the input picture samples along with settings specific to that
 *picture
 *
 * @param[out] Input picture in Picture buffers
 *  Initialized picture level (PictureParentControlSet) / sequence level
 *  (SequenceControlSet if it's the initial picture) structures
 *
 * @param[out] Settings
 *  Encoder settings include picture timing and order settings (POC) resolution settings, sequence
 *level parameters (if it is the initial picture) and other encoding parameters such as QP, Bitrate,
 *picture type ...
 *
 ********************************************************************************/
SvtErrorType svt_aom_resource_coordination_kernel_iter(void* context) {
    ResourceCoordinationContext* context_ptr = (ResourceCoordinationContext*)context;

    ObjectWrapper* pcs_wrapper = NULL;

    PictureParentControlSet* pcs              = NULL;
    SequenceControlSet*      scs              = NULL;
    ObjectWrapper*           prev_scs_wrapper = NULL;

    ObjectWrapper*               eb_input_wrapper_ptr = NULL;
    SvtBufferHeaderType*         eb_input_ptr         = NULL;
    ObjectWrapper*               output_wrapper_ptr   = NULL;
    ResourceCoordinationResults* out_results          = NULL;
    ObjectWrapper*               eb_input_cmd_wrapper = NULL;
    InputCommand*                input_cmd_obj        = NULL;
    ObjectWrapper*               input_pic_wrapper    = NULL;
    ObjectWrapper*               ref_pic_wrapper      = NULL;

    // Get the input command containing 2 input buffers: y8b & rest(uv8b+yuvbitInc)
    SvtErrorType status = svt_get_full_object(context_ptr->input_cmd_fifo_ptr, &eb_input_cmd_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

    input_cmd_obj = (InputCommand*)eb_input_cmd_wrapper->object_ptr;

    ObjectWrapper*       y8b_wrapper = input_cmd_obj->y8b_wrapper;
    SvtBufferHeaderType* y8b_header  = (SvtBufferHeaderType*)y8b_wrapper->object_ptr;
    uint8_t*             buff_y8b    = ((PictureBufferDesc*)y8b_header->p_buffer)->y_buffer;
    eb_input_wrapper_ptr             = input_cmd_obj->eb_input_wrapper_ptr;
    eb_input_ptr                     = (SvtBufferHeaderType*)eb_input_wrapper_ptr->object_ptr;

    // Set the SequenceControlSet
    scs = context_ptr->scs_instance->scs;
    // Update the input picture definitions: resolution of the sequence
    update_input_pic_def(context_ptr, eb_input_ptr, scs);
    // Update the target rate
    update_rate_info(context_ptr, eb_input_ptr, scs);
    // Update the frame rate
    update_frame_rate_info(context_ptr, eb_input_ptr, scs);
    // If config changes occurred since the last picture began encoding, then
    //   prepare a new scs containing the new changes and update the state
    //   of the previous Active scs
    svt_block_on_mutex(context_ptr->scs_instance->config_mutex);
    if (scs->enc_ctx->initial_picture || context_ptr->seq_param_change) {
        // Update picture width, picture height, cropping right offset, cropping bottom offset,
        // and conformance windows
        scs->chroma_width  = (scs->max_input_luma_width >> scs->subsampling_x);
        scs->chroma_height = (scs->max_input_luma_height >> scs->subsampling_y);

        scs->pad_right  = scs->max_input_pad_right;
        scs->pad_bottom = scs->max_input_pad_bottom;

        // Pre-Analysis Signal(s) derivation
        const EncMode enc_mode = scs->speed_control_flag ? scs->enc_ctx->enc_mode : scs->static_config.enc_mode;
        svt_aom_sig_deriv_pre_analysis_scs(scs, enc_mode);

        // Init SB Params
        const uint32_t input_size = scs->max_input_luma_width * scs->max_input_luma_height;
        svt_aom_derive_input_resolution(&scs->input_resolution, input_size);

        scs->pic_width_in_b64  = DIVIDE_AND_CEIL(scs->max_input_luma_width, scs->b64_size);
        scs->pic_height_in_b64 = DIVIDE_AND_CEIL(scs->max_input_luma_height, scs->b64_size);
        scs->b64_total_count   = scs->pic_width_in_b64 * scs->pic_height_in_b64;

        svt_aom_set_sb_total_count(scs);

        // sf_identity
        svt_av2_setup_scale_factors_for_frame(&scs->sf_identity,
                                              scs->max_input_luma_width,
                                              scs->max_input_luma_height,
                                              scs->max_input_luma_width,
                                              scs->max_input_luma_height);

        if (scs->enc_ctx->initial_picture) {
            if (scs->static_config.pass == ENC_SECOND_PASS) {
                svt_aom_read_stat(scs);
            }
            if (scs->static_config.pass != ENC_SINGLE_PASS || scs->lap_rc) {
                svt_aom_setup_two_pass(scs);
            } else {
                svt_aom_set_rc_param(scs);
            }
        }

        // Copy previous Active SequenceControlSetPtr to a place holder
        prev_scs_wrapper = context_ptr->scs_active;
        // Get empty SequenceControlSet [BLOCKING]
        ObjectWrapper* new_scs_wrapper = NULL;
        status                         = svt_get_empty_object(context_ptr->scs_empty_fifo_ptr, &new_scs_wrapper);
        if (status != SVT_ErrorNone) {
            svt_release_mutex(context_ptr->scs_instance->config_mutex);
            release_input_command(eb_input_cmd_wrapper, true);
            return status;
        }
        context_ptr->scs_active = new_scs_wrapper;

        // Copy the contents of the active SequenceControlSet into the new empty SequenceControlSet
        // if (scs->enc_ctx->initial_picture)
        copy_sequence_control_set((SequenceControlSet*)context_ptr->scs_active->object_ptr,
                                  context_ptr->scs_instance->scs);
        // The CfL ds filter is decided once for the stream (on the first active copy): keep it, the sequence header
        // that signals it is not sent again on a change of the rate or the frame rate
        if (prev_scs_wrapper != NULL) {
            const SequenceControlSet* prev_scs = (const SequenceControlSet*)prev_scs_wrapper->object_ptr;
            SequenceControlSet*       new_scs  = (SequenceControlSet*)context_ptr->scs_active->object_ptr;
            new_scs->cfl_ds_filter_decided     = prev_scs->cfl_ds_filter_decided;
            new_scs->cfl_ds_filter_index_auto  = prev_scs->cfl_ds_filter_index_auto;
        }

        // Disable releaseFlag of new SequenceControlSet
        svt_object_release_disable(context_ptr->scs_active);

        if (prev_scs_wrapper != NULL) {
            // Enable releaseFlag of old SequenceControlSet
            svt_object_release_enable(prev_scs_wrapper);

            // Check to see if previous SequenceControlSet is already inactive, if true then release the SequenceControlSet
            if (prev_scs_wrapper->live_count == 0) {
                svt_release_object(prev_scs_wrapper);
            }
        }
    }
    svt_release_mutex(context_ptr->scs_instance->config_mutex);
    // Sequence Control Set is released by Rate Control after passing through MDC->MD->ENCDEC->Packetization->RateControl
    //   and in the PictureManager
    svt_object_inc_live_count( //EbObjectIncLiveCount(
        context_ptr->scs_active,
        1);

    // Set the current SequenceControlSet
    scs = (SequenceControlSet*)context_ptr->scs_active->object_ptr;
    // Since at this stage we do not know the prediction structure and the location of ALT_REF
    // pictures, for every picture (except first picture), we allocate two: 1. original
    // picture, 2. potential Overlay picture. In Picture Decision Process, where the overlay
    // frames are known, they extra pictures are released
    uint8_t        has_overlay                              = (scs->static_config.enable_overlays == false ||
                                                               context_ptr->scs_instance->enc_ctx->initial_picture)
        ? 0
        : 1;
    ObjectWrapper* previous_picture_control_set_wrapper_ptr = scs->enc_ctx->previous_picture_control_set_wrapper_ptr;
    for (uint8_t loop_index = 0; loop_index <= has_overlay && !context_ptr->end_of_sequence_flag; loop_index++) {
        pcs_wrapper                 = NULL;
        pcs                         = NULL;
        ref_pic_wrapper             = NULL;
        output_wrapper_ptr          = NULL;
        bool current_pcs_owns_input = false;

        // Get a New ParentPCS where we will hold the new input_picture
        status = svt_get_empty_object(context_ptr->picture_control_set_fifo_ptr, &pcs_wrapper);
        if (status != SVT_ErrorNone) {
            if (loop_index == 0) {
                svt_release_object(context_ptr->scs_active);
            }
            release_input_command(eb_input_cmd_wrapper, loop_index == 0);
            return status;
        }

        // Parent PCS is released by the Rate Control after passing through
        // MDC->MD->ENCDEC->Packetization
        svt_object_inc_live_count(pcs_wrapper, 1);

        pcs      = (PictureParentControlSet*)pcs_wrapper->object_ptr;
        pcs->scs = scs;
        // if resolution has changed, and the pcs settings do not match scs settings, update ppcs params
        if (pcs->frame_width != scs->max_input_luma_width || pcs->frame_height != scs->max_input_luma_height) {
            ppcs_update_param(pcs);
        }
        // - p_pcs_wrapper_ptr is a direct copy of pcs_wrapper (live_count == 1).
        // - Most of p_pcs_wrapper_ptr in pre-allocated overlay candidates will be released &
        // recycled to empty fifo
        //     by altref candidate's
        //     svt_release_object(pcs->overlay_ppcs_ptr->p_pcs_wrapper_ptr) in PictureDecision.
        // - The recycled ppcs may be assigned a new picture_number in ResourceCoordination.
        // - If the to-be-removed overlay candidate runs in svt_aom_picture_decision_kernel()
        // after above release/recycle/assign,
        //     picture_decision_reorder_queue will update by the same picture_number (of the
        //     same ppcs ptr) twice and CHECK_REPORT_ERROR_NC occur.
        // - So need ppcs live_count + 1 before post ResourceCoordinationResults, and release
        // ppcs before end of PictureDecision,
        //     to avoid recycling overlay candidate's ppcs to empty fifo too early.
        pcs->p_pcs_wrapper_ptr = pcs_wrapper;

        pcs->input_resolution  = scs->input_resolution;
        pcs->picture_sb_width  = scs->pic_width_in_b64;
        pcs->picture_sb_height = scs->pic_height_in_b64;

        pcs->overlay_ppcs_ptr   = NULL;
        pcs->is_alt_ref         = 0;
        pcs->transition_present = -1;
        pcs->is_noise_level     = 0;
        // Multi-view links: picture decision sets them for the pictures of a multi-view time instant
        if (scs->static_config.num_views > 1) {
            pcs->multiview_base_ppcs    = NULL;
            pcs->multiview_base_started = false;
            memset(pcs->multiview_dep, 0, sizeof(pcs->multiview_dep));
        }
        if (loop_index) {
            pcs->is_overlay = 1;
            // set the overlay_ppcs_ptr in the original (ALT_REF) ppcs to the current ppcs
            ObjectWrapper* alt_ref_picture_control_set_wrapper_ptr =
                (context_ptr->scs_instance->enc_ctx->initial_picture)
                ? pcs_wrapper
                : scs->enc_ctx->previous_picture_control_set_wrapper_ptr;

            pcs->alt_ref_ppcs_ptr = ((PictureParentControlSet*)alt_ref_picture_control_set_wrapper_ptr->object_ptr);
            pcs->alt_ref_ppcs_ptr->overlay_ppcs_ptr = pcs;
        } else {
            pcs->is_overlay       = 0;
            pcs->alt_ref_ppcs_ptr = NULL;
        }
        // Set the Encoder mode
        pcs->enc_mode = scs->static_config.enc_mode;

        // Keep track of the previous input for the ZZ SADs computation
        pcs->previous_picture_control_set_wrapper_ptr = (context_ptr->scs_instance->enc_ctx->initial_picture)
            ? pcs_wrapper
            : scs->enc_ctx->previous_picture_control_set_wrapper_ptr;
        if (loop_index == 0) {
            scs->enc_ctx->previous_picture_control_set_wrapper_ptr = pcs_wrapper;
        }
        // Copy data from the svt buffer to the input frame
        // *Note - Assumes 4:2:0 planar
        input_pic_wrapper = eb_input_wrapper_ptr;
        pcs->enhanced_pic = (PictureBufferDesc*)eb_input_ptr->p_buffer;
        // make pcs input buffer access the luma8bit part from the Luma8bit Pool
        pcs->enhanced_pic->y_buffer       = buff_y8b;
        pcs->input_ptr                    = eb_input_ptr;
        context_ptr->end_of_sequence_flag = (pcs->input_ptr->flags & SVT_BUFFERFLAG_EOS) ? true : false;
        // Check whether reference scaling is previously enabled in this recycled parent pcs and
        // restore to non-scale-down default if so.
        if (pcs->frame_resize_enabled) {
            svt_aom_reset_resized_picture(scs, pcs, pcs->enhanced_pic);
        }
        svt_av2_get_time(&pcs->start_time_seconds, &pcs->start_time_u_seconds);
        pcs->seq_param_changed = (context_ptr->seq_param_change) ? true : false;
        // set the scs wrapper to be released after the picture is done
        pcs->scs_wrapper = context_ptr->scs_active;
        // Reset seq_param_change and video_res_change to false
        context_ptr->seq_param_change = false;
        context_ptr->video_res_change = false;
        pcs->scs                      = scs;
        pcs->input_pic_wrapper        = input_pic_wrapper;
        current_pcs_owns_input        = loop_index == 0;
        //store the y8b warapper to be used for release later
        pcs->y8b_wrapper          = y8b_wrapper;
        pcs->end_of_sequence_flag = context_ptr->end_of_sequence_flag;
        pcs->rc_reset_flag        = false;
        pcs->compute_psnr         = scs->static_config.stat_report;
        pcs->compute_ssim         = scs->static_config.stat_report;
        update_frame_event(pcs, context_ptr->picture_number);
        pcs->is_not_scaled = (scs->static_config.resize_mode == RESIZE_NONE);
        if (loop_index == 1) {
            // Get a new input picture for overlay.
            ObjectWrapper* input_pic_wrapper_ptr = NULL;

            // Get a new input picture for overlay.
            status = svt_get_empty_object(scs->enc_ctx->overlay_input_picture_pool_fifo_ptr, &input_pic_wrapper_ptr);
            if (status != SVT_ErrorNone) {
                release_unposted_pcs(pcs_wrapper, NULL, false, false);
                release_input_command(eb_input_cmd_wrapper, false);
                return status;
            }
            // if resolution has changed, and the overlay_buffer_header settings do not match scs settings, update overlay_buffer_header settings
            if (buffer_update_needed((SvtBufferHeaderType*)input_pic_wrapper_ptr->object_ptr, scs)) {
                svt_overlay_buffer_header_update((SvtBufferHeaderType*)input_pic_wrapper_ptr->object_ptr, scs, false);
            }

            // Copy from original picture (pcs->input_pic_wrapper), which is shared
            // between overlay and alt_ref up to this point, to the new input picture.
            if (pcs->alt_ref_ppcs_ptr->input_pic_wrapper->object_ptr != NULL) {
                copy_input_buffer_overlay(scs,
                                          (SvtBufferHeaderType*)input_pic_wrapper_ptr->object_ptr,
                                          (SvtBufferHeaderType*)pcs->alt_ref_ppcs_ptr->input_pic_wrapper->object_ptr);
            }
            // Assign the new picture to the new pointers
            pcs->input_ptr         = (SvtBufferHeaderType*)input_pic_wrapper_ptr->object_ptr;
            pcs->enhanced_pic      = (PictureBufferDesc*)pcs->input_ptr->p_buffer;
            pcs->input_pic_wrapper = input_pic_wrapper_ptr;
            current_pcs_owns_input = true;

            // overlay does NOT use y8b buffer, set to NULL to avoid
            // y8b_wrapper->live_count disorder
            pcs->y8b_wrapper = NULL;
        }
        // Set Picture Control Flags
        pcs->idr_flag          = scs->enc_ctx->initial_picture;
        pcs->cra_flag          = 0;
        pcs->scene_change_flag = false;
        pcs->qp_on_the_fly     = false;
        pcs->b64_total_count   = scs->b64_total_count;
        if (scs->speed_control_flag) {
            speed_buffer_control(context_ptr, pcs, scs);
        } else {
            pcs->enc_mode = (EncMode)scs->static_config.enc_mode;
        }
        //  If the mode of the second pass is not set from CLI, it is set to enc_mode

        // Pre-Analysis Signal(s) derivation
        svt_aom_sig_deriv_pre_analysis_pcs(pcs);
        // Rate Control

        // Picture Stats
        if (loop_index == has_overlay || context_ptr->end_of_sequence_flag) {
            pcs->picture_number = context_ptr->picture_number++;
        } else {
            pcs->picture_number = context_ptr->picture_number;
        }
        if (scs->static_config.num_views > 1) {
            // Several views (no overlays): the count is the arrival index a, the picture is view a % N of time instant
            // a / N (the views of a time instant share picture_number; view_id tells them apart). The EOS follows a
            // complete temporal unit, so its picture_number is the number of time instants.
            assert(!has_overlay);
            const uint64_t arrival = pcs->picture_number;
            pcs->picture_number    = arrival / scs->multiview.num_views;
            pcs->view_id           = (uint8_t)(arrival % scs->multiview.num_views);
            assert(!context_ptr->end_of_sequence_flag || pcs->view_id == 0);
            // Set by picture decision for a picture stored only for inter-view prediction
            pcs->multiview_iv_ref = false;
            // The temporal unit takes its attributes from its view-0 picture: views > 0 get its pts, forced key
            // frame request and quality request (compute_psnr / compute_ssim, which a COMPUTE_QUALITY_EVENT sets, so
            // that the packet merges the statistics of all the views of a time instant or of none), and their
            // metadata is dropped
            if (pcs->view_id == 0) {
                context_ptr->multiview_temporal_unit_pts          = pcs->input_ptr->pts;
                context_ptr->multiview_temporal_unit_pic_type     = pcs->input_ptr->pic_type;
                context_ptr->multiview_temporal_unit_compute_psnr = pcs->compute_psnr;
                context_ptr->multiview_temporal_unit_compute_ssim = pcs->compute_ssim;
            } else {
                pcs->input_ptr->pts      = context_ptr->multiview_temporal_unit_pts;
                pcs->input_ptr->pic_type = context_ptr->multiview_temporal_unit_pic_type;
                pcs->compute_psnr        = context_ptr->multiview_temporal_unit_compute_psnr;
                pcs->compute_ssim        = context_ptr->multiview_temporal_unit_compute_ssim;
                if (pcs->input_ptr->metadata) {
                    if (!context_ptr->multiview_metadata_warned) {
                        SVT_WARN("The metadata of views > 0 is ignored: it must be attached to view 0\n");
                        context_ptr->multiview_metadata_warned = true;
                    }
                    svt_av2_metadata_array_free(&pcs->input_ptr->metadata);
                }
            }
        }
        if (scs->passes == 2 && !context_ptr->end_of_sequence_flag && scs->static_config.pass == ENC_SECOND_PASS &&
            scs->static_config.rate_control_mode) {
            pcs->stat_struct = (scs->twopass.stats_buf_ctx->stats_in_start + pcs->picture_number)->stat_struct;
            if (pcs->stat_struct.poc != pcs->picture_number) {
                SVT_LOG("Error reading data in multi pass encoding\n");
            }
        }
        if (scs->static_config.use_qp_file) {
            pcs->qp_on_the_fly              = true;
            const int32_t min_config_qindex = svt_av2_get_min_config_qindex(scs->static_config.encoder_bit_depth);
            const int32_t max_config_qindex = (int32_t)svt_av2_get_max_config_qindex();
            if (pcs->input_ptr->qp < min_config_qindex || pcs->input_ptr->qp > max_config_qindex) {
                SVT_WARN("INPUT QP/CRF OUTSIDE OF RANGE\n");
                pcs->qp_on_the_fly = false;
            } else {
                pcs->frm_hdr.quantization_params.base_q_idx = (uint16_t)(pcs->input_ptr->qp +
                                                                         svt_av2_get_qindex_bit_depth_offset(
                                                                             scs->static_config.encoder_bit_depth));
            }
        } else {
            pcs->qp_on_the_fly                          = false;
            pcs->frm_hdr.quantization_params.base_q_idx = (uint16_t)scs->static_config.qp;
        }
        pcs->sframe_qp_offset = 0;

        // Initialize variables for calculating the average QP
        pcs->tot_qindex               = 0;
        pcs->valid_qindex_area        = 0;
        pcs->ts_duration              = (double)10000000 / scs->frame_rate;
        scs->enc_ctx->initial_picture = false;
        pcs->sframe_ref_pruned        = false;

        // Get Empty Reference Picture Object
        status = svt_get_empty_object(scs->enc_ctx->pa_reference_picture_pool_fifo_ptr, &ref_pic_wrapper);
        if (status != SVT_ErrorNone) {
            if (loop_index == 0) {
                scs->enc_ctx->previous_picture_control_set_wrapper_ptr = previous_picture_control_set_wrapper_ptr;
            }
            release_unposted_pcs(pcs_wrapper, NULL, current_pcs_owns_input, loop_index == 0);
            release_input_command(eb_input_cmd_wrapper, false);
            return status;
        }

        pcs->pa_ref_pic_wrapper = ref_pic_wrapper;
        // make pa_ref full sample buffer access the luma8bit part from the y8b Pool
        PaReferenceObject* pa_ref_obj = (PaReferenceObject*)pcs->pa_ref_pic_wrapper->object_ptr;
        // if resolution has changed, and the pa_ref settings do not match scs settings, update pa reference params
        if (pa_ref_obj->input_padded_pic->max_width != scs->max_input_luma_width ||
            pa_ref_obj->input_padded_pic->max_height != scs->max_input_luma_height) {
            svt_pa_reference_param_update(pa_ref_obj, scs);
        }
        PictureBufferDesc* input_padded_pic = (PictureBufferDesc*)pa_ref_obj->input_padded_pic;
        input_padded_pic->y_buffer          = buff_y8b;
        svt_object_inc_live_count(pcs->pa_ref_pic_wrapper, 1);
        if (pcs->y8b_wrapper) {
            // y8b follows longest life cycle of pa ref and input. so it needs to build on top of live count of pa ref
            svt_object_inc_live_count(pcs->y8b_wrapper, 1);
        }
        // Get Empty Output Results Object
        // For the low delay mode, buffering for receiving EOS does not happen
        if (scs->static_config.pred_structure == LOW_DELAY || scs->static_config.pred_structure == ALL_INTRA) {
            PictureParentControlSet* ppcs_out = pcs;

            ppcs_out->end_of_sequence_flag = context_ptr->end_of_sequence_flag;
            // since overlay frame has the end of sequence set properly, set the end of sequence to true in the alt ref picture
            if (ppcs_out->is_overlay && context_ptr->end_of_sequence_flag) {
                ppcs_out->alt_ref_ppcs_ptr->end_of_sequence_flag = true;
            }

            reset_pcs_av1(ppcs_out);
            if (!ppcs_out->end_of_sequence_flag) {
                status = svt_get_empty_object(context_ptr->resource_coordination_results_output_fifo_ptr,
                                              &output_wrapper_ptr);
                if (status != SVT_ErrorNone) {
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
                out_results = (ResourceCoordinationResults*)output_wrapper_ptr->object_ptr;

                if (scs->static_config.enable_overlays == true) {
                    // ppcs live_count + 1 for PictureAnalysis & PictureDecision, will svt_release_object(ppcs) at the end of picture_decision_kernel.
                    svt_object_inc_live_count(pcs_wrapper, 1);
                }

                out_results->pcs_wrapper = pcs_wrapper;
                // Post the finished Results Object
                status = svt_post_full_object(output_wrapper_ptr);
                if (status != SVT_ErrorNone) {
                    svt_release_object(output_wrapper_ptr);
                    if (scs->static_config.enable_overlays == true) {
                        svt_release_object(pcs_wrapper);
                    }
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
            } else {
                // When the end of sequence received, there is no need to inject a new PCS.
                // terminating_picture_number and terminating_sequence_flag_received are set. When all
                // the pictures in the packetization queue are processed, EOS is signalled to the application.
                status = set_eos_terminating_signals(ppcs_out);
                if (status != SVT_ErrorNone) {
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
            }
        } else if (scs->static_config.num_views > 1) {
            // Multi-view random access: the hold-back keeps one time instant, one picture per view, so that every
            // picture of the last temporal unit carries the EOS, as the last picture does with a single view. The
            // views arrive in order, so the held picture of this view (previous time instant) is the oldest one: it
            // is posted now and this picture takes its place. The EOS follows a complete temporal unit: every held
            // picture is posted, in view order, then the terminating signals are set.
            if (context_ptr->end_of_sequence_flag) {
                for (uint8_t view = 0; view < scs->multiview.num_views; view++) {
                    status = post_held_view(context_ptr, view);
                    if (status != SVT_ErrorNone) {
                        break;
                    }
                }
                if (status == SVT_ErrorNone) {
                    // When the end of sequence received, there is no need to inject a new PCS.
                    // terminating_picture_number and terminating_sequence_flag_received are set. When all
                    // the pictures in the packetization queue are processed, EOS is signalled to the application.
                    status = set_eos_terminating_signals(pcs);
                }
            } else {
                status = post_held_view(context_ptr, pcs->view_id);
                if (status == SVT_ErrorNone) {
                    context_ptr->multiview_held_pcs_wrapper[pcs->view_id] = pcs_wrapper;
                }
            }
            if (status != SVT_ErrorNone) {
                if (loop_index == 0) {
                    scs->enc_ctx->previous_picture_control_set_wrapper_ptr = previous_picture_control_set_wrapper_ptr;
                }
                release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                release_input_command(eb_input_cmd_wrapper, false);
                return status;
            }
        } else {
            // Get Empty Output Results Object
            if (pcs->picture_number > 0 && (context_ptr->prev_pcs_wrapper_ptr != NULL)) {
                PictureParentControlSet* ppcs_out = (PictureParentControlSet*)
                                                        context_ptr->prev_pcs_wrapper_ptr->object_ptr;

                ppcs_out->end_of_sequence_flag = context_ptr->end_of_sequence_flag;
                // since overlay frame has the end of sequence set properly, set the end of sequence to true in the alt ref picture
                if (ppcs_out->is_overlay && context_ptr->end_of_sequence_flag) {
                    ppcs_out->alt_ref_ppcs_ptr->end_of_sequence_flag = true;
                }

                reset_pcs_av1(ppcs_out);

                status = svt_get_empty_object(context_ptr->resource_coordination_results_output_fifo_ptr,
                                              &output_wrapper_ptr);
                if (status != SVT_ErrorNone) {
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
                out_results = (ResourceCoordinationResults*)output_wrapper_ptr->object_ptr;

                if (scs->static_config.enable_overlays == true) {
                    // ppcs live_count + 1 for PictureAnalysis & PictureDecision, will svt_release_object(ppcs) at the end of svt_aom_picture_decision_kernel.
                    svt_object_inc_live_count(context_ptr->prev_pcs_wrapper_ptr, 1);
                    svt_object_inc_live_count(
                        ((PictureParentControlSet*)context_ptr->prev_pcs_wrapper_ptr->object_ptr)->scs_wrapper, 1);
                }

                out_results->pcs_wrapper = context_ptr->prev_pcs_wrapper_ptr;
                // Post the finished Results Object
                status = svt_post_full_object(output_wrapper_ptr);
                if (status != SVT_ErrorNone) {
                    svt_release_object(output_wrapper_ptr);
                    if (scs->static_config.enable_overlays == true) {
                        svt_release_object(context_ptr->prev_pcs_wrapper_ptr);
                        svt_release_object(
                            ((PictureParentControlSet*)context_ptr->prev_pcs_wrapper_ptr->object_ptr)->scs_wrapper);
                    }
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
            }
            if (context_ptr->end_of_sequence_flag) {
                // When the end of sequence received, there is no need to inject a new PCS.
                // terminating_picture_number and terminating_sequence_flag_received are set. When all
                // the pictures in the packetization queue are processed, EOS is signalled to the application.
                status = set_eos_terminating_signals(pcs);
                if (status != SVT_ErrorNone) {
                    if (loop_index == 0) {
                        scs->enc_ctx->previous_picture_control_set_wrapper_ptr =
                            previous_picture_control_set_wrapper_ptr;
                    }
                    release_unposted_pcs(pcs_wrapper, ref_pic_wrapper, current_pcs_owns_input, loop_index == 0);
                    release_input_command(eb_input_cmd_wrapper, false);
                    return status;
                }
            }
        }
        context_ptr->prev_pcs_wrapper_ptr = pcs_wrapper;
    }
    // Release the Input Command
    svt_release_object(eb_input_cmd_wrapper);

    return SVT_ErrorNone;
}

void* svt_aom_resource_coordination_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_resource_coordination_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
