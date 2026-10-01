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

#if HAVE_VALGRIND_H
#include <valgrind/valgrind.h>
#else
// assume the system doesn't have access to valgrind if the header is missing
#define RUNNING_ON_VALGRIND 0
#endif

#define RTCD_C
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "pic_operators.h"
#include "pack_unpack_c.h"
#include "utility.h"
#include "svt_threads.h"

#if defined ARCH_X86_64
#define AOM_ARCH_X86_64 ARCH_X86_64
#include "third_party/aom/aom_ports/x86.h"
#endif

#if defined ARCH_AARCH64

#if defined(__linux__) || HAVE_ELF_AUX_INFO
// For reading the HWCAP flags
#include <sys/auxv.h>
#elif defined(__APPLE__)
#include <stdbool.h>
#include <sys/sysctl.h>
#elif defined(_MSC_VER)
#include <windows.h>
#endif
#endif // ARCH_AARCH64

// coeff: 16 bits, dynamic range [-32640, 32640].
// length: value range {16, 64, 256, 1024}.
int svt_aom_satd_c(const TranLow *coeff, int length) {
    int i;
    int satd = 0;
    for (i = 0; i < length; ++i) satd += abs(coeff[i]);

    // satd: 26 bits, dynamic range [-32640 * 1024, 32640 * 1024]
    return satd;
}

int64_t svt_av2_block_error_c(const TranLow *coeff, const TranLow *dqcoeff, intptr_t block_size, int64_t *ssz) {
    int     i;
    int64_t error = 0, sqcoeff = 0;

    for (i = 0; i < block_size; i++) {
        error += SQR(coeff[i] - dqcoeff[i]);
        sqcoeff += SQR(coeff[i]);
    }

    *ssz = sqcoeff;
    return error;
}

/**************************************
 * Instruction Set Support
 **************************************/
#ifdef ARCH_X86_64
SvtCpuFlags svt_aom_get_cpu_flags() {
    SvtCpuFlags flags     = 0;
    const int  aom_flags = x86_simd_caps();

    flags |= (aom_flags & HAS_MMX) ? SVT_CPU_FLAGS_MMX : 0;
    flags |= (aom_flags & HAS_SSE) ? SVT_CPU_FLAGS_SSE : 0;
    flags |= (aom_flags & HAS_SSE2) ? SVT_CPU_FLAGS_SSE2 : 0;
    flags |= (aom_flags & HAS_SSE3) ? SVT_CPU_FLAGS_SSE3 : 0;
    flags |= (aom_flags & HAS_SSSE3) ? SVT_CPU_FLAGS_SSSE3 : 0;
    flags |= (aom_flags & HAS_SSE4_1) ? SVT_CPU_FLAGS_SSE4_1 : 0;
    flags |= (aom_flags & HAS_SSE4_2) ? SVT_CPU_FLAGS_SSE4_2 : 0;
    flags |= (aom_flags & HAS_AVX) ? SVT_CPU_FLAGS_AVX : 0;
    flags |= (aom_flags & HAS_AVX2) ? SVT_CPU_FLAGS_AVX2 : 0;
    // aom checks for {f,dq,cd,bw,vl} and also {vbmi,vbmi2,gfni,vaes,vpclmulqdq,vnni,bitalg,popcntdq}
    // for avx512 availability. We have the two sections separated since we still need to be able to
    // test avx512 on skylake, which has only the first set of features.
    const SvtCpuFlags avx512_flags = SVT_CPU_FLAGS_AVX512F | SVT_CPU_FLAGS_AVX512CD | SVT_CPU_FLAGS_AVX512DQ |
        SVT_CPU_FLAGS_AVX512BW | SVT_CPU_FLAGS_AVX512VL;
    flags |= (aom_flags & HAS_AVX512) ? avx512_flags : 0;
    flags |= (aom_flags & HAS_AVX512_DL) ? SVT_CPU_FLAGS_AVX512ICL : 0;

    return flags;
}

SvtCpuFlags svt_aom_get_cpu_flags_to_use() {
    SvtCpuFlags flags = svt_aom_get_cpu_flags();
#if !EN_AVX512_SUPPORT
    /* Remove AVX512 flags. */
    flags &= (SVT_CPU_FLAGS_AVX512F - 1);
#endif
    return flags;
}
#else
#if defined ARCH_AARCH64

#if defined(__linux__) || HAVE_ELF_AUX_INFO

static inline uint64_t read_midr_el1(void) {
    uint64_t v;
    __asm__ volatile ("mrs %0, midr_el1" : "=r"(v));
    return v;
}

// Define hwcap values ourselves: building with an old auxv header where these
// hwcap values are not defined should not prevent features from being enabled.
#define AOM_AARCH64_HWCAP_NEON (1 << 1)
#define AOM_AARCH64_HWCAP_CRC32 (1 << 7)
#define AOM_AARCH64_HWCAP_ASIMDDP (1 << 20)
#define AOM_AARCH64_HWCAP_SVE (1 << 22)
#define AOM_AARCH64_HWCAP2_SVE2 (1 << 1)
#define AOM_AARCH64_HWCAP2_I8MM (1 << 13)

SvtCpuFlags svt_aom_get_cpu_flags(void) {
#if HAVE_ARM_CRC32 || HAVE_NEON_DOTPROD || HAVE_SVE
#if HAVE_ELF_AUX_INFO
    unsigned long hwcap = 0;
    elf_aux_info(AT_HWCAP, &hwcap, sizeof(hwcap));
#else
    unsigned long hwcap = getauxval(AT_HWCAP);
#endif
#endif
#if HAVE_NEON_I8MM || HAVE_SVE2
#if HAVE_ELF_AUX_INFO
    unsigned long hwcap2 = 0;
    elf_aux_info(AT_HWCAP2, &hwcap2, sizeof(hwcap2));
#else
    unsigned long hwcap2 = getauxval(AT_HWCAP2);
#endif
#endif

#if CONFIG_ARM_NEON_IS_GUARANTEED
    SvtCpuFlags flags = SVT_CPU_FLAGS_NEON; // Neon is mandatory in Armv8.0-A.
#else
    SvtCpuFlags flags = 0;
    if (hwcap & AOM_AARCH64_HWCAP_NEON)
        flags |= SVT_CPU_FLAGS_NEON;
#endif

#if HAVE_ARM_CRC32
    if (hwcap & AOM_AARCH64_HWCAP_CRC32)
        flags |= SVT_CPU_FLAGS_ARM_CRC32;
#endif // HAVE_ARM_CRC32
#if HAVE_NEON_DOTPROD
    if (hwcap & AOM_AARCH64_HWCAP_ASIMDDP)
        flags |= SVT_CPU_FLAGS_NEON_DOTPROD;
#endif // HAVE_NEON_DOTPROD
#if HAVE_NEON_I8MM
    if (hwcap2 & AOM_AARCH64_HWCAP2_I8MM)
        flags |= SVT_CPU_FLAGS_NEON_I8MM;
#endif // HAVE_NEON_I8MM
#if HAVE_SVE
    if (hwcap & AOM_AARCH64_HWCAP_SVE)
        flags |= SVT_CPU_FLAGS_SVE;
#endif // HAVE_SVE
#if HAVE_SVE2
    if (hwcap2 & AOM_AARCH64_HWCAP2_SVE2)
        flags |= SVT_CPU_FLAGS_SVE2;
#endif // HAVE_SVE2

    const uint64_t midr = read_midr_el1();
    const unsigned implementer = (midr >> 24) & 0xFF;   // [31:24]
    const unsigned partnum     = (midr >> 4)  & 0xFFF;  // [15:4]

    if (implementer == 0x41 && partnum == 0xD4F) {
      flags |= SVT_CPU_FLAGS_NEOVERSE_V2;
    }

    return flags;
}

#elif defined(__APPLE__) // end __linux__

// sysctlbyname() parameter documentation for instruction set characteristics:
// https://developer.apple.com/documentation/kernel/1387446-sysctlbyname/determining_instruction_set_characteristics
#if HAVE_ARM_CRC32 || HAVE_NEON_DOTPROD || HAVE_NEON_I8MM
static INLINE bool have_feature(const char *feature) {
    int64_t feature_present = 0;
    size_t  size            = sizeof(feature_present);
    if (sysctlbyname(feature, &feature_present, &size, NULL, 0) != 0) {
        return false;
    }
    return feature_present;
}
#endif

SvtCpuFlags svt_aom_get_cpu_flags(void) {
#if CONFIG_ARM_NEON_IS_GUARANTEED
    SvtCpuFlags flags = SVT_CPU_FLAGS_NEON;
#else
    SvtCpuFlags flags = 0;
    if (have_feature("hw.optional.neon"))
        flags |= SVT_CPU_FLAGS_NEON;
#endif
#if HAVE_ARM_CRC32
    if (have_feature("hw.optional.armv8_crc32"))
        flags |= SVT_CPU_FLAGS_ARM_CRC32;
#endif // HAVE_ARM_CRC32
#if HAVE_NEON_DOTPROD
    if (have_feature("hw.optional.arm.FEAT_DotProd"))
        flags |= SVT_CPU_FLAGS_NEON_DOTPROD;
#endif // HAVE_NEON_DOTPROD
#if HAVE_NEON_I8MM
    if (have_feature("hw.optional.arm.FEAT_I8MM"))
        flags |= SVT_CPU_FLAGS_NEON_I8MM;
#endif // HAVE_NEON_I8MM
    return flags;
}

#elif defined(_MSC_VER) // end __APPLE__

// IsProcessorFeaturePresent() parameter documentation:
// https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-isprocessorfeaturepresent#parameters
SvtCpuFlags svt_aom_get_cpu_flags(void) {
#if CONFIG_ARM_NEON_IS_GUARANTEED
    SvtCpuFlags flags = SVT_CPU_FLAGS_NEON; // Neon is mandatory in Armv8.0-A.
#else
    SvtCpuFlags flags = 0;
    if (IsProcessorFeaturePresent(PF_ARM_V8_INSTRUCTIONS_AVAILABLE)) {
        flags |= SVT_CPU_FLAGS_NEON;
    }
#endif
#if HAVE_ARM_CRC32
    if (IsProcessorFeaturePresent(PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE)) {
        flags |= SVT_CPU_FLAGS_ARM_CRC32;
    }
#endif // HAVE_ARM_CRC32
#if HAVE_NEON_DOTPROD
// Support for PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE was added in Windows SDK
// 20348, supported by Windows 11 and Windows Server 2022.
#if defined(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE)
    if (IsProcessorFeaturePresent(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE)) {
        flags |= SVT_CPU_FLAGS_NEON_DOTPROD;
    }
#endif // defined(PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE)
#endif // HAVE_NEON_DOTPROD
    // No I8MM or SVE feature detection available on Windows at time of writing.
    return flags;
}

#else // end _MSC_VER

SvtCpuFlags svt_aom_get_cpu_flags() {
    SvtCpuFlags flags = 0;

    // safe to call multiple times, and threadsafe

#if CONFIG_ARM_NEON_IS_GUARANTEED
    flags |= SVT_CPU_FLAGS_NEON;
#endif

    return flags;
}

#endif

SvtCpuFlags svt_aom_get_cpu_flags_to_use() {
    SvtCpuFlags flags = svt_aom_get_cpu_flags();

    // Restrict flags: FEAT_I8MM assumes that FEAT_DotProd is available.
    if (!(flags & SVT_CPU_FLAGS_NEON_DOTPROD))
        flags &= ~SVT_CPU_FLAGS_NEON_I8MM;

    // Restrict flags: SVE assumes that FEAT_{DotProd,I8MM} are available.
    if (!(flags & SVT_CPU_FLAGS_NEON_DOTPROD))
        flags &= ~SVT_CPU_FLAGS_SVE;
    if (!(flags & SVT_CPU_FLAGS_NEON_I8MM))
        flags &= ~SVT_CPU_FLAGS_SVE;

    // Restrict flags: SVE2 assumes that FEAT_SVE is available.
    if (!(flags & SVT_CPU_FLAGS_SVE))
        flags &= ~SVT_CPU_FLAGS_SVE2;

    return flags;
}

#else
SvtCpuFlags svt_aom_get_cpu_flags_to_use() { return 0; }
#endif
#endif

int svt_aom_library_built_for_unit_tests(void) {
#ifdef SVT_AV2_UNIT_TEST_BUILD
    return 1;
#else
    return 0;
#endif
}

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

#if HAVE_NEON_DOTPROD
#define SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod) SET_FUNCTION(ptr, neon_dotprod, SVT_CPU_FLAGS_NEON_DOTPROD)
#else // HAVE_NEON_DOTPROD
#define SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod)
#endif // HAVE_NEON_DOTPROD

#if HAVE_NEON_I8MM
#define SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm) SET_FUNCTION(ptr, neon_i8mm, SVT_CPU_FLAGS_NEON_I8MM)
#else // HAVE_NEON_I8MM
#define SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm)
#endif // HAVE_NEON_I8MM

#if HAVE_SVE
#define SET_FUNCTION_SVE(ptr, sve) SET_FUNCTION(ptr, sve, SVT_CPU_FLAGS_SVE)
#else
#define SET_FUNCTION_SVE(ptr, sve)
#endif // HAVE_SVE

#if HAVE_SVE2
#define SET_FUNCTION_SVE2(ptr, sve2) SET_FUNCTION(ptr, sve2, SVT_CPU_FLAGS_SVE2)
#else
#define SET_FUNCTION_SVE2(ptr, sve2)
#endif // HAVE_SVE2

#define SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, sve2) \
    SET_FUNCTION(ptr, neon, SVT_CPU_FLAGS_NEON)                               \
    SET_FUNCTION_NEON_DOTPROD(ptr, neon_dotprod)                             \
    SET_FUNCTION_NEON_I8MM(ptr, neon_i8mm)                                   \
    SET_FUNCTION_SVE(ptr, sve)                                               \
    SET_FUNCTION_SVE2(ptr, sve2)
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
#define SET_FUNCTIONS(ptr, c, neon, neon_dotprod, neon_i8mm, sve, sve2)      \
    do {                                                                     \
        CHECK_PTR_IS_NOT_SET(ptr)                                            \
        SET_FUNCTION_C(ptr, c)                                               \
        SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, sve2) \
        CHECK_PTR_IS_SET(ptr)                                                \
    } while (0)

// special case when Neon optimization is available
#if CONFIG_ARM_NEON_IS_GUARANTEED
// when Neon is guaranteed to be available - we can skip C function assignment
// and thus allow linker to strip C code from final binary to reduce size.
#define SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, sve, sve2) \
    do {                                                                     \
        CHECK_PTR_IS_NOT_SET(ptr)                                            \
        SET_FUNCTIONS_AARCH64(ptr, neon, neon_dotprod, neon_i8mm, sve, sve2) \
        CHECK_PTR_IS_SET(ptr)                                                \
    } while (0)
#else
#define SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, sve, sve2) \
    SET_FUNCTIONS(ptr, c, neon, neon_dotprod, neon_i8mm, sve, sve2)
#endif
#endif

#define SET_ONLY_C(ptr, c)        \
    do {                          \
        CHECK_PTR_IS_NOT_SET(ptr) \
        SET_FUNCTION_C(ptr, c)    \
        CHECK_PTR_IS_SET(ptr)     \
    } while (0)

#ifdef ARCH_X86_64
#define SET_SSE2(ptr, c, sse2)                                  SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, 0, 0)
#define SET_SSE2_AVX2(ptr, c, sse2, avx2)                       SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, avx2, 0)
#define SET_SSE2_AVX512(ptr, c, sse2, avx512)                   SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, 0, avx512)
#define SET_SSSE3(ptr, c, ssse3)                                SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, ssse3, 0, 0, 0, 0, 0)
#define SET_SSE42(ptr, c, sse4_2)                               SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, 0, sse4_2, 0, 0, 0)
#define SET_SSE41(ptr, c, sse4_1)                               SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, 0, 0)
#define SET_SSE41_AVX2(ptr, c, sse4_1, avx2)                    SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, avx2, 0)
#define SET_SSE41_AVX2_AVX512(ptr, c, sse4_1, avx2, avx512)     SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, sse4_1, 0, 0, avx2, avx512)
#define SET_AVX2(ptr, c, avx2)                                  SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, 0, 0, 0, avx2, 0)
#define SET_AVX2_AVX512(ptr, c, avx2, avx512)                   SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, 0, 0, 0, 0, avx2, avx512)
#define SET_SSE2_AVX2_AVX512(ptr, c, sse2, avx2, avx512)        SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, 0, 0, 0, 0, avx2, avx512)
#define SET_SSE2_SSSE3_AVX2_AVX512(ptr, c, sse2, ssse3, avx2, avx512) SET_FUNCTIONS_AVX2(ptr, c, 0, 0, sse2, 0, ssse3, 0, 0, 0, avx2, avx512)
#define SET_SSSE3_AVX2(ptr, c, ssse3, avx2)                     SET_FUNCTIONS_AVX2(ptr, c, 0, 0, 0, 0, ssse3, 0, 0, 0, avx2, 0)
#elif defined ARCH_AARCH64
#define SET_NEON(ptr, c, neon)                                  SET_FUNCTIONS_NEON(ptr, c, neon, 0, 0, 0, 0)
#define SET_NEON_NEON_DOTPROD(ptr, c, neon, neon_dotprod)       SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, 0, 0, 0)
#define SET_NEON_NEON_DOTPROD_NEON_I8MM(ptr, c, neon, neon_dotprod, neon_i8mm) SET_FUNCTIONS_NEON(ptr, c, neon, neon_dotprod, neon_i8mm, 0, 0)
#define SET_NEON_NEON_I8MM(ptr, c, neon, neon_i8mm)             SET_FUNCTIONS_NEON(ptr, c, neon, 0, neon_i8mm, 0, 0)
#define SET_NEON_NEON_I8MM_SVE(ptr, c, neon, neon_i8mm, sve)    SET_FUNCTIONS_NEON(ptr, c, neon, 0, neon_i8mm, sve, 0)
#define SET_NEON_SVE(ptr, c, neon, sve)                         SET_FUNCTIONS_NEON(ptr, c, neon, 0, 0, sve, 0)
#define SET_NEON_SVE2(ptr, c, neon, sve2)                       SET_FUNCTIONS_NEON(ptr, c, neon, 0, 0, 0, sve2)
#endif

// Thread-safe RTCD initialization using lazily-initialized mutex
DEFINE_ONCE_MUTEX(common_rtcd_init_mutex);

void svt_aom_setup_common_rtcd_internal(SvtCpuFlags flags) {
    RUN_ONCE_MUTEX(common_rtcd_init_mutex);
    svt_block_on_mutex(common_rtcd_init_mutex);

    /* Avoid check that pointer is set double, after first setup. */
    static bool first_call_setup = true;
    bool        check_pointer_was_set = first_call_setup;
    first_call_setup = false;
    /** Should be done during library initialization,
        but for safe limiting cpu flags again. */
#if defined ARCH_X86_64 || defined ARCH_AARCH64
    flags &= svt_aom_get_cpu_flags_to_use();
#else
    flags = 0;
    //to use C: flags=0
#endif

#ifdef ARCH_X86_64
    SET_SSSE3_AVX2(av2_highbd_convolve_2d_sr, av2_highbd_convolve_2d_sr_c, av2_highbd_convolve_2d_sr_ssse3, av2_highbd_convolve_2d_sr_avx2);
    SET_SSE41_AVX2(av2_build_compound_diffwtd_mask_d16, av2_build_compound_diffwtd_mask_d16_c, av2_build_compound_diffwtd_mask_d16_sse4_1, av2_build_compound_diffwtd_mask_d16_avx2);
    SET_SSE41_AVX2(av2_highbd_cwp_convolve_2d, av2_highbd_cwp_convolve_2d_c, av2_highbd_cwp_convolve_2d_sse4_1, av2_highbd_cwp_convolve_2d_avx2);
    SET_SSE41_AVX2(av2_highbd_cwp_convolve_2d_copy, av2_highbd_cwp_convolve_2d_copy_c, av2_highbd_cwp_convolve_2d_copy_sse4_1, av2_highbd_cwp_convolve_2d_copy_avx2);
    SET_SSE41_AVX2(av2_highbd_cwp_convolve_x, av2_highbd_cwp_convolve_x_c, av2_highbd_cwp_convolve_x_sse4_1, av2_highbd_cwp_convolve_x_avx2);
    SET_SSE41_AVX2(av2_highbd_cwp_convolve_y, av2_highbd_cwp_convolve_y_c, av2_highbd_cwp_convolve_y_sse4_1, av2_highbd_cwp_convolve_y_avx2);
    SET_AVX2(av2_make_bawp_block, av2_make_bawp_block_c, av2_make_bawp_block_avx2);
    SET_SSSE3_AVX2(av2_highbd_convolve_x_sr, av2_highbd_convolve_x_sr_c, av2_highbd_convolve_x_sr_ssse3, av2_highbd_convolve_x_sr_avx2);
    SET_SSSE3_AVX2(av2_highbd_convolve_y_sr, av2_highbd_convolve_y_sr_c, av2_highbd_convolve_y_sr_ssse3, av2_highbd_convolve_y_sr_avx2);
    SET_AVX2(avm_highbd_convolve8_horiz, avm_highbd_convolve8_horiz_c, avm_highbd_convolve8_horiz_avx2);
    SET_AVX2(avm_highbd_convolve8_vert, avm_highbd_convolve8_vert_c, avm_highbd_convolve8_vert_avx2);
    SET_SSE2_AVX2(avm_highbd_convolve_copy, avm_highbd_convolve_copy_c, avm_highbd_convolve_copy_sse2, avm_highbd_convolve_copy_avx2);
    SET_SSE2(avm_highbd_upsampled_pred, avm_highbd_upsampled_pred_c, avm_highbd_upsampled_pred_sse2);
    SET_SSE2_AVX2(avm_highbd_comp_avg_upsampled_pred, avm_highbd_comp_avg_upsampled_pred_c, avm_highbd_comp_avg_upsampled_pred_sse2, avm_highbd_comp_avg_upsampled_pred_avx2);
    SET_SSE2(avm_highbd_sad8x8, avm_highbd_sad8x8_c, avm_highbd_sad8x8_sse2);
    SET_SSE2(avm_highbd_sad8x16, avm_highbd_sad8x16_c, avm_highbd_sad8x16_sse2);
    SET_AVX2(avm_highbd_sad16x8, avm_highbd_sad16x8_c, avm_highbd_sad16x8_avx2);
    SET_AVX2(avm_highbd_sad16x16, avm_highbd_sad16x16_c, avm_highbd_sad16x16_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x32, avm_highbd_sad32x32_c, avm_highbd_sad32x32_sse2, avm_highbd_sad32x32_avx2);
    SET_AVX2(avm_highbd_sad16x4, avm_highbd_sad16x4_c, avm_highbd_sad16x4_avx2);
    SET_AVX2(avm_highbd_sad16x32, avm_highbd_sad16x32_c, avm_highbd_sad16x32_avx2);
    SET_AVX2(avm_highbd_sad16x64, avm_highbd_sad16x64_c, avm_highbd_sad16x64_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x4, avm_highbd_sad32x4_c, avm_highbd_sad32x4_sse2, avm_highbd_sad32x4_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x8, avm_highbd_sad32x8_c, avm_highbd_sad32x8_sse2, avm_highbd_sad32x8_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x16, avm_highbd_sad32x16_c, avm_highbd_sad32x16_sse2, avm_highbd_sad32x16_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x64, avm_highbd_sad32x64_c, avm_highbd_sad32x64_sse2, avm_highbd_sad32x64_avx2);
    SET_SSE2(avm_highbd_sad8x4, avm_highbd_sad8x4_c, avm_highbd_sad8x4_sse2);
    SET_SSE2(avm_highbd_sad8x32, avm_highbd_sad8x32_c, avm_highbd_sad8x32_sse2);
    SET_SSE2(avm_highbd_sad8x64, avm_highbd_sad8x64_c, avm_highbd_sad8x64_sse2);
    SET_SSE2(avm_highbd_sad4x4, avm_highbd_sad4x4_c, avm_highbd_sad4x4_sse2);
    SET_SSE2(avm_highbd_sad4x8, avm_highbd_sad4x8_c, avm_highbd_sad4x8_sse2);
    SET_SSE2(avm_highbd_sad4x16, avm_highbd_sad4x16_c, avm_highbd_sad4x16_sse2);
    SET_SSE2(avm_highbd_sad4x32, avm_highbd_sad4x32_c, avm_highbd_sad4x32_sse2);
    SET_SSE2_AVX2(avm_highbd_sad64x8, avm_highbd_sad64x8_c, avm_highbd_sad64x8_sse2, avm_highbd_sad64x8_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x16, avm_highbd_sad64x16_c, avm_highbd_sad64x16_sse2, avm_highbd_sad64x16_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x32, avm_highbd_sad64x32_c, avm_highbd_sad64x32_sse2, avm_highbd_sad64x32_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x64, avm_highbd_sad64x64_c, avm_highbd_sad64x64_sse2, avm_highbd_sad64x64_avx2);
    SET_AVX2(avm_highbd_sad64x128, avm_highbd_sad64x128_c, avm_highbd_sad64x128_avx2);
    SET_AVX2(avm_highbd_sad128x64, avm_highbd_sad128x64_c, avm_highbd_sad128x64_avx2);
    SET_AVX2(avm_highbd_sad128x128, avm_highbd_sad128x128_c, avm_highbd_sad128x128_avx2);
    SET_AVX2(avm_highbd_sad128x256, avm_highbd_sad128x256_c, avm_highbd_sad128x256_avx2);
    SET_AVX2(avm_highbd_sad256x128, avm_highbd_sad256x128_c, avm_highbd_sad256x128_avx2);
    SET_AVX2(avm_highbd_sad256x256, avm_highbd_sad256x256_c, avm_highbd_sad256x256_avx2);
    SET_SSE2_AVX2(avm_highbd_sad16x4x4d, avm_highbd_sad16x4x4d_c, avm_highbd_sad16x4x4d_sse2, avm_highbd_sad16x4x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad16x8x4d, avm_highbd_sad16x8x4d_c, avm_highbd_sad16x8x4d_sse2, avm_highbd_sad16x8x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad16x16x4d, avm_highbd_sad16x16x4d_c, avm_highbd_sad16x16x4d_sse2, avm_highbd_sad16x16x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad16x32x4d, avm_highbd_sad16x32x4d_c, avm_highbd_sad16x32x4d_sse2, avm_highbd_sad16x32x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad16x64x4d, avm_highbd_sad16x64x4d_c, avm_highbd_sad16x64x4d_sse2, avm_highbd_sad16x64x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x4x4d, avm_highbd_sad32x4x4d_c, avm_highbd_sad32x4x4d_sse2, avm_highbd_sad32x4x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x8x4d, avm_highbd_sad32x8x4d_c, avm_highbd_sad32x8x4d_sse2, avm_highbd_sad32x8x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x16x4d, avm_highbd_sad32x16x4d_c, avm_highbd_sad32x16x4d_sse2, avm_highbd_sad32x16x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x32x4d, avm_highbd_sad32x32x4d_c, avm_highbd_sad32x32x4d_sse2, avm_highbd_sad32x32x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad32x64x4d, avm_highbd_sad32x64x4d_c, avm_highbd_sad32x64x4d_sse2, avm_highbd_sad32x64x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x8x4d, avm_highbd_sad64x8x4d_c, avm_highbd_sad64x8x4d_sse2, avm_highbd_sad64x8x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x16x4d, avm_highbd_sad64x16x4d_c, avm_highbd_sad64x16x4d_sse2, avm_highbd_sad64x16x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x32x4d, avm_highbd_sad64x32x4d_c, avm_highbd_sad64x32x4d_sse2, avm_highbd_sad64x32x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad64x64x4d, avm_highbd_sad64x64x4d_c, avm_highbd_sad64x64x4d_sse2, avm_highbd_sad64x64x4d_avx2);
    SET_AVX2(avm_highbd_sad64x128x4d, avm_highbd_sad64x128x4d_c, avm_highbd_sad64x128x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad8x4x4d, avm_highbd_sad8x4x4d_c, avm_highbd_sad8x4x4d_sse2, avm_highbd_sad8x4x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad8x8x4d, avm_highbd_sad8x8x4d_c, avm_highbd_sad8x8x4d_sse2, avm_highbd_sad8x8x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad8x16x4d, avm_highbd_sad8x16x4d_c, avm_highbd_sad8x16x4d_sse2, avm_highbd_sad8x16x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad8x32x4d, avm_highbd_sad8x32x4d_c, avm_highbd_sad8x32x4d_sse2, avm_highbd_sad8x32x4d_avx2);
    SET_SSE2_AVX2(avm_highbd_sad8x64x4d, avm_highbd_sad8x64x4d_c, avm_highbd_sad8x64x4d_sse2, avm_highbd_sad8x64x4d_avx2);
    SET_AVX2(avm_highbd_sad128x64x4d, avm_highbd_sad128x64x4d_c, avm_highbd_sad128x64x4d_avx2);
    SET_AVX2(avm_highbd_sad128x128x4d, avm_highbd_sad128x128x4d_c, avm_highbd_sad128x128x4d_avx2);
    SET_AVX2(avm_highbd_sad128x256x4d, avm_highbd_sad128x256x4d_c, avm_highbd_sad128x256x4d_avx2);
    SET_AVX2(avm_highbd_sad256x128x4d, avm_highbd_sad256x128x4d_c, avm_highbd_sad256x128x4d_avx2);
    SET_AVX2(avm_highbd_sad256x256x4d, avm_highbd_sad256x256x4d_c, avm_highbd_sad256x256x4d_avx2);
    SET_SSE2(avm_highbd_sad4x4x4d, avm_highbd_sad4x4x4d_c, avm_highbd_sad4x4x4d_sse2);
    SET_SSE2(avm_highbd_sad4x8x4d, avm_highbd_sad4x8x4d_c, avm_highbd_sad4x8x4d_sse2);
    SET_SSE2(avm_highbd_sad4x16x4d, avm_highbd_sad4x16x4d_c, avm_highbd_sad4x16x4d_sse2);
    SET_SSE2(avm_highbd_sad4x32x4d, avm_highbd_sad4x32x4d_c, avm_highbd_sad4x32x4d_sse2);
    SET_SSE42(av2_get_crc32c_value, av2_get_crc32c_value_c, av2_get_crc32c_value_sse4_2);
    SET_SSE42(av2_get_crc32c_rev_value, av2_get_crc32c_rev_value_c, av2_get_crc32c_rev_value_sse4_2);
    SET_AVX2(avm_highbd_sad12x12, avm_highbd_sad12x12_c, avm_highbd_sad12x12_avx2);
    SET_AVX2(avm_highbd_sad20x12, avm_highbd_sad20x12_c, avm_highbd_sad20x12_avx2);
    SET_AVX2(avm_highbd_sad12x20, avm_highbd_sad12x20_c, avm_highbd_sad12x20_avx2);
    SET_AVX2(avm_highbd_sad20x20, avm_highbd_sad20x20_c, avm_highbd_sad20x20_avx2);
    SET_AVX2(avm_highbd_sad8x8_ds, avm_highbd_sad8x8_ds_c, avm_highbd_sad8x8_ds_avx2);
    SET_AVX2(avm_highbd_sad16x8_ds, avm_highbd_sad16x8_ds_c, avm_highbd_sad16x8_ds_avx2);
    SET_AVX2(avm_highbd_sad8x16_ds, avm_highbd_sad8x16_ds_c, avm_highbd_sad8x16_ds_avx2);
    SET_AVX2(avm_highbd_sad16x16_ds, avm_highbd_sad16x16_ds_c, avm_highbd_sad16x16_ds_avx2);
    SET_AVX2(avm_highbd_sad12x12_ds, avm_highbd_sad12x12_ds_c, avm_highbd_sad12x12_ds_avx2);
    SET_AVX2(avm_highbd_sad20x12_ds, avm_highbd_sad20x12_ds_c, avm_highbd_sad20x12_ds_avx2);
    SET_AVX2(avm_highbd_sad12x20_ds, avm_highbd_sad12x20_ds_c, avm_highbd_sad12x20_ds_avx2);
    SET_AVX2(avm_highbd_sad20x20_ds, avm_highbd_sad20x20_ds_c, avm_highbd_sad20x20_ds_avx2);
    SET_AVX2(refinemv_highbd_pad_mc_border, refinemv_highbd_pad_mc_border_c, refinemv_highbd_pad_mc_border_avx2);
    SET_SSE41_AVX2_AVX512(av2_bicubic_grad_interpolation_highbd, av2_bicubic_grad_interpolation_highbd_c, av2_bicubic_grad_interpolation_highbd_sse4_1, av2_bicubic_grad_interpolation_highbd_avx2, av2_bicubic_grad_interpolation_highbd_avx512);
    SET_SSE41_AVX2_AVX512(av2_opfl_mv_refinement_nxn, av2_opfl_mv_refinement_nxn_c, av2_opfl_mv_refinement_nxn_sse4_1, av2_opfl_mv_refinement_nxn_avx2, av2_opfl_mv_refinement_nxn_avx512);
    SET_SSE41(av2_opfl_mv_refinement_8x8, av2_opfl_mv_refinement_8x8_c, av2_opfl_mv_refinement_8x8_sse4_1);
    SET_SSE41_AVX2_AVX512(av2_copy_pred_array_highbd, av2_copy_pred_array_highbd_c, av2_copy_pred_array_highbd_sse4_1, av2_copy_pred_array_highbd_avx2, av2_copy_pred_array_highbd_avx512);
    SET_SSE2(av2_interp_cubic_rate_dist, av2_interp_cubic_rate_dist_c, av2_interp_cubic_rate_dist_sse2);
    SET_AVX2(calc_wienerns_ds_luma_420, calc_wienerns_ds_luma_420_c, calc_wienerns_ds_luma_420_avx2);
    SET_AVX2(av2_convolve_symmetric_highbd, av2_convolve_symmetric_highbd_c, av2_convolve_symmetric_highbd_avx2);
    SET_AVX2(av2_convolve_symmetric_subtract_center_highbd, av2_convolve_symmetric_subtract_center_highbd_c, av2_convolve_symmetric_subtract_center_highbd_avx2);
    SET_AVX2(av2_convolve_symmetric_blk8x8_highbd, av2_convolve_symmetric_blk8x8_highbd_c, av2_convolve_symmetric_blk8x8_highbd_avx2);
    SET_AVX2(av2_convolve_mixedsymmetric_highbd, av2_convolve_mixedsymmetric_highbd_c, av2_convolve_mixedsymmetric_highbd_avx2);
    SET_AVX2(av2_convolve_symmetric_dual_highbd, av2_convolve_symmetric_dual_highbd_c, av2_convolve_symmetric_dual_highbd_avx2);
    SET_AVX2(av2_convolve_symmetric_dual_subtract_center_highbd, av2_convolve_symmetric_dual_subtract_center_highbd_c, av2_convolve_symmetric_dual_subtract_center_highbd_avx2);
    SET_AVX2(fill_directional_feature_buffers_highbd, fill_directional_feature_buffers_highbd_c, fill_directional_feature_buffers_highbd_avx2);
    SET_AVX2(av2_fill_directional_feature_accumulators, av2_fill_directional_feature_accumulators_c, av2_fill_directional_feature_accumulators_avx2);
    SET_AVX2(av2_fill_tskip_feature_accumulator, av2_fill_tskip_feature_accumulator_c, av2_fill_tskip_feature_accumulator_avx2);
    SET_AVX2(av2_fill_tskip_sum_buffer, av2_fill_tskip_sum_buffer_c, av2_fill_tskip_sum_buffer_avx2);
    SET_SSE41_AVX2(svt_aom_blend_a64_mask, svt_aom_blend_a64_mask_c, svt_aom_blend_a64_mask_sse4_1, svt_aom_blend_a64_mask_avx2);
    SET_SSE41_AVX2(avm_highbd_blend_a64_d16_mask, avm_highbd_blend_a64_d16_mask_c, avm_highbd_blend_a64_d16_mask_sse4_1, avm_highbd_blend_a64_d16_mask_avx2);
    SET_SSE41(avm_highbd_blend_a64_mask, avm_highbd_blend_a64_mask_c, avm_highbd_blend_a64_mask_sse4_1);
    SET_SSE41_AVX2(svt_aom_lowbd_blend_a64_d16_mask, svt_aom_lowbd_blend_a64_d16_mask_c, svt_aom_lowbd_blend_a64_d16_mask_sse4_1, svt_aom_lowbd_blend_a64_d16_mask_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41(svt_aom_highbd_blend_a64_mask, svt_aom_highbd_blend_a64_mask_c, svt_aom_highbd_blend_a64_mask_8bit_sse4_1);
    SET_SSE41_AVX2(svt_aom_highbd_blend_a64_d16_mask, svt_aom_highbd_blend_a64_d16_mask_c, svt_aom_highbd_blend_a64_d16_mask_sse4_1, svt_aom_highbd_blend_a64_d16_mask_avx2);
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
    SET_SSE41(svt_av2_filter_intra_edge_high, svt_av2_filter_intra_edge_high_c, svt_av2_filter_intra_edge_high_sse4_1);
    SET_SSE41(svt_av2_filter_intra_edge, svt_av2_filter_intra_edge_c, svt_av2_filter_intra_edge_sse4_1);
    SET_SSE41(svt_av2_upsample_intra_edge, svt_av2_upsample_intra_edge_c, svt_av2_upsample_intra_edge_sse4_1);
    SET_SSE41_AVX2(svt_av2_build_compound_diffwtd_mask_d16, svt_av2_build_compound_diffwtd_mask_d16_c, svt_av2_build_compound_diffwtd_mask_d16_sse4_1, svt_av2_build_compound_diffwtd_mask_d16_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_4x4, svt_av2_inv_txfm2d_add_4x4_c, svt_av2_inv_txfm2d_add_4x4_sse4_1, svt_dav1d_inv_txfm2d_add_4x4_avx2);
    SET_AVX2(svt_av2_inv_txfm2d_add_4x8, svt_av2_inv_txfm2d_add_4x8_c, svt_dav1d_inv_txfm2d_add_4x8_avx2);
    SET_AVX2(svt_av2_inv_txfm2d_add_4x16, svt_av2_inv_txfm2d_add_4x16_c, svt_dav1d_inv_txfm2d_add_4x16_avx2);
    SET_AVX2(svt_av2_inv_txfm2d_add_8x4, svt_av2_inv_txfm2d_add_8x4_c, svt_dav1d_inv_txfm2d_add_8x4_avx2);
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_8x8, svt_av2_inv_txfm2d_add_8x8_c, svt_av2_inv_txfm2d_add_8x8_sse4_1, svt_dav1d_inv_txfm2d_add_8x8_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_8x16, svt_av2_inv_txfm2d_add_8x16_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2);
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_8x32, svt_av2_inv_txfm2d_add_8x32_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2);
#endif
    SET_AVX2(svt_av2_inv_txfm2d_add_16x4, svt_av2_inv_txfm2d_add_16x4_c, svt_dav1d_inv_txfm2d_add_16x4_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_16x8, svt_av2_inv_txfm2d_add_16x8_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2);
#endif
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_16x16, svt_av2_inv_txfm2d_add_16x16_c, svt_av2_inv_txfm2d_add_16x16_sse4_1, svt_dav1d_inv_txfm2d_add_16x16_avx2, svt_av2_inv_txfm2d_add_16x16_avx512);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_16x32, svt_av2_inv_txfm2d_add_16x32_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_16x32_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_16x64, svt_av2_inv_txfm2d_add_16x64_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_16x64_avx512);
    SET_SSE41_AVX2(svt_av2_inv_txfm2d_add_32x8, svt_av2_inv_txfm2d_add_32x8_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2);
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_32x16, svt_av2_inv_txfm2d_add_32x16_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_32x16_avx512);
#endif
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_32x32, svt_av2_inv_txfm2d_add_32x32_c, svt_av2_inv_txfm2d_add_32x32_sse4_1, svt_dav1d_inv_txfm2d_add_32x32_avx2, svt_av2_inv_txfm2d_add_32x32_avx512);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_32x64, svt_av2_inv_txfm2d_add_32x64_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_32x64_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_64x16, svt_av2_inv_txfm2d_add_64x16_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_64x16_avx512);
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_64x32, svt_av2_inv_txfm2d_add_64x32_c, svt_av2_highbd_inv_txfm_add_sse4_1, svt_dav1d_highbd_inv_txfm_add_avx2, svt_av2_inv_txfm2d_add_64x32_avx512);
#endif
    SET_SSE41_AVX2_AVX512(svt_av2_inv_txfm2d_add_64x64, svt_av2_inv_txfm2d_add_64x64_c, svt_av2_inv_txfm2d_add_64x64_sse4_1, svt_dav1d_inv_txfm2d_add_64x64_avx2, svt_av2_inv_txfm2d_add_64x64_avx512);

    // workaround for dav1d functions crashing valgrind's libVEX JIT compiler
    if (SVT_UNLIKELY(RUNNING_ON_VALGRIND))
        SET_SSSE3_AVX2(svt_av2_inv_txfm_add, svt_av2_inv_txfm_add_c, svt_av2_inv_txfm_add_ssse3, svt_av2_inv_txfm_add_avx2);
    else
        SET_SSSE3_AVX2(svt_av2_inv_txfm_add, svt_av2_inv_txfm_add_c, svt_av2_inv_txfm_add_ssse3, svt_dav1d_inv_txfm_add_avx2);

    SET_SSE41_AVX2(svt_compressed_packmsb, svt_compressed_packmsb_c, svt_compressed_packmsb_sse4_1_intrin, svt_compressed_packmsb_avx2_intrin);
    SET_AVX2(svt_convert_8bit_to_16bit, svt_convert_8bit_to_16bit_c, svt_convert_8bit_to_16bit_avx2);
    SET_AVX2(svt_convert_16bit_to_8bit, svt_convert_16bit_to_8bit_c, svt_convert_16bit_to_8bit_avx2);
    SET_SSE2_AVX2(svt_pack2d_16_bit_src_mul4, svt_enc_msb_pack2_d, svt_enc_msb_pack2d_sse2_intrin, svt_enc_msb_pack2d_avx2_intrin_al);
    SET_SSE2_AVX2(svt_aom_un_pack2d_16_bit_src_mul4, svt_enc_msb_un_pack2_d, svt_enc_msb_un_pack2d_sse2_intrin, svt_enc_msb_un_pack2d_avx2_intrin);
    SET_SSE41_AVX2(svt_full_distortion_kernel_cbf_zero32_bits, svt_full_distortion_kernel_cbf_zero32_bits_c, svt_full_distortion_kernel_cbf_zero32_bits_sse4_1, svt_full_distortion_kernel_cbf_zero32_bits_avx2);
    SET_SSE41_AVX2(svt_full_distortion_kernel32_bits, svt_full_distortion_kernel32_bits_c, svt_full_distortion_kernel32_bits_sse4_1, svt_full_distortion_kernel32_bits_avx2);
    SET_SSE41_AVX2_AVX512(svt_spatial_full_distortion_kernel, svt_spatial_full_distortion_kernel_c, svt_spatial_full_distortion_kernel_sse4_1, svt_spatial_full_distortion_kernel_avx2, svt_spatial_full_distortion_kernel_avx512);
    SET_SSE41_AVX2(svt_full_distortion_kernel16_bits, svt_full_distortion_kernel16_bits_c, svt_full_distortion_kernel16_bits_sse4_1, svt_full_distortion_kernel16_bits_avx2);
    SET_SSE41_AVX2_AVX512(svt_residual_kernel8bit, svt_residual_kernel8bit_c, svt_residual_kernel8bit_sse4_1, svt_residual_kernel8bit_avx2, svt_residual_kernel8bit_avx512);
    SET_SSE2_AVX2(svt_residual_kernel16bit, svt_residual_kernel16bit_c, svt_residual_kernel16bit_sse2_intrin, svt_residual_kernel16bit_avx2);
    SET_AVX2(av2_cwp_sse_from_residuals, av2_cwp_sse_from_residuals_c, av2_cwp_sse_from_residuals_avx2);
    SET_SSE41(svt_av2_convolve_2d_scale, svt_av2_convolve_2d_scale_c, svt_av2_convolve_2d_scale_sse4_1);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSSE3_AVX2(svt_av2_highbd_convolve_y_sr, svt_av2_highbd_convolve_y_sr_c, svt_av2_highbd_convolve_y_sr_ssse3, svt_av2_highbd_convolve_y_sr_avx2);
    SET_SSSE3_AVX2(svt_av2_highbd_convolve_2d_sr, svt_av2_highbd_convolve_2d_sr_c, svt_av2_highbd_convolve_2d_sr_ssse3, svt_av2_highbd_convolve_2d_sr_avx2);
    SET_SSE41(svt_av2_highbd_convolve_2d_scale, svt_av2_highbd_convolve_2d_scale_c, svt_av2_highbd_convolve_2d_scale_sse4_1);
    SET_SSSE3_AVX2(svt_av2_highbd_convolve_2d_copy_sr, svt_av2_highbd_convolve_2d_copy_sr_c, svt_av2_highbd_convolve_2d_copy_sr_ssse3, svt_av2_highbd_convolve_2d_copy_sr_avx2);
    SET_SSE41_AVX2(svt_av2_highbd_jnt_convolve_2d, svt_av2_highbd_jnt_convolve_2d_c, svt_av2_highbd_jnt_convolve_2d_sse4_1, svt_av2_highbd_jnt_convolve_2d_avx2);
    SET_SSE41_AVX2(svt_av2_highbd_jnt_convolve_2d_copy, svt_av2_highbd_jnt_convolve_2d_copy_c, svt_av2_highbd_jnt_convolve_2d_copy_sse4_1, svt_av2_highbd_jnt_convolve_2d_copy_avx2);
    SET_SSE41_AVX2(svt_av2_highbd_jnt_convolve_x, svt_av2_highbd_jnt_convolve_x_c, svt_av2_highbd_jnt_convolve_x_sse4_1, svt_av2_highbd_jnt_convolve_x_avx2);
    SET_SSE41_AVX2(svt_av2_highbd_jnt_convolve_y, svt_av2_highbd_jnt_convolve_y_c, svt_av2_highbd_jnt_convolve_y_sse4_1, svt_av2_highbd_jnt_convolve_y_avx2);
    SET_SSSE3_AVX2(svt_av2_highbd_convolve_x_sr, svt_av2_highbd_convolve_x_sr_c, svt_av2_highbd_convolve_x_sr_ssse3, svt_av2_highbd_convolve_x_sr_avx2);
#endif
    SET_SSE2_AVX2_AVX512(svt_av2_convolve_2d_sr, svt_av2_convolve_2d_sr_c,svt_av2_convolve_2d_sr_sse2, svt_av2_convolve_2d_sr_avx2, svt_av2_convolve_2d_sr_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_convolve_2d_copy_sr, svt_av2_convolve_2d_copy_sr_c, svt_av2_convolve_2d_copy_sr_sse2, svt_av2_convolve_2d_copy_sr_avx2, svt_av2_convolve_2d_copy_sr_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_convolve_x_sr, svt_av2_convolve_x_sr_c, svt_av2_convolve_x_sr_sse2, svt_av2_convolve_x_sr_avx2, svt_av2_convolve_x_sr_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_convolve_y_sr, svt_av2_convolve_y_sr_c, svt_av2_convolve_y_sr_sse2, svt_av2_convolve_y_sr_avx2, svt_av2_convolve_y_sr_avx512);
    SET_SSE2_SSSE3_AVX2_AVX512(svt_av2_jnt_convolve_2d, svt_av2_jnt_convolve_2d_c, svt_av2_jnt_convolve_2d_sse2, svt_av2_jnt_convolve_2d_ssse3, svt_av2_jnt_convolve_2d_avx2, svt_av2_jnt_convolve_2d_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_jnt_convolve_2d_copy, svt_av2_jnt_convolve_2d_copy_c, svt_av2_jnt_convolve_2d_copy_sse2, svt_av2_jnt_convolve_2d_copy_avx2, svt_av2_jnt_convolve_2d_copy_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_jnt_convolve_x, svt_av2_jnt_convolve_x_c, svt_av2_jnt_convolve_x_sse2, svt_av2_jnt_convolve_x_avx2, svt_av2_jnt_convolve_x_avx512);
    SET_SSE2_AVX2_AVX512(svt_av2_jnt_convolve_y, svt_av2_jnt_convolve_y_c, svt_av2_jnt_convolve_y_sse2, svt_av2_jnt_convolve_y_avx2, svt_av2_jnt_convolve_y_avx512);
    SET_SSSE3_AVX2(svt_aom_convolve8_horiz, svt_aom_convolve8_horiz_c, svt_aom_convolve8_horiz_ssse3, svt_aom_convolve8_horiz_avx2);
    SET_SSSE3_AVX2(svt_aom_convolve8_vert, svt_aom_convolve8_vert_c, svt_aom_convolve8_vert_ssse3, svt_aom_convolve8_vert_avx2);
    SET_SSE41_AVX2(svt_av2_build_compound_diffwtd_mask, svt_av2_build_compound_diffwtd_mask_c, svt_av2_build_compound_diffwtd_mask_sse4_1, svt_av2_build_compound_diffwtd_mask_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSSE3_AVX2(svt_av2_build_compound_diffwtd_mask_highbd, svt_av2_build_compound_diffwtd_mask_highbd_c, svt_av2_build_compound_diffwtd_mask_highbd_ssse3, svt_av2_build_compound_diffwtd_mask_highbd_avx2);
#endif
    SET_SSE2_AVX2(svt_av2_wedge_sse_from_residuals, svt_av2_wedge_sse_from_residuals_c, svt_av2_wedge_sse_from_residuals_sse2, svt_av2_wedge_sse_from_residuals_avx2);
    SET_AVX2(svt_aom_subtract_block, svt_aom_subtract_block_c, svt_aom_subtract_block_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE2(svt_aom_highbd_subtract_block, svt_aom_highbd_subtract_block_c, svt_aom_highbd_subtract_block_sse2);
    SET_SSSE3(svt_aom_highbd_smooth_v_predictor_4x4, svt_aom_highbd_smooth_v_predictor_4x4_c, svt_aom_highbd_smooth_v_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_v_predictor_4x8, svt_aom_highbd_smooth_v_predictor_4x8_c, svt_aom_highbd_smooth_v_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_v_predictor_4x16, svt_aom_highbd_smooth_v_predictor_4x16_c, svt_aom_highbd_smooth_v_predictor_4x16_ssse3);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_8x4, svt_aom_highbd_smooth_v_predictor_8x4_c, svt_aom_highbd_smooth_v_predictor_8x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_8x8, svt_aom_highbd_smooth_v_predictor_8x8_c, svt_aom_highbd_smooth_v_predictor_8x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_8x16, svt_aom_highbd_smooth_v_predictor_8x16_c, svt_aom_highbd_smooth_v_predictor_8x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_8x32, svt_aom_highbd_smooth_v_predictor_8x32_c, svt_aom_highbd_smooth_v_predictor_8x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_16x4, svt_aom_highbd_smooth_v_predictor_16x4_c, svt_aom_highbd_smooth_v_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_16x8, svt_aom_highbd_smooth_v_predictor_16x8_c, svt_aom_highbd_smooth_v_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_16x16, svt_aom_highbd_smooth_v_predictor_16x16_c, svt_aom_highbd_smooth_v_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_16x32, svt_aom_highbd_smooth_v_predictor_16x32_c, svt_aom_highbd_smooth_v_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_v_predictor_16x64, svt_aom_highbd_smooth_v_predictor_16x64_c, svt_aom_highbd_smooth_v_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_32x8, svt_aom_highbd_smooth_v_predictor_32x8_c, svt_aom_highbd_smooth_v_predictor_32x8_avx2, aom_highbd_smooth_v_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_32x16, svt_aom_highbd_smooth_v_predictor_32x16_c, svt_aom_highbd_smooth_v_predictor_32x16_avx2, aom_highbd_smooth_v_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_32x32, svt_aom_highbd_smooth_v_predictor_32x32_c, svt_aom_highbd_smooth_v_predictor_32x32_avx2, aom_highbd_smooth_v_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_32x64, svt_aom_highbd_smooth_v_predictor_32x64_c, svt_aom_highbd_smooth_v_predictor_32x64_avx2, aom_highbd_smooth_v_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_64x16, svt_aom_highbd_smooth_v_predictor_64x16_c, svt_aom_highbd_smooth_v_predictor_64x16_avx2, aom_highbd_smooth_v_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_64x32, svt_aom_highbd_smooth_v_predictor_64x32_c, svt_aom_highbd_smooth_v_predictor_64x32_avx2, aom_highbd_smooth_v_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_v_predictor_64x64, svt_aom_highbd_smooth_v_predictor_64x64_c, svt_aom_highbd_smooth_v_predictor_64x64_avx2, aom_highbd_smooth_v_predictor_64x64_avx512);
#endif
    SET_AVX2(svt_av2_dr_prediction_z1, svt_av2_dr_prediction_z1_c, svt_av2_dr_prediction_z1_avx2);
    SET_AVX2(svt_av2_dr_prediction_z2, svt_av2_dr_prediction_z2_c, svt_av2_dr_prediction_z2_avx2);
    SET_AVX2(svt_av2_dr_prediction_z3, svt_av2_dr_prediction_z3_c, svt_av2_dr_prediction_z3_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_av2_highbd_dr_prediction_z1, svt_av2_highbd_dr_prediction_z1_c, svt_av2_highbd_dr_prediction_z1_avx2);
    SET_AVX2(svt_av2_highbd_dr_prediction_z2, svt_av2_highbd_dr_prediction_z2_c, svt_av2_highbd_dr_prediction_z2_avx2);
    SET_AVX2(svt_av2_highbd_dr_prediction_z3, svt_av2_highbd_dr_prediction_z3_c, svt_av2_highbd_dr_prediction_z3_avx2);
#endif
    SET_AVX2(av2_highbd_dr_prediction_z1, av2_highbd_dr_prediction_z1_c, av2_highbd_dr_prediction_z1_avx2);
    SET_AVX2(av2_highbd_dr_prediction_z2, av2_highbd_dr_prediction_z2_c, av2_highbd_dr_prediction_z2_avx2);
    SET_AVX2(av2_highbd_dr_prediction_z3, av2_highbd_dr_prediction_z3_c, av2_highbd_dr_prediction_z3_avx2);
    SET_AVX2(av2_highbd_dr_prediction_z1_idif, av2_highbd_dr_prediction_z1_idif_c, av2_highbd_dr_prediction_z1_idif_avx2);
    SET_AVX2(av2_highbd_dr_prediction_z2_idif, av2_highbd_dr_prediction_z2_idif_c, av2_highbd_dr_prediction_z2_idif_avx2);
    SET_AVX2(av2_highbd_dr_prediction_z3_idif, av2_highbd_dr_prediction_z3_idif_c, av2_highbd_dr_prediction_z3_idif_avx2);
    SET_SSSE3(svt_aom_paeth_predictor_4x4, svt_aom_paeth_predictor_4x4_c, svt_aom_paeth_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_4x8, svt_aom_paeth_predictor_4x8_c, svt_aom_paeth_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_4x16, svt_aom_paeth_predictor_4x16_c, svt_aom_paeth_predictor_4x16_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_8x4, svt_aom_paeth_predictor_8x4_c, svt_aom_paeth_predictor_8x4_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_8x8, svt_aom_paeth_predictor_8x8_c, svt_aom_paeth_predictor_8x8_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_8x16, svt_aom_paeth_predictor_8x16_c, svt_aom_paeth_predictor_8x16_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_8x32, svt_aom_paeth_predictor_8x32_c, svt_aom_paeth_predictor_8x32_ssse3);
    SET_SSSE3(svt_aom_paeth_predictor_16x4, svt_aom_paeth_predictor_16x4_c, svt_aom_paeth_predictor_16x4_ssse3);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_16x8, svt_aom_paeth_predictor_16x8_c, svt_aom_paeth_predictor_16x8_ssse3, svt_aom_paeth_predictor_16x8_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_16x16, svt_aom_paeth_predictor_16x16_c, svt_aom_paeth_predictor_16x16_ssse3, svt_aom_paeth_predictor_16x16_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_16x32, svt_aom_paeth_predictor_16x32_c, svt_aom_paeth_predictor_16x32_ssse3, svt_aom_paeth_predictor_16x32_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_16x64, svt_aom_paeth_predictor_16x64_c, svt_aom_paeth_predictor_16x64_ssse3, svt_aom_paeth_predictor_16x64_avx2);
    SET_SSSE3(svt_aom_paeth_predictor_32x8, svt_aom_paeth_predictor_32x8_c, svt_aom_paeth_predictor_32x8_ssse3);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_32x16, svt_aom_paeth_predictor_32x16_c, svt_aom_paeth_predictor_32x16_ssse3, svt_aom_paeth_predictor_32x16_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_32x32, svt_aom_paeth_predictor_32x32_c, svt_aom_paeth_predictor_32x32_ssse3, svt_aom_paeth_predictor_32x32_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_32x64, svt_aom_paeth_predictor_32x64_c, svt_aom_paeth_predictor_32x64_ssse3, svt_aom_paeth_predictor_32x64_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_64x16, svt_aom_paeth_predictor_64x16_c, svt_aom_paeth_predictor_64x16_ssse3, svt_aom_paeth_predictor_64x16_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_64x32, svt_aom_paeth_predictor_64x32_c, svt_aom_paeth_predictor_64x32_ssse3, svt_aom_paeth_predictor_64x32_avx2);
    SET_SSSE3_AVX2(svt_aom_paeth_predictor_64x64, svt_aom_paeth_predictor_64x64_c, svt_aom_paeth_predictor_64x64_ssse3, svt_aom_paeth_predictor_64x64_avx2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_aom_highbd_paeth_predictor_4x4, svt_aom_highbd_paeth_predictor_4x4_c, svt_aom_highbd_paeth_predictor_4x4_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_4x8, svt_aom_highbd_paeth_predictor_4x8_c, svt_aom_highbd_paeth_predictor_4x8_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_4x16, svt_aom_highbd_paeth_predictor_4x16_c, svt_aom_highbd_paeth_predictor_4x16_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_8x4, svt_aom_highbd_paeth_predictor_8x4_c, svt_aom_highbd_paeth_predictor_8x4_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_8x8, svt_aom_highbd_paeth_predictor_8x8_c, svt_aom_highbd_paeth_predictor_8x8_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_8x16, svt_aom_highbd_paeth_predictor_8x16_c, svt_aom_highbd_paeth_predictor_8x16_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_8x32, svt_aom_highbd_paeth_predictor_8x32_c, svt_aom_highbd_paeth_predictor_8x32_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_16x4, svt_aom_highbd_paeth_predictor_16x4_c, svt_aom_highbd_paeth_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_16x8, svt_aom_highbd_paeth_predictor_16x8_c, svt_aom_highbd_paeth_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_16x16, svt_aom_highbd_paeth_predictor_16x16_c, svt_aom_highbd_paeth_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_16x32, svt_aom_highbd_paeth_predictor_16x32_c, svt_aom_highbd_paeth_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_16x64, svt_aom_highbd_paeth_predictor_16x64_c, svt_aom_highbd_paeth_predictor_16x64_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_32x8, svt_aom_highbd_paeth_predictor_32x8_c, svt_aom_highbd_paeth_predictor_32x8_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_32x16, svt_aom_highbd_paeth_predictor_32x16_c, svt_aom_highbd_paeth_predictor_32x16_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_32x32, svt_aom_highbd_paeth_predictor_32x32_c, svt_aom_highbd_paeth_predictor_32x32_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_32x64, svt_aom_highbd_paeth_predictor_32x64_c, svt_aom_highbd_paeth_predictor_32x64_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_64x16, svt_aom_highbd_paeth_predictor_64x16_c, svt_aom_highbd_paeth_predictor_64x16_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_64x32, svt_aom_highbd_paeth_predictor_64x32_c, svt_aom_highbd_paeth_predictor_64x32_avx2);
    SET_AVX2(svt_aom_highbd_paeth_predictor_64x64, svt_aom_highbd_paeth_predictor_64x64_c, svt_aom_highbd_paeth_predictor_64x64_avx2);
#endif
    SET_SSE2(svt_aom_sum_squares_i16, svt_aom_sum_squares_i16_c, svt_aom_sum_squares_i16_sse2);
    SET_SSE2(svt_aom_dc_predictor_4x4, svt_aom_dc_predictor_4x4_c, svt_aom_dc_predictor_4x4_sse2);
    SET_SSE2(svt_aom_dc_predictor_4x8, svt_aom_dc_predictor_4x8_c, svt_aom_dc_predictor_4x8_sse2);
    SET_SSE2(svt_aom_dc_predictor_4x16, svt_aom_dc_predictor_4x16_c, svt_aom_dc_predictor_4x16_sse2);
    SET_SSE2(svt_aom_dc_predictor_8x4, svt_aom_dc_predictor_8x4_c, svt_aom_dc_predictor_8x4_sse2);
    SET_SSE2(svt_aom_dc_predictor_8x8, svt_aom_dc_predictor_8x8_c, svt_aom_dc_predictor_8x8_sse2);
    SET_SSE2(svt_aom_dc_predictor_8x16, svt_aom_dc_predictor_8x16_c, svt_aom_dc_predictor_8x16_sse2);
    SET_SSE2(svt_aom_dc_predictor_8x32, svt_aom_dc_predictor_8x32_c, svt_aom_dc_predictor_8x32_sse2);
    SET_SSE2(svt_aom_dc_predictor_16x4, svt_aom_dc_predictor_16x4_c, svt_aom_dc_predictor_16x4_sse2);
    SET_SSE2(svt_aom_dc_predictor_16x8, svt_aom_dc_predictor_16x8_c, svt_aom_dc_predictor_16x8_sse2);
    SET_SSE2(svt_aom_dc_predictor_16x16, svt_aom_dc_predictor_16x16_c, svt_aom_dc_predictor_16x16_sse2);
    SET_SSE2(svt_aom_dc_predictor_16x32, svt_aom_dc_predictor_16x32_c, svt_aom_dc_predictor_16x32_sse2);
    SET_SSE2(svt_aom_dc_predictor_16x64, svt_aom_dc_predictor_16x64_c, svt_aom_dc_predictor_16x64_sse2);
    SET_SSE2(svt_aom_dc_predictor_32x8, svt_aom_dc_predictor_32x8_c, svt_aom_dc_predictor_32x8_sse2);
    SET_AVX2(svt_aom_dc_predictor_32x16, svt_aom_dc_predictor_32x16_c, svt_aom_dc_predictor_32x16_avx2);
    SET_AVX2(svt_aom_dc_predictor_32x32, svt_aom_dc_predictor_32x32_c, svt_aom_dc_predictor_32x32_avx2);
    SET_AVX2(svt_aom_dc_predictor_32x64, svt_aom_dc_predictor_32x64_c, svt_aom_dc_predictor_32x64_avx2);
    SET_AVX2(svt_aom_dc_predictor_64x16, svt_aom_dc_predictor_64x16_c, svt_aom_dc_predictor_64x16_avx2);
    SET_AVX2(svt_aom_dc_predictor_64x32, svt_aom_dc_predictor_64x32_c, svt_aom_dc_predictor_64x32_avx2);
    SET_AVX2(svt_aom_dc_predictor_64x64, svt_aom_dc_predictor_64x64_c, svt_aom_dc_predictor_64x64_avx2);

    SET_SSE2(svt_aom_dc_top_predictor_4x4, svt_aom_dc_top_predictor_4x4_c, svt_aom_dc_top_predictor_4x4_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_4x8, svt_aom_dc_top_predictor_4x8_c, svt_aom_dc_top_predictor_4x8_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_4x16, svt_aom_dc_top_predictor_4x16_c, svt_aom_dc_top_predictor_4x16_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_8x4, svt_aom_dc_top_predictor_8x4_c, svt_aom_dc_top_predictor_8x4_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_8x8, svt_aom_dc_top_predictor_8x8_c, svt_aom_dc_top_predictor_8x8_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_8x16, svt_aom_dc_top_predictor_8x16_c, svt_aom_dc_top_predictor_8x16_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_8x32, svt_aom_dc_top_predictor_8x32_c, svt_aom_dc_top_predictor_8x32_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_16x4, svt_aom_dc_top_predictor_16x4_c, svt_aom_dc_top_predictor_16x4_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_16x8, svt_aom_dc_top_predictor_16x8_c, svt_aom_dc_top_predictor_16x8_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_16x16, svt_aom_dc_top_predictor_16x16_c, svt_aom_dc_top_predictor_16x16_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_16x32, svt_aom_dc_top_predictor_16x32_c, svt_aom_dc_top_predictor_16x32_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_16x64, svt_aom_dc_top_predictor_16x64_c, svt_aom_dc_top_predictor_16x64_sse2);
    SET_SSE2(svt_aom_dc_top_predictor_32x8, svt_aom_dc_top_predictor_32x8_c, svt_aom_dc_top_predictor_32x8_sse2);
    SET_AVX2(svt_aom_dc_top_predictor_32x16, svt_aom_dc_top_predictor_32x16_c, svt_aom_dc_top_predictor_32x16_avx2);
    SET_AVX2(svt_aom_dc_top_predictor_32x32, svt_aom_dc_top_predictor_32x32_c, svt_aom_dc_top_predictor_32x32_avx2);
    SET_AVX2(svt_aom_dc_top_predictor_32x64, svt_aom_dc_top_predictor_32x64_c, svt_aom_dc_top_predictor_32x64_avx2);
    SET_AVX2(svt_aom_dc_top_predictor_64x16, svt_aom_dc_top_predictor_64x16_c, svt_aom_dc_top_predictor_64x16_avx2);
    SET_AVX2(svt_aom_dc_top_predictor_64x32, svt_aom_dc_top_predictor_64x32_c, svt_aom_dc_top_predictor_64x32_avx2);
    SET_AVX2(svt_aom_dc_top_predictor_64x64, svt_aom_dc_top_predictor_64x64_c, svt_aom_dc_top_predictor_64x64_avx2);

    SET_SSE2(svt_aom_dc_left_predictor_4x4, svt_aom_dc_left_predictor_4x4_c, svt_aom_dc_left_predictor_4x4_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_4x8, svt_aom_dc_left_predictor_4x8_c, svt_aom_dc_left_predictor_4x8_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_4x16, svt_aom_dc_left_predictor_4x16_c, svt_aom_dc_left_predictor_4x16_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_8x4, svt_aom_dc_left_predictor_8x4_c, svt_aom_dc_left_predictor_8x4_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_8x8, svt_aom_dc_left_predictor_8x8_c, svt_aom_dc_left_predictor_8x8_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_8x16, svt_aom_dc_left_predictor_8x16_c, svt_aom_dc_left_predictor_8x16_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_8x32, svt_aom_dc_left_predictor_8x32_c, svt_aom_dc_left_predictor_8x32_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_16x4, svt_aom_dc_left_predictor_16x4_c, svt_aom_dc_left_predictor_16x4_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_16x8, svt_aom_dc_left_predictor_16x8_c, svt_aom_dc_left_predictor_16x8_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_16x16, svt_aom_dc_left_predictor_16x16_c, svt_aom_dc_left_predictor_16x16_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_16x32, svt_aom_dc_left_predictor_16x32_c, svt_aom_dc_left_predictor_16x32_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_16x64, svt_aom_dc_left_predictor_16x64_c, svt_aom_dc_left_predictor_16x64_sse2);
    SET_SSE2(svt_aom_dc_left_predictor_32x8, svt_aom_dc_left_predictor_32x8_c, svt_aom_dc_left_predictor_32x8_sse2);
    SET_AVX2(svt_aom_dc_left_predictor_32x16, svt_aom_dc_left_predictor_32x16_c, svt_aom_dc_left_predictor_32x16_avx2);
    SET_AVX2(svt_aom_dc_left_predictor_32x32, svt_aom_dc_left_predictor_32x32_c, svt_aom_dc_left_predictor_32x32_avx2);
    SET_AVX2(svt_aom_dc_left_predictor_32x64, svt_aom_dc_left_predictor_32x64_c, svt_aom_dc_left_predictor_32x64_avx2);
    SET_AVX2(svt_aom_dc_left_predictor_64x16, svt_aom_dc_left_predictor_64x16_c, svt_aom_dc_left_predictor_64x16_avx2);
    SET_AVX2(svt_aom_dc_left_predictor_64x32, svt_aom_dc_left_predictor_64x32_c, svt_aom_dc_left_predictor_64x32_avx2);
    SET_AVX2(svt_aom_dc_left_predictor_64x64, svt_aom_dc_left_predictor_64x64_c, svt_aom_dc_left_predictor_64x64_avx2);

    SET_SSE2(svt_aom_dc_128_predictor_4x4, svt_aom_dc_128_predictor_4x4_c, svt_aom_dc_128_predictor_4x4_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_4x8, svt_aom_dc_128_predictor_4x8_c, svt_aom_dc_128_predictor_4x8_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_4x16, svt_aom_dc_128_predictor_4x16_c, svt_aom_dc_128_predictor_4x16_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_8x4, svt_aom_dc_128_predictor_8x4_c, svt_aom_dc_128_predictor_8x4_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_8x8, svt_aom_dc_128_predictor_8x8_c, svt_aom_dc_128_predictor_8x8_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_8x16, svt_aom_dc_128_predictor_8x16_c, svt_aom_dc_128_predictor_8x16_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_8x32, svt_aom_dc_128_predictor_8x32_c, svt_aom_dc_128_predictor_8x32_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_16x4, svt_aom_dc_128_predictor_16x4_c, svt_aom_dc_128_predictor_16x4_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_16x8, svt_aom_dc_128_predictor_16x8_c, svt_aom_dc_128_predictor_16x8_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_16x16, svt_aom_dc_128_predictor_16x16_c, svt_aom_dc_128_predictor_16x16_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_16x32, svt_aom_dc_128_predictor_16x32_c, svt_aom_dc_128_predictor_16x32_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_16x64, svt_aom_dc_128_predictor_16x64_c, svt_aom_dc_128_predictor_16x64_sse2);
    SET_SSE2(svt_aom_dc_128_predictor_32x8, svt_aom_dc_128_predictor_32x8_c, svt_aom_dc_128_predictor_32x8_sse2);
    SET_AVX2(svt_aom_dc_128_predictor_32x16, svt_aom_dc_128_predictor_32x16_c, svt_aom_dc_128_predictor_32x16_avx2);
    SET_AVX2(svt_aom_dc_128_predictor_32x32, svt_aom_dc_128_predictor_32x32_c, svt_aom_dc_128_predictor_32x32_avx2);
    SET_AVX2(svt_aom_dc_128_predictor_32x64, svt_aom_dc_128_predictor_32x64_c, svt_aom_dc_128_predictor_32x64_avx2);
    SET_AVX2(svt_aom_dc_128_predictor_64x16, svt_aom_dc_128_predictor_64x16_c, svt_aom_dc_128_predictor_64x16_avx2);
    SET_AVX2(svt_aom_dc_128_predictor_64x32, svt_aom_dc_128_predictor_64x32_c, svt_aom_dc_128_predictor_64x32_avx2);
    SET_AVX2(svt_aom_dc_128_predictor_64x64, svt_aom_dc_128_predictor_64x64_c, svt_aom_dc_128_predictor_64x64_avx2);

    SET_SSSE3(svt_aom_smooth_h_predictor_4x4, svt_aom_smooth_h_predictor_4x4_c, svt_aom_smooth_h_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_4x8, svt_aom_smooth_h_predictor_4x8_c, svt_aom_smooth_h_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_4x16, svt_aom_smooth_h_predictor_4x16_c, svt_aom_smooth_h_predictor_4x16_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_8x4, svt_aom_smooth_h_predictor_8x4_c, svt_aom_smooth_h_predictor_8x4_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_8x8, svt_aom_smooth_h_predictor_8x8_c, svt_aom_smooth_h_predictor_8x8_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_8x16, svt_aom_smooth_h_predictor_8x16_c, svt_aom_smooth_h_predictor_8x16_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_8x32, svt_aom_smooth_h_predictor_8x32_c, svt_aom_smooth_h_predictor_8x32_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_16x4, svt_aom_smooth_h_predictor_16x4_c, svt_aom_smooth_h_predictor_16x4_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_16x8, svt_aom_smooth_h_predictor_16x8_c, svt_aom_smooth_h_predictor_16x8_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_16x16, svt_aom_smooth_h_predictor_16x16_c, svt_aom_smooth_h_predictor_16x16_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_16x32, svt_aom_smooth_h_predictor_16x32_c, svt_aom_smooth_h_predictor_16x32_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_16x64, svt_aom_smooth_h_predictor_16x64_c, svt_aom_smooth_h_predictor_16x64_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_32x8, svt_aom_smooth_h_predictor_32x8_c, svt_aom_smooth_h_predictor_32x8_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_32x16, svt_aom_smooth_h_predictor_32x16_c, svt_aom_smooth_h_predictor_32x16_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_32x32, svt_aom_smooth_h_predictor_32x32_c, svt_aom_smooth_h_predictor_32x32_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_32x64, svt_aom_smooth_h_predictor_32x64_c, svt_aom_smooth_h_predictor_32x64_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_64x16, svt_aom_smooth_h_predictor_64x16_c, svt_aom_smooth_h_predictor_64x16_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_64x32, svt_aom_smooth_h_predictor_64x32_c, svt_aom_smooth_h_predictor_64x32_ssse3);
    SET_SSSE3(svt_aom_smooth_h_predictor_64x64, svt_aom_smooth_h_predictor_64x64_c, svt_aom_smooth_h_predictor_64x64_ssse3);

    SET_SSSE3(svt_aom_smooth_v_predictor_4x4, svt_aom_smooth_v_predictor_4x4_c, svt_aom_smooth_v_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_4x8, svt_aom_smooth_v_predictor_4x8_c, svt_aom_smooth_v_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_4x16, svt_aom_smooth_v_predictor_4x16_c, svt_aom_smooth_v_predictor_4x16_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_8x4, svt_aom_smooth_v_predictor_8x4_c, svt_aom_smooth_v_predictor_8x4_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_8x8, svt_aom_smooth_v_predictor_8x8_c, svt_aom_smooth_v_predictor_8x8_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_8x16, svt_aom_smooth_v_predictor_8x16_c, svt_aom_smooth_v_predictor_8x16_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_8x32, svt_aom_smooth_v_predictor_8x32_c, svt_aom_smooth_v_predictor_8x32_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_16x4, svt_aom_smooth_v_predictor_16x4_c, svt_aom_smooth_v_predictor_16x4_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_16x8, svt_aom_smooth_v_predictor_16x8_c, svt_aom_smooth_v_predictor_16x8_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_16x16, svt_aom_smooth_v_predictor_16x16_c, svt_aom_smooth_v_predictor_16x16_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_16x32, svt_aom_smooth_v_predictor_16x32_c, svt_aom_smooth_v_predictor_16x32_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_16x64, svt_aom_smooth_v_predictor_16x64_c, svt_aom_smooth_v_predictor_16x64_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_32x8, svt_aom_smooth_v_predictor_32x8_c, svt_aom_smooth_v_predictor_32x8_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_32x16, svt_aom_smooth_v_predictor_32x16_c, svt_aom_smooth_v_predictor_32x16_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_32x32, svt_aom_smooth_v_predictor_32x32_c, svt_aom_smooth_v_predictor_32x32_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_32x64, svt_aom_smooth_v_predictor_32x64_c, svt_aom_smooth_v_predictor_32x64_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_64x16, svt_aom_smooth_v_predictor_64x16_c, svt_aom_smooth_v_predictor_64x16_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_64x32, svt_aom_smooth_v_predictor_64x32_c, svt_aom_smooth_v_predictor_64x32_ssse3);
    SET_SSSE3(svt_aom_smooth_v_predictor_64x64, svt_aom_smooth_v_predictor_64x64_c, svt_aom_smooth_v_predictor_64x64_ssse3);

    SET_SSSE3(svt_aom_smooth_predictor_4x4, svt_aom_smooth_predictor_4x4_c, svt_aom_smooth_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_4x8, svt_aom_smooth_predictor_4x8_c, svt_aom_smooth_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_4x16, svt_aom_smooth_predictor_4x16_c, svt_aom_smooth_predictor_4x16_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_8x4, svt_aom_smooth_predictor_8x4_c, svt_aom_smooth_predictor_8x4_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_8x8, svt_aom_smooth_predictor_8x8_c, svt_aom_smooth_predictor_8x8_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_8x16, svt_aom_smooth_predictor_8x16_c, svt_aom_smooth_predictor_8x16_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_8x32, svt_aom_smooth_predictor_8x32_c, svt_aom_smooth_predictor_8x32_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_16x4, svt_aom_smooth_predictor_16x4_c, svt_aom_smooth_predictor_16x4_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_16x8, svt_aom_smooth_predictor_16x8_c, svt_aom_smooth_predictor_16x8_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_16x16, svt_aom_smooth_predictor_16x16_c, svt_aom_smooth_predictor_16x16_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_16x32, svt_aom_smooth_predictor_16x32_c, svt_aom_smooth_predictor_16x32_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_16x64, svt_aom_smooth_predictor_16x64_c, svt_aom_smooth_predictor_16x64_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_32x8, svt_aom_smooth_predictor_32x8_c, svt_aom_smooth_predictor_32x8_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_32x16, svt_aom_smooth_predictor_32x16_c, svt_aom_smooth_predictor_32x16_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_32x32, svt_aom_smooth_predictor_32x32_c, svt_aom_smooth_predictor_32x32_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_32x64, svt_aom_smooth_predictor_32x64_c, svt_aom_smooth_predictor_32x64_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_64x16, svt_aom_smooth_predictor_64x16_c, svt_aom_smooth_predictor_64x16_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_64x32, svt_aom_smooth_predictor_64x32_c, svt_aom_smooth_predictor_64x32_ssse3);
    SET_SSSE3(svt_aom_smooth_predictor_64x64, svt_aom_smooth_predictor_64x64_c, svt_aom_smooth_predictor_64x64_ssse3);

    SET_SSE2(svt_aom_v_predictor_4x4, svt_aom_v_predictor_4x4_c, svt_aom_v_predictor_4x4_sse2);
    SET_SSE2(svt_aom_v_predictor_4x8, svt_aom_v_predictor_4x8_c, svt_aom_v_predictor_4x8_sse2);
    SET_SSE2(svt_aom_v_predictor_4x16, svt_aom_v_predictor_4x16_c, svt_aom_v_predictor_4x16_sse2);
    SET_SSE2(svt_aom_v_predictor_8x4, svt_aom_v_predictor_8x4_c, svt_aom_v_predictor_8x4_sse2);
    SET_SSE2(svt_aom_v_predictor_8x8, svt_aom_v_predictor_8x8_c, svt_aom_v_predictor_8x8_sse2);
    SET_SSE2(svt_aom_v_predictor_8x16, svt_aom_v_predictor_8x16_c, svt_aom_v_predictor_8x16_sse2);
    SET_SSE2(svt_aom_v_predictor_8x32, svt_aom_v_predictor_8x32_c, svt_aom_v_predictor_8x32_sse2);
    SET_SSE2(svt_aom_v_predictor_16x4, svt_aom_v_predictor_16x4_c, svt_aom_v_predictor_16x4_sse2);
    SET_SSE2(svt_aom_v_predictor_16x8, svt_aom_v_predictor_16x8_c, svt_aom_v_predictor_16x8_sse2);
    SET_SSE2(svt_aom_v_predictor_16x16, svt_aom_v_predictor_16x16_c, svt_aom_v_predictor_16x16_sse2);
    SET_SSE2(svt_aom_v_predictor_16x32, svt_aom_v_predictor_16x32_c, svt_aom_v_predictor_16x32_sse2);
    SET_SSE2(svt_aom_v_predictor_16x64, svt_aom_v_predictor_16x64_c, svt_aom_v_predictor_16x64_sse2);
    SET_SSE2(svt_aom_v_predictor_32x8, svt_aom_v_predictor_32x8_c, svt_aom_v_predictor_32x8_sse2);
    SET_AVX2(svt_aom_v_predictor_32x16, svt_aom_v_predictor_32x16_c, svt_aom_v_predictor_32x16_avx2);
    SET_AVX2(svt_aom_v_predictor_32x32, svt_aom_v_predictor_32x32_c, svt_aom_v_predictor_32x32_avx2);
    SET_AVX2(svt_aom_v_predictor_32x64, svt_aom_v_predictor_32x64_c, svt_aom_v_predictor_32x64_avx2);
    SET_AVX2(svt_aom_v_predictor_64x16, svt_aom_v_predictor_64x16_c, svt_aom_v_predictor_64x16_avx2);
    SET_AVX2(svt_aom_v_predictor_64x32, svt_aom_v_predictor_64x32_c, svt_aom_v_predictor_64x32_avx2);
    SET_AVX2(svt_aom_v_predictor_64x64, svt_aom_v_predictor_64x64_c, svt_aom_v_predictor_64x64_avx2);

    SET_SSE2(svt_aom_h_predictor_4x4, svt_aom_h_predictor_4x4_c, svt_aom_h_predictor_4x4_sse2);
    SET_SSE2(svt_aom_h_predictor_4x8, svt_aom_h_predictor_4x8_c, svt_aom_h_predictor_4x8_sse2);
    SET_SSE2(svt_aom_h_predictor_4x16, svt_aom_h_predictor_4x16_c, svt_aom_h_predictor_4x16_sse2);
    SET_SSE2(svt_aom_h_predictor_8x4, svt_aom_h_predictor_8x4_c, svt_aom_h_predictor_8x4_sse2);
    SET_SSE2(svt_aom_h_predictor_8x8, svt_aom_h_predictor_8x8_c, svt_aom_h_predictor_8x8_sse2);
    SET_SSE2(svt_aom_h_predictor_8x16, svt_aom_h_predictor_8x16_c, svt_aom_h_predictor_8x16_sse2);
    SET_SSE2(svt_aom_h_predictor_8x32, svt_aom_h_predictor_8x32_c, svt_aom_h_predictor_8x32_sse2);
    SET_SSE2(svt_aom_h_predictor_16x4, svt_aom_h_predictor_16x4_c, svt_aom_h_predictor_16x4_sse2);
    SET_SSE2(svt_aom_h_predictor_16x8, svt_aom_h_predictor_16x8_c, svt_aom_h_predictor_16x8_sse2);
    SET_SSE2(svt_aom_h_predictor_16x16, svt_aom_h_predictor_16x16_c, svt_aom_h_predictor_16x16_sse2);
    SET_SSE2(svt_aom_h_predictor_16x32, svt_aom_h_predictor_16x32_c, svt_aom_h_predictor_16x32_sse2);
    SET_SSE2(svt_aom_h_predictor_16x64, svt_aom_h_predictor_16x64_c, svt_aom_h_predictor_16x64_sse2);
    SET_SSE2(svt_aom_h_predictor_32x8, svt_aom_h_predictor_32x8_c, svt_aom_h_predictor_32x8_sse2);
    SET_SSE2(svt_aom_h_predictor_32x16, svt_aom_h_predictor_32x16_c, svt_aom_h_predictor_32x16_sse2);
    SET_AVX2(svt_aom_h_predictor_32x32, svt_aom_h_predictor_32x32_c, svt_aom_h_predictor_32x32_avx2);
    SET_SSE2(svt_aom_h_predictor_32x64, svt_aom_h_predictor_32x64_c, svt_aom_h_predictor_32x64_sse2);
    SET_SSE2(svt_aom_h_predictor_64x16, svt_aom_h_predictor_64x16_c, svt_aom_h_predictor_64x16_sse2);
    SET_SSE2(svt_aom_h_predictor_64x32, svt_aom_h_predictor_64x32_c, svt_aom_h_predictor_64x32_sse2);
    SET_SSE2(svt_aom_h_predictor_64x64, svt_aom_h_predictor_64x64_c, svt_aom_h_predictor_64x64_sse2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE41_AVX2(svt_av2_highbd_warp_affine, svt_av2_highbd_warp_affine_c, svt_av2_highbd_warp_affine_sse4_1, svt_av2_highbd_warp_affine_avx2);
#endif
    SET_SSE41_AVX2(svt_av2_warp_affine, svt_av2_warp_affine_c, svt_av2_warp_affine_sse4_1, svt_av2_warp_affine_avx2);

    SET_SSE41_AVX2(av2_highbd_warp_affine, av2_highbd_warp_affine_c, av2_highbd_warp_affine_sse4_1, av2_highbd_warp_affine_avx2);
    SET_SSE41(av2_ext_highbd_warp_affine, av2_ext_highbd_warp_affine_c, av2_ext_highbd_warp_affine_sse4_1);

    // AV2 generic deblocking filter, ported from AVM.
    SET_SSE41(avm_highbd_lpf_horizontal_generic, avm_highbd_lpf_horizontal_generic_c, avm_highbd_lpf_horizontal_generic_sse4_1);
    SET_SSE41(avm_highbd_lpf_vertical_generic, avm_highbd_lpf_vertical_generic_c, avm_highbd_lpf_vertical_generic_sse4_1);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    // svt_aom_highbd_v_predictor
    SET_SSE2(svt_aom_highbd_v_predictor_4x4, svt_aom_highbd_v_predictor_4x4_c, svt_aom_highbd_v_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_4x8, svt_aom_highbd_v_predictor_4x8_c, svt_aom_highbd_v_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_4x16, svt_aom_highbd_v_predictor_4x16_c, svt_aom_highbd_v_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_8x4, svt_aom_highbd_v_predictor_8x4_c, svt_aom_highbd_v_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_8x8, svt_aom_highbd_v_predictor_8x8_c, svt_aom_highbd_v_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_8x16, svt_aom_highbd_v_predictor_8x16_c, svt_aom_highbd_v_predictor_8x16_sse2);
    SET_SSE2(svt_aom_highbd_v_predictor_8x32, svt_aom_highbd_v_predictor_8x32_c, svt_aom_highbd_v_predictor_8x32_sse2);
    SET_AVX2(svt_aom_highbd_v_predictor_16x4, svt_aom_highbd_v_predictor_16x4_c, svt_aom_highbd_v_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_v_predictor_16x8, svt_aom_highbd_v_predictor_16x8_c, svt_aom_highbd_v_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_v_predictor_16x16, svt_aom_highbd_v_predictor_16x16_c, svt_aom_highbd_v_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_v_predictor_16x32, svt_aom_highbd_v_predictor_16x32_c, svt_aom_highbd_v_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_v_predictor_16x64, svt_aom_highbd_v_predictor_16x64_c, svt_aom_highbd_v_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_32x8, svt_aom_highbd_v_predictor_32x8_c, svt_aom_highbd_v_predictor_32x8_avx2, aom_highbd_v_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_32x16, svt_aom_highbd_v_predictor_32x16_c, svt_aom_highbd_v_predictor_32x16_avx2, aom_highbd_v_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_32x32, svt_aom_highbd_v_predictor_32x32_c, svt_aom_highbd_v_predictor_32x32_avx2, aom_highbd_v_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_32x64, svt_aom_highbd_v_predictor_32x64_c, svt_aom_highbd_v_predictor_32x64_avx2, aom_highbd_v_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_64x16, svt_aom_highbd_v_predictor_64x16_c, svt_aom_highbd_v_predictor_64x16_avx2, aom_highbd_v_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_64x32, svt_aom_highbd_v_predictor_64x32_c, svt_aom_highbd_v_predictor_64x32_avx2, aom_highbd_v_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_v_predictor_64x64, svt_aom_highbd_v_predictor_64x64_c, svt_aom_highbd_v_predictor_64x64_avx2, aom_highbd_v_predictor_64x64_avx512);

    //aom_highbd_smooth_predictor
    SET_SSSE3(svt_aom_highbd_smooth_predictor_4x4, svt_aom_highbd_smooth_predictor_4x4_c, svt_aom_highbd_smooth_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_predictor_4x8, svt_aom_highbd_smooth_predictor_4x8_c, svt_aom_highbd_smooth_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_predictor_4x16, svt_aom_highbd_smooth_predictor_4x16_c, svt_aom_highbd_smooth_predictor_4x16_ssse3);
    SET_AVX2(svt_aom_highbd_smooth_predictor_8x4, svt_aom_highbd_smooth_predictor_8x4_c, svt_aom_highbd_smooth_predictor_8x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_8x8, svt_aom_highbd_smooth_predictor_8x8_c, svt_aom_highbd_smooth_predictor_8x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_8x16, svt_aom_highbd_smooth_predictor_8x16_c, svt_aom_highbd_smooth_predictor_8x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_8x32, svt_aom_highbd_smooth_predictor_8x32_c, svt_aom_highbd_smooth_predictor_8x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_16x4, svt_aom_highbd_smooth_predictor_16x4_c, svt_aom_highbd_smooth_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_16x8, svt_aom_highbd_smooth_predictor_16x8_c, svt_aom_highbd_smooth_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_16x16, svt_aom_highbd_smooth_predictor_16x16_c, svt_aom_highbd_smooth_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_16x32, svt_aom_highbd_smooth_predictor_16x32_c, svt_aom_highbd_smooth_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_predictor_16x64, svt_aom_highbd_smooth_predictor_16x64_c, svt_aom_highbd_smooth_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_32x8, svt_aom_highbd_smooth_predictor_32x8_c, svt_aom_highbd_smooth_predictor_32x8_avx2, aom_highbd_smooth_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_32x16, svt_aom_highbd_smooth_predictor_32x16_c, svt_aom_highbd_smooth_predictor_32x16_avx2, aom_highbd_smooth_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_32x32, svt_aom_highbd_smooth_predictor_32x32_c, svt_aom_highbd_smooth_predictor_32x32_avx2, aom_highbd_smooth_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_32x64, svt_aom_highbd_smooth_predictor_32x64_c, svt_aom_highbd_smooth_predictor_32x64_avx2, aom_highbd_smooth_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_64x16, svt_aom_highbd_smooth_predictor_64x16_c, svt_aom_highbd_smooth_predictor_64x16_avx2, aom_highbd_smooth_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_64x32, svt_aom_highbd_smooth_predictor_64x32_c, svt_aom_highbd_smooth_predictor_64x32_avx2, aom_highbd_smooth_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_predictor_64x64, svt_aom_highbd_smooth_predictor_64x64_c, svt_aom_highbd_smooth_predictor_64x64_avx2, aom_highbd_smooth_predictor_64x64_avx512);

    //aom_highbd_smooth_h_predictor
    SET_SSSE3(svt_aom_highbd_smooth_h_predictor_4x4, svt_aom_highbd_smooth_h_predictor_4x4_c, svt_aom_highbd_smooth_h_predictor_4x4_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_h_predictor_4x8, svt_aom_highbd_smooth_h_predictor_4x8_c, svt_aom_highbd_smooth_h_predictor_4x8_ssse3);
    SET_SSSE3(svt_aom_highbd_smooth_h_predictor_4x16, svt_aom_highbd_smooth_h_predictor_4x16_c, svt_aom_highbd_smooth_h_predictor_4x16_ssse3);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_8x4, svt_aom_highbd_smooth_h_predictor_8x4_c, svt_aom_highbd_smooth_h_predictor_8x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_8x8, svt_aom_highbd_smooth_h_predictor_8x8_c, svt_aom_highbd_smooth_h_predictor_8x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_8x16, svt_aom_highbd_smooth_h_predictor_8x16_c, svt_aom_highbd_smooth_h_predictor_8x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_8x32, svt_aom_highbd_smooth_h_predictor_8x32_c, svt_aom_highbd_smooth_h_predictor_8x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_16x4, svt_aom_highbd_smooth_h_predictor_16x4_c, svt_aom_highbd_smooth_h_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_16x8, svt_aom_highbd_smooth_h_predictor_16x8_c, svt_aom_highbd_smooth_h_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_16x16, svt_aom_highbd_smooth_h_predictor_16x16_c, svt_aom_highbd_smooth_h_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_16x32, svt_aom_highbd_smooth_h_predictor_16x32_c, svt_aom_highbd_smooth_h_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_smooth_h_predictor_16x64, svt_aom_highbd_smooth_h_predictor_16x64_c, svt_aom_highbd_smooth_h_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_32x8, svt_aom_highbd_smooth_h_predictor_32x8_c, svt_aom_highbd_smooth_h_predictor_32x8_avx2, aom_highbd_smooth_h_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_32x16, svt_aom_highbd_smooth_h_predictor_32x16_c, svt_aom_highbd_smooth_h_predictor_32x16_avx2, aom_highbd_smooth_h_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_32x32, svt_aom_highbd_smooth_h_predictor_32x32_c, svt_aom_highbd_smooth_h_predictor_32x32_avx2, aom_highbd_smooth_h_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_32x64, svt_aom_highbd_smooth_h_predictor_32x64_c, svt_aom_highbd_smooth_h_predictor_32x64_avx2, aom_highbd_smooth_h_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_64x16, svt_aom_highbd_smooth_h_predictor_64x16_c, svt_aom_highbd_smooth_h_predictor_64x16_avx2, aom_highbd_smooth_h_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_64x32, svt_aom_highbd_smooth_h_predictor_64x32_c, svt_aom_highbd_smooth_h_predictor_64x32_avx2, aom_highbd_smooth_h_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_smooth_h_predictor_64x64, svt_aom_highbd_smooth_h_predictor_64x64_c, svt_aom_highbd_smooth_h_predictor_64x64_avx2, aom_highbd_smooth_h_predictor_64x64_avx512);
#endif

    //avm_highbd_v_predictor
    SET_SSE2(avm_highbd_v_predictor_4x4, avm_highbd_v_predictor_4x4_c, avm_highbd_v_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_v_predictor_8x8, avm_highbd_v_predictor_8x8_c, avm_highbd_v_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_v_predictor_16x16, avm_highbd_v_predictor_16x16_c, avm_highbd_v_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_v_predictor_32x32, avm_highbd_v_predictor_32x32_c, avm_highbd_v_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_v_predictor_4x8, avm_highbd_v_predictor_4x8_c, avm_highbd_v_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_v_predictor_8x4, avm_highbd_v_predictor_8x4_c, avm_highbd_v_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_v_predictor_8x16, avm_highbd_v_predictor_8x16_c, avm_highbd_v_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_v_predictor_16x8, avm_highbd_v_predictor_16x8_c, avm_highbd_v_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_v_predictor_16x32, avm_highbd_v_predictor_16x32_c, avm_highbd_v_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_v_predictor_32x16, avm_highbd_v_predictor_32x16_c, avm_highbd_v_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_v_predictor_64x64, avm_highbd_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x64, avm_highbd_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x32, avm_highbd_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x16, avm_highbd_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x4, avm_highbd_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x32, avm_highbd_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x8, avm_highbd_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x64, avm_highbd_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x16, avm_highbd_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x32, avm_highbd_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x4, avm_highbd_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x64, avm_highbd_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x8, avm_highbd_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x64, avm_highbd_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x4, avm_highbd_v_predictor_64x4_c);
    //avm_highbd_h_predictor
    SET_SSE2(avm_highbd_h_predictor_4x4, avm_highbd_h_predictor_4x4_c, avm_highbd_h_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_h_predictor_8x8, avm_highbd_h_predictor_8x8_c, avm_highbd_h_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_h_predictor_16x16, avm_highbd_h_predictor_16x16_c, avm_highbd_h_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_h_predictor_32x32, avm_highbd_h_predictor_32x32_c, avm_highbd_h_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_h_predictor_4x8, avm_highbd_h_predictor_4x8_c, avm_highbd_h_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_h_predictor_8x4, avm_highbd_h_predictor_8x4_c, avm_highbd_h_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_h_predictor_8x16, avm_highbd_h_predictor_8x16_c, avm_highbd_h_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_h_predictor_16x8, avm_highbd_h_predictor_16x8_c, avm_highbd_h_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_h_predictor_16x32, avm_highbd_h_predictor_16x32_c, avm_highbd_h_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_h_predictor_32x16, avm_highbd_h_predictor_32x16_c, avm_highbd_h_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_h_predictor_64x64, avm_highbd_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x64, avm_highbd_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x32, avm_highbd_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x16, avm_highbd_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x4, avm_highbd_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x32, avm_highbd_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x8, avm_highbd_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x64, avm_highbd_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x16, avm_highbd_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x32, avm_highbd_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x4, avm_highbd_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x64, avm_highbd_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x8, avm_highbd_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x64, avm_highbd_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x4, avm_highbd_h_predictor_64x4_c);
    //avm_highbd_paeth_predictor
    SET_ONLY_C(avm_highbd_paeth_predictor_4x4, avm_highbd_paeth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x8, avm_highbd_paeth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x16, avm_highbd_paeth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x32, avm_highbd_paeth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x64, avm_highbd_paeth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x8, avm_highbd_paeth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x4, avm_highbd_paeth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x16, avm_highbd_paeth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x8, avm_highbd_paeth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x32, avm_highbd_paeth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x16, avm_highbd_paeth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x64, avm_highbd_paeth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x32, avm_highbd_paeth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x16, avm_highbd_paeth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x4, avm_highbd_paeth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x32, avm_highbd_paeth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x8, avm_highbd_paeth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x64, avm_highbd_paeth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x16, avm_highbd_paeth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x32, avm_highbd_paeth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x4, avm_highbd_paeth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x64, avm_highbd_paeth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x8, avm_highbd_paeth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x64, avm_highbd_paeth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x4, avm_highbd_paeth_predictor_64x4_c);
    //avm_highbd_smooth_predictor
    SET_ONLY_C(avm_highbd_smooth_predictor_4x4, avm_highbd_smooth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x8, avm_highbd_smooth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x16, avm_highbd_smooth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x32, avm_highbd_smooth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x64, avm_highbd_smooth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x8, avm_highbd_smooth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x4, avm_highbd_smooth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x16, avm_highbd_smooth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x8, avm_highbd_smooth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x32, avm_highbd_smooth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x16, avm_highbd_smooth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x64, avm_highbd_smooth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x32, avm_highbd_smooth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x16, avm_highbd_smooth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x4, avm_highbd_smooth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x32, avm_highbd_smooth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x8, avm_highbd_smooth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x64, avm_highbd_smooth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x16, avm_highbd_smooth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x32, avm_highbd_smooth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x4, avm_highbd_smooth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x64, avm_highbd_smooth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x8, avm_highbd_smooth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x64, avm_highbd_smooth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x4, avm_highbd_smooth_predictor_64x4_c);
    //avm_highbd_smooth_v_predictor
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x4, avm_highbd_smooth_v_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x8, avm_highbd_smooth_v_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x16, avm_highbd_smooth_v_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x32, avm_highbd_smooth_v_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x64, avm_highbd_smooth_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x8, avm_highbd_smooth_v_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x4, avm_highbd_smooth_v_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x16, avm_highbd_smooth_v_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x8, avm_highbd_smooth_v_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x32, avm_highbd_smooth_v_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x16, avm_highbd_smooth_v_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x64, avm_highbd_smooth_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x32, avm_highbd_smooth_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x16, avm_highbd_smooth_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x4, avm_highbd_smooth_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x32, avm_highbd_smooth_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x8, avm_highbd_smooth_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x64, avm_highbd_smooth_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x16, avm_highbd_smooth_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x32, avm_highbd_smooth_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x4, avm_highbd_smooth_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x64, avm_highbd_smooth_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x8, avm_highbd_smooth_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x64, avm_highbd_smooth_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x4, avm_highbd_smooth_v_predictor_64x4_c);
    //avm_highbd_smooth_h_predictor
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x4, avm_highbd_smooth_h_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x8, avm_highbd_smooth_h_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x16, avm_highbd_smooth_h_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x32, avm_highbd_smooth_h_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x64, avm_highbd_smooth_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x8, avm_highbd_smooth_h_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x4, avm_highbd_smooth_h_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x16, avm_highbd_smooth_h_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x8, avm_highbd_smooth_h_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x32, avm_highbd_smooth_h_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x16, avm_highbd_smooth_h_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x64, avm_highbd_smooth_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x32, avm_highbd_smooth_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x16, avm_highbd_smooth_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x4, avm_highbd_smooth_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x32, avm_highbd_smooth_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x8, avm_highbd_smooth_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x64, avm_highbd_smooth_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x16, avm_highbd_smooth_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x32, avm_highbd_smooth_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x4, avm_highbd_smooth_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x64, avm_highbd_smooth_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x8, avm_highbd_smooth_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x64, avm_highbd_smooth_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x4, avm_highbd_smooth_h_predictor_64x4_c);
    //avm_highbd_dc_128_predictor
    SET_SSE2(avm_highbd_dc_128_predictor_4x4, avm_highbd_dc_128_predictor_4x4_c, avm_highbd_dc_128_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_8x8, avm_highbd_dc_128_predictor_8x8_c, avm_highbd_dc_128_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_16x16, avm_highbd_dc_128_predictor_16x16_c, avm_highbd_dc_128_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_32x32, avm_highbd_dc_128_predictor_32x32_c, avm_highbd_dc_128_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_4x8, avm_highbd_dc_128_predictor_4x8_c, avm_highbd_dc_128_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_8x4, avm_highbd_dc_128_predictor_8x4_c, avm_highbd_dc_128_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_8x16, avm_highbd_dc_128_predictor_8x16_c, avm_highbd_dc_128_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_16x8, avm_highbd_dc_128_predictor_16x8_c, avm_highbd_dc_128_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_16x32, avm_highbd_dc_128_predictor_16x32_c, avm_highbd_dc_128_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_dc_128_predictor_32x16, avm_highbd_dc_128_predictor_32x16_c, avm_highbd_dc_128_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x64, avm_highbd_dc_128_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x64, avm_highbd_dc_128_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x32, avm_highbd_dc_128_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x16, avm_highbd_dc_128_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x4, avm_highbd_dc_128_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x32, avm_highbd_dc_128_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x8, avm_highbd_dc_128_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x64, avm_highbd_dc_128_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x16, avm_highbd_dc_128_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x32, avm_highbd_dc_128_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x4, avm_highbd_dc_128_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x64, avm_highbd_dc_128_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x8, avm_highbd_dc_128_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x64, avm_highbd_dc_128_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x4, avm_highbd_dc_128_predictor_64x4_c);
    //avm_highbd_dc_left_predictor
    SET_SSE2(avm_highbd_dc_left_predictor_4x4, avm_highbd_dc_left_predictor_4x4_c, avm_highbd_dc_left_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_8x8, avm_highbd_dc_left_predictor_8x8_c, avm_highbd_dc_left_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_16x16, avm_highbd_dc_left_predictor_16x16_c, avm_highbd_dc_left_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_32x32, avm_highbd_dc_left_predictor_32x32_c, avm_highbd_dc_left_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_4x8, avm_highbd_dc_left_predictor_4x8_c, avm_highbd_dc_left_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_8x4, avm_highbd_dc_left_predictor_8x4_c, avm_highbd_dc_left_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_8x16, avm_highbd_dc_left_predictor_8x16_c, avm_highbd_dc_left_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_16x8, avm_highbd_dc_left_predictor_16x8_c, avm_highbd_dc_left_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_16x32, avm_highbd_dc_left_predictor_16x32_c, avm_highbd_dc_left_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_dc_left_predictor_32x16, avm_highbd_dc_left_predictor_32x16_c, avm_highbd_dc_left_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x64, avm_highbd_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x64, avm_highbd_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x32, avm_highbd_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x16, avm_highbd_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x4, avm_highbd_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x32, avm_highbd_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x8, avm_highbd_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x64, avm_highbd_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x16, avm_highbd_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x32, avm_highbd_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x4, avm_highbd_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x64, avm_highbd_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x8, avm_highbd_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x64, avm_highbd_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x4, avm_highbd_dc_left_predictor_64x4_c);
    //avm_highbd_dc_top_predictor
    SET_SSE2(avm_highbd_dc_top_predictor_4x4, avm_highbd_dc_top_predictor_4x4_c, avm_highbd_dc_top_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_8x8, avm_highbd_dc_top_predictor_8x8_c, avm_highbd_dc_top_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_16x16, avm_highbd_dc_top_predictor_16x16_c, avm_highbd_dc_top_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_32x32, avm_highbd_dc_top_predictor_32x32_c, avm_highbd_dc_top_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_4x8, avm_highbd_dc_top_predictor_4x8_c, avm_highbd_dc_top_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_8x4, avm_highbd_dc_top_predictor_8x4_c, avm_highbd_dc_top_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_8x16, avm_highbd_dc_top_predictor_8x16_c, avm_highbd_dc_top_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_16x8, avm_highbd_dc_top_predictor_16x8_c, avm_highbd_dc_top_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_16x32, avm_highbd_dc_top_predictor_16x32_c, avm_highbd_dc_top_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_dc_top_predictor_32x16, avm_highbd_dc_top_predictor_32x16_c, avm_highbd_dc_top_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x64, avm_highbd_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x64, avm_highbd_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x32, avm_highbd_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x16, avm_highbd_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x4, avm_highbd_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x32, avm_highbd_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x8, avm_highbd_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x64, avm_highbd_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x16, avm_highbd_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x32, avm_highbd_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x4, avm_highbd_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x64, avm_highbd_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x8, avm_highbd_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x64, avm_highbd_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x4, avm_highbd_dc_top_predictor_64x4_c);
    //avm_highbd_dc_predictor
    SET_SSE2(avm_highbd_dc_predictor_4x4, avm_highbd_dc_predictor_4x4_c, avm_highbd_dc_predictor_4x4_sse2);
    SET_SSE2(avm_highbd_dc_predictor_8x8, avm_highbd_dc_predictor_8x8_c, avm_highbd_dc_predictor_8x8_sse2);
    SET_SSE2(avm_highbd_dc_predictor_16x16, avm_highbd_dc_predictor_16x16_c, avm_highbd_dc_predictor_16x16_sse2);
    SET_SSE2(avm_highbd_dc_predictor_32x32, avm_highbd_dc_predictor_32x32_c, avm_highbd_dc_predictor_32x32_sse2);
    SET_SSE2(avm_highbd_dc_predictor_4x8, avm_highbd_dc_predictor_4x8_c, avm_highbd_dc_predictor_4x8_sse2);
    SET_SSE2(avm_highbd_dc_predictor_8x4, avm_highbd_dc_predictor_8x4_c, avm_highbd_dc_predictor_8x4_sse2);
    SET_SSE2(avm_highbd_dc_predictor_8x16, avm_highbd_dc_predictor_8x16_c, avm_highbd_dc_predictor_8x16_sse2);
    SET_SSE2(avm_highbd_dc_predictor_16x8, avm_highbd_dc_predictor_16x8_c, avm_highbd_dc_predictor_16x8_sse2);
    SET_SSE2(avm_highbd_dc_predictor_16x32, avm_highbd_dc_predictor_16x32_c, avm_highbd_dc_predictor_16x32_sse2);
    SET_SSE2(avm_highbd_dc_predictor_32x16, avm_highbd_dc_predictor_32x16_c, avm_highbd_dc_predictor_32x16_sse2);
    SET_ONLY_C(avm_highbd_dc_predictor_64x64, avm_highbd_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x64, avm_highbd_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x32, avm_highbd_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x16, avm_highbd_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x4, avm_highbd_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x32, avm_highbd_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x8, avm_highbd_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x64, avm_highbd_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x16, avm_highbd_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x32, avm_highbd_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x4, avm_highbd_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x64, avm_highbd_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x8, avm_highbd_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x64, avm_highbd_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x4, avm_highbd_dc_predictor_64x4_c);
    //avm_highbd_ibp_dc_top_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x4, avm_highbd_ibp_dc_top_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x8, avm_highbd_ibp_dc_top_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x16, avm_highbd_ibp_dc_top_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x32, avm_highbd_ibp_dc_top_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x64, avm_highbd_ibp_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x8, avm_highbd_ibp_dc_top_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x4, avm_highbd_ibp_dc_top_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x16, avm_highbd_ibp_dc_top_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x8, avm_highbd_ibp_dc_top_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x32, avm_highbd_ibp_dc_top_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x16, avm_highbd_ibp_dc_top_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x64, avm_highbd_ibp_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x32, avm_highbd_ibp_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x16, avm_highbd_ibp_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x4, avm_highbd_ibp_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x32, avm_highbd_ibp_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x8, avm_highbd_ibp_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x64, avm_highbd_ibp_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x16, avm_highbd_ibp_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x32, avm_highbd_ibp_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x4, avm_highbd_ibp_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x64, avm_highbd_ibp_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x8, avm_highbd_ibp_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x64, avm_highbd_ibp_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x4, avm_highbd_ibp_dc_top_predictor_64x4_c);
    //avm_highbd_ibp_dc_left_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x4, avm_highbd_ibp_dc_left_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x8, avm_highbd_ibp_dc_left_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x16, avm_highbd_ibp_dc_left_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x32, avm_highbd_ibp_dc_left_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x64, avm_highbd_ibp_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x8, avm_highbd_ibp_dc_left_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x4, avm_highbd_ibp_dc_left_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x16, avm_highbd_ibp_dc_left_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x8, avm_highbd_ibp_dc_left_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x32, avm_highbd_ibp_dc_left_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x16, avm_highbd_ibp_dc_left_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x64, avm_highbd_ibp_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x32, avm_highbd_ibp_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x16, avm_highbd_ibp_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x4, avm_highbd_ibp_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x32, avm_highbd_ibp_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x8, avm_highbd_ibp_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x64, avm_highbd_ibp_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x16, avm_highbd_ibp_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x32, avm_highbd_ibp_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x4, avm_highbd_ibp_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x64, avm_highbd_ibp_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x8, avm_highbd_ibp_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x64, avm_highbd_ibp_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x4, avm_highbd_ibp_dc_left_predictor_64x4_c);
    //avm_highbd_ibp_dc_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x4, avm_highbd_ibp_dc_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x8, avm_highbd_ibp_dc_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x16, avm_highbd_ibp_dc_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x32, avm_highbd_ibp_dc_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x64, avm_highbd_ibp_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x8, avm_highbd_ibp_dc_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x4, avm_highbd_ibp_dc_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x16, avm_highbd_ibp_dc_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x8, avm_highbd_ibp_dc_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x32, avm_highbd_ibp_dc_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x16, avm_highbd_ibp_dc_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x64, avm_highbd_ibp_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x32, avm_highbd_ibp_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x16, avm_highbd_ibp_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x4, avm_highbd_ibp_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x32, avm_highbd_ibp_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x8, avm_highbd_ibp_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x64, avm_highbd_ibp_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x16, avm_highbd_ibp_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x32, avm_highbd_ibp_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x4, avm_highbd_ibp_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x64, avm_highbd_ibp_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x8, avm_highbd_ibp_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x64, avm_highbd_ibp_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x4, avm_highbd_ibp_dc_predictor_64x4_c);

    //aom_highbd_dc_128_predictor
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_SSE2(svt_aom_highbd_dc_128_predictor_4x4, svt_aom_highbd_dc_128_predictor_4x4_c, svt_aom_highbd_dc_128_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_4x8, svt_aom_highbd_dc_128_predictor_4x8_c, svt_aom_highbd_dc_128_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_4x16, svt_aom_highbd_dc_128_predictor_4x16_c, svt_aom_highbd_dc_128_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_8x4, svt_aom_highbd_dc_128_predictor_8x4_c, svt_aom_highbd_dc_128_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_8x8, svt_aom_highbd_dc_128_predictor_8x8_c, svt_aom_highbd_dc_128_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_8x16, svt_aom_highbd_dc_128_predictor_8x16_c, svt_aom_highbd_dc_128_predictor_8x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_128_predictor_8x32, svt_aom_highbd_dc_128_predictor_8x32_c, svt_aom_highbd_dc_128_predictor_8x32_sse2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_16x4, svt_aom_highbd_dc_128_predictor_16x4_c, svt_aom_highbd_dc_128_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_16x8, svt_aom_highbd_dc_128_predictor_16x8_c, svt_aom_highbd_dc_128_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_16x16, svt_aom_highbd_dc_128_predictor_16x16_c, svt_aom_highbd_dc_128_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_16x32, svt_aom_highbd_dc_128_predictor_16x32_c, svt_aom_highbd_dc_128_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_16x64, svt_aom_highbd_dc_128_predictor_16x64_c, svt_aom_highbd_dc_128_predictor_16x64_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_32x8, svt_aom_highbd_dc_128_predictor_32x8_c, svt_aom_highbd_dc_128_predictor_32x8_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_32x16, svt_aom_highbd_dc_128_predictor_32x16_c, svt_aom_highbd_dc_128_predictor_32x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_32x32, svt_aom_highbd_dc_128_predictor_32x32_c, svt_aom_highbd_dc_128_predictor_32x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_32x64, svt_aom_highbd_dc_128_predictor_32x64_c, svt_aom_highbd_dc_128_predictor_32x64_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_64x16, svt_aom_highbd_dc_128_predictor_64x16_c, svt_aom_highbd_dc_128_predictor_64x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_64x32, svt_aom_highbd_dc_128_predictor_64x32_c, svt_aom_highbd_dc_128_predictor_64x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_128_predictor_64x64, svt_aom_highbd_dc_128_predictor_64x64_c, svt_aom_highbd_dc_128_predictor_64x64_avx2);

    //aom_highbd_dc_left_predictor
    SET_SSE2(svt_aom_highbd_dc_left_predictor_4x4, svt_aom_highbd_dc_left_predictor_4x4_c, svt_aom_highbd_dc_left_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_4x8, svt_aom_highbd_dc_left_predictor_4x8_c, svt_aom_highbd_dc_left_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_4x16, svt_aom_highbd_dc_left_predictor_4x16_c, svt_aom_highbd_dc_left_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_8x4, svt_aom_highbd_dc_left_predictor_8x4_c, svt_aom_highbd_dc_left_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_8x8, svt_aom_highbd_dc_left_predictor_8x8_c, svt_aom_highbd_dc_left_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_8x16, svt_aom_highbd_dc_left_predictor_8x16_c, svt_aom_highbd_dc_left_predictor_8x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_left_predictor_8x32, svt_aom_highbd_dc_left_predictor_8x32_c, svt_aom_highbd_dc_left_predictor_8x32_sse2);
    SET_AVX2(svt_aom_highbd_dc_left_predictor_16x4, svt_aom_highbd_dc_left_predictor_16x4_c, svt_aom_highbd_dc_left_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_dc_left_predictor_16x8, svt_aom_highbd_dc_left_predictor_16x8_c, svt_aom_highbd_dc_left_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_dc_left_predictor_16x16, svt_aom_highbd_dc_left_predictor_16x16_c, svt_aom_highbd_dc_left_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_left_predictor_16x32, svt_aom_highbd_dc_left_predictor_16x32_c, svt_aom_highbd_dc_left_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_left_predictor_16x64, svt_aom_highbd_dc_left_predictor_16x64_c, svt_aom_highbd_dc_left_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_32x8, svt_aom_highbd_dc_left_predictor_32x8_c, svt_aom_highbd_dc_left_predictor_32x8_avx2, aom_highbd_dc_left_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_32x16, svt_aom_highbd_dc_left_predictor_32x16_c, svt_aom_highbd_dc_left_predictor_32x16_avx2, aom_highbd_dc_left_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_32x32, svt_aom_highbd_dc_left_predictor_32x32_c, svt_aom_highbd_dc_left_predictor_32x32_avx2, aom_highbd_dc_left_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_32x64, svt_aom_highbd_dc_left_predictor_32x64_c, svt_aom_highbd_dc_left_predictor_32x64_avx2, aom_highbd_dc_left_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_64x16, svt_aom_highbd_dc_left_predictor_64x16_c, svt_aom_highbd_dc_left_predictor_64x16_avx2, aom_highbd_dc_left_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_64x32, svt_aom_highbd_dc_left_predictor_64x32_c, svt_aom_highbd_dc_left_predictor_64x32_avx2, aom_highbd_dc_left_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_left_predictor_64x64, svt_aom_highbd_dc_left_predictor_64x64_c, svt_aom_highbd_dc_left_predictor_64x64_avx2, aom_highbd_dc_left_predictor_64x64_avx512);

    SET_SSE2(svt_aom_highbd_dc_predictor_4x4, svt_aom_highbd_dc_predictor_4x4_c, svt_aom_highbd_dc_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_4x8, svt_aom_highbd_dc_predictor_4x8_c, svt_aom_highbd_dc_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_4x16, svt_aom_highbd_dc_predictor_4x16_c, svt_aom_highbd_dc_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_8x4, svt_aom_highbd_dc_predictor_8x4_c, svt_aom_highbd_dc_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_8x8, svt_aom_highbd_dc_predictor_8x8_c, svt_aom_highbd_dc_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_8x16, svt_aom_highbd_dc_predictor_8x16_c, svt_aom_highbd_dc_predictor_8x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_predictor_8x32, svt_aom_highbd_dc_predictor_8x32_c, svt_aom_highbd_dc_predictor_8x32_sse2);
    SET_AVX2(svt_aom_highbd_dc_predictor_16x4, svt_aom_highbd_dc_predictor_16x4_c, svt_aom_highbd_dc_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_dc_predictor_16x8, svt_aom_highbd_dc_predictor_16x8_c, svt_aom_highbd_dc_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_dc_predictor_16x16, svt_aom_highbd_dc_predictor_16x16_c, svt_aom_highbd_dc_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_predictor_16x32, svt_aom_highbd_dc_predictor_16x32_c, svt_aom_highbd_dc_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_predictor_16x64, svt_aom_highbd_dc_predictor_16x64_c, svt_aom_highbd_dc_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_32x8, svt_aom_highbd_dc_predictor_32x8_c, svt_aom_highbd_dc_predictor_32x8_avx2, aom_highbd_dc_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_32x16, svt_aom_highbd_dc_predictor_32x16_c, svt_aom_highbd_dc_predictor_32x16_avx2, aom_highbd_dc_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_32x32, svt_aom_highbd_dc_predictor_32x32_c, svt_aom_highbd_dc_predictor_32x32_avx2, aom_highbd_dc_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_32x64, svt_aom_highbd_dc_predictor_32x64_c, svt_aom_highbd_dc_predictor_32x64_avx2, aom_highbd_dc_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_64x16, svt_aom_highbd_dc_predictor_64x16_c, svt_aom_highbd_dc_predictor_64x16_avx2, aom_highbd_dc_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_64x32, svt_aom_highbd_dc_predictor_64x32_c, svt_aom_highbd_dc_predictor_64x32_avx2, aom_highbd_dc_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_predictor_64x64, svt_aom_highbd_dc_predictor_64x64_c, svt_aom_highbd_dc_predictor_64x64_avx2, aom_highbd_dc_predictor_64x64_avx512);

    //aom_highbd_dc_top_predictor
    SET_SSE2(svt_aom_highbd_dc_top_predictor_4x4, svt_aom_highbd_dc_top_predictor_4x4_c, svt_aom_highbd_dc_top_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_top_predictor_4x8, svt_aom_highbd_dc_top_predictor_4x8_c, svt_aom_highbd_dc_top_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_top_predictor_4x16, svt_aom_highbd_dc_top_predictor_4x16_c, svt_aom_highbd_dc_top_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_dc_top_predictor_8x4, svt_aom_highbd_dc_top_predictor_8x4_c, svt_aom_highbd_dc_top_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_dc_top_predictor_8x8, svt_aom_highbd_dc_top_predictor_8x8_c, svt_aom_highbd_dc_top_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_dc_top_predictor_8x16, svt_aom_highbd_dc_top_predictor_8x16_c, svt_aom_highbd_dc_top_predictor_8x16_sse2);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_8x32, svt_aom_highbd_dc_top_predictor_8x32_c);
    SET_AVX2(svt_aom_highbd_dc_top_predictor_16x4, svt_aom_highbd_dc_top_predictor_16x4_c, svt_aom_highbd_dc_top_predictor_16x4_avx2);
    SET_AVX2(svt_aom_highbd_dc_top_predictor_16x8, svt_aom_highbd_dc_top_predictor_16x8_c, svt_aom_highbd_dc_top_predictor_16x8_avx2);
    SET_AVX2(svt_aom_highbd_dc_top_predictor_16x16, svt_aom_highbd_dc_top_predictor_16x16_c, svt_aom_highbd_dc_top_predictor_16x16_avx2);
    SET_AVX2(svt_aom_highbd_dc_top_predictor_16x32, svt_aom_highbd_dc_top_predictor_16x32_c, svt_aom_highbd_dc_top_predictor_16x32_avx2);
    SET_AVX2(svt_aom_highbd_dc_top_predictor_16x64, svt_aom_highbd_dc_top_predictor_16x64_c, svt_aom_highbd_dc_top_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_32x8, svt_aom_highbd_dc_top_predictor_32x8_c, svt_aom_highbd_dc_top_predictor_32x8_avx2, aom_highbd_dc_top_predictor_32x8_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_32x16, svt_aom_highbd_dc_top_predictor_32x16_c, svt_aom_highbd_dc_top_predictor_32x16_avx2, aom_highbd_dc_top_predictor_32x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_32x32, svt_aom_highbd_dc_top_predictor_32x32_c, svt_aom_highbd_dc_top_predictor_32x32_avx2, aom_highbd_dc_top_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_32x64, svt_aom_highbd_dc_top_predictor_32x64_c, svt_aom_highbd_dc_top_predictor_32x64_avx2, aom_highbd_dc_top_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_64x16, svt_aom_highbd_dc_top_predictor_64x16_c, svt_aom_highbd_dc_top_predictor_64x16_avx2, aom_highbd_dc_top_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_64x32, svt_aom_highbd_dc_top_predictor_64x32_c, svt_aom_highbd_dc_top_predictor_64x32_avx2, aom_highbd_dc_top_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_dc_top_predictor_64x64, svt_aom_highbd_dc_top_predictor_64x64_c, svt_aom_highbd_dc_top_predictor_64x64_avx2, aom_highbd_dc_top_predictor_64x64_avx512);

    // svt_aom_highbd_h_predictor
    SET_SSE2(svt_aom_highbd_h_predictor_4x4, svt_aom_highbd_h_predictor_4x4_c, svt_aom_highbd_h_predictor_4x4_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_4x8, svt_aom_highbd_h_predictor_4x8_c, svt_aom_highbd_h_predictor_4x8_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_4x16, svt_aom_highbd_h_predictor_4x16_c, svt_aom_highbd_h_predictor_4x16_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_8x4, svt_aom_highbd_h_predictor_8x4_c, svt_aom_highbd_h_predictor_8x4_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_8x8, svt_aom_highbd_h_predictor_8x8_c, svt_aom_highbd_h_predictor_8x8_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_8x16, svt_aom_highbd_h_predictor_8x16_c, svt_aom_highbd_h_predictor_8x16_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_8x32, svt_aom_highbd_h_predictor_8x32_c, svt_aom_highbd_h_predictor_8x32_sse2);
    SET_AVX2(svt_aom_highbd_h_predictor_16x4, svt_aom_highbd_h_predictor_16x4_c, svt_aom_highbd_h_predictor_16x4_avx2);
    SET_SSE2(svt_aom_highbd_h_predictor_16x8, svt_aom_highbd_h_predictor_16x8_c, svt_aom_highbd_h_predictor_16x8_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_16x16, svt_aom_highbd_h_predictor_16x16_c, svt_aom_highbd_h_predictor_16x16_sse2);
    SET_SSE2(svt_aom_highbd_h_predictor_16x32, svt_aom_highbd_h_predictor_16x32_c, svt_aom_highbd_h_predictor_16x32_sse2);
    SET_AVX2(svt_aom_highbd_h_predictor_16x64, svt_aom_highbd_h_predictor_16x64_c, svt_aom_highbd_h_predictor_16x64_avx2);
    SET_AVX2_AVX512(svt_aom_highbd_h_predictor_32x8, svt_aom_highbd_h_predictor_32x8_c, svt_aom_highbd_h_predictor_32x8_avx2, aom_highbd_h_predictor_32x8_avx512);
    SET_SSE2_AVX512(svt_aom_highbd_h_predictor_32x16, svt_aom_highbd_h_predictor_32x16_c, svt_aom_highbd_h_predictor_32x16_sse2, aom_highbd_h_predictor_32x16_avx512);
    SET_SSE2_AVX512(svt_aom_highbd_h_predictor_32x32, svt_aom_highbd_h_predictor_32x32_c, svt_aom_highbd_h_predictor_32x32_sse2, aom_highbd_h_predictor_32x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_h_predictor_32x64, svt_aom_highbd_h_predictor_32x64_c, svt_aom_highbd_h_predictor_32x64_avx2, aom_highbd_h_predictor_32x64_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_h_predictor_64x16, svt_aom_highbd_h_predictor_64x16_c, svt_aom_highbd_h_predictor_64x16_avx2, aom_highbd_h_predictor_64x16_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_h_predictor_64x32, svt_aom_highbd_h_predictor_64x32_c, svt_aom_highbd_h_predictor_64x32_avx2, aom_highbd_h_predictor_64x32_avx512);
    SET_AVX2_AVX512(svt_aom_highbd_h_predictor_64x64, svt_aom_highbd_h_predictor_64x64_c, svt_aom_highbd_h_predictor_64x64_avx2, aom_highbd_h_predictor_64x64_avx512);
#endif
    SET_SSE2(svt_log2f, svt_aom_log2f_32, Log2f_ASM);
    SET_ONLY_C(svt_av2_copy_wxh_8bit, svt_av2_copy_wxh_8bit_c);
    SET_ONLY_C(svt_av2_copy_wxh_16bit, svt_av2_copy_wxh_16bit_c);
    SET_SSE2(svt_memcpy, svt_memcpy_c, svt_memcpy_intrin_sse);
    SET_ONLY_C(svt_memset, svt_memset_c);
    SET_AVX2(svt_aom_hadamard_32x32, svt_aom_hadamard_32x32_c, svt_aom_hadamard_32x32_avx2);
    SET_AVX2(svt_aom_hadamard_16x16, svt_aom_hadamard_16x16_c, svt_aom_hadamard_16x16_avx2);
    SET_SSE2(svt_aom_hadamard_8x8, svt_aom_hadamard_8x8_c, svt_aom_hadamard_8x8_sse2);
    SET_SSE2(svt_aom_hadamard_4x4, svt_aom_hadamard_4x4_c, svt_aom_hadamard_4x4_sse2);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_AVX2(svt_aom_highbd_hadamard_8x8, svt_aom_highbd_hadamard_8x8_c, svt_aom_highbd_hadamard_8x8_avx2);
#endif

    // CDEF direction search / filtering -- ported from AVM.
    SET_FUNCTIONS_AVX2(av2_cdef_find_dir, av2_cdef_find_dir_c, 0, 0, av2_cdef_find_dir_sse2, 0, av2_cdef_find_dir_ssse3, av2_cdef_find_dir_sse4_1, 0, 0, av2_cdef_find_dir_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_find_dir_dual, av2_cdef_find_dir_dual_c, 0, 0, av2_cdef_find_dir_dual_sse2, 0, av2_cdef_find_dir_dual_ssse3, av2_cdef_find_dir_dual_sse4_1, 0, 0, av2_cdef_find_dir_dual_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_filter_16_0, av2_cdef_filter_16_0_c, 0, 0, av2_cdef_filter_16_0_sse2, 0, av2_cdef_filter_16_0_ssse3, av2_cdef_filter_16_0_sse4_1, 0, 0, av2_cdef_filter_16_0_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_filter_16_1, av2_cdef_filter_16_1_c, 0, 0, av2_cdef_filter_16_1_sse2, 0, av2_cdef_filter_16_1_ssse3, av2_cdef_filter_16_1_sse4_1, 0, 0, av2_cdef_filter_16_1_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_filter_16_2, av2_cdef_filter_16_2_c, 0, 0, av2_cdef_filter_16_2_sse2, 0, av2_cdef_filter_16_2_ssse3, av2_cdef_filter_16_2_sse4_1, 0, 0, av2_cdef_filter_16_2_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_filter_16_3, av2_cdef_filter_16_3_c, 0, 0, av2_cdef_filter_16_3_sse2, 0, av2_cdef_filter_16_3_ssse3, av2_cdef_filter_16_3_sse4_1, 0, 0, av2_cdef_filter_16_3_avx2, 0);
    SET_FUNCTIONS_AVX2(av2_cdef_copy_rect8_16bit_to_16bit, av2_cdef_copy_rect8_16bit_to_16bit_c, 0, 0, av2_cdef_copy_rect8_16bit_to_16bit_sse2, 0, av2_cdef_copy_rect8_16bit_to_16bit_ssse3, av2_cdef_copy_rect8_16bit_to_16bit_sse4_1, 0, 0, av2_cdef_copy_rect8_16bit_to_16bit_avx2, 0);

    SET_SSSE3_AVX2(av2_cfl_get_luma_subsampling_420_hbd, av2_cfl_get_luma_subsampling_420_hbd_c, av2_cfl_get_luma_subsampling_420_hbd_ssse3, av2_cfl_get_luma_subsampling_420_hbd_avx2);
    SET_AVX2(av2_cfl_get_luma_subsampling_420_hbd_121, av2_cfl_get_luma_subsampling_420_hbd_121_c, av2_cfl_get_luma_subsampling_420_hbd_121_avx2);
    SET_AVX2(av2_cfl_get_luma_subsampling_420_hbd_colocated, av2_cfl_get_luma_subsampling_420_hbd_colocated_c, av2_cfl_get_luma_subsampling_420_hbd_colocated_avx2);
    SET_SSSE3_AVX2(av2_cfl_get_luma_subsampling_422_hbd, av2_cfl_get_luma_subsampling_422_hbd_c, av2_cfl_get_luma_subsampling_422_hbd_ssse3, av2_cfl_get_luma_subsampling_422_hbd_avx2);
    SET_SSSE3_AVX2(av2_cfl_get_luma_subsampling_444_hbd, av2_cfl_get_luma_subsampling_444_hbd_c, av2_cfl_get_luma_subsampling_444_hbd_ssse3, av2_cfl_get_luma_subsampling_444_hbd_avx2);
    SET_SSSE3_AVX2(av2_cfl_get_predict_hbd_fn, av2_cfl_get_predict_hbd_fn_c, av2_cfl_get_predict_hbd_fn_ssse3, av2_cfl_get_predict_hbd_fn_avx2);

    SET_AVX2(av2_mhccp_implicit_fetch_neighbor_luma_420, av2_mhccp_implicit_fetch_neighbor_luma_420_c, av2_mhccp_implicit_fetch_neighbor_luma_420_avx2);
    SET_AVX2(av2_mhccp_implicit_fetch_neighbor_chroma, av2_mhccp_implicit_fetch_neighbor_chroma_c, av2_mhccp_implicit_fetch_neighbor_chroma_avx2);
    SET_AVX2(av2_mhccp_derive_multi_param_hv, av2_mhccp_derive_multi_param_hv_c, av2_mhccp_derive_multi_param_hv_avx2);
    SET_AVX2(mhccp_predict_hv_hbd, mhccp_predict_hv_hbd_c, mhccp_predict_hv_hbd_avx2);

    // CDEF RD search MSE helper, ported from AVM.
    SET_SSE2_AVX2(avm_mse_wxh_16bit_highbd, avm_mse_wxh_16bit_highbd_c, avm_mse_wxh_16bit_highbd_sse2, avm_mse_wxh_16bit_highbd_avx2);

    SET_SSE2(avm_highbd_subtract_block, avm_highbd_subtract_block_c, avm_highbd_subtract_block_sse2);

    SET_AVX2(ccso_filter_block_hbd_wo_buf_bo_only, ccso_filter_block_hbd_wo_buf_bo_only_c, ccso_filter_block_hbd_wo_buf_bo_only_avx2);
    SET_AVX2(ccso_filter_block_hbd_wo_buf, ccso_filter_block_hbd_wo_buf_c, ccso_filter_block_hbd_wo_buf_avx2);
    SET_AVX2(ccso_derive_src_block, ccso_derive_src_block_c, ccso_derive_src_block_avx2);
    SET_AVX2(ccso_filter_block_hbd_with_buf_bo_only, ccso_filter_block_hbd_with_buf_bo_only_c, ccso_filter_block_hbd_with_buf_bo_only_avx2);
    SET_AVX2(ccso_filter_block_hbd_with_buf, ccso_filter_block_hbd_with_buf_c, ccso_filter_block_hbd_with_buf_avx2);
    SET_AVX2(compute_distortion_block, compute_distortion_block_c, compute_distortion_block_avx2);

    SET_AVX2(gdf_set_lap_and_cls_unit, gdf_set_lap_and_cls_unit_c, gdf_set_lap_and_cls_unit_avx2);
    SET_AVX2(gdf_inference_unit, gdf_inference_unit_c, gdf_inference_unit_avx2);
    SET_AVX2(gdf_compensation_unit, gdf_compensation_unit_c, gdf_compensation_unit_avx2);

    SET_SSE41_AVX2(av2_txb_init_levels, av2_txb_init_levels_c, av2_txb_init_levels_sse4_1, av2_txb_init_levels_avx2);
    SET_SSE2(av2_get_nz_map_contexts, av2_get_nz_map_contexts_c, av2_get_nz_map_contexts_sse2);

    SET_AVX2(av2_lossless_fwd_idtx, av2_lossless_fwd_idtx_c, av2_lossless_fwd_idtx_avx2);
    SET_AVX2(fwd_txfm, fwd_txfm_c, fwd_txfm_avx2);
    SET_SSE41_AVX2(fwd_stxfm, fwd_stxfm_c, fwd_stxfm_sse4_1, fwd_stxfm_avx2);
    SET_SSE41_AVX2(av2_highbd_inv_txfm_add, av2_highbd_inv_txfm_add_c, av2_highbd_inv_txfm_add_sse4_1, av2_highbd_inv_txfm_add_avx2);
    SET_AVX2(av2_lossless_inv_idtx_add, av2_lossless_inv_idtx_add_c, av2_lossless_inv_idtx_add_avx2);
    SET_SSE41_AVX2(inv_stxfm, inv_stxfm_c, inv_stxfm_sse4_1, inv_stxfm_avx2);
    SET_AVX2(inv_txfm, inv_txfm_c, inv_txfm_avx2);
    SET_SSE41_AVX2(av2_accumulate_wienerns_correlation,
                   av2_accumulate_wienerns_correlation_c,
                   av2_accumulate_wienerns_correlation_sse4_1,
                   av2_accumulate_wienerns_correlation_avx2);
    SET_SSE2(avm_highbd_8_mse16x16, avm_highbd_8_mse16x16_c, avm_highbd_8_mse16x16_sse2);
    SET_SSE42(av2_tx_cache_hash, av2_tx_cache_hash_c, av2_tx_cache_hash_sse4_2);
    SET_AVX2(av2_fwd_cross_chroma_tx_block, av2_fwd_cross_chroma_tx_block_c, av2_fwd_cross_chroma_tx_block_avx2);
    SET_SSE2_AVX2(av2_highbd_block_error, av2_highbd_block_error_c, av2_highbd_block_error_sse2, av2_highbd_block_error_avx2);
    SET_AVX2(av2_dip_matrix_multiplication, av2_dip_matrix_multiplication_c, av2_dip_matrix_multiplication_avx2);
    SET_AVX2(resample_output, resample_output_c, resample_output_avx2);
    SET_SSE2_AVX2(avm_highbd_quantize_b, avm_highbd_quantize_b_c, avm_highbd_quantize_b_sse2, avm_highbd_quantize_b_avx2);
    SET_SSE2_AVX2(avm_sum_squares_2d_i16, avm_sum_squares_2d_i16_c, avm_sum_squares_2d_i16_sse2, avm_sum_squares_2d_i16_avx2);
    SET_AVX2(avm_sum_squares_i32, avm_sum_squares_i32_c, avm_sum_squares_i32_avx2);
    SET_SSE2_AVX2(avm_sum_sse_2d_i16, avm_sum_sse_2d_i16_c, avm_sum_sse_2d_i16_sse2, avm_sum_sse_2d_i16_avx2);
#elif defined ARCH_AARCH64
    SET_ONLY_C(av2_highbd_convolve_2d_sr, av2_highbd_convolve_2d_sr_c);
    SET_ONLY_C(av2_build_compound_diffwtd_mask_d16, av2_build_compound_diffwtd_mask_d16_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_2d, av2_highbd_cwp_convolve_2d_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_2d_copy, av2_highbd_cwp_convolve_2d_copy_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_x, av2_highbd_cwp_convolve_x_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_y, av2_highbd_cwp_convolve_y_c);
    SET_ONLY_C(av2_make_bawp_block, av2_make_bawp_block_c);
    SET_ONLY_C(av2_highbd_convolve_x_sr, av2_highbd_convolve_x_sr_c);
    SET_ONLY_C(av2_highbd_convolve_y_sr, av2_highbd_convolve_y_sr_c);
    SET_ONLY_C(avm_highbd_convolve8_horiz, avm_highbd_convolve8_horiz_c);
    SET_ONLY_C(avm_highbd_convolve8_vert, avm_highbd_convolve8_vert_c);
    SET_ONLY_C(avm_highbd_convolve_copy, avm_highbd_convolve_copy_c);
    SET_ONLY_C(avm_highbd_upsampled_pred, avm_highbd_upsampled_pred_c);
    SET_ONLY_C(avm_highbd_comp_avg_upsampled_pred, avm_highbd_comp_avg_upsampled_pred_c);
    SET_ONLY_C(avm_highbd_sad8x8, avm_highbd_sad8x8_c);
    SET_ONLY_C(avm_highbd_sad8x16, avm_highbd_sad8x16_c);
    SET_ONLY_C(avm_highbd_sad16x8, avm_highbd_sad16x8_c);
    SET_ONLY_C(avm_highbd_sad16x16, avm_highbd_sad16x16_c);
    SET_ONLY_C(avm_highbd_sad32x32, avm_highbd_sad32x32_c);
    SET_ONLY_C(avm_highbd_sad16x4, avm_highbd_sad16x4_c);
    SET_ONLY_C(avm_highbd_sad16x32, avm_highbd_sad16x32_c);
    SET_ONLY_C(avm_highbd_sad16x64, avm_highbd_sad16x64_c);
    SET_ONLY_C(avm_highbd_sad32x4, avm_highbd_sad32x4_c);
    SET_ONLY_C(avm_highbd_sad32x8, avm_highbd_sad32x8_c);
    SET_ONLY_C(avm_highbd_sad32x16, avm_highbd_sad32x16_c);
    SET_ONLY_C(avm_highbd_sad32x64, avm_highbd_sad32x64_c);
    SET_ONLY_C(avm_highbd_sad8x4, avm_highbd_sad8x4_c);
    SET_ONLY_C(avm_highbd_sad8x32, avm_highbd_sad8x32_c);
    SET_ONLY_C(avm_highbd_sad8x64, avm_highbd_sad8x64_c);
    SET_ONLY_C(avm_highbd_sad4x4, avm_highbd_sad4x4_c);
    SET_ONLY_C(avm_highbd_sad4x8, avm_highbd_sad4x8_c);
    SET_ONLY_C(avm_highbd_sad4x16, avm_highbd_sad4x16_c);
    SET_ONLY_C(avm_highbd_sad4x32, avm_highbd_sad4x32_c);
    SET_ONLY_C(avm_highbd_sad64x8, avm_highbd_sad64x8_c);
    SET_ONLY_C(avm_highbd_sad64x16, avm_highbd_sad64x16_c);
    SET_ONLY_C(avm_highbd_sad64x32, avm_highbd_sad64x32_c);
    SET_ONLY_C(avm_highbd_sad64x64, avm_highbd_sad64x64_c);
    SET_ONLY_C(avm_highbd_sad64x128, avm_highbd_sad64x128_c);
    SET_ONLY_C(avm_highbd_sad128x64, avm_highbd_sad128x64_c);
    SET_ONLY_C(avm_highbd_sad128x128, avm_highbd_sad128x128_c);
    SET_ONLY_C(avm_highbd_sad128x256, avm_highbd_sad128x256_c);
    SET_ONLY_C(avm_highbd_sad256x128, avm_highbd_sad256x128_c);
    SET_ONLY_C(avm_highbd_sad256x256, avm_highbd_sad256x256_c);
    SET_ONLY_C(avm_highbd_sad16x4x4d, avm_highbd_sad16x4x4d_c);
    SET_ONLY_C(avm_highbd_sad16x8x4d, avm_highbd_sad16x8x4d_c);
    SET_ONLY_C(avm_highbd_sad16x16x4d, avm_highbd_sad16x16x4d_c);
    SET_ONLY_C(avm_highbd_sad16x32x4d, avm_highbd_sad16x32x4d_c);
    SET_ONLY_C(avm_highbd_sad16x64x4d, avm_highbd_sad16x64x4d_c);
    SET_ONLY_C(avm_highbd_sad32x4x4d, avm_highbd_sad32x4x4d_c);
    SET_ONLY_C(avm_highbd_sad32x8x4d, avm_highbd_sad32x8x4d_c);
    SET_ONLY_C(avm_highbd_sad32x16x4d, avm_highbd_sad32x16x4d_c);
    SET_ONLY_C(avm_highbd_sad32x32x4d, avm_highbd_sad32x32x4d_c);
    SET_ONLY_C(avm_highbd_sad32x64x4d, avm_highbd_sad32x64x4d_c);
    SET_ONLY_C(avm_highbd_sad64x8x4d, avm_highbd_sad64x8x4d_c);
    SET_ONLY_C(avm_highbd_sad64x16x4d, avm_highbd_sad64x16x4d_c);
    SET_ONLY_C(avm_highbd_sad64x32x4d, avm_highbd_sad64x32x4d_c);
    SET_ONLY_C(avm_highbd_sad64x64x4d, avm_highbd_sad64x64x4d_c);
    SET_ONLY_C(avm_highbd_sad64x128x4d, avm_highbd_sad64x128x4d_c);
    SET_ONLY_C(avm_highbd_sad8x4x4d, avm_highbd_sad8x4x4d_c);
    SET_ONLY_C(avm_highbd_sad8x8x4d, avm_highbd_sad8x8x4d_c);
    SET_ONLY_C(avm_highbd_sad8x16x4d, avm_highbd_sad8x16x4d_c);
    SET_ONLY_C(avm_highbd_sad8x32x4d, avm_highbd_sad8x32x4d_c);
    SET_ONLY_C(avm_highbd_sad8x64x4d, avm_highbd_sad8x64x4d_c);
    SET_ONLY_C(avm_highbd_sad128x64x4d, avm_highbd_sad128x64x4d_c);
    SET_ONLY_C(avm_highbd_sad128x128x4d, avm_highbd_sad128x128x4d_c);
    SET_ONLY_C(avm_highbd_sad128x256x4d, avm_highbd_sad128x256x4d_c);
    SET_ONLY_C(avm_highbd_sad256x128x4d, avm_highbd_sad256x128x4d_c);
    SET_ONLY_C(avm_highbd_sad256x256x4d, avm_highbd_sad256x256x4d_c);
    SET_ONLY_C(avm_highbd_sad4x4x4d, avm_highbd_sad4x4x4d_c);
    SET_ONLY_C(avm_highbd_sad4x8x4d, avm_highbd_sad4x8x4d_c);
    SET_ONLY_C(avm_highbd_sad4x16x4d, avm_highbd_sad4x16x4d_c);
    SET_ONLY_C(avm_highbd_sad4x32x4d, avm_highbd_sad4x32x4d_c);
    SET_ONLY_C(av2_get_crc32c_value, av2_get_crc32c_value_c);
    SET_ONLY_C(av2_get_crc32c_rev_value, av2_get_crc32c_rev_value_c);
    SET_ONLY_C(avm_highbd_sad12x12, avm_highbd_sad12x12_c);
    SET_ONLY_C(avm_highbd_sad20x12, avm_highbd_sad20x12_c);
    SET_ONLY_C(avm_highbd_sad12x20, avm_highbd_sad12x20_c);
    SET_ONLY_C(avm_highbd_sad20x20, avm_highbd_sad20x20_c);
    SET_ONLY_C(avm_highbd_sad8x8_ds, avm_highbd_sad8x8_ds_c);
    SET_ONLY_C(avm_highbd_sad16x8_ds, avm_highbd_sad16x8_ds_c);
    SET_ONLY_C(avm_highbd_sad8x16_ds, avm_highbd_sad8x16_ds_c);
    SET_ONLY_C(avm_highbd_sad16x16_ds, avm_highbd_sad16x16_ds_c);
    SET_ONLY_C(avm_highbd_sad12x12_ds, avm_highbd_sad12x12_ds_c);
    SET_ONLY_C(avm_highbd_sad20x12_ds, avm_highbd_sad20x12_ds_c);
    SET_ONLY_C(avm_highbd_sad12x20_ds, avm_highbd_sad12x20_ds_c);
    SET_ONLY_C(avm_highbd_sad20x20_ds, avm_highbd_sad20x20_ds_c);
    SET_ONLY_C(refinemv_highbd_pad_mc_border, refinemv_highbd_pad_mc_border_c);
    SET_ONLY_C(av2_bicubic_grad_interpolation_highbd, av2_bicubic_grad_interpolation_highbd_c);
    SET_ONLY_C(av2_opfl_mv_refinement_nxn, av2_opfl_mv_refinement_nxn_c);
    SET_ONLY_C(av2_opfl_mv_refinement_8x8, av2_opfl_mv_refinement_8x8_c);
    SET_ONLY_C(av2_copy_pred_array_highbd, av2_copy_pred_array_highbd_c);
    SET_ONLY_C(avm_highbd_blend_a64_d16_mask, avm_highbd_blend_a64_d16_mask_c);
    SET_ONLY_C(avm_highbd_blend_a64_mask, avm_highbd_blend_a64_mask_c);
    SET_ONLY_C(av2_interp_cubic_rate_dist, av2_interp_cubic_rate_dist_c);
    SET_ONLY_C(calc_wienerns_ds_luma_420, calc_wienerns_ds_luma_420_c);
    SET_ONLY_C(av2_convolve_symmetric_highbd, av2_convolve_symmetric_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_subtract_center_highbd, av2_convolve_symmetric_subtract_center_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_blk8x8_highbd, av2_convolve_symmetric_blk8x8_highbd_c);
    SET_ONLY_C(av2_convolve_mixedsymmetric_highbd, av2_convolve_mixedsymmetric_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_dual_highbd, av2_convolve_symmetric_dual_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_dual_subtract_center_highbd, av2_convolve_symmetric_dual_subtract_center_highbd_c);
    SET_ONLY_C(fill_directional_feature_buffers_highbd, fill_directional_feature_buffers_highbd_c);
    SET_ONLY_C(av2_fill_directional_feature_accumulators, av2_fill_directional_feature_accumulators_c);
    SET_ONLY_C(av2_fill_tskip_feature_accumulator, av2_fill_tskip_feature_accumulator_c);
    SET_ONLY_C(av2_fill_tskip_sum_buffer, av2_fill_tskip_sum_buffer_c);
    SET_NEON(svt_aom_blend_a64_mask, svt_aom_blend_a64_mask_c, svt_aom_blend_a64_mask_neon);
    SET_NEON(svt_aom_lowbd_blend_a64_d16_mask, svt_aom_lowbd_blend_a64_d16_mask_c, svt_aom_lowbd_blend_a64_d16_mask_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_aom_highbd_blend_a64_mask, svt_aom_highbd_blend_a64_mask_c, svt_aom_highbd_blend_a64_mask_neon);
    SET_NEON(svt_aom_highbd_blend_a64_d16_mask, svt_aom_highbd_blend_a64_d16_mask_c, svt_aom_highbd_blend_a64_d16_mask_neon);
#endif
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_av2_filter_intra_edge_high, svt_av2_filter_intra_edge_high_c, svt_av2_filter_intra_edge_high_neon);
#else
    // highbd_intra_prediction_neon.c is compiled out here, so fall back to C.
    SET_ONLY_C(svt_av2_filter_intra_edge_high, svt_av2_filter_intra_edge_high_c);
#endif
    SET_NEON(svt_av2_filter_intra_edge, svt_av2_filter_intra_edge_c, svt_av2_filter_intra_edge_neon);
    SET_NEON(svt_av2_upsample_intra_edge, svt_av2_upsample_intra_edge_c, svt_av2_upsample_intra_edge_neon);
    SET_NEON(svt_av2_build_compound_diffwtd_mask_d16, svt_av2_build_compound_diffwtd_mask_d16_c, svt_av2_build_compound_diffwtd_mask_d16_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
    SET_NEON(svt_av2_inv_txfm2d_add_4x4, svt_av2_inv_txfm2d_add_4x4_c, svt_av2_inv_txfm2d_add_4x4_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_4x8, svt_av2_inv_txfm2d_add_4x8_c, svt_av2_inv_txfm2d_add_4x8_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_4x16, svt_av2_inv_txfm2d_add_4x16_c, svt_av2_inv_txfm2d_add_4x16_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_8x4, svt_av2_inv_txfm2d_add_8x4_c, svt_av2_inv_txfm2d_add_8x4_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_8x8, svt_av2_inv_txfm2d_add_8x8_c, svt_av2_inv_txfm2d_add_8x8_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_8x16, svt_av2_inv_txfm2d_add_8x16_c, svt_av2_inv_txfm2d_add_8x16_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_8x32, svt_av2_inv_txfm2d_add_8x32_c, svt_av2_inv_txfm2d_add_8x32_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_16x4, svt_av2_inv_txfm2d_add_16x4_c, svt_av2_inv_txfm2d_add_16x4_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_16x8, svt_av2_inv_txfm2d_add_16x8_c, svt_av2_inv_txfm2d_add_16x8_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_16x16, svt_av2_inv_txfm2d_add_16x16_c, svt_av2_inv_txfm2d_add_16x16_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_16x32, svt_av2_inv_txfm2d_add_16x32_c, svt_av2_inv_txfm2d_add_16x32_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_16x64, svt_av2_inv_txfm2d_add_16x64_c, svt_av2_inv_txfm2d_add_16x64_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_32x8, svt_av2_inv_txfm2d_add_32x8_c, svt_av2_inv_txfm2d_add_32x8_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_32x16, svt_av2_inv_txfm2d_add_32x16_c, svt_av2_inv_txfm2d_add_32x16_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_32x32, svt_av2_inv_txfm2d_add_32x32_c, svt_av2_inv_txfm2d_add_32x32_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_32x64, svt_av2_inv_txfm2d_add_32x64_c, svt_av2_inv_txfm2d_add_32x64_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_64x16, svt_av2_inv_txfm2d_add_64x16_c, svt_av2_inv_txfm2d_add_64x16_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_64x32, svt_av2_inv_txfm2d_add_64x32_c, svt_av2_inv_txfm2d_add_64x32_neon);
    SET_NEON(svt_av2_inv_txfm2d_add_64x64, svt_av2_inv_txfm2d_add_64x64_c, svt_av2_inv_txfm2d_add_64x64_neon);
    SET_NEON(svt_av2_inv_txfm_add, svt_av2_inv_txfm_add_c, svt_dav1d_inv_txfm_add_neon);

    SET_NEON(svt_compressed_packmsb, svt_compressed_packmsb_c, svt_compressed_packmsb_neon);
    SET_NEON(svt_convert_8bit_to_16bit, svt_convert_8bit_to_16bit_c, svt_convert_8bit_to_16bit_neon);
    SET_NEON(svt_convert_16bit_to_8bit, svt_convert_16bit_to_8bit_c, svt_convert_16bit_to_8bit_neon);
    SET_NEON(svt_pack2d_16_bit_src_mul4, svt_enc_msb_pack2_d, svt_enc_msb_pack2d_neon);
    SET_NEON(svt_aom_un_pack2d_16_bit_src_mul4, svt_enc_msb_un_pack2_d, svt_enc_msb_un_pack2d_neon);
    SET_NEON(svt_full_distortion_kernel_cbf_zero32_bits, svt_full_distortion_kernel_cbf_zero32_bits_c, svt_full_distortion_kernel_cbf_zero32_bits_neon);
    SET_NEON(svt_full_distortion_kernel32_bits, svt_full_distortion_kernel32_bits_c, svt_full_distortion_kernel32_bits_neon);
    SET_NEON_NEON_DOTPROD(svt_spatial_full_distortion_kernel, svt_spatial_full_distortion_kernel_c, svt_spatial_full_distortion_kernel_neon, svt_spatial_full_distortion_kernel_neon_dotprod);
    SET_NEON_SVE(svt_full_distortion_kernel16_bits, svt_full_distortion_kernel16_bits_c, svt_full_distortion_kernel16_bits_neon, svt_full_distortion_kernel16_bits_sve);
    SET_NEON(svt_residual_kernel8bit, svt_residual_kernel8bit_c, svt_residual_kernel8bit_neon);
    SET_NEON(svt_residual_kernel16bit, svt_residual_kernel16bit_c, svt_residual_kernel16bit_neon);
    SET_ONLY_C(av2_cwp_sse_from_residuals, av2_cwp_sse_from_residuals_c);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_convolve_2d_scale, svt_av2_convolve_2d_scale_c, svt_av2_convolve_2d_scale_neon, svt_av2_convolve_2d_scale_neon_dotprod, svt_av2_convolve_2d_scale_neon_i8mm);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON_SVE2(svt_av2_highbd_convolve_2d_sr, svt_av2_highbd_convolve_2d_sr_c, svt_av2_highbd_convolve_2d_sr_neon, svt_av2_highbd_convolve_2d_sr_sve2);
    SET_NEON_SVE2(svt_av2_highbd_convolve_y_sr, svt_av2_highbd_convolve_y_sr_c, svt_av2_highbd_convolve_y_sr_neon, svt_av2_highbd_convolve_y_sr_sve2);
    SET_NEON(svt_av2_highbd_convolve_2d_scale, svt_av2_highbd_convolve_2d_scale_c, svt_av2_highbd_convolve_2d_scale_neon);
    SET_NEON(svt_av2_highbd_convolve_2d_copy_sr, svt_av2_highbd_convolve_2d_copy_sr_c, svt_av2_highbd_convolve_2d_copy_sr_neon);
    SET_NEON_SVE2(svt_av2_highbd_jnt_convolve_2d, svt_av2_highbd_jnt_convolve_2d_c, svt_av2_highbd_jnt_convolve_2d_neon, svt_av2_highbd_jnt_convolve_2d_sve2);
    SET_NEON(svt_av2_highbd_jnt_convolve_2d_copy, svt_av2_highbd_jnt_convolve_2d_copy_c, svt_av2_highbd_jnt_convolve_2d_copy_neon);
    SET_NEON_SVE2(svt_av2_highbd_jnt_convolve_y, svt_av2_highbd_jnt_convolve_y_c, svt_av2_highbd_jnt_convolve_y_neon, svt_av2_highbd_jnt_convolve_y_sve2);
    SET_NEON_SVE(svt_av2_highbd_jnt_convolve_x, svt_av2_highbd_jnt_convolve_x_c, svt_av2_highbd_jnt_convolve_x_neon, svt_av2_highbd_jnt_convolve_x_sve);
    SET_NEON_SVE(svt_av2_highbd_convolve_x_sr, svt_av2_highbd_convolve_x_sr_c, svt_av2_highbd_convolve_x_sr_neon, svt_av2_highbd_convolve_x_sr_sve);
#endif
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_convolve_2d_sr, svt_av2_convolve_2d_sr_c, svt_av2_convolve_2d_sr_neon, svt_av2_convolve_2d_sr_neon_dotprod, svt_av2_convolve_2d_sr_neon_i8mm);
    SET_NEON(svt_av2_convolve_2d_copy_sr, svt_av2_convolve_2d_copy_sr_c, svt_av2_convolve_2d_copy_sr_neon);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_convolve_x_sr, svt_av2_convolve_x_sr_c, svt_av2_convolve_x_sr_neon, svt_av2_convolve_x_sr_neon_dotprod, svt_av2_convolve_x_sr_neon_i8mm);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_convolve_y_sr, svt_av2_convolve_y_sr_c, svt_av2_convolve_y_sr_neon, svt_av2_convolve_y_sr_neon, svt_av2_convolve_y_sr_neon_i8mm);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_jnt_convolve_2d, svt_av2_jnt_convolve_2d_c, svt_av2_jnt_convolve_2d_neon, svt_av2_jnt_convolve_2d_neon_dotprod, svt_av2_jnt_convolve_2d_neon_i8mm);
    SET_NEON(svt_av2_jnt_convolve_2d_copy, svt_av2_jnt_convolve_2d_copy_c, svt_av2_jnt_convolve_2d_copy_neon);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_jnt_convolve_x, svt_av2_jnt_convolve_x_c, svt_av2_jnt_convolve_x_neon, svt_av2_jnt_convolve_x_neon_dotprod, svt_av2_jnt_convolve_x_neon_i8mm);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_av2_jnt_convolve_y, svt_av2_jnt_convolve_y_c, svt_av2_jnt_convolve_y_neon, svt_av2_jnt_convolve_y_neon_dotprod, svt_av2_jnt_convolve_y_neon_i8mm);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_aom_convolve8_horiz, svt_aom_convolve8_horiz_c, svt_aom_convolve8_horiz_neon, svt_aom_convolve8_horiz_neon_dotprod, svt_aom_convolve8_horiz_neon_i8mm);
    SET_NEON_NEON_DOTPROD_NEON_I8MM(svt_aom_convolve8_vert, svt_aom_convolve8_vert_c, svt_aom_convolve8_vert_neon, svt_aom_convolve8_vert_neon_dotprod, svt_aom_convolve8_vert_neon_i8mm);
    SET_NEON(svt_av2_build_compound_diffwtd_mask, svt_av2_build_compound_diffwtd_mask_c, svt_av2_build_compound_diffwtd_mask_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_av2_build_compound_diffwtd_mask_highbd, svt_av2_build_compound_diffwtd_mask_highbd_c, svt_av2_build_compound_diffwtd_mask_highbd_neon);
#endif
    SET_NEON_SVE(svt_av2_wedge_sse_from_residuals, svt_av2_wedge_sse_from_residuals_c, svt_av2_wedge_sse_from_residuals_neon, svt_av2_wedge_sse_from_residuals_sve);
    SET_NEON(svt_aom_subtract_block, svt_aom_subtract_block_c, svt_aom_subtract_block_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_aom_highbd_subtract_block, svt_aom_highbd_subtract_block_c, svt_aom_highbd_subtract_block_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_4x4, svt_aom_highbd_smooth_v_predictor_4x4_c, svt_aom_highbd_smooth_v_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_4x8, svt_aom_highbd_smooth_v_predictor_4x8_c, svt_aom_highbd_smooth_v_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_4x16, svt_aom_highbd_smooth_v_predictor_4x16_c, svt_aom_highbd_smooth_v_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_8x4, svt_aom_highbd_smooth_v_predictor_8x4_c, svt_aom_highbd_smooth_v_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_8x8, svt_aom_highbd_smooth_v_predictor_8x8_c, svt_aom_highbd_smooth_v_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_8x16, svt_aom_highbd_smooth_v_predictor_8x16_c, svt_aom_highbd_smooth_v_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_8x32, svt_aom_highbd_smooth_v_predictor_8x32_c, svt_aom_highbd_smooth_v_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_16x4, svt_aom_highbd_smooth_v_predictor_16x4_c, svt_aom_highbd_smooth_v_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_16x8, svt_aom_highbd_smooth_v_predictor_16x8_c, svt_aom_highbd_smooth_v_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_16x16, svt_aom_highbd_smooth_v_predictor_16x16_c, svt_aom_highbd_smooth_v_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_16x32, svt_aom_highbd_smooth_v_predictor_16x32_c, svt_aom_highbd_smooth_v_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_16x64, svt_aom_highbd_smooth_v_predictor_16x64_c, svt_aom_highbd_smooth_v_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_32x8, svt_aom_highbd_smooth_v_predictor_32x8_c, svt_aom_highbd_smooth_v_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_32x16, svt_aom_highbd_smooth_v_predictor_32x16_c, svt_aom_highbd_smooth_v_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_32x32, svt_aom_highbd_smooth_v_predictor_32x32_c, svt_aom_highbd_smooth_v_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_32x64, svt_aom_highbd_smooth_v_predictor_32x64_c, svt_aom_highbd_smooth_v_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_64x16, svt_aom_highbd_smooth_v_predictor_64x16_c, svt_aom_highbd_smooth_v_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_64x32, svt_aom_highbd_smooth_v_predictor_64x32_c, svt_aom_highbd_smooth_v_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_smooth_v_predictor_64x64, svt_aom_highbd_smooth_v_predictor_64x64_c, svt_aom_highbd_smooth_v_predictor_64x64_neon);
#endif
    SET_NEON(svt_av2_dr_prediction_z1, svt_av2_dr_prediction_z1_c, svt_av2_dr_prediction_z1_neon);
    SET_NEON(svt_av2_dr_prediction_z2, svt_av2_dr_prediction_z2_c, svt_av2_dr_prediction_z2_neon);
    SET_NEON(svt_av2_dr_prediction_z3, svt_av2_dr_prediction_z3_c, svt_av2_dr_prediction_z3_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_av2_highbd_dr_prediction_z1, svt_av2_highbd_dr_prediction_z1_c, svt_av2_highbd_dr_prediction_z1_neon);
    SET_NEON(svt_av2_highbd_dr_prediction_z2, svt_av2_highbd_dr_prediction_z2_c, svt_av2_highbd_dr_prediction_z2_neon);
    SET_NEON(svt_av2_highbd_dr_prediction_z3, svt_av2_highbd_dr_prediction_z3_c, svt_av2_highbd_dr_prediction_z3_neon);
#endif
    SET_ONLY_C(av2_highbd_dr_prediction_z1, av2_highbd_dr_prediction_z1_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z2, av2_highbd_dr_prediction_z2_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z3, av2_highbd_dr_prediction_z3_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z1_idif, av2_highbd_dr_prediction_z1_idif_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z2_idif, av2_highbd_dr_prediction_z2_idif_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z3_idif, av2_highbd_dr_prediction_z3_idif_c);
    SET_NEON(svt_aom_paeth_predictor_4x4, svt_aom_paeth_predictor_4x4_c, svt_aom_paeth_predictor_4x4_neon);
    SET_NEON(svt_aom_paeth_predictor_4x8, svt_aom_paeth_predictor_4x8_c, svt_aom_paeth_predictor_4x8_neon);
    SET_NEON(svt_aom_paeth_predictor_4x16, svt_aom_paeth_predictor_4x16_c, svt_aom_paeth_predictor_4x16_neon);
    SET_NEON(svt_aom_paeth_predictor_8x4, svt_aom_paeth_predictor_8x4_c, svt_aom_paeth_predictor_8x4_neon);
    SET_NEON(svt_aom_paeth_predictor_8x8, svt_aom_paeth_predictor_8x8_c, svt_aom_paeth_predictor_8x8_neon);
    SET_NEON(svt_aom_paeth_predictor_8x16, svt_aom_paeth_predictor_8x16_c, svt_aom_paeth_predictor_8x16_neon);
    SET_NEON(svt_aom_paeth_predictor_8x32, svt_aom_paeth_predictor_8x32_c, svt_aom_paeth_predictor_8x32_neon);
    SET_NEON(svt_aom_paeth_predictor_16x4, svt_aom_paeth_predictor_16x4_c,svt_aom_paeth_predictor_16x4_neon);
    SET_NEON(svt_aom_paeth_predictor_16x8, svt_aom_paeth_predictor_16x8_c, svt_aom_paeth_predictor_16x8_neon);
    SET_NEON(svt_aom_paeth_predictor_16x16, svt_aom_paeth_predictor_16x16_c, svt_aom_paeth_predictor_16x16_neon);
    SET_NEON(svt_aom_paeth_predictor_16x32, svt_aom_paeth_predictor_16x32_c, svt_aom_paeth_predictor_16x32_neon);
    SET_NEON(svt_aom_paeth_predictor_16x64, svt_aom_paeth_predictor_16x64_c, svt_aom_paeth_predictor_16x64_neon);
    SET_NEON(svt_aom_paeth_predictor_32x8, svt_aom_paeth_predictor_32x8_c, svt_aom_paeth_predictor_32x8_neon);
    SET_NEON(svt_aom_paeth_predictor_32x16, svt_aom_paeth_predictor_32x16_c, svt_aom_paeth_predictor_32x16_neon);
    SET_NEON(svt_aom_paeth_predictor_32x32, svt_aom_paeth_predictor_32x32_c, svt_aom_paeth_predictor_32x32_neon);
    SET_NEON(svt_aom_paeth_predictor_32x64, svt_aom_paeth_predictor_32x64_c, svt_aom_paeth_predictor_32x64_neon);
    SET_NEON(svt_aom_paeth_predictor_64x16, svt_aom_paeth_predictor_64x16_c, svt_aom_paeth_predictor_64x16_neon);
    SET_NEON(svt_aom_paeth_predictor_64x32, svt_aom_paeth_predictor_64x32_c, svt_aom_paeth_predictor_64x32_neon);
    SET_NEON(svt_aom_paeth_predictor_64x64, svt_aom_paeth_predictor_64x64_c, svt_aom_paeth_predictor_64x64_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_aom_highbd_paeth_predictor_4x4, svt_aom_highbd_paeth_predictor_4x4_c, svt_aom_highbd_paeth_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_4x8, svt_aom_highbd_paeth_predictor_4x8_c, svt_aom_highbd_paeth_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_4x16, svt_aom_highbd_paeth_predictor_4x16_c, svt_aom_highbd_paeth_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_8x4, svt_aom_highbd_paeth_predictor_8x4_c, svt_aom_highbd_paeth_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_8x8, svt_aom_highbd_paeth_predictor_8x8_c, svt_aom_highbd_paeth_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_8x16, svt_aom_highbd_paeth_predictor_8x16_c, svt_aom_highbd_paeth_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_8x32, svt_aom_highbd_paeth_predictor_8x32_c, svt_aom_highbd_paeth_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_16x4, svt_aom_highbd_paeth_predictor_16x4_c, svt_aom_highbd_paeth_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_16x8, svt_aom_highbd_paeth_predictor_16x8_c, svt_aom_highbd_paeth_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_16x16, svt_aom_highbd_paeth_predictor_16x16_c, svt_aom_highbd_paeth_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_16x32, svt_aom_highbd_paeth_predictor_16x32_c, svt_aom_highbd_paeth_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_16x64, svt_aom_highbd_paeth_predictor_16x64_c, svt_aom_highbd_paeth_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_32x8, svt_aom_highbd_paeth_predictor_32x8_c, svt_aom_highbd_paeth_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_32x16, svt_aom_highbd_paeth_predictor_32x16_c, svt_aom_highbd_paeth_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_32x32, svt_aom_highbd_paeth_predictor_32x32_c, svt_aom_highbd_paeth_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_32x64, svt_aom_highbd_paeth_predictor_32x64_c, svt_aom_highbd_paeth_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_64x16, svt_aom_highbd_paeth_predictor_64x16_c, svt_aom_highbd_paeth_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_64x32, svt_aom_highbd_paeth_predictor_64x32_c, svt_aom_highbd_paeth_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_paeth_predictor_64x64, svt_aom_highbd_paeth_predictor_64x64_c, svt_aom_highbd_paeth_predictor_64x64_neon);
#endif
    SET_NEON_SVE(svt_aom_sum_squares_i16, svt_aom_sum_squares_i16_c, svt_aom_sum_squares_i16_neon, svt_aom_sum_squares_i16_sve);

    SET_NEON(svt_aom_dc_predictor_4x4, svt_aom_dc_predictor_4x4_c, svt_aom_dc_predictor_4x4_neon );
    SET_NEON(svt_aom_dc_predictor_4x8, svt_aom_dc_predictor_4x8_c, svt_aom_dc_predictor_4x8_neon);
    SET_NEON(svt_aom_dc_predictor_4x16, svt_aom_dc_predictor_4x16_c, svt_aom_dc_predictor_4x16_neon);
    SET_NEON(svt_aom_dc_predictor_8x4, svt_aom_dc_predictor_8x4_c, svt_aom_dc_predictor_8x4_neon);
    SET_NEON(svt_aom_dc_predictor_8x8, svt_aom_dc_predictor_8x8_c, svt_aom_dc_predictor_8x8_neon);
    SET_NEON(svt_aom_dc_predictor_8x16, svt_aom_dc_predictor_8x16_c, svt_aom_dc_predictor_8x16_neon);
    SET_NEON(svt_aom_dc_predictor_8x32, svt_aom_dc_predictor_8x32_c, svt_aom_dc_predictor_8x32_neon);
    SET_NEON(svt_aom_dc_predictor_16x4, svt_aom_dc_predictor_16x4_c, svt_aom_dc_predictor_16x4_neon);
    SET_NEON(svt_aom_dc_predictor_16x8, svt_aom_dc_predictor_16x8_c, svt_aom_dc_predictor_16x8_neon);
    SET_NEON(svt_aom_dc_predictor_16x16, svt_aom_dc_predictor_16x16_c, svt_aom_dc_predictor_16x16_neon);
    SET_NEON(svt_aom_dc_predictor_16x32, svt_aom_dc_predictor_16x32_c, svt_aom_dc_predictor_16x32_neon);
    SET_NEON(svt_aom_dc_predictor_16x64, svt_aom_dc_predictor_16x64_c, svt_aom_dc_predictor_16x64_neon);
    SET_NEON(svt_aom_dc_predictor_32x8, svt_aom_dc_predictor_32x8_c, svt_aom_dc_predictor_32x8_neon);
    SET_NEON(svt_aom_dc_predictor_32x16, svt_aom_dc_predictor_32x16_c, svt_aom_dc_predictor_32x16_neon);
    SET_NEON(svt_aom_dc_predictor_32x32, svt_aom_dc_predictor_32x32_c,svt_aom_dc_predictor_32x32_neon);
    SET_NEON(svt_aom_dc_predictor_32x64, svt_aom_dc_predictor_32x64_c, svt_aom_dc_predictor_32x64_neon);
    SET_NEON(svt_aom_dc_predictor_64x16, svt_aom_dc_predictor_64x16_c, svt_aom_dc_predictor_64x16_neon);
    SET_NEON(svt_aom_dc_predictor_64x32, svt_aom_dc_predictor_64x32_c, svt_aom_dc_predictor_64x32_neon);
    SET_NEON(svt_aom_dc_predictor_64x64, svt_aom_dc_predictor_64x64_c,svt_aom_dc_predictor_64x64_neon);

    SET_NEON(svt_aom_dc_top_predictor_4x4, svt_aom_dc_top_predictor_4x4_c, svt_aom_dc_top_predictor_4x4_neon);
    SET_NEON(svt_aom_dc_top_predictor_4x8, svt_aom_dc_top_predictor_4x8_c, svt_aom_dc_top_predictor_4x8_neon);
    SET_NEON(svt_aom_dc_top_predictor_4x16, svt_aom_dc_top_predictor_4x16_c, svt_aom_dc_top_predictor_4x16_neon);
    SET_NEON(svt_aom_dc_top_predictor_8x4, svt_aom_dc_top_predictor_8x4_c, svt_aom_dc_top_predictor_8x4_neon);
    SET_NEON(svt_aom_dc_top_predictor_8x8, svt_aom_dc_top_predictor_8x8_c, svt_aom_dc_top_predictor_8x8_neon);
    SET_NEON(svt_aom_dc_top_predictor_8x16, svt_aom_dc_top_predictor_8x16_c, svt_aom_dc_top_predictor_8x16_neon);
    SET_NEON(svt_aom_dc_top_predictor_8x32, svt_aom_dc_top_predictor_8x32_c, svt_aom_dc_top_predictor_8x32_neon);
    SET_NEON(svt_aom_dc_top_predictor_16x4, svt_aom_dc_top_predictor_16x4_c, svt_aom_dc_top_predictor_16x4_neon);
    SET_NEON(svt_aom_dc_top_predictor_16x8, svt_aom_dc_top_predictor_16x8_c, svt_aom_dc_top_predictor_16x8_neon);
    SET_NEON(svt_aom_dc_top_predictor_16x16, svt_aom_dc_top_predictor_16x16_c, svt_aom_dc_top_predictor_16x16_neon);
    SET_NEON(svt_aom_dc_top_predictor_16x32, svt_aom_dc_top_predictor_16x32_c, svt_aom_dc_top_predictor_16x32_neon);
    SET_NEON(svt_aom_dc_top_predictor_16x64, svt_aom_dc_top_predictor_16x64_c, svt_aom_dc_top_predictor_16x64_neon);
    SET_NEON(svt_aom_dc_top_predictor_32x8, svt_aom_dc_top_predictor_32x8_c, svt_aom_dc_top_predictor_32x8_neon );
    SET_NEON(svt_aom_dc_top_predictor_32x16, svt_aom_dc_top_predictor_32x16_c, svt_aom_dc_top_predictor_32x16_neon);
    SET_NEON(svt_aom_dc_top_predictor_32x32, svt_aom_dc_top_predictor_32x32_c, svt_aom_dc_top_predictor_32x32_neon);
    SET_NEON(svt_aom_dc_top_predictor_32x64, svt_aom_dc_top_predictor_32x64_c, svt_aom_dc_top_predictor_32x64_neon);
    SET_NEON(svt_aom_dc_top_predictor_64x16, svt_aom_dc_top_predictor_64x16_c, svt_aom_dc_top_predictor_64x16_neon);
    SET_NEON(svt_aom_dc_top_predictor_64x32, svt_aom_dc_top_predictor_64x32_c, svt_aom_dc_top_predictor_64x32_neon);
    SET_NEON(svt_aom_dc_top_predictor_64x64, svt_aom_dc_top_predictor_64x64_c, svt_aom_dc_top_predictor_64x64_neon);

    SET_NEON(svt_aom_dc_left_predictor_4x4, svt_aom_dc_left_predictor_4x4_c, svt_aom_dc_left_predictor_4x4_neon);
    SET_NEON(svt_aom_dc_left_predictor_4x8, svt_aom_dc_left_predictor_4x8_c, svt_aom_dc_left_predictor_4x8_neon);
    SET_NEON(svt_aom_dc_left_predictor_4x16, svt_aom_dc_left_predictor_4x16_c, svt_aom_dc_left_predictor_4x16_neon);
    SET_NEON(svt_aom_dc_left_predictor_8x4, svt_aom_dc_left_predictor_8x4_c, svt_aom_dc_left_predictor_8x4_neon);
    SET_NEON(svt_aom_dc_left_predictor_8x8, svt_aom_dc_left_predictor_8x8_c, svt_aom_dc_left_predictor_8x8_neon);
    SET_NEON(svt_aom_dc_left_predictor_8x16, svt_aom_dc_left_predictor_8x16_c, svt_aom_dc_left_predictor_8x16_neon);
    SET_NEON(svt_aom_dc_left_predictor_8x32, svt_aom_dc_left_predictor_8x32_c, svt_aom_dc_left_predictor_8x32_neon);
    SET_NEON(svt_aom_dc_left_predictor_16x4, svt_aom_dc_left_predictor_16x4_c, svt_aom_dc_left_predictor_16x4_neon);
    SET_NEON(svt_aom_dc_left_predictor_16x8, svt_aom_dc_left_predictor_16x8_c, svt_aom_dc_left_predictor_16x8_neon);
    SET_NEON(svt_aom_dc_left_predictor_16x16, svt_aom_dc_left_predictor_16x16_c, svt_aom_dc_left_predictor_16x16_neon);
    SET_NEON(svt_aom_dc_left_predictor_16x32, svt_aom_dc_left_predictor_16x32_c, svt_aom_dc_left_predictor_16x32_neon);
    SET_NEON(svt_aom_dc_left_predictor_16x64, svt_aom_dc_left_predictor_16x64_c, svt_aom_dc_left_predictor_16x64_neon);
    SET_NEON(svt_aom_dc_left_predictor_32x8, svt_aom_dc_left_predictor_32x8_c, svt_aom_dc_left_predictor_32x8_neon);
    SET_NEON(svt_aom_dc_left_predictor_32x16, svt_aom_dc_left_predictor_32x16_c, svt_aom_dc_left_predictor_32x16_neon);
    SET_NEON(svt_aom_dc_left_predictor_32x32, svt_aom_dc_left_predictor_32x32_c, svt_aom_dc_left_predictor_32x32_neon);
    SET_NEON(svt_aom_dc_left_predictor_32x64, svt_aom_dc_left_predictor_32x64_c, svt_aom_dc_left_predictor_32x64_neon);
    SET_NEON(svt_aom_dc_left_predictor_64x16, svt_aom_dc_left_predictor_64x16_c, svt_aom_dc_left_predictor_64x16_neon);
    SET_NEON(svt_aom_dc_left_predictor_64x32, svt_aom_dc_left_predictor_64x32_c, svt_aom_dc_left_predictor_64x32_neon);
    SET_NEON(svt_aom_dc_left_predictor_64x64, svt_aom_dc_left_predictor_64x64_c, svt_aom_dc_left_predictor_64x64_neon);

    SET_NEON(svt_aom_dc_128_predictor_4x4, svt_aom_dc_128_predictor_4x4_c, svt_aom_dc_128_predictor_4x4_neon);
    SET_NEON(svt_aom_dc_128_predictor_4x8, svt_aom_dc_128_predictor_4x8_c, svt_aom_dc_128_predictor_4x8_neon);
    SET_NEON(svt_aom_dc_128_predictor_4x16, svt_aom_dc_128_predictor_4x16_c, svt_aom_dc_128_predictor_4x16_neon);
    SET_NEON(svt_aom_dc_128_predictor_8x4, svt_aom_dc_128_predictor_8x4_c, svt_aom_dc_128_predictor_8x4_neon);
    SET_NEON(svt_aom_dc_128_predictor_8x8, svt_aom_dc_128_predictor_8x8_c, svt_aom_dc_128_predictor_8x8_neon);
    SET_NEON(svt_aom_dc_128_predictor_8x16, svt_aom_dc_128_predictor_8x16_c, svt_aom_dc_128_predictor_8x16_neon);
    SET_NEON(svt_aom_dc_128_predictor_8x32, svt_aom_dc_128_predictor_8x32_c, svt_aom_dc_128_predictor_8x32_neon);
    SET_NEON(svt_aom_dc_128_predictor_16x4, svt_aom_dc_128_predictor_16x4_c, svt_aom_dc_128_predictor_16x4_neon);
    SET_NEON(svt_aom_dc_128_predictor_16x8, svt_aom_dc_128_predictor_16x8_c, svt_aom_dc_128_predictor_16x8_neon);
    SET_NEON(svt_aom_dc_128_predictor_16x16, svt_aom_dc_128_predictor_16x16_c,  svt_aom_dc_128_predictor_16x16_neon);
    SET_NEON(svt_aom_dc_128_predictor_16x32, svt_aom_dc_128_predictor_16x32_c, svt_aom_dc_128_predictor_16x32_neon);
    SET_NEON(svt_aom_dc_128_predictor_16x64, svt_aom_dc_128_predictor_16x64_c, svt_aom_dc_128_predictor_16x64_neon);
    SET_NEON(svt_aom_dc_128_predictor_32x8, svt_aom_dc_128_predictor_32x8_c, svt_aom_dc_128_predictor_32x8_neon);
    SET_NEON(svt_aom_dc_128_predictor_32x16, svt_aom_dc_128_predictor_32x16_c, svt_aom_dc_128_predictor_32x16_neon);
    SET_NEON(svt_aom_dc_128_predictor_32x32, svt_aom_dc_128_predictor_32x32_c, svt_aom_dc_128_predictor_32x32_neon);
    SET_NEON(svt_aom_dc_128_predictor_32x64, svt_aom_dc_128_predictor_32x64_c, svt_aom_dc_128_predictor_32x64_neon);
    SET_NEON(svt_aom_dc_128_predictor_64x16, svt_aom_dc_128_predictor_64x16_c, svt_aom_dc_128_predictor_64x16_neon);
    SET_NEON(svt_aom_dc_128_predictor_64x32, svt_aom_dc_128_predictor_64x32_c, svt_aom_dc_128_predictor_64x32_neon);
    SET_NEON(svt_aom_dc_128_predictor_64x64, svt_aom_dc_128_predictor_64x64_c, svt_aom_dc_128_predictor_64x64_neon);

    SET_NEON(svt_aom_smooth_h_predictor_4x4, svt_aom_smooth_h_predictor_4x4_c, svt_aom_smooth_h_predictor_4x4_neon);
    SET_NEON(svt_aom_smooth_h_predictor_4x8, svt_aom_smooth_h_predictor_4x8_c, svt_aom_smooth_h_predictor_4x8_neon);
    SET_NEON(svt_aom_smooth_h_predictor_4x16, svt_aom_smooth_h_predictor_4x16_c, svt_aom_smooth_h_predictor_4x16_neon);
    SET_NEON(svt_aom_smooth_h_predictor_8x4, svt_aom_smooth_h_predictor_8x4_c, svt_aom_smooth_h_predictor_8x4_neon);
    SET_NEON(svt_aom_smooth_h_predictor_8x8, svt_aom_smooth_h_predictor_8x8_c, svt_aom_smooth_h_predictor_8x8_neon);
    SET_NEON(svt_aom_smooth_h_predictor_8x16, svt_aom_smooth_h_predictor_8x16_c, svt_aom_smooth_h_predictor_8x16_neon);
    SET_NEON(svt_aom_smooth_h_predictor_8x32, svt_aom_smooth_h_predictor_8x32_c, svt_aom_smooth_h_predictor_8x32_neon);
    SET_NEON(svt_aom_smooth_h_predictor_16x4, svt_aom_smooth_h_predictor_16x4_c, svt_aom_smooth_h_predictor_16x4_neon);
    SET_NEON(svt_aom_smooth_h_predictor_16x8, svt_aom_smooth_h_predictor_16x8_c, svt_aom_smooth_h_predictor_16x8_neon);
    SET_NEON(svt_aom_smooth_h_predictor_16x16, svt_aom_smooth_h_predictor_16x16_c, svt_aom_smooth_h_predictor_16x16_neon);
    SET_NEON(svt_aom_smooth_h_predictor_16x32, svt_aom_smooth_h_predictor_16x32_c, svt_aom_smooth_h_predictor_16x32_neon);
    SET_NEON(svt_aom_smooth_h_predictor_16x64, svt_aom_smooth_h_predictor_16x64_c, svt_aom_smooth_h_predictor_16x64_neon);
    SET_NEON(svt_aom_smooth_h_predictor_32x8, svt_aom_smooth_h_predictor_32x8_c, svt_aom_smooth_h_predictor_32x8_neon);
    SET_NEON(svt_aom_smooth_h_predictor_32x16, svt_aom_smooth_h_predictor_32x16_c, svt_aom_smooth_h_predictor_32x16_neon);
    SET_NEON(svt_aom_smooth_h_predictor_32x32, svt_aom_smooth_h_predictor_32x32_c, svt_aom_smooth_h_predictor_32x32_neon);
    SET_NEON(svt_aom_smooth_h_predictor_32x64, svt_aom_smooth_h_predictor_32x64_c, svt_aom_smooth_h_predictor_32x64_neon);
    SET_NEON(svt_aom_smooth_h_predictor_64x16, svt_aom_smooth_h_predictor_64x16_c, svt_aom_smooth_h_predictor_64x16_neon);
    SET_NEON(svt_aom_smooth_h_predictor_64x32, svt_aom_smooth_h_predictor_64x32_c, svt_aom_smooth_h_predictor_64x32_neon);
    SET_NEON(svt_aom_smooth_h_predictor_64x64, svt_aom_smooth_h_predictor_64x64_c, svt_aom_smooth_h_predictor_64x64_neon);

    SET_NEON(svt_aom_smooth_v_predictor_4x4, svt_aom_smooth_v_predictor_4x4_c, svt_aom_smooth_v_predictor_4x4_neon);
    SET_NEON(svt_aom_smooth_v_predictor_4x8, svt_aom_smooth_v_predictor_4x8_c, svt_aom_smooth_v_predictor_4x8_neon);
    SET_NEON(svt_aom_smooth_v_predictor_4x16, svt_aom_smooth_v_predictor_4x16_c, svt_aom_smooth_v_predictor_4x16_neon);
    SET_NEON(svt_aom_smooth_v_predictor_8x4, svt_aom_smooth_v_predictor_8x4_c, svt_aom_smooth_v_predictor_8x4_neon);
    SET_NEON(svt_aom_smooth_v_predictor_8x8, svt_aom_smooth_v_predictor_8x8_c, svt_aom_smooth_v_predictor_8x8_neon);
    SET_NEON(svt_aom_smooth_v_predictor_8x16, svt_aom_smooth_v_predictor_8x16_c, svt_aom_smooth_v_predictor_8x16_neon);
    SET_NEON(svt_aom_smooth_v_predictor_8x32, svt_aom_smooth_v_predictor_8x32_c, svt_aom_smooth_v_predictor_8x32_neon);
    SET_NEON(svt_aom_smooth_v_predictor_16x4, svt_aom_smooth_v_predictor_16x4_c, svt_aom_smooth_v_predictor_16x4_neon);
    SET_NEON(svt_aom_smooth_v_predictor_16x8, svt_aom_smooth_v_predictor_16x8_c, svt_aom_smooth_v_predictor_16x8_neon);
    SET_NEON(svt_aom_smooth_v_predictor_16x16, svt_aom_smooth_v_predictor_16x16_c, svt_aom_smooth_v_predictor_16x16_neon);
    SET_NEON(svt_aom_smooth_v_predictor_16x32, svt_aom_smooth_v_predictor_16x32_c, svt_aom_smooth_v_predictor_16x32_neon);
    SET_NEON(svt_aom_smooth_v_predictor_16x64, svt_aom_smooth_v_predictor_16x64_c, svt_aom_smooth_v_predictor_16x64_neon);
    SET_NEON(svt_aom_smooth_v_predictor_32x8, svt_aom_smooth_v_predictor_32x8_c, svt_aom_smooth_v_predictor_32x8_neon);
    SET_NEON(svt_aom_smooth_v_predictor_32x16, svt_aom_smooth_v_predictor_32x16_c, svt_aom_smooth_v_predictor_32x16_neon);
    SET_NEON(svt_aom_smooth_v_predictor_32x32, svt_aom_smooth_v_predictor_32x32_c, svt_aom_smooth_v_predictor_32x32_neon);
    SET_NEON(svt_aom_smooth_v_predictor_32x64, svt_aom_smooth_v_predictor_32x64_c, svt_aom_smooth_v_predictor_32x64_neon);
    SET_NEON(svt_aom_smooth_v_predictor_64x16, svt_aom_smooth_v_predictor_64x16_c, svt_aom_smooth_v_predictor_64x16_neon);
    SET_NEON(svt_aom_smooth_v_predictor_64x32, svt_aom_smooth_v_predictor_64x32_c, svt_aom_smooth_v_predictor_64x32_neon);
    SET_NEON(svt_aom_smooth_v_predictor_64x64, svt_aom_smooth_v_predictor_64x64_c, svt_aom_smooth_v_predictor_64x64_neon);

    SET_NEON(svt_aom_smooth_predictor_4x4, svt_aom_smooth_predictor_4x4_c, svt_aom_smooth_predictor_4x4_neon);
    SET_NEON(svt_aom_smooth_predictor_4x8, svt_aom_smooth_predictor_4x8_c, svt_aom_smooth_predictor_4x8_neon);
    SET_NEON(svt_aom_smooth_predictor_4x16, svt_aom_smooth_predictor_4x16_c, svt_aom_smooth_predictor_4x16_neon);
    SET_NEON(svt_aom_smooth_predictor_8x4, svt_aom_smooth_predictor_8x4_c, svt_aom_smooth_predictor_8x4_neon);
    SET_NEON(svt_aom_smooth_predictor_8x8, svt_aom_smooth_predictor_8x8_c, svt_aom_smooth_predictor_8x8_neon);
    SET_NEON(svt_aom_smooth_predictor_8x16, svt_aom_smooth_predictor_8x16_c, svt_aom_smooth_predictor_8x16_neon);
    SET_NEON(svt_aom_smooth_predictor_8x32, svt_aom_smooth_predictor_8x32_c, svt_aom_smooth_predictor_8x32_neon);
    SET_NEON(svt_aom_smooth_predictor_16x4, svt_aom_smooth_predictor_16x4_c, svt_aom_smooth_predictor_16x4_neon);
    SET_NEON(svt_aom_smooth_predictor_16x8, svt_aom_smooth_predictor_16x8_c, svt_aom_smooth_predictor_16x8_neon);
    SET_NEON(svt_aom_smooth_predictor_16x16, svt_aom_smooth_predictor_16x16_c, svt_aom_smooth_predictor_16x16_neon);
    SET_NEON(svt_aom_smooth_predictor_16x32, svt_aom_smooth_predictor_16x32_c, svt_aom_smooth_predictor_16x32_neon);
    SET_NEON(svt_aom_smooth_predictor_16x64, svt_aom_smooth_predictor_16x64_c, svt_aom_smooth_predictor_16x64_neon);
    SET_NEON(svt_aom_smooth_predictor_32x8, svt_aom_smooth_predictor_32x8_c, svt_aom_smooth_predictor_32x8_neon);
    SET_NEON(svt_aom_smooth_predictor_32x16, svt_aom_smooth_predictor_32x16_c, svt_aom_smooth_predictor_32x16_neon);
    SET_NEON(svt_aom_smooth_predictor_32x32, svt_aom_smooth_predictor_32x32_c, svt_aom_smooth_predictor_32x32_neon);
    SET_NEON(svt_aom_smooth_predictor_32x64, svt_aom_smooth_predictor_32x64_c, svt_aom_smooth_predictor_32x64_neon);
    SET_NEON(svt_aom_smooth_predictor_64x16, svt_aom_smooth_predictor_64x16_c, svt_aom_smooth_predictor_64x16_neon);
    SET_NEON(svt_aom_smooth_predictor_64x32, svt_aom_smooth_predictor_64x32_c, svt_aom_smooth_predictor_64x32_neon);
    SET_NEON(svt_aom_smooth_predictor_64x64, svt_aom_smooth_predictor_64x64_c, svt_aom_smooth_predictor_64x64_neon);

    SET_NEON(svt_aom_v_predictor_4x4, svt_aom_v_predictor_4x4_c, svt_aom_v_predictor_4x4_neon);
    SET_NEON(svt_aom_v_predictor_4x8, svt_aom_v_predictor_4x8_c, svt_aom_v_predictor_4x8_neon);
    SET_NEON(svt_aom_v_predictor_4x16, svt_aom_v_predictor_4x16_c, svt_aom_v_predictor_4x16_neon);
    SET_NEON(svt_aom_v_predictor_8x4, svt_aom_v_predictor_8x4_c, svt_aom_v_predictor_8x4_neon);
    SET_NEON(svt_aom_v_predictor_8x8, svt_aom_v_predictor_8x8_c, svt_aom_v_predictor_8x8_neon);
    SET_NEON(svt_aom_v_predictor_8x16, svt_aom_v_predictor_8x16_c, svt_aom_v_predictor_8x16_neon);
    SET_NEON(svt_aom_v_predictor_8x32, svt_aom_v_predictor_8x32_c, svt_aom_v_predictor_8x32_neon);
    SET_NEON(svt_aom_v_predictor_16x4, svt_aom_v_predictor_16x4_c, svt_aom_v_predictor_16x4_neon);
    SET_NEON(svt_aom_v_predictor_16x8, svt_aom_v_predictor_16x8_c, svt_aom_v_predictor_16x8_neon);
    SET_NEON(svt_aom_v_predictor_16x16, svt_aom_v_predictor_16x16_c, svt_aom_v_predictor_16x16_neon);
    SET_NEON(svt_aom_v_predictor_16x32, svt_aom_v_predictor_16x32_c, svt_aom_v_predictor_16x32_neon);
    SET_NEON(svt_aom_v_predictor_16x64, svt_aom_v_predictor_16x64_c, svt_aom_v_predictor_16x64_neon);
    SET_NEON(svt_aom_v_predictor_32x8, svt_aom_v_predictor_32x8_c, svt_aom_v_predictor_32x8_neon);
    SET_NEON(svt_aom_v_predictor_32x16, svt_aom_v_predictor_32x16_c, svt_aom_v_predictor_32x16_neon);
    SET_NEON(svt_aom_v_predictor_32x32, svt_aom_v_predictor_32x32_c, svt_aom_v_predictor_32x32_neon);
    SET_NEON(svt_aom_v_predictor_32x64, svt_aom_v_predictor_32x64_c, svt_aom_v_predictor_32x64_neon);
    SET_NEON(svt_aom_v_predictor_64x16, svt_aom_v_predictor_64x16_c, svt_aom_v_predictor_64x16_neon);
    SET_NEON(svt_aom_v_predictor_64x32, svt_aom_v_predictor_64x32_c, svt_aom_v_predictor_64x32_neon);
    SET_NEON(svt_aom_v_predictor_64x64, svt_aom_v_predictor_64x64_c, svt_aom_v_predictor_64x64_neon);

    SET_NEON(svt_aom_h_predictor_4x4, svt_aom_h_predictor_4x4_c, svt_aom_h_predictor_4x4_neon);
    SET_NEON(svt_aom_h_predictor_4x8, svt_aom_h_predictor_4x8_c, svt_aom_h_predictor_4x8_neon);
    SET_NEON(svt_aom_h_predictor_4x16, svt_aom_h_predictor_4x16_c, svt_aom_h_predictor_4x16_neon);
    SET_NEON(svt_aom_h_predictor_8x4, svt_aom_h_predictor_8x4_c, svt_aom_h_predictor_8x4_neon);
    SET_NEON(svt_aom_h_predictor_8x8, svt_aom_h_predictor_8x8_c, svt_aom_h_predictor_8x8_neon);
    SET_NEON(svt_aom_h_predictor_8x16, svt_aom_h_predictor_8x16_c, svt_aom_h_predictor_8x16_neon);
    SET_NEON(svt_aom_h_predictor_8x32, svt_aom_h_predictor_8x32_c, svt_aom_h_predictor_8x32_neon);
    SET_NEON(svt_aom_h_predictor_16x4, svt_aom_h_predictor_16x4_c, svt_aom_h_predictor_16x4_neon);
    SET_NEON(svt_aom_h_predictor_16x8, svt_aom_h_predictor_16x8_c, svt_aom_h_predictor_16x8_neon);
    SET_NEON(svt_aom_h_predictor_16x16, svt_aom_h_predictor_16x16_c, svt_aom_h_predictor_16x16_neon);
    SET_NEON(svt_aom_h_predictor_16x32, svt_aom_h_predictor_16x32_c, svt_aom_h_predictor_16x32_neon);
    SET_NEON(svt_aom_h_predictor_16x64, svt_aom_h_predictor_16x64_c, svt_aom_h_predictor_16x64_neon);
    SET_NEON(svt_aom_h_predictor_32x8, svt_aom_h_predictor_32x8_c, svt_aom_h_predictor_32x8_neon);
    SET_NEON(svt_aom_h_predictor_32x16, svt_aom_h_predictor_32x16_c, svt_aom_h_predictor_32x16_neon);
    SET_NEON(svt_aom_h_predictor_32x32, svt_aom_h_predictor_32x32_c, svt_aom_h_predictor_32x32_neon);
    SET_NEON(svt_aom_h_predictor_32x64, svt_aom_h_predictor_32x64_c, svt_aom_h_predictor_32x64_neon);
    SET_NEON(svt_aom_h_predictor_64x16, svt_aom_h_predictor_64x16_c, svt_aom_h_predictor_64x16_neon);
    SET_NEON(svt_aom_h_predictor_64x32, svt_aom_h_predictor_64x32_c, svt_aom_h_predictor_64x32_neon);
    SET_NEON(svt_aom_h_predictor_64x64, svt_aom_h_predictor_64x64_c, svt_aom_h_predictor_64x64_neon);


#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON_SVE(svt_av2_highbd_warp_affine, svt_av2_highbd_warp_affine_c, svt_av2_highbd_warp_affine_neon, svt_av2_highbd_warp_affine_sve);
#endif
    SET_NEON_NEON_I8MM_SVE(svt_av2_warp_affine, svt_av2_warp_affine_c, svt_av2_warp_affine_neon, svt_av2_warp_affine_neon_i8mm, svt_av2_warp_affine_sve);

    SET_ONLY_C(av2_highbd_warp_affine, av2_highbd_warp_affine_c);
    SET_ONLY_C(av2_ext_highbd_warp_affine, av2_ext_highbd_warp_affine_c);

    // AV2 generic deblocking filter, ported from AVM. No NEON kernel exists in AVM.
    SET_ONLY_C(avm_highbd_lpf_horizontal_generic, avm_highbd_lpf_horizontal_generic_c);
    SET_ONLY_C(avm_highbd_lpf_vertical_generic, avm_highbd_lpf_vertical_generic_c);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    // svt_aom_highbd_v_predictor
    SET_NEON(svt_aom_highbd_v_predictor_4x4, svt_aom_highbd_v_predictor_4x4_c, svt_aom_highbd_v_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_v_predictor_4x8, svt_aom_highbd_v_predictor_4x8_c, svt_aom_highbd_v_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_v_predictor_4x16, svt_aom_highbd_v_predictor_4x16_c, svt_aom_highbd_v_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_v_predictor_8x4, svt_aom_highbd_v_predictor_8x4_c, svt_aom_highbd_v_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_v_predictor_8x8, svt_aom_highbd_v_predictor_8x8_c, svt_aom_highbd_v_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_v_predictor_8x16, svt_aom_highbd_v_predictor_8x16_c, svt_aom_highbd_v_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_v_predictor_8x32, svt_aom_highbd_v_predictor_8x32_c, svt_aom_highbd_v_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_v_predictor_16x4, svt_aom_highbd_v_predictor_16x4_c, svt_aom_highbd_v_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_v_predictor_16x8, svt_aom_highbd_v_predictor_16x8_c, svt_aom_highbd_v_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_v_predictor_16x16, svt_aom_highbd_v_predictor_16x16_c, svt_aom_highbd_v_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_v_predictor_16x32, svt_aom_highbd_v_predictor_16x32_c, svt_aom_highbd_v_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_v_predictor_16x64, svt_aom_highbd_v_predictor_16x64_c, svt_aom_highbd_v_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_v_predictor_32x8, svt_aom_highbd_v_predictor_32x8_c, svt_aom_highbd_v_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_v_predictor_32x16, svt_aom_highbd_v_predictor_32x16_c, svt_aom_highbd_v_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_v_predictor_32x32, svt_aom_highbd_v_predictor_32x32_c, svt_aom_highbd_v_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_v_predictor_32x64, svt_aom_highbd_v_predictor_32x64_c, svt_aom_highbd_v_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_v_predictor_64x16, svt_aom_highbd_v_predictor_64x16_c, svt_aom_highbd_v_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_v_predictor_64x32, svt_aom_highbd_v_predictor_64x32_c, svt_aom_highbd_v_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_v_predictor_64x64, svt_aom_highbd_v_predictor_64x64_c, svt_aom_highbd_v_predictor_64x64_neon);

    //aom_highbd_smooth_predictor
    SET_NEON(svt_aom_highbd_smooth_predictor_4x4, svt_aom_highbd_smooth_predictor_4x4_c, svt_aom_highbd_smooth_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_4x8, svt_aom_highbd_smooth_predictor_4x8_c, svt_aom_highbd_smooth_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_4x16, svt_aom_highbd_smooth_predictor_4x16_c, svt_aom_highbd_smooth_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_8x4, svt_aom_highbd_smooth_predictor_8x4_c, svt_aom_highbd_smooth_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_8x8, svt_aom_highbd_smooth_predictor_8x8_c, svt_aom_highbd_smooth_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_8x16, svt_aom_highbd_smooth_predictor_8x16_c, svt_aom_highbd_smooth_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_8x32, svt_aom_highbd_smooth_predictor_8x32_c, svt_aom_highbd_smooth_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_16x4, svt_aom_highbd_smooth_predictor_16x4_c, svt_aom_highbd_smooth_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_16x8, svt_aom_highbd_smooth_predictor_16x8_c, svt_aom_highbd_smooth_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_16x16, svt_aom_highbd_smooth_predictor_16x16_c, svt_aom_highbd_smooth_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_16x32, svt_aom_highbd_smooth_predictor_16x32_c, svt_aom_highbd_smooth_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_16x64, svt_aom_highbd_smooth_predictor_16x64_c, svt_aom_highbd_smooth_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_32x8, svt_aom_highbd_smooth_predictor_32x8_c, svt_aom_highbd_smooth_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_32x16, svt_aom_highbd_smooth_predictor_32x16_c, svt_aom_highbd_smooth_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_32x32, svt_aom_highbd_smooth_predictor_32x32_c, svt_aom_highbd_smooth_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_32x64, svt_aom_highbd_smooth_predictor_32x64_c, svt_aom_highbd_smooth_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_64x16, svt_aom_highbd_smooth_predictor_64x16_c, svt_aom_highbd_smooth_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_64x32, svt_aom_highbd_smooth_predictor_64x32_c, svt_aom_highbd_smooth_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_smooth_predictor_64x64, svt_aom_highbd_smooth_predictor_64x64_c, svt_aom_highbd_smooth_predictor_64x64_neon);

    //aom_highbd_smooth_h_predictor
    SET_NEON(svt_aom_highbd_smooth_h_predictor_4x4, svt_aom_highbd_smooth_h_predictor_4x4_c, svt_aom_highbd_smooth_h_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_4x8, svt_aom_highbd_smooth_h_predictor_4x8_c, svt_aom_highbd_smooth_h_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_4x16, svt_aom_highbd_smooth_h_predictor_4x16_c, svt_aom_highbd_smooth_h_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_8x4, svt_aom_highbd_smooth_h_predictor_8x4_c, svt_aom_highbd_smooth_h_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_8x8, svt_aom_highbd_smooth_h_predictor_8x8_c, svt_aom_highbd_smooth_h_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_8x16, svt_aom_highbd_smooth_h_predictor_8x16_c, svt_aom_highbd_smooth_h_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_8x32, svt_aom_highbd_smooth_h_predictor_8x32_c, svt_aom_highbd_smooth_h_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_16x4, svt_aom_highbd_smooth_h_predictor_16x4_c, svt_aom_highbd_smooth_h_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_16x8, svt_aom_highbd_smooth_h_predictor_16x8_c, svt_aom_highbd_smooth_h_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_16x16, svt_aom_highbd_smooth_h_predictor_16x16_c, svt_aom_highbd_smooth_h_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_16x32, svt_aom_highbd_smooth_h_predictor_16x32_c, svt_aom_highbd_smooth_h_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_16x64, svt_aom_highbd_smooth_h_predictor_16x64_c, svt_aom_highbd_smooth_h_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_32x8, svt_aom_highbd_smooth_h_predictor_32x8_c, svt_aom_highbd_smooth_h_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_32x16, svt_aom_highbd_smooth_h_predictor_32x16_c, svt_aom_highbd_smooth_h_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_32x32, svt_aom_highbd_smooth_h_predictor_32x32_c, svt_aom_highbd_smooth_h_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_32x64, svt_aom_highbd_smooth_h_predictor_32x64_c, svt_aom_highbd_smooth_h_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_64x16, svt_aom_highbd_smooth_h_predictor_64x16_c, svt_aom_highbd_smooth_h_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_64x32, svt_aom_highbd_smooth_h_predictor_64x32_c, svt_aom_highbd_smooth_h_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_smooth_h_predictor_64x64, svt_aom_highbd_smooth_h_predictor_64x64_c, svt_aom_highbd_smooth_h_predictor_64x64_neon);

    //aom_highbd_dc_128_predictor
    SET_NEON(svt_aom_highbd_dc_128_predictor_4x4, svt_aom_highbd_dc_128_predictor_4x4_c, svt_aom_highbd_dc_128_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_4x8, svt_aom_highbd_dc_128_predictor_4x8_c, svt_aom_highbd_dc_128_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_4x16, svt_aom_highbd_dc_128_predictor_4x16_c, svt_aom_highbd_dc_128_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_8x4, svt_aom_highbd_dc_128_predictor_8x4_c, svt_aom_highbd_dc_128_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_8x8, svt_aom_highbd_dc_128_predictor_8x8_c, svt_aom_highbd_dc_128_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_8x16, svt_aom_highbd_dc_128_predictor_8x16_c, svt_aom_highbd_dc_128_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_8x32, svt_aom_highbd_dc_128_predictor_8x32_c, svt_aom_highbd_dc_128_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_16x4, svt_aom_highbd_dc_128_predictor_16x4_c, svt_aom_highbd_dc_128_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_16x8, svt_aom_highbd_dc_128_predictor_16x8_c, svt_aom_highbd_dc_128_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_16x16, svt_aom_highbd_dc_128_predictor_16x16_c, svt_aom_highbd_dc_128_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_16x32, svt_aom_highbd_dc_128_predictor_16x32_c, svt_aom_highbd_dc_128_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_16x64, svt_aom_highbd_dc_128_predictor_16x64_c, svt_aom_highbd_dc_128_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_32x8, svt_aom_highbd_dc_128_predictor_32x8_c, svt_aom_highbd_dc_128_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_32x16, svt_aom_highbd_dc_128_predictor_32x16_c, svt_aom_highbd_dc_128_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_32x32, svt_aom_highbd_dc_128_predictor_32x32_c, svt_aom_highbd_dc_128_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_32x64, svt_aom_highbd_dc_128_predictor_32x64_c, svt_aom_highbd_dc_128_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_64x16, svt_aom_highbd_dc_128_predictor_64x16_c, svt_aom_highbd_dc_128_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_64x32, svt_aom_highbd_dc_128_predictor_64x32_c, svt_aom_highbd_dc_128_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_dc_128_predictor_64x64, svt_aom_highbd_dc_128_predictor_64x64_c, svt_aom_highbd_dc_128_predictor_64x64_neon);

    //aom_highbd_dc_left_predictor
    SET_NEON(svt_aom_highbd_dc_left_predictor_4x4, svt_aom_highbd_dc_left_predictor_4x4_c, svt_aom_highbd_dc_left_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_4x8, svt_aom_highbd_dc_left_predictor_4x8_c, svt_aom_highbd_dc_left_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_4x16, svt_aom_highbd_dc_left_predictor_4x16_c, svt_aom_highbd_dc_left_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_8x4, svt_aom_highbd_dc_left_predictor_8x4_c, svt_aom_highbd_dc_left_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_8x8, svt_aom_highbd_dc_left_predictor_8x8_c, svt_aom_highbd_dc_left_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_8x16, svt_aom_highbd_dc_left_predictor_8x16_c, svt_aom_highbd_dc_left_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_8x32, svt_aom_highbd_dc_left_predictor_8x32_c, svt_aom_highbd_dc_left_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_16x4, svt_aom_highbd_dc_left_predictor_16x4_c, svt_aom_highbd_dc_left_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_16x8, svt_aom_highbd_dc_left_predictor_16x8_c, svt_aom_highbd_dc_left_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_16x16, svt_aom_highbd_dc_left_predictor_16x16_c, svt_aom_highbd_dc_left_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_16x32, svt_aom_highbd_dc_left_predictor_16x32_c, svt_aom_highbd_dc_left_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_16x64, svt_aom_highbd_dc_left_predictor_16x64_c, svt_aom_highbd_dc_left_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_32x8, svt_aom_highbd_dc_left_predictor_32x8_c, svt_aom_highbd_dc_left_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_32x16, svt_aom_highbd_dc_left_predictor_32x16_c, svt_aom_highbd_dc_left_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_32x32, svt_aom_highbd_dc_left_predictor_32x32_c, svt_aom_highbd_dc_left_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_32x64, svt_aom_highbd_dc_left_predictor_32x64_c, svt_aom_highbd_dc_left_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_64x16, svt_aom_highbd_dc_left_predictor_64x16_c, svt_aom_highbd_dc_left_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_64x32, svt_aom_highbd_dc_left_predictor_64x32_c, svt_aom_highbd_dc_left_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_dc_left_predictor_64x64, svt_aom_highbd_dc_left_predictor_64x64_c, svt_aom_highbd_dc_left_predictor_64x64_neon);

    SET_NEON(svt_aom_highbd_dc_predictor_4x4, svt_aom_highbd_dc_predictor_4x4_c, svt_aom_highbd_dc_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_4x8, svt_aom_highbd_dc_predictor_4x8_c, svt_aom_highbd_dc_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_4x16, svt_aom_highbd_dc_predictor_4x16_c, svt_aom_highbd_dc_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_8x4, svt_aom_highbd_dc_predictor_8x4_c, svt_aom_highbd_dc_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_8x8, svt_aom_highbd_dc_predictor_8x8_c, svt_aom_highbd_dc_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_8x16, svt_aom_highbd_dc_predictor_8x16_c, svt_aom_highbd_dc_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_8x32, svt_aom_highbd_dc_predictor_8x32_c, svt_aom_highbd_dc_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_16x4, svt_aom_highbd_dc_predictor_16x4_c, svt_aom_highbd_dc_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_16x8, svt_aom_highbd_dc_predictor_16x8_c, svt_aom_highbd_dc_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_16x16, svt_aom_highbd_dc_predictor_16x16_c, svt_aom_highbd_dc_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_16x32, svt_aom_highbd_dc_predictor_16x32_c, svt_aom_highbd_dc_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_16x64, svt_aom_highbd_dc_predictor_16x64_c, svt_aom_highbd_dc_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_32x8, svt_aom_highbd_dc_predictor_32x8_c, svt_aom_highbd_dc_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_32x16, svt_aom_highbd_dc_predictor_32x16_c, svt_aom_highbd_dc_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_32x32, svt_aom_highbd_dc_predictor_32x32_c, svt_aom_highbd_dc_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_32x64, svt_aom_highbd_dc_predictor_32x64_c, svt_aom_highbd_dc_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_64x16, svt_aom_highbd_dc_predictor_64x16_c, svt_aom_highbd_dc_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_64x32, svt_aom_highbd_dc_predictor_64x32_c, svt_aom_highbd_dc_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_dc_predictor_64x64, svt_aom_highbd_dc_predictor_64x64_c, svt_aom_highbd_dc_predictor_64x64_neon);

    //aom_highbd_dc_top_predictor
    SET_NEON(svt_aom_highbd_dc_top_predictor_4x4, svt_aom_highbd_dc_top_predictor_4x4_c, svt_aom_highbd_dc_top_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_4x8, svt_aom_highbd_dc_top_predictor_4x8_c, svt_aom_highbd_dc_top_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_4x16, svt_aom_highbd_dc_top_predictor_4x16_c, svt_aom_highbd_dc_top_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_8x4, svt_aom_highbd_dc_top_predictor_8x4_c, svt_aom_highbd_dc_top_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_8x8, svt_aom_highbd_dc_top_predictor_8x8_c, svt_aom_highbd_dc_top_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_8x16, svt_aom_highbd_dc_top_predictor_8x16_c, svt_aom_highbd_dc_top_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_8x32, svt_aom_highbd_dc_top_predictor_8x32_c, svt_aom_highbd_dc_top_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_16x4, svt_aom_highbd_dc_top_predictor_16x4_c, svt_aom_highbd_dc_top_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_16x8, svt_aom_highbd_dc_top_predictor_16x8_c, svt_aom_highbd_dc_top_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_16x16, svt_aom_highbd_dc_top_predictor_16x16_c, svt_aom_highbd_dc_top_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_16x32, svt_aom_highbd_dc_top_predictor_16x32_c, svt_aom_highbd_dc_top_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_16x64, svt_aom_highbd_dc_top_predictor_16x64_c, svt_aom_highbd_dc_top_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_32x8, svt_aom_highbd_dc_top_predictor_32x8_c, svt_aom_highbd_dc_top_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_32x16, svt_aom_highbd_dc_top_predictor_32x16_c, svt_aom_highbd_dc_top_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_32x32, svt_aom_highbd_dc_top_predictor_32x32_c, svt_aom_highbd_dc_top_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_32x64, svt_aom_highbd_dc_top_predictor_32x64_c, svt_aom_highbd_dc_top_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_64x16, svt_aom_highbd_dc_top_predictor_64x16_c, svt_aom_highbd_dc_top_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_64x32, svt_aom_highbd_dc_top_predictor_64x32_c, svt_aom_highbd_dc_top_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_dc_top_predictor_64x64, svt_aom_highbd_dc_top_predictor_64x64_c, svt_aom_highbd_dc_top_predictor_64x64_neon);

    // svt_aom_highbd_h_predictor
    SET_NEON(svt_aom_highbd_h_predictor_4x4, svt_aom_highbd_h_predictor_4x4_c, svt_aom_highbd_h_predictor_4x4_neon);
    SET_NEON(svt_aom_highbd_h_predictor_4x8, svt_aom_highbd_h_predictor_4x8_c, svt_aom_highbd_h_predictor_4x8_neon);
    SET_NEON(svt_aom_highbd_h_predictor_4x16, svt_aom_highbd_h_predictor_4x16_c, svt_aom_highbd_h_predictor_4x16_neon);
    SET_NEON(svt_aom_highbd_h_predictor_8x4, svt_aom_highbd_h_predictor_8x4_c, svt_aom_highbd_h_predictor_8x4_neon);
    SET_NEON(svt_aom_highbd_h_predictor_8x8, svt_aom_highbd_h_predictor_8x8_c, svt_aom_highbd_h_predictor_8x8_neon);
    SET_NEON(svt_aom_highbd_h_predictor_8x16, svt_aom_highbd_h_predictor_8x16_c, svt_aom_highbd_h_predictor_8x16_neon);
    SET_NEON(svt_aom_highbd_h_predictor_8x32, svt_aom_highbd_h_predictor_8x32_c, svt_aom_highbd_h_predictor_8x32_neon);
    SET_NEON(svt_aom_highbd_h_predictor_16x4, svt_aom_highbd_h_predictor_16x4_c, svt_aom_highbd_h_predictor_16x4_neon);
    SET_NEON(svt_aom_highbd_h_predictor_16x8, svt_aom_highbd_h_predictor_16x8_c, svt_aom_highbd_h_predictor_16x8_neon);
    SET_NEON(svt_aom_highbd_h_predictor_16x16, svt_aom_highbd_h_predictor_16x16_c, svt_aom_highbd_h_predictor_16x16_neon);
    SET_NEON(svt_aom_highbd_h_predictor_16x32, svt_aom_highbd_h_predictor_16x32_c, svt_aom_highbd_h_predictor_16x32_neon);
    SET_NEON(svt_aom_highbd_h_predictor_16x64, svt_aom_highbd_h_predictor_16x64_c, svt_aom_highbd_h_predictor_16x64_neon);
    SET_NEON(svt_aom_highbd_h_predictor_32x8, svt_aom_highbd_h_predictor_32x8_c, svt_aom_highbd_h_predictor_32x8_neon);
    SET_NEON(svt_aom_highbd_h_predictor_32x16, svt_aom_highbd_h_predictor_32x16_c, svt_aom_highbd_h_predictor_32x16_neon);
    SET_NEON(svt_aom_highbd_h_predictor_32x32, svt_aom_highbd_h_predictor_32x32_c, svt_aom_highbd_h_predictor_32x32_neon);
    SET_NEON(svt_aom_highbd_h_predictor_32x64, svt_aom_highbd_h_predictor_32x64_c, svt_aom_highbd_h_predictor_32x64_neon);
    SET_NEON(svt_aom_highbd_h_predictor_64x16, svt_aom_highbd_h_predictor_64x16_c, svt_aom_highbd_h_predictor_64x16_neon);
    SET_NEON(svt_aom_highbd_h_predictor_64x32, svt_aom_highbd_h_predictor_64x32_c, svt_aom_highbd_h_predictor_64x32_neon);
    SET_NEON(svt_aom_highbd_h_predictor_64x64, svt_aom_highbd_h_predictor_64x64_c, svt_aom_highbd_h_predictor_64x64_c);
#endif

    SET_ONLY_C(svt_log2f, svt_aom_log2f_32);
    SET_NEON(svt_av2_copy_wxh_8bit, svt_av2_copy_wxh_8bit_c, svt_av2_copy_wxh_8bit_neon);
    SET_NEON(svt_av2_copy_wxh_16bit, svt_av2_copy_wxh_16bit_c, svt_av2_copy_wxh_16bit_neon);
    SET_NEON(svt_memcpy, svt_memcpy_c, svt_memcpy_neon);
    SET_NEON(svt_memset, svt_memset_c, svt_memset_neon);
    SET_NEON(svt_aom_hadamard_32x32, svt_aom_hadamard_32x32_c, svt_aom_hadamard_32x32_neon);
    SET_NEON(svt_aom_hadamard_16x16, svt_aom_hadamard_16x16_c, svt_aom_hadamard_16x16_neon);
    SET_NEON(svt_aom_hadamard_8x8, svt_aom_hadamard_8x8_c, svt_aom_hadamard_8x8_neon);
    SET_NEON(svt_aom_hadamard_4x4, svt_aom_hadamard_4x4_c, svt_aom_hadamard_4x4_neon);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_NEON(svt_aom_highbd_hadamard_8x8, svt_aom_highbd_hadamard_8x8_c, svt_aom_highbd_hadamard_8x8_neon);
#endif

    //avm_highbd_v_predictor
    SET_ONLY_C(avm_highbd_v_predictor_4x4, avm_highbd_v_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x8, avm_highbd_v_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x16, avm_highbd_v_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x32, avm_highbd_v_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x64, avm_highbd_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x8, avm_highbd_v_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x4, avm_highbd_v_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x16, avm_highbd_v_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x8, avm_highbd_v_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x32, avm_highbd_v_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x16, avm_highbd_v_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x64, avm_highbd_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x32, avm_highbd_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x16, avm_highbd_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x4, avm_highbd_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x32, avm_highbd_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x8, avm_highbd_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x64, avm_highbd_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x16, avm_highbd_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x32, avm_highbd_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x4, avm_highbd_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x64, avm_highbd_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x8, avm_highbd_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x64, avm_highbd_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x4, avm_highbd_v_predictor_64x4_c);
    //avm_highbd_h_predictor
    SET_ONLY_C(avm_highbd_h_predictor_4x4, avm_highbd_h_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x8, avm_highbd_h_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x16, avm_highbd_h_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x32, avm_highbd_h_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x64, avm_highbd_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x8, avm_highbd_h_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x4, avm_highbd_h_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x16, avm_highbd_h_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x8, avm_highbd_h_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x32, avm_highbd_h_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x16, avm_highbd_h_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x64, avm_highbd_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x32, avm_highbd_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x16, avm_highbd_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x4, avm_highbd_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x32, avm_highbd_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x8, avm_highbd_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x64, avm_highbd_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x16, avm_highbd_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x32, avm_highbd_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x4, avm_highbd_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x64, avm_highbd_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x8, avm_highbd_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x64, avm_highbd_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x4, avm_highbd_h_predictor_64x4_c);
    //avm_highbd_paeth_predictor
    SET_ONLY_C(avm_highbd_paeth_predictor_4x4, avm_highbd_paeth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x8, avm_highbd_paeth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x16, avm_highbd_paeth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x32, avm_highbd_paeth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x64, avm_highbd_paeth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x8, avm_highbd_paeth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x4, avm_highbd_paeth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x16, avm_highbd_paeth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x8, avm_highbd_paeth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x32, avm_highbd_paeth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x16, avm_highbd_paeth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x64, avm_highbd_paeth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x32, avm_highbd_paeth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x16, avm_highbd_paeth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x4, avm_highbd_paeth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x32, avm_highbd_paeth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x8, avm_highbd_paeth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x64, avm_highbd_paeth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x16, avm_highbd_paeth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x32, avm_highbd_paeth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x4, avm_highbd_paeth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x64, avm_highbd_paeth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x8, avm_highbd_paeth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x64, avm_highbd_paeth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x4, avm_highbd_paeth_predictor_64x4_c);
    //avm_highbd_smooth_predictor
    SET_ONLY_C(avm_highbd_smooth_predictor_4x4, avm_highbd_smooth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x8, avm_highbd_smooth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x16, avm_highbd_smooth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x32, avm_highbd_smooth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x64, avm_highbd_smooth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x8, avm_highbd_smooth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x4, avm_highbd_smooth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x16, avm_highbd_smooth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x8, avm_highbd_smooth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x32, avm_highbd_smooth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x16, avm_highbd_smooth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x64, avm_highbd_smooth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x32, avm_highbd_smooth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x16, avm_highbd_smooth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x4, avm_highbd_smooth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x32, avm_highbd_smooth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x8, avm_highbd_smooth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x64, avm_highbd_smooth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x16, avm_highbd_smooth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x32, avm_highbd_smooth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x4, avm_highbd_smooth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x64, avm_highbd_smooth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x8, avm_highbd_smooth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x64, avm_highbd_smooth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x4, avm_highbd_smooth_predictor_64x4_c);
    //avm_highbd_smooth_v_predictor
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x4, avm_highbd_smooth_v_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x8, avm_highbd_smooth_v_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x16, avm_highbd_smooth_v_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x32, avm_highbd_smooth_v_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x64, avm_highbd_smooth_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x8, avm_highbd_smooth_v_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x4, avm_highbd_smooth_v_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x16, avm_highbd_smooth_v_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x8, avm_highbd_smooth_v_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x32, avm_highbd_smooth_v_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x16, avm_highbd_smooth_v_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x64, avm_highbd_smooth_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x32, avm_highbd_smooth_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x16, avm_highbd_smooth_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x4, avm_highbd_smooth_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x32, avm_highbd_smooth_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x8, avm_highbd_smooth_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x64, avm_highbd_smooth_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x16, avm_highbd_smooth_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x32, avm_highbd_smooth_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x4, avm_highbd_smooth_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x64, avm_highbd_smooth_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x8, avm_highbd_smooth_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x64, avm_highbd_smooth_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x4, avm_highbd_smooth_v_predictor_64x4_c);
    //avm_highbd_smooth_h_predictor
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x4, avm_highbd_smooth_h_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x8, avm_highbd_smooth_h_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x16, avm_highbd_smooth_h_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x32, avm_highbd_smooth_h_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x64, avm_highbd_smooth_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x8, avm_highbd_smooth_h_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x4, avm_highbd_smooth_h_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x16, avm_highbd_smooth_h_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x8, avm_highbd_smooth_h_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x32, avm_highbd_smooth_h_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x16, avm_highbd_smooth_h_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x64, avm_highbd_smooth_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x32, avm_highbd_smooth_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x16, avm_highbd_smooth_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x4, avm_highbd_smooth_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x32, avm_highbd_smooth_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x8, avm_highbd_smooth_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x64, avm_highbd_smooth_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x16, avm_highbd_smooth_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x32, avm_highbd_smooth_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x4, avm_highbd_smooth_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x64, avm_highbd_smooth_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x8, avm_highbd_smooth_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x64, avm_highbd_smooth_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x4, avm_highbd_smooth_h_predictor_64x4_c);
    //avm_highbd_dc_128_predictor
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x4, avm_highbd_dc_128_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x8, avm_highbd_dc_128_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x16, avm_highbd_dc_128_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x32, avm_highbd_dc_128_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x64, avm_highbd_dc_128_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x8, avm_highbd_dc_128_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x4, avm_highbd_dc_128_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x16, avm_highbd_dc_128_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x8, avm_highbd_dc_128_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x32, avm_highbd_dc_128_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x16, avm_highbd_dc_128_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x64, avm_highbd_dc_128_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x32, avm_highbd_dc_128_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x16, avm_highbd_dc_128_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x4, avm_highbd_dc_128_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x32, avm_highbd_dc_128_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x8, avm_highbd_dc_128_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x64, avm_highbd_dc_128_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x16, avm_highbd_dc_128_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x32, avm_highbd_dc_128_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x4, avm_highbd_dc_128_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x64, avm_highbd_dc_128_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x8, avm_highbd_dc_128_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x64, avm_highbd_dc_128_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x4, avm_highbd_dc_128_predictor_64x4_c);
    //avm_highbd_dc_left_predictor
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x4, avm_highbd_dc_left_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x8, avm_highbd_dc_left_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x16, avm_highbd_dc_left_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x32, avm_highbd_dc_left_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x64, avm_highbd_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x8, avm_highbd_dc_left_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x4, avm_highbd_dc_left_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x16, avm_highbd_dc_left_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x8, avm_highbd_dc_left_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x32, avm_highbd_dc_left_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x16, avm_highbd_dc_left_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x64, avm_highbd_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x32, avm_highbd_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x16, avm_highbd_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x4, avm_highbd_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x32, avm_highbd_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x8, avm_highbd_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x64, avm_highbd_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x16, avm_highbd_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x32, avm_highbd_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x4, avm_highbd_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x64, avm_highbd_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x8, avm_highbd_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x64, avm_highbd_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x4, avm_highbd_dc_left_predictor_64x4_c);
    //avm_highbd_dc_top_predictor
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x4, avm_highbd_dc_top_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x8, avm_highbd_dc_top_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x16, avm_highbd_dc_top_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x32, avm_highbd_dc_top_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x64, avm_highbd_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x8, avm_highbd_dc_top_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x4, avm_highbd_dc_top_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x16, avm_highbd_dc_top_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x8, avm_highbd_dc_top_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x32, avm_highbd_dc_top_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x16, avm_highbd_dc_top_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x64, avm_highbd_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x32, avm_highbd_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x16, avm_highbd_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x4, avm_highbd_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x32, avm_highbd_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x8, avm_highbd_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x64, avm_highbd_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x16, avm_highbd_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x32, avm_highbd_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x4, avm_highbd_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x64, avm_highbd_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x8, avm_highbd_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x64, avm_highbd_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x4, avm_highbd_dc_top_predictor_64x4_c);
    //avm_highbd_dc_predictor
    SET_ONLY_C(avm_highbd_dc_predictor_4x4, avm_highbd_dc_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x8, avm_highbd_dc_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x16, avm_highbd_dc_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x32, avm_highbd_dc_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x64, avm_highbd_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x8, avm_highbd_dc_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x4, avm_highbd_dc_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x16, avm_highbd_dc_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x8, avm_highbd_dc_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x32, avm_highbd_dc_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x16, avm_highbd_dc_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x64, avm_highbd_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x32, avm_highbd_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x16, avm_highbd_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x4, avm_highbd_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x32, avm_highbd_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x8, avm_highbd_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x64, avm_highbd_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x16, avm_highbd_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x32, avm_highbd_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x4, avm_highbd_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x64, avm_highbd_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x8, avm_highbd_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x64, avm_highbd_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x4, avm_highbd_dc_predictor_64x4_c);
    //avm_highbd_ibp_dc_top_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x4, avm_highbd_ibp_dc_top_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x8, avm_highbd_ibp_dc_top_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x16, avm_highbd_ibp_dc_top_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x32, avm_highbd_ibp_dc_top_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x64, avm_highbd_ibp_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x8, avm_highbd_ibp_dc_top_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x4, avm_highbd_ibp_dc_top_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x16, avm_highbd_ibp_dc_top_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x8, avm_highbd_ibp_dc_top_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x32, avm_highbd_ibp_dc_top_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x16, avm_highbd_ibp_dc_top_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x64, avm_highbd_ibp_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x32, avm_highbd_ibp_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x16, avm_highbd_ibp_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x4, avm_highbd_ibp_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x32, avm_highbd_ibp_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x8, avm_highbd_ibp_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x64, avm_highbd_ibp_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x16, avm_highbd_ibp_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x32, avm_highbd_ibp_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x4, avm_highbd_ibp_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x64, avm_highbd_ibp_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x8, avm_highbd_ibp_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x64, avm_highbd_ibp_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x4, avm_highbd_ibp_dc_top_predictor_64x4_c);
    //avm_highbd_ibp_dc_left_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x4, avm_highbd_ibp_dc_left_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x8, avm_highbd_ibp_dc_left_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x16, avm_highbd_ibp_dc_left_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x32, avm_highbd_ibp_dc_left_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x64, avm_highbd_ibp_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x8, avm_highbd_ibp_dc_left_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x4, avm_highbd_ibp_dc_left_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x16, avm_highbd_ibp_dc_left_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x8, avm_highbd_ibp_dc_left_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x32, avm_highbd_ibp_dc_left_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x16, avm_highbd_ibp_dc_left_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x64, avm_highbd_ibp_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x32, avm_highbd_ibp_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x16, avm_highbd_ibp_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x4, avm_highbd_ibp_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x32, avm_highbd_ibp_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x8, avm_highbd_ibp_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x64, avm_highbd_ibp_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x16, avm_highbd_ibp_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x32, avm_highbd_ibp_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x4, avm_highbd_ibp_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x64, avm_highbd_ibp_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x8, avm_highbd_ibp_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x64, avm_highbd_ibp_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x4, avm_highbd_ibp_dc_left_predictor_64x4_c);
    //avm_highbd_ibp_dc_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x4, avm_highbd_ibp_dc_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x8, avm_highbd_ibp_dc_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x16, avm_highbd_ibp_dc_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x32, avm_highbd_ibp_dc_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x64, avm_highbd_ibp_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x8, avm_highbd_ibp_dc_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x4, avm_highbd_ibp_dc_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x16, avm_highbd_ibp_dc_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x8, avm_highbd_ibp_dc_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x32, avm_highbd_ibp_dc_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x16, avm_highbd_ibp_dc_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x64, avm_highbd_ibp_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x32, avm_highbd_ibp_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x16, avm_highbd_ibp_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x4, avm_highbd_ibp_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x32, avm_highbd_ibp_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x8, avm_highbd_ibp_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x64, avm_highbd_ibp_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x16, avm_highbd_ibp_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x32, avm_highbd_ibp_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x4, avm_highbd_ibp_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x64, avm_highbd_ibp_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x8, avm_highbd_ibp_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x64, avm_highbd_ibp_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x4, avm_highbd_ibp_dc_predictor_64x4_c);

    // CDEF direction search / filtering -- ported from AVM.
    SET_NEON(av2_cdef_find_dir, av2_cdef_find_dir_c, av2_cdef_find_dir_neon);
    SET_NEON(av2_cdef_find_dir_dual, av2_cdef_find_dir_dual_c, av2_cdef_find_dir_dual_neon);
    SET_NEON(av2_cdef_filter_16_0, av2_cdef_filter_16_0_c, av2_cdef_filter_16_0_neon);
    SET_NEON(av2_cdef_filter_16_1, av2_cdef_filter_16_1_c, av2_cdef_filter_16_1_neon);
    SET_NEON(av2_cdef_filter_16_2, av2_cdef_filter_16_2_c, av2_cdef_filter_16_2_neon);
    SET_NEON(av2_cdef_filter_16_3, av2_cdef_filter_16_3_c, av2_cdef_filter_16_3_neon);
    SET_NEON(av2_cdef_copy_rect8_16bit_to_16bit, av2_cdef_copy_rect8_16bit_to_16bit_c, av2_cdef_copy_rect8_16bit_to_16bit_neon);

    SET_NEON(av2_cfl_get_luma_subsampling_420_hbd, av2_cfl_get_luma_subsampling_420_hbd_c, av2_cfl_get_luma_subsampling_420_hbd_neon);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_420_hbd_121, av2_cfl_get_luma_subsampling_420_hbd_121_c);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_420_hbd_colocated, av2_cfl_get_luma_subsampling_420_hbd_colocated_c);
    SET_NEON(av2_cfl_get_luma_subsampling_422_hbd, av2_cfl_get_luma_subsampling_422_hbd_c, av2_cfl_get_luma_subsampling_422_hbd_neon);
    SET_NEON(av2_cfl_get_luma_subsampling_444_hbd, av2_cfl_get_luma_subsampling_444_hbd_c, av2_cfl_get_luma_subsampling_444_hbd_neon);
    SET_NEON(av2_cfl_get_predict_hbd_fn, av2_cfl_get_predict_hbd_fn_c, av2_cfl_get_predict_hbd_fn_neon);

    SET_ONLY_C(av2_mhccp_implicit_fetch_neighbor_luma_420, av2_mhccp_implicit_fetch_neighbor_luma_420_c);
    SET_ONLY_C(av2_mhccp_implicit_fetch_neighbor_chroma, av2_mhccp_implicit_fetch_neighbor_chroma_c);
    SET_ONLY_C(av2_mhccp_derive_multi_param_hv, av2_mhccp_derive_multi_param_hv_c);
    SET_ONLY_C(mhccp_predict_hv_hbd, mhccp_predict_hv_hbd_c);

    // CDEF RD search MSE helper, ported from AVM. No NEON kernel exists in AVM.
    SET_ONLY_C(avm_mse_wxh_16bit_highbd, avm_mse_wxh_16bit_highbd_c);
    SET_ONLY_C(avm_highbd_subtract_block, avm_highbd_subtract_block_c);

    SET_ONLY_C(ccso_filter_block_hbd_wo_buf_bo_only, ccso_filter_block_hbd_wo_buf_bo_only_c);
    SET_ONLY_C(ccso_filter_block_hbd_wo_buf, ccso_filter_block_hbd_wo_buf_c);
    SET_ONLY_C(ccso_derive_src_block, ccso_derive_src_block_c);
    SET_ONLY_C(ccso_filter_block_hbd_with_buf_bo_only, ccso_filter_block_hbd_with_buf_bo_only_c);
    SET_ONLY_C(ccso_filter_block_hbd_with_buf, ccso_filter_block_hbd_with_buf_c);
    SET_ONLY_C(compute_distortion_block, compute_distortion_block_c);

    SET_ONLY_C(gdf_set_lap_and_cls_unit, gdf_set_lap_and_cls_unit_c);
    SET_ONLY_C(gdf_inference_unit, gdf_inference_unit_c);
    SET_ONLY_C(gdf_compensation_unit, gdf_compensation_unit_c);

    SET_NEON(av2_txb_init_levels, av2_txb_init_levels_c, av2_txb_init_levels_neon);
    SET_ONLY_C(av2_get_nz_map_contexts, av2_get_nz_map_contexts_c);

    SET_ONLY_C(av2_lossless_fwd_idtx, av2_lossless_fwd_idtx_c);
    SET_ONLY_C(fwd_txfm, fwd_txfm_c);
    SET_ONLY_C(fwd_stxfm, fwd_stxfm_c);
    SET_ONLY_C(av2_highbd_inv_txfm_add, av2_highbd_inv_txfm_add_c);
    SET_ONLY_C(av2_lossless_inv_idtx_add, av2_lossless_inv_idtx_add_c);
    SET_ONLY_C(inv_stxfm, inv_stxfm_c);
    SET_ONLY_C(inv_txfm, inv_txfm_c);
    SET_ONLY_C(av2_accumulate_wienerns_correlation, av2_accumulate_wienerns_correlation_c);
    SET_ONLY_C(avm_highbd_8_mse16x16, avm_highbd_8_mse16x16_c);
    SET_ONLY_C(av2_tx_cache_hash, av2_tx_cache_hash_c);
    SET_ONLY_C(av2_fwd_cross_chroma_tx_block, av2_fwd_cross_chroma_tx_block_c);
    SET_ONLY_C(av2_highbd_block_error, av2_highbd_block_error_c);
    SET_ONLY_C(av2_dip_matrix_multiplication, av2_dip_matrix_multiplication_c);
    SET_ONLY_C(resample_output, resample_output_c);
    SET_ONLY_C(avm_highbd_quantize_b, avm_highbd_quantize_b_c);
    SET_ONLY_C(avm_sum_squares_2d_i16, avm_sum_squares_2d_i16_c);
    SET_ONLY_C(avm_sum_squares_i32, avm_sum_squares_i32_c);
    SET_ONLY_C(avm_sum_sse_2d_i16, avm_sum_sse_2d_i16_c);
#else
    SET_ONLY_C(av2_highbd_convolve_2d_sr, av2_highbd_convolve_2d_sr_c);
    SET_ONLY_C(av2_build_compound_diffwtd_mask_d16, av2_build_compound_diffwtd_mask_d16_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_2d, av2_highbd_cwp_convolve_2d_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_2d_copy, av2_highbd_cwp_convolve_2d_copy_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_x, av2_highbd_cwp_convolve_x_c);
    SET_ONLY_C(av2_highbd_cwp_convolve_y, av2_highbd_cwp_convolve_y_c);
    SET_ONLY_C(av2_make_bawp_block, av2_make_bawp_block_c);
    SET_ONLY_C(av2_highbd_convolve_x_sr, av2_highbd_convolve_x_sr_c);
    SET_ONLY_C(av2_highbd_convolve_y_sr, av2_highbd_convolve_y_sr_c);
    SET_ONLY_C(avm_highbd_convolve8_horiz, avm_highbd_convolve8_horiz_c);
    SET_ONLY_C(avm_highbd_convolve8_vert, avm_highbd_convolve8_vert_c);
    SET_ONLY_C(avm_highbd_convolve_copy, avm_highbd_convolve_copy_c);
    SET_ONLY_C(avm_highbd_upsampled_pred, avm_highbd_upsampled_pred_c);
    SET_ONLY_C(avm_highbd_comp_avg_upsampled_pred, avm_highbd_comp_avg_upsampled_pred_c);
    SET_ONLY_C(avm_highbd_sad8x8, avm_highbd_sad8x8_c);
    SET_ONLY_C(avm_highbd_sad8x16, avm_highbd_sad8x16_c);
    SET_ONLY_C(avm_highbd_sad16x8, avm_highbd_sad16x8_c);
    SET_ONLY_C(avm_highbd_sad16x16, avm_highbd_sad16x16_c);
    SET_ONLY_C(avm_highbd_sad32x32, avm_highbd_sad32x32_c);
    SET_ONLY_C(avm_highbd_sad16x4, avm_highbd_sad16x4_c);
    SET_ONLY_C(avm_highbd_sad16x32, avm_highbd_sad16x32_c);
    SET_ONLY_C(avm_highbd_sad16x64, avm_highbd_sad16x64_c);
    SET_ONLY_C(avm_highbd_sad32x4, avm_highbd_sad32x4_c);
    SET_ONLY_C(avm_highbd_sad32x8, avm_highbd_sad32x8_c);
    SET_ONLY_C(avm_highbd_sad32x16, avm_highbd_sad32x16_c);
    SET_ONLY_C(avm_highbd_sad32x64, avm_highbd_sad32x64_c);
    SET_ONLY_C(avm_highbd_sad8x4, avm_highbd_sad8x4_c);
    SET_ONLY_C(avm_highbd_sad8x32, avm_highbd_sad8x32_c);
    SET_ONLY_C(avm_highbd_sad8x64, avm_highbd_sad8x64_c);
    SET_ONLY_C(avm_highbd_sad4x4, avm_highbd_sad4x4_c);
    SET_ONLY_C(avm_highbd_sad4x8, avm_highbd_sad4x8_c);
    SET_ONLY_C(avm_highbd_sad4x16, avm_highbd_sad4x16_c);
    SET_ONLY_C(avm_highbd_sad4x32, avm_highbd_sad4x32_c);
    SET_ONLY_C(avm_highbd_sad64x8, avm_highbd_sad64x8_c);
    SET_ONLY_C(avm_highbd_sad64x16, avm_highbd_sad64x16_c);
    SET_ONLY_C(avm_highbd_sad64x32, avm_highbd_sad64x32_c);
    SET_ONLY_C(avm_highbd_sad64x64, avm_highbd_sad64x64_c);
    SET_ONLY_C(avm_highbd_sad64x128, avm_highbd_sad64x128_c);
    SET_ONLY_C(avm_highbd_sad128x64, avm_highbd_sad128x64_c);
    SET_ONLY_C(avm_highbd_sad128x128, avm_highbd_sad128x128_c);
    SET_ONLY_C(avm_highbd_sad128x256, avm_highbd_sad128x256_c);
    SET_ONLY_C(avm_highbd_sad256x128, avm_highbd_sad256x128_c);
    SET_ONLY_C(avm_highbd_sad256x256, avm_highbd_sad256x256_c);
    SET_ONLY_C(avm_highbd_sad16x4x4d, avm_highbd_sad16x4x4d_c);
    SET_ONLY_C(avm_highbd_sad16x8x4d, avm_highbd_sad16x8x4d_c);
    SET_ONLY_C(avm_highbd_sad16x16x4d, avm_highbd_sad16x16x4d_c);
    SET_ONLY_C(avm_highbd_sad16x32x4d, avm_highbd_sad16x32x4d_c);
    SET_ONLY_C(avm_highbd_sad16x64x4d, avm_highbd_sad16x64x4d_c);
    SET_ONLY_C(avm_highbd_sad32x4x4d, avm_highbd_sad32x4x4d_c);
    SET_ONLY_C(avm_highbd_sad32x8x4d, avm_highbd_sad32x8x4d_c);
    SET_ONLY_C(avm_highbd_sad32x16x4d, avm_highbd_sad32x16x4d_c);
    SET_ONLY_C(avm_highbd_sad32x32x4d, avm_highbd_sad32x32x4d_c);
    SET_ONLY_C(avm_highbd_sad32x64x4d, avm_highbd_sad32x64x4d_c);
    SET_ONLY_C(avm_highbd_sad64x8x4d, avm_highbd_sad64x8x4d_c);
    SET_ONLY_C(avm_highbd_sad64x16x4d, avm_highbd_sad64x16x4d_c);
    SET_ONLY_C(avm_highbd_sad64x32x4d, avm_highbd_sad64x32x4d_c);
    SET_ONLY_C(avm_highbd_sad64x64x4d, avm_highbd_sad64x64x4d_c);
    SET_ONLY_C(avm_highbd_sad64x128x4d, avm_highbd_sad64x128x4d_c);
    SET_ONLY_C(avm_highbd_sad8x4x4d, avm_highbd_sad8x4x4d_c);
    SET_ONLY_C(avm_highbd_sad8x8x4d, avm_highbd_sad8x8x4d_c);
    SET_ONLY_C(avm_highbd_sad8x16x4d, avm_highbd_sad8x16x4d_c);
    SET_ONLY_C(avm_highbd_sad8x32x4d, avm_highbd_sad8x32x4d_c);
    SET_ONLY_C(avm_highbd_sad8x64x4d, avm_highbd_sad8x64x4d_c);
    SET_ONLY_C(avm_highbd_sad128x64x4d, avm_highbd_sad128x64x4d_c);
    SET_ONLY_C(avm_highbd_sad128x128x4d, avm_highbd_sad128x128x4d_c);
    SET_ONLY_C(avm_highbd_sad128x256x4d, avm_highbd_sad128x256x4d_c);
    SET_ONLY_C(avm_highbd_sad256x128x4d, avm_highbd_sad256x128x4d_c);
    SET_ONLY_C(avm_highbd_sad256x256x4d, avm_highbd_sad256x256x4d_c);
    SET_ONLY_C(avm_highbd_sad4x4x4d, avm_highbd_sad4x4x4d_c);
    SET_ONLY_C(avm_highbd_sad4x8x4d, avm_highbd_sad4x8x4d_c);
    SET_ONLY_C(avm_highbd_sad4x16x4d, avm_highbd_sad4x16x4d_c);
    SET_ONLY_C(avm_highbd_sad4x32x4d, avm_highbd_sad4x32x4d_c);
    SET_ONLY_C(av2_get_crc32c_value, av2_get_crc32c_value_c);
    SET_ONLY_C(av2_get_crc32c_rev_value, av2_get_crc32c_rev_value_c);
    SET_ONLY_C(avm_highbd_sad12x12, avm_highbd_sad12x12_c);
    SET_ONLY_C(avm_highbd_sad20x12, avm_highbd_sad20x12_c);
    SET_ONLY_C(avm_highbd_sad12x20, avm_highbd_sad12x20_c);
    SET_ONLY_C(avm_highbd_sad20x20, avm_highbd_sad20x20_c);
    SET_ONLY_C(avm_highbd_sad8x8_ds, avm_highbd_sad8x8_ds_c);
    SET_ONLY_C(avm_highbd_sad16x8_ds, avm_highbd_sad16x8_ds_c);
    SET_ONLY_C(avm_highbd_sad8x16_ds, avm_highbd_sad8x16_ds_c);
    SET_ONLY_C(avm_highbd_sad16x16_ds, avm_highbd_sad16x16_ds_c);
    SET_ONLY_C(avm_highbd_sad12x12_ds, avm_highbd_sad12x12_ds_c);
    SET_ONLY_C(avm_highbd_sad20x12_ds, avm_highbd_sad20x12_ds_c);
    SET_ONLY_C(avm_highbd_sad12x20_ds, avm_highbd_sad12x20_ds_c);
    SET_ONLY_C(avm_highbd_sad20x20_ds, avm_highbd_sad20x20_ds_c);
    SET_ONLY_C(refinemv_highbd_pad_mc_border, refinemv_highbd_pad_mc_border_c);
    SET_ONLY_C(av2_bicubic_grad_interpolation_highbd, av2_bicubic_grad_interpolation_highbd_c);
    SET_ONLY_C(av2_opfl_mv_refinement_nxn, av2_opfl_mv_refinement_nxn_c);
    SET_ONLY_C(av2_opfl_mv_refinement_8x8, av2_opfl_mv_refinement_8x8_c);
    SET_ONLY_C(av2_copy_pred_array_highbd, av2_copy_pred_array_highbd_c);
    SET_ONLY_C(avm_highbd_blend_a64_d16_mask, avm_highbd_blend_a64_d16_mask_c);
    SET_ONLY_C(avm_highbd_blend_a64_mask, avm_highbd_blend_a64_mask_c);
    SET_ONLY_C(av2_interp_cubic_rate_dist, av2_interp_cubic_rate_dist_c);
    SET_ONLY_C(calc_wienerns_ds_luma_420, calc_wienerns_ds_luma_420_c);
    SET_ONLY_C(av2_convolve_symmetric_highbd, av2_convolve_symmetric_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_subtract_center_highbd, av2_convolve_symmetric_subtract_center_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_blk8x8_highbd, av2_convolve_symmetric_blk8x8_highbd_c);
    SET_ONLY_C(av2_convolve_mixedsymmetric_highbd, av2_convolve_mixedsymmetric_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_dual_highbd, av2_convolve_symmetric_dual_highbd_c);
    SET_ONLY_C(av2_convolve_symmetric_dual_subtract_center_highbd, av2_convolve_symmetric_dual_subtract_center_highbd_c);
    SET_ONLY_C(fill_directional_feature_buffers_highbd, fill_directional_feature_buffers_highbd_c);
    SET_ONLY_C(av2_fill_directional_feature_accumulators, av2_fill_directional_feature_accumulators_c);
    SET_ONLY_C(av2_fill_tskip_feature_accumulator, av2_fill_tskip_feature_accumulator_c);
    SET_ONLY_C(av2_fill_tskip_sum_buffer, av2_fill_tskip_sum_buffer_c);
    SET_ONLY_C(svt_aom_blend_a64_mask, svt_aom_blend_a64_mask_c);
    SET_ONLY_C(svt_aom_lowbd_blend_a64_d16_mask, svt_aom_lowbd_blend_a64_d16_mask_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_blend_a64_mask, svt_aom_highbd_blend_a64_mask_c);
    SET_ONLY_C(svt_aom_highbd_blend_a64_d16_mask, svt_aom_highbd_blend_a64_d16_mask_c);
#endif
    SET_ONLY_C(svt_av2_filter_intra_edge_high, svt_av2_filter_intra_edge_high_c);
    SET_ONLY_C(svt_av2_filter_intra_edge, svt_av2_filter_intra_edge_c);
    SET_ONLY_C(svt_av2_upsample_intra_edge, svt_av2_upsample_intra_edge_c);
    SET_ONLY_C(svt_av2_build_compound_diffwtd_mask_d16, svt_av2_build_compound_diffwtd_mask_d16_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif
    SET_ONLY_C(svt_av2_inv_txfm2d_add_4x4, svt_av2_inv_txfm2d_add_4x4_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_4x8, svt_av2_inv_txfm2d_add_4x8_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_4x16, svt_av2_inv_txfm2d_add_4x16_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_8x4, svt_av2_inv_txfm2d_add_8x4_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_8x8, svt_av2_inv_txfm2d_add_8x8_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_8x16, svt_av2_inv_txfm2d_add_8x16_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_8x32, svt_av2_inv_txfm2d_add_8x32_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_16x4, svt_av2_inv_txfm2d_add_16x4_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_16x8, svt_av2_inv_txfm2d_add_16x8_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_16x16, svt_av2_inv_txfm2d_add_16x16_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_16x32, svt_av2_inv_txfm2d_add_16x32_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_16x64, svt_av2_inv_txfm2d_add_16x64_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_32x8, svt_av2_inv_txfm2d_add_32x8_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_32x16, svt_av2_inv_txfm2d_add_32x16_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_32x32, svt_av2_inv_txfm2d_add_32x32_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_32x64, svt_av2_inv_txfm2d_add_32x64_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_64x16, svt_av2_inv_txfm2d_add_64x16_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_64x32, svt_av2_inv_txfm2d_add_64x32_c);
    SET_ONLY_C(svt_av2_inv_txfm2d_add_64x64, svt_av2_inv_txfm2d_add_64x64_c);
    SET_ONLY_C(svt_av2_inv_txfm_add, svt_av2_inv_txfm_add_c);
    SET_ONLY_C(svt_compressed_packmsb, svt_compressed_packmsb_c);
    SET_ONLY_C(svt_convert_8bit_to_16bit, svt_convert_8bit_to_16bit_c);
    SET_ONLY_C(svt_convert_16bit_to_8bit, svt_convert_16bit_to_8bit_c);
    SET_ONLY_C(svt_pack2d_16_bit_src_mul4, svt_enc_msb_pack2_d);
    SET_ONLY_C(svt_aom_un_pack2d_16_bit_src_mul4, svt_enc_msb_un_pack2_d);
    SET_ONLY_C(svt_full_distortion_kernel_cbf_zero32_bits, svt_full_distortion_kernel_cbf_zero32_bits_c);
    SET_ONLY_C(svt_full_distortion_kernel32_bits, svt_full_distortion_kernel32_bits_c);
    SET_ONLY_C(svt_spatial_full_distortion_kernel, svt_spatial_full_distortion_kernel_c);
    SET_ONLY_C(svt_full_distortion_kernel16_bits, svt_full_distortion_kernel16_bits_c);
    SET_ONLY_C(svt_residual_kernel8bit, svt_residual_kernel8bit_c);
    SET_ONLY_C(svt_residual_kernel16bit, svt_residual_kernel16bit_c);
    SET_ONLY_C(av2_cwp_sse_from_residuals, av2_cwp_sse_from_residuals_c);
    SET_ONLY_C(svt_av2_convolve_2d_scale, svt_av2_convolve_2d_scale_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_convolve_y_sr, svt_av2_highbd_convolve_y_sr_c);
    SET_ONLY_C(svt_av2_highbd_convolve_2d_sr, svt_av2_highbd_convolve_2d_sr_c);
    SET_ONLY_C(svt_av2_highbd_convolve_2d_scale, svt_av2_highbd_convolve_2d_scale_c);
    SET_ONLY_C(svt_av2_highbd_convolve_2d_copy_sr, svt_av2_highbd_convolve_2d_copy_sr_c);
    SET_ONLY_C(svt_av2_highbd_jnt_convolve_2d, svt_av2_highbd_jnt_convolve_2d_c);
    SET_ONLY_C(svt_av2_highbd_jnt_convolve_2d_copy, svt_av2_highbd_jnt_convolve_2d_copy_c);
    SET_ONLY_C(svt_av2_highbd_jnt_convolve_x, svt_av2_highbd_jnt_convolve_x_c);
    SET_ONLY_C(svt_av2_highbd_jnt_convolve_y, svt_av2_highbd_jnt_convolve_y_c);
    SET_ONLY_C(svt_av2_highbd_convolve_x_sr, svt_av2_highbd_convolve_x_sr_c);
#endif
    SET_ONLY_C(svt_av2_convolve_2d_sr, svt_av2_convolve_2d_sr_c);
    SET_ONLY_C(svt_av2_convolve_2d_copy_sr, svt_av2_convolve_2d_copy_sr_c);
    SET_ONLY_C(svt_av2_convolve_x_sr, svt_av2_convolve_x_sr_c);
    SET_ONLY_C(svt_av2_convolve_y_sr, svt_av2_convolve_y_sr_c);
    SET_ONLY_C(svt_av2_jnt_convolve_2d, svt_av2_jnt_convolve_2d_c);
    SET_ONLY_C(svt_av2_jnt_convolve_2d_copy, svt_av2_jnt_convolve_2d_copy_c);
    SET_ONLY_C(svt_av2_jnt_convolve_x, svt_av2_jnt_convolve_x_c);
    SET_ONLY_C(svt_av2_jnt_convolve_y, svt_av2_jnt_convolve_y_c);
    SET_ONLY_C(svt_aom_convolve8_horiz, svt_aom_convolve8_horiz_c);
    SET_ONLY_C(svt_aom_convolve8_vert, svt_aom_convolve8_vert_c);
    SET_ONLY_C(svt_av2_build_compound_diffwtd_mask, svt_av2_build_compound_diffwtd_mask_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_build_compound_diffwtd_mask_highbd, svt_av2_build_compound_diffwtd_mask_highbd_c);
#endif
    SET_ONLY_C(svt_av2_wedge_sse_from_residuals, svt_av2_wedge_sse_from_residuals_c);
    SET_ONLY_C(svt_aom_subtract_block, svt_aom_subtract_block_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_subtract_block, svt_aom_highbd_subtract_block_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_4x4, svt_aom_highbd_smooth_v_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_4x8, svt_aom_highbd_smooth_v_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_4x16, svt_aom_highbd_smooth_v_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_8x4, svt_aom_highbd_smooth_v_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_8x8, svt_aom_highbd_smooth_v_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_8x16, svt_aom_highbd_smooth_v_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_8x32, svt_aom_highbd_smooth_v_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_16x4, svt_aom_highbd_smooth_v_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_16x8, svt_aom_highbd_smooth_v_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_16x16, svt_aom_highbd_smooth_v_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_16x32, svt_aom_highbd_smooth_v_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_16x64, svt_aom_highbd_smooth_v_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_32x8, svt_aom_highbd_smooth_v_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_32x16, svt_aom_highbd_smooth_v_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_32x32, svt_aom_highbd_smooth_v_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_32x64, svt_aom_highbd_smooth_v_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_64x16, svt_aom_highbd_smooth_v_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_64x32, svt_aom_highbd_smooth_v_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_v_predictor_64x64, svt_aom_highbd_smooth_v_predictor_64x64_c);
#endif
    SET_ONLY_C(svt_av2_dr_prediction_z1, svt_av2_dr_prediction_z1_c);
    SET_ONLY_C(svt_av2_dr_prediction_z2, svt_av2_dr_prediction_z2_c);
    SET_ONLY_C(svt_av2_dr_prediction_z3, svt_av2_dr_prediction_z3_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_dr_prediction_z1, svt_av2_highbd_dr_prediction_z1_c);
    SET_ONLY_C(svt_av2_highbd_dr_prediction_z2, svt_av2_highbd_dr_prediction_z2_c);
    SET_ONLY_C(svt_av2_highbd_dr_prediction_z3, svt_av2_highbd_dr_prediction_z3_c);
#endif
    SET_ONLY_C(av2_highbd_dr_prediction_z1, av2_highbd_dr_prediction_z1_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z2, av2_highbd_dr_prediction_z2_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z3, av2_highbd_dr_prediction_z3_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z1_idif, av2_highbd_dr_prediction_z1_idif_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z2_idif, av2_highbd_dr_prediction_z2_idif_c);
    SET_ONLY_C(av2_highbd_dr_prediction_z3_idif, av2_highbd_dr_prediction_z3_idif_c);
    SET_ONLY_C(svt_aom_paeth_predictor_4x4, svt_aom_paeth_predictor_4x4_c);
    SET_ONLY_C(svt_aom_paeth_predictor_4x8, svt_aom_paeth_predictor_4x8_c);
    SET_ONLY_C(svt_aom_paeth_predictor_4x16, svt_aom_paeth_predictor_4x16_c);
    SET_ONLY_C(svt_aom_paeth_predictor_8x4, svt_aom_paeth_predictor_8x4_c);
    SET_ONLY_C(svt_aom_paeth_predictor_8x8, svt_aom_paeth_predictor_8x8_c);
    SET_ONLY_C(svt_aom_paeth_predictor_8x16, svt_aom_paeth_predictor_8x16_c);
    SET_ONLY_C(svt_aom_paeth_predictor_8x32, svt_aom_paeth_predictor_8x32_c);
    SET_ONLY_C(svt_aom_paeth_predictor_16x4, svt_aom_paeth_predictor_16x4_c);
    SET_ONLY_C(svt_aom_paeth_predictor_16x8, svt_aom_paeth_predictor_16x8_c);
    SET_ONLY_C(svt_aom_paeth_predictor_16x16, svt_aom_paeth_predictor_16x16_c);
    SET_ONLY_C(svt_aom_paeth_predictor_16x32, svt_aom_paeth_predictor_16x32_c);
    SET_ONLY_C(svt_aom_paeth_predictor_16x64, svt_aom_paeth_predictor_16x64_c);
    SET_ONLY_C(svt_aom_paeth_predictor_32x8, svt_aom_paeth_predictor_32x8_c);
    SET_ONLY_C(svt_aom_paeth_predictor_32x16, svt_aom_paeth_predictor_32x16_c);
    SET_ONLY_C(svt_aom_paeth_predictor_32x32, svt_aom_paeth_predictor_32x32_c);
    SET_ONLY_C(svt_aom_paeth_predictor_32x64, svt_aom_paeth_predictor_32x64_c);
    SET_ONLY_C(svt_aom_paeth_predictor_64x16, svt_aom_paeth_predictor_64x16_c);
    SET_ONLY_C(svt_aom_paeth_predictor_64x32, svt_aom_paeth_predictor_64x32_c);
    SET_ONLY_C(svt_aom_paeth_predictor_64x64, svt_aom_paeth_predictor_64x64_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_4x4, svt_aom_highbd_paeth_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_4x8, svt_aom_highbd_paeth_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_4x16, svt_aom_highbd_paeth_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_8x4, svt_aom_highbd_paeth_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_8x8, svt_aom_highbd_paeth_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_8x16, svt_aom_highbd_paeth_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_8x32, svt_aom_highbd_paeth_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_16x4, svt_aom_highbd_paeth_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_16x8, svt_aom_highbd_paeth_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_16x16, svt_aom_highbd_paeth_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_16x32, svt_aom_highbd_paeth_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_16x64, svt_aom_highbd_paeth_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_32x8, svt_aom_highbd_paeth_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_32x16, svt_aom_highbd_paeth_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_32x32, svt_aom_highbd_paeth_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_32x64, svt_aom_highbd_paeth_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_64x16, svt_aom_highbd_paeth_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_64x32, svt_aom_highbd_paeth_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_paeth_predictor_64x64, svt_aom_highbd_paeth_predictor_64x64_c);
#endif
    SET_ONLY_C(svt_aom_sum_squares_i16, svt_aom_sum_squares_i16_c);
    SET_ONLY_C(svt_aom_dc_predictor_4x4, svt_aom_dc_predictor_4x4_c);
    SET_ONLY_C(svt_aom_dc_predictor_4x8, svt_aom_dc_predictor_4x8_c);
    SET_ONLY_C(svt_aom_dc_predictor_4x16, svt_aom_dc_predictor_4x16_c);
    SET_ONLY_C(svt_aom_dc_predictor_8x4, svt_aom_dc_predictor_8x4_c);
    SET_ONLY_C(svt_aom_dc_predictor_8x8, svt_aom_dc_predictor_8x8_c);
    SET_ONLY_C(svt_aom_dc_predictor_8x16, svt_aom_dc_predictor_8x16_c);
    SET_ONLY_C(svt_aom_dc_predictor_8x32, svt_aom_dc_predictor_8x32_c);
    SET_ONLY_C(svt_aom_dc_predictor_16x4, svt_aom_dc_predictor_16x4_c);
    SET_ONLY_C(svt_aom_dc_predictor_16x8, svt_aom_dc_predictor_16x8_c);
    SET_ONLY_C(svt_aom_dc_predictor_16x16, svt_aom_dc_predictor_16x16_c);
    SET_ONLY_C(svt_aom_dc_predictor_16x32, svt_aom_dc_predictor_16x32_c);
    SET_ONLY_C(svt_aom_dc_predictor_16x64, svt_aom_dc_predictor_16x64_c);
    SET_ONLY_C(svt_aom_dc_predictor_32x8, svt_aom_dc_predictor_32x8_c);
    SET_ONLY_C(svt_aom_dc_predictor_32x16, svt_aom_dc_predictor_32x16_c);
    SET_ONLY_C(svt_aom_dc_predictor_32x32, svt_aom_dc_predictor_32x32_c);
    SET_ONLY_C(svt_aom_dc_predictor_32x64, svt_aom_dc_predictor_32x64_c);
    SET_ONLY_C(svt_aom_dc_predictor_64x16, svt_aom_dc_predictor_64x16_c);
    SET_ONLY_C(svt_aom_dc_predictor_64x32, svt_aom_dc_predictor_64x32_c);
    SET_ONLY_C(svt_aom_dc_predictor_64x64, svt_aom_dc_predictor_64x64_c);

    SET_ONLY_C(svt_aom_dc_top_predictor_4x4, svt_aom_dc_top_predictor_4x4_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_4x8, svt_aom_dc_top_predictor_4x8_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_4x16, svt_aom_dc_top_predictor_4x16_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_8x4, svt_aom_dc_top_predictor_8x4_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_8x8, svt_aom_dc_top_predictor_8x8_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_8x16, svt_aom_dc_top_predictor_8x16_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_8x32, svt_aom_dc_top_predictor_8x32_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_16x4, svt_aom_dc_top_predictor_16x4_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_16x8, svt_aom_dc_top_predictor_16x8_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_16x16, svt_aom_dc_top_predictor_16x16_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_16x32, svt_aom_dc_top_predictor_16x32_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_16x64, svt_aom_dc_top_predictor_16x64_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_32x8, svt_aom_dc_top_predictor_32x8_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_32x16, svt_aom_dc_top_predictor_32x16_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_32x32, svt_aom_dc_top_predictor_32x32_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_32x64, svt_aom_dc_top_predictor_32x64_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_64x16, svt_aom_dc_top_predictor_64x16_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_64x32, svt_aom_dc_top_predictor_64x32_c);
    SET_ONLY_C(svt_aom_dc_top_predictor_64x64, svt_aom_dc_top_predictor_64x64_c);

    SET_ONLY_C(svt_aom_dc_left_predictor_4x4, svt_aom_dc_left_predictor_4x4_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_4x8, svt_aom_dc_left_predictor_4x8_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_4x16, svt_aom_dc_left_predictor_4x16_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_8x4, svt_aom_dc_left_predictor_8x4_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_8x8, svt_aom_dc_left_predictor_8x8_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_8x16, svt_aom_dc_left_predictor_8x16_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_8x32, svt_aom_dc_left_predictor_8x32_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_16x4, svt_aom_dc_left_predictor_16x4_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_16x8, svt_aom_dc_left_predictor_16x8_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_16x16, svt_aom_dc_left_predictor_16x16_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_16x32, svt_aom_dc_left_predictor_16x32_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_16x64, svt_aom_dc_left_predictor_16x64_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_32x8, svt_aom_dc_left_predictor_32x8_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_32x16, svt_aom_dc_left_predictor_32x16_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_32x32, svt_aom_dc_left_predictor_32x32_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_32x64, svt_aom_dc_left_predictor_32x64_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_64x16, svt_aom_dc_left_predictor_64x16_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_64x32, svt_aom_dc_left_predictor_64x32_c);
    SET_ONLY_C(svt_aom_dc_left_predictor_64x64, svt_aom_dc_left_predictor_64x64_c);

    SET_ONLY_C(svt_aom_dc_128_predictor_4x4, svt_aom_dc_128_predictor_4x4_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_4x8, svt_aom_dc_128_predictor_4x8_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_4x16, svt_aom_dc_128_predictor_4x16_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_8x4, svt_aom_dc_128_predictor_8x4_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_8x8, svt_aom_dc_128_predictor_8x8_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_8x16, svt_aom_dc_128_predictor_8x16_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_8x32, svt_aom_dc_128_predictor_8x32_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_16x4, svt_aom_dc_128_predictor_16x4_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_16x8, svt_aom_dc_128_predictor_16x8_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_16x16, svt_aom_dc_128_predictor_16x16_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_16x32, svt_aom_dc_128_predictor_16x32_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_16x64, svt_aom_dc_128_predictor_16x64_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_32x8, svt_aom_dc_128_predictor_32x8_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_32x16, svt_aom_dc_128_predictor_32x16_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_32x32, svt_aom_dc_128_predictor_32x32_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_32x64, svt_aom_dc_128_predictor_32x64_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_64x16, svt_aom_dc_128_predictor_64x16_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_64x32, svt_aom_dc_128_predictor_64x32_c);
    SET_ONLY_C(svt_aom_dc_128_predictor_64x64, svt_aom_dc_128_predictor_64x64_c);

    SET_ONLY_C(svt_aom_smooth_h_predictor_4x4, svt_aom_smooth_h_predictor_4x4_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_4x8, svt_aom_smooth_h_predictor_4x8_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_4x16, svt_aom_smooth_h_predictor_4x16_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_8x4, svt_aom_smooth_h_predictor_8x4_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_8x8, svt_aom_smooth_h_predictor_8x8_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_8x16, svt_aom_smooth_h_predictor_8x16_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_8x32, svt_aom_smooth_h_predictor_8x32_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_16x4, svt_aom_smooth_h_predictor_16x4_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_16x8, svt_aom_smooth_h_predictor_16x8_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_16x16, svt_aom_smooth_h_predictor_16x16_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_16x32, svt_aom_smooth_h_predictor_16x32_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_16x64, svt_aom_smooth_h_predictor_16x64_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_32x8, svt_aom_smooth_h_predictor_32x8_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_32x16, svt_aom_smooth_h_predictor_32x16_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_32x32, svt_aom_smooth_h_predictor_32x32_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_32x64, svt_aom_smooth_h_predictor_32x64_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_64x16, svt_aom_smooth_h_predictor_64x16_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_64x32, svt_aom_smooth_h_predictor_64x32_c);
    SET_ONLY_C(svt_aom_smooth_h_predictor_64x64, svt_aom_smooth_h_predictor_64x64_c);

    SET_ONLY_C(svt_aom_smooth_v_predictor_4x4, svt_aom_smooth_v_predictor_4x4_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_4x8, svt_aom_smooth_v_predictor_4x8_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_4x16, svt_aom_smooth_v_predictor_4x16_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_8x4, svt_aom_smooth_v_predictor_8x4_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_8x8, svt_aom_smooth_v_predictor_8x8_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_8x16, svt_aom_smooth_v_predictor_8x16_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_8x32, svt_aom_smooth_v_predictor_8x32_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_16x4, svt_aom_smooth_v_predictor_16x4_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_16x8, svt_aom_smooth_v_predictor_16x8_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_16x16, svt_aom_smooth_v_predictor_16x16_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_16x32, svt_aom_smooth_v_predictor_16x32_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_16x64, svt_aom_smooth_v_predictor_16x64_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_32x8, svt_aom_smooth_v_predictor_32x8_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_32x16, svt_aom_smooth_v_predictor_32x16_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_32x32, svt_aom_smooth_v_predictor_32x32_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_32x64, svt_aom_smooth_v_predictor_32x64_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_64x16, svt_aom_smooth_v_predictor_64x16_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_64x32, svt_aom_smooth_v_predictor_64x32_c);
    SET_ONLY_C(svt_aom_smooth_v_predictor_64x64, svt_aom_smooth_v_predictor_64x64_c);

    SET_ONLY_C(svt_aom_smooth_predictor_4x4, svt_aom_smooth_predictor_4x4_c);
    SET_ONLY_C(svt_aom_smooth_predictor_4x8, svt_aom_smooth_predictor_4x8_c);
    SET_ONLY_C(svt_aom_smooth_predictor_4x16, svt_aom_smooth_predictor_4x16_c);
    SET_ONLY_C(svt_aom_smooth_predictor_8x4, svt_aom_smooth_predictor_8x4_c);
    SET_ONLY_C(svt_aom_smooth_predictor_8x8, svt_aom_smooth_predictor_8x8_c);
    SET_ONLY_C(svt_aom_smooth_predictor_8x16, svt_aom_smooth_predictor_8x16_c);
    SET_ONLY_C(svt_aom_smooth_predictor_8x32, svt_aom_smooth_predictor_8x32_c);
    SET_ONLY_C(svt_aom_smooth_predictor_16x4, svt_aom_smooth_predictor_16x4_c);
    SET_ONLY_C(svt_aom_smooth_predictor_16x8, svt_aom_smooth_predictor_16x8_c);
    SET_ONLY_C(svt_aom_smooth_predictor_16x16, svt_aom_smooth_predictor_16x16_c);
    SET_ONLY_C(svt_aom_smooth_predictor_16x32, svt_aom_smooth_predictor_16x32_c);
    SET_ONLY_C(svt_aom_smooth_predictor_16x64, svt_aom_smooth_predictor_16x64_c);
    SET_ONLY_C(svt_aom_smooth_predictor_32x8, svt_aom_smooth_predictor_32x8_c);
    SET_ONLY_C(svt_aom_smooth_predictor_32x16, svt_aom_smooth_predictor_32x16_c);
    SET_ONLY_C(svt_aom_smooth_predictor_32x32, svt_aom_smooth_predictor_32x32_c);
    SET_ONLY_C(svt_aom_smooth_predictor_32x64, svt_aom_smooth_predictor_32x64_c);
    SET_ONLY_C(svt_aom_smooth_predictor_64x16, svt_aom_smooth_predictor_64x16_c);
    SET_ONLY_C(svt_aom_smooth_predictor_64x32, svt_aom_smooth_predictor_64x32_c);
    SET_ONLY_C(svt_aom_smooth_predictor_64x64, svt_aom_smooth_predictor_64x64_c);

    SET_ONLY_C(svt_aom_v_predictor_4x4, svt_aom_v_predictor_4x4_c);
    SET_ONLY_C(svt_aom_v_predictor_4x8, svt_aom_v_predictor_4x8_c);
    SET_ONLY_C(svt_aom_v_predictor_4x16, svt_aom_v_predictor_4x16_c);
    SET_ONLY_C(svt_aom_v_predictor_8x4, svt_aom_v_predictor_8x4_c);
    SET_ONLY_C(svt_aom_v_predictor_8x8, svt_aom_v_predictor_8x8_c);
    SET_ONLY_C(svt_aom_v_predictor_8x16, svt_aom_v_predictor_8x16_c);
    SET_ONLY_C(svt_aom_v_predictor_8x32, svt_aom_v_predictor_8x32_c);
    SET_ONLY_C(svt_aom_v_predictor_16x4, svt_aom_v_predictor_16x4_c);
    SET_ONLY_C(svt_aom_v_predictor_16x8, svt_aom_v_predictor_16x8_c);
    SET_ONLY_C(svt_aom_v_predictor_16x16, svt_aom_v_predictor_16x16_c);
    SET_ONLY_C(svt_aom_v_predictor_16x32, svt_aom_v_predictor_16x32_c);
    SET_ONLY_C(svt_aom_v_predictor_16x64, svt_aom_v_predictor_16x64_c);
    SET_ONLY_C(svt_aom_v_predictor_32x8, svt_aom_v_predictor_32x8_c);
    SET_ONLY_C(svt_aom_v_predictor_32x16, svt_aom_v_predictor_32x16_c);
    SET_ONLY_C(svt_aom_v_predictor_32x32, svt_aom_v_predictor_32x32_c);
    SET_ONLY_C(svt_aom_v_predictor_32x64, svt_aom_v_predictor_32x64_c);
    SET_ONLY_C(svt_aom_v_predictor_64x16, svt_aom_v_predictor_64x16_c);
    SET_ONLY_C(svt_aom_v_predictor_64x32, svt_aom_v_predictor_64x32_c);
    SET_ONLY_C(svt_aom_v_predictor_64x64, svt_aom_v_predictor_64x64_c);

    SET_ONLY_C(svt_aom_h_predictor_4x4, svt_aom_h_predictor_4x4_c);
    SET_ONLY_C(svt_aom_h_predictor_4x8, svt_aom_h_predictor_4x8_c);
    SET_ONLY_C(svt_aom_h_predictor_4x16, svt_aom_h_predictor_4x16_c);
    SET_ONLY_C(svt_aom_h_predictor_8x4, svt_aom_h_predictor_8x4_c);
    SET_ONLY_C(svt_aom_h_predictor_8x8, svt_aom_h_predictor_8x8_c);
    SET_ONLY_C(svt_aom_h_predictor_8x16, svt_aom_h_predictor_8x16_c);
    SET_ONLY_C(svt_aom_h_predictor_8x32, svt_aom_h_predictor_8x32_c);
    SET_ONLY_C(svt_aom_h_predictor_16x4, svt_aom_h_predictor_16x4_c);
    SET_ONLY_C(svt_aom_h_predictor_16x8, svt_aom_h_predictor_16x8_c);
    SET_ONLY_C(svt_aom_h_predictor_16x16, svt_aom_h_predictor_16x16_c);
    SET_ONLY_C(svt_aom_h_predictor_16x32, svt_aom_h_predictor_16x32_c);
    SET_ONLY_C(svt_aom_h_predictor_16x64, svt_aom_h_predictor_16x64_c);
    SET_ONLY_C(svt_aom_h_predictor_32x8, svt_aom_h_predictor_32x8_c);
    SET_ONLY_C(svt_aom_h_predictor_32x16, svt_aom_h_predictor_32x16_c);
    SET_ONLY_C(svt_aom_h_predictor_32x32, svt_aom_h_predictor_32x32_c);
    SET_ONLY_C(svt_aom_h_predictor_32x64, svt_aom_h_predictor_32x64_c);
    SET_ONLY_C(svt_aom_h_predictor_64x16, svt_aom_h_predictor_64x16_c);
    SET_ONLY_C(svt_aom_h_predictor_64x32, svt_aom_h_predictor_64x32_c);
    SET_ONLY_C(svt_aom_h_predictor_64x64, svt_aom_h_predictor_64x64_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_av2_highbd_warp_affine, svt_av2_highbd_warp_affine_c);
#endif
    SET_ONLY_C(svt_av2_warp_affine, svt_av2_warp_affine_c);

    SET_ONLY_C(av2_highbd_warp_affine, av2_highbd_warp_affine_c);
    SET_ONLY_C(av2_ext_highbd_warp_affine, av2_ext_highbd_warp_affine_c);

    // AV2 generic deblocking filter, ported from AVM.
    SET_ONLY_C(avm_highbd_lpf_horizontal_generic, avm_highbd_lpf_horizontal_generic_c);
    SET_ONLY_C(avm_highbd_lpf_vertical_generic, avm_highbd_lpf_vertical_generic_c);

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    // svt_aom_highbd_v_predictor
    SET_ONLY_C(svt_aom_highbd_v_predictor_4x4, svt_aom_highbd_v_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_4x8, svt_aom_highbd_v_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_4x16, svt_aom_highbd_v_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_8x4, svt_aom_highbd_v_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_8x8, svt_aom_highbd_v_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_8x16, svt_aom_highbd_v_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_8x32, svt_aom_highbd_v_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_16x4, svt_aom_highbd_v_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_16x8, svt_aom_highbd_v_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_16x16, svt_aom_highbd_v_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_16x32, svt_aom_highbd_v_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_16x64, svt_aom_highbd_v_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_32x8, svt_aom_highbd_v_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_32x16, svt_aom_highbd_v_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_32x32, svt_aom_highbd_v_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_32x64, svt_aom_highbd_v_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_64x16, svt_aom_highbd_v_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_64x32, svt_aom_highbd_v_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_v_predictor_64x64, svt_aom_highbd_v_predictor_64x64_c);

    //aom_highbd_smooth_predictor
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_4x4, svt_aom_highbd_smooth_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_4x8, svt_aom_highbd_smooth_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_4x16, svt_aom_highbd_smooth_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_8x4, svt_aom_highbd_smooth_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_8x8, svt_aom_highbd_smooth_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_8x16, svt_aom_highbd_smooth_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_8x32, svt_aom_highbd_smooth_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_16x4, svt_aom_highbd_smooth_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_16x8, svt_aom_highbd_smooth_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_16x16, svt_aom_highbd_smooth_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_16x32, svt_aom_highbd_smooth_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_16x64, svt_aom_highbd_smooth_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_32x8, svt_aom_highbd_smooth_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_32x16, svt_aom_highbd_smooth_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_32x32, svt_aom_highbd_smooth_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_32x64, svt_aom_highbd_smooth_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_64x16, svt_aom_highbd_smooth_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_64x32, svt_aom_highbd_smooth_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_predictor_64x64, svt_aom_highbd_smooth_predictor_64x64_c);

    //aom_highbd_smooth_h_predictor
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_4x4, svt_aom_highbd_smooth_h_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_4x8, svt_aom_highbd_smooth_h_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_4x16, svt_aom_highbd_smooth_h_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_8x4, svt_aom_highbd_smooth_h_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_8x8, svt_aom_highbd_smooth_h_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_8x16, svt_aom_highbd_smooth_h_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_8x32, svt_aom_highbd_smooth_h_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_16x4, svt_aom_highbd_smooth_h_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_16x8, svt_aom_highbd_smooth_h_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_16x16, svt_aom_highbd_smooth_h_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_16x32, svt_aom_highbd_smooth_h_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_16x64, svt_aom_highbd_smooth_h_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_32x8, svt_aom_highbd_smooth_h_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_32x16, svt_aom_highbd_smooth_h_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_32x32, svt_aom_highbd_smooth_h_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_32x64, svt_aom_highbd_smooth_h_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_64x16, svt_aom_highbd_smooth_h_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_64x32, svt_aom_highbd_smooth_h_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_smooth_h_predictor_64x64, svt_aom_highbd_smooth_h_predictor_64x64_c);

    //avm_highbd_v_predictor
    SET_ONLY_C(avm_highbd_v_predictor_4x4, avm_highbd_v_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x8, avm_highbd_v_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x16, avm_highbd_v_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x32, avm_highbd_v_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x64, avm_highbd_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x8, avm_highbd_v_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x4, avm_highbd_v_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x16, avm_highbd_v_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x8, avm_highbd_v_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x32, avm_highbd_v_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x16, avm_highbd_v_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x64, avm_highbd_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x32, avm_highbd_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x16, avm_highbd_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x4, avm_highbd_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x32, avm_highbd_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x8, avm_highbd_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_16x64, avm_highbd_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x16, avm_highbd_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x32, avm_highbd_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_v_predictor_32x4, avm_highbd_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_v_predictor_8x64, avm_highbd_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x8, avm_highbd_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_v_predictor_4x64, avm_highbd_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_v_predictor_64x4, avm_highbd_v_predictor_64x4_c);
    //avm_highbd_h_predictor
    SET_ONLY_C(avm_highbd_h_predictor_4x4, avm_highbd_h_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x8, avm_highbd_h_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x16, avm_highbd_h_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x32, avm_highbd_h_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x64, avm_highbd_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x8, avm_highbd_h_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x4, avm_highbd_h_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x16, avm_highbd_h_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x8, avm_highbd_h_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x32, avm_highbd_h_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x16, avm_highbd_h_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x64, avm_highbd_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x32, avm_highbd_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x16, avm_highbd_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x4, avm_highbd_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x32, avm_highbd_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x8, avm_highbd_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_16x64, avm_highbd_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x16, avm_highbd_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x32, avm_highbd_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_h_predictor_32x4, avm_highbd_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_h_predictor_8x64, avm_highbd_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x8, avm_highbd_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_h_predictor_4x64, avm_highbd_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_h_predictor_64x4, avm_highbd_h_predictor_64x4_c);
    //avm_highbd_paeth_predictor
    SET_ONLY_C(avm_highbd_paeth_predictor_4x4, avm_highbd_paeth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x8, avm_highbd_paeth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x16, avm_highbd_paeth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x32, avm_highbd_paeth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x64, avm_highbd_paeth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x8, avm_highbd_paeth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x4, avm_highbd_paeth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x16, avm_highbd_paeth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x8, avm_highbd_paeth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x32, avm_highbd_paeth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x16, avm_highbd_paeth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x64, avm_highbd_paeth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x32, avm_highbd_paeth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x16, avm_highbd_paeth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x4, avm_highbd_paeth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x32, avm_highbd_paeth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x8, avm_highbd_paeth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_16x64, avm_highbd_paeth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x16, avm_highbd_paeth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x32, avm_highbd_paeth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_32x4, avm_highbd_paeth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_8x64, avm_highbd_paeth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x8, avm_highbd_paeth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_4x64, avm_highbd_paeth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_paeth_predictor_64x4, avm_highbd_paeth_predictor_64x4_c);
    //avm_highbd_smooth_predictor
    SET_ONLY_C(avm_highbd_smooth_predictor_4x4, avm_highbd_smooth_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x8, avm_highbd_smooth_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x16, avm_highbd_smooth_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x32, avm_highbd_smooth_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x64, avm_highbd_smooth_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x8, avm_highbd_smooth_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x4, avm_highbd_smooth_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x16, avm_highbd_smooth_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x8, avm_highbd_smooth_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x32, avm_highbd_smooth_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x16, avm_highbd_smooth_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x64, avm_highbd_smooth_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x32, avm_highbd_smooth_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x16, avm_highbd_smooth_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x4, avm_highbd_smooth_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x32, avm_highbd_smooth_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x8, avm_highbd_smooth_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_16x64, avm_highbd_smooth_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x16, avm_highbd_smooth_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x32, avm_highbd_smooth_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_32x4, avm_highbd_smooth_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_8x64, avm_highbd_smooth_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x8, avm_highbd_smooth_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_4x64, avm_highbd_smooth_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_predictor_64x4, avm_highbd_smooth_predictor_64x4_c);
    //avm_highbd_smooth_v_predictor
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x4, avm_highbd_smooth_v_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x8, avm_highbd_smooth_v_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x16, avm_highbd_smooth_v_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x32, avm_highbd_smooth_v_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x64, avm_highbd_smooth_v_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x8, avm_highbd_smooth_v_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x4, avm_highbd_smooth_v_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x16, avm_highbd_smooth_v_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x8, avm_highbd_smooth_v_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x32, avm_highbd_smooth_v_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x16, avm_highbd_smooth_v_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x64, avm_highbd_smooth_v_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x32, avm_highbd_smooth_v_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x16, avm_highbd_smooth_v_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x4, avm_highbd_smooth_v_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x32, avm_highbd_smooth_v_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x8, avm_highbd_smooth_v_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_16x64, avm_highbd_smooth_v_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x16, avm_highbd_smooth_v_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x32, avm_highbd_smooth_v_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_32x4, avm_highbd_smooth_v_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_8x64, avm_highbd_smooth_v_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x8, avm_highbd_smooth_v_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_4x64, avm_highbd_smooth_v_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_v_predictor_64x4, avm_highbd_smooth_v_predictor_64x4_c);
    //avm_highbd_smooth_h_predictor
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x4, avm_highbd_smooth_h_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x8, avm_highbd_smooth_h_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x16, avm_highbd_smooth_h_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x32, avm_highbd_smooth_h_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x64, avm_highbd_smooth_h_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x8, avm_highbd_smooth_h_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x4, avm_highbd_smooth_h_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x16, avm_highbd_smooth_h_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x8, avm_highbd_smooth_h_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x32, avm_highbd_smooth_h_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x16, avm_highbd_smooth_h_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x64, avm_highbd_smooth_h_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x32, avm_highbd_smooth_h_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x16, avm_highbd_smooth_h_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x4, avm_highbd_smooth_h_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x32, avm_highbd_smooth_h_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x8, avm_highbd_smooth_h_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_16x64, avm_highbd_smooth_h_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x16, avm_highbd_smooth_h_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x32, avm_highbd_smooth_h_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_32x4, avm_highbd_smooth_h_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_8x64, avm_highbd_smooth_h_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x8, avm_highbd_smooth_h_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_4x64, avm_highbd_smooth_h_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_smooth_h_predictor_64x4, avm_highbd_smooth_h_predictor_64x4_c);
    //avm_highbd_dc_128_predictor
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x4, avm_highbd_dc_128_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x8, avm_highbd_dc_128_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x16, avm_highbd_dc_128_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x32, avm_highbd_dc_128_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x64, avm_highbd_dc_128_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x8, avm_highbd_dc_128_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x4, avm_highbd_dc_128_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x16, avm_highbd_dc_128_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x8, avm_highbd_dc_128_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x32, avm_highbd_dc_128_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x16, avm_highbd_dc_128_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x64, avm_highbd_dc_128_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x32, avm_highbd_dc_128_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x16, avm_highbd_dc_128_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x4, avm_highbd_dc_128_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x32, avm_highbd_dc_128_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x8, avm_highbd_dc_128_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_16x64, avm_highbd_dc_128_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x16, avm_highbd_dc_128_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x32, avm_highbd_dc_128_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_32x4, avm_highbd_dc_128_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_8x64, avm_highbd_dc_128_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x8, avm_highbd_dc_128_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_4x64, avm_highbd_dc_128_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_128_predictor_64x4, avm_highbd_dc_128_predictor_64x4_c);
    //avm_highbd_dc_left_predictor
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x4, avm_highbd_dc_left_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x8, avm_highbd_dc_left_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x16, avm_highbd_dc_left_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x32, avm_highbd_dc_left_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x64, avm_highbd_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x8, avm_highbd_dc_left_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x4, avm_highbd_dc_left_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x16, avm_highbd_dc_left_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x8, avm_highbd_dc_left_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x32, avm_highbd_dc_left_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x16, avm_highbd_dc_left_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x64, avm_highbd_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x32, avm_highbd_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x16, avm_highbd_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x4, avm_highbd_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x32, avm_highbd_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x8, avm_highbd_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_16x64, avm_highbd_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x16, avm_highbd_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x32, avm_highbd_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_32x4, avm_highbd_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_8x64, avm_highbd_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x8, avm_highbd_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_4x64, avm_highbd_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_left_predictor_64x4, avm_highbd_dc_left_predictor_64x4_c);
    //avm_highbd_dc_top_predictor
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x4, avm_highbd_dc_top_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x8, avm_highbd_dc_top_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x16, avm_highbd_dc_top_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x32, avm_highbd_dc_top_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x64, avm_highbd_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x8, avm_highbd_dc_top_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x4, avm_highbd_dc_top_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x16, avm_highbd_dc_top_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x8, avm_highbd_dc_top_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x32, avm_highbd_dc_top_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x16, avm_highbd_dc_top_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x64, avm_highbd_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x32, avm_highbd_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x16, avm_highbd_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x4, avm_highbd_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x32, avm_highbd_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x8, avm_highbd_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_16x64, avm_highbd_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x16, avm_highbd_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x32, avm_highbd_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_32x4, avm_highbd_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_8x64, avm_highbd_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x8, avm_highbd_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_4x64, avm_highbd_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_top_predictor_64x4, avm_highbd_dc_top_predictor_64x4_c);
    //avm_highbd_dc_predictor
    SET_ONLY_C(avm_highbd_dc_predictor_4x4, avm_highbd_dc_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x8, avm_highbd_dc_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x16, avm_highbd_dc_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x32, avm_highbd_dc_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x64, avm_highbd_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x8, avm_highbd_dc_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x4, avm_highbd_dc_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x16, avm_highbd_dc_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x8, avm_highbd_dc_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x32, avm_highbd_dc_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x16, avm_highbd_dc_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x64, avm_highbd_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x32, avm_highbd_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x16, avm_highbd_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x4, avm_highbd_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x32, avm_highbd_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x8, avm_highbd_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_16x64, avm_highbd_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x16, avm_highbd_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x32, avm_highbd_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_dc_predictor_32x4, avm_highbd_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_dc_predictor_8x64, avm_highbd_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x8, avm_highbd_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_dc_predictor_4x64, avm_highbd_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_dc_predictor_64x4, avm_highbd_dc_predictor_64x4_c);
    //avm_highbd_ibp_dc_top_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x4, avm_highbd_ibp_dc_top_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x8, avm_highbd_ibp_dc_top_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x16, avm_highbd_ibp_dc_top_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x32, avm_highbd_ibp_dc_top_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x64, avm_highbd_ibp_dc_top_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x8, avm_highbd_ibp_dc_top_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x4, avm_highbd_ibp_dc_top_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x16, avm_highbd_ibp_dc_top_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x8, avm_highbd_ibp_dc_top_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x32, avm_highbd_ibp_dc_top_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x16, avm_highbd_ibp_dc_top_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x64, avm_highbd_ibp_dc_top_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x32, avm_highbd_ibp_dc_top_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x16, avm_highbd_ibp_dc_top_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x4, avm_highbd_ibp_dc_top_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x32, avm_highbd_ibp_dc_top_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x8, avm_highbd_ibp_dc_top_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_16x64, avm_highbd_ibp_dc_top_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x16, avm_highbd_ibp_dc_top_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x32, avm_highbd_ibp_dc_top_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_32x4, avm_highbd_ibp_dc_top_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_8x64, avm_highbd_ibp_dc_top_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x8, avm_highbd_ibp_dc_top_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_4x64, avm_highbd_ibp_dc_top_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_top_predictor_64x4, avm_highbd_ibp_dc_top_predictor_64x4_c);
    //avm_highbd_ibp_dc_left_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x4, avm_highbd_ibp_dc_left_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x8, avm_highbd_ibp_dc_left_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x16, avm_highbd_ibp_dc_left_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x32, avm_highbd_ibp_dc_left_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x64, avm_highbd_ibp_dc_left_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x8, avm_highbd_ibp_dc_left_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x4, avm_highbd_ibp_dc_left_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x16, avm_highbd_ibp_dc_left_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x8, avm_highbd_ibp_dc_left_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x32, avm_highbd_ibp_dc_left_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x16, avm_highbd_ibp_dc_left_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x64, avm_highbd_ibp_dc_left_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x32, avm_highbd_ibp_dc_left_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x16, avm_highbd_ibp_dc_left_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x4, avm_highbd_ibp_dc_left_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x32, avm_highbd_ibp_dc_left_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x8, avm_highbd_ibp_dc_left_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_16x64, avm_highbd_ibp_dc_left_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x16, avm_highbd_ibp_dc_left_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x32, avm_highbd_ibp_dc_left_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_32x4, avm_highbd_ibp_dc_left_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_8x64, avm_highbd_ibp_dc_left_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x8, avm_highbd_ibp_dc_left_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_4x64, avm_highbd_ibp_dc_left_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_left_predictor_64x4, avm_highbd_ibp_dc_left_predictor_64x4_c);
    //avm_highbd_ibp_dc_predictor
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x4, avm_highbd_ibp_dc_predictor_4x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x8, avm_highbd_ibp_dc_predictor_8x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x16, avm_highbd_ibp_dc_predictor_16x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x32, avm_highbd_ibp_dc_predictor_32x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x64, avm_highbd_ibp_dc_predictor_64x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x8, avm_highbd_ibp_dc_predictor_4x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x4, avm_highbd_ibp_dc_predictor_8x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x16, avm_highbd_ibp_dc_predictor_8x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x8, avm_highbd_ibp_dc_predictor_16x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x32, avm_highbd_ibp_dc_predictor_16x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x16, avm_highbd_ibp_dc_predictor_32x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x64, avm_highbd_ibp_dc_predictor_32x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x32, avm_highbd_ibp_dc_predictor_64x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x16, avm_highbd_ibp_dc_predictor_4x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x4, avm_highbd_ibp_dc_predictor_16x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x32, avm_highbd_ibp_dc_predictor_8x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x8, avm_highbd_ibp_dc_predictor_32x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_16x64, avm_highbd_ibp_dc_predictor_16x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x16, avm_highbd_ibp_dc_predictor_64x16_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x32, avm_highbd_ibp_dc_predictor_4x32_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_32x4, avm_highbd_ibp_dc_predictor_32x4_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_8x64, avm_highbd_ibp_dc_predictor_8x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x8, avm_highbd_ibp_dc_predictor_64x8_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_4x64, avm_highbd_ibp_dc_predictor_4x64_c);
    SET_ONLY_C(avm_highbd_ibp_dc_predictor_64x4, avm_highbd_ibp_dc_predictor_64x4_c);

    //aom_highbd_dc_128_predictor
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_4x4, svt_aom_highbd_dc_128_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_4x8, svt_aom_highbd_dc_128_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_4x16, svt_aom_highbd_dc_128_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_8x4, svt_aom_highbd_dc_128_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_8x8, svt_aom_highbd_dc_128_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_8x16, svt_aom_highbd_dc_128_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_8x32, svt_aom_highbd_dc_128_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_16x4, svt_aom_highbd_dc_128_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_16x8, svt_aom_highbd_dc_128_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_16x16, svt_aom_highbd_dc_128_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_16x32, svt_aom_highbd_dc_128_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_16x64, svt_aom_highbd_dc_128_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_32x8, svt_aom_highbd_dc_128_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_32x16, svt_aom_highbd_dc_128_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_32x32, svt_aom_highbd_dc_128_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_32x64, svt_aom_highbd_dc_128_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_64x16, svt_aom_highbd_dc_128_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_64x32, svt_aom_highbd_dc_128_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_128_predictor_64x64, svt_aom_highbd_dc_128_predictor_64x64_c);

    //aom_highbd_dc_left_predictor
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_4x4, svt_aom_highbd_dc_left_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_4x8, svt_aom_highbd_dc_left_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_4x16, svt_aom_highbd_dc_left_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_8x4, svt_aom_highbd_dc_left_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_8x8, svt_aom_highbd_dc_left_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_8x16, svt_aom_highbd_dc_left_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_8x32, svt_aom_highbd_dc_left_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_16x4, svt_aom_highbd_dc_left_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_16x8, svt_aom_highbd_dc_left_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_16x16, svt_aom_highbd_dc_left_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_16x32, svt_aom_highbd_dc_left_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_16x64, svt_aom_highbd_dc_left_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_32x8, svt_aom_highbd_dc_left_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_32x16, svt_aom_highbd_dc_left_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_32x32, svt_aom_highbd_dc_left_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_32x64, svt_aom_highbd_dc_left_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_64x16, svt_aom_highbd_dc_left_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_64x32, svt_aom_highbd_dc_left_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_left_predictor_64x64, svt_aom_highbd_dc_left_predictor_64x64_c);

    SET_ONLY_C(svt_aom_highbd_dc_predictor_4x4, svt_aom_highbd_dc_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_4x8, svt_aom_highbd_dc_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_4x16, svt_aom_highbd_dc_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_8x4, svt_aom_highbd_dc_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_8x8, svt_aom_highbd_dc_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_8x16, svt_aom_highbd_dc_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_8x32, svt_aom_highbd_dc_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_16x4, svt_aom_highbd_dc_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_16x8, svt_aom_highbd_dc_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_16x16, svt_aom_highbd_dc_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_16x32, svt_aom_highbd_dc_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_16x64, svt_aom_highbd_dc_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_32x8, svt_aom_highbd_dc_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_32x16, svt_aom_highbd_dc_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_32x32, svt_aom_highbd_dc_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_32x64, svt_aom_highbd_dc_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_64x16, svt_aom_highbd_dc_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_64x32, svt_aom_highbd_dc_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_predictor_64x64, svt_aom_highbd_dc_predictor_64x64_c);

    //aom_highbd_dc_top_predictor
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_4x4, svt_aom_highbd_dc_top_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_4x8, svt_aom_highbd_dc_top_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_4x16, svt_aom_highbd_dc_top_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_8x4, svt_aom_highbd_dc_top_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_8x8, svt_aom_highbd_dc_top_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_8x16, svt_aom_highbd_dc_top_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_8x32, svt_aom_highbd_dc_top_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_16x4, svt_aom_highbd_dc_top_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_16x8, svt_aom_highbd_dc_top_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_16x16, svt_aom_highbd_dc_top_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_16x32, svt_aom_highbd_dc_top_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_16x64, svt_aom_highbd_dc_top_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_32x8, svt_aom_highbd_dc_top_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_32x16, svt_aom_highbd_dc_top_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_32x32, svt_aom_highbd_dc_top_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_32x64, svt_aom_highbd_dc_top_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_64x16, svt_aom_highbd_dc_top_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_64x32, svt_aom_highbd_dc_top_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_dc_top_predictor_64x64, svt_aom_highbd_dc_top_predictor_64x64_c);

    // svt_aom_highbd_h_predictor
    SET_ONLY_C(svt_aom_highbd_h_predictor_4x4, svt_aom_highbd_h_predictor_4x4_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_4x8, svt_aom_highbd_h_predictor_4x8_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_4x16, svt_aom_highbd_h_predictor_4x16_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_8x4, svt_aom_highbd_h_predictor_8x4_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_8x8, svt_aom_highbd_h_predictor_8x8_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_8x16, svt_aom_highbd_h_predictor_8x16_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_8x32, svt_aom_highbd_h_predictor_8x32_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_16x4, svt_aom_highbd_h_predictor_16x4_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_16x8, svt_aom_highbd_h_predictor_16x8_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_16x16, svt_aom_highbd_h_predictor_16x16_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_16x32, svt_aom_highbd_h_predictor_16x32_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_16x64, svt_aom_highbd_h_predictor_16x64_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_32x8, svt_aom_highbd_h_predictor_32x8_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_32x16, svt_aom_highbd_h_predictor_32x16_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_32x32, svt_aom_highbd_h_predictor_32x32_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_32x64, svt_aom_highbd_h_predictor_32x64_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_64x16, svt_aom_highbd_h_predictor_64x16_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_64x32, svt_aom_highbd_h_predictor_64x32_c);
    SET_ONLY_C(svt_aom_highbd_h_predictor_64x64, svt_aom_highbd_h_predictor_64x64_c);
#endif
    SET_ONLY_C(svt_log2f, svt_aom_log2f_32);
    SET_ONLY_C(svt_av2_copy_wxh_8bit, svt_av2_copy_wxh_8bit_c);
    SET_ONLY_C(svt_av2_copy_wxh_16bit, svt_av2_copy_wxh_16bit_c);
    SET_ONLY_C(svt_memcpy, svt_memcpy_c);
    SET_ONLY_C(svt_memset, svt_memset_c);
    SET_ONLY_C(svt_aom_hadamard_32x32, svt_aom_hadamard_32x32_c);
    SET_ONLY_C(svt_aom_hadamard_16x16, svt_aom_hadamard_16x16_c);
    SET_ONLY_C(svt_aom_hadamard_8x8, svt_aom_hadamard_8x8_c);
    SET_ONLY_C(svt_aom_hadamard_4x4, svt_aom_hadamard_4x4_c);
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
    SET_ONLY_C(svt_aom_highbd_hadamard_8x8, svt_aom_highbd_hadamard_8x8_c);
#endif

    // CDEF direction search / filtering -- ported from AVM.
    SET_ONLY_C(av2_cdef_find_dir, av2_cdef_find_dir_c);
    SET_ONLY_C(av2_cdef_find_dir_dual, av2_cdef_find_dir_dual_c);
    SET_ONLY_C(av2_cdef_filter_16_0, av2_cdef_filter_16_0_c);
    SET_ONLY_C(av2_cdef_filter_16_1, av2_cdef_filter_16_1_c);
    SET_ONLY_C(av2_cdef_filter_16_2, av2_cdef_filter_16_2_c);
    SET_ONLY_C(av2_cdef_filter_16_3, av2_cdef_filter_16_3_c);
    SET_ONLY_C(av2_cdef_copy_rect8_16bit_to_16bit, av2_cdef_copy_rect8_16bit_to_16bit_c);

    SET_ONLY_C(av2_cfl_get_luma_subsampling_420_hbd, av2_cfl_get_luma_subsampling_420_hbd_c);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_420_hbd_121, av2_cfl_get_luma_subsampling_420_hbd_121_c);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_420_hbd_colocated, av2_cfl_get_luma_subsampling_420_hbd_colocated_c);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_422_hbd, av2_cfl_get_luma_subsampling_422_hbd_c);
    SET_ONLY_C(av2_cfl_get_luma_subsampling_444_hbd, av2_cfl_get_luma_subsampling_444_hbd_c);
    SET_ONLY_C(av2_cfl_get_predict_hbd_fn, av2_cfl_get_predict_hbd_fn_c);

    SET_ONLY_C(av2_mhccp_implicit_fetch_neighbor_luma_420, av2_mhccp_implicit_fetch_neighbor_luma_420_c);
    SET_ONLY_C(av2_mhccp_implicit_fetch_neighbor_chroma, av2_mhccp_implicit_fetch_neighbor_chroma_c);
    SET_ONLY_C(av2_mhccp_derive_multi_param_hv, av2_mhccp_derive_multi_param_hv_c);
    SET_ONLY_C(mhccp_predict_hv_hbd, mhccp_predict_hv_hbd_c);

    // CDEF RD search MSE helper, ported from AVM.
    SET_ONLY_C(avm_mse_wxh_16bit_highbd, avm_mse_wxh_16bit_highbd_c);
    SET_ONLY_C(avm_highbd_subtract_block, avm_highbd_subtract_block_c);

    SET_ONLY_C(ccso_filter_block_hbd_wo_buf_bo_only, ccso_filter_block_hbd_wo_buf_bo_only_c);
    SET_ONLY_C(ccso_filter_block_hbd_wo_buf, ccso_filter_block_hbd_wo_buf_c);
    SET_ONLY_C(ccso_derive_src_block, ccso_derive_src_block_c);
    SET_ONLY_C(ccso_filter_block_hbd_with_buf_bo_only, ccso_filter_block_hbd_with_buf_bo_only_c);
    SET_ONLY_C(ccso_filter_block_hbd_with_buf, ccso_filter_block_hbd_with_buf_c);
    SET_ONLY_C(compute_distortion_block, compute_distortion_block_c);

    SET_ONLY_C(gdf_set_lap_and_cls_unit, gdf_set_lap_and_cls_unit_c);
    SET_ONLY_C(gdf_inference_unit, gdf_inference_unit_c);
    SET_ONLY_C(gdf_compensation_unit, gdf_compensation_unit_c);

    SET_ONLY_C(av2_txb_init_levels, av2_txb_init_levels_c);
    SET_ONLY_C(av2_get_nz_map_contexts, av2_get_nz_map_contexts_c);

    SET_ONLY_C(av2_lossless_fwd_idtx, av2_lossless_fwd_idtx_c);
    SET_ONLY_C(fwd_txfm, fwd_txfm_c);
    SET_ONLY_C(fwd_stxfm, fwd_stxfm_c);
    SET_ONLY_C(av2_highbd_inv_txfm_add, av2_highbd_inv_txfm_add_c);
    SET_ONLY_C(av2_lossless_inv_idtx_add, av2_lossless_inv_idtx_add_c);
    SET_ONLY_C(inv_stxfm, inv_stxfm_c);
    SET_ONLY_C(inv_txfm, inv_txfm_c);
    SET_ONLY_C(av2_accumulate_wienerns_correlation, av2_accumulate_wienerns_correlation_c);
    SET_ONLY_C(avm_highbd_8_mse16x16, avm_highbd_8_mse16x16_c);
    SET_ONLY_C(av2_tx_cache_hash, av2_tx_cache_hash_c);
    SET_ONLY_C(av2_fwd_cross_chroma_tx_block, av2_fwd_cross_chroma_tx_block_c);
    SET_ONLY_C(av2_highbd_block_error, av2_highbd_block_error_c);
    SET_ONLY_C(av2_dip_matrix_multiplication, av2_dip_matrix_multiplication_c);
    SET_ONLY_C(resample_output, resample_output_c);
    SET_ONLY_C(avm_highbd_quantize_b, avm_highbd_quantize_b_c);
    SET_ONLY_C(avm_sum_squares_2d_i16, avm_sum_squares_2d_i16_c);
    SET_ONLY_C(avm_sum_squares_i32, avm_sum_squares_i32_c);
    SET_ONLY_C(avm_sum_sse_2d_i16, avm_sum_sse_2d_i16_c);
#endif

    if(0 == flags)
    {
      (void) check_pointer_was_set;
    }
    (void)flags;

    svt_release_mutex(common_rtcd_init_mutex);
}

// clang-format on
