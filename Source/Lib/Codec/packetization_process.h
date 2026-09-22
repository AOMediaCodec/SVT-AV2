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

#ifndef packetization_process_h
#define packetization_process_h

#include "definitions.h"
#ifdef __cplusplus
extern "C" {
#endif

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_packetization_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                int rate_control_index, int demux_index);

SvtErrorType svt_aom_packetization_kernel_iter(void* context);
void*        svt_aom_packetization_kernel(void* input_ptr);
// Release the pd_dpb and ref_pic_list at the end of the sequence
void release_references_eos(SequenceControlSet* scs);
#ifdef __cplusplus
}
#endif
#endif // packetization_process_h
