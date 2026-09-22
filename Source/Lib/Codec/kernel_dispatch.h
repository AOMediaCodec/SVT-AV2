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

#ifndef kernel_dispatch_h
#define kernel_dispatch_h

#include "svt_av2_config_macros.h"

#if CONFIG_SINGLE_THREAD_KERNEL
#include <stdint.h>

#include "sys_resource_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SVT_MAX_KERNELS 16

typedef SvtErrorType (*SvtKernelIterFn)(void* context);

typedef struct SvtKernelDesc {
    SvtKernelIterFn iter_fn;
    void*           context;
    Fifo*           input_fifo;
    const char*     name;
} SvtKernelDesc;

typedef struct SvtKernelDispatcher {
    SvtKernelDesc kernels[SVT_MAX_KERNELS];
    uint32_t      num_kernels;
    uint16_t      active_kernel_mask;
    uint32_t      run_depth;
} SvtKernelDispatcher;

void         svt_kernel_dispatcher_init(SvtKernelDispatcher* dispatcher);
SvtErrorType svt_kernel_dispatcher_register(SvtKernelDispatcher* dispatcher, SvtKernelIterFn iter_fn, void* context,
                                            Fifo* input_fifo, const char* name);
SvtErrorType svt_kernel_dispatcher_run(SvtKernelDispatcher* dispatcher);

#ifdef __cplusplus
}
#endif
#endif // CONFIG_SINGLE_THREAD_KERNEL

#endif // kernel_dispatch_h
