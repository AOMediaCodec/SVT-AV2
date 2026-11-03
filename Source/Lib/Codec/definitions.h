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
//
#ifndef definitions_h
#define definitions_h

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <assert.h>
#include "svt_av2.h"
#include "svt_av2_enc.h"
#include <stdbool.h>
#include "avm_compat/avm_dsp/avm_dsp_common.h"
#include "avm_compat/av2/common/blockd.h"
#include "avm_compat/av2/common/enums.h"
#include "avm_compat/av2/common/quant_common.h"

#ifdef __cplusplus
extern "C" {
#endif
#define SVT_HME_SEARCH_AREA_COLUMN_MAX_COUNT 2
#define SVT_HME_SEARCH_AREA_ROW_MAX_COUNT 2

#define TASK_PAME 0
#define TASK_TFME 1
#define TASK_DG_DETECTOR_HME 4
#define MAX_TPL_GROUP_SIZE 512 //enough to cover 6L gop

#define MAX_TPL_EXT_GROUP_SIZE MAX_TPL_GROUP_SIZE
#define OUT_Q_ADVANCE(h, size) (((h) == (size) - 1) ? 0 : (h) + 1)
#define MIN_LAD_MG 1
#define RC_DEFAULT_LAD_MG 2 // default look ahead value for rate control
void svt_aom_assert_err(uint32_t condition, char* err_msg);

#define TPL_DEP_COST_SCALE_LOG2 4
#define MAX_TPL_LA_SW MAX_TPL_GROUP_SIZE // Max TPL look ahead sliding window size
#define MAX_TILE_CNTS 128 // Annex A.3

#define ALT_REF_QP_THRESH 20
// Q threshold for high precision mv.
#define HIGH_PRECISION_MV_QTHRESH_0 128
#define HIGH_PRECISION_MV_QTHRESH_1 196
#define HIGH_PRECISION_REF_PERC_TH 50
// Actions in the second pass: Frame and SB QP assignment and temporal filtering strenght change
#define AOM_INTERP_EXTEND 4
#define AOM_LEFT_TOP_MARGIN_PX(subsampling) ((AOM_BORDER_IN_PIXELS >> subsampling) - AOM_INTERP_EXTEND)
#define AOM_LEFT_TOP_MARGIN_SCALED(subsampling) (AOM_LEFT_TOP_MARGIN_PX(subsampling) << SCALE_SUBPEL_BITS)

#define DS_SC_FACT 23

#define VQ_NOISE_LVL_TH 15000
#define VQ_STABILITY_ME_VAR_TH 750
#define VQ_PIC_AVG_VARIANCE_TH 1000
#define NUM_MV_COMPONENTS 2
#define NUM_MV_HIST 2

#define INVALID_LUMA 256

#define NEAREST_NEAR_MV_CNT 4 // 1 nearest + 3 near

typedef struct SharpnessCtrls {
    uint8_t scene_transition;
    uint8_t tf;
    uint8_t cdef;
    uint8_t restoration;
    uint8_t rdoq;
} SharpnessCtrls;

typedef struct VqCtrls {
    SharpnessCtrls sharpness_ctrls;
} VqCtrls;

typedef struct MrpCtrls {
    /*
     * Referencing_scheme [0, 2] used only in 3L-5L
     * referencing_scheme = 0 means that no top - layer pictures will be used as a reference
     * referencing_scheme = 1 means that all top - layer pictures may be used as a reference
     * referencing_scheme = 2 means that some top - layer pictures will be used as a reference(depending on their position in the MG)
     */
    uint8_t referencing_scheme;

    uint8_t base_ref_count;
    uint8_t non_base_ref_count;
    // Use extra reference frames in the rps list for 5L.
    uint8_t more_5L_refs;

    // Limit references to (1,1) if it's safe to do so based on brightness and ME ZZ sad
    // 0:off  1:brigthness + ME ZZ sad
    uint8_t safe_limit_nref;
    // used for mode 1 of safe_limit_nref. zz sad of closest references is smaller than this th
    // 0: feature off      non-zero-value: feature on
    uint32_t safe_limit_zz_th;
    // Limit PME to ref index 0 only
    bool pme_ref0_only;
    // When LD rtc is used, reduce the number of ref buffers based on the number of references used
    // and the known rps structure. Signal is set automatically based on refs used.
    // 0: off, use at least DPB ref buffers.
    // 1: on; when each ref list uses <=2 refs, reduce the number of ref frame buffers because only
    // base and layer1 pics are added to the dpb.
    // 2: on; when each ref list uses <=1 refs, further reduce the number of ref frame buffers because only
    // one base and one layer1 pic are added to the dpb at a time.
    uint8_t ld_reduce_ref_buffs;
    // When flat rtc structure is used, this is the number of refs to use (from previous consecutive frames)
    uint8_t flat_max_refs;

} MrpCtrls;

typedef struct TipCtrls {
    uint8_t enabled;
    uint8_t hole_fill;
    // Full-pel cap for the TIP NEWMV search; INT_MAX = no cap
    int32_t newmv_search_range;
    // RefineMV on TIP blocks; sets enable_tip_refinemv (only signalled when refinemv_ctrls.enabled)
    uint8_t tip_refinemv;
    // Early exit of the TIP direct-output search: -1 off, else the distortion margin (%) of the offset/filter searches
    int8_t output_early_term_margin;
    // TIP direct-output search: rank the global offsets on one band of 16 luma rows out of this many; 0 off
    uint8_t output_rank_band_period;
    // TIP-first (avm tip_first_max_run): when the previous frame of the same temporal layer was coded as TIP direct
    // output, search TIP direct output before the normal encode and skip the normal encode if TIP wins. Max number
    // of consecutive skipped frames per layer; 0: off
    uint8_t tip_first_max_run;
    // TIP-first: TIP wins when its RD cost is at least this many % below the layer's last normal-encode RD cost
    uint8_t tip_first_margin_pct;
    // Memoize TIP unit predictions within a superblock; does not change the output
    uint8_t unit_memo;
    // TIP partition breakouts (part_ctrls skip_breakout / part_rate_vs_none_rate_th_tip): 0 off, 1 as set by the partition level
    uint8_t part_breakout;
} TipCtrls;

typedef struct ImplicitRefCtrls {
    // Skip the explicit ref indices in the frame header when the implicit ref mapping matches
    bool enabled;
    // Use every DPB frame as a ref, ordered by the implicit ref ranking
    bool ranked_refs;
} ImplicitRefCtrls;

typedef struct OpflCtrls {
    // Optical-flow MV refinement: 0 off, 1 switchable per block, 2 on for all eligible compound blocks; sets
    // enable_opfl_refine (also enables TIP refinement together with tip_ctrls.tip_refinemv)
    uint8_t refine;
    // Encoder-only: first MD stage (MdStage) whose predictions use the refinement; MD_STAGE_0 = every stage,
    // MD_STAGE_3 at most (the coded prediction always uses it). The earlier stages rank the candidates on the
    // unrefined prediction; the first full loop that uses the refinement re-predicts them (as IFS does)
    uint8_t md_start_stage;
} OpflCtrls;

typedef struct RefinemvCtrls {
    // RefineMV (SAD-based sub-block MV refinement) on regular compound blocks; sets enable_refinemv
    uint8_t enabled;
} RefinemvCtrls;

typedef struct MVDsignCtrls {
    // Sign derivation of MVD; sets enable_mvd_sign_derive
    uint8_t enabled;
} MVDsignCtrls;

typedef struct SdpCtrls {
    // Semi-decoupled partitioning (separate luma and chroma partition trees below 64x64) on key and intra-only
    // frames; sets enable_sdp
    uint8_t intra_sdp;
    // Extended SDP: INTRA_REGION sub-trees (intra luma tree + one chroma block) in inter frames; sets
    // enable_extended_sdp.
    uint8_t ext_sdp;
    // Extended SDP: largest width / height of a node searched as an intra region (the larger regions rarely win)
    uint8_t max_region_size;
    // Extended SDP: the luma tree of an intra region follows the partition of the node's normal tree (only the intra
    // modes are searched) instead of a full partition search
    uint8_t region_follow_tree;
    // Extended SDP: stop the luma search of an intra region once its cost reaches this percentage of the cost of the
    // normal tree (0: off, 100: exact); used only with region_follow_tree
    uint8_t region_cost_bound;
    // Extended SDP: skip the intra region try of a node when, in the intra blocks of its normal tree, the MDS0 luma
    // prediction distortion of the best inter candidates is at most this percentage of the best intra ones (0: off)
    uint8_t region_intra_margin;
    // Extended SDP: search intra regions on base-layer frames only
    uint8_t base_layer_only;
} SdpCtrls;

typedef struct TfControls {
    // Filtering set
    uint8_t enabled; // Specifies whether the current input will be filtered or not (0: OFF, 1: ON)
    // Specifies whether the U& V planes will be filered or not (0: OFF (filter plane Y only)
    // 1: ON (filter all planes) 2: filter Y and decide to filter U and V based on the noise level)
    uint8_t chroma_lvl;
    // Specifies whether the motion esimation is used or (0, 0) MVs are used (0: use motion estimation
    // 1: skip motion estimation search and use (0, 0) MVs
    uint8_t use_zz_based_filter;
    // Number of reference frame(s) set
    uint8_t num_past_pics; // Specifies the default number of frame(s) from past
    uint8_t num_future_pics; // Specifies the default number of frame(s) from future
    // Specifies whether the number of reference frame(s) will be modified or not
    // For INTRA, the modulation uses the noise level
    // For BASE and L1, the modulation uses the filt_INTRA-to-unfilterd_INTRA distortion range
    uint8_t modulate_pics;
    // Specifies whether to use the key- rame noise level for all inputs or to re - compute the
    // noise level for each input
    uint8_t use_intra_for_noise_est;
    // Specifies the maximum number of frame(s) from past(after all adjustments)
    uint8_t max_num_past_pics;
    // Specifies the maximum number of frame(s) from future(after all adjustments)
    uint8_t max_num_future_pics;

    // Motion search
    // Specifies the accuracy of the ME search (note that ME performs a HME search, then a Full -
    // Pel search).
    uint8_t hme_me_level;
    // Specifies the accuracy of the Half-Pel search (0: OFF, 1 : perform refinement for the 8
    // neighboring positions, 2/3 : perform refinement for the 2 horizontal-neighboring positions
    // and for the 2 vertical-neighboring positions, but not for all the 4 diagonal-neighboring
    // positions = function(horizontal & vertical distortions)
    uint8_t half_pel_mode;
    // Specifies the accuracy of the Quarter-Pel search (0: OFF, 1 : perform refinement for the 8
    // neighboring positions, 2/3 : perform refinement for the 2 horizontal-neighboring positions
    // and for the 2 vertical-neighboring positions, but not for all the 4 diagonal-neighboring
    // positions = function(horizontal & vertical distortions)
    uint8_t quarter_pel_mode;
    // Specifies the accuracy of the Eight-Pel search (0: OFF, 1 : perform refinement for the 8
    // neighboring positions)
    uint8_t eight_pel_mode;
    // Specifies whether the Sub-Pel search for a 10bit input will be performed in 8bit
    // resolution(0: OFF, 1 : ON, NA if 8bit input)
    uint8_t use_8bit_subpel;
    // Specifies whether the Sub-Pel positions that require a 2D interpolation will be tested or not
    // (0: OFF, 1 : ON, NA if 16x16 block or if the Sub-Pel mode is set to 1)
    uint8_t avoid_2d_qpel;
    // Specifies the Sub-Pel search filter type(0: regular, 1 : bilinear, NA if 16x16 block or if
    // the Sub - Pel mode is set to 1)
    uint8_t use_2tap;
    // Specifies whether sub-sampled input / prediction will be used at the distortion computation
    // of the Sub-Pel search
    uint8_t sub_sampling_shift;
    // Specifies the 32x32 prediction error(after subpel) under which the subpel for the 16x16
    // block(s) is bypassed
    uint64_t pred_error_32x32_th;
    // If true, check 8x8 blocks for TF prediction
    bool enable_8x8_pred;

    // Specifies whether to exit ME after HME or not (0: perform both HME and Full-Pel search, else
    // if the HME distortion is less than me_exit_th then exit after HME(i.e. do not perform the
    // Full-Pel search)
    uint32_t me_exit_th;
    // Specifies whether to perform Sub-Pel search for only the 64x64 block or to use default
    // size(s) (32x32 or/ and 16x16) (8: perform Sub-Pel search for default size(s), else if the
    // deviation between the 64x64 ME distortion and the sum of the 4 32x32 ME distortions is less
    // than use_pred_64x64_only_th then perform Sub - Pel search for only the 64x64 block
    uint8_t use_pred_64x64_only_th;
    // Exit the subpel search if per-pixel distortion/variance is less than the TH (i.e. if the search results so far are "good enough")
    // 0 is off; higher is more aggressive
    uint8_t subpel_early_exit_th;
    // Specifies whether to skip reference frame e.g. 1 = use all frames, 2 = use every other frame, 4 = use 1/4 frames, etc.
    uint8_t ref_frame_factor;
    // Specifies whether to tune the params using qp (0: OFF, 1: ON)
    uint8_t qp_opt;
} TfControls;

typedef enum GM_LEVEL {
    GM_FULL   = 0, // Exhaustive search mode.
    GM_DOWN   = 1, // Downsampled search mode, with a downsampling factor of 2 in each dimension
    GM_DOWN16 = 2, // Downsampled search mode, with a downsampling factor of 4 in each dimension
    // The search mode is set adaptively (whether GM_FULL or GM_DOWN) based on the
    // average ME distortion
    GM_ADAPT_0 = 3,
    // The search mode is set adaptively (whether GM_DOWN or GM_DOWN16) based on the
    // average ME distortion, and the picture variance
    GM_ADAPT_1 = 4,
} GM_LEVEL;

#define COEFF_LVL_INTRA_TH_0 25
#define COEFF_LVL_INTRA_TH_1 50
#define COEFF_LVL_INTRA_TH_2 150

#define COEFF_LVL_INTER_TH_0 (5833 / 96)
#define COEFF_LVL_INTER_TH_1 (5833 / 48)
#define COEFF_LVL_INTER_TH_2 (16666 / 48)

typedef enum InputCoeffLvl {
    VLOW_LVL    = 0,
    LOW_LVL     = 1,
    NORMAL_LVL  = 2,
    HIGH_LVL    = 3,
    INVALID_LVL = ~0,
} InputCoeffLvl;

typedef struct Buf2D {
    uint8_t* buf;
    uint8_t* buf0;
    int      width;
    int      height;
    int      stride;
} Buf2D;

typedef struct MvLimits {
    int col_min;
    int col_max;
    int row_min;
    int row_max;
} MvLimits;

/*!\brief force enum to be unsigned 1 byte*/
#define UENUM1BYTE(enumvar) \
    ;                       \
    typedef uint8_t enumvar

enum {
    // No recode.
    DISALLOW_RECODE = 0,
    // Allow recode for KF and exceeding maximum frame bandwidth.
    ALLOW_RECODE_KFMAXBW = 1,
    // Allow recode only for KF/ARF/GF frames.
    ALLOW_RECODE_KFARFGF = 2,
    // Allow recode for all frames based on bitrate constraints.
    ALLOW_RECODE = 3,
    // Default setting, ALLOW_RECODE_KFARFGF for M0~5 and
    //                  ALLOW_RECODE_KFMAXBW for M6~8.
    ALLOW_RECODE_DEFAULT = 4,
} UENUM1BYTE(RecodeLoopType);

/********************************************************/
/****************** Pre-defined Values ******************/
/********************************************************/

/* maximum number of frames allowed for the Alt-ref picture computation
 * this number can be increased by increasing the constant
 * FUTURE_WINDOW_WIDTH defined in EbPictureDecisionProcess.c
 */
#define ALTREF_MAX_NFRAMES 33
#define PAD_VALUE (128 + 32)
#define TF_MAX_EXTENSION 6 // Max additional tf pics after modulation per side
#define TF_MAX_BASE_REF_PICS 7 // Max tf pics at each side for BASE
#define TF_MAX_L1_REF_PICS_6L 2 // Max additional tf pics at each side for L1 for 6L hierarchy
#define TF_MAX_L1_REF_PICS_SUB_6L 1 // Max additional tf pics at each side for L1 for sub-6L hierarchy

#define MAX_TXB_COUNT 16 // Maximum number of transform blocks per depth
#define MAX_PAL_CAND 14 // 7 dominant-color + 7 k-means palette candidates per block
#define MAX_TXB_COUNT_UV 4 // Maximum number of transform blocks per depth for chroma planes
#define MAX_LAD 120 // max lookahead-distance 2x60fps
#define ROUND_UV(x) (((x) >> 3) << 3)
/***********************************    AV1_OBU     ********************************/
#define INVALID_NEIGHBOR_DATA 0xFFu
#define CONFIG_BITSTREAM_DEBUG 0
#define CONFIG_COEFFICIENT_RANGE_CHECKING 0
#define CONFIG_ENTROPY_STATS 0

#define SB_STRIDE_Y MAX_SB_SIZE
#define SB_STRIDE_UV (MAX_SB_SIZE >> 1)

#define INTERPOLATION_OFFSET 8
#define STRIDE_PACK (MAX_SB_SIZE + (INTERPOLATION_OFFSET << 1))
#define PACKED_BUFFER_SIZE ((MAX_SB_SIZE + (INTERPOLATION_OFFSET << 1)) * (MAX_SB_SIZE + (INTERPOLATION_OFFSET << 1)))

// Maximum size of a loop restoration tile
#define RESTORATION_TILESIZE_MAX 256

#define MI_SIZE_64X64 (64 >> MI_SIZE_LOG2)
#define MI_SIZE_128X128 (128 >> MI_SIZE_LOG2)
#define FRAME_OFFSET_BITS 5
#define MAX_FRAME_DISTANCE ((1 << FRAME_OFFSET_BITS) - 1)

// 4 frame filter levels: y plane vertical, y plane horizontal,
// u plane, and v plane
#define FRAME_LF_COUNT 4
#define MAX_MODE_LF_DELTAS 2
#define LEVEL_MAJOR_BITS 3
#define LEVEL_MINOR_BITS 2

#define LEVEL_MAJOR_MIN 2
#define LEVEL_MAJOR_MAX ((1 << LEVEL_MAJOR_BITS) - 1 + LEVEL_MAJOR_MIN)
#define LEVEL_MINOR_MIN 0
#define LEVEL_MINOR_MAX ((1 << LEVEL_MINOR_BITS) - 1)

#define OP_POINTS_CNT_MINUS_1_BITS 5
#define OP_POINTS_IDC_BITS 12
#define TX_SIZE_LUMA_MIN (SV1_TX_4X4)
/* We don't need to code a transform size unless the allowed size is at least
one more than the minimum. */
#define TX_SIZE_CTX_MIN (TX_SIZE_LUMA_MIN + 1)

// Maximum tx_size categories
#define MAX_TX_CATS (SV1_TX_SIZES - TX_SIZE_CTX_MIN)
#define MAX_TX_DEPTH 2

#define MAX_TX_SIZE_LOG2 (6)
#define MAX_TX_SIZE (1 << MAX_TX_SIZE_LOG2)
#define MIN_TX_SIZE_LOG2 2
#define MIN_TX_SIZE (1 << MIN_TX_SIZE_LOG2)
#define MAX_TX_SQUARE (MAX_TX_SIZE * MAX_TX_SIZE)

// Pad 4 extra columns to remove horizontal availability check.
#define SV1_TX_PAD_HOR_LOG2 2
#define SV1_TX_PAD_HOR 4
// Pad 6 extra rows (2 on top and 4 on bottom) to remove vertical availability
// check.
#define SV1_TX_PAD_TOP 2
#define SV1_TX_PAD_BOTTOM 4
#define SV1_TX_PAD_VER (SV1_TX_PAD_TOP + SV1_TX_PAD_BOTTOM)
// Pad 16 extra bytes to avoid reading overflow in SIMD optimization.
#define SV1_TX_PAD_END 16
#define SV1_TX_PAD_2D ((MAX_TX_SIZE + SV1_TX_PAD_HOR) * (MAX_TX_SIZE + SV1_TX_PAD_VER) + SV1_TX_PAD_END)
#define DIST_PRECISION_BITS 4

#define LEAST_SQUARES_SAMPLES_MAX_BITS 3
#define LEAST_SQUARES_SAMPLES_MAX (1 << LEAST_SQUARES_SAMPLES_MAX_BITS)
#define SAMPLES_ARRAY_SIZE (LEAST_SQUARES_SAMPLES_MAX * 2)

#include "avm_compat/avm_dsp/avm_filter.h"

/***************************************************/
/****************** Helper Macros ******************/
/***************************************************/
/* Shift down with rounding for use when n >= 0, value >= 0 */
#define ROUND_POWER_OF_TWO(value, n) (((value) + (((1 << (n)) >> 1))) >> (n))

/* Shift down with rounding for signed integers, for use when n >= 0 */
#define ROUND_POWER_OF_TWO_SIGNED(value, n) \
    (((value) < 0) ? -ROUND_POWER_OF_TWO(-(value), (n)) : ROUND_POWER_OF_TWO((value), (n)))

/* Shift down with rounding for use when n >= 0, value >= 0 for (64 bit) */
#define ROUND_POWER_OF_TWO_64(value, n) (((value) + ((((int64_t)1 << (n)) >> 1))) >> (n))

/* Shift down with rounding for signed integers, for use when n >= 0 (64 bit) */
#define ROUND_POWER_OF_TWO_SIGNED_64(value, n) \
    (((value) < 0) ? -ROUND_POWER_OF_TWO_64(-(value), (n)) : ROUND_POWER_OF_TWO_64((value), (n)))

#define IS_POWER_OF_TWO(x) (((x) & ((x) - 1)) == 0)

#ifdef __cplusplus
#define SVT_EXTERN extern "C"
#else
#define SVT_EXTERN
#endif // __cplusplus

#ifdef _WIN32
#define FOPEN(f, s, m) fopen_s(&f, s, m)
#else
#define FOPEN(f, s, m) f = fopen(s, m)
#endif

#define IMPLIES(a, b) (!(a) || (b)) //  Logical 'a implies b' (or 'a -> b')
#if (defined(__GNUC__) && __GNUC__) || defined(__SUNPRO_C)
#define DECLARE_ALIGNED(n, typ, val) typ val __attribute__((aligned(n)))
#elif defined(_WIN32)
#define DECLARE_ALIGNED(n, typ, val) __declspec(align(n)) typ val
#else
#warning No alignment directives known for this compiler.
#define DECLARE_ALIGNED(n, typ, val) typ val
#endif

#ifdef _MSC_VER
#define SVT_ALIGN(n) __declspec(align(n))
#elif defined(__GNUC__)
#define SVT_ALIGN(n) __attribute__((__aligned__(n)))
#else
#define SVT_ALIGN(n)
#endif

#ifndef SVT_LIKELY
#if HAVE_BUILTIN_EXPECT
#define SVT_LIKELY(x) __builtin_expect(!!(x), 1)
#define SVT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define SVT_LIKELY(x) (x)
#define SVT_UNLIKELY(x) (x)
#endif
#endif

#if defined(__clang__) && defined(__has_warning)
#if __has_feature(cxx_attributes) && __has_warning("-Wimplicit-fallthrough")
#define AOM_FALLTHROUGH_INTENDED [[clang::fallthrough]] // NOLINT
#endif
#elif defined(__GNUC__) && __GNUC__ >= 7
#define AOM_FALLTHROUGH_INTENDED __attribute__((fallthrough)) // NOLINT
#endif

#ifndef AOM_FALLTHROUGH_INTENDED
#define AOM_FALLTHROUGH_INTENDED \
    do {                         \
    } while (0)
#endif

#define SIMD_INLINE static AOM_FORCE_INLINE

//*********************************************************************************************************************//
// mem.h
/* shift right or left depending on sign of n */
#define RIGHT_SIGNED_SHIFT(value, n) ((n) < 0 ? ((value) << (-(n))) : ((value) >> (n)))
//*********************************************************************************************************************//
// mem_ops.h
#ifndef MAU_T
/* Minimum Access Unit for this target */
#define MAU_T uint8_t
#endif

#ifndef MEM_VALUE_T
#define MEM_VALUE_T int32_t
#endif

#undef MEM_VALUE_T_SZ_BITS
#define MEM_VALUE_T_SZ_BITS (sizeof(MEM_VALUE_T) << 3)

static __inline void mem_put_le16(void* vmem, MEM_VALUE_T val) {
    MAU_T* mem = (MAU_T*)vmem;

    mem[0] = (MAU_T)((val >> 0) & 0xff);
    mem[1] = (MAU_T)((val >> 8) & 0xff);
}

static __inline void mem_put_le24(void* vmem, MEM_VALUE_T val) {
    MAU_T* mem = (MAU_T*)vmem;

    mem[0] = (MAU_T)((val >> 0) & 0xff);
    mem[1] = (MAU_T)((val >> 8) & 0xff);
    mem[2] = (MAU_T)((val >> 16) & 0xff);
}

static __inline void mem_put_le32(void* vmem, MEM_VALUE_T val) {
    MAU_T* mem = (MAU_T*)vmem;

    mem[0] = (MAU_T)((val >> 0) & 0xff);
    mem[1] = (MAU_T)((val >> 8) & 0xff);
    mem[2] = (MAU_T)((val >> 16) & 0xff);
    mem[3] = (MAU_T)((val >> 24) & 0xff);
}

// Count trailing zeros. Only valid for x != 0, like the optimized get_msb() variants.
// get_msb() itself is NOT defined here: SVT-AV2 takes it from avm_compat/avm_ports/bitops.h.
#if defined(__GNUC__) && ((__GNUC__ == 3 && __GNUC_MINOR__ >= 4) || __GNUC__ >= 4)
#define svt_ctz(x) __builtin_ctz(x)
#define svt_ctzll(x) __builtin_ctzll(x)
#elif defined(_MSC_VER)
#include <intrin.h>

static inline int svt_ctz(unsigned long x) {
    unsigned long k;
    _BitScanForward(&k, x);
    return k;
}

static inline int svt_ctzll(unsigned __int64 x) {
    unsigned long k;
    _BitScanForward64(&k, x);
    return k;
}
#endif

/* clang-format on */

typedef uint16_t ConvBufType;

#include "avm_compat/av2/common/convolve2.h"

// texture component type
typedef enum ATTRIBUTE_PACKED {
    COMPONENT_LUMA      = 0, // luma
    COMPONENT_CHROMA    = 1, // chroma (Cb+Cr)
    COMPONENT_CHROMA_CB = 2, // chroma Cb
    COMPONENT_CHROMA_CR = 3, // chroma Cr
    COMPONENT_ALL       = 4, // Y+Cb+Cr
    COMPONENT_NONE      = 15
} COMPONENT_TYPE;

static INLINE int av1_num_planes(SvtColorConfig* color_info) {
    return color_info->mono_chrome ? 1 : MAX_PLANES;
}

//*********************************************************************************************************************//
// enums.h

// If adding/removing a class, must also update is_intra_class func and MD_STAGE_NICS array
typedef enum CandClass {
    CAND_CLASS_0,
    CAND_CLASS_1,
    CAND_CLASS_2,
    CAND_CLASS_3,
    CAND_CLASS_4,
    CAND_CLASS_5,
    CAND_CLASS_TOTAL
} CandClass;

typedef enum MdStage { MD_STAGE_0, MD_STAGE_1, MD_STAGE_2, MD_STAGE_3, MD_STAGE_TOTAL, INVALID_MD_STAGE } MdStage;

typedef enum MdStagingMode {
    MD_STAGING_MODE_0,
    MD_STAGING_MODE_1,
    MD_STAGING_MODE_2,
    MD_STAGING_MODE_TOTAL
} MdStagingMode;

static INLINE bool is_intra_class(CandClass c) {
    return (c == CAND_CLASS_0 || c == CAND_CLASS_3 || c == CAND_CLASS_4 || c == CAND_CLASS_5);
}

typedef struct TxtControls {
    uint8_t enabled;
    // Skip remaining TX types once the block is all zero. On/off.
    bool skip_tx_search;
    // Only apply skip_tx_search when max_eob is below skip_tx_search_max_eob. On/off.
    bool eob_adapt_skip_tx_search;
    // max_eob threshold for eob_adapt_skip_tx_search; higher is more aggressive.
    int skip_tx_search_max_eob;
    // Prune non-DCT IST/STX candidates once the primary transform is predicted eob == 0. On/off.
    bool prune_ist_stx_zero_eob;
    bool intra_idtx_off;
    // Skip pixel-domain distortion when the tx-domain RD estimate already exceeds best_rd. On/off.
    bool skip_pixel_dist_calc_using_tx_dist;
    // Skip the TX type search when an earlier MD stage encoded the candidate's luma
    // block with zero coefficients.
    bool skip_tx_search_prev_no_coeff;
    // Reuse cached transform winner below this qindex; 0 disables.
    int  use_tx_result_cache_qidx_th;
    bool prune_tx_rd_eval_sec_tx_sse;
} TxtControls;

typedef struct TcqCtrls {
    uint8_t enabled;
    int     dead_zoning_q_th;
} TcqCtrls;

// Transform partition search
typedef struct TxsControls {
    uint8_t enabled;
    // Search the TX partition of intra luma blocks too (the inter search is driven by `enabled`)
    uint8_t intra_enabled;
    // Skip testing the 4-way/5-way TX partitions unless the matching HORZ/VERT partition is the best so far.
    // 0 is off, higher is more aggressive (3: test NONE and SPLIT only)
    uint8_t restrict_tx_partition_type_search;
    // Same as restrict_tx_partition_type_search, for the intra luma TX partition search
    uint8_t intra_restrict_tx_partition_type_search;
    // Intra: skip the other TX partitions if the NONE cost is not among the N best NONE costs of the MD stage.
    // 0 is off, 1..4: lower is more aggressive
    uint8_t intra_prune_tx_part_rd_eval;
    // Intra, inter frames: test fewer TX partitions before MDS3. 0: off, 1: NONE/SPLIT/HORZ/VERT only,
    // 2: NONE/SPLIT only
    uint8_t intra_disable_multiway_tx_part;
    // Intra, all frames: test NONE/SPLIT only before MDS3
    uint8_t intra_dry_pass_tx_part_cap;
    // Intra, inter frames: no TX partition search for blocks of 16x16 and smaller
    uint8_t intra_largest_tx_size_for_small_bsize;
    // If true, skip testing the other TX partitions when NONE has no coeffs
    uint8_t txb_split_cap;
    // Skip testing the other TX partitions if the NONE cost is not among the N best NONE costs of the MD stage.
    // 0 is off, 1..8: lower is more aggressive
    uint8_t prune_inter_tx_part_rd_eval;
    // Skip testing the TX partitions that split the residual along a direction where it is flat.
    // 0 is off, lower is more aggressive
    uint8_t prune_tx_part_stationarity;
    // Skip testing the other TX partitions if the NONE cost is above the best cost of the MD stage.
    // 0 is off, 1..5: higher is more aggressive
    uint8_t adaptive_tx_partition_type_search_idx;
    // Skip the TXS search if the modeled cost is above the best cost of the MD stage.
    // 0 is off, 1..2: higher is more aggressive
    uint8_t model_based_prune_tx_search_level;
    // If true, skip the TXS search for blocks of 16x16 and smaller in inter frames
    uint8_t use_largest_tx_size_for_small_bsize;
    // Test fewer TX partitions in rough mode. 0: off, 1: NONE/SPLIT/HORZ/VERT only,
    // 2: NONE/SPLIT only
    uint8_t disable_multiway_tx_part_in_rough_mode;
    // How much of the TX partition of an earlier MD stage the last stage reuses, for the inter
    // candidates whose partition was already decided (cand_bf->valid_tx_part); the others search as
    // usual. 0: no reuse, the last stage searches every partition type, 1: partial, it re-costs the
    // inherited partition and searches the multiway types only, 2: full, it encodes with the
    // inherited partition and does not search
    uint8_t tx_part_reuse_level;
    // Fast TXS settings of the early MD stages
    // -1: no shortcuts, 0: no TXS search, 1..3: higher is more aggressive
    int8_t early_mds_inter_level;
    int8_t early_mds_intra_level;
} TxsControls;

#define NICS_PIC_TYPE 3
#define NICS_SCALING_LEVELS 16
static const uint32_t MD_STAGE_NICS[NICS_PIC_TYPE][CAND_CLASS_TOTAL] = {
    // C0    C1    C2    C3    C4    C5
    {64, 0, 0, 64, 64, 40}, // I SLICE
    {32, 32, 32, 32, 4, 32}, // REF FRAMES
    {16, 16, 16, 16, 4, 16}, // NON-REF FRAMES
};
#define MD_STAGE_NICS_SCAL_DENUM 16

static const uint32_t MD_STAGE_NICS_SCAL_NUM[NICS_SCALING_LEVELS][MD_STAGE_TOTAL] = {
    // S0    S1    S2     S3
    {0, 20, 20, 20}, // LEVEL 0
    {0, 18, 18, 18}, // LEVEL 1
    {0, 16, 16, 16}, // LEVEL 2
    {0, 12, 12, 12}, // LEVEL 3
    {0, 10, 10, 10}, // LEVEL 4
    {0, 8, 8, 8}, // LEVEL 5
    {0, 6, 6, 6}, // LEVEL 6
    {0, 4, 5, 5}, // LEVEL 7
    {0, 4, 4, 4}, // LEVEL 8
    {0, 3, 4, 4}, // LEVEL 9
    {0, 3, 3, 3}, // LEVEL 10
    {0, 3, 2, 2}, // LEVEL 11
    {0, 3, 1, 1}, // LEVEL 12
    {0, 2, 1, 1}, // LEVEL 13
    {0, 2, 0, 0}, // LEVEL 14
    {0, 0, 0, 0} // LEVEL 15
};

enum {
    SPEL_ME, //ME
    SPEL_PME, //PME
} UENUM1BYTE(SUBPEL_STAGE);

enum { EIGHTH_PEL, QUARTER_PEL, HALF_PEL, FULL_PEL } UENUM1BYTE(SUBPEL_FORCE_STOP);

typedef struct SV1_InterpFilterParams {
    const int16_t* filter_ptr;
    uint16_t       taps;
    uint16_t       subpel_shifts;
    InterpFilter   interp_filter;
} SV1_InterpFilterParams;

typedef enum IfsLevel {
    IFS_OFF, // IFS OFF
    IFS_MDS0, // IFS @ md_stage_0()
    IFS_MDS1, // IFS @ md_stage_1()
    IFS_MDS2, // IFS @ md_stage_2()
    IFS_MDS3, // IFS @ md_stage_3()
} IfsLevel;

typedef enum DistortionType { SAD, VAR, SSD, DIST_TYPES } DistortionType;

// TranLow  is the datatype used for final transform coefficients.
typedef int32_t TranLow;
typedef uint8_t QmVal;

#define ALIGN_POWER_OF_TWO(value, n) (((value) + ((1 << (n)) - 1)) & ~((1 << (n)) - 1))

#define CONVERT_TO_SHORTPTR(x) ((uint16_t*)(((uintptr_t)(x)) << 1))
#define CONVERT_TO_BYTEPTR(x) ((uint8_t*)(((uintptr_t)(x)) >> 1))

#define AOMMIN(x, y) (((x) < (y)) ? (x) : (y))
#define AOMMAX(x, y) (((x) > (y)) ? (x) : (y))

// Offset a possibly-NULL pointer without forming NULL + offset (UB).
#define ADD_OFFSET_OR_NULL(base, offset) ((base) ? (base) + (offset) : NULL)

typedef enum ATTRIBUTE_PACKED {
    // DCT only
    SV1_EXT_TX_SET_DCTONLY,
    // DCT + Identity only
    SV1_EXT_TX_SET_DCT_IDTX,
    // Discrete Trig transforms w/o flip (4) + Identity (1)
    SV1_EXT_TX_SET_DTT4_IDTX,
    // Discrete Trig transforms w/o flip (4) + Identity (1) + 1D Hor/vert DCT (2)
    SV1_EXT_TX_SET_DTT4_IDTX_1DDCT,
    // Discrete Trig transforms w/ flip (9) + Identity (1) + 1D Hor/Ver DCT (2)
    SV1_EXT_TX_SET_DTT9_IDTX_1DDCT,
    // Discrete Trig transforms w/ flip (9) + Identity (1) + 1D Hor/Ver (6)
    SV1_EXT_TX_SET_ALL16,
    SV1_EXT_TX_SET_TYPES
} SV1_TxSetType;

typedef struct SV1_TxfmParam {
    // for both forward and inverse transforms
    TxType  tx_type;
    TxSize  tx_size;
    int32_t lossless;
    int32_t bd;
    // are the pixel buffers octets or shorts?  This should collapse to
    // bd==8 implies !is_hbd, but that's not certain right now.
    int32_t       is_hbd;
    SV1_TxSetType tx_set_type;
    // for inverse transforms only
    int32_t eob;
} SV1_TxfmParam;

#define IS_2D_TRANSFORM(tx_type) (tx_type < IDTX)

typedef enum ATTRIBUTE_PACKED {
    UNIDIR_COMP_REFERENCE,
    BIDIR_COMP_REFERENCE,
    COMP_REFERENCE_TYPES,
} CompReferenceType;

#define MAX_UPSAMPLE_SZ 16

typedef enum ATTRIBUTE_PACKED {
    SV1_SIMPLE_TRANSLATION,
    SV1_WARPED_CAUSAL, // 2-sided WARPED
    SV1_MOTION_MODES
} MotionMode;

#define AOM_BLEND_A64_ROUND_BITS 6
#define AOM_BLEND_A64_MAX_ALPHA (1 << AOM_BLEND_A64_ROUND_BITS) // 64

#define AOM_BLEND_A64(a, v0, v1) \
    ROUND_POWER_OF_TWO((a) * (v0) + (AOM_BLEND_A64_MAX_ALPHA - (a)) * (v1), AOM_BLEND_A64_ROUND_BITS)
#define DIFF_FACTOR_LOG2 4
#define DIFF_FACTOR (1 << DIFF_FACTOR_LOG2)
#define AOM_BLEND_AVG(v0, v1) ROUND_POWER_OF_TWO((v0) + (v1), 1)
#define SV1_MAX_WEDGE_TYPES (1 << 4)
#define SV1_MAX_WEDGE_SIZE_LOG2 5 // 32x32
#define SV1_MAX_WEDGE_SIZE (1 << SV1_MAX_WEDGE_SIZE_LOG2)
#define SV1_MAX_WEDGE_SQUARE (SV1_MAX_WEDGE_SIZE * SV1_MAX_WEDGE_SIZE)
#define WEDGE_WEIGHT_BITS 6
#define MASK_PRIMARY_SIZE ((SV1_MAX_WEDGE_SIZE) << 1)
#define MASK_PRIMARY_STRIDE (MASK_PRIMARY_SIZE)

enum {
    MD_COMP_AVG,
#if !CONFIG_REMOVE_DIST_WTD_COMP
    MD_COMP_DIST,
#endif
    MD_COMP_DIFF0,
    MD_COMP_WEDGE,
    MD_COMP_TYPES,
} UENUM1BYTE(MD_COMP_TYPE);

#define MAX_DIFFWTD_MASK_BITS 1

typedef struct {
    /*!< Specifies how the two predictions should be blended together. */
    CompoundType type;

    /*!< Used to derive the direction and offset of the wedge mask used during blending. */
    uint8_t wedge_index;

    /*!< Specifies the sign of the wedge blend. */
    uint8_t wedge_sign;

    /*!< Specifies the type of mask to be used during blending. */
    DIFFWTD_MASK_TYPE mask_type;
} InterInterCompoundData;

#define DEFAULT_DELTA_Q_RES 1

#define SV1_REF_CAT_LEVEL 640

// frame types
enum {
    SV1_NONE_FRAME = -1,
    SV1_INTRA_FRAME,
    SV1_LAST_FRAME,
    SV1_LAST2_FRAME,
    SV1_LAST3_FRAME,
    SV1_GOLDEN_FRAME,
    SV1_BWDREF_FRAME,
    SV1_ALTREF2_FRAME,
    SV1_ALTREF_FRAME,
    SV1_REF_FRAMES,

    // Extra/scratch reference frame. It may be:
    // - used to update the SV1_ALTREF2_FRAME ref (see lshift_bwd_ref_frames()), or
    // - updated from SV1_ALTREF2_FRAME ref (see rshift_bwd_ref_frames()).
    SV1_EXTREF_FRAME = SV1_REF_FRAMES,

    // Number of inter (non-intra) reference types.
    //INTER_REFS_PER_FRAME = SV1_ALTREF_FRAME - SV1_LAST_FRAME + 1,

    SV1_TOTAL_REFS_PER_FRAME = SV1_ALTREF_FRAME - SV1_INTRA_FRAME + 1,

    // Number of forward (aka past) reference types.
    SV1_FWD_REFS = SV1_GOLDEN_FRAME - SV1_LAST_FRAME + 1,

    // Number of backward (aka future) reference types.
    SV1_BWD_REFS = SV1_ALTREF_FRAME - SV1_BWDREF_FRAME + 1,

    SV1_SINGLE_REFS = SV1_FWD_REFS + SV1_BWD_REFS,
};

#define REF_FRAMES_LOG2 3
#define REFS_PER_FRAME 7

typedef enum ATTRIBUTE_PACKED {
    LAST_LAST2_FRAMES, // { SV1_LAST_FRAME, SV1_LAST2_FRAME }
    LAST_LAST3_FRAMES, // { SV1_LAST_FRAME, SV1_LAST3_FRAME }
    LAST_GOLDEN_FRAMES, // { SV1_LAST_FRAME, SV1_GOLDEN_FRAME }
    BWDREF_ALTREF_FRAMES, // { SV1_BWDREF_FRAME, SV1_ALTREF_FRAME }
    LAST2_LAST3_FRAMES, // { SV1_LAST2_FRAME, SV1_LAST3_FRAME }
    LAST2_GOLDEN_FRAMES, // { SV1_LAST2_FRAME, SV1_GOLDEN_FRAME }
    LAST3_GOLDEN_FRAMES, // { SV1_LAST3_FRAME, SV1_GOLDEN_FRAME }
    BWDREF_ALTREF2_FRAMES, // { SV1_BWDREF_FRAME, SV1_ALTREF2_FRAME }
    ALTREF2_ALTREF_FRAMES, // { SV1_ALTREF2_FRAME, SV1_ALTREF_FRAME }
    TOTAL_UNIDIR_COMP_REFS,
    // NOTE: UNIDIR_COMP_REFS is the number of uni-directional reference pairs
    //       that are explicitly signaled.
    UNIDIR_COMP_REFS = BWDREF_ALTREF_FRAMES + 1,
} UniDirCompRef;

#define TOTAL_COMP_REFS (SV1_FWD_REFS * SV1_BWD_REFS + TOTAL_UNIDIR_COMP_REFS)

#define COMP_REFS (SV1_FWD_REFS * SV1_BWD_REFS + UNIDIR_COMP_REFS)

// NOTE: A limited number of unidirectional reference pairs can be signalled for
//       compound prediction. The use of skip mode, on the other hand, makes it
//       possible to have a reference pair not listed for explicit signaling.
#define SV1_MODE_CTX_REF_FRAMES (SV1_TOTAL_REFS_PER_FRAME + TOTAL_COMP_REFS)

#define SCALE_NUMERATOR 8
#define NUM_RESIZE_SCALES 9 // number of resize scales, index 0~8 means 8/8~8/16 and index 9 means 3/4 for dynamic mode
#define SCALE_DENOMINATOR_MAX 16 // maximum scaling denominator is 16
#define SCALE_THREE_QUATER 17 // 3/4 of resize dynamic mode is defined as 17

//**********************************************************************************************************************//
// onyxc_int.h

// A parked frame is redeemed by a show_existing_frame naming a dpb index, and the queue is filled
// in decode order, so no more than REF_FRAMES can be outstanding
#define UNDISP_QUEUE_SIZE REF_FRAMES

/* Constant values while waiting for the sequence header */
#define FRAME_ID_LENGTH 15
#define DELTA_FRAME_ID_LENGTH 14

/* clang-format off */
static INLINE int32_t SV1_is_valid_seq_level_idx(uint8_t seq_level_idx) {
    return seq_level_idx == 31 ||
        (seq_level_idx < 24 &&
        // The following levels are currently undefined.
        seq_level_idx != 2 && seq_level_idx != 3 &&
        seq_level_idx != 6 && seq_level_idx != 7 &&
        seq_level_idx != 10 && seq_level_idx != 11 &&
        seq_level_idx != 20 && seq_level_idx != 21 &&
        seq_level_idx != 22 && seq_level_idx != 23);
}

/* clang-format on */

//**********************************************************************************************************************//
// aom_codec.h
/*!\brief Algorithm return codes */
typedef enum AomCodecErr {
    /*!\brief Operation completed without error */
    SVT_AOM_CODEC_OK,
    /*!\brief Unspecified error */
    SVT_AOM_CODEC_ERROR,
    /*!\brief Memory operation failed */
    SVT_AOM_CODEC_MEM_ERROR,
    /*!\brief ABI version mismatch */
    SVT_AOM_CODEC_ABI_MISMATCH,
    /*!\brief Algorithm does not have required capability */
    SVT_AOM_CODEC_INCAPABLE,
    /*!\brief The given Bitstream is not supported.
    *
    * The Bitstream was unable to be parsed at the highest level. The decoder
    * is unable to proceed. This error \ref SHOULD be treated as fatal to the
    * stream. */
    SVT_AOM_CODEC_UNSUP_BITSTREAM,
    /*!\brief Encoded Bitstream uses an unsupported feature
    *
    * The decoder does not implement a feature required by the encoder. This
    * return code should only be used for features that prevent future
    * pictures from being properly decoded. This error \ref MAY be treated as
    * fatal to the stream or \ref MAY be treated as fatal to the current GOP.
    */
    SVT_AOM_CODEC_UNSUP_FEATURE,
    /*!\brief The coded data for this stream is corrupt or incomplete
    *
    * There was a problem decoding the current frame.  This return code
    * should only be used for failures that prevent future pictures from
    * being properly decoded. This error \ref MAY be treated as fatal to the
    * stream or \ref MAY be treated as fatal to the current GOP. If decoding
    * is continued for the current GOP, artifacts may be present.
    */
    SVT_AOM_CODEC_CORRUPT_FRAME,
    /*!\brief An application-supplied parameter is not valid.
    *
    */
    SVT_AOM_CODEC_INVALID_PARAM,
    /*!\brief An iterator reached the end of list.
    *
    */
    SVT_AOM_CODEC_LIST_END
} AomCodecErr;

/* clang-format on */

//**********************************************************************************************************************//
// blockd.h

static INLINE bool is_intra_mode(PredictionMode mode) {
    return mode <
        SV1_INTRA_MODE_END; // && mode >= SV1_INTRA_MODE_START; // mode is always greater than SV1_INTRA_MODE_START
}

static INLINE int32_t SV1_is_inter_compound_mode(PredictionMode mode) {
    return mode >= SV1_COMP_INTER_MODE_START && mode <= SV1_COMP_INTER_MODE_END;
}

static INLINE int SV1_is_inter_singleref_mode(PredictionMode mode) {
    return mode >= SV1_SINGLE_INTER_MODE_START && mode < SV1_SINGLE_INTER_MODE_END;
}

//**********************************************************************************************************************//
// common.h
#define av1_zero(dest) memset(&(dest), 0, sizeof(dest))

//**********************************************************************************************************************//
// quant_common.h
#define MIN_QINDEX_VALUE MINQ
#define MAX_QINDEX_VALUE MAXQ

// av1_loopfilter.h
#define MAX_LOOP_FILTER 63
#define SIMD_WIDTH 16

typedef struct LoopFilter {
    int32_t filter_level[2];
    int32_t filter_level_u;
    int32_t filter_level_v;

    int32_t sharpness_level;

    uint8_t mode_ref_delta_enabled;
    uint8_t mode_ref_delta_update;

    // 0 = Intra, Last, Last2+Last3,
    // GF, BRF, ARF2, ARF
    int8_t ref_deltas[SV1_REF_FRAMES];

    // 0 = ZERO_MV, MV
    int8_t  mode_deltas[MAX_MODE_LF_DELTAS];
    int32_t combine_vert_horz_lf;
} LoopFilter;

// Need to align this structure so when it is declared and
// passed it can be loaded into vector registers.
typedef struct LoopFilterThresh {
    DECLARE_ALIGNED(SIMD_WIDTH, uint8_t, mblim[SIMD_WIDTH]);
    DECLARE_ALIGNED(SIMD_WIDTH, uint8_t, lim[SIMD_WIDTH]);
    DECLARE_ALIGNED(SIMD_WIDTH, uint8_t, hev_thr[SIMD_WIDTH]);
} LoopFilterThresh;

typedef struct LoopFilterInfoN {
    LoopFilterThresh lfthr[MAX_LOOP_FILTER + 1];
    uint8_t          lvl[MAX_PLANES][MAX_SEGMENTS][2][SV1_REF_FRAMES][MAX_MODE_LF_DELTAS];
} LoopFilterInfoN;

#define MAX_PARAMDIM 6

/*! Scale factors and scaling function pointers  when reference and current frame dimensions are not equal */
typedef struct ScaleFactors {
    int32_t x_scale_fp; // horizontal fixed point scale factor
    int32_t y_scale_fp; // vertical fixed point scale factor
    int32_t x_step_q4;
    int32_t y_step_q4;

    int32_t (*scale_value_x)(int32_t val, const struct ScaleFactors* sf);
    int32_t (*scale_value_y)(int32_t val, const struct ScaleFactors* sf);
} ScaleFactors;

/* clang-format off */
// ***************************** Definitions *****************************

#define SC_FRAMES_TO_IGNORE         1000 // The speed control algorith starts after SC_FRAMES_TO_IGNORE number frames.
#define SC_FRAMES_INTERVAL_SPEED      60 // The speed control Interval To Check the speed
#define SC_FRAMES_INTERVAL_T1         60 // The speed control Interval Threshold1
#define SC_FRAMES_INTERVAL_T2        180 // The speed control Interval Threshold2
#define SC_FRAMES_INTERVAL_T3        120 // The speed control Interval Threshold3

/** Redefine ASSERT() to avoid warnings
*/
#if defined _DEBUG || _DEBUG_
#define ASSERT assert
#elif defined _DEBUG
#define ASSERT assert
#else
#define ASSERT(exp) ((void)sizeof(exp))
#endif

#define ME_FILTER_TAP   4
#define SUB_SAD_SEARCH  0
#define FULL_SAD_SEARCH 1
/************************ INPUT CLASS **************************/
typedef enum ResolutionRange {
    INPUT_SIZE_240p_RANGE  = 0,
    INPUT_SIZE_360p_RANGE  = 1,
    INPUT_SIZE_480p_RANGE  = 2,
    INPUT_SIZE_720p_RANGE  = 3,
    INPUT_SIZE_1080p_RANGE = 4,
    INPUT_SIZE_4K_RANGE    = 5,
    INPUT_SIZE_8K_RANGE    = 6,
    INPUT_SIZE_COUNT       = 7
} ResolutionRange;

#define INPUT_SIZE_240p_TH                  0x28500      // 0.165 Million
#define INPUT_SIZE_360p_TH                  0x4CE00      // 0.315 Million
#define INPUT_SIZE_480p_TH                  0xA1400      // 0.661 Million
#define INPUT_SIZE_720p_TH                  0x16DA00     // 1.5 Million
#define INPUT_SIZE_1080p_TH                 0x535200     // 5.46 Million
#define INPUT_SIZE_4K_TH                    0x140A000    // 21 Million
#define INPUT_SIZE_8K_TH                    0X5028000    // 84 Million

// There must absolutely be no reason to use more than 2x of original bytes, assuming 4:2:0
#define BITSTREAM_BUFFER_SIZE(pixels)       ((pixels) * 3 / 2 * 2)

/** The Ptr type is intended to be used to pass pointers to and from the eBrisk
API.  This is a 32 bit pointer and is aligned on a 32 bit word boundary.
*/
typedef void *Ptr;

/** The String type is intended to be used to pass "C" type strings to and
from the eBrisk API.  The String type is a 32 bit pointer to a zero terminated
string.  The pointer is word aligned and the string is byte aligned.
*/
typedef char * String;

/** The Byte type is intended to be used to pass arrays of bytes such as
buffers to and from the eBrisk API.  The Byte type is a 32 bit pointer.
The pointer is word aligned and the buffer is byte aligned.
*/
typedef uint8_t * Byte;

/** The EB_SAMPLE type is intended to be used to pass arrays of bytes such as
buffers to and from the eBrisk API.  The Byte type is a 32 bit pointer.
The pointer is word aligned and the buffer is byte aligned.
*/

/** The MD_BIT_DEPTH_MODE type is used to describe the bitdepth of MD path.
*/

typedef enum MD_BIT_DEPTH_MODE {
    SVT_8_BIT_MD     = 0,    // 8bit mode decision
    SVT_10_BIT_MD    = 1,    // 10bit mode decision
    SVT_DUAL_BIT_MD  = 2     // Auto: 8bit & 10bit mode decision
} MD_BIT_DEPTH_MODE;

static INLINE int svt_aom_md_bd_shift(uint8_t hbd_md) {
    return hbd_md ? 2 : 0;
}
static INLINE uint64_t svt_aom_sse_to_8bit(uint64_t dist, uint8_t hbd_md) {
    return (uint64_t)ROUND_POWER_OF_TWO_64(dist, 2 * svt_aom_md_bd_shift(hbd_md));
}


typedef enum Tune {
    TUNE_VQ   = 0, // Visual Quality (video)
    TUNE_PSNR = 1, // Average of (PSNR, SSIM, VMAF)
    TUNE_SSIM = 2, // SSIM-optimized
    TUNE_IQ   = 3, // Image Quality
    TUNE_MS_SSIM = 4, // MS_SSIM and SSIMULACRA2 optimized
    TUNE_VMAF    = 5 // VMAF preprocessing (unsharp filter on luma)
} Tune;

/*
 * The SliceType type is used to describe the slice prediction type.
 */
typedef enum ATTRIBUTE_PACKED {
    B_SLICE = 0, // Inter frame
    I_SLICE = 1, // Intra only frame
    INVALID_SLICE = 0xFF
} SliceType;

#define SPEED_CONTROL_INIT_MOD ENC_M5;
typedef enum ATTRIBUTE_PACKED {
    REF_LIST_0 = 0,
    REF_LIST_1 = 1,
    TOTAL_NUM_OF_REF_LISTS = 2,
    INVALID_LIST = 0xFF
} RefList;

typedef enum ATTRIBUTE_PACKED {
    UNI_PRED_LIST_0 = 0,
    UNI_PRED_LIST_1 = 1,
    BI_PRED = 2,
    SVT_PREDDIRECTION_TOTAL = 3,
    INVALID_PRED_DIRECTION = 0xFF
} PredDirection;


/** The Handle type is used to define OS object handles for threads,
semaphores, mutexs, etc.
*/
typedef void * Handle;

/** The AtomicVarU32 type is used to define sn obj with its mutex
*/
typedef struct AtomicVarU32 {
    uint32_t  obj;
    Handle mutex;
} AtomicVarU32;

/**
object_ptr is a Ptr to the object being constructed.
object_init_data_ptr is a Ptr to a data structure used to initialize the object.
*/
typedef SvtErrorType(*Creator)(
    Ptr *object_dbl_ptr,
    Ptr object_init_data_ptr);

typedef enum DistCalcType {
    DIST_CALC_RESIDUAL = 0,    // SSE(Coefficients - ReconCoefficients)
    DIST_CALC_PREDICTION = 1,    // SSE(Coefficients) *Note - useful in modes that don't send residual coeff bits
    DIST_CALC_TOTAL = 2
} DistCalcType;

typedef enum DistType {
    DIST_SSD = 0,
    DIST_SSIM = 1,
    DIST_TOTAL = 2
} DistType;

typedef enum PtrType {
    SVT_N_PTR        = 0,     // malloc'd pointer
    SVT_C_PTR        = 1,     // calloc'd pointer
    SVT_A_PTR        = 2,     // malloc'd pointer aligned
    SVT_MUTEX        = 3,     // mutex
    SVT_SEMAPHORE    = 4,     // semaphore
    SVT_THREAD       = 5,      // thread handle
    SVT_PTR_TYPE_TOTAL,
} PtrType;

typedef struct MemoryMapEntry {
    Ptr                    ptr;            // points to a memory pointer
    PtrType                ptr_type;       // pointer type
    Ptr                    prev_entry;     // pointer to the prev entry
} MemoryMapEntry;

#define ALVALUE 64

#define SVT_CREATE_SEMAPHORE(pointer, initial_count, max_count) \
    do { \
        pointer = svt_create_semaphore(initial_count, max_count); \
        SVT_ADD_MEM(pointer, 1, SVT_SEMAPHORE); \
    }while (0)

#define SVT_DESTROY_SEMAPHORE(pointer) \
    do { \
        if (pointer) { \
            svt_destroy_semaphore(pointer); \
            SVT_REMOVE_MEM_ENTRY(pointer, SVT_SEMAPHORE); \
            pointer = NULL; \
        } \
    }while (0)

#define SVT_CREATE_MUTEX(pointer) \
    do { \
        pointer = svt_create_mutex(); \
        SVT_ADD_MEM(pointer, 1, SVT_MUTEX); \
    } while (0)

#define SVT_DESTROY_MUTEX(pointer) \
    do { \
        if (pointer) { \
            svt_destroy_mutex(pointer); \
            SVT_REMOVE_MEM_ENTRY(pointer, SVT_MUTEX); \
            pointer = NULL; \
        } \
    } while (0)

#define SVT_MEMSET(dst, val, count) \
memset(dst, val, count)

/**************************************
* Callback Functions
**************************************/
typedef struct Callback {
Ptr app_private_data;
Ptr handle;
void(*error_handler)(
    Ptr handle,
    uint32_t errorCode);
} Callback;

//***Encoding Parameters***
#define BLOCK_SIZE_64                               64u
#define LOG_MIN_BLOCK_SIZE                          3
#define MIN_BLOCK_SIZE                              (1 << LOG_MIN_BLOCK_SIZE)

// reference scaling definitions
#define MIN_RESIZE_DENOM                            8
#define MAX_RESIZE_DENOM                            16

//***Prediction Structure***
#define MAX_TEMPORAL_LAYERS                         6
#define MAX_ELAPSED_IDR_COUNT                       1024

#define _MVXT(mv)                                   ( (int16_t)((mv) &  0xFFFF) )
#define _MVYT(mv)                                   ( (int16_t)((mv) >> 16    ) )

#define HIGHER_THAN_CLASS_1_REGION_SPLIT_PER_WIDTH  4
#define HIGHER_THAN_CLASS_1_REGION_SPLIT_PER_HEIGHT 4

#define BlockMeanPrec uint8_t
#define BLOCK_MEAN_PREC_FULL 0
#define BLOCK_MEAN_PREC_SUB  1
typedef enum {
    DEFAULT_SHAPE = 0,
    N2_SHAPE      = 1,
    N4_SHAPE      = 2,
    ONLY_DC_SHAPE = 3
}TxCoeffShape;

typedef enum {
    CHROMA_MODE_0 = 0, // Full chroma search @ MD
    CHROMA_MODE_1 = 1, // Fast chroma search @ MD
    CHROMA_MODE_2 = 2  // Chroma blind @ MD
}ChromaLevel;

// Multi-Pass PD mode.
typedef enum MultiPassPdLevel {
    MULTI_PASS_PD_OFF = 0, // Single-pass PD (PD_PASS_1 only)
    MULTI_PASS_PD_ON  = 1, // Two-pass PD: PD_PASS_0 then PD_PASS_1
} MultiPassPdLevel;

typedef enum PdPass {
    PD_PASS_0 = 0, // Cheap first pass with limited tools
    PD_PASS_1 = 1, // Final pass with full tools, optionally guided by PD_PASS_0
    PD_PASS_TOTAL,
} PdPass;

typedef enum RasterScanCuIndex {
    // 2Nx2N [85 partitions]
    RASTER_SCAN_CU_INDEX_64x64    = 0,
    RASTER_SCAN_CU_INDEX_32x32_0  = 1,
    RASTER_SCAN_CU_INDEX_32x32_1  = 2,
    RASTER_SCAN_CU_INDEX_32x32_2  = 3,
    RASTER_SCAN_CU_INDEX_32x32_3  = 4,
    RASTER_SCAN_CU_INDEX_16x16_0  = 5,
    RASTER_SCAN_CU_INDEX_16x16_1  = 6,
    RASTER_SCAN_CU_INDEX_16x16_2  = 7,
    RASTER_SCAN_CU_INDEX_16x16_3  = 8,
    RASTER_SCAN_CU_INDEX_16x16_4  = 9,
    RASTER_SCAN_CU_INDEX_16x16_5  = 10,
    RASTER_SCAN_CU_INDEX_16x16_6  = 11,
    RASTER_SCAN_CU_INDEX_16x16_7  = 12,
    RASTER_SCAN_CU_INDEX_16x16_8  = 13,
    RASTER_SCAN_CU_INDEX_16x16_9  = 14,
    RASTER_SCAN_CU_INDEX_16x16_10 = 15,
    RASTER_SCAN_CU_INDEX_16x16_11 = 16,
    RASTER_SCAN_CU_INDEX_16x16_12 = 17,
    RASTER_SCAN_CU_INDEX_16x16_13 = 18,
    RASTER_SCAN_CU_INDEX_16x16_14 = 19,
    RASTER_SCAN_CU_INDEX_16x16_15 = 20,
    RASTER_SCAN_CU_INDEX_8x8_0    = 21,
    RASTER_SCAN_CU_INDEX_8x8_1    = 22,
    RASTER_SCAN_CU_INDEX_8x8_2    = 23,
    RASTER_SCAN_CU_INDEX_8x8_3    = 24,
    RASTER_SCAN_CU_INDEX_8x8_4    = 25,
    RASTER_SCAN_CU_INDEX_8x8_5    = 26,
    RASTER_SCAN_CU_INDEX_8x8_6    = 27,
    RASTER_SCAN_CU_INDEX_8x8_7    = 28,
    RASTER_SCAN_CU_INDEX_8x8_8    = 29,
    RASTER_SCAN_CU_INDEX_8x8_9    = 30,
    RASTER_SCAN_CU_INDEX_8x8_10   = 31,
    RASTER_SCAN_CU_INDEX_8x8_11   = 32,
    RASTER_SCAN_CU_INDEX_8x8_12   = 33,
    RASTER_SCAN_CU_INDEX_8x8_13   = 34,
    RASTER_SCAN_CU_INDEX_8x8_14   = 35,
    RASTER_SCAN_CU_INDEX_8x8_15   = 36,
    RASTER_SCAN_CU_INDEX_8x8_16   = 37,
    RASTER_SCAN_CU_INDEX_8x8_17   = 38,
    RASTER_SCAN_CU_INDEX_8x8_18   = 39,
    RASTER_SCAN_CU_INDEX_8x8_19   = 40,
    RASTER_SCAN_CU_INDEX_8x8_20   = 41,
    RASTER_SCAN_CU_INDEX_8x8_21   = 42,
    RASTER_SCAN_CU_INDEX_8x8_22   = 43,
    RASTER_SCAN_CU_INDEX_8x8_23   = 44,
    RASTER_SCAN_CU_INDEX_8x8_24   = 45,
    RASTER_SCAN_CU_INDEX_8x8_25   = 46,
    RASTER_SCAN_CU_INDEX_8x8_26   = 47,
    RASTER_SCAN_CU_INDEX_8x8_27   = 48,
    RASTER_SCAN_CU_INDEX_8x8_28   = 49,
    RASTER_SCAN_CU_INDEX_8x8_29   = 50,
    RASTER_SCAN_CU_INDEX_8x8_30   = 51,
    RASTER_SCAN_CU_INDEX_8x8_31   = 52,
    RASTER_SCAN_CU_INDEX_8x8_32   = 53,
    RASTER_SCAN_CU_INDEX_8x8_33   = 54,
    RASTER_SCAN_CU_INDEX_8x8_34   = 55,
    RASTER_SCAN_CU_INDEX_8x8_35   = 56,
    RASTER_SCAN_CU_INDEX_8x8_36   = 57,
    RASTER_SCAN_CU_INDEX_8x8_37   = 58,
    RASTER_SCAN_CU_INDEX_8x8_38   = 59,
    RASTER_SCAN_CU_INDEX_8x8_39   = 60,
    RASTER_SCAN_CU_INDEX_8x8_40   = 61,
    RASTER_SCAN_CU_INDEX_8x8_41   = 62,
    RASTER_SCAN_CU_INDEX_8x8_42   = 63,
    RASTER_SCAN_CU_INDEX_8x8_43   = 64,
    RASTER_SCAN_CU_INDEX_8x8_44   = 65,
    RASTER_SCAN_CU_INDEX_8x8_45   = 66,
    RASTER_SCAN_CU_INDEX_8x8_46   = 67,
    RASTER_SCAN_CU_INDEX_8x8_47   = 68,
    RASTER_SCAN_CU_INDEX_8x8_48   = 69,
    RASTER_SCAN_CU_INDEX_8x8_49   = 70,
    RASTER_SCAN_CU_INDEX_8x8_50   = 71,
    RASTER_SCAN_CU_INDEX_8x8_51   = 72,
    RASTER_SCAN_CU_INDEX_8x8_52   = 73,
    RASTER_SCAN_CU_INDEX_8x8_53   = 74,
    RASTER_SCAN_CU_INDEX_8x8_54   = 75,
    RASTER_SCAN_CU_INDEX_8x8_55   = 76,
    RASTER_SCAN_CU_INDEX_8x8_56   = 77,
    RASTER_SCAN_CU_INDEX_8x8_57   = 78,
    RASTER_SCAN_CU_INDEX_8x8_58   = 79,
    RASTER_SCAN_CU_INDEX_8x8_59   = 80,
    RASTER_SCAN_CU_INDEX_8x8_60   = 81,
    RASTER_SCAN_CU_INDEX_8x8_61   = 82,
    RASTER_SCAN_CU_INDEX_8x8_62   = 83,
    RASTER_SCAN_CU_INDEX_8x8_63   = 84
} RasterScanCuIndex;

typedef struct StatStruct {
    uint64_t   poc;
    uint64_t   total_num_bits;
    uint16_t    qindex;
    uint16_t    worst_qindex;
    uint8_t    temporal_layer_index;
} StatStruct;

typedef enum IntrabcMotionDirection {
    IBC_MOTION_ABOVE,
    IBC_MOTION_LEFT,
    IBC_MOTION_DIRECTIONS
} IntrabcMotionDirection;
typedef struct _EncHandle EncHandle;
typedef struct _ThreadContext ThreadContext;
typedef enum {
    // level of using SSIM based function to calculate distortion in MD
    SSIM_LVL_0 = 0,  // default, feature off
    SSIM_LVL_1 = 1,  // use ssim cost to find best candidate in product_full_mode_decision()
    SSIM_LVL_2 = 2,  // use ssim cost to find best tx type in tx_type_search()
    SSIM_LVL_3 = 3   // for both product_full_mode_decision() and tx_type_search()
} SsimLevel;

#define MAX_U32 0xFFFFFFFF

// Both SFRAME_FLEXIBLE_BASE and SFRAME_DEC_POSI_BASE use flexible insertion
#define IS_SFRAME_FLEXIBLE_INSERT(mode) (mode == SFRAME_FLEXIBLE_BASE || mode == SFRAME_DEC_POSI_BASE)

#ifdef __cplusplus
}
#endif
/* clang-format on */
#endif // definitions_h
