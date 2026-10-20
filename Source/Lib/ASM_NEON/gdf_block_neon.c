/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

// NEON GDF inference, same output as gdf_inference_unit_c(). Two rows that
// share a class/gradient line are processed together, 8 pixels at a time.
// Per-class alpha, weight and bias values are selected with TBL. For odd
// classes the first two outputs are accumulated in swapped order, which makes
// more (feature, output) pairs zero for all four classes; such pairs contribute
// nothing and are skipped.
#include <arm_neon.h>
#include <string.h>

#include "avm/avm_integer.h"
#include "av2/common/gdf_block.h"
#include "common_dsp_rtcd.h"

#define GDF_W_STRIDE (GDF_OPTS_INP_TOT * GDF_TRAIN_CLS_NUM)
#define GDF_INP_MIN (-(1 << (GDF_TEST_INP_PREC - 1)))
#define GDF_INP_MAX ((1 << (GDF_TEST_INP_PREC - 1)) - 1)

// Per feature k, 16-bit values per class:
// prm[k][0] = { alpha[0..3], wa[0..3] }, prm[k][1] = { wb[0..3], w2[0..3] }
// wa/wb hold the weights of outputs 0/1 for even classes and 1/0 for odd ones.
typedef struct GdfNeonPrm {
    DECLARE_ALIGNED(16, int16_t, prm[GDF_OPTS_INP_TOT][2][8]);
    DECLARE_ALIGNED(16, int32_t, bias[GDF_NET_LUT_IDX_NUM][GDF_TRAIN_CLS_NUM]);
    // Features grouped by their non-zero weights (bit 0: wa, bit 1: wb, bit 2: w2).
    int rec_k[8][GDF_NET_INP_REC_NUM];
    int rec_n[8];
    int grd_k[8][GDF_NET_INP_GRD_NUM];
    int grd_n[8];
} GdfNeonPrm;

// Accumulators: [row][output a/b/2][low/high 4 pixels].
typedef struct GdfAcc {
    int32x4_t v[2][3][2];
} GdfAcc;

static int gdf_setup_prm_neon(GdfNeonPrm* p, const int16_t* alpha, const int16_t* weight, const int32_t* bias) {
    memset(p->rec_n, 0, sizeof(p->rec_n));
    memset(p->grd_n, 0, sizeof(p->grd_n));
    for (int k = 0; k < GDF_OPTS_INP_TOT; k++) {
        int flags = 0;
        for (int c = 0; c < GDF_TRAIN_CLS_NUM; c++) {
            const int off = k * GDF_TRAIN_CLS_NUM + c;
            const int a   = alpha[off];
            if (a < 0) {
                return 0;
            }
            const int16_t w0 = weight[off];
            const int16_t w1 = weight[off + GDF_W_STRIDE];
            const int16_t w2 = weight[off + 2 * GDF_W_STRIDE];
            const int16_t wa = (c & 1) ? w1 : w0;
            const int16_t wb = (c & 1) ? w0 : w1;
            // Gradient features are non-negative, so both clips reduce to one min.
            p->prm[k][0][c]     = (int16_t)(k < GDF_NET_INP_REC_NUM ? a : AVMMIN(a, GDF_INP_MAX));
            p->prm[k][0][4 + c] = wa;
            p->prm[k][1][c]     = wb;
            p->prm[k][1][4 + c] = w2;
            flags |= (wa != 0) | ((wb != 0) << 1) | ((w2 != 0) << 2);
        }
        if (k < GDF_NET_INP_REC_NUM) {
            p->rec_k[flags][p->rec_n[flags]++] = k;
        } else {
            p->grd_k[flags][p->grd_n[flags]++] = k - GDF_NET_INP_REC_NUM;
        }
    }
    for (int c = 0; c < GDF_TRAIN_CLS_NUM; c++) {
        p->bias[0][c] = (c & 1) ? bias[c + GDF_TRAIN_CLS_NUM] : bias[c];
        p->bias[1][c] = (c & 1) ? bias[c] : bias[c + GDF_TRAIN_CLS_NUM];
        p->bias[2][c] = bias[c + 2 * GDF_TRAIN_CLS_NUM];
    }
    return 1;
}

static AVM_FORCE_INLINE void gdf_mac(int32x4_t* acc, const int16x8_t x, const int16x8_t w) {
    acc[0] = vmlal_s16(acc[0], vget_low_s16(x), vget_low_s16(w));
    acc[1] = vmlal_high_s16(acc[1], x, w);
}

static AVM_FORCE_INLINE int16x8_t gdf_rec_input(const uint16_t* src_f, const uint16_t* src_b, const int16x8_t ctr,
                                                const int16x8_t a, const int16x8_t na, const int16x8_t sh,
                                                const int use_shift) {
    int16x8_t df = vqsubq_s16(vreinterpretq_s16_u16(vld1q_u16(src_f)), ctr);
    int16x8_t db = vqsubq_s16(vreinterpretq_s16_u16(vld1q_u16(src_b)), ctr);
    if (use_shift) {
        df = vqshlq_s16(df, sh);
        db = vqshlq_s16(db, sh);
    }
    df                = vmaxq_s16(vminq_s16(df, a), na);
    db                = vmaxq_s16(vminq_s16(db, a), na);
    const int16x8_t x = vqaddq_s16(df, db);
    return vmaxq_s16(vminq_s16(x, vdupq_n_s16(GDF_INP_MAX)), vdupq_n_s16(GDF_INP_MIN));
}

static AVM_FORCE_INLINE void gdf_rec_group(const GdfNeonPrm* p, const int flags, const uint16_t* rec,
                                           const int rec_stride, const int* off_f, const int* off_b,
                                           const int16x8_t ctr0, const int16x8_t ctr1, const uint8x16_t idx_lo,
                                           const uint8x16_t idx_hi, const int16x8_t sh, const int use_shift,
                                           GdfAcc* acc) {
    for (int n = 0; n < p->rec_n[flags]; n++) {
        const int        k  = p->rec_k[flags][n];
        const uint8x16_t t0 = vreinterpretq_u8_s16(vld1q_s16(p->prm[k][0]));
        const uint8x16_t t1 = vreinterpretq_u8_s16(vld1q_s16(p->prm[k][1]));
        const int16x8_t  a  = vreinterpretq_s16_u8(vqtbl1q_u8(t0, idx_lo));
        const int16x8_t  na = vnegq_s16(a);
        const int16x8_t  x0 = gdf_rec_input(rec + off_f[k], rec + off_b[k], ctr0, a, na, sh, use_shift);
        const int16x8_t  x1 = gdf_rec_input(
            rec + rec_stride + off_f[k], rec + rec_stride + off_b[k], ctr1, a, na, sh, use_shift);
        if (flags & 1) {
            const int16x8_t w = vreinterpretq_s16_u8(vqtbl1q_u8(t0, idx_hi));
            gdf_mac(acc->v[0][0], x0, w);
            gdf_mac(acc->v[1][0], x1, w);
        }
        if (flags & 2) {
            const int16x8_t w = vreinterpretq_s16_u8(vqtbl1q_u8(t1, idx_lo));
            gdf_mac(acc->v[0][1], x0, w);
            gdf_mac(acc->v[1][1], x1, w);
        }
        if (flags & 4) {
            const int16x8_t w = vreinterpretq_s16_u8(vqtbl1q_u8(t1, idx_hi));
            gdf_mac(acc->v[0][2], x0, w);
            gdf_mac(acc->v[1][2], x1, w);
        }
    }
}

// Gradient features are shared by both rows; accumulate them into row 0 only.
static AVM_FORCE_INLINE void gdf_grd_group(const GdfNeonPrm* p, const int flags, const uint16_t* const* lap,
                                           const int j, const int16x8_t grd_sh, const uint8x16_t idx_lo,
                                           const uint8x16_t idx_hi, GdfAcc* acc) {
    for (int n = 0; n < p->grd_n[flags]; n++) {
        const int        g  = p->grd_k[flags][n];
        const int        k  = g + GDF_NET_INP_REC_NUM;
        const uint8x16_t t0 = vreinterpretq_u8_s16(vld1q_s16(p->prm[k][0]));
        const uint8x16_t t1 = vreinterpretq_u8_s16(vld1q_s16(p->prm[k][1]));
        const int16x8_t  a  = vreinterpretq_s16_u8(vqtbl1q_u8(t0, idx_lo));
        const int16x8_t  v  = vreinterpretq_s16_u16(vshlq_u16(vld1q_u16(lap[g] + j), grd_sh));
        const int16x8_t  x  = vminq_s16(v, a);
        if (flags & 1) {
            gdf_mac(acc->v[0][0], x, vreinterpretq_s16_u8(vqtbl1q_u8(t0, idx_hi)));
        }
        if (flags & 2) {
            gdf_mac(acc->v[0][1], x, vreinterpretq_s16_u8(vqtbl1q_u8(t1, idx_lo)));
        }
        if (flags & 4) {
            gdf_mac(acc->v[0][2], x, vreinterpretq_s16_u8(vqtbl1q_u8(t1, idx_hi)));
        }
    }
}

// Quantize one output to a LUT index component in [0, lut_max]. Equivalent to
// CLIP(GDF_NORM_IDX(v), 0, lut_max): for v <= 0, -((s * -v + h) >> n) equals
// (s * v + h - 1) >> n, and -idx_min is folded into the rounding constant.
static AVM_FORCE_INLINE uint16x8_t gdf_quant(const int32x4_t* acc, const int32_t scale, const int32x4_t rnd,
                                             const uint16x8_t lut_max) {
    const int32x4_t  lo = vsubq_s32(vmlaq_n_s32(rnd, acc[0], scale), vreinterpretq_s32_u32(vcgtzq_s32(acc[0])));
    const int32x4_t  hi = vsubq_s32(vmlaq_n_s32(rnd, acc[1], scale), vreinterpretq_s32_u32(vcgtzq_s32(acc[1])));
    const uint16x8_t q  = vcombine_u16(vqshrun_n_s32(lo, GDF_TEST_INP_PREC + GDF_TRAIN_PAR_SCALE_LOG2),
                                       vqshrun_n_s32(hi, GDF_TEST_INP_PREC + GDF_TRAIN_PAR_SCALE_LOG2));
    return vminq_u16(q, lut_max);
}

static AVM_FORCE_INLINE void gdf_store_err(int16_t* err, const int32x4_t acc[3][2], const uint16x8_t odd,
                                           const int32_t scale, const int32x4_t rnd, const uint16x8_t lut_max,
                                           const uint16_t lut_off0, const uint16_t lut_off1, const int8_t* lut,
                                           const int n) {
    const uint16x8_t qa = gdf_quant(acc[0], scale, rnd, lut_max);
    const uint16x8_t qb = gdf_quant(acc[1], scale, rnd, lut_max);
    const uint16x8_t q2 = gdf_quant(acc[2], scale, rnd, lut_max);
    const uint16x8_t q0 = vbslq_u16(odd, qb, qa);
    const uint16x8_t q1 = vbslq_u16(odd, qa, qb);
    const uint16x8_t li = vmlaq_n_u16(vmlaq_n_u16(q2, q1, lut_off1), q0, lut_off0);
    DECLARE_ALIGNED(16, uint16_t, idx[8]);
    vst1q_u16(idx, li);
    if (n == 8) {
        for (int p = 0; p < 8; p++) {
            err[p] = lut[idx[p]];
        }
    } else {
        for (int p = 0; p < n; p++) {
            err[p] = lut[idx[p]];
        }
    }
}

static AVM_FORCE_INLINE void gdf_inference_rows_neon(const GdfNeonPrm* p, const int blk_height, const int blk_width,
                                                     const uint16_t* rec, const int rec_stride,
                                                     const uint16_t* const* gdf_lap_pnt, const int gdf_lap_stride,
                                                     const uint32_t* cls_line, const int gdf_cls_stride, int16_t* err,
                                                     const int err_stride, const int pxl_shift, const int is_intra,
                                                     const int8_t* lut, int* rows_done) {
    const int        lut_size  = is_intra ? GDF_NET_LUT_IDX_INTRA_MAX : GDF_NET_LUT_IDX_INTER_MAX;
    const int        idx_min   = -(lut_size >> 1);
    const int        idx_max   = lut_size - 1 + idx_min;
    const int32_t    scale     = AVMMAX(-idx_min, idx_max);
    const int        shift     = GDF_TEST_INP_PREC - GDF_TRAIN_INP_PREC + GDF_TRAIN_PAR_SCALE_LOG2;
    const int32x4_t  rnd       = vdupq_n_s32((1 << (shift - 1)) - 1 - idx_min * (1 << shift));
    const uint16x8_t lut_max   = vdupq_n_u16((uint16_t)(lut_size - 1));
    const uint16_t   lut_off1  = (uint16_t)lut_size;
    const uint16_t   lut_off0  = (uint16_t)(lut_size * lut_size);
    const int        use_shift = pxl_shift != 0;
    const int16x8_t  sh        = vdupq_n_s16((int16_t)pxl_shift);
    const int16x8_t  grd_sh    = vdupq_n_s16((int16_t)(pxl_shift - GDF_TRAIN_GRD_SHIFT));

    int off_f[GDF_NET_INP_REC_NUM], off_b[GDF_NET_INP_REC_NUM];
    for (int k = 0; k < GDF_NET_INP_REC_NUM; k++) {
        off_f[k] = gdf_guided_sample_coordinates_fwd[k][0] * rec_stride + gdf_guided_sample_coordinates_fwd[k][1];
        off_b[k] = gdf_guided_sample_coordinates_bwd[k][0] * rec_stride + gdf_guided_sample_coordinates_bwd[k][1];
    }
    const uint16_t* lap[GDF_NET_INP_GRD_NUM];
    for (int g = 0; g < GDF_NET_INP_GRD_NUM; g++) {
        lap[g] = gdf_lap_pnt[g];
    }

    int i = 0;
    for (; i + 1 < blk_height; i += 2) {
        for (int j = 0; j < blk_width; j += 8) {
            const uint16x4_t c4  = vmovn_u32(vld1q_u32(cls_line + (j >> 1)));
            const uint16x8_t c44 = vcombine_u16(c4, c4);
            const uint16x8_t c8  = vzip1q_u16(c44, c44);
            const uint16x8_t odd = vtstq_u16(c8, vdupq_n_u16(1));
            // Byte indices of the 16-bit (TBL low/high half) and 32-bit per-class entries.
            const uint16x8_t i16    = vmlaq_n_u16(vdupq_n_u16(0x0100), c8, 0x0202);
            const uint8x16_t idx_lo = vreinterpretq_u8_u16(i16);
            const uint8x16_t idx_hi = vreinterpretq_u8_u16(vaddq_u16(i16, vdupq_n_u16(0x0808)));
            const uint8x16_t b_lo   = vreinterpretq_u8_u32(
                vmlaq_n_u32(vdupq_n_u32(0x03020100), vmovl_u16(vget_low_u16(c8)), 0x04040404));
            const uint8x16_t b_hi = vreinterpretq_u8_u32(
                vmlaq_n_u32(vdupq_n_u32(0x03020100), vmovl_high_u16(c8), 0x04040404));

            GdfAcc acc;
            for (int o = 0; o < 3; o++) {
                const uint8x16_t bt = vreinterpretq_u8_s32(vld1q_s32(p->bias[o]));
                acc.v[0][o][0]      = vreinterpretq_s32_u8(vqtbl1q_u8(bt, b_lo));
                acc.v[0][o][1]      = vreinterpretq_s32_u8(vqtbl1q_u8(bt, b_hi));
            }
            gdf_grd_group(p, 1, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 2, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 3, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 4, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 5, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 6, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            gdf_grd_group(p, 7, lap, j, grd_sh, idx_lo, idx_hi, &acc);
            for (int o = 0; o < 3; o++) {
                acc.v[1][o][0] = acc.v[0][o][0];
                acc.v[1][o][1] = acc.v[0][o][1];
            }

            const int16x8_t ctr0 = vreinterpretq_s16_u16(vld1q_u16(rec + j));
            const int16x8_t ctr1 = vreinterpretq_s16_u16(vld1q_u16(rec + rec_stride + j));
            const uint16_t* src  = rec + j;
            gdf_rec_group(p, 1, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 2, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 3, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 4, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 5, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 6, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);
            gdf_rec_group(p, 7, src, rec_stride, off_f, off_b, ctr0, ctr1, idx_lo, idx_hi, sh, use_shift, &acc);

            const int n = AVMMIN(8, blk_width - j);
            gdf_store_err(err + j, acc.v[0], odd, scale, rnd, lut_max, lut_off0, lut_off1, lut, n);
            gdf_store_err(err + err_stride + j, acc.v[1], odd, scale, rnd, lut_max, lut_off0, lut_off1, lut, n);
        }
        cls_line += gdf_cls_stride;
        for (int g = 0; g < GDF_NET_INP_GRD_NUM; g++) {
            lap[g] += gdf_lap_stride;
        }
        rec += 2 * rec_stride;
        err += 2 * err_stride;
    }
    *rows_done = i;
}

void gdf_inference_unit_neon(const int i_min, const int i_max, const int j_min, const int j_max, const int qp_idx,
                             const uint16_t* rec_pnt, const int rec_stride, uint16_t* const* gdf_lap_pnt,
                             const int gdf_lap_stride, const uint32_t* gdf_cls_pnt, const int gdf_cls_stride,
                             int16_t* err_pnt, const int err_stride, const int pxl_shift, const int ref_dst_idx) {
    const int      blk_height = i_max - i_min;
    const int      blk_width  = j_max - j_min;
    const int      is_intra   = ref_dst_idx == 0;
    const int16_t *alpha, *weight;
    const int32_t* bias;
    const int8_t*  lut;
    if (is_intra) {
        alpha  = gdf_intra_alpha_table[qp_idx];
        weight = gdf_intra_weight_table[qp_idx];
        bias   = gdf_intra_bias_table[qp_idx];
        lut    = gdf_intra_error_table[qp_idx];
    } else {
        alpha  = gdf_inter_alpha_table[ref_dst_idx - 1][qp_idx];
        weight = gdf_inter_weight_table[ref_dst_idx - 1][qp_idx];
        bias   = gdf_inter_bias_table[ref_dst_idx - 1][qp_idx];
        lut    = gdf_inter_error_table[ref_dst_idx - 1][qp_idx];
    }

    GdfNeonPrm prm;
    // Shifted gradients must fit in int16.
    if (pxl_shift < 0 || pxl_shift > GDF_TRAIN_GRD_SHIFT - 1 || !gdf_setup_prm_neon(&prm, alpha, weight, bias)) {
        gdf_inference_unit_c(i_min,
                             i_max,
                             j_min,
                             j_max,
                             qp_idx,
                             rec_pnt,
                             rec_stride,
                             gdf_lap_pnt,
                             gdf_lap_stride,
                             gdf_cls_pnt,
                             gdf_cls_stride,
                             err_pnt,
                             err_stride,
                             pxl_shift,
                             ref_dst_idx);
        return;
    }

    int rows_done;
    if (pxl_shift == 0) {
        gdf_inference_rows_neon(&prm,
                                blk_height,
                                blk_width,
                                rec_pnt,
                                rec_stride,
                                (const uint16_t* const*)gdf_lap_pnt,
                                gdf_lap_stride,
                                gdf_cls_pnt,
                                gdf_cls_stride,
                                err_pnt,
                                err_stride,
                                0,
                                is_intra,
                                lut,
                                &rows_done);
    } else {
        gdf_inference_rows_neon(&prm,
                                blk_height,
                                blk_width,
                                rec_pnt,
                                rec_stride,
                                (const uint16_t* const*)gdf_lap_pnt,
                                gdf_lap_stride,
                                gdf_cls_pnt,
                                gdf_cls_stride,
                                err_pnt,
                                err_stride,
                                pxl_shift,
                                is_intra,
                                lut,
                                &rows_done);
    }

    if (rows_done < blk_height) {
        // Odd height: the last row has its own class/gradient line.
        const int pairs = rows_done >> 1;
        uint16_t* lap[GDF_NET_INP_GRD_NUM];
        for (int g = 0; g < GDF_NET_INP_GRD_NUM; g++) {
            lap[g] = gdf_lap_pnt[g] + pairs * gdf_lap_stride;
        }
        gdf_inference_unit_c(0,
                             1,
                             0,
                             blk_width,
                             qp_idx,
                             rec_pnt + rows_done * rec_stride,
                             rec_stride,
                             lap,
                             gdf_lap_stride,
                             gdf_cls_pnt + pairs * gdf_cls_stride,
                             gdf_cls_stride,
                             err_pnt + rows_done * err_stride,
                             err_stride,
                             pxl_shift,
                             ref_dst_idx);
    }
}
