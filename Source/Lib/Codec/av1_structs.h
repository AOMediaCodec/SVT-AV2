/*
 * Copyright(c) 2019 Netflix, Inc.
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#ifndef av1_structs_h
#define av1_structs_h

#include "pic_buffer_desc.h"
#include "segmentation_params.h"
#include "avm_compat/av2/common/av2_common_int.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObuHeader {
    /*!<Size (1 or 2 b) of OBU header (including optional OBU extension header) */
    size_t size;

    /*!<Must be set to 0*/
    uint8_t obu_forbidden_bit;

    /*!<Specifies the type of data structure contained in the OBU payload*/
    ObuType obu_type;

    /*!<Indicates if the optional obu_extension_header is present*/
    uint8_t obu_extension_flag;

    /*!< 1: indicates that the obu_size syntax element will be present
     *   0: Indicates that the obu_size syntax element will not be present*/
    uint8_t obu_has_size_field;

    /*!<Specifies the temporal level of the data contained in the OBU*/
    uint8_t temporal_id;

    /*!<Specifies the spatial level of the data contained in the OBU*/
    uint8_t spatial_id;

    size_t payload_size;

} ObuHeader;

typedef struct SV1_OrderHintInfo {
    /*!<1: Indicates that tools based on the values of order hints may be used.
     *  0: Indicates that tools based on order hints are disabled */
    uint8_t enable_order_hint;

    /*!< 1: Indicates that the distance weights process may be used for
     * inter prediction */
    uint8_t enable_jnt_comp;

    /*!< 1: Indicates that the use_ref_frame_mvs syntax element may be present.
     *   0: Indicates that the use_ref_frame_mvs syntax element will not be
            present */
    uint8_t enable_ref_frame_mvs;

    /*!< Used to compute OrderHintBits*/
    uint8_t order_hint_bits;

} SV1_OrderHintInfo;

typedef struct TimingInfo {
    /*!< Timing info present flag */
    bool timing_info_present;

    /*!< Number of time units of a clock operating at the frequency time_scale
     * Hz that corresponds to one increment of a clock tick counter*/
    uint32_t num_units_in_display_tick;

    /*!< Number of time units that pass in one second*/
    uint32_t time_scale;

    /*!< Equal to 1 indicates that pictures should be displayed according to
     * their output order with the number of ticks between two consecutive
     * pictures specified by num_ticks_per_picture.*/
    uint8_t equal_picture_interval;

    /*!< Specifies the number of clock ticks corresponding to output time
     * between two consecutive pictures in the output order.
     * Range - [0 to (1 << 32) - 2]*/
    uint32_t num_ticks_per_picture;

} TimingInfo;

typedef struct SeqHeader {
    /*!< Specifies the features that can be used in the coded video sequence */
    SvtAv2SeqProfile seq_profile;

    /*!<1: Specifies that the coded video sequence contains only one coded frame
     *  0: Specifies that the coded video sequence contains one or more coded
           frames */
    uint8_t still_picture;

    /*!< Specifies that the syntax elements not needed by a still picture are
     * omitted */
    uint8_t reduced_still_picture_header;

    /*!< Timing Information structure*/
    TimingInfo timing_info;

    /*!< Specifies whether initial display delay information is present in the
     * coded video sequence.*/
    uint8_t initial_display_delay_present_flag;

    /*!< Indicates the number of operating points minus 1 present in the coded video sequence*/
    uint8_t operating_points_cnt_minus_1;

    /*!< Operating Point Param structure*/
    SvtAv2OperatingPoint operating_point[MAX_NUM_OPERATING_POINTS];

    /*!< Specifies the number of bits minus 1 used for transmitting the frame
     * width syntax elements */
    uint8_t frame_width_bits;

    /*!< Specifies the number of bits minus 1 used for transmitting the frame
     * height syntax elements*/
    uint8_t frame_height_bits;

    /*!< Specifies the maximum frame width for the frames represented by this sequence header
     * (equals to max_frame_width_minus_1 + 1, spec 5.5.1).
     * Actual frame width could be equal to or less than this value. E.g. Use this value to indicate
     * the maximum width between renditions when switch frame feature is on.
     * Use original un-aligned max width when writing seq header.*/
    uint16_t max_frame_width;

    /*!< Specifies the maximum frame height for the frames represented by this sequence header
     * (equals to max_frame_height_minus_1 + 1, spec 5.5.1).
     * Actual frame height could be equal to or less than this value. E.g. Use this value to indicate
     * the maximum height between renditions when switch frame feature is on.
     * Use original un-aligned max height when writing seq header.*/
    uint16_t max_frame_height;

    /*!< Specifies whether frame id numbers are present in the coded video
     * sequence*/
    uint8_t frame_id_numbers_present_flag;

    /*!< Specifies the number of bits used to encode delta_frame_id
     * syntax elements*/
    uint8_t delta_frame_id_length;

    /*!<Used to calculate the number of bits used to encode the frame_id syntax
     * element.*/
    uint8_t frame_id_length;

    /*!< Specifies whether the intra edge filtering process should be enabled */
    uint8_t enable_intra_edge_filter;

    /*!< Specifies whether the intra angle delta filtering process should be enabled */
    uint8_t enable_intra_angle_delta_filter;

    /*!<1: Specifies that the mode info for inter blocks may contain the syntax
     *     element interintra.
     *  0: Specifies that the syntax element interintra will not be present */
    uint8_t enable_interintra_compound;

    /*!<1: Specifies that the mode info for inter blocks may contain the syntax
     *     element compound_type
     *  0: Specifies that the syntax element compound_type will not be present*/
    uint8_t enable_masked_compound;

    /*!< Order Hint Information structure */
    SV1_OrderHintInfo order_hint_info;

    /*!<Equal to SELECT_SCREEN_CONTENT_TOOLS, indicates that the
     * allow_screen_content_tools syntax element will be present in the frame
     * header. Otherwise, seq_force_screen_content_tools contains the value for
     * allow_screen_content_tools*/
    uint8_t seq_force_screen_content_tools;

    /*!< Equal to SELECT_INTEGER_MV indicates that the force_integer_mv syntax
     * element will be present in the frame header (providing
     * allow_screen_content_tools is equal to 1). Otherwise, seq_force_integer_mv
     * contains the value for force_integer_mv */
    uint8_t seq_force_integer_mv;

    /*!< 1: Specifies that cdef filtering may be enabled.
         0: specifies that cdef filtering is disabled */
    uint8_t cdef_level;

    /*!< 1: Specifies that loop restoration filtering may be enabled.
         0: Specifies that loop restoration filtering is disabled*/
    uint8_t enable_restoration;

    /*!< Colour Configuration structure*/
    SvtColorConfig color_config;

    /*!< Specifies whether film grain parameters are present in the coded video sequence*/
    uint8_t film_grain_params_present;
} SeqHeader;

typedef struct FrameSize {
    /*!< Width of the frame in luma samples */
    uint16_t frame_width;
    /*!< Height of the frame in luma samples */
    uint16_t frame_height;
    /*!< Render width of the frame in luma samples */
    uint16_t render_width;
    /*!< Render height of the frame in luma samples */
    uint16_t render_height;
} FrameSize;

typedef struct TilesInfo {
    /*!< Specifies the maximum width that can be used for a tile */
    uint16_t max_tile_width_sb;

    /*!< Specifies the maximum height that can be used for a tile */
    uint16_t max_tile_height_sb;

    /*!< Specifies minimum of base 2 logarithm of tiles column across the frame */
    uint8_t min_log2_tile_cols;

    /*!< Specifies maximum of base 2 logarithm of tiles column across the frame */
    uint8_t max_log2_tile_cols;

    /*!< Specifies maximum of base 2 logarithm of tiles row down the frame */
    uint8_t max_log2_tile_rows;

    /*!< Specifies minimum of base 2 logarithm of tiles row down the frame */
    uint8_t min_log2_tile_rows;

    /*!< Specifies minimum of base 2 logarithm of tiles */
    uint8_t min_log2_tiles;

    /*!< 1: Indicates that the tiles are uniformly spaced across the frame
     *   0: Indicates that the tile sizes are coded*/
    uint8_t uniform_tile_spacing_flag;

    /*!< Specifies the number of tiles across the frame */
    uint8_t tile_cols;

    /*!< Specifies the number of tiles down the frame */
    uint8_t tile_rows;

    /*!< Specifies the base 2 logarithm of the desired number of tiles across the frame */
    uint8_t tile_cols_log2;

    /*!< Specifies the base 2 logarithm of the desired number of tiles down the frame */
    uint8_t tile_rows_log2;

    /*!< Specifying the start column (in units of 4x4 luma samples) for each tile
     * across the image */
    uint16_t tile_col_start_mi[MAX_TILE_ROWS + 1];

    /*!< Specifying the start row (in units of 4x4 luma samples) for each tile down the image */
    uint16_t tile_row_start_mi[MAX_TILE_COLS + 1];

    /*!< Specifies which tile to use for the CDF update */
    uint16_t context_update_tile_id;

    /*!< Used to compute TileSizeBytes */
    uint8_t tile_size_bytes;
} TilesInfo;

typedef struct QuantizationParams {
    /*!< Indicates the base frame qindex */
    uint16_t base_q_idx;
    /*!< Indicates the DC quantizer relative to base_q_idx - applicable for non-RC configuration(s) only*/
    int8_t delta_q_dc[MAX_PLANES];
    /*!< Indicates the AC quantizer relative to base_q_idx - applicable for non-RC configuration(s) only*/
    int8_t delta_q_ac[MAX_PLANES];
    /*!<Specifies that the quantizer matrix will be used to compute quantizers*/
    uint8_t using_qmatrix;
    /*!< Specifies the level in the quantizer matrix that should be used for
     * each plane decoding */
    uint8_t qm[MAX_PLANES];
    /*!< qindex for every segment ID */
    uint16_t qindex[MAX_SEGMENTS];
} QuantizationParams;

typedef struct FrameHeader {
    /*!< 1: Indicates the frame indexed by frame_to_show_map_idx is to be output.
         0: Indicates that further processing is required */
    uint8_t show_existing_frame;

    /*!< Specifies the type of the frame */
    FrameType frame_type;

    /*!< 1: Specifies that this frame should be immediately output once decoded
         0: Specifies that this frame should not be immediately output */
    uint8_t show_frame;

    /*!< 1: Specifies that the frame may be output using the show_existing_frame
     *      mechanism
     *   0: Specifies that this frame will not be output using the
            show_existing_frame mechanism */
    uint8_t showable_frame;

    /*!< 1: Indicates that error resilient mode is enabled
     *   0: Indicates that error resilient mode is disabled */
    uint8_t error_resilient_mode;

    /*!< Used to compute OrderHint */
    uint32_t order_hint;

    /*!< Specifies the length of the buffer_removal_time syntax element */
    uint8_t refresh_frame_flags;

    /*!< Frame Size structure */
    FrameSize frame_size;

    /* Number of 4x4 block columns in the frame */
    uint32_t mi_cols;

    /* Number of 4x4 block rows in the frame */
    uint32_t mi_rows;

    /* Number of 4x4 block rows in the frame aligned to SB */
    uint32_t mi_stride;

    /*!< Tile information */
    TilesInfo tiles_info;

    /*!< Quantization Parameters */
    QuantizationParams quantization_params;

    /*!< Segmentation Parameters */
    SegmentationParams segmentation_params;

    /*!< Indicates that the frame is fully lossless at the coded resolution of
     * FrameWidth by FrameHeight */
    uint8_t coded_lossless;

    /*!< Indicates that the frame is fully lossless at the upscaled resolution*/
    uint8_t all_lossless;

    /*!< Specifies how the transform size is determined */
    TxMode tx_mode;

    /*!< 1, specifies that the frame is restricted to a reduced subset of the
     * full set of transform types */
    uint8_t reduced_tx_set;

    /*!< Film Grain Parameters */
    AomFilmGrain film_grain_params;
} FrameHeader;

#ifdef __cplusplus
}
#endif
#endif // av1_structs_h
