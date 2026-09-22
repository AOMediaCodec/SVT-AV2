/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include "kernel_dispatch.h"

#if CONFIG_SINGLE_THREAD_KERNEL
#include <assert.h>
#include <string.h>

void svt_kernel_dispatcher_init(SvtKernelDispatcher* dispatcher) {
    if (!dispatcher) {
        return;
    }
    memset(dispatcher, 0, sizeof(*dispatcher));
}

SvtErrorType svt_kernel_dispatcher_register(SvtKernelDispatcher* dispatcher, SvtKernelIterFn iter_fn, void* context,
                                            Fifo* input_fifo, const char* name) {
    if (!dispatcher || !iter_fn || !input_fifo || !input_fifo->queue_ptr ||
        !input_fifo->queue_ptr->single_thread_mode || dispatcher->num_kernels >= SVT_MAX_KERNELS) {
        return SVT_ErrorBadParameter;
    }
    assert(dispatcher->num_kernels < SVT_MAX_KERNELS);

    SvtKernelDesc* descriptor = &dispatcher->kernels[dispatcher->num_kernels++];
    descriptor->iter_fn       = iter_fn;
    descriptor->context       = context;
    descriptor->input_fifo    = input_fifo;
    descriptor->name          = name;
    return SVT_ErrorNone;
}

SvtErrorType svt_kernel_dispatcher_run(SvtKernelDispatcher* dispatcher) {
    if (!dispatcher) {
        return SVT_ErrorBadParameter;
    }
    assert(dispatcher->run_depth <= SVT_MAX_KERNELS);
    if (dispatcher->run_depth >= SVT_MAX_KERNELS) {
        return SVT_ErrorNone;
    }

    ++dispatcher->run_depth;
    bool progress;
    do {
        progress = false;
        for (uint32_t index = 0; index < dispatcher->num_kernels; ++index) {
            const uint16_t kernel_bit = (uint16_t)(1U << index);
            if (dispatcher->active_kernel_mask & kernel_bit) {
                continue;
            }

            SvtKernelDesc* descriptor = &dispatcher->kernels[index];
            while (svt_fifo_has_items_st(descriptor->input_fifo)) {
                dispatcher->active_kernel_mask |= kernel_bit;
                const SvtErrorType status = descriptor->iter_fn(descriptor->context);
                dispatcher->active_kernel_mask &= (uint16_t)~kernel_bit;

                if (status == SVT_NoErrorFifoShutdown) {
                    --dispatcher->run_depth;
                    return SVT_NoErrorFifoShutdown;
                }
                if (status != SVT_ErrorNone) {
                    --dispatcher->run_depth;
                    return status;
                }
                progress = true;
            }
        }
    } while (progress);

    --dispatcher->run_depth;
    return SVT_ErrorNone;
}
#endif // CONFIG_SINGLE_THREAD_KERNEL
