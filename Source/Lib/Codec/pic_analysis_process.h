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

#ifndef pic_analysis_process_h
#define pic_analysis_process_h

#include "definitions.h"

#include "pcs.h"
#include "sequence_control_set.h"

/***************************************
 * Extern Function Declaration
 ***************************************/
SvtErrorType svt_aom_picture_analysis_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                   int index);

SvtErrorType svt_aom_picture_analysis_kernel_iter(void* context);
void*        svt_aom_picture_analysis_kernel(void* input_ptr);

void svt_aom_downsample_filtering_input_picture(PictureParentControlSet* pcs, PictureBufferDesc* input_padded_pic,
                                                PictureBufferDesc* quarter_picture_ptr,
                                                PictureBufferDesc* sixteenth_picture_ptr);

void svt_aom_pad_input_pictures(SequenceControlSet* scs, PictureBufferDesc* input_pic);
void svt_aom_pad_input_picture_borders(SequenceControlSet* scs, PictureBufferDesc* input_pic);
void svt_aom_pad_picture_right_bottom(PictureBufferDesc* input_pic, uint32_t pad_right, uint32_t pad_bottom,
                                      bool is16_bit_input);

#endif // pic_analysis_process_h
