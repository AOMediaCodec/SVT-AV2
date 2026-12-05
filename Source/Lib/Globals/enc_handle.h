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

#ifndef enc_handle_h
#define enc_handle_h

#include "definitions.h"
#include "svt_av2_enc.h"
#include "pic_buffer_desc.h"
#include "sys_resource_manager.h"
#if CONFIG_SINGLE_THREAD_KERNEL
#include "kernel_dispatch.h"
#endif
#include "sequence_control_set.h"
#include "object.h"

struct _ThreadContext {
    Dctor dctor;
    Ptr   priv;
};

/**************************************
 * Component Private Data
 **************************************/
struct _EncHandle {
    Dctor dctor;
    bool  single_thread;
#if CONFIG_SINGLE_THREAD_KERNEL
    SvtKernelDispatcher kernel_dispatcher;
#endif
    // Full Results Count
    uint32_t scs_pool_total_count;

    // Config Set Pool & Active Array
    SystemResource*             scs_pool_ptr;
    SequenceControlSetInstance* scs_instance;

    // Full Results
    SystemResource* picture_control_set_pool_ptr;

    SystemResource* enc_dec_pool_ptr;

    //ParentControlSet
    SystemResource* picture_parent_control_set_pool_ptr;
    SystemResource* me_pool_ptr;
    // Picture Buffers
    SystemResource* reference_picture_pool_ptr;
    SystemResource* tpl_reference_picture_pool_ptr;
    SystemResource* pa_reference_picture_pool_ptr;

    // Overlay input picture
    SystemResource* overlay_input_picture_pool_ptr;

    // Thread Handles
    Handle  resource_coordination_thread_handle;
    Handle* picture_analysis_thread_handle_array;
    Handle  picture_decision_thread_handle;
    Handle* motion_estimation_thread_handle_array;
    Handle  initial_rate_control_thread_handle;
    Handle* source_based_operations_thread_handle_array;
    Handle* tpl_disp_thread_handle_array;
    Handle  picture_manager_thread_handle;
    Handle  rate_control_thread_handle;
    Handle* mode_decision_configuration_thread_handle_array;
    Handle* enc_dec_thread_handle_array;
    Handle* entropy_coding_thread_handle_array;
    Handle* dlf_thread_handle_array;
    Handle* cdef_thread_handle_array;
    Handle* rest_thread_handle_array;

    Handle packetization_thread_handle;

    // Contexts
    ThreadContext*  resource_coordination_context_ptr;
    ThreadContext** picture_analysis_context_ptr_array;
    ThreadContext*  picture_decision_context_ptr;
    ThreadContext** motion_estimation_context_ptr_array;
    ThreadContext*  initial_rate_control_context_ptr;
    ThreadContext** source_based_operations_context_ptr_array;
    ThreadContext** tpl_disp_context_ptr_array;
    ThreadContext*  picture_manager_context_ptr;
    ThreadContext*  rate_control_context_ptr;
    ThreadContext** mode_decision_configuration_context_ptr_array;
    ThreadContext** enc_dec_context_ptr_array;
    ThreadContext** entropy_coding_context_ptr_array;
    ThreadContext** dlf_context_ptr_array;
    ThreadContext** cdef_context_ptr_array;
    ThreadContext** rest_context_ptr_array;
    ThreadContext*  packetization_context_ptr;

    // System Resource Managers
    SystemResource* input_buffer_resource_ptr;
    SystemResource* input_y8b_buffer_resource_ptr;
    SystemResource* input_cmd_resource_ptr;
    SystemResource* output_stream_buffer_resource_ptr;
    SystemResource* output_recon_buffer_resource_ptr;
    SystemResource* resource_coordination_results_resource_ptr;
    SystemResource* picture_analysis_results_resource_ptr;
    SystemResource* picture_decision_results_resource_ptr;
    SystemResource* motion_estimation_results_resource_ptr;
    SystemResource* initial_rate_control_results_resource_ptr;
    SystemResource* picture_demux_results_resource_ptr;
    SystemResource* tpl_disp_res_srm;
    SystemResource* rate_control_tasks_resource_ptr;
    SystemResource* rate_control_results_resource_ptr;
    SystemResource* enc_dec_tasks_resource_ptr;
    SystemResource* enc_dec_results_resource_ptr;
    SystemResource* entropy_coding_results_resource_ptr;
    SystemResource* dlf_results_resource_ptr;
    SystemResource* cdef_results_resource_ptr;
    SystemResource* rest_results_resource_ptr;

    // Callbacks
    Callback* app_callback_ptr;

    Fifo* input_buffer_producer_fifo_ptr;
    Fifo* input_cmd_producer_fifo_ptr;
    Fifo* input_y8b_buffer_producer_fifo_ptr;
    Fifo* output_stream_buffer_consumer_fifo_ptr;
    Fifo* output_recon_buffer_consumer_fifo_ptr;

    bool eos_received; // used to signal we received the EOS from the app
    bool eos_sent; // used to signal we sent the EOS to the app
    bool frame_received; // used to signal we received any frame from the app
    bool is_prev_valid; // whether the previous input is valid or not
    bool initialized; // svt_av2_enc_init() succeeded: the pipeline is built
    bool deinitialized; // svt_av2_enc_deinit() was called: the pipeline is shut down
    // number of pictures received from the app and posted to the encoder, EOS excluded
    uint64_t pictures_received;
};

void set_segments_numbers(SequenceControlSet* scs);
#endif // enc_handle_h
