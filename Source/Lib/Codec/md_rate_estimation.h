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

#ifndef EbMdRateEstimation_h
#define EbMdRateEstimation_h

#include "cabac_context_model.h"
#include "pcs.h"
#include "coding_unit.h"
#ifdef __cplusplus
extern "C" {
#endif
/**************************************
     * MD Rate Estimation Defines
     **************************************/
#define MV_COST_WEIGHT_SUB 120

// Set to (1 << 5) if the 32-ary codebooks are used for any bock size
#define MAX_WEDGE_TYPES (1 << 4)
// The factor to scale from cost in bits to cost in av1_prob_cost units.
#define AV1_PROB_COST_SHIFT 9
// Cost of coding an n bit literal, using 128 (i.e. 50%) probability for each bit.
#define av1_cost_literal(n) ((n) * (1 << AV1_PROB_COST_SHIFT))

/*! \brief Costs for encoding the coefficients within a level.
 *
 * Covers everything including txb_skip, eob, dc_sign,
 */
typedef struct LV_MAP_COEFF_COST {
    //! Cost to skip txfm for the current txfm block.
    int txb_skip_cost[TXB_SKIP_PRED_MODE_CTXS][TXB_SKIP_CONTEXTS][2];
    //! Cost to skip txfm for the current AVM_PLANE_V txfm block.
    int v_txb_skip_cost[V_TXB_SKIP_CONTEXTS][2];
    //! Cost for encoding the base_eob level of a low-frequency chroma coefficient
    int base_lf_eob_cost_uv[SIG_COEF_CONTEXTS_EOB][LF_BASE_SYMBOLS - 1];
    //! Cost for encoding the base level of a low-frequency chroma coefficient
    int base_lf_cost_uv[LF_SIG_COEF_CONTEXTS_UV][LF_BASE_SYMBOLS * 2];
    /*! \brief Cost for encoding the base_eob of a chroma level.
        *
        * Decoder uses base_eob to derive the base_level as base_eob := base_eob+1.
        */
    int base_eob_cost_uv[SIG_COEF_CONTEXTS_EOB][3];
    /*! \brief Cost for encoding the base level of a chroma coefficient.
        *
        * Decoder derives coeff_base as coeff_base := base_eob + 1.
        */
    int base_cost_uv[SIG_COEF_CONTEXTS_UV][8];
    //! Cost for encoding an increment to the chroma coefficient
    int lps_cost_uv[LEVEL_CONTEXTS_UV][COEFF_BASE_RANGE + 1 + COEFF_BASE_RANGE + 1];
    /*! \brief Cost for encoding the base_eob of a level in the low frequency
        * region.
        *
        * Decoder uses base_eob to derive the base_level as base_eob := base_eob+1.
        */
    int base_lf_eob_cost[SIG_COEF_CONTEXTS_EOB][LF_BASE_SYMBOLS - 1];
    //! Cost for encoding the base level of a low-frequency coefficient
    int base_lf_cost[LF_SIG_COEF_CONTEXTS][TCQ_CTXS][LF_BASE_SYMBOLS * 2];
    //! Cost for encoding an increment to the low-frequency coefficient
    int lps_lf_cost[LF_LEVEL_CONTEXTS][COEFF_BASE_RANGE + 1 + COEFF_BASE_RANGE + 1];
    //! Cost for encoding the base level of a parity-hidden coefficient
    int base_ph_cost[COEFF_BASE_PH_CONTEXTS][4];
    /*! \brief Cost for encoding the base_eob of a level.
        *
        * Decoder uses base_eob to derive the base_level as base_eob := base_eob+1.
        */
    int base_eob_cost[SIG_COEF_CONTEXTS_EOB][3];
    /*! \brief Cost for encoding the base level of a coefficient.
        *
        * Decoder derives coeff_base as coeff_base := base_eob + 1.
        */
    int base_cost[SIG_COEF_CONTEXTS][TCQ_CTXS][8];
    //! Quick access to precomputed base costs for optimized access.
    //! Cost for encoding coeff_base Y zero coeff.
    int32_t base_cost_zero[TCQ_CTXS][SIG_COEF_CONTEXTS];
    //! Cost for encoding coeff_base UV zero coeff.
    int32_t base_cost_uv_zero[SIG_COEF_CONTEXTS];
    //! Cost for encoding coeff base + mid Y values.
    uint16_t base_cost_low_tbl[5][SIG_COEF_CONTEXTS][TCQ_CTXS][2];
    //! Cost for encoding coeff base + mid UV values.
    uint16_t base_cost_uv_low_tbl[5][SIG_COEF_CONTEXTS][2];
    //! Cost for encoding coeff_base Y zero value (LF region).
    uint16_t base_lf_cost_zero[TCQ_CTXS][LF_SIG_COEF_CONTEXTS];
    //! Cost for encoding coeff_base UV zero value (LF region).
    uint16_t base_lf_cost_uv_zero[LF_SIG_COEF_CONTEXTS];
    //! Cost for encoding coeff base + mid Y values (LF region).
    uint16_t base_lf_cost_low_tbl[9][LF_SIG_COEF_CONTEXTS][TCQ_CTXS][2];
    //! Cost for encoding coeff base + mid UV values (LF region).
    uint16_t base_lf_cost_uv_low_tbl[9][LF_SIG_COEF_CONTEXTS][2];
    //! Cost for encoding eob position.
    uint16_t base_eob_cost_tbl[5][SIG_COEF_CONTEXTS_EOB][2];
    //! Cost for encoding eob position (UV).
    uint16_t base_eob_cost_uv_tbl[5][SIG_COEF_CONTEXTS_EOB][2];
    //! Cost for encoding eob position (LF region).
    uint16_t base_lf_eob_cost_tbl[9][SIG_COEF_CONTEXTS_EOB][2];
    //! Cost for encoding eob position (YV, LF region).
    uint16_t base_lf_eob_cost_uv_tbl[9][SIG_COEF_CONTEXTS_EOB][2];
    //! Quick access to mid (br) costs for optimized access.
    uint16_t mid_cost_tbl[11][LEVEL_CONTEXTS][TCQ_CTXS][2];
    //! Quick access to mid (br) costs for optimized access (LF region).
    uint16_t mid_lf_cost_tbl[15][LF_LEVEL_CONTEXTS][TCQ_CTXS][2];
    /*! \brief Cost for encoding the last non-zero coefficient.
        *
        * Eob is derived from eob_extra at the decoder as eob := eob_extra + 1
        */
    int eob_extra_cost[EOB_COEF_CONTEXTS][2];
    //! Cost for encoding the dc_sign
    int dc_sign_cost[DC_SIGN_GROUPS][DC_SIGN_CONTEXTS][2];
    //! Cost for encoding the AVM_PLANE_V txfm coefficient dc_sign
    int v_dc_sign_cost[CROSS_COMPONENT_CONTEXTS][DC_SIGN_CONTEXTS][2];
    //! Cost for encoding an increment to the coefficient
    int lps_cost[LEVEL_CONTEXTS][COEFF_BASE_RANGE + 1 + COEFF_BASE_RANGE + 1];
    //! Cost for encoding the base level of a coefficient for IDTX blocks
    int idtx_base_cost[IDTX_SIG_COEF_CONTEXTS][8];
    //! Cost for encoding the sign of a coefficient for IDTX blocks
    int idtx_sign_cost[IDTX_SIGN_CONTEXTS][2];
    //! Cost for encoding an increment to the coefficient for IDTX blocks
    int lps_cost_skip[IDTX_LEVEL_CONTEXTS][COEFF_BASE_RANGE + 1 + COEFF_BASE_RANGE + 1];
    /*! \brief Cost for encoding the base_bob of a level for IDTX blocks.
        *
        * Decoder uses base_bob to derive the base_level as base_bob := base_bob+1.
        */
    int base_bob_cost[SIG_COEF_CONTEXTS_BOB][3];
} LV_MAP_COEFF_COST;

typedef LV_MAP_COEFF_COST LvMapCoeffCost;

/*! \brief Costs for encoding the eob.
    */
typedef struct {
    //! eob_cost.
    int eob_cost[2][16];
} LV_MAP_EOB_COST;

typedef LV_MAP_EOB_COST LvMapEobCost;

/*! \brief Holds the costs needed to encode the coefficients
 */
typedef struct {
    //! Costs for coding the coefficients.
    LV_MAP_COEFF_COST coeff_costs[TX_SIZES][PLANE_TYPES];
    //! Costs for coding the eobs.
    LV_MAP_EOB_COST eob_costs[7][2];
} CoeffCosts;

/*! \brief Holds the entropy costs for various modes sent to the bitstream.
 *
 * \attention This does not include the costs for mv and transformed
 * coefficients.
 */
typedef struct ModeCosts {
    /*****************************************************************************
        * \name Partition Costs
        ****************************************************************************/
    /**@{*/
    //! Cost for coding the region type.
    int region_type_cost[INTER_SDP_BSIZE_GROUP][REGION_TYPES];
    /*! Cost for sending split token. */
    int do_split_cost[PARTITION_STRUCTURE_NUM][PARTITION_CONTEXTS][2];
    /*! Cost for sending square split token. */
    int do_square_split_cost[PARTITION_STRUCTURE_NUM][SQUARE_SPLIT_CONTEXTS][2];
    /*! Cost for sending rectangular type token. */
    int rect_type_cost[PARTITION_STRUCTURE_NUM][PARTITION_CONTEXTS][2];
    /*! Cost for sending do_ext_partition token. */
    int do_ext_partition_cost[PARTITION_STRUCTURE_NUM][NUM_RECT_PARTS][PARTITION_CONTEXTS][2];
    /*! Cost for sending do_uneven_4way_partition token. */
    int do_uneven_4way_partition_cost[PARTITION_STRUCTURE_NUM][NUM_RECT_PARTS][PARTITION_CONTEXTS][2];
    /**@}*/

    /*****************************************************************************
        * \name Intra Costs: General
        ****************************************************************************/
    /**@{*/
    //! Luma mode cost for inter frame.
    int mbmode_cost[BLOCK_SIZE_GROUPS][INTRA_MODES];
    //! Luma mode cost for intra frame.
    int y_mode_costs[INTRA_MODES][INTRA_MODES][INTRA_MODES];
    //! intra_dip_cost
    int intra_dip_cost[DIP_CTXS][2];
    //! intra_dip_mode_cost
    int intra_dip_mode_cost[16];
    //! angle_delta_cost
    int angle_delta_cost[PARTITION_STRUCTURE_NUM][DIRECTIONAL_MODES][2 * MAX_ANGLE_DELTA + 1];

    //! mrl_index_cost
    int mrl_index_cost[MRL_INDEX_CONTEXTS][MRL_LINE_NUMBER];
    //! multi_line_mrl_cost
    int multi_line_mrl_cost[MRL_INDEX_CONTEXTS][2];
    //! Cost of signaling the forward skip coding mode
    int fsc_cost[FSC_MODE_CONTEXTS][FSC_BSIZE_CONTEXTS][FSC_MODES];
    //! Cost of signaling the cfl or mhccp selection
    int cfl_mhccp_cost[CFL_MHCCP_SWITCH_NUM];
    //! Cost of signaling the cfl mode
    int cfl_index_cost[CFL_TYPE_COUNT - 1];
    //! Cost of signaling the cfl mode when mhccp is not applicable
    int cfl_index_mhccp0_cost[CFL_TYPE_COUNT - 2];
    //! cost of signaling filter direction
    int filter_dir_cost[MHCCP_CONTEXT_GROUP_SIZE][MHCCP_MODE_NUM];

    //! y primary flag cost
    int y_primary_flag_cost[INTRA_MODE_SETS];
    //! y first mode index cost
    int y_mode_idx_costs[Y_MODE_CONTEXTS][LUMA_INTRA_MODE_INDEX_COUNT];
    //! y first mode offset cost
    int y_mode_idx_offset_costs[Y_MODE_CONTEXTS][LUMA_INTRA_MODE_OFFSET_COUNT];
    //! uv mode cost
    int intra_uv_mode_cost[UV_MODE_CONTEXTS][CHROMA_INTRA_MODE_INDEX_COUNT];
    //! CFL mode cost
    int cfl_mode_cost[CFL_CONTEXTS][2];

    //! Cost of signaling secondary transform index
    int stx_flag_cost[2][TX_SIZES][STX_TYPES];
    /*! Cost of signaling secondary transform set index for DCT_DCT primary
        * transform type */
    int most_probable_stx_set_flag_cost[IST_SET_SIZE];
    /*! Cost of signaling secondary transform set index for ADST_ADST primary
        * transform type */
    int most_probable_stx_set_flag_cost_ADST_ADST[IST_REDUCED_SET_SIZE];

    //! Rate rate associated with each alpha codeword
    int cfl_cost[CFL_JOINT_SIGNS][CFL_PRED_PLANES][CFL_ALPHABET_SIZE];
    /**@}*/

    /*****************************************************************************
        * \name Intra Costs: Screen Contents
        ****************************************************************************/
    /**@{*/
    //! intrabc_cost
    int intrabc_cost[INTRABC_CONTEXTS][2];
    //! intrabc_mode_cost
    int intrabc_mode_cost[2];
    //! intrabc_drl_idx_cost
    int intrabc_drl_idx_cost[MAX_REF_BV_STACK_SIZE - 1][2];
    //! intrabc_bv_precision_cost
    int intrabc_bv_precision_cost[NUM_BV_PRECISION_CONTEXTS][NUM_ALLOWED_BV_PRECISIONS];

    //! cost for the new prediction mode
    int morph_pred_cost[3][2];

    //! palette_y_size_cost
    int palette_y_size_cost[PALETTE_SIZES];
    //! palette_uv_size_cost
    int palette_uv_size_cost[PALETTE_SIZES];
    //! palette_y_color_cost
    int palette_y_color_cost[PALETTE_SIZES][PALETTE_COLOR_INDEX_CONTEXTS][PALETTE_COLORS];
    //! palette_y_mode_cost
    int palette_y_mode_cost[2];
    //! palette_uv_mode_cost
    int palette_uv_mode_cost[2];
    //! palette_y_row_flag_cost
    int palette_y_row_flag_cost[PALETTE_ROW_FLAG_CONTEXTS][3];
    //! palette_uv_row_flag_cost
    int palette_uv_row_flag_cost[PALETTE_ROW_FLAG_CONTEXTS][3];
    /**@}*/

    /*****************************************************************************
        * \name Inter Costs: MV Modes
        ****************************************************************************/
    /**@{*/
    //! skip_mode_cost
    int skip_mode_cost[SKIP_MODE_CONTEXTS][2];
    //! inter single mode cost
    int inter_single_mode_cost[INTER_MODE_CONTEXTS][INTER_SINGLE_MODES];
    //! signal use_amvd flag cost
    int amvd_mode_cost[NUM_AMVD_MODES][AMVD_MODE_CONTEXTS][2];
    //! inter warpmv mode cost
    int inter_warp_mode_cost[WARPMV_MODE_CONTEXT][2];
    //! is_warpmv_or_warp_newmv_cost
    int is_warpmv_or_warp_newmv_cost[2];

    //! drl_mode_cost
    int drl_mode_cost[3][DRL_MODE_CONTEXTS][2];
    /*! Costs for coding the most probable mv resolution. */
    int pb_block_mv_mpp_flag_costs[NUM_MV_PREC_MPP_CONTEXT][2];

    /*! Costs for coding the mv resolution. */
    int pb_block_mv_precision_costs[MV_PREC_DOWN_CONTEXTS][FLEX_MV_COSTS_SIZE][NUM_MV_PRECISIONS];
    //! skip_drl_mode_cost
    int skip_drl_mode_cost[3][2];
    //! tip_drl_mode_cost
    int tip_drl_mode_cost[3][2];
    /**@}*/

    /*****************************************************************************
        * \name Inter Costs: Ref Frame Types
        ****************************************************************************/
    /**@{*/
    //! single_ref_cost
    int single_ref_cost[REF_CONTEXTS][INTER_REFS_PER_FRAME - 1][2];
    //! comp_ref0_cost
    int comp_ref0_cost[REF_CONTEXTS][INTER_REFS_PER_FRAME][2];
    //! comp_ref1_cost
    int comp_ref1_cost[REF_CONTEXTS][COMPREF_BIT_TYPES][INTER_REFS_PER_FRAME][2];
    //! comp_inter_cost
    int comp_inter_cost[COMP_INTER_CONTEXTS][2];
    //! tip_cost
    int tip_cost[TIP_CONTEXTS][2];
    //! tip_mode_cost
    int tip_mode_cost[TIP_PRED_MODES];
    /**@}*/

    /*****************************************************************************
        * \name Inter Costs: Compound Types
        ****************************************************************************/
    /**@{*/
    //! intra_inter_cost
    int intra_inter_cost[INTRA_INTER_CONTEXTS][2];

    /*! use_optflow_cost */
    int use_optflow_cost[OPFL_MODE_CONTEXTS][2];
    /*! Cost to signal if inter compound mode is joint or not. */
    int inter_compound_mode_is_joint_cost[NUM_CTX_IS_JOINT][NUM_OPTIONS_IS_JOINT];
    /*! Cost to signal non-joint inter compound mode type. */
    int inter_compound_mode_non_joint_type_cost[NUM_CTX_NON_JOINT_TYPE][NUM_OPTIONS_NON_JOINT_TYPE];
    /*! inter_compound_mode_same_refs_cost */
    int inter_compound_mode_same_refs_cost[INTER_MODE_CONTEXTS][INTER_COMPOUND_SAME_REFS_TYPES];

    //! cwp_idx_cost for compound weighted prediction
    int cwp_idx_cost[MAX_CWP_CONTEXTS][MAX_CWP_NUM - 1][2];
    //! jmvd_scale_mode_cost for JOINT_NEWMV
    int jmvd_scale_mode_cost[JOINT_NEWMV_SCALE_FACTOR_CNT];
    //! jmvd_scale_mode_cost for JOINT_AMVDNEWMV
    int jmvd_amvd_scale_mode_cost[JOINT_AMVD_SCALE_FACTOR_CNT];
    //! compound_type_cost
    int compound_type_cost[MASKED_COMPOUND_TYPES];
    //! wedge_quad_cost
    int wedge_quad_cost[WEDGE_QUADS];
    //! wedge_angle_cost
    int wedge_angle_cost[WEDGE_QUADS][QUAD_WEDGE_ANGLES];
    //! wedge_dist_cost
    int wedge_dist_cost[NUM_WEDGE_DIST];
    //! wedge_dist_cost2
    int wedge_dist_cost2[NUM_WEDGE_DIST - 1];
    //! interintra_cost
    int interintra_cost[BLOCK_SIZE_GROUPS][2];

    //! warp_interintra_cost
    int warp_interintra_cost[BLOCK_SIZE_GROUPS][2];

    //! wedge_interintra_cost
    int wedge_interintra_cost[2];
    //! interintra_mode_cost
    int interintra_mode_cost[BLOCK_SIZE_GROUPS][INTERINTRA_MODES];
    /**@}*/

    /*****************************************************************************
        * \name Inter Costs: Compound Masks
        ****************************************************************************/
    /**@{*/
    //! comp_group_idx_cost
    int comp_group_idx_cost[COMP_GROUP_IDX_CONTEXTS][2];
    /**@}*/

    /*****************************************************************************
        * \name Inter Costs: Motion Modes/Filters
        ****************************************************************************/
    /**@{*/
    //! warp_causal_cost
    int warp_causal_cost[WARP_CAUSAL_MODE_CTX][2];
    //! warp_delta_param_cost
    int warp_delta_param_cost[2][WARP_DELTA_NUMSYMBOLS_LOW];
    //! warp_delta_param_cost
    int warp_delta_param_high_cost[2][WARP_DELTA_NUMSYMBOLS_HIGH];
    //! warp_delta_param_sign_cost
    int warp_param_sign_cost[2];
    //! warp_ref_idx_cost
    int warp_ref_idx_cost[3][WARP_REF_CONTEXTS][2];

    //! warp_precision_idx_cost
    int warp_precision_idx_cost[BLOCK_SIZES_ALL][NUM_WARP_PRECISION_MODES];

    //! warpmv_with_mvd_flag_cost
    int warpmv_with_mvd_flag_cost[2];
    //! warp_extend_cost
    int warp_extend_cost[WARP_EXTEND_CTX][2];

    //! refinemv_flag_cost
    int refinemv_flag_cost[NUM_REFINEMV_CTX][REFINEMV_NUM_MODES];

    //! bawp flag cost
    int bawp_flg_cost[2][2];
    //! Bawp type flag cost
    int explicit_bawp_cost[BAWP_SCALES_CTX_COUNT][2];
    //! Explicit bawp scaling factor cost
    int explicit_bawp_scale_cost[EXPLICIT_BAWP_SCALE_CNT];
    //! switchable_interp_costs
    int switchable_interp_costs[SWITCHABLE_FILTER_CONTEXTS][SWITCHABLE_FILTERS];
    /**@}*/

    /*****************************************************************************
        * \name Txfm Mode Costs
        ****************************************************************************/
    /**@{*/
    //! skip_txfm_cost
    int skip_txfm_cost[SKIP_CONTEXTS][2];
    //! txfm_do_partition_cost
    int txfm_do_partition_cost[FSC_MODES][2][TXFM_SPLIT_GROUP][2];
    //! txfm_4way_partition_type_cost
    int txfm_4way_partition_type_cost[FSC_MODES][2][TX_PARTITION_TYPE_NUM_VERT_AND_HORZ][TX_PARTITION_TYPE_NUM];
    //! txfm_2or3_way_partition_type_cost
    int txfm_2or3_way_partition_type_cost[FSC_MODES][2][TX_PARTITION_TYPE_NUM_VERT_OR_HORZ - 1][2];

    /*! Cost of signaling lossless transform size (4x4 or larger) */
    int lossless_tx_size_cost[BLOCK_SIZE_GROUPS][2][2];
    /*! Cost of signaling lossless transform type for inter blocks (WHT or IDTX)
        */
    int lossless_inter_tx_type_cost[2];
    //! inter_tx_type_set_costs
    int inter_tx_type_set_cost[2][EOB_TX_CTXS][EXT_TX_SIZES][2];
    //! inter_tx_type_idx_costs (INTER_TX_TYPE_INDEX_COUNT)
    int inter_tx_type_idx_cost[2][EOB_TX_CTXS][INTER_TX_TYPE_INDEX_COUNT];
    //! inter_tx_type_offset_1_costs (INTER_TX_TYPE_OFFSET1_COUNT)
    int inter_tx_type_offset_1_cost[EOB_TX_CTXS][INTER_TX_TYPE_OFFSET1_COUNT];
    //! inter_tx_type_offset_2_costs (INTER_TX_TYPE_OFFSET2_COUNT)
    int inter_tx_type_offset_2_cost[EOB_TX_CTXS][INTER_TX_TYPE_OFFSET2_COUNT];
    //! inter_tx_type_costs
    int inter_tx_type_costs[EXT_TX_SETS_INTER][EOB_TX_CTXS][EXT_TX_SIZES][TX_TYPES];
    //! intra_tx_type_costs
    int intra_tx_type_costs[EXT_TX_SETS_INTRA][EXT_TX_SIZES][TX_TYPES];
    //! tx_type_cost_for_length32_side
    int tx_ext_32_costs[2][2];
    //! intra_tx_type_cost_of_short_side_for_large_txfm_blocks
    int intra_ext_tx_short_side_costs[EXT_TX_SIZES][4];
    //! inter_tx_type_cost_of_short_side_for_large_txfm_blocks
    int inter_ext_tx_short_side_costs[EOB_TX_CTXS][EXT_TX_SIZES][4];
    //! cctx_type_cost
    int cctx_type_cost[CCTX_TYPES];
    /**@}*/

    /*****************************************************************************
        * \name Restoration Mode Costs
        ****************************************************************************/
    /**@{*/
    //! switchable_flex_restore_cost
    int switchable_flex_restore_cost[MAX_LR_FLEX_SWITCHABLE_BITS][MAX_MB_PLANE][2];
    /*!
        * merged_param_cost
        */
    int merged_param_cost[2];
    /*!
        * wienerns_restore_cost
        */
    int wienerns_restore_cost[2];
    /*!
        * wienerns_length_cost
        */
    int wienerns_length_cost[2][2];
    /*!
        * wienerns_uv_sym_cost
        */
    int wienerns_uv_sym_cost[2];
    /*!
        * wienerns_4part_cost
        */
    int wienerns_4part_cost[WIENERNS_4PART_CTX_MAX][4];
    /*!
        * pc_wiener_restore_cost
        */
    int pc_wiener_restore_cost[2];
    /**@}*/
    /*****************************************************************************
        * \name DPCM Mode Costs
        ****************************************************************************/
    /**@{*/
    /*!
        * dpcm_cost
        */
    int dpcm_cost[2];
    /*!
        * dpcm_vert_horz_cost
        */
    int dpcm_vert_horz_cost[2];
    /*!
        * dpcm_uv_cost
        */
    int dpcm_uv_cost[2];
    /*!
        * dpcm_uv_vert_horz_cost
        */
    int dpcm_uv_vert_horz_cost[2];
    /**@}*/
} ModeCosts;

/*! \brief Holds mv costs for encoding and motion search.
 */
typedef struct {
    /*****************************************************************************
     * \name Rate to Distortion Multipliers
     ****************************************************************************/
    /**@{*/
    //! A multiplier that converts mv cost to l2 error.
    int errorperbit;
    //! A multiplier that converts mv cost to l1 error.
    int sadperbit;
    /**@}*/
    /*****************************************************************************
     * \name Encoding Costs
     * Here are the entropy costs needed to encode a given mv.
     ****************************************************************************/
    /**@{*/
    /*! costs to code mvd shell index. */
    int nmv_joint_shell_cost[NUM_MV_PRECISIONS][(2 * MV_MAX) + 1];

    /*! costs to code col_mv_greater_flags. */
    int col_mv_greater_flags_costs[NUM_MV_PRECISIONS][MAX_COL_TRUNCATED_UNARY_VAL + 1][MAX_COL_TRUNCATED_UNARY_VAL + 1];

    /*! costs to code col_mv_index. */
    int col_mv_index_cost[NUM_MV_PRECISIONS][NUM_CTX_COL_MV_INDEX][2];
    /*! costs to code amvd mvd magnitude. */
    int amvd_index_mag_cost[MAX_AMVD_INDEX + 1][MAX_AMVD_INDEX + 1];
    /*! costs to code amvd mvd sign. */
    int amvd_index_sign_cost[2][2];

    /*! Costs for coding the sign components. */
    int nmv_sign_cost[2][2];

    /*! Costs for coding the shell cost of dv cost. */
    int* dv_joint_shell_cost[NUM_MV_PRECISIONS];

    /*! Costs for coding the col mv greater flags  of dv cost. */
    int dv_col_mv_greater_flags_costs[NUM_MV_PRECISIONS][MAX_COL_TRUNCATED_UNARY_VAL + 1]
                                     [MAX_COL_TRUNCATED_UNARY_VAL + 1];

    /*! Costs for coding the col mv index  of dv cost. */
    int dv_col_mv_index_cost[NUM_MV_PRECISIONS][NUM_CTX_COL_MV_INDEX][2];

    /*! Costs for coding the sign of each component. */
    int dv_sign_cost[NUM_MV_PRECISIONS][2][2];

    /**@}*/
} MvCosts;

/*! \brief Holds mv costs for intrabc.
 */
typedef struct {
    /*! Costs for coding the joint shell. */
    int dv_joint_shell_cost[NUM_MV_PRECISIONS][(2 * MV_MAX) + 1];

    /*! Costs for coding the jgreater flags. */
    int dv_col_mv_greater_flags_costs[NUM_MV_PRECISIONS][MAX_COL_TRUNCATED_UNARY_VAL + 1]
                                     [MAX_COL_TRUNCATED_UNARY_VAL + 1];
    /*! Costs for coding the column index. */
    int dv_col_mv_index_cost[NUM_MV_PRECISIONS][NUM_CTX_COL_MV_INDEX][2];

    /*! Costs for coding the sign components. */
    int dv_sign_cost[NUM_MV_PRECISIONS][2][2];

} IntraBCMvCosts;
typedef struct MdRateEstimationContext {
    ModeCosts mode_costs;
    CoeffCosts coeff_costs;
    MvCosts mv_costs;
    IntraBCMvCosts dv_costs;
} MdRateEstimationContext;

/*******************************************************************************
 * Updates all the syntax stats/CDF for the current block
 ******************************************************************************/
void svt_aom_update_stats(struct PictureControlSet* pcs, struct BlkStruct* blk_ptr, int mi_row, int mi_col);
/*******************************************************************************
 * Updates the partition stats/CDF for the current block
 ******************************************************************************/
void svt_aom_update_part_stats(struct PictureControlSet* pcs, const PartitionType partition, const BlockSize bsize,
                               const uint16_t tile_idx, const uint32_t sb_index, const int mi_row, const int mi_col);

/*
* Returns the me-based qindex (used for lambda modulation only; not at Q/Q-1)
*/
#if CONFIG_EXTQUANT
uint16_t svt_aom_get_me_qindex(struct PictureControlSet* pcs, struct SuperBlock* sb_ptr, uint8_t is_sb128);
#else
uint8_t svt_aom_get_me_qindex(struct PictureControlSet* pcs, struct SuperBlock* sb_ptr, uint8_t is_sb128);
#endif

#ifdef __cplusplus
}
#endif

#endif //EbMdRateEstimationTables_h
