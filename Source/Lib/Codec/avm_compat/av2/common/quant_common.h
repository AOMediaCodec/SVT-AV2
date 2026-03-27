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

/* -------------------------------------------------------------------------
 * Trellis coded quantization modes
 * ----------------------------------------------------------------------- */
enum {
    TCQ_DISABLE = 0, /* tcq off */
    TCQ_8ST     = 1, /* tcq on for every frame */
    TCQ_8ST_FR  = 2 /* tcq on for key/altref frames */
};

#endif /* AVM_COMPAT_AV2_COMMON_QUANT_COMMON_H_ */
