/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef EbCabacContextModel_h
#define EbCabacContextModel_h

#include "definitions.h"
#include "common_dsp_rtcd.h"
#include "avm_compat/av2/common/entropymode.h"
#include "avm_compat/av2/common/entropymv.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    avm_cdf_prob* color_map_cdf;
    uint8_t       token;
#if CONFIG_NEW_COLOR_MAP_CODING
    avm_cdf_prob* identity_row_cdf;
    uint8_t       identity_row_flag;
#endif
} TOKENEXTRA;

typedef struct {
    const int16_t* scan;
    const int16_t* iscan;
} ScanOrder;

#ifdef __cplusplus
}
#endif
#endif //EbCabacContextModel_h
