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

#ifndef initial_rc_results_h
#define initial_rc_results_h

#include "definitions.h"
#include "sys_resource_manager.h"
#include "object.h"

/**************************************
 * Process Results
 **************************************/
typedef struct InitialRateControlResults {
    Dctor            dctor;
    ObjectWrapper*   pcs_wrapper;
    bool             superres_recode;
} InitialRateControlResults;

typedef struct InitialRateControlResultInitData {
    int32_t junk;
} InitialRateControlResultInitData;

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_initial_rate_control_results_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);

#endif //initial_rc_results_h
