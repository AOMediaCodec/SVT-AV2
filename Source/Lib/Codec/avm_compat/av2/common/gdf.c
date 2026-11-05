/*
 * Copyright (c) 2025, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */
#include <assert.h>
#include <float.h>

#include "av2/common/gdf.h"
#include "av2/common/gdf_block.h"
#include "svt_malloc.h"
#include "avm_compat/av2/encoder/rd.h"
#include "common_dsp_rtcd.h"

static int gdf_num_stripes_in_tile(int stripe_size, int tile_size) {
    const int first_stripe_offset = GDF_TEST_STRIPE_OFF;
    return (tile_size + first_stripe_offset + stripe_size - 1) / stripe_size;
}

// void init_gdf_test(GdfInfo *gi, int mib_size, int rec_height, int rec_width) {
//   gi->gdf_mode = 0;
//   gi->gdf_pic_qp_idx = 0;
//   gi->gdf_pic_scale_idx = 0;
//   gi->gdf_block_size = AVMMAX(mib_size << MI_SIZE_LOG2, GDF_TEST_BLK_SIZE);
//   gi->gdf_stripe_size = GDF_TEST_STRIPE_SIZE;
//   gi->gdf_unit_size = GDF_TEST_STRIPE_SIZE;
//   gi->gdf_vert_blks_per_tile[0] = 1 + ((rec_height - 1) / gi->gdf_block_size);
//   gi->gdf_block_num_h = 1 + ((rec_height - 1) / gi->gdf_block_size);
//   gi->gdf_horz_blks_per_tile[0] = 1 + ((rec_width - 1) / gi->gdf_block_size);
//   gi->gdf_block_num_w = 1 + ((rec_width - 1) / gi->gdf_block_size);
//   gi->gdf_block_num = gi->gdf_block_num_h * gi->gdf_block_num_w;
//   gi->gdf_vert_stripes_per_tile[0] =
//       gdf_num_stripes_in_tile(gi->gdf_stripe_size, rec_height);
//   gi->err_height = gi->gdf_unit_size;
//   gi->lap_stride = gi->gdf_unit_size + GDF_ERR_STRIDE_MARGIN;
//   gi->cls_stride = (gi->gdf_unit_size >> 1) + GDF_ERR_STRIDE_MARGIN;
//   gi->err_stride = gi->gdf_unit_size + GDF_ERR_STRIDE_MARGIN;
// }

void init_gdf(AV2_COMMON* cm) {
    GdfInfo* gi             = &cm->gdf_info;
    gi->gdf_mode            = 0;
    gi->gdf_pic_qp_idx      = 0;
    gi->gdf_pic_scale_idx   = 0;
    gi->gdf_block_size      = cm->seq_params.gdf_unit_matches_sb_size
        ? cm->mib_size << MI_SIZE_LOG2
        : AVMMAX(cm->mib_size << MI_SIZE_LOG2, GDF_TEST_BLK_SIZE);
    const int num_tile_rows = cm->tiles.rows;
    const int num_tile_cols = cm->tiles.cols;

    // if super_block size is 64x64
    if (cm->mib_size == 16 && !cm->seq_params.gdf_unit_matches_sb_size) {
        int e2 = 0;
        for (int i = 0; i < cm->tiles.cols - 1; ++i) {
            const int size = cm->tiles.col_start_sb[i + 1] - cm->tiles.col_start_sb[i];
            e2 += size & 1;
        }
        for (int i = 0; i < cm->tiles.rows - 1; ++i) {
            const int size = cm->tiles.row_start_sb[i + 1] - cm->tiles.row_start_sb[i];
            e2 += size & 1;
        }
        if (e2) {
            gi->gdf_block_size = 64;
        }
    }

    gi->gdf_stripe_size = GDF_TEST_STRIPE_SIZE;
    gi->gdf_unit_size   = GDF_TEST_STRIPE_SIZE;
    // Calculate number of blocks
    gi->gdf_block_num_h = 0;
    gi->gdf_block_num_w = 0;
    if (num_tile_rows == 1 && num_tile_cols == 1) {
        AV2PixelRect tile_rect        = av2_whole_frame_rect(cm, 0);
        const int    tile_height      = tile_rect.bottom - tile_rect.top;
        const int    tile_width       = tile_rect.right - tile_rect.left;
        gi->gdf_vert_blks_per_tile[0] = 1 + ((tile_height - 1) / gi->gdf_block_size);
        gi->gdf_block_num_h += gi->gdf_vert_blks_per_tile[0];
        gi->gdf_horz_blks_per_tile[0] = 1 + ((tile_width - 1) / gi->gdf_block_size);
        gi->gdf_block_num_w += gi->gdf_horz_blks_per_tile[0];
        gi->gdf_vert_stripes_per_tile[0] = gdf_num_stripes_in_tile(gi->gdf_stripe_size, tile_height);
    } else {
        for (int tile_row = 0; tile_row < num_tile_rows; ++tile_row) {
            TileInfo tile_info;
            av2_tile_init(&tile_info, cm, tile_row, 0);
            AV2PixelRect tile_rect               = av2_get_tile_rect(&tile_info, cm, 0);
            const int    tile_height             = tile_rect.bottom - tile_rect.top;
            gi->gdf_vert_blks_per_tile[tile_row] = 1 + ((tile_height - 1) / gi->gdf_block_size);
            gi->gdf_block_num_h += gi->gdf_vert_blks_per_tile[tile_row];
            gi->gdf_vert_stripes_per_tile[tile_row] = gdf_num_stripes_in_tile(gi->gdf_stripe_size, tile_height);
        }
        for (int tile_col = 0; tile_col < num_tile_cols; ++tile_col) {
            TileInfo tile_info;
            av2_tile_init(&tile_info, cm, 0, tile_col);
            AV2PixelRect tile_rect               = av2_get_tile_rect(&tile_info, cm, 0);
            const int    tile_width              = tile_rect.right - tile_rect.left;
            gi->gdf_horz_blks_per_tile[tile_col] = 1 + ((tile_width - 1) / gi->gdf_block_size);
            gi->gdf_block_num_w += gi->gdf_horz_blks_per_tile[tile_col];
        }
    }
    gi->gdf_block_num = gi->gdf_block_num_h * gi->gdf_block_num_w;
    gi->err_height    = gi->gdf_unit_size;
    gi->lap_stride    = gi->gdf_unit_size + GDF_ERR_STRIDE_MARGIN;
    gi->cls_stride    = (gi->gdf_unit_size >> 1) + GDF_ERR_STRIDE_MARGIN;
    gi->err_stride    = gi->gdf_unit_size + GDF_ERR_STRIDE_MARGIN;
}

static SvtErrorType alloc_gdf_line_buffers(GDFLineBuffers* glbs, int frame_width) {
    const int row_len = frame_width + 2 * GDF_TEST_EXTRA_HOR_BORDER;
    for (int i = 0; i < GDF_TEST_EXTRA_VER_BORDER; ++i) {
        SVT_MALLOC(glbs->gdf_save_above[i], row_len * sizeof(*glbs->gdf_save_above[i]));
        SVT_MALLOC(glbs->gdf_save_below[i], row_len * sizeof(*glbs->gdf_save_below[i]));
    }
    return SVT_ErrorNone;
}

static void free_gdf_line_buffers(GDFLineBuffers* glbs) {
    for (int i = 0; i < GDF_TEST_EXTRA_VER_BORDER; ++i) {
        SVT_FREE(glbs->gdf_save_above[i]);
        SVT_FREE(glbs->gdf_save_below[i]);
    }
}

SvtErrorType alloc_gdf_buffers(GdfInfo* gi, int frame_width) {
    free_gdf_buffers(gi);
    SVT_MALLOC_ARRAY(gi->lap_ptr, GDF_NET_INP_GRD_NUM);
    const int lap_buf_height = (gi->err_height >> 1) + 2;
    const int cls_buf_height = (gi->err_height >> 1) + 2;
    for (int i = 0; i < GDF_NET_INP_GRD_NUM; i++) {
        SVT_CALLOC_ALIGNED_ARRAY(gi->lap_ptr[i], (size_t)lap_buf_height * gi->lap_stride);
    }
    SVT_CALLOC_ALIGNED_ARRAY(gi->cls_ptr, (size_t)cls_buf_height * gi->cls_stride);
    SVT_CALLOC_ALIGNED_ARRAY(gi->err_ptr, (size_t)gi->err_height * gi->err_stride);
    SVT_CALLOC_ARRAY(gi->gdf_block_flags, gi->gdf_block_num);
    SVT_CALLOC(gi->glbs, 1, sizeof(GDFLineBuffers));
    if (alloc_gdf_line_buffers(gi->glbs, frame_width) != SVT_ErrorNone) {
        return SVT_ErrorInsufficientResources;
    }
    SVT_MALLOC(
        gi->tmp_save_left,
        (gi->gdf_unit_size + 2 * GDF_TEST_EXTRA_VER_BORDER) * GDF_TEST_EXTRA_HOR_BORDER * sizeof(*gi->tmp_save_left));
    SVT_MALLOC(
        gi->tmp_save_right,
        (gi->gdf_unit_size + 2 * GDF_TEST_EXTRA_VER_BORDER) * GDF_TEST_EXTRA_HOR_BORDER * sizeof(*gi->tmp_save_right));
    return SVT_ErrorNone;
}

void free_gdf_buffers(GdfInfo* gi) {
    if (gi->lap_ptr != NULL) {
        for (int i = 0; i < GDF_NET_INP_GRD_NUM; i++) {
            SVT_FREE_ALIGNED(gi->lap_ptr[i]);
        }
        SVT_FREE(gi->lap_ptr);
    }
    SVT_FREE_ALIGNED(gi->cls_ptr);
    SVT_FREE_ALIGNED(gi->err_ptr);
    SVT_FREE(gi->gdf_block_flags);
    if (gi->glbs != NULL) {
        free_gdf_line_buffers(gi->glbs);
        SVT_FREE(gi->glbs);
    }
    SVT_FREE(gi->tmp_save_left);
    SVT_FREE(gi->tmp_save_right);
}

#define GDF_PRINT_INT(x) printf(#x " : %d\n", x)

void gdf_print_info(AV2_COMMON* cm, char* info, int poc) {
    printf("=================GDF %s info=================\n", info);

    GDF_PRINT_INT(cm->cur_frame->buf.y_width);
    GDF_PRINT_INT(cm->cur_frame->buf.y_height);
    GDF_PRINT_INT(cm->cur_frame->buf.y_stride);
    GDF_PRINT_INT(cm->cur_frame->buf.bit_depth);
    GDF_PRINT_INT(cm->quant_params.base_qindex);
    GDF_PRINT_INT(cm->ref_frames_info.ref_frame_distance[0]);
    GDF_PRINT_INT(cm->ref_frames_info.ref_frame_distance[1]);
    GDF_PRINT_INT(cm->current_frame.frame_type);
    GDF_PRINT_INT(cm->tiles.height);
    GDF_PRINT_INT(cm->tiles.width);
    GDF_PRINT_INT(cm->mib_size);

    printf("%s[%3d]: gdf_info = [ flag = %d ", info, poc, cm->gdf_info.gdf_mode);
    if (cm->gdf_info.gdf_mode > 0) {
        printf("=> (qp_idx, scale_idx) = (%3d %3d) ", cm->gdf_info.gdf_pic_qp_idx, cm->gdf_info.gdf_pic_scale_idx);
    }
    if (cm->gdf_info.gdf_mode > 1) {
        printf("(");
        for (int blk_idx = 0; blk_idx < cm->gdf_info.gdf_block_num; blk_idx++) {
            printf(" %d", cm->gdf_info.gdf_block_flags[blk_idx]);
        }
        printf(")");
    }
    printf(" ]\n");
}

#undef GDF_PRINT_INT

void gdf_extend_frame_highbd(uint16_t* data, int width, int height, int stride, int border_horz, int border_vert) {
    uint16_t* data_p;
    int       i, j;
    for (i = 0; i < height; ++i) {
        data_p = data + i * stride;
        for (j = -border_horz; j < 0; ++j) {
            data_p[j] = data_p[0];
        }
        for (j = width; j < width + border_horz; ++j) {
            data_p[j] = data_p[width - 1];
        }
    }
    data_p = data - border_horz;
    for (i = -border_vert; i < 0; ++i) {
        memcpy(data_p + i * stride, data_p, (width + 2 * border_horz) * sizeof(uint16_t));
    }
    for (i = height; i < height + border_vert; ++i) {
        memcpy(data_p + i * stride, data_p + (height - 1) * stride, (width + 2 * border_horz) * sizeof(uint16_t));
    }
}

SvtErrorType gdf_copy_guided_frame(AV2_COMMON* cm) {
    int       top_buf    = GDF_TEST_EXTRA_VER_BORDER;
    int       bot_buf    = GDF_TEST_EXTRA_VER_BORDER;
    const int rec_height = cm->cur_frame->buf.y_height;
    const int rec_width  = cm->cur_frame->buf.y_width;
    const int rec_stride = cm->cur_frame->buf.y_stride;

    const int input_stride = (((rec_width + GDF_TEST_STRIPE_SIZE) >> 4) << 4) +
        16; // GDF_TEST_STRIPE_SIZE: max unit size
    // 16: AVX2 vector length
    cm->gdf_info.inp_stride = input_stride;

    SVT_MALLOC_ALIGNED(cm->gdf_info.inp_pad_ptr,
                       (size_t)(top_buf + rec_height + bot_buf + 4) * input_stride * sizeof(uint16_t));
    for (int i = top_buf; i < top_buf + rec_height; i++) {
        memcpy(cm->gdf_info.inp_pad_ptr + i * input_stride + GDF_TEST_EXTRA_HOR_BORDER,
               cm->cur_frame->buf.buffers[AVM_PLANE_Y] + (i - top_buf) * rec_stride,
               sizeof(uint16_t) * rec_width);
        if (cm->cur_frame->buf.bit_depth > GDF_TEST_INP_PREC) {
            const unsigned int diff_bit_depth = cm->cur_frame->buf.bit_depth - GDF_TEST_INP_PREC;
            uint16_t*          cur_line       = cm->gdf_info.inp_pad_ptr + i * input_stride + GDF_TEST_EXTRA_HOR_BORDER;
            for (int j = 0; j < rec_width; j++) {
                cur_line[j] >>= diff_bit_depth;
            }
        }
    }
    cm->gdf_info.inp_ptr = cm->gdf_info.inp_pad_ptr + top_buf * input_stride + GDF_TEST_EXTRA_HOR_BORDER;
    gdf_extend_frame_highbd(cm->gdf_info.inp_ptr,
                            rec_width,
                            rec_height,
                            input_stride,
                            GDF_TEST_EXTRA_HOR_BORDER,
                            GDF_TEST_EXTRA_VER_BORDER);
    return SVT_ErrorNone;
}

void gdf_setup_processing_stripe_leftright_boundary(GdfInfo* gdf, int i_min, int i_max, int j_min, int j_max,
                                                    int tile_boundary_left, int tile_boundary_right) {
    const int data_stride = gdf->inp_stride;
    const int h           = i_max - i_min;
    const int w           = j_max - j_min;
    const int h_border    = GDF_TEST_EXTRA_HOR_BORDER;
    const int v_border    = GDF_TEST_EXTRA_VER_BORDER;
    const int stride      = GDF_TEST_EXTRA_HOR_BORDER;
    assert(h <= RESTORATION_PROC_UNIT_SIZE);
    uint16_t* data_tl = gdf->inp_ptr + i_min * data_stride + j_min;
    if (tile_boundary_left) {
        uint16_t* d = data_tl - v_border * data_stride - h_border;
        for (int i = 0; i < v_border; ++i) {
            memcpy(gdf->tmp_save_left + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride + h_border), h_border);
        }
        for (int i = v_border; i < h + v_border; ++i) {
            memcpy(gdf->tmp_save_left + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride + h_border), h_border);
        }
        for (int i = h + v_border; i < h + 2 * v_border; ++i) {
            memcpy(gdf->tmp_save_left + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride + h_border), h_border);
        }
    }
    if (tile_boundary_right) {
        uint16_t* d = data_tl + w - v_border * data_stride;
        for (int i = 0; i < v_border; ++i) {
            memcpy(gdf->tmp_save_right + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride - 1), h_border);
        }
        for (int i = v_border; i < h + v_border; ++i) {
            memcpy(gdf->tmp_save_right + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride - 1), h_border);
        }
        for (int i = h + v_border; i < h + 2 * v_border; ++i) {
            memcpy(gdf->tmp_save_right + i * stride, d + i * data_stride, h_border * sizeof(*d));
            // Replicate
            avm_memset16(d + i * data_stride, *(d + i * data_stride - 1), h_border);
        }
    }
}

void gdf_restore_processing_stripe_leftright_boundary(GdfInfo* gdf, int i_min, int i_max, int j_min, int j_max,
                                                      int tile_boundary_left, int tile_boundary_right) {
    const int data_stride = gdf->inp_stride;
    const int h           = i_max - i_min;
    const int w           = j_max - j_min;
    const int h_border    = GDF_TEST_EXTRA_HOR_BORDER;
    const int v_border    = GDF_TEST_EXTRA_VER_BORDER;
    const int stride      = GDF_TEST_EXTRA_HOR_BORDER;
    assert(h <= RESTORATION_PROC_UNIT_SIZE);
    uint16_t* data_tl = gdf->inp_ptr + i_min * data_stride + j_min;
    if (tile_boundary_left) {
        uint16_t* d = data_tl - v_border * data_stride - h_border;
        for (int i = 0; i < h + 2 * v_border; ++i) {
            memcpy(d + i * data_stride, gdf->tmp_save_left + i * stride, h_border * sizeof(*d));
        }
    }
    if (tile_boundary_right) {
        uint16_t* d = data_tl + w - v_border * data_stride;
        for (int i = 0; i < h + 2 * v_border; ++i) {
            memcpy(d + i * data_stride, gdf->tmp_save_right + i * stride, h_border * sizeof(*d));
        }
    }
}

void gdf_setup_reference_lines(AV2_COMMON* cm, int i_min, int i_max, int frame_stripe, int copy_above, int copy_below) {
    const RestorationStripeBoundaries* rsb     = &cm->rst_info[0].boundaries;
    const int                          rsb_row = frame_stripe * RESTORATION_CTX_VERT;

    const int rec_width   = cm->cur_frame->buf.y_width;
    const int buf_x0_off  = RESTORATION_BORDER_HORZ;
    const int buf_stride  = rsb->stripe_boundary_stride;
    const int data_stride = cm->gdf_info.inp_stride;
    const int line_size   = rec_width << 1;

    if (copy_above) {
        uint16_t* data_tl = cm->gdf_info.inp_ptr + i_min * data_stride;
        for (int i = -GDF_TEST_EXTRA_VER_BORDER; i < 0; ++i) {
            const int       buf_row = rsb_row + AVMMAX(i + RESTORATION_CTX_VERT, 0);
            const int       buf_off = buf_x0_off + buf_row * buf_stride;
            const uint16_t* buf     = rsb->stripe_boundary_above + buf_off;
            uint16_t*       dst     = data_tl + i * data_stride;
            // Save old pixels, then replace with data from stripe_boundary_above
            memcpy(cm->gdf_info.glbs->gdf_save_above[i + GDF_TEST_EXTRA_VER_BORDER],
                   dst - GDF_TEST_EXTRA_HOR_BORDER,
                   line_size + 4 * GDF_TEST_EXTRA_HOR_BORDER);
            memcpy(dst, buf, line_size);
            if (cm->cur_frame->buf.bit_depth > GDF_TEST_INP_PREC) {
                const unsigned int diff_bit_depth = cm->cur_frame->buf.bit_depth - GDF_TEST_INP_PREC;
                uint16_t*          cur_line       = dst;
                for (int j = 0; j < rec_width; j++) {
                    cur_line[j] >>= diff_bit_depth;
                }
            }
            gdf_extend_frame_highbd(dst, rec_width, 1, data_stride, GDF_TEST_EXTRA_HOR_BORDER, 0);
        }
    }
    if (copy_below) {
        uint16_t* data_bl = cm->gdf_info.inp_ptr + i_max * data_stride;
        for (int i = 0; i < GDF_TEST_EXTRA_VER_BORDER; ++i) {
            const int       buf_row = rsb_row + AVMMIN(i, RESTORATION_CTX_VERT - 1);
            const int       buf_off = buf_x0_off + buf_row * buf_stride;
            const uint16_t* src     = rsb->stripe_boundary_below + buf_off;
            uint16_t*       dst     = data_bl + i * data_stride;
            // Save old pixels, then replace with data from stripe_boundary_below
            memcpy(cm->gdf_info.glbs->gdf_save_below[i],
                   dst - GDF_TEST_EXTRA_HOR_BORDER,
                   line_size + 4 * GDF_TEST_EXTRA_HOR_BORDER);
            memcpy(dst, src, line_size);
            if (cm->cur_frame->buf.bit_depth > GDF_TEST_INP_PREC) {
                const unsigned int diff_bit_depth = cm->cur_frame->buf.bit_depth - GDF_TEST_INP_PREC;
                uint16_t*          cur_line       = dst;
                for (int j = 0; j < rec_width; j++) {
                    cur_line[j] >>= diff_bit_depth;
                }
            }
            gdf_extend_frame_highbd(dst, rec_width, 1, data_stride, GDF_TEST_EXTRA_HOR_BORDER, 0);
        }
    }
}

void gdf_unset_reference_lines(AV2_COMMON* cm, int i_min, int i_max, int copy_above, int copy_below) {
    const int rec_width   = cm->cur_frame->buf.y_width;
    const int data_stride = cm->gdf_info.inp_stride;
    const int line_size   = rec_width << 1;

    if (copy_above) {
        uint16_t* data_tl = cm->gdf_info.inp_ptr + i_min * data_stride;
        for (int i = -GDF_TEST_EXTRA_VER_BORDER; i < 0; ++i) {
            uint16_t* dst = data_tl + i * data_stride;
            memcpy(dst - GDF_TEST_EXTRA_HOR_BORDER,
                   cm->gdf_info.glbs->gdf_save_above[i + GDF_TEST_EXTRA_VER_BORDER],
                   line_size + 4 * GDF_TEST_EXTRA_HOR_BORDER);
        }
    }

    if (copy_below) {
        uint16_t* data_bl = cm->gdf_info.inp_ptr + i_max * data_stride;
        for (int i = 0; i < GDF_TEST_EXTRA_VER_BORDER; ++i) {
            uint16_t* dst = data_bl + i * data_stride;
            memcpy(dst - GDF_TEST_EXTRA_HOR_BORDER,
                   cm->gdf_info.glbs->gdf_save_below[i],
                   line_size + 4 * GDF_TEST_EXTRA_HOR_BORDER);
        }
    }
}

void gdf_free_guided_frame(AV2_COMMON* cm) {
    SVT_FREE_ALIGNED(cm->gdf_info.inp_pad_ptr);
}

int gdf_get_block_idx(const AV2_COMMON* cm, int y_h, int y_w) {
    int blk_idx = -1;
    if ((y_h % cm->gdf_info.gdf_block_size == 0) && (y_w % cm->gdf_info.gdf_block_size == 0)) {
        int blk_idx_h = y_h / cm->gdf_info.gdf_block_size;
        int blk_idx_w = y_w / cm->gdf_info.gdf_block_size;
        blk_idx       = blk_idx_h * cm->gdf_info.gdf_block_num_w + blk_idx_w;
    }
    blk_idx = blk_idx < cm->gdf_info.gdf_block_num ? blk_idx : -1;
    return blk_idx;
}

static INLINE int get_ref_dst_max(const AV2_COMMON* const cm) {
    int ref_dst_max = 0;
    for (int i = 0; i < cm->ref_frames_info.num_future_refs; i++) {
        const int ref = cm->ref_frames_info.future_refs[i];
        if ((ref == 0 || ref == 1) && get_ref_frame_buf(cm, ref) != NULL) {
            ref_dst_max = AVMMAX(ref_dst_max, abs(cm->ref_frames_info.ref_frame_distance[ref]));
        }
    }
    for (int i = 0; i < cm->ref_frames_info.num_past_refs; i++) {
        const int ref = cm->ref_frames_info.past_refs[i];
        if ((ref == 0 || ref == 1) && get_ref_frame_buf(cm, ref) != NULL) {
            ref_dst_max = AVMMAX(ref_dst_max, abs(cm->ref_frames_info.ref_frame_distance[ref]));
        }
    }

    return ref_dst_max > 0 ? ref_dst_max : INT_MAX;
}

int gdf_get_ref_dst_idx(const AV2_COMMON* cm) {
    int ref_dst_idx = 0;
    if (frame_is_intra_only(cm)) {
        return ref_dst_idx;
    }

    int ref_dst_max = get_ref_dst_max(cm);
    if (ref_dst_max < 2) {
        ref_dst_idx = 1;
    } else if (ref_dst_max < 3) {
        ref_dst_idx = 2;
    } else if (ref_dst_max < 6) {
        ref_dst_idx = 3;
    } else if (ref_dst_max < 11) {
        ref_dst_idx = 4;
    } else {
        ref_dst_idx = 5;
    }
    return ref_dst_idx;
}

int gdf_get_qp_idx_base(const AV2_COMMON* cm) {
    const int is_intra  = frame_is_intra_only(cm);
    const int bit_depth = cm->cur_frame->buf.bit_depth;
    int       qp_base   = is_intra ? 85 : 110;
    int       qp_offset = 24 * (bit_depth - 8);
    int       qp        = cm->quant_params.base_qindex;
    int       qp_idx_avg, qp_idx_base;
    if (qp < (qp_base + 12 + qp_offset)) {
        qp_idx_avg = 0;
    } else if (qp < (qp_base + 37 + qp_offset)) {
        qp_idx_avg = 1;
    } else if (qp < (qp_base + 62 + qp_offset)) {
        qp_idx_avg = 2;
    } else if (qp < (qp_base + 87 + qp_offset)) {
        qp_idx_avg = 3;
    } else if (qp < (qp_base + 112 + qp_offset)) {
        qp_idx_avg = 4;
    } else {
        qp_idx_avg = 5;
    }
    qp_idx_base = CLIP(qp_idx_avg - (GDF_RDO_QP_NUM >> 1), 0, GDF_TRAIN_QP_NUM - GDF_RDO_QP_NUM);
    return qp_idx_base;
}

/*!\brief Function to perform rate-distortion optimization for GDF
 */
void gdf_optimizer(const YV12_BUFFER_CONFIG* src, AV2_COMMON* cm, int prune_qp_cands) {
    uint16_t* org_pnt    = src->y_buffer;
    const int org_stride = src->y_stride;

    uint16_t* rec_pnt    = cm->cur_frame->buf.buffers[AVM_PLANE_Y];
    const int rec_height = cm->cur_frame->buf.y_height;
    const int rec_width  = cm->cur_frame->buf.y_width;
    const int rec_stride = cm->cur_frame->buf.y_stride;

    const int bit_depth           = cm->seq_params.bit_depth;
    const int pxl_max             = (1 << cm->cur_frame->buf.bit_depth) - 1;
    const int pxl_shift           = GDF_TEST_INP_PREC - AVMMIN(cm->cur_frame->buf.bit_depth, GDF_TEST_INP_PREC);
    const int err_shift           = GDF_RDO_SCALE_NUM_LOG2 + GDF_TEST_INP_PREC - cm->cur_frame->buf.bit_depth;

    int ref_dst_idx = gdf_get_ref_dst_idx(cm);
    int qp_idx_base = gdf_get_qp_idx_base(cm);
    // Skip the lowest QP models when prune_qp_cands is set
    static const int kGdfQpIdxStart[3] = {0, GDF_RDO_QP_NUM - 2, GDF_RDO_QP_NUM - 1};
    assert(prune_qp_cands >= 0 && prune_qp_cands < 3);
    const int qp_idx_start = kGdfQpIdxStart[prune_qp_cands];

    // init to zero
    int* bru_skip_blk;
    SVT_CALLOC_NO_CHECK(bru_skip_blk, cm->gdf_info.gdf_block_num, sizeof(int));

    int64_t* rec_pic_error;
    int64_t* flg_pic_error[GDF_RDO_SCALE_NUM][GDF_RDO_QP_NUM];
    SVT_CALLOC_NO_CHECK(rec_pic_error, cm->gdf_info.gdf_block_num, sizeof(int64_t));
    for (int scale_idx = 0; scale_idx < GDF_RDO_SCALE_NUM; scale_idx++) {
        for (int qp_idx = 0; qp_idx < GDF_RDO_QP_NUM; qp_idx++) {
            SVT_CALLOC_NO_CHECK(flg_pic_error[scale_idx][qp_idx], cm->gdf_info.gdf_block_num, sizeof(int64_t));
        }
    }
    const int64_t rdmult = av2_compute_rd_mult_based_on_qindex(/*cpi,*/ cm, cm->quant_params.base_qindex);

    int* block_ids;
    SVT_CALLOC_NO_CHECK(block_ids, cm->gdf_info.gdf_block_num, sizeof(int));
    int ctx_idx = 0, sb_size = cm->mib_size << MI_SIZE_LOG2;
    for (int y_pos = 0; y_pos < rec_height; y_pos += sb_size) {
        for (int x_pos = 0; x_pos < rec_width; x_pos += sb_size) {
            for (int v_pos = y_pos; v_pos < y_pos + sb_size && v_pos < rec_height; v_pos += 4) {
                for (int u_pos = x_pos; u_pos < x_pos + sb_size && u_pos < rec_width; u_pos += 4) {
                    int this_blk_idx = gdf_get_block_idx(cm, v_pos, u_pos);
                    if (this_blk_idx >= 0) {
                        block_ids[ctx_idx++] = this_blk_idx;
                    }
                }
            }
        }
    }
    const int num_tile_rows    = cm->tiles.rows;
    const int num_tile_cols    = cm->tiles.cols;
    int       blk_idx          = 0;
    int       tile_blk_stripe0 = 0;
    for (int tile_row = 0; tile_row < num_tile_rows; ++tile_row) {
        TileInfo tile_info;
        av2_tile_init(&tile_info, cm, tile_row, 0);
        AV2PixelRect tile_rect   = av2_get_tile_rect(&tile_info, cm, 0);
        const int    tile_height = tile_rect.bottom - tile_rect.top;
        for (int y_pos = -GDF_TEST_STRIPE_OFF, blk_idx_h = 0; y_pos < tile_height;
             y_pos += cm->gdf_info.gdf_block_size, blk_idx_h++) {
            if (blk_idx_h == cm->gdf_info.gdf_vert_blks_per_tile[tile_row]) {
                blk_idx -= cm->gdf_info.gdf_block_num_w;
            }

            int blk_stripe = 0;
            for (int tile_col = 0; tile_col < num_tile_cols; ++tile_col) {
                av2_tile_init(&tile_info, cm, tile_row, tile_col);
                tile_rect            = av2_get_tile_rect(&tile_info, cm, 0);
                const int tile_width = tile_rect.right - tile_rect.left;
                for (int x_pos = 0; x_pos < tile_width; x_pos += cm->gdf_info.gdf_block_size) {
                    // mark skip flag for inactive FU
                    if (bru_is_fu_skipped_mbmi(
                            cm,
                            (x_pos + tile_rect.left) >> MI_SIZE_LOG2,
                            (AVMMIN(y_pos + GDF_TEST_STRIPE_OFF, rec_height - GDF_TEST_FRAME_BOUNDARY_SIZE) +
                             tile_rect.left) >>
                                MI_SIZE_LOG2,
                            cm->gdf_info.gdf_block_size >> MI_SIZE_LOG2,
                            cm->gdf_info.gdf_block_size >> MI_SIZE_LOG2)) {
                        bru_skip_blk[blk_idx] = 1;
                        blk_idx++;
                        continue;
                    }
                    blk_stripe = 0;
                    for (int v_pos = y_pos; v_pos < y_pos + cm->gdf_info.gdf_block_size && v_pos < tile_height;
                         v_pos += cm->gdf_info.gdf_unit_size) {
                        int i_min = AVMMAX(v_pos, GDF_TEST_FRAME_BOUNDARY_SIZE) + tile_rect.top;
                        int i_max = AVMMIN(v_pos + cm->gdf_info.gdf_unit_size,
                                           tile_height - GDF_TEST_FRAME_BOUNDARY_SIZE) +
                            tile_rect.top;

                        int copy_above = 1, copy_below = 1;
                        if (cm->seq_params.disable_loopfilters_across_tiles == 0) {
                            // tile top but not picture top
                            if (v_pos == -GDF_TEST_STRIPE_OFF && tile_row != 0) {
                                copy_above = 0;
                            }
                            // tile bottom but not picture bottom
                            if (v_pos + cm->gdf_info.gdf_unit_size >= tile_height && tile_row != num_tile_rows - 1) {
                                copy_below = 0;
                            }
                        }
                        gdf_setup_reference_lines(
                            cm, i_min, i_max, tile_blk_stripe0 + blk_stripe, copy_above, copy_below);
                        for (int u_pos = x_pos; u_pos < x_pos + cm->gdf_info.gdf_block_size && u_pos < tile_width;
                             u_pos += cm->gdf_info.gdf_unit_size) {
                            int j_min = AVMMAX(u_pos, GDF_TEST_FRAME_BOUNDARY_SIZE) + tile_rect.left;
                            int j_max = AVMMIN(u_pos + cm->gdf_info.gdf_unit_size,
                                               tile_width - GDF_TEST_FRAME_BOUNDARY_SIZE) +
                                tile_rect.left;
                            // skip optimize on not active SB
                            // only matter if SB < 128
                            if (!bru_is_sb_active(cm, j_min >> MI_SIZE_LOG2, i_min >> MI_SIZE_LOG2)) {
                                continue;
                            }
                            int tile_boundary_left  = cm->seq_params.disable_loopfilters_across_tiles
                                ? (j_min == tile_rect.left)
                                : (j_min == 0);
                            int tile_boundary_right = cm->seq_params.disable_loopfilters_across_tiles
                                ? (j_max == tile_rect.right)
                                : (j_max == cm->cur_frame->buf.y_width);

                            gdf_setup_processing_stripe_leftright_boundary(
                                &cm->gdf_info, i_min, i_max, j_min, j_max, tile_boundary_left, tile_boundary_right);
                            int use_gdf_local = gdf_block_adjust_and_validate(&i_min, &i_max, &j_min, &j_max);
                            if (use_gdf_local) {
                                gdf_set_lap_and_cls_unit(
                                    i_min,
                                    i_max,
                                    j_min,
                                    j_max,
                                    cm->gdf_info.inp_ptr + cm->gdf_info.inp_stride * (i_min - 1) + (j_min - 1),
                                    cm->gdf_info.inp_stride,
                                    bit_depth,
                                    cm->gdf_info.lap_ptr,
                                    cm->gdf_info.lap_stride,
                                    cm->gdf_info.cls_ptr,
                                    cm->gdf_info.cls_stride);
                            }
                            for (int qp_idx = qp_idx_start; qp_idx < GDF_RDO_QP_NUM; qp_idx++) {
                                if (use_gdf_local) {
                                    gdf_inference_unit(i_min,
                                                       i_max,
                                                       j_min,
                                                       j_max,
                                                       qp_idx + qp_idx_base,
                                                       cm->gdf_info.inp_ptr + cm->gdf_info.inp_stride * i_min + j_min,
                                                       cm->gdf_info.inp_stride,
                                                       cm->gdf_info.lap_ptr,
                                                       cm->gdf_info.lap_stride,
                                                       cm->gdf_info.cls_ptr,
                                                       cm->gdf_info.cls_stride,
                                                       cm->gdf_info.err_ptr,
                                                       cm->gdf_info.err_stride,
                                                       pxl_shift,
                                                       ref_dst_idx);
                                    int64_t flg_err[GDF_RDO_SCALE_NUM] = {0};
                                    gdf_rdo_error_unit(rec_pnt + i_min * rec_stride + j_min,
                                                       rec_stride,
                                                       org_pnt + i_min * org_stride + j_min,
                                                       org_stride,
                                                       cm->gdf_info.err_ptr,
                                                       cm->gdf_info.err_stride,
                                                       err_shift,
                                                       pxl_max,
                                                       i_max - i_min,
                                                       j_max - j_min,
                                                       qp_idx == qp_idx_start ? &rec_pic_error[blk_idx] : NULL,
                                                       flg_err);
                                    for (int scale_idx = 0; scale_idx < GDF_RDO_SCALE_NUM; scale_idx++) {
                                        flg_pic_error[scale_idx][qp_idx][blk_idx] += flg_err[scale_idx];
                                    }
                                    continue;
                                }
                                // A unit GDF does not process: every scale takes the running unfiltered error (avm)
                                for (int i = i_min; i < i_max; i++) {
                                    for (int j = j_min; j < j_max; j++) {
                                        if (qp_idx == qp_idx_start) {
                                            int64_t tmp_err = rec_pnt[i * rec_stride + j] - org_pnt[i * org_stride + j];
                                            rec_pic_error[blk_idx] += tmp_err * tmp_err;
                                        }
                                        for (int scale_idx = 0; scale_idx < GDF_RDO_SCALE_NUM; scale_idx++) {
                                            flg_pic_error[scale_idx][qp_idx][blk_idx] += rec_pic_error[blk_idx];
                                        }
                                    }
                                }
                            }
                            gdf_restore_processing_stripe_leftright_boundary(
                                &cm->gdf_info, i_min, i_max, j_min, j_max, tile_boundary_left, tile_boundary_right);
                        }
                        gdf_unset_reference_lines(cm, i_min, i_max, copy_above, copy_below);
                        blk_stripe++;
                    }
                    blk_idx++;
                }
            }
            tile_blk_stripe0 += blk_stripe;
        }
    }

    int     slice_rate  = 1 << AV2_PROB_COST_SHIFT;
    int64_t slice_error = 0;
    for (blk_idx = 0; blk_idx < cm->gdf_info.gdf_block_num; blk_idx++) {
        slice_error += rec_pic_error[blk_idx];
    }
    double best_cost      = RDCOST_DBL_WITH_NATIVE_BD_DIST(rdmult, (double)slice_rate / 16, slice_error, bit_depth);
    cm->gdf_info.gdf_mode = 0;

    int* block_flags;
    SVT_CALLOC_NO_CHECK(block_flags, AVMMAX(cm->gdf_info.gdf_block_num, 0), sizeof(int));
    int          gdf_enable_max_plus_1 = (cm->gdf_info.gdf_block_num <= 1) ? 2 : 3;
    int          gdf_block_enable_bit  = 1;
    avm_cdf_prob gdf_cdf[CDF_SIZE(2)];
    // BRU frame does not allow mode 1
    for (int gdf_mode = cm->bru.enabled ? 2 : 1; gdf_mode < gdf_enable_max_plus_1; gdf_mode++) {
        for (int scale_idx = 0; scale_idx < GDF_RDO_SCALE_NUM; scale_idx++) {
            for (int qp_idx = qp_idx_start; qp_idx < GDF_RDO_QP_NUM; qp_idx++) {
                slice_rate = (1 + gdf_block_enable_bit + GDF_RDO_QP_NUM_LOG2 + GDF_RDO_SCALE_NUM_LOG2)
                    << AV2_PROB_COST_SHIFT;
                slice_error = 0;
                av2_copy(gdf_cdf, cm->fc->gdf_cdf);
                for (int ci = 0; ci < cm->gdf_info.gdf_block_num; ci++) {
                    blk_idx = block_ids[ci];
                    if (gdf_mode == 1) {
                        slice_error += flg_pic_error[scale_idx][qp_idx][blk_idx];
                    } else {
                        double  best_block_cost  = DBL_MAX;
                        int     best_block_rate  = 0;
                        int64_t best_block_error = 0;
                        int     cost_from_cdf[2];
                        svt_av2_cost_tokens_from_cdf(cost_from_cdf, gdf_cdf, 2, NULL);
                        // if bru_skip_blk[blk_idx] is set to 1, no need to check filter on
                        // case.
                        for (int block_flag = 0; block_flag < 2 - bru_skip_blk[blk_idx]; block_flag++) {
                            int     block_rate  = cost_from_cdf[block_flag];
                            int64_t block_error = 0;
                            block_error += (block_flag == 0) ? rec_pic_error[blk_idx]
                                                             : flg_pic_error[scale_idx][qp_idx][blk_idx];
                            double block_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
                                rdmult, (double)block_rate / 16, block_error, bit_depth);
                            if (block_cost < best_block_cost) {
                                block_flags[blk_idx] = block_flag;
                                best_block_rate      = block_rate;
                                best_block_error     = block_error;
                                best_block_cost      = block_cost;
                            }
                        }
                        slice_rate += best_block_rate;
                        slice_error += best_block_error;
                        update_cdf(gdf_cdf, block_flags[blk_idx], 2);
                    }
                }
                double slice_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
                    rdmult, (double)slice_rate / 16, slice_error, bit_depth);

                if (slice_cost < best_cost) {
                    cm->gdf_info.gdf_mode          = gdf_mode;
                    cm->gdf_info.gdf_pic_qp_idx    = qp_idx;
                    cm->gdf_info.gdf_pic_scale_idx = scale_idx;
                    if (gdf_mode == 2) {
                        for (blk_idx = 0; blk_idx < cm->gdf_info.gdf_block_num; blk_idx++) {
                            cm->gdf_info.gdf_block_flags[blk_idx] = block_flags[blk_idx];
                        }
                    }
                    best_cost = slice_cost;
                }
            }
        }
    }
    SVT_FREE(rec_pic_error);
    for (int scale_idx = 0; scale_idx < GDF_RDO_SCALE_NUM; scale_idx++) {
        for (int qp_idx = 0; qp_idx < GDF_RDO_QP_NUM; qp_idx++) {
            SVT_FREE(flg_pic_error[scale_idx][qp_idx]);
        }
    }
    SVT_FREE(block_flags);
    SVT_FREE(bru_skip_blk);
    SVT_FREE(block_ids);
}

void gdf_filter_frame(AV2_COMMON* cm) {
    uint16_t* const rec_pnt    = cm->cur_frame->buf.buffers[AVM_PLANE_Y];
    const int       rec_stride = cm->cur_frame->buf.y_stride;

    if (cm->bru.frame_inactive_flag) {
        return;
    }
    if (cm->bridge_frame_info.is_bridge_frame) {
        return;
    }
    const int bit_depth         = cm->cur_frame->buf.bit_depth;
    const int pxl_max           = (1 << cm->cur_frame->buf.bit_depth) - 1;
    const int pxl_shift         = GDF_TEST_INP_PREC - AVMMIN(bit_depth, GDF_TEST_INP_PREC);
    const int err_shift         = GDF_RDO_SCALE_NUM_LOG2 + GDF_TEST_INP_PREC - bit_depth;
    int       ref_dst_idx       = gdf_get_ref_dst_idx(cm);
    int       qp_idx_min        = gdf_get_qp_idx_base(cm) + cm->gdf_info.gdf_pic_qp_idx;
    int       qp_idx_max_plus_1 = qp_idx_min + 1;
    int       scale_val         = cm->gdf_info.gdf_pic_scale_idx + 1;

    const int num_tile_rows    = cm->tiles.rows;
    const int num_tile_cols    = cm->tiles.cols;
    int       blk_idx          = 0;
    int       tile_blk_stripe0 = 0;
    for (int tile_row = 0; tile_row < num_tile_rows; ++tile_row) {
        TileInfo tile_info;
        av2_tile_init(&tile_info, cm, tile_row, 0);
        AV2PixelRect tile_rect   = av2_get_tile_rect(&tile_info, cm, 0);
        const int    tile_height = tile_rect.bottom - tile_rect.top;
        for (int y_pos = -GDF_TEST_STRIPE_OFF, blk_idx_h = 0; y_pos < tile_height;
             y_pos += cm->gdf_info.gdf_block_size, blk_idx_h++) {
            if (blk_idx_h == cm->gdf_info.gdf_vert_blks_per_tile[tile_row]) {
                blk_idx -= cm->gdf_info.gdf_block_num_w;
            }
            int blk_stripe = 0;
            for (int tile_col = 0; tile_col < num_tile_cols; ++tile_col) {
                av2_tile_init(&tile_info, cm, tile_row, tile_col);
                tile_rect            = av2_get_tile_rect(&tile_info, cm, 0);
                const int tile_width = tile_rect.right - tile_rect.left;
                for (int x_pos = 0; x_pos < tile_width; x_pos += cm->gdf_info.gdf_block_size) {
                    blk_stripe = 0;
                    for (int v_pos = y_pos; v_pos < y_pos + cm->gdf_info.gdf_block_size && v_pos < tile_height;
                         v_pos += cm->gdf_info.gdf_unit_size) {
                        int i_min = AVMMAX(v_pos, GDF_TEST_FRAME_BOUNDARY_SIZE) + tile_rect.top;
                        int i_max = AVMMIN(v_pos + cm->gdf_info.gdf_unit_size,
                                           tile_height - GDF_TEST_FRAME_BOUNDARY_SIZE) +
                            tile_rect.top;

                        int copy_above = 1, copy_below = 1;
                        if (cm->seq_params.disable_loopfilters_across_tiles == 0) {
                            // tile top but not picture top
                            if (v_pos == -GDF_TEST_STRIPE_OFF && tile_row != 0) {
                                copy_above = 0;
                            }
                            // tile bottom but not picture bottom
                            if (v_pos + cm->gdf_info.gdf_unit_size >= tile_height && tile_row != num_tile_rows - 1) {
                                copy_below = 0;
                            }
                        }

                        gdf_setup_reference_lines(
                            cm, i_min, i_max, tile_blk_stripe0 + blk_stripe, copy_above, copy_below);
                        for (int u_pos = x_pos; u_pos < x_pos + cm->gdf_info.gdf_block_size && u_pos < tile_width;
                             u_pos += cm->gdf_info.gdf_unit_size) {
                            int j_min = AVMMAX(u_pos, GDF_TEST_FRAME_BOUNDARY_SIZE) + tile_rect.left;
                            int j_max = AVMMIN(u_pos + cm->gdf_info.gdf_unit_size,
                                               tile_width - GDF_TEST_FRAME_BOUNDARY_SIZE) +
                                tile_rect.left;
                            int tile_boundary_left  = cm->seq_params.disable_loopfilters_across_tiles
                                ? (j_min == tile_rect.left)
                                : (j_min == 0);
                            int tile_boundary_right = cm->seq_params.disable_loopfilters_across_tiles
                                ? (j_max == tile_rect.right)
                                : (j_max == cm->cur_frame->buf.y_width);

                            gdf_setup_processing_stripe_leftright_boundary(
                                &cm->gdf_info, i_min, i_max, j_min, j_max, tile_boundary_left, tile_boundary_right);

                            int use_gdf_local = 1;
                            // FU level skip
                            if (cm->bru.enabled) {
                                const int mbmi_idx = get_mi_grid_idx(
                                    &cm->mi_params,
                                    AVMMIN(i_max - 1, (i_min + GDF_TEST_STRIPE_OFF)) >> MI_SIZE_LOG2,
                                    j_min >> MI_SIZE_LOG2);
                                use_gdf_local = cm->mi_params.mi_grid_base[mbmi_idx]->local_gdf_mode;
                            }
                            use_gdf_local &= gdf_block_adjust_and_validate(&i_min, &i_max, &j_min, &j_max);
                            if ((cm->gdf_info.gdf_mode == 1 || cm->gdf_info.gdf_block_flags[blk_idx]) &&
                                use_gdf_local) {
                                const int bru_blk_skip = !bru_is_sb_active(
                                    cm,
                                    j_min >> MI_SIZE_LOG2,
                                    AVMMIN(i_max - 1, (i_min + GDF_TEST_STRIPE_OFF)) >> MI_SIZE_LOG2);
                                if (cm->bru.enabled && bru_blk_skip) {
                                    assert(0 && "GDF on not active SB");
                                }
                                for (int qp_idx = qp_idx_min; qp_idx < qp_idx_max_plus_1; qp_idx++) {
                                    gdf_set_lap_and_cls_unit(
                                        i_min,
                                        i_max,
                                        j_min,
                                        j_max,
                                        cm->gdf_info.inp_ptr + cm->gdf_info.inp_stride * (i_min - 1) + (j_min - 1),
                                        cm->gdf_info.inp_stride,
                                        bit_depth,
                                        cm->gdf_info.lap_ptr,
                                        cm->gdf_info.lap_stride,
                                        cm->gdf_info.cls_ptr,
                                        cm->gdf_info.cls_stride);
                                    gdf_inference_unit(i_min,
                                                       i_max,
                                                       j_min,
                                                       j_max,
                                                       qp_idx,
                                                       cm->gdf_info.inp_ptr + cm->gdf_info.inp_stride * i_min + j_min,
                                                       cm->gdf_info.inp_stride,
                                                       cm->gdf_info.lap_ptr,
                                                       cm->gdf_info.lap_stride,
                                                       cm->gdf_info.cls_ptr,
                                                       cm->gdf_info.cls_stride,
                                                       cm->gdf_info.err_ptr,
                                                       cm->gdf_info.err_stride,
                                                       pxl_shift,
                                                       ref_dst_idx);
                                    // If there is at-least 1 segment is lossless in a frame, we
                                    // have to do 4x4 processing, because minimum lossless block
                                    // can be 4x4 size. Although, regardless the value of
                                    // cm->features.has_lossless_segment, we can always do 4x4
                                    // processing, however, for software optimization purpose we
                                    // have used  full block processing for whole lossy frame.
                                    if (cm->features.has_lossless_segment) {
                                        // 4x4 block level processing
                                        int min_b_size = 1 << MI_SIZE_LOG2;
                                        for (int i_pos_4x4 = i_min; i_pos_4x4 < i_max; i_pos_4x4 += min_b_size) {
                                            for (int j_pos_4x4 = j_min; j_pos_4x4 < j_max; j_pos_4x4 += min_b_size) {
                                                const int mi_idx = get_mi_grid_idx(&cm->mi_params,
                                                                                   i_pos_4x4 >> MI_SIZE_LOG2,
                                                                                   j_pos_4x4 >> MI_SIZE_LOG2);
                                                const int is_lossless =
                                                    cm->features.lossless_segment[cm->mi_params.mi_grid_base[mi_idx]
                                                                                      ->segment_id];
                                                if (!is_lossless) {
                                                    int       height_4x4  = AVMMIN(min_b_size, i_max - i_pos_4x4);
                                                    int       width_4x4   = AVMMIN(min_b_size, j_max - j_pos_4x4);
                                                    uint16_t* rec_pnt_4x4 = rec_pnt + i_pos_4x4 * rec_stride +
                                                        j_pos_4x4;
                                                    int16_t* errPnt = cm->gdf_info.err_ptr +
                                                        (i_pos_4x4 - i_min) * cm->gdf_info.err_stride +
                                                        (j_pos_4x4 - j_min);
                                                    gdf_compensation_unit_c(rec_pnt_4x4,
                                                                            rec_stride,
                                                                            errPnt,
                                                                            cm->gdf_info.err_stride,
                                                                            err_shift,
                                                                            scale_val,
                                                                            pxl_max,
                                                                            height_4x4,
                                                                            width_4x4);
                                                }
                                            }
                                        }
                                    } else {
                                        gdf_compensation_unit(rec_pnt + i_min * rec_stride + j_min,
                                                              rec_stride,
                                                              cm->gdf_info.err_ptr,
                                                              cm->gdf_info.err_stride,
                                                              err_shift,
                                                              scale_val,
                                                              pxl_max,
                                                              i_max - i_min,
                                                              j_max - j_min);
                                    }
                                }
                            }
                            gdf_restore_processing_stripe_leftright_boundary(
                                &cm->gdf_info, i_min, i_max, j_min, j_max, tile_boundary_left, tile_boundary_right);
                        }
                        gdf_unset_reference_lines(cm, i_min, i_max, copy_above, copy_below);
                        blk_stripe++;
                    }
                    blk_idx++;
                }
            }
            tile_blk_stripe0 += blk_stripe;
        }
    }
}
