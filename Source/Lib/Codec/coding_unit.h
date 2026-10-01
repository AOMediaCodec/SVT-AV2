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

#ifndef coding_unit_h
#define coding_unit_h
#include "block_structures.h"
#include "pic_buffer_desc.h"
#include "definitions.h"
#include "mv.h"
#include "avm_compat/av2/common/enums.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/tokenize.h"

#ifdef __cplusplus
extern "C" {
#endif
/*
    Requirements:
    -Must have enough CodingUnits for every single CU pattern
    -Easy to expand/insert CU
    -Easy to collapse a CU
    -Easy to replace CUs
    -Statically Allocated
    -Contains the leaf count
    */

// Macros for deblocking filter
#define MAX_CU_COST (0xFFFFFFFFFFFFFFFFull >> 1)
#define MAX_MODE_COST (13754408443200 * 8) // RDCOST(6544618, 128 * 128 * 255 * 255, 128 * 128 * 255 * 255) * 8;

typedef struct MacroBlockDPlane {
    int   subsampling_x;
    int   subsampling_y;
    Buf2D dst;
    Buf2D pre[2];
    // block size in pixels
    uint8_t width, height;
} MacroBlockDPlane;

typedef struct MacroBlockPlane {
    Buf2D src;
    /*
        DECLARE_ALIGNED(16, int16_t, src_diff[MAX_SB_SQUARE]);
        TranLow *qcoeff;
        TranLow *coeff;
        uint16_t *eobs;
        uint8_t *txb_entropy_ctx;

        // Quantizer setings
        // These are used/accessed only in the quantization process
        // RDO does not / must not depend on any of these values
        // All values below share the coefficient scale/shift used in TX
        const int16_t *quant_fp_qtx;
        const int16_t *round_fp_qtx;
        const int16_t *quant_qtx;
        const int16_t *quant_shift_qtx;
        const int16_t *zbin_qtx;
        const int16_t *round_qtx;
        const int16_t *dequant_qtx;
*/
} MacroBlockPlane;

typedef struct MacroBlockD {
    // block dimension in the unit of mode_info.
    uint8_t n8_w, n8_h;
    uint8_t n4_w, n4_h; // for warped motion
    uint8_t      is_sec_rect;
    int8_t       up_available;
    int8_t       left_available;
    int8_t       chroma_up_available;
    int8_t       chroma_left_available;
    SV1_TileInfo tile;
    int32_t      mi_stride;
    MbModeInfo** mi;

    /* Distance of MB away from frame edges in subpixels (1/8th pixel)  */
    int32_t        mb_to_left_edge;
    int32_t        mb_to_right_edge;
    int32_t        mb_to_top_edge;
    int32_t        mb_to_bottom_edge;
    int            mi_row; // Row position in mi units
    int            mi_col; // Column position in mi units
    uint8_t        neighbors_ref_counts[SV1_TOTAL_REFS_PER_FRAME];
    MbModeInfo*    above_mbmi;
    MbModeInfo*    left_mbmi;
    MbModeInfo*    chroma_above_mbmi;
    MbModeInfo*    chroma_left_mbmi;
    FRAME_CONTEXT* tile_ctx;
    BlockSize      bsize;
} MacroBlockD;

typedef struct Macroblock {
    int32_t rdmult;
} Macroblock;

typedef struct IntraBcContext {
    int32_t                 rdmult;
    struct MacroBlockDPlane xdplane[MAX_PLANES];
    struct MacroBlockPlane  plane[MAX_PLANES];
    MvLimits                mv_limits;
    // The equivalend SAD error of one (whole) bit at the current quantizer
    // for large blocks.
    int sadperbit16;
    // The equivalent error at the current rdmult of one whole bit (not one
    // bitcost unit).
    int errorperbit;
    // Store the best motion vector during motion search
    Mv best_mv;
    // Store the second best motion vector during full-pixel motion search
    Mv           second_best_mv;
    MacroBlockD* xd;
    int*         nmv_vec_cost;
    const int**  mv_cost_stack;
    // use approximate rate for inter cost (set at pic-level b/c some pic-level initializations will
    // be removed)
    uint8_t approx_inter_rate;
} IntraBcContext;

typedef struct EobData {
    uint16_t u[MAX_TXB_COUNT_UV];
    uint16_t v[MAX_TXB_COUNT_UV];
} EobData;

// Maximum number of transform blocks in one plane of a coding block: a 128x128 block holds
// four 64x64 units, each of which may be split into up to MAX_TX_PARTITIONS transforms.
#define MAX_TXBS_PER_BLOCK (4 * MAX_TX_PARTITIONS)

typedef struct BobData {
    uint16_t y[MAX_TXB_COUNT];
    uint16_t u[MAX_TXB_COUNT_UV];
    uint16_t v[MAX_TXB_COUNT_UV];
} BobData;

typedef struct TxbCtxData {
    uint8_t y[MAX_TXB_COUNT];
    uint8_t u[MAX_TXB_COUNT_UV];
    uint8_t v[MAX_TXB_COUNT_UV];
} TxbCtxData;

typedef struct QuantDcData {
    uint8_t y[MAX_TXB_COUNT];
    uint8_t u[MAX_TXB_COUNT_UV];
    uint8_t v[MAX_TXB_COUNT_UV];
} QuantDcData;

// The entropy context (cul_level packed with the dc_sign bits) a block leaves behind for its
// neighbors, per plane: above[] holds one value per 4x4 column, left[] one per 4x4 row, both
// block-relative. Same layout and length as avm's optimize_ctx::ta/tl, which is where the values come
// from; see ModeDecisionContext::avm_ent_ctx. Held as uint8_t to match the dc_sign_level_coeff
// neighbor arrays these bytes end up in; avm's ENTROPY_CONTEXT is a char, so transfers are memcpys.
typedef struct EntropyCtxData {
    uint8_t above[MAX_MB_PLANE][MAX_MIB_SIZE];
    uint8_t left[MAX_MB_PLANE][MAX_MIB_SIZE];
} EntropyCtxData;

typedef struct BlkStruct {
    MacroBlockD*       av1xd;
    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;

    WARP_PARAM_BANK initial_warp_param_bank;

    // only for MD
    uint8_t*  neigh_left_recon[3];
    uint8_t*  neigh_top_recon[3];
    uint16_t* neigh_left_recon_16bit[3];
    uint16_t* neigh_top_recon_16bit[3];
    // buffer to store quantized coeffs from MD for the final mode of each block
    // Used when encdec is bypassed
    PictureBufferDesc* coeff_tmp;
    // buffer to store recon from MD for the final mode of each block
    // Used when encdec is bypassed
    PictureBufferDesc* recon_tmp;
    uint64_t           cost;
    uint64_t           total_rate;
    uint64_t           full_dist;
    QuantDcData        quant_dc;
    EntropyCtxData     ent_ctx;
    EobData            eob;
    TX_TYPE            tx_type[MAX_TXB_COUNT];
    CctxType           cctx_type[MAX_TXB_COUNT_UV];
    TxType             tx_type_uv;
#if TXS_MOD_0
    // 4x4-granular tx type map of the block, packed with stride = block width in 4x4 units and
    // allocated at the block's size by svt_aom_alloc_blk_struct(), as avm's av2_alloc_pmc() does
    TX_TYPE* tx_type_map;
    uint16_t eob_per_tx[MAX_PLANES][MAX_TXBS_PER_BLOCK];
#endif
    uint16_t           y_has_coeff;
    uint8_t            u_has_coeff;
    uint8_t            v_has_coeff;
    // AV2 palette color index map; luma only (AV2 has no chroma palette)
    uint8_t* color_index_map;
    // AV2 palette color map tokens; per-block instead of avm's per-tile stream
    TokenExtra* palette_tok;

    BlockModeInfo block_mi;
    MB_MODE_INFO  mbmi;

    uint16_t qindex;
    uint8_t segment_id;

    // ec; skip coeff only. as defined in section 6.10.11 of the av1 text
    unsigned block_has_coeff : 1;
} BlkStruct;

typedef struct EcBlkStruct {
    EobData      eob;
    TX_TYPE      tx_type[MAX_TXB_COUNT];
    CctxType     cctx_type[MAX_TXB_COUNT_UV];
    TxType       tx_type_uv;
#if TXS_MOD_0
    // The tx types of the block live in the frame map (cm->mi_params.tx_type_map), written by
    // svt_aom_move_blk_data() and read by entropy coding through xd->tx_type_map, as in avm.
    uint16_t eob_per_tx[MAX_PLANES][MAX_TXBS_PER_BLOCK];
#endif
    // AV2 palette color index map; luma only (AV2 has no chroma palette)
    uint8_t* color_index_map;
    // AV2 palette color map tokens; per-block instead of avm's per-tile stream
    TokenExtra*            palette_tok;
    uint16_t               qindex;
    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;
} EcBlkStruct;

typedef struct TplStats {
    int64_t  srcrf_dist;
    int64_t  recrf_dist;
    int64_t  srcrf_rate;
    int64_t  recrf_rate;
    int64_t  mc_dep_rate;
    int64_t  mc_dep_dist;
    Mv       mv;
    uint64_t ref_frame_poc;
} TplStats;

typedef struct TplSrcStats {
    int64_t        srcrf_dist;
    int64_t        srcrf_rate;
    uint64_t       ref_frame_poc;
    Mv             mv;
    uint8_t        best_mode;
    int32_t        best_rf_idx;
    PredictionMode best_intra_mode;
} TplSrcStats;

typedef struct SuperBlock {
    Dctor                     dctor;
    struct PictureControlSet* pcs;
    EcBlkStruct*              final_blk_arr;
    // Allocated on the fly, one node at a time, via av2_alloc_ptree_node(); NULL when not in use.
    // Freed recursively via av2_free_ptree_recursive().
    struct PARTITION_TREE* ptree;
    unsigned               index : 32;
    unsigned               org_x : 32;
    unsigned               org_y : 32;
    uint16_t qindex;
    SV1_TileInfo tile_info;
    uint16_t     final_blk_cnt; // number of block(s) posted from EncDec to EC
} SuperBlock;

SvtErrorType svt_aom_largest_coding_unit_ctor(SuperBlock* larget_coding_unit_ptr, uint8_t sb_size, uint16_t sb_origin_x,
                                              uint16_t sb_origin_y, uint16_t sb_index, EncMode enc_mode, bool rtc,
                                              bool allintra, struct PictureControlSet* pcs);
#ifdef __cplusplus
}
#endif
#endif // coding_unit_h
