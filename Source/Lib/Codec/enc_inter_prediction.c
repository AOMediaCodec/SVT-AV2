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

#include "enc_inter_prediction.h"
#include "svt_av2_debug_macros.h"
#include "enc_intra_prediction.h"
#include "avm_compat/av2/encoder/interp_search.h"
#include "avm_compat/av2/common/reconinter.h"
#include "aom_dsp_rtcd.h"
#include "rd_cost.h"
#include "resize.h"
#include "av1me.h"
#include "sequence_control_set.h"
#include "ac_bias.h"
#include "warped_motion.h"

void svt_aom_get_recon_pic(PictureControlSet* pcs, PictureBufferDesc** recon_ptr, bool is_highbd) {
    if (!is_highbd) {
        if (pcs->ppcs->is_ref == true) {
            *recon_ptr = ((ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr)->reference_picture;
        } else {
            *recon_ptr = pcs->ppcs->enc_dec_ptr->recon_pic; // OMK
        }
    } else {
        *recon_ptr = pcs->ppcs->enc_dec_ptr->recon_pic_16bit;
    }

    // recon buffer is created in full resolution, it is resized to difference size
    // when reference scaling enabled. recon width and height should be adjusted to
    // upscaled render size
    if (*recon_ptr &&
        (pcs->ppcs->render_width != (*recon_ptr)->width || pcs->ppcs->render_height != (*recon_ptr)->height)) {
        (*recon_ptr)->width  = pcs->ppcs->render_width;
        (*recon_ptr)->height = pcs->ppcs->render_height;
    }
}

// Returns a frame-origin, 16-bit view of the current picture's in-progress reconstruction -- the shared
// reference for IBC prediction and the sub-pel BV search, so both read exactly the pixels the decoder
// will, with a full border for safe edge interpolation. 10/12-bit uses recon_pic_16bit directly; 8-bit
// mirrors the recon into a per-context 16-bit scratch (reconverted once per block). Outputs plane
// pointers, strides, and luma dims (NULLs if the recon is unavailable).
//
// NOTE: libavm keeps recon buffers 16-bit, so its IBC path reads the recon directly. SVT's 8-bit recon
// requires mirroring into a 16-bit scratch for the ported convolve, so the 8-bit path diverges from the
// libavm code here. TODO: force 16-bit recon buffers and drop this mirror.
void svt_aom_ibc_get_recon_ref16(PictureControlSet* pcs, ModeDecisionContext* ctx, uint16_t** mirror_y,
                                 uint16_t** mirror_u, uint16_t** mirror_v, int* y_stride, int* u_stride, int* v_stride,
                                 int* width, int* height) {
    *mirror_y = *mirror_u = *mirror_v = NULL;
    *y_stride = *u_stride = *v_stride = *width = *height = 0;
    if (ctx->hbd_md) {
        PictureBufferDesc* recon16 = NULL;
        svt_aom_get_recon_pic(pcs, &recon16, true);
        if (recon16 && recon16->y_buffer) {
            *mirror_y = (uint16_t*)recon16->y_buffer;
            *mirror_u = (uint16_t*)recon16->u_buffer;
            *mirror_v = (uint16_t*)recon16->v_buffer;
            *y_stride = recon16->y_stride;
            *u_stride = recon16->u_stride;
            *v_stride = recon16->v_stride;
            *width    = recon16->width;
            *height   = recon16->height;
        }
        return;
    }
    PictureBufferDesc* recon8 = NULL;
    svt_aom_get_recon_pic(pcs, &recon8, false);
    if (!recon8 || !recon8->y_buffer) {
        return;
    }
    if (ctx->ibc_recon_mirror_luma_size < recon8->luma_size) {
        SVT_FREE(ctx->ibc_recon_mirror_y);
        SVT_MALLOC_NO_CHECK(ctx->ibc_recon_mirror_y, (size_t)recon8->luma_size * sizeof(uint16_t));
        ctx->ibc_recon_mirror_luma_size = recon8->luma_size;
    }
    if (ctx->ibc_recon_mirror_chroma_size < recon8->chroma_size) {
        SVT_FREE(ctx->ibc_recon_mirror_u);
        SVT_FREE(ctx->ibc_recon_mirror_v);
        SVT_MALLOC_NO_CHECK(ctx->ibc_recon_mirror_u, (size_t)recon8->chroma_size * sizeof(uint16_t));
        SVT_MALLOC_NO_CHECK(ctx->ibc_recon_mirror_v, (size_t)recon8->chroma_size * sizeof(uint16_t));
        ctx->ibc_recon_mirror_chroma_size = recon8->chroma_size;
    }
    const int border = recon8->border, chroma_border = border >> 1;
    if (ctx->ibc_recon_mirror_blk_x != (int)ctx->blk_org_x || ctx->ibc_recon_mirror_blk_y != (int)ctx->blk_org_y) {
        ctx->ibc_recon_mirror_blk_x = (int)ctx->blk_org_x;
        ctx->ibc_recon_mirror_blk_y = (int)ctx->blk_org_y;
        svt_convert_8bit_to_16bit(recon8->y_buffer - border * recon8->y_stride - border,
                                  recon8->y_stride,
                                  ctx->ibc_recon_mirror_y,
                                  recon8->y_stride,
                                  recon8->y_stride,
                                  recon8->luma_size / recon8->y_stride);
        svt_convert_8bit_to_16bit(recon8->u_buffer - chroma_border * recon8->u_stride - chroma_border,
                                  recon8->u_stride,
                                  ctx->ibc_recon_mirror_u,
                                  recon8->u_stride,
                                  recon8->u_stride,
                                  recon8->chroma_size / recon8->u_stride);
        svt_convert_8bit_to_16bit(recon8->v_buffer - chroma_border * recon8->v_stride - chroma_border,
                                  recon8->v_stride,
                                  ctx->ibc_recon_mirror_v,
                                  recon8->v_stride,
                                  recon8->v_stride,
                                  recon8->chroma_size / recon8->v_stride);
    }
    *mirror_y = ctx->ibc_recon_mirror_y + border * recon8->y_stride + border;
    *mirror_u = ctx->ibc_recon_mirror_u + chroma_border * recon8->u_stride + chroma_border;
    *mirror_v = ctx->ibc_recon_mirror_v + chroma_border * recon8->v_stride + chroma_border;
    *y_stride = recon8->y_stride;
    *u_stride = recon8->u_stride;
    *v_stride = recon8->v_stride;
    *width    = recon8->width;
    *height   = recon8->height;
}

// Convert from AV1 list_idx/ref_idx style to AV2 style ref
// TODO: Replace AV1 ref types with AV2 types and remove this conversion
#define MAX_REF_IDX 4
#define AV1_TO_AV2_REF_IDX(list_idx, ref_idx) ((list_idx) * MAX_REF_IDX + (ref_idx))

PictureBufferDesc* svt_aom_get_ref_pic_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    if (rf <= SV1_INTRA_FRAME || rf >= SV1_REF_FRAMES) {
        return NULL;
    }
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture;
}

PictureBufferDesc* svt_aom_get_ref_pic16b_buffer(PictureControlSet* pcs, MvReferenceFrame rf) {
    if (rf <= SV1_INTRA_FRAME || rf >= SV1_REF_FRAMES) {
        return NULL;
    }
    const uint8_t list_idx = get_list_idx(rf);
    const uint8_t ref_idx  = get_ref_frame_idx(rf);
    return ((ReferenceObject*)(pcs->ref_pic_ptr_array[AV1_TO_AV2_REF_IDX(list_idx, ref_idx)]->object_ptr))
        ->reference_picture16b;
}

static INLINE Mv SV1_clamp_mv_to_umv_border_sb(const MacroBlockD* xd, const Mv* src_mv, int32_t bw, int32_t bh,
                                               int32_t ss_x, int32_t ss_y) {
    // If the MV points so far into the UMV border that no visible pixels
    // are used for reconstruction, the subpel part of the MV can be
    // discarded and the MV limited to 16 pixels with equivalent results.
    const int32_t spel_left   = (AOM_INTERP_EXTEND + bw) << SUBPEL_BITS;
    const int32_t spel_right  = spel_left - SUBPEL_SHIFTS;
    const int32_t spel_top    = (AOM_INTERP_EXTEND + bh) << SUBPEL_BITS;
    const int32_t spel_bottom = spel_top - SUBPEL_SHIFTS;
    Mv            clamped_mv  = {{(int16_t)(src_mv->x * (1 << (1 - ss_x))), (int16_t)(src_mv->y * (1 << (1 - ss_y)))}};
    assert(ss_x <= 1);
    assert(ss_y <= 1);

    SV1_clamp_mv(&clamped_mv,
                 xd->mb_to_left_edge * (1 << (1 - ss_x)) - spel_left,
                 xd->mb_to_right_edge * (1 << (1 - ss_x)) + spel_right,
                 xd->mb_to_top_edge * (1 << (1 - ss_y)) - spel_top,
                 xd->mb_to_bottom_edge * (1 << (1 - ss_y)) + spel_bottom);

    return clamped_mv;
}

static void av1_make_masked_scaled_inter_predictor(
    uint8_t* src_ptr, uint8_t* src_ptr_2b, uint32_t src_stride, uint8_t* dst_ptr, uint32_t dst_stride, BlockSize bsize,
    uint8_t bwidth, uint8_t bheight, InterpFilter interp_filters, const SV1_SubpelParams* subpel_params,
    const ScaleFactors* sf, ConvolveParams* conv_params, const InterInterCompoundData* const comp_data,
    uint8_t* seg_mask, uint8_t bitdepth, uint8_t plane, uint8_t use_intrabc, uint8_t is_16bit) {
    //We come here when we have a prediction done using regular path for the ref0 stored in conv_param.dst.
    //use regular path to generate a prediction for ref1 into  a temporary buffer,
    //then  blend that temporary buffer with that from  the first reference.

#define INTER_PRED_BYTES_PER_PIXEL 2
    DECLARE_ALIGNED(32, uint8_t, tmp_buf[INTER_PRED_BYTES_PER_PIXEL * MAX_SB_SQUARE]);
#undef INTER_PRED_BYTES_PER_PIXEL
    //uint8_t *tmp_dst =  tmp_buf;
    const int tmp_buf_stride = MAX_SB_SIZE;

    CONV_BUF_TYPE* org_dst        = conv_params->dst; //save the ref0 prediction pointer
    int            org_dst_stride = conv_params->dst_stride;
    CONV_BUF_TYPE* tmp_buf16      = (CONV_BUF_TYPE*)tmp_buf;
    conv_params->dst              = tmp_buf16;
    conv_params->dst_stride       = tmp_buf_stride;
    assert(conv_params->do_average == 0);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (bitdepth > SVT_EIGHT_BIT || is_16bit) {
        // for reference scaling, the reference frame block might be up to 4x the predictor
        // (both width and height can be scaled 2x), so pack enough buffer for the scaled reference
        DECLARE_ALIGNED(16, uint16_t, src16[PACKED_BUFFER_SIZE * 4]);
        uint16_t* src_ptr_10b;
        int32_t   src_stride16;
        if (src_ptr_2b) {
            // pack the reference into temp 16bit buffer
            uint8_t  offset       = INTERPOLATION_OFFSET;
            uint32_t width_scale  = 1;
            uint32_t height_scale = 1;
            if (av1_is_scaled(sf)) {
                width_scale  = sf->x_scale_fp != REF_NO_SCALE ? 2 : 1;
                height_scale = sf->y_scale_fp != REF_NO_SCALE ? 2 : 1;
            }
            // optimize stride from MAX_SB_SIZE to bwidth to minimum the block buffer size
            src_stride16 = bwidth * width_scale + (offset << 1);
            // 16-byte align of src16
            if (src_stride16 % 8) {
                src_stride16 = ALIGN_POWER_OF_TWO(src_stride16, 3);
            }

            svt_aom_pack_block(src_ptr - offset - (offset * src_stride),
                               src_stride,
                               src_ptr_2b - offset - (offset * src_stride),
                               src_stride,
                               src16,
                               src_stride16,
                               bwidth * width_scale + (offset << 1),
                               bheight * height_scale + (offset << 1));
            src_ptr_10b = src16 + offset + (offset * src_stride16);
        } else {
            src_ptr_10b  = (uint16_t*)src_ptr;
            src_stride16 = src_stride;
        }
        svt_highbd_inter_predictor(src_ptr_10b,
                                   src_stride16,
                                   (uint16_t*)dst_ptr,
                                   dst_stride,
                                   subpel_params,
                                   sf,
                                   bwidth,
                                   bheight,
                                   conv_params,
                                   interp_filters,
                                   use_intrabc,
                                   bitdepth);
    } else
#else
    UNUSED(src_ptr_2b);
#endif
    {
        svt_inter_predictor(src_ptr,
                            src_stride,
                            dst_ptr,
                            dst_stride,
                            subpel_params,
                            sf,
                            bwidth,
                            bheight,
                            conv_params,
                            interp_filters,
                            use_intrabc);
    }

    if (!plane && comp_data->type == COMPOUND_DIFFWTD) {
        //CHKN  for DIFF: need to compute the mask  comp_data->seg_mask is the output computed from the two preds org_dst and tmp_buf16
        //for WEDGE the mask is fixed from the table based on wedge_sign/index
        svt_av2_build_compound_diffwtd_mask_d16(seg_mask,
                                                comp_data->mask_type,
                                                org_dst,
                                                org_dst_stride,
                                                tmp_buf16,
                                                tmp_buf_stride,
                                                bheight,
                                                bwidth,
                                                conv_params,
                                                bitdepth);
    }

    svt_aom_build_masked_compound_no_round(dst_ptr,
                                           dst_stride,
                                           org_dst,
                                           org_dst_stride,
                                           tmp_buf16,
                                           tmp_buf_stride,
                                           comp_data,
                                           seg_mask,
                                           bsize,
                                           bheight,
                                           bwidth,
                                           conv_params,
                                           bitdepth,
                                           is_16bit);
}

static const uint8_t bsize_curvfit_model_cat_lookup[SV1_BLOCK_SIZES_ALL] = {0, 0, 0, 0, 1, 1, 1, 2, 2, 2, 3,
                                                                            3, 3, 3, 3, 3, 0, 0, 1, 1, 2, 2};

static int sse_norm_curvfit_model_cat_lookup(double sse_norm) {
    return (sse_norm > 16.0);
}

static const double interp_rgrid_curv[4][65] = {
    {
        0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,
        0.000000,    0.000000,    0.000000,    23.801499,   28.387688,   33.388795,   42.298282,   41.525408,
        51.597692,   49.566271,   54.632979,   60.321507,   67.730678,   75.766165,   85.324032,   96.600012,
        120.839562,  173.917577,  255.974908,  354.107573,  458.063476,  562.345966,  668.568424,  772.072881,
        878.598490,  982.202274,  1082.708946, 1188.037853, 1287.702240, 1395.588773, 1490.825830, 1584.231230,
        1691.386090, 1766.822555, 1869.630904, 1926.743565, 2002.949495, 2047.431137, 2138.486068, 2154.743767,
        2209.242472, 2277.593051, 2290.996432, 2307.452938, 2343.567091, 2397.654644, 2469.425868, 2558.591037,
        2664.860422, 2787.944296, 2927.552932, 3083.396602, 3255.185579, 3442.630134, 3645.440541, 3863.327072,
        4096.000000,
    },
    {
        0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,
        0.000000,    0.000000,    0.000000,    8.998436,    9.439592,    9.731837,    10.865931,   11.561347,
        12.578139,   14.205101,   16.770584,   19.094853,   21.330863,   23.298907,   26.901921,   34.501017,
        57.891733,   112.234763,  194.853189,  288.302032,  380.499422,  472.625309,  560.226809,  647.928463,
        734.155122,  817.489721,  906.265783,  999.260562,  1094.489206, 1197.062998, 1293.296825, 1378.926484,
        1472.760990, 1552.663779, 1635.196884, 1692.451951, 1759.741063, 1822.162720, 1916.515921, 1966.686071,
        2031.647506, 2033.700134, 2087.847688, 2161.688858, 2242.536028, 2334.023491, 2436.337802, 2549.665519,
        2674.193198, 2810.107395, 2957.594666, 3116.841567, 3288.034655, 3471.360486, 3667.005616, 3875.156602,
        4096.000000,
    },
    {
        0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,
        0.000000,    0.000000,    0.000000,    2.377584,    2.557185,    2.732445,    2.851114,    3.281800,
        3.765589,    4.342578,    5.145582,    5.611038,    6.642238,    7.945977,    11.800522,   17.346624,
        37.501413,   87.216800,   165.860942,  253.865564,  332.039345,  408.518863,  478.120452,  547.268590,
        616.067676,  680.022540,  753.863541,  834.529973,  919.489191,  1008.264989, 1092.230318, 1173.971886,
        1249.514122, 1330.510941, 1399.523249, 1466.923387, 1530.533471, 1586.515722, 1695.197774, 1746.648696,
        1837.136959, 1909.075485, 1975.074651, 2060.159200, 2155.335095, 2259.762505, 2373.710437, 2497.447898,
        2631.243895, 2775.367434, 2930.087523, 3095.673170, 3272.393380, 3460.517161, 3660.313520, 3872.051464,
        4096.000000,
    },
    {
        0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,    0.000000,
        0.000000,    0.000000,    0.000000,    0.296997,    0.342545,    0.403097,    0.472889,    0.614483,
        0.842937,    1.050824,    1.326663,    1.717750,    2.530591,    3.582302,    6.995373,    9.973335,
        24.042464,   56.598240,   113.680735,  180.018689,  231.050567,  266.101082,  294.957934,  323.326511,
        349.434429,  380.443211,  408.171987,  441.214916,  475.716772,  512.900000,  551.186939,  592.364455,
        624.527378,  661.940693,  679.185473,  724.800679,  764.781792,  873.050019,  950.299001,  939.292954,
        1052.406153, 1033.893184, 1112.182406, 1219.174326, 1337.296681, 1471.648357, 1622.492809, 1790.093491,
        1974.713858, 2176.617364, 2396.067465, 2633.327614, 2888.661266, 3162.331876, 3454.602899, 3765.737789,
        4096.000000,
    },
};

static const double interp_dgrid_curv[2][65] = {
    {
        16.000000, 15.962891, 15.925174, 15.886888, 15.848074, 15.808770, 15.769015, 15.728850, 15.688313, 15.647445,
        15.606284, 15.564870, 15.525918, 15.483820, 15.373330, 15.126844, 14.637442, 14.184387, 13.560070, 12.880717,
        12.165995, 11.378144, 10.438769, 9.130790,  7.487633,  5.688649,  4.267515,  3.196300,  2.434201,  1.834064,
        1.369920,  1.035921,  0.775279,  0.574895,  0.427232,  0.314123,  0.233236,  0.171440,  0.128188,  0.092762,
        0.067569,  0.049324,  0.036330,  0.027008,  0.019853,  0.015539,  0.011093,  0.008733,  0.007624,  0.008105,
        0.005427,  0.004065,  0.003427,  0.002848,  0.002328,  0.001865,  0.001457,  0.001103,  0.000801,  0.000550,
        0.000348,  0.000193,  0.000085,  0.000021,  0.000000,
    },
    {
        16.000000, 15.996116, 15.984769, 15.966413, 15.941505, 15.910501, 15.873856, 15.832026, 15.785466, 15.734633,
        15.679981, 15.621967, 15.560961, 15.460157, 15.288367, 15.052462, 14.466922, 13.921212, 13.073692, 12.222005,
        11.237799, 9.985848,  8.898823,  7.423519,  5.995325,  4.773152,  3.744032,  2.938217,  2.294526,  1.762412,
        1.327145,  1.020728,  0.765535,  0.570548,  0.425833,  0.313825,  0.232959,  0.171324,  0.128174,  0.092750,
        0.067558,  0.049319,  0.036330,  0.027008,  0.019853,  0.015539,  0.011093,  0.008733,  0.007624,  0.008105,
        0.005427,  0.004065,  0.003427,  0.002848,  0.002328,  0.001865,  0.001457,  0.001103,  0.000801,  0.000550,
        0.000348,  0.000193,  0.000085,  0.000021,  -0.000000,
    },
};

/*
  Precalucation factors to interp_cubic()
    interp_cubic() OUT is: p[1] + 0.5 * x * (p[2] - p[0] +
                      x * (2.0 * p[0] - 5.0 * p[1] + 4.0 * p[2] - p[3] +
                      x * (3.0 * (p[1] - p[2]) + p[3] - p[0])));
  Precalucation:
    interp_cubic() OUT is: D + x * (C + x * (B + x * A))
    For precalculated factors:
    double A = 0.5 *(3.0 * (p[1] - p[2]) + p[3] - p[0]);
    double B = 0.5 *(2.0 * p[0] - 5.0 * p[1] + 4.0 * p[2] - p[3]);
    double C = 0.5 * (p[2] - p[0]);
    double D = p[1];

    Precalculated values of array factors:
    A is: (0 to sizeof(ARRAY[])-1)
    B is: (0 to sizeof(ARRAY[A][])-4)
    PRECALC[A][B][0] = 0.5 *(3.0 * (ARRAY[A][B+1] - ARRAY[A][B+2]) + ARRAY[A][B+3] - ARRAY[A][B])
    PRECALC[A][B][1] = 0.5 *(2.0 * p[0] - 5.0 * ARRAY[A][B+1] + 4.0 * ARRAY[A][B+2]) - ARRAY[A][B+3]);
    PRECALC[A][B][2] = 0.5 * (ARRAY[A][B+2] - ARRAY[A][B]);
    PRECALC[A][B][3] = ARRAY[A][B+1]
*/

static void av1_model_rd_curvfit(BlockSize bsize, double sse_norm, double xqr, double* rate_f, double* distbysse_f) {
    const double x_start = -15.5;
    const double x_end   = 16.5;
    const double x_step  = 0.5;
    const double epsilon = 1e-6;
    const int    rcat    = bsize_curvfit_model_cat_lookup[bsize];
    const int    dcat    = sse_norm_curvfit_model_cat_lookup(sse_norm);

    xqr             = AOMMAX(xqr, x_start + x_step + epsilon);
    xqr             = AOMMIN(xqr, x_end - x_step - epsilon);
    const double x  = (xqr - x_start) / x_step;
    const int    xi = (int)floor(x);
    assert(xi > 0);

    const double* prate = &interp_rgrid_curv[rcat][(xi - 1)];
    *rate_f             = prate[1];
    const double* pdist = &interp_dgrid_curv[dcat][(xi - 1)];
    *distbysse_f        = pdist[1];
}

#define MAX_MASK_VALUE (1 << WEDGE_WEIGHT_BITS)

// Fits a curve for rate and distortion using as feature:
// log2(sse_norm/qstep^2)
static void model_rd_with_curvfit(PictureControlSet* pcs, BlockSize plane_bsize, int64_t sse, int num_samples,
                                  int* rate, int64_t* dist, ModeDecisionContext* ctx, uint32_t rdmult) {
    (void)plane_bsize;
    const int           dequant_shift   = 3 + QUANT_TABLE_BITS;
    int32_t             current_q_index = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;
    SequenceControlSet* scs             = pcs->scs;
    SV1_Dequants* const dequants        = ctx->hbd_md ? &scs->enc_ctx->deq_bd : &scs->enc_ctx->deq_8bit;
    int32_t             quantizer       = dequants->y_dequant_qtx[current_q_index][1];

    const int qstep = AOMMAX(quantizer >> dequant_shift, 1);

    if (sse == 0) {
        if (rate) {
            *rate = 0;
        }
        if (dist) {
            *dist = 0;
        }
        return;
    }

    const double sse_norm = (double)sse / num_samples;
    const double xqr      = (double)svt_log2f((uint32_t)sse_norm / (qstep * qstep));

    double rate_f, dist_by_sse_norm_f;
    av1_model_rd_curvfit(plane_bsize, sse_norm, xqr, &rate_f, &dist_by_sse_norm_f);

    const double dist_f = dist_by_sse_norm_f * sse_norm;
    int          rate_i = (int)((rate_f * num_samples) + 0.5);
    // CHKN_10B_TODO : temp  fix for 10-bit content. whole function need to be ported from avm
    const int64_t skip_dist = (int64_t)svt_aom_sse_to_8bit((uint64_t)sse << 4, ctx->hbd_md);
    int64_t       dist_i    = (int64_t)svt_aom_sse_to_8bit((uint64_t)((dist_f * num_samples) + 0.5), ctx->hbd_md);

    // Check if skip is better
    if (rate_i == 0) {
        dist_i = skip_dist;
    } else if (RDCOST(rdmult, rate_i, dist_i) >= RDCOST(rdmult, 0, skip_dist)) {
        rate_i = 0;
        dist_i = skip_dist;
    }

    if (rate) {
        *rate = rate_i;
    }
    if (dist) {
        *dist = dist_i;
    }
}

/**
 * Compute the element-wise difference of the squares of 2 arrays.
 *
 * d: Difference of the squares of the inputs: a**2 - b**2
 * a: First input array
 * b: Second input array
 * N: Number of elements
 *
 * 'd', 'a', and 'b' are contiguous.
 *
 * The result is saturated to signed 16 bits.
 */
void svt_av2_wedge_compute_delta_squares_c(int16_t* d, const int16_t* a, const int16_t* b, int N) {
    int i;

    for (i = 0; i < N; i++) {
        d[i] = clamp(a[i] * a[i] - b[i] * b[i], INT16_MIN, INT16_MAX);
    }
}

/**
 * Choose the mask sign for a compound predictor.
 *
 * ds:    Difference of the squares of the residuals.
 *        r0**2 - r1**2
 * m:     The blending mask
 * N:     Number of pixels
 * limit: Pre-computed threshold value.
 *        MAX_MASK_VALUE/2 * (sum(r0**2) - sum(r1**2))
 *
 * 'ds' and 'm' are contiguous.
 *
 * Returns true if the negated mask has lower SSE compared to the positive
 * mask. Computation is based on:
 *  Sum((mask*r0 + (MAX_MASK_VALUE-mask)*r1)**2)
 *                                     >
 *                                Sum(((MAX_MASK_VALUE-mask)*r0 + mask*r1)**2)
 *
 *  which can be simplified to:
 *
 *  Sum(mask*(r0**2 - r1**2)) > MAX_MASK_VALUE/2 * (sum(r0**2) - sum(r1**2))
 *
 *  The right hand side does not depend on the mask, and needs to be passed as
 *  the 'limit' parameter.
 *
 *  After pre-computing (r0**2 - r1**2), which is passed in as 'ds', the left
 *  hand side is simply a scalar product between an int16_t and uint8_t vector.
 *
 *  Note that for efficiency, ds is stored on 16 bits. Real input residuals
 *  being small, this should not cause a noticeable issue.
 */
int8_t svt_av2_wedge_sign_from_residuals_c(const int16_t* ds, const uint8_t* m, int N, int64_t limit) {
    int64_t acc = 0;

    do {
        acc += *ds++ * *m++;
    } while (--N);

    return acc > limit;
}

static int get_wedge_cost(BLOCK_SIZE bsize, int8_t wedge_index, const ModeCosts* mode_costs) {
    (void)bsize;
    assert(wedge_index >= 0 && wedge_index < MAX_WEDGE_TYPES);
    const int wedge_angle         = wedge_index_2_angle[wedge_index];
    const int wedge_dist          = wedge_index_2_dist[wedge_index];
    const int wedge_quad          = (wedge_angle / QUAD_WEDGE_ANGLES);
    const int wedge_angle_in_quad = (wedge_angle % QUAD_WEDGE_ANGLES);
    int       wedge_cost          = mode_costs->wedge_quad_cost[wedge_quad];
    wedge_cost += mode_costs->wedge_angle_cost[wedge_quad][wedge_angle_in_quad];
    if ((wedge_angle >= H_WEDGE_ANGLES) || (wedge_angle == WEDGE_90 || wedge_angle == WEDGE_0)) {
        assert(wedge_dist != 0);
        wedge_cost += mode_costs->wedge_dist_cost2[wedge_dist - 1];
    } else {
        wedge_cost += mode_costs->wedge_dist_cost[wedge_dist];
    }
    return wedge_cost;
}

static int64_t pick_wedge(PictureControlSet* pcs, ModeDecisionContext* ctx, const BlockSize bsize,
                          const uint8_t* const p0, const int16_t* const residual1, const int16_t* const diff10,
                          int8_t* const best_wedge_sign, int8_t* const best_wedge_index) {
    uint8_t            hbd_md      = ctx->hbd_md == SVT_DUAL_BIT_MD ? SVT_8_BIT_MD : ctx->hbd_md;
    uint32_t           full_lambda = hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    PictureBufferDesc* src_pic     = hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
    const int          bw          = SV1_block_size_wide[bsize];
    const int          bh          = SV1_block_size_high[bsize];
    const int          N           = bw * bh;
    assert(N >= 64);
    const BLOCK_SIZE av2_bsize  = av1_to_av2_bsize[bsize];
    const ModeCosts* mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    int       rate;
    int64_t   dist;
    int64_t   best_rd     = INT64_MAX;
    int8_t           wedge_types = (int8_t)get_wedge_types_lookup(av2_bsize);
    const int bd_round    = 0;
    DECLARE_ALIGNED(32, int16_t, residual0[MAX_SB_SQUARE]); // src - pred0
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (hbd_md) {
        uint16_t* src_buf_hbd = (uint16_t*)src_pic->y_buffer + (ctx->blk_org_x) + (ctx->blk_org_y) * src_pic->y_stride;
        svt_aom_highbd_subtract_block(bh,
                                      bw,
                                      residual0,
                                      bw,
                                      (uint8_t*)src_buf_hbd /*src->buf*/,
                                      src_pic->y_stride /*src->stride*/,
                                      (uint8_t*)p0,
                                      bw,
                                      SVT_TEN_BIT);
    } else
#endif
    {
        uint8_t* src_buf = src_pic->y_buffer + (ctx->blk_org_x) + (ctx->blk_org_y) * src_pic->y_stride;
        svt_aom_subtract_block(bh, bw, residual0, bw, src_buf /*src->buf*/, src_pic->y_stride /*src->stride*/, p0, bw);
    }
    int64_t sign_limit = ((int64_t)svt_aom_sum_squares_i16(residual0, N) -
                          (int64_t)svt_aom_sum_squares_i16(residual1, N)) *
        (1 << WEDGE_WEIGHT_BITS) / 2;
    int16_t* ds = residual0;

    svt_av2_wedge_compute_delta_squares(ds, residual0, residual1, N);

    for (int8_t wedge_index = 0; wedge_index < wedge_types; ++wedge_index) {
        int8_t boundary_index = get_wedge_boundary_type(av2_bsize);

        const uint8_t* mask = av2_get_all_contiguous_soft_mask(wedge_index, 0, av2_bsize, boundary_index);

        int8_t wedge_sign = svt_av2_wedge_sign_from_residuals(ds, mask, N, sign_limit);

        mask         = av2_get_all_contiguous_soft_mask(wedge_index, wedge_sign, av2_bsize, boundary_index);
        uint64_t sse = svt_av2_wedge_sse_from_residuals(residual1, diff10, mask, N);
        sse          = ROUND_POWER_OF_TWO(sse, bd_round);

        // CHKN_10B_TODO : temp  fix for 10-bit content. whole function need to be ported from avm
        int64_t rd = (int64_t)svt_aom_sse_to_8bit(sse, hbd_md);
        if (ctx->inter_comp_ctrls.use_rate) {
            model_rd_with_curvfit(pcs, bsize, sse, N, &rate, &dist, ctx, full_lambda);
            rate += get_wedge_cost(av2_bsize, wedge_index, mode_costs);

            rd = RDCOST(full_lambda, rate, dist);
        }
        if (rd < best_rd) {
            *best_wedge_index = wedge_index;
            *best_wedge_sign  = wedge_sign;
            best_rd           = rd;
        }
    }
    return best_rd;
}

// Choose the best wedge index the specified sign
int64_t pick_wedge_fixed_sign(PictureControlSet* pcs, ModeDecisionContext* ctx, const BlockSize bsize,
                              const int16_t* const residual1, const int16_t* const diff10, const int8_t wedge_sign,
                              int8_t* const best_wedge_index) {
    //const MACROBLOCKD *const xd = &x->e_mbd;

    uint32_t  full_lambda = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const int bw          = SV1_block_size_wide[bsize];
    const int bh          = SV1_block_size_high[bsize];
    const int N           = bw * bh;
    assert(N >= 64);
    const BLOCK_SIZE av2_bsize  = av1_to_av2_bsize[bsize];
    const ModeCosts* mode_costs = &ctx->md_rate_est_ctx->mode_costs;
    int     rate;
    int64_t dist;
    int64_t best_rd     = INT64_MAX;
    int8_t           wedge_types = (int8_t)get_wedge_types_lookup(av2_bsize);
    //const int hbd = 0;// is_cur_buf_hbd(xd);
    const int bd_round = 0;
    for (int8_t wedge_index = 0; wedge_index < wedge_types; ++wedge_index) {
        int8_t         boundary_index = get_wedge_boundary_type(av2_bsize);
        const uint8_t* mask = av2_get_all_contiguous_soft_mask(wedge_index, wedge_sign, av2_bsize, boundary_index);
        uint64_t       sse  = svt_av2_wedge_sse_from_residuals(residual1, diff10, mask, N);
        sse                 = ROUND_POWER_OF_TWO(sse, bd_round);
        // 8-bit scale, to stay comparable with the RDCOST() branch below (see pick_wedge).
        int64_t rd = (int64_t)svt_aom_sse_to_8bit(sse, ctx->hbd_md);
        if (ctx->inter_intra_comp_ctrls.use_rd_model) {
            model_rd_with_curvfit(pcs, bsize, sse, N, &rate, &dist, ctx, full_lambda);
            rate += get_wedge_cost(av2_bsize, wedge_index, mode_costs);
            rd = RDCOST(full_lambda, rate, dist);
        }
        if (rd < best_rd) {
            *best_wedge_index = wedge_index;
            best_rd           = rd;
        }
    }
    return best_rd; //- RDCOST(x->rdmult, x->wedge_idx_cost[bsize][*best_wedge_index], 0);
}

static int64_t pick_interinter_wedge(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                     InterInterCompoundData* interinter_comp, const BlockSize bsize,
                                     const uint8_t* const p0, const int16_t* const residual1,
                                     const int16_t* const diff10) {
    int8_t wedge_index = -1;
    int8_t wedge_sign  = 0;

    assert(SV1_is_interinter_compound_used(COMPOUND_WEDGE, bsize));
    //TODO: OMK+CHKN to check on FIX_RATE_E_WEDGE

    int64_t best_rd              = pick_wedge(pcs, ctx, bsize, p0, residual1, diff10, &wedge_sign, &wedge_index);
    interinter_comp->wedge_sign  = wedge_sign;
    interinter_comp->wedge_index = wedge_index;
    return best_rd;
}

static int64_t pick_interinter_seg(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                   InterInterCompoundData* interinter_comp, const BlockSize bsize,
                                   const uint8_t* const p0, const uint8_t* const p1, const int16_t* const residual1,
                                   const int16_t* const diff10) {
    uint8_t           hbd_md      = ctx->hbd_md == SVT_DUAL_BIT_MD ? SVT_8_BIT_MD : ctx->hbd_md;
    uint32_t          full_lambda = hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const int         bw          = SV1_block_size_wide[bsize];
    const int         bh          = SV1_block_size_high[bsize];
    const int         N           = 1 << svt_num_pels_log2_lookup[bsize];
    int               rate;
    int64_t           dist;
    DIFFWTD_MASK_TYPE cur_mask_type;
    int64_t           best_rd        = INT64_MAX;
    DIFFWTD_MASK_TYPE best_mask_type = 0;

    const int bd_round = 0;
    // try each mask type and its inverse
    for (cur_mask_type = 0; cur_mask_type < DIFFWTD_MASK_TYPES; cur_mask_type++) {
        DECLARE_ALIGNED(16, uint8_t, temp_mask[2 * MAX_SB_SQUARE]);
        // build mask and inverse
        if (hbd_md) {
            svt_av2_build_compound_diffwtd_mask_highbd(temp_mask, cur_mask_type, p0, bw, p1, bw, bh, bw, SVT_TEN_BIT);
        } else {
            svt_av2_build_compound_diffwtd_mask(temp_mask, cur_mask_type, p0, bw, p1, bw, bh, bw);
        }

        // compute rd for mask
        const uint64_t sse = svt_av2_wedge_sse_from_residuals(residual1, diff10, temp_mask, N);
        int64_t        rd0;

        if (ctx->inter_comp_ctrls.use_rate) {
            model_rd_with_curvfit(pcs, bsize, ROUND_POWER_OF_TWO(sse, bd_round), N, &rate, &dist, ctx, full_lambda);

            rd0 = RDCOST(full_lambda, rate, dist);
        } else {
            // CHKN_10B_TODO : temp  fix for 10-bit content. whole function need to be ported from avm
            // 8-bit scale, to stay comparable with the RDCOST() branch above
            rd0 = (int64_t)svt_aom_sse_to_8bit(sse, hbd_md);
        }
        if (rd0 < best_rd) {
            best_mask_type = cur_mask_type;
            best_rd        = rd0;
        }
    }

    interinter_comp->mask_type = best_mask_type;
    return best_rd;
}

static void pick_interinter_mask(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                 InterInterCompoundData* interinter_comp, const BlockSize bsize,
                                 const uint8_t* const p0, const uint8_t* const p1, const int16_t* const residual1,
                                 const int16_t* const diff10) {
    if (interinter_comp->type == COMPOUND_WEDGE) {
        pick_interinter_wedge(pcs, ctx, interinter_comp, bsize, p0, residual1, diff10);
    } else if (interinter_comp->type == COMPOUND_DIFFWTD) {
        pick_interinter_seg(pcs, ctx, interinter_comp, bsize, p0, p1, residual1, diff10);
    } else {
        assert(0);
    }
}

MD_COMP_TYPE svt_aom_determine_best_compound_type(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                  MD_COMP_TYPE tot_comp_types) {
    AV2_COMMON* const  cm          = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd          = &ctx->av2x->e_mbd;
    const BlockSize    bsize       = ctx->blk_geom->bsize;
    const BLOCK_SIZE   av2_bsize   = av1_to_av2_bsize[bsize];
    const int          n           = 1 << svt_num_pels_log2_lookup[bsize];
    uint8_t            hbd_md      = ctx->hbd_md == SVT_DUAL_BIT_MD ? SVT_8_BIT_MD : ctx->hbd_md;
    uint32_t           full_lambda = hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    const ModeCosts*   mode_costs  = &ctx->md_rate_est_ctx->mode_costs;

    MB_MODE_INFO tmp_mbmi;
    memset(&tmp_mbmi, 0, sizeof(tmp_mbmi));
    tmp_mbmi.sb_type[PLANE_TYPE_Y] = av2_bsize;

    DECLARE_ALIGNED(16, uint8_t, avg_mask[MAX_SB_SQUARE]);
    memset(avg_mask, MAX_MASK_VALUE / 2, n);
    uint64_t avg_sse  = svt_av2_wedge_sse_from_residuals(ctx->residual1, ctx->diff10, avg_mask, n);
    int      avg_rate = 0;

    int64_t avg_dist = (int64_t)svt_aom_sse_to_8bit(avg_sse, hbd_md);
    if (ctx->inter_comp_ctrls.use_rate) {
        model_rd_with_curvfit(pcs, bsize, avg_sse, n, &avg_rate, &avg_dist, ctx, full_lambda);
    }
    tmp_mbmi.comp_group_idx       = 0;
    tmp_mbmi.interinter_comp.type = COMPOUND_AVERAGE;
    avg_rate += svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs);

    int64_t      best_rd   = RDCOST(full_lambda, avg_rate, avg_dist);
    MD_COMP_TYPE best_type = MD_COMP_AVG;

#if CONFIG_REMOVE_DIST_WTD_COMP
    if (tot_comp_types > MD_COMP_AVG + 1) {
#else
    if (tot_comp_types > MD_COMP_DIST) {
#endif
        if (!is_thin_4xn_nx4_block(av2_bsize)) {
            InterInterCompoundData diff_scratch;
            memset(&diff_scratch, 0, sizeof(diff_scratch));
            int64_t diff_rd = pick_interinter_seg(
                pcs, ctx, &diff_scratch, bsize, ctx->pred0, ctx->pred1, ctx->residual1, ctx->diff10);
            tmp_mbmi.comp_group_idx       = 1;
            tmp_mbmi.interinter_comp.type = COMPOUND_DIFFWTD;
            diff_rd += RDCOST(full_lambda, svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs), 0);
            if (diff_rd < best_rd) {
                best_rd   = diff_rd;
                best_type = MD_COMP_DIFF0;
            }
        }

        if (tot_comp_types == MD_COMP_TYPES && get_wedge_types_lookup(av2_bsize) > 0) {
            InterInterCompoundData wedge_scratch;
            memset(&wedge_scratch, 0, sizeof(wedge_scratch));
            int64_t wedge_rd = pick_interinter_wedge(
                pcs, ctx, &wedge_scratch, bsize, ctx->pred0, ctx->residual1, ctx->diff10);
            tmp_mbmi.comp_group_idx              = 1;
            tmp_mbmi.interinter_comp.type        = COMPOUND_WEDGE;
            tmp_mbmi.interinter_comp.wedge_index = wedge_scratch.wedge_index;
            wedge_rd += RDCOST(full_lambda, svt_aom_calc_masked_type_cost(cm, xd, &tmp_mbmi, mode_costs), 0);
            if (wedge_rd < best_rd) {
                best_rd   = wedge_rd;
                best_type = MD_COMP_WEDGE;
            }
        }
    }
    return best_type;
}

//
int64_t svt_aom_highbd_sse_c(const uint8_t* a8, int a_stride, const uint8_t* b8, int b_stride, int width, int height) {
    int       y, x;
    int64_t   sse = 0;
    uint16_t* a   = (uint16_t*)a8; //CONVERT_TO_SHORTPTR(a8);
    uint16_t* b   = (uint16_t*)b8; //CONVERT_TO_SHORTPTR(b8);
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            sse += SQR((int32_t)(a[x]) - (int32_t)(b[x]));
        }
        a += a_stride;
        b += b_stride;
    }
    return sse;
}

int64_t svt_aom_sse_c(const uint8_t* a, int a_stride, const uint8_t* b, int b_stride, int width, int height) {
    int     y, x;
    int64_t sse = 0;

    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            sse += SQR(a[x] - b[x]);
        }
        a += a_stride;
        b += b_stride;
    }
    return sse;
}

static void av1_make_masked_warp_inter_predictor(uint8_t* src_ptr, uint8_t* src_2b_ptr, uint32_t src_stride,
                                                 uint16_t buf_width, uint16_t buf_height, uint8_t* dst_ptr,
                                                 uint32_t dst_stride, const BlockSize bsize, uint8_t bwidth,
                                                 uint8_t bheight, ConvolveParams* conv_params,
                                                 const InterInterCompoundData* const comp_data, uint8_t* seg_mask,
                                                 uint8_t bitdepth, uint8_t plane, uint16_t pu_origin_x,
                                                 uint16_t pu_origin_y, WarpedMotionParams* wm_params_l1, bool is16bit) {
    //We come here when we have a prediction done using regular path for the ref0 stored in conv_param.dst.
    //use regular path to generate a prediction for ref1 into  a temporary buffer,
    //then  blend that temporary buffer with that from  the first reference.

#define INTER_PRED_BYTES_PER_PIXEL 2
    DECLARE_ALIGNED(32, uint8_t, tmp_buf[INTER_PRED_BYTES_PER_PIXEL * MAX_SB_SQUARE]);
#undef INTER_PRED_BYTES_PER_PIXEL
    uint8_t*  tmp_dst        = tmp_buf;
    const int tmp_buf_stride = MAX_SB_SIZE;

    CONV_BUF_TYPE* org_dst        = conv_params->dst; //save the ref0 prediction pointer
    int            org_dst_stride = conv_params->dst_stride;
    CONV_BUF_TYPE* tmp_buf16      = (CONV_BUF_TYPE*)tmp_buf;
    conv_params->dst              = tmp_buf16;
    conv_params->dst_stride       = tmp_buf_stride;
    assert(conv_params->do_average == 0);

    uint8_t ss_x = plane == 0 ? 0 : 1; // subsamplings
    uint8_t ss_y = plane == 0 ? 0 : 1;

    svt_av2_warp_plane(wm_params_l1,
                       (int)is16bit,
                       bitdepth,
                       src_ptr,
                       src_2b_ptr,
                       (int)buf_width,
                       (int)buf_height,
                       src_stride,
                       tmp_dst,
                       pu_origin_x,
                       pu_origin_y,
                       bwidth,
                       bheight,
                       MAX_SB_SQUARE,
                       ss_x, //int subsampling_x,
                       ss_y, //int subsampling_y,
                       conv_params);

    if (!plane && comp_data->type == COMPOUND_DIFFWTD) {
        //CHKN  for DIFF: need to compute the mask  comp_data->seg_mask is the output computed from the two preds org_dst and tmp_buf16
        //for WEDGE the mask is fixed from the table based on wedge_sign/index
        svt_av2_build_compound_diffwtd_mask_d16(seg_mask,
                                                comp_data->mask_type,
                                                org_dst,
                                                org_dst_stride,
                                                tmp_buf16,
                                                tmp_buf_stride,
                                                bheight,
                                                bwidth,
                                                conv_params,
                                                bitdepth);
    }

    svt_aom_build_masked_compound_no_round(dst_ptr,
                                           dst_stride,
                                           org_dst,
                                           org_dst_stride,
                                           tmp_buf16,
                                           tmp_buf_stride,
                                           comp_data,
                                           seg_mask,
                                           bsize,
                                           bheight,
                                           bwidth,
                                           conv_params,
                                           bitdepth,
                                           is16bit);
    conv_params->dst = NULL; // null out the pointer to avoid misuse
}

/*
    compound inter-intra:
    perform intra prediction and inter-intra blending
*/
static void inter_intra_prediction(PictureControlSet* pcs, ModeDecisionContext* ctx, bool use_precomputed_intra,
                                   PictureBufferDesc* pred_pic, InterIntraMode interintra_mode,
                                   uint8_t use_wedge_interintra, int32_t interintra_wedge_index,
                                   NeighborArrayUnit* recon_neigh_y, NeighborArrayUnit* recon_neigh_cb,
                                   NeighborArrayUnit* recon_neigh_cr, BlkStruct* blk_ptr, BlockSize bsize, Part shape,
                                   int16_t pu_origin_x, uint16_t pu_origin_y, uint16_t dst_origin_x,
                                   uint16_t dst_origin_y, uint32_t component_mask, uint8_t bit_depth, bool is16bit) {
    int32_t start_plane = (component_mask & PICTURE_BUFFER_DESC_LUMA_MASK) ? 0 : 1;
    int32_t end_plane   = (component_mask & PICTURE_BUFFER_DESC_CHROMA_MASK) ? MAX_PLANES : 1;
    assert(IMPLIES(ctx && end_plane == MAX_PLANES, ctx->has_uv));

    // temp buffer for intra pred (luma/chroma computed separately, so can re-use buffer)
    DECLARE_ALIGNED(16, uint8_t, intra_pred[MAX_SB_SQUARE]);

    uint8_t*  dst;
    int32_t   dst_stride, intra_stride;
    uint32_t  sb_size_luma   = pcs->scs->sb_size;
    uint32_t  sb_size_chroma = pcs->scs->sb_size >> 1;
    const int bwidth         = SV1_block_size_wide[bsize];
    const int bheight        = SV1_block_size_high[bsize];

    PictureBufferDesc intra_pred_desc;
    intra_pred_desc.border   = 0;
    intra_pred_desc.y_stride = bwidth;
    intra_pred_desc.u_stride = bwidth >> 1;
    intra_pred_desc.v_stride = bwidth >> 1;
    intra_pred_desc.y_buffer = intra_pred;
    intra_pred_desc.u_buffer = intra_pred;
    intra_pred_desc.v_buffer = intra_pred;

    for (int32_t plane = start_plane; plane < end_plane; ++plane) {
        const int       ssx         = plane ? 1 : 0;
        const int       ssy         = plane ? 1 : 0;
        const BlockSize plane_bsize = SV1_get_plane_block_size(bsize, ssx, ssy);
        const int       bwidth_uv   = SV1_block_size_wide[plane_bsize];
        const int       bheight_uv  = SV1_block_size_high[plane_bsize];
        //av1_build_interintra_predictors_sbp
        uint8_t topNeighArray[(64 * 2 + 1) << 1];
        uint8_t leftNeighArray[(64 * 2 + 1) << 1];

        uint32_t blk_originx_uv = ROUND_UV(pu_origin_x) >> 1;
        uint32_t blk_originy_uv = ROUND_UV(pu_origin_y) >> 1;

        if (plane == 0) {
            dst          = pred_pic->y_buffer + ((dst_origin_x + (dst_origin_y)*pred_pic->y_stride) << is16bit);
            dst_stride   = pred_pic->y_stride;
            intra_stride = intra_pred_desc.y_stride;

            if (!use_precomputed_intra) {
                if (pu_origin_y != 0) {
                    svt_memcpy(topNeighArray + ((uint64_t)1 << is16bit),
                               recon_neigh_y->top_array + ((uint64_t)pu_origin_x << is16bit),
                               bwidth * 2 << is16bit);
                }

                if (pu_origin_x != 0) {
                    uint16_t multipler = (pu_origin_y % sb_size_luma + bheight * 2) > sb_size_luma ? 1 : 2;
                    svt_memcpy(leftNeighArray + ((uint64_t)1 << is16bit),
                               recon_neigh_y->left_array + ((uint64_t)pu_origin_y << is16bit),
                               bheight * multipler << is16bit);
                }

                if (pu_origin_y != 0 && pu_origin_x != 0) {
                    topNeighArray[0] = leftNeighArray[0] =
                        recon_neigh_y->top_left_array[svt_aom_na_topleft_offset(recon_neigh_y, pu_origin_x, pu_origin_y)
                                                      << is16bit];
                }
            }
        }

        else if (plane == 1) {
            dst = pred_pic->u_buffer +
                ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->u_stride) << is16bit);
            dst_stride   = pred_pic->u_stride;
            intra_stride = intra_pred_desc.u_stride;

            if (blk_originy_uv != 0) {
                svt_memcpy(topNeighArray + ((uint64_t)1 << is16bit),
                           recon_neigh_cb->top_array + ((uint64_t)blk_originx_uv << is16bit),
                           bwidth_uv * 2 << is16bit);
            }

            if (blk_originx_uv != 0) {
                uint16_t multipler = (blk_originy_uv % sb_size_chroma + bheight_uv * 2) > sb_size_chroma ? 1 : 2;
                svt_memcpy(leftNeighArray + ((uint64_t)1 << is16bit),
                           recon_neigh_cb->left_array + ((uint64_t)blk_originy_uv << is16bit),
                           bheight_uv * multipler << is16bit);
            }

            if (blk_originy_uv != 0 && blk_originx_uv != 0) {
                topNeighArray[0] = leftNeighArray[0] =
                    recon_neigh_cb
                        ->top_left_array[svt_aom_na_topleft_offset(recon_neigh_cb, blk_originx_uv, blk_originy_uv / 2)
                                         << is16bit];
            }
        } else {
            dst = pred_pic->v_buffer +
                ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->v_stride) << is16bit);
            dst_stride   = pred_pic->v_stride;
            intra_stride = intra_pred_desc.v_stride;

            if (blk_originy_uv != 0) {
                svt_memcpy(topNeighArray + ((uint64_t)1 << is16bit),
                           recon_neigh_cr->top_array + ((uint64_t)blk_originx_uv << is16bit),
                           bwidth_uv * 2 << is16bit);
            }

            if (blk_originx_uv != 0) {
                uint16_t multipler = (blk_originy_uv % sb_size_chroma + bheight_uv * 2) > sb_size_chroma ? 1 : 2;
                svt_memcpy(leftNeighArray + ((uint64_t)1 << is16bit),
                           recon_neigh_cr->left_array + ((uint64_t)blk_originy_uv << is16bit),
                           bheight_uv * multipler << is16bit);
            }

            if (blk_originy_uv != 0 && blk_originx_uv != 0) {
                topNeighArray[0] = leftNeighArray[0] =
                    recon_neigh_cr
                        ->top_left_array[svt_aom_na_topleft_offset(recon_neigh_cr, blk_originx_uv, blk_originy_uv / 2)
                                         << is16bit];
            }
        }
        const TxSize tx_size    = tx_depth_to_tx_size[0][bsize];
        const TxSize tx_size_uv = av1_get_max_uv_txsize(bsize, 1, 1);

        if (!use_precomputed_intra || plane) {
            svt_aom_predict_intra_block(blk_ptr->av1xd,
                                        bsize,
                                        plane ? tx_size_uv : tx_size,
                                        SV1_interintra_to_intra_mode[interintra_mode],
                                        0,
                                        topNeighArray + ((uint64_t)1 << is16bit),
                                        leftNeighArray + ((uint64_t)1 << is16bit),
                                        &intra_pred_desc,
                                        0,
                                        0,
                                        plane,
                                        shape,
                                        0,
                                        0,
                                        &pcs->scs->seq_header,
                                        bit_depth);
        }

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
        if (is16bit) {
            svt_aom_combine_interintra_highbd(
                interintra_mode,
                use_wedge_interintra,
                interintra_wedge_index,
                INTERINTRA_WEDGE_SIGN,
                bsize,
                plane_bsize,
                dst,
                dst_stride,
                dst, // Inter pred buff
                dst_stride, // Inter pred stride
                use_precomputed_intra && !plane ? ctx->intrapred_buf[interintra_mode] : intra_pred, // Intra pred buff
                use_precomputed_intra && !plane ? bwidth : intra_stride, // Intra pred stride
                bit_depth);
        } else
#endif
        {
            svt_aom_combine_interintra(
                interintra_mode,
                use_wedge_interintra,
                interintra_wedge_index,
                INTERINTRA_WEDGE_SIGN,
                bsize,
                plane_bsize,
                dst,
                dst_stride,
                dst, // Inter pred buff
                dst_stride, // Inter pred stride
                use_precomputed_intra && !plane ? ctx->intrapred_buf[interintra_mode] : intra_pred, // Intra pred buff
                use_precomputed_intra && !plane ? bwidth : intra_stride); // Intra pred stride
        }
    }
}

static void compute_subpel_params(SequenceControlSet* scs, int16_t pre_y, int16_t pre_x, Mv mv,
                                  const struct ScaleFactors* const sf, uint16_t frame_width, uint16_t frame_height,
                                  uint8_t blk_width, uint8_t blk_height, MacroBlockD* av1xd, const uint32_t ss_y,
                                  const uint32_t ss_x, SV1_SubpelParams* subpel_params, int32_t* pos_y,
                                  int32_t* pos_x) {
    const int32_t is_scaled = av1_is_scaled(sf);

    if (is_scaled) {
        int orig_pos_y = (pre_y + 0) << SUBPEL_BITS;
        orig_pos_y += mv.y * (1 << (1 - ss_y));
        int orig_pos_x = (pre_x + 0) << SUBPEL_BITS;
        orig_pos_x += mv.x * (1 << (1 - ss_x));
        *pos_y = sf->scale_value_y(orig_pos_y, sf);
        *pos_x = sf->scale_value_x(orig_pos_x, sf);
        *pos_x += SCALE_EXTRA_OFF;
        *pos_y += SCALE_EXTRA_OFF;

        // Note 1: Equations of top and left are expanded from macro -AOM_LEFT_TOP_MARGIN_SCALED(ss_y),
        //      except recon ref padding in svt is 'scs->static_config.super_block_size * 2 + 32' when resize is on instead of 288.
        //      since 'is_scaled' is set, 'border_in_pixels' should be constant value of 2*sb_size+32
        //
        // Note 2: for issue 1835 (memory access underflow with scaled references):
        //      Limit top & left offset from AOM_INTERP_EXTEND(4) to INTERPOLATION_OFFSET(8) to avoid memory access underflow,
        //      because svt_aom_pack_block() may access src_mod - INTERPOLATION_OFFSET - (INTERPOLATION_OFFSET * src_stride) later.
        const int border_in_pixels = scs->super_block_size * 2 + 32;
        const int top              = -(((border_in_pixels >> ss_y) - INTERPOLATION_OFFSET) << SCALE_SUBPEL_BITS);
        const int left             = -(((border_in_pixels >> ss_x) - INTERPOLATION_OFFSET) << SCALE_SUBPEL_BITS);
        const int bottom           = ((frame_height >> ss_y) + AOM_INTERP_EXTEND) << SCALE_SUBPEL_BITS;
        const int right            = ((frame_width >> ss_x) + AOM_INTERP_EXTEND) << SCALE_SUBPEL_BITS;

        *pos_y = clamp(*pos_y, top, bottom);
        *pos_x = clamp(*pos_x, left, right);

        subpel_params->subpel_x = *pos_x & SCALE_SUBPEL_MASK;
        subpel_params->subpel_y = *pos_y & SCALE_SUBPEL_MASK;
        subpel_params->xs       = sf->x_step_q4;
        subpel_params->ys       = sf->y_step_q4;

        *pos_y = *pos_y >> SCALE_SUBPEL_BITS;
        *pos_x = *pos_x >> SCALE_SUBPEL_BITS;

    } else {
        const Mv mv_q4 = SV1_clamp_mv_to_umv_border_sb(av1xd, &mv, blk_width, blk_height, ss_x, ss_y);

        subpel_params->subpel_x = (mv_q4.x & SUBPEL_MASK) << SCALE_EXTRA_BITS;
        subpel_params->subpel_y = (mv_q4.y & SUBPEL_MASK) << SCALE_EXTRA_BITS;
        subpel_params->xs       = SCALE_SUBPEL_SHIFTS;
        subpel_params->ys       = SCALE_SUBPEL_SHIFTS;
        *pos_y                  = pre_y + (mv_q4.y >> SUBPEL_BITS);
        *pos_x                  = pre_x + (mv_q4.x >> SUBPEL_BITS);
    }
}

void tf_inter_predictor(SequenceControlSet* scs, uint8_t* src_ptr, uint8_t* dst_ptr, int16_t pre_y, int16_t pre_x,
                        Mv mv, const struct ScaleFactors* const sf, ConvolveParams* conv_params,
                        InterpFilters interp_filters, uint16_t frame_width, uint16_t frame_height, uint8_t blk_width,
                        uint8_t blk_height, MacroBlockD* av1xd, int32_t src_stride, int32_t dst_stride,
                        uint8_t bit_depth, uint8_t subsamling_shift) {
    SV1_SubpelParams subpel_params;
    int32_t          pos_y, pos_x;
    uint8_t          is_highbd = (uint8_t)(bit_depth > SVT_EIGHT_BIT);

    compute_subpel_params(scs,
                          pre_y,
                          pre_x,
                          mv,
                          sf,
                          frame_width,
                          frame_height,
                          blk_width,
                          blk_height,
                          av1xd,
                          0, //ss_y,
                          0, //ss_x,
                          &subpel_params,
                          &pos_y,
                          &pos_x);

    uint8_t* src_mod;
    src_mod = src_ptr + ((pos_x + (pos_y * src_stride)) * (1 << is_highbd));

    if (is_highbd) {
        uint16_t* src16 = (uint16_t*)src_mod;
        svt_highbd_inter_predictor(src16,
                                   src_stride << subsamling_shift,
                                   (uint16_t*)dst_ptr,
                                   dst_stride << subsamling_shift,
                                   &subpel_params,
                                   sf,
                                   blk_width,
                                   blk_height >> subsamling_shift,
                                   conv_params,
                                   interp_filters,
                                   0, //use_intrabc,
                                   bit_depth);
    } else {
        svt_inter_predictor(src_mod,
                            src_stride << subsamling_shift,
                            dst_ptr,
                            dst_stride << subsamling_shift,
                            &subpel_params,
                            sf,
                            blk_width,
                            blk_height >> subsamling_shift,
                            conv_params,
                            interp_filters,
                            0); // use_intrabc);
    }
}

void svt_aom_enc_make_inter_predictor(SequenceControlSet* scs, uint8_t* src_ptr, uint8_t* src_ptr_2b, uint8_t* dst_ptr,
                                      int16_t pre_y, int16_t pre_x, Mv mv, const struct ScaleFactors* const sf,
                                      ConvolveParams* conv_params, InterpFilters interp_filters,
                                      const InterInterCompoundData* const interinter_comp, uint8_t* seg_mask,
                                      uint16_t frame_width, uint16_t frame_height, uint8_t blk_width,
                                      uint8_t blk_height, BlockSize bsize, MacroBlockD* av1xd, int32_t src_stride,
                                      int32_t dst_stride, uint8_t plane, const uint32_t ss_y, const uint32_t ss_x,
                                      uint8_t bit_depth, uint8_t use_intrabc, uint8_t is_masked_compound,
                                      uint8_t is16bit, bool is_wm, WarpedMotionParams* wm_params) {
    if (is_wm) {
        if (is_masked_compound) {
            conv_params->do_average = 0;
            av1_make_masked_warp_inter_predictor(src_ptr,
                                                 src_ptr_2b,
                                                 src_stride,
                                                 frame_width >> ss_x,
                                                 frame_height >> ss_y,
                                                 dst_ptr,
                                                 dst_stride,
                                                 bsize,
                                                 blk_width,
                                                 blk_height,
                                                 conv_params,
                                                 interinter_comp,
                                                 seg_mask,
                                                 bit_depth,
                                                 plane,
                                                 pre_x,
                                                 pre_y,
                                                 wm_params,
                                                 is16bit);
            return;
        }
        svt_av2_warp_plane(wm_params,
                           (int)is16bit,
                           bit_depth,
                           src_ptr,
                           src_ptr_2b,
                           (int)(frame_width >> ss_x),
                           (int)(frame_height >> ss_y),
                           src_stride,
                           dst_ptr,
                           pre_x,
                           pre_y,
                           blk_width,
                           blk_height,
                           dst_stride,
                           ss_x,
                           ss_y,
                           conv_params);
    } else {
        SV1_SubpelParams subpel_params;
        int32_t          pos_y, pos_x;

        compute_subpel_params(scs,
                              pre_y,
                              pre_x,
                              mv,
                              sf,
                              frame_width,
                              frame_height,
                              blk_width,
                              blk_height,
                              av1xd,
                              ss_y,
                              ss_x,
                              &subpel_params,
                              &pos_y,
                              &pos_x);

        uint8_t* src_mod;
        uint8_t* src_mod_2b = NULL;
        if (src_ptr_2b) {
            src_mod    = src_ptr + ((pos_x + (pos_y * src_stride)));
            src_mod_2b = src_ptr_2b + ((pos_x + (pos_y * src_stride)));
        } else {
            src_mod = src_ptr + ((pos_x + (pos_y * src_stride)) * (1 << is16bit));
        }
        if (is_masked_compound) {
            conv_params->do_average = 0;
            av1_make_masked_scaled_inter_predictor(src_mod,
                                                   src_mod_2b,
                                                   src_stride,
                                                   dst_ptr,
                                                   dst_stride,
                                                   bsize,
                                                   blk_width,
                                                   blk_height,
                                                   interp_filters,
                                                   &subpel_params,
                                                   sf,
                                                   conv_params,
                                                   interinter_comp,
                                                   seg_mask,
                                                   bit_depth,
                                                   plane ? 1 : 0,
                                                   use_intrabc,
                                                   is16bit);
            return;
        }
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
        if (is16bit) {
            // for reference scaling, the reference frame block might be up to 4x the predictor
            // (both width and height can be scaled 2x), so pack enough buffer for the scaled reference
            DECLARE_ALIGNED(16, uint16_t, src16[PACKED_BUFFER_SIZE * 4]);
            uint16_t* src16_ptr;
            int32_t   src_stride16;
            if (src_ptr_2b) {
                // pack the reference into temp 16bit buffer
                uint8_t  offset       = INTERPOLATION_OFFSET;
                uint32_t width_scale  = 1;
                uint32_t height_scale = 1;
                if (av1_is_scaled(sf)) {
                    width_scale  = sf->x_scale_fp != REF_NO_SCALE ? 2 : 1;
                    height_scale = sf->y_scale_fp != REF_NO_SCALE ? 2 : 1;
                }
                // optimize stride from MAX_SB_SIZE to blk_width to minimum the block buffer size
                src_stride16 = blk_width * width_scale + (offset << 1);
                // 16-byte align of src16
                if (src_stride16 % 8) {
                    src_stride16 = ALIGN_POWER_OF_TWO(src_stride16, 3);
                }

                svt_aom_pack_block(src_mod - offset - (offset * src_stride),
                                   src_stride,
                                   src_mod_2b - offset - (offset * src_stride),
                                   src_stride,
                                   src16,
                                   src_stride16,
                                   blk_width * width_scale + (offset << 1),
                                   blk_height * height_scale + (offset << 1));
                src16_ptr = src16 + offset + (offset * src_stride16);
            } else {
                src16_ptr    = (uint16_t*)src_mod;
                src_stride16 = src_stride;
            }
            svt_highbd_inter_predictor(src16_ptr,
                                       src_stride16,
                                       (uint16_t*)dst_ptr,
                                       dst_stride,
                                       &subpel_params,
                                       sf,
                                       blk_width,
                                       blk_height,
                                       conv_params,
                                       interp_filters,
                                       use_intrabc,
                                       bit_depth);
        } else
#endif
        {
            svt_inter_predictor(src_mod,
                                src_stride,
                                dst_ptr,
                                dst_stride,
                                &subpel_params,
                                sf,
                                blk_width,
                                blk_height,
                                conv_params,
                                interp_filters,
                                use_intrabc);
        }
    }
}

SvtErrorType svt_aom_simple_luma_unipred(SequenceControlSet* scs, ScaleFactors sf_identity, uint32_t interp_filters,
                                         BlkStruct* blk_ptr, Mv mv, uint16_t pu_origin_x, uint16_t pu_origin_y,
                                         uint8_t bwidth, uint8_t bheight, PictureBufferDesc* ref_pic_list0,
                                         PictureBufferDesc* prediction_ptr, uint16_t dst_origin_x,
                                         uint16_t dst_origin_y, uint8_t bit_depth, uint8_t subsampling_shift) {
    uint8_t      is16bit      = bit_depth > SVT_EIGHT_BIT;
    SvtErrorType return_error = SVT_ErrorNone;
    DECLARE_ALIGNED(32, uint16_t, tmp_dstY[128 * 128]); //move this to context if stack does not hold.

    uint8_t is_compound = 0;

    uint8_t*       src_ptr;
    uint8_t*       dst_ptr;
    ConvolveParams conv_params;
    // List0-Y
    assert(ref_pic_list0 != NULL);

    src_ptr = ref_pic_list0->y_buffer;
    dst_ptr = prediction_ptr->y_buffer + ((dst_origin_x + (dst_origin_y)*prediction_ptr->y_stride) << is16bit);

    int32_t dst_stride = prediction_ptr->y_stride;
    /*ScaleFactor*/
    const struct ScaleFactors* const sf = &sf_identity;
    conv_params                         = SV1_get_conv_params_no_round(0, 0, 0, tmp_dstY, 128, is_compound, bit_depth);

    tf_inter_predictor(scs,
                       src_ptr,
                       dst_ptr,
                       (int16_t)pu_origin_y,
                       (int16_t)pu_origin_x,
                       mv,
                       sf,
                       &conv_params,
                       interp_filters,
                       ref_pic_list0->width,
                       ref_pic_list0->height,
                       bwidth,
                       bheight,
                       blk_ptr->av1xd,
                       ref_pic_list0->y_stride,
                       dst_stride,
                       bit_depth,
                       subsampling_shift);
    return return_error;
}

// special treatment for chroma in 4XN/NX4 blocks if one of the neighbour blocks of the parent square is
// intra the chroma prediction will follow the normal path using the luma MV of the current nsq block which
// is the latest sub8x8. for this case: only uniPred is allowed.
//
// return whether sub8x8_inter prediction is performed
static uint8_t inter_chroma_4xn_pred(PictureControlSet* pcs, MacroBlockD* xd, BlockModeInfo* block_mi,
                                     PictureBufferDesc* pred_pic, uint16_t dst_origin_x, uint16_t dst_origin_y,
                                     uint16_t pu_origin_x_chroma, uint16_t pu_origin_y_chroma, uint8_t ss_x,
                                     uint8_t ss_y, const BlockSize bsize, ConvolveParams* conv_params_cb,
                                     ConvolveParams* conv_params_cr, ScaleFactors* sf_identity, uint8_t* seg_mask,
                                     uint8_t bit_depth) {
    assert(bsize < SV1_BLOCK_SIZES_ALL);
    assert(pcs != NULL);

    uint8_t is16bit = bit_depth > SVT_EIGHT_BIT;

    // CHKN fill current mi from current block
    // only need to update top left mbmi for partition b/c all other MI blocks will reference the top left
    MbModeInfo* mbmi              = xd->mi[0];
    mbmi->block_mi.use_intrabc    = block_mi->use_intrabc;
    mbmi->block_mi.ref_frame[0]   = block_mi->ref_frame[0];
    mbmi->block_mi.interp_filters = block_mi->interp_filters;
    mbmi->block_mi.mv[0].as_int   = block_mi->mv[0].as_int;
    if (SV1_has_second_ref(block_mi)) {
        mbmi->block_mi.mv[1].as_int = block_mi->mv[0].as_int;
    }

    const uint8_t sub8x8_inter = (SV1_block_size_wide[bsize] < 8 && ss_x) || (SV1_block_size_high[bsize] < 8 && ss_y);

    if (!sub8x8_inter || block_mi->use_intrabc) {
        return 0;
    }

    // For sub8x8 chroma blocks, we may be covering more than one luma block's
    // worth of pixels. Thus (mi_x, mi_y) may not be the correct coordinates for
    // the top-left corner of the prediction source - the correct top-left corner
    // is at (pre_x, pre_y).
    const int32_t row_start = (SV1_block_size_high[bsize] == 4) && ss_y ? -1 : 0;
    const int32_t col_start = (SV1_block_size_wide[bsize] == 4) && ss_x ? -1 : 0;

    for (int32_t row = row_start; row <= 0; ++row) {
        for (int32_t col = col_start; col <= 0; ++col) {
            const MbModeInfo* this_mbmi = xd->mi[row * xd->mi_stride + col];
            if (!SV1_is_inter_block(&this_mbmi->block_mi)) {
                return 0;
            }
        }
    }

    assert(sub8x8_inter);
    // block size
    const int32_t   b4_w        = SV1_block_size_wide[bsize] >> ss_x;
    const int32_t   b4_h        = SV1_block_size_high[bsize] >> ss_y;
    const BlockSize plane_bsize = svt_aom_scale_chroma_bsize(bsize, ss_x, ss_y);
    assert(plane_bsize < SV1_BLOCK_SIZES_ALL);
    const int32_t b8_w = SV1_block_size_wide[plane_bsize] >> ss_x;
    const int32_t b8_h = SV1_block_size_high[plane_bsize] >> ss_y;

    ScaleFactors scale_factors[SV1_REF_FRAMES];
    if (!block_mi->use_intrabc && !pcs->ppcs->is_not_scaled) {
        // Generate all possible scale factors since we will loop over the neighbours, which could use any of the ref pics
        // TODO: generate scale factors in the loop only for needed refs, and save results to avoid redoing
        for (int ref_it = 0; ref_it < pcs->ppcs->av2_tot_ref_frame_types; ++ref_it) {
            MV_REFERENCE_FRAME rf_av2[2];
            av2_set_ref_frame(rf_av2, pcs->ppcs->av2_ref_frame_type_arr[ref_it]);
            MvReferenceFrame rf[2] = {av2_ref_to_av1_ref(rf_av2[0]), av2_ref_to_av1_ref(rf_av2[1])};

            //single ref/list
            if (rf[1] != SV1_NONE_FRAME) {
                continue;
            }
            PictureBufferDesc* ref_pic_ptr = svt_aom_get_ref_pic_buffer(pcs, rf[0]);

            svt_av2_setup_scale_factors_for_frame(&(scale_factors[rf[0]]),
                                                  ref_pic_ptr->width,
                                                  ref_pic_ptr->height,
                                                  pcs->ppcs->enhanced_pic->width,
                                                  pcs->ppcs->enhanced_pic->height);
        }
    }

    int32_t row = row_start;
    for (int32_t y = 0; y < b8_h; y += b4_h) {
        int32_t col = col_start;
        for (int32_t x = 0; x < b8_w; x += b4_w) {
            const MbModeInfo* this_mbmi = xd->mi[row * xd->mi_stride + col];
            // bipred disallowed when a block dimension is <8, so rf[1] is SV1_NONE_FRAME
            PictureBufferDesc* ref_pic = svt_aom_get_ref_pic_buffer(pcs, this_mbmi->block_mi.ref_frame[0]);

            const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs->ppcs->is_not_scaled)
                ? sf_identity
                : &(scale_factors[this_mbmi->block_mi.ref_frame[0]]);

            // Cb
            uint8_t* src_ptr = ref_pic->u_buffer;

            uint8_t* src_ptr_2b = NULL;
            if (ref_pic->u_buffer_bit_inc) {
                src_ptr_2b = ref_pic->u_buffer_bit_inc;
            }
            uint8_t* dst_ptr = pred_pic->u_buffer +
                (((((dst_origin_x >> 3) << 3)) / 2 + (((dst_origin_y >> 3) << 3)) / 2 * pred_pic->u_stride) << is16bit);
            dst_ptr += (x + y * pred_pic->u_stride) << is16bit;
            int32_t dst_stride = pred_pic->u_stride;

            svt_aom_enc_make_inter_predictor(
                pcs->ppcs->scs,
                src_ptr,
                src_ptr_2b,
                dst_ptr,
                pu_origin_y_chroma + y,
                pu_origin_x_chroma + x,
                this_mbmi->block_mi.mv[0],
                sf,
                conv_params_cb,
                this_mbmi->block_mi.interp_filters,
                &this_mbmi->block_mi.interinter_comp, // not used b/c bipred not allowed for 4xN blocks
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                (uint8_t)b4_w,
                (uint8_t)b4_h,
                bsize,
                xd,
                ref_pic->u_stride,
                dst_stride,
                1,
                ss_y,
                ss_x,
                bit_depth,
                0, //block_mi->use_intrabc, // if was intrabc, exit earlier in the function
                0,
                is16bit,
                0, // is_wm
                NULL); // wm_params

            //Cr
            src_ptr    = ref_pic->v_buffer;
            src_ptr_2b = NULL;
            if (ref_pic->v_buffer_bit_inc) {
                src_ptr_2b = ref_pic->v_buffer_bit_inc;
            }
            dst_ptr = pred_pic->v_buffer +
                (((((dst_origin_x >> 3) << 3)) / 2 + (((dst_origin_y >> 3) << 3)) / 2 * pred_pic->v_stride) << is16bit);
            dst_ptr += (x + y * pred_pic->v_stride) << is16bit;
            dst_stride = pred_pic->v_stride;

            svt_aom_enc_make_inter_predictor(
                pcs->ppcs->scs,
                src_ptr,
                src_ptr_2b,
                dst_ptr,
                pu_origin_y_chroma + y,
                pu_origin_x_chroma + x,
                this_mbmi->block_mi.mv[0],
                sf,
                conv_params_cr,
                this_mbmi->block_mi.interp_filters,
                &this_mbmi->block_mi.interinter_comp, // not used b/c bipred not allowed for 4xN blocks
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                (uint8_t)b4_w,
                (uint8_t)b4_h,
                bsize,
                xd,
                ref_pic->v_stride,
                dst_stride,
                2,
                ss_y,
                ss_x,
                bit_depth,
                0, //block_mi->use_intrabc, // if was intrabc, exit earlier in the function
                0,
                is16bit,
                0, // is_wm
                NULL); // wm_params

            ++col;
        }
        ++row;
    }

    return sub8x8_inter;
}

// The offset for the ref pic block is (ref_origin_x, ref_origin_y)
SvtErrorType svt_aom_inter_prediction(SequenceControlSet* scs, PictureControlSet* pcs, BlockModeInfo* block_mi,
                                      WarpedMotionParams* wm_params_0, WarpedMotionParams* wm_params_1,
                                      BlkStruct* blk_ptr, const BlockSize bsize, const Part shape,
                                      bool use_precomputed_ii, ModeDecisionContext* ctx,
                                      NeighborArrayUnit* recon_neigh_y, NeighborArrayUnit* recon_neigh_cb,
                                      NeighborArrayUnit* recon_neigh_cr, PictureBufferDesc* ref_pic_0,
                                      PictureBufferDesc* ref_pic_1, uint16_t ref_origin_x, uint16_t ref_origin_y,
                                      PictureBufferDesc* pred_pic, uint16_t dst_origin_x, uint16_t dst_origin_y,
                                      uint32_t component_mask, uint8_t bit_depth, uint8_t is_16bit_pipeline) {
    const uint8_t is16bit     = bit_depth > SVT_EIGHT_BIT || is_16bit_pipeline;
    const uint8_t is_compound = SV1_has_second_ref(block_mi);

    // Process chroma after luma to re-use buffer. ctx is NULL only on the temporal-filtering
    // path, which is single-ref and so never dereferences these.
    uint16_t* tmp_dst_y  = ctx ? ctx->tmp_conv_buf : NULL;
    uint16_t* tmp_dst_cb = tmp_dst_y;
    uint16_t* tmp_dst_cr = ctx ? &ctx->tmp_conv_buf[64 * 64] : NULL;

    // seg_mask is computed for luma and used for chroma
    uint8_t* seg_mask = ctx ? ctx->seg_mask_buf : NULL;

    uint8_t* src_ptr;
    uint8_t* src_ptr_2b = NULL;

#if CONFIG_REMOVE_DIST_WTD_COMP
    int32_t fwd_offset = 0, bck_offset = 0, use_dist_wtd_comp_avg = 0;
#endif

    const uint8_t bwidth      = SV1_block_size_wide[bsize];
    const uint8_t bheight     = SV1_block_size_high[bsize];
    ScaleFactors  sf_identity = scs->sf_identity;

    ScaleFactors ref0_scale_factors;
    if (pcs != NULL && !pcs->ppcs->is_not_scaled && ref_pic_0 != NULL) {
        svt_av2_setup_scale_factors_for_frame(&ref0_scale_factors,
                                              ref_pic_0->width,
                                              ref_pic_0->height,
                                              pcs->ppcs->enhanced_pic->width,
                                              pcs->ppcs->enhanced_pic->height);
    }

    ScaleFactors ref1_scale_factors;
    if (pcs != NULL && !pcs->ppcs->is_not_scaled && ref_pic_1 != NULL) {
        svt_av2_setup_scale_factors_for_frame(&ref1_scale_factors,
                                              ref_pic_1->width,
                                              ref_pic_1->height,
                                              pcs->ppcs->enhanced_pic->width,
                                              pcs->ppcs->enhanced_pic->height);
    }

#if !CONFIG_REMOVE_DIST_WTD_COMP
    // Get compound info; computed once at beginning as the data is the same for luma/chroma
    if (is_compound) {
        svt_av2_dist_wtd_comp_weight_assign(&pcs->ppcs->scs->seq_header,
                                            pcs->ppcs->cur_order_hint, // cur_frame_index,
                                            pcs->ppcs->ref_order_hint[block_mi->ref_frame[0] - 1], // bck_frame_index,
                                            pcs->ppcs->ref_order_hint[block_mi->ref_frame[1] - 1], // fwd_frame_index,
                                            block_mi->compound_idx,
                                            0, // order_idx,
                                            &fwd_offset,
                                            &bck_offset,
                                            &use_dist_wtd_comp_avg,
                                            is_compound);
    }
#endif

    // Perform luma prediction
    if (component_mask & PICTURE_BUFFER_DESC_LUMA_MASK) {
        const uint8_t  ss_x          = 0;
        const uint8_t  ss_y          = 0;
        ConvolveParams conv_params_y = SV1_get_conv_params_no_round(0, 0, 0, tmp_dst_y, 128, is_compound, bit_depth);
        uint8_t*       dst_ptr_y = pred_pic->y_buffer + ((dst_origin_x + (dst_origin_y)*pred_pic->y_stride) << is16bit);

        for (int ref_itr = 0; ref_itr < 1 + is_compound; ref_itr++) {
            PictureBufferDesc*  ref_pic   = ref_itr ? ref_pic_1 : ref_pic_0;
            WarpedMotionParams* wm_params = ref_itr ? wm_params_1 : wm_params_0;
            bool                is_wm     = block_mi->motion_mode == SV1_WARPED_CAUSAL ||
                SV1_is_global_mv_block(block_mi->mode, bsize, wm_params ? wm_params->wmtype : TRANSLATION);
            // for 4xN blocks, useWarp will be set to 0 (see section 7.11.3.1 of the AV1 spec)
            assert(IMPLIES(is_wm, bwidth >= 8 && bheight >= 8));
            if (ref_itr /*&& is_compound*/) {
                conv_params_y.do_average            = 1;
                conv_params_y.fwd_offset            = fwd_offset;
                conv_params_y.bck_offset            = bck_offset;
                conv_params_y.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                conv_params_y.use_jnt_comp_avg      = conv_params_y.use_dist_wtd_comp_avg;
            }

            if (ref_pic->y_buffer_bit_inc) {
                src_ptr    = ref_pic->y_buffer;
                src_ptr_2b = ref_pic->y_buffer_bit_inc;
            } else {
                src_ptr    = ref_pic->y_buffer;
                src_ptr_2b = NULL;
            }
            // ScaleFactor
            const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs == NULL || pcs->ppcs->is_not_scaled)
                ? &sf_identity
                : ref_itr ? &ref1_scale_factors
                          : &ref0_scale_factors;

            svt_aom_enc_make_inter_predictor(
                scs,
                src_ptr,
                src_ptr_2b,
                dst_ptr_y,
                (int16_t)ref_origin_y,
                (int16_t)ref_origin_x,
                block_mi->mv[ref_itr],
                sf,
                &conv_params_y,
                block_mi->interp_filters,
                &block_mi->interinter_comp,
                seg_mask,
                ref_pic->width,
                ref_pic->height,
                bwidth,
                bheight,
                bsize,
                blk_ptr->av1xd,
                ref_pic->y_stride,
                pred_pic->y_stride,
                0,
                ss_y,
                ss_x,
                bit_depth,
                block_mi->use_intrabc,
                ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                is16bit,
                is_wm,
                wm_params);
        }
    }

    // Perform chroma prediction
    if ((component_mask & PICTURE_BUFFER_DESC_CHROMA_MASK)) {
        assert(IMPLIES(ctx, ctx->has_uv));
        uint8_t* dst_ptr_cb = pred_pic->u_buffer +
            ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->u_stride) << is16bit);
        uint8_t* dst_ptr_cr = pred_pic->v_buffer +
            ((ROUND_UV(dst_origin_x) / 2 + ROUND_UV(dst_origin_y) / 2 * pred_pic->v_stride) << is16bit);
        ConvolveParams  conv_params_cb = SV1_get_conv_params_no_round(0, 0, 0, tmp_dst_cb, 64, is_compound, bit_depth);
        ConvolveParams  conv_params_cr = SV1_get_conv_params_no_round(0, 0, 0, tmp_dst_cr, 64, is_compound, bit_depth);
        const uint8_t   ss_x           = 1; // pd->subsampling_x;
        const uint8_t   ss_y           = 1; //pd->subsampling_y;
        const BlockSize bsize_uv       = SV1_get_plane_block_size(bsize, ss_x, ss_y);
        const int       bwidth_uv      = SV1_block_size_wide[bsize_uv];
        const int       bheight_uv     = SV1_block_size_high[bsize_uv];
        const int16_t   pu_origin_y_chroma = ROUND_UV(ref_origin_y) / 2;
        const int16_t   pu_origin_x_chroma = ROUND_UV(ref_origin_x) / 2;
        uint8_t         sub8x8_inter       = 0;

        // special treatment for chroma in 4XN/NX4 blocks if one of the neighbour blocks of the parent square is
        // intra the chroma prediction will follow the normal path using the luma MV of the current nsq block which
        // is the latest sub8x8. for this case: only uniPred is allowed.
        if ((bwidth == 4 || bheight == 4) && pcs) {
            assert(!is_compound);
            sub8x8_inter = inter_chroma_4xn_pred(pcs,
                                                 blk_ptr->av1xd,
                                                 block_mi,
                                                 pred_pic,
                                                 dst_origin_x,
                                                 dst_origin_y,
                                                 pu_origin_x_chroma,
                                                 pu_origin_y_chroma,
                                                 ss_x,
                                                 ss_y,
                                                 bsize,
                                                 &conv_params_cb,
                                                 &conv_params_cr,
                                                 &sf_identity,
                                                 seg_mask,
                                                 bit_depth);
        }

        if (!sub8x8_inter) {
            for (int ref_itr = 0; ref_itr < 1 + is_compound; ref_itr++) {
                PictureBufferDesc* ref_pic = ref_itr ? ref_pic_1 : ref_pic_0;
                assert(ref_pic != NULL);
                WarpedMotionParams* wm_params = ref_itr ? wm_params_1 : wm_params_0;
                // for block dimensions where chroma would be 4, useWarp will be set to 0 (see section 7.11.3.1 of the AV1 spec),
                // so use translation prediction for chroma
                bool is_wm = (block_mi->motion_mode == SV1_WARPED_CAUSAL ||
                              SV1_is_global_mv_block(
                                  block_mi->mode, bsize_uv, wm_params ? wm_params->wmtype : TRANSLATION)) &&
                    bwidth_uv >= 8 && bheight_uv >= 8;
                if (ref_itr /*&& is_compound*/) {
                    conv_params_cb.do_average            = 1;
                    conv_params_cb.fwd_offset            = fwd_offset;
                    conv_params_cb.bck_offset            = bck_offset;
                    conv_params_cb.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                    conv_params_cb.use_jnt_comp_avg      = conv_params_cb.use_dist_wtd_comp_avg;

                    conv_params_cr.do_average            = 1;
                    conv_params_cr.fwd_offset            = fwd_offset;
                    conv_params_cr.bck_offset            = bck_offset;
                    conv_params_cr.use_dist_wtd_comp_avg = use_dist_wtd_comp_avg;
                    conv_params_cr.use_jnt_comp_avg      = conv_params_cr.use_dist_wtd_comp_avg;
                }
                // ScaleFactor
                const struct ScaleFactors* const sf = (block_mi->use_intrabc || pcs == NULL || pcs->ppcs->is_not_scaled)
                    ? &sf_identity
                    : ref_itr ? &ref1_scale_factors
                              : &ref0_scale_factors;

                // Cb pred
                if (ref_pic->u_buffer_bit_inc) {
                    src_ptr    = ref_pic->u_buffer;
                    src_ptr_2b = ref_pic->u_buffer_bit_inc;
                } else {
                    src_ptr    = ref_pic->u_buffer;
                    src_ptr_2b = NULL;
                }

                svt_aom_enc_make_inter_predictor(
                    scs,
                    src_ptr,
                    src_ptr_2b,
                    dst_ptr_cb,
                    pu_origin_y_chroma,
                    pu_origin_x_chroma,
                    block_mi->mv[ref_itr],
                    sf,
                    &conv_params_cb,
                    block_mi->interp_filters,
                    &block_mi->interinter_comp,
                    seg_mask,
                    ref_pic->width,
                    ref_pic->height,
                    (uint8_t)bwidth_uv,
                    (uint8_t)bheight_uv,
                    bsize,
                    blk_ptr->av1xd,
                    ref_pic->u_stride,
                    pred_pic->u_stride,
                    1,
                    ss_y,
                    ss_x,
                    bit_depth,
                    block_mi->use_intrabc,
                    ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                    is16bit,
                    is_wm,
                    wm_params);

                // Pred Cr
                if (ref_pic->v_buffer_bit_inc) {
                    src_ptr    = ref_pic->v_buffer;
                    src_ptr_2b = ref_pic->v_buffer_bit_inc;
                } else {
                    src_ptr    = ref_pic->v_buffer;
                    src_ptr_2b = NULL;
                }
                svt_aom_enc_make_inter_predictor(
                    scs,
                    src_ptr,
                    src_ptr_2b,
                    dst_ptr_cr,
                    pu_origin_y_chroma,
                    pu_origin_x_chroma,
                    block_mi->mv[ref_itr],
                    sf,
                    &conv_params_cr,
                    block_mi->interp_filters,
                    &block_mi->interinter_comp,
                    seg_mask,
                    ref_pic->width,
                    ref_pic->height,
                    bwidth_uv,
                    bheight_uv,
                    bsize,
                    blk_ptr->av1xd,
                    ref_pic->v_stride,
                    pred_pic->v_stride,
                    2,
                    ss_y,
                    ss_x,
                    bit_depth,
                    block_mi->use_intrabc,
                    ref_itr /*&& is_compound */ && svt_aom_is_masked_compound_type(block_mi->interinter_comp.type),
                    is16bit,
                    is_wm,
                    wm_params);
            }
        }
    }

    if (block_mi->is_interintra_used) {
        inter_intra_prediction(pcs,
                               ctx,
                               use_precomputed_ii,
                               pred_pic,
                               block_mi->interintra_mode,
                               block_mi->use_wedge_interintra,
                               block_mi->interintra_wedge_index,
                               recon_neigh_y,
                               recon_neigh_cb,
                               recon_neigh_cr,
                               blk_ptr,
                               bsize,
                               shape,
                               ref_origin_x,
                               ref_origin_y,
                               dst_origin_x,
                               dst_origin_y,
                               component_mask,
                               bit_depth,
                               is16bit);
    }

    return SVT_ErrorNone;
}

bool svt_aom_calc_pred_masked_compound(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    SequenceControlSet* scs     = pcs->scs;
    uint8_t             hbd_md  = ctx->hbd_md == SVT_DUAL_BIT_MD ? SVT_8_BIT_MD : ctx->hbd_md;
    PictureBufferDesc*  src_pic = hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
    uint32_t            bwidth  = ctx->blk_geom->bwidth;
    uint32_t            bheight = ctx->blk_geom->bheight;
    PictureBufferDesc   pred_desc;
    pred_desc.border   = 0;
    pred_desc.y_stride = bwidth;

    const Mv           mv_0      = {.as_int = cand->block_mi.mv[0].as_int};
    const Mv           mv_1      = {.as_int = cand->block_mi.mv[1].as_int};
    PictureBufferDesc* ref_pic_0 = svt_aom_get_ref_pic_buffer(pcs, cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic_1 = svt_aom_get_ref_pic_buffer(pcs, cand->block_mi.ref_frame[1]);

    bool found_l0 = false;
    for (int bufi = 0; bufi < ctx->cmp_store.pred0_cnt; bufi++) {
        if (mv_0.as_int == ctx->cmp_store.pred0_mv[bufi].as_int) {
            found_l0   = true;
            ctx->pred0 = ctx->cmp_store.pred0_buf[bufi];
            break;
        }
    }

    if (!found_l0) {
        svt_aom_assert_err(ctx->cmp_store.pred0_cnt < 4, "compound store full \n");
        ctx->cmp_store.pred0_mv[ctx->cmp_store.pred0_cnt].as_int = mv_0.as_int;
        ctx->pred0                                               = ctx->cmp_store.pred0_buf[ctx->cmp_store.pred0_cnt++];
    }

    pred_desc.y_buffer = ctx->pred0;

    //we call the regular inter prediction path here(no compound)
    if (!found_l0) {
        // Generate unipred prediction for the first ref. Therefore, copy settings from candidate and force
        // it to be a unipred candidate.
        BlockModeInfo block_mi      = cand->block_mi;
        block_mi.ref_frame[1]       = SV1_NONE_FRAME;
        block_mi.mode               = cand->block_mi.mode == SV1_GLOBAL_GLOBALMV ? SV1_GLOBALMV : SV1_NEWMV;
        block_mi.is_interintra_used = 0;
        block_mi.interp_filters     = 0;
        svt_aom_inter_prediction(scs,
                                 pcs,
                                 &block_mi,
                                 &cand->wm_params_l0,
                                 NULL,
                                 ctx->blk_ptr,
                                 ctx->blk_geom->bsize,
                                 ctx->shape,
                                 false, //use_precomputed_ii
                                 ctx,
                                 NULL,
                                 NULL,
                                 NULL,
                                 ref_pic_0,
                                 NULL, // Doing unipred prediction for first ref
                                 ctx->blk_org_x,
                                 ctx->blk_org_y,
                                 &pred_desc, //output
                                 0, //output org_x,
                                 0, //output org_y,
                                 PICTURE_BUFFER_DESC_LUMA_MASK,
                                 hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT,
                                 0); // is_16bit_pipeline
    }

    bool found_l1 = false;
    for (int bufi = 0; bufi < ctx->cmp_store.pred1_cnt; bufi++) {
        if (mv_1.as_int == ctx->cmp_store.pred1_mv[bufi].as_int) {
            found_l1   = true;
            ctx->pred1 = ctx->cmp_store.pred1_buf[bufi];
            break;
        }
    }

    if (!found_l1) {
        svt_aom_assert_err(ctx->cmp_store.pred1_cnt < 4, "compound store full \n");
        ctx->cmp_store.pred1_mv[ctx->cmp_store.pred1_cnt].as_int = mv_1.as_int;
        ctx->pred1                                               = ctx->cmp_store.pred1_buf[ctx->cmp_store.pred1_cnt++];
    }

    //ref1 prediction
    pred_desc.y_buffer = ctx->pred1;

    //we call the regular inter prediction path here(no compound)
    if (!found_l1) {
        // Generate unipred prediction for the second ref. Therefore, copy settings from candidate and force
        // it to be a unipred candidate. Overwrite the ref frame and MV so that the prediction is for the
        // second ref.
        BlockModeInfo block_mi      = cand->block_mi;
        block_mi.mv[0]              = block_mi.mv[1];
        block_mi.ref_frame[0]       = block_mi.ref_frame[1];
        block_mi.ref_frame[1]       = SV1_NONE_FRAME;
        block_mi.mode               = cand->block_mi.mode == SV1_GLOBAL_GLOBALMV ? SV1_GLOBALMV : SV1_NEWMV;
        block_mi.is_interintra_used = 0;
        block_mi.interp_filters     = 0;
        svt_aom_inter_prediction(scs,
                                 pcs,
                                 &block_mi,
                                 &cand->wm_params_l1,
                                 NULL,
                                 ctx->blk_ptr,
                                 ctx->blk_geom->bsize,
                                 ctx->shape,
                                 false, //use_precomputed_ii
                                 ctx,
                                 NULL,
                                 NULL,
                                 NULL,
                                 ref_pic_1,
                                 NULL, // Doing unipred prediction for second ref
                                 ctx->blk_org_x,
                                 ctx->blk_org_y,
                                 &pred_desc, //output
                                 0, //output org_x,
                                 0, //output org_y,
                                 PICTURE_BUFFER_DESC_LUMA_MASK,
                                 hbd_md ? SVT_TEN_BIT : SVT_EIGHT_BIT,
                                 0); // is_16bit_pipeline
    }

    bool     exit_compound_prep  = false;
    uint32_t pred0_to_pred1_dist = 0;

    if (hbd_md) {
        pred0_to_pred1_dist = sad_16b_kernel(
            (uint16_t*)ctx->pred0, bwidth, (uint16_t*)ctx->pred1, bwidth, bheight, bwidth);
    } else {
        pred0_to_pred1_dist = svt_nxm_sad_kernel(ctx->pred0, bwidth, ctx->pred1, bwidth, bheight, bwidth);
    }

    if (pred0_to_pred1_dist < (bheight * bwidth * ctx->inter_comp_ctrls.pred0_to_pred1_mult)) {
        exit_compound_prep = true;
        return exit_compound_prep;
    }

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    if (hbd_md) {
        uint16_t* src_buf_hbd = (uint16_t*)src_pic->y_buffer + (ctx->blk_org_x) + (ctx->blk_org_y) * src_pic->y_stride;
        svt_aom_highbd_subtract_block(bheight,
                                      bwidth,
                                      ctx->residual1,
                                      bwidth,
                                      (uint8_t*)src_buf_hbd,
                                      src_pic->y_stride,
                                      (uint8_t*)ctx->pred1,
                                      bwidth,
                                      SVT_TEN_BIT);
        svt_aom_highbd_subtract_block(bheight,
                                      bwidth,
                                      ctx->diff10,
                                      bwidth,
                                      (uint8_t*)ctx->pred1,
                                      bwidth,
                                      (uint8_t*)ctx->pred0,
                                      bwidth,
                                      SVT_TEN_BIT);
    } else
#endif
    {
        uint8_t* src_buf = src_pic->y_buffer + (ctx->blk_org_x) + (ctx->blk_org_y) * src_pic->y_stride;
        svt_aom_subtract_block(bheight, bwidth, ctx->residual1, bwidth, src_buf, src_pic->y_stride, ctx->pred1, bwidth);
        svt_aom_subtract_block(bheight, bwidth, ctx->diff10, bwidth, ctx->pred1, bwidth, ctx->pred0, bwidth);
    }

    return exit_compound_prep;
}

void svt_aom_search_compound_diff_wedge(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidate* cand) {
    pick_interinter_mask(pcs,
                         ctx,
                         &cand->block_mi.interinter_comp,
                         ctx->blk_geom->bsize,
                         ctx->pred0,
                         ctx->pred1,
                         ctx->residual1,
                         ctx->diff10);
}

void av2_enc_build_inter_predictor(const AV2_COMMON* cm, MACROBLOCKD* xd, int mi_row, int mi_col, const BUFFER_SET* ctx,
                                   BLOCK_SIZE bsize, int plane_from, int plane_to);
void copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd);

// Applies IBC morph/BAWP to the built luma prediction (cand_bf->pred_buf16[0]).
// av2_build_morph_pred operates on a single 16-bit full-frame buffer, so the block's prediction
// and its committed top/left recon neighbours (ctx->recon_neigh_y) are staged into the IBC recon
// mirror, morphed in place, copied back to pred_buf16, and the mirror is then restored.
static void apply_ibc_morph_pred(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                                 MACROBLOCKD* xd, BLOCK_SIZE bsize, uint16_t* ibc_mirror_y, int ibc_mirror_ys,
                                 int ibc_mirror_w, int ibc_mirror_h) {
    const int          blk_w       = block_size_wide[bsize];
    const int          blk_h       = block_size_high[bsize];
    const int          mir_stride  = ibc_mirror_ys;
    const int          pred_stride = (int)cand_bf->pred_stride16;
    const int          blk_x = (int)ctx->blk_org_x, blk_y = (int)ctx->blk_org_y;
    const int          has_top     = (xd->mi_row > xd->tile.mi_row_start);
    const int          has_left    = (xd->mi_col > xd->tile.mi_col_start);
    const int          valid_w     = (blk_x + blk_w > ibc_mirror_w) ? (ibc_mirror_w - blk_x) : blk_w;
    const int          valid_h     = (blk_y + blk_h > ibc_mirror_h) ? (ibc_mirror_h - blk_y) : blk_h;
    uint16_t*          mir_blk     = ibc_mirror_y + (size_t)blk_y * mir_stride + blk_x;
    uint16_t*          pred        = cand_bf->pred_buf16[0];
    NeighborArrayUnit* recon_neigh = ctx->recon_neigh_y;
    // 1) Copy the block prediction into the mirror (save the overwritten region).
    uint16_t* saved_blk;
    SVT_MALLOC_NO_CHECK(saved_blk, (size_t)blk_w * blk_h * sizeof(uint16_t));
    for (int r = 0; r < blk_h; ++r) {
        memcpy(saved_blk + (size_t)r * blk_w, mir_blk + (size_t)r * mir_stride, (size_t)blk_w * sizeof(uint16_t));
        memcpy(mir_blk + (size_t)r * mir_stride, pred + (size_t)r * pred_stride, (size_t)blk_w * sizeof(uint16_t));
    }
    // 2) Write the committed top/left recon neighbours into the mirror border (save the originals).
    uint16_t* saved_top  = NULL;
    uint16_t* saved_left = NULL;
    if (has_top) {
        SVT_MALLOC_NO_CHECK(saved_top, (size_t)valid_w * sizeof(uint16_t));
        uint16_t*      top_row   = mir_blk - mir_stride;
        const uint8_t* top_neigh = svt_aom_na_top_ptr(recon_neigh, blk_x);
        for (int i = 0; i < valid_w; ++i) {
            saved_top[i] = top_row[i];
            top_row[i]   = (uint16_t)top_neigh[i];
        }
    }
    if (has_left) {
        SVT_MALLOC_NO_CHECK(saved_left, (size_t)valid_h * sizeof(uint16_t));
        const uint8_t* left_neigh = svt_aom_na_left_ptr(recon_neigh, blk_y);
        for (int j = 0; j < valid_h; ++j) {
            uint16_t* left_px = mir_blk + (size_t)j * mir_stride - 1;
            saved_left[j]     = *left_px;
            *left_px          = (uint16_t)left_neigh[j];
        }
    }
    // 3) Redirect the luma plane dst to the mirror and run av2_build_morph_pred.
    struct macroblockd_plane* luma_pd  = &xd->plane[0];
    struct buf_2d             orig_dst = luma_pd->dst;
    luma_pd->dst.buf                   = mir_blk;
    luma_pd->dst.buf0                  = ibc_mirror_y;
    luma_pd->dst.stride                = mir_stride;
    luma_pd->dst.width                 = ibc_mirror_w;
    luma_pd->dst.height                = ibc_mirror_h;
    luma_pd->dst.crop_width            = ibc_mirror_w;
    luma_pd->dst.crop_height           = ibc_mirror_h;
    const int orig_up = xd->up_available, orig_left = xd->left_available;
    xd->up_available   = has_top;
    xd->left_available = has_left;
    av2_build_morph_pred(pcs->ppcs->av2_cm, xd, bsize, xd->mi_row, xd->mi_col);
    xd->up_available   = orig_up;
    xd->left_available = orig_left;
    // 4) Copy the morphed block to pred_buf16 and restore the mirror region.
    for (int r = 0; r < blk_h; ++r) {
        memcpy(pred + (size_t)r * pred_stride, mir_blk + (size_t)r * mir_stride, (size_t)blk_w * sizeof(uint16_t));
        memcpy(mir_blk + (size_t)r * mir_stride, saved_blk + (size_t)r * blk_w, (size_t)blk_w * sizeof(uint16_t));
    }
    // 5) Restore the mirror border and the luma plane dst.
    if (saved_top) {
        uint16_t* top_row = mir_blk - mir_stride;
        for (int i = 0; i < valid_w; ++i) {
            top_row[i] = saved_top[i];
        }
        SVT_FREE(saved_top);
    }
    if (saved_left) {
        for (int j = 0; j < valid_h; ++j) {
            *(mir_blk + (size_t)j * mir_stride - 1) = saved_left[j];
        }
        SVT_FREE(saved_left);
    }
    SVT_FREE(saved_blk);
    luma_pd->dst = orig_dst;
}

SvtErrorType svt_aom_inter_pu_prediction_av1(uint8_t hbd_md, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                             ModeDecisionCandidateBuffer* cand_bf) {
    ModeDecisionCandidate* const cand = cand_bf->cand;
    MACROBLOCKD*                 xd   = &ctx->av2x->e_mbd;
    copy_cand_to_xd(cand_bf, xd);

    BLOCK_SIZE       bsize = xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART];
    const BUFFER_SET dst   = {
        {cand_bf->pred_buf16[0], cand_bf->pred_buf16[1], cand_bf->pred_buf16[2]},
        {cand_bf->pred_stride16, cand_bf->pred_stride16, cand_bf->pred_stride16},
    };

    int                plane_from = 0;
    int                plane_to   = ctx->mds_do_chroma && xd->is_chroma_ref ? 2 : 0;
    const int          is_tip_pred = is_tip_ref_frame(cand->mbmi.ref_frame[0]);

    PictureBufferDesc* ref_pic0 = is_tip_pred ? NULL : svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[0]);
    PictureBufferDesc* ref_pic1 = is_tip_pred ? NULL : svt_aom_get_ref_pic16b_buffer(pcs, cand->block_mi.ref_frame[1]);

    const int ibc_pred      = cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART];
    uint16_t* ibc_mirror_y  = NULL;
    uint16_t* ibc_mirror_u  = NULL;
    uint16_t* ibc_mirror_v  = NULL;
    int       ibc_mirror_ys = 0, ibc_mirror_us = 0, ibc_mirror_vs = 0, ibc_mirror_w = 0, ibc_mirror_h = 0;
    uint16_t ibc_save[MAX_MB_PLANE][64 * 64];
    if (ibc_pred) {
        svt_aom_ibc_get_recon_ref16(pcs,
                                    ctx,
                                    &ibc_mirror_y,
                                    &ibc_mirror_u,
                                    &ibc_mirror_v,
                                    &ibc_mirror_ys,
                                    &ibc_mirror_us,
                                    &ibc_mirror_vs,
                                    &ibc_mirror_w,
                                    &ibc_mirror_h);
    }

    if (!ibc_pred && is_tip_pred) {
        setup_pred_planes_for_tip(&pcs->ppcs->av2_cm->tip_ref, xd, plane_from, plane_to + 1, xd->mi_col, xd->mi_row);
    }

    for (int plane = plane_from; plane <= plane_to; ++plane) {
        struct macroblockd_plane* pd = &xd->plane[plane];

        if (ibc_pred) {
            uint16_t* plane_buf;
            int       plane_stride, plane_w, plane_h;
            if (plane == 0) {
                plane_buf    = ibc_mirror_y;
                plane_stride = ibc_mirror_ys;
                plane_w      = ibc_mirror_w;
                plane_h      = ibc_mirror_h;
            } else if (plane == 1) {
                plane_buf    = ibc_mirror_u;
                plane_stride = ibc_mirror_us;
                plane_w      = ibc_mirror_w >> 1;
                plane_h      = ibc_mirror_h >> 1;
            } else {
                plane_buf    = ibc_mirror_v;
                plane_stride = ibc_mirror_vs;
                plane_w      = ibc_mirror_w >> 1;
                plane_h      = ibc_mirror_h >> 1;
            }
            const int pos_x = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
            const int pos_y = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
            const int bw    = pd->width;
            const int bh    = pd->height;
            uint16_t* blk   = plane_buf + (size_t)pos_y * plane_stride + pos_x;
            for (int r = 0; r < bh; ++r)
                svt_memcpy(ibc_save[plane] + (size_t)r * bw, blk + (size_t)r * plane_stride, bw * sizeof(uint16_t));
            pd->dst.buf0           = plane_buf;
            pd->dst.buf            = blk;
            pd->dst.stride         = plane_stride;
            pd->dst.width          = plane_w;
            pd->dst.height         = plane_h;
            pd->dst.crop_width     = plane_w;
            pd->dst.crop_height    = plane_h;
            pd->pre[0].buf0        = plane_buf;
            pd->pre[0].buf         = plane_buf;
            pd->pre[0].stride      = plane_stride;
            pd->pre[0].width       = plane_w;
            pd->pre[0].height      = plane_h;
            pd->pre[0].crop_width  = plane_w;
            pd->pre[0].crop_height = plane_h;
            continue;
        }

        if (is_tip_pred) {
            pd->dst.buf    = cand_bf->pred_buf16[plane];
            pd->dst.stride = (int)cand_bf->pred_stride16;
            continue;
        }

        // Wire the 16-bit reference buffer for this plane
        pd->pre[0].buf0   = (uint16_t*)(ref_pic0->buffer[plane]);
        pd->pre[0].buf    = (uint16_t*)(ref_pic0->buffer[plane]);
        pd->pre[0].stride = (int)ref_pic0->stride[plane];
        pd->pre[0].width  = (int)ref_pic0->width >> pd->subsampling_x;
        pd->pre[0].height = (int)ref_pic0->height >> pd->subsampling_y;

        if (ref_pic1) {
            pd->pre[1].buf0   = (uint16_t*)(ref_pic1->buffer[plane]);
            pd->pre[1].buf    = (uint16_t*)(ref_pic1->buffer[plane]);
            pd->pre[1].stride = (int)ref_pic1->stride[plane];
            pd->pre[1].width  = (int)ref_pic1->width >> pd->subsampling_x;
            pd->pre[1].height = (int)ref_pic1->height >> pd->subsampling_y;
        }

        // Destination buffer (16-bit pred_buf16)
        pd->dst.buf    = cand_bf->pred_buf16[plane];
        pd->dst.stride = (int)cand_bf->pred_stride16;
    }

    // Interpolation filter search (AVM). Runs at the IFS MD stage on switchable frames.
    if (ctx->mds_do_ifs && pcs->ppcs->av2_cm->features.interp_filter == SWITCHABLE &&
        av2_is_interp_needed(pcs->ppcs->av2_cm, xd) && !cand->mbmi.use_intrabc[xd->tree_type == CHROMA_PART]) {
        MACROBLOCK*         x = ctx->av2x;
        HandleInterModeArgs ifs_args;
        ifs_args.interp_filter_stats_idx = 0;
        int64_t ifs_rd                   = INT64_MAX;
        int     ifs_switchable_rate      = 0;
        int     ifs_skip_build_pred      = 0;
        // tmp_dst == orig_dst == the 16-bit pred buffer: the search's ping-pong
        // scratch is throwaway because the final prediction is rebuilt below.
        av2_interpolation_filter_search(x,
                                        pcs->ppcs->av2_cm,
                                        bsize,
                                        &dst,
                                        &dst,
                                        &ifs_rd,
                                        &ifs_switchable_rate,
                                        &ifs_skip_build_pred,
                                        &ifs_args,
                                        INT64_MAX);
        const InterpFilter ifs_best   = xd->mi[0]->interp_fltr;
        cand->block_mi.interp_filters = av1_broadcast_interp_filter(ifs_best);
        cand->mbmi.interp_fltr        = ifs_best;
        cand_bf->fast_luma_rate += ifs_switchable_rate;
    }

    av2_enc_build_inter_predictor(pcs->ppcs->av2_cm, xd, xd->mi_row, xd->mi_col, &dst, bsize, plane_from, plane_to);

    if (ibc_pred) {
        for (int plane = plane_from; plane <= plane_to; ++plane) {
            struct macroblockd_plane* pd = &xd->plane[plane];
            const int pos_x  = plane ? (ctx->round_origin_x >> 1) : (int)ctx->blk_org_x;
            const int pos_y  = plane ? (ctx->round_origin_y >> 1) : (int)ctx->blk_org_y;
            const int bw     = pd->width;
            const int bh     = pd->height;
            const int mstride = pd->dst.stride;
            uint16_t* blk    = pd->dst.buf;
            uint16_t* out    = cand_bf->pred_buf16[plane];
            for (int r = 0; r < bh; ++r)
                svt_memcpy(out + (size_t)r * cand_bf->pred_stride16, blk + (size_t)r * mstride, bw * sizeof(uint16_t));
            for (int r = 0; r < bh; ++r)
                svt_memcpy(blk + (size_t)r * mstride, ibc_save[plane] + (size_t)r * bw, bw * sizeof(uint16_t));
            pd->dst.buf    = cand_bf->pred_buf16[plane];
            pd->dst.stride = (int)cand_bf->pred_stride16;
        }
    }

    // Morph pred done outside av2_enc_build_inter_predictor because we need to use temporary buffers for the neighbour
    // recon (similar to CFL) as the prediction path is 16bit only and our recon is stored in 8bit.
    if (ibc_pred && xd->mi[0]->morph_pred && ibc_mirror_y && !ctx->hbd_md && ctx->recon_neigh_y) {
        apply_ibc_morph_pred(pcs, ctx, cand_bf, xd, bsize, ibc_mirror_y, ibc_mirror_ys, ibc_mirror_w, ibc_mirror_h);
    }

    //for 8b: Convert the 16-bit AVM prediction output  to the 8-bit  cand pred buffer
    //for 10b:Copy    the 16-bit AVM prediction output  to the 16-bit cand pred buffer
    //so that downstream rate/distortion logic can consume it normally.
    {
        const int is_16bit = !!hbd_md;
        for (int plane = plane_from; plane <= plane_to; ++plane) {
            // Use the same per-plane footprint the prediction was built with
            // (av2_enc_build_inter_predictor() passes xd->plane[plane].width/height). For a chroma
            // reference block whose chroma is merged with earlier sub-8x8 siblings, this is derived
            // from chroma_ref_info.bsize_base and is LARGER than the block's own bsize >> ss.
            const int pw = xd->plane[plane].width;
            const int ph = xd->plane[plane].height;
            if (is_16bit) {
                uint16_t*     dst16      = (uint16_t*)cand_bf->pred->buffer[plane];
                const int32_t dst_stride = cand_bf->pred->stride[plane];
                for (int r = 0; r < ph; ++r) {
                    svt_memcpy(&dst16[r * dst_stride],
                               &cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                               (size_t)pw * sizeof(uint16_t));
                }
            } else {
                svt_convert_16bit_to_8bit(cand_bf->pred_buf16[plane],
                                          (uint32_t)cand_bf->pred_stride16,
                                          cand_bf->pred->buffer[plane],
                                          (uint32_t)cand_bf->pred->stride[plane],
                                          (uint32_t)pw,
                                          (uint32_t)ph);
            }
        }
    }
    return SVT_ErrorNone;
}
