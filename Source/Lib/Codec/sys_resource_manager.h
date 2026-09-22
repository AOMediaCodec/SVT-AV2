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

#ifndef sys_resource_manager_h
#define sys_resource_manager_h

#include "svt_av2_config_macros.h"
#include "object.h"
#ifdef __cplusplus
extern "C" {
#endif
/*********************************
     * Defines
     *********************************/
#define SVT_ObjectWrapperReleasedValue ~0u

/*********************************************************************
      * Object Wrapper
      *   Provides state information for each type of object in the
      *   encoder system (i.e. SequenceControlSet, PictureBufferDesc,
      *   ProcessResults, and GracefulDegradation)
      *********************************************************************/
typedef struct ObjectWrapper {
    Dctor dctor;

    Dctor object_destroyer;
    // object_ptr - pointer to the object being managed.
    void* object_ptr;

    // live_count - a count of the number of pictures actively being
    //   encoded in the pipeline at any given time.  Modification
    //   of this value by any process must be protected by a mutex.
    uint32_t live_count;

    // release_enable - a flag that enables the release of
    //   ObjectWrapper for reuse in the encoding of subsequent
    //   pictures in the encoder pipeline.
    bool release_enable;

    // system_resource_ptr - a pointer to the SystemResourceManager
    //   that the object belongs to.
    struct SystemResource* system_resource_ptr;

    // next_ptr - a pointer to a different ObjectWrapper.  Used
    //   only in the implemenation of a single-linked Fifo.
    struct ObjectWrapper* next_ptr;
#if SRM_REPORT
    uint64_t pic_number;
#endif
} ObjectWrapper;

/*********************************************************************
     * Fifo
     *   Defines a static (i.e. no dynamic memory allocation) single
     *   linked-list, constant time fifo implementation. The fifo uses
     *   the ObjectWrapper member next_ptr to create the linked-list.
     *   The Fifo also contains a counting_semaphore for OS thread-blocking
     *   and dynamic ObjectWrapper counting.
     *********************************************************************/
typedef struct Fifo {
    Dctor dctor;
    // counting_semaphore - used for OS thread-blocking & dynamically
    //   counting the number of EbObjectWrappers currently in the
    //   Fifo.
    Handle counting_semaphore;

    // lockout_mutex - used to prevent more than one thread from
    //   modifying Fifo simultaneously.
    Handle lockout_mutex;

    // first_ptr - pointer the the head of the Fifo
    ObjectWrapper* first_ptr;

    // last_ptr - pointer to the tail of the Fifo
    ObjectWrapper* last_ptr;

    // quit_signal - a flag that main thread sets to break out from kernels
    bool quit_signal;

    // queue_ptr - pointer to MuxingQueue that the Fifo is
    //   associated with.
    struct MuxingQueue* queue_ptr;
} Fifo;

/*********************************************************************
     * CircularBuffer
     *********************************************************************/
typedef struct CircularBuffer {
    Dctor    dctor;
    Ptr*     array_ptr;
    uint32_t head_index;
    uint32_t tail_index;
    uint32_t buffer_total_count;
    uint32_t current_count;
} CircularBuffer;

/*********************************************************************
     * MuxingQueue
     *********************************************************************/
typedef struct MuxingQueue {
    Dctor           dctor;
    Handle          lockout_mutex;
    CircularBuffer* object_queue;
    CircularBuffer* process_queue;
    uint32_t        process_total_count;
    Fifo**          process_fifo_ptr_array;
#if CONFIG_SINGLE_THREAD_KERNEL
    bool                        single_thread_mode;
    struct SvtKernelDispatcher* dispatcher;
#endif
#if SRM_REPORT
    uint32_t curr_count; //run time fullness
    uint8_t  log; //if set monitor out the queue size
#endif
} MuxingQueue;

/*********************************************************************
     * SystemResource
     *   Defines a complete solution for managing objects in the encoder
     *   system (i.e. SequenceControlSet, PictureBufferDesc, ProcessResults, and
     *   GracefulDegradation).  The object_total_count and wrapper_ptr_pool are
     *   only used to construct and destruct the SystemResource.  The
     *   fullFifo provides downstream pipeline data flow control.  The
     *   emptyFifo provides upstream pipeline backpressure flow control.
     *********************************************************************/
typedef struct SystemResource {
    Dctor dctor;
    // object_total_count - A count of the number of objects contained in the
    //   System Resoruce.
    uint32_t object_total_count;

    // wrapper_ptr_pool - An array of pointers to the EbObjectWrappers used
    //   to construct and destruct the SystemResource.
    ObjectWrapper** wrapper_ptr_pool;

    // The empty FIFO contains a queue of empty buffers
    MuxingQueue* empty_queue;

    // The full FIFO contains a queue of completed buffers
    MuxingQueue* full_queue;
} SystemResource;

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
SvtErrorType svt_object_release_enable(ObjectWrapper* wrapper_ptr);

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
SvtErrorType svt_object_release_disable(ObjectWrapper* wrapper_ptr);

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
     *
     *   increment_number
     *      The number to increment the live count by.
     *********************************************************************/
SvtErrorType svt_object_inc_live_count(ObjectWrapper* wrapper_ptr, uint32_t increment_number);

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
     *********************************************************************/
SvtErrorType svt_system_resource_ctor(SystemResource* resource_ptr, uint32_t object_total_count,
                                      uint32_t producer_process_total_count, uint32_t consumer_process_total_count,
                                      Creator object_ctor, Ptr object_init_data_ptr, Dctor object_destroyer,
                                      bool single_thread);

/*********************************************************************
     * svt_system_resource_get_producer_fifo
     *   get producer fifo
     *
     *   resource_ptr
     *     pointer to SystemResource
     *
     *   index
     *     index to the producer fifo
     */
Fifo* svt_system_resource_get_producer_fifo(const SystemResource* resource_ptr, uint32_t index);

/*********************************************************************
     * svt_system_resource_get_consumer_fifo
     *   get producer fifo
     *
     *   resource_ptr
     *     pointer to SystemResource
     *
     *   index
     *     index to the consumer fifo
     */
Fifo* svt_system_resource_get_consumer_fifo(const SystemResource* resource_ptr, uint32_t index);

/*********************************************************************
     * EbSystemResourceGetEmptyObject
     *   Dequeues an empty ObjectWrapper from the SystemResource.  The
     *   new ObjectWrapper will be populated with the contents of the
     *   wrapperCopyPtr if wrapperCopyPtr is not NULL. This function blocks
     *   on the SystemResource emptyFifo counting_semaphore. This function
     *   is write protected by the SystemResource emptyFifo lockout_mutex.
     *
     *   resource_ptr
     *      pointer to the SystemResource that provides the empty
     *      ObjectWrapper.
     *
     *   wrapper_dbl_ptr
     *      Double pointer used to pass the pointer to the empty
     *      ObjectWrapper pointer.
     *********************************************************************/
SvtErrorType svt_get_empty_object(Fifo* empty_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr);
#if SRM_REPORT
/*
  dump pictures occuping the SRM
*/
SvtErrorType dump_srm_content(SystemResource* resource_ptr, uint8_t log);
#endif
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
     *      pointer to ObjectWrapper to be posted. A legal call transfers
     *      ownership to the sole consumer and succeeds. BadParameter reports
     *      a violated LP1 one-consumer invariant; ownership is not recoverable
     *      after a successful post.
     *********************************************************************/
SvtErrorType svt_post_full_object(ObjectWrapper* object_ptr);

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
SvtErrorType svt_get_full_object(Fifo* full_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr);

SvtErrorType svt_get_full_object_non_blocking(Fifo* full_fifo_ptr, ObjectWrapper** wrapper_dbl_ptr);

/*********************************************************************
     * EbSystemResourceReleaseObject
     *   Queues an empty ObjectWrapper to the SystemResource. This
     *   function posts the SystemResource emptyFifo counting_semaphore.
     *   This function is write protected by the SystemResource emptyFifo
     *   lockout_mutex.
     *
     *   object_ptr
     *      pointer to a legally held ObjectWrapper to be released. Legal
     *      releases succeed; invalid or double releases are assertion failures.
     *********************************************************************/
SvtErrorType svt_release_object(ObjectWrapper* object_ptr);
SvtErrorType svt_release_dual_object(ObjectWrapper* object_ptr, ObjectWrapper* sec_object_ptr);

/*********************************************************************
 * svt_handle_input_backpressure
 *   Handles a failed output reservation while the caller still owns its
 *   input. Retryable LP1 exhaustion restores the input to the front of its
 *   FIFO. Other failures, including a failed requeue, release the input and
 *   propagate the terminal status. Call before mutating input-derived state.
 *********************************************************************/
SvtErrorType svt_handle_input_backpressure(Fifo* input_fifo_ptr, ObjectWrapper* input_wrapper_ptr,
                                           SvtErrorType output_status);

/*********************************************************************
     * svt_shutdown_process
     *   Notify shut down signal to consumer of SystemResource.
     *   So that the consumer process can break the loop and quit running.
     *
     *   resource_ptr
     *      pointer to the SystemResource.
     *********************************************************************/
SvtErrorType svt_shutdown_process(const SystemResource* resource_ptr);

#if CONFIG_SINGLE_THREAD_KERNEL
bool         svt_fifo_has_items_st(const Fifo* fifo_ptr);
SvtErrorType svt_fifo_push_front_st(Fifo* fifo_ptr, ObjectWrapper* wrapper_ptr);
SvtErrorType svt_system_resource_set_single_thread_mode(SystemResource*             resource_ptr,
                                                        struct SvtKernelDispatcher* dispatcher);
#endif

#define SVT_GET_FULL_OBJECT(full_fifo_ptr, wrapper_dbl_ptr)                     \
    do {                                                                        \
        SvtErrorType err = svt_get_full_object(full_fifo_ptr, wrapper_dbl_ptr); \
        if (err == SVT_NoErrorFifoShutdown)                                     \
            return NULL;                                                        \
    } while (0)

#ifdef __cplusplus
}
#endif
#endif //sys_resource_manager_h
