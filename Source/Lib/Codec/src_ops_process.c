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

#include "pcs.h"
#include "sequence_control_set.h"

#include "src_ops_process.h"
#include "initial_rc_results.h"
#include "pic_demux_results.h"
#ifdef ARCH_X86_64
#include <emmintrin.h>
#endif
#include "enc_handle.h"
#include "utility.h"
#include "pic_manager_process.h"
#include "reference_object.h"
#include "transforms.h"
#include "aom_dsp_rtcd.h"
#include "svt_log.h"
#include "intra_prediction.h"
#include "motion_estimation.h"
#include "enc_dec_results.h"
#include "rd_cost.h"
#include "rc_process.h"
#include "mcomp.h"
#include "av1me.h"
#include "enc_inter_prediction.h"
#include "resize.h"
#include "av2/common/scan.h"
#include "common_dsp_rtcd.h"
#include "av2/encoder/tpl_model.h"
#include "av2/encoder/mcomp2.h"
#include "av2/encoder/encoder_utils.h"
#include "av2/encoder/reconinter_enc.h"
#include "recon_intra.h"

#define MAX_TPL_MODE 3
#define MAX_TPL_SIZE 32
#define MAX_TPL_SAMPLES_PER_BLOCK MAX_TPL_SIZE* MAX_TPL_SIZE
static uint32_t size_array[MAX_TPL_MODE]      = {16, 32, 64};
static uint32_t blk_start_array[MAX_TPL_MODE] = {5, 1, 0};
static uint32_t blk_end_array[MAX_TPL_MODE]   = {20, 4, 0};
static TxSize   tx_size_array[MAX_TPL_MODE]   = {SV1_TX_16X16, SV1_TX_32X32, SV1_TX_64X64};

#define TPL_INTER_MARGIN 8
#define TPL_INTER_STRIDE (MAX_TPL_SIZE + 2 * TPL_INTER_MARGIN)

static void tpl_xd_free(MACROBLOCKD* xd) {
    if (xd) {
        if (xd->mi) {
            SVT_FREE_ARRAY(xd->mi[0]);
        }
        SVT_FREE_ARRAY(xd->mi);
        SVT_FREE_ALIGNED_ARRAY(xd->tmp_upsample_pred);
        SVT_FREE_ARRAY(xd);
    }
}

/**************************************
 * Context
 **************************************/
typedef struct SourceBasedOperationsContext {
    Dctor        dctor;
    Fifo*        initial_rate_control_results_input_fifo_ptr;
    Fifo*        picture_demux_results_output_fifo_ptr;
    Fifo*        sbo_output_fifo_ptr;
    uint8_t*     y_mean_ptr;
    uint8_t*     cr_mean_ptr;
    uint8_t*     cb_mean_ptr;
    MACROBLOCKD* tpl_xd; // AVM sub-pel search state
} SourceBasedOperationsContext;

typedef struct TplDispenserContext {
    Dctor        dctor;
    Fifo*        tpl_disp_input_fifo_ptr;
    Fifo*        tpl_disp_fb_fifo_ptr;
    uint32_t     sb_index;
    uint32_t     coded_sb_count;
    MACROBLOCKD* tpl_xd; // AVM sub-pel search state
} TplDispenserContext;

static void source_based_operations_context_dctor(Ptr p) {
    ThreadContext*                thread_ctx = (ThreadContext*)p;
    SourceBasedOperationsContext* obj        = (SourceBasedOperationsContext*)thread_ctx->priv;
    tpl_xd_free(obj->tpl_xd);
    SVT_FREE_ARRAY(obj);
}

/************************************************
 * Source Based Operation Context Constructor
 ************************************************/
SvtErrorType svt_aom_source_based_operations_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                          int tpl_index, int index) {
    SourceBasedOperationsContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = source_based_operations_context_dctor;

    context_ptr->initial_rate_control_results_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->initial_rate_control_results_resource_ptr, index);
    context_ptr->sbo_output_fifo_ptr = svt_system_resource_get_producer_fifo(enc_handle_ptr->tpl_disp_res_srm,
                                                                             tpl_index);

    context_ptr->picture_demux_results_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_demux_results_resource_ptr, index);

    SVT_CALLOC_ARRAY(context_ptr->tpl_xd, 1);
    SVT_MALLOC_ALIGNED_ARRAY(context_ptr->tpl_xd->tmp_upsample_pred, ((MAX_SB_SIZE + 16) + 16) * MAX_SB_SIZE);
    SVT_CALLOC_ARRAY(context_ptr->tpl_xd->mi, 1);
    SVT_CALLOC_ARRAY(context_ptr->tpl_xd->mi[0], 1);

    return SVT_ErrorNone;
}

/*
     TPL dispenser context dctor
*/
static void tpl_disp_context_dctor(Ptr p) {
    ThreadContext*       thread_ctx = (ThreadContext*)p;
    TplDispenserContext* obj        = (TplDispenserContext*)thread_ctx->priv;
    tpl_xd_free(obj->tpl_xd);
    SVT_FREE_ARRAY(obj);
}

/*
     TPL dispenser context cctor
*/
SvtErrorType svt_aom_tpl_disp_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                           int tasks_index) {
    TplDispenserContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);

    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = tpl_disp_context_dctor;

    context_ptr->tpl_disp_input_fifo_ptr = svt_system_resource_get_consumer_fifo(enc_handle_ptr->tpl_disp_res_srm,
                                                                                 index);

    context_ptr->tpl_disp_fb_fifo_ptr = svt_system_resource_get_producer_fifo(enc_handle_ptr->tpl_disp_res_srm,
                                                                              tasks_index);

    SVT_CALLOC_ARRAY(context_ptr->tpl_xd, 1);
    SVT_MALLOC_ALIGNED_ARRAY(context_ptr->tpl_xd->tmp_upsample_pred, ((MAX_SB_SIZE + 16) + 16) * MAX_SB_SIZE);
    SVT_CALLOC_ARRAY(context_ptr->tpl_xd->mi, 1);
    SVT_CALLOC_ARRAY(context_ptr->tpl_xd->mi[0], 1);

    return SVT_ErrorNone;
}

/* this function sets up ME refs for a regular pic*/
static void tpl_regular_setup_me_refs(PictureParentControlSet* base_pcs, PictureParentControlSet* cur_pcs) {
    for (int ref = 0; ref < cur_pcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
        uint64_t ref_poc = cur_pcs->ref_pic_poc_array[ref];

        cur_pcs->tpl_data.ref_tpl_group_idx[ref] = -1;
        for (uint32_t j = 0; j < base_pcs->tpl_group_size; j++) {
            if (ref_poc == base_pcs->tpl_group[j]->picture_number) {
                cur_pcs->tpl_data.ref_in_slide_window[ref] = true;
                cur_pcs->tpl_data.ref_tpl_group_idx[ref]   = j;
                break;
            }
        }

        PaReferenceObject* ref_obj = (PaReferenceObject*)cur_pcs->ref_pa_pic_ptr_array[ref]->object_ptr;

        cur_pcs->tpl_data.tpl_ref_ds_ptr_array[ref].picture_number = ref_obj->picture_number;
        // 16-bit source for high bit depth TPL
        cur_pcs->tpl_data.tpl_ref_ds_ptr_array[ref].picture_ptr = ref_obj->tpl_source_picture
            ? ref_obj->tpl_source_picture
            : ref_obj->input_padded_pic;
        //not needed for TPL but could be linked.
        cur_pcs->tpl_data.tpl_ref_ds_ptr_array[ref].sixteenth_picture_ptr = NULL;
        cur_pcs->tpl_data.tpl_ref_ds_ptr_array[ref].quarter_picture_ptr   = NULL;
    }
}

/*
  prepare TPL data fields
*/
static void tpl_prep_info(PictureParentControlSet* pcs) {
    for (uint32_t pic_i = 0; pic_i < pcs->tpl_group_size; ++pic_i) {
        PictureParentControlSet* pcs_tpl = pcs->tpl_group[pic_i];

        SVT_MEMSET(pcs_tpl->tpl_data.ref_in_slide_window, 0, sizeof(pcs_tpl->tpl_data.ref_in_slide_window));
        SVT_MEMSET(pcs_tpl->tpl_data.tpl_ref_ds_ptr_array, 0, sizeof(pcs_tpl->tpl_data.tpl_ref_ds_ptr_array));

        pcs_tpl->tpl_data.tpl_slice_type           = pcs_tpl->slice_type;
        pcs_tpl->tpl_data.tpl_temporal_layer_index = pcs_tpl->temporal_layer_index;
        pcs_tpl->tpl_data.is_ref                   = pcs_tpl->is_ref;
        pcs_tpl->tpl_data.tpl_decode_order         = pcs_tpl->decode_order;

        pcs_tpl->tpl_data.base_pcs = pcs;

        if (pcs_tpl->tpl_data.tpl_slice_type != I_SLICE) {
            tpl_regular_setup_me_refs(pcs, pcs_tpl);
        }
    }
}

// Generate lambda factor to tune lambda based on TPL stats
void generate_lambda_scaling_factor(PictureParentControlSet* pcs, int64_t mc_dep_cost_base) {
    Av1Common*   cm                    = pcs->av1_cm;
    uint8_t      tpl_synth_size_offset = pcs->tpl_ctrls.synth_blk_size == 8 ? 1
             : pcs->tpl_ctrls.synth_blk_size == 16                          ? 2
                                                                            : 3;
    const int    step                  = 1 << (tpl_synth_size_offset);
    const int    mi_cols_sr            = ((pcs->enhanced_unscaled_pic->width + 15) / 16) << 2;
    const int    block_size            = pcs->tpl_ctrls.synth_blk_size == 32 ? BLOCK_32X32 : BLOCK_16X16;
    const int    num_mi_w              = mi_size_wide[block_size];
    const int    num_mi_h              = mi_size_high[block_size];
    const int    num_cols              = (mi_cols_sr + num_mi_w - 1) / num_mi_w;
    const int    num_rows              = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    const int    stride                = pcs->pa_me_data->tpl_frame.stride;
    const double c                     = 1.2;

    for (int row = 0; row < num_rows; row++) {
        for (int col = 0; col < num_cols; col++) {
            int64_t   recrf_dist_sum   = 0;
            int64_t   mc_dep_delta_sum = 0;
            int64_t   cell_entries     = 0;
            const int index            = row * num_cols + col;
            for (int mi_row = row * num_mi_h; mi_row < (row + 1) * num_mi_h; mi_row += step) {
                for (int mi_col = col * num_mi_w; mi_col < (col + 1) * num_mi_w; mi_col += step) {
                    if (mi_row >= cm->mi_rows || mi_col >= mi_cols_sr) {
                        continue;
                    }

                    const int index1 = (mi_row >> (tpl_synth_size_offset)) * stride +
                        (mi_col >> (tpl_synth_size_offset));
                    const TplDepStats* tpl_stats_ptr = &pcs->pa_me_data->tpl_frame.tpl_stats_ptr[index1];
                    int64_t            mc_dep_delta  = RDCOST(
                        pcs->pa_me_data->base_rdmult, tpl_stats_ptr->mc_dep_rate, tpl_stats_ptr->mc_dep_dist);
                    recrf_dist_sum += tpl_stats_ptr->recrf_dist;
                    mc_dep_delta_sum += mc_dep_delta;
                    cell_entries++;
                }
            }
            double scaling_factors = c;
            if (pcs->sc_class1 && mc_dep_cost_base && recrf_dist_sum <= cell_entries) {
                // Screen content: exactly reconstructed TPL cells use the frame-average dependency term
                scaling_factors += 1.0;
            } else if (mc_dep_cost_base && (recrf_dist_sum > 0)) {
                double rk = ((double)(recrf_dist_sum << (RDDIV_BITS))) /
                    ((recrf_dist_sum << RDDIV_BITS) + mc_dep_delta_sum);
                // Screen content: cap the dependency term, as r0 is very small on static screens
                scaling_factors += pcs->sc_class1 ? AOMMIN(rk / pcs->r0, 2.0) : rk / pcs->r0;
            }
            pcs->pa_me_data->tpl_rdmult_scaling_factors[index] = scaling_factors;
        }
    }

    return;
}

// TPL source of this frame: 16-bit copy for high bit depth
static PictureBufferDesc* tpl_source_picture(const PictureParentControlSet* pcs) {
    PictureBufferDesc* src16 = ((PaReferenceObject*)pcs->pa_ref_pic_wrapper->object_ptr)->tpl_source_picture;
    return src16 ? src16 : pcs->enhanced_pic;
}

// size x size block of an 8-bit or packed 16-bit picture, as 16-bit
static void tpl_load_block(const PictureBufferDesc* pic, uint32_t x, uint32_t y, uint32_t size, uint16_t* dst) {
    for (uint32_t i = 0; i < size; i++) {
        if (pic->packed_flag) {
            memcpy(dst + i * size, (const uint16_t*)pic->y_buffer + (y + i) * pic->y_stride + x, size * sizeof(*dst));
        } else {
            const uint8_t* src = pic->y_buffer + (y + i) * pic->y_stride + x;
            for (uint32_t j = 0; j < size; j++) {
                dst[i * size + j] = src[j];
            }
        }
    }
}

static void tpl_store_block(PictureBufferDesc* pic, uint32_t x, uint32_t y, uint32_t size, const uint16_t* src) {
    for (uint32_t i = 0; i < size; i++) {
        if (pic->packed_flag) {
            memcpy((uint16_t*)pic->y_buffer + (y + i) * pic->y_stride + x, src + i * size, size * sizeof(*src));
        } else {
            uint8_t* dst = pic->y_buffer + (y + i) * pic->y_stride + x;
            for (uint32_t j = 0; j < size; j++) {
                dst[j] = (uint8_t)src[i * size + j];
            }
        }
    }
}

// Reference patch: the block at full-pel (x, y) plus TPL_INTER_MARGIN on each side; reads stay in the
// padded picture (border replicated beyond it). Returns the patch and its stride: the reference itself when it
// is 16-bit and the patch lies inside the padded picture (no copy), else the copy in `patch`
static const uint16_t* tpl_load_ref_patch(const PictureBufferDesc* ref, int x, int y, int size, uint16_t* patch,
                                          int* stride) {
    const int extent = size + 2 * TPL_INTER_MARGIN;
    const int border = ref->border;
    x -= TPL_INTER_MARGIN;
    y -= TPL_INTER_MARGIN;
    *stride = TPL_INTER_STRIDE;
    if (x >= -border && x + extent <= (int)ref->width + border) {
        if (ref->packed_flag && y >= -border && y + extent <= (int)ref->height + border) {
            *stride = ref->y_stride;
            return (const uint16_t*)ref->y_buffer + y * ref->y_stride + x;
        }
        // Columns inside the padded picture: whole-row copies, only the row is clamped
        for (int i = 0; i < extent; i++) {
            const int r   = clamp(y + i, -border, (int)ref->height + border - 1);
            uint16_t* dst = patch + i * TPL_INTER_STRIDE;
            if (ref->packed_flag) {
                memcpy(dst, (const uint16_t*)ref->y_buffer + r * ref->y_stride + x, extent * sizeof(*dst));
            } else {
                const uint8_t* src = ref->y_buffer + r * ref->y_stride + x;
                for (int j = 0; j < extent; j++) {
                    dst[j] = src[j];
                }
            }
        }
        return patch;
    }
    for (int i = 0; i < extent; i++) {
        const int r   = clamp(y + i, -border, (int)ref->height + border - 1);
        uint16_t* dst = patch + i * TPL_INTER_STRIDE;
        if (ref->packed_flag) {
            const uint16_t* src = (const uint16_t*)ref->y_buffer + r * ref->y_stride;
            for (int j = 0; j < extent; j++) {
                dst[j] = src[clamp(x + j, -border, (int)ref->width + border - 1)];
            }
        } else {
            const uint8_t* src = ref->y_buffer + r * ref->y_stride;
            for (int j = 0; j < extent; j++) {
                dst[j] = src[clamp(x + j, -border, (int)ref->width + border - 1)];
            }
        }
    }
    return patch;
}

// Luma sample of an 8-bit or packed 16-bit picture
static INLINE uint16_t tpl_pel(const PictureBufferDesc* pic, ptrdiff_t pos) {
    return pic->packed_flag ? ((const uint16_t*)pic->y_buffer)[pos] : pic->y_buffer[pos];
}

// Intra neighbours as 16-bit: [0] top-left, then 2 * size samples (top-right / bottom-left padded)
static void tpl_intra_neighbors(const PictureBufferDesc* pic, uint32_t x, uint32_t y, uint32_t size, uint32_t width,
                                uint32_t height, int bd, uint16_t* above, uint16_t* left) {
    const uint32_t  n      = size << 1;
    const ptrdiff_t stride = pic->y_stride;
    const ptrdiff_t org    = (ptrdiff_t)y * stride + x;
    const uint16_t  base   = (uint16_t)(1 << (bd - 1));
    for (uint32_t i = 0; i <= n; i++) {
        above[i] = base - 1;
        left[i]  = base + 1;
    }
    above[0] = left[0] = (x && y) ? tpl_pel(pic, org - stride - 1) : base;
    above++;
    left++;
    if (x) {
        if (!y) {
            left[-1] = tpl_pel(pic, org - 1);
        }
        const uint32_t count = (y + n > height) ? height - y : n;
        for (uint32_t i = 0; i < count; i++) {
            left[i] = tpl_pel(pic, org + (ptrdiff_t)i * stride - 1);
        }
        for (uint32_t i = 0; i < size; i++) {
            left[size + i] = left[size - 1];
        }
    } else if (y) {
        const uint32_t count = (y + n > height) ? height - y : n;
        const uint16_t val   = tpl_pel(pic, org - stride);
        for (int i = 0; i <= (int)count; i++) {
            left[i - 1] = val;
        }
        above[-1] = val;
    }
    if (y) {
        const uint32_t count = (x + n > width) ? width - x : n;
        for (uint32_t i = 0; i < count; i++) {
            above[i] = tpl_pel(pic, org - stride + i);
        }
        if (x) {
            for (uint32_t i = 0; i < size; i++) {
                above[size + i] = above[size - 1];
            }
        }
    } else if (x) {
        const uint32_t count = (x + n > width) ? width - x : n;
        const uint16_t val   = left[n - count];
        for (int i = 0; i <= (int)count; i++) {
            above[i - 1] = val;
        }
    }
}

// AV2 intra predictor state: no neighbour mode info; read-only, shared by all threads
static MB_MODE_INFO      tpl_intra_mbmi;
static MB_MODE_INFO*     tpl_intra_mi     = &tpl_intra_mbmi;
static const MACROBLOCKD tpl_intra_xd     = {.mi = &tpl_intra_mi, .bd = 8};
static const MACROBLOCKD tpl_intra_xd_hbd = {.mi = &tpl_intra_mi, .bd = 10};

// AV2 intra prediction; above/left: [0] top-left, then 2 * size samples (top-right / bottom-left padded)
static void tpl_av2_intra_pred(const AV2_COMMON* cm, int bd, PREDICTION_MODE mode, TxSize tx_size, uint32_t org_x,
                               uint32_t org_y, uint32_t pic_width, uint32_t pic_height, uint16_t* above, uint16_t* left,
                               uint16_t* dst, int dst_stride) {
    const TX_SIZE avm_tx_size = (TX_SIZE)tx_size;
    const int     size        = tx_size_wide[avm_tx_size];
    const int     p_angle     = av2_is_directional_mode(mode) ? mode_to_angle_map[mode] : 0;
    const int     apply_ibp   = cm->seq_params.enable_ibp && avm_tx_size != TX_4X4;
    const int     n_top       = org_y ? AOMMIN(size, (int)(pic_width - org_x)) : 0;
    const int     n_left      = org_x ? AOMMIN(size, (int)(pic_height - org_y)) : 0;

    av2_build_intra_predictors_high_default(bd == 8 ? &tpl_intra_xd : &tpl_intra_xd_hbd,
                                            NULL,
                                            1,
                                            dst,
                                            dst_stride,
                                            mode,
                                            p_angle,
                                            0,
                                            avm_tx_size,
                                            !cm->seq_params.enable_intra_edge_filter,
                                            n_top,
                                            0,
                                            n_left,
                                            0,
                                            AVM_PLANE_Y,
                                            apply_ibp,
                                            cm->ibp_directional_weights,
                                            0,
                                            above,
                                            left);
}

static uint8_t tpl_stats_block_mis_log2(const PictureParentControlSet* pcs) {
    return pcs->tpl_ctrls.synth_blk_size == 8 ? 1 : pcs->tpl_ctrls.synth_blk_size == 16 ? 2 : 3;
}

// Stats normalized per 4x4 on the synthesizer grid
static void result_model_store(PictureParentControlSet* pcs, const TplStats* tpl_stats_ptr, int32_t ref_idx,
                               const int_mv* ref_mvs, uint32_t mb_origin_x, uint32_t mb_origin_y, uint32_t size) {
    TplDepFrame* tpl_frame = &pcs->pa_me_data->tpl_frame;
    TplDepStats  src_stats;
    memset(&src_stats, 0, sizeof(src_stats));
    memcpy(src_stats.mv, ref_mvs, sizeof(src_stats.mv));
    src_stats.srcrf_dist      = tpl_stats_ptr->srcrf_dist;
    src_stats.recrf_dist      = tpl_stats_ptr->recrf_dist;
    src_stats.srcrf_rate      = tpl_stats_ptr->srcrf_rate;
    src_stats.recrf_rate      = tpl_stats_ptr->recrf_rate;
    src_stats.ref_frame_index = ref_idx;
    if (ref_idx >= 0) {
        src_stats.mv[ref_idx].as_mv.row = tpl_stats_ptr->mv.y;
        src_stats.mv[ref_idx].as_mv.col = tpl_stats_ptr->mv.x;
    }
    const int     mi_row   = mb_origin_y >> MI_SIZE_LOG2;
    const int     mi_col   = mb_origin_x >> MI_SIZE_LOG2;
    const uint8_t mis_log2 = tpl_stats_block_mis_log2(pcs);
    if ((int)size < (MI_SIZE << mis_log2)) {
        // Block smaller than the grid cell (16x16 into 32x32): the last block wins, as before
        TplDepStats* cell = &tpl_frame->tpl_stats_ptr[av2_tpl_ptr_pos(mi_row, mi_col, tpl_frame->stride, mis_log2)];
        tpl_model_store(cell, 0, 0, convert_length_to_bsize(size), 0, &src_stats, 2);
        return;
    }
    tpl_model_store(tpl_frame->tpl_stats_ptr,
                    mi_row,
                    mi_col,
                    convert_length_to_bsize(size),
                    tpl_frame->stride,
                    &src_stats,
                    mis_log2);
}

// Reset the frame's TPL stats; ref_map_index maps its refs into the TPL group
static void tpl_init_frame_stats(PictureParentControlSet* pcs) {
    TplDepFrame* tpl_frame = &pcs->pa_me_data->tpl_frame;
    const int    synth     = pcs->tpl_ctrls.synth_blk_size;
    tpl_frame->stride      = (pcs->aligned_width + synth - 1) / synth;
    tpl_frame->width       = tpl_frame->stride;
    tpl_frame->height      = (pcs->aligned_height + synth - 1) / synth;
    tpl_frame->mi_rows     = pcs->av1_cm->mi_rows;
    tpl_frame->mi_cols     = pcs->av1_cm->mi_cols;
    const int count        = tpl_frame->stride * tpl_frame->height;
    memset(tpl_frame->tpl_stats_ptr, 0, sizeof(*tpl_frame->tpl_stats_ptr) * count);
    for (int i = 0; i < count; i++) {
        tpl_frame->tpl_stats_ptr[i].ref_frame_index = -1;
    }
    const int num_refs = pcs->tpl_data.tpl_slice_type == I_SLICE ? 0 : pcs->av2_cm->ref_frames_info.num_total_refs;
    for (int ref = 0; ref < REF_FRAMES; ref++) {
        tpl_frame->ref_map_index[ref] = ref < num_refs ? pcs->tpl_data.ref_tpl_group_idx[ref] : -1;
    }
}

/*
    TPL Dispenser SB based (sz 64x64)
*/
static uint8_t tpl_blk_idx_tab[21] = {
    /*CU index*/ 0, 1, 22, 43, 64, 2, 7, 12, 17, 23, 28, 33, 38, 44, 49, 54, 59, 65, 70, 75, 80};

static void tpl_patch_buf(const uint16_t* patch, int stride, int size, struct buf_2d* buf) {
    const int extent = size + 2 * TPL_INTER_MARGIN;
    buf->buf0        = (uint16_t*)patch;
    buf->buf         = (uint16_t*)patch + TPL_INTER_MARGIN * stride + TPL_INTER_MARGIN;
    buf->width = buf->crop_width = extent;
    buf->height = buf->crop_height = extent;
    buf->stride                    = stride;
}

// Sub-pel search around the full-pel MV; returns the refinement in 1/8 pel and its error
static MV tpl_av2_subpel_search(const AV2_COMMON* cm, MACROBLOCKD* xd, const TplControls* ctrls,
                                const avm_variance_fn_ptr_t* vfp, const uint16_t* patch, int patch_stride,
                                const uint16_t* src, int size, const SubpelMvLimits* limits, unsigned int* err) {
    const MV      zero_mv = {0, 0};
    struct buf_2d ref_buf;
    struct buf_2d src_buf;
    tpl_patch_buf(patch, patch_stride, size, &ref_buf);
    src_buf.buf = src_buf.buf0 = (uint16_t*)src;
    src_buf.width = src_buf.crop_width = size;
    src_buf.height = src_buf.crop_height = size;
    src_buf.stride                       = size;

    SUBPEL_MOTION_SEARCH_PARAMS params;
    memset(&params, 0, sizeof(params));
    params.forced_stop                    = ctrls->subpel_depth;
    params.iters_per_step                 = 2;
    params.mv_limits                      = *limits;
    params.mv_cost_params.ref_mv          = &zero_mv;
    params.mv_cost_params.mv_cost_type    = MV_COST_NONE;
    params.mv_cost_params.pb_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
    params.var_params.vfp                 = vfp;
    params.var_params.subpel_search_type  = ctrls->subpel_search_type;
    params.var_params.w                   = size;
    params.var_params.h                   = size;
    params.var_params.ms_buffers.ref      = &ref_buf;
    params.var_params.ms_buffers.src      = &src_buf;

    MV           best_mv;
    int          distortion;
    unsigned int sse;
    *err = (unsigned int)av2_find_best_sub_pixel_tree(xd, cm, &params, zero_mv, &best_mv, &distortion, &sse, NULL);
    return best_mv;
}

// AVM 8-tap regular prediction from the patch; rel_mv is relative to the patch centre
static void tpl_av2_inter_pred(const struct scale_factors* sf, const uint16_t* patch, int patch_stride, MV rel_mv,
                               int size, int bd, uint16_t* dst) {
    struct buf_2d ref_buf;
    tpl_patch_buf(patch, patch_stride, size, &ref_buf);
    InterPredParams params;
    av2_init_inter_params(
        &params, size, size, TPL_INTER_MARGIN, TPL_INTER_MARGIN, 0, 0, bd, 0, sf, &ref_buf, EIGHTTAP_REGULAR);
    params.conv_params = get_conv_params(0, 0, bd);
    av2_enc_build_one_inter_predictor(dst, size, &rel_mv, &params);
}

// Prediction of the block at full MV `mv` (1/8 pel) from `ref`
static void tpl_inter_pred_from_ref(const PictureBufferDesc* ref, const struct scale_factors* sf, uint32_t x,
                                    uint32_t y, int size, Mv mv, int bd, uint16_t* patch, uint16_t* dst) {
    const int fx = mv.x >> 3;
    const int fy = mv.y >> 3;
    int                   ref_stride;
    const uint16_t* const ref_patch = tpl_load_ref_patch(ref, (int)x + fx, (int)y + fy, size, patch, &ref_stride);
    const MV              rel       = {(int16_t)(mv.y - fy * 8), (int16_t)(mv.x - fx * 8)};
    if (rel.row || rel.col) {
        tpl_av2_inter_pred(sf, ref_patch, ref_stride, rel, size, bd, dst);
    } else {
        for (int i = 0; i < size; i++) {
            memcpy(dst + i * size,
                   ref_patch + (TPL_INTER_MARGIN + i) * ref_stride + TPL_INTER_MARGIN,
                   size * sizeof(*dst));
        }
    }
}

static void tpl_mc_flow_dispenser_sb_generic(EncodeContext* enc_ctx, SequenceControlSet* scs,
                                             PictureParentControlSet* pcs, int32_t frame_idx, uint32_t sb_index,
                                             int32_t qIndex, uint8_t dispenser_search_level, MACROBLOCKD* tpl_xd) {
    uint32_t size      = size_array[dispenser_search_level];
    uint32_t blk_start = blk_start_array[dispenser_search_level];
    uint32_t blk_end   = blk_end_array[dispenser_search_level];

    int16_t  x_curr_mv    = 0;
    int16_t  y_curr_mv    = 0;
    uint32_t me_mb_offset = 0;

    TxSize    tx_size = tx_size_array[dispenser_search_level];
    const int bd      = scs->static_config.encoder_bit_depth;

    PictureBufferDesc* ref_pic_ptr;
    PictureBufferDesc* input_pic = pcs->enhanced_pic;
    PictureBufferDesc* src_pic   = tpl_source_picture(pcs);
    PictureBufferDesc* recon_pic = enc_ctx->mc_flow_rec_picture_buffer[frame_idx];
    TplStats           tpl_stats;

    DECLARE_ALIGNED(32, uint16_t, src16[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, uint16_t, pred16[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, uint16_t, best_pred16[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, uint16_t, dst16[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, uint16_t, patch[TPL_INTER_STRIDE * TPL_INTER_STRIDE]);
    DECLARE_ALIGNED(16, uint16_t, above16[2 * MAX_TPL_SIZE + 1]);
    DECLARE_ALIGNED(16, uint16_t, left16[2 * MAX_TPL_SIZE + 1]);
    DECLARE_ALIGNED(16, int16_t, src_diff[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, TranLow, coeff[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, TranLow, qcoeff[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, TranLow, dqcoeff[MAX_TPL_SAMPLES_PER_BLOCK]);
    DECLARE_ALIGNED(32, TranLow, best_coeff[MAX_TPL_SAMPLES_PER_BLOCK]);

    // Quantizer at the coded bit depth
    const QUANTS*    quants   = &scs->enc_ctx->enc_quant_dequant_params->quants;
    const Dequants*  dequants = &scs->enc_ctx->enc_quant_dequant_params->dequants;
    MACROBLOCK_PLANE mb_plane;
    mb_plane.quant_QTX       = quants->y_quant[qIndex];
    mb_plane.quant_fp_QTX    = quants->y_quant_fp[qIndex];
    mb_plane.round_fp_QTX    = quants->y_round_fp[qIndex];
    mb_plane.quant_shift_QTX = quants->y_quant_shift[qIndex];
    mb_plane.zbin_QTX        = quants->y_zbin[qIndex];
    mb_plane.round_QTX       = quants->y_round[qIndex];
    mb_plane.dequant_QTX     = dequants->y_dequant_QTX[qIndex];

    struct scale_factors sf;
    av2_setup_scale_factors_for_frame(
        &sf, pcs->aligned_width, pcs->aligned_height, pcs->aligned_width, pcs->aligned_height);
    const avm_variance_fn_ptr_t* vfp = svt_get_avm_vfp(size == 32 ? BLOCK_32X32 : BLOCK_16X16, bd);
    // Read by sub-pel search
    tpl_xd->bd                         = bd;
    tpl_xd->block_ref_scale_factors[0] = &sf;

    const uint16_t b64_org_x       = get_b64_org_x(pcs, sb_index);
    const uint16_t b64_org_y       = get_b64_org_y(pcs, sb_index);
    const int      aligned16_width = (pcs->aligned_width + 15) >> 4;

    const uint8_t disable_intra_pred = (pcs->tpl_ctrls.disable_intra_pred_nref &&
                                        (pcs->temporal_layer_index == pcs->hierarchical_levels));
    const uint8_t intra_dc_sad_path  = pcs->tpl_ctrls.use_sad_in_src_search && pcs->tpl_ctrls.intra_mode_end == DC_PRED;

    const uint8_t intra_use_recon_neighbours = pcs->tpl_ctrls.intra_use_recon_neighbours;

    for (uint32_t blk_index = blk_start; blk_index <= blk_end; blk_index++) {
        uint32_t               z_blk_index   = tpl_blk_idx_tab[blk_index];
        const CodedBlockStats* blk_stats_ptr = svt_aom_get_coded_blk_stats(z_blk_index);
        const uint8_t          bsize         = blk_stats_ptr->size;
        const BLOCK_SIZE       block_size    = bsize == 8 ? BLOCK_8X8
            : bsize == 16                                 ? BLOCK_16X16
            : bsize == 32                                 ? BLOCK_32X32
                                                          : BLOCK_64X64;
        const uint32_t         mb_origin_x   = b64_org_x + blk_stats_ptr->org_x;
        const uint32_t         mb_origin_y   = b64_org_y + blk_stats_ptr->org_y;

        // at least half of the block inside
        if (mb_origin_x + (size >> 1) > pcs->enhanced_pic->width ||
            mb_origin_y + (size >> 1) > pcs->enhanced_pic->height) {
            continue;
        }

        tpl_load_block(src_pic, mb_origin_x, mb_origin_y, size, src16);

        int64_t  recon_error = 1, sse = 1;
        uint64_t best_ref_poc = 0;
        int32_t  best_rf_idx  = -1;

        Mv final_best_mv = {{0, 0}};

        uint8_t best_mode = SV1_DC_PRED;
        memset(&tpl_stats, 0, sizeof(tpl_stats));

        PREDICTION_MODE best_intra_mode = DC_PRED;

        int_mv ref_mvs[INTER_REFS_PER_FRAME];
        for (int ref = 0; ref < INTER_REFS_PER_FRAME; ref++) {
            ref_mvs[ref].as_int = INVALID_MV;
        }

        TplSrcStats* tpl_src_stats_buffer =
            &pcs->pa_me_data->tpl_src_stats_buffer[(mb_origin_y >> 4) * aligned16_width + (mb_origin_x >> 4)];

        int64_t best_inter_cost = INT64_MAX;
        int64_t best_intra_cost = INT64_MAX;
        // Intra search: redone in every TPL group with recon neighbours (they change per group); with source
        // neighbours later groups reuse the first result
        if (!intra_use_recon_neighbours && pcs->tpl_src_data_ready) {
            best_intra_cost = tpl_src_stats_buffer->best_intra_cost;
            best_intra_mode = tpl_src_stats_buffer->best_intra_mode;
            best_mode       = (uint8_t)best_intra_mode;
        } else if (!disable_intra_pred) {
            tpl_intra_neighbors(intra_use_recon_neighbours ? recon_pic : src_pic,
                                mb_origin_x,
                                mb_origin_y,
                                size,
                                input_pic->width,
                                input_pic->height,
                                bd,
                                above16,
                                left16);
            // fast (DC only + sad ) path
            const PREDICTION_MODE intra_mode_end = intra_dc_sad_path ? DC_PRED : pcs->tpl_ctrls.intra_mode_end;
            for (PREDICTION_MODE intra_mode = DC_PRED; intra_mode <= intra_mode_end; ++intra_mode) {
                tpl_av2_intra_pred(pcs->av2_cm,
                                   bd,
                                   intra_mode,
                                   tx_size,
                                   mb_origin_x,
                                   mb_origin_y,
                                   input_pic->width,
                                   input_pic->height,
                                   above16,
                                   left16,
                                   pred16,
                                   size);

                // Distortion
                int64_t intra_cost;
                if (pcs->tpl_ctrls.use_sad_in_src_search) {
                    intra_cost = vfp->sdf(src16, size, pred16, size);
                } else {
                    avm_highbd_subtract_block(size, size, src_diff, size, src16, size, pred16, size, bd);
                    tpl_fwd_txfm(src_diff, size, coeff, tx_size, bd);
                    intra_cost = (int64_t)svt_aom_satd(coeff, size * size);
                }

                if (intra_cost < best_intra_cost) {
                    best_mode       = intra_mode;
                    best_intra_cost = intra_cost;
                    best_intra_mode = intra_mode;
                }
            }
        }

        //perform src based path if not yet done in previous TPL groups
        if (pcs->tpl_src_data_ready == 0) {
            int64_t inter_cost;
            //Inter Src path
            // TPL stats grid of this frame, for the neighbour MVs
            const TplDepFrame* tpl_frame = &pcs->pa_me_data->tpl_frame;
            const uint8_t      mis_log2  = tpl_stats_block_mis_log2(pcs);
            const int          mi_row    = mb_origin_y >> MI_SIZE_LOG2;
            const int          mi_col    = mb_origin_x >> MI_SIZE_LOG2;
            const int          mi_size   = (int)size >> MI_SIZE_LOG2;
            me_mb_offset = svt_aom_get_me_block_offset(
                mb_origin_x, mb_origin_y, block_size, pcs->enable_me_8x8, pcs->enable_me_16x16);
            const MeCandidate* me_results       = pcs->pa_me_data->me_results[sb_index];
            const MeCandidate* me_block_results = &me_results[me_mb_offset * pcs->pa_me_data->max_cand];
            for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
                assert(pcs->slice_type != I_SLICE);
                const MeCandidate* me_cand = &me_block_results[ref];
                if (!svt_aom_me_cand_valid(me_cand)) {
                    continue;
                }

                //exclude this cand if the reference is within the sliding window and does not have valid TPL recon data
                const int32_t ref_grp_idx = pcs->tpl_data.ref_tpl_group_idx[ref];
                if (ref_grp_idx > 0 && pcs->tpl_data.base_pcs->tpl_valid_pic[ref_grp_idx] == 0) {
                    continue;
                }
                ref_pic_ptr = (PictureBufferDesc*)pcs->tpl_data.tpl_ref_ds_ptr_array[ref].picture_ptr;

                // Start points: PA-ME, then this reference's TPL MV for the above and left blocks
                int16_t cand_x[3], cand_y[3];
                int     cand_count = 0;
                int_mv  nb_mvs[2];
                int     nb_count = 0;
                if (mi_row >= mi_size) {
                    nb_mvs[nb_count++] =
                        tpl_frame->tpl_stats_ptr[av2_tpl_ptr_pos(mi_row - mi_size, mi_col, tpl_frame->stride, mis_log2)]
                            .mv[ref];
                }
                if (mi_col >= mi_size) {
                    nb_mvs[nb_count++] =
                        tpl_frame->tpl_stats_ptr[av2_tpl_ptr_pos(mi_row, mi_col - mi_size, tpl_frame->stride, mis_log2)]
                            .mv[ref];
                }
                for (int c = -1; c < nb_count && cand_count < pcs->tpl_ctrls.max_mv_starts; c++) {
                    if (c >= 0 && nb_mvs[c].as_int == INVALID_MV) {
                        continue;
                    }
                    x_curr_mv = c < 0 ? (me_cand->mv.x) * 8 : (int16_t)(GET_MV_RAWPEL(nb_mvs[c].as_mv.col) * 8);
                    y_curr_mv = c < 0 ? (me_cand->mv.y) * 8 : (int16_t)(GET_MV_RAWPEL(nb_mvs[c].as_mv.row) * 8);
                    // Same full-pel start, same result
                    int dup = 0;
                    for (int i = 0; i < cand_count; i++) {
                        dup |= cand_x[i] == x_curr_mv && cand_y[i] == y_curr_mv;
                    }
                    if (!dup) {
                        cand_x[cand_count]   = x_curr_mv;
                        cand_y[cand_count++] = y_curr_mv;
                    }
                }

                // Perform sub-pel search from each start point; the candidate with the lowest error wins. A +/-2 pel range keeps
                // the search and filter taps within the patch margin (the patch load clamps to the padded reference).
                const SubpelMvLimits limits    = {.col_min = -16, .col_max = 16, .row_min = -16, .row_max = 16};
                int                  best_cand = 0;
                MV                   rel_mv    = {0, 0};
                unsigned int         best_err  = UINT32_MAX;
                const uint16_t*      ref_patch  = patch;
                int                  ref_stride = TPL_INTER_STRIDE;
                for (int i = 0; i < cand_count; i++) {
                    ref_patch = tpl_load_ref_patch(ref_pic_ptr,
                                                   (int)mb_origin_x + (cand_x[i] >> 3),
                                                   (int)mb_origin_y + (cand_y[i] >> 3),
                                                   size,
                                                   patch,
                                                   &ref_stride);
                    unsigned int err;
                    const MV     rel = tpl_av2_subpel_search(
                        pcs->av2_cm, tpl_xd, &pcs->tpl_ctrls, vfp, ref_patch, ref_stride, src16, size, &limits, &err);
                    if (err < best_err) {
                        best_err  = err;
                        best_cand = i;
                        rel_mv    = rel;
                    }
                }
                if (best_cand != cand_count - 1) {
                    ref_patch = tpl_load_ref_patch(ref_pic_ptr,
                                                   (int)mb_origin_x + (cand_x[best_cand] >> 3),
                                                   (int)mb_origin_y + (cand_y[best_cand] >> 3),
                                                   size,
                                                   patch,
                                                   &ref_stride);
                }
                Mv best_mv             = {{cand_x[best_cand] + rel_mv.col, cand_y[best_cand] + rel_mv.row}};
                ref_mvs[ref].as_mv.row = best_mv.y;
                ref_mvs[ref].as_mv.col = best_mv.x;

                // Prediction: AVM filter for sub-pel, else straight from the patch
                const uint16_t* pred;
                int             pred_stride;
                if (rel_mv.row || rel_mv.col) {
                    tpl_av2_inter_pred(&sf, ref_patch, ref_stride, rel_mv, size, bd, pred16);
                    pred        = pred16;
                    pred_stride = size;
                } else {
                    pred        = ref_patch + TPL_INTER_MARGIN * ref_stride + TPL_INTER_MARGIN;
                    pred_stride = ref_stride;
                }

                if (pcs->tpl_ctrls.use_sad_in_src_search) {
                    inter_cost = vfp->sdf(src16, size, pred, pred_stride);
                } else {
                    avm_highbd_subtract_block(size, size, src_diff, size, src16, size, pred, pred_stride, bd);
                    tpl_fwd_txfm(src_diff, size, coeff, tx_size, bd);

                    inter_cost = (int64_t)svt_aom_satd(coeff, size * size);
                }

                if (inter_cost < best_inter_cost) {
                    if (!pcs->tpl_ctrls.use_sad_in_src_search) {
                        svt_memcpy(best_coeff, coeff, sizeof(best_coeff));
                    } else {
                        for (uint32_t i = 0; i < size; i++) {
                            memcpy(best_pred16 + i * size, pred + i * pred_stride, size * sizeof(*pred));
                        }
                    }

                    best_ref_poc    = pcs->tpl_data.tpl_ref_ds_ptr_array[ref].picture_number;
                    best_rf_idx     = ref;
                    best_inter_cost = inter_cost;
                    final_best_mv   = best_mv;
                }
            } // rf_idx

            if (best_rf_idx != -1) {
                uint16_t eob = 0;

                if (pcs->tpl_ctrls.use_sad_in_src_search) {
                    avm_highbd_subtract_block(size, size, src_diff, size, src16, size, best_pred16, size, bd);
                    tpl_fwd_txfm(src_diff, size, best_coeff, tx_size, bd);
                }

                get_quantize_error(&mb_plane, bd, best_coeff, qcoeff, dqcoeff, tx_size, &eob, &recon_error, &sse);

                int64_t rate_cost    = pcs->tpl_ctrls.compute_rate ? rate_estimator(qcoeff, eob, tx_size) : 0;
                tpl_stats.srcrf_rate = rate_cost;
                tpl_stats.srcrf_dist = recon_error << TPL_DEP_COST_SCALE_LOG2;
            }
            if (scs->tpl_lad_mg > 0) {
                //store src based stats
                tpl_src_stats_buffer->srcrf_dist      = tpl_stats.srcrf_dist;
                tpl_src_stats_buffer->srcrf_rate      = tpl_stats.srcrf_rate;
                tpl_src_stats_buffer->mv              = final_best_mv;
                tpl_src_stats_buffer->best_rf_idx     = best_rf_idx;
                tpl_src_stats_buffer->ref_frame_poc   = best_ref_poc;
                tpl_src_stats_buffer->best_inter_cost = best_inter_cost;
            }
        } else {
            // get src based stats from previously computed data
            tpl_stats.srcrf_dist = tpl_src_stats_buffer->srcrf_dist;
            tpl_stats.srcrf_rate = tpl_src_stats_buffer->srcrf_rate;
            final_best_mv        = tpl_src_stats_buffer->mv;
            best_rf_idx          = tpl_src_stats_buffer->best_rf_idx;
            best_ref_poc         = tpl_src_stats_buffer->ref_frame_poc;
            best_inter_cost      = tpl_src_stats_buffer->best_inter_cost;
        }

        if (best_inter_cost < best_intra_cost) {
            best_mode = SV1_NEWMV;
        }
        if (scs->tpl_lad_mg > 0) {
            tpl_src_stats_buffer->best_mode       = best_mode;
            tpl_src_stats_buffer->best_intra_mode = best_intra_mode;
            tpl_src_stats_buffer->best_intra_cost = best_intra_cost;
        }

        //Recon path
        if (best_mode == SV1_NEWMV) {
            // inter recon with rec_picture as reference pic
            uint64_t ref_poc = best_ref_poc;

            if (pcs->tpl_data.ref_in_slide_window[best_rf_idx]) {
                uint32_t ref_frame_idx = 0;
                while (ref_frame_idx < MAX_TPL_LA_SW && enc_ctx->poc_map_idx[ref_frame_idx] != ref_poc) {
                    ref_frame_idx++;
                }
                assert(ref_frame_idx != MAX_TPL_LA_SW);
                ref_pic_ptr = enc_ctx->mc_flow_rec_picture_buffer[ref_frame_idx];
            } else {
                ref_pic_ptr = (PictureBufferDesc*)pcs->tpl_data.tpl_ref_ds_ptr_array[best_rf_idx].picture_ptr;
            }
            tpl_inter_pred_from_ref(ref_pic_ptr, &sf, mb_origin_x, mb_origin_y, size, final_best_mv, bd, patch, dst16);
        } else {
            // intra recon; the intra search already loaded the recon neighbours
            if (disable_intra_pred || !intra_use_recon_neighbours) {
                tpl_intra_neighbors(recon_pic,
                                    mb_origin_x,
                                    mb_origin_y,
                                    size,
                                    input_pic->width,
                                    input_pic->height,
                                    bd,
                                    above16,
                                    left16);
            }
            tpl_av2_intra_pred(pcs->av2_cm,
                               bd,
                               intra_dc_sad_path ? DC_PRED : best_intra_mode,
                               tx_size,
                               mb_origin_x,
                               mb_origin_y,
                               input_pic->width,
                               input_pic->height,
                               above16,
                               left16,
                               dst16,
                               size);
        }

        avm_highbd_subtract_block(size, size, src_diff, size, src16, size, dst16, size, bd);
        tpl_fwd_txfm(src_diff, size, coeff, tx_size, bd);

        uint16_t eob = 0;

        get_quantize_error(&mb_plane, bd, coeff, qcoeff, dqcoeff, tx_size, &eob, &recon_error, &sse);
        int64_t rate_cost = pcs->tpl_ctrls.compute_rate ? rate_estimator(qcoeff, eob, tx_size) : 0;

        if (!disable_intra_pred || (pcs->tpl_data.is_ref)) {
            if (eob) {
                tpl_inv_txfm(dqcoeff, dst16, size, tx_size, eob, bd);
            }
        }
        tpl_store_block(recon_pic, mb_origin_x, mb_origin_y, size, dst16);

        tpl_stats.recrf_dist = recon_error << TPL_DEP_COST_SCALE_LOG2;
        tpl_stats.recrf_rate = rate_cost;
        if (best_mode != SV1_NEWMV) {
            tpl_stats.srcrf_dist = recon_error << TPL_DEP_COST_SCALE_LOG2;
            tpl_stats.srcrf_rate = rate_cost;
        }

        tpl_stats.recrf_dist = AOMMAX(tpl_stats.srcrf_dist, tpl_stats.recrf_dist);
        tpl_stats.recrf_rate = AOMMAX(tpl_stats.srcrf_rate, tpl_stats.recrf_rate);
        int32_t ref_idx      = -1;
        if (pcs->tpl_data.tpl_slice_type != I_SLICE && best_rf_idx != -1) {
            tpl_stats.mv = final_best_mv;
            ref_idx      = best_rf_idx;
        }

        // Motion flow dependency dispenser.
        result_model_store(pcs, &tpl_stats, ref_idx, ref_mvs, mb_origin_x, mb_origin_y, size);
    }
}

#define TPL_TASKS_MDC_INPUT 0
#define TPL_TASKS_ENCDEC_INPUT 1
#define TPL_TASKS_CONTINUE 2

/*
   Assign TPL dispenser segments
*/
static bool assign_tpl_segments(EncDecSegments* segmentPtr, uint16_t* segmentInOutIndex, TplDispResults* taskPtr,
                                int32_t frame_idx, Fifo* srmFifoPtr, SvtErrorType* status) {
    bool     continue_processing_flag = false;
    *status                           = SVT_ErrorNone;
    uint32_t row_segment_index        = 0;
    uint32_t segment_index;
    uint32_t right_segment_index;
    uint32_t bottom_left_segment_index;

    int16_t feedback_row_index = -1;

    uint32_t self_assigned = false;

    //static FILE *trace = 0;
    //
    //if(trace == 0) {
    //    trace = fopen("seg-trace.txt","w");
    //}

    switch (taskPtr->input_type) {
    case TPL_TASKS_MDC_INPUT:

        // The entire picture is provided by the MDC process, so
        //   no logic is necessary to clear input dependencies.
        for (uint32_t row_index = 0; row_index < segmentPtr->segment_row_count; ++row_index) {
            segmentPtr->row_array[row_index].current_seg_index = segmentPtr->row_array[row_index].starting_seg_index;
        }

        // Start on Segment 0 immediately
        *segmentInOutIndex  = segmentPtr->row_array[0].current_seg_index;
        taskPtr->input_type = TPL_TASKS_CONTINUE;
        ++segmentPtr->row_array[0].current_seg_index;
        continue_processing_flag = true;
        break;

    case TPL_TASKS_ENCDEC_INPUT:
        // Start on the assigned row immediately
        *segmentInOutIndex  = segmentPtr->row_array[taskPtr->enc_dec_segment_row].current_seg_index;
        taskPtr->input_type = TPL_TASKS_CONTINUE;
        ++segmentPtr->row_array[taskPtr->enc_dec_segment_row].current_seg_index;
        continue_processing_flag = true;
        break;

    case TPL_TASKS_CONTINUE:

        // Update the Dependency List for Right and Bottom Neighbors
        segment_index     = *segmentInOutIndex;
        row_segment_index = segment_index / segmentPtr->segment_band_count;

        right_segment_index       = segment_index + 1;
        bottom_left_segment_index = segment_index + segmentPtr->segment_band_count;

        // Right Neighbor
        if (segment_index < segmentPtr->row_array[row_segment_index].ending_seg_index) {
            svt_block_on_mutex(segmentPtr->row_array[row_segment_index].assignment_mutex);

            --segmentPtr->dep_map.dependency_map[right_segment_index];

            if (segmentPtr->dep_map.dependency_map[right_segment_index] == 0) {
                *segmentInOutIndex = segmentPtr->row_array[row_segment_index].current_seg_index;
                ++segmentPtr->row_array[row_segment_index].current_seg_index;
                self_assigned            = true;
                continue_processing_flag = true;
            }

            svt_release_mutex(segmentPtr->row_array[row_segment_index].assignment_mutex);
        }

        // Bottom-left Neighbor
        if (row_segment_index < segmentPtr->segment_row_count - 1 &&
            bottom_left_segment_index >= segmentPtr->row_array[row_segment_index + 1].starting_seg_index) {
            svt_block_on_mutex(segmentPtr->row_array[row_segment_index + 1].assignment_mutex);

            --segmentPtr->dep_map.dependency_map[bottom_left_segment_index];

            if (segmentPtr->dep_map.dependency_map[bottom_left_segment_index] == 0) {
                if (self_assigned == true) {
                    feedback_row_index = (int16_t)row_segment_index + 1;
                } else {
                    *segmentInOutIndex = segmentPtr->row_array[row_segment_index + 1].current_seg_index;
                    ++segmentPtr->row_array[row_segment_index + 1].current_seg_index;
                    continue_processing_flag = true;
                }
            }
            svt_release_mutex(segmentPtr->row_array[row_segment_index + 1].assignment_mutex);
        }

        if (feedback_row_index > 0) {
            ObjectWrapper* out_results_wrapper = NULL;

            *status = svt_get_empty_object(srmFifoPtr, &out_results_wrapper);
            if (*status != SVT_ErrorNone) {
                return false;
            }

            TplDispResults* out_results = (TplDispResults*)out_results_wrapper->object_ptr;
            out_results->input_type     = TPL_TASKS_ENCDEC_INPUT;

            out_results->enc_dec_segment_row = feedback_row_index;
            out_results->tile_group_index    = taskPtr->tile_group_index;
            out_results->qIndex              = taskPtr->qIndex;

            out_results->pcs_wrapper = taskPtr->pcs_wrapper;
            out_results->pcs         = taskPtr->pcs;
            out_results->frame_index = frame_idx;
            svt_post_full_object(out_results_wrapper);
        }

        break;

    default:
        break;
    }

    return continue_processing_flag;
}

static void tpl_dispenser_st(EncodeContext* enc_ctx, SequenceControlSet* scs, PictureParentControlSet* pcs,
                             int32_t frame_idx, int32_t q_index, MACROBLOCKD* tpl_xd) {
    for (uint32_t sb_index = 0; sb_index < pcs->b64_total_count; ++sb_index) {
        tpl_mc_flow_dispenser_sb_generic(enc_ctx,
                                         scs,
                                         pcs,
                                         frame_idx,
                                         sb_index,
                                         q_index,
                                         is_b64_complete(pcs, sb_index) ? pcs->tpl_ctrls.dispenser_search_level : 0,
                                         tpl_xd);
    }
}

/************************************************
 * Genrate TPL MC Flow Dispenser  Based on Lookahead
 ** LAD Window: sliding window size
 ************************************************/

static void tpl_mc_flow_dispenser(EncodeContext* enc_ctx, SequenceControlSet* scs, int32_t* base_rdmult,
                                  PictureParentControlSet* pcs, int32_t frame_idx,
                                  SourceBasedOperationsContext* context_ptr) {
    PictureBufferDesc* recon_pic = enc_ctx->mc_flow_rec_picture_buffer[frame_idx];

    // Leaf-frame q, then the per-layer TPL offset
    int32_t qIndex = scs->static_config.qp;

    const SvtBitDepth bit_depth  = (SvtBitDepth)scs->static_config.encoder_bit_depth;
    const int         max_qindex = MAXQ_FOR_GIVEN_BIT_DEPTH(bit_depth);
    qIndex                       = AOMMIN(max_qindex, qIndex);

    static const double delta_rate_new[7][6] = {
        {1.0, 1.0, 1.0, 1.0, 1.0, 1.0}, // 1L
        {0.6, 1.0, 1.0, 1.0, 1.0, 1.0}, // 2L
        {0.6, 0.8, 1.0, 1.0, 1.0, 1.0}, // 3L
        {0.6, 0.8, 0.9, 1.0, 1.0, 1.0}, // 4L
        {0.35, 0.6, 0.8, 0.9, 1.0, 1.0}, //5L
        {0.35, 0.6, 0.8, 0.9, 0.95, 1.0} //6L
    };
    double q_val;
    q_val = svt_av2_convert_qindex_to_q(qIndex, bit_depth);
    int32_t delta_qindex;
    if (pcs->tpl_data.tpl_slice_type == I_SLICE) {
        delta_qindex = svt_av2_compute_qdelta(q_val, q_val * 0.25, 0, max_qindex, bit_depth);
    } else {
        delta_qindex = svt_av2_compute_qdelta(
            q_val,
            q_val * delta_rate_new[pcs->hierarchical_levels][pcs->tpl_data.tpl_temporal_layer_index],
            0,
            max_qindex,
            bit_depth);
    }
    // The lossless q-index 0 has the q of q-index 17, so the delta from it can be negative
    qIndex = AOMMAX(qIndex + delta_qindex, 0);

    const int rdmult = av2_compute_rd_mult_based_on_qindex_bit_depth(
        pcs->av2_cm,
        qIndex,
        1,
        pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
        scs->static_config.encoder_bit_depth);
    *base_rdmult = rdmult;

    {
        // reset number of TPLed sbs per pic
        pcs->tpl_disp_coded_sb_count = 0;

#if CONFIG_SINGLE_THREAD_KERNEL
        if (scs->lp == 1) {
            tpl_dispenser_st(enc_ctx, scs, pcs, frame_idx, qIndex, context_ptr->tpl_xd);
        } else
#endif
        {
            ObjectWrapper* out_results_wrapper = NULL;

            // TPL dispenser kernel
            if (svt_get_empty_object(context_ptr->sbo_output_fifo_ptr, &out_results_wrapper) != SVT_ErrorNone) {
                return;
            }

            TplDispResults* out_results = (TplDispResults*)out_results_wrapper->object_ptr;
            // out_results->pcs_wrapper = pcs->p_pcs_wrapper_ptr;
            out_results->pcs              = pcs;
            out_results->input_type       = TPL_TASKS_MDC_INPUT;
            out_results->tile_group_index = /*tile_group_idx*/ 0;

            out_results->frame_index = frame_idx;
            out_results->qIndex      = qIndex;

            svt_post_full_object(out_results_wrapper);

            svt_block_on_semaphore(pcs->tpl_disp_done_semaphore); // we can do all in // ?
        }
    }

    // padding current recon picture
    if (recon_pic->packed_flag) {
        svt_aom_generate_padding16_bit((uint16_t*)recon_pic->y_buffer,
                                       recon_pic->y_stride,
                                       recon_pic->width,
                                       recon_pic->height,
                                       recon_pic->border,
                                       recon_pic->border);
    } else {
        svt_aom_generate_padding(recon_pic->y_buffer,
                                 recon_pic->y_stride,
                                 recon_pic->width,
                                 recon_pic->height,
                                 recon_pic->border,
                                 recon_pic->border);
    }

    return;
}

// tpl_model_update: propagate this frame's dependency into its references
void tpl_mc_flow_synthesizer(PictureParentControlSet* pcs_array[MAX_TPL_LA_SW], int32_t frame_idx,
                             uint8_t frames_in_sw) {
    TplDepFrame* frames[MAX_TPL_LA_SW];
    for (int i = 0; i < frames_in_sw; i++) {
        frames[i] = &pcs_array[i]->pa_me_data->tpl_frame;
    }
    TplParams tpl_data;
    memset(&tpl_data, 0, sizeof(tpl_data));
    tpl_data.tpl_frame                = frames;
    tpl_data.tpl_stats_block_mis_log2 = tpl_stats_block_mis_log2(pcs_array[frame_idx]);

    const TplDepFrame* tpl_frame = frames[frame_idx];
    const BLOCK_SIZE   bsize     = pcs_array[frame_idx]->tpl_ctrls.synth_blk_size == 32 ? BLOCK_32X32 : BLOCK_16X16;
    const int          mi_height = mi_size_high[bsize];
    const int          mi_width  = mi_size_wide[bsize];

    for (int mi_row = 0; mi_row < tpl_frame->mi_rows; mi_row += mi_height) {
        for (int mi_col = 0; mi_col < tpl_frame->mi_cols; mi_col += mi_width) {
            tpl_model_update(&tpl_data, mi_row, mi_col, bsize, frame_idx, frames_in_sw);
        }
    }
}

void svt_aom_generate_r0beta(PictureParentControlSet* pcs) {
    Av1Common*          cm                    = pcs->av1_cm;
    SequenceControlSet* scs                   = pcs->scs;
    int64_t             recrf_dist_base_sum   = 0;
    int64_t             mc_dep_delta_base_sum = 0;
    int64_t             mc_dep_cost_base      = 0;
    const int32_t       shift = pcs->tpl_ctrls.synth_blk_size == 8 ? 1 : pcs->tpl_ctrls.synth_blk_size == 16 ? 2 : 3;
    const int32_t       step  = 1 << (shift);
    const int32_t       col_step_sr           = step;
    // Full (unscaled) resolution size should be used here.
    const int32_t mi_cols_sr = ((pcs->enhanced_unscaled_pic->width + 15) / 16) << 2; // picture column boundary
    const int32_t mi_rows    = ((pcs->enhanced_unscaled_pic->height + 15) / 16) << 2; // picture row boundary
    int64_t       count      = 0;
    int64_t       max_dist   = 0;

    for (int row = 0; row < cm->mi_rows; row += step) {
        for (int col = 0; col < mi_cols_sr; col += col_step_sr) {
            const TplDepStats* tpl_stats_ptr =
                &pcs->pa_me_data->tpl_frame
                     .tpl_stats_ptr[(row >> shift) * pcs->pa_me_data->tpl_frame.stride + (col >> shift)];
            int64_t mc_dep_delta = RDCOST(
                pcs->pa_me_data->base_rdmult, tpl_stats_ptr->mc_dep_rate, tpl_stats_ptr->mc_dep_dist);
            recrf_dist_base_sum += tpl_stats_ptr->recrf_dist;
            mc_dep_delta_base_sum += mc_dep_delta;
            count++;
            if (mc_dep_delta > max_dist) {
                max_dist = mc_dep_delta;
            }
        }
    }

    mc_dep_cost_base = (recrf_dist_base_sum << RDDIV_BITS) + mc_dep_delta_base_sum;
    if (mc_dep_cost_base != 0) {
        pcs->r0 = ((double)(recrf_dist_base_sum << (RDDIV_BITS))) / mc_dep_cost_base;
        // If there are outlier blocks responsible for most of the propagation, set r0 to 1.0 to indicate
        // no error propagation, as the result may not be reliable.
        if (max_dist > (mc_dep_delta_base_sum / count) * 100 && max_dist > (mc_dep_delta_base_sum * 9 / 10)) {
            pcs->r0 = 1.0;
        }
        pcs->tpl_is_valid = 1;
    } else {
        pcs->tpl_is_valid = 0;
    }
#if DEBUG_TPL
    SVT_LOG("svt_aom_generate_r0beta ------> poc %ld\t%.0f\t%.5f\tbase_rdmult=%d\n",
            pcs->picture_number,
            (double)mc_dep_cost_base,
            pcs->r0,
            pcs->pa_me_data->base_rdmult);
#endif
    generate_lambda_scaling_factor(pcs, mc_dep_cost_base);

    const uint16_t frame_sb_size     = block_size_wide[svt_aom_get_frame_sb_bsize(scs, pcs->slice_type)];
    const int32_t  sb_mi_sz          = (int32_t)(frame_sb_size >> 2);
    const uint32_t picture_sb_width  = (uint32_t)((pcs->aligned_width + frame_sb_size - 1) / frame_sb_size);
    const uint32_t picture_sb_height = (uint32_t)((pcs->aligned_height + frame_sb_size - 1) / frame_sb_size);
    const int32_t  mi_high           = sb_mi_sz; // sb size in 4x4 units
    const int32_t  mi_wide           = sb_mi_sz;
    for (uint32_t sb_y = 0; sb_y < picture_sb_height; ++sb_y) {
        for (uint32_t sb_x = 0; sb_x < picture_sb_width; ++sb_x) {
            uint16_t  mi_row           = (uint16_t)(sb_y * sb_mi_sz);
            uint16_t  mi_col           = (uint16_t)(sb_x * sb_mi_sz);
            int64_t   recrf_dist_sum   = 0;
            int64_t   mc_dep_delta_sum = 0;
            const int mi_col_sr        = mi_col;
            const int mi_col_end_sr    = mi_col + mi_wide;
            const int row_step         = step;

            // loop all mb in the sb
            for (int row = mi_row; row < mi_row + mi_high; row += row_step) {
                for (int col = mi_col_sr; col < mi_col_end_sr; col += col_step_sr) {
                    if (row >= mi_rows || col >= mi_cols_sr) {
                        continue;
                    }

                    int                index = (row >> shift) * pcs->pa_me_data->tpl_frame.stride + (col >> shift);
                    const TplDepStats* tpl_stats_ptr = &pcs->pa_me_data->tpl_frame.tpl_stats_ptr[index];
                    int64_t            mc_dep_delta  = RDCOST(
                        pcs->pa_me_data->base_rdmult, tpl_stats_ptr->mc_dep_rate, tpl_stats_ptr->mc_dep_dist);
                    recrf_dist_sum += tpl_stats_ptr->recrf_dist;
                    mc_dep_delta_sum += mc_dep_delta;
                }
            }
            double beta = 1.0;
            if (recrf_dist_sum > 0) {
                double rk = ((double)(recrf_dist_sum << (RDDIV_BITS))) /
                    ((recrf_dist_sum << RDDIV_BITS) + mc_dep_delta_sum);
                beta = (pcs->r0 / rk);
                assert(beta > 0.0);
            }
            pcs->pa_me_data->tpl_beta[sb_y * picture_sb_width + sb_x] = beta;
        }
    }
    return;
}

/************************************************
 * Allocate and initialize buffers needed for tpl
 ************************************************/
static SvtErrorType init_tpl_buffers(EncodeContext* enc_ctx) {
    for (int frame_idx = 0; frame_idx < MAX_TPL_LA_SW; frame_idx++) {
        enc_ctx->poc_map_idx[frame_idx]                = -1;
        enc_ctx->mc_flow_rec_picture_buffer[frame_idx] = NULL;
    }
    return SVT_ErrorNone;
}

/************************************************
* init tpl tpl_disp_segment_ctrl
************************************************/
static void init_tpl_segments(SequenceControlSet* scs, PictureParentControlSet* pcs,
                              PictureParentControlSet** pcs_array, int32_t frames_in_sw) {
    for (int32_t frame_idx = 0; frame_idx < frames_in_sw; frame_idx++) {
        uint32_t enc_dec_seg_col_cnt = scs->tpl_segment_col_count_array;
        uint32_t enc_dec_seg_row_cnt = scs->tpl_segment_row_count_array;

        const int tile_cols       = pcs->av1_cm->tiles_info.tile_cols;
        const int tile_rows       = pcs->av1_cm->tiles_info.tile_rows;
        uint8_t   tile_group_cols = MIN(tile_cols, scs->tile_group_col_count_array);
        uint8_t   tile_group_rows = MIN(tile_rows, scs->tile_group_row_count_array);

        // Valid when only one tile used
        // TPL segments + tiles (not working)
        // TPL segments are 64x64 SB based
        uint16_t pic_width_in_b64;
        uint16_t pic_height_in_b64;
        pic_width_in_b64  = (pcs->aligned_width + scs->b64_size - 1) / scs->b64_size;
        pic_height_in_b64 = (pcs->aligned_height + scs->b64_size - 1) / scs->b64_size;
        if (tile_group_cols * tile_group_rows > 1) {
            enc_dec_seg_col_cnt = MIN(enc_dec_seg_col_cnt, (uint8_t)(pic_width_in_b64 / tile_group_cols));
            enc_dec_seg_row_cnt = MIN(enc_dec_seg_row_cnt, (uint8_t)(pic_height_in_b64 / tile_group_rows));
        }
        // Init segments within the tile group
        int sb_size_log2 = mi_size_wide_log2[BLOCK_64X64];

        uint8_t tile_group_col_start_tile_idx[1024];
        uint8_t tile_group_row_start_tile_idx[1024];

        // Get the tile start index for tile group
        for (uint8_t c = 0; c <= tile_group_cols; c++) {
            tile_group_col_start_tile_idx[c] = c * tile_cols / tile_group_cols;
        }
        for (uint8_t r = 0; r <= tile_group_rows; r++) {
            tile_group_row_start_tile_idx[r] = r * tile_rows / tile_group_rows;
        }

        for (uint8_t r = 0; r < tile_group_rows; r++) {
            for (uint8_t c = 0; c < tile_group_cols; c++) {
                uint16_t tile_group_idx            = r * tile_group_cols + c;
                uint16_t top_left_tile_col_idx     = tile_group_col_start_tile_idx[c];
                uint16_t top_left_tile_row_idx     = tile_group_row_start_tile_idx[r];
                uint16_t bottom_right_tile_col_idx = tile_group_col_start_tile_idx[c + 1];
                uint16_t bottom_right_tile_row_idx = tile_group_row_start_tile_idx[r + 1];

                TileGroupInfo* tg_info_ptr = &pcs_array[frame_idx]->tile_group_info[tile_group_idx];

                tg_info_ptr->tile_group_tile_start_x = top_left_tile_col_idx;
                tg_info_ptr->tile_group_tile_end_x   = bottom_right_tile_col_idx;

                tg_info_ptr->tile_group_tile_start_y = top_left_tile_row_idx;
                tg_info_ptr->tile_group_tile_end_y   = bottom_right_tile_row_idx;

                tg_info_ptr->tile_group_sb_start_x = pcs->av1_cm->tiles_info.tile_col_start_mi[top_left_tile_col_idx] >>
                    sb_size_log2;
                tg_info_ptr->tile_group_sb_start_y = pcs->av1_cm->tiles_info.tile_row_start_mi[top_left_tile_row_idx] >>
                    sb_size_log2;

                // Get the SB end of the bottom right tile
                tg_info_ptr->tile_group_sb_end_x = pic_width_in_b64;
                //(pcs->av1_cm->tiles_info.tile_col_start_mi[bottom_right_tile_col_idx] >>
                //    sb_size_log2);
                tg_info_ptr->tile_group_sb_end_y = pic_height_in_b64;
                //(pcs->av1_cm->tiles_info.tile_row_start_mi[bottom_right_tile_row_idx] >>
                //    sb_size_log2);

                // Get the width/height of tile group in SB
                tg_info_ptr->tile_group_height_in_sb = tg_info_ptr->tile_group_sb_end_y -
                    tg_info_ptr->tile_group_sb_start_y;
                tg_info_ptr->tile_group_width_in_sb = tg_info_ptr->tile_group_sb_end_x -
                    tg_info_ptr->tile_group_sb_start_x;

                svt_aom_enc_dec_segments_init(pcs_array[frame_idx]->tpl_disp_segment_ctrl[tile_group_idx],
                                              enc_dec_seg_col_cnt,
                                              enc_dec_seg_row_cnt,
                                              tg_info_ptr->tile_group_width_in_sb,
                                              tg_info_ptr->tile_group_height_in_sb);
            }
        }
    }
}

typedef struct TplRefList {
    ObjectWrapper* ref;
    int32_t        frame_idx;
    uint8_t        refresh_frame_mask;
    bool           is_valid;
} TplRefList;

/************************************************
 * Genrate TPL MC Flow Based on frames in the tpl group
 ************************************************/
static SvtErrorType tpl_mc_flow(EncodeContext* enc_ctx, SequenceControlSet* scs, PictureParentControlSet* pcs,
                                SourceBasedOperationsContext* context_ptr) {
    SvtErrorType return_error         = SVT_ErrorNone;
    int32_t      frames_in_sw         = MIN(MAX_TPL_LA_SW, pcs->tpl_group_size);
    // wait for PA ME to be done.
    for (uint32_t i = 1; i < pcs->tpl_group_size; i++) {
        svt_wait_cond_var(&pcs->tpl_group[i]->me_ready, 0);
    }
    pcs->tpl_is_valid = 0;
    init_tpl_buffers(enc_ctx);

    TplRefList tpl_ref_list[SV1_REF_FRAMES + 1]; // Buffer for each ref pic and current pic
    memset(tpl_ref_list, 0, sizeof(tpl_ref_list[0]) * (SV1_REF_FRAMES + 1));

    if (pcs->tpl_group[0]->tpl_data.tpl_temporal_layer_index == 0) {
        // no Tiles path
        if (scs->static_config.tile_rows == 0 && scs->static_config.tile_columns == 0) {
            init_tpl_segments(scs, pcs, pcs->tpl_group, frames_in_sw);
        }

        uint8_t tpl_on;
        enc_ctx->poc_map_idx[0] = pcs->tpl_group[0]->picture_number;
        //TPL main frame loop
        for (int32_t frame_idx = 0; frame_idx < frames_in_sw; frame_idx++) {
            enc_ctx->poc_map_idx[frame_idx] = pcs->tpl_group[frame_idx]->picture_number;
            // NREF need recon buffer for intra pred
            ObjectWrapper* ref_pic_wrapper = NULL;
            // Get Empty Reference Picture Object
            return_error = svt_get_empty_object(scs->enc_ctx->tpl_reference_picture_pool_fifo_ptr, &ref_pic_wrapper);
            if (return_error != SVT_ErrorNone) {
                goto cleanup;
            }
            // if resolution has changed, and the tpl_reference_picture settings do not match scs settings, update tpl reference params
            if (((TplReferenceObject*)ref_pic_wrapper->object_ptr)->ref_picture_ptr->max_width !=
                    scs->max_input_luma_width ||
                ((TplReferenceObject*)ref_pic_wrapper->object_ptr)->ref_picture_ptr->max_height !=
                    scs->max_input_luma_height) {
                svt_tpl_reference_param_update((TplReferenceObject*)ref_pic_wrapper->object_ptr, scs);
            }
            // Give the new Reference a nominal live_count of 1
            svt_object_inc_live_count(ref_pic_wrapper, 1);

            for (int i = 0; i < (SV1_REF_FRAMES + 1); i++) {
                // Get empty list entry
                if (!tpl_ref_list[i].is_valid) {
                    tpl_ref_list[i].ref                = ref_pic_wrapper;
                    tpl_ref_list[i].refresh_frame_mask = pcs->tpl_group[frame_idx]->is_ref
                        ? pcs->tpl_group[frame_idx]->av1_ref_signal.refresh_frame_mask
                        : 0;
                    tpl_ref_list[i].frame_idx          = frame_idx;
                    tpl_ref_list[i].is_valid           = true;
                    enc_ctx->mc_flow_rec_picture_buffer[frame_idx] =
                        ((TplReferenceObject*)ref_pic_wrapper->object_ptr)->ref_picture_ptr;
                    break;
                }
            }
            tpl_init_frame_stats(pcs->tpl_group[frame_idx]);
            tpl_on = pcs->tpl_valid_pic[frame_idx];
            if (tpl_on) {
                tpl_mc_flow_dispenser(enc_ctx,
                                      scs,
                                      &pcs->tpl_group[frame_idx]->pa_me_data->base_rdmult,
                                      pcs->tpl_group[frame_idx],
                                      frame_idx,
                                      context_ptr);
            }

            if (scs->tpl_lad_mg > 0) {
                if (tpl_on) {
                    pcs->tpl_group[frame_idx]->tpl_src_data_ready = 1;
                }
            }

            // Release references
            for (int i = 0; i < (SV1_REF_FRAMES + 1); i++) {
                // Get empty list entry
                if (tpl_ref_list[i].is_valid &&
                    (frame_idx != tpl_ref_list[i].frame_idx || tpl_ref_list[i].refresh_frame_mask == 0)) {
                    tpl_ref_list[i].refresh_frame_mask &= ~(
                        pcs->tpl_group[frame_idx]->av1_ref_signal.refresh_frame_mask);
                    if (tpl_ref_list[i].refresh_frame_mask == 0) {
                        svt_release_object(tpl_ref_list[i].ref);
                        tpl_ref_list[i].ref                                            = NULL;
                        enc_ctx->mc_flow_rec_picture_buffer[tpl_ref_list[i].frame_idx] = NULL;
                        tpl_ref_list[i].frame_idx                                      = -1;
                        tpl_ref_list[i].is_valid                                       = false;
                    }
                }
            }
        }

        // synthesizer
        for (int32_t frame_idx = frames_in_sw - 1; frame_idx >= 0; frame_idx--) {
            tpl_on = pcs->tpl_valid_pic[frame_idx];
            if (tpl_on) {
                tpl_mc_flow_synthesizer(pcs->tpl_group, frame_idx, frames_in_sw);
            }
        }
#if DEBUG_TPL

        for (int32_t frame_idx = 0; frame_idx < frames_in_sw; frame_idx++) {
            PictureParentControlSet* pcs_ptr_tmp      = pcs->tpl_group[frame_idx];
            Av1Common*               cm               = pcs->av1_cm;
            int64_t                  intra_cost_base  = 0;
            int64_t                  mc_dep_cost_base = 0;
#if FIX_R2R_TPL_IXX
            const int shift      = pcs->tpl_ctrls.synth_blk_size == 8 ? 1 : pcs->tpl_ctrls.synth_blk_size == 16 ? 2 : 3;
            const int step       = 1 << (shift);
            const int mi_cols_sr = ((pcs->aligned_width + 15) / 16) << 2;
#else
            const int shift      = pcs->tpl_ctrls.synth_blk_size == 8 ? 1 : pcs->tpl_ctrls.synth_blk_size == 16 ? 2 : 3;
            const int step       = 1 << (shift);
            const int mi_cols_sr = ((pcs_ptr_tmp->aligned_width + 15) / 16) << 2;
#endif
            for (int row = 0; row < cm->mi_rows; row += step) {
                for (int col = 0; col < mi_cols_sr; col += step) {
                    const TplDepStats* tpl_stats_ptr =
                        &pcs_ptr_tmp->pa_me_data->tpl_frame
                             .tpl_stats_ptr[(row >> shift) * pcs_ptr_tmp->pa_me_data->tpl_frame.stride +
                                            (col >> shift)];
                    int64_t mc_dep_delta = RDCOST(
                        pcs->pa_me_data->base_rdmult, tpl_stats_ptr->mc_dep_rate, tpl_stats_ptr->mc_dep_dist);
                    intra_cost_base += (tpl_stats_ptr->recrf_dist << RDDIV_BITS);
                    mc_dep_cost_base += (tpl_stats_ptr->recrf_dist << RDDIV_BITS) + mc_dep_delta;
                }
            }

            SVT_LOG(
                "After "
                "mc_flow_synthesizer:\tframe_indx:%d\tdisplayorder:%ld\tIntra:%lld\tmc_dep:%lld "
                "rdmult:%i\n",
                frame_idx,
                pcs_ptr_tmp->picture_number,
                intra_cost_base,
                mc_dep_cost_base,
                pcs->pa_me_data->base_rdmult);
        }
    }
#else
    }
#endif
cleanup:
    // Release un-released tpl references
    for (int i = 0; i < (SV1_REF_FRAMES + 1); i++) {
        // Get empty list entry
        if (tpl_ref_list[i].is_valid) {
            svt_release_object(tpl_ref_list[i].ref);
            tpl_ref_list[i].ref                                            = NULL;
            enc_ctx->mc_flow_rec_picture_buffer[tpl_ref_list[i].frame_idx] = NULL;
            tpl_ref_list[i].frame_idx                                      = -1;
            tpl_ref_list[i].refresh_frame_mask                             = 0;
            tpl_ref_list[i].is_valid                                       = false;
        }
    }

    bool release_pa_ref = true;
    for (uint32_t i = 0; i < pcs->tpl_group_size; i++) {
        if (release_pa_ref) {
            if (svt_aom_is_incomp_mg_frame(pcs->tpl_group[i])) {
                if (pcs->tpl_group[i]->ext_mg_id == pcs->ext_mg_id + 1) {
                    svt_aom_release_pa_reference_objects(scs, pcs->tpl_group[i]);
                }
            } else {
                if (pcs->tpl_group[i]->ext_mg_id == pcs->ext_mg_id) {
                    svt_aom_release_pa_reference_objects(scs, pcs->tpl_group[i]);
                }
            }
        }
        if (pcs->tpl_group[i]->non_tf_input) {
            SVT_DELETE(pcs->tpl_group[i]->non_tf_input);
        }
    }

    return return_error;
}

/*
   TPL dispenser kernel
   process one picture of TPL group
*/

SvtErrorType svt_aom_tpl_disp_kernel_iter(void* context) {
    TplDispenserContext* context_ptr = (TplDispenserContext*)context;
    ObjectWrapper*       in_results_wrapper_ptr;
    TplDispResults*      in_results_ptr;

    // Get Input Full Object
    const SvtErrorType status = svt_get_full_object(context_ptr->tpl_disp_input_fifo_ptr, &in_results_wrapper_ptr);
    if (status == SVT_NoErrorFifoShutdown) {
        return status;
    }

    in_results_ptr = (TplDispResults*)in_results_wrapper_ptr->object_ptr;

    PictureParentControlSet* pcs = in_results_ptr->pcs;

    SequenceControlSet* scs = (SequenceControlSet*)pcs->scs;

    int32_t frame_idx           = in_results_ptr->frame_index;
    context_ptr->coded_sb_count = 0;

    uint16_t        tile_group_width_in_sb = pcs->tile_group_info[0 /*context_ptr->tile_group_index*/] //  1 tile
                                                 .tile_group_width_in_sb;
    EncDecSegments* segments_ptr;

    segments_ptr = pcs->tpl_disp_segment_ctrl[0 /*context_ptr->tile_group_index*/]; //  1 tile
    // Segments
    uint16_t segment_index;

    uint8_t  b64_size        = (uint8_t)scs->b64_size;
    uint8_t  sb_size_log2    = (uint8_t)svt_log2f(b64_size);
    uint32_t pic_width_in_sb = (pcs->aligned_width + b64_size - 1) >> sb_size_log2;

    segment_index = 0;
    // no Tiles path
    if (scs->static_config.tile_rows == 0 && scs->static_config.tile_columns == 0) {
        SvtErrorType assign_status = SVT_ErrorNone;
        // segments loop
        while (assign_tpl_segments(segments_ptr,
                                   &segment_index,
                                   in_results_ptr,
                                   frame_idx,
                                   context_ptr->tpl_disp_fb_fifo_ptr,
                                   &assign_status) == true) {
            uint32_t x_sb_start_index;
            uint32_t y_sb_start_index;
            uint32_t sb_start_index;
            uint32_t sb_segment_count;
            uint32_t sb_segment_index;
            uint32_t segment_row_index;
            uint32_t segment_band_index;
            uint32_t segment_band_size;
            // SB Loop variables
            uint32_t x_sb_index;
            uint32_t y_sb_index;

            x_sb_start_index = segments_ptr->x_start_array[segment_index];
            y_sb_start_index = segments_ptr->y_start_array[segment_index];
            sb_start_index   = y_sb_start_index * tile_group_width_in_sb + x_sb_start_index;
            sb_segment_count = segments_ptr->valid_sb_count_array[segment_index];

            segment_row_index  = segment_index / segments_ptr->segment_band_count;
            segment_band_index = segment_index - segment_row_index * segments_ptr->segment_band_count;
            segment_band_size  = (segments_ptr->sb_band_count * (segment_band_index + 1) +
                                  segments_ptr->segment_band_count - 1) /
                segments_ptr->segment_band_count;

            for (y_sb_index = y_sb_start_index, sb_segment_index = sb_start_index;
                 sb_segment_index < sb_start_index + sb_segment_count;
                 ++y_sb_index) {
                for (x_sb_index = x_sb_start_index;
                     x_sb_index < tile_group_width_in_sb && (x_sb_index + y_sb_index < segment_band_size) &&
                     sb_segment_index < sb_start_index + sb_segment_count;
                     ++x_sb_index, ++sb_segment_index) {
                    uint16_t tile_group_y_sb_start =
                        pcs->tile_group_info[0 /*context_ptr->tile_group_index*/] //  1 tile
                            .tile_group_sb_start_y;
                    uint16_t tile_group_x_sb_start =
                        pcs->tile_group_info[0 /*context_ptr->tile_group_index*/] //  1 tile
                            .tile_group_sb_start_x;

                    context_ptr->sb_index = (uint16_t)((y_sb_index + tile_group_y_sb_start) * pic_width_in_sb +
                                                       x_sb_index + tile_group_x_sb_start);

                    // TPL dispenser per SB (64)
                    tpl_mc_flow_dispenser_sb_generic(
                        pcs->scs->enc_ctx,
                        scs,
                        pcs,
                        frame_idx,
                        context_ptr->sb_index,
                        in_results_ptr->qIndex,
                        is_b64_complete(pcs, context_ptr->sb_index) ? pcs->tpl_ctrls.dispenser_search_level : 0,
                        context_ptr->tpl_xd);
                    context_ptr->coded_sb_count++;
                }

                x_sb_start_index = (x_sb_start_index > 0) ? x_sb_start_index - 1 : 0;
            }
        }
        if (assign_status != SVT_ErrorNone) {
            svt_release_object(in_results_wrapper_ptr);
            return assign_status;
        }

        svt_block_on_mutex(pcs->tpl_disp_mutex);
        pcs->tpl_disp_coded_sb_count += (uint32_t)context_ptr->coded_sb_count;
        bool last_sb_flag = (pcs->b64_total_count == pcs->tpl_disp_coded_sb_count);

        svt_release_mutex(pcs->tpl_disp_mutex);
        if (last_sb_flag) {
            svt_post_semaphore(pcs->tpl_disp_done_semaphore);
        }
    } else {
        // Tiles path does not suupport segments
        tpl_dispenser_st(pcs->scs->enc_ctx, scs, pcs, frame_idx, in_results_ptr->qIndex, context_ptr->tpl_xd);
        svt_post_semaphore(pcs->tpl_disp_done_semaphore);
    }
        svt_release_object(in_results_wrapper_ptr);
        return SVT_ErrorNone;
}

void* svt_aom_tpl_disp_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_tpl_disp_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}

static SvtErrorType sbo_send_picture_out(SourceBasedOperationsContext* context_ptr, PictureParentControlSet* pcs) {
    ObjectWrapper* out_results_wrapper = NULL;

    // Get Empty Results Object
    const SvtErrorType status = svt_get_empty_object(context_ptr->picture_demux_results_output_fifo_ptr,
                                                     &out_results_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

    PictureDemuxResults* out_results = (PictureDemuxResults*)out_results_wrapper->object_ptr;
    out_results->pcs_wrapper         = pcs->p_pcs_wrapper_ptr;
    out_results->picture_type        = SVT_PIC_INPUT;

    // Post the Full Results Object
    svt_post_full_object(out_results_wrapper);
    return SVT_ErrorNone;
}

// This is used as a reference

// This is used as a reference when computing the source variance for the
//  purposes of activity masking.
// Eventually this should be replaced by custom no-reference routines,
//  which will be faster.
static const uint8_t AV1_VAR_OFFS[MAX_SB_SIZE] = {
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
    128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128};

unsigned int svt_aom_get_perpixel_variance(const uint8_t* buf, uint32_t stride, const int block_size) {
    unsigned int            var, sse;
    const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[block_size];
    var                            = fn_ptr->vf(buf, stride, AV1_VAR_OFFS, 0, &sse);
    return ROUND_POWER_OF_TWO(var, num_pels_log2_lookup[block_size]);
}

static void aom_av1_set_mb_ssim_rdmult_scaling(PictureParentControlSet* pcs) {
    Av1Common* cm       = pcs->av1_cm;
    const int  y_stride = pcs->enhanced_pic->y_stride;
    uint8_t*   y_buffer = pcs->enhanced_pic->y_buffer;

    const int block_size = BLOCK_16X16;

    const int num_mi_w = mi_size_wide[block_size];
    const int num_mi_h = mi_size_high[block_size];
    const int num_cols = (cm->mi_cols + num_mi_w - 1) / num_mi_w;
    const int num_rows = (cm->mi_rows + num_mi_h - 1) / num_mi_h;
    double    log_sum  = 0.0;

    const double factor_a = 67.035434;
    const double factor_b = -0.0021489;
    const double factor_c = 17.492222;
    const bool   do_print = false;
    if (do_print) {
        fprintf(stderr, "16x16 block variance");
    }

    // Loop through each 16x16 block.
    for (int row = 0; row < num_rows; ++row) {
        for (int col = 0; col < num_cols; ++col) {
            double    var = 0.0, num_of_var = 0.0;
            const int index = row * num_cols + col;

            // Loop through each 8x8 block.
            for (int mi_row = row * num_mi_h; mi_row < cm->mi_rows && mi_row < (row + 1) * num_mi_h; mi_row += 2) {
                for (int mi_col = col * num_mi_w; mi_col < cm->mi_cols && mi_col < (col + 1) * num_mi_w; mi_col += 2) {
                    const int row_offset_y = mi_row << 2;
                    const int col_offset_y = mi_col << 2;

                    const uint8_t* buf = y_buffer + row_offset_y * y_stride + col_offset_y;

                    var += svt_aom_get_perpixel_variance(buf, y_stride, BLOCK_8X8);
                    num_of_var += 1.0;
                }
            }
            var = var / num_of_var;

            // Curve fitting with an exponential model on all 16x16 blocks from the
            // midres dataset.
            double var_backup = var;
            var               = factor_a * (1 - exp(factor_b * var)) + factor_c;
            // As per the above computation, var will be in the range of
            // [17.492222, 84.527656], assuming the data type is of infinite
            // precision. The following assert conservatively checks if var is in
            // the range of [17.0, 85.0] to avoid any issues due to the precision of
            // the relevant data type.
            assert(var > 17.0 && var < 85.0);
            pcs->pa_me_data->ssim_rdmult_scaling_factors[index] = var;
            log_sum += log(var);
            if (do_print) {
                if (col == 0) {
                    fprintf(stderr, "\n");
                }
                fprintf(stderr, "%.4f\t", var_backup);
            }
        }
    }
    log_sum = exp(log_sum / (double)(num_rows * num_cols));
    if (do_print) {
        fprintf(stderr, "\nlog_sum %.4f\n", log_sum);
        fprintf(stderr, "16x16 block rdmult scaling factors");
    }
    for (int row = 0; row < num_rows; ++row) {
        for (int col = 0; col < num_cols; ++col) {
            const int index = row * num_cols + col;
            pcs->pa_me_data->ssim_rdmult_scaling_factors[index] /= log_sum;
            if (do_print) {
                if (col == 0) {
                    fprintf(stderr, "\n");
                }
                fprintf(stderr, "%.4f\t", pcs->pa_me_data->ssim_rdmult_scaling_factors[index]);
            }
        }
    }
}

/************************************************
 * Source Based Operations Kernel
 * Source-based operations process involves a number of analysis algorithms
 * to identify spatiotemporal characteristics of the input pictures.
 ************************************************/
SvtErrorType svt_aom_source_based_operations_kernel_iter(void* context) {
    SourceBasedOperationsContext* context_ptr = (SourceBasedOperationsContext*)context;
    ObjectWrapper*                in_results_wrapper_ptr;

    // Get Input Full Object
    const SvtErrorType status = svt_get_full_object(context_ptr->initial_rate_control_results_input_fifo_ptr,
                                                    &in_results_wrapper_ptr);
    if (status == SVT_NoErrorFifoShutdown) {
        return status;
    }

        InitialRateControlResults* in_results_ptr = (InitialRateControlResults*)in_results_wrapper_ptr->object_ptr;
        PictureParentControlSet*   pcs            = (PictureParentControlSet*)in_results_ptr->pcs_wrapper->object_ptr;
        SequenceControlSet*        scs            = pcs->scs;

        // Get TPL ME
        if (pcs->tpl_ctrls.enable) {
            if (pcs->temporal_layer_index == 0) {
                tpl_prep_info(pcs);
                const SvtErrorType tpl_status = tpl_mc_flow(scs->enc_ctx, scs, pcs, context_ptr);
                if (tpl_status != SVT_ErrorNone) {
                    svt_release_object(in_results_wrapper_ptr);
                    return tpl_status;
                }
            }
            bool release_pa_ref = true;
            // Release Pa Ref if lad_mg is 0 and P slice and not flat struct (not belonging to any TPL group)
            if (release_pa_ref && /*scs->lad_mg == 0 &&*/ pcs->reference_released == 0) {
                svt_aom_release_pa_reference_objects(scs, pcs);
                // printf ("\n PIC \t %d\n",pcs->picture_number);
            }
        }
        /*********************************************Picture-based operations**********************************************************/
        if (scs->static_config.tune == TUNE_SSIM || scs->static_config.tune == TUNE_IQ ||
            scs->static_config.tune == TUNE_MS_SSIM) {
            aom_av1_set_mb_ssim_rdmult_scaling(pcs);
        }
        const SvtErrorType output_status = sbo_send_picture_out(context_ptr, pcs);

        // Release the Input Results
        svt_release_object(in_results_wrapper_ptr);
        return output_status;
}

void* svt_aom_source_based_operations_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_source_based_operations_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
