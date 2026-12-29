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

#ifndef pcs_h
#define pcs_h

#include "svt_av2_enc.h"
#include "definitions.h"
#include "sys_resource_manager.h"
#include "pic_buffer_desc.h"
#include "coding_unit.h"
#include "ec_object.h"
#include "pred_structure.h"
#include "neighbor_arrays.h"
#include "enc_dec_segments.h"
#include "object.h"
#include "noise_model.h"
#include "segmentation_params.h"
#include "av1_structs.h"
#include "avm_compat/av2/common/cdef.h"
#include "avm_compat/av2/common/cdef_block.h"
#include "av1_common.h"

#include "av1me.h"
#include "av2/encoder/hash_motion.h"
#include "firstpass.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/tpl_model.h"
#include "avm_compat/av2/encoder/pickccso.h"

#ifdef __cplusplus
extern "C" {
#endif

// Rate is the TIP OBU bit count << 5; SSE is native-bit-depth distortion.
// valid is set by the evaluator only after both search and rate measurement.
typedef struct TipDirectOutputRD {
    int64_t      sse;
    int64_t      rate;
    int_mv       global_motion;
    InterpFilter interp_filter;
    bool         valid;
} TipDirectOutputRD;

struct PictureControlSet;
bool allow_tip_direct_output(const AV2_COMMON* cm);
void svt_av2_tip_prepare_output_state(AV2_COMMON* cm);

int svt_av2_finalize_tip_mode(struct PictureControlSet* pcs);
// TIP-first decision before the normal encode (MD config); sets tip_first_searched and tip_first_skip
void svt_av2_tip_first_decide(struct PictureControlSet* pcs);
// TIP-first: publish the state left by the picture for the next picture of its layer (EC, after
// svt_av2_finalize_tip_mode); every picture publishes, as the next picture of the layer waits for it
void svt_av2_tip_first_publish(struct PictureControlSet* pcs);

// The source the TIP frame is compared with: the 8-bit picture in 8-bit encodes (8-bit TIP frame), the 16-bit
// one otherwise
PictureBufferDesc* svt_av2_tip_source_pic(const struct PictureControlSet* pcs);
int compute_tip_direct_output_mode_RD(AV2_COMMON* cm, const PictureBufferDesc* source_pic, TipDirectOutputRD* result,
                                      int64_t coded_rate, int64_t coded_sse, int early_term_margin,
                                      int rank_band_period, int zero_offset_only, int reuse_ref_build);

#define HISTOGRAM_NUMBER_OF_BINS 256
#define MAX_NUMBER_OF_REGIONS_IN_WIDTH 4
#define MAX_NUMBER_OF_REGIONS_IN_HEIGHT 4

// Upper bound on the recursion depth of the AV2 native partition search (svt_aom_pick_partition /
// svt_av2_pick_partition in product_coding_loop.c). Each recursion step halves ONE dimension of the
// current block (HORZ halves height, VERT halves width); going from the largest possible SB
// (BLOCK_256X256) down to the smallest leaf (BLOCK_4X4) takes log2(256/4) = 6 halvings per
// dimension, i.e. at most 12 recursion frames in the worst case (alternating HORZ/VERT every
// level). A few extra levels are reserved as headroom; svt_aom_pick_partition's caller asserts
// this bound is never exceeded (see PC_TREE::depth).
#define MAX_MD_PARTITION_RECURSION_DEPTH 16

enum {
    MD_NEIGHBOR_ARRAY_INDEX, // Live neighbour array, continuously updated as MD commits each block's data
    // Multi-Pass PD: the SB's entry state, saved before PD_PASS_0 and restored before PD_PASS_1.
    MD_NEIGHBOR_ARRAY_PD_SAVE,
    // One scratch slot per active partition-search recursion frame (indexed by PC_TREE::depth),
    // used to save/restore a node's "clean" neighbour-array state (the state as it was when the
    // node was entered) while its alternative shapes (HORZ/VERT/...) are tried in turn. This MUST
    // be depth-indexed rather than a single shared/global slot: AV2 supports genuinely recursive
    // HORZ/VERT nesting (unlike AV1's flat NSQ shapes), so a child node tried while a parent's
    // snapshot is still pending would otherwise clobber the parent's slot before it gets restored.
    MD_NEIGHBOR_ARRAY_SCRATCH_BASE,
    NA_TOT_CNT = MD_NEIGHBOR_ARRAY_SCRATCH_BASE + MAX_MD_PARTITION_RECURSION_DEPTH
};

typedef struct DownScaledBufDescPtrArray {
    PictureBufferDesc* picture_ptr;
    PictureBufferDesc* quarter_picture_ptr;
    PictureBufferDesc* sixteenth_picture_ptr;
    uint64_t           picture_number;
} DownScaledBufDescPtrArray;

typedef struct MacroblockdPlane {
    // TranLow *dqcoeff;
    PlaneType plane_type;
    int32_t   subsampling_x;
    int32_t   subsampling_y;
    Buf2D     dst;
    int32_t   is_16bit;
} MacroblockdPlane;

/**************************************
 * Picture Control Set
 **************************************/
#define AV1_MAX_MESH_STEP 4

typedef struct MeshPattern {
    int range;
    int interval;
} MeshPattern;

typedef struct CdfControls {
    uint8_t enabled; // 1 if se, or coeff is ON
    uint8_t update_se; // cdf update for syntax elements
    uint8_t update_coef; // cdf update for coeffs
} CdfControls;

typedef struct EncDecSet {
    Dctor                           dctor;
    PictureBufferDesc*              recon_pic;
    PictureBufferDesc*              recon_pic_16bit;
    ObjectWrapper*                  enc_dec_wrapper;
    struct PictureParentControlSet* ppcs; // The parent of this PCS.
    ObjectWrapper*                  ppcs_wrapper;
    uint16_t                        b64_total_count;
    uint16_t                        init_b64_total_count;
} EncDecSet;

typedef struct CdefDirData {
    uint8_t dir[CDEF_NBLOCKS][CDEF_NBLOCKS];
    int32_t var[CDEF_NBLOCKS][CDEF_NBLOCKS];
} CdefDirData;

typedef struct PictureControlSet {
    /*!< Pointer to the dtor of the struct*/
    Dctor                      dctor;
    struct SequenceControlSet* scs;
    PictureBufferDesc*         input_frame16bit;

    struct PictureParentControlSet* ppcs; // The parent of this PCS.
    ObjectWrapper*                  ppcs_wrapper;
    // Packetization (used to encode SPS, PPS, etc)
    Bitstream* bitstream_ptr;

    ObjectWrapper* c_pcs_wrapper_ptr;

    CB_COEFF_BUFFER* coeff_buffer_base;
    // Storage of the coeff_buffer_base planes, sized for the sequence SB
    tran_low_t* coeff_buffer_tcoeff;
    uint16_t*   coeff_buffer_eobs_bobs;
    uint8_t*    coeff_buffer_entropy_ctx;
    // Size of coeff_buffer_tcoeff
    size_t coeff_buffer_tcoeff_cnt;
    // Number of 4x4 units of a coeff_buffer_base plane in the current frame (eobs, bobs, entropy_ctx entries)
    uint32_t coeff_buffer_txb_cnt;
    /*!
     * Params related to MB_MODE_INFO arrays and related info. This is allocated in the child PCS
     * and the info will be copied to ppcs->av2_cm->mi_params for the closed loop. Allocated here
     * to save memory, since this grid is only used in the closed loop.
     */
    CommonModeInfoParams* mi_params;
    // Reference Lists
    ObjectWrapper* ref_pic_ptr_array[INTER_REFS_PER_FRAME];

    uint16_t  ref_base_q_idx[INTER_REFS_PER_FRAME];
    SliceType ref_slice_type[INTER_REFS_PER_FRAME];
    double    ref_pic_r0[INTER_REFS_PER_FRAME];
    // GOP
    uint64_t         picture_number;
    uint8_t          temporal_layer_index;
    SvtColorFormat   color_format;
    EncDecSegments** enc_dec_segment_ctrl;
    uint16_t         enc_dec_coded_sb_count;

    // Entropy Process Rows
    EntropyTileInfo** ec_info;
    Handle            entropy_coding_pic_mutex;
    bool              entropy_coding_pic_reset_flag;
    uint8_t           tile_size_bytes_minus_1;
    Handle            intra_mutex;
    uint32_t          intra_coded_area;
    uint64_t          inter_coded_area;
    uint64_t          warp_coded_area;
    uint16_t          warp_usage;
    uint64_t far_coded_area; // coded with a reference past the two closest; UINT64_MAX: no coded block (TIP output)
    uint16_t far_usage; // far_coded_area per mille of the picture; (uint16_t)~0: not known (I-slice, TIP output)
    uint64_t          skip_coded_area;
    uint64_t          hp_coded_area;
    uint64_t          avg_cnt_zeromv;
    uint64_t          bawp_eligible_area;
    uint64_t          bawp_used_area;
    uint64_t          bawp_gop_id;
    double            bawp_gop_usage[2];
    uint32_t          tot_seg_searched_cdef;
    Handle            cdef_search_mutex;

    uint16_t cdef_segments_total_count;
    uint8_t  cdef_segments_column_count;
    uint8_t  cdef_segments_row_count;

    uint64_t (*mse_seg[2])[TOTAL_STRENGTHS];
    uint8_t*     skip_cdef_seg;
    CdefDirData* cdef_dir_data;
    Byte         cdef_input_recon[3]; // DLF'd recon
    Byte         cdef_input_source[3]; // Input video
    uint16_t*    cdef_shadow_recon[3];
    uint16_t*    cdef_shadow_src[3];
    uint16_t*    ccso_ext_rec_y;
    uint8_t*     ccso_ext_rec_y8; // the one of 8-bit encodes
    CcsoCtx      ccso_ctx; // persistent CCSO search state, grown on demand
    uint16_t*    dlf_shadow_recon[3];
    uint16_t*    dlf_shadow_src[3];
    uint16_t*    dlf_shadow_bak[3];
    uint16_t*    lr_shadow_recon[3];
    uint16_t*    lr_shadow_src[3];

    TipDirectOutputRD tip_direct_output_rd;
    // TIP-first: the TIP direct output search already ran in MD config (result in tip_direct_output_rd)
    bool tip_first_searched;
    // TIP-first: the picture skips its normal encode and is coded as TIP direct output
    bool tip_first_skip;
    // TIP-first: number of tile groups done with the skipped EncDec (the last one posts the results)
    uint16_t tip_first_tg_done;
    // TIP-first: state of the picture's layer, read from the previous picture of the layer in MD config and updated
    // with the picture's own outcome in EC
    TipFirstLayerState tip_first_state;
    uint32_t           tot_seg_searched_rest;
    Handle             rest_search_mutex;
    uint16_t           rest_segments_total_count;
    uint8_t            rest_segments_column_count;
    uint8_t            rest_segments_row_count;
    // flag to indicate whether the frame is extended for restoration search
    bool rest_extend_flag[3];

    // Slice Type
    SliceType slice_type;

    // SB Array
    uint16_t b64_total_count;
    uint16_t init_b64_total_count;
    uint16_t frame_width;
    uint16_t frame_height;

    SuperBlock** sb_ptr_array;
    uint8_t*     sb_intra;
    uint16_t*    sb_min_sq_size;
    uint16_t*    sb_max_sq_size;
    // Far reference probe: median over the picture of the open-loop ME error of the two closest references per 16x16
    // block. 0: no probe in this picture
    uint32_t near_ref_err_med;
    // qindex per 64x64 using ME distortions (to be used for lambda modulation only; not at Q/Q-1)
    // Mode Decision Neighbor Arrays
    NeighborArrayUnit** md_luma_recon_na[NA_TOT_CNT];
    NeighborArrayUnit** md_cb_recon_na[NA_TOT_CNT];
    NeighborArrayUnit** md_cr_recon_na[NA_TOT_CNT];

    uint8_t             hbd_md;
    NeighborArrayUnit** md_luma_recon_na_16bit[NA_TOT_CNT];
    NeighborArrayUnit** md_cb_recon_na_16bit[NA_TOT_CNT];
    NeighborArrayUnit** md_cr_recon_na_16bit[NA_TOT_CNT];
    NeighborArrayUnit** md_y_dcs_na[NA_TOT_CNT];
    NeighborArrayUnit** md_cb_dc_sign_level_coeff_na[NA_TOT_CNT];
    NeighborArrayUnit** md_cr_dc_sign_level_coeff_na[NA_TOT_CNT];
    NeighborArrayUnit** mdleaf_partition_na[NA_TOT_CNT];
    // SDP: partition contexts of the chroma tree (xd->above/left_partition_context[1])
    NeighborArrayUnit** mdleaf_partition_na_chroma[NA_TOT_CNT];

    // Encode Pass Neighbor Arrays
    NeighborArrayUnit** ep_luma_dc_sign_level_coeff_na_update;
    NeighborArrayUnit** ep_cr_dc_sign_level_coeff_na_update;
    NeighborArrayUnit** ep_cb_dc_sign_level_coeff_na_update;
    NeighborArrayUnit** ep_partition_context_na;
    NeighborArrayUnit** ep_partition_context_na_chroma; // SDP chroma tree

    // Entropy Coding Neighbor Arrays
    NeighborArrayUnit** partition_context_na;
    NeighborArrayUnit** partition_context_na_chroma; // SDP chroma tree
    // Stored per 4x4. 8 bit: lower 6 bits (COEFF_CONTEXT_BITS), shows if there is at least one
    // Coef. Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit** luma_dc_sign_level_coeff_na;
    // Stored per 4x4. 8 bit: lower 6 bits(COEFF_CONTEXT_BITS), shows if there is at least one Coef.
    // Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit** cr_dc_sign_level_coeff_na;
    // Stored per 4x4. 8 bit: lower 6 bits(COEFF_CONTEXT_BITS), shows if there is at least one Coef.
    // Top 2 bit store the sign of DC as follow: 0->0,1->-1,2-> 1
    NeighborArrayUnit** cb_dc_sign_level_coeff_na;

    SegmentationNeighborMap* segmentation_neighbor_map;

    // Use this buffer for av2_cm->cur_frame for non-ref pics (i.e. when that buffer
    // cannot be assigned to the corresponding buffer in the ref object).
    RefCntBuffer avm_ref_buf;
    RefCntBuffer tip_frame;

    int32_t mi_stride;
    uint8_t wm_level; // warped motion level
    uint8_t cwp_level; // compound weighted prediction level
    uint8_t bawp_level;
    bool    prune_bawp_by_gop_usage;
    uint8_t mrls_level; // Multi-line reference intra prediction level
    uint8_t intra_max_size_level; // 0: 64x64, 1: 256x256, 2: 128x128
    uint8_t dip_level; // Intra DIP level
    uint8_t fsc_level; // Forward skip coding (FSC) intra level
    uint8_t flex_mv_level; // flexible MV resolution level
    uint8_t jmvd_level; // joint MVD coding level
    uint8_t comp_mv_search_level; // compound motion search level
    uint8_t amvd_level; // adaptive MVD resolution level
    uint8_t txt_level;
    uint8_t inter_ist_level; // inter IST search speed level (IstCtrls)
    uint8_t cctx_level;
    uint8_t tx_shortcut_level;
    uint8_t interpolation_search_level;
    uint8_t cfl_level;
    uint8_t mhccp_level;
#if EN_3X3_INJECTION
    uint8_t unipred3x3_injection;
    uint8_t bipred3x3_injection;
#endif
    uint8_t inter_compound_mode;
    uint8_t dist_based_ref_pruning;
    uint8_t inter_intra_level;
    uint8_t txs_level;
    uint8_t nic_level;
    uint8_t md_me_refinement_level;
    uint8_t md_pme_level;
    uint8_t mds0_level;
    uint8_t rdoq_level;
    uint8_t tcq_level;
    uint8_t rate_est_level;
    uint8_t intra_level;
    uint8_t dist_based_ang_intra_level;
    // depth_removal_level signal at the picture level
    uint8_t          pic_depth_removal_level;
    bool             pic_bypass_encdec;
    EncMode          enc_mode;
    InputCoeffLvl    coeff_lvl;
    SearchSiteConfig ss_cfg; // CHKN this might be a seq based
    IntraBCHashInfo  intrabc_hash_info;

    FRAME_CONTEXT* ec_ctx_array;

    //SB0 in row: zero out the  bank ,  update from top, then update in the sb.
    //next SB1 in same row: keep prior bank contents, only reset per-SB hit counters,  add above-row candidates
    //use the array below to keep update correct when using multiple enc dec threads
    REF_MV_BANK*     ref_mv_bank_array;
    WARP_PARAM_BANK* warp_param_bank_array;
    FRAME_CONTEXT    md_frame_context;
    CdfControls      cdf_ctrl;
    // Primary ref frame search (libavm set_primary_ref_frame + the search in encode_frame_to_data_rate): 0 = use the
    // derived primary ref frame; 1 = code the tile data once per valid inter ref frame context and signal the one
    // giving the smallest frame (ties keep the derived one)
    uint8_t pri_ref_search;
    // True while the tiles are coded for the primary ref candidates; false for the single/final pass. The EC write
    // path must not consume the per-block state (palette buffers, avg-QP accumulation, partition trees) until then
    bool                            pri_ref_cand_pass;
    struct MdRateEstimationContext* md_rate_est_ctx;
    int8_t                          ref_frame_side[SV1_REF_FRAMES];

    // The TMVP fields are allocated in the pcs instead of directly in the AV2_COMMON
    // struct because the av2_cm is allocated in the ppcs and would require allocation
    // for each ppcs, instead of just each pcs (closed loop lifetime with fewer instances).
    TPL_MV_REF*  tpl_mvs;
    TPL_MV_REF** tpl_mvs_rows;
    int_mv*      id_offset_map[INTER_REFS_PER_FRAME];
    int_mv**     id_offset_map_rows[INTER_REFS_PER_FRAME];
    int_mv*      blk_id_map[3][INTER_REFS_PER_FRAME];
    int_mv**     blk_id_map_rows[3][INTER_REFS_PER_FRAME];
    int          tpl_mvs_mem_size_row;
    int          tpl_mvs_mem_size_col;

    // Put it here for deinit, don't need to go pcs->ppcs->av1_cm which may already be released
    uint16_t tile_row_count;
    uint16_t tile_column_count;
    uint16_t sb_total_count;
    // Total SB count at allocation (fixed; used for memory alloc/dealloc while sb_total_count changes under frame resize)
    uint16_t sb_total_count_unscaled;

    PictureBufferDesc* temp_lf_recon_pic;
    PictureBufferDesc* temp_lf_recon_pic_16bit;

    Sv1RestorationInfo rst_info[MAX_PLANES];
    // rst_end_stripe[i] is one more than the index of the bottom stripe
    // for tile row i.
    int32_t  rst_end_stripe[MAX_TILE_ROWS];
    uint8_t  ref_intra_percentage;
    uint8_t  ref_skip_percentage;
    uint16_t ref_far_usage; // mean far_usage of the references of the picture; 0 when none is known
    int16_t  ref_hp_percentage;
    uint64_t avg_me_clpx;
    uint64_t min_me_clpx;
    uint64_t max_me_clpx;
    // use approximate rate for inter cost (set at pic-level b/c some pic-level initializations will
    // be removed)
    // 0: off, 1: on, 2: on (more aggressive)
    uint8_t approx_inter_rate;
    uint8_t skip_intra;

    // scaled input picture is only used in loop restoration for recon size is
    // different with input frame when reference scaling is enabled
    PictureBufferDesc* scaled_input_pic;
    // lossless[s] is true if segment 's' is coded losslessly.
    bool lossless[MAX_SEGMENTS];
    bool mimic_only_tx_4x4;
    // Deblock-aware NONE cost in the partition search (avm enable_deblock_for_partition_search)
    uint8_t md_dlk_rd;
} PictureControlSet;

typedef struct TileGroupInfo {
    uint16_t tile_group_sb_start_x;
    uint16_t tile_group_sb_start_y;
    uint16_t tile_group_sb_end_x;
    uint16_t tile_group_sb_end_y;
    uint16_t tile_group_width_in_sb;
    uint16_t tile_group_height_in_sb;

    uint16_t tile_group_tile_start_x;
    uint16_t tile_group_tile_start_y;
    uint16_t tile_group_tile_end_x;
    uint16_t tile_group_tile_end_y;
} TileGroupInfo;

typedef enum MeBlockIdx {
    // Square partitions from 64x64 -> 8x8 [85 partitions]
    ME_BLOCK_64x64    = 0,
    ME_BLOCK_32x32_0  = 1,
    ME_BLOCK_32x32_1  = 2,
    ME_BLOCK_32x32_2  = 3,
    ME_BLOCK_32x32_3  = 4,
    ME_BLOCK_16x16_0  = 5,
    ME_BLOCK_16x16_1  = 6,
    ME_BLOCK_16x16_2  = 7,
    ME_BLOCK_16x16_3  = 8,
    ME_BLOCK_16x16_4  = 9,
    ME_BLOCK_16x16_5  = 10,
    ME_BLOCK_16x16_6  = 11,
    ME_BLOCK_16x16_7  = 12,
    ME_BLOCK_16x16_8  = 13,
    ME_BLOCK_16x16_9  = 14,
    ME_BLOCK_16x16_10 = 15,
    ME_BLOCK_16x16_11 = 16,
    ME_BLOCK_16x16_12 = 17,
    ME_BLOCK_16x16_13 = 18,
    ME_BLOCK_16x16_14 = 19,
    ME_BLOCK_16x16_15 = 20,
    ME_BLOCK_8x8_0    = 21,
    ME_BLOCK_8x8_1    = 22,
    ME_BLOCK_8x8_2    = 23,
    ME_BLOCK_8x8_3    = 24,
    ME_BLOCK_8x8_4    = 25,
    ME_BLOCK_8x8_5    = 26,
    ME_BLOCK_8x8_6    = 27,
    ME_BLOCK_8x8_7    = 28,
    ME_BLOCK_8x8_8    = 29,
    ME_BLOCK_8x8_9    = 30,
    ME_BLOCK_8x8_10   = 31,
    ME_BLOCK_8x8_11   = 32,
    ME_BLOCK_8x8_12   = 33,
    ME_BLOCK_8x8_13   = 34,
    ME_BLOCK_8x8_14   = 35,
    ME_BLOCK_8x8_15   = 36,
    ME_BLOCK_8x8_16   = 37,
    ME_BLOCK_8x8_17   = 38,
    ME_BLOCK_8x8_18   = 39,
    ME_BLOCK_8x8_19   = 40,
    ME_BLOCK_8x8_20   = 41,
    ME_BLOCK_8x8_21   = 42,
    ME_BLOCK_8x8_22   = 43,
    ME_BLOCK_8x8_23   = 44,
    ME_BLOCK_8x8_24   = 45,
    ME_BLOCK_8x8_25   = 46,
    ME_BLOCK_8x8_26   = 47,
    ME_BLOCK_8x8_27   = 48,
    ME_BLOCK_8x8_28   = 49,
    ME_BLOCK_8x8_29   = 50,
    ME_BLOCK_8x8_30   = 51,
    ME_BLOCK_8x8_31   = 52,
    ME_BLOCK_8x8_32   = 53,
    ME_BLOCK_8x8_33   = 54,
    ME_BLOCK_8x8_34   = 55,
    ME_BLOCK_8x8_35   = 56,
    ME_BLOCK_8x8_36   = 57,
    ME_BLOCK_8x8_37   = 58,
    ME_BLOCK_8x8_38   = 59,
    ME_BLOCK_8x8_39   = 60,
    ME_BLOCK_8x8_40   = 61,
    ME_BLOCK_8x8_41   = 62,
    ME_BLOCK_8x8_42   = 63,
    ME_BLOCK_8x8_43   = 64,
    ME_BLOCK_8x8_44   = 65,
    ME_BLOCK_8x8_45   = 66,
    ME_BLOCK_8x8_46   = 67,
    ME_BLOCK_8x8_47   = 68,
    ME_BLOCK_8x8_48   = 69,
    ME_BLOCK_8x8_49   = 70,
    ME_BLOCK_8x8_50   = 71,
    ME_BLOCK_8x8_51   = 72,
    ME_BLOCK_8x8_52   = 73,
    ME_BLOCK_8x8_53   = 74,
    ME_BLOCK_8x8_54   = 75,
    ME_BLOCK_8x8_55   = 76,
    ME_BLOCK_8x8_56   = 77,
    ME_BLOCK_8x8_57   = 78,
    ME_BLOCK_8x8_58   = 79,
    ME_BLOCK_8x8_59   = 80,
    ME_BLOCK_8x8_60   = 81,
    ME_BLOCK_8x8_61   = 82,
    ME_BLOCK_8x8_62   = 83,
    ME_BLOCK_8x8_63   = 84,
    ME_BLOCK_COUNT    = ME_BLOCK_8x8_63 + 1, // +1 b/c max count, not an index
    // number of square PUs from 64x64 to 16x16
    ME_BLOCK_COUNT_NO_8X8 = ME_BLOCK_16x16_15 + 1, // +1 b/c max count, not an index
    // number of square PUs for 64x64 and 32x32 block sizes
    ME_BLOCK_COUNT_NO_16X16 = ME_BLOCK_32x32_3 + 1 // +1 b/c max count, not an index
} MeBlockIdx;

// Number of ME blocks per 64x64 for the enabled ME block sizes (8x8 is only used with 16x16)
static INLINE uint8_t svt_aom_get_me_block_count(bool enable_me_16x16, bool enable_me_8x8) {
    return !enable_me_16x16 ? ME_BLOCK_COUNT_NO_16X16 : !enable_me_8x8 ? ME_BLOCK_COUNT_NO_8X8 : ME_BLOCK_COUNT;
}

// MV of an ME candidate without a result (reference not searched or pruned): no ME MV reaches -32768, as the MVs
// are fullpel and bounded by the search area
#define ME_CAND_INVALID_MV 0x80008000u

typedef struct MeCandidate {
    // ME MVs are stored in fullpel precision; ME_CAND_INVALID_MV when the candidate has no result
    Mv mv;
} MeCandidate;

static INLINE bool svt_aom_me_cand_valid(const MeCandidate* cand) {
    return cand->mv.as_int != ME_CAND_INVALID_MV;
}

typedef struct MotionEstimationData {
    Dctor         dctor;
    MeCandidate** me_results; // [b64_idx][pu_idx * max_refs]
    uint16_t      b64_total_count;
    uint16_t      init_b64_total_count;
    uint8_t       max_cand; // total max me candidates given the active references
    TplDepFrame   tpl_frame; // TPL stats grid (synthesizer block size)

    TplSrcStats* tpl_src_stats_buffer; // tpl src based stats

    int32_t base_rdmult;
    double* tpl_beta;
    double* tpl_rdmult_scaling_factors;
    double* tpl_sb_rdmult_scaling_factors;
    double* ssim_rdmult_scaling_factors;
} MotionEstimationData;

typedef struct TplControls {
    uint8_t         enable; // 0: TPL OFF; 1: TPL ON
    uint8_t         compute_rate; // 1: use rate 1: no rate
    uint8_t         disable_intra_pred_nref; // 0:OFF 1:ON - Disable intra prediction in NREF
    PREDICTION_MODE intra_mode_end; // The MAX intra mode to be tested in TPL
    // Intra search neighbours: 0: source; 1: TPL reconstruction
    uint8_t intra_use_recon_neighbours;
    // Use SAD as a distortion metric when searching the best mode (based on src pic). If false, will use SATD
    uint8_t use_sad_in_src_search;
    int8_t  reduced_tpl_group;
    double  r0_adjust_factor;
    // 0: use 16x16 block(s), 1: use 32x32 block(s), 2: use 64x64 block(s)  (for incomplete 64x64,
    // dispenser_search_level is set to 0)
    uint8_t dispenser_search_level;
    // syntheszier block size, support 8x8 and 16x16 for now. NOTE: this field must be modified
    // inside the get_ function, as it is linked to memory allocation at init time
    uint8_t synth_blk_size;
    // max subpel depth to search for TPL; FULL_PEL corresponds to subpel off in TPL, EIGHTH_PEL is
    // the max precision for TPL subpel
    SUBPEL_FORCE_STOP
    subpel_depth;
    // Sub-pel search filter: USE_2_TAPS, USE_4_TAPS, USE_8_TAPS
    uint8_t subpel_search_type;
    // Max number of search start points per reference: the PA-ME MV, then the above and left TPL MVs (1..3)
    uint8_t max_mv_starts;
    // Specifies the subpel accuracy for diagonal position(s)
} TplControls;

typedef struct {
    uint8_t   tpl_temporal_layer_index;
    SliceType tpl_slice_type;
    uint64_t  tpl_decode_order;
    bool      ref_in_slide_window[INTER_REFS_PER_FRAME];
    // tpl group index of all ref pictures; -1 if the reference is not in the TPL group (aka sliding
    // window)
    int32_t ref_tpl_group_idx[INTER_REFS_PER_FRAME];
    // TPL base picture
    struct PictureParentControlSet* base_pcs;
    bool                            is_ref;
    DownScaledBufDescPtrArray       tpl_ref_ds_ptr_array[INTER_REFS_PER_FRAME];
} TPLData;

typedef enum CorrespondenceMethod {
    MV_64x64 = 0,
    MV_32x32 = 1,
    MV_16x16 = 2,
    MV_8x8   = 3,
    CORNERS  = 4
} CorrespondenceMethod;

typedef struct GmControls {
    // 0: disable GM, 1: Enable GM
    bool enabled;
    // max number of ref frames to do GM search for. Kept at 2 b/c enabling for more references increases
    // signalling overhead for diminishing returns. If 1, then GLOBAL_GLOBAL won't be used. Libavm does the same.
    int max_ref_frames;
    // GM supports three models: TRANSLATION, ROTZOOM, AFFINE. Set the start and end models to be searched
    // Set the starting model to be searched for GM (TRANSLATION, ROTZOOM, AFFINE)
    uint8_t search_start_model;
    // Set the end model to be searched for GM (TRANSLATION, ROTZOOM, AFFINE)
    uint8_t search_end_model;
    // 0: Do not bypass GM search based on the uniformity of motion estimation MVs. 1 : Enable bypass of GM search on ME MVs
    uint8_t bypass_based_on_me;
    // The number of refinement steps to use in the GM params refinement
    uint8_t params_refinement_steps;
    // GM_FULL: Use full resolution pic in GM search;
    // GM_DOWN: GM search on downsampled picture with a downsampling factor of 2 in each dimension;
    // GM_DOWN16: GM search on downsampled picture with a downsampling factor of 4 in each dimension;
    // GM_ADAPT_0: Downsampling is done adaptively (GM_FULL or GM_DOWN) based on the average ME distortion.
    // GM_ADAPT_1: Downsampling is done adaptively (GM_DOWN or GM_DOWN16) based on the average ME distortion and the picture variance.
    uint8_t downsample_level;
    //use a fraction of corner points for computing correspondences for RANSAC in detection. 1:1/4   2:2/4   3:3/4   4:all
    uint8_t corners;
    //skip global motion refinement using a chess pattern to skip blocks
    uint8_t chess_rfn;
    //change the window size for correlation calculations. must be odd. N: NxN window size goes from 1 to 15
    uint8_t match_sz;
    //enable Pre-processor for GM
    bool pp_enabled;
    // 0: off, 1: enable early exit from parameter refinement
    uint8_t rfn_early_exit;
    // 0: Generate correspondence points using corners; 1: Generate correspondence points using ME MVs
    // When using level 1, corners and match_sz signals will not be used, and pp_enabled must be 0
    CorrespondenceMethod correspondence_method;
} GmControls;

typedef struct CdefSearchControls {
    uint8_t enabled;
    // CDEF search method (a CDEF_PICK_METHOD value); CDEF_FULL_SEARCH for now. The search
    // enumerates the strengths internally.
    uint8_t cdef_pick_method;
    // Flag to indicate the use of reference frames' filter strengths.
    int8_t use_reference_cdef_fs;
    // Predicted filter strength pair index for the luma component based on reference picture filter
    // strength pairs.
    int8_t pred_y_f;
    // Predicted filter strength pair index for the chroma component based on reference picture
    // filter strength pairs.
    int8_t pred_uv_f;
    // Shut CDEF at the picture level based on the skip area of the nearest reference frames.
    uint8_t use_skip_detector;
    // Enable QP-based CDEF strength prediction (bypass strength search)
    bool use_qp_strength;
    // Strength indices to search for luma [0] and chroma [1], one bit per index of the search method. 0 = search all
    uint16_t cand_mask[2];
    // Inter pictures search only no filtering plus the strengths picked by the two nearest references
    bool ref_strength_cands;
    // 1: search only the strengths with secondary strength 0 (when no reference candidates are used); 0: off
    bool sec0_only;
    // 1: highest layer inter pictures search only no filtering + the best strength of each nearest reference (shared
    // by luma and chroma); CDEF off if the references picked no filtering; 0: off
    bool best_ref_fs;
} CdefSearchControls;

typedef struct CdefReconControls {
    // Threshold used to disable based on ME distortion, there are five levels of thresholds [0..4], 0 = off
    uint8_t zero_filter_strength_lvl;
} CdefReconControls;

typedef struct DlfCtrls {
    uint8_t enabled; // if true, run the AV2 (AVM) picture-level DLF search + apply for this frame
    uint8_t early_exit_convergence; // stop the offset search at the n-th convergence point (0: off)
    bool    fast_search; // luma: one offset for both edge directions only; chroma: one search pass
    bool    pick_from_q; // no search: offsets 0, strength derived from q
} DlfCtrls;

typedef struct IntrabcCtrls {
    // Enable intraBC search
    bool enabled;
    // Maximum block size allowed for hash search; 0 = disables hash, Higher = more blocks use the hash
    uint8_t max_block_size_hash;
    // Minimum block size allowed for hash search; 4 = 4x4, Higher = fewer blocks use the hash
    uint8_t min_block_size_hash;
    // After a hash hit: 0 = stop; 1 = also NSTEP/mesh, keep the cheaper by search cost; 2 = also NSTEP/mesh, keep both
    uint8_t hash_hit_search;
    // Full-pel search: 1 = NSTEP (the mesh search below runs only after NSTEP); 0 = the frame's MV search method
    bool use_nstep;
    // Maximum width of a 4-row block (h = 4) allowed for mesh search; 0 = none, 32 = all, Higher = slower
    uint8_t mesh_max_w_h4;
    // Maximum height of a 4-column block (w = 4) allowed for mesh search; 0 = none, 32 = all, Higher = slower
    uint8_t mesh_max_h_w4;
    // NSTEP variance threshold to trigger the mesh search; 0 = always, Higher = faster
    uint64_t exhaustive_mesh_thresh;
    // Skip the mesh search if NSTEP moved the vector by <= this many full pixels; 0 = never skip, Higher = faster
    int32_t mesh_search_mv_diff_threshold;
    // Mesh search stages {range, interval}, coarse to fine, stop at the first interval 1; larger range = slower
    MeshPattern mesh_patterns[AV1_MAX_MESH_STEP];
    // Searched BVs sent to MD, ranked by search cost: 0 = all, 1/2/3 = best 3/2/1, Higher = faster
    uint8_t search_cands_level;
    // Morph copies of the IBC candidates: 0 = all, 1 = best 2 searched + DRL-only, 2 = best 1 + DRL-only,
    // 3 = DRL-only, 4 = DRL-only index 0-1, 5 = none, Higher = faster
    uint8_t morph_cands_level;
    // Skip the inter-frame IBC search when the block's best ME/PME dist/pixel is below this; 0 = no skip; Higher = faster
    uint16_t inter_skip_dist_th;
} IntrabcCtrls;

typedef struct PaletteCtrls {
    uint8_t enabled;
    uint8_t dominant_color_step;
    uint8_t kmean_color_step;
    bool    coarse_sweep;
} PaletteCtrls;

/*!
 * \brief The structure of Cyclic_Refresh.
 * \ingroup cyclic_refresh
 */
typedef struct CyclicRefresh {
    /*!
     * Percentage of blocks per frame that are targeted as candidates
     * for cyclic refresh.
     */
    int percent_refresh;
    /*!
     * Maximum q-delta as percentage of base q.
     */
    int max_qdelta_perc;
    /*!
     *Superblock starting index for cycling through the frame.
     */
    uint32_t sb_start;
    /*!
     *Superblock end index for cycling through the frame.
     */
    uint32_t sb_end;
    /*!
     * Rate target ratio to set q delta.
     */
    double rate_ratio_qdelta;

    int apply_cyclic_refresh;
    /*!
     * Boost factor for rate target ratio, for segment 2.
     */
    int rate_boost_fac;
    int qindex_delta[3];
    /*!
    * Actual number of SB(s) that were applied delta-q,
    * for segment 1.
    */
    int actual_num_seg1_sbs;
    /*!
    * Actual number of SB(s) that were applied delta-q,
    * for segment 2.
     */
    int actual_num_seg2_sbs;

} CyclicRefresh;

// struct stores the metrics used by the dynamic gop detector
typedef struct DGDetectorMetrics {
    uint64_t tot_dist;
    uint32_t tot_cplx;
    uint32_t tot_active;
    int      sum_in_vectors;
    uint16_t seg_completed; // number of dynamic gop detector segments completed
} DGDetectorMetrics;

// struct stores the control structure for the DG segments
typedef struct DGDetectorSeg {
    Dctor dctor;
    // 2nd picture used by the dynamic gop detector in order to determine whether to split the GoP
    struct PictureParentControlSet* ref_pic;
    struct DGDetectorMetrics        metrics;
    // semaphore that indicates whether all of the segments of the dynamic gop detector are finished
    Handle frame_done_sem;
    // ensures that only one dynamic gop detector segment is modifying the dg detector metrics at any time
    Handle metrics_mutex;
} DGDetectorSeg;

// CHKN
//  Add the concept of PictureParentControlSet which is a subset of the old PictureControlSet.
//  It actually holds only high level Picture based control data:(GOP management,when to start a
//  picture, when to release the PCS, ....). The regular PictureControlSet(Child) will be dedicated
//  to store SB based encoding results and information. Parent is created before the Child, and
//  continue to live more. Child PCS only lives the exact time needed to encode the picture: from ME
//  to EC/ALF.
typedef struct PictureParentControlSet {
    Dctor          dctor;
    ObjectWrapper* input_pic_wrapper;
    // when overlay: y8b buffer is not used, should set to NULL.
    ObjectWrapper*     y8b_wrapper;
    ObjectWrapper*     ref_pic_wrapper;
    ObjectWrapper*     pa_ref_pic_wrapper;
    PictureBufferDesc* enhanced_pic;
    PictureBufferDesc* enhanced_downscaled_pic;
    PictureBufferDesc* enhanced_unscaled_pic;
    // if 422/444 input, down sample to 420 for MD
    PictureBufferDesc*         chroma_downsampled_pic;
    bool                       is_chroma_downsampled_picture_ptr_owner;
    PredictionStructure*       pred_struct_ptr; // need to check
    struct SequenceControlSet* scs;
    ObjectWrapper*             scs_wrapper;
    ObjectWrapper*             p_pcs_wrapper_ptr;
    ObjectWrapper*             previous_picture_control_set_wrapper_ptr;
    ObjectWrapper*             output_stream_wrapper_ptr;
    Av1Common*                 av1_cm;
    AV2_COMMON*                av2_cm;
    WnFilterCtrls              wn_filter_ctrls;
    CcsoCtrls                  ccso_ctrls;
    GdfCtrls                   gdf_ctrls;

    uint8_t hbd_md;

    SvtBufferHeaderType* input_ptr; // input picture buffer
    uint8_t              log2_tile_rows;
    uint8_t              log2_tile_cols;
    uint8_t              log2_sb_size;
    TileGroupInfo*       tile_group_info;
    uint8_t              tile_group_cols;
    uint8_t              tile_group_rows;

    bool      idr_flag;
    bool      cra_flag;
    bool      scene_change_flag;
    int8_t    transition_present; // -1: not computed
    bool      end_of_sequence_flag;
    uint32_t  tot_qindex;
    uint32_t  valid_qindex_area;
    uint8_t   avg_qp;
    uint64_t  picture_number;
    uint8_t   view_id; // view of the picture (0 with one view); the views of a time instant share picture_number
    uint32_t  cur_order_hint;
    int       ref_order_hint[INTER_REFS_PER_FRAME];
    SliceType slice_type;
    uint8_t   pred_struct_index;
    uint8_t   temporal_layer_index;
    uint64_t  decode_order;
    // TIP-first: decode order of the previous picture of the same temporal layer; -1 for the first one
    int64_t tip_first_prev_decode_order;
    // TIP-first: an intra-only frame was coded since that picture, so the picture starts from an empty state
    bool     tip_first_reset;
    int64_t  tip_first_parent_decode_order;
    bool     tip_first_parent_taken;
    bool     tip_first_parent_tip;
    int64_t  tip_first_wait_child_decode_order;
    uint64_t temporal_unit_decode_order; // decode order of the time instant of the picture (decode_order with one view)

    bool similar_brightness_refs; //whether closest references have similar brightness

    //avg luma intensity of the picture  256: invalid value  0..255 valid value
    uint64_t avg_luma;

    // Each picture can release up to REF_FRAMES references from the DPB (REF_FRAMES is the max number of entries in
    // the DPB). Each frame may also release itself at EOS, which is only done in the encoder to
    // satisfy CI unit tests for MacOS.
    uint64_t released_pics[REF_FRAMES + 1];
    uint8_t  released_pics_count;
    bool     is_ref;
    bool     multiview_iv_ref; // in the DPB only for inter-view prediction (multi-view), see svt_aom_pic_is_ref()
    bool     is_highest_layer;
    // status of PA reference 0: Not release; 1: Released
    uint8_t reference_released;

    MV_REFERENCE_FRAME av2_ref_frame_type_arr[MODE_CTX_REF_FRAMES];
    int                av2_tot_ref_frame_types;

    // Rate Control
    uint64_t                                total_num_bits;
    uint16_t                                b64_total_count;
    bool                                    end_of_sequence_region;
    int                                     frames_in_sw; // used for Look ahead
    struct RateControlIntervalParamContext* rate_control_param_ptr;
    bool                                    qp_on_the_fly;
    uint64_t                                last_idr_picture;
    uint64_t                                start_time_seconds;
    uint64_t                                start_time_u_seconds;
    bool                                    compute_psnr;
    bool                                    compute_ssim;
    uint64_t                                luma_sse;
    uint64_t                                cr_sse;
    uint64_t                                cb_sse;
    double                                  luma_ssim;
    double                                  cr_ssim;
    double                                  cb_ssim;
    // Pointer array for down scaled pictures
    ObjectWrapper*            downscaled_pic_wrapper;
    DownScaledBufDescPtrArray ds_pics;

    TPLData        tpl_data;
    ObjectWrapper* ref_y8b_array[INTER_REFS_PER_FRAME];
    // Pre Analysis
    ObjectWrapper* ref_pa_pic_ptr_array[INTER_REFS_PER_FRAME];
    uint64_t       ref_pic_poc_array[INTER_REFS_PER_FRAME];
    uint16_t**     variance;
    uint32_t       pre_assignment_buffer_count;
    uint16_t       pic_avg_variance;

    uint32_t*** picture_histogram;
    uint64_t    average_intensity_per_region[MAX_NUMBER_OF_REGIONS_IN_WIDTH][MAX_NUMBER_OF_REGIONS_IN_HEIGHT];
    // Segments
    uint16_t me_segments_total_count;
    uint8_t  me_segments_column_count;
    uint8_t  me_segments_row_count;
    uint16_t me_segments_completion_count;

    PictureBufferDesc* non_tf_input;
    // Motion Estimation Results
    uint8_t   max_number_of_pus_per_sb;
    uint32_t* rc_me_distortion;
    uint8_t*  rc_me_allow_gm;

    uint32_t* me_8x8_cost_variance;
    uint32_t* me_64x64_distortion;
    uint32_t* me_32x32_distortion;
    uint32_t* me_16x16_distortion;
    uint32_t* me_8x8_distortion;
    uint16_t  me_processed_b64_count;
    Handle    me_processed_b64_mutex;
    double    ts_duration;
    double    r0;
    int       avm_gfu_boost;
    // track pictures that are processd in two different TPL groups
    uint8_t tpl_src_data_ready;
    bool    blk_lambda_tuning;
    // Dynamic GOP
    PredStructure pred_structure;
    uint8_t       hierarchical_levels;
    bool          init_pred_struct_position_flag;
    int8_t        hierarchical_layers_diff;
    // HME Flags
    bool enable_hme_flag;
    bool enable_hme_level0_flag;
    bool enable_hme_level1_flag;
    bool enable_hme_level2_flag;

    // HME Flags form Temporal Filtering
    bool tf_enable_hme_flag;
    bool tf_enable_hme_level0_flag;
    bool tf_enable_hme_level1_flag;
    bool tf_enable_hme_level2_flag;

    // MD
    EncMode enc_mode;
    // Multi-modes signal(s)
    DlfCtrls dlf_ctrls;
    uint8_t  intra_pred_mode;
    //**********************************************************************************************************//
    Av1RpsNode av1_ref_signal;
    // Decode order, picture number and view of each DPB slot before the refresh
    uint64_t dpb_decode_order[REF_FRAMES];
    uint64_t dpb_picture_number[REF_FRAMES];
    uint8_t  dpb_view[REF_FRAMES];
    // Whether each DPB slot holds a frame before the refresh: a key frame or S-frame that refreshes several slots is
    // stored in the first one only and empties the others (as the decoder does)
    bool dpb_ref_valid[REF_FRAMES];
    // Ref index before (index) and after (value) the implicit ref reordering
    uint8_t ref_order_remap[INTER_REFS_PER_FRAME];
    bool    has_show_existing;
    /* maps fb_idx to reference slot */
    int32_t ref_frame_map[SV1_REF_FRAMES];
    // index of picture in the mg
    uint32_t pic_idx_in_mg;

    /* profile settings */
#if CONFIG_ENTROPY_STATS
    int32_t coef_cdf_category;
#endif

    // Global quant matrix tables
    int32_t min_qmlevel;
    int32_t max_qmlevel;
    int32_t min_chroma_qmlevel;
    int32_t max_chroma_qmlevel;
    // Encoder
    uint64_t frame_offset;
    int32_t  monochrome;

    PictureControlSet* child_pcs;
    EncDecSet*         enc_dec_ptr;
    Macroblock*        av1x;
    int8_t             cdef_level;
    bool               enable_restoration; // true if restoration filtering is enabled for the current frame

    uint8_t palette_level;

    // Multi-Pass PD level for this picture. When MULTI_PASS_PD_ON, mode decision runs PD_PASS_0
    // (square-only, weak tools) before PD_PASS_1 and PD_PASS_1 may be restricted to PD_PASS_0's
    // partitioning decision. Defaults to MULTI_PASS_PD_OFF for every preset.
    MultiPassPdLevel multi_pass_pd_level;

    uint8_t      sc_class1;
    uint8_t      sc_class2; // Secondary screen content class (experimental, not used yet)
    SkipModeInfo skip_mode_info;

    uint64_t picture_number_alt; // The picture number overlay includes all the overlay frames

    uint8_t is_alt_ref;

    uint8_t is_overlay;

    struct PictureParentControlSet* overlay_ppcs_ptr;

    // Multi-view links, set by picture decision for the pictures of a multi-view time instant. A dependent picture
    // (view > 0) points to the view-0 picture of its time instant: picture decision takes one live count on that
    // picture's wrapper (p_pcs_wrapper_ptr) per dependent picture, and the dependent's rate control input releases it
    // once it has taken the q-index. A view-0 picture points to the dependent pictures of its time instant (views
    // 1..N-1).
    struct PictureParentControlSet* multiview_base_ppcs;
    struct PictureParentControlSet* multiview_dep[SVT_AV2_MAX_NUM_VIEWS - 1];
    // Dependent picture: the picture manager has started the view-0 picture of its time instant
    bool multiview_base_started;

    struct PictureParentControlSet* alt_ref_ppcs_ptr;
    int32_t                         noise_levels_log1p_fp16[MAX_PLANES];
    int32_t                         pic_decision_reorder_queue_idx;
    struct PictureParentControlSet* temp_filt_pcs_list[ALTREF_MAX_NFRAMES];
    // Buffer that can be allocated in TF to store the original source picture in, if
    // it will be needed.
    PictureBufferDesc* saved_src_pic;
    Handle             temp_filt_done_semaphore;
    Handle             temp_filt_mutex;

    uint8_t  temp_filt_prep_done;
    uint16_t temp_filt_seg_acc;
    Handle   tpl_disp_done_semaphore;

    AtomicVarU32 pa_me_done; // set when PA ME is done.
    CondVar      me_ready;

    int16_t     tf_segments_total_count;
    uint8_t     tf_segments_column_count;
    uint8_t     tf_segments_row_count;
    uint8_t     past_altref_nframes;
    uint8_t     future_altref_nframes;
    bool        do_tf;
    FrameHeader frm_hdr;
    uint16_t*   altref_buffer_highbd[3];

    ResolutionRange input_resolution;
    uint16_t        picture_sb_width;
    uint16_t        picture_sb_height;

    // Picture dimensions (resized or not)
    // aligned to be a multiple of 8 pixels
    uint16_t aligned_width;
    uint16_t aligned_height;

    // Picture dimensions (resized or not)
    // --not-- aligned to be a multiple of 8 pixels
    uint16_t frame_width;
    uint16_t frame_height;

    // Picture dimensions (resized)
    // --not-- aligned to be a multiple of 8 pixels
    uint16_t render_width;
    uint16_t render_height;

    bool    frame_resize_enabled;
    uint8_t resize_denom;
    // reference scaling random access event
    SvtRefFrameScale resize_evt;
    bool             rc_reset_flag;

    ObjectWrapper*        me_data_wrapper;
    MotionEstimationData* pa_me_data;
    // stores pcs pictures needed for tpl algorithm
    struct PictureParentControlSet* tpl_group[MAX_TPL_GROUP_SIZE];
    // size of above buffer
    uint32_t tpl_group_size;
    // stores previous, current, future pictures from pd-reord-queue. empty for first I.
    // 1 past + 1 curent  + TF_MAX_BASE_REF_PICS from future
    void* pd_window[2 + TF_MAX_BASE_REF_PICS];
    // stores pcs pictures needed for lad mg based algorithms
    struct PictureParentControlSet* ext_group[MAX_TPL_EXT_GROUP_SIZE];
    // actual size of extended group
    uint32_t ext_group_size;

    int64_t ext_mg_id;
    int64_t ext_mg_size; // same as mg expect for MGops with [LDP-I] which are split into 2
    // a delayed I whose next mini-GOP is a lone delayed I (key frames on adjacent pictures); set by picture decision
    bool               next_mg_is_delayed_intra;
    uint8_t            tpl_valid_pic[MAX_TPL_EXT_GROUP_SIZE];
    uint8_t            used_tpl_frame_num;
    uint8_t            is_not_scaled;
    TfControls         tf_ctrls;
    GmControls         gm_ctrls;
    GM_LEVEL           gm_downsample_level;
    bool               gm_pp_enabled;
    bool               gm_pp_detected; //gm detection enabled at the pre-processing level
    CdefSearchControls cdef_search_ctrls;
    CdefReconControls  cdef_recon_ctrls;
    // RC related variables
    int         q_low;
    int         q_high;
    int         loop_count;
    int         overshoot_seen;
    int         undershoot_seen;
    int         low_cr_seen;
    uint64_t    pcs_total_rate;
    uint8_t     first_pass_done;
    uint8_t     first_frame_in_minigop;
    TplControls tpl_ctrls;
    uint8_t     tpl_is_valid;
    Handle      tpl_disp_mutex;
    // uint32_t         input_type;
    int16_t  enc_dec_segment_row;
    uint16_t tile_group_index;
    uint16_t tpl_disp_coded_sb_count;

    EncDecSegments** tpl_disp_segment_ctrl;
    // the offsets for STATS_BUFFER_CTX
    uint64_t stats_in_end_offset;
    // the offsets for stats_in
    uint64_t stats_in_offset;
    // GF_GROUP parameters store in PCS
    SvtAv2FrameUpdateType update_type;
    int                   layer_depth;
    // RATE_CONTROL parameters store in PCS
    int base_frame_target; // A baseline frame target before adjustment.
    int this_frame_target; // Actual frame target after rc adjustment.
    int projected_frame_size;
    int max_frame_size;
    int top_index;
    int bottom_index;
    // stores gf group (minigop) length
    int gf_interval;
    // thr gf update in RC is due for I, or base frames (except the one after I)or P frames
    int                             gf_update_due;
    uint8_t                         is_new_gf_group;
    struct PictureParentControlSet* gf_group[MAX_TPL_GROUP_SIZE];
    StatStruct                      stat_struct;
    CyclicRefresh                   cyclic_refresh;
    uint16_t                        max_can_count;
    uint8_t                         enable_me_8x8;
    uint8_t                         enable_me_16x16;
    IntrabcCtrls                    intrabc_ctrls;
    PaletteCtrls                    palette_ctrls;

    uint32_t         tf_tot_vert_blks; // total vertical motion blocks in TF
    uint32_t         tf_tot_horz_blks; // total horizontal motion blocks in TF
    int8_t           tf_motion_direction; // motion direction in TF   -1:invalid   0:horz  1:vert
    int32_t          is_noise_level;
    bool             r0_gen;
    bool             r0_qps;
    bool             r0_delta_qp_md;
    bool             r0_delta_qp_quant;
    uint32_t         dpb_order_hint[REF_FRAMES]; // spec 6.8.2. ref_order_hint[]
    DGDetectorSeg*   dg_detector; // dg detector segments control struct
    SvtAv2RoiMapEvt* roi_map_evt;
    uint32_t         filt_to_unfilt_diff;
    // Absolute histogram deviation of the frame to the central TF frame (i.e. sum of absolute deviation of all bins)
    uint32_t tf_ahd_error_to_central;
    // Average absolute histogram deviation of all frames in the TF window to the current (central) frame
    uint32_t tf_avg_ahd_error;
    uint64_t tf_avg_luma;
    bool     tf_active_region_present;
    bool     seq_param_changed;
    uint64_t norm_me_dist;
    uint8_t  tpl_params_ready;
    bool     is_startup_gop;
    uint32_t ahd_error;

    bool    sframe_ref_pruned;
    int8_t  sframe_qp_offset;
    int     vmaf_sharpening_amount;
    int32_t vmaf_max_delta;
} PictureParentControlSet;

/*
 * True if the picture is stored in the DPB, so its reference data (reference object, recon, MFMV vectors, frame
 * context, filtered recon, statistics) must be produced and kept for later pictures. is_ref is instead the picture's
 * role in the single-view prediction structure, which the coding decisions use (the QP of the picture, the tools of
 * mode decision, TPL). multiview_iv_ref marks the multi-view pictures that are stored only for inter-view prediction:
 * they keep is_ref false, so that view 0 is coded as in a single-view encode. With a single view this equals is_ref.
 */
static INLINE bool svt_aom_pic_is_ref(const PictureParentControlSet* p) {
    return p->is_ref || p->multiview_iv_ref;
}

/*
 * Dimensions of the SB whose top-left corner is the luma sample (sb_org_x, sb_org_y). SBs on the
 * right/bottom picture edge are incomplete, so the SB size is clipped against the picture boundary.
 * aligned_width/aligned_height are the encoded picture dimensions, i.e. multiples of 8 luma samples
 * that correspond exactly to av2_cm->mi_params.mi_cols/mi_rows (see set_mb_mi()).
 */
static INLINE uint16_t get_visible_sb_width(const PictureParentControlSet* ppcs, int sb_org_x) {
    return AVMMIN(ppcs->aligned_width - sb_org_x, block_size_wide[ppcs->av2_cm->sb_size]);
}

static INLINE uint16_t get_visible_sb_height(const PictureParentControlSet* ppcs, int sb_org_y) {
    return AVMMIN(ppcs->aligned_height - sb_org_y, block_size_high[ppcs->av2_cm->sb_size]);
}

/*
 * Geometry of the 64x64 block (b64) at raster index b64_index. The b64 grid covers the picture
 * regardless of the SB size, so it is NOT the SB grid; b64s on the right/bottom picture edge are
 * only partly visible, and is_b64_complete() reports whether the full 64x64 is inside the picture.
 */
static INLINE uint16_t get_pic_width_in_b64(const PictureParentControlSet* ppcs) {
    return (uint16_t)((ppcs->aligned_width + BLOCK_SIZE_64 - 1) / BLOCK_SIZE_64);
}

static INLINE uint16_t get_b64_org_x(const PictureParentControlSet* ppcs, int b64_index) {
    return (uint16_t)((b64_index % get_pic_width_in_b64(ppcs)) * BLOCK_SIZE_64);
}

static INLINE uint16_t get_b64_org_y(const PictureParentControlSet* ppcs, int b64_index) {
    return (uint16_t)((b64_index / get_pic_width_in_b64(ppcs)) * BLOCK_SIZE_64);
}

static INLINE bool is_b64_complete(const PictureParentControlSet* ppcs, int b64_index) {
    return get_b64_org_x(ppcs, b64_index) + BLOCK_SIZE_64 <= ppcs->aligned_width &&
        get_b64_org_y(ppcs, b64_index) + BLOCK_SIZE_64 <= ppcs->aligned_height;
}

typedef struct TplDispResults {
    Dctor                    dctor;
    ObjectWrapper*           pcs_wrapper;
    uint32_t                 frame_index;
    uint32_t                 input_type;
    int16_t                  enc_dec_segment_row;
    uint16_t                 tile_group_index;
    PictureParentControlSet* pcs;
    int32_t                  qIndex;

} TplDispResults;

typedef struct PictureControlSetInitData {
    uint16_t       picture_width;
    uint16_t       picture_height;
    uint16_t       border;
    SvtBitDepth    bit_depth;
    SvtColorFormat color_format;
    uint32_t       b64_size;
    // since we still have lot of code assuming 64x64 SB, we add a new paramter supporting
    // both128x128 and 64x64, ultimately the fixed code supporting 64x64 should be upgraded to use
    // 128x128 and sb_size could be removed.
    uint32_t               sb_size;
    uint16_t               sb_total_count;
    uint16_t               enc_dec_segment_col;
    uint16_t               enc_dec_segment_row;
    EncMode                enc_mode;
    SvtAv2EncConfiguration static_config;
    int8_t                 hbd_md;
    uint8_t                mfmv;
    uint8_t                tip_enabled;
    // init value for child pcs
    uint8_t tile_row_count;
    uint8_t tile_column_count;

    // Init value for parent pcs
    // from command line
    uint8_t log2_tile_rows;
    uint8_t log2_tile_cols;
    // in mi unit
    uint8_t log2_sb_size;

    uint16_t   non_m8_pad_w;
    uint16_t   non_m8_pad_h;
    uint8_t    enable_tpl_la;
    uint8_t    tpl_synth_size;
    Av1Common* av1_cm;
    uint8_t    ref_count_used;

    uint8_t aq_mode;
    uint8_t calc_hist;
    uint8_t tpl_lad_mg;
    uint8_t input_resolution;
    uint8_t calculate_variance;
    bool    is_scale;
    bool    rtc_tune;
    uint8_t variance_octile;
    bool    allintra;
    bool    adaptive_film_grain;
    bool    use_flat_ipp;
} PictureControlSetInitData;

/**************************************
 * Extern Function Declarations
 **************************************/

uint32_t svt_aom_get_out_buffer_size(uint32_t picture_width, uint32_t picture_height);

SvtErrorType svt_aom_picture_control_set_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
SvtErrorType svt_aom_recon_coef_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
SvtErrorType svt_aom_picture_parent_control_set_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
SvtErrorType svt_aom_me_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
SvtErrorType ppcs_update_param(PictureParentControlSet* ppcs);
SvtErrorType pcs_update_param(PictureControlSet* pcs, int8_t enc_mode);
SvtErrorType me_update_param(MotionEstimationData* me_data, struct SequenceControlSet* scs);
SvtErrorType recon_coef_update_param(EncDecSet* recon_coef, struct SequenceControlSet* scs);
bool         svt_aom_is_pic_skipped(PictureParentControlSet* pcs);
void svt_aom_get_gm_needed_resolutions(uint8_t ds_lvl, bool* gm_need_full, bool* gm_need_quart, bool* gm_need_sixteen);
BLOCK_SIZE   svt_aom_get_frame_sb_bsize(const struct SequenceControlSet* scs, SliceType slice_type);
void         svt_aom_set_coeff_buffers(PictureControlSet* pcs, uint16_t frame_sb_size, uint32_t sb_cnt);

#ifdef __cplusplus
}
#endif
#endif // pcs_h
