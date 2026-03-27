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
 * SVT2 stub for av2/common/enums.h
 *
 * Provides the profile/level/motion-mode enumerations and DRL constants
 * ported from avm-a/av2/common/enums.h for use in SVT2's AVM compatibility
 * layer (avm_bitstream.c / Av2SequenceHeader.h).
 *
 * Only the subset of enums actually referenced by the ported write-SPS path
 * is included here.
 */

#ifndef AVM_COMPAT_AV2_COMMON_ENUMS_H_
#define AVM_COMPAT_AV2_COMMON_ENUMS_H_

/* -------------------------------------------------------------------------
 * AV2 profile / level / layer constants  (avm-a/av2/common/enums.h)
 * ----------------------------------------------------------------------- */
#define AV2_PROFILE_BITS 5
#define AV2_LEVEL_BITS 5

#define MAX_NUM_TLAYERS 4
#define MAX_NUM_MLAYERS 8

typedef enum {
    MAIN_420_10_IP0 = 0,
    MAIN_420_10_IP1,
    MAIN_420_10_IP2,
    MAIN_420_10,
    MAIN_422_10,
    MAIN_444_10,
    AV2_MAX_PROFILES,
} BITSTREAM_PROFILE;

typedef enum {
    SEQ_LEVEL_2_0 = 0,
    SEQ_LEVEL_2_1,
    SEQ_LEVEL_3_0,
    SEQ_LEVEL_3_1,
    SEQ_LEVEL_4_0,
    SEQ_LEVEL_4_1,
    SEQ_LEVEL_5_0,
    SEQ_LEVEL_5_1,
    SEQ_LEVEL_5_2,
    SEQ_LEVEL_5_3,
    SEQ_LEVEL_6_0,
    SEQ_LEVEL_6_1,
    SEQ_LEVEL_6_2,
    SEQ_LEVEL_6_3,
    SEQ_LEVEL_7_0,
    SEQ_LEVEL_7_1,
    SEQ_LEVEL_7_2,
    SEQ_LEVEL_7_3,
    SEQ_LEVEL_8_0,
    SEQ_LEVEL_8_1,
    SEQ_LEVEL_8_2,
    SEQ_LEVEL_8_3,
    AV2_SEQ_LEVELS,
    AV2_SEQ_LEVEL_MAX = 31,
} AV2_LEVEL;

/* -------------------------------------------------------------------------
 * DRL / IBC-DRL stack size and bit-depth limits
 * ----------------------------------------------------------------------- */
#define AV2_MAX_REF_MV_STACK_SIZE 6
#define AV2_MIN_MAX_DRL_BITS 1
#define AV2_MAX_MAX_DRL_BITS (AV2_MAX_REF_MV_STACK_SIZE - 1)

#define AV2_MAX_REF_BV_STACK_SIZE 4
#define AV2_MIN_MAX_IBC_DRL_BITS 1
#define AV2_MAX_MAX_IBC_DRL_BITS (AV2_MAX_REF_BV_STACK_SIZE - 1)

/* -------------------------------------------------------------------------
 * AV2 motion modes  (avm-a/av2/common/enums.h)
 * AV2_ prefix avoids collision with SVT2's SIMPLE_TRANSLATION / MOTION_MODES
 * in definitions.h.  avm_bitstream.c sets up local aliases as needed.
 * ----------------------------------------------------------------------- */
typedef enum {
    AV2_SIMPLE_TRANSLATION = 0,
    AV2_INTERINTRA,
    AV2_WARP_EXTEND,
    AV2_WARP_CAUSAL,
    AV2_WARP_DELTA,
    AV2_MOTION_MODES,
} AV2_MOTION_MODE;

#endif /* AVM_COMPAT_AV2_COMMON_ENUMS_H_ */
