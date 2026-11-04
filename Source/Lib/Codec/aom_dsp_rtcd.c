// clang-format off
/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#define AOM_RTCD_C
#include "aom_dsp_rtcd.h"
#include "compute_sad_c.h"
#include "pic_analysis_process.h"
#include "temporal_filtering.h"
#include "compute_sad.h"
#include "motion_estimation.h"
#include "pic_operators.h"
#include "compute_mean.h"
#include "me_sad_calculation.h"
#include "pack_unpack_c.h"
#include "svt_threads.h"
#include "avm_compat/config/avm_dsp_rtcd.h"
#include "avm_compat/av2/encoder/encoder_utils.h"

/**************************************
 * Instruction Set Support
 **************************************/

/* Macros SET_* use local variable SvtCpuFlags flags and bool check_pointer_was_set */
#define SET_FUNCTION(ptr, func, flag)                             \
    if ((uintptr_t)NULL != (uintptr_t)(func) && (flags & (flag))) \
        ptr = func;
#ifdef ARCH_X86_64

#if EN_AVX512_SUPPORT
#define SET_FUNCTION_AVX512(ptr, avx512) SET_FUNCTION(ptr, avx512, SVT_CPU_FLAGS_AVX512F)
#else /* EN_AVX512_SUPPORT */
#define SET_FUNCTION_AVX512(ptr, avx512)
#endif /* EN_AVX512_SUPPORT */

#define SET_FUNCTIONS_X86(ptr, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512) \
    SET_FUNCTION(ptr, mmx, SVT_CPU_FLAGS_MMX)                                                   \
    SET_FUNCTION(ptr, sse, SVT_CPU_FLAGS_SSE)                                                   \
    SET_FUNCTION(ptr, sse2, SVT_CPU_FLAGS_SSE2)                                                 \
    SET_FUNCTION(ptr, sse3, SVT_CPU_FLAGS_SSE3)                                                 \
    SET_FUNCTION(ptr, ssse3, SVT_CPU_FLAGS_SSSE3)                                               \
    SET_FUNCTION(ptr, sse4_1, SVT_CPU_FLAGS_SSE4_1)                                             \
    SET_FUNCTION(ptr, sse4_2, SVT_CPU_FLAGS_SSE4_2)                                             \
    SET_FUNCTION(ptr, avx, SVT_CPU_FLAGS_AVX)                                                   \
    SET_FUNCTION(ptr, avx2, SVT_CPU_FLAGS_AVX2)                                                 \
    SET_FUNCTION_AVX512(ptr, avx512)
#elif defined ARCH_AARCH64

#if HAVE_ARM_CRC32
#define SET_FUNCTION_ARM_CRC32(ptr, crc32) SET_FUNCTION(ptr, crc32, SVT_CPU_FLAGS_ARM_CRC32)
#else
#define SET_FUNCTION_ARM_CRC32(ptr, crc32)
#endif // HAVE_ARM_CRC32

#if HAVE_NEON_DOTPROD
#define SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod) SET_FUNCTION(ptr, neon_dotprod, SVT_CPU_FLAGS_NEON_DOTPROD)
#else
#define SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod)
#endif // HAVE_NEON_DOTPROD

#if HAVE_NEON_I8MM
#define SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm) SET_FUNCTION(ptr, neon_i8mm, SVT_CPU_FLAGS_NEON_I8MM)
#else
#define SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm)
#endif // HAVE_NEON_I8MM

#if HAVE_SVE
#define SET_FUNCTION_SVE(ptr, sve) SET_FUNCTION(ptr, sve, SVT_CPU_FLAGS_SVE)
#define SET_FUNCTION_NEOVERSE_V2(ptr, neoverse_v2) SET_FUNCTION(ptr, neoverse_v2, SVT_CPU_FLAGS_NEOVERSE_V2)
#else
#define SET_FUNCTION_SVE(ptr, sve)
#define SET_FUNCTION_NEOVERSE_V2(ptr, neoverse_v2)
#endif // HAVE_SVE

#define SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2) \
    SET_FUNCTION(ptr, neon, SVT_CPU_FLAGS_NEON)                                      \
    SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod)                                    \
    SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm)                                          \
    SET_FUNCTION_SVE(ptr, sve)                                                      \
    SET_FUNCTION_NEOVERSE_V2(ptr, neoverse_v2)
#endif


#define CHECK_PTR_IS_NOT_SET(ptr)                                                         \
    if (check_pointer_was_set && (uintptr_t)NULL != (uintptr_t)ptr) {                     \
        SVT_ERROR("%s:%i: Pointer \"%s\" is set before!\n", __FILE__, SVT_LINE_NUM, #ptr); \
        assert(0);                                                                        \
    }

#define CHECK_PTR_IS_SET(ptr)                                                               \
    if ((uintptr_t)NULL == (uintptr_t)ptr) {                                                \
        SVT_ERROR("%s:%i: Pointer \"%s\" is not assigned!\n", __FILE__, SVT_LINE_NUM, #ptr); \
        assert(0);                                                                          \
    }

#define SET_FUNCTION_C(ptr, c)                                                           \
    if ((uintptr_t)NULL == (uintptr_t)c) {                                               \
        SVT_ERROR("%s:%i: Pointer \"%s\" on C is NULL!\n", __FILE__, SVT_LINE_NUM, #ptr); \
        assert(0);                                                                       \
    }                                                                                    \
    ptr = c;

#ifdef ARCH_X86_64
// general function dispatcher
#define SET_FUNCTIONS(ptr, c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512)  \
    do {                                                                                       \
        CHECK_PTR_IS_NOT_SET(ptr)                                                              \
        SET_FUNCTION_C(ptr, c)                                                                 \
        SET_FUNCTIONS_X86(ptr, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512) \
        CHECK_PTR_IS_SET(ptr)                                                                  \
    } while (0)

// special case when any optimization up to AVX2 is available
#if CONFIG_X86_AVX2_IS_GUARANTEED
// when AVX2 is guaranteed to be available - we can skip C function assignment
// and thus allow linker to strip C code from final binary to reduce size.
#define SET_FUNCTIONS_AVX2(ptr, c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512) \
    do {                                                                                           \
        CHECK_PTR_IS_NOT_SET(ptr)                                                                  \
        SET_FUNCTIONS_X86(ptr, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512)     \
        CHECK_PTR_IS_SET(ptr)                                                                      \
    } while (0)
#else
#define SET_FUNCTIONS_AVX2(ptr, c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512) \
    SET_FUNCTIONS(ptr, c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512)
#endif

#elif defined ARCH_AARCH64

// general function dispatcher
#define SET_FUNCTIONS(ptr, c, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2)      \
    do {                                                                            \
        CHECK_PTR_IS_NOT_SET(ptr)                                                   \
        SET_FUNCTION_C(ptr, c)                                                      \
        SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2) \
        CHECK_PTR_IS_SET(ptr)                                                       \
    } while (0)

// special case when Neon optimization is available
#if CONFIG_ARM_NEON_IS_GUARANTEED
// when Neon is guaranteed to be available - we can skip C function assignment
// and thus allow linker to strip C code from final binary to reduce size.
#define SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2) \
    do {                                                                            \
        CHECK_PTR_IS_NOT_SET(ptr)                                                   \
        SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2) \
        CHECK_PTR_IS_SET(ptr)                                                       \
    } while (0)
#else
#define SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2) \
    SET_FUNCTIONS(ptr, c, neon, neon_dotprod, neon_i8mm, sve, neoverse_v2)
#endif
#endif

#define SET_ONLY_C(ptr, c)        \
    do {                          \
        CHECK_PTR_IS_NOT_SET(ptr) \
        SET_FUNCTION_C(ptr, c)    \
        CHECK_PTR_IS_SET(ptr)     \
    } while (0)

#ifdef ARCH_X86_64
#define SET_SSE2(ptr, c, sse2)                                        SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, 0, 0)
#define SET_SSE2_SSSE3(ptr, c, sse2, ssse3)                           SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, ssse3, 0, 0, 0, 0, 0)
#define SET_SSE2_AVX2(ptr, c, sse2, avx2)                             SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, avx2, 0)
#define SET_SSE2_AVX512(ptr, c, sse2, avx512)                         SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, 0, avx512)
#define SET_SSE2_SSSE3_AVX2_AVX512(ptr, c, sse2, ssse3, avx2, avx512) SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, ssse3, 0, 0, 0, avx2, avx512)
#define SET_SSSE3(ptr, c, ssse3)                                      SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, ssse3, 0, 0, 0, 0, 0)
#define SET_SSSE3_AVX2(ptr, c, ssse3, avx2)                           SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, ssse3, 0, 0, 0, avx2, 0)
#define SET_SSE41(ptr, c, sse4_1)                                     SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, 0, 0)
#define SET_SSE41_AVX2(ptr, c, sse4_1, avx2)                          SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, avx2, 0)
#define SET_SSE41_AVX2_AVX512(ptr, c, sse4_1, avx2, avx512)           SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, avx2, avx512)
/* Keeps the C fallback even under CONFIG_X86_AVX2_IS_GUARANTEED: that contract
 * does not imply the SSE4_2 bit in a caller-supplied cpu mask. */
#define SET_SSE42(ptr, c, sse4_2)                                     SET_FUNCTIONS(ptr, c, 0, 0, 0, 0, 0, 0, sse4_2, 0, 0, 0)
#define SET_AVX2(ptr, c, avx2)                                        SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, 0, 0, 0, avx2, 0)
#define SET_AVX2_AVX512(ptr, c, avx2, avx512)                         SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, 0, 0, 0, avx2, avx512)
#define SET_SSE2_AVX2_AVX512(ptr, c, sse2, avx2, avx512)              SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, avx2, avx512)
#elif defined ARCH_AARCH64
#define SET_NEON(ptr, c, neon)                                        SET_FUNCTIONS_NEON(ptr, c, neon, 0, 0, 0, 0)
#define SET_NEON_NEON_DOTPROD(ptr, c, neon, neon_dotprod)             SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, 0, 0, 0)
#define SET_NEON_NEON_DOTPROD_NEON_I8MM(ptr, c, neon, neon_dotprod, neon_i8mm) SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, 0, 0)
#define SET_NEON_NEON_DOTPROD_SVE_NEOVERSE_V2(ptr, c, neon, neon_dotprod, sve, neoverse_v2)    SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, 0, sve, neoverse_v2)
#define SET_NEON_NEON_DOTPROD_SVE(ptr, c, neon, neon_dotprod, sve)    SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, 0, sve, 0)
#define SET_NEON_SVE(ptr, c, neon, sve)                               SET_FUNCTIONS_NEON(ptr, c, neon, 0, 0, sve, 0)
/* The Arm CRC32 extension is independent of Neon, so the C fallback is kept
 * even when Neon is guaranteed to be available. */
#define SET_ARM_CRC32(ptr, c, crc32)       \
    do {                                   \
        CHECK_PTR_IS_NOT_SET(ptr)          \
        SET_FUNCTION_C(ptr, c)             \
        SET_FUNCTION_ARM_CRC32(ptr, crc32) \
        CHECK_PTR_IS_SET(ptr)              \
    } while (0)
#endif

// Thread-safe RTCD initialization using lazily-initialized mutex
DEFINE_ONCE_MUTEX(rtcd_init_mutex);

void svt_aom_setup_rtcd_internal(SvtCpuFlags flags) {
    RUN_ONCE_MUTEX(rtcd_init_mutex);
    svt_block_on_mutex(rtcd_init_mutex);

    /* Avoid check that pointer is set double, after first setup. */
    static bool first_call_setup = true;
    bool        check_pointer_was_set = first_call_setup;
    first_call_setup = false;
    /** Should be done during library initialization,
        but for safe limiting cpu flags again. */
#if defined ARCH_X86_64 || defined ARCH_AARCH64
    flags &= svt_aom_get_cpu_flags_to_use();
#if defined ARCH_AARCH64 && CONFIG_ARM_NEON_IS_GUARANTEED
    // The C versions of Neon-optimized functions are not built, so Neon is
    // the lowest usable level.
    flags |= SVT_CPU_FLAGS_NEON;
#endif
#else
    flags = 0;
    //to use C: flags=0
#endif

#if defined ARCH_X86_64
    SET_AVX2(svt_aom_sse, svt_aom_sse_c, svt_aom_sse_avx2);
    SET_AVX2(svt_aom_highbd_sse, svt_aom_highbd_sse_c, svt_aom_highbd_sse_avx2);
    SET_AVX2(svt_av2_wedge_compute_delta_squares, svt_av2_wedge_compute_delta_squares_c, svt_av2_wedge_compute_delta_squares_avx2);
    SET_SSE2_AVX2(svt_av2_wedge_sign_from_residuals, svt_av2_wedge_sign_from_residuals_c, svt_av2_wedge_sign_from_residuals_sse2, svt_av2_wedge_sign_from_residuals_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2(svt_aom_highbd_quantize_b, svt_aom_highbd_quantize_b_c, svt_aom_highbd_quantize_b_sse4_1, svt_aom_highbd_quantize_b_avx2);
#endif
    SET_AVX2(av2_pre_quant, av2_pre_quant_c, av2_pre_quant_avx2);
    SET_AVX2(av2_decide_states, av2_decide_states_c, av2_decide_states_avx2);
    SET_AVX2(av2_update_nbr_diagonal, av2_update_nbr_diagonal_c, av2_update_nbr_diagonal_avx2);
    SET_AVX2(av2_update_states, av2_update_states_c, av2_update_states_avx2);
    SET_AVX2(av2_get_coeff_ctx, av2_get_coeff_ctx_c, av2_get_coeff_ctx_avx2);
    SET_AVX2(av2_get_rate_dist_def_luma, av2_get_rate_dist_def_luma_c, av2_get_rate_dist_def_luma_avx2);
    SET_AVX2(av2_get_rate_dist_lf_luma, av2_get_rate_dist_lf_luma_c, av2_get_rate_dist_lf_luma_avx2);
    SET_AVX2(av2_trellis_loop_diagonal_st8, av2_trellis_loop_diagonal_st8_c, av2_trellis_loop_diagonal_st8_avx2);
    SET_AVX2(av2_calc_block_eob_rate, av2_calc_block_eob_rate_c, av2_calc_block_eob_rate_avx2);
    SET_AVX2(av2_find_best_path, av2_find_best_path_c, av2_find_best_path_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_av2_highbd_quantize_b_qm, svt_aom_highbd_quantize_b_c, svt_av2_highbd_quantize_b_qm_avx2);
#endif
    SET_SSE41_AVX2(av2_highbd_quantize_fp, av2_highbd_quantize_fp_c, av2_highbd_quantize_fp_sse4_1, av2_highbd_quantize_fp_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_av2_highbd_quantize_fp_qm, svt_av2_highbd_quantize_fp_qm_c, svt_av2_highbd_quantize_fp_qm_avx2);
    SET_SSE2(svt_aom_highbd_mse16x16, svt_aom_highbd_mse16x16_c, svt_aom_highbd_mse16x16_sse2);
#endif
    // @Madhu Currently SIMD is supported only for highbd quant_b abd quant_fp functions.
    // SIMD needs to be supported for quant_b and quant_fp functions.
    SET_ONLY_C(svt_aom_quantize_b, svt_aom_quantize_b_c);
    SET_ONLY_C(svt_av2_quantize_b_qm, svt_aom_quantize_b_c);
    SET_ONLY_C(svt_av2_quantize_fp, svt_av2_quantize_fp_c);
    SET_ONLY_C(svt_av2_quantize_fp_32x32, svt_av2_quantize_fp_32x32_c);
    SET_ONLY_C(svt_av2_quantize_fp_64x64, svt_av2_quantize_fp_64x64_c);
    SET_ONLY_C(svt_av2_quantize_fp_qm, svt_av2_quantize_fp_qm_c);
    //SAD
    SET_SSE2_AVX2(svt_aom_mse16x16, svt_aom_mse16x16_c, svt_aom_mse16x16_sse2, svt_aom_mse16x16_avx2);
    SET_AVX2(svt_aom_sad4x4, svt_aom_sad4x4_c, svt_aom_sad4x4_avx2);
    SET_AVX2(svt_aom_sad4x4x4d, svt_aom_sad4x4x4d_c, svt_aom_sad4x4x4d_avx2);
    SET_AVX2(svt_aom_sad4x16, svt_aom_sad4x16_c, svt_aom_sad4x16_avx2);
    SET_AVX2(svt_aom_sad4x16x4d, svt_aom_sad4x16x4d_c, svt_aom_sad4x16x4d_avx2);
    SET_AVX2(svt_aom_sad4x8, svt_aom_sad4x8_c, svt_aom_sad4x8_avx2);
    SET_AVX2(svt_aom_sad4x8x4d, svt_aom_sad4x8x4d_c, svt_aom_sad4x8x4d_avx2);
    SET_AVX2(svt_aom_sad64x128x4d, svt_aom_sad64x128x4d_c, svt_aom_sad64x128x4d_avx2);
    SET_AVX2(svt_aom_sad64x16x4d, svt_aom_sad64x16x4d_c, svt_aom_sad64x16x4d_avx2);
    SET_AVX2(svt_aom_sad4x32x4d, svt_aom_sad4x32x4d_c, svt_aom_sad4x32x4d_avx2);
    SET_AVX2(svt_aom_sad32x4x4d, svt_aom_sad32x4x4d_c, svt_aom_sad32x4x4d_avx2);
    SET_AVX2(svt_aom_sad8x64x4d, svt_aom_sad8x64x4d_c, svt_aom_sad8x64x4d_avx2);
    SET_AVX2(svt_aom_sad64x8x4d, svt_aom_sad64x8x4d_c, svt_aom_sad64x8x4d_avx2);
    SET_AVX2(svt_aom_sad64x32x4d, svt_aom_sad64x32x4d_c, svt_aom_sad64x32x4d_avx2);
    SET_AVX2(svt_aom_sad64x64x4d, svt_aom_sad64x64x4d_c, svt_aom_sad64x64x4d_avx2);
    SET_AVX2(svt_aom_sad8x16, svt_aom_sad8x16_c, svt_aom_sad8x16_avx2);
    SET_AVX2(svt_aom_sad8x16x4d, svt_aom_sad8x16x4d_c, svt_aom_sad8x16x4d_avx2);
    SET_AVX2(svt_aom_sad8x32, svt_aom_sad8x32_c, svt_aom_sad8x32_avx2);
    SET_AVX2(svt_aom_sad8x32x4d, svt_aom_sad8x32x4d_c, svt_aom_sad8x32x4d_avx2);
    SET_AVX2(svt_aom_sad8x8, svt_aom_sad8x8_c, svt_aom_sad8x8_avx2);
    SET_AVX2(svt_aom_sad8x8x4d, svt_aom_sad8x8x4d_c, svt_aom_sad8x8x4d_avx2);
    SET_AVX2(svt_aom_sad16x4, svt_aom_sad16x4_c, svt_aom_sad16x4_avx2);
    SET_AVX2(svt_aom_sad16x4x4d, svt_aom_sad16x4x4d_c, svt_aom_sad16x4x4d_avx2);
    SET_AVX2(svt_aom_sad32x8, svt_aom_sad32x8_c, svt_aom_sad32x8_avx2);
    SET_AVX2(svt_aom_sad32x8x4d, svt_aom_sad32x8x4d_c, svt_aom_sad32x8x4d_avx2);
    SET_AVX2(svt_aom_sad16x64, svt_aom_sad16x64_c, svt_aom_sad16x64_avx2);
    SET_AVX2(svt_aom_sad16x64x4d, svt_aom_sad16x64x4d_c, svt_aom_sad16x64x4d_avx2);
    SET_AVX2(svt_aom_sad32x16, svt_aom_sad32x16_c, svt_aom_sad32x16_avx2);
    SET_AVX2(svt_aom_sad32x16x4d, svt_aom_sad32x16x4d_c, svt_aom_sad32x16x4d_avx2);
    SET_AVX2(svt_aom_sad16x32, svt_aom_sad16x32_c, svt_aom_sad16x32_avx2);
    SET_AVX2(svt_aom_sad16x32x4d, svt_aom_sad16x32x4d_c, svt_aom_sad16x32x4d_avx2);
    SET_AVX2(svt_aom_sad32x64, svt_aom_sad32x64_c, svt_aom_sad32x64_avx2);
    SET_AVX2(svt_aom_sad32x64x4d, svt_aom_sad32x64x4d_c, svt_aom_sad32x64x4d_avx2);
    SET_AVX2(svt_aom_sad32x32, svt_aom_sad32x32_c, svt_aom_sad32x32_avx2);
    SET_AVX2(svt_aom_sad32x32x4d, svt_aom_sad32x32x4d_c, svt_aom_sad32x32x4d_avx2);
    SET_AVX2(svt_aom_sad16x16, svt_aom_sad16x16_c, svt_aom_sad16x16_avx2);
    SET_AVX2(svt_aom_sad16x16x4d, svt_aom_sad16x16x4d_c, svt_aom_sad16x16x4d_avx2);
    SET_AVX2(svt_aom_sad16x8, svt_aom_sad16x8_c, svt_aom_sad16x8_avx2);
    SET_AVX2(svt_aom_sad16x8x4d, svt_aom_sad16x8x4d_c, svt_aom_sad16x8x4d_avx2);
    SET_AVX2(svt_aom_sad8x4, svt_aom_sad8x4_c, svt_aom_sad8x4_avx2);
    SET_AVX2(svt_aom_sad8x4x4d, svt_aom_sad8x4x4d_c, svt_aom_sad8x4x4d_avx2);
    SET_AVX2_AVX512(svt_aom_sad64x16, svt_aom_sad64x16_c, svt_aom_sad64x16_avx2, svt_aom_sad64x16_avx512);
    SET_AVX2(svt_aom_sad4x32, svt_aom_sad4x32_c, svt_aom_sad4x32_avx2);
    SET_AVX2(svt_aom_sad32x4, svt_aom_sad32x4_c, svt_aom_sad32x4_avx2);
    SET_AVX2(svt_aom_sad8x64, svt_aom_sad8x64_c, svt_aom_sad8x64_avx2);
    SET_AVX2(svt_aom_sad64x8, svt_aom_sad64x8_c, svt_aom_sad64x8_avx2);
    SET_AVX2_AVX512(svt_aom_sad64x32, svt_aom_sad64x32_c, svt_aom_sad64x32_avx2, svt_aom_sad64x32_avx512);
    SET_AVX2_AVX512(svt_aom_sad64x64, svt_aom_sad64x64_c, svt_aom_sad64x64_avx2, svt_aom_sad64x64_avx512);
    SET_AVX2_AVX512(svt_aom_sad64x128, svt_aom_sad64x128_c, svt_aom_sad64x128_avx2, svt_aom_sad64x128_avx512);
    SET_AVX2(svt_aom_sad256x256, svt_aom_sad256x256_c, svt_aom_sad256x256_avx2);
    SET_AVX2(svt_aom_sad256x256x4d, svt_aom_sad256x256x4d_c, svt_aom_sad256x256x4d_avx2);
    SET_AVX2(svt_aom_sad256x128, svt_aom_sad256x128_c, svt_aom_sad256x128_avx2);
    SET_AVX2(svt_aom_sad256x128x4d, svt_aom_sad256x128x4d_c, svt_aom_sad256x128x4d_avx2);
    SET_AVX2(svt_aom_sad128x256, svt_aom_sad128x256_c, svt_aom_sad128x256_avx2);
    SET_AVX2(svt_aom_sad128x256x4d, svt_aom_sad128x256x4d_c, svt_aom_sad128x256x4d_avx2);
    SET_AVX2_AVX512(svt_aom_sad128x128, svt_aom_sad128x128_c, svt_aom_sad128x128_avx2, svt_aom_sad128x128_avx512);
    SET_AVX2_AVX512(svt_aom_sad128x128x4d, svt_aom_sad128x128x4d_c, svt_aom_sad128x128x4d_avx2, svt_aom_sad128x128x4d_avx512);
    SET_AVX2_AVX512(svt_aom_sad128x64, svt_aom_sad128x64_c, svt_aom_sad128x64_avx2, svt_aom_sad128x64_avx512);
    SET_AVX2_AVX512(svt_aom_sad128x64x4d, svt_aom_sad128x64x4d_c, svt_aom_sad128x64x4d_avx2, svt_aom_sad128x64x4d_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_txb_init_levels, svt_av2_txb_init_levels_c, svt_av2_txb_init_levels_sse4_1, svt_av2_txb_init_levels_avx2, svt_av2_txb_init_levels_avx512);
    SET_SSE41(svt_av2_fwht4x4, svt_av2_fwht4x4_c, svt_av2_fwht4x4_sse4_1);
    SET_AVX2(svt_aom_satd, svt_aom_satd_c, svt_aom_satd_avx2);
    SET_AVX2(svt_av2_block_error, svt_av2_block_error_c, svt_av2_block_error_avx2);


    //VARIANCE
    SET_SSE2(svt_aom_variance4x4, svt_aom_variance4x4_c, svt_aom_variance4x4_sse2);
    SET_SSE2(svt_aom_variance4x8, svt_aom_variance4x8_c, svt_aom_variance4x8_sse2);
    SET_SSE2(svt_aom_variance4x16, svt_aom_variance4x16_c, svt_aom_variance4x16_sse2);
    SET_SSE2_AVX2(svt_aom_variance8x4, svt_aom_variance8x4_c, svt_aom_variance8x4_sse2, svt_aom_variance8x4_avx2);
    SET_SSE2_AVX2(svt_aom_variance8x8, svt_aom_variance8x8_c, svt_aom_variance8x8_sse2, svt_aom_variance8x8_avx2);
    SET_SSE2_AVX2(svt_aom_variance8x16, svt_aom_variance8x16_c, svt_aom_variance8x16_sse2, svt_aom_variance8x16_avx2);
    SET_SSE2_AVX2(svt_aom_variance8x32, svt_aom_variance8x32_c, svt_aom_variance8x32_sse2, svt_aom_variance8x32_avx2);
    SET_SSE2_AVX2(svt_aom_variance16x4, svt_aom_variance16x4_c, svt_aom_variance16x4_sse2, svt_aom_variance16x4_avx2);
    SET_SSE2_AVX2(svt_aom_variance16x8, svt_aom_variance16x8_c, svt_aom_variance16x8_sse2, svt_aom_variance16x8_avx2);
    SET_SSE2_AVX2(svt_aom_variance16x16, svt_aom_variance16x16_c, svt_aom_variance16x16_sse2, svt_aom_variance16x16_avx2);
    SET_SSE2_AVX2(svt_aom_variance16x32, svt_aom_variance16x32_c, svt_aom_variance16x32_sse2, svt_aom_variance16x32_avx2);
    SET_SSE2_AVX2(svt_aom_variance16x64, svt_aom_variance16x64_c, svt_aom_variance16x64_sse2, svt_aom_variance16x64_avx2);
    SET_SSE2_AVX2_AVX512(svt_aom_variance32x8, svt_aom_variance32x8_c, svt_aom_variance32x8_sse2, svt_aom_variance32x8_avx2, svt_aom_variance32x8_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance32x16, svt_aom_variance32x16_c, svt_aom_variance32x16_sse2, svt_aom_variance32x16_avx2, svt_aom_variance32x16_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance32x32, svt_aom_variance32x32_c, svt_aom_variance32x32_sse2, svt_aom_variance32x32_avx2, svt_aom_variance32x32_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance32x64, svt_aom_variance32x64_c, svt_aom_variance32x64_sse2, svt_aom_variance32x64_avx2, svt_aom_variance32x64_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance64x16, svt_aom_variance64x16_c, svt_aom_variance64x16_sse2, svt_aom_variance64x16_avx2, svt_aom_variance64x16_avx512);
    SET_SSE2(svt_aom_variance4x32, svt_aom_variance4x32_c, svt_aom_variance4x32_sse2);
    SET_SSE2_AVX2(svt_aom_variance32x4, svt_aom_variance32x4_c, svt_aom_variance32x4_sse2, svt_aom_variance32x4_avx2);
    SET_SSE2_AVX2(svt_aom_variance8x64, svt_aom_variance8x64_c, svt_aom_variance8x64_sse2, svt_aom_variance8x64_avx2);
    SET_SSE2_AVX2(svt_aom_variance64x8, svt_aom_variance64x8_c, svt_aom_variance64x8_sse2, svt_aom_variance64x8_avx2);
    SET_SSE2_AVX2_AVX512(svt_aom_variance64x32, svt_aom_variance64x32_c, svt_aom_variance64x32_sse2, svt_aom_variance64x32_avx2, svt_aom_variance64x32_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance64x64, svt_aom_variance64x64_c, svt_aom_variance64x64_sse2, svt_aom_variance64x64_avx2, svt_aom_variance64x64_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance64x128, svt_aom_variance64x128_c, svt_aom_variance64x128_sse2, svt_aom_variance64x128_avx2, svt_aom_variance64x128_avx512);
    SET_SSE2_AVX2_AVX512(svt_aom_variance128x64, svt_aom_variance128x64_c, svt_aom_variance128x64_sse2, svt_aom_variance128x64_avx2, svt_aom_variance128x64_avx512);
    SET_AVX2(svt_aom_variance256x256, svt_aom_variance256x256_c, svt_aom_variance256x256_avx2);
    SET_AVX2(svt_aom_variance256x128, svt_aom_variance256x128_c, svt_aom_variance256x128_avx2);
    SET_AVX2(svt_aom_variance128x256, svt_aom_variance128x256_c, svt_aom_variance128x256_avx2);
    SET_SSE2_AVX2_AVX512(svt_aom_variance128x128, svt_aom_variance128x128_c,svt_aom_variance128x128_sse2, svt_aom_variance128x128_avx2, svt_aom_variance128x128_avx512);

    //VARIANCEHBP
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_10_variance4x4, svt_aom_highbd_10_variance4x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance4x8, svt_aom_highbd_10_variance4x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance4x16, svt_aom_highbd_10_variance4x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x4, svt_aom_highbd_10_variance8x4_c);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance8x8, svt_aom_highbd_10_variance8x8_c, svt_aom_highbd_10_variance8x8_sse2, svt_aom_highbd_10_variance8x8_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance8x16, svt_aom_highbd_10_variance8x16_c, svt_aom_highbd_10_variance8x16_sse2, svt_aom_highbd_10_variance8x16_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance8x32, svt_aom_highbd_10_variance8x32_c, svt_aom_highbd_10_variance8x32_sse2, svt_aom_highbd_10_variance8x32_avx2);
    SET_SSE2(svt_aom_highbd_10_variance16x4, svt_aom_highbd_10_variance16x4_c, svt_aom_highbd_10_variance16x4_sse2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance16x8, svt_aom_highbd_10_variance16x8_c, svt_aom_highbd_10_variance16x8_sse2, svt_aom_highbd_10_variance16x8_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance16x16, svt_aom_highbd_10_variance16x16_c, svt_aom_highbd_10_variance16x16_sse2, svt_aom_highbd_10_variance16x16_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance16x32, svt_aom_highbd_10_variance16x32_c, svt_aom_highbd_10_variance16x32_sse2, svt_aom_highbd_10_variance16x32_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance16x64, svt_aom_highbd_10_variance16x64_c, svt_aom_highbd_10_variance16x64_sse2, svt_aom_highbd_10_variance16x64_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance32x8, svt_aom_highbd_10_variance32x8_c, svt_aom_highbd_10_variance32x8_sse2, svt_aom_highbd_10_variance32x8_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance32x16, svt_aom_highbd_10_variance32x16_c, svt_aom_highbd_10_variance32x16_sse2, svt_aom_highbd_10_variance32x16_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance32x32, svt_aom_highbd_10_variance32x32_c, svt_aom_highbd_10_variance32x32_sse2, svt_aom_highbd_10_variance32x32_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance32x64, svt_aom_highbd_10_variance32x64_c, svt_aom_highbd_10_variance32x64_sse2, svt_aom_highbd_10_variance32x64_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance64x16, svt_aom_highbd_10_variance64x16_c, svt_aom_highbd_10_variance64x16_sse2, svt_aom_highbd_10_variance64x16_avx2);
    SET_ONLY_C(svt_aom_highbd_10_variance4x32, svt_aom_highbd_10_variance4x32_c);
    SET_SSE2(svt_aom_highbd_10_variance32x4, svt_aom_highbd_10_variance32x4_c, svt_aom_highbd_10_variance32x4_sse2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance8x64, svt_aom_highbd_10_variance8x64_c, svt_aom_highbd_10_variance8x64_sse2, svt_aom_highbd_10_variance8x64_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance64x8, svt_aom_highbd_10_variance64x8_c, svt_aom_highbd_10_variance64x8_sse2, svt_aom_highbd_10_variance64x8_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance64x32, svt_aom_highbd_10_variance64x32_c, svt_aom_highbd_10_variance64x32_sse2, svt_aom_highbd_10_variance64x32_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance64x64, svt_aom_highbd_10_variance64x64_c, svt_aom_highbd_10_variance64x64_sse2, svt_aom_highbd_10_variance64x64_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance64x128, svt_aom_highbd_10_variance64x128_c, svt_aom_highbd_10_variance64x128_sse2, svt_aom_highbd_10_variance64x128_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance128x64, svt_aom_highbd_10_variance128x64_c, svt_aom_highbd_10_variance128x64_sse2, svt_aom_highbd_10_variance128x64_avx2);
    SET_SSE2_AVX2(svt_aom_highbd_10_variance128x128, svt_aom_highbd_10_variance128x128_c, svt_aom_highbd_10_variance128x128_sse2, svt_aom_highbd_10_variance128x128_avx2);
    SET_AVX2(svt_aom_highbd_10_variance256x256, svt_aom_highbd_10_variance256x256_c, svt_aom_highbd_10_variance256x256_avx2);
    SET_AVX2(svt_aom_highbd_10_variance256x128, svt_aom_highbd_10_variance256x128_c, svt_aom_highbd_10_variance256x128_avx2);
    SET_AVX2(svt_aom_highbd_10_variance128x256, svt_aom_highbd_10_variance128x256_c, svt_aom_highbd_10_variance128x256_avx2);
#endif

    // AVM's per-size variance set (avm_dsp/variance.c + the ASM_* trees), used by AV2 motion
    // search through svt_get_avm_vfp(). Not under CONFIG_ENABLE_HIGH_BIT_DEPTH: the 8-bit half
    // drives ordinary 8-bit content.
    SET_SSE2_AVX2(avm_highbd_8_variance64x16, avm_highbd_8_variance64x16_c, avm_highbd_8_variance64x16_sse2, avm_highbd_8_variance64x16_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance16x64, avm_highbd_8_variance16x64_c, avm_highbd_8_variance16x64_sse2, avm_highbd_8_variance16x64_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance32x8, avm_highbd_8_variance32x8_c, avm_highbd_8_variance32x8_sse2, avm_highbd_8_variance32x8_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance8x32, avm_highbd_8_variance8x32_c, avm_highbd_8_variance8x32_sse2, avm_highbd_8_variance8x32_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance16x4, avm_highbd_8_variance16x4_c, avm_highbd_8_variance16x4_sse2, avm_highbd_8_variance16x4_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance4x16, avm_highbd_8_variance4x16_c, avm_highbd_8_variance4x16_sse2, avm_highbd_8_variance4x16_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance32x16, avm_highbd_8_variance32x16_c, avm_highbd_8_variance32x16_sse2, avm_highbd_8_variance32x16_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance16x32, avm_highbd_8_variance16x32_c, avm_highbd_8_variance16x32_sse2, avm_highbd_8_variance16x32_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance64x32, avm_highbd_8_variance64x32_c, avm_highbd_8_variance64x32_sse2, avm_highbd_8_variance64x32_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance32x64, avm_highbd_8_variance32x64_c, avm_highbd_8_variance32x64_sse2, avm_highbd_8_variance32x64_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance32x32, avm_highbd_8_variance32x32_c, avm_highbd_8_variance32x32_sse2, avm_highbd_8_variance32x32_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance64x64, avm_highbd_8_variance64x64_c, avm_highbd_8_variance64x64_sse2, avm_highbd_8_variance64x64_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance16x16, avm_highbd_8_variance16x16_c, avm_highbd_8_variance16x16_sse2, avm_highbd_8_variance16x16_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance16x8, avm_highbd_8_variance16x8_c, avm_highbd_8_variance16x8_sse2, avm_highbd_8_variance16x8_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance8x16, avm_highbd_8_variance8x16_c, avm_highbd_8_variance8x16_sse2, avm_highbd_8_variance8x16_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance8x8, avm_highbd_8_variance8x8_c, avm_highbd_8_variance8x8_sse2, avm_highbd_8_variance8x8_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance8x4, avm_highbd_8_variance8x4_c, avm_highbd_8_variance8x4_sse2, avm_highbd_8_variance8x4_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance4x8, avm_highbd_8_variance4x8_c, avm_highbd_8_variance4x8_sse2, avm_highbd_8_variance4x8_avx2);
    SET_SSE2(avm_highbd_8_variance4x4, avm_highbd_8_variance4x4_c, avm_highbd_8_variance4x4_sse2);
    SET_SSE2_AVX2(avm_highbd_8_variance128x128, avm_highbd_8_variance128x128_c, avm_highbd_8_variance128x128_sse2, avm_highbd_8_variance128x128_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance128x64, avm_highbd_8_variance128x64_c, avm_highbd_8_variance128x64_sse2, avm_highbd_8_variance128x64_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance64x128, avm_highbd_8_variance64x128_c, avm_highbd_8_variance64x128_sse2, avm_highbd_8_variance64x128_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance64x8, avm_highbd_8_variance64x8_c, avm_highbd_8_variance64x8_sse2, avm_highbd_8_variance64x8_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance8x64, avm_highbd_8_variance8x64_c, avm_highbd_8_variance8x64_sse2, avm_highbd_8_variance8x64_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance32x4, avm_highbd_8_variance32x4_c, avm_highbd_8_variance32x4_sse2, avm_highbd_8_variance32x4_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance4x32, avm_highbd_8_variance4x32_c, avm_highbd_8_variance4x32_sse2, avm_highbd_8_variance4x32_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance128x256, avm_highbd_8_variance128x256_c, avm_highbd_8_variance128x256_sse2, avm_highbd_8_variance128x256_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance256x128, avm_highbd_8_variance256x128_c, avm_highbd_8_variance256x128_sse2, avm_highbd_8_variance256x128_avx2);
    SET_SSE2_AVX2(avm_highbd_8_variance256x256, avm_highbd_8_variance256x256_c, avm_highbd_8_variance256x256_sse2, avm_highbd_8_variance256x256_avx2);

    SET_SSE2_AVX2(avm_highbd_10_variance64x16, avm_highbd_10_variance64x16_c, avm_highbd_10_variance64x16_sse2, avm_highbd_10_variance64x16_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance16x64, avm_highbd_10_variance16x64_c, avm_highbd_10_variance16x64_sse2, avm_highbd_10_variance16x64_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance32x8, avm_highbd_10_variance32x8_c, avm_highbd_10_variance32x8_sse2, avm_highbd_10_variance32x8_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance8x32, avm_highbd_10_variance8x32_c, avm_highbd_10_variance8x32_sse2, avm_highbd_10_variance8x32_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance16x4, avm_highbd_10_variance16x4_c, avm_highbd_10_variance16x4_sse2, avm_highbd_10_variance16x4_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance4x16, avm_highbd_10_variance4x16_c, avm_highbd_10_variance4x16_sse2, avm_highbd_10_variance4x16_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance32x16, avm_highbd_10_variance32x16_c, avm_highbd_10_variance32x16_sse2, avm_highbd_10_variance32x16_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance16x32, avm_highbd_10_variance16x32_c, avm_highbd_10_variance16x32_sse2, avm_highbd_10_variance16x32_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance64x32, avm_highbd_10_variance64x32_c, avm_highbd_10_variance64x32_sse2, avm_highbd_10_variance64x32_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance32x64, avm_highbd_10_variance32x64_c, avm_highbd_10_variance32x64_sse2, avm_highbd_10_variance32x64_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance32x32, avm_highbd_10_variance32x32_c, avm_highbd_10_variance32x32_sse2, avm_highbd_10_variance32x32_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance64x64, avm_highbd_10_variance64x64_c, avm_highbd_10_variance64x64_sse2, avm_highbd_10_variance64x64_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance16x16, avm_highbd_10_variance16x16_c, avm_highbd_10_variance16x16_sse2, avm_highbd_10_variance16x16_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance16x8, avm_highbd_10_variance16x8_c, avm_highbd_10_variance16x8_sse2, avm_highbd_10_variance16x8_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance8x16, avm_highbd_10_variance8x16_c, avm_highbd_10_variance8x16_sse2, avm_highbd_10_variance8x16_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance8x8, avm_highbd_10_variance8x8_c, avm_highbd_10_variance8x8_sse2, avm_highbd_10_variance8x8_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance8x4, avm_highbd_10_variance8x4_c, avm_highbd_10_variance8x4_sse2, avm_highbd_10_variance8x4_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance4x8, avm_highbd_10_variance4x8_c, avm_highbd_10_variance4x8_sse2, avm_highbd_10_variance4x8_avx2);
    SET_SSE2(avm_highbd_10_variance4x4, avm_highbd_10_variance4x4_c, avm_highbd_10_variance4x4_sse2);
    SET_SSE2_AVX2(avm_highbd_10_variance128x128, avm_highbd_10_variance128x128_c, avm_highbd_10_variance128x128_sse2, avm_highbd_10_variance128x128_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance128x64, avm_highbd_10_variance128x64_c, avm_highbd_10_variance128x64_sse2, avm_highbd_10_variance128x64_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance64x128, avm_highbd_10_variance64x128_c, avm_highbd_10_variance64x128_sse2, avm_highbd_10_variance64x128_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance64x8, avm_highbd_10_variance64x8_c, avm_highbd_10_variance64x8_sse2, avm_highbd_10_variance64x8_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance8x64, avm_highbd_10_variance8x64_c, avm_highbd_10_variance8x64_sse2, avm_highbd_10_variance8x64_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance32x4, avm_highbd_10_variance32x4_c, avm_highbd_10_variance32x4_sse2, avm_highbd_10_variance32x4_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance4x32, avm_highbd_10_variance4x32_c, avm_highbd_10_variance4x32_sse2, avm_highbd_10_variance4x32_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance128x256, avm_highbd_10_variance128x256_c, avm_highbd_10_variance128x256_sse2, avm_highbd_10_variance128x256_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance256x128, avm_highbd_10_variance256x128_c, avm_highbd_10_variance256x128_sse2, avm_highbd_10_variance256x128_avx2);
    SET_SSE2_AVX2(avm_highbd_10_variance256x256, avm_highbd_10_variance256x256_c, avm_highbd_10_variance256x256_sse2, avm_highbd_10_variance256x256_avx2);

    SET_SSSE3_AVX2(avm_highbd_masked_sad64x16, avm_highbd_masked_sad64x16_c, avm_highbd_masked_sad64x16_ssse3, avm_highbd_masked_sad64x16_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad16x64, avm_highbd_masked_sad16x64_c, avm_highbd_masked_sad16x64_ssse3, avm_highbd_masked_sad16x64_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad32x8, avm_highbd_masked_sad32x8_c, avm_highbd_masked_sad32x8_ssse3, avm_highbd_masked_sad32x8_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad8x32, avm_highbd_masked_sad8x32_c, avm_highbd_masked_sad8x32_ssse3, avm_highbd_masked_sad8x32_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad16x4, avm_highbd_masked_sad16x4_c, avm_highbd_masked_sad16x4_ssse3, avm_highbd_masked_sad16x4_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad4x16, avm_highbd_masked_sad4x16_c, avm_highbd_masked_sad4x16_ssse3, avm_highbd_masked_sad4x16_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad32x16, avm_highbd_masked_sad32x16_c, avm_highbd_masked_sad32x16_ssse3, avm_highbd_masked_sad32x16_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad16x32, avm_highbd_masked_sad16x32_c, avm_highbd_masked_sad16x32_ssse3, avm_highbd_masked_sad16x32_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad64x32, avm_highbd_masked_sad64x32_c, avm_highbd_masked_sad64x32_ssse3, avm_highbd_masked_sad64x32_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad32x64, avm_highbd_masked_sad32x64_c, avm_highbd_masked_sad32x64_ssse3, avm_highbd_masked_sad32x64_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad32x32, avm_highbd_masked_sad32x32_c, avm_highbd_masked_sad32x32_ssse3, avm_highbd_masked_sad32x32_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad64x64, avm_highbd_masked_sad64x64_c, avm_highbd_masked_sad64x64_ssse3, avm_highbd_masked_sad64x64_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad16x16, avm_highbd_masked_sad16x16_c, avm_highbd_masked_sad16x16_ssse3, avm_highbd_masked_sad16x16_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad16x8, avm_highbd_masked_sad16x8_c, avm_highbd_masked_sad16x8_ssse3, avm_highbd_masked_sad16x8_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad8x16, avm_highbd_masked_sad8x16_c, avm_highbd_masked_sad8x16_ssse3, avm_highbd_masked_sad8x16_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad8x8, avm_highbd_masked_sad8x8_c, avm_highbd_masked_sad8x8_ssse3, avm_highbd_masked_sad8x8_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad8x4, avm_highbd_masked_sad8x4_c, avm_highbd_masked_sad8x4_ssse3, avm_highbd_masked_sad8x4_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad4x8, avm_highbd_masked_sad4x8_c, avm_highbd_masked_sad4x8_ssse3, avm_highbd_masked_sad4x8_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad4x4, avm_highbd_masked_sad4x4_c, avm_highbd_masked_sad4x4_ssse3, avm_highbd_masked_sad4x4_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad128x128, avm_highbd_masked_sad128x128_c, avm_highbd_masked_sad128x128_ssse3, avm_highbd_masked_sad128x128_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad128x64, avm_highbd_masked_sad128x64_c, avm_highbd_masked_sad128x64_ssse3, avm_highbd_masked_sad128x64_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad64x128, avm_highbd_masked_sad64x128_c, avm_highbd_masked_sad64x128_ssse3, avm_highbd_masked_sad64x128_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad64x8, avm_highbd_masked_sad64x8_c, avm_highbd_masked_sad64x8_ssse3, avm_highbd_masked_sad64x8_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad8x64, avm_highbd_masked_sad8x64_c, avm_highbd_masked_sad8x64_ssse3, avm_highbd_masked_sad8x64_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad32x4, avm_highbd_masked_sad32x4_c, avm_highbd_masked_sad32x4_ssse3, avm_highbd_masked_sad32x4_avx2);
    SET_SSSE3_AVX2(avm_highbd_masked_sad4x32, avm_highbd_masked_sad4x32_c, avm_highbd_masked_sad4x32_ssse3, avm_highbd_masked_sad4x32_avx2);
    SET_AVX2(avm_highbd_masked_sad128x256, avm_highbd_masked_sad128x256_c, avm_highbd_masked_sad128x256_avx2);
    SET_AVX2(avm_highbd_masked_sad256x128, avm_highbd_masked_sad256x128_c, avm_highbd_masked_sad256x128_avx2);
    SET_AVX2(avm_highbd_masked_sad256x256, avm_highbd_masked_sad256x256_c, avm_highbd_masked_sad256x256_avx2);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance64x16, avm_highbd_8_masked_sub_pixel_variance64x16_c, avm_highbd_8_masked_sub_pixel_variance64x16_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance16x64, avm_highbd_8_masked_sub_pixel_variance16x64_c, avm_highbd_8_masked_sub_pixel_variance16x64_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance32x8, avm_highbd_8_masked_sub_pixel_variance32x8_c, avm_highbd_8_masked_sub_pixel_variance32x8_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance8x32, avm_highbd_8_masked_sub_pixel_variance8x32_c, avm_highbd_8_masked_sub_pixel_variance8x32_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance16x4, avm_highbd_8_masked_sub_pixel_variance16x4_c, avm_highbd_8_masked_sub_pixel_variance16x4_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance4x16, avm_highbd_8_masked_sub_pixel_variance4x16_c, avm_highbd_8_masked_sub_pixel_variance4x16_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance32x16, avm_highbd_8_masked_sub_pixel_variance32x16_c, avm_highbd_8_masked_sub_pixel_variance32x16_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance16x32, avm_highbd_8_masked_sub_pixel_variance16x32_c, avm_highbd_8_masked_sub_pixel_variance16x32_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance64x32, avm_highbd_8_masked_sub_pixel_variance64x32_c, avm_highbd_8_masked_sub_pixel_variance64x32_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance32x64, avm_highbd_8_masked_sub_pixel_variance32x64_c, avm_highbd_8_masked_sub_pixel_variance32x64_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance32x32, avm_highbd_8_masked_sub_pixel_variance32x32_c, avm_highbd_8_masked_sub_pixel_variance32x32_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance64x64, avm_highbd_8_masked_sub_pixel_variance64x64_c, avm_highbd_8_masked_sub_pixel_variance64x64_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance16x16, avm_highbd_8_masked_sub_pixel_variance16x16_c, avm_highbd_8_masked_sub_pixel_variance16x16_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance16x8, avm_highbd_8_masked_sub_pixel_variance16x8_c, avm_highbd_8_masked_sub_pixel_variance16x8_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance8x16, avm_highbd_8_masked_sub_pixel_variance8x16_c, avm_highbd_8_masked_sub_pixel_variance8x16_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance8x8, avm_highbd_8_masked_sub_pixel_variance8x8_c, avm_highbd_8_masked_sub_pixel_variance8x8_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance8x4, avm_highbd_8_masked_sub_pixel_variance8x4_c, avm_highbd_8_masked_sub_pixel_variance8x4_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance4x8, avm_highbd_8_masked_sub_pixel_variance4x8_c, avm_highbd_8_masked_sub_pixel_variance4x8_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance4x4, avm_highbd_8_masked_sub_pixel_variance4x4_c, avm_highbd_8_masked_sub_pixel_variance4x4_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance128x128, avm_highbd_8_masked_sub_pixel_variance128x128_c, avm_highbd_8_masked_sub_pixel_variance128x128_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance128x64, avm_highbd_8_masked_sub_pixel_variance128x64_c, avm_highbd_8_masked_sub_pixel_variance128x64_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance64x128, avm_highbd_8_masked_sub_pixel_variance64x128_c, avm_highbd_8_masked_sub_pixel_variance64x128_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance64x8, avm_highbd_8_masked_sub_pixel_variance64x8_c, avm_highbd_8_masked_sub_pixel_variance64x8_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance8x64, avm_highbd_8_masked_sub_pixel_variance8x64_c, avm_highbd_8_masked_sub_pixel_variance8x64_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance32x4, avm_highbd_8_masked_sub_pixel_variance32x4_c, avm_highbd_8_masked_sub_pixel_variance32x4_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance4x32, avm_highbd_8_masked_sub_pixel_variance4x32_c, avm_highbd_8_masked_sub_pixel_variance4x32_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance128x256, avm_highbd_8_masked_sub_pixel_variance128x256_c, avm_highbd_8_masked_sub_pixel_variance128x256_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance256x128, avm_highbd_8_masked_sub_pixel_variance256x128_c, avm_highbd_8_masked_sub_pixel_variance256x128_ssse3);
    SET_SSSE3(avm_highbd_8_masked_sub_pixel_variance256x256, avm_highbd_8_masked_sub_pixel_variance256x256_c, avm_highbd_8_masked_sub_pixel_variance256x256_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance64x16, avm_highbd_10_masked_sub_pixel_variance64x16_c, avm_highbd_10_masked_sub_pixel_variance64x16_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance16x64, avm_highbd_10_masked_sub_pixel_variance16x64_c, avm_highbd_10_masked_sub_pixel_variance16x64_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance32x8, avm_highbd_10_masked_sub_pixel_variance32x8_c, avm_highbd_10_masked_sub_pixel_variance32x8_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance8x32, avm_highbd_10_masked_sub_pixel_variance8x32_c, avm_highbd_10_masked_sub_pixel_variance8x32_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance16x4, avm_highbd_10_masked_sub_pixel_variance16x4_c, avm_highbd_10_masked_sub_pixel_variance16x4_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance4x16, avm_highbd_10_masked_sub_pixel_variance4x16_c, avm_highbd_10_masked_sub_pixel_variance4x16_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance32x16, avm_highbd_10_masked_sub_pixel_variance32x16_c, avm_highbd_10_masked_sub_pixel_variance32x16_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance16x32, avm_highbd_10_masked_sub_pixel_variance16x32_c, avm_highbd_10_masked_sub_pixel_variance16x32_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance64x32, avm_highbd_10_masked_sub_pixel_variance64x32_c, avm_highbd_10_masked_sub_pixel_variance64x32_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance32x64, avm_highbd_10_masked_sub_pixel_variance32x64_c, avm_highbd_10_masked_sub_pixel_variance32x64_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance32x32, avm_highbd_10_masked_sub_pixel_variance32x32_c, avm_highbd_10_masked_sub_pixel_variance32x32_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance64x64, avm_highbd_10_masked_sub_pixel_variance64x64_c, avm_highbd_10_masked_sub_pixel_variance64x64_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance16x16, avm_highbd_10_masked_sub_pixel_variance16x16_c, avm_highbd_10_masked_sub_pixel_variance16x16_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance16x8, avm_highbd_10_masked_sub_pixel_variance16x8_c, avm_highbd_10_masked_sub_pixel_variance16x8_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance8x16, avm_highbd_10_masked_sub_pixel_variance8x16_c, avm_highbd_10_masked_sub_pixel_variance8x16_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance8x8, avm_highbd_10_masked_sub_pixel_variance8x8_c, avm_highbd_10_masked_sub_pixel_variance8x8_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance8x4, avm_highbd_10_masked_sub_pixel_variance8x4_c, avm_highbd_10_masked_sub_pixel_variance8x4_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance4x8, avm_highbd_10_masked_sub_pixel_variance4x8_c, avm_highbd_10_masked_sub_pixel_variance4x8_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance4x4, avm_highbd_10_masked_sub_pixel_variance4x4_c, avm_highbd_10_masked_sub_pixel_variance4x4_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance128x128, avm_highbd_10_masked_sub_pixel_variance128x128_c, avm_highbd_10_masked_sub_pixel_variance128x128_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance128x64, avm_highbd_10_masked_sub_pixel_variance128x64_c, avm_highbd_10_masked_sub_pixel_variance128x64_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance64x128, avm_highbd_10_masked_sub_pixel_variance64x128_c, avm_highbd_10_masked_sub_pixel_variance64x128_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance64x8, avm_highbd_10_masked_sub_pixel_variance64x8_c, avm_highbd_10_masked_sub_pixel_variance64x8_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance8x64, avm_highbd_10_masked_sub_pixel_variance8x64_c, avm_highbd_10_masked_sub_pixel_variance8x64_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance32x4, avm_highbd_10_masked_sub_pixel_variance32x4_c, avm_highbd_10_masked_sub_pixel_variance32x4_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance4x32, avm_highbd_10_masked_sub_pixel_variance4x32_c, avm_highbd_10_masked_sub_pixel_variance4x32_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance128x256, avm_highbd_10_masked_sub_pixel_variance128x256_c, avm_highbd_10_masked_sub_pixel_variance128x256_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance256x128, avm_highbd_10_masked_sub_pixel_variance256x128_c, avm_highbd_10_masked_sub_pixel_variance256x128_ssse3);
    SET_SSSE3(avm_highbd_10_masked_sub_pixel_variance256x256, avm_highbd_10_masked_sub_pixel_variance256x256_c, avm_highbd_10_masked_sub_pixel_variance256x256_ssse3);
    SET_SSE2_AVX2(avm_highbd_comp_mask_pred, avm_highbd_comp_mask_pred_c, avm_highbd_comp_mask_pred_sse2, avm_highbd_comp_mask_pred_avx2);
    SET_SSSE3_AVX2(avm_masked_sad64x16, avm_masked_sad64x16_c, avm_masked_sad64x16_ssse3, avm_masked_sad64x16_avx2);
    SET_SSSE3_AVX2(avm_masked_sad16x64, avm_masked_sad16x64_c, avm_masked_sad16x64_ssse3, avm_masked_sad16x64_avx2);
    SET_SSSE3_AVX2(avm_masked_sad32x8, avm_masked_sad32x8_c, avm_masked_sad32x8_ssse3, avm_masked_sad32x8_avx2);
    SET_SSSE3_AVX2(avm_masked_sad8x32, avm_masked_sad8x32_c, avm_masked_sad8x32_ssse3, avm_masked_sad8x32_avx2);
    SET_SSSE3_AVX2(avm_masked_sad16x4, avm_masked_sad16x4_c, avm_masked_sad16x4_ssse3, avm_masked_sad16x4_avx2);
    SET_SSSE3_AVX2(avm_masked_sad4x16, avm_masked_sad4x16_c, avm_masked_sad4x16_ssse3, avm_masked_sad4x16_avx2);
    SET_SSSE3_AVX2(avm_masked_sad32x16, avm_masked_sad32x16_c, avm_masked_sad32x16_ssse3, avm_masked_sad32x16_avx2);
    SET_SSSE3_AVX2(avm_masked_sad16x32, avm_masked_sad16x32_c, avm_masked_sad16x32_ssse3, avm_masked_sad16x32_avx2);
    SET_SSSE3_AVX2(avm_masked_sad64x32, avm_masked_sad64x32_c, avm_masked_sad64x32_ssse3, avm_masked_sad64x32_avx2);
    SET_SSSE3_AVX2(avm_masked_sad32x64, avm_masked_sad32x64_c, avm_masked_sad32x64_ssse3, avm_masked_sad32x64_avx2);
    SET_SSSE3_AVX2(avm_masked_sad32x32, avm_masked_sad32x32_c, avm_masked_sad32x32_ssse3, avm_masked_sad32x32_avx2);
    SET_SSSE3_AVX2(avm_masked_sad64x64, avm_masked_sad64x64_c, avm_masked_sad64x64_ssse3, avm_masked_sad64x64_avx2);
    SET_SSSE3_AVX2(avm_masked_sad16x16, avm_masked_sad16x16_c, avm_masked_sad16x16_ssse3, avm_masked_sad16x16_avx2);
    SET_SSSE3_AVX2(avm_masked_sad16x8, avm_masked_sad16x8_c, avm_masked_sad16x8_ssse3, avm_masked_sad16x8_avx2);
    SET_SSSE3_AVX2(avm_masked_sad8x16, avm_masked_sad8x16_c, avm_masked_sad8x16_ssse3, avm_masked_sad8x16_avx2);
    SET_SSSE3_AVX2(avm_masked_sad8x8, avm_masked_sad8x8_c, avm_masked_sad8x8_ssse3, avm_masked_sad8x8_avx2);
    SET_SSSE3_AVX2(avm_masked_sad8x4, avm_masked_sad8x4_c, avm_masked_sad8x4_ssse3, avm_masked_sad8x4_avx2);
    SET_SSSE3_AVX2(avm_masked_sad4x8, avm_masked_sad4x8_c, avm_masked_sad4x8_ssse3, avm_masked_sad4x8_avx2);
    SET_SSSE3_AVX2(avm_masked_sad4x4, avm_masked_sad4x4_c, avm_masked_sad4x4_ssse3, avm_masked_sad4x4_avx2);
    SET_SSSE3_AVX2(avm_masked_sad128x128, avm_masked_sad128x128_c, avm_masked_sad128x128_ssse3, avm_masked_sad128x128_avx2);
    SET_SSSE3_AVX2(avm_masked_sad128x64, avm_masked_sad128x64_c, avm_masked_sad128x64_ssse3, avm_masked_sad128x64_avx2);
    SET_SSSE3_AVX2(avm_masked_sad64x128, avm_masked_sad64x128_c, avm_masked_sad64x128_ssse3, avm_masked_sad64x128_avx2);
    SET_SSSE3_AVX2(avm_masked_sad64x8, avm_masked_sad64x8_c, avm_masked_sad64x8_ssse3, avm_masked_sad64x8_avx2);
    SET_SSSE3_AVX2(avm_masked_sad8x64, avm_masked_sad8x64_c, avm_masked_sad8x64_ssse3, avm_masked_sad8x64_avx2);
    SET_SSSE3_AVX2(avm_masked_sad32x4, avm_masked_sad32x4_c, avm_masked_sad32x4_ssse3, avm_masked_sad32x4_avx2);
    SET_SSSE3_AVX2(avm_masked_sad4x32, avm_masked_sad4x32_c, avm_masked_sad4x32_ssse3, avm_masked_sad4x32_avx2);
    SET_AVX2(avm_masked_sad128x256, avm_masked_sad128x256_c, avm_masked_sad128x256_avx2);
    SET_AVX2(avm_masked_sad256x128, avm_masked_sad256x128_c, avm_masked_sad256x128_avx2);
    SET_AVX2(avm_masked_sad256x256, avm_masked_sad256x256_c, avm_masked_sad256x256_avx2);
    SET_SSSE3(avm_masked_sub_pixel_variance64x16, avm_masked_sub_pixel_variance64x16_c, avm_masked_sub_pixel_variance64x16_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance16x64, avm_masked_sub_pixel_variance16x64_c, avm_masked_sub_pixel_variance16x64_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance32x8, avm_masked_sub_pixel_variance32x8_c, avm_masked_sub_pixel_variance32x8_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance8x32, avm_masked_sub_pixel_variance8x32_c, avm_masked_sub_pixel_variance8x32_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance16x4, avm_masked_sub_pixel_variance16x4_c, avm_masked_sub_pixel_variance16x4_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance4x16, avm_masked_sub_pixel_variance4x16_c, avm_masked_sub_pixel_variance4x16_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance32x16, avm_masked_sub_pixel_variance32x16_c, avm_masked_sub_pixel_variance32x16_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance16x32, avm_masked_sub_pixel_variance16x32_c, avm_masked_sub_pixel_variance16x32_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance64x32, avm_masked_sub_pixel_variance64x32_c, avm_masked_sub_pixel_variance64x32_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance32x64, avm_masked_sub_pixel_variance32x64_c, avm_masked_sub_pixel_variance32x64_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance32x32, avm_masked_sub_pixel_variance32x32_c, avm_masked_sub_pixel_variance32x32_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance64x64, avm_masked_sub_pixel_variance64x64_c, avm_masked_sub_pixel_variance64x64_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance16x16, avm_masked_sub_pixel_variance16x16_c, avm_masked_sub_pixel_variance16x16_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance16x8, avm_masked_sub_pixel_variance16x8_c, avm_masked_sub_pixel_variance16x8_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance8x16, avm_masked_sub_pixel_variance8x16_c, avm_masked_sub_pixel_variance8x16_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance8x8, avm_masked_sub_pixel_variance8x8_c, avm_masked_sub_pixel_variance8x8_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance8x4, avm_masked_sub_pixel_variance8x4_c, avm_masked_sub_pixel_variance8x4_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance4x8, avm_masked_sub_pixel_variance4x8_c, avm_masked_sub_pixel_variance4x8_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance4x4, avm_masked_sub_pixel_variance4x4_c, avm_masked_sub_pixel_variance4x4_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance128x128, avm_masked_sub_pixel_variance128x128_c, avm_masked_sub_pixel_variance128x128_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance128x64, avm_masked_sub_pixel_variance128x64_c, avm_masked_sub_pixel_variance128x64_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance64x128, avm_masked_sub_pixel_variance64x128_c, avm_masked_sub_pixel_variance64x128_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance64x8, avm_masked_sub_pixel_variance64x8_c, avm_masked_sub_pixel_variance64x8_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance8x64, avm_masked_sub_pixel_variance8x64_c, avm_masked_sub_pixel_variance8x64_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance32x4, avm_masked_sub_pixel_variance32x4_c, avm_masked_sub_pixel_variance32x4_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance4x32, avm_masked_sub_pixel_variance4x32_c, avm_masked_sub_pixel_variance4x32_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance128x256, avm_masked_sub_pixel_variance128x256_c, avm_masked_sub_pixel_variance128x256_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance256x128, avm_masked_sub_pixel_variance256x128_c, avm_masked_sub_pixel_variance256x128_ssse3);
    SET_SSSE3(avm_masked_sub_pixel_variance256x256, avm_masked_sub_pixel_variance256x256_c, avm_masked_sub_pixel_variance256x256_ssse3);
    SET_SSSE3_AVX2(avm_comp_mask_pred, avm_comp_mask_pred_c, avm_comp_mask_pred_ssse3, avm_comp_mask_pred_avx2);
    // TODO:SB256 SIMD
    SET_ONLY_C(svt_aom_sub_pixel_variance256x256, svt_aom_sub_pixel_variance256x256_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance256x128, svt_aom_sub_pixel_variance256x128_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance128x256, svt_aom_sub_pixel_variance128x256_c);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance128x128, svt_aom_sub_pixel_variance128x128_c, svt_aom_sub_pixel_variance128x128_sse2, svt_aom_sub_pixel_variance128x128_ssse3, svt_aom_sub_pixel_variance128x128_avx2, svt_aom_sub_pixel_variance128x128_avx512);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance128x64, svt_aom_sub_pixel_variance128x64_c, svt_aom_sub_pixel_variance128x64_sse2, svt_aom_sub_pixel_variance128x64_ssse3, svt_aom_sub_pixel_variance128x64_avx2, svt_aom_sub_pixel_variance128x64_avx512);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance16x16, svt_aom_sub_pixel_variance16x16_c, NULL, NULL, svt_aom_sub_pixel_variance16x16_sse2, NULL, svt_aom_sub_pixel_variance16x16_ssse3, NULL, NULL, NULL, svt_aom_sub_pixel_variance16x16_avx2, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance16x32, svt_aom_sub_pixel_variance16x32_c, NULL, NULL, svt_aom_sub_pixel_variance16x32_sse2, NULL, svt_aom_sub_pixel_variance16x32_ssse3, NULL, NULL, NULL, svt_aom_sub_pixel_variance16x32_avx2, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance16x4, svt_aom_sub_pixel_variance16x4_c, NULL, NULL, svt_aom_sub_pixel_variance16x4_sse2, NULL, svt_aom_sub_pixel_variance16x4_ssse3, NULL, NULL, NULL, svt_aom_sub_pixel_variance16x4_avx2, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance16x64, svt_aom_sub_pixel_variance16x64_c, NULL, NULL, svt_aom_sub_pixel_variance16x64_sse2, NULL, svt_aom_sub_pixel_variance16x64_ssse3, NULL, NULL, NULL, svt_aom_sub_pixel_variance16x64_avx2, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance16x8, svt_aom_sub_pixel_variance16x8_c, NULL, NULL, svt_aom_sub_pixel_variance16x8_sse2, NULL, svt_aom_sub_pixel_variance16x8_ssse3, NULL, NULL, NULL, svt_aom_sub_pixel_variance16x8_avx2, NULL);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance32x16, svt_aom_sub_pixel_variance32x16_c, svt_aom_sub_pixel_variance32x16_sse2, svt_aom_sub_pixel_variance32x16_ssse3, svt_aom_sub_pixel_variance32x16_avx2, svt_aom_sub_pixel_variance32x16_avx512);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance32x32, svt_aom_sub_pixel_variance32x32_c, svt_aom_sub_pixel_variance32x32_sse2, svt_aom_sub_pixel_variance32x32_ssse3, svt_aom_sub_pixel_variance32x32_avx2, svt_aom_sub_pixel_variance32x32_avx512);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance32x64, svt_aom_sub_pixel_variance32x64_c, svt_aom_sub_pixel_variance32x64_sse2, svt_aom_sub_pixel_variance32x64_ssse3, svt_aom_sub_pixel_variance32x64_avx2, svt_aom_sub_pixel_variance32x64_avx512);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance32x8, svt_aom_sub_pixel_variance32x8_c, NULL, NULL, svt_aom_sub_pixel_variance32x8_sse2, NULL, svt_aom_sub_pixel_variance32x8_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance4x16, svt_aom_sub_pixel_variance4x16_c, NULL, NULL, svt_aom_sub_pixel_variance4x16_sse2, NULL, svt_aom_sub_pixel_variance4x16_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance4x4, svt_aom_sub_pixel_variance4x4_c, NULL, NULL, svt_aom_sub_pixel_variance4x4_sse2, NULL, svt_aom_sub_pixel_variance4x4_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance4x8, svt_aom_sub_pixel_variance4x8_c, NULL, NULL, svt_aom_sub_pixel_variance4x8_sse2, NULL, svt_aom_sub_pixel_variance4x8_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance64x128, svt_aom_sub_pixel_variance64x128_c, svt_aom_sub_pixel_variance64x128_sse2, svt_aom_sub_pixel_variance64x128_ssse3, svt_aom_sub_pixel_variance64x128_avx2, svt_aom_sub_pixel_variance64x128_avx512);
    SET_SSE2_SSSE3(svt_aom_sub_pixel_variance64x16, svt_aom_sub_pixel_variance64x16_c, svt_aom_sub_pixel_variance64x16_sse2, svt_aom_sub_pixel_variance64x16_ssse3);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x32, svt_aom_sub_pixel_variance4x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x4, svt_aom_sub_pixel_variance32x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x64, svt_aom_sub_pixel_variance8x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x8, svt_aom_sub_pixel_variance64x8_c);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance64x32, svt_aom_sub_pixel_variance64x32_c, svt_aom_sub_pixel_variance64x32_sse2, svt_aom_sub_pixel_variance64x32_ssse3, svt_aom_sub_pixel_variance64x32_avx2, svt_aom_sub_pixel_variance64x32_avx512);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_aom_sub_pixel_variance64x64, svt_aom_sub_pixel_variance64x64_c, svt_aom_sub_pixel_variance64x64_sse2, svt_aom_sub_pixel_variance64x64_ssse3, svt_aom_sub_pixel_variance64x64_avx2, svt_aom_sub_pixel_variance64x64_avx512);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance8x16, svt_aom_sub_pixel_variance8x16_c, NULL, NULL, svt_aom_sub_pixel_variance8x16_sse2, NULL, svt_aom_sub_pixel_variance8x16_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance8x32, svt_aom_sub_pixel_variance8x32_c, NULL, NULL, svt_aom_sub_pixel_variance8x32_sse2, NULL, svt_aom_sub_pixel_variance8x32_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance8x4, svt_aom_sub_pixel_variance8x4_c, NULL, NULL, svt_aom_sub_pixel_variance8x4_sse2, NULL, svt_aom_sub_pixel_variance8x4_ssse3, NULL, NULL, NULL, NULL, NULL);
    SET_FUNCTIONS(svt_aom_sub_pixel_variance8x8, svt_aom_sub_pixel_variance8x8_c, NULL, NULL, svt_aom_sub_pixel_variance8x8_sse2, NULL, svt_aom_sub_pixel_variance8x8_ssse3, NULL, NULL, NULL, NULL, NULL);

    SET_SSE2_AVX2(avm_convolve_copy, avm_convolve_copy_c, avm_convolve_copy_sse2, avm_convolve_copy_avx2);
    //QIQ
    //transform
    SET_SSE41(svt_av2_fwd_txfm2d_4x4, svt_av2_transform_two_d_4x4_c, svt_av2_fwd_txfm2d_4x4_sse4_1);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x8, svt_av2_fwd_txfm2d_4x8_c, svt_av2_fwd_txfm2d_4x8_sse4_1, svt_av2_fwd_txfm2d_4x8_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x16, svt_av2_fwd_txfm2d_4x16_c, svt_av2_fwd_txfm2d_4x16_sse4_1, svt_av2_fwd_txfm2d_4x16_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x4, svt_av2_fwd_txfm2d_8x4_c, svt_av2_fwd_txfm2d_8x4_sse4_1, svt_av2_fwd_txfm2d_8x4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x8, svt_av2_transform_two_d_8x8_c, svt_av2_fwd_txfm2d_8x8_sse4_1, svt_av2_fwd_txfm2d_8x8_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x16, svt_av2_fwd_txfm2d_8x16_c, svt_av2_fwd_txfm2d_8x16_sse4_1, svt_av2_fwd_txfm2d_8x16_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x32, svt_av2_fwd_txfm2d_8x32_c, svt_av2_fwd_txfm2d_8x32_sse4_1, svt_av2_fwd_txfm2d_8x32_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x4, svt_av2_fwd_txfm2d_16x4_c, svt_av2_fwd_txfm2d_16x4_sse4_1, svt_av2_fwd_txfm2d_16x4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x8, svt_av2_fwd_txfm2d_16x8_c, svt_av2_fwd_txfm2d_16x8_sse4_1, svt_av2_fwd_txfm2d_16x8_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_16x16, svt_av2_transform_two_d_16x16_c, svt_av2_fwd_txfm2d_16x16_sse4_1, svt_av2_fwd_txfm2d_16x16_avx2, svt_av2_fwd_txfm2d_16x16_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_16x32, svt_av2_fwd_txfm2d_16x32_c, svt_av2_fwd_txfm2d_16x32_sse4_1, svt_av2_fwd_txfm2d_16x32_avx2, svt_av2_fwd_txfm2d_16x32_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_16x64, svt_av2_fwd_txfm2d_16x64_c, svt_av2_fwd_txfm2d_16x64_sse4_1, svt_av2_fwd_txfm2d_16x64_avx2, svt_av2_fwd_txfm2d_16x64_avx512);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x8, svt_av2_fwd_txfm2d_32x8_c, svt_av2_fwd_txfm2d_32x8_sse4_1, svt_av2_fwd_txfm2d_32x8_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_32x16, svt_av2_fwd_txfm2d_32x16_c, svt_av2_fwd_txfm2d_32x16_sse4_1, svt_av2_fwd_txfm2d_32x16_avx2, svt_av2_fwd_txfm2d_32x16_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_32x32, svt_av2_transform_two_d_32x32_c, svt_av2_fwd_txfm2d_32x32_sse4_1, svt_av2_fwd_txfm2d_32x32_avx2, svt_av2_fwd_txfm2d_32x32_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_32x64, svt_av2_fwd_txfm2d_32x64_c, svt_av2_fwd_txfm2d_32x64_sse4_1, svt_av2_fwd_txfm2d_32x64_avx2, svt_av2_fwd_txfm2d_32x64_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x16, svt_av2_fwd_txfm2d_64x16_c, svt_av2_fwd_txfm2d_64x16_sse4_1, svt_av2_fwd_txfm2d_64x16_avx2, svt_av2_fwd_txfm2d_64x16_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x32, svt_av2_fwd_txfm2d_64x32_c, svt_av2_fwd_txfm2d_64x32_sse4_1, svt_av2_fwd_txfm2d_64x32_avx2, svt_av2_fwd_txfm2d_64x32_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x64, svt_av2_transform_two_d_64x64_c, svt_av2_fwd_txfm2d_64x64_sse4_1, svt_av2_fwd_txfm2d_64x64_avx2, svt_av2_fwd_txfm2d_64x64_avx512);
    SET_AVX2(svt_handle_transform16x64, svt_handle_transform16x64_c, svt_handle_transform16x64_avx2);
    SET_AVX2(svt_handle_transform32x64, svt_handle_transform32x64_c, svt_handle_transform32x64_avx2);
    SET_AVX2(svt_handle_transform64x16, svt_handle_transform64x16_c, svt_handle_transform64x16_avx2);
    SET_AVX2(svt_handle_transform64x32, svt_handle_transform64x32_c, svt_handle_transform64x32_avx2);
    SET_AVX2(svt_handle_transform64x64, svt_handle_transform64x64_c, svt_handle_transform64x64_avx2);
    SET_AVX2(svt_handle_transform16x64_N2_N4, svt_handle_transform16x64_N2_N4_c, svt_handle_transform16x64_N2_N4_avx2);
    SET_AVX2(svt_handle_transform32x64_N2_N4, svt_handle_transform32x64_N2_N4_c, svt_handle_transform32x64_N2_N4_avx2);
    SET_AVX2(svt_handle_transform64x16_N2_N4, svt_handle_transform64x16_N2_N4_c, svt_handle_transform64x16_N2_N4_avx2);
    SET_AVX2(svt_handle_transform64x32_N2_N4, svt_handle_transform64x32_N2_N4_c, svt_handle_transform64x32_N2_N4_avx2);
    SET_AVX2(svt_handle_transform64x64_N2_N4, svt_handle_transform64x64_N2_N4_c, svt_handle_transform64x64_N2_N4_avx2);
    SET_SSE41(svt_av2_fwd_txfm2d_4x4_N2, svt_aom_transform_two_d_4x4_N2_c, svt_av2_fwd_txfm2d_4x4_N2_sse4_1);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x8_N2, svt_av2_fwd_txfm2d_4x8_N2_c, svt_av2_fwd_txfm2d_4x8_N2_sse4_1, svt_av2_fwd_txfm2d_4x8_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x16_N2, svt_av2_fwd_txfm2d_4x16_N2_c, svt_av2_fwd_txfm2d_4x16_N2_sse4_1, svt_av2_fwd_txfm2d_4x16_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x4_N2, svt_av2_fwd_txfm2d_8x4_N2_c, svt_av2_fwd_txfm2d_8x4_N2_sse4_1, svt_av2_fwd_txfm2d_8x4_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x8_N2, svt_aom_transform_two_d_8x8_N2_c, svt_av2_fwd_txfm2d_8x8_N2_sse4_1, svt_av2_fwd_txfm2d_8x8_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x16_N2, svt_av2_fwd_txfm2d_8x16_N2_c, svt_av2_fwd_txfm2d_8x16_N2_sse4_1, svt_av2_fwd_txfm2d_8x16_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x32_N2, svt_av2_fwd_txfm2d_8x32_N2_c, svt_av2_fwd_txfm2d_8x32_N2_sse4_1, svt_av2_fwd_txfm2d_8x32_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x4_N2, svt_av2_fwd_txfm2d_16x4_N2_c, svt_av2_fwd_txfm2d_16x4_N2_sse4_1, svt_av2_fwd_txfm2d_16x4_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x8_N2, svt_av2_fwd_txfm2d_16x8_N2_c, svt_av2_fwd_txfm2d_16x8_N2_sse4_1, svt_av2_fwd_txfm2d_16x8_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x16_N2, svt_aom_transform_two_d_16x16_N2_c, svt_av2_fwd_txfm2d_16x16_N2_sse4_1, svt_av2_fwd_txfm2d_16x16_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x32_N2, svt_av2_fwd_txfm2d_16x32_N2_c, svt_av2_fwd_txfm2d_16x32_N2_sse4_1, svt_av2_fwd_txfm2d_16x32_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x64_N2, svt_av2_fwd_txfm2d_16x64_N2_c, svt_av2_fwd_txfm2d_16x64_N2_sse4_1, svt_av2_fwd_txfm2d_16x64_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x8_N2, svt_av2_fwd_txfm2d_32x8_N2_c, svt_av2_fwd_txfm2d_32x8_N2_sse4_1, svt_av2_fwd_txfm2d_32x8_N2_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x16_N2, svt_av2_fwd_txfm2d_32x16_N2_c, svt_av2_fwd_txfm2d_32x16_N2_sse4_1, svt_av2_fwd_txfm2d_32x16_N2_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_32x32_N2, svt_aom_transform_two_d_32x32_N2_c, svt_av2_fwd_txfm2d_32x32_N2_sse4_1, svt_av2_fwd_txfm2d_32x32_N2_avx2, av1_fwd_txfm2d_32x32_N2_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_32x64_N2, svt_av2_fwd_txfm2d_32x64_N2_c, svt_av2_fwd_txfm2d_32x64_N2_sse4_1, svt_av2_fwd_txfm2d_32x64_N2_avx2, av1_fwd_txfm2d_32x64_N2_avx512);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_64x16_N2, svt_av2_fwd_txfm2d_64x16_N2_c, svt_av2_fwd_txfm2d_64x16_N2_sse4_1, svt_av2_fwd_txfm2d_64x16_N2_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x32_N2, svt_av2_fwd_txfm2d_64x32_N2_c, svt_av2_fwd_txfm2d_64x32_N2_sse4_1, svt_av2_fwd_txfm2d_64x32_N2_avx2, av1_fwd_txfm2d_64x32_N2_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x64_N2, svt_aom_transform_two_d_64x64_N2_c, svt_av2_fwd_txfm2d_64x64_N2_sse4_1, svt_av2_fwd_txfm2d_64x64_N2_avx2, av1_fwd_txfm2d_64x64_N2_avx512);
    SET_SSE41(svt_av2_fwd_txfm2d_4x4_N4, svt_aom_transform_two_d_4x4_N4_c, svt_av2_fwd_txfm2d_4x4_N4_sse4_1);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x8_N4, svt_av2_fwd_txfm2d_4x8_N4_c, svt_av2_fwd_txfm2d_4x8_N4_sse4_1, svt_av2_fwd_txfm2d_4x8_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_4x16_N4, svt_av2_fwd_txfm2d_4x16_N4_c, svt_av2_fwd_txfm2d_4x16_N4_sse4_1, svt_av2_fwd_txfm2d_4x16_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x4_N4, svt_av2_fwd_txfm2d_8x4_N4_c, svt_av2_fwd_txfm2d_8x4_N4_sse4_1, svt_av2_fwd_txfm2d_8x4_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x8_N4, svt_aom_transform_two_d_8x8_N4_c, svt_av2_fwd_txfm2d_8x8_N4_sse4_1, svt_av2_fwd_txfm2d_8x8_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x16_N4, svt_av2_fwd_txfm2d_8x16_N4_c, svt_av2_fwd_txfm2d_8x16_N4_sse4_1, svt_av2_fwd_txfm2d_8x16_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_8x32_N4, svt_av2_fwd_txfm2d_8x32_N4_c, svt_av2_fwd_txfm2d_8x32_N4_sse4_1, svt_av2_fwd_txfm2d_8x32_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x4_N4, svt_av2_fwd_txfm2d_16x4_N4_c, svt_av2_fwd_txfm2d_16x4_N4_sse4_1, svt_av2_fwd_txfm2d_16x4_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x8_N4, svt_av2_fwd_txfm2d_16x8_N4_c, svt_av2_fwd_txfm2d_16x8_N4_sse4_1, svt_av2_fwd_txfm2d_16x8_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x16_N4, svt_aom_transform_two_d_16x16_N4_c, svt_av2_fwd_txfm2d_16x16_N4_sse4_1, svt_av2_fwd_txfm2d_16x16_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x32_N4, svt_av2_fwd_txfm2d_16x32_N4_c, svt_av2_fwd_txfm2d_16x32_N4_sse4_1, svt_av2_fwd_txfm2d_16x32_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_16x64_N4, svt_av2_fwd_txfm2d_16x64_N4_c, svt_av2_fwd_txfm2d_16x64_N4_sse4_1, svt_av2_fwd_txfm2d_16x64_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x8_N4, svt_av2_fwd_txfm2d_32x8_N4_c, svt_av2_fwd_txfm2d_32x8_N4_sse4_1, svt_av2_fwd_txfm2d_32x8_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x16_N4, svt_av2_fwd_txfm2d_32x16_N4_c, svt_av2_fwd_txfm2d_32x16_N4_sse4_1, svt_av2_fwd_txfm2d_32x16_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x32_N4, svt_aom_transform_two_d_32x32_N4_c, svt_av2_fwd_txfm2d_32x32_N4_sse4_1, svt_av2_fwd_txfm2d_32x32_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_32x64_N4, svt_av2_fwd_txfm2d_32x64_N4_c, svt_av2_fwd_txfm2d_32x64_N4_sse4_1, svt_av2_fwd_txfm2d_32x64_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_64x16_N4, svt_av2_fwd_txfm2d_64x16_N4_c, svt_av2_fwd_txfm2d_64x16_N4_sse4_1, svt_av2_fwd_txfm2d_64x16_N4_avx2);
    SET_SSE41_AVX2(svt_av2_fwd_txfm2d_64x32_N4, svt_av2_fwd_txfm2d_64x32_N4_c, svt_av2_fwd_txfm2d_64x32_N4_sse4_1, svt_av2_fwd_txfm2d_64x32_N4_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_fwd_txfm2d_64x64_N4, svt_aom_transform_two_d_64x64_N4_c, svt_av2_fwd_txfm2d_64x64_N4_sse4_1, svt_av2_fwd_txfm2d_64x64_N4_avx2, av1_fwd_txfm2d_64x64_N4_avx512);
    SET_ONLY_C(svt_aom_fft2x2_float, svt_aom_fft2x2_float_c);
    SET_SSE2(svt_aom_fft4x4_float, svt_aom_fft4x4_float_c, svt_aom_fft4x4_float_sse2);
    SET_AVX2(svt_aom_fft16x16_float, svt_aom_fft16x16_float_c, svt_aom_fft16x16_float_avx2);
    SET_AVX2(svt_aom_fft32x32_float, svt_aom_fft32x32_float_c, svt_aom_fft32x32_float_avx2);
    SET_AVX2(svt_aom_fft8x8_float, svt_aom_fft8x8_float_c, svt_aom_fft8x8_float_avx2);
    SET_AVX2(svt_aom_ifft16x16_float, svt_aom_ifft16x16_float_c, svt_aom_ifft16x16_float_avx2);
    SET_AVX2(svt_aom_ifft32x32_float, svt_aom_ifft32x32_float_c, svt_aom_ifft32x32_float_avx2);
    SET_AVX2(svt_aom_ifft8x8_float, svt_aom_ifft8x8_float_c, svt_aom_ifft8x8_float_avx2);
    SET_ONLY_C(svt_aom_ifft2x2_float, svt_aom_ifft2x2_float_c);
    SET_SSE2(svt_aom_ifft4x4_float, svt_aom_ifft4x4_float_c, svt_aom_ifft4x4_float_sse2);
    SET_SSE2_AVX2(svt_av2_get_nz_map_contexts, svt_av2_get_nz_map_contexts_c, svt_av2_get_nz_map_contexts_sse2, svt_av2_get_nz_map_contexts_avx2);
    SET_SSE41_AVX2_AVX512(svt_sad_loop_kernel, svt_sad_loop_kernel_c, svt_sad_loop_kernel_sse4_1_intrin, svt_sad_loop_kernel_avx2_intrin, svt_sad_loop_kernel_avx512_intrin);
    SET_SSE41_AVX2(svt_av2_apply_zz_based_temporal_filter_planewise_medium, svt_av2_apply_zz_based_temporal_filter_planewise_medium_c, svt_av2_apply_zz_based_temporal_filter_planewise_medium_sse4_1, svt_av2_apply_zz_based_temporal_filter_planewise_medium_avx2);
    SET_SSE41_AVX2(svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_c, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_sse4_1, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_avx2);
    SET_SSE41_AVX2(svt_av2_apply_temporal_filter_planewise_medium, svt_av2_apply_temporal_filter_planewise_medium_c, svt_av2_apply_temporal_filter_planewise_medium_sse4_1, svt_av2_apply_temporal_filter_planewise_medium_avx2);
    SET_SSE41_AVX2(svt_av2_apply_temporal_filter_planewise_medium_hbd, svt_av2_apply_temporal_filter_planewise_medium_hbd_c, svt_av2_apply_temporal_filter_planewise_medium_hbd_sse4_1, svt_av2_apply_temporal_filter_planewise_medium_hbd_avx2);
    SET_SSE41_AVX2(get_final_filtered_pixels, svt_aom_get_final_filtered_pixels_c, svt_aom_get_final_filtered_pixels_sse4_1, svt_aom_get_final_filtered_pixels_avx2);
    SET_SSE41_AVX2(apply_filtering_central, svt_aom_apply_filtering_central_c, svt_aom_apply_filtering_central_sse4_1, svt_aom_apply_filtering_central_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2(apply_filtering_central_highbd, svt_aom_apply_filtering_central_highbd_c, svt_aom_apply_filtering_central_highbd_sse4_1, svt_aom_apply_filtering_central_highbd_avx2);
#endif
    SET_SSE41_AVX2(downsample_2d, svt_aom_downsample_2d_c, svt_aom_downsample_2d_sse4_1, svt_aom_downsample_2d_avx2);
    SET_SSE41_AVX2(svt_ext_sad_calculation_8x8_16x16, svt_ext_sad_calculation_8x8_16x16_c, svt_ext_sad_calculation_8x8_16x16_sse4_1_intrin, svt_ext_sad_calculation_8x8_16x16_avx2_intrin);
    SET_SSE41(svt_ext_sad_calculation_32x32_64x64, svt_ext_sad_calculation_32x32_64x64_c, svt_ext_sad_calculation_32x32_64x64_sse4_intrin);
    SET_SSE41_AVX2(svt_ext_all_sad_calculation_8x8_16x16, svt_ext_all_sad_calculation_8x8_16x16_c, svt_ext_all_sad_calculation_8x8_16x16_sse4_1, svt_ext_all_sad_calculation_8x8_16x16_avx2);
    SET_SSE41_AVX2(svt_ext_eight_sad_calculation_32x32_64x64, svt_ext_eight_sad_calculation_32x32_64x64_c, svt_ext_eight_sad_calculation_32x32_64x64_sse4_1, svt_ext_eight_sad_calculation_32x32_64x64_avx2);
    SET_SSE2(svt_initialize_buffer_32bits, svt_initialize_buffer_32bits_c, svt_initialize_buffer_32bits_sse2_intrin);
    SET_SSE41_AVX2_AVX512(svt_nxm_sad_kernel, svt_nxm_sad_kernel_helper_c, svt_nxm_sad_kernel_helper_sse4_1, svt_nxm_sad_kernel_helper_avx2, svt_nxm_sad_kernel_helper_avx512);
    SET_SSE2_AVX2(svt_compute_mean_8x8, svt_compute_mean_c, svt_compute_mean8x8_sse2_intrin, svt_compute_mean8x8_avx2_intrin);
    SET_SSE2(svt_compute_mean_square_values_8x8, svt_compute_mean_squared_values_c, svt_compute_mean_of_squared_values8x8_sse2_intrin);
    SET_SSE2_AVX2(svt_compute_interm_var_four8x8, svt_compute_interm_var_four8x8_c, svt_compute_interm_var_four8x8_helper_sse2, svt_compute_interm_var_four8x8_avx2_intrin);
    SET_AVX2(sad_16b_kernel, svt_aom_sad_16b_kernel_c, svt_aom_sad_16bit_kernel_avx2);
    SET_SSE41_AVX2(svt_av2_compute_cross_correlation, svt_av2_compute_cross_correlation_c, svt_av2_compute_cross_correlation_sse4_1, svt_av2_compute_cross_correlation_avx2);
    SET_SSE41_AVX2(variance_highbd, svt_aom_variance_highbd_c, svt_aom_variance_highbd_sse4_1, svt_aom_variance_highbd_avx2);
    SET_SSE41_AVX2(svt_unpack_and_2bcompress, svt_unpack_and_2bcompress_c, svt_unpack_and_2bcompress_sse4_1, svt_unpack_and_2bcompress_avx2);
    SET_AVX2(svt_estimate_noise_fp16, svt_estimate_noise_fp16_c, svt_estimate_noise_fp16_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_estimate_noise_highbd_fp16, svt_estimate_noise_highbd_fp16_c, svt_estimate_noise_highbd_fp16_avx2);
#endif
#if CONFIG_ENABLE_VMAF
    SET_AVX2(svt_vmaf_compute_avg_mad, svt_vmaf_compute_avg_mad_c, svt_vmaf_compute_avg_mad_avx2);
    SET_AVX2(svt_vmaf_apply_unsharp_row, svt_vmaf_apply_unsharp_row_c, svt_vmaf_apply_unsharp_row_avx2);
    SET_AVX2(svt_vmaf_vpass_row, svt_vmaf_vpass_row_c, svt_vmaf_vpass_row_avx2);
    SET_AVX2(svt_vmaf_compute_gradient_coherence, svt_vmaf_compute_gradient_coherence_c, svt_vmaf_compute_gradient_coherence_avx2);
    SET_AVX2(svt_vmaf_count_detail_le, svt_vmaf_count_detail_le_c, svt_vmaf_count_detail_le_avx2);
    SET_AVX2(svt_vmaf_hpass_row, svt_vmaf_hpass_row_c, svt_vmaf_hpass_row_avx2);
#endif
    SET_AVX2(svt_copy_mi_map_grid, svt_copy_mi_map_grid_c, svt_copy_mi_map_grid_avx2);
#if CONFIG_ENABLE_FILM_GRAIN
    SET_AVX2(svt_av2_add_block_observations_internal, svt_av2_add_block_observations_internal_c, svt_av2_add_block_observations_internal_avx2);
    SET_AVX2(svt_av2_pointwise_multiply, svt_av2_pointwise_multiply_c, svt_av2_pointwise_multiply_avx2);
    SET_AVX2(svt_av2_apply_window_function_to_plane, svt_av2_apply_window_function_to_plane_c, svt_av2_apply_window_function_to_plane_avx2);
    SET_AVX2(svt_aom_noise_tx_filter, svt_aom_noise_tx_filter_c, svt_aom_noise_tx_filter_avx2);
    SET_AVX2(svt_aom_flat_block_finder_extract_block, svt_aom_flat_block_finder_extract_block_c, svt_aom_flat_block_finder_extract_block_avx2);
#endif
    SET_AVX2(svt_av2_interpolate_core, svt_av2_interpolate_core_c, svt_av2_interpolate_core_avx2);
    SET_AVX2(svt_av2_down2_symeven, svt_av2_down2_symeven_c, svt_av2_down2_symeven_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_av2_highbd_interpolate_core, svt_av2_highbd_interpolate_core_c, svt_av2_highbd_interpolate_core_avx2);
    SET_AVX2(svt_av2_highbd_down2_symeven, svt_av2_highbd_down2_symeven_c, svt_av2_highbd_down2_symeven_avx2);
    SET_AVX2(svt_av2_highbd_resize_plane, svt_av2_highbd_resize_plane_c, svt_av2_highbd_resize_plane_avx2);
#endif
    SET_AVX2(svt_av2_resize_plane, svt_av2_resize_plane_c, svt_av2_resize_plane_avx2);
    SET_AVX2(svt_av2_compute_cul_level, svt_av2_compute_cul_level_c, svt_av2_compute_cul_level_avx2);
    SET_AVX2(svt_ssim_8x8, svt_ssim_8x8_c, svt_ssim_8x8_avx2);
    SET_AVX2(svt_ssim_4x4, svt_ssim_4x4_c, svt_ssim_4x4_avx2);
    SET_AVX2(svt_ssim_8x8_hbd, svt_ssim_8x8_hbd_c, svt_ssim_8x8_hbd_avx2);
    SET_AVX2(svt_ssim_4x4_hbd, svt_ssim_4x4_hbd_c, svt_ssim_4x4_hbd_avx2);
#elif defined ARCH_AARCH64
    SET_NEON_NEON_DOTPROD(svt_aom_sse, svt_aom_sse_c, svt_aom_sse_neon, svt_aom_sse_neon_dotprod);
    SET_NEON_SVE(svt_aom_highbd_sse, svt_aom_highbd_sse_c, svt_aom_highbd_sse_neon, svt_aom_highbd_sse_sve);
    SET_NEON(svt_av2_wedge_compute_delta_squares, svt_av2_wedge_compute_delta_squares_c, svt_av2_wedge_compute_delta_squares_neon);
    SET_NEON_SVE(svt_av2_wedge_sign_from_residuals, svt_av2_wedge_sign_from_residuals_c, svt_av2_wedge_sign_from_residuals_neon, svt_av2_wedge_sign_from_residuals_sve);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_quantize_b, svt_aom_highbd_quantize_b_c);
#endif
    SET_ONLY_C(av2_pre_quant, av2_pre_quant_c);
    SET_ONLY_C(av2_decide_states, av2_decide_states_c);
    SET_ONLY_C(av2_update_nbr_diagonal, av2_update_nbr_diagonal_c);
    SET_ONLY_C(av2_update_states, av2_update_states_c);
    SET_ONLY_C(av2_get_coeff_ctx, av2_get_coeff_ctx_c);
    SET_ONLY_C(av2_get_rate_dist_def_luma, av2_get_rate_dist_def_luma_c);
    SET_ONLY_C(av2_get_rate_dist_lf_luma, av2_get_rate_dist_lf_luma_c);
    SET_NEON(av2_trellis_loop_diagonal_st8, av2_trellis_loop_diagonal_st8_c, av2_trellis_loop_diagonal_st8_neon);
    SET_ONLY_C(av2_calc_block_eob_rate, av2_calc_block_eob_rate_c);
    SET_ONLY_C(av2_find_best_path, av2_find_best_path_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_av2_highbd_quantize_b_qm, svt_aom_highbd_quantize_b_c, svt_av2_highbd_quantize_b_qm_neon);
#endif
    // @Madhu Currently SIMD is supported only for highbd quant_b abd quant_fp functions.
    // SIMD needs to be supported for quant_b and quant_fp functions.
    SET_ONLY_C(svt_aom_quantize_b, svt_aom_quantize_b_c);
    SET_NEON(svt_av2_quantize_b_qm, svt_aom_quantize_b_c, svt_av2_quantize_b_qm_neon);
    SET_ONLY_C(svt_av2_quantize_fp, svt_av2_quantize_fp_c);
    SET_ONLY_C(svt_av2_quantize_fp_32x32, svt_av2_quantize_fp_32x32_c);
    SET_ONLY_C(svt_av2_quantize_fp_64x64, svt_av2_quantize_fp_64x64_c);
    SET_ONLY_C(av2_highbd_quantize_fp, av2_highbd_quantize_fp_c);
    SET_NEON(svt_av2_quantize_fp_qm, svt_av2_quantize_fp_qm_c, svt_av2_quantize_fp_qm_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_av2_highbd_quantize_fp_qm, svt_av2_highbd_quantize_fp_qm_c, svt_av2_highbd_quantize_fp_qm_neon);
    SET_NEON(svt_aom_highbd_mse16x16, svt_aom_highbd_mse16x16_c, svt_aom_highbd_mse16x16_neon);
#endif

    //SAD
    SET_NEON_NEON_DOTPROD(svt_aom_mse16x16, svt_aom_mse16x16_c, svt_aom_mse16x16_neon, svt_aom_mse16x16_neon_dotprod);
    SET_NEON(svt_aom_sad4x4, svt_aom_sad4x4_c, svt_aom_sad4x4_neon);
    SET_NEON(svt_aom_sad4x4x4d, svt_aom_sad4x4x4d_c, svt_aom_sad4x4x4d_neon);
    SET_NEON(svt_aom_sad4x16, svt_aom_sad4x16_c, svt_aom_sad4x16_neon);
    SET_NEON(svt_aom_sad4x16x4d, svt_aom_sad4x16x4d_c, svt_aom_sad4x16x4d_neon);
    SET_NEON(svt_aom_sad4x8, svt_aom_sad4x8_c, svt_aom_sad4x8_neon);
    SET_NEON(svt_aom_sad4x8x4d, svt_aom_sad4x8x4d_c, svt_aom_sad4x8x4d_neon);
    SET_NEON(svt_aom_sad64x128x4d, svt_aom_sad64x128x4d_c, svt_aom_sad64x128x4d_neon);
    SET_NEON(svt_aom_sad64x16x4d, svt_aom_sad64x16x4d_c, svt_aom_sad64x16x4d_neon);
    SET_ONLY_C(svt_aom_sad4x32x4d, svt_aom_sad4x32x4d_c);
    SET_ONLY_C(svt_aom_sad32x4x4d, svt_aom_sad32x4x4d_c);
    SET_ONLY_C(svt_aom_sad8x64x4d, svt_aom_sad8x64x4d_c);
    SET_ONLY_C(svt_aom_sad64x8x4d, svt_aom_sad64x8x4d_c);
    SET_NEON(svt_aom_sad64x32x4d, svt_aom_sad64x32x4d_c, svt_aom_sad64x32x4d_neon);
    SET_NEON(svt_aom_sad64x64x4d, svt_aom_sad64x64x4d_c, svt_aom_sad64x64x4d_neon);
    SET_NEON(svt_aom_sad8x16, svt_aom_sad8x16_c, svt_aom_sad8x16_neon);
    SET_NEON(svt_aom_sad8x16x4d, svt_aom_sad8x16x4d_c, svt_aom_sad8x16x4d_neon);
    SET_NEON(svt_aom_sad8x32, svt_aom_sad8x32_c, svt_aom_sad8x32_neon);
    SET_NEON(svt_aom_sad8x32x4d, svt_aom_sad8x32x4d_c, svt_aom_sad8x32x4d_neon);
    SET_NEON(svt_aom_sad8x8, svt_aom_sad8x8_c, svt_aom_sad8x8_neon);
    SET_NEON(svt_aom_sad8x8x4d, svt_aom_sad8x8x4d_c, svt_aom_sad8x8x4d_neon);
    SET_NEON(svt_aom_sad16x4, svt_aom_sad16x4_c, svt_aom_sad16x4_neon);
    SET_NEON(svt_aom_sad16x4x4d, svt_aom_sad16x4x4d_c, svt_aom_sad16x4x4d_neon);
    SET_NEON(svt_aom_sad32x8, svt_aom_sad32x8_c, svt_aom_sad32x8_neon);
    SET_NEON(svt_aom_sad32x8x4d, svt_aom_sad32x8x4d_c, svt_aom_sad32x8x4d_neon);
    SET_NEON(svt_aom_sad16x64, svt_aom_sad16x64_c, svt_aom_sad16x64_neon);
    SET_NEON(svt_aom_sad16x64x4d, svt_aom_sad16x64x4d_c, svt_aom_sad16x64x4d_neon);
    SET_NEON(svt_aom_sad32x16, svt_aom_sad32x16_c, svt_aom_sad32x16_neon);
    SET_NEON(svt_aom_sad32x16x4d, svt_aom_sad32x16x4d_c, svt_aom_sad32x16x4d_neon);
    SET_NEON(svt_aom_sad16x32, svt_aom_sad16x32_c, svt_aom_sad16x32_neon);
    SET_NEON(svt_aom_sad16x32x4d, svt_aom_sad16x32x4d_c, svt_aom_sad16x32x4d_neon);
    SET_NEON(svt_aom_sad32x64, svt_aom_sad32x64_c, svt_aom_sad32x64_neon);
    SET_NEON(svt_aom_sad32x64x4d, svt_aom_sad32x64x4d_c, svt_aom_sad32x64x4d_neon);
    SET_NEON(svt_aom_sad32x32, svt_aom_sad32x32_c, svt_aom_sad32x32_neon);
    SET_NEON(svt_aom_sad32x32x4d, svt_aom_sad32x32x4d_c, svt_aom_sad32x32x4d_neon);
    SET_NEON(svt_aom_sad16x16, svt_aom_sad16x16_c, svt_aom_sad16x16_neon);
    SET_NEON(svt_aom_sad16x16x4d, svt_aom_sad16x16x4d_c, svt_aom_sad16x16x4d_neon);
    SET_NEON(svt_aom_sad16x8, svt_aom_sad16x8_c, svt_aom_sad16x8_neon);
    SET_NEON(svt_aom_sad16x8x4d, svt_aom_sad16x8x4d_c, svt_aom_sad16x8x4d_neon);
    SET_NEON(svt_aom_sad8x4, svt_aom_sad8x4_c, svt_aom_sad8x4_neon);
    SET_NEON(svt_aom_sad8x4x4d, svt_aom_sad8x4x4d_c, svt_aom_sad8x4x4d_neon);
    SET_NEON(svt_aom_sad64x16, svt_aom_sad64x16_c, svt_aom_sad64x16_neon);
    SET_ONLY_C(svt_aom_sad4x32, svt_aom_sad4x32_c);
    SET_ONLY_C(svt_aom_sad32x4, svt_aom_sad32x4_c);
    SET_ONLY_C(svt_aom_sad8x64, svt_aom_sad8x64_c);
    SET_ONLY_C(svt_aom_sad64x8, svt_aom_sad64x8_c);
    SET_NEON(svt_aom_sad64x32, svt_aom_sad64x32_c, svt_aom_sad64x32_neon);
    SET_NEON(svt_aom_sad64x64, svt_aom_sad64x64_c, svt_aom_sad64x64_neon);
    SET_NEON(svt_aom_sad64x128, svt_aom_sad64x128_c, svt_aom_sad64x128_neon);
    // TODO:SB256 SIMD
    SET_ONLY_C(svt_aom_sad256x256, svt_aom_sad256x256_c);
    SET_ONLY_C(svt_aom_sad256x256x4d, svt_aom_sad256x256x4d_c);
    SET_ONLY_C(svt_aom_sad256x128, svt_aom_sad256x128_c);
    SET_ONLY_C(svt_aom_sad256x128x4d, svt_aom_sad256x128x4d_c);
    SET_ONLY_C(svt_aom_sad128x256, svt_aom_sad128x256_c);
    SET_ONLY_C(svt_aom_sad128x256x4d, svt_aom_sad128x256x4d_c);
    SET_NEON(svt_aom_sad128x128, svt_aom_sad128x128_c, svt_aom_sad128x128_neon);
    SET_NEON(svt_aom_sad128x128x4d, svt_aom_sad128x128x4d_c, svt_aom_sad128x128x4d_neon);
    SET_NEON(svt_aom_sad128x64, svt_aom_sad128x64_c, svt_aom_sad128x64_neon);
    SET_NEON(svt_aom_sad128x64x4d, svt_aom_sad128x64x4d_c, svt_aom_sad128x64x4d_neon);
    SET_NEON(svt_av2_txb_init_levels, svt_av2_txb_init_levels_c, svt_av2_txb_init_levels_neon);
    SET_NEON(svt_aom_satd, svt_aom_satd_c, svt_aom_satd_neon);
    SET_NEON_SVE(svt_av2_block_error, svt_av2_block_error_c, svt_av2_block_error_neon, svt_av2_block_error_sve);


    //VARIANCE
    SET_NEON(svt_aom_variance4x4, svt_aom_variance4x4_c, svt_aom_variance4x4_neon);
    SET_NEON_NEON_DOTPROD(svt_aom_variance4x8, svt_aom_variance4x8_c, svt_aom_variance4x8_neon, svt_aom_variance4x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance4x16, svt_aom_variance4x16_c, svt_aom_variance4x16_neon, svt_aom_variance4x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance8x4, svt_aom_variance8x4_c, svt_aom_variance8x4_neon, svt_aom_variance8x4_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance8x8, svt_aom_variance8x8_c, svt_aom_variance8x8_neon, svt_aom_variance8x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance8x16, svt_aom_variance8x16_c, svt_aom_variance8x16_neon, svt_aom_variance8x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance8x32, svt_aom_variance8x32_c, svt_aom_variance8x32_neon, svt_aom_variance8x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance16x4, svt_aom_variance16x4_c, svt_aom_variance16x4_neon, svt_aom_variance16x4_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance16x8, svt_aom_variance16x8_c, svt_aom_variance16x8_neon, svt_aom_variance16x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance16x16, svt_aom_variance16x16_c, svt_aom_variance16x16_neon, svt_aom_variance16x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance16x32, svt_aom_variance16x32_c, svt_aom_variance16x32_neon, svt_aom_variance16x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance16x64, svt_aom_variance16x64_c, svt_aom_variance16x64_neon, svt_aom_variance16x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance32x8, svt_aom_variance32x8_c, svt_aom_variance32x8_neon, svt_aom_variance32x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance32x16, svt_aom_variance32x16_c,svt_aom_variance32x16_neon, svt_aom_variance32x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance32x32, svt_aom_variance32x32_c,svt_aom_variance32x32_neon, svt_aom_variance32x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance32x64, svt_aom_variance32x64_c, svt_aom_variance32x64_neon, svt_aom_variance32x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance64x16, svt_aom_variance64x16_c, svt_aom_variance64x16_neon, svt_aom_variance64x16_neon_dotprod);
    SET_ONLY_C(svt_aom_variance4x32, svt_aom_variance4x32_c);
    SET_ONLY_C(svt_aom_variance32x4, svt_aom_variance32x4_c);
    SET_ONLY_C(svt_aom_variance8x64, svt_aom_variance8x64_c);
    SET_ONLY_C(svt_aom_variance64x8, svt_aom_variance64x8_c);
    SET_NEON_NEON_DOTPROD(svt_aom_variance64x32, svt_aom_variance64x32_c,svt_aom_variance64x32_neon, svt_aom_variance64x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance64x64, svt_aom_variance64x64_c,svt_aom_variance64x64_neon, svt_aom_variance64x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance64x128, svt_aom_variance64x128_c,svt_aom_variance64x128_neon, svt_aom_variance64x128_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_variance128x64, svt_aom_variance128x64_c,svt_aom_variance128x64_neon, svt_aom_variance128x64_neon_dotprod);
    // TODO:SB256 SIMD
    SET_ONLY_C(svt_aom_variance256x256, svt_aom_variance256x256_c);
    SET_ONLY_C(svt_aom_variance256x128, svt_aom_variance256x128_c);
    SET_ONLY_C(svt_aom_variance128x256, svt_aom_variance128x256_c);
    SET_NEON_NEON_DOTPROD(svt_aom_variance128x128, svt_aom_variance128x128_c,svt_aom_variance128x128_neon, svt_aom_variance128x128_neon_dotprod);

    //VARIANCEHBP
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON_SVE(svt_aom_highbd_10_variance4x4, svt_aom_highbd_10_variance4x4_c, svt_aom_highbd_10_variance4x4_neon, svt_aom_highbd_10_variance4x4_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance4x8, svt_aom_highbd_10_variance4x8_c, svt_aom_highbd_10_variance4x8_neon, svt_aom_highbd_10_variance4x8_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance4x16, svt_aom_highbd_10_variance4x16_c, svt_aom_highbd_10_variance4x16_neon, svt_aom_highbd_10_variance4x16_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance8x4, svt_aom_highbd_10_variance8x4_c, svt_aom_highbd_10_variance8x4_neon, svt_aom_highbd_10_variance8x4_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance8x8, svt_aom_highbd_10_variance8x8_c, svt_aom_highbd_10_variance8x8_neon, svt_aom_highbd_10_variance8x8_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance8x16, svt_aom_highbd_10_variance8x16_c, svt_aom_highbd_10_variance8x16_neon, svt_aom_highbd_10_variance8x16_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance8x32, svt_aom_highbd_10_variance8x32_c, svt_aom_highbd_10_variance8x32_neon, svt_aom_highbd_10_variance8x32_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance16x4, svt_aom_highbd_10_variance16x4_c, svt_aom_highbd_10_variance16x4_neon, svt_aom_highbd_10_variance16x4_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance16x8, svt_aom_highbd_10_variance16x8_c, svt_aom_highbd_10_variance16x8_neon, svt_aom_highbd_10_variance16x8_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance16x16, svt_aom_highbd_10_variance16x16_c, svt_aom_highbd_10_variance16x16_neon, svt_aom_highbd_10_variance16x16_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance16x32, svt_aom_highbd_10_variance16x32_c, svt_aom_highbd_10_variance16x32_neon, svt_aom_highbd_10_variance16x32_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance16x64, svt_aom_highbd_10_variance16x64_c, svt_aom_highbd_10_variance16x64_neon, svt_aom_highbd_10_variance16x64_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance32x8, svt_aom_highbd_10_variance32x8_c, svt_aom_highbd_10_variance32x8_neon, svt_aom_highbd_10_variance32x8_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance32x16, svt_aom_highbd_10_variance32x16_c, svt_aom_highbd_10_variance32x16_neon, svt_aom_highbd_10_variance32x16_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance32x32, svt_aom_highbd_10_variance32x32_c, svt_aom_highbd_10_variance32x32_neon, svt_aom_highbd_10_variance32x32_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance32x64, svt_aom_highbd_10_variance32x64_c, svt_aom_highbd_10_variance32x64_neon, svt_aom_highbd_10_variance32x64_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance64x16, svt_aom_highbd_10_variance64x16_c, svt_aom_highbd_10_variance64x16_neon, svt_aom_highbd_10_variance64x16_sve);
    SET_ONLY_C(svt_aom_highbd_10_variance4x32, svt_aom_highbd_10_variance4x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x4, svt_aom_highbd_10_variance32x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x64, svt_aom_highbd_10_variance8x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x8, svt_aom_highbd_10_variance64x8_c);
    SET_NEON_SVE(svt_aom_highbd_10_variance64x32, svt_aom_highbd_10_variance64x32_c, svt_aom_highbd_10_variance64x32_neon, svt_aom_highbd_10_variance64x32_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance64x64, svt_aom_highbd_10_variance64x64_c, svt_aom_highbd_10_variance64x64_neon, svt_aom_highbd_10_variance64x64_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance64x128, svt_aom_highbd_10_variance64x128_c, svt_aom_highbd_10_variance64x128_neon, svt_aom_highbd_10_variance64x128_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance128x64, svt_aom_highbd_10_variance128x64_c, svt_aom_highbd_10_variance128x64_neon, svt_aom_highbd_10_variance128x64_sve);
    SET_NEON_SVE(svt_aom_highbd_10_variance128x128, svt_aom_highbd_10_variance128x128_c, svt_aom_highbd_10_variance128x128_neon, svt_aom_highbd_10_variance128x128_sve);
    // TODO:SB256 SIMD
    SET_ONLY_C(svt_aom_highbd_10_variance256x256, svt_aom_highbd_10_variance256x256_c);
    SET_ONLY_C(svt_aom_highbd_10_variance256x128, svt_aom_highbd_10_variance256x128_c);
    SET_ONLY_C(svt_aom_highbd_10_variance128x256, svt_aom_highbd_10_variance128x256_c);
#endif

    // AVM's per-size variance set (avm_dsp/variance.c + the ASM_* trees), used by AV2 motion
    // search through svt_get_avm_vfp(). Not under CONFIG_ENABLE_HIGH_BIT_DEPTH: the 8-bit half
    // drives ordinary 8-bit content.
    SET_NEON_SVE(avm_highbd_8_variance64x16, avm_highbd_8_variance64x16_c, avm_highbd_8_variance64x16_neon, avm_highbd_8_variance64x16_sve);
    SET_NEON_SVE(avm_highbd_8_variance16x64, avm_highbd_8_variance16x64_c, avm_highbd_8_variance16x64_neon, avm_highbd_8_variance16x64_sve);
    SET_NEON_SVE(avm_highbd_8_variance32x8, avm_highbd_8_variance32x8_c, avm_highbd_8_variance32x8_neon, avm_highbd_8_variance32x8_sve);
    SET_NEON_SVE(avm_highbd_8_variance8x32, avm_highbd_8_variance8x32_c, avm_highbd_8_variance8x32_neon, avm_highbd_8_variance8x32_sve);
    SET_NEON_SVE(avm_highbd_8_variance16x4, avm_highbd_8_variance16x4_c, avm_highbd_8_variance16x4_neon, avm_highbd_8_variance16x4_sve);
    SET_NEON_SVE(avm_highbd_8_variance4x16, avm_highbd_8_variance4x16_c, avm_highbd_8_variance4x16_neon, avm_highbd_8_variance4x16_sve);
    SET_NEON_SVE(avm_highbd_8_variance32x16, avm_highbd_8_variance32x16_c, avm_highbd_8_variance32x16_neon, avm_highbd_8_variance32x16_sve);
    SET_NEON_SVE(avm_highbd_8_variance16x32, avm_highbd_8_variance16x32_c, avm_highbd_8_variance16x32_neon, avm_highbd_8_variance16x32_sve);
    SET_NEON_SVE(avm_highbd_8_variance64x32, avm_highbd_8_variance64x32_c, avm_highbd_8_variance64x32_neon, avm_highbd_8_variance64x32_sve);
    SET_NEON_SVE(avm_highbd_8_variance32x64, avm_highbd_8_variance32x64_c, avm_highbd_8_variance32x64_neon, avm_highbd_8_variance32x64_sve);
    SET_NEON_SVE(avm_highbd_8_variance32x32, avm_highbd_8_variance32x32_c, avm_highbd_8_variance32x32_neon, avm_highbd_8_variance32x32_sve);
    SET_NEON_SVE(avm_highbd_8_variance64x64, avm_highbd_8_variance64x64_c, avm_highbd_8_variance64x64_neon, avm_highbd_8_variance64x64_sve);
    SET_NEON_SVE(avm_highbd_8_variance16x16, avm_highbd_8_variance16x16_c, avm_highbd_8_variance16x16_neon, avm_highbd_8_variance16x16_sve);
    SET_NEON_SVE(avm_highbd_8_variance16x8, avm_highbd_8_variance16x8_c, avm_highbd_8_variance16x8_neon, avm_highbd_8_variance16x8_sve);
    SET_NEON_SVE(avm_highbd_8_variance8x16, avm_highbd_8_variance8x16_c, avm_highbd_8_variance8x16_neon, avm_highbd_8_variance8x16_sve);
    SET_NEON_SVE(avm_highbd_8_variance8x8, avm_highbd_8_variance8x8_c, avm_highbd_8_variance8x8_neon, avm_highbd_8_variance8x8_sve);
    SET_NEON_SVE(avm_highbd_8_variance8x4, avm_highbd_8_variance8x4_c, avm_highbd_8_variance8x4_neon, avm_highbd_8_variance8x4_sve);
    SET_NEON_SVE(avm_highbd_8_variance4x8, avm_highbd_8_variance4x8_c, avm_highbd_8_variance4x8_neon, avm_highbd_8_variance4x8_sve);
    SET_NEON_SVE(avm_highbd_8_variance4x4, avm_highbd_8_variance4x4_c, avm_highbd_8_variance4x4_neon, avm_highbd_8_variance4x4_sve);
    SET_NEON_SVE(avm_highbd_8_variance128x128, avm_highbd_8_variance128x128_c, avm_highbd_8_variance128x128_neon, avm_highbd_8_variance128x128_sve);
    SET_NEON_SVE(avm_highbd_8_variance128x64, avm_highbd_8_variance128x64_c, avm_highbd_8_variance128x64_neon, avm_highbd_8_variance128x64_sve);
    SET_NEON_SVE(avm_highbd_8_variance64x128, avm_highbd_8_variance64x128_c, avm_highbd_8_variance64x128_neon, avm_highbd_8_variance64x128_sve);
    SET_NEON_SVE(avm_highbd_8_variance64x8, avm_highbd_8_variance64x8_c, avm_highbd_8_variance64x8_neon, avm_highbd_8_variance64x8_sve);
    SET_NEON_SVE(avm_highbd_8_variance8x64, avm_highbd_8_variance8x64_c, avm_highbd_8_variance8x64_neon, avm_highbd_8_variance8x64_sve);
    SET_NEON_SVE(avm_highbd_8_variance32x4, avm_highbd_8_variance32x4_c, avm_highbd_8_variance32x4_neon, avm_highbd_8_variance32x4_sve);
    SET_NEON_SVE(avm_highbd_8_variance4x32, avm_highbd_8_variance4x32_c, avm_highbd_8_variance4x32_neon, avm_highbd_8_variance4x32_sve);
    SET_NEON_SVE(avm_highbd_8_variance128x256, avm_highbd_8_variance128x256_c, avm_highbd_8_variance128x256_neon, avm_highbd_8_variance128x256_sve);
    SET_NEON_SVE(avm_highbd_8_variance256x128, avm_highbd_8_variance256x128_c, avm_highbd_8_variance256x128_neon, avm_highbd_8_variance256x128_sve);
    SET_NEON_SVE(avm_highbd_8_variance256x256, avm_highbd_8_variance256x256_c, avm_highbd_8_variance256x256_neon, avm_highbd_8_variance256x256_sve);

    SET_NEON_SVE(avm_highbd_10_variance64x16, avm_highbd_10_variance64x16_c, avm_highbd_10_variance64x16_neon, avm_highbd_10_variance64x16_sve);
    SET_NEON_SVE(avm_highbd_10_variance16x64, avm_highbd_10_variance16x64_c, avm_highbd_10_variance16x64_neon, avm_highbd_10_variance16x64_sve);
    SET_NEON_SVE(avm_highbd_10_variance32x8, avm_highbd_10_variance32x8_c, avm_highbd_10_variance32x8_neon, avm_highbd_10_variance32x8_sve);
    SET_NEON_SVE(avm_highbd_10_variance8x32, avm_highbd_10_variance8x32_c, avm_highbd_10_variance8x32_neon, avm_highbd_10_variance8x32_sve);
    SET_NEON_SVE(avm_highbd_10_variance16x4, avm_highbd_10_variance16x4_c, avm_highbd_10_variance16x4_neon, avm_highbd_10_variance16x4_sve);
    SET_NEON_SVE(avm_highbd_10_variance4x16, avm_highbd_10_variance4x16_c, avm_highbd_10_variance4x16_neon, avm_highbd_10_variance4x16_sve);
    SET_NEON_SVE(avm_highbd_10_variance32x16, avm_highbd_10_variance32x16_c, avm_highbd_10_variance32x16_neon, avm_highbd_10_variance32x16_sve);
    SET_NEON_SVE(avm_highbd_10_variance16x32, avm_highbd_10_variance16x32_c, avm_highbd_10_variance16x32_neon, avm_highbd_10_variance16x32_sve);
    SET_NEON_SVE(avm_highbd_10_variance64x32, avm_highbd_10_variance64x32_c, avm_highbd_10_variance64x32_neon, avm_highbd_10_variance64x32_sve);
    SET_NEON_SVE(avm_highbd_10_variance32x64, avm_highbd_10_variance32x64_c, avm_highbd_10_variance32x64_neon, avm_highbd_10_variance32x64_sve);
    SET_NEON_SVE(avm_highbd_10_variance32x32, avm_highbd_10_variance32x32_c, avm_highbd_10_variance32x32_neon, avm_highbd_10_variance32x32_sve);
    SET_NEON_SVE(avm_highbd_10_variance64x64, avm_highbd_10_variance64x64_c, avm_highbd_10_variance64x64_neon, avm_highbd_10_variance64x64_sve);
    SET_NEON_SVE(avm_highbd_10_variance16x16, avm_highbd_10_variance16x16_c, avm_highbd_10_variance16x16_neon, avm_highbd_10_variance16x16_sve);
    SET_NEON_SVE(avm_highbd_10_variance16x8, avm_highbd_10_variance16x8_c, avm_highbd_10_variance16x8_neon, avm_highbd_10_variance16x8_sve);
    SET_NEON_SVE(avm_highbd_10_variance8x16, avm_highbd_10_variance8x16_c, avm_highbd_10_variance8x16_neon, avm_highbd_10_variance8x16_sve);
    SET_NEON_SVE(avm_highbd_10_variance8x8, avm_highbd_10_variance8x8_c, avm_highbd_10_variance8x8_neon, avm_highbd_10_variance8x8_sve);
    SET_NEON_SVE(avm_highbd_10_variance8x4, avm_highbd_10_variance8x4_c, avm_highbd_10_variance8x4_neon, avm_highbd_10_variance8x4_sve);
    SET_NEON_SVE(avm_highbd_10_variance4x8, avm_highbd_10_variance4x8_c, avm_highbd_10_variance4x8_neon, avm_highbd_10_variance4x8_sve);
    SET_NEON_SVE(avm_highbd_10_variance4x4, avm_highbd_10_variance4x4_c, avm_highbd_10_variance4x4_neon, avm_highbd_10_variance4x4_sve);
    SET_NEON_SVE(avm_highbd_10_variance128x128, avm_highbd_10_variance128x128_c, avm_highbd_10_variance128x128_neon, avm_highbd_10_variance128x128_sve);
    SET_NEON_SVE(avm_highbd_10_variance128x64, avm_highbd_10_variance128x64_c, avm_highbd_10_variance128x64_neon, avm_highbd_10_variance128x64_sve);
    SET_NEON_SVE(avm_highbd_10_variance64x128, avm_highbd_10_variance64x128_c, avm_highbd_10_variance64x128_neon, avm_highbd_10_variance64x128_sve);
    SET_NEON_SVE(avm_highbd_10_variance64x8, avm_highbd_10_variance64x8_c, avm_highbd_10_variance64x8_neon, avm_highbd_10_variance64x8_sve);
    SET_NEON_SVE(avm_highbd_10_variance8x64, avm_highbd_10_variance8x64_c, avm_highbd_10_variance8x64_neon, avm_highbd_10_variance8x64_sve);
    SET_NEON_SVE(avm_highbd_10_variance32x4, avm_highbd_10_variance32x4_c, avm_highbd_10_variance32x4_neon, avm_highbd_10_variance32x4_sve);
    SET_NEON_SVE(avm_highbd_10_variance4x32, avm_highbd_10_variance4x32_c, avm_highbd_10_variance4x32_neon, avm_highbd_10_variance4x32_sve);
    SET_NEON_SVE(avm_highbd_10_variance128x256, avm_highbd_10_variance128x256_c, avm_highbd_10_variance128x256_neon, avm_highbd_10_variance128x256_sve);
    SET_NEON_SVE(avm_highbd_10_variance256x128, avm_highbd_10_variance256x128_c, avm_highbd_10_variance256x128_neon, avm_highbd_10_variance256x128_sve);
    SET_NEON_SVE(avm_highbd_10_variance256x256, avm_highbd_10_variance256x256_c, avm_highbd_10_variance256x256_neon, avm_highbd_10_variance256x256_sve);

    SET_ONLY_C(avm_highbd_masked_sad64x16, avm_highbd_masked_sad64x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x64, avm_highbd_masked_sad16x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x8, avm_highbd_masked_sad32x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x32, avm_highbd_masked_sad8x32_c);
    SET_ONLY_C(avm_highbd_masked_sad16x4, avm_highbd_masked_sad16x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x16, avm_highbd_masked_sad4x16_c);
    SET_ONLY_C(avm_highbd_masked_sad32x16, avm_highbd_masked_sad32x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x32, avm_highbd_masked_sad16x32_c);
    SET_ONLY_C(avm_highbd_masked_sad64x32, avm_highbd_masked_sad64x32_c);
    SET_ONLY_C(avm_highbd_masked_sad32x64, avm_highbd_masked_sad32x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x32, avm_highbd_masked_sad32x32_c);
    SET_ONLY_C(avm_highbd_masked_sad64x64, avm_highbd_masked_sad64x64_c);
    SET_ONLY_C(avm_highbd_masked_sad16x16, avm_highbd_masked_sad16x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x8, avm_highbd_masked_sad16x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x16, avm_highbd_masked_sad8x16_c);
    SET_ONLY_C(avm_highbd_masked_sad8x8, avm_highbd_masked_sad8x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x4, avm_highbd_masked_sad8x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x8, avm_highbd_masked_sad4x8_c);
    SET_ONLY_C(avm_highbd_masked_sad4x4, avm_highbd_masked_sad4x4_c);
    SET_ONLY_C(avm_highbd_masked_sad128x128, avm_highbd_masked_sad128x128_c);
    SET_ONLY_C(avm_highbd_masked_sad128x64, avm_highbd_masked_sad128x64_c);
    SET_ONLY_C(avm_highbd_masked_sad64x128, avm_highbd_masked_sad64x128_c);
    SET_ONLY_C(avm_highbd_masked_sad64x8, avm_highbd_masked_sad64x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x64, avm_highbd_masked_sad8x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x4, avm_highbd_masked_sad32x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x32, avm_highbd_masked_sad4x32_c);
    SET_ONLY_C(avm_highbd_masked_sad128x256, avm_highbd_masked_sad128x256_c);
    SET_ONLY_C(avm_highbd_masked_sad256x128, avm_highbd_masked_sad256x128_c);
    SET_ONLY_C(avm_highbd_masked_sad256x256, avm_highbd_masked_sad256x256_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x16, avm_highbd_8_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x64, avm_highbd_8_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x8, avm_highbd_8_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x32, avm_highbd_8_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x4, avm_highbd_8_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x16, avm_highbd_8_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x16, avm_highbd_8_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x32, avm_highbd_8_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x32, avm_highbd_8_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x64, avm_highbd_8_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x32, avm_highbd_8_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x64, avm_highbd_8_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x16, avm_highbd_8_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x8, avm_highbd_8_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x16, avm_highbd_8_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x8, avm_highbd_8_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x4, avm_highbd_8_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x8, avm_highbd_8_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x4, avm_highbd_8_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x128, avm_highbd_8_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x64, avm_highbd_8_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x128, avm_highbd_8_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x8, avm_highbd_8_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x64, avm_highbd_8_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x4, avm_highbd_8_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x32, avm_highbd_8_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x256, avm_highbd_8_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance256x128, avm_highbd_8_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance256x256, avm_highbd_8_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x16, avm_highbd_10_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x64, avm_highbd_10_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x8, avm_highbd_10_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x32, avm_highbd_10_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x4, avm_highbd_10_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x16, avm_highbd_10_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x16, avm_highbd_10_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x32, avm_highbd_10_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x32, avm_highbd_10_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x64, avm_highbd_10_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x32, avm_highbd_10_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x64, avm_highbd_10_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x16, avm_highbd_10_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x8, avm_highbd_10_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x16, avm_highbd_10_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x8, avm_highbd_10_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x4, avm_highbd_10_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x8, avm_highbd_10_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x4, avm_highbd_10_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x128, avm_highbd_10_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x64, avm_highbd_10_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x128, avm_highbd_10_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x8, avm_highbd_10_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x64, avm_highbd_10_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x4, avm_highbd_10_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x32, avm_highbd_10_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x256, avm_highbd_10_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance256x128, avm_highbd_10_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance256x256, avm_highbd_10_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_highbd_comp_mask_pred, avm_highbd_comp_mask_pred_c);
    SET_ONLY_C(avm_masked_sad64x16, avm_masked_sad64x16_c);
    SET_ONLY_C(avm_masked_sad16x64, avm_masked_sad16x64_c);
    SET_ONLY_C(avm_masked_sad32x8, avm_masked_sad32x8_c);
    SET_ONLY_C(avm_masked_sad8x32, avm_masked_sad8x32_c);
    SET_ONLY_C(avm_masked_sad16x4, avm_masked_sad16x4_c);
    SET_ONLY_C(avm_masked_sad4x16, avm_masked_sad4x16_c);
    SET_ONLY_C(avm_masked_sad32x16, avm_masked_sad32x16_c);
    SET_ONLY_C(avm_masked_sad16x32, avm_masked_sad16x32_c);
    SET_ONLY_C(avm_masked_sad64x32, avm_masked_sad64x32_c);
    SET_ONLY_C(avm_masked_sad32x64, avm_masked_sad32x64_c);
    SET_ONLY_C(avm_masked_sad32x32, avm_masked_sad32x32_c);
    SET_ONLY_C(avm_masked_sad64x64, avm_masked_sad64x64_c);
    SET_ONLY_C(avm_masked_sad16x16, avm_masked_sad16x16_c);
    SET_ONLY_C(avm_masked_sad16x8, avm_masked_sad16x8_c);
    SET_ONLY_C(avm_masked_sad8x16, avm_masked_sad8x16_c);
    SET_ONLY_C(avm_masked_sad8x8, avm_masked_sad8x8_c);
    SET_ONLY_C(avm_masked_sad8x4, avm_masked_sad8x4_c);
    SET_ONLY_C(avm_masked_sad4x8, avm_masked_sad4x8_c);
    SET_ONLY_C(avm_masked_sad4x4, avm_masked_sad4x4_c);
    SET_ONLY_C(avm_masked_sad128x128, avm_masked_sad128x128_c);
    SET_ONLY_C(avm_masked_sad128x64, avm_masked_sad128x64_c);
    SET_ONLY_C(avm_masked_sad64x128, avm_masked_sad64x128_c);
    SET_ONLY_C(avm_masked_sad64x8, avm_masked_sad64x8_c);
    SET_ONLY_C(avm_masked_sad8x64, avm_masked_sad8x64_c);
    SET_ONLY_C(avm_masked_sad32x4, avm_masked_sad32x4_c);
    SET_ONLY_C(avm_masked_sad4x32, avm_masked_sad4x32_c);
    SET_ONLY_C(avm_masked_sad128x256, avm_masked_sad128x256_c);
    SET_ONLY_C(avm_masked_sad256x128, avm_masked_sad256x128_c);
    SET_ONLY_C(avm_masked_sad256x256, avm_masked_sad256x256_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x16, avm_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x64, avm_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x8, avm_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x32, avm_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x4, avm_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x16, avm_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x16, avm_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x32, avm_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x32, avm_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x64, avm_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x32, avm_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x64, avm_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x16, avm_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x8, avm_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x16, avm_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x8, avm_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x4, avm_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x8, avm_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x4, avm_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x128, avm_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x64, avm_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x128, avm_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x8, avm_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x64, avm_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x4, avm_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x32, avm_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x256, avm_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance256x128, avm_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance256x256, avm_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_comp_mask_pred, avm_comp_mask_pred_c);
    // TODO:SB256 SIMD
    SET_ONLY_C(svt_aom_sub_pixel_variance256x256, svt_aom_sub_pixel_variance256x256_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance256x128, svt_aom_sub_pixel_variance256x128_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance128x256, svt_aom_sub_pixel_variance128x256_c);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance128x128, svt_aom_sub_pixel_variance128x128_c, svt_aom_sub_pixel_variance128x128_neon, svt_aom_sub_pixel_variance128x128_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance128x64, svt_aom_sub_pixel_variance128x64_c, svt_aom_sub_pixel_variance128x64_neon, svt_aom_sub_pixel_variance128x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance16x16, svt_aom_sub_pixel_variance16x16_c, svt_aom_sub_pixel_variance16x16_neon, svt_aom_sub_pixel_variance16x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance16x32, svt_aom_sub_pixel_variance16x32_c, svt_aom_sub_pixel_variance16x32_neon, svt_aom_sub_pixel_variance16x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance16x4, svt_aom_sub_pixel_variance16x4_c, svt_aom_sub_pixel_variance16x4_neon, svt_aom_sub_pixel_variance16x4_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance16x64, svt_aom_sub_pixel_variance16x64_c, svt_aom_sub_pixel_variance16x64_neon, svt_aom_sub_pixel_variance16x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance16x8, svt_aom_sub_pixel_variance16x8_c, svt_aom_sub_pixel_variance16x8_neon, svt_aom_sub_pixel_variance16x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance32x16, svt_aom_sub_pixel_variance32x16_c, svt_aom_sub_pixel_variance32x16_neon, svt_aom_sub_pixel_variance32x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance32x32, svt_aom_sub_pixel_variance32x32_c, svt_aom_sub_pixel_variance32x32_neon, svt_aom_sub_pixel_variance32x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance32x64, svt_aom_sub_pixel_variance32x64_c, svt_aom_sub_pixel_variance32x64_neon, svt_aom_sub_pixel_variance32x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance32x8, svt_aom_sub_pixel_variance32x8_c, svt_aom_sub_pixel_variance32x8_neon, svt_aom_sub_pixel_variance32x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance4x16, svt_aom_sub_pixel_variance4x16_c, svt_aom_sub_pixel_variance4x16_neon, svt_aom_sub_pixel_variance4x16_neon_dotprod);
    SET_NEON(svt_aom_sub_pixel_variance4x4, svt_aom_sub_pixel_variance4x4_c, svt_aom_sub_pixel_variance4x4_neon);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance4x8, svt_aom_sub_pixel_variance4x8_c, svt_aom_sub_pixel_variance4x8_neon, svt_aom_sub_pixel_variance4x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance64x128, svt_aom_sub_pixel_variance64x128_c, svt_aom_sub_pixel_variance64x128_neon, svt_aom_sub_pixel_variance64x128_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance64x16, svt_aom_sub_pixel_variance64x16_c, svt_aom_sub_pixel_variance64x16_neon, svt_aom_sub_pixel_variance64x16_neon_dotprod);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x32, svt_aom_sub_pixel_variance4x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x4, svt_aom_sub_pixel_variance32x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x64, svt_aom_sub_pixel_variance8x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x8, svt_aom_sub_pixel_variance64x8_c);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance64x32, svt_aom_sub_pixel_variance64x32_c, svt_aom_sub_pixel_variance64x32_neon, svt_aom_sub_pixel_variance64x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance64x64, svt_aom_sub_pixel_variance64x64_c, svt_aom_sub_pixel_variance64x64_neon, svt_aom_sub_pixel_variance64x64_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance8x16, svt_aom_sub_pixel_variance8x16_c, svt_aom_sub_pixel_variance8x16_neon, svt_aom_sub_pixel_variance8x16_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance8x32, svt_aom_sub_pixel_variance8x32_c, svt_aom_sub_pixel_variance8x32_neon, svt_aom_sub_pixel_variance8x32_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance8x4, svt_aom_sub_pixel_variance8x4_c, svt_aom_sub_pixel_variance8x4_neon, svt_aom_sub_pixel_variance8x4_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_aom_sub_pixel_variance8x8, svt_aom_sub_pixel_variance8x8_c, svt_aom_sub_pixel_variance8x8_neon, svt_aom_sub_pixel_variance8x8_neon_dotprod);

    SET_ONLY_C(avm_convolve_copy, avm_convolve_copy_c);
    //QIQ
    //transform
    SET_NEON(svt_av2_fwd_txfm2d_4x4, svt_av2_transform_two_d_4x4_c, svt_av2_fwd_txfm2d_4x4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x8, svt_av2_fwd_txfm2d_4x8_c, svt_av2_fwd_txfm2d_4x8_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x16, svt_av2_fwd_txfm2d_4x16_c, svt_av2_fwd_txfm2d_4x16_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x4, svt_av2_fwd_txfm2d_8x4_c, svt_av2_fwd_txfm2d_8x4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x8, svt_av2_transform_two_d_8x8_c, svt_av2_fwd_txfm2d_8x8_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x16, svt_av2_fwd_txfm2d_8x16_c, svt_av2_fwd_txfm2d_8x16_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x32, svt_av2_fwd_txfm2d_8x32_c, svt_av2_fwd_txfm2d_8x32_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x4, svt_av2_fwd_txfm2d_16x4_c, svt_av2_fwd_txfm2d_16x4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x8, svt_av2_fwd_txfm2d_16x8_c, svt_av2_fwd_txfm2d_16x8_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x16, svt_av2_transform_two_d_16x16_c, svt_av2_fwd_txfm2d_16x16_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x32, svt_av2_fwd_txfm2d_16x32_c, svt_av2_fwd_txfm2d_16x32_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x64, svt_av2_fwd_txfm2d_16x64_c, svt_av2_fwd_txfm2d_16x64_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x8, svt_av2_fwd_txfm2d_32x8_c, svt_av2_fwd_txfm2d_32x8_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x16, svt_av2_fwd_txfm2d_32x16_c, svt_av2_fwd_txfm2d_32x16_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x32, svt_av2_transform_two_d_32x32_c, svt_av2_fwd_txfm2d_32x32_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x64, svt_av2_fwd_txfm2d_32x64_c, svt_av2_fwd_txfm2d_32x64_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x16, svt_av2_fwd_txfm2d_64x16_c, svt_av2_fwd_txfm2d_64x16_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x32, svt_av2_fwd_txfm2d_64x32_c, svt_av2_fwd_txfm2d_64x32_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x64, svt_av2_transform_two_d_64x64_c, svt_av2_fwd_txfm2d_64x64_neon);

    SET_NEON(svt_handle_transform16x64, svt_handle_transform16x64_c, svt_handle_transform16x64_neon);
    SET_NEON(svt_handle_transform32x64, svt_handle_transform32x64_c, svt_handle_transform32x64_neon);
    SET_NEON(svt_handle_transform64x16, svt_handle_transform64x16_c, svt_handle_transform64x16_neon);
    SET_NEON(svt_handle_transform64x32, svt_handle_transform64x32_c, svt_handle_transform64x32_neon);
    SET_NEON(svt_handle_transform64x64, svt_handle_transform64x64_c, svt_handle_transform64x64_neon);
    SET_NEON(svt_handle_transform16x64_N2_N4, svt_handle_transform16x64_N2_N4_c, svt_handle_transform16x64_N2_N4_neon);
    SET_NEON(svt_handle_transform32x64_N2_N4, svt_handle_transform32x64_N2_N4_c, svt_handle_transform32x64_N2_N4_neon);
    SET_NEON(svt_handle_transform64x16_N2_N4, svt_handle_transform64x16_N2_N4_c, svt_handle_transform64x16_N2_N4_neon);
    SET_NEON(svt_handle_transform64x32_N2_N4, svt_handle_transform64x32_N2_N4_c, svt_handle_transform64x32_N2_N4_neon);
    SET_NEON(svt_handle_transform64x64_N2_N4, svt_handle_transform64x64_N2_N4_c, svt_handle_transform64x64_N2_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x4_N2, svt_aom_transform_two_d_4x4_N2_c, svt_av2_fwd_txfm2d_4x4_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x8_N2, svt_av2_fwd_txfm2d_4x8_N2_c, svt_av2_fwd_txfm2d_4x8_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x16_N2, svt_av2_fwd_txfm2d_4x16_N2_c, svt_av2_fwd_txfm2d_4x16_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x4_N2, svt_av2_fwd_txfm2d_8x4_N2_c, svt_av2_fwd_txfm2d_8x4_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x8_N2, svt_aom_transform_two_d_8x8_N2_c, svt_av2_fwd_txfm2d_8x8_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x16_N2, svt_av2_fwd_txfm2d_8x16_N2_c, svt_av2_fwd_txfm2d_8x16_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x32_N2, svt_av2_fwd_txfm2d_8x32_N2_c, svt_av2_fwd_txfm2d_8x32_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x4_N2, svt_av2_fwd_txfm2d_16x4_N2_c, svt_av2_fwd_txfm2d_16x4_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x8_N2, svt_av2_fwd_txfm2d_16x8_N2_c, svt_av2_fwd_txfm2d_16x8_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x16_N2, svt_aom_transform_two_d_16x16_N2_c, svt_av2_fwd_txfm2d_16x16_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x32_N2, svt_av2_fwd_txfm2d_16x32_N2_c, svt_av2_fwd_txfm2d_16x32_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x64_N2, svt_av2_fwd_txfm2d_16x64_N2_c, svt_av2_fwd_txfm2d_16x64_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x8_N2, svt_av2_fwd_txfm2d_32x8_N2_c, svt_av2_fwd_txfm2d_32x8_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x16_N2, svt_av2_fwd_txfm2d_32x16_N2_c, svt_av2_fwd_txfm2d_32x16_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x32_N2, svt_aom_transform_two_d_32x32_N2_c, svt_av2_fwd_txfm2d_32x32_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x64_N2, svt_av2_fwd_txfm2d_32x64_N2_c, svt_av2_fwd_txfm2d_32x64_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x16_N2, svt_av2_fwd_txfm2d_64x16_N2_c, svt_av2_fwd_txfm2d_64x16_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x32_N2, svt_av2_fwd_txfm2d_64x32_N2_c, svt_av2_fwd_txfm2d_64x32_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x64_N2, svt_aom_transform_two_d_64x64_N2_c, svt_av2_fwd_txfm2d_64x64_N2_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x4_N4, svt_aom_transform_two_d_4x4_N4_c, svt_av2_fwd_txfm2d_4x4_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x8_N4, svt_av2_fwd_txfm2d_4x8_N4_c, svt_av2_fwd_txfm2d_4x8_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_4x16_N4, svt_av2_fwd_txfm2d_4x16_N4_c, svt_av2_fwd_txfm2d_4x16_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x4_N4, svt_av2_fwd_txfm2d_8x4_N4_c, svt_av2_fwd_txfm2d_8x4_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x8_N4, svt_aom_transform_two_d_8x8_N4_c, svt_av2_fwd_txfm2d_8x8_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x16_N4, svt_av2_fwd_txfm2d_8x16_N4_c, svt_av2_fwd_txfm2d_8x16_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_8x32_N4, svt_av2_fwd_txfm2d_8x32_N4_c, svt_av2_fwd_txfm2d_8x32_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x4_N4, svt_av2_fwd_txfm2d_16x4_N4_c, svt_av2_fwd_txfm2d_16x4_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x8_N4, svt_av2_fwd_txfm2d_16x8_N4_c, svt_av2_fwd_txfm2d_16x8_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x16_N4, svt_aom_transform_two_d_16x16_N4_c, svt_av2_fwd_txfm2d_16x16_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x32_N4, svt_av2_fwd_txfm2d_16x32_N4_c, svt_av2_fwd_txfm2d_16x32_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_16x64_N4, svt_av2_fwd_txfm2d_16x64_N4_c, svt_av2_fwd_txfm2d_16x64_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x8_N4, svt_av2_fwd_txfm2d_32x8_N4_c, svt_av2_fwd_txfm2d_32x8_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x16_N4, svt_av2_fwd_txfm2d_32x16_N4_c, svt_av2_fwd_txfm2d_32x16_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x32_N4, svt_aom_transform_two_d_32x32_N4_c, svt_av2_fwd_txfm2d_32x32_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_32x64_N4, svt_av2_fwd_txfm2d_32x64_N4_c, svt_av2_fwd_txfm2d_32x64_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x16_N4, svt_av2_fwd_txfm2d_64x16_N4_c, svt_av2_fwd_txfm2d_64x16_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x32_N4, svt_av2_fwd_txfm2d_64x32_N4_c, svt_av2_fwd_txfm2d_64x32_N4_neon);
    SET_NEON(svt_av2_fwd_txfm2d_64x64_N4, svt_aom_transform_two_d_64x64_N4_c, svt_av2_fwd_txfm2d_64x64_N4_neon);
    SET_ONLY_C(svt_av2_fwht4x4, svt_av2_fwht4x4_c);
    SET_ONLY_C(svt_aom_fft2x2_float, svt_aom_fft2x2_float_c);
    SET_ONLY_C(svt_aom_fft4x4_float, svt_aom_fft4x4_float_c);
    SET_ONLY_C(svt_aom_fft16x16_float, svt_aom_fft16x16_float_c);
    SET_ONLY_C(svt_aom_fft32x32_float, svt_aom_fft32x32_float_c);
    SET_ONLY_C(svt_aom_fft8x8_float, svt_aom_fft8x8_float_c);
    SET_ONLY_C(svt_aom_ifft16x16_float, svt_aom_ifft16x16_float_c);
    SET_ONLY_C(svt_aom_ifft32x32_float, svt_aom_ifft32x32_float_c);
    SET_ONLY_C(svt_aom_ifft8x8_float, svt_aom_ifft8x8_float_c);
    SET_ONLY_C(svt_aom_ifft2x2_float, svt_aom_ifft2x2_float_c);
    SET_ONLY_C(svt_aom_ifft4x4_float, svt_aom_ifft4x4_float_c);
    SET_NEON(svt_av2_get_nz_map_contexts, svt_av2_get_nz_map_contexts_c, svt_av2_get_nz_map_contexts_neon);
    SET_NEON_NEON_DOTPROD_SVE_NEOVERSE_V2(svt_sad_loop_kernel, svt_sad_loop_kernel_c, svt_sad_loop_kernel_neon, svt_sad_loop_kernel_neon_dotprod, svt_sad_loop_kernel_sve, svt_sad_loop_kernel_neoverse_v2);
    SET_NEON(svt_av2_apply_zz_based_temporal_filter_planewise_medium, svt_av2_apply_zz_based_temporal_filter_planewise_medium_c, svt_av2_apply_zz_based_temporal_filter_planewise_medium_neon);
    SET_NEON(svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_c, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_neon);
    SET_NEON(svt_av2_apply_temporal_filter_planewise_medium, svt_av2_apply_temporal_filter_planewise_medium_c, svt_av2_apply_temporal_filter_planewise_medium_neon);
    SET_NEON(svt_av2_apply_temporal_filter_planewise_medium_hbd, svt_av2_apply_temporal_filter_planewise_medium_hbd_c, svt_av2_apply_temporal_filter_planewise_medium_hbd_neon);
    SET_NEON_SVE(get_final_filtered_pixels, svt_aom_get_final_filtered_pixels_c, svt_aom_get_final_filtered_pixels_neon, svt_aom_get_final_filtered_pixels_sve);
    SET_NEON(apply_filtering_central, svt_aom_apply_filtering_central_c, svt_aom_apply_filtering_central_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(apply_filtering_central_highbd, svt_aom_apply_filtering_central_highbd_c, svt_aom_apply_filtering_central_highbd_neon);
#endif
    SET_NEON(downsample_2d, svt_aom_downsample_2d_c, svt_aom_downsample_2d_neon);
    SET_NEON_NEON_DOTPROD(svt_ext_sad_calculation_8x8_16x16, svt_ext_sad_calculation_8x8_16x16_c, svt_ext_sad_calculation_8x8_16x16_neon, svt_ext_sad_calculation_8x8_16x16_neon_dotprod);
    SET_NEON(svt_ext_sad_calculation_32x32_64x64, svt_ext_sad_calculation_32x32_64x64_c, svt_ext_sad_calculation_32x32_64x64_neon);
    SET_NEON(svt_ext_all_sad_calculation_8x8_16x16, svt_ext_all_sad_calculation_8x8_16x16_c, svt_ext_all_sad_calculation_8x8_16x16_neon);
    SET_NEON(svt_ext_eight_sad_calculation_32x32_64x64, svt_ext_eight_sad_calculation_32x32_64x64_c, svt_ext_eight_sad_calculation_32x32_64x64_neon);
    SET_ONLY_C(svt_initialize_buffer_32bits, svt_initialize_buffer_32bits_c);
    SET_NEON(svt_nxm_sad_kernel, svt_nxm_sad_kernel_helper_c, svt_nxm_sad_kernel_helper_neon);
    SET_ONLY_C(svt_compute_mean_8x8, svt_compute_mean_c);
    SET_ONLY_C(svt_compute_mean_square_values_8x8, svt_compute_mean_squared_values_c);
    SET_NEON_NEON_DOTPROD(svt_compute_interm_var_four8x8, svt_compute_interm_var_four8x8_c, svt_compute_interm_var_four8x8_neon, svt_compute_interm_var_four8x8_neon_dotprod);
    SET_NEON(sad_16b_kernel, svt_aom_sad_16b_kernel_c, svt_aom_sad_16b_kernel_neon);
    SET_NEON_NEON_DOTPROD_SVE(svt_av2_compute_cross_correlation, svt_av2_compute_cross_correlation_c, svt_av2_compute_cross_correlation_neon, svt_av2_compute_cross_correlation_neon_dotprod, svt_av2_compute_cross_correlation_sve);
    SET_NEON(variance_highbd, svt_aom_variance_highbd_c, svt_aom_variance_highbd_neon);
    SET_NEON(svt_unpack_and_2bcompress, svt_unpack_and_2bcompress_c, svt_unpack_and_2bcompress_neon);
    SET_NEON(svt_estimate_noise_fp16, svt_estimate_noise_fp16_c, svt_estimate_noise_fp16_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_estimate_noise_highbd_fp16, svt_estimate_noise_highbd_fp16_c, svt_estimate_noise_highbd_fp16_neon);
#endif
#if CONFIG_ENABLE_VMAF
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_vmaf_compute_avg_mad, svt_vmaf_compute_avg_mad_c, svt_vmaf_compute_avg_mad_neon, svt_vmaf_compute_avg_mad_neon_dotprod, svt_vmaf_compute_avg_mad_neon_i8mm);
    SET_NEON(svt_vmaf_apply_unsharp_row, svt_vmaf_apply_unsharp_row_c, svt_vmaf_apply_unsharp_row_neon);
    SET_NEON(svt_vmaf_vpass_row, svt_vmaf_vpass_row_c, svt_vmaf_vpass_row_neon);
    SET_NEON_NEON_DOTPROD_SVE(svt_vmaf_compute_gradient_coherence, svt_vmaf_compute_gradient_coherence_c, svt_vmaf_compute_gradient_coherence_neon, svt_vmaf_compute_gradient_coherence_neon_dotprod, svt_vmaf_compute_gradient_coherence_sve);
    SET_NEON(svt_vmaf_count_detail_le, svt_vmaf_count_detail_le_c, svt_vmaf_count_detail_le_neon);
    SET_NEON(svt_vmaf_hpass_row, svt_vmaf_hpass_row_c, svt_vmaf_hpass_row_neon);
#endif
    SET_NEON(svt_copy_mi_map_grid, svt_copy_mi_map_grid_c, svt_copy_mi_map_grid_neon);
#if CONFIG_ENABLE_FILM_GRAIN
    SET_ONLY_C(svt_av2_add_block_observations_internal, svt_av2_add_block_observations_internal_c);
    SET_ONLY_C(svt_av2_pointwise_multiply, svt_av2_pointwise_multiply_c);
    SET_ONLY_C(svt_av2_apply_window_function_to_plane, svt_av2_apply_window_function_to_plane_c);
    SET_ONLY_C(svt_aom_noise_tx_filter, svt_aom_noise_tx_filter_c);
    SET_ONLY_C(svt_aom_flat_block_finder_extract_block, svt_aom_flat_block_finder_extract_block_c);
#endif
    SET_ONLY_C(svt_av2_interpolate_core, svt_av2_interpolate_core_c);
    SET_ONLY_C(svt_av2_down2_symeven, svt_av2_down2_symeven_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_interpolate_core, svt_av2_highbd_interpolate_core_c);
    SET_ONLY_C(svt_av2_highbd_down2_symeven, svt_av2_highbd_down2_symeven_c);
    SET_ONLY_C(svt_av2_highbd_resize_plane, svt_av2_highbd_resize_plane_c);
#endif
    SET_ONLY_C(svt_av2_resize_plane, svt_av2_resize_plane_c);
    SET_NEON_SVE(svt_av2_compute_cul_level, svt_av2_compute_cul_level_c, svt_av2_compute_cul_level_neon, svt_av2_compute_cul_level_sve);
    SET_NEON_NEON_DOTPROD(svt_ssim_8x8, svt_ssim_8x8_c, svt_ssim_8x8_c, svt_ssim_8x8_neon_dotprod);
    SET_NEON_NEON_DOTPROD(svt_ssim_4x4, svt_ssim_4x4_c, svt_ssim_4x4_c, svt_ssim_4x4_neon_dotprod);
    SET_NEON(svt_ssim_8x8_hbd, svt_ssim_8x8_hbd_c, svt_ssim_8x8_hbd_neon);
    SET_NEON(svt_ssim_4x4_hbd, svt_ssim_4x4_hbd_c, svt_ssim_4x4_hbd_neon);
#else
    SET_ONLY_C(svt_aom_sse, svt_aom_sse_c);
    SET_ONLY_C(svt_aom_highbd_sse, svt_aom_highbd_sse_c);
    SET_ONLY_C(svt_av2_wedge_compute_delta_squares, svt_av2_wedge_compute_delta_squares_c);
    SET_ONLY_C(svt_av2_wedge_sign_from_residuals, svt_av2_wedge_sign_from_residuals_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
    SET_ONLY_C(svt_aom_quantize_b, svt_aom_quantize_b_c);
    SET_ONLY_C(av2_pre_quant, av2_pre_quant_c);
    SET_ONLY_C(av2_decide_states, av2_decide_states_c);
    SET_ONLY_C(av2_update_nbr_diagonal, av2_update_nbr_diagonal_c);
    SET_ONLY_C(av2_update_states, av2_update_states_c);
    SET_ONLY_C(av2_get_coeff_ctx, av2_get_coeff_ctx_c);
    SET_ONLY_C(av2_get_rate_dist_def_luma, av2_get_rate_dist_def_luma_c);
    SET_ONLY_C(av2_get_rate_dist_lf_luma, av2_get_rate_dist_lf_luma_c);
    SET_ONLY_C(av2_trellis_loop_diagonal_st8, av2_trellis_loop_diagonal_st8_c);
    SET_ONLY_C(av2_calc_block_eob_rate, av2_calc_block_eob_rate_c);
    SET_ONLY_C(av2_find_best_path, av2_find_best_path_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_quantize_b, svt_aom_highbd_quantize_b_c);
#endif
    SET_ONLY_C(svt_av2_quantize_b_qm, svt_aom_quantize_b_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_quantize_b_qm, svt_aom_highbd_quantize_b_c);
#endif
    SET_ONLY_C(svt_av2_quantize_fp, svt_av2_quantize_fp_c);
    SET_ONLY_C(svt_av2_quantize_fp_32x32, svt_av2_quantize_fp_32x32_c);
    SET_ONLY_C(svt_av2_quantize_fp_64x64, svt_av2_quantize_fp_64x64_c);
    SET_ONLY_C(av2_highbd_quantize_fp, av2_highbd_quantize_fp_c);
    SET_ONLY_C(svt_av2_quantize_fp_qm, svt_av2_quantize_fp_qm_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_quantize_fp_qm, svt_av2_highbd_quantize_fp_qm_c);
    SET_ONLY_C(svt_aom_highbd_mse16x16, svt_aom_highbd_mse16x16_c);
#endif

    //SAD
    SET_ONLY_C(svt_aom_mse16x16, svt_aom_mse16x16_c);
    SET_ONLY_C(svt_aom_sad4x4, svt_aom_sad4x4_c);
    SET_ONLY_C(svt_aom_sad4x4x4d, svt_aom_sad4x4x4d_c);
    SET_ONLY_C(svt_aom_sad4x16, svt_aom_sad4x16_c);
    SET_ONLY_C(svt_aom_sad4x16x4d, svt_aom_sad4x16x4d_c);
    SET_ONLY_C(svt_aom_sad4x8, svt_aom_sad4x8_c);
    SET_ONLY_C(svt_aom_sad4x8x4d, svt_aom_sad4x8x4d_c);
    SET_ONLY_C(svt_aom_sad64x128x4d, svt_aom_sad64x128x4d_c);
    SET_ONLY_C(svt_aom_sad64x16x4d, svt_aom_sad64x16x4d_c);
    SET_ONLY_C(svt_aom_sad4x32x4d, svt_aom_sad4x32x4d_c);
    SET_ONLY_C(svt_aom_sad32x4x4d, svt_aom_sad32x4x4d_c);
    SET_ONLY_C(svt_aom_sad8x64x4d, svt_aom_sad8x64x4d_c);
    SET_ONLY_C(svt_aom_sad64x8x4d, svt_aom_sad64x8x4d_c);
    SET_ONLY_C(svt_aom_sad64x32x4d, svt_aom_sad64x32x4d_c);
    SET_ONLY_C(svt_aom_sad64x64x4d, svt_aom_sad64x64x4d_c);
    SET_ONLY_C(svt_aom_sad8x16, svt_aom_sad8x16_c);
    SET_ONLY_C(svt_aom_sad8x16x4d, svt_aom_sad8x16x4d_c);
    SET_ONLY_C(svt_aom_sad8x32, svt_aom_sad8x32_c);
    SET_ONLY_C(svt_aom_sad8x32x4d, svt_aom_sad8x32x4d_c);
    SET_ONLY_C(svt_aom_sad8x8, svt_aom_sad8x8_c);
    SET_ONLY_C(svt_aom_sad8x8x4d, svt_aom_sad8x8x4d_c);
    SET_ONLY_C(svt_aom_sad16x4, svt_aom_sad16x4_c);
    SET_ONLY_C(svt_aom_sad16x4x4d, svt_aom_sad16x4x4d_c);
    SET_ONLY_C(svt_aom_sad32x8, svt_aom_sad32x8_c);
    SET_ONLY_C(svt_aom_sad32x8x4d, svt_aom_sad32x8x4d_c);
    SET_ONLY_C(svt_aom_sad16x64, svt_aom_sad16x64_c);
    SET_ONLY_C(svt_aom_sad16x64x4d, svt_aom_sad16x64x4d_c);
    SET_ONLY_C(svt_aom_sad32x16, svt_aom_sad32x16_c);
    SET_ONLY_C(svt_aom_sad32x16x4d, svt_aom_sad32x16x4d_c);
    SET_ONLY_C(svt_aom_sad16x32, svt_aom_sad16x32_c);
    SET_ONLY_C(svt_aom_sad16x32x4d, svt_aom_sad16x32x4d_c);
    SET_ONLY_C(svt_aom_sad32x64, svt_aom_sad32x64_c);
    SET_ONLY_C(svt_aom_sad32x64x4d, svt_aom_sad32x64x4d_c);
    SET_ONLY_C(svt_aom_sad32x32, svt_aom_sad32x32_c);
    SET_ONLY_C(svt_aom_sad32x32x4d, svt_aom_sad32x32x4d_c);
    SET_ONLY_C(svt_aom_sad16x16, svt_aom_sad16x16_c);
    SET_ONLY_C(svt_aom_sad16x16x4d, svt_aom_sad16x16x4d_c);
    SET_ONLY_C(svt_aom_sad16x8, svt_aom_sad16x8_c);
    SET_ONLY_C(svt_aom_sad16x8x4d, svt_aom_sad16x8x4d_c);
    SET_ONLY_C(svt_aom_sad8x4, svt_aom_sad8x4_c);
    SET_ONLY_C(svt_aom_sad8x4x4d, svt_aom_sad8x4x4d_c);
    SET_ONLY_C(svt_aom_sad64x16, svt_aom_sad64x16_c);
    SET_ONLY_C(svt_aom_sad4x32, svt_aom_sad4x32_c);
    SET_ONLY_C(svt_aom_sad32x4, svt_aom_sad32x4_c);
    SET_ONLY_C(svt_aom_sad8x64, svt_aom_sad8x64_c);
    SET_ONLY_C(svt_aom_sad64x8, svt_aom_sad64x8_c);
    SET_ONLY_C(svt_aom_sad64x32, svt_aom_sad64x32_c);
    SET_ONLY_C(svt_aom_sad64x64, svt_aom_sad64x64_c);
    SET_ONLY_C(svt_aom_sad64x128, svt_aom_sad64x128_c);
    SET_ONLY_C(svt_aom_sad256x256, svt_aom_sad256x256_c);
    SET_ONLY_C(svt_aom_sad256x256x4d, svt_aom_sad256x256x4d_c);
    SET_ONLY_C(svt_aom_sad256x128, svt_aom_sad256x128_c);
    SET_ONLY_C(svt_aom_sad256x128x4d, svt_aom_sad256x128x4d_c);
    SET_ONLY_C(svt_aom_sad128x256, svt_aom_sad128x256_c);
    SET_ONLY_C(svt_aom_sad128x256x4d, svt_aom_sad128x256x4d_c);
    SET_ONLY_C(svt_aom_sad128x128, svt_aom_sad128x128_c);
    SET_ONLY_C(svt_aom_sad128x128x4d, svt_aom_sad128x128x4d_c);
    SET_ONLY_C(svt_aom_sad128x64, svt_aom_sad128x64_c);
    SET_ONLY_C(svt_aom_sad128x64x4d, svt_aom_sad128x64x4d_c);
    SET_ONLY_C(svt_av2_txb_init_levels, svt_av2_txb_init_levels_c);
    SET_ONLY_C(svt_aom_satd, svt_aom_satd_c);
    SET_ONLY_C(svt_av2_block_error, svt_av2_block_error_c);


    //VARIANCE
    SET_ONLY_C(svt_aom_variance4x4, svt_aom_variance4x4_c);
    SET_ONLY_C(svt_aom_variance4x8, svt_aom_variance4x8_c);
    SET_ONLY_C(svt_aom_variance4x16, svt_aom_variance4x16_c);
    SET_ONLY_C(svt_aom_variance8x4, svt_aom_variance8x4_c);
    SET_ONLY_C(svt_aom_variance8x8, svt_aom_variance8x8_c);
    SET_ONLY_C(svt_aom_variance8x16, svt_aom_variance8x16_c);
    SET_ONLY_C(svt_aom_variance8x32, svt_aom_variance8x32_c);
    SET_ONLY_C(svt_aom_variance16x4, svt_aom_variance16x4_c);
    SET_ONLY_C(svt_aom_variance16x8, svt_aom_variance16x8_c);
    SET_ONLY_C(svt_aom_variance16x16, svt_aom_variance16x16_c);
    SET_ONLY_C(svt_aom_variance16x32, svt_aom_variance16x32_c);
    SET_ONLY_C(svt_aom_variance16x64, svt_aom_variance16x64_c);
    SET_ONLY_C(svt_aom_variance32x8, svt_aom_variance32x8_c);
    SET_ONLY_C(svt_aom_variance32x16, svt_aom_variance32x16_c);
    SET_ONLY_C(svt_aom_variance32x32, svt_aom_variance32x32_c);
    SET_ONLY_C(svt_aom_variance32x64, svt_aom_variance32x64_c);
    SET_ONLY_C(svt_aom_variance64x16, svt_aom_variance64x16_c);
    SET_ONLY_C(svt_aom_variance4x32, svt_aom_variance4x32_c);
    SET_ONLY_C(svt_aom_variance32x4, svt_aom_variance32x4_c);
    SET_ONLY_C(svt_aom_variance8x64, svt_aom_variance8x64_c);
    SET_ONLY_C(svt_aom_variance64x8, svt_aom_variance64x8_c);
    SET_ONLY_C(svt_aom_variance64x32, svt_aom_variance64x32_c);
    SET_ONLY_C(svt_aom_variance64x64, svt_aom_variance64x64_c);
    SET_ONLY_C(svt_aom_variance64x128, svt_aom_variance64x128_c);
    SET_ONLY_C(svt_aom_variance128x64, svt_aom_variance128x64_c);
    SET_ONLY_C(svt_aom_variance128x128, svt_aom_variance128x128_c);

    //VARIANCEHBP
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_10_variance4x4, svt_aom_highbd_10_variance4x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance4x8, svt_aom_highbd_10_variance4x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance4x16, svt_aom_highbd_10_variance4x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x4, svt_aom_highbd_10_variance8x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x8, svt_aom_highbd_10_variance8x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x16, svt_aom_highbd_10_variance8x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x32, svt_aom_highbd_10_variance8x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance16x4, svt_aom_highbd_10_variance16x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance16x8, svt_aom_highbd_10_variance16x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance16x16, svt_aom_highbd_10_variance16x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance16x32, svt_aom_highbd_10_variance16x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance16x64, svt_aom_highbd_10_variance16x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x8, svt_aom_highbd_10_variance32x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x16, svt_aom_highbd_10_variance32x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x32, svt_aom_highbd_10_variance32x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x64, svt_aom_highbd_10_variance32x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x16, svt_aom_highbd_10_variance64x16_c);
    SET_ONLY_C(svt_aom_highbd_10_variance4x32, svt_aom_highbd_10_variance4x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance32x4, svt_aom_highbd_10_variance32x4_c);
    SET_ONLY_C(svt_aom_highbd_10_variance8x64, svt_aom_highbd_10_variance8x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x8, svt_aom_highbd_10_variance64x8_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x32, svt_aom_highbd_10_variance64x32_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x64, svt_aom_highbd_10_variance64x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance64x128, svt_aom_highbd_10_variance64x128_c);
    SET_ONLY_C(svt_aom_highbd_10_variance128x64, svt_aom_highbd_10_variance128x64_c);
    SET_ONLY_C(svt_aom_highbd_10_variance128x128, svt_aom_highbd_10_variance128x128_c);
    SET_ONLY_C(svt_aom_highbd_10_variance256x256, svt_aom_highbd_10_variance256x256_c);
    SET_ONLY_C(svt_aom_highbd_10_variance256x128, svt_aom_highbd_10_variance256x128_c);
    SET_ONLY_C(svt_aom_highbd_10_variance128x256, svt_aom_highbd_10_variance128x256_c);
#endif

    // AVM's per-size variance set (avm_dsp/variance.c + the ASM_* trees), used by AV2 motion
    // search through svt_get_avm_vfp(). Not under CONFIG_ENABLE_HIGH_BIT_DEPTH: the 8-bit half
    // drives ordinary 8-bit content.
    SET_ONLY_C(avm_highbd_8_variance64x16, avm_highbd_8_variance64x16_c);
    SET_ONLY_C(avm_highbd_8_variance16x64, avm_highbd_8_variance16x64_c);
    SET_ONLY_C(avm_highbd_8_variance32x8, avm_highbd_8_variance32x8_c);
    SET_ONLY_C(avm_highbd_8_variance8x32, avm_highbd_8_variance8x32_c);
    SET_ONLY_C(avm_highbd_8_variance16x4, avm_highbd_8_variance16x4_c);
    SET_ONLY_C(avm_highbd_8_variance4x16, avm_highbd_8_variance4x16_c);
    SET_ONLY_C(avm_highbd_8_variance32x16, avm_highbd_8_variance32x16_c);
    SET_ONLY_C(avm_highbd_8_variance16x32, avm_highbd_8_variance16x32_c);
    SET_ONLY_C(avm_highbd_8_variance64x32, avm_highbd_8_variance64x32_c);
    SET_ONLY_C(avm_highbd_8_variance32x64, avm_highbd_8_variance32x64_c);
    SET_ONLY_C(avm_highbd_8_variance32x32, avm_highbd_8_variance32x32_c);
    SET_ONLY_C(avm_highbd_8_variance64x64, avm_highbd_8_variance64x64_c);
    SET_ONLY_C(avm_highbd_8_variance16x16, avm_highbd_8_variance16x16_c);
    SET_ONLY_C(avm_highbd_8_variance16x8, avm_highbd_8_variance16x8_c);
    SET_ONLY_C(avm_highbd_8_variance8x16, avm_highbd_8_variance8x16_c);
    SET_ONLY_C(avm_highbd_8_variance8x8, avm_highbd_8_variance8x8_c);
    SET_ONLY_C(avm_highbd_8_variance8x4, avm_highbd_8_variance8x4_c);
    SET_ONLY_C(avm_highbd_8_variance4x8, avm_highbd_8_variance4x8_c);
    SET_ONLY_C(avm_highbd_8_variance4x4, avm_highbd_8_variance4x4_c);
    SET_ONLY_C(avm_highbd_8_variance128x128, avm_highbd_8_variance128x128_c);
    SET_ONLY_C(avm_highbd_8_variance128x64, avm_highbd_8_variance128x64_c);
    SET_ONLY_C(avm_highbd_8_variance64x128, avm_highbd_8_variance64x128_c);
    SET_ONLY_C(avm_highbd_8_variance64x8, avm_highbd_8_variance64x8_c);
    SET_ONLY_C(avm_highbd_8_variance8x64, avm_highbd_8_variance8x64_c);
    SET_ONLY_C(avm_highbd_8_variance32x4, avm_highbd_8_variance32x4_c);
    SET_ONLY_C(avm_highbd_8_variance4x32, avm_highbd_8_variance4x32_c);
    SET_ONLY_C(avm_highbd_8_variance128x256, avm_highbd_8_variance128x256_c);
    SET_ONLY_C(avm_highbd_8_variance256x128, avm_highbd_8_variance256x128_c);
    SET_ONLY_C(avm_highbd_8_variance256x256, avm_highbd_8_variance256x256_c);

    SET_ONLY_C(avm_highbd_10_variance64x16, avm_highbd_10_variance64x16_c);
    SET_ONLY_C(avm_highbd_10_variance16x64, avm_highbd_10_variance16x64_c);
    SET_ONLY_C(avm_highbd_10_variance32x8, avm_highbd_10_variance32x8_c);
    SET_ONLY_C(avm_highbd_10_variance8x32, avm_highbd_10_variance8x32_c);
    SET_ONLY_C(avm_highbd_10_variance16x4, avm_highbd_10_variance16x4_c);
    SET_ONLY_C(avm_highbd_10_variance4x16, avm_highbd_10_variance4x16_c);
    SET_ONLY_C(avm_highbd_10_variance32x16, avm_highbd_10_variance32x16_c);
    SET_ONLY_C(avm_highbd_10_variance16x32, avm_highbd_10_variance16x32_c);
    SET_ONLY_C(avm_highbd_10_variance64x32, avm_highbd_10_variance64x32_c);
    SET_ONLY_C(avm_highbd_10_variance32x64, avm_highbd_10_variance32x64_c);
    SET_ONLY_C(avm_highbd_10_variance32x32, avm_highbd_10_variance32x32_c);
    SET_ONLY_C(avm_highbd_10_variance64x64, avm_highbd_10_variance64x64_c);
    SET_ONLY_C(avm_highbd_10_variance16x16, avm_highbd_10_variance16x16_c);
    SET_ONLY_C(avm_highbd_10_variance16x8, avm_highbd_10_variance16x8_c);
    SET_ONLY_C(avm_highbd_10_variance8x16, avm_highbd_10_variance8x16_c);
    SET_ONLY_C(avm_highbd_10_variance8x8, avm_highbd_10_variance8x8_c);
    SET_ONLY_C(avm_highbd_10_variance8x4, avm_highbd_10_variance8x4_c);
    SET_ONLY_C(avm_highbd_10_variance4x8, avm_highbd_10_variance4x8_c);
    SET_ONLY_C(avm_highbd_10_variance4x4, avm_highbd_10_variance4x4_c);
    SET_ONLY_C(avm_highbd_10_variance128x128, avm_highbd_10_variance128x128_c);
    SET_ONLY_C(avm_highbd_10_variance128x64, avm_highbd_10_variance128x64_c);
    SET_ONLY_C(avm_highbd_10_variance64x128, avm_highbd_10_variance64x128_c);
    SET_ONLY_C(avm_highbd_10_variance64x8, avm_highbd_10_variance64x8_c);
    SET_ONLY_C(avm_highbd_10_variance8x64, avm_highbd_10_variance8x64_c);
    SET_ONLY_C(avm_highbd_10_variance32x4, avm_highbd_10_variance32x4_c);
    SET_ONLY_C(avm_highbd_10_variance4x32, avm_highbd_10_variance4x32_c);
    SET_ONLY_C(avm_highbd_10_variance128x256, avm_highbd_10_variance128x256_c);
    SET_ONLY_C(avm_highbd_10_variance256x128, avm_highbd_10_variance256x128_c);
    SET_ONLY_C(avm_highbd_10_variance256x256, avm_highbd_10_variance256x256_c);

    SET_ONLY_C(avm_highbd_masked_sad64x16, avm_highbd_masked_sad64x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x64, avm_highbd_masked_sad16x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x8, avm_highbd_masked_sad32x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x32, avm_highbd_masked_sad8x32_c);
    SET_ONLY_C(avm_highbd_masked_sad16x4, avm_highbd_masked_sad16x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x16, avm_highbd_masked_sad4x16_c);
    SET_ONLY_C(avm_highbd_masked_sad32x16, avm_highbd_masked_sad32x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x32, avm_highbd_masked_sad16x32_c);
    SET_ONLY_C(avm_highbd_masked_sad64x32, avm_highbd_masked_sad64x32_c);
    SET_ONLY_C(avm_highbd_masked_sad32x64, avm_highbd_masked_sad32x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x32, avm_highbd_masked_sad32x32_c);
    SET_ONLY_C(avm_highbd_masked_sad64x64, avm_highbd_masked_sad64x64_c);
    SET_ONLY_C(avm_highbd_masked_sad16x16, avm_highbd_masked_sad16x16_c);
    SET_ONLY_C(avm_highbd_masked_sad16x8, avm_highbd_masked_sad16x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x16, avm_highbd_masked_sad8x16_c);
    SET_ONLY_C(avm_highbd_masked_sad8x8, avm_highbd_masked_sad8x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x4, avm_highbd_masked_sad8x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x8, avm_highbd_masked_sad4x8_c);
    SET_ONLY_C(avm_highbd_masked_sad4x4, avm_highbd_masked_sad4x4_c);
    SET_ONLY_C(avm_highbd_masked_sad128x128, avm_highbd_masked_sad128x128_c);
    SET_ONLY_C(avm_highbd_masked_sad128x64, avm_highbd_masked_sad128x64_c);
    SET_ONLY_C(avm_highbd_masked_sad64x128, avm_highbd_masked_sad64x128_c);
    SET_ONLY_C(avm_highbd_masked_sad64x8, avm_highbd_masked_sad64x8_c);
    SET_ONLY_C(avm_highbd_masked_sad8x64, avm_highbd_masked_sad8x64_c);
    SET_ONLY_C(avm_highbd_masked_sad32x4, avm_highbd_masked_sad32x4_c);
    SET_ONLY_C(avm_highbd_masked_sad4x32, avm_highbd_masked_sad4x32_c);
    SET_ONLY_C(avm_highbd_masked_sad128x256, avm_highbd_masked_sad128x256_c);
    SET_ONLY_C(avm_highbd_masked_sad256x128, avm_highbd_masked_sad256x128_c);
    SET_ONLY_C(avm_highbd_masked_sad256x256, avm_highbd_masked_sad256x256_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x16, avm_highbd_8_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x64, avm_highbd_8_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x8, avm_highbd_8_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x32, avm_highbd_8_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x4, avm_highbd_8_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x16, avm_highbd_8_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x16, avm_highbd_8_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x32, avm_highbd_8_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x32, avm_highbd_8_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x64, avm_highbd_8_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x32, avm_highbd_8_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x64, avm_highbd_8_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x16, avm_highbd_8_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance16x8, avm_highbd_8_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x16, avm_highbd_8_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x8, avm_highbd_8_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x4, avm_highbd_8_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x8, avm_highbd_8_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x4, avm_highbd_8_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x128, avm_highbd_8_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x64, avm_highbd_8_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x128, avm_highbd_8_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance64x8, avm_highbd_8_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance8x64, avm_highbd_8_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance32x4, avm_highbd_8_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance4x32, avm_highbd_8_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance128x256, avm_highbd_8_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance256x128, avm_highbd_8_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_highbd_8_masked_sub_pixel_variance256x256, avm_highbd_8_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x16, avm_highbd_10_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x64, avm_highbd_10_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x8, avm_highbd_10_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x32, avm_highbd_10_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x4, avm_highbd_10_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x16, avm_highbd_10_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x16, avm_highbd_10_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x32, avm_highbd_10_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x32, avm_highbd_10_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x64, avm_highbd_10_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x32, avm_highbd_10_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x64, avm_highbd_10_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x16, avm_highbd_10_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance16x8, avm_highbd_10_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x16, avm_highbd_10_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x8, avm_highbd_10_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x4, avm_highbd_10_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x8, avm_highbd_10_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x4, avm_highbd_10_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x128, avm_highbd_10_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x64, avm_highbd_10_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x128, avm_highbd_10_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance64x8, avm_highbd_10_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance8x64, avm_highbd_10_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance32x4, avm_highbd_10_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance4x32, avm_highbd_10_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance128x256, avm_highbd_10_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance256x128, avm_highbd_10_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_highbd_10_masked_sub_pixel_variance256x256, avm_highbd_10_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_highbd_comp_mask_pred, avm_highbd_comp_mask_pred_c);
    SET_ONLY_C(avm_masked_sad64x16, avm_masked_sad64x16_c);
    SET_ONLY_C(avm_masked_sad16x64, avm_masked_sad16x64_c);
    SET_ONLY_C(avm_masked_sad32x8, avm_masked_sad32x8_c);
    SET_ONLY_C(avm_masked_sad8x32, avm_masked_sad8x32_c);
    SET_ONLY_C(avm_masked_sad16x4, avm_masked_sad16x4_c);
    SET_ONLY_C(avm_masked_sad4x16, avm_masked_sad4x16_c);
    SET_ONLY_C(avm_masked_sad32x16, avm_masked_sad32x16_c);
    SET_ONLY_C(avm_masked_sad16x32, avm_masked_sad16x32_c);
    SET_ONLY_C(avm_masked_sad64x32, avm_masked_sad64x32_c);
    SET_ONLY_C(avm_masked_sad32x64, avm_masked_sad32x64_c);
    SET_ONLY_C(avm_masked_sad32x32, avm_masked_sad32x32_c);
    SET_ONLY_C(avm_masked_sad64x64, avm_masked_sad64x64_c);
    SET_ONLY_C(avm_masked_sad16x16, avm_masked_sad16x16_c);
    SET_ONLY_C(avm_masked_sad16x8, avm_masked_sad16x8_c);
    SET_ONLY_C(avm_masked_sad8x16, avm_masked_sad8x16_c);
    SET_ONLY_C(avm_masked_sad8x8, avm_masked_sad8x8_c);
    SET_ONLY_C(avm_masked_sad8x4, avm_masked_sad8x4_c);
    SET_ONLY_C(avm_masked_sad4x8, avm_masked_sad4x8_c);
    SET_ONLY_C(avm_masked_sad4x4, avm_masked_sad4x4_c);
    SET_ONLY_C(avm_masked_sad128x128, avm_masked_sad128x128_c);
    SET_ONLY_C(avm_masked_sad128x64, avm_masked_sad128x64_c);
    SET_ONLY_C(avm_masked_sad64x128, avm_masked_sad64x128_c);
    SET_ONLY_C(avm_masked_sad64x8, avm_masked_sad64x8_c);
    SET_ONLY_C(avm_masked_sad8x64, avm_masked_sad8x64_c);
    SET_ONLY_C(avm_masked_sad32x4, avm_masked_sad32x4_c);
    SET_ONLY_C(avm_masked_sad4x32, avm_masked_sad4x32_c);
    SET_ONLY_C(avm_masked_sad128x256, avm_masked_sad128x256_c);
    SET_ONLY_C(avm_masked_sad256x128, avm_masked_sad256x128_c);
    SET_ONLY_C(avm_masked_sad256x256, avm_masked_sad256x256_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x16, avm_masked_sub_pixel_variance64x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x64, avm_masked_sub_pixel_variance16x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x8, avm_masked_sub_pixel_variance32x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x32, avm_masked_sub_pixel_variance8x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x4, avm_masked_sub_pixel_variance16x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x16, avm_masked_sub_pixel_variance4x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x16, avm_masked_sub_pixel_variance32x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x32, avm_masked_sub_pixel_variance16x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x32, avm_masked_sub_pixel_variance64x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x64, avm_masked_sub_pixel_variance32x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x32, avm_masked_sub_pixel_variance32x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x64, avm_masked_sub_pixel_variance64x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x16, avm_masked_sub_pixel_variance16x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance16x8, avm_masked_sub_pixel_variance16x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x16, avm_masked_sub_pixel_variance8x16_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x8, avm_masked_sub_pixel_variance8x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x4, avm_masked_sub_pixel_variance8x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x8, avm_masked_sub_pixel_variance4x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x4, avm_masked_sub_pixel_variance4x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x128, avm_masked_sub_pixel_variance128x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x64, avm_masked_sub_pixel_variance128x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x128, avm_masked_sub_pixel_variance64x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance64x8, avm_masked_sub_pixel_variance64x8_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance8x64, avm_masked_sub_pixel_variance8x64_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance32x4, avm_masked_sub_pixel_variance32x4_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance4x32, avm_masked_sub_pixel_variance4x32_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance128x256, avm_masked_sub_pixel_variance128x256_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance256x128, avm_masked_sub_pixel_variance256x128_c);
    SET_ONLY_C(avm_masked_sub_pixel_variance256x256, avm_masked_sub_pixel_variance256x256_c);
    SET_ONLY_C(avm_comp_mask_pred, avm_comp_mask_pred_c);

    SET_ONLY_C(svt_aom_sub_pixel_variance128x128, svt_aom_sub_pixel_variance128x128_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance128x64, svt_aom_sub_pixel_variance128x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance16x16, svt_aom_sub_pixel_variance16x16_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance16x32, svt_aom_sub_pixel_variance16x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance16x4, svt_aom_sub_pixel_variance16x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance16x64, svt_aom_sub_pixel_variance16x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance16x8, svt_aom_sub_pixel_variance16x8_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x16, svt_aom_sub_pixel_variance32x16_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x32, svt_aom_sub_pixel_variance32x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x64, svt_aom_sub_pixel_variance32x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x8, svt_aom_sub_pixel_variance32x8_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x16, svt_aom_sub_pixel_variance4x16_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x4, svt_aom_sub_pixel_variance4x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x8, svt_aom_sub_pixel_variance4x8_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x128, svt_aom_sub_pixel_variance64x128_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x16, svt_aom_sub_pixel_variance64x16_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance4x32, svt_aom_sub_pixel_variance4x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance32x4, svt_aom_sub_pixel_variance32x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x64, svt_aom_sub_pixel_variance8x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x8, svt_aom_sub_pixel_variance64x8_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x32, svt_aom_sub_pixel_variance64x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance64x64, svt_aom_sub_pixel_variance64x64_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x16, svt_aom_sub_pixel_variance8x16_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x32, svt_aom_sub_pixel_variance8x32_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x4, svt_aom_sub_pixel_variance8x4_c);
    SET_ONLY_C(svt_aom_sub_pixel_variance8x8, svt_aom_sub_pixel_variance8x8_c);

    SET_ONLY_C(avm_convolve_copy, avm_convolve_copy_c);
    //QIQ
    //transform
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x4, svt_av2_transform_two_d_4x4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x8, svt_av2_fwd_txfm2d_4x8_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x16, svt_av2_fwd_txfm2d_4x16_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x4, svt_av2_fwd_txfm2d_8x4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x8, svt_av2_transform_two_d_8x8_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x16, svt_av2_fwd_txfm2d_8x16_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x32, svt_av2_fwd_txfm2d_8x32_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x4, svt_av2_fwd_txfm2d_16x4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x8, svt_av2_fwd_txfm2d_16x8_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x16, svt_av2_transform_two_d_16x16_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x32, svt_av2_fwd_txfm2d_16x32_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x64, svt_av2_fwd_txfm2d_16x64_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x8, svt_av2_fwd_txfm2d_32x8_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x16, svt_av2_fwd_txfm2d_32x16_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x32, svt_av2_transform_two_d_32x32_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x64, svt_av2_fwd_txfm2d_32x64_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x16, svt_av2_fwd_txfm2d_64x16_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x32, svt_av2_fwd_txfm2d_64x32_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x64, svt_av2_transform_two_d_64x64_c);
    SET_ONLY_C(svt_handle_transform16x64, svt_handle_transform16x64_c);
    SET_ONLY_C(svt_handle_transform32x64, svt_handle_transform32x64_c);
    SET_ONLY_C(svt_handle_transform64x16, svt_handle_transform64x16_c);
    SET_ONLY_C(svt_handle_transform64x32, svt_handle_transform64x32_c);
    SET_ONLY_C(svt_handle_transform64x64, svt_handle_transform64x64_c);
    SET_ONLY_C(svt_handle_transform16x64_N2_N4, svt_handle_transform16x64_N2_N4_c);
    SET_ONLY_C(svt_handle_transform32x64_N2_N4, svt_handle_transform32x64_N2_N4_c);
    SET_ONLY_C(svt_handle_transform64x16_N2_N4, svt_handle_transform64x16_N2_N4_c);
    SET_ONLY_C(svt_handle_transform64x32_N2_N4, svt_handle_transform64x32_N2_N4_c);
    SET_ONLY_C(svt_handle_transform64x64_N2_N4, svt_handle_transform64x64_N2_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x4_N2, svt_aom_transform_two_d_4x4_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x8_N2, svt_av2_fwd_txfm2d_4x8_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x16_N2, svt_av2_fwd_txfm2d_4x16_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x4_N2, svt_av2_fwd_txfm2d_8x4_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x8_N2, svt_aom_transform_two_d_8x8_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x16_N2, svt_av2_fwd_txfm2d_8x16_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x32_N2, svt_av2_fwd_txfm2d_8x32_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x4_N2, svt_av2_fwd_txfm2d_16x4_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x8_N2, svt_av2_fwd_txfm2d_16x8_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x16_N2, svt_aom_transform_two_d_16x16_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x32_N2, svt_av2_fwd_txfm2d_16x32_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x64_N2, svt_av2_fwd_txfm2d_16x64_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x8_N2, svt_av2_fwd_txfm2d_32x8_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x16_N2, svt_av2_fwd_txfm2d_32x16_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x32_N2, svt_aom_transform_two_d_32x32_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x64_N2, svt_av2_fwd_txfm2d_32x64_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x16_N2, svt_av2_fwd_txfm2d_64x16_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x32_N2, svt_av2_fwd_txfm2d_64x32_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x64_N2, svt_aom_transform_two_d_64x64_N2_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x4_N4, svt_aom_transform_two_d_4x4_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x8_N4, svt_av2_fwd_txfm2d_4x8_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_4x16_N4, svt_av2_fwd_txfm2d_4x16_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x4_N4, svt_av2_fwd_txfm2d_8x4_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x8_N4, svt_aom_transform_two_d_8x8_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x16_N4, svt_av2_fwd_txfm2d_8x16_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_8x32_N4, svt_av2_fwd_txfm2d_8x32_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x4_N4, svt_av2_fwd_txfm2d_16x4_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x8_N4, svt_av2_fwd_txfm2d_16x8_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x16_N4, svt_aom_transform_two_d_16x16_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x32_N4, svt_av2_fwd_txfm2d_16x32_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_16x64_N4, svt_av2_fwd_txfm2d_16x64_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x8_N4, svt_av2_fwd_txfm2d_32x8_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x16_N4, svt_av2_fwd_txfm2d_32x16_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x32_N4, svt_aom_transform_two_d_32x32_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_32x64_N4, svt_av2_fwd_txfm2d_32x64_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x16_N4, svt_av2_fwd_txfm2d_64x16_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x32_N4, svt_av2_fwd_txfm2d_64x32_N4_c);
    SET_ONLY_C(svt_av2_fwd_txfm2d_64x64_N4, svt_aom_transform_two_d_64x64_N4_c);
    SET_ONLY_C(svt_av2_fwht4x4, svt_av2_fwht4x4_c);
    SET_ONLY_C(svt_aom_fft2x2_float, svt_aom_fft2x2_float_c);
    SET_ONLY_C(svt_aom_fft4x4_float, svt_aom_fft4x4_float_c);
    SET_ONLY_C(svt_aom_fft16x16_float, svt_aom_fft16x16_float_c);
    SET_ONLY_C(svt_aom_fft32x32_float, svt_aom_fft32x32_float_c);
    SET_ONLY_C(svt_aom_fft8x8_float, svt_aom_fft8x8_float_c);
    SET_ONLY_C(svt_aom_ifft16x16_float, svt_aom_ifft16x16_float_c);
    SET_ONLY_C(svt_aom_ifft32x32_float, svt_aom_ifft32x32_float_c);
    SET_ONLY_C(svt_aom_ifft8x8_float, svt_aom_ifft8x8_float_c);
    SET_ONLY_C(svt_aom_ifft2x2_float, svt_aom_ifft2x2_float_c);
    SET_ONLY_C(svt_aom_ifft4x4_float, svt_aom_ifft4x4_float_c);
    SET_ONLY_C(svt_av2_get_nz_map_contexts, svt_av2_get_nz_map_contexts_c);
    SET_ONLY_C(svt_sad_loop_kernel, svt_sad_loop_kernel_c);
    SET_ONLY_C(svt_av2_apply_zz_based_temporal_filter_planewise_medium, svt_av2_apply_zz_based_temporal_filter_planewise_medium_c);
    SET_ONLY_C(svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd, svt_av2_apply_zz_based_temporal_filter_planewise_medium_hbd_c);
    SET_ONLY_C(svt_av2_apply_temporal_filter_planewise_medium, svt_av2_apply_temporal_filter_planewise_medium_c);
    SET_ONLY_C(svt_av2_apply_temporal_filter_planewise_medium_hbd, svt_av2_apply_temporal_filter_planewise_medium_hbd_c);
    SET_ONLY_C(get_final_filtered_pixels, svt_aom_get_final_filtered_pixels_c);
    SET_ONLY_C(apply_filtering_central, svt_aom_apply_filtering_central_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(apply_filtering_central_highbd, svt_aom_apply_filtering_central_highbd_c);
#endif
    SET_ONLY_C(downsample_2d, svt_aom_downsample_2d_c);
    SET_ONLY_C(svt_ext_sad_calculation_8x8_16x16, svt_ext_sad_calculation_8x8_16x16_c);
    SET_ONLY_C(svt_ext_sad_calculation_32x32_64x64, svt_ext_sad_calculation_32x32_64x64_c);
    SET_ONLY_C(svt_ext_all_sad_calculation_8x8_16x16, svt_ext_all_sad_calculation_8x8_16x16_c);
    SET_ONLY_C(svt_ext_eight_sad_calculation_32x32_64x64, svt_ext_eight_sad_calculation_32x32_64x64_c);
    SET_ONLY_C(svt_initialize_buffer_32bits, svt_initialize_buffer_32bits_c);
    SET_ONLY_C(svt_nxm_sad_kernel, svt_nxm_sad_kernel_helper_c);
    SET_ONLY_C(svt_compute_mean_8x8, svt_compute_mean_c);
    SET_ONLY_C(svt_compute_mean_square_values_8x8, svt_compute_mean_squared_values_c);
    SET_ONLY_C(svt_compute_interm_var_four8x8, svt_compute_interm_var_four8x8_c);
    SET_ONLY_C(sad_16b_kernel, svt_aom_sad_16b_kernel_c);
    SET_ONLY_C(svt_av2_compute_cross_correlation, svt_av2_compute_cross_correlation_c);
    SET_ONLY_C(variance_highbd, svt_aom_variance_highbd_c);
    SET_ONLY_C(svt_unpack_and_2bcompress, svt_unpack_and_2bcompress_c);
    SET_ONLY_C(svt_estimate_noise_fp16, svt_estimate_noise_fp16_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_estimate_noise_highbd_fp16, svt_estimate_noise_highbd_fp16_c);
#endif
#if CONFIG_ENABLE_VMAF
    SET_ONLY_C(svt_vmaf_compute_avg_mad, svt_vmaf_compute_avg_mad_c);
    SET_ONLY_C(svt_vmaf_apply_unsharp_row, svt_vmaf_apply_unsharp_row_c);
    SET_ONLY_C(svt_vmaf_vpass_row, svt_vmaf_vpass_row_c);
    SET_ONLY_C(svt_vmaf_compute_gradient_coherence, svt_vmaf_compute_gradient_coherence_c);
    SET_ONLY_C(svt_vmaf_count_detail_le, svt_vmaf_count_detail_le_c);
    SET_ONLY_C(svt_vmaf_hpass_row, svt_vmaf_hpass_row_c);
#endif
    SET_ONLY_C(svt_copy_mi_map_grid, svt_copy_mi_map_grid_c);
#if CONFIG_ENABLE_FILM_GRAIN
    SET_ONLY_C(svt_av2_add_block_observations_internal, svt_av2_add_block_observations_internal_c);
    SET_ONLY_C(svt_av2_pointwise_multiply, svt_av2_pointwise_multiply_c);
    SET_ONLY_C(svt_av2_apply_window_function_to_plane, svt_av2_apply_window_function_to_plane_c);
    SET_ONLY_C(svt_aom_noise_tx_filter, svt_aom_noise_tx_filter_c);
    SET_ONLY_C(svt_aom_flat_block_finder_extract_block, svt_aom_flat_block_finder_extract_block_c);
#endif
    SET_ONLY_C(svt_av2_interpolate_core, svt_av2_interpolate_core_c);
    SET_ONLY_C(svt_av2_down2_symeven, svt_av2_down2_symeven_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_interpolate_core, svt_av2_highbd_interpolate_core_c);
    SET_ONLY_C(svt_av2_highbd_down2_symeven, svt_av2_highbd_down2_symeven_c);
    SET_ONLY_C(svt_av2_highbd_resize_plane, svt_av2_highbd_resize_plane_c);
#endif
    SET_ONLY_C(svt_av2_resize_plane, svt_av2_resize_plane_c);
    SET_ONLY_C(svt_av2_compute_cul_level, svt_av2_compute_cul_level_c);
    SET_ONLY_C(svt_ssim_8x8, svt_ssim_8x8_c);
    SET_ONLY_C(svt_ssim_4x4, svt_ssim_4x4_c);
    SET_ONLY_C(svt_ssim_8x8_hbd, svt_ssim_8x8_hbd_c);
    SET_ONLY_C(svt_ssim_4x4_hbd, svt_ssim_4x4_hbd_c);
#endif

    if(0 == flags)
    {
      (void) check_pointer_was_set;
    }
    (void)flags;

    // Must come last: it copies the variance pointers set above into the AV2 motion search's
    // per-block-size tables.
    svt_aom_set_avm_var_fns();

    svt_release_mutex(rtcd_init_mutex);
}

// clang-format on
