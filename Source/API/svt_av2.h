/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef SVT_AV2_H
#define SVT_AV2_H

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

#include <stdbool.h>
#include <stdint.h>
#include "svt_av2_formats.h"
#include "svt_av2_config_macros.h"
#include "svt_av2_debug_macros.h"

struct SvtMetadataArray;

// API Version
#define SVT_AV2_VERSION_MAJOR 0
#define SVT_AV2_VERSION_MINOR 1
#define SVT_AV2_VERSION_PATCHLEVEL 0

#define SVT_AV2_CHECK_VERSION(major, minor, patch)                                                               \
    (SVT_AV2_VERSION_MAJOR > (major) || (SVT_AV2_VERSION_MAJOR == (major) && SVT_AV2_VERSION_MINOR > (minor)) || \
     (SVT_AV2_VERSION_MAJOR == (major) && SVT_AV2_VERSION_MINOR == (minor) && SVT_AV2_VERSION_PATCHLEVEL >= (patch)))

#if defined(_WIN32)
#define SVT_HELPER_EXPORT __declspec(dllexport)
#define SVT_HELPER_IMPORT __declspec(dllimport)
#elif defined(__GNUC__) && __GNUC__ >= 4
#define SVT_HELPER_EXPORT __attribute__((visibility("default")))
#define SVT_HELPER_IMPORT
#else
#define SVT_HELPER_EXPORT
#define SVT_HELPER_IMPORT
#endif

#if defined(SVT_DLL)
#if defined(SVT_BUILDING_SHARED_LIBS)
#define SVT_API SVT_HELPER_EXPORT
#else
#define SVT_API SVT_HELPER_IMPORT
#endif // if defined(SVT_BUILDING_SHARED_LIBS)
#else
#define SVT_API
#endif //if defined(SVT_DLL)

#define MAX_TEMPORAL_LAYERS 6

#define SVT_MAX_TEMPORAL_LAYERS MAX_TEMPORAL_LAYERS

/********************************
* Defines
********************************/
typedef enum SvtAv2PictureType {
    SVT_AV2_INTER_PICTURE         = 0,
    SVT_AV2_ALT_REF_PICTURE       = 1,
    SVT_AV2_INTRA_ONLY_PICTURE    = 2,
    SVT_AV2_KEY_PICTURE           = 3,
    SVT_AV2_NON_REF_PICTURE       = 4,
    SVT_AV2_SHOW_EXISTING_PICTURE = 6,
    SVT_AV2_FW_KEY_PICTURE        = 5,
    SVT_AV2_SWITCH_PICTURE        = 7,
    SVT_AV2_INVALID_PICTURE       = 0xFF
} SvtAv2PictureType;

typedef struct SvtBufferHeaderType {
    // SvtBufferHeaderType size
    uint32_t size;

    // picture (input or output) buffer
    uint8_t* p_buffer;
    uint32_t n_filled_len;
    uint32_t n_alloc_len;

    // pic private data
    void* p_app_private;
    void* wrapper_ptr;

    // pic timing param
    uint32_t n_tick_count;
    int64_t  dts;
    int64_t  pts;

    // pic info
    uint8_t           temporal_layer_index;
    int32_t           qp;
    uint32_t          avg_qp;
    SvtAv2PictureType pic_type;
    uint64_t          luma_sse;
    uint64_t          cr_sse;
    uint64_t          cb_sse;
    // pic flags
    uint32_t flags;

    double luma_ssim;
    double cr_ssim;
    double cb_ssim;

    struct SvtMetadataArray* metadata;
} SvtBufferHeaderType;

typedef struct SvtComponentType {
    uint32_t size;
    void*    p_component_private;
    void*    p_application_private;
} SvtComponentType;

typedef enum SvtErrorType {
    SVT_ErrorNone                   = 0,
    SVT_DecUnsupportedBitstream     = (int32_t)0x40001000,
    SVT_DecNoOutputPicture          = (int32_t)0x40001004,
    SVT_DecDecodingError            = (int32_t)0x40001008,
    SVT_Corrupt_Frame               = (int32_t)0x4000100C,
    SVT_ErrorInsufficientResources  = (int32_t)0x80001000,
    SVT_ErrorUndefined              = (int32_t)0x80001001,
    SVT_ErrorInvalidComponent       = (int32_t)0x80001004,
    SVT_ErrorBadParameter           = (int32_t)0x80001005,
    SVT_ErrorDestroyThreadFailed    = (int32_t)0x80002012,
    SVT_ErrorSemaphoreUnresponsive  = (int32_t)0x80002021,
    SVT_ErrorDestroySemaphoreFailed = (int32_t)0x80002022,
    SVT_ErrorCreateMutexFailed      = (int32_t)0x80002030,
    SVT_ErrorMutexUnresponsive      = (int32_t)0x80002031,
    SVT_ErrorDestroyMutexFailed     = (int32_t)0x80002032,
    SVT_NoErrorEmptyQueue           = (int32_t)0x80002033,
    SVT_NoErrorFifoShutdown         = (int32_t)0x80002034,
    SVT_ErrorMax                    = 0x7FFFFFFF
} SvtErrorType;

/* AV2 bitstream profile (seq_profile_idc syntax element, AV2 Table A.1).
 * Every profile allows 8-bit and 10-bit. The 4:2:0 profiles differ only in their interoperability point. */
typedef enum SvtAv2SeqProfile {
    SVT_PROFILE_MAIN_420_10_IP0 = 0, // 4:2:0
    SVT_PROFILE_MAIN_420_10_IP1 = 1, // 4:2:0
    SVT_PROFILE_MAIN_420_10_IP2 = 2, // 4:2:0
    SVT_PROFILE_MAIN_422_10_IP1 = 3, // 4:2:0, 4:2:2
    SVT_PROFILE_MAIN_444_10_IP1 = 4, // 4:2:0, 4:4:4
    SVT_PROFILE_CONFIGURABLE    = 31 // any chroma format
} SvtAv2SeqProfile;

// For 8-bit and 10-bit packed inputs and outputs, the luma, cb, and cr fields should be used
//   for the three input picture planes.  However, for 10-bit unpacked planes the
//   lumaExt, cbExt, and crExt fields should be used hold the extra 2-bits of
//   precision while the luma, cb, and cr fields hold the 8-bit data.
typedef struct SvtIOFormat //former EbSvtEncInput
{
    // Hosts 8 bit or 16 bit input YUV420p / YUV420p10le
    uint8_t* luma;
    uint8_t* cb;
    uint8_t* cr;
    uint32_t y_stride;
    uint32_t cr_stride;
    uint32_t cb_stride;
} SvtIOFormat;

typedef struct SvtOperatingParametersInfo {
    /*!<Specifies the time interval between the arrival of the first bit in the
     * smoothing buffer and the subsequent removal of the data that belongs to
     * the first coded frame for operating point*/
    uint32_t decoder_buffer_delay;

    /*!<Specifies, in combination with decoder_buffer_delay[op] syntax element,
     * the first bit arrival time of frames to be decoded to the smoothing
     * buffer */
    uint32_t encoder_buffer_delay;

    /*!< Equal to 1 indicates that the smoothing buffer operates in low-delay
     * mode for operating point*/
    uint8_t low_delay_mode_flag;

} SvtOperatingParametersInfo;

typedef struct SvtAv2OperatingPoint {
    uint32_t op_idc;
    uint32_t seq_level_idx;
    uint32_t seq_tier;

    /*!< 1 -> Indicates that there is a decoder model associated with operating
             point,
     *   0 -> Indicates that there is not a decoder model associated with
             operating point*/
    uint8_t decoder_model_present_for_this_op;

    /*!< Operating Parameters Information structure*/
    SvtOperatingParametersInfo operating_parameters_info;

    uint32_t initial_display_delay_present_for_this_op;
    uint32_t initial_display_delay;

} SvtAv2OperatingPoint;

typedef struct SvtColorConfig {
    /*!< bit depth */
    SvtBitDepth bit_depth;

    /*!< 1: Indicates that the video does not contain U and V color planes.
     *   0: Indicates that the video contains Y, U, and V color planes. */
    bool mono_chrome;
    /*!< Specify the chroma subsampling format */
    uint8_t subsampling_x;

    /*!< Specify the chroma subsampling format */
    uint8_t subsampling_y;
    /*!< An integer that is defined by the "Color primaries" section of
     * ISO/IEC 23091-4/ITU-T H.273 */
    SvtColorPrimaries color_primaries;

    /*!< An integer that is defined by the "Transfer characteristics" section
     * of ISO/IEC 23091-4/ITU-T H.273 */
    SvtTransferCharacteristics transfer_characteristics;

    /*!< An integer that is defined by the "Matrix coefficients" section of
     * ISO/IEC 23091-4/ITU-T H.273 */
    SvtMatrixCoefficients matrix_coefficients;

    /*!< 0: shall be referred to as the studio swing representation
     *   1: shall be referred to as the full swing representation */
    SvtColorRange color_range;

    /*!< Specifies the sample position for subsampled streams */
    SvtChromaSamplePosition chroma_sample_position;

    /*!< 1: Indicates that the U and V planes may have separate delta quantizer
     *   0: Indicates that the U and V planes will share the same delta
            quantizer value */
    bool separate_uv_delta_q;
} SvtColorConfig;

// structure to be allocated at the sample application and passed to the library
// on a per picture basis through the p_app_private field in the SvtBufferHeaderType structure
// this structure and the data inside would be casted, validated, then copied at the
// svt_av2_enc_send_picture API call
typedef enum {
    PRIVATE_DATA, // data to be passed through and written to the bitstream
    //FILM_GRAIN_PARAM,        // passing film grain parameters per picture
    REF_FRAME_SCALING_EVENT, // reference frame scaling data per picture
    ROI_MAP_EVENT, // ROI map data per picture
    RES_CHANGE_EVENT, // resolution change data per picture (KF only)
    RATE_CHANGE_EVENT, // Rate change data per picture
    FRAME_RATE_CHANGE_EVENT, // Frame rate change data per picture
    COMPUTE_QUALITY_EVENT, // Compute quality per frame
    PRIVATE_DATA_TYPES // end of private data types
} PrivDataType;

typedef struct SvtPrivDataNode {
    PrivDataType            node_type;
    void*                   data; // pointer to data structure e.g. SvtRefFrameScale or AomFilmGrain
    uint32_t                size; // size of data being sent for the library to know how much to copy
    struct SvtPrivDataNode* next; // pointer to the next node, NULL if done.
} SvtPrivDataNode;

typedef struct SvtRefFrameScale {
    uint8_t  scale_mode; // scaling mode, support for RESIZE_NONE, RESIZE_FIXED and RESIZE_RANDOM
    uint32_t scale_denom; // scaling denominator for non-key frame, from 8~16
    uint32_t scale_kf_denom; // scaling denominator for key frame, from 8~16
} SvtRefFrameScale;

typedef struct SvtAv2RoiMapEvt {
    uint64_t                start_picture_number;
    uint8_t*                b64_seg_map;
    int16_t                 seg_qp[8]; // 8: MAX_SEGMENTS
    int8_t                  max_seg_id;
    struct SvtAv2RoiMapEvt* next;
} SvtAv2RoiMapEvt;

typedef struct SvtAv2RoiMap {
    uint32_t         evt_num;
    SvtAv2RoiMapEvt* evt_list;
    SvtAv2RoiMapEvt* cur_evt;
    int16_t*         qp_map;
    char*            buf;
} SvtAv2RoiMap;

typedef struct SvtAv2InputPicDef {
    uint16_t input_luma_width; // input luma width aligned to 8, this is used during encoding
    uint16_t input_luma_height; // input luma height aligned to 8, this is used during encoding
    uint16_t input_pad_bottom;
    uint16_t input_pad_right;
} SvtAv2InputPicDef;

typedef struct SvtAv2RateInfo {
    // Sequence QP used in CRF/CQP algorithm. Over writes the sequence QP.
    uint32_t seq_qp;
    uint32_t target_bit_rate;
} SvtAv2RateInfo;

typedef struct SvtAv2FrameRateInfo {
    // Sequence frame rate which over writes the sequence frame rate.
    uint32_t frame_rate_numerator;
    uint32_t frame_rate_denominator;
} SvtAv2FrameRateInfo;

typedef struct SvtAv2ComputeQualityInfo {
    bool compute_psnr;
    bool compute_ssim;
} SvtAv2ComputeQualityInfo;

/*!\brief Structure containing film grain synthesis parameters for a frame
     *
     * This structure contains input parameters for film grain synthesis
     */
typedef struct {
    // Whether the decoder should apply film grain
    int32_t apply_grain;

    // Whether the decoder should update the film grain parameters from previous frame
    int32_t update_parameters;

    // 8 bit values indicating grain scaling points for the luma plane
    int32_t scaling_points_y[14][2];
    int32_t num_y_points; // value: 0..14

    // 8 bit values indicating grain scaling points for the blue chroma plane
    int32_t scaling_points_cb[10][2];
    int32_t num_cb_points; // value: 0..10

    // 8 bit values indicating grain scaling points for the red chroma plane
    int32_t scaling_points_cr[10][2];
    int32_t num_cr_points; // value: 0..10

    // A value by which to shift scaling points, typically 8
    int32_t scaling_shift; // values : 8..11

    // Number of auto-regressive coefficients
    int32_t ar_coeff_lag; // values:  0..3

    // 8 bit values representing auto-regressive coefficients for each plane
    int32_t ar_coeffs_y[24];
    int32_t ar_coeffs_cb[25];
    int32_t ar_coeffs_cr[25];

    // Shift value: AR coeffs range
    // 6: [-2, 2)
    // 7: [-1, 1)
    // 8: [-0.5, 0.5)
    // 9: [-0.25, 0.25)
    int32_t ar_coeff_shift; // values : 6..9

    // A multiplier for the cb component used in derivation of the
    // input index to the cb component scaling function.
    int32_t cb_mult; // 8 bits
    // A multiplier for the average luma component used in derivation of the input index to the cb
    // component scaling function.
    int32_t cb_luma_mult; // 8 bits
    // An offset used in derivation of the input index to the cb component scaling function.
    int32_t cb_offset; // 9 bits

    // A multiplier for the cr component used in derivation of the
    // input index to the cr component scaling function.
    int32_t cr_mult; // 8 bits
    // A multiplier for the average luma component used in derivation of the input index to the cr
    // component scaling function.
    int32_t cr_luma_mult; // 8 bits
    // An offset used in derivation of the input index to the cr component scaling function.
    int32_t cr_offset; // 9 bits

    // Whether overlap between film grain blocks should be applied
    int32_t overlap_flag;

    // Whether to clip to studio range after film grain is generated
    int32_t clip_to_restricted_range;

    int32_t bit_depth; // video bit depth

    // Whether to apply film grain to chroma planes based on the luma plane
    int32_t chroma_scaling_from_luma;

    // Specifies how much the random numbers should be scaled down during grain synthesis
    int32_t grain_scale_shift;

    // A random seed for the decoder to use for grain generation
    uint16_t random_seed;

    // Whether the encoder should ignore the ref frame map when coding film grain
    int32_t ignore_ref;
} AomFilmGrain;

/**
CPU FLAGS
*/
typedef uint64_t SvtCpuFlags;
#ifdef ARCH_X86_64
#define SVT_CPU_FLAGS_MMX (1 << 0)
#define SVT_CPU_FLAGS_SSE (1 << 1)
#define SVT_CPU_FLAGS_SSE2 (1 << 2)
#define SVT_CPU_FLAGS_SSE3 (1 << 3)
#define SVT_CPU_FLAGS_SSSE3 (1 << 4)
#define SVT_CPU_FLAGS_SSE4_1 (1 << 5)
#define SVT_CPU_FLAGS_SSE4_2 (1 << 6)
#define SVT_CPU_FLAGS_AVX (1 << 7)
#define SVT_CPU_FLAGS_AVX2 (1 << 8)
#define SVT_CPU_FLAGS_AVX512F (1 << 9)
#define SVT_CPU_FLAGS_AVX512CD (1 << 10)
#define SVT_CPU_FLAGS_AVX512DQ (1 << 11)
#define SVT_CPU_FLAGS_AVX512BW (1 << 14)
#define SVT_CPU_FLAGS_AVX512VL (1 << 15)
// AVX512 extensions supported on Icelake and later (Zen 4 and later on AMD)
#define SVT_CPU_FLAGS_AVX512ICL (1 << 16)
#elif defined(ARCH_AARCH64)
// Armv8.0-A mandatory Neon instructions.
#define SVT_CPU_FLAGS_NEON (1 << 0)
// Armv8.0-A optional CRC32 instructions, mandatory from Armv8.1-A.
#define SVT_CPU_FLAGS_ARM_CRC32 (1 << 1)
// Armv8.0-A optional Neon rounding doubling multiply accumulate instructions, mandatory from Armv8.1-A.
#define SVT_CPU_FLAGS_NEON_RDM (1 << 2)
// Armv8.2-A optional Neon dot-product instructions, mandatory from Armv8.4-A.
#define SVT_CPU_FLAGS_NEON_DOTPROD (1 << 3)
// Armv8.2-A optional Neon i8mm instructions, mandatory from Armv8.6-A.
#define SVT_CPU_FLAGS_NEON_I8MM (1 << 4)
// Armv8.2-A optional SVE instructions, mandatory from Armv9.0-A.
#define SVT_CPU_FLAGS_SVE (1 << 5)
// Armv9.0-A SVE2 instructions.
#define SVT_CPU_FLAGS_SVE2 (1 << 6)
// sad_loop_kernel has special code for this core.
#define SVT_CPU_FLAGS_NEOVERSE_V2 (1 << 7)

#endif
#define SVT_CPU_FLAGS_INVALID (1ULL << (sizeof(SvtCpuFlags) * 8ULL - 1ULL))
#define SVT_CPU_FLAGS_ALL ((SVT_CPU_FLAGS_INVALID >> 1) - 1)

#ifdef __cplusplus
}
#endif // __cplusplus

#endif // SVT_AV2_H
