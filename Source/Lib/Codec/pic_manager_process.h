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

#ifndef pic_manager_process_h
#define pic_manager_process_h

#include "definitions.h"
#include "sys_resource_manager.h"
#include "object.h"
#ifdef __cplusplus
extern "C" {
#endif

/***************************************
 * Context
 ***************************************/
typedef struct PictureManagerContext {
    Dctor          dctor;
    Fifo*          picture_input_fifo_ptr;
    Fifo*          picture_manager_output_fifo_ptr;
    Fifo*          picture_control_set_fifo_ptr;
    Fifo*          recon_coef_fifo_ptr;
    ObjectWrapper* applied_input_wrapper;
    uint64_t       pmgr_dec_order;
    uint64_t       decode_order;
    uint64_t       consecutive_dec_order;

    uint64_t* started_pics_dec_order; // Heap storage array
    int       started_pics_dec_order_size; // Maximum heap capacity
    int       started_pics_dec_order_count; // Current number of elements in the heap
} PictureManagerContext;

/***************************************
 * Extern Function Declaration
 ***************************************/
SvtErrorType svt_aom_picture_manager_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                  int rate_control_index, uint32_t ppcs_count);

SvtErrorType svt_aom_picture_manager_kernel_iter(void* context);
void*        svt_aom_picture_manager_kernel(void* input_ptr);

#ifdef __cplusplus
}
#endif
#endif // pic_manager_process_h
