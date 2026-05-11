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

#ifndef SVT_AV2_FORMATS_H
#define SVT_AV2_FORMATS_H

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

/*!\brief List of supported color primaries */
typedef enum SvtColorPrimaries {
    SVT_CICP_CP_RESERVED_0   = 0, /**< For future use */
    SVT_CICP_CP_BT_709       = 1, /**< BT.709 */
    SVT_CICP_CP_UNSPECIFIED  = 2, /**< Unspecified */
    SVT_CICP_CP_RESERVED_3   = 3, /**< For future use */
    SVT_CICP_CP_BT_470_M     = 4, /**< BT.470 System M (historical) */
    SVT_CICP_CP_BT_470_B_G   = 5, /**< BT.470 System B, G (historical) */
    SVT_CICP_CP_BT_601       = 6, /**< BT.601 */
    SVT_CICP_CP_SMPTE_240    = 7, /**< SMPTE 240 */
    SVT_CICP_CP_GENERIC_FILM = 8, /**< Generic film (color filters using illuminant C) */
    SVT_CICP_CP_BT_2020      = 9, /**< BT.2020, BT.2100 */
    SVT_CICP_CP_XYZ          = 10, /**< SMPTE 428 (CIE 1921 XYZ) */
    SVT_CICP_CP_SMPTE_431    = 11, /**< SMPTE RP 431-2 */
    SVT_CICP_CP_SMPTE_432    = 12, /**< SMPTE EG 432-1  */
    SVT_CICP_CP_RESERVED_13  = 13, /**< For future use (values 13 - 21)  */
    SVT_CICP_CP_EBU_3213     = 22, /**< EBU Tech. 3213-E  */
    SVT_CICP_CP_RESERVED_23  = 23, /**< For future use (values 23 - 255)  */
    SVT_CICP_CP_RESERVED_24  = 24, /**< For future use (values 24 - 255)  */
    SVT_CICP_CP_RESERVED_25  = 25, /**< For future use (values 25 - 255)  */
    SVT_CICP_CP_RESERVED_26  = 26 /**< For future use (values 26 - 255)  */
} SvtColorPrimaries; /**< alias for enum aom_color_primaries */

/*!\brief List of supported transfer functions */
typedef enum SvtTransferCharacteristics {
    SVT_CICP_TC_RESERVED_0     = 0, /**< For future use */
    SVT_CICP_TC_BT_709         = 1, /**< BT.709 */
    SVT_CICP_TC_UNSPECIFIED    = 2, /**< Unspecified */
    SVT_CICP_TC_RESERVED_3     = 3, /**< For future use */
    SVT_CICP_TC_BT_470_M       = 4, /**< BT.470 System M (historical)  */
    SVT_CICP_TC_BT_470_B_G     = 5, /**< BT.470 System B, G (historical) */
    SVT_CICP_TC_BT_601         = 6, /**< BT.601 */
    SVT_CICP_TC_SMPTE_240      = 7, /**< SMPTE 240 M */
    SVT_CICP_TC_LINEAR         = 8, /**< Linear */
    SVT_CICP_TC_LOG_100        = 9, /**< Logarithmic (100 : 1 range) */
    SVT_CICP_TC_LOG_100_SQRT10 = 10, /**< Logarithmic (100 * Sqrt(10) : 1 range) */
    SVT_CICP_TC_IEC_61966      = 11, /**< IEC 61966-2-4 */
    SVT_CICP_TC_BT_1361        = 12, /**< BT.1361 */
    SVT_CICP_TC_SRGB           = 13, /**< sRGB or sYCC*/
    SVT_CICP_TC_BT_2020_10_BIT = 14, /**< BT.2020 10-bit systems */
    SVT_CICP_TC_BT_2020_12_BIT = 15, /**< BT.2020 12-bit systems */
    SVT_CICP_TC_SMPTE_2084     = 16, /**< SMPTE ST 2084, ITU BT.2100 PQ */
    SVT_CICP_TC_SMPTE_428      = 17, /**< SMPTE ST 428 */
    SVT_CICP_TC_HLG            = 18, /**< BT.2100 HLG, ARIB STD-B67 */
    SVT_CICP_TC_RESERVED_19    = 19, /**< For future use (values 19-255) */
    SVT_CICP_TC_RESERVED_20    = 20, /**< For future use (values 20-255) */
    SVT_CICP_TC_RESERVED_21    = 21, /**< For future use (values 21-255) */
    SVT_CICP_TC_RESERVED_22    = 22, /**< For future use (values 22-255) */
    SVT_CICP_TC_RESERVED_23    = 23 /**< For future use (values 23-255) */
} SvtTransferCharacteristics; /**< alias for enum aom_transfer_function */

/*!\brief List of supported matrix coefficients */
typedef enum SvtMatrixCoefficients {
    SVT_CICP_MC_IDENTITY    = 0, /**< Identity matrix */
    SVT_CICP_MC_BT_709      = 1, /**< BT.709 */
    SVT_CICP_MC_UNSPECIFIED = 2, /**< Unspecified */
    SVT_CICP_MC_RESERVED_3  = 3, /**< For future use */
    SVT_CICP_MC_FCC         = 4, /**< US FCC 73.628 */
    SVT_CICP_MC_BT_470_B_G  = 5, /**< BT.470 System B, G (historical) */
    SVT_CICP_MC_BT_601      = 6, /**< BT.601 */
    SVT_CICP_MC_SMPTE_240   = 7, /**< SMPTE 240 M */
    SVT_CICP_MC_SMPTE_YCGCO = 8, /**< YCgCo */
    SVT_CICP_MC_BT_2020_NCL = 9, /**< BT.2020 non-constant luminance, BT.2100 YCbCr  */
    SVT_CICP_MC_BT_2020_CL  = 10, /**< BT.2020 constant luminance */
    SVT_CICP_MC_SMPTE_2085  = 11, /**< SMPTE ST 2085 YDzDx */
    SVT_CICP_MC_CHROMAT_NCL = 12, /**< Chromaticity-derived non-constant luminance */
    SVT_CICP_MC_CHROMAT_CL  = 13, /**< Chromaticity-derived constant luminance */
    SVT_CICP_MC_ICTCP       = 14, /**< BT.2100 ICtCp */
    SVT_CICP_MC_RESERVED_15 = 15, /**< For future use (values 15-255)  */
    SVT_CICP_MC_RESERVED_16 = 16, /**< For future use (values 16-255)  */
    SVT_CICP_MC_RESERVED_17 = 17, /**< For future use (values 17-255)  */
    SVT_CICP_MC_RESERVED_18 = 18 /**< For future use (values 18-255)  */
} SvtMatrixCoefficients;

/*!\brief List of supported color range */
typedef enum SvtColorRange {
    SVT_CR_STUDIO_RANGE = 0, /**< Y [16..235], UV [16..240] */
    SVT_CR_FULL_RANGE   = 1 /**< YUV/RGB [0..255] */
} SvtColorRange; /**< alias for enum aom_color_range */

/* AV1 bit depth */
typedef enum SvtBitDepth {
    SVT_EIGHT_BIT     = 8,
    SVT_TEN_BIT       = 10,
    SVT_TWELVE_BIT    = 12,
    SVT_SIXTEEN_BIT   = 16, // Not supported
    SVT_THIRTYTWO_BIT = 32, // Not supported
} SvtBitDepth;

/* AV1 Chroma Format */
typedef enum SvtColorFormat { SVT_YUV400, SVT_YUV420, SVT_YUV422, SVT_YUV444 } SvtColorFormat;

/*!\brief List of chroma sample positions */
typedef enum SvtChromaSamplePosition {
    SVT_CSP_UNKNOWN  = 0, /**< Unknown */
    SVT_CSP_VERTICAL = 1, /**< Horizontally co-located with luma(0, 0)*/
    /**< sample, between two vertical samples */
    SVT_CSP_COLOCATED = 2, /**< Co-located with luma(0, 0) sample */
    SVT_CSP_RESERVED  = 3 /**< Reserved value */
} SvtChromaSamplePosition; /**< alias for enum aom_transfer_function */

#ifdef __cplusplus
}
#endif // __cplusplus

#endif // SVT_AV2_FORMATS_H
