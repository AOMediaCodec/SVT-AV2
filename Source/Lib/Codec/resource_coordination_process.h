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

#ifndef resource_coordination_process_h
#define resource_coordination_process_h

#include "definitions.h"
#ifdef __cplusplus
extern "C" {
#endif
/***************************************
 * Extern Function Declaration
 ***************************************/
SvtErrorType svt_aom_resource_coordination_context_ctor(ThreadContext* thread_ctx, EncHandle* enc_handle_ptr);
bool         buffer_update_needed(SvtBufferHeaderType* input_buffer, struct SequenceControlSet* scs);

SvtErrorType svt_aom_resource_coordination_kernel_iter(void* context);
void*        svt_aom_resource_coordination_kernel(void* input_ptr);
#ifdef __cplusplus
}
#endif
#endif // resource_coordination_process_h
