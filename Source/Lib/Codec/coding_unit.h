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
#define MAX_MODE_COST (13754408443200ull * 8 * ((MAX_SB_SIZE / 128) * (MAX_SB_SIZE / 128)))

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
    uint8_t      n8_w, n8_h;
    uint8_t      n4_w, n4_h; // for warped motion
    uint8_t      is_sec_rect;
    int8_t       up_available;
    int8_t       left_available;
    SV1_TileInfo tile;

    /* Distance of MB away from frame edges in subpixels (1/8th pixel)  */
    int32_t        mb_to_left_edge;
    int32_t        mb_to_right_edge;
    int32_t        mb_to_top_edge;
    int32_t        mb_to_bottom_edge;
    int            mi_row; // Row position in mi units
    int            mi_col; // Column position in mi units
    FRAME_CONTEXT* tile_ctx;
    BLOCK_SIZE     bsize;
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

// Maximum number of transform blocks in one plane of a coding block: the largest block holds
// (MAX_SB_SIZE / MAX_TX_SIZE)^2 max-size units, each of which may be split into up to
// MAX_TX_PARTITIONS transforms.
#define MAX_TXBS_PER_BLOCK ((MAX_SB_SIZE / MAX_TX_SIZE) * (MAX_SB_SIZE / MAX_TX_SIZE) * MAX_TX_PARTITIONS)

// The entropy context (cul_level packed with the dc_sign bits) a block leaves behind for its
// neighbors, per plane: above[] holds one value per 4x4 column, left[] one per 4x4 row, both
// block-relative. Same layout and length as avm's optimize_ctx::ta/tl, which is where the values come
// from;  matching the dc_sign_level_coeff na
typedef struct EntropyCtxData {
    uint8_t above[MAX_MB_PLANE][MAX_MIB_SIZE];
    uint8_t left[MAX_MB_PLANE][MAX_MIB_SIZE];
} EntropyCtxData;

typedef struct BlkAllocKey {
    uint16_t bwidth; // tx type map and palette buffers
    uint16_t bheight;
    uint16_t alloc_width; // coeff_tmp and recon_tmp
    uint16_t alloc_height;
    uint16_t sb_size; // neighbour recon rows
    uint8_t  palette;
    uint8_t  coeff_tmp;
    uint8_t  recon_10bit;
    uint8_t  need_16bit;
    uint8_t  need_8bit;
} BlkAllocKey;

#define BLK_POOL_BUCKETS 64
struct BlkStruct;

typedef struct BlkStructPool {
    struct BlkStruct* head[BLK_POOL_BUCKETS];
} BlkStructPool;

// MEM_BANK_SNAPSHOT_VERIFY=1 also takes the bank snapshots as full copies, compares them with the shared saves
// (BankSave) at each use and aborts on any difference.
#ifndef MEM_BANK_SNAPSHOT_VERIFY
#define MEM_BANK_SNAPSHOT_VERIFY 0
#endif

struct BankSavePool;

// A content of the ref_mv_bank / warp_param_bank of the MD xd, shared by the snapshots taken of it (blocks, partition
// search frames; svt_aom_bank_snapshot()). The content is copied only when the banks are about to change
// (svt_aom_bank_before_change()); a save is reused only once no snapshot refers to it (svt_aom_bank_release()).
typedef struct BankSave {
    REF_MV_BANK     ref_mv_bank;
    WARP_PARAM_BANK warp_param_bank;
    // snapshots referring to the save
    uint32_t refs;
    // false while the content is still the current one of the xd banks, not copied yet
    bool                 filled;
    struct BankSave*     next; // free list of the pool
    struct BankSave*     all_next; // every save of the pool, freed with it
    struct BankSavePool* pool;
} BankSave;

typedef struct BankSavePool {
    BankSave* free;
    BankSave* all;
    // the save of the current content of the xd banks, of id cur_id; NULL when none
    BankSave* cur;
    uint64_t  cur_id;
} BankSavePool;

typedef struct BlkStruct {
    MacroBlockD*           av1xd;
    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;

    // snapshot of the ref_mv_bank / warp_param_bank of the MD xd at the start of the block, NULL: none
    BankSave* initial_bank;
#if MEM_BANK_SNAPSHOT_VERIFY
    REF_MV_BANK     initial_ref_mv_bank;
    WARP_PARAM_BANK initial_warp_param_bank;
#endif
    // id of the bank state the snapshot holds (ModeDecisionContext::bank_id when taken), 0: none
    uint64_t initial_bank_id;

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
    // Extended SDP: lowest MDS0 luma prediction distortion of the intra / inter candidates (UINT64_MAX: none)
    uint64_t           mds0_intra_dist;
    uint64_t           mds0_inter_dist;
    EntropyCtxData     ent_ctx;
    CctxType           cctx_type[MAX_TXB_COUNT_UV];
    // 4x4-granular tx type map of the block; the only transform-type record the encode pass and
    // entropy coding consume, both through xd->tx_type_map
    TX_TYPE*           tx_type_map;
    uint16_t           eob_per_tx[MAX_PLANES][MAX_TXBS_PER_BLOCK];
    // AV2 palette color index map; luma only (AV2 has no chroma palette)
    uint8_t* color_index_map;
    // AV2 palette color map tokens; per-block instead of avm's per-tile stream
    TokenExtra* palette_tok;

    MB_MODE_INFO mbmi;

    uint16_t qindex;
    uint8_t  segment_id;

    // ec; skip coeff only. as defined in section 6.10.11 of the av1 text
    unsigned block_has_coeff : 1;

    // id of the recon_tmp content (ModeDecisionContext::recon_id_last): a new one each time the block is encoded, 0 when
    // not known
    uint64_t recon_id;

    BlkStructPool*    pool;
    struct BlkStruct* pool_next;
    BlkAllocKey       pool_key;
} BlkStruct;

typedef struct EcBlkStruct {
    CctxType     cctx_type[MAX_TXB_COUNT_UV];
    uint16_t     eob_per_tx[MAX_PLANES][MAX_TXBS_PER_BLOCK];
    // AV2 palette color index map; luma only (AV2 has no chroma palette)
    uint8_t* color_index_map;
    // AV2 palette color map tokens; per-block instead of avm's per-tile stream
    TokenExtra*            palette_tok;
    uint16_t               qindex;
    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;
} EcBlkStruct;

typedef struct TplStats {
    int64_t srcrf_dist;
    int64_t recrf_dist;
    int64_t srcrf_rate;
    int64_t recrf_rate;
    Mv      mv;
} TplStats;

typedef struct TplSrcStats {
    int64_t         srcrf_dist;
    int64_t         srcrf_rate;
    uint64_t        ref_frame_poc;
    Mv              mv;
    uint8_t         best_mode;
    int32_t         best_rf_idx;
    PREDICTION_MODE best_intra_mode;
    int64_t         best_inter_cost; // source block vs source reference
    int64_t         best_intra_cost; // source-neighbour intra search only
} TplSrcStats;

typedef struct SuperBlock {
    Dctor                     dctor;
    struct PictureControlSet* pcs;
    EcBlkStruct*              final_blk_arr;
    // Final partition trees of the SB, as written to the bitstream: [0] the shared tree, or
    // the luma tree with SDP; [1] the chroma tree (key / intra-only frames with enable_sdp), else NULL.
    // Allocated on the fly, one node at a time, via av2_alloc_ptree_node(); NULL when not in use.
    // Freed recursively via av2_free_ptree_recursive().
    struct PARTITION_TREE* ptree_root[2];
    unsigned               index : 32;
    unsigned               org_x : 32;
    unsigned               org_y : 32;
    uint16_t               qindex;
    SV1_TileInfo           tile_info;
    uint16_t               final_blk_cnt; // number of block(s) posted from EncDec to EC
} SuperBlock;

SvtErrorType svt_aom_largest_coding_unit_ctor(SuperBlock* larget_coding_unit_ptr, uint16_t sb_size,
                                              uint16_t sb_origin_x, uint16_t sb_origin_y, uint16_t sb_index,
                                              EncMode enc_mode, bool rtc, bool allintra, struct PictureControlSet* pcs);
#ifdef __cplusplus
}
#endif
#endif // coding_unit_h
