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

#include "avm_tx_search.h"

#include <limits.h>

#include "md_process.h"

#include "av2/common/idct.h"
#include "av2/common/pred_common.h"
#include "av2/common/secondary_tx.h"
#include "av2/encoder/encodemb.h"
#include "av2/encoder/encodetxb.h"
#include "av2/encoder/rd.h"
#include "av2/encoder/rdopt_utils.h"
#include "avm_dsp/variance.h"
#include "aom_dsp_rtcd.h"

#define IST_REDUCED_SEARCH_SET_SIZE 4

/* clang-format off */
//---From tx_search.c
// Mapping of index to IST kernel set (for encoder search only)
static const uint8_t ist_intra_stx_mapping[IST_SET_SIZE][IST_SET_SIZE] = {
    {6, 1, 0, 5, 4, 3, 2}, // DC_PRED
    {1, 6, 0, 4, 2, 5, 3}, // V_PRED, H_PRED, SMOOTH_V_PRED， SMOOTH_H_PRED
    {2, 6, 0, 5, 1, 4, 3}, // D45_PRED
    {3, 4, 6, 1, 0, 2, 5}, // D135_PRED
    {4, 1, 3, 6, 0, 5, 2}, // D113_PRED, D157_PRED
    {5, 0, 6, 2, 1, 4, 3}, // D203_PRED, D67_PRED
    {6, 1, 0, 5, 4, 3, 2}, // SMOOTH_PRED
};
static const uint8_t ist_intra_stx_mapping_ADST_ADST[IST_SET_SIZE][IST_REDUCED_SET_SIZE] = {
    {3, 1, 0, 2}, // DC_PRED
    {1, 3, 0, 2}, // V_PRED, H_PRED, SMOOTH_V_PRED， SMOOTH_H_PRED
    {1, 3, 0, 2}, // D45_PRED
    {0, 2, 3, 1}, // D135_PRED
    {2, 1, 0, 3}, // D113_PRED, D157_PRED
    {1, 0, 3, 2}, // D203_PRED, D67_PRED
    {3, 1, 0, 2}, // SMOOTH_PRED
};
/* clang-format on */

// Return 1 if primary FP-quant is guaranteed to produce eob = 0 across the
// IST window, 0 otherwise. Uses an L-infinity scan of the post-primary
// coefficients against the FP quantizer's kill threshold
//   abs(coeff) < min(dequant[0], dequant[1]) >> (4 + log_scale)
// which upper-bounds the per-position quantizer kill rule
// (av2_highbd_quantize_fp_facade in av2_quantize.c).
static INLINE int check_primary_quant_all_zero(const tran_low_t* coeff, const int32_t dequant_QTX[2], int width,
                                               int height, int log_scale) {
    const int     shift   = 4 + log_scale;
    const int32_t deq_min = AVMMIN(dequant_QTX[0], dequant_QTX[1]);
    const int32_t thr     = deq_min >> shift;
    if (thr <= 0) {
        return 0;
    }
    const uint32_t uthr = (uint32_t)thr;
    const int      n    = width * height;
    for (int i = 0; i < n; ++i) {
        const int32_t a = (coeff[i] < 0) ? -coeff[i] : coeff[i];
        if ((uint32_t)a >= uthr) {
            return 0;
        }
    }
    return 1;
}

static int64_t txsearch_dist_px_domain(const AV2_COMMON* const cm, MACROBLOCKD* const xd,
                                       const struct macroblock_plane* const p, const struct macroblockd_plane* const pd,
                                       int plane, int block, int blk_row, int blk_col, TX_SIZE tx_size, TX_TYPE tx_type,
                                       int visible_cols, int visible_rows) {
    const uint16_t    eob        = p->eobs[block];
    const int         bsw        = tx_size_wide[tx_size];
    const int         bsh        = tx_size_high[tx_size];
    const int         src_stride = p->src.stride;
    const int         dst_stride = pd->dst.stride;
    const uint16_t*   src        = &p->src.buf[(blk_row * src_stride + blk_col) << MI_SIZE_LOG2];
    const uint16_t*   dst        = &pd->dst.buf[(blk_row * dst_stride + blk_col) << MI_SIZE_LOG2];
    const tran_low_t* dqcoeff    = p->dqcoeff + BLOCK_OFFSET(block);
    DECLARE_ALIGNED(16, uint16_t, recon[MAX_TX_SQUARE]);
    for (int r = 0; r < bsh; ++r) {
        for (int c = 0; c < bsw; ++c) {
            recon[r * MAX_TX_SIZE + c] = dst[r * dst_stride + c];
        }
    }
    av2_inverse_transform_block(
        xd,
        dqcoeff,
        plane,
        tx_type,
        tx_size,
        recon,
        MAX_TX_SIZE,
        eob,
        replace_adst_by_ddt(cm->seq_params.enable_inter_ddt, cm->features.allow_screen_content_tools, xd),
        cm->features.reduced_tx_set_used);
    int64_t sse = (visible_cols != bsw || visible_rows != bsh)
        ? (int64_t)avm_highbd_sse_odd_size(src, src_stride, recon, MAX_TX_SIZE, visible_cols, visible_rows)
        : svt_aom_highbd_sse(
              (const uint8_t*)src, src_stride, (const uint8_t*)recon, MAX_TX_SIZE, visible_cols, visible_rows);
    if (visible_cols != bsw || visible_rows != bsh) {
        const int     bd_shift = 2 * (xd->bd - 8);
        const int64_t bd_round = bd_shift > 0 ? ((int64_t)1 << (bd_shift - 1)) : 0;
        sse                    = (sse + bd_round) >> bd_shift;
    }
    return 16 * sse;
}

// Returns the number of IST set candidates to evaluate for the current primary tx type.
static int get_ist_max_set_id(bool skip_stx, bool is_inter, int txw, int txh, TX_TYPE primary_tx_type) {
    if (skip_stx || is_inter) {
        return 1;
    }
    assert(primary_tx_type == DCT_DCT || primary_tx_type == ADST_ADST);
    static const int max_set_id_ptx_type[4] = {IST_REDUCED_SEARCH_SET_SIZE, 1, 1, IST_REDUCED_SET_SIZE};
    return (txw < 8 || txh < 8) ? IST_REDUCED_SEARCH_SET_SIZE : max_set_id_ptx_type[primary_tx_type];
}

// Maps a candidate search set index to the actual IST set ID.
static uint8_t get_ist_set_id(int set_idx, bool is_inter, PREDICTION_MODE intra_mode, int txw, int txh,
                              TX_TYPE primary_tx_type) {
    if (is_inter) {
        return (uint8_t)set_idx;
    }
    const int istm = stx_transpose_mapping[AVMMIN(intra_mode, SMOOTH_H_PRED)];
    if (txw < 8 || txh < 8) {
        return ist_intra_stx_mapping[istm][set_idx];
    } else if (primary_tx_type == ADST_ADST) {
        return ist_intra_stx_mapping_ADST_ADST[istm][set_idx];
    } else {
        return ist_intra_stx_mapping[istm][set_idx];
    }
}

// Calculate distortion for a given transform candidate.
static int64_t get_tx_blk_distortion(const AV2_COMMON* const cm, MACROBLOCKD* const xd,
                                     const struct macroblock_plane* const p, const struct macroblockd_plane* const pd,
                                     int plane, int block, int blk_row, int blk_col, TX_SIZE tx_size, TX_TYPE tx_type,
                                     int visible_cols, int visible_rows, int64_t block_sse, uint16_t eob, int max_eob,
                                     int64_t bd_round, int bd_shift, int shift, const tran_low_t* coeff,
                                     const tran_low_t* dqcoeff) {
    if (eob == 0) {
        return block_sse;
    }
    int64_t       tx_dom_dist        = 0;
    int64_t       this_sse           = INT64_MAX;
    int64_t       sse_diff           = INT64_MAX;
    const int64_t high_energy_thresh = (int64_t)128 * 128 * tx_size_2d[tx_size];
    const int     is_high_energy     = (block_sse >= high_energy_thresh);
    if (tx_size == TX_64X64 || is_high_energy) {
        int64_t       ssz;
        const int64_t err = svt_av2_block_error((const TranLow*)coeff, (const TranLow*)dqcoeff, max_eob, &ssz);
        tx_dom_dist       = ((err + bd_round) >> bd_shift) >> shift;
        this_sse          = ((ssz + bd_round) >> bd_shift) >> shift;
        sse_diff          = block_sse - this_sse;
    }
    if (tx_size != TX_64X64 || !is_high_energy || (sse_diff * 2) < this_sse) {
        int64_t dist = txsearch_dist_px_domain(
            cm, xd, p, pd, plane, block, blk_row, blk_col, tx_size, tx_type, visible_cols, visible_rows);
        if (is_high_energy && dist < tx_dom_dist) {
            dist = tx_dom_dist;
        }
        return dist;
    }
    return tx_dom_dist + sse_diff;
}

void search_tx_type(ModeDecisionContext* md_ctx, const AV2_COMMON* const cm, MACROBLOCK* const x, int plane,
                    PLANE_TYPE plane_type, int block, TX_SIZE tx_size, int blk_row, int blk_col, BLOCK_SIZE plane_bsize,
                    const ENTROPY_CONTEXT* a, const ENTROPY_CONTEXT* l, int use_trellis) {
    MACROBLOCKD* const        xd         = &x->e_mbd;
    const MB_MODE_INFO* const mbmi       = xd->mi[0];
    const PREDICTION_MODE     intra_mode = get_intra_mode(mbmi, plane);
    const int                 is_inter   = is_inter_block(mbmi, xd->tree_type);
    xd->enable_ist = md_ctx->mds_do_txt && (is_inter ? cm->seq_params.enable_inter_ist : cm->seq_params.enable_ist) &&
        !mbmi->fsc_mode[xd->tree_type == CHROMA_PART] && !xd->lossless[mbmi->segment_id];
    if (plane != PLANE_TYPE_Y) {
        return;
    }
    if (!md_ctx->mds_do_txt) {
        xd->tx_type_map[blk_row * xd->tx_type_map_stride + blk_col] = DCT_DCT;
        return;
    }

    const TxSetType tx_set_type = av2_get_ext_tx_set_type(
        tx_size, is_inter_block(mbmi, xd->tree_type), is_reduced_tx_set_used(cm, plane_type));
    uint16_t ext_tx_used_flag = av2_ext_tx_used_flag[tx_set_type];
    if (tx_set_type == EXT_TX_SET_LONG_SIDE_64 || tx_set_type == EXT_TX_SET_LONG_SIDE_32) {
        adjust_ext_tx_used_flag(tx_size, tx_set_type, &ext_tx_used_flag);
    }
    const int force_dct = xd->lossless[mbmi->segment_id] ||
        (txsize_sqr_up_map[tx_size] > TX_32X32 && txsize_sqr_map[tx_size] == TX_32X32) || ext_tx_used_flag == 0x0001;
    if (!is_inter) {
        uint16_t mdtx_mask = av2_md_trfm_used_flag[av2_size_class[tx_size]][av2_md_class[intra_mode]];
        ext_tx_used_flag &= mdtx_mask;
        if (cm->features.reduced_tx_set_used == 1) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << ADST_ADST);
        } else if (cm->features.reduced_tx_set_used == 2) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << IDTX);
        } else if (cm->features.reduced_tx_set_used == 3) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << ADST_ADST);
        }
        if (txsize_sqr_up_map[tx_size] == TX_32X32) {
            ext_tx_used_flag |= (1 << IDTX);
        }
        ext_tx_used_flag &= (uint16_t)~(1u << IDTX);
    } else {
        if (cm->features.reduced_tx_set_used == 1) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << IDTX);
        } else if (cm->features.reduced_tx_set_used == 2) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << IDTX);
        } else if (cm->features.reduced_tx_set_used == 3) {
            ext_tx_used_flag &= (1 << DCT_DCT) | (1 << IDTX) | (1 << V_DCT) | (1 << H_DCT);
        }
    }
    if ((tx_set_type == EXT_TX_SET_LONG_SIDE_64 || tx_set_type == EXT_TX_SET_LONG_SIDE_32) &&
        txsize_sqr_map[tx_size] >= TX_8X8) {
        ext_tx_used_flag &= 0xF1FF;
    }
    uint16_t allowed_mask = force_dct ? (uint16_t)((1u << DCT_DCT) & ext_tx_used_flag) : ext_tx_used_flag;
    allowed_mask &= AV2_PRIMARY_TX_ENABLE_MASK;

    struct macroblock_plane* const  p            = &x->plane[plane];
    struct macroblockd_plane* const pd           = &xd->plane[plane];
    const int                       block_offset = BLOCK_OFFSET(block);
    tran_low_t* const               coeff        = p->coeff + block_offset;
    tran_low_t* const               dqcoeff      = p->dqcoeff + block_offset;
    const uint16_t* const           eob          = &p->eobs[block];
    const int                       reduced      = is_reduced_tx_set_used(cm, plane_type);
    const int                       max_eob      = av2_get_max_eob(tx_size);
    const int                       shift        = (MAX_TX_SCALE - av2_get_tx_scale(tx_size)) * 2;
    const int                       bd_shift     = 2 * (xd->bd - 8);
    const int64_t                   bd_round     = bd_shift > 0 ? ((int64_t)1 << (bd_shift - 1)) : 0;
    const uint8_t                   txw          = tx_size_wide[tx_size];
    const uint8_t                   txh          = tx_size_high[tx_size];

    int visible_cols, visible_rows;
    get_visible_dimensions(xd, plane, blk_col, blk_row, txw, txh, cm->width, cm->height, &visible_cols, &visible_rows);
    int64_t block_sse;
    {
        const int       src_stride = p->src.stride;
        const int       dst_stride = pd->dst.stride;
        const uint16_t* src        = &p->src.buf[(blk_row * src_stride + blk_col) << MI_SIZE_LOG2];
        const uint16_t* pred       = &pd->dst.buf[(blk_row * dst_stride + blk_col) << MI_SIZE_LOG2];
        const int64_t   raw        = (visible_cols != txw || visible_rows != txh)
            ? (int64_t)avm_highbd_sse_odd_size(src, src_stride, pred, dst_stride, visible_cols, visible_rows)
            : svt_aom_highbd_sse(
                  (const uint8_t*)src, src_stride, (const uint8_t*)pred, dst_stride, visible_cols, visible_rows);
        block_sse = ((raw + bd_round) >> bd_shift) * 16;
    }

    TXB_CTX txb_ctx;
    get_txb_ctx(plane_bsize, tx_size, plane, a, l, &txb_ctx, 0);

    const int   quant_idx = use_trellis ? AV2_XFORM_QUANT_FP
                                        : (USE_B_QUANT_NO_TRELLIS ? AV2_XFORM_QUANT_B : AV2_XFORM_QUANT_FP);
    QUANT_PARAM quant_param;
    av2_setup_quant(tx_size, use_trellis, quant_idx, 0, &quant_param);

    static const int txk_map[TX_TYPES] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    int64_t          best_rd           = INT64_MAX;
    TX_TYPE          best_tx_type      = DCT_DCT;
    uint16_t         best_eob          = 0;
    int              eob_found         = 0;
    for (int idx = 0; idx < TX_TYPES; ++idx) {
        const TX_TYPE t = (TX_TYPE)txk_map[idx];
        if (!(allowed_mask & (1u << t))) {
            continue;
        }
        if (!av2_ext_tx_used[tx_set_type][t]) {
            continue;
        }
        if (t == IDTX && !is_inter) {
            continue;
        }
        if (tx_set_type == EXT_TX_SET_LONG_SIDE_64 || tx_set_type == EXT_TX_SET_LONG_SIDE_32) {
            if (t == DCT_FLIPADST && get_primary_tx_type(best_tx_type) == DCT_ADST) {
                continue;
            }
            if (t == FLIPADST_DCT && get_primary_tx_type(best_tx_type) == ADST_DCT) {
                continue;
            }
        }

        av2_subtract_txb(x, plane, plane_bsize, blk_col, blk_row, tx_size, cm->width, cm->height, t);

        const bool skip_stx = (t != DCT_DCT && t != ADST_ADST) ||
            (is_inter ? (t != DCT_DCT || txw < 16 || txh < 16) : (intra_mode >= PAETH_PRED)) || eob_found ||
            !xd->enable_ist;
        const int max_set_id = get_ist_max_set_id(skip_stx, is_inter, txw, txh, t);

        bool skip_idx = false;
        for (int set_idx = 0; set_idx < max_set_id; ++set_idx) {
            const uint8_t set_id  = get_ist_set_id(set_idx, is_inter, intra_mode, txw, txh, t);
            const int max_stx = (xd->enable_ist && !eob_found) ? STX_TYPES : 1;
            for (int stx = 0; stx < max_stx; ++stx) {
                if (set_idx && !stx) {
                    continue;
                }
                if (skip_stx && stx) {
                    continue;
                }

                TX_TYPE cand = t;
                set_secondary_tx_type(&cand, (uint8_t)stx);
                const uint16_t stx_set = (t == ADST_ADST && stx) ? (uint16_t)(set_id + IST_SET_SIZE) : set_id;
                set_secondary_tx_set(&cand, stx_set);

                TxfmParam txfm_param;
                av2_setup_xform(cm, x, plane, tx_size, cand, CCTX_NONE, &txfm_param);
                const TX_CLASS tx_class_tcq = tx_type_to_class[t];
                const int      use_tcq_x    = tcq_enable(
                    md_ctx, cm->features.tcq_mode, xd->lossless[mbmi->segment_id], plane, tx_class_tcq);
                const int use_tcq_deadzone_boost = use_tcq_x && quant_param.use_optimize_b &&
                    cm->quant_params.base_qindex < md_ctx->tcq_ctrls.dead_zoning_q_th;

                int quant_zero_pred = 0;
                if (md_ctx->txt_ctrls.prune_ist_stx_zero_eob && plane == PLANE_TYPE_Y && !is_inter && stx == 0 &&
                    xd->enable_ist) {
                    av2_xform(x, plane, block, blk_row, blk_col, plane_bsize, &txfm_param, 0, NULL);
                    const int tr_w      = AVMMIN(tx_size_wide[tx_size], 32);
                    const int tr_h      = AVMMIN(tx_size_high[tx_size], 32);
                    const int log_scale = av2_get_tx_scale(tx_size);
                    if (check_primary_quant_all_zero(coeff, p->dequant_QTX, tr_w, tr_h, log_scale)) {
                        p->eobs[block]  = 0;
                        quant_zero_pred = 1;
                    } else {
                        av2_quant(use_tcq_deadzone_boost, x, plane, block, &txfm_param, &quant_param);
                    }
                } else {
                    av2_xform_quant(use_tcq_deadzone_boost,
                                    cm,
                                    x,
                                    plane,
                                    block,
                                    blk_row,
                                    blk_col,
                                    plane_bsize,
                                    &txfm_param,
                                    &quant_param);
                }

                int rate = 0;
                if (!quant_zero_pred) {
                    if (quant_param.use_optimize_b) {
                        av2_optimize_b(md_ctx, cm, x, plane, block, tx_size, cand, CCTX_NONE, &txb_ctx, &rate);
                    } else {
                        rate = av2_cost_coeffs_txb(cm, x, plane, block, tx_size, cand, CCTX_NONE, &txb_ctx, reduced);
                    }
                }

                if (plane == PLANE_TYPE_Y && !is_inter &&
                    (*eob == 1 || (md_ctx->txt_ctrls.prune_ist_stx_zero_eob && *eob == 0))) {
                    if (t == DCT_DCT && stx == 0) {
                        eob_found = 1;
                    }
                    const int kill = (*eob == 1) ? (t != DCT_DCT || stx != 0) : (stx > 0);
                    if (kill) {
                        continue;
                    }
                }
                if (*eob <= 3 && plane == PLANE_TYPE_Y && is_inter && stx) {
                    continue;
                }

                if (RDCOST(x->rdmult, rate, 0) > best_rd) {
                    continue;
                }

                const int64_t dist = get_tx_blk_distortion(cm,
                                                           xd,
                                                           p,
                                                           pd,
                                                           plane,
                                                           block,
                                                           blk_row,
                                                           blk_col,
                                                           tx_size,
                                                           cand,
                                                           visible_cols,
                                                           visible_rows,
                                                           block_sse,
                                                           *eob,
                                                           max_eob,
                                                           bd_round,
                                                           bd_shift,
                                                           shift,
                                                           coeff,
                                                           dqcoeff);

                const int64_t rd = RDCOST(x->rdmult, rate, dist);
                if (rd < best_rd) {
                    best_rd      = rd;
                    best_tx_type = cand;
                    best_eob     = *eob;
                }

                // Terminate transform type search if the block has been quantized to
                // all zero.
                if (md_ctx->txt_ctrls.skip_tx_search && !best_eob &&
                    (!md_ctx->txt_ctrls.eob_adapt_skip_tx_search ||
                     max_eob <= md_ctx->txt_ctrls.skip_tx_search_max_eob)) {
                    skip_idx = true;
                    break;
                }
            }
            if (skip_idx) {
                break;
            }
        }
        if (skip_idx) {
            break;
        }
    }

    xd->tx_type_map[blk_row * xd->tx_type_map_stride + blk_col] = best_tx_type;
}

typedef struct rdcost_block_args {
    const AV2_COMMON* cm;
    MACROBLOCK*       x;
    ENTROPY_CONTEXT   t_above[MAX_MIB_SIZE];
    ENTROPY_CONTEXT   t_left[MAX_MIB_SIZE];
    int64_t           best_rd;
    int64_t           current_rd;
    int               use_trellis;
    int               rate;
    int64_t           dist;
    int64_t           sse;
    int               exit_early;
    int               incomplete_exit;
    ModeDecisionContext* md_ctx;
} rdcost_block_args;

static void block_rd_txfm(int plane, int block, int blk_row, int blk_col, BLOCK_SIZE plane_bsize, TX_SIZE tx_size,
                          void* arg) {
    rdcost_block_args* const args = arg;
    if (args->exit_early) {
        args->incomplete_exit = 1;
        return;
    }
    ModeDecisionContext* const      md_ctx     = args->md_ctx;
    const AV2_COMMON* const         cm         = args->cm;
    MACROBLOCK* const               x          = args->x;
    MACROBLOCKD* const              xd         = &x->e_mbd;
    const int                       is_inter   = is_inter_block(xd->mi[0], xd->tree_type);
    const PLANE_TYPE                plane_type = get_plane_type(plane);
    struct macroblock_plane* const  p          = &x->plane[plane];
    struct macroblockd_plane* const pd         = &xd->plane[plane];
    ENTROPY_CONTEXT* const          a          = args->t_above + blk_col;
    ENTROPY_CONTEXT* const          l          = args->t_left + blk_row;

    const TX_TYPE tx_type = av2_get_tx_type(
        xd, plane_type, blk_row, blk_col, tx_size, is_reduced_tx_set_used(cm, plane_type));
    const TX_TYPE primary_tx_type = get_primary_tx_type(tx_type);
    av2_subtract_txb(x, plane, plane_bsize, blk_col, blk_row, tx_size, cm->width, cm->height, primary_tx_type);

    TXB_CTX txb_ctx;
    get_txb_ctx(plane_bsize, tx_size, plane, a, l, &txb_ctx, 0 /* FSC not ported */);

    int     this_rate = 0;
    int64_t this_dist = 0;
    int64_t this_sse  = 0;
    {
        TxfmParam   txfm_param;
        QUANT_PARAM quant_param;
        const int   quant_idx = args->use_trellis ? AV2_XFORM_QUANT_FP
                                                  : (USE_B_QUANT_NO_TRELLIS ? AV2_XFORM_QUANT_B : AV2_XFORM_QUANT_FP);
        av2_setup_xform(cm, x, plane, tx_size, tx_type, CCTX_NONE, &txfm_param);
        av2_setup_quant(tx_size, args->use_trellis, quant_idx, 0, &quant_param);
        const TX_CLASS tx_class_tcq = tx_type_to_class[primary_tx_type];
        const int      use_tcq_x    = tcq_enable(
            md_ctx, cm->features.tcq_mode, xd->lossless[xd->mi[0]->segment_id], plane, tx_class_tcq);
        const int use_tcq_deadzone_boost = use_tcq_x && quant_param.use_optimize_b &&
            cm->quant_params.base_qindex < md_ctx->tcq_ctrls.dead_zoning_q_th;
        av2_xform_quant(
            use_tcq_deadzone_boost, cm, x, plane, block, blk_row, blk_col, plane_bsize, &txfm_param, &quant_param);

        if (quant_param.use_optimize_b) {
            av2_optimize_b(md_ctx, cm, x, plane, block, tx_size, tx_type, CCTX_NONE, &txb_ctx, &this_rate);
        } else {
            this_rate = av2_cost_coeffs_txb(
                cm, x, plane, block, tx_size, tx_type, CCTX_NONE, &txb_ctx, is_reduced_tx_set_used(cm, plane_type));
        }

        int visible_cols, visible_rows;
        get_visible_dimensions(xd,
                               plane,
                               blk_col,
                               blk_row,
                               tx_size_wide[tx_size],
                               tx_size_high[tx_size],
                               cm->width,
                               cm->height,
                               &visible_cols,
                               &visible_rows);
        // Prediction SSE (mirrors search_tx_type's block_sse; 16*SSE scale).
        {
            const int       bd_shift   = 2 * (xd->bd - 8);
            const int64_t   bd_round   = bd_shift > 0 ? ((int64_t)1 << (bd_shift - 1)) : 0;
            const int       src_stride = p->src.stride;
            const int       dst_stride = pd->dst.stride;
            const uint16_t* src        = &p->src.buf[(blk_row * src_stride + blk_col) << MI_SIZE_LOG2];
            const uint16_t* pred       = &pd->dst.buf[(blk_row * dst_stride + blk_col) << MI_SIZE_LOG2];
            const int64_t   raw = (visible_cols != tx_size_wide[tx_size] || visible_rows != tx_size_high[tx_size])
                ? (int64_t)avm_highbd_sse_odd_size(src, src_stride, pred, dst_stride, visible_cols, visible_rows)
                : svt_aom_highbd_sse(
                      (const uint8_t*)src, src_stride, (const uint8_t*)pred, dst_stride, visible_cols, visible_rows);
            this_sse = ((raw + bd_round) >> bd_shift) * 16;
        }
        this_dist = txsearch_dist_px_domain(
            cm, xd, p, pd, plane, block, blk_row, blk_col, tx_size, tx_type, visible_cols, visible_rows);
    }

    av2_set_txb_context(x, plane, block, tx_size, a, l);

    int64_t rd;
    if (is_inter) {
        const int64_t no_skip_txfm_rd = RDCOST(x->rdmult, this_rate, this_dist);
        const int64_t skip_txfm_rd    = (xd->lossless[xd->mi[0]->segment_id] && this_sse > 0)
            ? INT64_MAX
            : RDCOST(x->rdmult, 0, this_sse);
        rd                            = AVMMIN(no_skip_txfm_rd, skip_txfm_rd);
    } else {
        // Intra blocks are always signalled non-skip.
        rd = RDCOST(x->rdmult, this_rate, this_dist);
    }

    args->rate += this_rate;
    args->dist += this_dist;
    args->sse += this_sse;

    args->current_rd += rd;
    if (args->current_rd > args->best_rd) {
        args->exit_early = 1;
    }
}

void av2_txfm_rd_in_plane(ModeDecisionContext* md_ctx, const AV2_COMMON* const cm, MACROBLOCK* const x, int plane,
                          BLOCK_SIZE plane_bsize, int64_t ref_best_rd, int64_t current_rd, int use_trellis,
                          int64_t* out_dist, int* out_rate) {
    MACROBLOCKD* const xd = &x->e_mbd;
    if (current_rd > ref_best_rd) {
        *out_dist = INT64_MAX;
        *out_rate = INT_MAX;
        return;
    }
    const struct macroblockd_plane* const pd = &xd->plane[plane];

    rdcost_block_args args = {0};
    args.cm                = cm;
    args.x                 = x;
    args.best_rd           = ref_best_rd;
    args.current_rd        = current_rd;
    args.use_trellis       = use_trellis;
    args.md_ctx            = md_ctx;
    av2_get_entropy_contexts(plane_bsize, pd, args.t_above, args.t_left);

    if (plane == PLANE_TYPE_Y && !xd->lossless[xd->mi[0]->segment_id]) {
        MB_MODE_INFO* mbmi        = xd->mi[0];
        const TX_SIZE max_tx_size = max_txsize_rect_lookup[plane_bsize];
        get_tx_partition_sizes(mbmi->tx_partition_type[0], max_tx_size, &mbmi->txb_pos, mbmi->sub_txs);
        const int        max_blocks_wide = max_block_wide(xd, plane_bsize, plane);
        const int        max_blocks_high = max_block_high(xd, plane_bsize, plane);
        const BLOCK_SIZE max_unit_bsize  = get_plane_block_size(BLOCK_64X64, pd->subsampling_x, pd->subsampling_y);
        const int        mu_blocks_wide  = AVMMIN(mi_size_wide[max_unit_bsize], max_blocks_wide);
        const int        mu_blocks_high  = AVMMIN(mi_size_high[max_unit_bsize], max_blocks_high);
        int              i               = 0;
        const int        mu128_wide      = mi_size_wide[BLOCK_128X128];
        const int        mu128_high      = mi_size_high[BLOCK_128X128];
        // Loop through each 128x128 block within the current coding block
        for (int row128 = 0; row128 < max_blocks_high; row128 += mu128_high) {
            for (int col128 = 0; col128 < max_blocks_wide; col128 += mu128_wide) {
                // Loop through each 64x64 block within the current 128x128 block
                for (int r = row128; r < AVMMIN(row128 + mu128_high, max_blocks_high); r += mu_blocks_high) {
                    const int unit_height = AVMMIN(mu_blocks_high + r, max_blocks_high);
                    for (int c = col128; c < AVMMIN(col128 + mu128_wide, max_blocks_wide); c += mu_blocks_wide) {
                        const int unit_width = AVMMIN(mu_blocks_wide + c, max_blocks_wide);
                        for (int txb_idx = 0; txb_idx < mbmi->txb_pos.n_partitions; ++txb_idx) {
                            const TX_SIZE sub_tx_size = mbmi->sub_txs[txb_idx];
                            mbmi->txb_idx             = txb_idx;
                            const uint8_t txw_unit    = tx_size_wide_unit[sub_tx_size];
                            const uint8_t txh_unit    = tx_size_high_unit[sub_tx_size];
                            const int     step        = txw_unit * txh_unit;
                            const int     blk_row     = r + mbmi->txb_pos.row_offset[txb_idx];
                            const int     blk_col     = c + mbmi->txb_pos.col_offset[txb_idx];
                            if (blk_row >= unit_height || blk_col >= unit_width) {
                                continue;
                            }
                            mbmi->tx_size = sub_tx_size;
                            block_rd_txfm(plane, i, blk_row, blk_col, plane_bsize, sub_tx_size, &args);
                            i += step;
                        }
                    }
                }
            }
        }
    } else {
        av2_foreach_transformed_block_in_plane(xd, plane_bsize, plane, block_rd_txfm, &args);
    }

    const int is_inter   = is_inter_block(xd->mi[0], xd->tree_type);
    const int invalid_rd = is_inter ? args.incomplete_exit : args.exit_early;
    if (invalid_rd) {
        *out_dist = INT64_MAX;
        *out_rate = INT_MAX;
    } else {
        *out_dist = args.dist;
        *out_rate = args.rate;
    }
}
