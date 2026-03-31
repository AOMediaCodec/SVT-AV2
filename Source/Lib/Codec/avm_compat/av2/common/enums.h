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

#define FGM_ID_BITS 3
#define MAX_FGM_NUM (1 << FGM_ID_BITS)

// Maximum number of tile rows and tile columns
#define MAX_TILE_ROWS 64
#define MAX_TILE_COLS 64

// Cross-Component Sample Offset (CCSO)
#define CCSO_BLK_SIZE MAX_SB_SIZE_LOG2
#define CCSO_PADDING_SIZE 5
#define CCSO_BAND_NUM 64
#define CCSO_NUM_COMPONENTS 3

#define MAX_MFH_NUM 16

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
#define MAX_REF_MV_STACK_SIZE 6
#define MIN_MAX_DRL_BITS 1
#define MAX_MAX_DRL_BITS (MAX_REF_MV_STACK_SIZE - 1)

#define MAX_REF_BV_STACK_SIZE 4
#define MIN_MAX_IBC_DRL_BITS 1
#define MAX_MAX_IBC_DRL_BITS (MAX_REF_BV_STACK_SIZE - 1)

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

// frame transform mode
enum {
    ONLY_4X4, // use only 4x4 transform
    TX_MODE_LARGEST, // transform size is the largest possible for pu size
    TX_MODE_SELECT, // transform specified for each block
    TX_MODES,
} UENUM1BYTE(TX_MODE);

typedef TX_MODE TxMode;

#define INTER_REFS_PER_FRAME 7
#define MAX_NUM_LONG_TERM_FRAMES INTER_REFS_PER_FRAME

// log 2 of max 8 references per-frame (7 inter + 1 intra)
// log2(INTER_REFS_PER_FRAME + 1)
#define MAX_REFS_PER_FRAME_LOG2 3

// Note: It includes single and compound references. So, it can take values from
// NONE_FRAME to (MODE_CTX_REF_FRAMES - 1). Hence, it is not defined as an enum.
typedef int8_t             MV_REFERENCE_FRAME;
typedef MV_REFERENCE_FRAME MvReferenceFrame;

/* Start: From filter.h */
// TODO: Move to filter.h
typedef enum ATTRIBUTE_PACKED {
    EIGHTTAP_REGULAR,
    EIGHTTAP_SMOOTH,
    MULTITAP_SHARP,
    BILINEAR,
    INTERP_FILTERS_ALL,
    SWITCHABLE_FILTERS = BILINEAR,
    SWITCHABLE         = SWITCHABLE_FILTERS + 1, /* the last switchable one */
    EXTRA_FILTERS      = INTERP_FILTERS_ALL - SWITCHABLE_FILTERS,
} InterpFilter;

#define LOG_SWITCHABLE_FILTERS 2
/* End: From filter.h */

// From av2_common_int.h - TODO: move to cdef.h
#define CDEF_MAX_STRENGTHS 16

/* MI_SIZE_LOG2: log2 of the 4x4 MI coding unit (MI_SIZE = 4 pixels). */
// Min superblock size
#define MIN_SB_SIZE 64
#define MIN_SB_SIZE_LOG2 6

// Pixels per Mode Info (MI) unit
#define MI_SIZE_LOG2 2
#define MI_SIZE (1 << MI_SIZE_LOG2)

// MI-units per max superblock (MI Block - MIB)
#define MAX_MIB_SIZE_LOG2 (MAX_SB_SIZE_LOG2 - MI_SIZE_LOG2)
#define MAX_MIB_SIZE (1 << MAX_MIB_SIZE_LOG2)

// MI-units per min superblock
#define SB64_MIB_SIZE 16

#endif /* AVM_COMPAT_AV2_COMMON_ENUMS_H_ */
