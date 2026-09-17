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

#include <stdlib.h>

#include "bitstream_unit.h"
#include "definitions.h"
#include "utility.h"
#include "svt_log.h"

#if OD_MEASURE_EC_OVERHEAD
#include <stdio.h>
#endif

static void output_bitstream_unit_dctor(Ptr p) {
    OutputBitstreamUnit* obj = (OutputBitstreamUnit*)p;
    SVT_FREE_ARRAY(obj->buffer_begin_av1);
}

/**********************************
 * Constructor
 **********************************/
SvtErrorType svt_aom_output_bitstream_unit_ctor(OutputBitstreamUnit* bitstream_ptr, uint32_t buffer_size) {
    bitstream_ptr->dctor = output_bitstream_unit_dctor;
    if (buffer_size) {
        bitstream_ptr->size = buffer_size;
        SVT_MALLOC_ARRAY(bitstream_ptr->buffer_begin_av1, bitstream_ptr->size);
        bitstream_ptr->buffer_av1 = bitstream_ptr->buffer_begin_av1;
    } else {
        bitstream_ptr->size             = 0;
        bitstream_ptr->buffer_begin_av1 = 0;
        bitstream_ptr->buffer_av1       = 0;
    }

    return SVT_ErrorNone;
}

/**********************************
 * Reset Bitstream
 **********************************/
SvtErrorType svt_aom_output_bitstream_reset(OutputBitstreamUnit* bitstream_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    // Reset the write ptr to the beginning of the buffer
    bitstream_ptr->buffer_av1 = bitstream_ptr->buffer_begin_av1;

    return return_error;
}

/********************************************************************************************************************************/
/********************************************************************************************************************************/
/********************************************************************************************************************************/
/********************************************************************************************************************************/
/* Realloc when bitstream pointer size is not enough to write data of size sz */
SvtErrorType svt_realloc_output_bitstream_unit(OutputBitstreamUnit* output_bitstream_ptr, uint32_t sz) {
    if (!output_bitstream_ptr || !sz) {
        return SVT_ErrorBadParameter;
    }

    assert(output_bitstream_ptr->buffer_av1 >= output_bitstream_ptr->buffer_begin_av1);
    const uint64_t  offset      = output_bitstream_ptr->buffer_av1 - output_bitstream_ptr->buffer_begin_av1;
    const uintptr_t old_address = (uintptr_t)output_bitstream_ptr->buffer_begin_av1;
    uint8_t*        new_buffer  = realloc(output_bitstream_ptr->buffer_begin_av1, sz);
    if (!new_buffer) {
        return SVT_ErrorInsufficientResources;
    }

    SVT_REMOVE_MEM_ENTRY((void*)old_address, SVT_N_PTR);
    SVT_ADD_MEM(new_buffer, sz, SVT_N_PTR);
    output_bitstream_ptr->size             = sz;
    output_bitstream_ptr->buffer_begin_av1 = new_buffer;
    output_bitstream_ptr->buffer_av1       = new_buffer + offset;
    return SVT_ErrorNone;
}

/********************************************************************************************************************************/
/********************************************************************************************************************************/
/********************************************************************************************************************************/
