/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2019, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>

#include "sys_resource_manager.h"
#include "definitions.h"
#include "svt_threads.h"
#if CONFIG_SINGLE_THREAD_KERNEL
#include "kernel_dispatch.h"
#endif
#if SRM_REPORT
#include "svt_log.h"
#endif
static void svt_fifo_dctor(Ptr p) {
    Fifo* obj = (Fifo*)p;
    SVT_DESTROY_SEMAPHORE(obj->counting_semaphore);
    SVT_DESTROY_MUTEX(obj->lockout_mutex);
}

/**************************************
 * svt_fifo_ctor
 **************************************/
static SvtErrorType svt_fifo_ctor(Fifo* fifoPtr, uint32_t initial_count, uint32_t max_count,
                                  ObjectWrapper* firstWrapperPtr, ObjectWrapper* lastWrapperPtr, MuxingQueue* queue_ptr,
                                  bool single_thread) {
    fifoPtr->dctor = svt_fifo_dctor;
#if CONFIG_SINGLE_THREAD_KERNEL
    if (!single_thread)
#endif
    {
        // Create Counting Semaphore
        SVT_CREATE_SEMAPHORE(fifoPtr->counting_semaphore, initial_count, max_count);

        // Create Buffer Pool Mutex
        SVT_CREATE_MUTEX(fifoPtr->lockout_mutex);
    }
    (void)single_thread;

    // Initialize Fifo First & Last ptrs
    fifoPtr->first_ptr = firstWrapperPtr;
    fifoPtr->last_ptr  = lastWrapperPtr;

    // Copy the Muxing Queue ptr this Fifo belongs to
    fifoPtr->queue_ptr = queue_ptr;

    return SVT_ErrorNone;
}

/**************************************
 * svt_fifo_push_back
 **************************************/
static SvtErrorType svt_fifo_push_back(Fifo* fifoPtr, ObjectWrapper* wrapper_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // If FIFO is empty
    if (fifoPtr->first_ptr == NULL) {
        fifoPtr->first_ptr = wrapper_ptr;
        fifoPtr->last_ptr  = wrapper_ptr;
    } else {
        fifoPtr->last_ptr->next_ptr = wrapper_ptr;
        fifoPtr->last_ptr           = wrapper_ptr;
    }

    fifoPtr->last_ptr->next_ptr = NULL;

    return return_error;
}

/**************************************
 * svt_fifo_pop_front
 **************************************/
static SvtErrorType svt_fifo_pop_front(Fifo* fifoPtr, ObjectWrapper** wrapper_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Set wrapper_ptr to head of BufferPool
    *wrapper_ptr = fifoPtr->first_ptr;

    // Update tail of BufferPool if the BufferPool is now empty
    fifoPtr->last_ptr = (fifoPtr->first_ptr == fifoPtr->last_ptr) ? NULL : fifoPtr->last_ptr;

    // Update head of BufferPool
    fifoPtr->first_ptr = fifoPtr->first_ptr->next_ptr;

    return return_error;
}

static SvtErrorType svt_fifo_shutdown(Fifo* fifo_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Acquire lockout Mutex
    svt_block_on_mutex(fifo_ptr->lockout_mutex);
    fifo_ptr->quit_signal = true;
    // Release Mutex
    svt_release_mutex(fifo_ptr->lockout_mutex);
    //Wake up the waiting process if any
    svt_post_semaphore(fifo_ptr->counting_semaphore);

    return return_error;
}

static void svt_circular_buffer_dctor(Ptr p) {
    CircularBuffer* obj = (CircularBuffer*)p;
    SVT_FREE(obj->array_ptr);
}

/**************************************
 * svt_circular_buffer_ctor
 **************************************/
static SvtErrorType svt_circular_buffer_ctor(CircularBuffer* bufferPtr, uint32_t buffer_total_count) {
    bufferPtr->dctor = svt_circular_buffer_dctor;

    bufferPtr->buffer_total_count = buffer_total_count;

    SVT_CALLOC(bufferPtr->array_ptr, bufferPtr->buffer_total_count, sizeof(Ptr));

    return SVT_ErrorNone;
}

/**************************************
 * svt_circular_buffer_empty_check
 **************************************/
static bool svt_circular_buffer_empty_check(CircularBuffer* bufferPtr) {
    return ((bufferPtr->head_index == bufferPtr->tail_index) && (bufferPtr->array_ptr[bufferPtr->head_index] == NULL))
        ? true
        : false;
}

/**************************************
 * svt_circular_buffer_pop_front
 **************************************/
static SvtErrorType svt_circular_buffer_pop_front(CircularBuffer* bufferPtr, Ptr* object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Copy the head of the buffer into the object_ptr
    *object_ptr                                 = bufferPtr->array_ptr[bufferPtr->head_index];
    bufferPtr->array_ptr[bufferPtr->head_index] = NULL;

    // Increment the head & check for rollover
    bufferPtr->head_index = (bufferPtr->head_index == bufferPtr->buffer_total_count - 1) ? 0
                                                                                         : bufferPtr->head_index + 1;

    // Decrement the Current Count
    --bufferPtr->current_count;

    return return_error;
}

/**************************************
 * svt_circular_buffer_push_back
 **************************************/
static SvtErrorType svt_circular_buffer_push_back(CircularBuffer* bufferPtr, Ptr object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Copy the pointer into the array
    bufferPtr->array_ptr[bufferPtr->tail_index] = object_ptr;

    // Increment the tail & check for rollover
    bufferPtr->tail_index = (bufferPtr->tail_index == bufferPtr->buffer_total_count - 1) ? 0
                                                                                         : bufferPtr->tail_index + 1;

    // Increment the Current Count
    ++bufferPtr->current_count;

    return return_error;
}

/**************************************
 * svt_circular_buffer_push_front
 **************************************/
static SvtErrorType svt_circular_buffer_push_front(CircularBuffer* bufferPtr, Ptr object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Decrement the head_index
    bufferPtr->head_index = (bufferPtr->head_index == 0) ? bufferPtr->buffer_total_count - 1
                                                         : bufferPtr->head_index - 1;

    // Copy the pointer into the array
    bufferPtr->array_ptr[bufferPtr->head_index] = object_ptr;

    // Increment the Current Count
    ++bufferPtr->current_count;

    return return_error;
}

void svt_muxing_queue_dctor(Ptr p) {
    MuxingQueue* obj = (MuxingQueue*)p;
    SVT_DELETE_PTR_ARRAY(obj->process_fifo_ptr_array, obj->process_total_count);
    SVT_DELETE(obj->object_queue);
    SVT_DELETE(obj->process_queue);
    SVT_DESTROY_MUTEX(obj->lockout_mutex);
}

/**************************************
 * svt_muxing_queue_ctor
 **************************************/
static SvtErrorType svt_muxing_queue_ctor(MuxingQueue* queue_ptr, uint32_t object_total_count,
                                          uint32_t process_total_count, bool single_thread) {
    uint32_t     process_index;
    SvtErrorType return_error = SVT_ErrorNone;

    queue_ptr->dctor               = svt_muxing_queue_dctor;
    queue_ptr->process_total_count = process_total_count;

#if CONFIG_SINGLE_THREAD_KERNEL
    queue_ptr->single_thread_mode = single_thread;
    if (!single_thread)
#endif
    {
        // Lockout Mutex
        SVT_CREATE_MUTEX(queue_ptr->lockout_mutex);
    }
    (void)single_thread;

    // Construct Object Circular Buffer
    SVT_NEW(queue_ptr->object_queue, svt_circular_buffer_ctor, object_total_count);
    // Construct Process Circular Buffer
    SVT_NEW(queue_ptr->process_queue, svt_circular_buffer_ctor, queue_ptr->process_total_count);
    // Construct the Process Fifos
    SVT_ALLOC_PTR_ARRAY(queue_ptr->process_fifo_ptr_array, queue_ptr->process_total_count);

    for (process_index = 0; process_index < queue_ptr->process_total_count; ++process_index) {
        SVT_NEW(queue_ptr->process_fifo_ptr_array[process_index],
                svt_fifo_ctor,
                0,
                object_total_count,
                NULL,
                NULL,
                queue_ptr,
                single_thread);
    }

    return return_error;
}

/**************************************
 * svt_muxing_queue_assignation
 **************************************/
static SvtErrorType svt_muxing_queue_assignation(MuxingQueue* queue_ptr) {
    SvtErrorType   return_error = SVT_ErrorNone;
    Fifo*          process_fifo_ptr;
    ObjectWrapper* wrapper_ptr;

    // while loop
    while ((svt_circular_buffer_empty_check(queue_ptr->object_queue) == false) &&
           (svt_circular_buffer_empty_check(queue_ptr->process_queue) == false)) {
        // Get the next process
        svt_circular_buffer_pop_front(queue_ptr->process_queue, (void**)&process_fifo_ptr);

        // Get the next object
        svt_circular_buffer_pop_front(queue_ptr->object_queue, (void**)&wrapper_ptr);

        // Block on the Process Fifo's Mutex
        svt_block_on_mutex(process_fifo_ptr->lockout_mutex);

        // Put the object on the fifo
        svt_fifo_push_back(process_fifo_ptr, wrapper_ptr);

        // Release the Process Fifo's Mutex
        svt_release_mutex(process_fifo_ptr->lockout_mutex);

        // Post the semaphore
        svt_post_semaphore(process_fifo_ptr->counting_semaphore);
    }

    return return_error;
}

/**************************************
 * svt_muxing_queue_object_push_back
 **************************************/
static SvtErrorType svt_muxing_queue_object_push_back(MuxingQueue* queue_ptr, ObjectWrapper* object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    svt_circular_buffer_push_back(queue_ptr->object_queue, object_ptr);

    svt_muxing_queue_assignation(queue_ptr);

    return return_error;
}

/**************************************
* svt_muxing_queue_object_push_front
**************************************/
static SvtErrorType svt_muxing_queue_object_push_front(MuxingQueue* queue_ptr, ObjectWrapper* object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    svt_circular_buffer_push_front(queue_ptr->object_queue, object_ptr);

    svt_muxing_queue_assignation(queue_ptr);

    return return_error;
}

static Fifo* svt_muxing_queue_get_fifo(MuxingQueue* queue_ptr, uint32_t index) {
    assert(queue_ptr->process_fifo_ptr_array && (queue_ptr->process_total_count > index));
    return queue_ptr->process_fifo_ptr_array[index];
}

/*********************************************************************
 * svt_object_release_enable
 *   Enables the release_enable member of ObjectWrapper.  Used by
 *   certain objects (e.g. SequenceControlSet) to control whether
 *   EbObjectWrappers are allowed to be released or not.
 *
 *   resource_ptr
 *      pointer to the SystemResource that manages the ObjectWrapper.
 *      The emptyFifo's lockout_mutex is used to write protect the
 *      modification of the ObjectWrapper.
 *
 *   wrapper_ptr
 *      pointer to the ObjectWrapper to be modified.
 *********************************************************************/
SvtErrorType svt_object_release_enable(ObjectWrapper* wrapper_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (wrapper_ptr->system_resource_ptr->empty_queue->single_thread_mode) {
        wrapper_ptr->release_enable = true;
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    wrapper_ptr->release_enable = true;

    svt_release_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    return return_error;
}

/*********************************************************************
 * svt_object_release_disable
 *   Disables the release_enable member of ObjectWrapper.  Used by
 *   certain objects (e.g. SequenceControlSet) to control whether
 *   EbObjectWrappers are allowed to be released or not.
 *
 *   resource_ptr
 *      pointer to the SystemResource that manages the ObjectWrapper.
 *      The emptyFifo's lockout_mutex is used to write protect the
 *      modification of the ObjectWrapper.
 *
 *   wrapper_ptr
 *      pointer to the ObjectWrapper to be modified.
 *********************************************************************/
SvtErrorType svt_object_release_disable(ObjectWrapper* wrapper_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (wrapper_ptr->system_resource_ptr->empty_queue->single_thread_mode) {
        wrapper_ptr->release_enable = false;
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    wrapper_ptr->release_enable = false;

    svt_release_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    return return_error;
}

/*********************************************************************
 * svt_object_inc_live_count
 *   Increments the live_count member of ObjectWrapper.  Used by
 *   certain objects (e.g. SequenceControlSet) to count the number of active
 *   pointers of a ObjectWrapper in pipeline at any point in time.
 *
 *   resource_ptr
 *      pointer to the SystemResource that manages the ObjectWrapper.
 *      The emptyFifo's lockout_mutex is used to write protect the
 *      modification of the ObjectWrapper.
 *
 *   wrapper_ptr
 *      pointer to the ObjectWrapper to be modified.
 *********************************************************************/
SvtErrorType svt_object_inc_live_count(ObjectWrapper* wrapper_ptr, uint32_t increment_number) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (wrapper_ptr->system_resource_ptr->empty_queue->single_thread_mode) {
        svt_aom_assert_err(wrapper_ptr->live_count != SVT_ObjectWrapperReleasedValue,
                           "live_count should not be SVT_ObjectWrapperReleasedValue when inc");
        wrapper_ptr->live_count += increment_number;
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    svt_aom_assert_err(wrapper_ptr->live_count != SVT_ObjectWrapperReleasedValue,
                       "live_count should not be SVT_ObjectWrapperReleasedValue when inc");

    wrapper_ptr->live_count += increment_number;

    svt_release_mutex(wrapper_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    return return_error;
}

//ugly hack
typedef struct DctorAble {
    Dctor dctor;
} DctorAble;

void svt_object_wrapper_dctor(Ptr p) {
    ObjectWrapper* wrapper = (ObjectWrapper*)p;
    if (wrapper->object_destroyer) {
        //customized destroyer
        if (wrapper->object_ptr) {
            wrapper->object_destroyer(wrapper->object_ptr);
        }
    } else {
        //hack....
        DctorAble* obj = (DctorAble*)wrapper->object_ptr;
        SVT_DELETE(obj);
    }
}

static SvtErrorType svt_object_wrapper_ctor(ObjectWrapper* wrapper, SystemResource* resource, Creator object_creator,
                                            Ptr object_init_data_ptr, Dctor object_destroyer) {
    SvtErrorType ret;

    wrapper->dctor               = svt_object_wrapper_dctor;
    wrapper->release_enable      = true;
    wrapper->system_resource_ptr = resource;
    wrapper->object_destroyer    = object_destroyer;
    ret                          = object_creator(&wrapper->object_ptr, object_init_data_ptr);
    if (ret != SVT_ErrorNone) {
        return ret;
    }
    return SVT_ErrorNone;
}

static void svt_system_resource_dctor(Ptr p) {
    SystemResource* obj = (SystemResource*)p;
    SVT_DELETE(obj->full_queue);
    SVT_DELETE(obj->empty_queue);
    SVT_DELETE_PTR_ARRAY(obj->wrapper_ptr_pool, obj->object_total_count);
}

/*********************************************************************
 * svt_system_resource_ctor
 *   Constructor for SystemResource.  Fully constructs all members
 *   of SystemResource including the object with the passed
 *   object_ctor function.
 *
 *   resource_ptr
 *     pointer that will contain the SystemResource to be constructed.
 *
 *   object_total_count
 *     Number of objects to be managed by the SystemResource.
 *
 *   object_ctor
 *     Function pointer to the constructor of the object managed by
 *     SystemResource referenced by resource_ptr. No object level
 *     construction is performed if object_ctor is NULL.
 *
 *   object_init_data_ptr

 *     pointer to data block to be used during the construction of
 *     the object. object_init_data_ptr is passed to object_ctor when
 *     object_ctor is called.
 *   object_destroyer
 *     object destroyer, will call dctor if this is null
 *********************************************************************/
SvtErrorType svt_system_resource_ctor(SystemResource* resource_ptr, uint32_t object_total_count,
                                      uint32_t producer_process_total_count, uint32_t consumer_process_total_count,
                                      Creator object_creator, Ptr object_init_data_ptr, Dctor object_destroyer,
                                      bool single_thread) {
#if CONFIG_SINGLE_THREAD_KERNEL
    if (single_thread && consumer_process_total_count > 1) {
        return SVT_ErrorBadParameter;
    }
#endif

    uint32_t     wrapper_index;
    SvtErrorType return_error = SVT_ErrorNone;
    resource_ptr->dctor       = svt_system_resource_dctor;

    resource_ptr->object_total_count = object_total_count;

    // Allocate array for wrapper pointers
    SVT_ALLOC_PTR_ARRAY(resource_ptr->wrapper_ptr_pool, resource_ptr->object_total_count);

    // Initialize each wrapper
    for (wrapper_index = 0; wrapper_index < resource_ptr->object_total_count; ++wrapper_index) {
        SVT_NEW(resource_ptr->wrapper_ptr_pool[wrapper_index],
                svt_object_wrapper_ctor,
                resource_ptr,
                object_creator,
                object_init_data_ptr,
                object_destroyer);

#if SRM_REPORT
        resource_ptr->wrapper_ptr_pool[wrapper_index]->pic_number = 99999999;
#endif
    }

    // Initialize the Empty Queue
    SVT_NEW(resource_ptr->empty_queue,
            svt_muxing_queue_ctor,
            resource_ptr->object_total_count,
            producer_process_total_count,
            single_thread);
    // Fill the Empty Fifo with every ObjectWrapper
    for (wrapper_index = 0; wrapper_index < resource_ptr->object_total_count; ++wrapper_index) {
        svt_muxing_queue_object_push_back(resource_ptr->empty_queue, resource_ptr->wrapper_ptr_pool[wrapper_index]);
    }
#if SRM_REPORT
    //at init time, the SRM is full
    resource_ptr->empty_queue->curr_count = resource_ptr->object_total_count;
    resource_ptr->empty_queue->log        = 0;
#endif
    // Initialize the Full Queue
    if (consumer_process_total_count) {
        SVT_NEW(resource_ptr->full_queue,
                svt_muxing_queue_ctor,
                resource_ptr->object_total_count,
                consumer_process_total_count,
                single_thread);
    } else {
        resource_ptr->full_queue = NULL;
    }

    return return_error;
}

Fifo* svt_system_resource_get_producer_fifo(const SystemResource* resource_ptr, uint32_t index) {
    return svt_muxing_queue_get_fifo(resource_ptr->empty_queue, index);
}

Fifo* svt_system_resource_get_consumer_fifo(const SystemResource* resource_ptr, uint32_t index) {
    return svt_muxing_queue_get_fifo(resource_ptr->full_queue, index);
}

SvtErrorType svt_shutdown_process(const SystemResource* resource_ptr) {
    //not fully constructed
    if (!resource_ptr || !resource_ptr->full_queue) {
        return SVT_ErrorNone;
    }

    //notify all consumers we are shutting down
    for (unsigned int i = 0; i < resource_ptr->full_queue->process_total_count; i++) {
        Fifo* fifo_ptr = svt_system_resource_get_consumer_fifo(resource_ptr, i);
#if CONFIG_SINGLE_THREAD_KERNEL
        if (resource_ptr->full_queue->single_thread_mode) {
            fifo_ptr->quit_signal = true;
        } else
#endif
        {
            svt_fifo_shutdown(fifo_ptr);
        }
    }
    return SVT_ErrorNone;
}

/*********************************************************************
 * EbSystemResourceReleaseProcess
 *********************************************************************/
static SvtErrorType svt_release_process(Fifo* process_fifo_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    svt_block_on_mutex(process_fifo_ptr->queue_ptr->lockout_mutex);

    svt_circular_buffer_push_front(process_fifo_ptr->queue_ptr->process_queue, process_fifo_ptr);

    svt_muxing_queue_assignation(process_fifo_ptr->queue_ptr);

    svt_release_mutex(process_fifo_ptr->queue_ptr->lockout_mutex);

    return return_error;
}

/*********************************************************************
 * EbSystemResourcePostObject
 *   Queues a full ObjectWrapper to the SystemResource. This
 *   function posts the SystemResource fullFifo counting_semaphore.
 *   This function is write protected by the SystemResource fullFifo
 *   lockout_mutex.
 *
 *   resource_ptr
 *      pointer to the SystemResource that the ObjectWrapper is
 *      posted to.
 *
 *   wrapper_ptr
 *      pointer to ObjectWrapper to be posted.
 *********************************************************************/
SvtErrorType svt_post_full_object(ObjectWrapper* object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (object_ptr->system_resource_ptr->full_queue->single_thread_mode) {
        MuxingQueue* full_queue = object_ptr->system_resource_ptr->full_queue;
        if (full_queue->process_total_count != 1) {
            return SVT_ErrorBadParameter;
        }
        assert(full_queue->process_total_count == 1);
        svt_fifo_push_back(full_queue->process_fifo_ptr_array[0], object_ptr);
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(object_ptr->system_resource_ptr->full_queue->lockout_mutex);

    svt_muxing_queue_object_push_back(object_ptr->system_resource_ptr->full_queue, object_ptr);

    svt_release_mutex(object_ptr->system_resource_ptr->full_queue->lockout_mutex);

    return return_error;
}

/*********************************************************************
 * EbSystemResourceReleaseObject
 *   Queues an empty ObjectWrapper to the SystemResource. This
 *   function posts the SystemResource emptyFifo counting_semaphore.
 *   This function is write protected by the SystemResource emptyFifo
 *   lockout_mutex.
 *
 *   object_ptr
 *      pointer to ObjectWrapper to be released.
 *********************************************************************/
SvtErrorType svt_release_object(ObjectWrapper* object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (object_ptr->system_resource_ptr->empty_queue->single_thread_mode) {
        svt_aom_assert_err(object_ptr->live_count != SVT_ObjectWrapperReleasedValue,
                           "live_count should not be SVT_ObjectWrapperReleasedValue when release");
        object_ptr->live_count = (object_ptr->live_count == 0) ? object_ptr->live_count : object_ptr->live_count - 1;
        if (object_ptr->release_enable && object_ptr->live_count == 0) {
            object_ptr->live_count = SVT_ObjectWrapperReleasedValue;
            svt_circular_buffer_push_front(object_ptr->system_resource_ptr->empty_queue->object_queue, object_ptr);
#if SRM_REPORT
            object_ptr->pic_number = 99999999;
            object_ptr->system_resource_ptr->empty_queue->curr_count++;
#endif
        }
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(object_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    svt_aom_assert_err(object_ptr->live_count != SVT_ObjectWrapperReleasedValue,
                       "live_count should not be SVT_ObjectWrapperReleasedValue when release");

    // Decrement live_count
    object_ptr->live_count = (object_ptr->live_count == 0) ? object_ptr->live_count : object_ptr->live_count - 1;

    if ((object_ptr->release_enable == true) && (object_ptr->live_count == 0)) {
        // Set live_count to SVT_ObjectWrapperReleasedValue
        object_ptr->live_count = SVT_ObjectWrapperReleasedValue;

        svt_muxing_queue_object_push_front(object_ptr->system_resource_ptr->empty_queue, object_ptr);
#if SRM_REPORT
        object_ptr->pic_number = 99999999;
        //increment the fullness
        object_ptr->system_resource_ptr->empty_queue->curr_count++;
        if (object_ptr->system_resource_ptr->empty_queue->log) {
            SVT_LOG("SRM fullness+: %i/%i\n",
                    object_ptr->system_resource_ptr->empty_queue->curr_count,
                    object_ptr->system_resource_ptr->object_total_count);
        }
#endif
    }

    svt_release_mutex(object_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    return return_error;
}

SvtErrorType svt_release_dual_object(ObjectWrapper* object_ptr, ObjectWrapper* sec_object_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (object_ptr->system_resource_ptr->empty_queue->single_thread_mode) {
        object_ptr->live_count = (object_ptr->live_count == 0) ? object_ptr->live_count : object_ptr->live_count - 1;
        if (object_ptr->release_enable && object_ptr->live_count == 0) {
            svt_release_object(sec_object_ptr);
            object_ptr->live_count = SVT_ObjectWrapperReleasedValue;
            svt_circular_buffer_push_front(object_ptr->system_resource_ptr->empty_queue->object_queue, object_ptr);
#if SRM_REPORT
            object_ptr->pic_number = 99999999;
            object_ptr->system_resource_ptr->empty_queue->curr_count++;
#endif
        }
        return SVT_ErrorNone;
    }
#endif

    svt_block_on_mutex(object_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    // Decrement live_count
    object_ptr->live_count = (object_ptr->live_count == 0) ? object_ptr->live_count : object_ptr->live_count - 1;

    if ((object_ptr->release_enable == true) && (object_ptr->live_count == 0)) {
        //release the second object
        svt_release_object(sec_object_ptr);

        // Set live_count to SVT_ObjectWrapperReleasedValue
        object_ptr->live_count = SVT_ObjectWrapperReleasedValue;

        svt_muxing_queue_object_push_front(object_ptr->system_resource_ptr->empty_queue, object_ptr);

#if SRM_REPORT

        if (object_ptr->system_resource_ptr->empty_queue->log) {
            SVT_LOG("SRM RELEASE: %lld\n", object_ptr->pic_number);
        }

        object_ptr->pic_number = 99999999;
        //increment the fullness
        object_ptr->system_resource_ptr->empty_queue->curr_count++;
        //  if (object_ptr->system_resource_ptr->empty_queue->log)
        //      SVT_LOG("SRM fullness+: %i/%i\n", object_ptr->system_resource_ptr->empty_queue->curr_count, object_ptr->system_resource_ptr->object_total_count);
#endif
    }

    svt_release_mutex(object_ptr->system_resource_ptr->empty_queue->lockout_mutex);

    return return_error;
}
#if SRM_REPORT
/*
  dump pictures occuping the SRM
*/
SvtErrorType dump_srm_content(SystemResource* resource_ptr, uint8_t log) {
    SvtErrorType return_error = SVT_ErrorNone;
    if (log) {
        SVT_LOG("SRM content:\n\n");
        for (uint32_t wrapper_index = 0; wrapper_index < resource_ptr->object_total_count; ++wrapper_index) {
            SVT_LOG("%lld ", resource_ptr->wrapper_ptr_pool[wrapper_index]->pic_number);
        }
    }
    return return_error;
}
#endif
/*********************************************************************
 * EbSystemResourceGetEmptyObject
 *   Dequeues an empty ObjectWrapper from the SystemResource.  This
 *   function blocks on the SystemResource emptyFifo counting_semaphore.
 *   This function is write protected by the SystemResource emptyFifo
 *   lockout_mutex.
 *
 *   resource_ptr
 *      pointer to the SystemResource that provides the empty
 *      ObjectWrapper.
 *
 *   wrapper_dbl_ptr
 *      Double pointer used to pass the pointer to the empty
 *      ObjectWrapper pointer.
 *********************************************************************/
SvtErrorType svt_get_empty_object(Fifo* empty_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (empty_fifo_ptr->queue_ptr->single_thread_mode) {
        *wrapper_dbl_ptr = NULL;
        if (svt_circular_buffer_empty_check(empty_fifo_ptr->queue_ptr->object_queue)) {
            SvtKernelDispatcher* dispatcher = empty_fifo_ptr->queue_ptr->dispatcher;
            if (dispatcher) {
                const SvtErrorType status = svt_kernel_dispatcher_run(dispatcher);
                if (status != SVT_ErrorNone) {
                    return status;
                }
            }
            if (svt_circular_buffer_empty_check(empty_fifo_ptr->queue_ptr->object_queue)) {
                return SVT_ErrorInsufficientResources;
            }
        }

        svt_circular_buffer_pop_front(empty_fifo_ptr->queue_ptr->object_queue, (void**)wrapper_dbl_ptr);
#if SRM_REPORT
        empty_fifo_ptr->queue_ptr->curr_count--;
#endif
        svt_aom_assert_err(
            (*wrapper_dbl_ptr)->live_count == 0 || (*wrapper_dbl_ptr)->live_count == SVT_ObjectWrapperReleasedValue,
            "live_count should be 0 or SVT_ObjectWrapperReleasedValue when get");
        (*wrapper_dbl_ptr)->live_count     = 0;
        (*wrapper_dbl_ptr)->release_enable = true;
        return SVT_ErrorNone;
    }
#endif

    // Queue the Fifo requesting the empty fifo
    svt_release_process(empty_fifo_ptr);

    // Block on the counting Semaphore until an empty buffer is available
    svt_block_on_semaphore(empty_fifo_ptr->counting_semaphore);

    // Acquire lockout Mutex
    svt_block_on_mutex(empty_fifo_ptr->lockout_mutex);

    // Get the empty object
    svt_fifo_pop_front(empty_fifo_ptr, wrapper_dbl_ptr);

#if SRM_REPORT
    //decrement the fullness
    empty_fifo_ptr->queue_ptr->curr_count--;
    if (empty_fifo_ptr->queue_ptr->log) {
        printf("SRM fullness-: %i/%i\n",
               empty_fifo_ptr->queue_ptr->curr_count,
               (*wrapper_dbl_ptr)->system_resource_ptr->object_total_count);
    }
#endif

    svt_aom_assert_err(
        (*wrapper_dbl_ptr)->live_count == 0 || (*wrapper_dbl_ptr)->live_count == SVT_ObjectWrapperReleasedValue,
        "live_count should be 0 or SVT_ObjectWrapperReleasedValue when get");

    // Reset the wrapper's live_count
    (*wrapper_dbl_ptr)->live_count = 0;

    // Object release enable
    (*wrapper_dbl_ptr)->release_enable = true;

    // Release Mutex
    svt_release_mutex(empty_fifo_ptr->lockout_mutex);

    return return_error;
}

/*********************************************************************
 * EbSystemResourceGetFullObject
 *   Dequeues an full ObjectWrapper from the SystemResource. This
 *   function blocks on the SystemResource fullFifo counting_semaphore.
 *   This function is write protected by the SystemResource fullFifo
 *   lockout_mutex.
 *
 *   resource_ptr
 *      pointer to the SystemResource that provides the full
 *      ObjectWrapper.
 *
 *   wrapper_dbl_ptr
 *      Double pointer used to pass the pointer to the full
 *      ObjectWrapper pointer.
 *********************************************************************/
SvtErrorType svt_get_full_object(Fifo* full_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

#if CONFIG_SINGLE_THREAD_KERNEL
    if (full_fifo_ptr->queue_ptr->single_thread_mode) {
        *wrapper_dbl_ptr = NULL;
        if (full_fifo_ptr->quit_signal) {
            return SVT_NoErrorFifoShutdown;
        }
        if (!svt_fifo_has_items_st(full_fifo_ptr)) {
            return SVT_ErrorInsufficientResources;
        }
        return svt_fifo_pop_front(full_fifo_ptr, wrapper_dbl_ptr);
    }
#endif

    // Queue the Fifo requesting the full fifo
    svt_release_process(full_fifo_ptr);

    // Block on the counting Semaphore until an empty buffer is available
    svt_block_on_semaphore(full_fifo_ptr->counting_semaphore);

    // Acquire lockout Mutex
    svt_block_on_mutex(full_fifo_ptr->lockout_mutex);

    if (!full_fifo_ptr->quit_signal) {
        svt_fifo_pop_front(full_fifo_ptr, wrapper_dbl_ptr);
    } else {
        *wrapper_dbl_ptr = NULL;
        return_error     = SVT_NoErrorFifoShutdown;
    }

    // Release Mutex
    svt_release_mutex(full_fifo_ptr->lockout_mutex);

    return return_error;
}

/**************************************
* svt_fifo_pop_front
**************************************/
static bool svt_fifo_peak_front(Fifo* fifoPtr) {
    // Set wrapper_ptr to head of BufferPool
    if (fifoPtr->first_ptr == NULL) {
        return true;
    } else {
        return false;
    }
}

SvtErrorType svt_get_full_object_non_blocking(Fifo* full_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;
#if CONFIG_SINGLE_THREAD_KERNEL
    if (full_fifo_ptr->queue_ptr->single_thread_mode) {
        *wrapper_dbl_ptr = NULL;
        if (!full_fifo_ptr->quit_signal && svt_fifo_has_items_st(full_fifo_ptr)) {
            svt_fifo_pop_front(full_fifo_ptr, wrapper_dbl_ptr);
        }
        return SVT_ErrorNone;
    }
#endif
    bool fifo_empty;
    // Queue the Fifo requesting the full fifo
    svt_release_process(full_fifo_ptr);

    // Acquire lockout Mutex
    svt_block_on_mutex(full_fifo_ptr->lockout_mutex);

    //if the fifo is shutting down, we will not give any buffer to caller
    if (!full_fifo_ptr->quit_signal) {
        fifo_empty = svt_fifo_peak_front(full_fifo_ptr);
    } else {
        fifo_empty = true;
    }

    // Release Mutex
    svt_release_mutex(full_fifo_ptr->lockout_mutex);

    if (fifo_empty == false) {
        svt_get_full_object(full_fifo_ptr, wrapper_dbl_ptr);
    } else {
        *wrapper_dbl_ptr = NULL;
    }

    return return_error;
}

SvtErrorType svt_handle_input_backpressure(Fifo* input_fifo_ptr, ObjectWrapper* input_wrapper_ptr,
                                           SvtErrorType output_status) {
#if CONFIG_SINGLE_THREAD_KERNEL
    if (output_status == SVT_ErrorInsufficientResources && input_fifo_ptr && input_fifo_ptr->queue_ptr &&
        input_fifo_ptr->queue_ptr->single_thread_mode) {
        const SvtErrorType retry_status = svt_fifo_push_front_st(input_fifo_ptr, input_wrapper_ptr);
        if (retry_status == SVT_ErrorNone) {
            return output_status;
        }
        output_status = retry_status;
    }
#else
    (void)input_fifo_ptr;
#endif

    const SvtErrorType release_status = svt_release_object(input_wrapper_ptr);
    return release_status == SVT_ErrorNone ? output_status : release_status;
}

#if CONFIG_SINGLE_THREAD_KERNEL
bool svt_fifo_has_items_st(const Fifo* fifo_ptr) {
    return fifo_ptr->first_ptr != NULL || fifo_ptr->quit_signal;
}

SvtErrorType svt_fifo_push_front_st(Fifo* fifo_ptr, ObjectWrapper* wrapper_ptr) {
    if (!fifo_ptr || !wrapper_ptr || !fifo_ptr->queue_ptr || !fifo_ptr->queue_ptr->single_thread_mode) {
        return SVT_ErrorBadParameter;
    }
    if (fifo_ptr->quit_signal) {
        return SVT_NoErrorFifoShutdown;
    }
    if (!fifo_ptr->first_ptr) {
        fifo_ptr->last_ptr = wrapper_ptr;
    }
    wrapper_ptr->next_ptr = fifo_ptr->first_ptr;
    fifo_ptr->first_ptr   = wrapper_ptr;
    return SVT_ErrorNone;
}

static bool svt_circular_buffer_is_pristine(const CircularBuffer* buffer_ptr, uint32_t expected_count,
                                            bool expect_objects) {
    if (!buffer_ptr || buffer_ptr->current_count != expected_count ||
        (buffer_ptr->buffer_total_count && !buffer_ptr->array_ptr)) {
        return false;
    }
    for (uint32_t index = 0; index < buffer_ptr->buffer_total_count; ++index) {
        if ((buffer_ptr->array_ptr[index] != NULL) != expect_objects) {
            return false;
        }
    }
    return true;
}

static bool svt_muxing_queue_is_pristine_st(const MuxingQueue* queue_ptr, uint32_t object_total_count,
                                            bool is_empty_queue) {
    if (!queue_ptr || !queue_ptr->single_thread_mode || queue_ptr->dispatcher || queue_ptr->lockout_mutex ||
        !queue_ptr->object_queue || queue_ptr->object_queue->buffer_total_count != object_total_count ||
        !svt_circular_buffer_is_pristine(
            queue_ptr->object_queue, is_empty_queue ? object_total_count : 0, is_empty_queue) ||
        !queue_ptr->process_queue || queue_ptr->process_queue->buffer_total_count != queue_ptr->process_total_count ||
        !svt_circular_buffer_is_pristine(queue_ptr->process_queue, 0, false) ||
        (!is_empty_queue && queue_ptr->process_total_count != 1) ||
        (queue_ptr->process_total_count && !queue_ptr->process_fifo_ptr_array)) {
        return false;
    }

    for (uint32_t index = 0; index < queue_ptr->process_total_count; ++index) {
        const Fifo* fifo_ptr = queue_ptr->process_fifo_ptr_array[index];
        if (!fifo_ptr || fifo_ptr->queue_ptr != queue_ptr || fifo_ptr->counting_semaphore || fifo_ptr->lockout_mutex ||
            fifo_ptr->first_ptr || fifo_ptr->last_ptr || fifo_ptr->quit_signal) {
            return false;
        }
    }
    return true;
}

static bool svt_wrappers_are_pristine_st(const SystemResource* resource_ptr) {
    if (!resource_ptr->object_total_count || !resource_ptr->wrapper_ptr_pool) {
        return false;
    }
    for (uint32_t index = 0; index < resource_ptr->object_total_count; ++index) {
        const ObjectWrapper* wrapper_ptr = resource_ptr->wrapper_ptr_pool[index];
        if (!wrapper_ptr || wrapper_ptr->system_resource_ptr != resource_ptr || !wrapper_ptr->release_enable ||
            wrapper_ptr->live_count != 0 || wrapper_ptr->next_ptr) {
            return false;
        }
    }
    return true;
}

SvtErrorType svt_system_resource_set_single_thread_mode(SystemResource* resource_ptr, SvtKernelDispatcher* dispatcher) {
    if (!resource_ptr || !dispatcher ||
        !svt_muxing_queue_is_pristine_st(resource_ptr->empty_queue, resource_ptr->object_total_count, true) ||
        (resource_ptr->full_queue &&
         !svt_muxing_queue_is_pristine_st(resource_ptr->full_queue, resource_ptr->object_total_count, false)) ||
        !svt_wrappers_are_pristine_st(resource_ptr)) {
        return SVT_ErrorBadParameter;
    }

    resource_ptr->empty_queue->dispatcher = dispatcher;
    if (resource_ptr->full_queue) {
        resource_ptr->full_queue->dispatcher = dispatcher;
    }
    return SVT_ErrorNone;
}
#endif
