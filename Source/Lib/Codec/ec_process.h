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

#ifndef ec_process_h
#define ec_process_h

#include "definitions.h"

#include "sys_resource_manager.h"
#include "pic_buffer_desc.h"
#include "enc_inter_prediction.h"
#include "coding_unit.h"
#include "object.h"

/**************************************
 * Enc Dec Context
 **************************************/
typedef struct EntropyCodingContext {
    Dctor dctor;
    Fifo* enc_dec_input_fifo_ptr;
    Fifo* entropy_coding_output_fifo_ptr; // to packetization

    // MCP Context
    bool        is_16bit; //enable 10 bit encode in CL
    TOKENEXTRA* tok;
    MbModeInfo* mbmi;
    int         sb_index;
    /*!
     * cdef_transmitted[i] is true if CDEF strength for ith CDEF unit in the
     * current superblock has already been read from (decoder) / written to
     * (encoder) the bitstream; and false otherwise.
     * More detail:
     * 1. CDEF strength is transmitted only once per CDEF unit, in the 1st
     * non-skip coding block. So, we need this array to keep track of whether CDEF
     * strengths for the given CDEF units have been transmitted yet or not.
     * 2. Superblock size can be either 128x128 or 64x64, but CDEF unit size is
     * fixed to be 64x64. So, there may be 4 CDEF units within a superblock (if
     * superblock size is 128x128). Hence the array size is 4.
     * 3. In the current implementation, CDEF strength for this CDEF unit is
     * stored in the MB_MODE_INFO of the 1st block in this CDEF unit (inside
     * pcs->mi_grid_base).
     */
    bool cdef_transmitted[4];

    /**
   * \name Default values for the two restoration filters for each plane.
   * Default values for the two restoration filters for each plane.
   * These values are used as reference values when writing the bitstream. That
   * is, we transmit the delta between the actual values in
   * pcs->rst_info[plane].unit_info[runit_idx] and these reference values.
   */
    WienerInfo  wiener_info[MAX_PLANES];
    SgrprojInfo sgrproj_info[MAX_PLANES];
    // avm EC-side MACROBLOCK: heap-owned; it embeds CFL_CTX (avm layout), far too large for the stack.
    struct macroblock* av2x;

    
    uint8_t is_mi_coded[2][MAX_MIB_SQUARE]; //CHKN: note these are computed in MD, we can re-compute here or pass the info as storage from MD
    int     is_mi_coded_stride;


} EntropyCodingContext;

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_entropy_coding_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index);

void* svt_aom_entropy_coding_kernel(void* input_ptr);

#endif // ec_process_h
