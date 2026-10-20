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

// NEON inverse primary transform, same output as inv_txfm_c(). Each 1-D pass
// handles four lines at a time, one line per 32-bit lane, and evaluates the
// same integer expressions as the C kernels. Coefficients past the last
// non-zero row or column are skipped: they only add zero terms.
//
// Both passes take inputs clamped to bd + 8 bits and the largest sum of
// absolute kernel entries in a column is below 2^11, so for bd <= 12 the sums
// stay below 2^30 and a rounding shift gives the same result as the C
// (sum + offset) >> shift.
#include <arm_neon.h>
#include <assert.h>

#include "config/av2_rtcd.h"
#include "av2/common/av2_txfm.h"
#include "av2/common/common_data.h"
#include "av2/common/idct.h"
#include "av2/common/txb_common.h"
#include "transpose_neon.h"

static AVM_FORCE_INLINE int32x4_t inv_round_shift_clamp(const int32x4_t x, const int32x4_t vshift, const int32x4_t vmin,
                                                        const int32x4_t vmax) {
    return vminq_s32(vmaxq_s32(vrshlq_s32(x, vshift), vmin), vmax);
}

// acc[k] += x * m[k] for k < n, n is 2 or a multiple of 4.
static AVM_FORCE_INLINE void inv_mla_row(int32x4_t* acc, const int32x4_t x, const int* m, const int n) {
    if (n == 2) {
        acc[0] = vmlaq_n_s32(acc[0], x, m[0]);
        acc[1] = vmlaq_n_s32(acc[1], x, m[1]);
        return;
    }
    for (int k = 0; k < n; k += 4) {
        const int32x4_t c = vld1q_s32(m + k);
        acc[k + 0]        = vmlaq_laneq_s32(acc[k + 0], x, c, 0);
        acc[k + 1]        = vmlaq_laneq_s32(acc[k + 1], x, c, 1);
        acc[k + 2]        = vmlaq_laneq_s32(acc[k + 2], x, c, 2);
        acc[k + 3]        = vmlaq_laneq_s32(acc[k + 3], x, c, 3);
    }
}

// Odd part of the size-len stage of inv_txfm_dct2_size*_c(): the input rows at
// odd multiples of n / len, rows from nz on being zero.
static AVM_FORCE_INLINE void inv_dct2_odd(const int32x4_t* in, int32x4_t* odd, const int len, const int n,
                                          const int* mat, const int nz) {
    const int step = n / len;
    const int h    = len >> 1;
    for (int k = 0; k < h; k++) {
        odd[k] = vdupq_n_s32(0);
    }
    for (int r = step; r < nz; r += 2 * step) {
        inv_mla_row(odd, in[r], mat + r * n, h);
    }
}

static AVM_FORCE_INLINE void inv_dct2_stage(const int32x4_t* in, const int32x4_t* e, int32x4_t* s, const int len,
                                            const int n, const int* mat, const int nz) {
    int32x4_t odd[16];
    inv_dct2_odd(in, odd, len, n, mat, nz);
    for (int k = 0; k < len / 2; k++) {
        s[k]           = vaddq_s32(e[k], odd[k]);
        s[len - 1 - k] = vsubq_s32(e[k], odd[k]);
    }
}

// DCT-II built from the size-2 core (input rows 0 and n/2) up to size n.
static AVM_FORCE_INLINE void inv_dct2_neon(const int32x4_t* in, int32x4_t* out, const int n, const int* mat,
                                           const int nz, const int32x4_t vshift, const int32x4_t vmin,
                                           const int32x4_t vmax) {
    int32x4_t s2[2], s4[4], s8[8], s16[16], odd[16];
    s2[0] = vmulq_n_s32(in[0], mat[0]);
    s2[1] = vmulq_n_s32(in[0], mat[1]);
    if (n / 2 < nz) {
        s2[0] = vmlaq_n_s32(s2[0], in[n / 2], mat[(n / 2) * n + 0]);
        s2[1] = vmlaq_n_s32(s2[1], in[n / 2], mat[(n / 2) * n + 1]);
    }
    const int32x4_t* e = s2;
    if (n >= 8) {
        inv_dct2_stage(in, e, s4, 4, n, mat, nz);
        e = s4;
    }
    if (n >= 16) {
        inv_dct2_stage(in, e, s8, 8, n, mat, nz);
        e = s8;
    }
    if (n >= 32) {
        inv_dct2_stage(in, e, s16, 16, n, mat, nz);
        e = s16;
    }
    inv_dct2_odd(in, odd, n, n, mat, nz);
    for (int k = 0; k < n / 2; k++) {
        out[k]         = inv_round_shift_clamp(vaddq_s32(e[k], odd[k]), vshift, vmin, vmax);
        out[n - 1 - k] = inv_round_shift_clamp(vsubq_s32(e[k], odd[k]), vshift, vmin, vmax);
    }
}

// Full matrix product, out[j] = sum_k in[k] * mat[k][j]. The flipped variant
// reads the matrix columns backwards.
static AVM_FORCE_INLINE void inv_mat_neon(const int32x4_t* in, int32x4_t* out, const int n, const int* mat,
                                          const int flip, const int nz, const int32x4_t vshift, const int32x4_t vmin,
                                          const int32x4_t vmax) {
    int32x4_t acc[16];
    for (int j = 0; j < n; j++) {
        acc[j] = vdupq_n_s32(0);
    }
    for (int k = 0; k < nz; k++) {
        inv_mla_row(acc, in[k], mat + k * n, n);
    }
    for (int j = 0; j < n; j++) {
        out[j] = inv_round_shift_clamp(acc[flip ? n - 1 - j : j], vshift, vmin, vmax);
    }
}

static AVM_FORCE_INLINE void inv_idtx_neon(const int32x4_t* in, int32x4_t* out, const int n, const int nz,
                                           const int32x4_t vshift, const int32x4_t vmin, const int32x4_t vmax) {
    const int scale = n == 4 ? 128 : n == 8 ? 181 : n == 16 ? 256 : 362;
    for (int k = 0; k < nz; k++) {
        out[k] = inv_round_shift_clamp(vmulq_n_s32(in[k], scale), vshift, vmin, vmax);
    }
    for (int k = nz; k < n; k++) {
        out[k] = vdupq_n_s32(0);
    }
}

// 1-D types, numbered as in inv_transform_1d_c().
enum { INV_DCT2, INV_IDTX, INV_ADST, INV_FDST, INV_DDTX, INV_FDDT };

static AVM_FORCE_INLINE const int* inv_matrix(const int type, const int n) {
    if (type == INV_DCT2) {
        return n == 4 ? tx_kernel_dct2_size4[INV_TXFM][0]
            : n == 8  ? tx_kernel_dct2_size8[INV_TXFM][0]
            : n == 16 ? tx_kernel_dct2_size16[INV_TXFM][0]
                      : tx_kernel_dct2_size32[INV_TXFM][0];
    }
    if (type == INV_ADST) {
        return n == 4 ? tx_kernel_adst_size4[INV_TXFM][0]
            : n == 8  ? tx_kernel_adst_size8[INV_TXFM][0]
                      : tx_kernel_adst_size16[INV_TXFM][0];
    }
    if (type == INV_FDST) {
        return n == 4 ? tx_kernel_fdst_size4[INV_TXFM][0]
            : n == 8  ? tx_kernel_fdst_size8[INV_TXFM][0]
                      : tx_kernel_fdst_size16[INV_TXFM][0];
    }
    return n == 4 ? tx_kernel_ddtx_size4[INV_TXFM][0]
        : n == 8  ? tx_kernel_ddtx_size8[INV_TXFM][0]
                  : tx_kernel_ddtx_size16[INV_TXFM][0];
}

// in[k] for k >= nz are zero and are not read.
static AVM_FORCE_INLINE void inv_kernel(const int type, const int n, const int32x4_t* in, int32x4_t* out, const int nz,
                                        const int32x4_t vshift, const int32x4_t vmin, const int32x4_t vmax) {
    switch (type) {
    case INV_DCT2:
        inv_dct2_neon(in, out, n, inv_matrix(type, n), nz, vshift, vmin, vmax);
        break;
    case INV_IDTX:
        inv_idtx_neon(in, out, n, nz, vshift, vmin, vmax);
        break;
    default:
        inv_mat_neon(in, out, n, inv_matrix(type, n), type == INV_FDDT, nz, vshift, vmin, vmax);
        break;
    }
}

// round_shift((int64_t)x * NewInvSqrt2, NewSqrt2Bits): SQRDMULH by
// NewInvSqrt2 << 19 computes (x * NewInvSqrt2 * 2^20 + 2^31) >> 32 without
// overflow, which is the same value.
static AVM_FORCE_INLINE int32x4_t inv_scale_sqrt2(const int32x4_t x) {
    return vqrdmulhq_n_s32(x, NewInvSqrt2 << (31 - NewSqrt2Bits));
}

// Row pass: four input rows per iteration, first scaled and clamped to bd + 8
// bits as in C. tmp holds one row of tmp_stride entries per output column.
static AVM_FORCE_INLINE void inv_row_pass(const int type, const int n, const int32_t* input, int32_t* tmp,
                                          const int tmp_stride, const int lines, const int nz, const int sqrt2,
                                          const int shift, const int bd) {
    const int32x4_t vshift = vdupq_n_s32(-shift);
    const int32x4_t vmin   = vdupq_n_s32(-(1 << (bd + 7)));
    const int32x4_t vmax   = vdupq_n_s32((1 << (bd + 7)) - 1);
    for (int y = 0; y < lines; y += 4) {
        int32x4_t in[32], out[32];
        for (int k = 0; k < nz; k += 4) {
            int32x4_t r0 = vld1q_s32(input + (y + 0) * n + k);
            int32x4_t r1 = vld1q_s32(input + (y + 1) * n + k);
            int32x4_t r2 = vld1q_s32(input + (y + 2) * n + k);
            int32x4_t r3 = vld1q_s32(input + (y + 3) * n + k);
            if (sqrt2) {
                r0 = inv_scale_sqrt2(r0);
                r1 = inv_scale_sqrt2(r1);
                r2 = inv_scale_sqrt2(r2);
                r3 = inv_scale_sqrt2(r3);
            }
            r0 = vminq_s32(vmaxq_s32(r0, vmin), vmax);
            r1 = vminq_s32(vmaxq_s32(r1, vmin), vmax);
            r2 = vminq_s32(vmaxq_s32(r2, vmin), vmax);
            r3 = vminq_s32(vmaxq_s32(r3, vmin), vmax);
            transpose_elems_s32_4x4(r0, r1, r2, r3, &in[k + 0], &in[k + 1], &in[k + 2], &in[k + 3]);
        }
        inv_kernel(type, n, in, out, nz, vshift, vmin, vmax);
        for (int j = 0; j < n; j++) {
            vst1q_s32(tmp + j * tmp_stride + y, out[j]);
        }
    }
}

static AVM_FORCE_INLINE void add_store_4(uint16_t* dst, const int32x4_t v, const uint16x4_t max) {
    const int32x4_t s = vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vld1_u16(dst))), v);
    vst1_u16(dst, vmin_u16(vqmovun_s32(s), max));
}

static AVM_FORCE_INLINE void add_store_8(uint16_t* dst, const int32x4_t lo, const int32x4_t hi, const uint16x8_t max) {
    const uint16x8_t px = vld1q_u16(dst);
    const int32x4_t  s0 = vaddq_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(px))), lo);
    const int32x4_t  s1 = vaddq_s32(vreinterpretq_s32_u32(vmovl_high_u16(px)), hi);
    vst1q_u16(dst, vminq_u16(vcombine_u16(vqmovun_s32(s0), vqmovun_s32(s1)), max));
}

// Adds n rows of four values to dest, repeating each value horizontally
// (up_x) and each row (up_y) for the 64-point sizes.
static AVM_FORCE_INLINE void inv_add_columns(const int32x4_t* out, const int n, uint16_t* dest, const int stride,
                                             const int up_x, const int up_y, const int pix_max) {
    if (!up_x) {
        const uint16x4_t max = vdup_n_u16(pix_max);
        for (int j = 0; j < n; j++) {
            uint16_t* d = dest + (j << up_y) * stride;
            add_store_4(d, out[j], max);
            if (up_y) {
                add_store_4(d + stride, out[j], max);
            }
        }
    } else {
        const uint16x8_t max = vdupq_n_u16(pix_max);
        for (int j = 0; j < n; j++) {
            uint16_t*       d  = dest + (j << up_y) * stride;
            const int32x4_t lo = vzip1q_s32(out[j], out[j]);
            const int32x4_t hi = vzip2q_s32(out[j], out[j]);
            add_store_8(d, lo, hi, max);
            if (up_y) {
                add_store_8(d + stride, lo, hi, max);
            }
        }
    }
}

// Column pass: four columns per iteration, added to dest as they come out.
static AVM_FORCE_INLINE void inv_col_pass(const int type, const int n, const int32_t* tmp, uint16_t* dest,
                                          const int stride, const int width, const int nz, const int up_x,
                                          const int up_y, const int shift, const int bd, const int pix_max) {
    const int32x4_t vshift = vdupq_n_s32(-shift);
    const int32x4_t vmin   = vdupq_n_s32(-(1 << bd));
    const int32x4_t vmax   = vdupq_n_s32((1 << bd) - 1);
    for (int x = 0; x < width; x += 4) {
        int32x4_t in[32], out[32];
        for (int k = 0; k < nz; k += 4) {
            const int32x4_t c0 = vld1q_s32(tmp + (x + 0) * n + k);
            const int32x4_t c1 = vld1q_s32(tmp + (x + 1) * n + k);
            const int32x4_t c2 = vld1q_s32(tmp + (x + 2) * n + k);
            const int32x4_t c3 = vld1q_s32(tmp + (x + 3) * n + k);
            transpose_elems_s32_4x4(c0, c1, c2, c3, &in[k + 0], &in[k + 1], &in[k + 2], &in[k + 3]);
        }
        inv_kernel(type, n, in, out, nz, vshift, vmin, vmax);
        inv_add_columns(out, n, dest + (x << up_x), stride, up_x, up_y, pix_max);
    }
}

typedef void (*InvRowPass)(const int32_t* input, int32_t* tmp, int tmp_stride, int lines, int nz, int sqrt2, int shift,
                           int bd);
typedef void (*InvColPass)(const int32_t* tmp, uint16_t* dest, int stride, int width, int nz, int up_x, int up_y,
                           int shift, int bd, int pix_max);

// clang-format off
#define INV_PASSES(name, type, n)                                                                                    \
    static void inv_row_##name(const int32_t* input, int32_t* tmp, int tmp_stride, int lines, int nz, int sqrt2,    \
                               int shift, int bd) {                                                                  \
        inv_row_pass(type, n, input, tmp, tmp_stride, lines, nz, sqrt2, shift, bd);                                  \
    }                                                                                                                \
    static void inv_col_##name(const int32_t* tmp, uint16_t* dest, int stride, int width, int nz, int up_x, int up_y, \
                               int shift, int bd, int pix_max) {                                                     \
        inv_col_pass(type, n, tmp, dest, stride, width, nz, up_x, up_y, shift, bd, pix_max);                         \
    }
// clang-format on

INV_PASSES(dct2_4, INV_DCT2, 4)
INV_PASSES(dct2_8, INV_DCT2, 8)
INV_PASSES(dct2_16, INV_DCT2, 16)
INV_PASSES(dct2_32, INV_DCT2, 32)
INV_PASSES(idtx_4, INV_IDTX, 4)
INV_PASSES(idtx_8, INV_IDTX, 8)
INV_PASSES(idtx_16, INV_IDTX, 16)
INV_PASSES(idtx_32, INV_IDTX, 32)
INV_PASSES(adst_4, INV_ADST, 4)
INV_PASSES(adst_8, INV_ADST, 8)
INV_PASSES(adst_16, INV_ADST, 16)
INV_PASSES(fdst_4, INV_FDST, 4)
INV_PASSES(fdst_8, INV_FDST, 8)
INV_PASSES(fdst_16, INV_FDST, 16)
INV_PASSES(ddtx_4, INV_DDTX, 4)
INV_PASSES(ddtx_8, INV_DDTX, 8)
INV_PASSES(ddtx_16, INV_DDTX, 16)
INV_PASSES(fddt_4, INV_FDDT, 4)
INV_PASSES(fddt_8, INV_FDDT, 8)
INV_PASSES(fddt_16, INV_FDDT, 16)

// Indexed by [log2(size) - 2][DCT2, IDT, DST7, DCT8, DDTX, FDDT].
static const InvRowPass inv_row_passes[4][6] = {
    {inv_row_dct2_4, inv_row_idtx_4, inv_row_adst_4, inv_row_fdst_4, inv_row_ddtx_4, inv_row_fddt_4},
    {inv_row_dct2_8, inv_row_idtx_8, inv_row_adst_8, inv_row_fdst_8, inv_row_ddtx_8, inv_row_fddt_8},
    {inv_row_dct2_16, inv_row_idtx_16, inv_row_adst_16, inv_row_fdst_16, inv_row_ddtx_16, inv_row_fddt_16},
    {inv_row_dct2_32, inv_row_idtx_32, NULL, NULL, NULL, NULL},
};
static const InvColPass inv_col_passes[4][6] = {
    {inv_col_dct2_4, inv_col_idtx_4, inv_col_adst_4, inv_col_fdst_4, inv_col_ddtx_4, inv_col_fddt_4},
    {inv_col_dct2_8, inv_col_idtx_8, inv_col_adst_8, inv_col_fdst_8, inv_col_ddtx_8, inv_col_fddt_8},
    {inv_col_dct2_16, inv_col_idtx_16, inv_col_adst_16, inv_col_fdst_16, inv_col_ddtx_16, inv_col_fddt_16},
    {inv_col_dct2_32, inv_col_idtx_32, NULL, NULL, NULL, NULL},
};

void inv_txfm_neon(const tran_low_t* input, uint16_t* dest, int stride, const TxfmParam* txfm_param) {
    const TX_SIZE         tx_size         = txfm_param->tx_size;
    const PRIMARY_TX_TYPE primary_tx_type = txfm_param->primary_tx_type;
    const int             bd              = txfm_param->bd;

    if (bd > 12) {
        // Outside the range covered by the rounding-shift argument above.
        inv_txfm_c(input, dest, stride, txfm_param);
        return;
    }

    // 64-point sizes run the 32-point transform and repeat each output twice.
    const int width         = AVMMIN(MAX_TX_SIZE >> 1, tx_size_wide[tx_size]);
    const int height        = AVMMIN(MAX_TX_SIZE >> 1, tx_size_high[tx_size]);
    const int tx_wide_index = AVMMIN(MAX_TX_SIZE_LOG2 - 1, tx_size_wide_log2[tx_size]) - 2;
    const int tx_high_index = AVMMIN(MAX_TX_SIZE_LOG2 - 1, tx_size_high_log2[tx_size]) - 2;
    const int up_x          = tx_size_wide[tx_size] > width;
    const int up_y          = tx_size_high[tx_size] > height;

    if (txfm_param->lossless) {
        assert(primary_tx_type == DCT_DCT);
        av2_highbd_iwht4x4_add(input, dest, stride, txfm_param->eob, bd);
        return;
    }

    int tx_type_row = g_hor_tx_type[primary_tx_type];
    int tx_type_col = g_ver_tx_type[primary_tx_type];

    if (txfm_param->use_ddt) {
        const int use_ddt_row = (width == 4 && REPLACE_ADST4) || (width == 8 && REPLACE_ADST8) ||
            (width == 16 && REPLACE_ADST16);
        if (use_ddt_row && (tx_type_row == DST7 || tx_type_row == DCT8)) {
            tx_type_row = (tx_type_row == DST7) ? DDTX : FDDT;
        }
        const int use_ddt_col = (height == 4 && REPLACE_ADST4) || (height == 8 && REPLACE_ADST8) ||
            (height == 16 && REPLACE_ADST16);
        if (use_ddt_col && (tx_type_col == DST7 || tx_type_col == DCT8)) {
            tx_type_col = (tx_type_col == DST7) ? DDTX : FDDT;
        }
    }

    const InvRowPass row_pass = inv_row_passes[tx_wide_index][tx_type_row];
    const InvColPass col_pass = inv_col_passes[tx_high_index][tx_type_col];
    assert(row_pass != NULL && col_pass != NULL);

    const int sqrt2   = (tx_size_wide_log2[tx_size] + tx_size_high_log2[tx_size]) & 1;
    const int pix_max = bd == 10 ? 1023 : bd == 12 ? 4095 : 255;

    // Extent of the non-zero input: columns and rows rounded up to 4.
    int nz_cols = 0;
    int nz_rows = 0;
    {
        uint32x4_t col_any[8];
        for (int k = 0; k < width; k += 4) {
            col_any[k >> 2] = vdupq_n_u32(0);
        }
        for (int y = 0; y < height; y++) {
            uint32x4_t row_any = vdupq_n_u32(0);
            for (int k = 0; k < width; k += 4) {
                const uint32x4_t v = vreinterpretq_u32_s32(vld1q_s32(input + y * width + k));
                col_any[k >> 2]    = vorrq_u32(col_any[k >> 2], v);
                row_any            = vorrq_u32(row_any, v);
            }
            if (vmaxvq_u32(row_any)) {
                nz_rows = y + 1;
            }
        }
        for (int k = 0; k < width; k += 4) {
            if (vmaxvq_u32(col_any[k >> 2])) {
                nz_cols = k + 4;
            }
        }
        nz_rows = (nz_rows + 3) & ~3;
    }

    if (!nz_rows) {
        // All-zero block: dest is only clipped, as the C adds zeros.
        const int32x4_t zero[1] = {vdupq_n_s32(0)};
        for (int y = 0; y < (height << up_y); y++) {
            for (int x = 0; x < (width << up_x); x += 4) {
                inv_add_columns(zero, 1, dest + y * stride + x, stride, 0, 0, pix_max);
            }
        }
        return;
    }

    int32_t tmp[32 * 32];
    row_pass(input, tmp, height, nz_rows, nz_cols, sqrt2, inv_tx_shift[tx_size][0], bd);
    col_pass(tmp, dest, stride, width, nz_rows, up_x, up_y, inv_tx_shift[tx_size][1], bd, pix_max);
}
