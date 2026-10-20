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

// NEON forward primary transform, same output as fwd_txfm_c(). Each 1-D pass
// handles four lines at a time, one line per 32-bit lane, and evaluates the
// same integer expressions as the C kernels, so 32-bit wrap-around matches too.
#include <arm_neon.h>
#include <assert.h>
#include <string.h>

#include "config/av2_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "av2/common/av2_txfm.h"
#include "av2/common/common_data.h"
#include "av2/common/txb_common.h"
#include "transpose_neon.h"

// (vadd + sum of x[i] * m[i] for i < n) >> shift, n is 2 or a multiple of 4.
// The sum wraps like the C int arithmetic; the order of the terms does not
// change the result.
static AVM_FORCE_INLINE int32x4_t fwd_dot(const int32x4_t* x, const int* m, const int n, const int32x4_t vadd,
                                          const int32x4_t vshift) {
    if (n == 2) {
        return vshlq_s32(vmlaq_n_s32(vmlaq_n_s32(vadd, x[0], m[0]), x[1], m[1]), vshift);
    }
    if (n <= 8) {
        int32x4_t acc = vadd;
        for (int i = 0; i < n; i += 4) {
            const int32x4_t c = vld1q_s32(m + i);
            acc               = vmlaq_laneq_s32(acc, x[i + 0], c, 0);
            acc               = vmlaq_laneq_s32(acc, x[i + 1], c, 1);
            acc               = vmlaq_laneq_s32(acc, x[i + 2], c, 2);
            acc               = vmlaq_laneq_s32(acc, x[i + 3], c, 3);
        }
        return vshlq_s32(acc, vshift);
    }
    // Two chains for the long sums.
    int32x4_t c    = vld1q_s32(m);
    int32x4_t acc0 = vmlaq_laneq_s32(vadd, x[0], c, 0);
    int32x4_t acc1 = vmulq_laneq_s32(x[1], c, 1);
    acc0           = vmlaq_laneq_s32(acc0, x[2], c, 2);
    acc1           = vmlaq_laneq_s32(acc1, x[3], c, 3);
    for (int i = 4; i < n; i += 4) {
        c    = vld1q_s32(m + i);
        acc0 = vmlaq_laneq_s32(acc0, x[i + 0], c, 0);
        acc1 = vmlaq_laneq_s32(acc1, x[i + 1], c, 1);
        acc0 = vmlaq_laneq_s32(acc0, x[i + 2], c, 2);
        acc1 = vmlaq_laneq_s32(acc1, x[i + 3], c, 3);
    }
    return vshlq_s32(vaddq_s32(acc0, acc1), vshift);
}

// One butterfly stage of fwd_txfm_dct2_size*_c(): s[k] = x[k] + x[len-1-k]
// feeds the next stage, the differences give the outputs at the odd multiples
// of step below n_out.
static AVM_FORCE_INLINE void fwd_dct2_stage(const int32x4_t* x, int32x4_t* s, const int len, const int step,
                                            const int n, const int* mat, const int n_out, int32x4_t* out,
                                            const int32x4_t vadd, const int32x4_t vshift) {
    int32x4_t d[32];
    const int half = len >> 1;
    for (int k = 0; k < half; k++) {
        s[k] = vaddq_s32(x[k], x[len - 1 - k]);
        d[k] = vsubq_s32(x[k], x[len - 1 - k]);
    }
    for (int k = step; k < n_out; k += 2 * step) {
        out[k] = fwd_dot(d, mat + k * n, half, vadd, vshift);
    }
}

// DCT-II. Only the first n_out outputs are computed.
static AVM_FORCE_INLINE void fwd_dct2_neon(const int32x4_t* in, int32x4_t* out, const int n, const int* mat,
                                           const int n_out, const int32x4_t vadd, const int32x4_t vshift) {
    int32x4_t        s32[32], s16[16], s8[8], s4[4], s2[2];
    const int32x4_t* x = in;
    if (n >= 64) {
        fwd_dct2_stage(x, s32, 64, n / 64, n, mat, n_out, out, vadd, vshift);
        x = s32;
    }
    if (n >= 32) {
        fwd_dct2_stage(x, s16, 32, n / 32, n, mat, n_out, out, vadd, vshift);
        x = s16;
    }
    if (n >= 16) {
        fwd_dct2_stage(x, s8, 16, n / 16, n, mat, n_out, out, vadd, vshift);
        x = s8;
    }
    if (n >= 8) {
        fwd_dct2_stage(x, s4, 8, n / 8, n, mat, n_out, out, vadd, vshift);
        x = s4;
    }
    fwd_dct2_stage(x, s2, 4, n / 4, n, mat, n_out, out, vadd, vshift);
    out[0] = fwd_dot(s2, mat, 2, vadd, vshift);
    if (n / 2 < n_out) {
        out[n / 2] = fwd_dot(s2, mat + (n / 2) * n, 2, vadd, vshift);
    }
}

// Full matrix product, out[j] = sum_k in[k] * mat[j][k]. The flipped variant
// reads the matrix rows backwards, which is the same sum over reversed inputs.
static AVM_FORCE_INLINE void fwd_mat_neon(const int32x4_t* in, int32x4_t* out, const int n, const int* mat,
                                          const int flip, const int32x4_t vadd, const int32x4_t vshift) {
    int32x4_t x[16];
    for (int k = 0; k < n; k++) {
        x[k] = in[flip ? n - 1 - k : k];
    }
    for (int j = 0; j < n; j++) {
        out[j] = fwd_dot(x, mat + j * n, n, vadd, vshift);
    }
}

static AVM_FORCE_INLINE void fwd_idtx_neon(const int32x4_t* in, int32x4_t* out, const int n, const int32x4_t vadd,
                                           const int32x4_t vshift) {
    const int scale = n == 4 ? 128 : n == 8 ? 181 : n == 16 ? 256 : 362;
    for (int k = 0; k < n; k++) {
        out[k] = vshlq_s32(vmlaq_n_s32(vadd, in[k], scale), vshift);
    }
}

// 1-D types, numbered as in fwd_transform_1d_c().
enum { FWD_DCT2, FWD_IDTX, FWD_ADST, FWD_FDST, FWD_DDTX, FWD_FDDT };

static AVM_FORCE_INLINE const int* fwd_matrix(const int type, const int n) {
    if (type == FWD_DCT2) {
        return n == 4 ? tx_kernel_dct2_size4[FWD_TXFM][0]
            : n == 8  ? tx_kernel_dct2_size8[FWD_TXFM][0]
            : n == 16 ? tx_kernel_dct2_size16[FWD_TXFM][0]
            : n == 32 ? tx_kernel_dct2_size32[FWD_TXFM][0]
                      : tx_kernel_dct2_size64[FWD_TXFM][0];
    }
    if (type == FWD_ADST) {
        return n == 4 ? tx_kernel_adst_size4[FWD_TXFM][0]
            : n == 8  ? tx_kernel_adst_size8[FWD_TXFM][0]
                      : tx_kernel_adst_size16[FWD_TXFM][0];
    }
    if (type == FWD_FDST) {
        return n == 4 ? tx_kernel_fdst_size4[FWD_TXFM][0]
            : n == 8  ? tx_kernel_fdst_size8[FWD_TXFM][0]
                      : tx_kernel_fdst_size16[FWD_TXFM][0];
    }
    return n == 4 ? tx_kernel_ddtx_size4[FWD_TXFM][0]
        : n == 8  ? tx_kernel_ddtx_size8[FWD_TXFM][0]
                  : tx_kernel_ddtx_size16[FWD_TXFM][0];
}

// The 64-point DCT-II is only used with zero_line set: 32 outputs.
static AVM_FORCE_INLINE int fwd_n_out(const int n) {
    return n == 64 ? 32 : n;
}

static AVM_FORCE_INLINE void fwd_kernel(const int type, const int n, const int32x4_t* in, int32x4_t* out,
                                        const int32x4_t vadd, const int32x4_t vshift) {
    switch (type) {
    case FWD_DCT2:
        fwd_dct2_neon(in, out, n, fwd_matrix(type, n), fwd_n_out(n), vadd, vshift);
        break;
    case FWD_IDTX:
        fwd_idtx_neon(in, out, n, vadd, vshift);
        break;
    default:
        fwd_mat_neon(in, out, n, fwd_matrix(type, n), type == FWD_FDDT, vadd, vshift);
        break;
    }
}

// round_shift((int64_t)x * NewSqrt2, NewSqrt2Bits) truncated to 32 bits, as
// x + ((x * (NewSqrt2 - 4096) + 2048) >> 12). SQRDMULH by (NewSqrt2 - 4096) << 19
// computes (x * (NewSqrt2 - 4096) * 2^20 + 2^31) >> 32 without overflow, which
// is the same value.
static AVM_FORCE_INLINE int32x4_t fwd_scale_sqrt2(const int32x4_t x) {
    return vaddq_s32(x, vqrdmulhq_n_s32(x, (NewSqrt2 - (1 << NewSqrt2Bits)) << (31 - NewSqrt2Bits)));
}

// Stores the outputs of four lines as four rows (line-major, as the C kernels
// write dst): outputs below n_out, then zeros up to n_end.
static AVM_FORCE_INLINE void fwd_store_lines(const int32x4_t* out, int32_t* dst, const int stride, const int n_out,
                                             const int n_end) {
    for (int k = 0; k < n_out; k += 4) {
        int32x4_t t0, t1, t2, t3;
        transpose_elems_s32_4x4(out[k + 0], out[k + 1], out[k + 2], out[k + 3], &t0, &t1, &t2, &t3);
        vst1q_s32(dst + 0 * stride + k, t0);
        vst1q_s32(dst + 1 * stride + k, t1);
        vst1q_s32(dst + 2 * stride + k, t2);
        vst1q_s32(dst + 3 * stride + k, t3);
    }
    const int32x4_t zero = vdupq_n_s32(0);
    for (int k = n_out; k < n_end; k += 4) {
        vst1q_s32(dst + 0 * stride + k, zero);
        vst1q_s32(dst + 1 * stride + k, zero);
        vst1q_s32(dst + 2 * stride + k, zero);
        vst1q_s32(dst + 3 * stride + k, zero);
    }
}

// Column pass: four residual columns per iteration. buf holds one column of n
// entries per row; entries at and after n_out are never read.
static AVM_FORCE_INLINE void fwd_col_pass(const int type, const int n, const int16_t* resi, const int stride,
                                          int32_t* buf, const int width, const int shift) {
    const int32x4_t vadd   = vdupq_n_s32(shift > 0 ? 1 << (shift - 1) : 0);
    const int32x4_t vshift = vdupq_n_s32(-shift);
    for (int x = 0; x < width; x += 4) {
        int32x4_t in[64], out[64];
        for (int k = 0; k < n; k++) {
            in[k] = vmovl_s16(vld1_s16(resi + k * stride + x));
        }
        fwd_kernel(type, n, in, out, vadd, vshift);
        fwd_store_lines(out, buf + x * n, n, fwd_n_out(n), fwd_n_out(n));
    }
}

// Row pass: four rows of column outputs per iteration, written row-major and
// optionally scaled by sqrt(2).
static AVM_FORCE_INLINE void fwd_row_pass(const int type, const int n, const int32_t* buf, const int buf_stride,
                                          int32_t* coeff, const int lines, const int shift, const int scale) {
    const int32x4_t vadd   = vdupq_n_s32(shift > 0 ? 1 << (shift - 1) : 0);
    const int32x4_t vshift = vdupq_n_s32(-shift);
    const int       n_out  = fwd_n_out(n);
    for (int y = 0; y < lines; y += 4) {
        int32x4_t in[64], out[64];
        for (int k = 0; k < n; k++) {
            in[k] = vld1q_s32(buf + k * buf_stride + y);
        }
        fwd_kernel(type, n, in, out, vadd, vshift);
        if (scale) {
            for (int k = 0; k < n_out; k++) {
                out[k] = fwd_scale_sqrt2(out[k]);
            }
        }
        fwd_store_lines(out, coeff + y * n, n, n_out, n);
    }
}

typedef void (*FwdColPass)(const int16_t* resi, int stride, int32_t* buf, int width, int shift);
typedef void (*FwdRowPass)(const int32_t* buf, int buf_stride, int32_t* coeff, int lines, int shift, int scale);

#define FWD_PASSES(name, type, n)                                                                                     \
    static void fwd_col_##name(const int16_t* resi, int stride, int32_t* buf, int width, int shift) {                 \
        fwd_col_pass(type, n, resi, stride, buf, width, shift);                                                       \
    }                                                                                                                 \
    static void fwd_row_##name(const int32_t* buf, int buf_stride, int32_t* coeff, int lines, int shift, int scale) { \
        fwd_row_pass(type, n, buf, buf_stride, coeff, lines, shift, scale);                                           \
    }

FWD_PASSES(dct2_4, FWD_DCT2, 4)
FWD_PASSES(dct2_8, FWD_DCT2, 8)
FWD_PASSES(dct2_16, FWD_DCT2, 16)
FWD_PASSES(dct2_32, FWD_DCT2, 32)
FWD_PASSES(dct2_64, FWD_DCT2, 64)
FWD_PASSES(idtx_4, FWD_IDTX, 4)
FWD_PASSES(idtx_8, FWD_IDTX, 8)
FWD_PASSES(idtx_16, FWD_IDTX, 16)
FWD_PASSES(idtx_32, FWD_IDTX, 32)
FWD_PASSES(adst_4, FWD_ADST, 4)
FWD_PASSES(adst_8, FWD_ADST, 8)
FWD_PASSES(adst_16, FWD_ADST, 16)
FWD_PASSES(fdst_4, FWD_FDST, 4)
FWD_PASSES(fdst_8, FWD_FDST, 8)
FWD_PASSES(fdst_16, FWD_FDST, 16)
FWD_PASSES(ddtx_4, FWD_DDTX, 4)
FWD_PASSES(ddtx_8, FWD_DDTX, 8)
FWD_PASSES(ddtx_16, FWD_DDTX, 16)
FWD_PASSES(fddt_4, FWD_FDDT, 4)
FWD_PASSES(fddt_8, FWD_FDDT, 8)
FWD_PASSES(fddt_16, FWD_FDDT, 16)

// Indexed by [log2(size) - 2][DCT2, IDT, DST7, DCT8, DDTX, FDDT].
static const FwdColPass fwd_col_passes[5][6] = {
    {fwd_col_dct2_4, fwd_col_idtx_4, fwd_col_adst_4, fwd_col_fdst_4, fwd_col_ddtx_4, fwd_col_fddt_4},
    {fwd_col_dct2_8, fwd_col_idtx_8, fwd_col_adst_8, fwd_col_fdst_8, fwd_col_ddtx_8, fwd_col_fddt_8},
    {fwd_col_dct2_16, fwd_col_idtx_16, fwd_col_adst_16, fwd_col_fdst_16, fwd_col_ddtx_16, fwd_col_fddt_16},
    {fwd_col_dct2_32, fwd_col_idtx_32, NULL, NULL, NULL, NULL},
    {fwd_col_dct2_64, NULL, NULL, NULL, NULL, NULL},
};
static const FwdRowPass fwd_row_passes[5][6] = {
    {fwd_row_dct2_4, fwd_row_idtx_4, fwd_row_adst_4, fwd_row_fdst_4, fwd_row_ddtx_4, fwd_row_fddt_4},
    {fwd_row_dct2_8, fwd_row_idtx_8, fwd_row_adst_8, fwd_row_fdst_8, fwd_row_ddtx_8, fwd_row_fddt_8},
    {fwd_row_dct2_16, fwd_row_idtx_16, fwd_row_adst_16, fwd_row_fdst_16, fwd_row_ddtx_16, fwd_row_fddt_16},
    {fwd_row_dct2_32, fwd_row_idtx_32, NULL, NULL, NULL, NULL},
    {fwd_row_dct2_64, NULL, NULL, NULL, NULL, NULL},
};

void fwd_txfm_neon(const int16_t* resi, tran_low_t* coeff, int diff_stride, TxfmParam* txfm_param) {
    const TX_SIZE tx_size = txfm_param->tx_size;

    const int width  = tx_size_wide[tx_size];
    const int height = tx_size_high[tx_size];

    const int tx_wide_index = tx_size_wide_log2[tx_size] - 2;
    const int tx_high_index = tx_size_high_log2[tx_size] - 2;

    const PRIMARY_TX_TYPE primary_tx_type = txfm_param->primary_tx_type;

    if (txfm_param->lossless) {
        assert(primary_tx_type == DCT_DCT);
        av2_highbd_fwht4x4(resi, coeff, diff_stride);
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

    const int skip_width = width > 32 ? width - 32 : 0;
    const int nz_height  = height > 32 ? 32 : height;
    const int sqrt2      = (tx_size_wide_log2[tx_size] + tx_size_high_log2[tx_size]) & 1;

    const FwdColPass col_pass = fwd_col_passes[tx_high_index][tx_type_col];
    const FwdRowPass row_pass = fwd_row_passes[tx_wide_index][tx_type_row];
    assert(col_pass != NULL && row_pass != NULL);

    int32_t buf[MAX_TX_SQUARE];
    col_pass(resi, diff_stride, buf, width, fwd_tx_shift[tx_size][0]);
    // With width 64 the sqrt(2) scaling comes after the re-pack below, as in C.
    row_pass(buf, height, coeff, nz_height, fwd_tx_shift[tx_size][1], sqrt2 && !skip_width);
    if (nz_height < height) {
        memset(coeff + nz_height * width, 0, sizeof(*coeff) * (height - nz_height) * width);
    }

    if (skip_width) {
        // Re-pack the non-zero coefficients in the first 32x32 indices.
        for (int row = 1; row < height; ++row) {
            const int32_t*  src = coeff + row * width;
            int32_t*        dst = coeff + row * 32;
            const int32x4_t v0  = vld1q_s32(src + 0);
            const int32x4_t v1  = vld1q_s32(src + 4);
            const int32x4_t v2  = vld1q_s32(src + 8);
            const int32x4_t v3  = vld1q_s32(src + 12);
            const int32x4_t v4  = vld1q_s32(src + 16);
            const int32x4_t v5  = vld1q_s32(src + 20);
            const int32x4_t v6  = vld1q_s32(src + 24);
            const int32x4_t v7  = vld1q_s32(src + 28);
            vst1q_s32(dst + 0, v0);
            vst1q_s32(dst + 4, v1);
            vst1q_s32(dst + 8, v2);
            vst1q_s32(dst + 12, v3);
            vst1q_s32(dst + 16, v4);
            vst1q_s32(dst + 20, v5);
            vst1q_s32(dst + 24, v6);
            vst1q_s32(dst + 28, v7);
        }
        if (sqrt2) {
            const int n = AVMMIN(1024, width * height);
            for (int i = 0; i < n; i += 4) {
                vst1q_s32(coeff + i, fwd_scale_sqrt2(vld1q_s32(coeff + i)));
            }
        }
    }
}
