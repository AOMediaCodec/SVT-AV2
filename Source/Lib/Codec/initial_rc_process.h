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

#ifndef initial_rc_process_h
#define initial_rc_process_h

#include "definitions.h"
#include "sys_resource_manager.h"
#include "rc_process.h"

typedef struct LadQueue LadQueue;

typedef struct InitialRateControlContext {
    Fifo*          motion_estimation_results_input_fifo_ptr;
    Fifo*          initialrate_control_results_output_fifo_ptr;
    LadQueue*      lad_queue;
    ObjectWrapper* applied_input_wrapper;
} InitialRateControlContext;

/***************************************
 * Extern Function Declaration
 ***************************************/
SvtErrorType svt_aom_initial_rate_control_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                       uint32_t ppcs_count);

SvtErrorType svt_aom_initial_rate_control_kernel_iter(void* context);
void*        svt_aom_initial_rate_control_kernel(void* input_ptr);
#endif // initial_rc_process_h
