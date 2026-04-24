/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

/*
 * SVT2 stub for av2/common/quant_common.h
 *
 * Contains only the subset of definitions from avm-a/av2/common/quant_common.h
 * that are needed by the AVM compatibility layer (avm_bitstream.c /
 * Av2SequenceHeader.h).  Full quantization tables and functions are omitted.
 */

#ifndef AVM_COMPAT_AV2_COMMON_QUANT_COMMON_H_
#define AVM_COMPAT_AV2_COMMON_QUANT_COMMON_H_
#include "enums.h"
#include "seg_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MINQ 0
#define QINDEX_BITS 9
#define QINDEX_BITS_UNEXT 8
#define MAXQ_8_BITS 255
#define MAXQ_OFFSET 24
#define MAXQ (255 + 4 * MAXQ_OFFSET)
#define MAXQ_10_BITS (255 + 2 * MAXQ_OFFSET)
#define QINDEX_RANGE (MAXQ - MINQ + 1)
#define QINDEX_RANGE_8_BITS (MAXQ_8_BITS - MINQ + 1)
#define QINDEX_RANGE_10_BITS (MAXQ_10_BITS - MINQ + 1)

// Total number of QM sets stored
#define QM_LEVEL_BITS 4
#define NUM_QM_LEVELS (1 << QM_LEVEL_BITS)
#define NUM_CUSTOM_QMS (NUM_QM_LEVELS - 1)
#define QM_TOTAL_SIZE (4 * 4 + 8 * 8 + 16 * 16 + 32 * 32 + 2 * (4 * 8 + 8 * 16 + 16 * 32 + 4 * 16 + 8 * 32 + 4 * 32))

#define TCQ_N_STATES_LOG 3
#define TCQ_N_STATES (1 << TCQ_N_STATES_LOG)
#define TCQ_MAX_STATES 8

/* -------------------------------------------------------------------------
 * Trellis coded quantization modes
 * ----------------------------------------------------------------------- */
enum {
    TCQ_DISABLE = 0, /* tcq off */
    TCQ_8ST     = 1, /* tcq on for every frame */
    TCQ_8ST_FR  = 2 /* tcq on for key/altref frames */
};

int32_t av2_dc_quant_QTX(int qindex, int delta, int base_dc_delta_q,
                         avm_bit_depth_t bit_depth);
int32_t av2_ac_quant_QTX(int qindex, int delta, int base_ac_delta_q,
                         avm_bit_depth_t bit_depth);

// TODO: remove static INLINE and move func defn to quant_common.c
static INLINE int av2_get_qindex(const struct segmentation* seg, int segment_id, int base_qindex,
                                 /*avm_bit_depth_t*/ int bit_depth) {
    if (segfeature_active(seg, segment_id, SEG_LVL_ALT_Q)) {
        const int data       = av2_get_segdata(seg, segment_id, SEG_LVL_ALT_Q);
        const int seg_qindex = base_qindex + data;

        // TODO: import bitdepth properly (move definition to another file)
        return clamp(seg_qindex, 0, bit_depth == 8 ? MAXQ_8_BITS : bit_depth == 10 ? MAXQ_10_BITS : MAXQ);
        //return clamp(seg_qindex, 0,
        //    bit_depth == AVM_BITS_8 ? MAXQ_8_BITS
        //    : bit_depth == AVM_BITS_10 ? MAXQ_10_BITS
        //    : MAXQ);
    } else {
        return base_qindex;
    }
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif /* AVM_COMPAT_AV2_COMMON_QUANT_COMMON_H_ */
