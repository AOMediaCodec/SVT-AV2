/*
* Copyright(c) 2022 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef enc_settings_h
#define enc_settings_h

#include "svt_av2_enc.h"
#include "svt_av2_debug_macros.h"
#include "sequence_control_set.h"
#include "utility.h"

/**************************************
 * Defines
 **************************************/
#define DEFAULT_QP 140
// Have an unusual magic number to reduce probablity of user using them
#define DEFAULT_TBR 2000513
#define TF_STRENGTH_AUTO ((uint8_t)(~0))

static INLINE int32_t svt_av2_get_default_qp(uint32_t encoder_bit_depth) {
    return DEFAULT_QP + svt_av2_get_qindex_bit_depth_offset(encoder_bit_depth);
}

void svt_av2_print_lib_params(SequenceControlSet* scs);

SvtErrorType svt_av2_verify_settings(struct SequenceControlSet* scs);

SvtErrorType svt_av2_set_default_params(SvtAv2EncConfiguration* config_ptr);

#endif // enc_settings_h
