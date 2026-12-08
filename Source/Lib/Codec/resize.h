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

#ifndef resize_h
#define resize_h

#include "definitions.h"
#include "pic_buffer_desc.h"
#include "inter_prediction.h"
#include "sequence_control_set.h"
#include "resize_util.h"
#include "reference_object.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const int16_t      svt_aom_av1_down2_symeven_half_filter[4];
extern const int16_t      av1_down2_symodd_half_filter[4];
extern const InterpKernel svt_aom_av1_filteredinterp_filters500[(1 << RS_SUBPEL_BITS)];
extern const InterpKernel svt_aom_av1_filteredinterp_filters625[(1 << RS_SUBPEL_BITS)];
extern const InterpKernel svt_aom_av1_filteredinterp_filters750[(1 << RS_SUBPEL_BITS)];
extern const InterpKernel svt_aom_av1_filteredinterp_filters875[(1 << RS_SUBPEL_BITS)];

typedef struct {
    uint16_t encoding_width;
    uint16_t encoding_height;
} resize_params_type;

void scale_source_references(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureBufferDesc* input_pic);

void svt_aom_scale_rec_references(PictureControlSet* pcs, PictureBufferDesc* input_pic);

void svt_aom_release_scaled_source_refs(PictureParentControlSet* pcs);

void svt_aom_release_scaled_rec_refs(PictureControlSet* pcs);

void svt_aom_use_scaled_rec_refs_if_needed(PictureControlSet* pcs, PictureBufferDesc* input_pic,
                                           ReferenceObject* ref_obj, PictureBufferDesc** ref_pic, uint8_t hbd_md);

void svt_aom_use_scaled_source_refs_if_needed(PictureParentControlSet* pcs, PictureBufferDesc* input_pic,
                                              PaReferenceObject* ref_obj, PictureBufferDesc** ref_pic_ptr,
                                              PictureBufferDesc** quarter_ref_pic_ptr,
                                              PictureBufferDesc** sixteenth_ref_pic_ptr);

void scale_pcs_params(SequenceControlSet* scs, PictureParentControlSet* pcs, resize_params_type spr_params,
                      uint16_t coded_width, uint16_t coded_height);

// resize picture for reference scaling (scaling-ref)
void svt_aom_init_resize_picture(SequenceControlSet* scs, PictureParentControlSet* pcs);

void svt_aom_reset_resized_picture(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureBufferDesc* input_pic);

uint8_t svt_aom_get_denom_idx(uint8_t scale_denom);

SvtErrorType svt_aom_downscaled_source_buffer_desc_ctor(PictureBufferDesc** picture_ptr,
                                                        PictureBufferDesc*  picture_ptr_for_reference,
                                                        resize_params_type  spr_params);

SvtErrorType svt_aom_resize_frame(const PictureBufferDesc* src, PictureBufferDesc* dst, int bd, const int num_planes,
                                  const uint32_t ss_x, const uint32_t ss_y, uint8_t is_packed,
                                  uint32_t buffer_enable_mask, uint8_t is_2bcompress);
// avm_highbd_convolve8_c() on 8-bit samples, the convolution of AVM's resampling of the 8-bit search references
void svt_av2_convolve8_scaled_8bit(const uint8_t* src, ptrdiff_t src_stride, uint8_t* dst, ptrdiff_t dst_stride,
                                   const InterpKernel* filter, int x0_q4, int x_step_q4, int y0_q4, int y_step_q4,
                                   int w, int h);
// The resize of AVM's source downscale, with Lanczos filters (av2_resize_lanczos_and_extend_frame())
SvtErrorType svt_aom_resize_frame_lanczos(const PictureBufferDesc* src, PictureBufferDesc* dst, int bd,
                                          const int num_planes, const uint32_t ss_x, const uint32_t ss_y,
                                          uint8_t is_packed, uint8_t is_2bcompress);

#define filteredinterp_filters1000 svt_av2_resize_filter_normative

#ifdef __cplusplus
}
#endif
#endif // resize_h
