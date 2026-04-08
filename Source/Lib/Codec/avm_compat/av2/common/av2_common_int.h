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
 * SVT2 stub for av2/common/av2_common_int.h
 *
 * Contains only the subset of types from avm-a/av2/common/av2_common_int.h
 * that are needed by the AVM compatibility layer (avm_bitstream.c /
 * Av2SequenceHeader.h).
 */

#ifndef AVM_COMPAT_AV2_COMMON_INT_H_
#define AVM_COMPAT_AV2_COMMON_INT_H_

#include <stdint.h>
#include <stdbool.h>

#include "avm_compat/av2/common/blockd.h"
#include "avm_compat/av2/common/enums.h"
#include "avm_compat/av2/common/quant_common.h"
#include "avm_compat/av2/common/seg_common.h"
#include "avm_compat/av2/common/av2_loopfilter.h"
#include "avm_compat/avm_dsp/grain_synthesis.h"
#include "avm_compat/av2/common/entropymode.h"
#include "mv.h"

// From avm_codec.h
/*!\brief OBU types. */
typedef enum ATTRIBUTE_PACKED {
#if AVM_EC
    /* AVM/AV2 OBU type values - 5-bit header field */
    OBU_SEQUENCE_HEADER = 1,
    OBU_TEMPORAL_DELIMITER,
    OBU_MULTI_FRAME_HEADER,
    OBU_CLOSED_LOOP_KEY,
    OBU_OPEN_LOOP_KEY,
    OBU_LEADING_TILE_GROUP,
    OBU_REGULAR_TILE_GROUP,
    OBU_METADATA_SHORT,
    OBU_METADATA_GROUP,
    OBU_SWITCH,
    OBU_LEADING_SEF,
    OBU_REGULAR_SEF,
    OBU_LEADING_TIP,
    OBU_REGULAR_TIP,
    OBU_BUFFER_REMOVAL_TIMING,
    OBU_LAYER_CONFIGURATION_RECORD,
    OBU_ATLAS_SEGMENT,
    OBU_OPERATING_POINT_SET,
    OBU_BRIDGE_FRAME,
    // Multi-stream decoder operation OBU
    OBU_MULTI_STREAM_DECODER_OPERATION,
    OBU_RAS_FRAME,
    OBU_QUANTIZATION_MATRIX,
    OBU_FILM_GRAIN_MODEL,
    OBU_CONTENT_INTERPRETATION,
    OBU_PADDING,
    NUM_OBU_TYPES,
    OBU_METADATA = 5, /* TODO: map to AVM_OBU_METADATA_SHORT=8 when metadata port is done */
#else
    /* AV1 OBU type values - 4-bit header field */
    OBU_SEQUENCE_HEADER        = 1,
    OBU_TEMPORAL_DELIMITER     = 2,
    OBU_FRAME_HEADER           = 3,
    OBU_TILE_GROUP             = 4,
    OBU_METADATA               = 5,
    OBU_FRAME                  = 6,
    OBU_REDUNDANT_FRAME_HEADER = 7,
    OBU_PADDING                = 15,
#endif
} OBU_TYPE;
typedef OBU_TYPE ObuType;

/* -------------------------------------------------------------------------
 * DC-quant delta coding width  (avm-a/av2/common/av2_common_int.h line 66)
 * ----------------------------------------------------------------------- */
#define DELTA_DCQUANT_BITS 5
#define DELTA_DCQUANT_MAX (1 << (DELTA_DCQUANT_BITS - 2))
#define DELTA_DCQUANT_MIN (DELTA_DCQUANT_MAX - (1 << DELTA_DCQUANT_BITS) + 1)

/* -------------------------------------------------------------------------
 * Tile geometry limits
 * ----------------------------------------------------------------------- */
#define AV2_MAX_TILE_COLS 64
#define AV2_MAX_TILE_ROWS 64

/* -------------------------------------------------------------------------
 * DRL list reordering mode
 * ----------------------------------------------------------------------- */
typedef enum {
    DRL_REORDER_DISABLED   = 0,
    DRL_REORDER_CONSTRAINT = 1,
    DRL_REORDER_ALWAYS     = 2,
    DRL_REORDER_TYPES,
} DRL_REORDER_TYPE;

/* -------------------------------------------------------------------------
 * Whether CDEF is applied on blocks with skip_txfm=1
 * ----------------------------------------------------------------------- */
typedef enum {
    CDEF_ON_SKIP_TXFM_DISABLED  = 0,
    CDEF_ON_SKIP_TXFM_ALWAYS_ON = 1,
    CDEF_ON_SKIP_TXFM_ADAPTIVE  = 2,
} CDEF_ON_SKIP_TXFM_TYPE;

/* -------------------------------------------------------------------------
 * Optical-flow MV refinement granularity
 * ----------------------------------------------------------------------- */
/*!\brief Sequence level OPFL refine types. */
typedef enum {
    /**< MV refinement is disabled for all frames. */
    AVM_OPFL_REFINE_NONE,
    /**< MV refinement is switchable per block and signaled by the encoder for all
   * frames. */
    AVM_OPFL_REFINE_SWITCHABLE,
    /**< MV refinement is done for all compound average blocks for all frames. */
    AVM_OPFL_REFINE_ALL,
    /**< One among the three above types is automatically selected by the encoder
   * for each frame. */
    AVM_OPFL_REFINE_AUTO,
} avm_opfl_refine_type;

/* -------------------------------------------------------------------------
 * Per-sequence order-hint parameters
 * ----------------------------------------------------------------------- */
typedef struct {
    int order_hint_bits_minus_1;
    int enable_ref_frame_mvs;
    int reduced_ref_frame_mvs_mode;
} AV2_OrderHintInfo;

/* -------------------------------------------------------------------------
 * Picture conformance window (crop offsets in luma samples)
 * ----------------------------------------------------------------------- */
typedef struct CropWindow {
    bool conf_win_enabled_flag;
    int  conf_win_left_offset;
    int  conf_win_right_offset;
    int  conf_win_top_offset;
    int  conf_win_bottom_offset;
} CropWindow;

/* -------------------------------------------------------------------------
 * Decoder model timing info.
 * Only fields accessed when decoder_model_info_present_flag=1 are kept;
 * that flag is 0 in our default SPS so this struct is written but not read.
 * ----------------------------------------------------------------------- */
typedef struct {
    uint32_t num_units_in_decoding_tick;
} avm_dec_model_info_t;

/* -------------------------------------------------------------------------
 * Sequence-level tile geometry descriptor.
 * Only relevant when seq_tile_info_present_flag=1 (0 in our defaults).
 * ----------------------------------------------------------------------- */
typedef struct CommonTileParams {
    int mi_rows, mi_cols;
    int sb_rows, sb_cols;
    int mib_size_log2;
    int cols, rows;
    int max_width_sb, max_height_sb;
    int min_inner_width;
    int uniform_spacing;
    int log2_cols, log2_rows;
    int width, height;
    int min_log2_cols, min_log2_rows;
    int max_log2_cols, max_log2_rows;
    int min_log2;
    int scale_sb;
    int col_start_sb[AV2_MAX_TILE_COLS + 1];
    int row_start_sb[AV2_MAX_TILE_ROWS + 1];
} CommonTileParams;

typedef struct TileInfoSyntax {
    uint8_t          allow_tile_info_change;
    CommonTileParams tile_info;
} TileInfoSyntax;

typedef struct {
    int delta_q_present_flag;
    // Resolution of delta quant
    int delta_q_res;
} DeltaQInfo;

/* -------------------------------------------------------------------------
 * LR default UV disable mask
 * (enable_restoration=0 in our defaults so this path is never entered)
 * ----------------------------------------------------------------------- */
#define DEF_UV_LR_TOOLS_DISABLE_MASK 0

typedef struct SequenceHeader {
    int seq_header_id;

    int seq_lcr_id;

    int num_bits_width;
    int num_bits_height;
    int max_frame_width;
    int max_frame_height;

    /*BLOCK_SIZE*/ int sb_size; // Size of the superblock used for this frame

    int mib_size; // Size of the superblock in units of MI blocks
    int mib_size_log2; // Log 2 of above.

    int enable_explicit_ref_frame_map; // Explicitly signal the reference frame
    // mapping

    int     def_max_drl_bits; // default max drl bits for MVs
    uint8_t allow_frame_max_drl_bits; // whether to allow frame level update
    int     def_max_bvp_drl_bits; // default max ibc drl bits for MVs
    uint8_t allow_frame_max_bvp_drl_bits; // whether to allow frame level update
    int     num_same_ref_compound; // Number of the allowed same reference frames for
    // the compound mode
    int ref_frames; // number of all decoded picture buffers
    int ref_frames_log2; // ceiling of the log2 value of the number of all
    // decoded picture buffers (ref_frames)

    AV2_OrderHintInfo order_hint_info;

    uint8_t force_screen_content_tools; // 0 - force off
    // 1 - force on
    // 2 - adaptive
    uint8_t still_picture; // Video is a single frame still picture
    uint8_t single_picture_header_flag; // Use reduced header for still picture
    uint8_t force_integer_mv; // 0 - Don't force. MV can use subpel
    // 1 - force to integer
    // 2 - adaptive
    uint8_t enable_tcq; // Seq: 0 - disable, 1: 8-state, 2: 8-state (frame adap)
    uint8_t enable_sdp; // enables/disables semi-decoupled partitioning
    uint8_t enable_extended_sdp; // enables/disables extended semi-decoupled
    // partitioning
    uint8_t enable_mrls; // enables/disables multiple reference line selection
    uint8_t enable_tip; // enables/disables temporal interpolated prediction
    uint8_t enable_tip_hole_fill; // enables/disables hole fill for TIP
    uint8_t enable_tip_refinemv; // enables/disables RefineMv and OPFL for TIP
    uint8_t enable_tip_explicit_qp; // enables/disables explicit qp for TIP
    uint8_t enable_mv_traj; // enables/disables mv trajectory tracking
    uint8_t enable_bawp; // enables/disables block adaptive weighted prediction
    uint8_t enable_cwp; // enables/disables compound weighted prediction
    uint8_t enable_imp_msk_bld; // enable implicit masked blending

    uint8_t enable_fsc; // enables/disables forward skip coding
    uint8_t enable_idtx_intra; // enables/disables idtx for intra
    uint8_t enable_intra_dip; // enables/disables intra_dip
    uint8_t enable_intra_edge_filter; // enables/disables edge upsampling
    uint8_t enable_ist; // enables/disables intra secondary transform
    uint8_t enable_inter_ist; // enables/disables inter secondary transform
    uint8_t enable_chroma_dctonly; // enables/disables dct only for chroma
    uint8_t enable_cfl_intra; // enables/disables CFL
    uint8_t enable_mhccp; // enables/disables MHCCP
    uint8_t enable_inter_ddt; // enables/disables inter data-driven transform
    uint8_t reduced_tx_part_set; // use reduced transform block partition set
    uint8_t enable_cctx; // enables/disables cross-chroma component transform
    uint8_t enable_ibp; // enables/disables intra bi-prediction(IBP)
    uint8_t enable_adaptive_mvd; // enables/disables adaptive MVD resolution
    uint8_t enable_flex_mvres; // enables/disables flexible MV resolution

    uint8_t cfl_ds_filter_index; // enable/disables adaptive downsampling filter

    uint8_t enable_joint_mvd; // enables/disables joint MVD coding

    uint8_t enable_refinemv; // enables/disables refineMV mode

    uint8_t enable_mvd_sign_derive; // enables/disables MVD sign derivation

    int seq_enabled_motion_modes; // Bit mask of enabled motion modes for
    // sequence

    uint8_t seq_frame_motion_modes_present_flag; // Flag to enable signaling of
    // motion modes in the frame header

    int enable_six_param_warp_delta; // enables/disables six parameter warp delta

    uint8_t              enable_masked_compound; // enables/disables masked compound
    avm_opfl_refine_type enable_opfl_refine; // optical flow refinement type for
    // this frame
    uint8_t disable_loopfilters_across_tiles;
    uint8_t enable_cdef; // To turn on/off CDEF
    uint8_t enable_gdf; // To turn on/off GDF
    uint8_t gdf_unit_matches_sb_size; // GDF unit size matches superblock size
    uint8_t enable_restoration; // To turn on/off loop restoration
    uint8_t enable_ccso; // To turn on/off CCSO
    uint8_t ccso_unit_matches_sb_size; // CCSO unit size matches superblock size
    uint8_t enable_lf_sub_pu; // To turn on/off sub-block deblocking
    uint8_t enable_refmvbank; // To turn on/off Ref MV Bank
    uint8_t enable_bru; // To turn on/off backward reference updating
    uint8_t enable_drl_reorder; // 0 - DRL reorder is disabled
    // 1 - DRL reorder with constraints
    // 2 - Always reorder DRL
    uint8_t enable_cdef_on_skip_txfm; // 0 - CDEF on skip_txfm = 1 is disabled
    // 1 - CDEF on skip_txfm = 1 is always on
    // 2 - Allow to turn on or off the CDEF on skip_txfm = 1 at the frame level
    uint8_t enable_avg_cdf; // enable CDF averaging
    uint8_t avg_cdf_type; // 0 - Frame averaging for CDF initialization
    // 1 - Tile averaging for CDF initialization
    uint8_t lr_tools_disable_mask[2]; // mask of lr tool(s) to disable.
    // To disable tool i in RestorationType
    // enum where:
    // 1 <= i <= RESTORE_SWITCHABLE_TYPES, set
    // the ith bit in least to most significant
    // order to 1.
    uint8_t enable_parity_hiding; // To turn on/off PAR_HIDING
    uint8_t enable_ext_partitions; // enable extended partitions
    uint8_t enable_uneven_4way_partitions; // enable uneven 4way partition
    uint8_t max_pb_aspect_ratio_log2_m1; // Can be 0, 1, or 2.
    bool    enable_global_motion;
    uint8_t enable_short_refresh_frame_flags;
    uint8_t number_of_bits_for_lt_frame_id;
    uint8_t enable_ext_seg;

    AV2_LEVEL         seq_max_level_idx;
    uint8_t           seq_tier;
    int               seq_max_display_model_info_present_flag;
    int               seq_max_initial_display_delay_minus_1;
    int               seq_max_decoder_model_present_flag;
    int               seq_max_decoder_buffer_delay;
    int               seq_max_encoder_buffer_delay;
    int               seq_max_low_delay_mode_flag;
    BITSTREAM_PROFILE seq_profile_idc;
    // Maximum number of embedded layers that are supported in the bitstream
    int seq_max_mlayer_cnt;

    // Color config.
    /*avm_bit_depth_t*/ int bit_depth; // AVM_BITS_8 in profile 0 or 1,
    // AVM_BITS_10 or AVM_BITS_12 in profile 2 or 3.
    uint8_t monochrome; // Monochorme video
    int     subsampling_x; // Chroma subsampling for x
    int     subsampling_y; // Chroma subsampling for y
    uint8_t equal_ac_dc_q; // force ac, dc quantizers in each plane to be equal
    uint8_t separate_uv_delta_q;
    int8_t  base_y_dc_delta_q;
    int8_t  base_uv_dc_delta_q;
    int8_t  base_uv_ac_delta_q;
    uint8_t y_dc_delta_q_enabled;
    uint8_t uv_dc_delta_q_enabled;
    uint8_t uv_ac_delta_q_enabled;
    uint8_t film_grain_params_present;

    uint8_t        seq_tile_info_present_flag; // whether seq level tile_info exists
    TileInfoSyntax tile_params;

    // Operating point info.
    int                  operating_points_cnt_minus_1;
    int                  operating_point_idc[MAX_NUM_OPERATING_POINTS];
    uint8_t              decoder_model_info_present_flag;
    avm_dec_model_info_t decoder_model_info;
    uint8_t              display_model_info_present_flag;

    // Layer dependency structure descriptors
    int max_tlayer_id;
    int max_mlayer_id;
    // Layer dependency signaling present flag
    int tlayer_dependency_present_flag;
    int mlayer_dependency_present_flag;
    // Layer dependency structure arrays
    int tlayer_dependency_map[MAX_NUM_MLAYERS][MAX_NUM_TLAYERS][MAX_NUM_TLAYERS];
    int mlayer_dependency_map[MAX_NUM_MLAYERS][MAX_NUM_MLAYERS];
    // Flag indicating tlayer map signaling per mlayer
    int multi_tlayer_dependency_map_present_flag;

    uint8_t df_par_bits_minus2;

    CropWindow             conf;
    uint8_t                seq_seg_info_present_flag;
    SegmentationInfoSyntax seg_params;
    int                    allow_seg_info_change;
    int                    seq_extension_present_flag;
    // IMPORTANT: the op_params member must be at the end of the struct so that
    // are_seq_headers_consistent() can be implemented with a memcmp() call.
    // TODO(urvang): We probably don't need the +1 here.
    //avm_dec_model_op_parameters_t op_params[MAX_NUM_OPERATING_POINTS + 1];
} SequenceHeader;

//typedef struct {
//    FrameType frame_type;
//    //ObuType cm_obu_type;
//    ReferenceMode reference_mode;
//
//    //ObuType
//    //    print_obu_type;  // Last OBU type. Used to report OBU type by encoder.
//
//    unsigned int order_hint;
//    unsigned int display_order_hint;
//    unsigned int display_order_hint_restricted;
//    int long_term_id;
//    // Frame's level within the hierarchical structure
//    unsigned int pyramid_level;
//    unsigned int tlayer_id;
//    unsigned int absolute_poc;
//    unsigned int key_frame_number;
//    unsigned int frame_number;
//    int mlayer_id;
//    int xlayer_id;
//    //SkipModeInfo skip_mode_info;
//    int refresh_frame_flags;  // Which ref frames are overwritten by this frame
//    bool tile_info_present_in_frame_header;
//} CurrentFrame;

typedef struct CommonQuantParams CommonQuantParams;

/*!
 * \brief Parameters related to quantization at the frame level.
 */
struct CommonQuantParams {
    /*!
     * Base qindex of the frame in the range 0 to 255.
     */
    int base_qindex;

    /*!
     * Delta of qindex (from base_qindex) for Y plane DC coefficient.
     * Note: y_ac_delta_q is implicitly 0.
     */
    int y_dc_delta_q;

    /*!
     * Delta of qindex (from base_qindex) for U plane DC coefficients.
     */
    int u_dc_delta_q;
    /*!
     * Delta of qindex (from base_qindex) for U plane AC coefficients.
     */
    int v_dc_delta_q;

    /*!
     * Delta of qindex (from base_qindex) for V plane DC coefficients.
     * Same as those for U plane if cm->seq_params.separate_uv_delta_q == 0.
     */
    int u_ac_delta_q;
    /*!
     * Delta of qindex (from base_qindex) for V plane AC coefficients.
     * Same as those for U plane if cm->seq_params.separate_uv_delta_q == 0.
     */
    int v_ac_delta_q;

    /*
     * Note: The qindex per superblock may have a delta from the qindex obtained
     * at frame level from parameters above, based on 'cm->delta_q_info'.
     */

    /**
      * \name True dequantizers.
      * The dequantizers below are true dequantizers used only in the
      * dequantization process.  They have the same coefficient
      * shift/scale as TX.
      */
    /**@{*/
    int32_t y_dequant_QTX[MAX_SEGMENTS][2]; /*!< Dequant for Y plane */
    int32_t u_dequant_QTX[MAX_SEGMENTS][2]; /*!< Dequant for U plane */
    int32_t v_dequant_QTX[MAX_SEGMENTS][2]; /*!< Dequant for V plane */
    /**@}*/

    /**
     * \name Raw quantization matrix tables.
     * We only use wt_matrix_ref[q] and iwt_matrix_ref[q]
     * for q = 0, ..., NUM_QM_LEVELS - 2.
     */
    /**@{*/
    /*!
      * Raw quantization matrix table (accessed via gqmatrix).
      */
    // Second index: 0:Y, 1:U, 2:V
    qm_val_t wt_matrix_ref[AV2_NUM_QM_LEVELS - 1][3][QM_TOTAL_SIZE];
    /*!
     * Raw dquantization matrix table (accessed via giqmatrix).
     */
    // Second index: 0:Y, 1:U, 2:V
    qm_val_t iwt_matrix_ref[AV2_NUM_QM_LEVELS - 1][3][QM_TOTAL_SIZE];
    /**@}*/

    /**
     * \name Global quantization matrix tables.
     */
    /**@{*/
    /*!
      * Global dquantization matrix table.
      */
    const qm_val_t* giqmatrix[AV2_NUM_QM_LEVELS][3][SV1_TX_SIZES_ALL];
    /*!
     * Global quantization matrix table.
     */
    const qm_val_t* gqmatrix[AV2_NUM_QM_LEVELS][3][SV1_TX_SIZES_ALL];
    /**@}*/

    /**
     * \name Local dequantization matrix tables for each frame.
     */
    /**@{*/
    /*!
      * Local dequant matrix for Y plane.
      */
    const qm_val_t* y_iqmatrix[MAX_SEGMENTS][SV1_TX_SIZES_ALL];
    /*!
     * Local dequant matrix for U plane.
     */
    const qm_val_t* u_iqmatrix[MAX_SEGMENTS][SV1_TX_SIZES_ALL];
    /*!
     * Local dequant matrix for V plane.
     */
    const qm_val_t* v_iqmatrix[MAX_SEGMENTS][SV1_TX_SIZES_ALL];
    /**@}*/

    /*!
     * Flag indicating whether quantization matrices are being used:
     *  - If true, qm_y, qm_u and qm_v indicate the level indices to be used to
     *    access appropriate global quant matrix tables.
     *  - If false, we implicitly use level index 'NUM_QM_LEVELS - 1'.
     */
    bool using_qmatrix;
    /*!
     * Number of QM levels available for use by the segments in the frame.
     * Range is 1..4.
     */
    uint8_t pic_qm_num;
    uint8_t qm_index_bits; /*!< Equal to CeilLog2(pic_qm_num) */
    /**
     * \name Valid only when using_qmatrix == true
     * Indicate the level indices to be used to access appropriate global quant
     * matrix tables.
     */
    /**@{*/
    uint8_t qm_y[4]; /*!< QM levels for Y plane */
    uint8_t qm_u[4]; /*!< QM levels for U plane */
    uint8_t qm_v[4]; /*!< QM levels for V plane */
    /**@}*/
    /*!
     * qm_index[segmentId] selects a QM level for segmentID
     * Range is 0..pic_qm_num - 1.
     */
    uint8_t qm_index[MAX_SEGMENTS];
};

/** ccso info */
typedef struct {
    bool reuse_ccso[CCSO_NUM_COMPONENTS];
    bool sb_reuse_ccso[CCSO_NUM_COMPONENTS];
    /** ccso band offset only option */
    uint8_t ccso_bo_only[CCSO_NUM_COMPONENTS];
    /** ccso frame flag */
    bool ccso_frame_flag;
    /** ccso enable */
    bool ccso_enable[CCSO_NUM_COMPONENTS];
    /** ccso filter offset */
    int8_t filter_offset[CCSO_NUM_COMPONENTS][CCSO_BAND_NUM * 16];
    /** ccso log2 of max bands */
    int max_band_log2[CCSO_NUM_COMPONENTS];
    /** quant index */
    uint8_t quant_idx[CCSO_NUM_COMPONENTS];
    uint8_t scale_idx[CCSO_NUM_COMPONENTS];
    /** extended filter support */
    uint8_t ext_filter_support[CCSO_NUM_COMPONENTS];
    bool*   sb_filter_control[3];
    /** edge classifier index */
    uint8_t      edge_clf[CCSO_NUM_COMPONENTS];
    uint8_t      ccso_ref_idx[CCSO_NUM_COMPONENTS];
    int          subsampling_x[CCSO_NUM_COMPONENTS]; // used at encoder side only
    int          subsampling_y[CCSO_NUM_COMPONENTS]; // used at encoder side only
    unsigned int reuse_root_ref[CCSO_NUM_COMPONENTS]; // only used in encoder-side for rdo
    // speedup
    int ccso_blk_size;
} CcsoInfo;

#define GDF_TEST_INP_PREC 10
#define GDF_TEST_FRAME_BOUNDARY_SIZE 0
#define GDF_TEST_EXTRA_HOR_BORDER 6
#define GDF_TEST_EXTRA_VER_BORDER 6

#define GDF_TEST_BLK_SIZE 128
#define GDF_TEST_STRIPE_OFF 8 // GDF_TEST_STRIPE_OFF has to be multiple of 8
#define GDF_ERR_STRIDE_MARGIN 16
#define GDF_TEST_STRIPE_SIZE 64 // GDF_TEST_BLK_SIZE has to be multiple of GDF_TEST_STRIPE_SIZE

/*!
 * \brief Structure used for GDF (Guided Detail Filter).
 */
typedef struct {
    int gdf_mode; /*!< GDF frame flag (0 : disable,
                         1 : enable all block,
                         2 : enable with block level on/off */
    int gdf_pic_qp_idx; /*!< GDF frame parameter indicates quality (QP) bucket */
    int gdf_pic_scale_idx; /*!< GDF frame parameter indicates scale factor */
    int gdf_block_size; /*!< GDF parameter indicates block size for on/off */
    int gdf_block_num; /*!< GDF parameter indicates number of blocks */
    int gdf_block_num_h; /*!< GDF parameter indicates number of blocks vertically
                          */
    int gdf_block_num_w; /*!< GDF parameter indicates number of blocks
                          horizontally */
    int gdf_stripe_size; /*!< GDF parameter indicates stripe size */
    int gdf_unit_size; /*!< GDF parameter indicates feature extract/error lookup
                          size */

    int* gdf_block_flags; /*!< GDF array store block on/off flags, active if
                           gdf_mode == 2 */

    int        err_height; /*!< Height of GDF memory storing look-uped expected coding
                     error */
    int        err_stride; /*!< Stride of GDF memory storing look-uped expected coding
                     error */
    int        lap_stride; /*!< Stride of GDF memory storing laplacian values */
    int        cls_stride; /*!< Stride of GDF memory storing class values */
    uint16_t** lap_ptr; /*!< GDF poiter to memory storing laplacian values */
    uint32_t*  cls_ptr; /*!< GDF poiter to memory storing class values */
    int16_t*   err_ptr; /*!< GDF poiter to memory storing look-uped expected coding
                        error */
    uint16_t*  inp_ptr; /*!< GDF poiter to memory storing guided frame for GDF,
                        i.e., before LF frame */
    uint16_t*  inp_pad_ptr; /*!< Pointer to padded and actually allocated data
                            into which inp_ptr points */
    int        inp_stride; /*!< Stride of GDF memory storing guided frame */
    //GDFLineBuffers* glbs;  /*!< Line buffers needed by Guided detail filter */
    int       gdf_vert_blks_per_tile[MAX_TILE_ROWS]; /*!< # vert blocks per tile */
    int       gdf_horz_blks_per_tile[MAX_TILE_COLS]; /*!< # horz blocks per tile */
    int       gdf_vert_stripes_per_tile[MAX_TILE_ROWS]; /*!< # stripes per tile */
    uint16_t* tmp_save_left; /*!< pointer to memory storing pixels to
                               left of tile boundary */
    uint16_t* tmp_save_right; /*!< pointer to memory storing pixels to
                               right of tile boundary */
} GdfInfo;

/*!\brief Parameters related to CDEF */
typedef struct {
    //! CDEF column line buffer
    uint16_t* colbuf[MAX_MB_PLANE];
    //! CDEF top & bottom line buffer
    uint16_t* linebuf[MAX_MB_PLANE];
    //! CDEF intermediate buffer
    uint16_t* srcbuf;
    //! CDEF column line buffer sizes
    size_t allocated_colbuf_size[MAX_MB_PLANE];
    //! CDEF top and bottom line buffer sizes
    size_t allocated_linebuf_size[MAX_MB_PLANE];
    //! CDEF intermediate buffer size
    size_t allocated_srcbuf_size;
    //! CDEF damping factor
    int cdef_damping;
    //! Number of CDEF strength values
    int nb_cdef_strengths;
    //! CDEF strength values for luma
    int cdef_strengths[CDEF_MAX_STRENGTHS];
    //! CDEF strength values for chroma
    int cdef_uv_strengths[CDEF_MAX_STRENGTHS];
    //! Frame level flag to on or off CDEF on skip_txfm = 1
    int cdef_on_skip_txfm_frame_enable;
    //! CDEF on/off for current frame
    int cdef_frame_enable;
    //! Number of CDEF strength values in bits
    int cdef_bits;
    //! Number of rows in the frame in 4 pixel
    int allocated_mi_rows;
    //! Number of CDEF workers
    int allocated_num_workers;
} CdefInfo;

enum {
    /*!
     * MV refinement disabled for the current frame.
     */
    REFINE_NONE = 0,
    /*!
     * MV refinement is switchable per block for the current frame.
     */
    REFINE_SWITCHABLE = 1,
    /*!
      * MV refinement applied to all compound blocks for the current frame.
      */
    REFINE_ALL = 2,
} UENUM1BYTE(OPTFLOW_REFINE_TYPE);

enum {
    /**
     * TIP frame generation is disabled
     */
    TIP_FRAME_DISABLED = 0,
    /**
     * TIP frame is used as a reference frame
     */
    TIP_FRAME_AS_REF,
    /**
      * TIP frame is directly output for displaying
      */
    TIP_FRAME_AS_OUTPUT,
    /**
       * TIP frame maximum mode
       */
    TIP_FRAME_MODES,
} UENUM1BYTE(TIP_FRAME_MODE);

enum {
    /**
     * Cross frame context initialization is disabled
     */
    CROSS_FRAME_CONTEXT_DISABLED,
    /**
     * Cross frame context initialization is enabled.
     * Current frame context can be initialized with updated contexts from a
     * previously decoded frame
     */
    CROSS_FRAME_CONTEXT_FORWARD,
} UENUM1BYTE(CROSS_FRAME_CONTEXT_MODE);

enum {
    SINGLE_REFERENCE      = 0,
    COMPOUND_REFERENCE    = 1,
    REFERENCE_MODE_SELECT = 2,
    REFERENCE_MODES       = 3,
} UENUM1BYTE(REFERENCE_MODE);

typedef REFERENCE_MODE ReferenceMode;

typedef struct {
    int skip_mode_allowed;
    int skip_mode_flag;
    int ref_frame_idx_0;
    int ref_frame_idx_1;
} SkipModeInfo;

typedef struct {
    FRAME_TYPE     frame_type;
    OBU_TYPE       cm_obu_type;
    REFERENCE_MODE reference_mode;

    OBU_TYPE
    print_obu_type; // Last OBU type. Used to report OBU type by encoder.

    unsigned int order_hint;
    unsigned int display_order_hint;
    unsigned int display_order_hint_restricted;
    int          long_term_id;
    // Frame's level within the hierarchical structure
    unsigned int pyramid_level;
    unsigned int tlayer_id;
    unsigned int absolute_poc;
    unsigned int key_frame_number;
    unsigned int frame_number;
    int          mlayer_id;
    int          xlayer_id;
    SkipModeInfo skip_mode_info;
    int          refresh_frame_flags; // Which ref frames are overwritten by this frame
    bool         tile_info_present_in_frame_header;
} CurrentFrame;

/*!
 * \brief Frame level features.
 */
typedef struct {
    /*!
     * If true, CDF update in the symbol encoding/decoding process is disabled.
     */
    bool disable_cdf_update;
    /*!
     * The total number of symbols of the current frame.
     */
    uint64_t frame_symbol_count;
    /*!
     * The maximum allowable mv precision of the current frame.
     */
    MvSubpelPrecision fr_mv_precision;
    /*!
     * The most probable mv precision of the current frame.
     */
    MvSubpelPrecision most_probable_fr_mv_precision;

    /*!
     * If true, force integer motion vectors; if false, use the default.
     */
    bool cur_frame_force_integer_mv;
    /*!
     * If true, allow the mv precision to be changed at the prediction block
     * level.
     */
    bool use_pb_mv_precision;

    /*!
     * If true, palette tool and/or intra block copy tools may be used.
     */
    bool allow_screen_content_tools;
    bool allow_intrabc; /*!< If true, intra block copy tool may be used. */
    /*!
     * check if the content is detected as screen content from the detector
     */
    bool is_scc_content_by_detector;

    /*!
     * allow_screen_content_tools on key frames
     */
    bool kf_allow_sc_tools;
    bool allow_global_intrabc; /*!< If true, intra block copy tool may use the
                                 global search range. */
    bool allow_local_intrabc; /*!< If true, intra block copy tool may use the
                                local  search range. */

    bool allow_warpmv_mode; /*!< If true, frame may use WARPMV mode. */

    /*!
     * If true, using previous frames' motion vectors for prediction is allowed.
     */
    bool allow_ref_frame_mvs;
    /*!
     * If true, frame is fully lossless at coded resolution.
     * */
    bool coded_lossless;
    /*!
     * If true, frame is fully lossless at upscaled resolution.
     */
    bool all_lossless;
    /*!
     * If true, segment is fully lossless and loop filters will be skipped for
     * lossless segment
     */
    bool lossless_segment[MAX_SEGMENTS];

    /*!
     * If true, segment is fully lossless and loop filters will be skipped for
     * lossless segment
     */
    bool has_lossless_segment;

    /*!
     * If true, the frame is restricted to a reduced subset of the full set of
     * transform types.
     */
    uint8_t reduced_tx_set_used;

    TX_MODE      tx_mode; /*!< Transform mode at frame level. */
    InterpFilter interp_filter; /*!< Interpolation filter at frame level. */
    /*!
     * The reference frame that contains the CDF values and other state that
     * should be loaded at the start of the frame.
     */
    int primary_ref_frame;
    /*!
     * The derived primary reference frame.
     */
    int derived_primary_ref_frame;
    /*!
     * The derived secondary reference frame.
     */
    int derived_secondary_ref_frame;
    /*!
     * Byte alignment of the planes in the reference buffers.
     */
    int byte_alignment;
    /*!
     * Flag signaling how frame contexts should be initialized at the beginning of
     * a frame decode.
     */
    CROSS_FRAME_CONTEXT_MODE cross_frame_context;
    /*!
     * Max_drl_bits. Note number of ref MVs allowed is max_drl_bits + 1
     */
    int max_drl_bits;
    /*!
     * Max_bvp_drl_bits. Note number of IntraBC ref BVs allowed is
     * max_bvp_drl_bits + 1
     */
    int max_bvp_drl_bits;
    /*!
     * Ternary symbol for optical flow refinement type. 0: do not refine,
     * 1: always refine, 2: switchable at block level.
     */
    OPTFLOW_REFINE_TYPE opfl_refine_type;
    /*!
     * TIP mode.
     */
    TIP_FRAME_MODE tip_frame_mode;
    /*!
     * Whether optflow refinement is used for TIP frames
     */
    int use_optflow_tip;
    /*!
     * Enables/disables hole fill for TIP
     */
    bool allow_tip_hole_fill;
    /*!
     * Enables/disables loop filtering on sub block
     */
    bool allow_lf_sub_pu;
    /*!
     * Enables/disables parity hiding.
     */
    bool allow_parity_hiding;
    /*!
     * Enables/disables block adaptive weighted prediction
     */
    bool enable_bawp;
    /*!
     * Enables/disables intra BAWP (Morph Pred)
     * In the current implementation, both |enable_bawp| and
     * |enable_intra_bawp| are controlled by command line
     * control flag |enable_bawp|.
     * Because both bawp and morph pred share (almost) the same
     * linear derivation process.
     * Eventually CONFIG flags will be merged. It makes sense to use only
     * one command line control flag for BAWP.
     */
    bool enable_intra_bawp;
    /*!
     * Enables/disables compound weighted prediction
     */
    bool enable_cwp;
    /*!
     * Enables/disables implicit masked blending.
     */
    bool enable_imp_msk_bld;
    /*!
     * Bit mask of enabled motion modes for this frame
     */
    int enabled_motion_modes;
    /*!
     * mask of lr tool(s) to disable. To disable tool i in RestorationType enum
     * where: * 1 <= i <= RESTORE_SWITCHABLE_TYPES, set the ith bit in least to
     * most ignificant order to 1.
     */
    uint8_t lr_tools_disable_mask[MAX_MB_PLANE];
    /*!
     * Number of lr tools enabled
     */
    int lr_tools_count[MAX_MB_PLANE];
    /*!
     * Number of lr options in switchable mode
     */
    int lr_switchable_tools_count[MAX_MB_PLANE];
    /*!
     * Number of lr modes available at frame level
     */
    int lr_frame_tools_count[MAX_MB_PLANE];
    /*!
     * Frame tcq_mode: 0 = disabled, 1 = enabled (8-state)
     */
    int tcq_mode;
    /*!
     * Enables/disables max # of segments to be 16
     */
    bool enable_ext_seg;
} FeatureFlags;

/*!
 * \brief Multi-frame level parameters.
 */
typedef struct MultiFrameHeader {
    /*!
      * id for the current MFH, used to check the MFH is valid.
      */

    int mfh_id;
    /*!
      * Seq header id in multi frame header
      */
    int mfh_seq_header_id;
    /*!
      * Frame size present flag
      */
    int mfh_frame_size_present_flag;
    /*!
      * mlayer id for MFH
      */
    int mfh_mlayer_id;
    /*!
      * tlayer id for MFH
      */
    int mfh_tlayer_id;
    /*!
      * Frame width bits
      */
    int mfh_frame_width_bits_minus1;
    /*!
      * Frame height bits
      */
    int mfh_frame_height_bits_minus1;
    /*!
      * Frame Width of frames that reference this multi-frame header
      */
    int mfh_frame_width;
    /*!
      * Frame Height of frames that reference this multi-frame header
      */
    int mfh_frame_height;
    /*!
      * Render size present flag
      */
    int mfh_render_size_present_flag;
    /*!
      * Presence of deblocking loop filter levels in this multi-frame header
      */
    int mfh_deblocking_filter_update_flag;
    /*!
      * deblocking filter application to  frames that reference this multi-frame
      * header
      */

    int mfh_apply_deblocking_filter[4];

    /*!
      * Presence of segmentation information in this multi-frame header
      */
    uint8_t mfh_seg_info_present_flag;
    /*!
      * Segmentation parameters for frames that reference this MFH
      */
    SegmentationInfoSyntax mfh_seg_params;
    /*!
      * enable_seg_flag for MFH
      */
    int mfh_ext_seg_flag;
    /*!
      * Extension present flag
      */
    int mfh_extension_present_flag;
} MultiFrameHeader;

/*!
 * \brief Structure used for Bridge frames.
 */
typedef struct BridgeFrame_Info {
    /*!
    * reference frame used for bridge frame - index for 'ref_frame_map_pairs' and
    * 'refresh_frame_flags'
    */
    int bridge_frame_ref_idx;
    /*!
    * reference frame used for bridge frame - index for 'remapped_ref_idx'
    */
    int bridge_frame_ref_idx_remapped;
    /*!
    * maximum width for bridge frame
    */
    int bridge_frame_max_width;
    /*!
    * maximum height for bridge frame
    */
    int bridge_frame_max_height;
    /*!
    * flag set based on OBU type for bridge frame
    */
    int is_bridge_frame;
    /*!
    * flag indicating if refresh flags will be signaled (and not inferred)
    */
    int bridge_frame_overwrite_flag;
    /*!
    * frame count used for test pattern
    */
    int frame_count;
    /*!
    * idenitfy bridge frame in encoder log
    */
    int print_bridge_frame_in_log;
} BridgeFrameInfo;

typedef struct RefCntBuffer {
    // For a RefCntBuffer, the following are reference-holding variables:
    // - cm->ref_frame_map[]
    // - cm->cur_frame
    // - cm->scaled_ref_buf[] (encoder only)
    // - pbi->output_frame_index[] (decoder only)
    // With that definition, 'ref_count' is the number of reference-holding
    // variables that are currently referencing this buffer.
    // For example:
    // - suppose this buffer is at index 'k' in the buffer pool, and
    // - Total 'n' of the variables / array elements above have value 'k' (that
    // is, they are pointing to buffer at index 'k').
    // Then, pool->frame_bufs[k].ref_count = n.
    int ref_count;

    unsigned int order_hint;
    int          ref_order_hints[INTER_REFS_PER_FRAME];
    int          ref_display_order_hint[INTER_REFS_PER_FRAME];
    int          mlayer_id;
    int          xlayer_id;
    int          stream_id; // Index into stream_info array [0..num_streams-1], -1 for
    // GLOBAL
    int ref_mlayer_ids[INTER_REFS_PER_FRAME];

    // These variables are used only in encoder and compare the absolute
    // display order hint to compute the relative distance and overcome
    // the limitation of get_relative_dist() which returns incorrect
    // distance when a very old frame is used as a reference.
    unsigned int display_order_hint;
    unsigned int display_order_hint_restricted;
    unsigned int absolute_poc;
    int          long_term_id;
    // Frame's level within the hierarchical structure
    unsigned int pyramid_level;
    unsigned int tlayer_id;

    // How many ref frames did this frame use? This is set to 0 for intra frames
    int num_ref_frames;

    //MV_REF* mvs;
    int64_t             avg_row[2];
    int64_t             avg_col[2];
    uint8_t*            seg_map;
    struct segmentation seg;
    int                 mi_rows;
    int                 mi_cols;
    // Width and height give the size of the buffer (before any upscaling, unlike
    // the sizes that can be derived from the buf structure)
    int width;
    int height;
    //WarpedMotionParams global_motion[INTER_REFS_PER_FRAME];
    /*!
    * Specifies whether the current picture is immediately queued for output
    * or not after decoding.
    *
    * immediate_output_picture equal to 1 specifies that the current picture
    * shall be immediately queued for output once decoded. This picture can
    * also be additionally output using the show_existing_frame mechanism.
    *
    * immediate_output_picture equal to 0 specifies that the current picture
    * should not be immediately queued for output and that the output of this
    * picture depends on additional syntax elements in the bitstream.
    */
    int immediate_output_picture;

    /*!
    * Specifies whether the current picture will be output according to the
    * output picture buffer process.
    *
    * implicit_output_picture equal to 1 specifies that the current picture
    * will be output by the output frame buffers process. This picture can
    * also be additionally output using the show_existing_frame mechanism.
    *
    * implicit_output_picture equal to 0 specifies that the current picture is
    * not output using the output frame buffers process, but can be output
    * using the show_existing_frame mechanism.
    */
    int implicit_output_picture;
    int allow_direct_use;

    bool frame_output_done; // 0: frame is not yet output 1: frame is already
    // output
    int              fgm_id;
    avm_film_grain_t film_grain_params;

    //avm_codec_frame_buffer_t raw_frame_buffer;
    //YV12_BUFFER_CONFIG buf;
    FRAME_TYPE frame_type;

    // This is only used in the encoder but needs to be indexed per ref frame
    // so it's extremely convenient to keep it here.
    int interp_filter_selected[SWITCHABLE];

    //FRAME_CONTEXT frame_context;

    //RestorationInfo rst_info[MAX_MB_PLANE];

    int base_qindex;
    int u_ac_delta_q;
    int v_ac_delta_q;

    //FrameHash raw_frame_hash;
    //FrameHash grain_frame_hash;
    //CcsoInfo ccso_info;
    // 0: Not restricted
    // 1: Restricted. TMVP, CDF, etc. from the restricted ref frame cannot be
    //    used. However, pixels from the restricted ref frame can be used.
    int is_restricted;
    int refs_restricted_status[INTER_REFS_PER_FRAME];
} RefCntBuffer;

/*!
* \brief Structure to contain information about the reference frame mapping
* scheme.
*/
typedef struct {
    /*!
    * Distance of ref frame from current frame. Negative value indicates
    * reference in the future, and positive value indicates reference in
    * the past from the current frame
    */
    int ref_frame_distance[INTER_REFS_PER_FRAME];
    /*!
    * Total number of reference buffers available to the current frame.
    */
    int num_total_refs;
    /*!
    * Total number of reference buffers (with invalid resolution) available to
    * the current frame.
    */
    int num_total_refs_res_indep;
    /*!
    * Contains the indices of the frames in ref_frame_map that are future
    * references.
    */
    int future_refs[INTER_REFS_PER_FRAME];
    /*!
    * Number of future references.
    */
    int num_future_refs;
    /*!
    * Contains the indices of the frames in ref_frame_map that are past
    * references.
    */
    int past_refs[INTER_REFS_PER_FRAME];
    /*!
    * Number of past references.
    */
    int num_past_refs;
    /*!
    * Contains the indices of the frames in ref_frame_map with same order hint
    * as current frame. -1 if unset.
    */
    int cur_refs[INTER_REFS_PER_FRAME];
    /*!
    * Number of references with the same order hint.
    */
    int num_cur_refs;
    /*!
    * Number of references for the compound mode with the same slot.
    */
    int num_same_ref_compound;
    /*!
    * Number of references that are not restricted
    */
    int num_valid_refs_without_restricted_ref;
    /*!
    * Number of restricted references
    */
    int num_restricted_ref;
    /*!
    * Number of references including restricted and non-restricted
    * At the encoder num_valid_refs_with_restricted_ref =
    * num_restricted_ref+num_total_refs The same limit to num_total_refs is
    * applied
    */
    int num_valid_refs_with_restricted_ref;
} RefFramesInfo;

/*!
 * \brief Structure used for BRU (Backward Reference Update).
 */
typedef struct BRU_Info {
    /*!
     * Flag to store BRU active mode.
     */
    uint8_t* active_mode_map;
    /*!
     * Regions of active SBs
     */
    //AV2PixelRect* active_region;
    /*!
     * Active SB count in each region
     */
    uint32_t* active_sb_in_region;
    /*!
     * Number of active regions
     */
    uint32_t num_active_regions;
    /*!
     * Count number of blocks marked as active
     */
    uint32_t blocks_skipped;
    /*!
     * Number of rows in the frame in bru units.
     */
    uint32_t unit_rows;
    /*!
     * Number of cols in the frame in bru units.
     */
    uint32_t unit_cols;
    /*!
     * Log 2 of number of mi in each bru unit
     */
    uint32_t unit_mi_size_log2;
    /*!
     * Total units = unit_rows * unit_cols.
     */
    uint32_t total_units;
    /*!
     * if bru feature enabled
     */
    int enabled;
    /*!
     * referece idx that recon will be updated to
     */
    int update_ref_idx; // indicate which ref buf is to be updated
    /*!
     * explicit ref idx that cur_frame is swap with
     */
    int explicit_ref_idx; // indicate the absolute ref idx in the ref buffer
    /*!
     * is entire frame BRU skipped
     */
    int frame_inactive_flag;
    /*!
     *  display_order_hint of bru ref idx
     */
    int ref_disp_order; // ref idx display order hint
    /*!
     * Store frame context of bru ref_frame
     */
    //FRAME_CONTEXT update_ref_fc;  // to store reference fc befor swap
    /*!
     * Store frame score computed in av2_get_ref_frames
     */
    void* ref_scores;
    /*!
     * Store num of ranked refs in av2_get_ref_frames
     */
    int ref_n_ranked;
} BruInfo;

/*!
 * \brief Top level common structure used by both encoder and decoder.
 */
typedef struct AV2Common {
#if CONFIG_THROUGHPUT_ANALYSIS
    /*!
     * Symbol stats.
     */
    struct total_sym_stats sym_stats;
#endif // CONFIG_THROUGHPUT_ANALYSIS
    /*!
     * Bitmask indicating which reference buffers may be referenced by this frame.
     */
    int ref_frame_flags;

    /*!
     * Information about the current frame that is being coded.
     */
    CurrentFrame current_frame;
    /*!
     * Code and details about current error status.
     */
    //struct avm_internal_error_info error;

    /*!
     * AV2 allows two types of frame scaling operations:
     * 1. Frame super-resolution: that allows coding a frame at lower resolution
     * and after decoding the frame, normatively uscales and restores the frame --
     * inside the coding loop.
     * 2. Frame resize: that allows coding frame at lower/higher resolution, and
     * then non-normatively upscale the frame at the time of rendering -- outside
     * the coding loop.
     * Hence, the need for 3 types of dimensions.
     */

    /**
      * \name Coded frame dimensions.
      */
    /**@{*/
    int width; /*!< Coded frame width */
    int height; /*!< Coded frame height */
    /**@}*/

    /**
     * \name Rendered frame dimensions.
     * Dimensions after applying both super-resolution and resize to the coded
     * frame. Different from coded dimensions if super-resolution and/or resize
     * are being used for this frame.
     */
    /**@{*/
    int render_width; /*!< Rendered frame width */
    int render_height; /*!< Rendered frame height */
    /**@}*/

    /*!
     * Buffer where previous frame is stored.
     */
    //RefCntBuffer* prev_frame;

    /*!
     * Buffer into which the current frame will be stored and other related info.
     * TODO(hkuang): Combine this with cur_buf in macroblockd.
     */
    RefCntBuffer* cur_frame;

    /*!
     * An alternative to remapped_ref_idx (above) which contains a mapping to
     * ref_frame_map[] according to a "usefulness" score. It also contains all
     * other relevant data to aid the reference mapping and signaling.
     */
    RefFramesInfo ref_frames_info;
    /*!
     * For encoder, we have a two-level mapping from reference frame type to the
     * corresponding buffer in the buffer pool:
     * * 'remapped_ref_idx[i]' maps reference type 'i' (range: 0 ...
     * INTER_REFS_PER_FRAME - 1) to a remapped index 'j' in the same range.
     * * Later, 'cm->ref_frame_map[j]' maps the remapped index 'j' to a pointer to
     * the reference counted buffer structure RefCntBuffer, taken from the buffer
     * pool cm->buffer_pool->frame_bufs.
     *
     *      0,               ...,            INTER_REFS_PER_FRAME - 1
     *      |                                           |
     *      v                                           v
     * remapped_ref_idx[0],  ...,     remapped_ref_idx[INTER_REFS_PER_FRAME - 1]
     *      |                                           |
     *      v                                           v
     * ref_frame_map[],      ...,                ref_frame_map[]
     */
    int remapped_ref_idx[INTER_REFS_PER_FRAME];
    /*!
     * Operating point constrained version of the reference remapped index
     */
    int op_remapped_ref_idx[INTER_REFS_PER_FRAME];
    /*!
     * Resolution independent version of the reference remapped index
     */
    int remapped_ref_idx_res_indep[INTER_REFS_PER_FRAME];

    /*!
     * Scale of the current frame with respect to itself.
     * This is currently used for intra block copy, which behaves like an inter
     * prediction mode, where the reference frame is the current frame itself.
     */
    //struct scale_factors sf_identity;

    /*!
     * Scale factors of the reference frame with respect to the current frame.
     * This is required for generating inter prediction and will be non-identity
     * for a reference frame, if it has different dimensions than the coded
     * dimensions of the current frame.
     */
    //struct scale_factors ref_scale_factors[REF_FRAMES];

    /*!
     * For decoder, ref_frame_map[i] maps reference type 'i' to a pointer to
     * the buffer in the buffer pool 'cm->buffer_pool.frame_bufs'.
     * For encoder, ref_frame_map[j] (where j = remapped_ref_idx[i]) maps
     * remapped reference index 'j' (that is, original reference type 'i') to
     * a pointer to the buffer in the buffer pool 'cm->buffer_pool.frame_bufs'.
     */
    //RefCntBuffer* ref_frame_map[REF_FRAMES];

    /*!
     * Ref frame data.
     */
    //RefFrameMapPair ref_frame_map_pairs[REF_FRAMES];

    /*!
     * Specifies whether the current picture is immediately queued for output
     * or not after decoding.
     *
     * immediate_output_picture equal to 1 specifies that the current picture
     * shall be immediately queued for output once decoded. This picture can
     * also be additionally output using the show_existing_frame mechanism.
     *
     * immediate_output_picture equal to 0 specifies that the current picture
     * should not be immediately queued for output and that the output of this
     * picture depends on additional syntax elements in the bitstream.
     */
    int immediate_output_picture;

    /*!
     * Specifies whether the current picture will be output according to the
     * output picture buffer process.
     *
     * implicit_output_picture equal to 1 specifies that the current picture
     * will be output by the output frame buffers process. This picture can
     * also be additionally output using the show_existing_frame mechanism.
     *
     * implicit_output_picture equal to 0 specifies that the current picture is
     * not output using the output frame buffers process, but can be output
     * using the show_existing_frame mechanism.
     */
    int implicit_output_picture;
    /*!
     * Allow to directly re-use this coding frame
     */
    int allow_direct_use;
    /*!
     * index in the cm->ref_frame_map for the reference frame of duplicated frame
     */
    int sef_ref_fb_idx;

    /*!
     * If true, the obu_type of the frame is SEF_OBU
     */
    int show_existing_frame;
    /*!
     * If true, order_hint of the SEF OBU is derived from the reference frame
     */
    int derive_sef_order_hint;
    /*!
     * Whether some features are allowed or not.
     */
    FeatureFlags features;

    /*!
     * Params related to MB_MODE_INFO arrays and related info.
     */
    //CommonModeInfoParams mi_params;

    /*!
     * Params related to SB_INFO arrays and related info.
     */
    //CommonSBInfoParams sbi_params;

#if CONFIG_ENTROPY_STATS
    /*!
     * Context type used by token CDFs, in the range 0 .. (TOKEN_CDF_Q_CTXS - 1).
     */
    int coef_cdf_category;
#endif // CONFIG_ENTROPY_STATS

    /*!
     * Quantization params.
     */
    CommonQuantParams quant_params;

    /*!
     * Segmentation info for current frame.
     */
    struct segmentation seg;

    /*!
     * Segmentation map for previous frame.
     */
    uint8_t* last_frame_seg_map;

    /**
     * \name Deblocking filter parameters.
     */
    /**@{*/
    loop_filter_info_n lf_info; /*!< Loop filter info */
    struct loopfilter  lf; /*!< Loop filter parameters */
    /**@}*/

    /**
     * \name Loop Restoration filter parameters.
     */
    /**@{*/
    //RestorationInfo rst_info[MAX_MB_PLANE]; /*!< Loop Restoration filter info */
    //RestorationLineBuffers* rlbs; /*!< Line buffers needed by loop restoration */
    //YV12_BUFFER_CONFIG rst_frame; /*!< Stores the output of loop restoration */
    uint16_t* lru_stripe_buf; /*!< Stores the input to stripe_filter() */
    /**@}*/

    /*!
     * GDF (Guided detail filter) parameters.
     */
    GdfInfo gdf_info; /*!< Guided detail filter info */

    /*!
     * CDEF (Constrained Directional Enhancement Filter) parameters.
     */
    CdefInfo cdef_info;

    /**
     * \name Frame filter prediction dictionary related parameters.
     */
    /**@{*/
    int16_t* frame_filter_dictionary; /*!< Buffer holding the dictionary. */
    int      frame_filter_dictionary_stride; /*!< Stride for the dictionary buffer. */
    int16_t* translated_pcwiener_filters; /*!< pcw filters in wienerns format. */
    int      translation_done; /*!< Whether format translation has been done. */
    int*     num_ref_filters; /*!< Number of available reference filters. */
    /**@}*/

    /*!
     * CCSO (Cross Component Sample Offset) parameters.
     */
    CcsoInfo ccso_info;

    /*!
     * Parameters for film grain synthesis.
     */
    avm_film_grain_t film_grain_params;

    /*!
     * Parameters for delta quantization and delta loop filter level.
     */
    DeltaQInfo delta_q_info;

    /*!
     * Base model used for delta-coding global motion parameters
     */
    //WarpedMotionParams base_global_motion_model;

    /*!
     * Temporal length of `base_global_motion_model`
     */
    int base_global_motion_distance;

    /*!
     * Global motion parameters for each reference frame.
     */
    //WarpedMotionParams global_motion[INTER_REFS_PER_FRAME];

    /*!
     * Frame level MV for TIP direct frames.
     */
    Mv tip_global_motion;
    /*!
     * Interpolation filter for TIP direct frames.
     */
    InterpFilter tip_interp_filter;

    //! Index for TIP weighted prediction parameters.
    int8_t tip_global_wtd_index;

    /*!
     * Elements part of the multi-stream decoder operation
     */
    //MultistreamDecoderOperation msdo_params;

    /*!
     * Elements part of the layer configuration record
     */
    //LayerConfigurationRecord lcr_params;

    /*!
     * Parent global LCR when the activated LCR is a local LCR.
     * Used to fall back to the global LCR's embedded layer info when the
     * local LCR does not have embedded layer info present.
     */
    //LayerConfigurationRecord global_lcr_params;

    /*!
     * Elements part of the atlas segment
     */
    //AtlasSegmentInfo atlas_params;

    /*!
     * Operating Point Set part of the operating point set
     */
    //OperatingPointSet ops_params;

    /*!
     * Elements part of the sequence header, that are applicable for all the
     * frames in the video.
     */
    SequenceHeader seq_params;

    /*!
     * Elements part of the buffer removal timing, that are applicable for all the
     * frames in the video.
     */
    //BufferRemovalTimingInfo brt_info;
    /*!
     * brt_from_leading==1 indicates brt_info was last written by a leading frame
     * BRT OBU. If the first regular frame TU does not carry its own BRT OBU the
     * stale leading-frame timing data is cleared at the transition.
     */
    bool brt_from_leading;

    /*!
     * Elements part of the multi-frame header, that are applicable for multiple
     * frames in the video.
     */
    MultiFrameHeader mfh_params[MAX_MFH_NUM];
    /*!
     * Array of booleans to indicate whether mfh_params[i] has been received.
     */
    //bool mfh_valid[MAX_MFH_NUM];
    /*! mfh_from_leading[i]==1 indicates mfh_params[i] was last written by a
     *  leading frame MFH OBU. Slots not re-signalled in the first regular frame
     * TU are invalidated (mfh_valid[i] set to false) at the transition.
     */
    //bool mfh_from_leading[MAX_MFH_NUM];

    /*!
     * Elements part of the content interpretation, when present, applicable for
     * all the frames in the video. ci_params_per_layer is initialized to default
     * at the beginning of the decoder and at the random access point
     */
    //ContentInterpretation ci_params_per_layer[MAX_NUM_MLAYERS];
    /*! ci_from_leading[i]==1 indicates ci_params_per_layer[i] was last updated by
     * a leading frame CI OBU. If not re-signalled in the first regular frame TU,
     * ci_params_per_layer[i] is reset to its default at the transition.
     */
    bool ci_from_leading[MAX_NUM_MLAYERS];

    /*!
     * Content Interpretation params. Used by the encoder only.
     *
     * NOTE: This field is provided for the encoder as a convenience. Eventually
     * we should migrate the encoder to use the ci_params_per_layer array.
     */
    //ContentInterpretation ci_params_encoder;
#if NEW_FRAME_CTX
    /*!
     * Current CDFs of all the symbols for the current frame.
     */
    FRAME_CONTEXT* fc;
    /*!
     * Default CDFs used when features.primary_ref_frame = PRIMARY_REF_NONE
     * (e.g. for a keyframe). These default CDFs are defined by the bitstream and
     * copied from default CDF tables for each symbol.
     */
    FRAME_CONTEXT* default_frame_context;
#endif

    /*!
     * Parameters related to tiling.
     */
    CommonTileParams tiles;

    /*!
     * External BufferPool passed from outside.
     */
    //BufferPool* buffer_pool;

    /*!
     * Above context buffers and their sizes.
     * Note: above contexts are allocated in this struct, as their size is
     * dependent on frame width, while left contexts are declared and allocated in
     * MACROBLOCKD struct, as they have a fixed size.
     */
    //CommonContexts above_contexts;

    /*!
     * number of referenced key frames
     */
    int num_ref_key_frames;

    /*!
     * long-term IDs of reference key frames
     */
    int ref_long_term_ids[MAX_NUM_LONG_TERM_FRAMES];

    /*!
     * Motion vectors provided by motion field estimation.
     * tpl_mvs[row * stride + col] stores MV for block at [mi_row, mi_col] where:
     * mi_row = 2 * row,
     * mi_col = 2 * col, and
     * stride = cm->mi_params.mi_stride / 2
     */
    //TPL_MV_REF* tpl_mvs;
    /*!
     * List of pointers to the start of each row in tpl_mvs.
     */
    //TPL_MV_REF** tpl_mvs_rows;

    /*!
     * Step size for tmvp sampling. Should be 1 (no sampling) or 2.
     */
    int tmvp_sample_step;
    /*!
     * Log 2 step size for tmvp sampling.
     */
    int tmvp_sample_stepl2;
    /*!
     * The processing unit size used
     */
    int tmvp_proc_size;
    /*!
     * The processing unit size used, log2
     */
    int tmvp_proc_sizel2;
    /*!
     * Projection range extension in row
     */
    int tmvp_row_offset;
    /*!
     * Projection range extension in col
     */
    int tmvp_col_offset;

    /*!
     * Mapping table from trajectory id to the offset to the current block.
     */
    Mv* id_offset_map[INTER_REFS_PER_FRAME];
    /*!
     * List of pointers to the start of each row in id_offset_map[ref].
     */
    Mv** id_offset_map_rows[INTER_REFS_PER_FRAME];
    /*!
     * Mapping table from block location to trajectory id.
     */
    Mv* blk_id_map[3][INTER_REFS_PER_FRAME];
    /*!
     * List of pointers to the start of each row in blk_id_map[k][ref].
     */
    Mv** blk_id_map_rows[3][INTER_REFS_PER_FRAME];
    /*!
     * Allocated row size of 'tpl_mvs' array. Refer to 'ensure_mv_buffer()'
     * function.
     */
    int tpl_mvs_mem_size_row;
    /*!
     * Allocated col size of 'tpl_mvs' array. Refer to 'ensure_mv_buffer()'
     * function.
     */
    int tpl_mvs_mem_size_col;
    /*!
     * ref_frame_sign_bias[k] is 1 if relative distance between reference 'k' and
     * current frame is positive; and 0 otherwise.
     */
    int ref_frame_sign_bias[INTER_REFS_PER_FRAME];
    /*!
     * ref_frame_side[k] is 1 if relative distance between reference 'k' and
     * current frame is positive, -1 if relative distance is 0; and 0 otherwise.
     * TODO(jingning): This can be combined with sign_bias later.
     */
    int8_t ref_frame_side[INTER_REFS_PER_FRAME];
    /*!
     * relative distance between reference 'k' and current frame.
     */
    int ref_frame_relative_dist[INTER_REFS_PER_FRAME];

    /*!
     * Number of temporal layers: may be > 1 for SVC (scalable video coding).
     */
    unsigned int number_tlayers;
    /*!
     * Temporal layer ID of this frame
     * (in the range 0 ... (number_tlayers - 1)).
     */
    int tlayer_id;
    /*!
     * Number of embedded layers: may be > 1 for SVC (scalable video coding).
     */
    unsigned int number_mlayers;
    /*!
     * Embedded layer ID of this frame
     * (in the range 0 ... (number_mlayers - 1)).
     */
    int mlayer_id;
    /*!
     * Embedded layer ID of the next frame to be encoded
     * (in the range 0 ... (number_mlayers - 1)). If -1 then not used.
     */
    int next_mlayer_id;
    /*!
     * Number of extended layers: may be > 1 for SVC (scalable video coding).
     */
    unsigned int number_xlayers;
    /*!
     * Extended layer ID of this frame
     * (in the range 0 ... (number_xlayers - 1)).
     */
    int xlayer_id;

    /*!
     * Weights for IBP of directional modes.
     */
    //IbpWeightsType ibp_directional_weights[IBP_WEIGHT_SIZE][IBP_WEIGHT_SIZE]
    //    [DIR_MODES_0_90];

#if TXCOEFF_TIMER
    int64_t cum_txcoeff_timer;
    int64_t txcoeff_timer;
    int     txb_count;
#endif // TXCOEFF_TIMER

#if TXCOEFF_COST_TIMER
    int64_t cum_txcoeff_cost_timer;
    int64_t txcoeff_cost_timer;
    int64_t txcoeff_cost_count;
#endif // TXCOEFF_COST_TIMER

#if CONFIG_PARAKIT_COLLECT_DATA
    ProbModelInfo prob_models[MAX_NUM_CTX_GROUPS];
#endif

    /*!
     * Flag to indicate if current frame has forward and backward ref frames
     */
    int has_both_sides_refs;
    /*!
     * TIP reference frame
     */
    //TIP tip_ref;
    /*!
     * Size of the superblock used for this frame.
     */
    /*BLOCK_SIZE*/ int sb_size;
    /*!
     * Size of the superblock used for this frame in units of MI.
     */
    int mib_size;
    /*!
     * Log2 of the size of the superblock in units of MI.
     */
    int mib_size_log2;
    /*!
     * Structure contain frame level BRU parameters
     */
    BruInfo bru;
    /*!
     * Structure contain bridge frame parameters
     */
    BridgeFrameInfo bridge_frame_info;
#if CONFIG_INSPECTION
    YV12_BUFFER_CONFIG predicted_pixels;
    YV12_BUFFER_CONFIG prefiltered_pixels;
#endif // CONFIG_INSPECTION
    /*!
     * Number of sub-streams
     */
    int num_streams;
    /*!
     * Sub-stream IDs
     */
    //int stream_ids[AVM_MAX_NUM_STREAMS];
    /*!
     * True if we are in a decoding process.
     */
    bool decoding;
    /*!
     * Identifier to indicate mult-frame header.
     */
    int cur_mfh_id;

    /*!
     * Flag to indicate whether wedge masks are initialized.
     * Wedge masks are only needed for inter prediction.
     * So we only need to initialized it for inter frames only once.
     */
    bool wedge_mask_initialized;

    /*!
     * Layer config record (LCR) id.
     */
    int lcr_id;
    /*!
     * Layer config record (LCR) structure.
     */
    //struct LayerConfigurationRecord* lcr;
    /*!
     * Atlas id.
     */
    int atlas_id;
    /*!
     * Atlas structure.
     */
    //struct AtlasSegmentInfo* atlas;
    /*!
     * Operating point set (OPS) id.
     */
    int ops_id;
    /*!
     * Operating point set (OPS) structure.
     */
    //struct OperatingPointSet* ops;

    /*!
     * Pic struct parameters.
     */
    //avm_metadata_pic_struct_t pic_struct_metadata_params;

    /*!
     * Temporal point info
     */
    //avm_metadata_temporal_point_info_t temporal_point_info_metadata;

    /*!
     * Order hint of the last encountered OLK
     */
    unsigned int last_olk_order_hint;
    /*!
     * Display order hint of the last encountered OLK
     */
    unsigned int last_olk_disp_order_hint;
    /*!
     * Accumulated refresh_frame_flags of the OLK in the reference list per layer.
     * Initialized to -1 (unset).
     */
    int olk_refresh_frame_flags[MAX_NUM_MLAYERS];
    /*!
     * Accumulated refresh_frame_flags of regular VCL OBUs co-signalled with an
     * OLK in the same temporal unit, per mlayer. Initialized to -1 (unset).
     */
    int olk_co_vcl_refresh_frame_flags[MAX_NUM_MLAYERS];
    /*!
     * The refresh flags of co-signalled regular VCL OBUs, without the refresh
     * frame change of this frame.
     */
    int prev_olk_co_vcl_refresh_frame_flags[MAX_NUM_MLAYERS];
    /*!
     * Indicates if the frame is a leading frame
     */
    int is_leading_picture;

    /*!
     * film grain id
     */

    int fgm_id;

    /*!
     * restricted_prediction_switch equals 1 indicates the frame is a switch frame
     * with restricted references.
     */
    bool restricted_prediction_switch;

} AV2_COMMON;

#if REMOVE_AV1_EC
static INLINE int av2_is_valid_seq_level_idx(AV2_LEVEL seq_level_idx) {
    return seq_level_idx == SEQ_LEVEL_MAX || (seq_level_idx < SEQ_LEVELS);
}
#endif

static INLINE int av2_num_planes(const AV2_COMMON* cm) {
    return cm->seq_params.monochrome ? 1 : MAX_MB_PLANE;
}

static INLINE int av2_frame_is_intra_only(const AV2_COMMON* const cm) {
    return cm->current_frame.frame_type == KEY_FRAME || cm->current_frame.frame_type == INTRA_ONLY_FRAME;
}

static INLINE int av2_frame_is_sframe(const AV2_COMMON* cm) {
    return cm->current_frame.frame_type == S_FRAME;
}

// Returns 1 if this frame might allow mvs from some reference frame.
static INLINE int av2_frame_might_allow_ref_frame_mvs(const AV2_COMMON* cm) {
    return !av2_frame_is_sframe(cm) && cm->seq_params.order_hint_info.enable_ref_frame_mvs &&
        !cm->bridge_frame_info.is_bridge_frame && !cm->bru.frame_inactive_flag && !av2_frame_is_intra_only(cm);
}

// Returns pointer to effective sequence level or multi-frame header level tile
// info. Returns null if none exist
static INLINE const TileInfoSyntax* find_effective_tile_params(const AV2_COMMON* const cm) {
    // TODO(any): This function should return the effective mfh tile_params if it
    // exists, or the seq level tile_params if it exists, or NULL
    if (cm->seq_params.seq_tile_info_present_flag) {
        return &cm->seq_params.tile_params;
    } else {
        return NULL;
    }
}

// Checks if reusing the sequence-level tile configuration is valid for the
// current frame dimensions. For non-uniform tiles, the superblock grid
// dimensions must match. For uniform tiles, the rescaled tile grid must not
// produce zero-size tiles.
static INLINE int is_frame_tile_config_reuse_eligible(const TileInfoSyntax* const   tile_params,
                                                      const CommonTileParams* const tiles) {
    // Handle non-uniform case.
    if (!tile_params->tile_info.uniform_spacing) {
        return (tile_params->tile_info.sb_rows == tiles->sb_rows && tile_params->tile_info.sb_cols == tiles->sb_cols);
    }

    // Uniform: check rescaled tile dimensions are non-zero.
    const int sb_cols = tiles->sb_cols;
    const int sb_rows = tiles->sb_rows;

    const int tile_cols_log2     = tile_params->tile_info.log2_cols;
    const int tile_cols          = 1 << tile_cols_log2;
    const int tile_width_sb      = (sb_cols + tile_cols - 1) >> tile_cols_log2;
    const int last_tile_width_sb = sb_cols - (tile_cols - 1) * tile_width_sb;
    if (AVMMIN(tile_width_sb, last_tile_width_sb) < 1) {
        return 0;
    }

    const int tile_rows_log2      = tile_params->tile_info.log2_rows;
    const int tile_rows           = 1 << tile_rows_log2;
    const int tile_height_sb      = (sb_rows + tile_rows - 1) >> tile_rows_log2;
    const int last_tile_height_sb = sb_rows - (tile_rows - 1) * tile_height_sb;
    if (AVMMIN(tile_height_sb, last_tile_height_sb) < 1) {
        return 0;
    }

    return 1;
}

// Compute the log2 value corresponding to the input value
static INLINE int compute_log2(int value) {
    int bits = 0;
    while (value) {
        ++bits;
        value >>= 1;
    }

    return bits - 1;
}

#endif /* AVM_COMPAT_AV2_COMMON_INT_H_ */
