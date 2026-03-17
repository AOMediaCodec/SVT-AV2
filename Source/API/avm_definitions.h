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

#endif

#endif // AvmDefinitions_h
