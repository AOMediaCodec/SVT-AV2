/*
* Copyright(C) 2024 Tencent Media Lab. All rights reserved
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

/**
  * @file avm_definitions.h
  * @brief AVM related header file
  */

#ifndef AvmDefinitions_h
#define AvmDefinitions_h

/// SVT-AV2 related macro definitions
#ifdef ENABLE_AVM
/// AV1: 003643d4c7609966847b13196e88d0f0059245b8

/// AVM v1.0.0
#define CONFIG_REMOVE_DIST_WTD_COMP 1 // TODO: Remove enable_jnt_comp in order_hint_info, and
                                      // fwd_offset, bwd_offset, use_dist_wtd_comp_avg, and use_jnt_comp_avg in ConvolveParams
#define CONFIG_REMOVE_DUAL_FILTER 1   // TODO: Remove enable_dual_filter in seq_header (incl. looping in IFS search)

/// AVM v2.0.0
#define ADD_AVM_SEQ_HDR 1 // Add function to write the AVM sequence header
#define CONFIG_SDP 1 // CWG-B006, only HLS
#define CONFIG_IST 1 // CWG-B016, only HLS
#define CONFIG_MRLS 1 // CWG-B030, only HLS
#define CONFIG_CCSO 1 // CWG-B022, only HLS
#define CONFIG_ORIP 1 // CWG-B019, only HLS

#define CONFIG_COMPOUND_WARP_SAMPLES 1 // CWG-B009
#define CONFIG_NEW_INTER_MODES 1 // CWG-B018
#if CONFIG_NEW_INTER_MODES
#define DEF_MAX_DRL_REFMVS 4
#define ISREFMV_MODE_CONTEXTS 2
#define MIN_MAX_DRL_BITS 1
#define MAX_MAX_DRL_BITS 7
#define INTER_SINGLE_MODE_CONTEXTS (NEWMV_MODE_CONTEXTS * GLOBALMV_MODE_CONTEXTS * ISREFMV_MODE_CONTEXTS)
#endif

#define CONFIG_SMVP_IMPROVEMENT 1 //CWG-B049
#define CONFIG_TMVP_IMPROVEMENT 1 //CWG-B049

#define CONFIG_EXTQUANT 1 //CWG-B007
#if CONFIG_EXTQUANT
#define QUANT_TABLE_BITS 3
#define QUANT_FP_BITS 4
#endif // CONFIG_EXTQUANT

/// AVM v3.0.0
#define CONFIG_TIP 1 // CWG-C007, only HLS
#define CONFIG_IBC_SR_EXT 1 // CWG-B081, only HLS
#define CONFIG_BVP_IMPROVEMENT 1 // CWG-C025, only HLS
#define CONFIG_OPTFLOW_REFINEMENT 1 // CWG-B041, only HLS
#define CONFIG_INDEP_PALETTE_PARSING 1 // CWG-C005
#define CONFIG_NEW_COLOR_MAP_CODING 1 // CWG-C005

#endif

#endif // AvmDefinitions_h
