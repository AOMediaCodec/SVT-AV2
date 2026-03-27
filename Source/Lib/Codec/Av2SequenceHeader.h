/*
 * Copyright(c) 2019 Intel Corporation
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

/*
 * Av2SequenceHeader.h — AVM/AV2 Sequence Header types and fill function.
 *
 * Provides the SequenceHeader struct and all supporting types ported from:
 *   avm-a/av2/common/av2_common_int.h
 *   avm-a/av2/common/enums.h
 *   avm-a/av2/common/seg_common.h
 *   avm-a/av2/common/quant_common.h
 *
 */

#ifndef Av2SequenceHeader_h
#define Av2SequenceHeader_h

#include <stdint.h>
#include <stdbool.h>
#include <string.h> /* memset */

#include "avm_compat/av2/common/enums.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/quant_common.h"
#include "avm_compat/av2/common/seg_common.h"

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

#endif /* Av2SequenceHeader_h */
