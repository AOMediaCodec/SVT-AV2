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

/* SVT2 compatibility stub for AVM config/avm_config.h
 * Sets all CONFIG_* feature flags to safe defaults for SVT2 build.
 * Generated manually — mirrors what CMake would produce in an AVM build. */

#ifndef AVM_CONFIG_AVM_CONFIG_H_
#define AVM_CONFIG_AVM_CONFIG_H_

/* Debug / instrumentation — always off in SVT2 */
#define CONFIG_RD_DEBUG 0
#define CONFIG_BITSTREAM_DEBUG 0
#define CONFIG_ENTROPY_STATS 0
#define CONFIG_INTERNAL_STATS 0
#define CONFIG_ACCOUNTING 0
#define CONFIG_QM_DEBUG 0

/* AV2 codec tools — match what SVT2 avm_definitions.h enables */
#define CONFIG_TIP_HOLE_FILL 1
#define CONFIG_BRU 0
#define CONFIG_GDF 0
#define CONFIG_INTRA_DIP 0
#define CONFIG_SECONDARY_TX 0
#define CONFIG_EXTENDED_WARP_PREDICTION 0
#define CONFIG_LCR 0
#define CONFIG_PARAKIT 0

/* Platform / capability flags — match SVT2 build system */
#if defined ARCH_AARCH64
#ifndef HAVE_NEON
#define HAVE_NEON 1
#endif
#ifndef HAVE_AVX2
#define HAVE_AVX2 0
#endif
#ifndef HAVE_SSE4_1
#define HAVE_SSE4_1 0
#endif
#ifndef HAVE_SSE2
#define HAVE_SSE2 0
#endif
#else
#ifndef HAVE_AVX2
#define HAVE_AVX2 1
#endif
#ifndef HAVE_SSE4_1
#define HAVE_SSE4_1 1
#endif
#ifndef HAVE_SSE2
#define HAVE_SSE2 1
#endif
#ifndef HAVE_NEON
#define HAVE_NEON 0
#endif
#endif

#ifdef _WIN32
#define inline __inline
#elif __GNUC__
#define inline __inline__
#else
#define inline
#endif

#define INLINE inline

#ifdef _WIN32
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif

#ifdef _MSC_VER
#define AOM_FORCE_INLINE __forceinline
#define AOM_INLINE __inline
#else
#define AOM_FORCE_INLINE __inline__ __attribute__((always_inline))
#define AOM_INLINE inline
#endif

#if EXCLUDE_HASH
#define SVT_LINE_NUM 0
#else
#define SVT_LINE_NUM __LINE__
#endif

// Common Macros
#define UNUSED(x) (void)(x)

// Mirrors AVM_UNUSED from avm/avm_codec.h (not ported): marks an entity that
// may legitimately go unreferenced, e.g. a helper whose callers are disabled.
#if defined(__GNUC__) || defined(__clang__)
#define AVM_UNUSED __attribute__((unused))
#else
#define AVM_UNUSED
#endif

#endif /* AVM_CONFIG_AVM_CONFIG_H_ */
