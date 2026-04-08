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

/*!\brief Decorator indicating that given struct/union/enum is packed */
#ifndef ATTRIBUTE_PACKED
#if defined(__GNUC__) && __GNUC__
#define ATTRIBUTE_PACKED __attribute__((packed))
#elif defined(_MSC_VER)
#define ATTRIBUTE_PACKED
#else
#define ATTRIBUTE_PACKED
#endif
#endif /* ATTRIBUTE_PACKED */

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
#if REMOVE_AV1_EC
#define PROFILE_BITS 5
#define LEVEL_BITS 5
#else
#define AV2_PROFILE_BITS 5
#define AV2_LEVEL_BITS 5
#endif

#define MAX_NUM_TLAYERS 4
#define MAX_NUM_MLAYERS 8

#if REMOVE_AV1_EC
 // Refer to Table A.4 in annexA.c
enum {
    MAIN_420_10_IP0,
    MAIN_420_10_IP1,
    MAIN_420_10_IP2,
    MAIN_422_10_IP1,
    MAIN_444_10_IP1,
    RESERVED_PROFILES_START,
    CONFIGURABLE = 31,
    MAX_PROFILES,
} SENUM1BYTE(BITSTREAM_PROFILE);

enum {
    SEQ_LEVEL_2_0,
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
    SEQ_LEVELS,
    SEQ_LEVEL_MAX = 31
} UENUM1BYTE(AV2_LEVEL);
#else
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
#endif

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
 * AV2_ prefix avoids collision with SVT2's SV1_SIMPLE_TRANSLATION / SV1_MOTION_MODES (definitions.h).
 * in definitions.h.  avm_bitstream.c sets up local aliases as needed.
 * ----------------------------------------------------------------------- */
typedef enum {
    SIMPLE_TRANSLATION = 0,
    INTERINTRA,
    WARP_EXTEND,
    WARP_CAUSAL,
    WARP_DELTA,
    MOTION_MODES,
} MOTION_MODE;

#if NEW_FRAME_CTX
enum { II_DC_PRED, II_V_PRED, II_H_PRED, II_SMOOTH_PRED, INTERINTRA_MODES } UENUM1BYTE(INTERINTRA_MODE);

typedef INTERINTRA_MODE InterIntraMode;

enum {
    COMPOUND_AVERAGE,
    COMPOUND_WEDGE,
    COMPOUND_DIFFWTD,
    COMPOUND_TYPES,
    MASKED_COMPOUND_TYPES = 2,
} UENUM1BYTE(COMPOUND_TYPE);

typedef COMPOUND_TYPE CompoundType;
#endif

// frame transform mode
enum {
    ONLY_4X4, // use only 4x4 transform
    TX_MODE_LARGEST, // transform size is the largest possible for pu size
    TX_MODE_SELECT, // transform specified for each block
    TX_MODES,
} UENUM1BYTE(TX_MODE);

typedef TX_MODE TxMode;

#if NEW_FRAME_CTX // TX size
// block transform size
#ifdef _MSC_VER
typedef uint8_t TxSize;

enum ATTRIBUTE_PACKED {
#else
typedef enum ATTRIBUTE_PACKED {
#endif
    SV1_TX_4X4, // 4x4 transform
    SV1_TX_8X8, // 8x8 transform
    SV1_TX_16X16, // 16x16 transform
    SV1_TX_32X32, // 32x32 transform
    SV1_TX_64X64, // 64x64 transform
    SV1_TX_4X8, // 4x8 transform
    SV1_TX_8X4, // 8x4 transform
    SV1_TX_8X16, // 8x16 transform
    SV1_TX_16X8, // 16x8 transform
    SV1_TX_16X32, // 16x32 transform
    SV1_TX_32X16, // 32x16 transform
    SV1_TX_32X64, // 32x64 transform
    SV1_TX_64X32, // 64x32 transform
    SV1_TX_4X16, // 4x16 transform
    SV1_TX_16X4, // 16x4 transform
    SV1_TX_8X32, // 8x32 transform
    SV1_TX_32X8, // 32x8 transform
    SV1_TX_16X64, // 16x64 transform
    SV1_TX_64X16, // 64x16 transform
    SV1_TX_SIZES_ALL, // Includes rectangular transforms
    SV1_TX_SIZES         = SV1_TX_4X8, // Does NOT include rectangular transforms
    SV1_TX_SIZES_LARGEST = SV1_TX_64X64,
    SV1_TX_INVALID       = 255 // Invalid transform size

#ifdef _MSC_VER
};
#else
} TxSize;
#endif

// block transform size
enum {
    TX_4X4, // 4x4 transform
    TX_8X8, // 8x8 transform
    TX_16X16, // 16x16 transform
    TX_32X32, // 32x32 transform
    TX_64X64, // 64x64 transform
    TX_4X8, // 4x8 transform
    TX_8X4, // 8x4 transform
    TX_8X16, // 8x16 transform
    TX_16X8, // 16x8 transform
    TX_16X32, // 16x32 transform
    TX_32X16, // 32x16 transform
    TX_32X64, // 32x64 transform
    TX_64X32, // 64x32 transform
    TX_4X16, // 4x16 transform
    TX_16X4, // 16x4 transform
    TX_8X32, // 8x32 transform
    TX_32X8, // 32x8 transform
    TX_16X64, // 16x64 transform
    TX_64X16, // 64x16 transform
    TX_4X32, // 4x32 transform
    TX_32X4, // 32x4 transform
    TX_8X64, // 8x64 transform
    TX_64X8, // 64x8 transform
    TX_4X64, // 4x64 transform
    TX_64X4, // 64x4 transform
    TX_SIZES_ALL, // Includes rectangular transforms
    TX_SIZES         = TX_4X8, // Does NOT include rectangular transforms
    TX_SIZES_LARGEST = TX_64X64,
    TX_INVALID       = 255 // Invalid transform size
} UENUM1BYTE(TX_SIZE);

//  Baseline transform partition types
//
//  Square:
//  NONE           SPLIT
//  +-------+      +---+---+
//  |       |      |   |   |
//  |       |      +---+---+
//  |       |      |   |   |
//  +-------+      +---+---+
//
//
//  Rectangular:
//  NONE                  SPLIT
//  +--------------+      +-------+-------+
//  |              |      |       |       |
//  |              |      +       +       +
//  |              |      |       |       |
//  +--------------+      +-------+-------+
//
//  Extended transform partition types (square and rect are the same)
//
//  NONE           SPLIT
//  +-------+      +---+---+
//  |       |      |   |   |
//  |       |      +---+---+
//  |       |      |   |   |
//  +-------+      +---+---+
//
//  HORZ            VERT
//  +-------+      +---+---+
//  |       |      |   |   |
//  +-------+      |   |   |
//  |       |      |   |   |
//  +-------+      +---+---+
//
//  HORZ4          VERT4
//  +-------+      +--+--+--+--+
//  |       |      |  |  |  |  |
//  +-------+      |  |  |  |  |
//  |       |      |  |  |  |  |
//  +-------+      |  |  |  |  |
//  |       |      +--+--+--+--+
//  +-------+
//  |       |
//  +-------+
//
//  HORZ5          VERT5
//  +---+---+      +--+----+--+
//  |   |   |      |  |    |  |
//  +---+---+      +--+    +--+
//  |       |      |  |    |  |
//  |       |      +--+----+--+
//  +---+---+
//  |   |   |
//  +---+---+
enum {
    TX_PARTITION_NONE,
    TX_PARTITION_SPLIT,
    TX_PARTITION_HORZ,
    TX_PARTITION_VERT,
    TX_PARTITION_HORZ4,
    TX_PARTITION_VERT4,
    TX_PARTITION_HORZ5,
    TX_PARTITION_VERT5,
    TX_PARTITION_TYPES,
    TX_PARTITION_INVALID = 255
} UENUM1BYTE(TX_PARTITION_TYPE);

enum {
    CCTX_NONE, // No cross chroma transform
    CCTX_45, // 45 degrees rotation (Haar transform)
    CCTX_30, // 30 degrees rotation
    CCTX_60, // 60 degrees rotation
    CCTX_MINUS45, // -45 degrees rotation
    CCTX_MINUS30, // -30 degrees rotation
    CCTX_MINUS60, // -60 degrees rotation
    CCTX_TYPES,
    CCTX_START = CCTX_NONE + 1,
} UENUM1BYTE(CctxType);

enum {
    DCT_DCT, // DCT in both horizontal and vertical
    ADST_DCT, // ADST in vertical, DCT in horizontal
    DCT_ADST, // DCT in vertical, ADST in horizontal
    ADST_ADST, // ADST in both directions
    FLIPADST_DCT, // FLIPADST in vertical, DCT in horizontal
    DCT_FLIPADST, // DCT in vertical, FLIPADST in horizontal
    FLIPADST_FLIPADST, // FLIPADST in both directions
    ADST_FLIPADST, // ADST in vertical, FLIPADST in horizontal
    FLIPADST_ADST, // FLIPADST in vertical, ADST in horizontal
    IDTX, // Identity in both directions
    V_DCT, // DCT in vertical, identity in horizontal
    H_DCT, // Identity in vertical, DCT in horizontal
    V_ADST, // ADST in vertical, identity in horizontal
    H_ADST, // Identity in vertical, ADST in horizontal
    V_FLIPADST, // FLIPADST in vertical, identity in horizontal
    H_FLIPADST, // Identity in vertical, FLIPADST in horizontal
    TX_TYPES,
    INVALID_TX_TYPE,
    DCT_ADST_TX_MASK = 0x000F, // Either DCT or ADST in each direction
} UENUM2BYTE(TX_TYPE);

typedef TX_TYPE TxType;
#endif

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

#if NEW_FRAME_CTX
#define SWITCHABLE_FILTER_CONTEXTS ((SWITCHABLE_FILTERS + 1) * 4)
#define INTER_FILTER_COMP_OFFSET (SWITCHABLE_FILTERS + 1)
#define INTER_FILTER_DIR_OFFSET ((SWITCHABLE_FILTERS + 1) * 2)
#endif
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

#if NEW_FRAME_CTX // Block sizes and partitions
// Note: Some enums use the attribute 'packed' to use smallest possible integer
// type, so that we can save memory when they are used in structs/arrays.
typedef enum ATTRIBUTE_PACKED {
    SV1_BLOCK_4X4,
    SV1_BLOCK_4X8,
    SV1_BLOCK_8X4,
    SV1_BLOCK_8X8,
    SV1_BLOCK_8X16,
    SV1_BLOCK_16X8,
    SV1_BLOCK_16X16,
    SV1_BLOCK_16X32,
    SV1_BLOCK_32X16,
    SV1_BLOCK_32X32,
    SV1_BLOCK_32X64,
    SV1_BLOCK_64X32,
    SV1_BLOCK_64X64,
    SV1_BLOCK_64X128,
    SV1_BLOCK_128X64,
    SV1_BLOCK_128X128,
    SV1_BLOCK_4X16,
    SV1_BLOCK_16X4,
    SV1_BLOCK_8X32,
    SV1_BLOCK_32X8,
    SV1_BLOCK_16X64,
    SV1_BLOCK_64X16,
    SV1_BLOCK_SIZES_ALL,
    SV1_BLOCK_SIZES   = SV1_BLOCK_4X16,
    SV1_BLOCK_INVALID = 255,
    SV1_BLOCK_LARGEST = (SV1_BLOCK_SIZES - 1)
} BlockSize;

// Note: Some enums use the attribute 'packed' to use smallest possible integer
// type, so that we can save memory when they are used in structs/arrays.
typedef enum ATTRIBUTE_PACKED {
    BLOCK_4X4,
    BLOCK_4X8,
    BLOCK_8X4,
    BLOCK_8X8,
    BLOCK_8X16,
    BLOCK_16X8,
    BLOCK_16X16,
    BLOCK_16X32,
    BLOCK_32X16,
    BLOCK_32X32,
    BLOCK_32X64,
    BLOCK_64X32,
    BLOCK_64X64,
    BLOCK_64X128,
    BLOCK_128X64,
    BLOCK_128X128,
    BLOCK_128X256,
    BLOCK_256X128,
    BLOCK_256X256,
    BLOCK_4X16,
    BLOCK_16X4,
    BLOCK_8X32,
    BLOCK_32X8,
    BLOCK_16X64,
    BLOCK_64X16,
    BLOCK_4X32,
    BLOCK_32X4,
    BLOCK_8X64,
    BLOCK_64X8,
    BLOCK_SIZES_ALL,
    BLOCK_LARGEST = BLOCK_256X256,
    BLOCK_SIZES   = BLOCK_4X32,
    BLOCK_INVALID = 255,
} BLOCK_SIZE;

typedef enum ATTRIBUTE_PACKED {
    SV1_PARTITION_NONE,
    SV1_PARTITION_HORZ,
    SV1_PARTITION_VERT,
    SV1_PARTITION_SPLIT,
    SV1_PARTITION_HORZ_A, // HORZ split and the top partition is split again
    SV1_PARTITION_HORZ_B, // HORZ split and the bottom partition is split again
    SV1_PARTITION_VERT_A, // VERT split and the left partition is split again
    SV1_PARTITION_VERT_B, // VERT split and the right partition is split again
    SV1_PARTITION_HORZ_4, // 4:1 horizontal partition
    SV1_PARTITION_VERT_4, // 4:1 vertical partition
    SV1_EXT_PARTITION_TYPES,
    SV1_PARTITION_TYPES   = SV1_PARTITION_SPLIT + 1,
    SV1_PARTITION_INVALID = 255
} PartitionType;

//  Partition types.  R: Recursive
//
//  NONE          HORZ          VERT          SPLIT
//  +-------+     +-------+     +---+---+     +---+---+
//  |       |     |       |     |   |   |     | R | R |
//  |       |     +-------+     |   |   |     +---+---+
//  |       |     |       |     |   |   |     | R | R |
//  +-------+     +-------+     +---+---+     +---+---+
//
//  HORZ_3                 VERT_3
//  +---------------+       +---+------+---+
//  |               |       |   |      |   |
//  +---------------+       |   |      |   |
//  |       |       |       |   |______|   |
//  |       |       |       |   |      |   |
//  +---------------+       |   |      |   |
//  |               |       |   |      |   |
//  +---------------+       +---+------+---+
//  HORZ_4A                 HORZ_4B
//  +---------------+       +---------------+
//  |               |       |               |
//  +---------------+       +---------------+
//  |               |       |               |
//  |               |       |               |
//  +---------------+       |               |
//  |               |       |               |
//  |               |       +---------------+
//  |               |       |               |
//  |               |       |               |
//  +---------------+       +---------------+
//  |               |       |               |
//  +---------------+       +---------------+
//
//  VERT_4A                                 VERT_4B
//  +-------------------------+          +-------------------------+
//  |   |      |          |   |          |   |          |      |   |
//  |   |      |          |   |          |   |          |      |   |
//  |   |      |          |   |          |   |          |      |   |
//  +-------------------------+          +-------------------------+
enum {
    PARTITION_NONE,
    PARTITION_HORZ,
    PARTITION_VERT,
    PARTITION_HORZ_3, // 3 horizontal sub-partitions with ratios 4:1, 2:1 and 4:1
    PARTITION_VERT_3, // 3 vertical sub-partitions with ratios 4:1, 2:1 and 4:1
    PARTITION_HORZ_4A, // 4 horizontal uneven sub-partitions (1:2:4:1).
    PARTITION_HORZ_4B, // 4 horizontal uneven sub-partitions (1:4:2:1).
    PARTITION_VERT_4A, // 4 vertical uneven sub-partitions (1:2:4:1).
    PARTITION_VERT_4B, // 4 vertical uneven sub-partitions (1:4:2:1).
    PARTITION_SPLIT,
    EXT_PARTITION_TYPES = PARTITION_SPLIT,
    ALL_PARTITION_TYPES = EXT_PARTITION_TYPES + 1,
    PARTITION_TYPES     = PARTITION_VERT + 1,
    PARTITION_INVALID   = 255
} UENUM1BYTE(PARTITION_TYPE);

// Rectangular partition types.
enum { HORZ = 0, VERT, NUM_RECT_PARTS, RECT_INVALID = NUM_RECT_PARTS } UENUM1BYTE(RECT_PART_TYPE);

// Uneven 4-way partition types.
enum {
    UNEVEN_4A = 0,
    UNEVEN_4B,
    NUM_UNEVEN_4WAY_PARTS,
} UENUM1BYTE(UNEVEN_4WAY_PART_TYPE);

enum {
    SHARED_PART = 0,
    LUMA_PART   = 1,
    CHROMA_PART = 2,
    TREES_TYPES,
} UENUM1BYTE(TREE_TYPE);

enum {
    INTRA_REGION             = 0,
    MIXED_INTER_INTRA_REGION = 1,
    REGION_TYPES             = 2,
} UENUM1BYTE(REGION_TYPE);
#endif

#if NEW_FRAME_CTX // Prediction types
// Note: All directional predictors must be between SV1_V_PRED and SV1_D67_PRED (both
// inclusive).
typedef enum ATTRIBUTE_PACKED {
    SV1_DC_PRED, // Average of above and left pixels
    SV1_V_PRED, // Vertical
    SV1_H_PRED, // Horizontal
    SV1_D45_PRED, // Directional 45  degree
    SV1_D135_PRED, // Directional 135 degree
    SV1_D113_PRED, // Directional 113 degree
    SV1_D157_PRED, // Directional 157 degree
    SV1_D203_PRED, // Directional 203 degree
    SV1_D67_PRED, // Directional 67  degree
    SV1_SMOOTH_PRED, // Combination of horizontal and vertical interpolation
    SV1_SMOOTH_V_PRED, // Vertical interpolation
    SV1_SMOOTH_H_PRED, // Horizontal interpolation
    SV1_PAETH_PRED, // Predict from the direction of smallest gradient
#if !CONFIG_NEW_INTER_MODES
    SV1_NEARESTMV,
#endif
    SV1_NEARMV,
    SV1_GLOBALMV,
    SV1_NEWMV,
// Compound ref compound modes
#if !CONFIG_NEW_INTER_MODES
    SV1_NEAREST_NEARESTMV,
#endif
    SV1_NEAR_NEARMV,
#if !CONFIG_NEW_INTER_MODES
    SV1_NEAREST_NEWMV,
    SV1_NEW_NEARESTMV,
#endif
    SV1_NEAR_NEWMV,
    SV1_NEW_NEARMV,
    SV1_GLOBAL_GLOBALMV,
    SV1_NEW_NEWMV,
#if CONFIG_OPTFLOW_REFINEMENT
    SV1_NEAR_NEARMV_OPTFLOW,
    SV1_NEAR_NEWMV_OPTFLOW,
    SV1_NEW_NEARMV_OPTFLOW,
    SV1_NEW_NEWMV_OPTFLOW,
#if CONFIG_JOINT_MVD
    SV1_JOINT_NEWMV_OPTFLOW,
#endif
#endif
    SV1_MB_MODE_COUNT,
    SV1_INTRA_MODE_START = SV1_DC_PRED,
#if CONFIG_NEW_INTER_MODES
    SV1_INTRA_MODE_END = SV1_NEARMV,
#else
    SV1_INTRA_MODE_END = SV1_NEARESTMV,
#endif
    SV1_INTRA_MODE_NUM = SV1_INTRA_MODE_END - SV1_INTRA_MODE_START,
#if CONFIG_NEW_INTER_MODES
    SV1_SINGLE_INTER_MODE_START = SV1_NEARMV,
    SV1_SINGLE_INTER_MODE_END   = SV1_NEAR_NEARMV,
#else
    SV1_SINGLE_INTER_MODE_START = SV1_NEARESTMV,
    SV1_SINGLE_INTER_MODE_END   = SV1_NEAREST_NEARESTMV,
#endif
    SV1_SINGLE_INTER_MODE_NUM = SV1_SINGLE_INTER_MODE_END - SV1_SINGLE_INTER_MODE_START,
#if CONFIG_NEW_INTER_MODES
    SV1_COMP_INTER_MODE_START = SV1_NEAR_NEARMV,
#else
    SV1_COMP_INTER_MODE_START = SV1_NEAREST_NEARESTMV,
#endif
    SV1_COMP_INTER_MODE_END = SV1_MB_MODE_COUNT,
    SV1_COMP_INTER_MODE_NUM = SV1_COMP_INTER_MODE_END - SV1_COMP_INTER_MODE_START,
#if CONFIG_OPTFLOW_REFINEMENT
    SV1_COMP_OPTFLOW_MODE_START  = SV1_NEAR_NEARMV_OPTFLOW,
    SV1_INTER_COMPOUND_REF_TYPES = SV1_COMP_OPTFLOW_MODE_START - SV1_COMP_INTER_MODE_START,
#endif
    SV1_INTRA_MODES   = SV1_PAETH_PRED + 1, // SV1_PAETH_PRED has to be the last intra mode.
    SV1_INTRA_INVALID = SV1_MB_MODE_COUNT, // For uv_mode in inter blocks
} PredictionMode;

// Note: All directional predictors must be between V_PRED and D67_PRED (both
// inclusive).
enum {
    DC_PRED, // Average of above and left pixels
    V_PRED, // Vertical
    H_PRED, // Horizontal
    D45_PRED, // Directional 45  degree
    D135_PRED, // Directional 135 degree
    D113_PRED, // Directional 113 degree
    D157_PRED, // Directional 157 degree
    D203_PRED, // Directional 203 degree
    D67_PRED, // Directional 67  degree
    SMOOTH_PRED, // Combination of horizontal and vertical interpolation
    SMOOTH_V_PRED, // Vertical interpolation
    SMOOTH_H_PRED, // Horizontal interpolation
    PAETH_PRED, // Predict from the direction of smallest gradient
    NEARMV,
    GLOBALMV,
    NEWMV,
    WARPMV, // WARPMV mode (original WARPMV)
    WARP_NEWMV, // WARP_NEWMV mode (original warp modes under NEWMV)
    // Compound ref compound modes
    NEAR_NEARMV,
    NEAR_NEWMV,
    NEW_NEARMV,
    GLOBAL_GLOBALMV,
    NEW_NEWMV,
    JOINT_NEWMV,
    NEAR_NEARMV_OPTFLOW,
    NEAR_NEWMV_OPTFLOW,
    NEW_NEARMV_OPTFLOW,
    NEW_NEWMV_OPTFLOW,
    JOINT_NEWMV_OPTFLOW,
    MB_MODE_COUNT,
    INTRA_MODE_START         = DC_PRED,
    INTRA_MODE_END           = NEARMV,
    DIR_MODE_START           = V_PRED,
    DIR_MODE_END             = D67_PRED + 1,
    INTRA_MODE_NUM           = INTRA_MODE_END - INTRA_MODE_START,
    SINGLE_INTER_MODE_START  = NEARMV,
    SINGLE_INTER_MODE_END    = NEAR_NEARMV,
    SINGLE_INTER_MODE_NUM    = SINGLE_INTER_MODE_END - SINGLE_INTER_MODE_START,
    COMP_INTER_MODE_START    = NEAR_NEARMV,
    COMP_INTER_MODE_END      = MB_MODE_COUNT,
    COMP_INTER_MODE_NUM      = COMP_INTER_MODE_END - COMP_INTER_MODE_START,
    COMP_OPTFLOW_MODE_START  = NEAR_NEARMV_OPTFLOW,
    INTER_COMPOUND_REF_TYPES = COMP_OPTFLOW_MODE_START - COMP_INTER_MODE_START,
    INTER_MODE_START         = NEARMV,
    INTER_MODE_END           = MB_MODE_COUNT,
    INTRA_MODES              = PAETH_PRED + 1, // PAETH_PRED has to be the last intra mode.
    INTRA_INVALID            = MB_MODE_COUNT, // For uv_mode in inter blocks
    MODE_INVALID             = 255
} UENUM1BYTE(PREDICTION_MODE);

enum {
    UV_DC_PRED, // Average of above and left pixels
    UV_V_PRED, // Vertical
    UV_H_PRED, // Horizontal
    UV_D45_PRED, // Directional 45  degree
    UV_D135_PRED, // Directional 135 degree
    UV_D113_PRED, // Directional 113 degree
    UV_D157_PRED, // Directional 157 degree
    UV_D203_PRED, // Directional 203 degree
    UV_D67_PRED, // Directional 67  degree
    UV_SMOOTH_PRED, // Combination of horizontal and vertical interpolation
    UV_SMOOTH_V_PRED, // Vertical interpolation
    UV_SMOOTH_H_PRED, // Horizontal interpolation
    UV_PAETH_PRED, // Predict from the direction of smallest gradient
    UV_CFL_PRED, // Chroma-from-Luma
    UV_INTRA_MODES,
    UV_MODE_INVALID, // For uv_mode in inter blocks
} UENUM1BYTE(UV_PREDICTION_MODE);

typedef UV_PREDICTION_MODE UvPredictionMode;

enum {
    CFL_EXPLICIT, // av2 cfl
    CFL_DERIVED_ALPHA, // implicit CfL mode with derived scaling factor
    CFL_MULTI_PARAM, // multi hypothesis cross component prediction
    CFL_TYPE_COUNT, // CfL mode type count
} UENUM1BYTE(CFL_TYPE);
#endif

#if NEW_FRAME_CTX // Plane types
typedef enum ATTRIBUTE_PACKED { PLANE_Y, PLANE_U, PLANE_V, MAX_PLANES } Plane;

typedef enum ATTRIBUTE_PACKED { PLANE_TYPE_Y, PLANE_TYPE_UV, PLANE_TYPES } PlaneType;

#define CFL_ALPHABET_SIZE_LOG2 3
#define CFL_ALPHABET_SIZE (1 << CFL_ALPHABET_SIZE_LOG2)
#define CFL_IDX_U(idx) (idx >> CFL_ALPHABET_SIZE_LOG2)
#define CFL_IDX_V(idx) (idx & (CFL_ALPHABET_SIZE - 1))

enum { CFL_PRED_U, CFL_PRED_V, CFL_PRED_PLANES } UENUM1BYTE(CFL_PRED_TYPE);

typedef CFL_PRED_TYPE CflPredType;

enum { CFL_SIGN_ZERO, CFL_SIGN_NEG, CFL_SIGN_POS, CFL_SIGNS } UENUM1BYTE(CFL_SIGN_TYPE);

typedef CFL_SIGN_TYPE CflSignType;

enum { CFL_DISALLOWED, CFL_ALLOWED, CFL_ALLOWED_TYPES } UENUM1BYTE(CFL_ALLOWED_TYPE);

typedef CFL_ALLOWED_TYPE CflAllowedType;

enum { MHCCP_DISALLOWED, MHCCP_ALLOWED, MHCCP_ALLOWED_TYPES } UENUM1BYTE(MHCCP_ALLOWED_TYPE);

enum {
    CFL_DISALLOWED_FOR_CHROMA,
    CFL_ALLOWED_FOR_CHROMA,
    CFL_ALLOWED_TYPES_FOR_SDP
} UENUM1BYTE(CFL_ALLOWED_FOR_SDP_TYPE);

// CFL_SIGN_ZERO,CFL_SIGN_ZERO is invalid
#define CFL_JOINT_SIGNS (CFL_SIGNS * CFL_SIGNS - 1)
// CFL_SIGN_U is equivalent to (js + 1) / 3 for js in 0 to 8
#define CFL_SIGN_U(js) (((js + 1) * 11) >> 5)
// CFL_SIGN_V is equivalent to (js + 1) % 3 for js in 0 to 8
#define CFL_SIGN_V(js) ((js + 1) - CFL_SIGNS * CFL_SIGN_U(js))

// There is no context when the alpha for a given plane is zero.
// So there are 2 fewer contexts than joint signs.
#define CFL_ALPHA_CONTEXTS (CFL_JOINT_SIGNS + 1 - CFL_SIGNS)
#define CFL_CONTEXT_U(js) (js + 1 - CFL_SIGNS)
// Also, the contexts are symmetric under swapping the planes.
#define CFL_CONTEXT_V(js) (CFL_SIGN_V(js) * CFL_SIGNS + CFL_SIGN_U(js) - CFL_SIGNS)
#endif

#if NEW_FRAME_CTX
#define INTER_MODE_CONTEXTS 5
#define DRL_MODE_CONTEXTS INTER_MODE_CONTEXTS

#define INTER_COMPOUND_SAME_REFS_TYPES (INTER_COMPOUND_REF_TYPES - 2)

// The warpmv and warpmv_new mode is signalled as a separate flag
// So the number of remaining modes to be signalled is (SINGLE_INTER_MODE_NUM-2)
#define INTER_SINGLE_MODES (SINGLE_INTER_MODE_NUM - 2)

#define WARPMV_MODE_CONTEXT 5
#define OPFL_MODE_CONTEXTS 2

#define NUM_CTX_IS_JOINT 2
#define NUM_OPTIONS_IS_JOINT 2
#define NUM_CTX_NON_JOINT_TYPE INTER_MODE_CONTEXTS
#define NUM_OPTIONS_NON_JOINT_TYPE 5
#define NUM_CTX_JOINT_TYPE 1
#define NUM_OPTIONS_JOINT_TYPE 2

#define AMVD_MODE_CONTEXTS 3
#define NUM_AMVD_MODES 9

// Number of supported factors for compound weighted prediction
#define MAX_CWP_NUM 5
// maximum value for the supported factors
#define CWP_MAX 20
// minimum value for the supported factors
#define CWP_MIN -4
// Weighting factor for simple averge prediction
#define CWP_EQUAL 8
#define CWP_WEIGHT_BITS 4
#define MAX_CWP_CONTEXTS 2

// Supported scale modes for JOINT_NEWMV
#define JOINT_NEWMV_SCALE_FACTOR_CNT 5
// Supoorted scale modes for JOINT_AMVDNEWMV
#define JOINT_AMVD_SCALE_FACTOR_CNT 3

// Macros related to joint shell signaling
#define FIRST_SHELL_CLASS 8
#define SECOND_SHELL_CLASS 8

// Macros related to wedge angle signaling
#define WEDGE_QUADS 4
#define QUAD_WEDGE_ANGLES 5
#define NUM_WEDGE_DIST 4

// Macros related to luma and chroma intra mode signaling
#define LUMA_INTRA_MODE_INDEX_COUNT 8
#define LUMA_INTRA_MODE_OFFSET_COUNT 6
#define CHROMA_INTRA_MODE_INDEX_COUNT 8

#define WARP_CAUSAL_MODE_CTX 4
#define WARP_REF_CONTEXTS 1

#define WARP_EXTEND_CTX 3

// Explicit BAWP scaling factor counts
#define EXPLICIT_BAWP_SCALE_CNT 2
// Explicit BAWP scaling factor context counts
#define BAWP_SCALES_CTX_COUNT 3

// Group size from mapping block size to tx partition context
#define TXFM_SPLIT_GROUP 9
typedef uint16_t TXFM_CONTEXT;

#define TIP_CONTEXTS 3
#define TIP_PRED_MODES 2

enum {
    PALETTE_MAP,
    COLOR_MAP_TYPES,
} UENUM1BYTE(COLOR_MAP_TYPE);

// Number of colors in a palette are from 2 to 8 inclusive.
// Hence total 7 options.
#define PALETTE_SIZES 7
#define PALETTE_COLORS 8

#define INTRA_INTER_CONTEXTS 4
#define COMP_INTER_CONTEXTS 5
#define REF_CONTEXTS 3

#define FSC_MODES 2

#define TX_PARTITION_TYPE_NUM (TX_PARTITION_TYPES - 1)
#define TX_PARTITION_TYPE_NUM_VERT_AND_HORZ 14
#define TX_PARTITION_TYPE_NUM_VERT_OR_HORZ 3
#define TX_PARTITION_DIRS 2 // Horizontal and vertical.

#define COMP_GROUP_IDX_CONTEXTS 12
#define SKIP_CONTEXTS 6
#define SKIP_MODE_CONTEXTS 3
#define INTRABC_CONTEXTS 3
#define NUM_ALLOWED_BV_PRECISIONS 2
#define NUM_BV_PRECISION_CONTEXTS 1

#define MAX_LR_FLEX_SWITCHABLE_BITS 3

// Multiple reference line selection for intra prediction
#define MRL_LINE_NUMBER 4
#define Y_MODE_CONTEXTS 3
#define INTRA_MODE_SETS 4
#define UV_MODE_CONTEXTS 2
#define CFL_CONTEXTS 3

// Intra Secondary Transform
// - STX_TYPES: number of IST types (including none) to be signaled before
//   signaling the IST set index. STX_TYPES-1 is the number of IST kernels
//   within each IST set
// - IST_SET_SIZE: number of IST sets for 4x4 DCT_DCT, 4x4 ADST_ADST, and 8x8
//   DCT_DCT
// - IST_REDUCED_SET_SIZE: number of IST sets for 8x8 ADST_ADST
// - IST_4x4_SET_SIZE: number of all 4x4 IST sets (DCT_DCT + ADST_ADST)
// - IST_8x8_SET_SIZE: number of all 8x8 IST sets (DCT_DCT + ADST_ADST)
#define STX_TYPES 4
#define STX_PRED_CTXS 2
#define IST_SET_SIZE 7
#define IST_REDUCED_SET_SIZE 4
#define IST_4x4_SET_SIZE (IST_SET_SIZE + IST_SET_SIZE)
#define IST_8x8_SET_SIZE (IST_SET_SIZE + IST_REDUCED_SET_SIZE)

// Cross-Component Sample Offset (CCSO)
#define CFL_MHCCP_SWITCH_NUM 2
#define MHCCP_MODE_NUM 3
#define MHCCP_CONTEXT_GROUP_SIZE 4

#define PARTITION_PLOFFSET 4 // number of probability models per block size
#define PARTITION_BLOCK_SIZES BLOCK_SIZES
#define SQUARE_SPLIT_CONTEXTS (2 * PARTITION_PLOFFSET)

// Extended SDP is only allowed for block samples >= 64 and <= 1024. The allowed
// block size group is 64, 128, 256, 512, 1024, so the number of block size
// group is 5 in total.
#define INTER_SDP_BSIZE_GROUP 4
#define INTER_SDP_MAX_BLOCK_SIZE 64

// Number of supported factors for TIP weights
#define MAX_TIP_WTD_NUM 8
#define TIP_EQUAL_WTD 8
#define TIP_SINGLE_WTD 16
#define MAX_AMVD_INDEX 8

#define DELTA_Q_SMALL 7
#define DELTA_Q_SMALL_MINUS_2 (DELTA_Q_SMALL - 2)
#define DELTA_Q_PROBS (DELTA_Q_SMALL)
#define DEFAULT_DELTA_Q_RES_PERCEPTUAL 4
#define DEFAULT_DELTA_Q_RES_OBJECTIVE 4

#define EOB_TX_CTXS 3
#define EXT_TX_SIZES 4 // number of sizes that use extended transforms

#define EXT_TX_SETS_INTER 5 // Sets of transform selections for INTER
#define INTER_TX_SET1 16
#define INTER_TX_SET2 12
#define INTER_TX_SET3 2
#define INTER_TX_SET4 4

#define EXT_TX_SETS_INTRA 3 // Sets of transform selections for INTRA
#define INTRA_TX_SET1 7
#define INTRA_TX_SET2 2

// Macros related Inter tx type signaling
#define INTER_TX_TYPE_INDEX_COUNT 8
#define INTER_TX_TYPE_OFFSET1_COUNT 8
#define INTER_TX_TYPE_OFFSET2_COUNT 4
#define INTER_TX_TYPE_SIGNALING_SETS 2
#define TX_EXT_32_CTXS 2

// From mv.h
#define MAX_NUM_OF_SUPPORTED_PRECISIONS 4
#define MV_PREC_DOWN_CONTEXTS 2
#define FLEX_MV_COSTS_SIZE (MAX_NUM_OF_SUPPORTED_PRECISIONS - 1)
#define NUM_MV_PREC_MPP_CONTEXT 3
#define NUM_PB_FLEX_QUALIFIED_MAX_PREC ((NUM_MV_PRECISIONS) - (MV_PRECISION_HALF_PEL))
#define MAX_NUM_SHELL_CLASS 17

#endif // NEW_FRAME_CTX
#endif /* AVM_COMPAT_AV2_COMMON_ENUMS_H_ */
