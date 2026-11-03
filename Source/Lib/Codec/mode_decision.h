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

#ifndef mode_decision_h
#define mode_decision_h

#include "definitions.h"
#include "utility.h"
#include "pcs.h"
#include "coding_unit.h"
#include "pic_buffer_desc.h"
#include "pic_operators.h"
#include "neighbor_arrays.h"
#include "object.h"

#ifdef __cplusplus
extern "C" {
#endif

// Create incomplete struct definition for the following function pointer typedefs
struct ModeDecisionContext;
struct PC_TREE;

// Use these macros if you need to access only xd->mi[0]
// Must restore the original pointer
#define SAVE_MI(dst, xd_mi0) dst = xd_mi0
#define SET_MI(xd_mi0, src) xd_mi0 = src
#define RESTORE_MI(xd_mi0, src) xd_mi0 = src

/**************************************
    * Mode Decision Candidate
    **************************************/
typedef struct ModeDecisionCandidate {
    BlockModeInfo      block_mi;
    MB_MODE_INFO       mbmi;
    WarpedMotionParams     wm_params_l0;
    WarpedMotionParams     wm_params_l1;
    TX_TYPE                transform_type[MAX_TXB_COUNT];
    CctxType               cctx_type[MAX_TXB_COUNT_UV];
    TxType             transform_type_uv;

    CandClass cand_class;
    uint8_t   palette_map_idx;
} ModeDecisionCandidate;

#define CAND_TX_TYPE_MAP_SIZE (MAX_SB_SQUARE / (TX_SIZE_W_MIN * TX_SIZE_H_MIN))

/**************************************
    * Mode Decision Candidate Buffer
    **************************************/
typedef struct ModeDecisionCandidateBuffer {
    Dctor dctor;
    // Candidate Ptr
    ModeDecisionCandidate* cand;

    // Video Buffers
    // sb_size x sb_size per plane, shared by all the candidates (ctx->cand_pred_buf16); stride sb_size
    uint16_t*          pred_buf16[3];
    int                pred_stride16;
    PictureBufferDesc* pred;
    PictureBufferDesc* rec_coeff;
    PictureBufferDesc* residual;
    PictureBufferDesc* quant;

    // *Note - We should be able to combine the rec_coeff & recon_ptr pictures (they aren't needed at the same time)
    PictureBufferDesc* recon;

    // Costs
    uint64_t*   fast_cost;
    uint64_t*   full_cost;
    uint64_t*   full_cost_ssim;
    uint64_t    fast_luma_rate;
    uint64_t    fast_chroma_rate;
    uint64_t    total_rate;
    uint64_t    luma_fast_dist;
    uint64_t    full_dist;
    // Entropy context of the top/left 4x4 edges produced by this candidate's encode; propagated to
    // BlkStruct and then into the MD dc_sign_level_coeff neighbor arrays.
    EntropyCtxData ent_ctx;
    // Per-transform-block results of this candidate's encode: eobs in entropy coder order and the
    // 4x4-granular tx type map
    uint16_t eob_per_tx[MAX_PLANES][MAX_TXBS_PER_BLOCK];
    // CAND_TX_TYPE_MAP_SIZE entries, part of the TX output set (ctx->cand_tx_type_maps)
    TX_TYPE* tx_type_map;
    bool     block_has_coeff;
    bool     y_has_coeff;
    bool     u_has_coeff;
    bool     v_has_coeff;
    // Tracks whether the stored SV1_SIMPLE_TRANSLATION luma prediction is valid for reuse.
    bool valid_luma_pred;
    // The luma prediction was built without the optical-flow refinement (ctx->mds_skip_opfl): the first full
    // loop that uses the refinement re-predicts it
    bool pred_without_opfl;
    // Tracks whether cand->mbmi.tx_partition_type holds a TX partition this candidate was encoded
    // with in a previous MD stage, so a later stage can reuse it instead of searching.
    bool valid_tx_part;
    // Tracks whether an MD stage before MDS3 encoded this candidate's luma with zero coefficients.
    bool prev_luma_no_coeff;
} ModeDecisionCandidateBuffer;

/**************************************
 * Function Ptrs Definitions
 **************************************/
typedef SvtErrorType (*PredictionFunc)(uint8_t hbd_md, struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                       ModeDecisionCandidateBuffer* cand_bf);

/**************************************
    * Extern Function Declarations
    **************************************/
SvtErrorType svt_aom_mode_decision_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, PictureBufferDesc* pred,
                                                PictureBufferDesc* rec_coeff, PictureBufferDesc* quant,
                                                PictureBufferDesc* residual, PictureBufferDesc* recon,
                                                uint64_t* fast_cost, uint64_t* full_cost, uint64_t* full_cost_ssim_ptr);

SvtErrorType svt_aom_mode_decision_scratch_cand_bf_ctor(ModeDecisionCandidateBuffer* buffer_ptr, uint16_t sb_size,
                                                        SvtBitDepth max_bitdepth);

uint32_t     svt_aom_product_full_mode_decision(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                                ModeDecisionCandidateBuffer** buffer_ptr_array,
                                                uint32_t candidate_total_count, uint32_t* best_candidate_index_array);

void svt_av2_inject_mrl_candidates(PictureControlSet* pcs, struct ModeDecisionContext* ctx, uint32_t base_idx,
                                   uint32_t* cand_total_cnt);
void generate_md_stage_0_cand(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                              const struct PC_TREE* const pc_tree, uint32_t* fast_candidate_total_count);

uint8_t av2_amvd_cwp_weights(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                             const ModeDecisionCandidate* equal_arm, int8_t* weights);

uint32_t svt_aom_get_me_block_offset(const uint32_t org_x, const uint32_t org_y, const BLOCK_SIZE bsize,
                                     const uint8_t enable_me_8x8, const uint8_t enable_me_16x16);
bool     svt_aom_is_me_data_present(uint32_t me_cand_offset, const MeCandidate* me_results, int ref);

bool svt_aom_has_exact_me_block(uint32_t org_x, uint32_t org_y, BLOCK_SIZE bsize, uint8_t enable_me_8x8,
                                uint8_t enable_me_16x16);

void svt_aom_set_blk_cctx_type(MACROBLOCKD* xd, int row_offset, int col_offset, CctxType cctx_type);
void svt_aom_get_blk_cctx_types(const MACROBLOCKD* xd, CctxType cctx_types[MAX_TXB_COUNT_UV]);
void svt_aom_set_blk_cctx_types(MACROBLOCKD* xd, int row_offset, int col_offset,
                                const CctxType cctx_types[MAX_TXB_COUNT_UV]);

int svt_aom_get_intra_max_dim(uint8_t intra_max_size_level);

// Inherited MV, up to 16 spatial PA seeds, and zero MV. MVs are in 1/8-pel units.
#define MAX_MD_ME_SEARCH_MVS 18
uint8_t svt_aom_get_me_search_mvs(const PictureParentControlSet* ppcs, uint32_t org_x, uint32_t org_y, BLOCK_SIZE bsize,
                                  int ref, Mv inherited_mv, Mv mvs[MAX_MD_ME_SEARCH_MVS]);

int get_drl_refmv_count(int max_drl_bits, const MACROBLOCK* const x, const MV_REFERENCE_FRAME* ref_frame,
                        PREDICTION_MODE mode, int ref_idx, int has_second_drl, int use_amvd, int skip_mode);
int av2_choose_best_mvref(const AV2_COMMON* const cm, struct ModeDecisionContext* ctx, MB_MODE_INFO* mbmi);
bool svt_aom_is_warp_delta_winner_cand(struct ModeDecisionContext* ctx, PictureControlSet* pcs,
                                       const MB_MODE_INFO* mbmi);
bool svt_aom_warp_delta_winner_search(PictureControlSet* pcs, struct ModeDecisionContext* ctx,
                                      ModeDecisionCandidate* cand);
/* For intra prediction, the chroma transform type may not follow the luma type.
This function will return the intra chroma TX type to be used, which is based on TX size and chroma mode. */
TxType svt_aom_get_intra_uv_tx_type(UvPredictionMode pred_mode_uv, TxSize tx_size, int32_t reduced_tx_set);
void   svt_aom_set_tuned_blk_lambda(struct ModeDecisionContext* ctx, PictureControlSet* pcs);
void   svt_refinemv_rebuild_subblock_mvs(PictureControlSet* pcs, struct ModeDecisionContext* ctx, BlkStruct* blk_ptr);

typedef SvtErrorType (*SVT_INTRA_4x4_FAST_LUMA_COST_FUNC)(struct ModeDecisionContext* ctx, uint32_t pu_index,
                                                          ModeDecisionCandidateBuffer* cand_bf,
                                                          uint64_t luma_distortion, uint64_t lambda);

typedef SvtErrorType (*SVT_INTRA_4x4_FULL_LUMA_COST_FUNC)(ModeDecisionCandidateBuffer* cand_bf, uint64_t* y_distortion,
                                                          uint64_t lambda, uint64_t* y_coeff_bits,
                                                          uint32_t transform_size);

typedef SvtErrorType (*SVT_FULL_NXN_COST_FUNC)(PictureControlSet* pcs, ModeDecisionCandidateBuffer* cand_bf,
                                               uint32_t qp, uint64_t* y_distortion, uint64_t* cb_distortion,
                                               uint64_t* cr_distortion, uint64_t lambda, uint64_t lambda_chroma,
                                               uint64_t* y_coeff_bits, uint64_t* cb_coeff_bits, uint64_t* cr_coeff_bits,
                                               uint32_t transform_size);
struct CodingLoopContext_s;
/*
      |-------------------------------------------------------------|
      | ref_idx          0            1           2            3    |
      | List0            LAST        LAST2        LAST3        GOLD |
      | List1            BWD         ALT2         ALT               |
      |-------------------------------------------------------------|
    */
#define INVALID_REF 0xF
MvReferenceFrame svt_get_ref_frame_type(uint8_t list, uint8_t ref_idx);
MvReferenceFrame av2_ref_to_av1_ref(MV_REFERENCE_FRAME rf_av2);
int              svt_aom_get_sad_per_bit(int qidx, SvtBitDepth is_hbd);

bool svt_av2_is_lossless_segment(PictureControlSet* pcs, int8_t segment_id);
#ifdef __cplusplus
}
#endif
#endif // mode_decision_h
