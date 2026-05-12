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

#ifndef resource_coordination_results_h
#define resource_coordination_results_h

#include "definitions.h"
#include "sys_resource_manager.h"
#include "object.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct InputCommand {
    Dctor          dctor;
    ObjectWrapper* eb_input_wrapper_ptr;
    ObjectWrapper* y8b_wrapper;
} InputCommand;

/**************************************
 * Process Results
 **************************************/
typedef struct ResourceCoordinationResults {
    Dctor          dctor;
    ObjectWrapper* pcs_wrapper;
} ResourceCoordinationResults;

typedef struct ResourceCoordinationResultInitData {
    int32_t junk;
} ResourceCoordinationResultInitData;

/**************************************
     * Extern Function Declarations
     **************************************/
SvtErrorType svt_aom_resource_coordination_result_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);

#ifdef __cplusplus
}
#endif
#endif //resource_coordination_results_h
