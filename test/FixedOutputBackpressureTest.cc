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

#include <cstddef>
#include <cstdlib>

extern "C" {
#include "enc_handle.h"
#include "me_process.h"
#include "me_results.h"
#include "pd_results.h"
#include "pic_analysis_process.h"
#include "pic_analysis_results.h"
#include "rc_process.h"
#include "rc_results.h"
#include "rc_tasks.h"
#include "resource_coordination_results.h"
#include "sys_resource_manager.h"
}

#if CONFIG_SINGLE_THREAD_KERNEL
namespace {

struct TestObjectInit {
    size_t size;
};

SvtErrorType create_test_object(Ptr *object_dbl_ptr, Ptr init_data_ptr) {
    const auto *init = static_cast<const TestObjectInit *>(init_data_ptr);
    *object_dbl_ptr = std::calloc(1, init->size);
    return *object_dbl_ptr ? SVT_ErrorNone : SVT_ErrorInsufficientResources;
}

void destroy_test_object(Ptr object_ptr) {
    std::free(object_ptr);
}

class ResourceOwner {
  public:
    ResourceOwner(uint32_t object_count, bool single_thread = true,
                  size_t object_size = sizeof(uint32_t)) {
        TestObjectInit init{object_size};
        status_ = svt_system_resource_ctor(&resource_,
                                           object_count,
                                           1,
                                           1,
                                           create_test_object,
                                           &init,
                                           destroy_test_object,
                                           single_thread);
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

    Fifo *producer() {
        return svt_system_resource_get_producer_fifo(&resource_, 0);
    }

    Fifo *consumer() {
        return svt_system_resource_get_consumer_fifo(&resource_, 0);
    }

  private:
    SystemResource resource_{};
    SvtErrorType status_;
};

ObjectWrapper *acquire_object(ResourceOwner *resource) {
    ObjectWrapper *wrapper = nullptr;
    if (svt_get_empty_object(resource->producer(), &wrapper) != SVT_ErrorNone)
        return nullptr;
    return wrapper;
}

ObjectWrapper *post_token(ResourceOwner *resource, uint32_t value) {
    ObjectWrapper *wrapper = acquire_object(resource);
    if (!wrapper)
        return nullptr;
    *static_cast<uint32_t *>(wrapper->object_ptr) = value;
    if (svt_post_full_object(wrapper) != SVT_ErrorNone)
        return nullptr;
    return wrapper;
}

class ThreadContextOwner {
  public:
    ~ThreadContextOwner() {
        if (context.dctor)
            context.dctor(&context);
    }

    ThreadContext context{};
};

TEST(FixedOutputBackpressureTest, RetryableFailureRequeuesInputAtFront) {
    ResourceOwner input(2);
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ObjectWrapper *first = post_token(&input, 1);
    ObjectWrapper *second = post_token(&input, 2);
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);

    ObjectWrapper *popped = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &popped));
    ASSERT_EQ(first, popped);
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_handle_input_backpressure(
                  input.consumer(), popped, SVT_ErrorInsufficientResources));

    ObjectWrapper *retried = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &retried));
    EXPECT_EQ(first, retried);
    EXPECT_EQ(1U, *static_cast<uint32_t *>(retried->object_ptr));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(retried));

    ObjectWrapper *next = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &next));
    EXPECT_EQ(second, next);
    EXPECT_EQ(2U, *static_cast<uint32_t *>(next->object_ptr));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(next));
}

TEST(FixedOutputBackpressureTest, NonRetryableFailureReleasesInput) {
    ResourceOwner input(1);
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_NE(nullptr, post_token(&input, 1));

    ObjectWrapper *popped = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &popped));
    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_handle_input_backpressure(
                  input.consumer(), popped, SVT_ErrorBadParameter));
    EXPECT_FALSE(svt_fifo_has_items_st(input.consumer()));

    ObjectWrapper *released = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_empty_object(input.producer(), &released));
    EXPECT_EQ(popped, released);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(released));
}

TEST(FixedOutputBackpressureTest, RequeueFailureReleasesInput) {
    ResourceOwner input(1);
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_NE(nullptr, post_token(&input, 1));

    ObjectWrapper *popped = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &popped));
    ASSERT_EQ(SVT_ErrorNone, svt_shutdown_process(input.get()));
    EXPECT_EQ(SVT_NoErrorFifoShutdown,
              svt_handle_input_backpressure(
                  input.consumer(), popped, SVT_ErrorInsufficientResources));

    ObjectWrapper *released = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_empty_object(input.producer(), &released));
    EXPECT_EQ(popped, released);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(released));
}

TEST(FixedOutputBackpressureTest, ThreadedModeNeverRequeuesInput) {
    ResourceOwner input(1, false);
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_NE(nullptr, post_token(&input, 1));

    ObjectWrapper *popped = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &popped));
    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_handle_input_backpressure(
                  input.consumer(), popped, SVT_ErrorInsufficientResources));

    ObjectWrapper *released = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_empty_object(input.producer(), &released));
    EXPECT_EQ(popped, released);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(released));
}

TEST(FixedOutputBackpressureTest,
     PictureAnalysisExhaustionRequeuesBeforePcsMutation) {
    ResourceOwner input(1, true, sizeof(ResourceCoordinationResults));
    ResourceOwner output(1, true, sizeof(PictureAnalysisResults));
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_EQ(SVT_ErrorNone, output.status());

    EncHandle handle{};
    handle.resource_coordination_results_resource_ptr = input.get();
    handle.picture_analysis_results_resource_ptr = output.get();
    ThreadContextOwner context;
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_aom_picture_analysis_context_ctor(&context.context, &handle, 0));

    ObjectWrapper *held_output = acquire_object(&output);
    ObjectWrapper *input_wrapper = acquire_object(&input);
    ASSERT_NE(nullptr, held_output);
    ASSERT_NE(nullptr, input_wrapper);
    auto *results =
        static_cast<ResourceCoordinationResults *>(input_wrapper->object_ptr);
    results->pcs_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_post_full_object(input_wrapper));

    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_aom_picture_analysis_kernel_iter(context.context.priv));
    ObjectWrapper *retried = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &retried));
    EXPECT_EQ(input_wrapper, retried);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(retried));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held_output));
}

TEST(FixedOutputBackpressureTest, PameExhaustionRequeuesBeforePcsMutation) {
    ResourceOwner input(1, true, sizeof(PictureDecisionResults));
    ResourceOwner output(1, true, sizeof(MotionEstimationResults));
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_EQ(SVT_ErrorNone, output.status());

    EncHandle handle{};
    handle.picture_decision_results_resource_ptr = input.get();
    handle.motion_estimation_results_resource_ptr = output.get();
    ThreadContextOwner context;
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_aom_motion_estimation_context_ctor(&context.context, &handle, 0));

    ObjectWrapper *held_output = acquire_object(&output);
    ObjectWrapper *input_wrapper = acquire_object(&input);
    ASSERT_NE(nullptr, held_output);
    ASSERT_NE(nullptr, input_wrapper);
    auto *results =
        static_cast<PictureDecisionResults *>(input_wrapper->object_ptr);
    results->task_type = TASK_PAME;
    results->pcs_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_post_full_object(input_wrapper));

    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_aom_motion_estimation_kernel_iter(context.context.priv));
    ObjectWrapper *retried = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &retried));
    EXPECT_EQ(input_wrapper, retried);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(retried));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held_output));
}

TEST(FixedOutputBackpressureTest, InvalidMeTaskReleasesOwnedInput) {
    ResourceOwner input(1, true, sizeof(PictureDecisionResults));
    ResourceOwner output(1, true, sizeof(MotionEstimationResults));
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_EQ(SVT_ErrorNone, output.status());

    EncHandle handle{};
    handle.picture_decision_results_resource_ptr = input.get();
    handle.motion_estimation_results_resource_ptr = output.get();
    ThreadContextOwner context;
    ASSERT_EQ(
        SVT_ErrorNone,
        svt_aom_motion_estimation_context_ctor(&context.context, &handle, 0));

    ObjectWrapper *input_wrapper = acquire_object(&input);
    ASSERT_NE(nullptr, input_wrapper);
    auto *results =
        static_cast<PictureDecisionResults *>(input_wrapper->object_ptr);
    results->task_type = 0xff;
    results->pcs_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_post_full_object(input_wrapper));

    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_aom_motion_estimation_kernel_iter(context.context.priv));
    ObjectWrapper *released_input = acquire_object(&input);
    ObjectWrapper *unused_output = acquire_object(&output);
    EXPECT_EQ(input_wrapper, released_input);
    EXPECT_NE(nullptr, unused_output);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(released_input));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(unused_output));
}

TEST(FixedOutputBackpressureTest, RcInputExhaustionRequeuesBeforePcsMutation) {
    ResourceOwner input(1, true, sizeof(RateControlTasks));
    ResourceOwner output(1, true, sizeof(RateControlResults));
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_EQ(SVT_ErrorNone, output.status());

    EncHandle handle{};
    handle.rate_control_tasks_resource_ptr = input.get();
    handle.rate_control_results_resource_ptr = output.get();
    ThreadContextOwner context;
    ASSERT_EQ(SVT_ErrorNone,
              svt_aom_rate_control_context_ctor(&context.context, &handle));

    ObjectWrapper *held_output = acquire_object(&output);
    ObjectWrapper *input_wrapper = acquire_object(&input);
    ASSERT_NE(nullptr, held_output);
    ASSERT_NE(nullptr, input_wrapper);
    auto *task = static_cast<RateControlTasks *>(input_wrapper->object_ptr);
    task->task_type = RC_INPUT;
    task->pcs_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_post_full_object(input_wrapper));

    EXPECT_EQ(SVT_ErrorInsufficientResources,
              svt_aom_rate_control_kernel_iter(context.context.priv));
    ObjectWrapper *retried = nullptr;
    EXPECT_EQ(SVT_ErrorNone, svt_get_full_object(input.consumer(), &retried));
    EXPECT_EQ(input_wrapper, retried);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(retried));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(held_output));
}

TEST(FixedOutputBackpressureTest, InvalidRcTaskReleasesOwnedInput) {
    ResourceOwner input(1, true, sizeof(RateControlTasks));
    ResourceOwner output(1, true, sizeof(RateControlResults));
    ASSERT_EQ(SVT_ErrorNone, input.status());
    ASSERT_EQ(SVT_ErrorNone, output.status());

    EncHandle handle{};
    handle.rate_control_tasks_resource_ptr = input.get();
    handle.rate_control_results_resource_ptr = output.get();
    ThreadContextOwner context;
    ASSERT_EQ(SVT_ErrorNone,
              svt_aom_rate_control_context_ctor(&context.context, &handle));

    ObjectWrapper *input_wrapper = acquire_object(&input);
    ASSERT_NE(nullptr, input_wrapper);
    auto *task = static_cast<RateControlTasks *>(input_wrapper->object_ptr);
    task->task_type = RC_INVALID_TASK;
    task->pcs_wrapper = nullptr;
    ASSERT_EQ(SVT_ErrorNone, svt_post_full_object(input_wrapper));

    EXPECT_EQ(SVT_ErrorBadParameter,
              svt_aom_rate_control_kernel_iter(context.context.priv));
    ObjectWrapper *released_input = acquire_object(&input);
    ObjectWrapper *unused_output = acquire_object(&output);
    EXPECT_EQ(input_wrapper, released_input);
    EXPECT_NE(nullptr, unused_output);
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(released_input));
    EXPECT_EQ(SVT_ErrorNone, svt_release_object(unused_output));
}

}  // namespace
#endif  // CONFIG_SINGLE_THREAD_KERNEL
