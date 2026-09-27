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

// TODO: Remove enable_jnt_comp in order_hint_info, fwd_offset, bwd_offset, and
// use_dist_wtd_comp_avg, and use_jnt_comp_avg in ConvolveParams
#define CONFIG_REMOVE_DIST_WTD_COMP 1
// Debugging macros
#define OPT_PADDING                1 // Rewrite svt_aom_generate_padding: use svt_memset per-row for horizontal padding and svt_memcpy for vertical row replication; reduces 4 temp pointers to 2, eliminates sizeof(uint8_t) multiplier.
#define OPT_ME_STATIC_B64          1 // Complete ME bypass for static 64x64 blocks: if ref0 zero-MV SAD < threshold, skip all HME + integer ME, set all MVs to (0,0), approximate sub-block SADs
#define DISALLOW_4X4        0 // Disallow 4xN blocks
#define ALWAYS_USE_INTRA    1 // Stop intra from being skipped for non-ref pics (will break candidate injection, which relies on DC)
#define MDS0_3_ONLY         0
#define IND_UV_OFF          1 // Disable independent chroma search

#define CHKN_TXS_TEMP       0 
#if CHKN_TXS_TEMP
#define SHUT_DLF            1 // Shut DLF
#define SHUT_CDEF           1 // Shut CDEF
#define SHUT_RESTORATION    1 // Shut Restoration
#define SHUT_CCSO           1 // Shut CCSO
#define SHUT_GDF            1 // Shut GDF
#else
#define SHUT_DLF            0 // Shut DLF 
#define SHUT_CDEF           0 // Shut CDEF
#define SHUT_RESTORATION    0 // Shut Restoration
#define SHUT_CCSO           0 // Shut CCSO
#define SHUT_GDF            0 // Shut GDF
#endif


#define SHUT_CCSO_REUSE     1 // Shuts off the reuse of CCSO frame level and block level parameters from selected reference frame index
#define TEMP_NO_RECON       1 // Copy recon from TX path instead of regenerating - temprorary until inv TX is applied everywhere
#define USE_REAL_COEFFS     1 // Copy coeffs for EC from encdec, otherwise send 0 coeffs to decoder (done to avoid CI issues)
#define USE_AV2_COEFF_COST  1 // Use AV2 transform-coeff rate-cost model (avm av2_cost_coeffs_txb) in MD
#define USE_AV2_RDOQ        1 // Run AVM RDOQ trellis (av2_optimize_b -> av2_optimize_txb_new) after av2_xform_quant
#define USE_AV2_PH          1 // Enable AV2 parity hiding (seq_params.enable_parity_hiding + features.allow_parity_hiding)
#define BYPASS_ENCDEC       1 // Force bypassing encdec
#define FIX_BOUNDARY_PAD    1 // Fix recon padding to not overwrite properly predicted pixels at frame boundary
#define FORCE_ALL_INTRA     0 // Force every frame to be a keyframe since only keyframes are supported for now
#if !FORCE_ALL_INTRA
#define FORCE_FLAT_IPP      0 // Force flat IPP when all intra is enabled
#endif
#define USE_IMPLICIT_OUTPUT 1 // Use implicit_output_picture logic. Avoid signaling SEF.
#define UPDATE_DPB          1 // Update frames in DPB and add check when accessing those frames
#define AVM_Q_QPS_CORE      1 // Use AVM's Q-index hierarchy (QPS) for CQP without stats-based boost enhancements

#define CDF_MD_EC_DBG       0 // Compare MD/EC pre-update CDF values and adaptation state (--lp 1, single tile).
#define DEBUG_REF_UNPACK    0 // Debug reference frame unpacking
#define USE_AV2_TXS         1 // Enable transform partition search (currently for inter blocks only)
#define TXS_MOD_0 1

// --- TXS review fixes (each independently evaluable; set to 0 to revert to the as-ported behaviour) ---
#define FIX_TXS_UNIFORM_PART_RATE 1 // TXS: charge the partition type actually under evaluation in av2_uniform_txfm_yrd
                                    // (the port hard-codes TX_PARTITION_NONE, so the partition symbol drops out of the
                                    // RD comparison and splits look free)
#define FIX_TXS_MD_PART_RATE      1 // TXS: add the tx-partition signalling bits (write_tx_partition) to the MD full cost;
                                    // without this MD pays bits it never accounts for
#define FIX_TXS_RDMULT            1 // TXS: set x->rdmult explicitly before av2_encode_sb instead of relying on a value
                                    // left over from an earlier MD stage

#define TXS_REDUCED_PART_SEARCH   1 // TXS: apply the reduced tx-partition set as an encoder-only RDO restriction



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

#define CDF_MD_EC_DBG           0 // Compare MD/EC pre-update CDF values and adaptation state (--lp 1, single tile).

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

// Primary and Secondary transform related debugging macros
#define USE_FIXED_PTX_STX 1
#if USE_FIXED_PTX_STX
// Secondary transform related debugging macros
#define USE_SET_IDX 0 // force one fixed set index {0, 1, 2, 3} for secondary transform
#define USE_KERNEL_IDX 0 // force one fixed kernel index {0, 1, 2, 3} for secondary transform
//
// Primary transform related debugging macros
// 1 = type available in encoder path; 0 = disabled
#define FTR_PRIMARY_TX_DCT_DCT            1  //  0: DCT in both directions
#define FTR_PRIMARY_TX_ADST_DCT           1  //  1: ADST vertical, DCT horizontal
#define FTR_PRIMARY_TX_DCT_ADST           1  //  2: DCT vertical, ADST horizontal
#define FTR_PRIMARY_TX_ADST_ADST          1  //  3: ADST in both directions
#define FTR_PRIMARY_TX_FLIPADST_DCT       1  //  4: FLIPADST vertical, DCT horizontal
#define FTR_PRIMARY_TX_DCT_FLIPADST       1  //  5: DCT vertical, FLIPADST horizontal
#define FTR_PRIMARY_TX_FLIPADST_FLIPADST  1  //  6: FLIPADST in both directions
#define FTR_PRIMARY_TX_ADST_FLIPADST      1  //  7: ADST vertical, FLIPADST horizontal
#define FTR_PRIMARY_TX_FLIPADST_ADST      1  //  8: FLIPADST vertical, ADST horizontal
#define FTR_PRIMARY_TX_IDTX               1  //  9: Identity in both directions
#define FTR_PRIMARY_TX_V_DCT              1  // 10: DCT vertical, identity horizontal
#define FTR_PRIMARY_TX_H_DCT              1  // 11: Identity vertical, DCT horizontal
#define FTR_PRIMARY_TX_V_ADST             1  // 12: ADST vertical, identity horizontal
#define FTR_PRIMARY_TX_H_ADST             1  // 13: Identity vertical, ADST horizontal
#define FTR_PRIMARY_TX_V_FLIPADST         1  // 14: FLIPADST vertical, identity horizontal
#define FTR_PRIMARY_TX_H_FLIPADST       1  // 15: Identity vertical, FLIPADST horizontal

// Force one primary TX type on all blocks.
// Set to 0..15 (TX_TYPE value) to force e.g. ADST_DCT (1) for testing.
// NOTE: a forced type is only actually used (and conformant) when it is allowed for the block
// otherwise it will default to DCT_DCT
#define FTR_FORCE_PRIMARY_TX              0

// Bitmask of enabled primary transform types (matches TX_TYPE enum index).
#define AV2_PRIMARY_TX_ENABLE_MASK                                        \
    ((uint16_t)((FTR_PRIMARY_TX_DCT_DCT) | ((FTR_PRIMARY_TX_ADST_DCT) << 1) |   \
                ((FTR_PRIMARY_TX_DCT_ADST) << 2) | ((FTR_PRIMARY_TX_ADST_ADST) << 3) | \
                ((FTR_PRIMARY_TX_FLIPADST_DCT) << 4) | ((FTR_PRIMARY_TX_DCT_FLIPADST) << 5) | \
                ((FTR_PRIMARY_TX_FLIPADST_FLIPADST) << 6) | ((FTR_PRIMARY_TX_ADST_FLIPADST) << 7) | \
                ((FTR_PRIMARY_TX_FLIPADST_ADST) << 8) | ((FTR_PRIMARY_TX_IDTX) << 9) | \
                ((FTR_PRIMARY_TX_V_DCT) << 10) | ((FTR_PRIMARY_TX_H_DCT) << 11) | \
                ((FTR_PRIMARY_TX_V_ADST) << 12) | ((FTR_PRIMARY_TX_H_ADST) << 13) | \
                ((FTR_PRIMARY_TX_V_FLIPADST) << 14) | ((FTR_PRIMARY_TX_H_FLIPADST) << 15)))
#endif

#ifdef __cplusplus
}
#endif // __cplusplus

// clang-format on

#endif // SVT_AV2_DEBUG_MACROS_H
