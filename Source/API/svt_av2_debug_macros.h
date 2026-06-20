/*
* Copyright(c) 2020 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

/*
* This file contains only debug macros that are used during the development
* and are supposed to be cleaned up every tag cycle
* all macros must have the following format:
* - adding a new feature should be prefixed by FTR_
* - tuning a feature should be prefixed by TUNE_
* - enabling a feature should be prefixed by EN_
* - disabling a feature should be prefixed by DIS_
* - bug fixes should be prefixed by FIX_
* - code refactors should be prefixed by RFCTR_
* - code cleanups should be prefixed by CLN_
* - optimizations should be prefixed by OPT_
* - all macros must have a coherent comment explaining what the MACRO is doing
* - #if 0 / #if 1 are not to be used
*/

#ifndef SVT_AV2_DEBUG_MACROS_H
#define SVT_AV2_DEBUG_MACROS_H

// clang-format off

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus


// Debugging macros
#define SHUT_PD0            1
#define USE_FIXED_PART      0 // 0: disabled, otherwise force one fixed square partition size {8,16,32,64}
#if USE_FIXED_PART
#define SHUT_NSQ            1 // Disable NSQ
#else
#define SHUT_NSQ            1 // Disable NSQ
#endif
#define USE_SB64            1 // Force use of 64x64 SB size
#define DISALLOW_4X4        1 // Disallow 4x4 blocks
#define ALWAYS_USE_INTRA    1 // Stop intra from being skipped for non-ref pics (will break candidate injection, which relies on DC)
#define MDS0_3_ONLY         1
#define INTRA_DC_ONLY       1 // Assumes regular PD path only
#define SHUT_TXT_TXS        1
#define SHUT_FILTERS        1 // Shut DLF, CDEF, Restoration
#define TEMP_NO_RECON       1 // Copy recon from TX path instead of regenerating - temprorary until inv TX is applied everywhere
#define USE_REAL_COEFFS     1 // Copy coeffs for EC from encdec, otherwise send 0 coeffs to decoder (done to avoid CI issues)
#define USE_AV2_INTRA_PRED  1 // Use AV2 intra pred
#define INJ_AV2_NEW_CANDS   1 // Use AV2 inter pred (NEWMV)
#define USE_AV2_FULL_LOOP   1 // Use AV2 full loop
#define GEN_AV2_MVP         1 // Generate AV2 MVP list
#define CAP_QUARTER_PEL     1 // Cap subpel search to quarter pel since that is the forced precision in pack_inter_mode_mvs
#define MRP_FORCE_ONE_REF   0 // Force MRP settings to only use one ref
#define BYPASS_ENCDEC       1 // Force bypassing encdec
#define FIX_BOUNDARY_PAD    1 // Fix recon padding to not overwrite properly predicted pixels at frame boundary
#define FORCE_ALL_INTRA     0 // Force every frame to be a keyframe since only keyframes are supported for now
#if !FORCE_ALL_INTRA
#define FORCE_FLAT_IPP      0 // Force flat IPP when all intra is enabled
#endif
#define USE_IMPLICIT_OUTPUT 1 // Use implicit_output_picture logic. Avoid signaling SEF.
#define UPDATE_DPB          1 // Update frames in DPB and add check when accessing those frames

//FOR DEBUGGING - Do not remove
#define LOG_ENC_DONE            0 // log encoder job one
#define DEBUG_TPL               0 // Prints to debug TPL
#define DETAILED_FRAME_OUTPUT   0 // Prints detailed frame output from the library for debugging
#define DEBUG_BUFFERS           0 // Print process count and segments info
#define TUNE_CHROMA_SSIM        0 // Allows for Chroma and SSIM BDR-based Tuning
#define TUNE_CQP_CHROMA_SSIM    0 // Tune CQP qp scaling towards improved chroma and SSIM BDR

#define MIN_PIC_PARALLELIZATION 0 // Use the minimum amount of picture parallelization
#define SRM_REPORT              0 // Report SRM status
#define LAD_MG_PRINT            0 // Report LAD
#define RC_NO_R2R               0 // This is a debugging flag for RC and makes encoder to run with no R2R in RC mode
                                  // Note that the speed might impacted significantly
#if !RC_NO_R2R
#define FTR_KF_ON_FLY_SAMPLE         0 // Sample code to signal KF
#define FTR_RES_ON_FLY_SAMPLE        0 // Sample functions to change the resolution on the fly
#define FTR_RATE_ON_FLY_SAMPLE       0 // Sample functions to change bit rate
#define FTR_FRAME_RATE_ON_FLY_SAMPLE 0 // Sample functions to change frame rate
#define FTR_PER_FRAME_QUALITY_SAMPLE 0 // Sample functions to compute PSNR per frame
#endif
// Scaling / temporal filtering debugging code
#define DEBUG_SCALING           0
#define DEBUG_TF                0
#define DEBUG_RC_CAP_LOG        0 // Prints for RC cap

// Switch frame debugging code
#define DEBUG_SFRAME            0

// Variance Boost debugging code
#define DEBUG_VAR_BOOST         0
#define DEBUG_VAR_BOOST_QP      0
#define DEBUG_VAR_BOOST_STATS   0

// Anti-alias aware screen content mode debugging code
#define DEBUG_AA_SCM            0

// QP scaling debugging code
#define DEBUG_QP_SCALING        0

// Quantization matrices
#define DEBUG_QM_LEVEL          0
#define DEBUG_STARTUP_MG_SIZE   0
#define DEBUG_SEGMENT_QP        0
#define DEBUG_ROI               0

// Secondary transform related debugging macros
#define USE_FIXED_STX 0
#if USE_FIXED_STX
#define USE_SET_IDX 1 // force one fixed set index {0, 1, 2, 3}
#define USE_KERNEL_IDX 1 // force one fixed kernel index {0, 1, 2, 3}
#endif

#ifdef __cplusplus
}
#endif // __cplusplus

// clang-format on

#endif // SVT_AV2_DEBUG_MACROS_H
