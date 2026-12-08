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
#include <assert.h>
#include <string.h>

#include "svt_threads.h"
#include "reference_object.h"
#include "pic_buffer_desc.h"
#include "utility.h"
#include "enc_mode_config.h"
#include "enc_ccso.h"
#include "avm_compat/av2/common/blockd.h"
#include "resize.h"

// Link avm_ref_buf to the actual ref pic buffers
static void sync_avm_ref_buf(ReferenceObject* ref_object, uint32_t bit_depth) {
    // The avm_ref_buf memset below also resets ccso_info (ccso_enable = 0 until this picture's CCSO search fills it). Its
    // sb_filter_control arrays are allocated once in the ctor and reused, so the pointers need to be reset after the memset.
    bool* const ccso_sb_filter_control[3] = {ref_object->avm_ref_buf.ccso_info.sb_filter_control[0],
                                             ref_object->avm_ref_buf.ccso_info.sb_filter_control[1],
                                             ref_object->avm_ref_buf.ccso_info.sb_filter_control[2]};
    svt_memset(&ref_object->avm_ref_buf, 0, sizeof(ref_object->avm_ref_buf));
    for (int pli = 0; pli < 3; pli++) {
        ref_object->avm_ref_buf.ccso_info.sb_filter_control[pli] = ccso_sb_filter_control[pli];
    }
    // 8-bit encodes have no 16-bit reference: buf keeps the layout of the 8-bit picture (same size, border and stride)
    // and no samples; the 8-bit samples are in lbd_buf, for the 8-bit prediction path
    PictureBufferDesc* const layout = bit_depth == 8 ? ref_object->reference_picture : ref_object->reference_picture16b;
    svt_av2_link_svt_to_avm_buffers(layout, &ref_object->avm_ref_buf.buf, bit_depth);
    if (bit_depth == 8) {
        for (int pli = 0; pli < 3; pli++) {
            ref_object->avm_ref_buf.buf.buffers[pli] = NULL;
        }
    }
    if (bit_depth == 8 && ref_object->reference_picture) {
        const PictureBufferDesc* const pic8   = ref_object->reference_picture;
        ref_object->avm_ref_buf.lbd_buf[0]    = pic8->y_buffer;
        ref_object->avm_ref_buf.lbd_buf[1]    = pic8->u_buffer;
        ref_object->avm_ref_buf.lbd_buf[2]    = pic8->v_buffer;
        ref_object->avm_ref_buf.lbd_stride[0] = pic8->y_stride;
        ref_object->avm_ref_buf.lbd_stride[1] = pic8->u_stride;
        ref_object->avm_ref_buf.lbd_stride[2] = pic8->v_stride;
    }
    ref_object->avm_ref_buf.width   = layout->width;
    ref_object->avm_ref_buf.height  = layout->height;
    ref_object->avm_ref_buf.mi_rows = ref_object->mi_rows;
    ref_object->avm_ref_buf.mi_cols = ref_object->mi_cols;
    ref_object->avm_ref_buf.mvs     = ref_object->mvs;
}

static void initialize_samples_neighboring_reference_picture_8bit(Byte recon_samples_buffer_ptr, uint16_t stride,
                                                                  uint16_t recon_width, uint16_t recon_height) {
    uint8_t* recon_samples_ptr;
    uint16_t sample_count;

    // 1. zero out the top row
    recon_samples_ptr = recon_samples_buffer_ptr - stride - 1;
    svt_memset(recon_samples_ptr, 0, sizeof(uint8_t) * (1 + recon_width + 1));

    // 2. zero out the bottom row
    recon_samples_ptr = recon_samples_buffer_ptr + (recon_height)*stride - 1;
    svt_memset(recon_samples_ptr, 0, sizeof(uint8_t) * (1 + recon_width + 1));

    // 3. zero out the left column
    recon_samples_ptr = recon_samples_buffer_ptr - 1;
    for (sample_count = 0; sample_count < recon_height; sample_count++) {
        recon_samples_ptr[sample_count * stride] = 0;
    }
    // 4. zero out the right column
    recon_samples_ptr = recon_samples_buffer_ptr + recon_width;
    for (sample_count = 0; sample_count < recon_height; sample_count++) {
        recon_samples_ptr[sample_count * stride] = 0;
    }
}

static void initialize_samples_neighboring_reference_picture(PictureBufferDesc* ref_pic) {
    const uint16_t ss_x = get_chroma_ssx(ref_pic->color_format);
    const uint16_t ss_y = get_chroma_ssy(ref_pic->color_format);
    initialize_samples_neighboring_reference_picture_8bit(
        ref_pic->y_buffer, ref_pic->y_stride, ref_pic->width, ref_pic->height);

    initialize_samples_neighboring_reference_picture_8bit(
        ref_pic->u_buffer, ref_pic->u_stride, ref_pic->width >> ss_x, ref_pic->height >> ss_y);

    initialize_samples_neighboring_reference_picture_8bit(
        ref_pic->v_buffer, ref_pic->v_stride, ref_pic->width >> ss_x, ref_pic->height >> ss_y);
}

static void svt_reference_object_dctor(Ptr p) {
    ReferenceObject* obj = (ReferenceObject*)p;

    SVT_DELETE(obj->reference_picture);
    SVT_DELETE(obj->reference_picture16b);
    SVT_FREE_ALIGNED_ARRAY(obj->mvs);
    SVT_FREE_ARRAY(obj->sb_intra);
    SVT_FREE_ARRAY(obj->sb_me_64x64_dist);
    SVT_FREE_ARRAY(obj->sb_me_8x8_cost_var);
    SVT_FREE_ARRAY(obj->sb_min_sq_size);
    SVT_FREE_ARRAY(obj->sb_max_sq_size);
    svt_aom_ccso_free_frame_info(&obj->avm_ref_buf.ccso_info);
    for (uint8_t resize_denom_idx = 0; resize_denom_idx < NUM_RESIZE_SCALES + 1; resize_denom_idx++) {
        if (obj->downscaled_reference_picture[resize_denom_idx] != NULL) {
            SVT_DELETE(obj->downscaled_reference_picture[resize_denom_idx]);
        }
        if (obj->downscaled_reference_picture16b[resize_denom_idx] != NULL) {
            SVT_DELETE(obj->downscaled_reference_picture16b[resize_denom_idx]);
        }
        SVT_DESTROY_MUTEX(obj->resize_mutex[resize_denom_idx]);
    }
}

// The border of the reference pictures. With resize, a reference of another size is predicted with the scaled position
// of the block, which AVM clamps to AVM_LEFT_TOP_MARGIN_PX(0) = AVM_BORDER_IN_PIXELS - AVM_INTERP_EXTEND pixels above
// and left of the picture (dec_calc_subpel_params()), and the filter reads 3 more. AVM's encoder has a border of
// AVM_BORDER_IN_PIXELS for this; its decoder extends the edge pixels into a block buffer, which gives the same samples.
// The recon pictures they are made from have the same border.
uint16_t svt_aom_get_ref_border(uint16_t sb_size, bool resize) {
    uint16_t padding = sb_size + 32;
    if (resize) {
        padding += sb_size;
        padding = (uint16_t)AOMMAX(padding, AVM_BORDER_IN_PIXELS);
    }
    return padding;
}

/*
svt_reference_param_update: update the parameters in ReferenceObject for changing the resolution on the fly
*/
SvtErrorType svt_reference_param_update(ReferenceObject* ref_object, SequenceControlSet* scs) {
    PictureBufferDescInitData picture_buffer_desc_init_data_ptr;

    bool is_16bit = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    // Initialize the various Picture types
    picture_buffer_desc_init_data_ptr.max_width          = scs->max_input_luma_width;
    picture_buffer_desc_init_data_ptr.max_height         = scs->max_input_luma_height;
    picture_buffer_desc_init_data_ptr.bit_depth          = scs->encoder_bit_depth;
    picture_buffer_desc_init_data_ptr.color_format       = scs->static_config.encoder_color_format;
    picture_buffer_desc_init_data_ptr.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;
    picture_buffer_desc_init_data_ptr.sb_total_count     = scs->sb_total_count;
    picture_buffer_desc_init_data_ptr.b64_total_count    = scs->b64_total_count;
    picture_buffer_desc_init_data_ptr.border = svt_aom_get_ref_border(scs->super_block_size,
                                                                      scs->static_config.resize_mode > RESIZE_NONE);
    picture_buffer_desc_init_data_ptr.mfmv              = scs->mfmv_enabled;

    picture_buffer_desc_init_data_ptr.split_mode = false;
    if (is_16bit) {
        picture_buffer_desc_init_data_ptr.bit_depth = SVT_TEN_BIT;
    }

    PictureBufferDescInitData picture_buffer_desc_init_data_16bit_ptr = picture_buffer_desc_init_data_ptr;
    //TODO:12bit
    if (picture_buffer_desc_init_data_ptr.bit_depth == SVT_TEN_BIT) {
        picture_buffer_desc_init_data_16bit_ptr.split_mode = true;
        svt_picture_buffer_desc_update(ref_object->reference_picture, (Ptr)&picture_buffer_desc_init_data_16bit_ptr);
    } else {
        // Hsan: set split_mode to 0 to as 8BIT input
        picture_buffer_desc_init_data_ptr.split_mode = false;
        svt_picture_buffer_desc_update(ref_object->reference_picture, (Ptr)&picture_buffer_desc_init_data_ptr);

        initialize_samples_neighboring_reference_picture(ref_object->reference_picture);
    }

    ref_object->mi_rows = ref_object->reference_picture->height >> MI_SIZE_LOG2;
    ref_object->mi_cols = ref_object->reference_picture->width >> MI_SIZE_LOG2;
    sync_avm_ref_buf(ref_object, scs->encoder_bit_depth);

    return SVT_ErrorNone;
}

/*****************************************
 * svt_picture_buffer_desc_ctor
 *  Initializes the Buffer Descriptor's
 *  values that are fixed for the life of
 *  the descriptor.
 *****************************************/
SvtErrorType svt_reference_object_ctor(ReferenceObject* ref_object, Ptr object_init_data_ptr) {
    ReferenceObjectDescInitData* ref_init_ptr                      = (ReferenceObjectDescInitData*)object_init_data_ptr;
    PictureBufferDescInitData*   picture_buffer_desc_init_data_ptr = &ref_init_ptr->reference_picture_desc_init_data;
    PictureBufferDescInitData    picture_buffer_desc_init_data_16bit_ptr = *picture_buffer_desc_init_data_ptr;

    ref_object->dctor = svt_reference_object_dctor;
    //TODO:12bit
    if (picture_buffer_desc_init_data_16bit_ptr.bit_depth == SVT_TEN_BIT) {
        // Hsan: set split_mode to 0 to construct the packed reference buffer (used @ EP)
        // Use 10bit here to use in MD
        picture_buffer_desc_init_data_16bit_ptr.split_mode = true;
        picture_buffer_desc_init_data_16bit_ptr.bit_depth  = SVT_TEN_BIT;
        SVT_NEW(
            ref_object->reference_picture, svt_picture_buffer_desc_ctor, (Ptr)&picture_buffer_desc_init_data_16bit_ptr);
    } else {
        // Hsan: set split_mode to 0 to as 8BIT input
        picture_buffer_desc_init_data_ptr->split_mode = false;
        SVT_NEW(ref_object->reference_picture, svt_picture_buffer_desc_ctor, (Ptr)picture_buffer_desc_init_data_ptr);

        initialize_samples_neighboring_reference_picture(ref_object->reference_picture);
    }

    // 10-bit encodes: a 16-bit (uint16_t per sample, non-split) picture for AVM inter prediction, mirroring the packed
    // reference_picture dimensions. 8-bit encodes predict from the 8-bit reference_picture only.
    ref_object->reference_picture16b = NULL;
    if (picture_buffer_desc_init_data_ptr->bit_depth > SVT_EIGHT_BIT) {
        PictureBufferDescInitData init_16b = *picture_buffer_desc_init_data_ptr;
        init_16b.bit_depth                 = SVT_TEN_BIT;
        init_16b.split_mode                = false;
        SVT_NEW(ref_object->reference_picture16b, svt_picture_buffer_desc_ctor, (Ptr)&init_16b);
    }

    uint32_t mi_rows = ref_object->reference_picture->height >> MI_SIZE_LOG2;
    uint32_t mi_cols = ref_object->reference_picture->width >> MI_SIZE_LOG2;
    // there should be one unit info per plane and per rest unit

    if (picture_buffer_desc_init_data_ptr->mfmv) {
        //MFMV map is 8x8 based.
        const int mem_size = ((mi_rows + 1) >> 1) * ((mi_cols + 1) >> 1);
        SVT_CALLOC_ALIGNED_ARRAY(ref_object->mvs, mem_size);
    }
    svt_memset(&ref_object->film_grain_params, 0, sizeof(ref_object->film_grain_params));
    // set all supplemental downscaled reference picture pointers to NULL
    const bool scaling_enabled = ref_init_ptr->static_config->resize_mode > RESIZE_NONE;
    for (uint8_t resize_denom_idx = 0; resize_denom_idx < NUM_RESIZE_SCALES + 1; resize_denom_idx++) {
        ref_object->downscaled_reference_picture[resize_denom_idx]    = NULL;
        ref_object->downscaled_reference_picture16b[resize_denom_idx] = NULL;
        ref_object->downscaled_picture_number[resize_denom_idx]       = (uint64_t)~0;
        if (scaling_enabled) {
            SVT_CREATE_MUTEX(ref_object->resize_mutex[resize_denom_idx]);
        }
    }

    ref_object->mi_rows = mi_rows;
    ref_object->mi_cols = mi_cols;
    ref_object->r0      = 0.0;

    SVT_MALLOC_ARRAY(ref_object->sb_intra, picture_buffer_desc_init_data_ptr->sb_total_count);
    SVT_MALLOC_ARRAY(ref_object->sb_min_sq_size, picture_buffer_desc_init_data_ptr->sb_total_count);
    SVT_MALLOC_ARRAY(ref_object->sb_max_sq_size, picture_buffer_desc_init_data_ptr->sb_total_count);
    SVT_CALLOC_ARRAY(ref_object->sb_me_64x64_dist, picture_buffer_desc_init_data_ptr->b64_total_count);
    SVT_MALLOC_ARRAY(ref_object->sb_me_8x8_cost_var, picture_buffer_desc_init_data_ptr->b64_total_count);
    // CCSO unit on/off maps of this reference (read by later frames' CCSO reuse), allocated once
    const SvtErrorType ccso_err = svt_aom_ccso_alloc_frame_info(&ref_object->avm_ref_buf.ccso_info, mi_rows, mi_cols);
    if (ccso_err != SVT_ErrorNone) {
        return ccso_err;
    }
    sync_avm_ref_buf(ref_object, picture_buffer_desc_init_data_ptr->bit_depth);
    return SVT_ErrorNone;
}

SvtErrorType svt_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    ReferenceObject* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, svt_reference_object_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

// width x height: the coded size of the frame the reference is reset for (below the allocated size when it is resized)
SvtErrorType svt_reference_object_reset(ReferenceObject* ref_object, SequenceControlSet* scs, uint16_t width,
                                        uint16_t height) {
    ref_object->reference_picture->width  = width;
    ref_object->reference_picture->height = height;
    if (ref_object->reference_picture16b) {
        ref_object->reference_picture16b->width  = width;
        ref_object->reference_picture16b->height = height;
    }
    ref_object->mi_rows = height >> MI_SIZE_LOG2;
    ref_object->mi_cols = width >> MI_SIZE_LOG2;
    sync_avm_ref_buf(ref_object, scs->static_config.encoder_bit_depth);
    // A new picture: free the downscaled copies of the previous one, which no frame uses anymore
    for (uint8_t resize_denom_idx = 0; resize_denom_idx < NUM_RESIZE_SCALES + 1; resize_denom_idx++) {
        assert(!ref_object->downscaled_users[resize_denom_idx]);
        SVT_DELETE(ref_object->downscaled_reference_picture[resize_denom_idx]);
        SVT_DELETE(ref_object->downscaled_reference_picture16b[resize_denom_idx]);
        ref_object->downscaled_reference_picture[resize_denom_idx]    = NULL;
        ref_object->downscaled_reference_picture16b[resize_denom_idx] = NULL;
    }

    return SVT_ErrorNone;
}

static void svt_pa_reference_object_dctor(Ptr p) {
    PaReferenceObject* obj = (PaReferenceObject*)p;
    if (obj->dummy_obj) {
        return;
    }
    SVT_DELETE(obj->input_padded_pic);
    SVT_DELETE(obj->tpl_source_picture);
    SVT_DELETE(obj->quarter_downsampled_picture_ptr);
    SVT_DELETE(obj->sixteenth_downsampled_picture_ptr);
    for (uint8_t resize_denom_idx = 0; resize_denom_idx < NUM_RESIZE_SCALES + 1; resize_denom_idx++) {
        if (obj->downscaled_input_padded_picture_ptr[resize_denom_idx] != NULL) {
            SVT_DELETE(obj->downscaled_input_padded_picture_ptr[resize_denom_idx]);
            SVT_DELETE(obj->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx]);
            SVT_DELETE(obj->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx]);
        }
        SVT_DESTROY_MUTEX(obj->resize_mutex[resize_denom_idx]);
    }
}

// A new picture: free the downscaled copies of the previous one, which no frame uses anymore (the frame's own downscaled
// source was kept for the frames that used it as a reference)
void svt_pa_reference_object_reset(PaReferenceObject* obj) {
    for (uint8_t resize_denom_idx = 0; resize_denom_idx < NUM_RESIZE_SCALES + 1; resize_denom_idx++) {
        SVT_DELETE(obj->downscaled_input_padded_picture_ptr[resize_denom_idx]);
        SVT_DELETE(obj->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx]);
        SVT_DELETE(obj->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx]);
        obj->downscaled_input_padded_picture_ptr[resize_denom_idx]          = NULL;
        obj->downscaled_quarter_downsampled_picture_ptr[resize_denom_idx]   = NULL;
        obj->downscaled_sixteenth_downsampled_picture_ptr[resize_denom_idx] = NULL;
        obj->downscaled_users[resize_denom_idx]                             = 0;
    }
}

static void svt_tpl_reference_object_dctor(Ptr p) {
    TplReferenceObject* obj = (TplReferenceObject*)p;
    SVT_DELETE(obj->ref_picture_ptr);
}

/*
svt_pa_reference_param_update: update the parameters in PaReferenceObject for changing the resolution on the fly
*/
SvtErrorType svt_pa_reference_param_update(PaReferenceObject* pa_ref_obj, SequenceControlSet* scs) {
    PictureBufferDescInitData ref_pic_buf_desc_init_data;
    PictureBufferDescInitData quart_pic_buf_desc_init_data;
    PictureBufferDescInitData sixteenth_pic_buf_desc_init_data;
    // PA Reference Picture Buffers
    // Currently, only Luma samples are needed in the PA
    ref_pic_buf_desc_init_data.max_width    = scs->max_input_luma_width;
    ref_pic_buf_desc_init_data.max_height   = scs->max_input_luma_height;
    ref_pic_buf_desc_init_data.bit_depth    = SVT_EIGHT_BIT;
    ref_pic_buf_desc_init_data.color_format = SVT_YUV420; //use 420 for picture analysis
    //No full-resolution pixel data is allocated for PA REF,
    // it points directly to the Luma input samples of the app data
    ref_pic_buf_desc_init_data.buffer_enable_mask = 0;

    ref_pic_buf_desc_init_data.border            = scs->border;
    ref_pic_buf_desc_init_data.split_mode        = false;
    ref_pic_buf_desc_init_data.mfmv              = 0;

    quart_pic_buf_desc_init_data.max_width          = scs->max_input_luma_width >> 1;
    quart_pic_buf_desc_init_data.max_height         = scs->max_input_luma_height >> 1;
    quart_pic_buf_desc_init_data.bit_depth          = SVT_EIGHT_BIT;
    quart_pic_buf_desc_init_data.color_format       = SVT_YUV420;
    quart_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_LUMA_MASK;
    quart_pic_buf_desc_init_data.border             = scs->b64_size >> 1;
    quart_pic_buf_desc_init_data.split_mode         = false;
    quart_pic_buf_desc_init_data.mfmv               = 0;

    sixteenth_pic_buf_desc_init_data.max_width          = scs->max_input_luma_width >> 2;
    sixteenth_pic_buf_desc_init_data.max_height         = scs->max_input_luma_height >> 2;
    sixteenth_pic_buf_desc_init_data.bit_depth          = SVT_EIGHT_BIT;
    sixteenth_pic_buf_desc_init_data.color_format       = SVT_YUV420;
    sixteenth_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_LUMA_MASK;
    sixteenth_pic_buf_desc_init_data.border             = scs->b64_size >> 2;
    sixteenth_pic_buf_desc_init_data.split_mode         = false;
    sixteenth_pic_buf_desc_init_data.mfmv               = 0;

    // Reference picture constructor
    svt_picture_buffer_desc_update(pa_ref_obj->input_padded_pic, (Ptr)&ref_pic_buf_desc_init_data);
    // Downsampled reference picture constructor
    svt_picture_buffer_desc_update(pa_ref_obj->quarter_downsampled_picture_ptr, (Ptr)&quart_pic_buf_desc_init_data);
    svt_picture_buffer_desc_update(pa_ref_obj->sixteenth_downsampled_picture_ptr,
                                   (Ptr)&sixteenth_pic_buf_desc_init_data);
    if (pa_ref_obj->tpl_source_picture) {
        PictureBufferDescInitData tpl_src_init_data = {0};
        tpl_src_init_data.max_width                 = scs->max_input_luma_width;
        tpl_src_init_data.max_height                = scs->max_input_luma_height;
        tpl_src_init_data.color_format              = SVT_YUV420;
        tpl_src_init_data.border                    = TPL_PAD;
        svt_picture_buffer_desc_update(pa_ref_obj->tpl_source_picture, (Ptr)&tpl_src_init_data);
    }
    return SVT_ErrorNone;
}

/*****************************************
 * svt_pa_reference_object_ctor
 *  Initializes the Buffer Descriptor's
 *  values that are fixed for the life of
 *  the descriptor.
 *****************************************/
SvtErrorType svt_pa_reference_object_ctor(PaReferenceObject* pa_ref_obj_, Ptr object_init_data_ptr) {
    PaReferenceObjectDescInitData* init_data = (PaReferenceObjectDescInitData*)object_init_data_ptr;
    PictureBufferDescInitData*     picture_buffer_desc_init_data_ptr = &init_data->reference_picture_desc_init_data;

    pa_ref_obj_->dctor = svt_pa_reference_object_dctor;

    // Reference picture constructor
    SVT_NEW(pa_ref_obj_->input_padded_pic, svt_picture_buffer_desc_ctor, (Ptr)picture_buffer_desc_init_data_ptr);
    // Downsampled reference picture constructor
    if (picture_buffer_desc_init_data_ptr[1].buffer_enable_mask) {
        SVT_NEW(pa_ref_obj_->quarter_downsampled_picture_ptr,
                svt_picture_buffer_desc_ctor,
                (Ptr)(picture_buffer_desc_init_data_ptr + 1));
    }
    if (picture_buffer_desc_init_data_ptr[2].buffer_enable_mask) {
        SVT_NEW(pa_ref_obj_->sixteenth_downsampled_picture_ptr,
                svt_picture_buffer_desc_ctor,
                (Ptr)(picture_buffer_desc_init_data_ptr + 2));
    }
    if (init_data->tpl_source_desc_init_data.buffer_enable_mask) {
        SVT_NEW(
            pa_ref_obj_->tpl_source_picture, svt_picture_buffer_desc_ctor, (Ptr)&init_data->tpl_source_desc_init_data);
    }
    // set all supplemental downscaled reference picture pointers to NULL
    const bool scaling_enabled = init_data->static_config->resize_mode > RESIZE_NONE;
    for (uint8_t resize_down_idx = 0; resize_down_idx < NUM_RESIZE_SCALES + 1; resize_down_idx++) {
        pa_ref_obj_->downscaled_input_padded_picture_ptr[resize_down_idx]          = NULL;
        pa_ref_obj_->downscaled_quarter_downsampled_picture_ptr[resize_down_idx]   = NULL;
        pa_ref_obj_->downscaled_sixteenth_downsampled_picture_ptr[resize_down_idx] = NULL;
        pa_ref_obj_->downscaled_picture_number[resize_down_idx]                    = (uint64_t)~0;
        if (scaling_enabled) {
            SVT_CREATE_MUTEX(pa_ref_obj_->resize_mutex[resize_down_idx]);
        }
    }

    return SVT_ErrorNone;
}

SvtErrorType svt_pa_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    PaReferenceObject* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, svt_pa_reference_object_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

/*
svt_tpl_reference_param_update: update the parameters in tpl_ref_obj for changing the resolution on the fly
*/
SvtErrorType svt_tpl_reference_param_update(TplReferenceObject* tpl_ref_obj, SequenceControlSet* scs) {
    PictureBufferDescInitData ref_pic_buf_desc_init_data;
    // PA Reference Picture Buffers
    // Currently, only Luma samples are needed in the PA
    ref_pic_buf_desc_init_data.max_width    = scs->max_input_luma_width;
    ref_pic_buf_desc_init_data.max_height   = scs->max_input_luma_height;
    ref_pic_buf_desc_init_data.bit_depth    = (SvtBitDepth)scs->static_config.encoder_bit_depth;
    ref_pic_buf_desc_init_data.color_format = SVT_YUV420; //use 420 for picture analysis

    // Allocate one ref pic to be used in TPL
    ref_pic_buf_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_Y_FLAG;

    ref_pic_buf_desc_init_data.border            = TPL_PAD;
    ref_pic_buf_desc_init_data.split_mode        = false;
    ref_pic_buf_desc_init_data.mfmv              = 0;

    ref_pic_buf_desc_init_data.sb_total_count = scs->sb_total_count;

    // Reference picture constructor
    svt_picture_buffer_desc_update(tpl_ref_obj->ref_picture_ptr, (Ptr)&ref_pic_buf_desc_init_data);

    return SVT_ErrorNone;
}

SvtErrorType svt_tpl_reference_object_ctor(TplReferenceObject* tpl_ref_obj_, Ptr object_init_data_ptr) {
    PictureBufferDescInitData* picture_buffer_desc_init_data_ptr = (PictureBufferDescInitData*)object_init_data_ptr;

    tpl_ref_obj_->dctor = svt_tpl_reference_object_dctor;

    // Reference picture constructor
    SVT_NEW(tpl_ref_obj_->ref_picture_ptr, svt_picture_buffer_desc_ctor, (Ptr)picture_buffer_desc_init_data_ptr);

    return SVT_ErrorNone;
}

SvtErrorType svt_tpl_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr) {
    TplReferenceObject* obj;

    *object_dbl_ptr = NULL;
    SVT_NEW(obj, svt_tpl_reference_object_ctor, object_init_data_ptr);
    *object_dbl_ptr = obj;

    return SVT_ErrorNone;
}

/************************************************
* Release Pa Reference Objects
** Check if reference pictures are needed
** release them when appropriate
************************************************/
void svt_aom_release_pa_reference_objects(SequenceControlSet* scs, PictureParentControlSet* pcs) {
    (void)scs;
    // The scaled copies of the references go first: their objects may be recycled once released
    svt_aom_release_scaled_source_refs(pcs);
    // PA Reference Pictures
    if (pcs->slice_type != I_SLICE) {
        // Release the PA reference Pictures from both lists
        for (int ref = 0; ref < pcs->av2_cm->ref_frames_info.num_total_refs; ref++) {
            if (pcs->ref_pa_pic_ptr_array[ref] != NULL) {
                svt_release_object(pcs->ref_pa_pic_ptr_array[ref]);
                if (pcs->ref_y8b_array[ref]) {
                    //y8b  needs to get decremented at the same time of pa ref
                    svt_release_object(pcs->ref_y8b_array[ref]);
                }
            }
        }
    }

    if (pcs->pa_ref_pic_wrapper != NULL) {
        //assert((int32_t)pcs->pa_ref_pic_wrapper->live_count > 0);
        svt_release_object(pcs->pa_ref_pic_wrapper);

        if (pcs->y8b_wrapper) {
            //y8b needs to get decremented at the same time of pa ref
            svt_release_object(pcs->y8b_wrapper);
        }
    }
    // Mark that the PCS released PA references
    pcs->reference_released = 1;
    return;
}
