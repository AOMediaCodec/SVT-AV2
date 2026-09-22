/*
 * Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

#include "gtest/gtest.h"

#include <cstdlib>
#include <vector>

#include "kernel_dispatch.h"
#include "sys_resource_manager.h"

#if CONFIG_SINGLE_THREAD_KERNEL
namespace {

SvtErrorType create_test_object(Ptr *object_dbl_ptr, Ptr) {
    *object_dbl_ptr = std::calloc(1, sizeof(uint32_t));
    return *object_dbl_ptr ? SVT_ErrorNone : SVT_ErrorInsufficientResources;
}

void destroy_test_object(Ptr object_ptr) {
    std::free(object_ptr);
}

class ResourceOwner {
  public:
    ResourceOwner(uint32_t object_count, uint32_t producer_count,
                  uint32_t consumer_count, bool single_thread = true)
        : status_(svt_system_resource_ctor(
              &resource_, object_count, producer_count, consumer_count,
              create_test_object, nullptr, destroy_test_object,
              single_thread)) {
    }

    ~ResourceOwner() {
        if (resource_.dctor)
            resource_.dctor(&resource_);
    }

    SvtErrorType status() const {
        return status_;
    }

    SystemResource *get() {
        return &resource_;
    }

    Fifo *producer(uint32_t index = 0) {
        return svt_system_resource_get_producer_fifo(&resource_, index);
    }

    Fifo *consumer(uint32_t index = 0) {
        return svt_system_resource_get_consumer_fifo(&resource_, index);
    }

  private:
    SystemResource resource_{};
    SvtErrorType status_;
};

ObjectWrapper *post_token(ResourceOwner *resource) {
    ObjectWrapper *wrapper = nullptr;
    if (svt_get_empty_object(resource->producer(), &wrapper) != SVT_ErrorNone ||
        !wrapper)
        return nullptr;
    if (svt_post_full_object(wrapper) != SVT_ErrorNone)
        return nullptr;
    return wrapper;
}

struct RecordingContext {
    Fifo *input_fifo;
    std::vector<int> *order;
    int id;
    ResourceOwner *post_to;
    SvtErrorType result;
};

SvtErrorType recording_iter(void *opaque) {
    auto *context = static_cast<RecordingContext *>(opaque);
    ObjectWrapper *input = nullptr;
    const SvtErrorType get_status =
        svt_get_full_object(context->input_fifo, &input);
    if (get_status != SVT_ErrorNone)
        return get_status;

    context->order->push_back(context->id);
    if (context->post_to && !post_token(context->post_to))
        return SVT_ErrorInsufficientResources;
    svt_release_object(input);
    return context->result;
}

TEST(KernelDispatcherTest, RunsInRegistrationOrderAndRepeatsUntilIdle) {
    ResourceOwner stage_a(1, 1, 1);
    ResourceOwner stage_b(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, stage_a.status());
    ASSERT_EQ(SVT_ErrorNone, stage_b.status());
    ASSERT_NE(nullptr, post_token(&stage_a));
    ASSERT_NE(nullptr, post_token(&stage_b));

    std::vector<int> order;
    RecordingContext a{stage_a.consumer(), &order, 1, nullptr, SVT_ErrorNone};
    RecordingContext b{stage_b.consumer(), &order, 2, &stage_a, SVT_ErrorNone};
    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(
                  &dispatcher, recording_iter, &a, stage_a.consumer(), "A"));
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(
                  &dispatcher, recording_iter, &b, stage_b.consumer(), "B"));

    EXPECT_EQ(SVT_ErrorNone, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ((std::vector<int>{1, 2, 1}), order);
    EXPECT_EQ(0U, dispatcher.active_kernel_mask);
    EXPECT_EQ(0U, dispatcher.run_depth);

    while (dispatcher.num_kernels < SVT_MAX_KERNELS) {
        ASSERT_EQ(SVT_ErrorNone,
                  svt_kernel_dispatcher_register(&dispatcher,
                                                 recording_iter,
                                                 &a,
                                                 stage_a.consumer(),
                                                 "capacity"));
    }
    EXPECT_EQ(
        SVT_ErrorBadParameter,
        svt_kernel_dispatcher_register(
            &dispatcher, recording_iter, &a, stage_a.consumer(), "overflow"));
}

TEST(KernelDispatcherTest, RejectsThreadedInputFifo) {
    ResourceOwner threaded_stage(1, 1, 1, false);
    ASSERT_EQ(SVT_ErrorNone, threaded_stage.status());

    std::vector<int> order;
    RecordingContext context{
        threaded_stage.consumer(), &order, 1, nullptr, SVT_ErrorNone};
    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);

    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_kernel_dispatcher_register(&dispatcher,
                                             recording_iter,
                                             &context,
                                             threaded_stage.consumer(),
                                             "threaded"));
    EXPECT_EQ(0U, dispatcher.num_kernels);
}

TEST(KernelDispatcherTest, PropagatesShutdownAndClearsActiveState) {
    ResourceOwner stage(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, stage.status());
    ASSERT_NE(nullptr, post_token(&stage));

    std::vector<int> order;
    RecordingContext context{
        stage.consumer(), &order, 1, nullptr, SVT_NoErrorFifoShutdown};
    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             recording_iter,
                                             &context,
                                             stage.consumer(),
                                             "shutdown"));

    EXPECT_EQ(SVT_NoErrorFifoShutdown, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ((std::vector<int>{1}), order);
    EXPECT_EQ(0U, dispatcher.active_kernel_mask);
    EXPECT_EQ(0U, dispatcher.run_depth);

    ASSERT_NE(nullptr, post_token(&stage));
    context.result = SVT_ErrorBadParameter;
    EXPECT_EQ(SVT_ErrorBadParameter, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ(0U, dispatcher.active_kernel_mask);
    EXPECT_EQ(0U, dispatcher.run_depth);
}

TEST(SingleThreadResourceManagerTest, DirectRoutesFullObjectToSoleConsumer) {
    ResourceOwner resource(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, resource.status());

    ObjectWrapper *posted = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_get_empty_object(resource.producer(), &posted));
    ASSERT_NE(nullptr, posted);
    EXPECT_EQ(SVT_ErrorNone, svt_post_full_object(posted));
    EXPECT_TRUE(svt_fifo_has_items_st(resource.consumer()));

    ObjectWrapper *received = nullptr;
    EXPECT_EQ(SVT_ErrorNone,
              svt_get_full_object(resource.consumer(), &received));
    EXPECT_EQ(posted, received);
    EXPECT_FALSE(svt_fifo_has_items_st(resource.consumer()));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(received));
}

TEST(SingleThreadResourceManagerTest,
     GetsReleasesAndUpdatesLiveCountWithoutSyncObjects) {
    ResourceOwner resource(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, resource.status());
    ASSERT_EQ(nullptr, resource.get()->empty_queue->lockout_mutex);
    ASSERT_EQ(nullptr, resource.producer()->lockout_mutex);
    ASSERT_EQ(nullptr, resource.producer()->counting_semaphore);

    ObjectWrapper *wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_get_empty_object(resource.producer(), &wrapper));
    ASSERT_NE(nullptr, wrapper);
    EXPECT_EQ(SVT_ErrorNone, svt_object_inc_live_count(wrapper, 2));
    EXPECT_EQ(2U, wrapper->live_count);
    EXPECT_EQ(SVT_ErrorNone, svt_object_release_disable(wrapper));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(wrapper));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(wrapper));

    ObjectWrapper *unavailable = reinterpret_cast<ObjectWrapper *>(1);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_get_empty_object(resource.producer(), &unavailable));
    EXPECT_EQ(nullptr, unavailable);

    EXPECT_EQ(SVT_ErrorNone, svt_object_release_enable(wrapper));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(wrapper));
    ObjectWrapper *reacquired = nullptr;
    EXPECT_EQ(SVT_ErrorNone,
              svt_get_empty_object(resource.producer(), &reacquired));
    EXPECT_EQ(wrapper, reacquired);
    EXPECT_EQ(0U, reacquired->live_count);
    EXPECT_TRUE(reacquired->release_enable);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(reacquired));
}

struct ReleasePoolContext {
    Fifo *input_fifo;
    ObjectWrapper *pool_wrapper;
    int calls;
};

SvtErrorType release_pool_iter(void *opaque) {
    auto *context = static_cast<ReleasePoolContext *>(opaque);
    ObjectWrapper *token = nullptr;
    const SvtErrorType status =
        svt_get_full_object(context->input_fifo, &token);
    if (status != SVT_ErrorNone)
        return status;
    ++context->calls;
    svt_release_object(token);
    return svt_release_object(context->pool_wrapper);
}

TEST(SingleThreadResourceManagerTest, EmptyPoolPumpsReadyStage) {
    ResourceOwner pool(1, 1, 0);
    ResourceOwner signal(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, pool.status());
    ASSERT_EQ(SVT_ErrorNone, signal.status());

    ReleasePoolContext context{signal.consumer(), nullptr, 0};
    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             release_pool_iter,
                                             &context,
                                             signal.consumer(),
                                             "release"));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool.get(), &dispatcher));

    ObjectWrapper *held = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &held));
    ASSERT_NE(nullptr, held);
    context.pool_wrapper = held;
    ASSERT_NE(nullptr, post_token(&signal));

    ObjectWrapper *result = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &result));
    EXPECT_EQ(held, result);
    EXPECT_EQ(1, context.calls);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(result));
}

struct NestedContext {
    SvtKernelDispatcher *dispatcher;
    Fifo *input_fifo;
    Fifo *pool_fifo;
    ObjectWrapper *release_wrapper;
    uint32_t expected_mask;
    uint32_t expected_depth;
    int calls;
};

SvtErrorType nested_iter(void *opaque) {
    auto *context = static_cast<NestedContext *>(opaque);
    ObjectWrapper *token = nullptr;
    const SvtErrorType status =
        svt_get_full_object(context->input_fifo, &token);
    if (status != SVT_ErrorNone)
        return status;
    ++context->calls;
    if (context->dispatcher->active_kernel_mask != context->expected_mask ||
        context->dispatcher->run_depth != context->expected_depth)
        return SVT_ErrorBadParameter;

    ObjectWrapper *pool_object = nullptr;
    SvtErrorType pool_status = SVT_ErrorNone;
    if (context->pool_fifo)
        pool_status = svt_get_empty_object(context->pool_fifo, &pool_object);
    if (context->release_wrapper)
        pool_status = svt_release_object(context->release_wrapper);
    svt_release_object(token);
    if (pool_object)
        svt_release_object(pool_object);
    return pool_status;
}

TEST(KernelDispatcherTest, NestedPumpSkipsCurrentAndAllActiveStages) {
    ResourceOwner signal_a(2, 1, 1);
    ResourceOwner signal_b(1, 1, 1);
    ResourceOwner signal_c(1, 1, 1);
    ResourceOwner pool_a(1, 1, 0);
    ResourceOwner pool_b(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, signal_a.status());
    ASSERT_EQ(SVT_ErrorNone, signal_b.status());
    ASSERT_EQ(SVT_ErrorNone, signal_c.status());
    ASSERT_EQ(SVT_ErrorNone, pool_a.status());
    ASSERT_EQ(SVT_ErrorNone, pool_b.status());

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    NestedContext a{&dispatcher,
                    signal_a.consumer(),
                    pool_a.producer(),
                    nullptr,
                    1U << 0,
                    1,
                    0};
    NestedContext b{&dispatcher,
                    signal_b.consumer(),
                    pool_b.producer(),
                    nullptr,
                    (1U << 0) | (1U << 1),
                    2,
                    0};
    NestedContext c{&dispatcher,
                    signal_c.consumer(),
                    nullptr,
                    nullptr,
                    (1U << 0) | (1U << 1) | (1U << 2),
                    3,
                    0};
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(
                  &dispatcher, nested_iter, &a, signal_a.consumer(), "A"));
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(
                  &dispatcher, nested_iter, &b, signal_b.consumer(), "B"));
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(
                  &dispatcher, nested_iter, &c, signal_c.consumer(), "C"));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool_a.get(), &dispatcher));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool_b.get(), &dispatcher));

    ObjectWrapper *held_a = nullptr;
    ObjectWrapper *held_b = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool_a.producer(), &held_a));
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool_b.producer(), &held_b));
    b.release_wrapper = held_a;
    c.release_wrapper = held_b;
    ASSERT_NE(nullptr, post_token(&signal_a));
    ASSERT_NE(nullptr, post_token(&signal_a));
    ASSERT_NE(nullptr, post_token(&signal_b));
    ASSERT_NE(nullptr, post_token(&signal_c));

    EXPECT_EQ(SVT_ErrorNone, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ(2, a.calls);
    EXPECT_EQ(1, b.calls);
    EXPECT_EQ(1, c.calls);
    EXPECT_EQ(0U, dispatcher.active_kernel_mask);
    EXPECT_EQ(0U, dispatcher.run_depth);
}

struct NestedShutdownActiveContext {
    Fifo *input_fifo;
    Fifo *pool_fifo;
    ObjectWrapper *pool_result;
    SvtErrorType pool_status;
    int calls;
};

SvtErrorType nested_shutdown_active_iter(void *opaque) {
    auto *context = static_cast<NestedShutdownActiveContext *>(opaque);
    ObjectWrapper *token = nullptr;
    const SvtErrorType status =
        svt_get_full_object(context->input_fifo, &token);
    if (status != SVT_ErrorNone)
        return status;

    ++context->calls;
    context->pool_status =
        svt_get_empty_object(context->pool_fifo, &context->pool_result);
    svt_release_object(token);
    return context->pool_status;
}

struct ShutdownContext {
    Fifo *input_fifo;
    ObjectWrapper *result;
    int calls;
};

SvtErrorType shutdown_iter(void *opaque) {
    auto *context = static_cast<ShutdownContext *>(opaque);
    ++context->calls;
    return svt_get_full_object(context->input_fifo, &context->result);
}

TEST(KernelDispatcherTest,
     NestedShutdownProcessPropagatesThroughEmptyPoolPump) {
    ResourceOwner active_signal(1, 1, 1);
    ResourceOwner shutdown_signal(1, 1, 1);
    ResourceOwner pool(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, active_signal.status());
    ASSERT_EQ(SVT_ErrorNone, shutdown_signal.status());
    ASSERT_EQ(SVT_ErrorNone, pool.status());

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    NestedShutdownActiveContext active{
        active_signal.consumer(), pool.producer(), nullptr, SVT_ErrorNone, 0};
    ShutdownContext shutdown{shutdown_signal.consumer(), nullptr, 0};
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             nested_shutdown_active_iter,
                                             &active,
                                             active_signal.consumer(),
                                             "active"));
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             shutdown_iter,
                                             &shutdown,
                                             shutdown_signal.consumer(),
                                             "shutdown"));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool.get(), &dispatcher));

    ObjectWrapper *held = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &held));
    ASSERT_NE(nullptr, held);
    ASSERT_NE(nullptr, post_token(&active_signal));
    ASSERT_EQ(SVT_ErrorNone, svt_shutdown_process(shutdown_signal.get()));
    EXPECT_TRUE(svt_fifo_has_items_st(shutdown_signal.consumer()));

    EXPECT_EQ(SVT_NoErrorFifoShutdown, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ(1, active.calls);
    EXPECT_EQ(1, shutdown.calls);
    EXPECT_EQ(SVT_NoErrorFifoShutdown, active.pool_status);
    EXPECT_EQ(nullptr, active.pool_result);
    EXPECT_EQ(nullptr, shutdown.result);
    EXPECT_EQ(0U, dispatcher.active_kernel_mask);
    EXPECT_EQ(0U, dispatcher.run_depth);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held));
}

TEST(KernelDispatcherTest, InactiveFeedbackStageRunsDuringNestedPump) {
    ResourceOwner active_signal(1, 1, 1);
    ResourceOwner feedback_signal(1, 1, 1);
    ResourceOwner pool(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, active_signal.status());
    ASSERT_EQ(SVT_ErrorNone, feedback_signal.status());
    ASSERT_EQ(SVT_ErrorNone, pool.status());

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    NestedContext active{&dispatcher,
                         active_signal.consumer(),
                         pool.producer(),
                         nullptr,
                         1U << 0,
                         1,
                         0};
    NestedContext feedback{&dispatcher,
                           feedback_signal.consumer(),
                           nullptr,
                           nullptr,
                           (1U << 0) | (1U << 1),
                           2,
                           0};
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             nested_iter,
                                             &active,
                                             active_signal.consumer(),
                                             "active"));
    ASSERT_EQ(SVT_ErrorNone,
              svt_kernel_dispatcher_register(&dispatcher,
                                             nested_iter,
                                             &feedback,
                                             feedback_signal.consumer(),
                                             "feedback"));
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool.get(), &dispatcher));

    ObjectWrapper *held = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &held));
    feedback.release_wrapper = held;
    ASSERT_NE(nullptr, post_token(&active_signal));
    ASSERT_NE(nullptr, post_token(&feedback_signal));

    EXPECT_EQ(SVT_ErrorNone, svt_kernel_dispatcher_run(&dispatcher));
    EXPECT_EQ(1, active.calls);
    EXPECT_EQ(1, feedback.calls);
}

TEST(SingleThreadResourceManagerTest,
     EmptyPoolWithoutProgressReturnsInsufficientResourcesAndNull) {
    ResourceOwner pool(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, pool.status());

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool.get(), &dispatcher));

    ObjectWrapper *held = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &held));
    ObjectWrapper *result = reinterpret_cast<ObjectWrapper *>(1);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_get_empty_object(pool.producer(), &result));
    EXPECT_EQ(nullptr, result);
    EXPECT_EQ(0U, pool.get()->empty_queue->object_queue->current_count);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held));
}

TEST(SingleThreadResourceManagerTest,
     EmptyPoolAtMaximumDispatcherDepthReturnsInsufficientResourcesAndNull) {
    ResourceOwner pool(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, pool.status());

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_system_resource_set_single_thread_mode(pool.get(), &dispatcher));

    ObjectWrapper *held = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_empty_object(pool.producer(), &held));
    dispatcher.run_depth = SVT_MAX_KERNELS;
    dispatcher.active_kernel_mask = (1U << SVT_MAX_KERNELS) - 1;

    ObjectWrapper *result = reinterpret_cast<ObjectWrapper *>(1);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_get_empty_object(pool.producer(), &result));
    EXPECT_EQ(nullptr, result);
    EXPECT_EQ(static_cast<uint32_t>(SVT_MAX_KERNELS), dispatcher.run_depth);
    EXPECT_EQ((1U << SVT_MAX_KERNELS) - 1, dispatcher.active_kernel_mask);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held));
}

TEST(SingleThreadResourceManagerTest,
     RejectsInvalidConstructionAndDispatcherAttachment) {
    ResourceOwner invalid_multi_consumer(1, 1, 2);
    EXPECT_EQ(SVT_ErrorBadParameter, invalid_multi_consumer.status());
    EXPECT_EQ(nullptr, invalid_multi_consumer.get()->dctor);

    SvtKernelDispatcher dispatcher;
    svt_kernel_dispatcher_init(&dispatcher);

    ResourceOwner threaded(1, 1, 1, false);
    ASSERT_EQ(SVT_ErrorNone, threaded.status());
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_system_resource_set_single_thread_mode(threaded.get(),
                                                         &dispatcher));
    EXPECT_FALSE(threaded.get()->empty_queue->single_thread_mode);
    EXPECT_EQ(nullptr, threaded.get()->empty_queue->dispatcher);
    EXPECT_EQ(nullptr, threaded.get()->full_queue->dispatcher);

    ResourceOwner used(1, 1, 0);
    ASSERT_EQ(SVT_ErrorNone, used.status());
    ObjectWrapper *used_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_get_empty_object(used.producer(), &used_wrapper));
    ASSERT_EQ(SVT_ErrorNone, svt_release_object(used_wrapper));
    EXPECT_EQ(
        SVT_ErrorBadParameter,
        svt_system_resource_set_single_thread_mode(used.get(), &dispatcher));
    EXPECT_EQ(nullptr, used.get()->empty_queue->dispatcher);

    ResourceOwner pristine(1, 1, 1);
    ASSERT_EQ(SVT_ErrorNone, pristine.status());
    EXPECT_EQ(SVT_ErrorNone,
              svt_system_resource_set_single_thread_mode(pristine.get(),
                                                         &dispatcher));
    EXPECT_EQ(&dispatcher, pristine.get()->empty_queue->dispatcher);
    EXPECT_EQ(&dispatcher, pristine.get()->full_queue->dispatcher);

    SvtKernelDispatcher second_dispatcher;
    svt_kernel_dispatcher_init(&second_dispatcher);
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_system_resource_set_single_thread_mode(pristine.get(),
                                                         &second_dispatcher));
    EXPECT_EQ(&dispatcher, pristine.get()->empty_queue->dispatcher);
    EXPECT_EQ(&dispatcher, pristine.get()->full_queue->dispatcher);
}

TEST(SingleThreadResourceManagerTest,
     RejectsMalformedMultiConsumerPostInReleaseBuild) {
    ResourceOwner resource(1, 1, 2, false);
    ASSERT_EQ(SVT_ErrorNone, resource.status());

    ObjectWrapper *wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone,
              svt_get_empty_object(resource.producer(), &wrapper));
    MuxingQueue *full_queue = resource.get()->full_queue;
    full_queue->single_thread_mode = true;
    const SvtErrorType status = svt_post_full_object(wrapper);
    if (status == SVT_ErrorNone) {
        ObjectWrapper *routed = nullptr;
        EXPECT_EQ(SVT_ErrorNone,
                  svt_get_full_object(resource.consumer(), &routed));
        wrapper = routed;
    }
    full_queue->single_thread_mode = false;

    EXPECT_EQ(SVT_ErrorBadParameter, status);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(wrapper));
}

TEST(SingleThreadResourceManagerTest, CtorDtorTolerateAbsentSyncHandles) {
    for (int iteration = 0; iteration < 3; ++iteration) {
        ResourceOwner resource(2, 1, 1);
        ASSERT_EQ(SVT_ErrorNone, resource.status());
        EXPECT_EQ(nullptr, resource.get()->empty_queue->lockout_mutex);
        EXPECT_EQ(nullptr, resource.get()->full_queue->lockout_mutex);
        EXPECT_EQ(nullptr, resource.producer()->lockout_mutex);
        EXPECT_EQ(nullptr, resource.producer()->counting_semaphore);
        EXPECT_EQ(nullptr, resource.consumer()->lockout_mutex);
        EXPECT_EQ(nullptr, resource.consumer()->counting_semaphore);
    }
}

}  // namespace
#endif  // CONFIG_SINGLE_THREAD_KERNEL
