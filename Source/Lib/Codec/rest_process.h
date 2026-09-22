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

#ifndef rest_process_h
#define rest_process_h

#include "definitions.h"

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_rest_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                       int demux_index);

SvtErrorType svt_aom_rest_kernel_iter(void* context);
void*        svt_aom_rest_kernel(void* input_ptr);

struct PictureControlSet;
struct SequenceControlSet;
struct Fifo;
struct ObjectWrapper;
SvtErrorType svt_aom_recon_output(struct PictureControlSet* pcs, struct SequenceControlSet* scs,
                                  struct ObjectWrapper* output_recon_wrapper);
SvtErrorType svt_av2_publish_reconstruction(struct PictureControlSet* pcs, struct Fifo* picture_demux_fifo,
                                            struct ObjectWrapper* output_recon_wrapper,
                                            struct ObjectWrapper* picture_demux_wrapper);

#endif
