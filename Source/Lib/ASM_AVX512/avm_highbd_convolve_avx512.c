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

#include <immintrin.h>
#include <stddef.h>

#include "config/av2_rtcd.h"

#include "avm_dsp/avm_dsp_common.h"
#include "avm_dsp/avm_filter.h"

// One 512-bit register holds 32 pixels: one row of 32, two rows of 16 or four rows of 8 (rows = 1, 2, 4)
static AVM_FORCE_INLINE __m512i hbd_load(const uint16_t* p, ptrdiff_t stride, const int rows) {
    if (rows == 1) {
        return _mm512_loadu_si512((const void*)p);
    }
    if (rows == 2) {
        return _mm512_inserti64x4(_mm512_castsi256_si512(_mm256_loadu_si256((const __m256i*)p)),
                                  _mm256_loadu_si256((const __m256i*)(p + stride)),
                                  1);
    }
    __m512i v = _mm512_castsi128_si512(_mm_loadu_si128((const __m128i*)p));
    v         = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i*)(p + stride)), 1);
    v         = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i*)(p + 2 * stride)), 2);
    return _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i*)(p + 3 * stride)), 3);
}

static AVM_FORCE_INLINE void hbd_store(uint16_t* p, ptrdiff_t stride, const int rows, __m512i v) {
    if (rows == 1) {
        _mm512_storeu_si512((void*)p, v);
    } else if (rows == 2) {
        _mm256_storeu_si256((__m256i*)p, _mm512_castsi512_si256(v));
        _mm256_storeu_si256((__m256i*)(p + stride), _mm512_extracti64x4_epi64(v, 1));
    } else {
        _mm_storeu_si128((__m128i*)p, _mm512_castsi512_si128(v));
        _mm_storeu_si128((__m128i*)(p + stride), _mm512_extracti32x4_epi32(v, 1));
        _mm_storeu_si128((__m128i*)(p + 2 * stride), _mm512_extracti32x4_epi32(v, 2));
        _mm_storeu_si128((__m128i*)(p + 3 * stride), _mm512_extracti32x4_epi32(v, 3));
    }
}

// taps = 8: the 4 coefficient pairs of the kernel; 4: (f2, f3) (f4, f5); 2: (f3, f4). Returns the index of the first
// used coefficient.
static AVM_FORCE_INLINE int hbd_pack_filter(const int16_t* filter, const int taps, __m512i* c) {
    const int first = taps == 8 ? 0 : (taps == 4 ? 2 : 3);
    for (int k = 0; k < taps / 2; k++) {
        c[k] = _mm512_set1_epi32((int32_t)((uint32_t)(uint16_t)filter[first + 2 * k] |
                                           ((uint32_t)(uint16_t)filter[first + 2 * k + 1] << 16)));
    }
    return first;
}

// 32 filtered pixels. s points to the first pixel under the first used coefficient.
static AVM_FORCE_INLINE __m512i hbd_filter_h(const uint16_t* s, ptrdiff_t stride, const int rows, const __m512i* c,
                                             const int taps, __m512i rounding, __m512i order, __m512i clip) {
    __m512i even = _mm512_madd_epi16(hbd_load(s, stride, rows), c[0]);
    __m512i odd  = _mm512_madd_epi16(hbd_load(s + 1, stride, rows), c[0]);
    for (int k = 1; k < taps / 2; k++) {
        even = _mm512_add_epi32(even, _mm512_madd_epi16(hbd_load(s + 2 * k, stride, rows), c[k]));
        odd  = _mm512_add_epi32(odd, _mm512_madd_epi16(hbd_load(s + 2 * k + 1, stride, rows), c[k]));
    }
    even = _mm512_srai_epi32(_mm512_add_epi32(even, rounding), FILTER_BITS);
    odd  = _mm512_srai_epi32(_mm512_add_epi32(odd, rounding), FILTER_BITS);
    // each lane: e0 e1 e2 e3 o0 o1 o2 o3 -> e0 o0 e1 o1 e2 o2 e3 o3
    return _mm512_min_epu16(_mm512_shuffle_epi8(_mm512_packus_epi32(even, odd), order), clip);
}

// 32 filtered pixels. s points to the first row under the first used coefficient.
static AVM_FORCE_INLINE __m512i hbd_filter_v(const uint16_t* s, ptrdiff_t stride, const int rows, const __m512i* c,
                                             const int taps, __m512i rounding, __m512i clip) {
    __m512i a  = hbd_load(s, stride, rows);
    __m512i b  = hbd_load(s + stride, stride, rows);
    __m512i lo = _mm512_madd_epi16(_mm512_unpacklo_epi16(a, b), c[0]);
    __m512i hi = _mm512_madd_epi16(_mm512_unpackhi_epi16(a, b), c[0]);
    for (int k = 1; k < taps / 2; k++) {
        a  = hbd_load(s + 2 * k * stride, stride, rows);
        b  = hbd_load(s + (2 * k + 1) * stride, stride, rows);
        lo = _mm512_add_epi32(lo, _mm512_madd_epi16(_mm512_unpacklo_epi16(a, b), c[k]));
        hi = _mm512_add_epi32(hi, _mm512_madd_epi16(_mm512_unpackhi_epi16(a, b), c[k]));
    }
    lo = _mm512_srai_epi32(_mm512_add_epi32(lo, rounding), FILTER_BITS);
    hi = _mm512_srai_epi32(_mm512_add_epi32(hi, rounding), FILTER_BITS);
    return _mm512_min_epu16(_mm512_packus_epi32(lo, hi), clip);
}

// w is a multiple of 8 and h >= 4. A last group of rows that does not fill the register is replaced by the last full
// group (the rows it shares with the previous group are written twice with the same values).
static AVM_FORCE_INLINE void hbd_convolve_avx512(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                                 ptrdiff_t dst_stride, const int16_t* filter, int w, int h, int bd,
                                                 const int taps, const int vert) {
    __m512i       c[4];
    const int     first    = hbd_pack_filter(filter, taps, c);
    const __m512i rounding = _mm512_set1_epi32((1 << FILTER_BITS) >> 1);
    const __m512i clip     = _mm512_set1_epi16(bd == 10 ? 1023 : (bd == 12 ? 4095 : 255));
    const __m512i order = _mm512_broadcast_i32x4(_mm_setr_epi8(0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15));

    src += (first - (SUBPEL_TAPS / 2 - 1)) * (vert ? src_stride : 1);

    int x = 0;
    for (; x + 32 <= w; x += 32) {
        for (int y = 0; y < h; y++) {
            const uint16_t* s = src + y * src_stride + x;
            const __m512i   r = vert ? hbd_filter_v(s, src_stride, 1, c, taps, rounding, clip)
                                     : hbd_filter_h(s, src_stride, 1, c, taps, rounding, order, clip);
            hbd_store(dst + y * dst_stride + x, dst_stride, 1, r);
        }
    }
    if (x + 16 <= w) {
        for (int y = 0; y < h; y += 2) {
            const int       yy = AVMMIN(y, h - 2);
            const uint16_t* s  = src + yy * src_stride + x;
            const __m512i   r  = vert ? hbd_filter_v(s, src_stride, 2, c, taps, rounding, clip)
                                      : hbd_filter_h(s, src_stride, 2, c, taps, rounding, order, clip);
            hbd_store(dst + yy * dst_stride + x, dst_stride, 2, r);
        }
        x += 16;
    }
    if (x + 8 <= w) {
        for (int y = 0; y < h; y += 4) {
            const int       yy = AVMMIN(y, h - 4);
            const uint16_t* s  = src + yy * src_stride + x;
            const __m512i   r  = vert ? hbd_filter_v(s, src_stride, 4, c, taps, rounding, clip)
                                      : hbd_filter_h(s, src_stride, 4, c, taps, rounding, order, clip);
            hbd_store(dst + yy * dst_stride + x, dst_stride, 4, r);
        }
    }
}

// Same kernel selection as the AVX2 version: 4 taps when only f2..f5 are used, 2 taps when only f3 and f4 are
static AVM_FORCE_INLINE int hbd_filter_taps(const int16_t* f) {
    if ((f[0] | f[1] | f[6] | f[7]) == 0 && (f[2] | f[5])) {
        return 4;
    }
    if (f[0] | f[1] | f[2]) {
        return 8;
    }
    return (f[5] | f[6] | f[7]) ? 0 : 2;
}

void avm_highbd_convolve8_horiz_avx512(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                       const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                       int w, int h, int bd) {
    const int taps = (x_step_q4 == 16 && filter_x[3] != 128 && !(w & 7) && h >= 4) ? hbd_filter_taps(filter_x) : 0;
    if (taps == 8) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_x, w, h, bd, 8, 0);
    } else if (taps == 4) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_x, w, h, bd, 4, 0);
    } else if (taps == 2) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_x, w, h, bd, 2, 0);
    } else {
        avm_highbd_convolve8_horiz_avx2(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
    }
}

void avm_highbd_convolve8_vert_avx512(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                      const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                      int w, int h, int bd) {
    const int taps = (y_step_q4 == 16 && filter_y[3] != 128 && !(w & 7) && h >= 4) ? hbd_filter_taps(filter_y) : 0;
    if (taps == 8) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_y, w, h, bd, 8, 1);
    } else if (taps == 4) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_y, w, h, bd, 4, 1);
    } else if (taps == 2) {
        hbd_convolve_avx512(src, src_stride, dst, dst_stride, filter_y, w, h, bd, 2, 1);
    } else {
        avm_highbd_convolve8_vert_avx2(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
    }
}
