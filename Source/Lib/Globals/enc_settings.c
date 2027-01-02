/*
* Copyright(c) 2022 Intel Corporation
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/
// SUMMARY
//   Contains the encoder settings API functions

/**************************************
 * Includes
 **************************************/
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <ctype.h>
#include "svt_av2_version.h"
#include "definitions.h"
#include "svt_av2_enc.h"
#include "svt_av2_metadata.h"
#include "enc_settings.h"
#include "entropy_coding.h"

#include "svt_log.h"
#include "utility.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#endif

/******************************************
* Verify Settings
******************************************/
SvtErrorType svt_av2_verify_settings(SequenceControlSet* scs) {
    SvtErrorType            return_error = SVT_ErrorNone;
    SvtAv2EncConfiguration* config       = &scs->static_config;

    if (scs->max_input_luma_width < 1) {
        SVT_ERROR("Source Width must be at least 1\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->max_input_luma_height < 1) {
        SVT_ERROR("Source Height must be at least 1\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->pred_structure > RANDOM_ACCESS) {
        SVT_ERROR("Pred Structure must be [%d (ALL_INTRA), %d (LOW_DELAY), or %d (RANDOM_ACCESS)]\n",
                  ALL_INTRA,
                  LOW_DELAY,
                  RANDOM_ACCESS);
        return_error = SVT_ErrorBadParameter;
    }
    if (config->pred_structure == LOW_DELAY && config->pass > 0) {
        SVT_ERROR("Multi-passes is not support with Low Delay mode \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->maximum_buffer_size_ms < 20 || config->maximum_buffer_size_ms > 10000) {
        SVT_ERROR("The maximum buffer size must be between [20, 10000]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->starting_buffer_level_ms < 20 || config->starting_buffer_level_ms > 10000) {
        SVT_ERROR("The initial buffer size must be between [20, 10000] \n");
        return_error = SVT_ErrorBadParameter;
    } else if (config->starting_buffer_level_ms >= config->maximum_buffer_size_ms) {
        SVT_WARN(
            "The initial buffer size must be less than maximum buffer size. Defaulting optimal "
            "buffer size to maximum buffer size - 1 (%u)\n",
            config->maximum_buffer_size_ms - 1);
        config->starting_buffer_level_ms = (config->maximum_buffer_size_ms - 1);
    }

    if (config->optimal_buffer_level_ms < 20 || config->optimal_buffer_level_ms > 10000) {
        SVT_ERROR("The optimal buffer size must be between [20, 10000]\n");
        return_error = SVT_ErrorBadParameter;
    } else if (config->optimal_buffer_level_ms >= config->maximum_buffer_size_ms) {
        SVT_WARN(
            "The optimal buffer size must be less than maximum buffer size. Defaulting optimal "
            "buffer size to maximum buffer size - 1 (%u)\n",
            config->maximum_buffer_size_ms - 1);
        config->optimal_buffer_level_ms = (config->maximum_buffer_size_ms - 1);
    }

    if (config->over_shoot_pct > 100) {
        SVT_ERROR("The overshoot percentage must be between [0, 100] \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->mbr_over_shoot_pct > 100) {
        SVT_ERROR("The max bitrate overshoot percentage must be between [0, 100] \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->under_shoot_pct > 100) {
        SVT_ERROR("The undershoot percentage must be between [0, 100] \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->target_bit_rate > 100000000) {
        SVT_ERROR("The target bit rate must be between [0, 100000] kbps \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->max_bit_rate > 100000000) {
        SVT_ERROR("The maximum bit rate must be between [0, 100000] kbps \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->vbr_max_section_pct > 10000) {
        SVT_ERROR("The max section percentage must be between [0, 10000] \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->vbr_min_section_pct > 100) {
        SVT_ERROR("he min section percentage must be between [0, 100] \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->gop_constraint_rc &&
        ((config->rate_control_mode != SVT_AV2_RC_MODE_VBR) || config->intra_period_length < 119)) {
        SVT_ERROR(
            "Gop constraint rc is only supported with VBR mode when Gop size is "
            "greater than 119 \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->gop_constraint_rc) {
        SVT_WARN(
            "The GoP constraint RC mode is a work-in-progress project, and is only "
            "available for demos, experimentation, and further development uses and should not be "
            "used for benchmarking until fully implemented.\n");
    }

    if (config->force_key_frames &&
        (config->rate_control_mode == SVT_AV2_RC_MODE_CBR || config->pred_structure == LOW_DELAY)) {
        SVT_WARN(
            "Force key frames is now supported for lowdelay but the force_key_frames flag"
            " does not need to be set be on. Please follow the app samples shown by the FTR_KF_ON_FLY_SAMPLE"
            " macro on how to use it. force_key_frames will now be set to 0 \n");
        config->force_key_frames = 0;
    }
    if (config->force_key_frames && config->rate_control_mode == SVT_AV2_RC_MODE_VBR) {
        SVT_ERROR("Force key frames is not supported for VBR mode \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF && (config->max_bit_rate != 0)) {
        SVT_ERROR("Max Bitrate only supported with CRF mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode == SVT_AV2_RC_MODE_CBR && config->pred_structure != LOW_DELAY) {
        SVT_ERROR("CBR Rate control is currently not supported for RANDOM_ACCESS/ALL_INTRA, use VBR mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode == SVT_AV2_RC_MODE_VBR && config->pred_structure == LOW_DELAY) {
        SVT_ERROR("VBR Rate control is currently not supported for LOW_DELAY, use CBR mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode == SVT_AV2_RC_MODE_VBR &&
        (config->pred_structure == ALL_INTRA || config->intra_period_length == 0 || config->avif)) {
        SVT_ERROR("VBR Rate control is currently not supported for all intra coding, use CRF mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    // Capped CRF derives its q-index corrections from TPL, which is off for all intra and low delay coding and without
    // adaptive quantization: the cap would be ignored
    if (config->rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF && config->max_bit_rate != 0) {
        if (config->pred_structure == ALL_INTRA || config->intra_period_length == 0 || config->avif) {
            SVT_ERROR("Max Bitrate (capped CRF) is currently not supported for all intra coding\n");
            return_error = SVT_ErrorBadParameter;
        } else if (config->pred_structure == LOW_DELAY) {
            SVT_ERROR("Max Bitrate (capped CRF) is currently not supported for LOW_DELAY\n");
            return_error = SVT_ErrorBadParameter;
        } else if (config->aq_mode == 0) {
            SVT_ERROR("Max Bitrate only supported with CRF mode, not with CQP (--aq-mode 0)\n");
            return_error = SVT_ErrorBadParameter;
        }
    }
    if (config->rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF && config->target_bit_rate != DEFAULT_TBR) {
        SVT_ERROR("Target Bitrate only supported when --rc is  1/2 (VBR/CBR). Current --rc: %d\n",
                  config->rate_control_mode);
        return_error = SVT_ErrorBadParameter;
    }

    if (scs->max_input_luma_width > 16384) {
        SVT_ERROR("Source Width must be less than or equal to 16384\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (scs->max_input_luma_height > 8704) {
        SVT_ERROR("Source Height must be less than or equal to 8704)\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (scs->seq_header.max_frame_width < 1) {
        SVT_ERROR("Forced Max Width must be at least 1\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->seq_header.max_frame_height < 1) {
        SVT_ERROR("Forced Max Height must be at least 1\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->seq_header.max_frame_width > 16384) {
        SVT_ERROR("Forced Max Width must be less than or equal to 16384\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->seq_header.max_frame_height > 8704) {
        SVT_ERROR("Forced Max Height must be less than or equal to 8704)\n");
        return_error = SVT_ErrorBadParameter;
    }

    // This is not an AV1 spec limitation, but an implementation limitation in the encoder
    // This check will stay in place until restoration filtering can handle these dimensions
    if ((scs->max_input_luma_width >= 1 && scs->max_input_luma_width < 64) ||
        (scs->max_input_luma_height >= 1 && scs->max_input_luma_height < 64)) {
        if (config->aq_mode != 0) {
            SVT_WARN("AQ mode %i is unsupported with source dimensions (%i / %i), setting AQ mode to 0\n",
                     config->aq_mode,
                     scs->max_input_luma_width,
                     scs->max_input_luma_height);
            config->aq_mode = 0;
        }
        if (config->enable_restoration_filtering != 0) {
            SVT_WARN(
                "Restoration Filtering is unsupported with source dimensions (%i / %i), disabling "
                "Restoration Filtering\n",
                scs->max_input_luma_width,
                scs->max_input_luma_height);
            config->enable_restoration_filtering = 0;
        }
    }

    if ((scs->max_input_luma_width > scs->seq_header.max_frame_width) ||
        (scs->max_input_luma_height > scs->seq_header.max_frame_height)) {
        SVT_ERROR(
            "Source Width/Height must be less than or equal to Forced Max "
            "Width/Height\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->level != 0) {
        BitstreamLevel bl;
        bl.major = config->level / 10;
        bl.minor = config->level % 10;
        // Defined AV1 levels only have major versions 2-9 and minor versions 0-3
        if (bl.minor > LEVEL_MINOR_MAX || bl.major < LEVEL_MAJOR_MIN || bl.major > LEVEL_MAJOR_MAX) {
            SVT_ERROR("Invalid or undefined level specified: %d.%d. See AV1 spec Annex A for defined levels.\n",
                      bl.major,
                      bl.minor);
            return_error = SVT_ErrorBadParameter;
        } else {
            // Some levels in the allowable range are undefined by the spec.
            const uint8_t seq_level_idx = major_minor_to_seq_level_idx(bl);
            if (!SV1_is_valid_seq_level_idx(seq_level_idx)) {
                SVT_ERROR("Invalid or undefined level specified: %d.%d. See AV1 spec Annex A for defined levels.\n",
                          bl.major,
                          bl.minor);
                return_error = SVT_ErrorBadParameter;
            }
        }
    }

    const int32_t min_config_qindex = svt_av2_get_min_config_qindex(config->encoder_bit_depth);
    const int32_t max_config_qindex = (int32_t)svt_av2_get_max_config_qindex();
    const int32_t qindex_offset     = svt_av2_get_qindex_bit_depth_offset(config->encoder_bit_depth);
    const int32_t min_qindex        = min_config_qindex + qindex_offset;
    const int32_t max_qindex        = max_config_qindex + qindex_offset;

    if (config->qp < min_qindex || config->qp > max_qindex) {
        SVT_ERROR("%s must be [%d - %d]\n", config->aq_mode ? "CRF" : "QIndex", min_config_qindex, max_config_qindex);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->hierarchical_levels > 5) {
        SVT_ERROR("Hierarchical Levels supported [0-5]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if ((config->intra_period_length < -2 || config->intra_period_length > 2 * ((1 << 30) - 1)) &&
        config->rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF) {
        SVT_ERROR("The intra period must be [-2, 2^31-2]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if ((config->intra_period_length < 0) && config->rate_control_mode == SVT_AV2_RC_MODE_VBR) {
        SVT_ERROR("The intra period must be > 0 for RateControlMode %d\n", config->rate_control_mode);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->intra_refresh_type > 2 || config->intra_refresh_type < 1) {
        SVT_ERROR("Invalid intra Refresh Type [1-2]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->enable_dlf_flag > 2) {
        SVT_ERROR("Invalid LoopFilterEnable. LoopFilterEnable must be [0 - 2]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->rate_control_mode > SVT_AV2_RC_MODE_CBR &&
        (config->pass == ENC_FIRST_PASS || config->rc_stats_buffer.buf)) {
        SVT_ERROR("Only rate control mode 0~2 are supported for 2-pass \n");
        return_error = SVT_ErrorBadParameter;
    }
    // Stats file is checked by the app in handle_stats_file, but must be re-checked here since ffmpeg calls
    // the library but not the app
    if (config->rate_control_mode == SVT_AV2_RC_MODE_VBR && config->pass == ENC_SECOND_PASS) {
        if (!config->rc_stats_buffer.buf) {
            SVT_ERROR("RC stats buffer not available \n");
            return_error = SVT_ErrorBadParameter;
        } else if (config->rc_stats_buffer.sz == 0) {
            SVT_ERROR("RC stats buffer size is 0 \n");
            return_error = SVT_ErrorBadParameter;
        }
    }
    // The second pass indexes arrays with fields of the stats: a buffer that is not the output of a first pass is
    // rejected
    if (config->pass == ENC_SECOND_PASS && config->rc_stats_buffer.buf && config->rc_stats_buffer.sz &&
        !svt_av2_first_pass_stats_are_valid(config->rc_stats_buffer.buf, config->rc_stats_buffer.sz)) {
        SVT_ERROR("RC stats buffer is not valid: it must hold the stats of the first pass of this encode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->profile > SVT_PROFILE_MAIN_444_10_IP1 && config->profile != SVT_PROFILE_CONFIGURABLE) {
        SVT_ERROR("Invalid profile %d, the valid profiles are 0 to 4 and 31\n", config->profile);
        return_error = SVT_ErrorBadParameter;
    }

    // Check if the current input video is conformant with the Level constraint
    if (scs->frame_rate > 240) {
        SVT_ERROR("The maximum allowed frame rate is 240 fps\n");
        return_error = SVT_ErrorBadParameter;
    }
    // Check that the frame_rate is non-zero
    if (!scs->frame_rate) {
        SVT_ERROR("The frame rate should be greater than 0 fps \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->static_config.frame_rate_numerator == 0 || scs->static_config.frame_rate_denominator == 0) {
        SVT_ERROR("The frame_rate_numerator and frame_rate_denominator must be greater than 0\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->recode_loop > 4) {
        SVT_ERROR("The recode_loop must be [0 - 4] \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode > SVT_AV2_RC_MODE_CBR) {
        SVT_ERROR("The rate control mode must be [0 - 2] \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->look_ahead_distance > MAX_LAD && config->look_ahead_distance != (uint32_t)~0) {
        SVT_ERROR("The lookahead distance must be [0 - %d] \n", MAX_LAD);

        return_error = SVT_ErrorBadParameter;
    }
    if ((unsigned)config->tile_rows > 6 || (unsigned)config->tile_columns > 6) {
        SVT_ERROR("Log2Tile rows/cols must be [0 - 6] \n");
        return_error = SVT_ErrorBadParameter;
    }
    if ((1u << config->tile_rows) * (1u << config->tile_columns) > 128 || config->tile_columns > 4) {
        SVT_ERROR("MaxTiles is 128 and MaxTileCols is 16 (Annex A.3) \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (!config->lossless) {
        if (config->max_qp_allowed < min_qindex || config->max_qp_allowed > max_qindex) {
            SVT_ERROR("MaxQIndexAllowed must be [%d - %d]\n", min_config_qindex, max_config_qindex);
            return_error = SVT_ErrorBadParameter;
        } else if (config->min_qp_allowed < min_qindex || config->min_qp_allowed > max_qindex) {
            SVT_ERROR("MinQIndexAllowed must be [%d - %d]\n", min_config_qindex, max_config_qindex);
            return_error = SVT_ErrorBadParameter;
        } else if (config->min_qp_allowed > config->max_qp_allowed) {
            SVT_ERROR("MinQIndexAllowed must be smaller than or equal to MaxQIndexAllowed\n");
            return_error = SVT_ErrorBadParameter;
        }
    }
    if (config->use_fixed_qindex_offsets > 2) {
        SVT_ERROR("The use_fixed_q_offsets must be [0 - 2] \n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->key_frame_qindex_offset < -64 || config->key_frame_qindex_offset > 63) {
        SVT_ERROR("Invalid key_frame_q_offset. key_frame_q_offset must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Only index by hierarchical_levels once it is known valid: the arrays hold
    // SVT_MAX_TEMPORAL_LAYERS entries, so an out-of-range level reads past the end and
    // floods the log, hiding the invalid-level error that was already reported above.
    if (config->hierarchical_levels <= 5) {
        for (uint8_t i = 0; i < config->hierarchical_levels + 1; ++i) {
            if (config->qindex_offsets[i] < -64 || config->qindex_offsets[i] > 63) {
                SVT_ERROR("Invalid q_offsets. q_offsets must be [-64 - 63]\n");
                return_error = SVT_ErrorBadParameter;
            }
        }
    }
    if (config->key_frame_chroma_qindex_offset < -64 || config->key_frame_chroma_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid key_frame_chroma_q_offset. key_frame_chroma_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->luma_y_dc_qindex_offset < -64 || config->luma_y_dc_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid luma_y_dc_q_offset. luma_y_dc_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->chroma_u_dc_qindex_offset < -64 || config->chroma_u_dc_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid chroma_u_dc_q_offset. chroma_u_dc_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->chroma_u_ac_qindex_offset < -64 || config->chroma_u_ac_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid chroma_u_ac_q_offset. chroma_u_ac_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->chroma_v_dc_qindex_offset < -64 || config->chroma_v_dc_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid chroma_v_dc_q_offset. chroma_v_dc_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->chroma_v_ac_qindex_offset < -64 || config->chroma_v_ac_qindex_offset > 63) {
        SVT_ERROR(
            "Invalid chroma_v_ac_q_offset. chroma_v_ac_q_offset "
            "must be [-64 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Same guard as for qindex_offsets above.
    if (config->hierarchical_levels <= 5) {
        for (uint8_t i = 0; i < config->hierarchical_levels + 1; ++i) {
            if (config->chroma_qindex_offsets[i] < -64 || config->chroma_qindex_offsets[i] > 63) {
                SVT_ERROR("Invalid chroma_q_offsets. chroma_q_offsets must be [-64 - 63]\n");
                return_error = SVT_ErrorBadParameter;
            }
        }
    }
    if (config->startup_qp_offset < -63 || config->startup_qp_offset > 63) {
        SVT_ERROR("Invalid startup_q_offset. startup_q_offset must be [-63 - 63]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->stat_report == 1) {
        SVT_WARN("Enabling StatReport can decrease encoding speed\n");
    }

    if (config->stat_report > 1) {
        SVT_ERROR("Invalid StatReport. StatReport must be [0 - 1]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->screen_content_mode > 2) {
        SVT_ERROR("Invalid screen_content_mode. screen_content_mode must be [0 - 2]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (scs->static_config.aq_mode > 2) {
        SVT_ERROR("Invalid adaptive quantization (AQ) mode. AQ mode must be [0-2]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if ((config->encoder_bit_depth != 8) && (config->encoder_bit_depth != 10)) {
        SVT_ERROR("Encoder Bit Depth shall be only 8 or 10 \n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->encoder_color_format < SVT_YUV420 || config->encoder_color_format > SVT_YUV444) {
        SVT_ERROR("Only 4:2:0, 4:2:2 and 4:4:4 color formats are supported\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Chroma formats allowed by each profile (AV2 Table A.1); every profile allows 8-bit and 10-bit
    if (config->encoder_color_format == SVT_YUV422 && config->profile != SVT_PROFILE_MAIN_422_10_IP1 &&
        config->profile != SVT_PROFILE_CONFIGURABLE) {
        SVT_ERROR("4:2:2 color format requires profile 3 or 31\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->encoder_color_format == SVT_YUV444 && config->profile != SVT_PROFILE_MAIN_444_10_IP1 &&
        config->profile != SVT_PROFILE_CONFIGURABLE) {
        SVT_ERROR("4:4:4 color format requires profile 4 or 31\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->use_cpu_flags & SVT_CPU_FLAGS_INVALID) {
#ifdef ARCH_AARCH64
        SVT_ERROR(
            "param '--asm' have invalid value.\n"
            "Value should be [0 - 7] or [c, neon, crc32, neon_rdm, neon_dotprod, neon_i8mm, sve, sve2, max]\n");
#else
        SVT_ERROR(
            "param '--asm' have invalid value.\n"
            "Value should be [0 - 11] or [c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, "
            "avx2, avx512, avx512icl, max]\n");
#endif
        return_error = SVT_ErrorBadParameter;
    }

    // HBD mode decision
    if (scs->enable_hbd_mode_decision < (int8_t)(-1) || scs->enable_hbd_mode_decision > 2) {
        SVT_ERROR("Invalid HBD mode decision flag [-1 - 2], your input: %d\n", scs->enable_hbd_mode_decision);
        return_error = SVT_ErrorBadParameter;
    }

    // CDEF
    if (config->cdef_level > 3 || config->cdef_level < -1) {
        SVT_ERROR("Invalid CDEF level [0 - 3, -1 for auto], your input: %d\n", config->cdef_level);
        return_error = SVT_ErrorBadParameter;
    }

    // Restoration Filtering
    if (config->enable_restoration_filtering != 0 && config->enable_restoration_filtering != 1 &&
        config->enable_restoration_filtering != -1) {
        SVT_ERROR("Invalid restoration flag [0 - 1, -1 for auto], your input: %d\n",
                  config->enable_restoration_filtering);
        return_error = SVT_ErrorBadParameter;
    }

    // GDF
    if (config->enable_gdf != 0 && config->enable_gdf != 1 && config->enable_gdf != -1) {
        SVT_ERROR("Invalid GDF flag [0 - 1, -1 for auto], your input: %d\n", config->enable_gdf);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->enable_mfmv != 0 && config->enable_mfmv != 1 && config->enable_mfmv != -1) {
        SVT_ERROR(
            "Invalid motion field motion vector flag [0/1 or -1 for auto], your "
            "input: %d\n",
            config->enable_mfmv);
        return_error = SVT_ErrorBadParameter;
    }
    if (config->fast_decode > 2) {
        SVT_ERROR(
            "Invalid fast decode flag [0 - 2, 0 for no decoder-targeted optimization], your "
            "input: %d\n",
            config->fast_decode);
        return_error = SVT_ErrorBadParameter;
    }
    if (config->tune > TUNE_VMAF) {
        SVT_ERROR(
            "Invalid tune flag [0 - 5, 0 for VQ, 1 for PSNR, 2 for SSIM, 3 for IQ, 4 for MS_SSIM, and 5 for VMAF], "
            "your input: "
            "%d\n",
            config->tune);
        return_error = SVT_ErrorBadParameter;
    }
    // RC: SSIM, IQ, MS_SSIM, VMAF -> CRF only (VBR, CBR not supported)
    if (config->tune == TUNE_SSIM || config->tune == TUNE_IQ || config->tune == TUNE_MS_SSIM ||
        config->tune == TUNE_VMAF) {
        if (config->rate_control_mode != 0) {
            SVT_ERROR("Tune %s only supports CRF rate control mode\n",
                      config->tune == TUNE_SSIM       ? "SSIM"
                          : config->tune == TUNE_IQ   ? "IQ"
                          : config->tune == TUNE_VMAF ? "VMAF"
                                                      : "MS_SSIM");
            return_error = SVT_ErrorBadParameter;
        }
    }

    // pred_struct: SSIM, MS_SSIM -> ALL_INTRA and RA only (LOW_DELAY not supported)
    if (config->tune == TUNE_SSIM || config->tune == TUNE_MS_SSIM) {
        if (config->pred_structure == LOW_DELAY) {
            SVT_ERROR("Tune %s only supports all-intra and random access prediction structures\n",
                      config->tune == TUNE_SSIM ? "SSIM" : "MS_SSIM");
            return_error = SVT_ErrorBadParameter;
        }
    }

    // pred_struct: VMAF -> RA only (ALL_INTRA and LOW_DELAY not supported)
    if (config->tune == TUNE_VMAF && (config->pred_structure == ALL_INTRA || config->pred_structure == LOW_DELAY)) {
        SVT_ERROR("Tune VMAF only supports random access prediction structure\n");
        return_error = SVT_ErrorBadParameter;
    }

    // pred_struct: IQ -> ALL_INTRA and LOW_DELAY only (RA not supported); LOW_DELAY is experimental
    if (config->tune == TUNE_IQ && config->pred_structure == RANDOM_ACCESS) {
        SVT_ERROR("Tune IQ only supports all-intra and low delay (experimental) prediction structures\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->tune == TUNE_IQ && config->pred_structure == LOW_DELAY) {
        SVT_WARN("Tune IQ with low delay prediction structure is experimental\n");
    }

    if (config->resize_mode > RESIZE_RANDOM_ACCESS) {
        SVT_ERROR("Invalid resize-mode %d, should be in the range [%d - %d]\n",
                  config->resize_mode,
                  RESIZE_NONE,
                  RESIZE_RANDOM_ACCESS);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->resize_kf_denom < MIN_RESIZE_DENOM || config->resize_kf_denom > MAX_RESIZE_DENOM) {
        SVT_ERROR("Invalid resize-kf-denom %d, should be in the range [%d - %d]\n",
                  config->resize_kf_denom,
                  MIN_RESIZE_DENOM,
                  MAX_RESIZE_DENOM);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->resize_denom < MIN_RESIZE_DENOM || config->resize_denom > MAX_RESIZE_DENOM) {
        SVT_ERROR("Invalid resize-denom %d, should be in the range [%d - %d]\n",
                  config->resize_denom,
                  MIN_RESIZE_DENOM,
                  MAX_RESIZE_DENOM);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->matrix_coefficients == 0 && config->encoder_color_format != SVT_YUV444) {
        SVT_ERROR(
            "Identity matrix (matrix_coefficient = 0) may be used only with 4:4:4 "
            "color format.\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->rate_control_mode == SVT_AV2_RC_MODE_VBR && config->intra_period_length == -1) {
        SVT_ERROR(
            "keyint = -1 is not supported for modes other than CRF rate control "
            "encoding modes.\n");
        return_error = SVT_ErrorBadParameter;
    }
    // Resolutions above 4K are allowed at every supported preset, but need a lot of memory at the slow presets
    if (!scs->allintra && (uint64_t)(scs->max_input_luma_width * scs->max_input_luma_height) > INPUT_SIZE_4K_TH &&
        config->enc_mode <= ENC_M5) {
        SVT_WARN("Resolutions above 4K need a large amount of memory at preset M%d.\n", config->enc_mode);
    }
    if (config->pass > 0 && scs->static_config.enable_overlays) {
        SVT_ERROR(
            "The overlay frames feature is currently not supported with multi-pass "
            "encoding\n");
        return_error = SVT_ErrorBadParameter;
    }
    int pass = config->pass;

    if (pass < 0 || pass > 2) {
        SVT_ERROR("%d pass encode is not supported. --pass has a range of [0-2]\n", pass);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->intra_refresh_type != 2 && pass > 0) {
        SVT_ERROR("Multi-pass encode only supports closed-gop configurations.\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->pass > 1 && config->rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF) {
        SVT_ERROR("CRF does not support multi-pass. Use single pass.\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->aq_mode == 0 && config->rate_control_mode) {
        SVT_ERROR("Adaptive quantization can not be turned OFF when RC ON\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->sframe_dist < 0) {
        SVT_ERROR("Switch frame interval must be >= 0\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->sframe_dist > 0 && config->hierarchical_levels == 0) {
        SVT_ERROR("Switch frame feature does not support flat IPPP\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->sframe_dist > 0 &&
        (config->sframe_mode < SFRAME_STRICT_BASE || config->sframe_mode > SFRAME_DEC_POSI_BASE)) {
        SVT_ERROR("Invalid switch frame mode %d, should be in the range [%d - %d]\n",
                  config->sframe_mode,
                  SFRAME_STRICT_BASE,
                  SFRAME_DEC_POSI_BASE);
        return_error = SVT_ErrorBadParameter;
    }
    if (config->sframe_posi.sframe_posis && !IS_SFRAME_FLEXIBLE_INSERT(config->sframe_mode)) {
        SVT_ERROR("S-Frame positions are only supported in S-Frame Flexible ARF mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->sframe_posi.sframe_qp_num && config->rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF) {
        SVT_ERROR("S-Frame q-index feature only supports CRF/CQP rate control mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if ((config->sframe_posi.sframe_qps && config->sframe_posi.sframe_qp_offsets) ||
        (config->sframe_qp > 0 && config->sframe_qp_offset != 0)) {
        SVT_ERROR("S-Frame q-index feature cannot support q-index value and q-index offset at same time\n");
        return_error = SVT_ErrorBadParameter;
    }

    // color description
    if (config->color_primaries == 0 || config->color_primaries == 3 ||
        (config->color_primaries >= 13 && config->color_primaries <= 21) || config->color_primaries > 22) {
        SVT_WARN("Value %u for color_primaries is reserved and not recommended for usage.\n", config->color_primaries);
    }
    if (config->transfer_characteristics == 0 || config->transfer_characteristics == 3 ||
        config->transfer_characteristics > 18) {
        SVT_WARN("Value %u for transfer_characteristics is reserved and not recommended for usage.\n",
                 config->transfer_characteristics);
    }

    if (config->matrix_coefficients == 3 || config->matrix_coefficients > 14) {
        SVT_WARN("Value %u for matrix_coefficients is reserved and not recommended for usage.\n",
                 config->matrix_coefficients);
    }

    if (config->chroma_sample_position < SVT_CSP_UNKNOWN || config->chroma_sample_position > SVT_CSP_COLOCATED) {
        if (config->chroma_sample_position != SVT_CSP_RESERVED) {
            SVT_ERROR("Chroma sample position %d is unknown.\n", config->chroma_sample_position);
            return_error = SVT_ErrorBadParameter;
        } else {
            SVT_WARN(
                "Value %d for chroma_sample_position is reserved "
                "and not recommended for usage.\n",
                config->chroma_sample_position);
        }
    }

    if (config->film_grain_denoise_strength > 0 && config->enc_mode > 6) {
        SVT_WARN(
            "It is recommended to not use Film Grain for presets greater than 6 as it "
            "produces a significant compute overhead. This combination should only be used for "
            "debug purposes.\n");
    }

    if (config->film_grain_denoise_strength > 50) {
        SVT_ERROR(
            "Film grain denoise strength is only supported for values between "
            "[0,50]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->film_grain_denoise_apply != 0 && config->film_grain_denoise_apply != 1) {
        SVT_ERROR("The film grain denoise apply signal can only have a value of 0 or 1\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Limit 8K & 16K support
    if ((uint64_t)(scs->max_input_luma_width * scs->max_input_luma_height) > INPUT_SIZE_4K_TH) {
        SVT_WARN(
            "8K and higher resolution support is currently a work-in-progress "
            "project, and is only available for demos, experimentation, and further development "
            "uses and should not be used for benchmarking until fully implemented.\n");
    }

    if (config->pred_structure == LOW_DELAY) {
        if (config->tune == TUNE_VQ) {
            SVT_WARN("Tune 0 is not applicable for low-delay, tune will be forced to 1.\n");
            config->tune = TUNE_PSNR;
        }

        if (config->enable_overlays) {
            SVT_ERROR("Overlay is not supported for low-delay.\n");
            return_error = SVT_ErrorBadParameter;
        }
    }

    if (!config->rtc && config->enc_mode >= ENC_M10) {
        SVT_WARN("Non-RTC M10+ are meant for automation tooling usage. Visual artifacts may occur otherwise.\n");
    }

    if (scs->static_config.scene_change_detection) {
        SVT_ERROR(
            "Scene change detection is not supported: SVT-AV2 handles scene changes in mode decision and does not "
            "insert key frames at scene changes\n");
        return_error = SVT_ErrorBadParameter;
    }
    if ((config->tile_columns > 0 || config->tile_rows > 0)) {
        SVT_WARN(
            "If you are using tiles with the intent of increasing the decoder speed, please also "
            "consider using --fast-decode 1 or 2, especially if the intended decoder is running with "
            "limited multi-threading capabilities.\n");
    }
    if (config->tune == TUNE_VQ && config->fast_decode > 0) {
        SVT_WARN(
            "--fast-decode has been developed and optimized with --tune 1. "
            "Please use it with caution when encoding with --tune 0. You can also consider using "
            "--tile-columns 1 if you are targeting a high quality encode and a multi-core "
            "high-performance decoder HW\n");
    }
    if (config->enable_qm && config->min_qm_level > config->max_qm_level) {
        SVT_ERROR("Min quant matrix level must not greater than max quant matrix level\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->enable_qm && config->min_chroma_qm_level > config->max_chroma_qm_level) {
        SVT_ERROR("Min chroma quant matrix level must not greater than max chroma quant matrix level\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->startup_mg_size != 0 && config->startup_mg_size != 2 && config->startup_mg_size != 3 &&
        config->startup_mg_size != 4) {
        SVT_ERROR("Startup MG size supported [0, 2, 3, 4]\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->startup_mg_size > config->hierarchical_levels) {
        SVT_ERROR("Startup MG size must less than or equal to hierarchical levels\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->startup_mg_size != 0 && config->rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF) {
        SVT_ERROR("Startup MG size feature only supports CRF/CQP rate control mode\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->startup_qp_offset != 0 && config->rate_control_mode != 0) {
        SVT_ERROR("Startup q-index offset only supports CRF/CQP rate control mode\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->variance_boost_strength < 1 || config->variance_boost_strength > 4) {
        SVT_ERROR("Variance Boost strength must be between 1 and 4\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->variance_octile < 1 || config->variance_octile > 8) {
        SVT_ERROR("Variance Boost octile must be between 1 and 8\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->tf_strength > 4 && config->tf_strength != TF_STRENGTH_AUTO) {
        SVT_ERROR("Temporal filtering strength must be between 0 and 4\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->variance_boost_curve > 2) {
        SVT_ERROR("Variance Boost curve must be between 0 and 2\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->luminance_qp_bias > 100) {
        SVT_ERROR("Luminance-based QP bias value must be between 0 and 100\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->sharpness > 7 || config->sharpness < -7) {
        SVT_ERROR("Sharpness level must be between -7 and 7\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->qp_scale_compress_strength > 3) {
        SVT_ERROR("QP scale compress strength must be between 0 and 3\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->max_tx_size != 32 && config->max_tx_size != 64) {
        SVT_ERROR("Supported Max TX size values are 32 and 64\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->ac_bias > 8.0 || config->ac_bias < 0.0) {
        SVT_ERROR("AC bias strength must be between 0.0 and 8.0\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Multi-view
    if (config->num_views < 1 || config->num_views > SVT_AV2_MAX_NUM_VIEWS) {
        SVT_ERROR("The number of views must be [1 - %d]\n", SVT_AV2_MAX_NUM_VIEWS);
        return_error = SVT_ErrorBadParameter;
    } else {
        for (int v = 0; v < config->num_views; v++) {
            if (config->multiview_view_types[v] > VIEW_EXPLICIT) {
                SVT_ERROR("Invalid view type %d for view %d. View types must be [0 - %d]\n",
                          config->multiview_view_types[v],
                          v,
                          VIEW_EXPLICIT);
                return_error = SVT_ErrorBadParameter;
            }
        }
        // The configured level is checked once the SB size is known (svt_av2_enc_set_parameter())
        if (config->num_views > 1) {
            if (svt_multiview_check_hierarchy(scs) != SVT_ErrorNone) {
                return_error = SVT_ErrorBadParameter;
            }
            if (svt_multiview_check_config(scs) != SVT_ErrorNone) {
                return_error = SVT_ErrorBadParameter;
            }
        }
    }
    if (config->multiview_dep_qindex_offset < -64 || config->multiview_dep_qindex_offset > 64) {
        SVT_ERROR("Invalid multiview_dep_qindex_offset. multiview_dep_qindex_offset must be [-64 - 64]\n");
        return_error = SVT_ErrorBadParameter;
    }

    // Presets above SVT_AV2_MAX_SUPPORTED_PRESET are already mapped down in copy_api_from_app()
    if (config->enc_mode < ENC_MRVS) {
        SVT_ERROR("Preset must be [%d - %d]\n", ENC_MRVS, SVT_AV2_MAX_SUPPORTED_PRESET);
        return_error = SVT_ErrorBadParameter;
    }

    if (config->tier > 1) {
        SVT_ERROR("Tier must be [0 - 1]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->level_of_parallelism > 6) {
        SVT_ERROR("Level of parallelism must be [0 - 6]. It does not correspond to a number of processors\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->enable_tf > 2) {
        SVT_ERROR("Temporal filtering mode must be [0 - 2]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->color_range > SVT_CR_FULL_RANGE) {
        SVT_ERROR("Color range must be [0 - 1]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->min_qm_level > 15 || config->max_qm_level > 15 || config->min_chroma_qm_level > 15 ||
        config->max_chroma_qm_level > 15) {
        SVT_ERROR("Quant matrix levels must be [0 - 15]\n");
        return_error = SVT_ErrorBadParameter;
    }

    if (config->rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF && config->target_bit_rate == 0) {
        SVT_ERROR("The target bit rate must be between [1, 100000] kbps\n");
        return_error = SVT_ErrorBadParameter;
    }

    for (int i = 0; i < SVT_AV2_FRAME_UPDATE_TYPES; i++) {
        if (config->lambda_scale_factors[i] < 0) {
            SVT_ERROR("Lambda scale factors must be non-negative\n");
            return_error = SVT_ErrorBadParameter;
            break;
        }
    }

    /* Features that are not supported yet: they crash or produce streams that the AV2 reference decoder rejects or
     * decodes differently from the encoder reconstruction. Remove an entry once the feature passes
     * test/param_check. */
    if (config->rtc) {
        SVT_ERROR("Real-time mode (rtc) is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->aq_mode == 1) {
        SVT_ERROR("AQ mode 1 (segmentation based) is not supported yet in SVT-AV2, use 0 or 2\n");
        return_error = SVT_ErrorBadParameter;
    }
    // The ROI map sets the q-index of the blocks through segmentation, which the AV2 bitstream writer does not signal:
    // the decoder would not apply the q-index offsets that the encoder reconstructs with
    if (config->enable_roi_map) {
        SVT_ERROR("ROI maps (segmentation based) are not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->lossless) {
        SVT_ERROR("Lossless coding is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->film_grain_denoise_strength > 0 || config->fgs_table) {
        SVT_ERROR("Film grain synthesis is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->enable_overlays) {
        SVT_ERROR("Overlay frames are not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->recode_loop == ALLOW_RECODE) {
        SVT_ERROR("Recode loop %d (recode all frames) is not supported yet in SVT-AV2\n", ALLOW_RECODE);
        return_error = SVT_ErrorBadParameter;
    }
    // Fixed resize is supported when every frame is coded at the same size: no reference is scaled
    if (config->resize_mode != RESIZE_NONE && config->resize_mode != RESIZE_FIXED) {
        SVT_ERROR("Resize mode %d is not supported yet in SVT-AV2, use 0 or 1\n", config->resize_mode);
        return_error = SVT_ErrorBadParameter;
    }
    if (config->resize_mode == RESIZE_FIXED && config->resize_kf_denom != config->resize_denom) {
        SVT_ERROR("Reference scaling (resize-kf-denom different from resize-denom) is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    // The frames are resized in single-pass encoding only (svt_aom_init_resize_picture)
    if (config->resize_mode != RESIZE_NONE && config->pass > 0) {
        SVT_ERROR("Resize is not supported yet with multi-pass encoding in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->frame_scale_evts.evt_num) {
        SVT_ERROR("Reference scaling (frame-resz-*) is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->sframe_dist > 0 || config->sframe_posi.sframe_num) {
        SVT_ERROR("Switch frames are not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (scs->seq_header.max_frame_width != scs->max_input_luma_width ||
        scs->seq_header.max_frame_height != scs->max_input_luma_height) {
        SVT_ERROR("A forced maximum frame size different from the source size is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->mastering_display.max_luma || config->content_light_level.max_cll ||
        config->content_light_level.max_fall) {
        SVT_ERROR("HDR metadata (mastering-display, content-light) is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    // The options below are read but not applied to the AV2 quantizer or the bitstream yet
    if (config->luma_y_dc_qindex_offset || config->chroma_u_dc_qindex_offset || config->chroma_u_ac_qindex_offset ||
        config->chroma_v_dc_qindex_offset || config->chroma_v_ac_qindex_offset) {
        SVT_ERROR("DC/AC q-index offsets (luma-y-dc, chroma-u/v-dc/ac) are not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    bool chroma_qindex_offsets = config->key_frame_chroma_qindex_offset != 0;
    for (int i = 0; i < SVT_MAX_TEMPORAL_LAYERS; i++) {
        chroma_qindex_offsets |= config->chroma_qindex_offsets[i] != 0;
    }
    if (chroma_qindex_offsets) {
        SVT_ERROR(
            "Chroma q-index offsets (chroma-qindex-offsets, key-frame-chroma-qindex-offset) are not supported "
            "yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->key_frame_qindex_offset && !config->use_fixed_qindex_offsets) {
        SVT_ERROR("key-frame-qindex-offset only applies with use-fixed-qindex-offsets 1 or 2\n");
        return_error = SVT_ErrorBadParameter;
    }
    // Tune IQ and MS_SSIM set these themselves (copy_api_from_app()); only reject explicit user values
    if (config->enable_qm && config->tune != TUNE_IQ && config->tune != TUNE_MS_SSIM) {
        SVT_ERROR("Quantization matrices (enable-qm) are not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }
    if (config->max_tx_size != 64 && config->tune != TUNE_IQ) {
        SVT_ERROR("Limiting the transform size (max-tx-size) is not supported yet in SVT-AV2\n");
        return_error = SVT_ErrorBadParameter;
    }

    /* Features that work but are not tuned or tested as thoroughly as random access */
    if (config->pred_structure == LOW_DELAY && !config->rtc) {
        SVT_WARN("Low delay coding is experimental in SVT-AV2, random access is the supported mode\n");
    }
    if (config->pred_structure == ALL_INTRA) {
        SVT_WARN("All intra coding is experimental in SVT-AV2, random access is the supported mode\n");
    }
    if (config->color_primaries != SVT_CICP_CP_UNSPECIFIED ||
        config->transfer_characteristics != SVT_CICP_TC_UNSPECIFIED ||
        config->matrix_coefficients != SVT_CICP_MC_UNSPECIFIED || config->color_range != SVT_CR_STUDIO_RANGE ||
        config->chroma_sample_position != SVT_CSP_UNKNOWN) {
        SVT_WARN(
            "Color description is not signaled in the bitstream yet (the AV2 content interpretation OBU is not "
            "implemented); the values are ignored\n");
    }

    for (uint32_t i = 0; i < config->frame_scale_evts.evt_num; i++) {
        const uint32_t denom    = config->frame_scale_evts.resize_denoms ? config->frame_scale_evts.resize_denoms[i]
                                                                         : MIN_RESIZE_DENOM;
        const uint32_t kf_denom = config->frame_scale_evts.resize_kf_denoms
            ? config->frame_scale_evts.resize_kf_denoms[i]
            : MIN_RESIZE_DENOM;
        if (denom < MIN_RESIZE_DENOM || denom > MAX_RESIZE_DENOM || kf_denom < MIN_RESIZE_DENOM ||
            kf_denom > MAX_RESIZE_DENOM) {
            SVT_ERROR(
                "Frame resize event denominators must be in the range [%d - %d]\n", MIN_RESIZE_DENOM, MAX_RESIZE_DENOM);
            return_error = SVT_ErrorBadParameter;
            break;
        }
    }

    return return_error;
}

/**********************************
Set Default Library Params
**********************************/
SvtErrorType svt_av2_set_default_params(SvtAv2EncConfiguration* config_ptr) {
    SvtErrorType return_error = SVT_ErrorNone;

    if (!config_ptr) {
        SVT_ERROR("The SvtAv2EncConfiguration structure is empty!\n");
        return SVT_ErrorBadParameter;
    }
    config_ptr->frame_rate_numerator     = 60000;
    config_ptr->frame_rate_denominator   = 1000;
    config_ptr->encoder_bit_depth        = 8;
    config_ptr->source_width             = 0;
    config_ptr->source_height            = 0;
    config_ptr->forced_max_frame_width   = 0;
    config_ptr->forced_max_frame_height  = 0;
    config_ptr->stat_report              = 0;
    config_ptr->tile_rows                = DEFAULT;
    config_ptr->tile_columns             = DEFAULT;
    config_ptr->qp                       = svt_av2_get_default_qp(config_ptr->encoder_bit_depth);
    config_ptr->use_qp_file              = false;
    config_ptr->use_fixed_qindex_offsets = 0;
    memset(config_ptr->qindex_offsets, 0, sizeof(config_ptr->qindex_offsets));
    config_ptr->key_frame_chroma_qindex_offset = 0;
    config_ptr->key_frame_qindex_offset        = 0;
    memset(config_ptr->chroma_qindex_offsets, 0, sizeof(config_ptr->chroma_qindex_offsets));
    config_ptr->luma_y_dc_qindex_offset   = 0;
    config_ptr->chroma_u_dc_qindex_offset = 0;
    config_ptr->chroma_u_ac_qindex_offset = 0;
    config_ptr->chroma_v_dc_qindex_offset = 0;
    config_ptr->chroma_v_ac_qindex_offset = 0;

    for (int i = 0; i < SVT_AV2_FRAME_UPDATE_TYPES; i++) {
        config_ptr->lambda_scale_factors[i] = 128;
    }

    config_ptr->scene_change_detection       = 0;
    config_ptr->rate_control_mode            = SVT_AV2_RC_MODE_CQP_OR_CRF;
    config_ptr->look_ahead_distance          = (uint32_t)~0;
    config_ptr->target_bit_rate              = DEFAULT_TBR;
    config_ptr->max_bit_rate                 = 0;
    config_ptr->max_qp_allowed               = svt_av2_get_max_config_qindex();
    config_ptr->min_qp_allowed               = SVT_AV2_MIN_QP_AUTO;
    config_ptr->aq_mode                      = 2;
    config_ptr->enc_mode                     = ENC_M5;
    config_ptr->intra_period_length          = -2;
    config_ptr->multiply_keyint              = false;
    config_ptr->intra_refresh_type           = 2;
    config_ptr->hierarchical_levels          = HIERARCHICAL_LEVELS_AUTO;
    config_ptr->pred_structure               = RANDOM_ACCESS;
    config_ptr->enable_dlf_flag              = 1;
    config_ptr->cdef_level                   = DEFAULT;
    config_ptr->enable_restoration_filtering = DEFAULT;
    config_ptr->enable_gdf                   = DEFAULT;
    config_ptr->enable_mfmv                  = DEFAULT;
    config_ptr->enable_dg                    = 1;
    config_ptr->fast_decode                  = 0;
    config_ptr->encoder_color_format         = SVT_YUV420;
    config_ptr->rtc                          = 0;
    // Rate control options
    // Set the default value toward more flexible rate allocation
    config_ptr->vbr_min_section_pct      = 0;
    config_ptr->vbr_max_section_pct      = 2000;
    config_ptr->under_shoot_pct          = (uint32_t)DEFAULT;
    config_ptr->over_shoot_pct           = (uint32_t)DEFAULT;
    config_ptr->mbr_over_shoot_pct       = 50;
    config_ptr->max_intra_bitrate_pct    = 300;
    config_ptr->max_inter_bitrate_pct    = 0;
    config_ptr->gop_constraint_rc        = 0;
    config_ptr->maximum_buffer_size_ms   = 1000; // default settings for CBR
    config_ptr->starting_buffer_level_ms = 600; // default settings for CBR
    config_ptr->optimal_buffer_level_ms  = 600; // default settings for CBR
    config_ptr->recode_loop              = ALLOW_RECODE_DEFAULT;
    config_ptr->screen_content_mode      = 2;

    // Annex A parameters
    config_ptr->profile = 0;
    config_ptr->tier    = 0;
    config_ptr->level   = 0;

    // Film grain denoising
    config_ptr->film_grain_denoise_strength = 0;
    config_ptr->film_grain_denoise_apply    = 0;

    // CPU Flags
    config_ptr->use_cpu_flags = SVT_CPU_FLAGS_ALL;

    // Channel info
    config_ptr->level_of_parallelism = 0;

    // Debug info
    config_ptr->recon_enabled = 0;

    // Alt-Ref default values
    config_ptr->enable_tf       = 1;
    config_ptr->enable_tf_key   = 1;
    config_ptr->enable_overlays = false;
    config_ptr->tune            = 1;

    // Reference Scaling default values
    config_ptr->resize_mode     = RESIZE_NONE;
    config_ptr->resize_denom    = SCALE_NUMERATOR;
    config_ptr->resize_kf_denom = SCALE_NUMERATOR;

    // Color description default values
    config_ptr->color_primaries          = 2;
    config_ptr->transfer_characteristics = 2;
    config_ptr->matrix_coefficients      = 2;
    config_ptr->color_range              = SVT_CR_STUDIO_RANGE;
    config_ptr->chroma_sample_position   = SVT_CSP_UNKNOWN;
    config_ptr->pass                     = 0;
    memset(&config_ptr->mastering_display, 0, sizeof(config_ptr->mastering_display));
    memset(&config_ptr->content_light_level, 0, sizeof(config_ptr->content_light_level));

    // Switch frame default values
    config_ptr->sframe_dist      = 0;
    config_ptr->sframe_mode      = SFRAME_NEAREST_BASE;
    config_ptr->force_key_frames = 0;

    // Quant Matrices (QM)
    config_ptr->enable_qm           = 0;
    config_ptr->min_qm_level        = 8;
    config_ptr->max_qm_level        = 15;
    config_ptr->min_chroma_qm_level = 8;
    config_ptr->max_chroma_qm_level = 15;

    config_ptr->startup_mg_size                   = 0;
    config_ptr->startup_qp_offset                 = 0;
    config_ptr->frame_scale_evts.evt_num          = 0;
    config_ptr->frame_scale_evts.resize_denoms    = NULL;
    config_ptr->frame_scale_evts.resize_kf_denoms = NULL;
    config_ptr->frame_scale_evts.start_frame_nums = NULL;
    config_ptr->enable_roi_map                    = false;
    config_ptr->fgs_table                         = NULL;
    config_ptr->enable_variance_boost             = false;
    config_ptr->variance_boost_strength           = 2;
    config_ptr->variance_octile                   = 5;
    config_ptr->tf_strength                       = TF_STRENGTH_AUTO;
    config_ptr->variance_boost_curve              = 0;
    config_ptr->luminance_qp_bias                 = 0;
    config_ptr->sharpness                         = 0;
    config_ptr->lossless                          = false;
    config_ptr->avif                              = false;
    config_ptr->qp_scale_compress_strength        = 0;
    config_ptr->sframe_posi.sframe_num            = 0;
    config_ptr->sframe_posi.sframe_posis          = NULL;
    config_ptr->sframe_posi.sframe_qp_num         = 0;
    config_ptr->sframe_posi.sframe_qps            = NULL;
    config_ptr->sframe_posi.sframe_qp_offsets     = NULL;
    config_ptr->sframe_qp                         = 0;
    config_ptr->sframe_qp_offset                  = 0;
    config_ptr->adaptive_film_grain               = true;
    config_ptr->max_tx_size                       = 64;
    config_ptr->ac_bias                           = 0.0;

    // Multi-view: single view; every view has an explicit view type, identified by its view index
    config_ptr->num_views = 1;
    for (int v = 0; v < SVT_AV2_MAX_NUM_VIEWS; v++) {
        config_ptr->multiview_view_types[v] = VIEW_EXPLICIT;
        config_ptr->multiview_view_ids[v]   = (uint8_t)v;
    }
    config_ptr->multiview_dep_qindex_offset = 0;
    return return_error;
}

static const char* tier_to_str(unsigned in) {
    if (!in) {
        return "(auto)";
    }
    static char ret[11];
    snprintf(ret, 11, "%u", in);
    return ret;
}

static const char* level_to_str(unsigned in) {
    if (!in) {
        return "(auto)";
    }
    static char ret[313];
    snprintf(ret, 313, "%.1f", in / 10.0);
    return ret;
}

// Names of the view types of the layer configuration record, accepted by multiview-view-types
static const char* const view_type_names[VIEW_EXPLICIT + 1] = {
    [VIEW_UNSPECIFIED] = "unspecified",
    [VIEW_CENTER]      = "center",
    [VIEW_LEFT]        = "left",
    [VIEW_RIGHT]       = "right",
    [VIEW_EXPLICIT]    = "explicit",
};

//#define DEBUG_BUFFERS
void svt_av2_print_lib_params(SequenceControlSet* scs) {
    SvtAv2EncConfiguration* config = &scs->static_config;

    SVT_INFO("-------------------------------------------\n");
    if (config->pass == ENC_FIRST_PASS) {
        SVT_INFO("SVT [config]: preset \t\t\t\t\t\t\t: Pass 1\n");
    } else {
        SVT_INFO("SVT [config]: %s\ttier %s\tlevel %s\n",
                 config->profile == SVT_PROFILE_MAIN_420_10_IP0       ? "Main_420_10_IP0 profile"
                     : config->profile == SVT_PROFILE_MAIN_420_10_IP1 ? "Main_420_10_IP1 profile"
                     : config->profile == SVT_PROFILE_MAIN_420_10_IP2 ? "Main_420_10_IP2 profile"
                     : config->profile == SVT_PROFILE_MAIN_422_10_IP1 ? "Main_422_10_IP1 profile"
                     : config->profile == SVT_PROFILE_MAIN_444_10_IP1 ? "Main_444_10_IP1 profile"
                     : config->profile == SVT_PROFILE_CONFIGURABLE    ? "Configurable profile"
                                                                      : "Unknown profile",
                 tier_to_str(config->tier),
                 level_to_str(config->level));
        SVT_INFO(
            "SVT [config]: width / height / fps numerator / fps denominator \t\t: %d / %d / %d / "
            "%d\n",
            config->source_width,
            config->source_height,
            config->frame_rate_numerator,
            config->frame_rate_denominator);
        SVT_INFO(
            "SVT [config]: bit-depth / color format \t\t\t\t\t: %d / "
            "%s\n",
            config->encoder_bit_depth,
            config->encoder_color_format == SVT_YUV400       ? "YUV400"
                : config->encoder_color_format == SVT_YUV420 ? "YUV420"
                : config->encoder_color_format == SVT_YUV422 ? "YUV422"
                : config->encoder_color_format == SVT_YUV444 ? "YUV444"
                                                             : "Unknown color format");

        SVT_INFO("SVT [config]: preset / tune / pred struct \t\t\t\t\t: %d / %s / %s\n",
                 config->enc_mode,
                 config->tune == TUNE_VQ            ? "VQ"
                     : config->tune == TUNE_PSNR    ? "PSNR"
                     : config->tune == TUNE_SSIM    ? "SSIM"
                     : config->tune == TUNE_MS_SSIM ? "MS_SSIM"
                     : config->tune == TUNE_VMAF    ? "VMAF"
                                                    : "IQ",
                 config->pred_structure == LOW_DELAY           ? "low delay"
                     : config->pred_structure == RANDOM_ACCESS ? "random access"
                     : config->pred_structure == ALL_INTRA     ? "all intra"
                                                               : "Unknown pred structure");
        SVT_INFO(
            "SVT [config]: gop size / mini-gop size / key-frame type \t\t\t: "
            "%d / %d / %s\n",
            config->intra_period_length + 1,
            (1 << config->hierarchical_levels),
            config->intra_refresh_type == SVT_AV2_FWDKF_REFRESH    ? "FWD key frame"
                : config->intra_refresh_type == SVT_AV2_KF_REFRESH ? "key frame"
                                                                   : "Unknown key frame type");
        if (config->lossless) {
            SVT_INFO("SVT [config]: BRC mode\t\t\t\t\t\t\t: Lossless Coding \n");
        } else {
            switch (config->rate_control_mode) {
            case SVT_AV2_RC_MODE_CQP_OR_CRF:
                if (config->max_bit_rate) {
                    SVT_INFO(
                        "SVT [config]: BRC mode / %s / max bitrate (kbps)\t\t\t: %s / %d / "
                        "%d\n",
                        scs->tpl || scs->static_config.enable_variance_boost ? "rate factor" : "CQP Assignment",
                        scs->tpl || scs->static_config.enable_variance_boost ? "capped CRF" : "CQP",
                        config->qp,
                        (int)config->max_bit_rate / 1000);
                } else {
                    SVT_INFO("SVT [config]: BRC mode / %s \t\t\t\t\t: %s / %d \n",
                             scs->tpl || scs->static_config.enable_variance_boost ? "rate factor" : "CQP Assignment",
                             scs->tpl || scs->static_config.enable_variance_boost ? "CRF" : "CQP",
                             config->qp);
                }
                break;
            case SVT_AV2_RC_MODE_VBR:
                SVT_INFO("SVT [config]: BRC mode / target bitrate (kbps)\t\t\t\t: VBR / %d \n",
                         (int)config->target_bit_rate / 1000);
                break;
            case SVT_AV2_RC_MODE_CBR:
                SVT_INFO(
                    "SVT [config]: BRC mode / target bitrate (kbps)\t\t\t\t: CBR "
                    "/ %d\n",
                    (int)config->target_bit_rate / 1000);
                break;
            }
        }
        if (config->rate_control_mode != SVT_AV2_RC_MODE_CBR) {
            if (!config->enable_variance_boost) {
                SVT_INFO("SVT [config]: AQ mode / Variance Boost \t\t\t\t\t: %d / %d\n",
                         config->aq_mode,
                         config->enable_variance_boost);
            } else {
                SVT_INFO("SVT [config]: AQ mode / Variance Boost strength / octile / curve \t\t: %d / %d / %d / %d\n",
                         config->aq_mode,
                         config->variance_boost_strength,
                         config->variance_octile,
                         config->variance_boost_curve);
            }
        }

        if (config->film_grain_denoise_strength != 0) {
            if (config->adaptive_film_grain) {
                SVT_INFO(
                    "SVT [config]: film grain synth / denoising / level / adaptive blocksize \t: %d / %d / %d / True\n",
                    1,
                    config->film_grain_denoise_apply,
                    config->film_grain_denoise_strength);
            } else {
                SVT_INFO(
                    "SVT [config]: film grain synth / denoising / level / adaptive blocksize \t: %d / %d / %d / "
                    "False\n",
                    1,
                    config->film_grain_denoise_apply,
                    config->film_grain_denoise_strength);
            }
        }
        SVT_INFO("SVT [config]: sharpness / luminance-based QP bias \t\t\t\t: %d / %d\n",
                 config->sharpness,
                 config->luminance_qp_bias);

        switch (config->enable_tf) {
        case 1:
            if (config->tf_strength != 3) {
                SVT_INFO("SVT [config]: temporal filtering strength \t\t\t\t\t: %d\n", config->tf_strength);
            }
            break;
        case 2:
            SVT_INFO("SVT [config]: temporal filtering strength \t\t\t\t\t: auto\n");
            break;
        default:
            break;
        }

        SVT_INFO("SVT [config]: QP scale compress strength \t\t\t\t\t: %d\n", config->qp_scale_compress_strength);

        if (config->ac_bias) {
            SVT_INFO("SVT [config]: AC Bias Strength \t\t\t\t\t\t: %.2f\n", config->ac_bias);
        }

        if (scs->static_config.num_views > 1) {
            // View types (validated to be at most VIEW_EXPLICIT), with the view id of the explicit ones
            char views[SVT_AV2_MAX_NUM_VIEWS * 16] = "";
            for (int v = 0; v < scs->multiview.num_views; v++) {
                const uint8_t type = scs->multiview.view_types[v];
                const size_t  len  = strlen(views);
                if (type == VIEW_EXPLICIT) {
                    snprintf(views + len,
                             sizeof(views) - len,
                             "%s%s %d",
                             v ? ", " : "",
                             view_type_names[type],
                             scs->multiview.view_ids[v]);
                } else {
                    snprintf(views + len, sizeof(views) - len, "%s%s", v ? ", " : "", view_type_names[type]);
                }
            }
            SVT_INFO(
                "SVT [config]: views / profile / level / DPB size / hierarchical levels / view types\t: %d / %d / %s / "
                "%d / %d / %s\n",
                scs->multiview.num_views,
                scs->multiview.profile,
                svt_multiview_level_name(scs->multiview.level),
                scs->multiview.ref_frames,
                config->hierarchical_levels,
                views);
        }
    }
#if DEBUG_BUFFERS
    SVT_INFO("SVT [config]: INPUT / OUTPUT \t\t\t\t\t\t\t: %d / %d\n",
             scs->input_buffer_fifo_init_count,
             scs->output_stream_buffer_fifo_init_count);
    SVT_INFO("SVT [config]: CPCS / PAREF / REF / ME\t\t\t\t\t\t: %d / %d / %d / %d\n",
             scs->picture_control_set_pool_init_count_child,
             scs->pa_reference_picture_buffer_init_count,
             scs->reference_picture_buffer_init_count,
             scs->me_pool_init_count);
    SVT_INFO("SVT [config]: ME_SEG_W / ME_SEG_H \t\t\t: %u / %u\n",
             scs->me_segment_col_count_array,
             scs->me_segment_row_count_array);
    SVT_INFO("SVT [config]: ENC_DEC_SEG_W / ENC_DEC_SEG_H \t\t\t: %u / %u\n",
             scs->enc_dec_segment_col_count_array,
             scs->enc_dec_segment_row_count_array);
    SVT_INFO(
        "SVT [config]: PA_P / ME_P / SBO_P / MDC_P / ED_P / EC_P \t\t\t: %d / %d / %d / %d / %d / "
        "%d\n",
        scs->picture_analysis_process_init_count,
        scs->motion_estimation_process_init_count,
        scs->source_based_operations_process_init_count,
        scs->mode_decision_configuration_process_init_count,
        scs->enc_dec_process_init_count,
        scs->entropy_coding_process_init_count);
    SVT_INFO("SVT [config]: DLF_P / CDEF_P / REST_P \t\t\t\t\t\t: %d / %d / %d\n",
             scs->dlf_process_init_count,
             scs->cdef_process_init_count,
             scs->rest_process_init_count);
#endif
    SVT_INFO("-------------------------------------------\n");

    fflush(stdout);
}

/**********************************
* Parse Single Parameter
**********************************/

// Parses a signed integer in [min, max]. A value outside the range is rejected, also when it overflows the parser:
// strtoll() then returns LLONG_MAX or LLONG_MIN, which a cast to a narrower type turns into a valid looking value
// (a preset of 44444444444444444444 was read as -1).
static SvtErrorType str_to_int_in_range(const char* nptr, int64_t min, int64_t max, int64_t* out, char** nextptr) {
    char* endptr;
    errno               = 0;
    const long long val = strtoll(nptr, &endptr, 0);

    if (endptr == nptr || (!nextptr && *endptr) || errno == ERANGE || val < min || val > max) {
        return SVT_ErrorBadParameter;
    }

    *out = val;
    if (nextptr) {
        *nextptr = endptr;
    }
    return SVT_ErrorNone;
}

// Parses an unsigned integer in [0, max]. As above, a value outside the range is rejected instead of wrapping around.
static SvtErrorType str_to_uint_in_range(const char* nptr, uint64_t max, uint64_t* out, char** nextptr) {
    char* endptr;

    // strtoull() accepts a minus sign and returns the negated value
    if (strtoll(nptr, NULL, 0) < 0) {
        return SVT_ErrorBadParameter;
    }

    errno                        = 0;
    const unsigned long long val = strtoull(nptr, &endptr, 0);

    if (endptr == nptr || (!nextptr && *endptr) || errno == ERANGE || val > max) {
        return SVT_ErrorBadParameter;
    }

    *out = val;
    if (nextptr) {
        *nextptr = endptr;
    }
    return SVT_ErrorNone;
}

static SvtErrorType str_to_int64(const char* nptr, int64_t* out, char** nextptr) {
    return str_to_int_in_range(nptr, INT64_MIN, INT64_MAX, out, nextptr);
}

static SvtErrorType str_to_int(const char* nptr, int32_t* out, char** nextptr) {
    int64_t            val;
    const SvtErrorType err = str_to_int_in_range(nptr, INT32_MIN, INT32_MAX, &val, nextptr);
    if (err == SVT_ErrorNone) {
        *out = (int32_t)val;
    }
    return err;
}

static SvtErrorType str_to_uint64(const char* nptr, uint64_t* out, char** nextptr) {
    return str_to_uint_in_range(nptr, UINT64_MAX, out, nextptr);
}

static SvtErrorType str_to_uint(const char* nptr, uint32_t* out, char** nextptr) {
    uint64_t           val;
    const SvtErrorType err = str_to_uint_in_range(nptr, UINT32_MAX, &val, nextptr);
    if (err == SVT_ErrorNone) {
        *out = (uint32_t)val;
    }
    return err;
}

static SvtErrorType str_to_int8(const char* nptr, int8_t* out, char** nextptr) {
    int64_t            val;
    const SvtErrorType err = str_to_int_in_range(nptr, INT8_MIN, INT8_MAX, &val, nextptr);
    if (err == SVT_ErrorNone) {
        *out = (int8_t)val;
    }
    return err;
}

static SvtErrorType str_to_uint8(const char* nptr, uint8_t* out, char** nextptr) {
    uint64_t           val;
    const SvtErrorType err = str_to_uint_in_range(nptr, UINT8_MAX, &val, nextptr);
    if (err == SVT_ErrorNone) {
        *out = (uint8_t)val;
    }
    return err;
}

#define str_to_int32 str_to_int
#define str_to_uint32 str_to_uint

static SvtErrorType str_to_double(const char* nptr, double* out, char** nextptr) {
    char*  endptr;
    double val;

    val = strtod(nptr, &endptr);

    if (endptr == nptr || (!nextptr && *endptr)) {
        return SVT_ErrorBadParameter;
    }

    *out = val;
    if (nextptr) {
        *nextptr = endptr;
    }
    return SVT_ErrorNone;
}

//assume the input list of values are in the format of "[v1,v2,v3,...]"
#define PARSE_LIST(list_type)                                                                     \
    static SvtErrorType parse_list_##list_type(const char* nptr, list_type##_t* list, size_t n) { \
        const char* ptr = nptr;                                                                   \
        char*       endptr;                                                                       \
        size_t      i = 0;                                                                        \
        memset(list, 0, n * sizeof(*list));                                                       \
        while (*ptr) {                                                                            \
            if (*ptr == '[' || *ptr == ']') {                                                     \
                ptr++;                                                                            \
                continue;                                                                         \
            }                                                                                     \
            list_type##_t rawval;                                                                 \
            SvtErrorType  err = str_to_##list_type(ptr, &rawval, &endptr);                        \
            if (err != SVT_ErrorNone)                                                             \
                return err;                                                                       \
            if (i >= n) {                                                                         \
                return SVT_ErrorBadParameter;                                                     \
            } else if (*endptr == ',' || *endptr == ']') {                                        \
                endptr++;                                                                         \
            } else if (*endptr) {                                                                 \
                return SVT_ErrorBadParameter;                                                     \
            }                                                                                     \
            list[i++] = rawval;                                                                   \
            ptr       = endptr;                                                                   \
        }                                                                                         \
        return SVT_ErrorNone;                                                                     \
    }
PARSE_LIST(int8)
PARSE_LIST(uint8)
PARSE_LIST(int32)
PARSE_LIST(uint32)
PARSE_LIST(uint64)

// A view type is given by name or by value. A name ends at the next list separator.
typedef uint8_t view_type_t;

static SvtErrorType str_to_view_type(const char* nptr, view_type_t* out, char** nextptr) {
    // Skip the leading white space, as strtol() does before a value
    while (isspace((unsigned char)*nptr)) {
        nptr++;
    }
    const size_t len = strcspn(nptr, ",]");
    for (int type = 0; type <= VIEW_EXPLICIT; type++) {
        if (strlen(view_type_names[type]) == len && !strncmp(nptr, view_type_names[type], len)) {
            *out = (view_type_t)type;
            if (nextptr) {
                *nextptr = (char*)nptr + len;
            }
            return SVT_ErrorNone;
        }
    }
    return str_to_uint8(nptr, out, nextptr);
}
PARSE_LIST(view_type)

// multiview-view-types and multiview-view-ids give the values of the first views. The views that are not listed get
// their default value (the explicit view type, the view index as view id) instead of the 0 of the other list keys.
static SvtErrorType parse_multiview_view_list(const char* nptr, uint8_t* list, bool view_types) {
    uint8_t            values[SVT_AV2_MAX_NUM_VIEWS];
    const SvtErrorType err = view_types ? parse_list_view_type(nptr, values, SVT_AV2_MAX_NUM_VIEWS)
                                        : parse_list_uint8(nptr, values, SVT_AV2_MAX_NUM_VIEWS);
    if (err != SVT_ErrorNone) {
        return err;
    }
    // A valid list has one value per run of characters other than the separators '[', ']' and ','
    int listed = 0;
    for (const char* ptr = nptr; *ptr; ptr++) {
        if (!strchr("[],", *ptr) && (ptr == nptr || strchr("[],", ptr[-1]))) {
            listed++;
        }
    }
    for (int v = listed; v < SVT_AV2_MAX_NUM_VIEWS; v++) {
        values[v] = (uint8_t)(view_types ? VIEW_EXPLICIT : v);
    }
    memcpy(list, values, sizeof(values));
    return SVT_ErrorNone;
}

static uint32_t count_params(const char* nptr) {
    const char* ptr = nptr;
    char*       endptr;
    uint32_t    i = 0;
    while (*ptr) {
        if (*ptr == '[' || *ptr == ']') {
            ptr++;
            continue;
        }

        strtoll(ptr, &endptr, 10);
        if (*endptr == ',' || *endptr == ']') {
            endptr++;
        } else if (*endptr) {
            return i;
        }
        i++;
        ptr = endptr;
    }
    return i;
}

#ifdef _MSC_VER
#define strcasecmp _stricmp
#endif
static SvtErrorType str_to_bool(const char* nptr, bool* out) {
    bool val;
    if (!strcmp(nptr, "1") || !strcasecmp(nptr, "true") || !strcasecmp(nptr, "yes")) {
        val = true;
    } else if (!strcmp(nptr, "0") || !strcasecmp(nptr, "false") || !strcasecmp(nptr, "no")) {
        val = false;
    } else {
        return SVT_ErrorBadParameter;
    }

    *out = val;
    return SVT_ErrorNone;
}

static SvtErrorType str_to_keyint(const char* nptr, int32_t* out, bool* multi) {
    char*      suff;
    const long keyint = strtol(nptr, &suff, 0);

    if (keyint > INT32_MAX || keyint < -2) {
        return SVT_ErrorBadParameter;
    }

    switch (*suff) {
    case 's':
        // signal we need to multiply keyint * frame_rate
        *multi = true;
        *out   = keyint;
        break;
    case '\0':
        *multi = false;
        *out   = keyint < 0 ? keyint : keyint - 1;
        break;
    default:
        // else leave as untouched, we have an invalid keyint
        SVT_ERROR("Invalid keyint value: %s\n", nptr);
        return SVT_ErrorBadParameter;
    }

    return SVT_ErrorNone;
}

static SvtErrorType str_to_bitrate(const char* nptr, uint32_t* out) {
    char*        suff;
    const double bitrate = strtod(nptr, &suff);

    if (bitrate < 0 || bitrate > UINT32_MAX) {
        SVT_ERROR("Invalid bitrate value: %s\n", nptr);
        return SVT_ErrorBadParameter;
    }

    switch (*suff) {
    case 'b':
    case 'B':
        *out = (uint32_t)bitrate;
        break;
    case '\0':
    case 'k':
    case 'K':
        *out = (uint32_t)(1000 * bitrate);
        break;
    case 'm':
    case 'M':
        *out = (uint32_t)(1000000 * bitrate);
        break;
    default:
        return SVT_ErrorBadParameter;
    }
    if (*out > 100000000) {
        SVT_ERROR("Bitrate value: %s is above the maximum of 100000 kbps\n", nptr);
        return SVT_ErrorBadParameter;
    }
    return SVT_ErrorNone;
}

static SvtErrorType str_to_profile(const char* nptr, SvtAv2SeqProfile* out) {
    const struct {
        const char*      name;
        SvtAv2SeqProfile profile;
    } profiles[] = {
        {"main_420_10_ip0", SVT_PROFILE_MAIN_420_10_IP0},
        {"main_420_10_ip1", SVT_PROFILE_MAIN_420_10_IP1},
        {"main_420_10_ip2", SVT_PROFILE_MAIN_420_10_IP2},
        {"main_422_10_ip1", SVT_PROFILE_MAIN_422_10_IP1},
        {"main_444_10_ip1", SVT_PROFILE_MAIN_444_10_IP1},
        {"configurable", SVT_PROFILE_CONFIGURABLE},
    };

    const size_t profiles_size = sizeof(profiles) / sizeof(profiles[0]);

    for (size_t i = 0; i < profiles_size; i++) {
        if (!strcmp(nptr, profiles[i].name)) {
            *out = profiles[i].profile;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_color_fmt(const char* nptr, SvtColorFormat* out) {
    const struct {
        const char*    name;
        SvtColorFormat fmt;
    } color_formats[] = {
        {"mono", SVT_YUV400},
        {"400", SVT_YUV400},
        {"420", SVT_YUV420},
        {"422", SVT_YUV422},
        {"444", SVT_YUV444},
    };

    const size_t color_format_size = sizeof(color_formats) / sizeof(color_formats[0]);

    for (size_t i = 0; i < color_format_size; i++) {
        if (!strcmp(nptr, color_formats[i].name)) {
            *out = color_formats[i].fmt;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_intra_rt(const char* nptr, SvtAv2IntraRefreshType* out) {
    const struct {
        const char*            name;
        SvtAv2IntraRefreshType type;
    } refresh_types[] = {
        {"cra", SVT_AV2_FWDKF_REFRESH},
        {"fwdkf", SVT_AV2_FWDKF_REFRESH},
        {"idr", SVT_AV2_KF_REFRESH},
        {"kf", SVT_AV2_KF_REFRESH},
    };

    const size_t refresh_type_size = sizeof(refresh_types) / sizeof(refresh_types[0]);

    for (size_t i = 0; i < refresh_type_size; i++) {
        if (!strcmp(nptr, refresh_types[i].name)) {
            *out = refresh_types[i].type;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_asm(const char* nptr, SvtCpuFlags* out) {
    // need to handle numbers in here since the numbers to no match the
    // internal representation
    const struct {
        const char* name;
        SvtCpuFlags flag;
    } simds[] = {
        {"c", 0},
        {"0", 0},
#ifdef ARCH_X86_64
        {"mmx", (SVT_CPU_FLAGS_MMX << 1) - 1},
        {"1", (SVT_CPU_FLAGS_MMX << 1) - 1},
        {"sse", (SVT_CPU_FLAGS_SSE << 1) - 1},
        {"2", (SVT_CPU_FLAGS_SSE << 1) - 1},
        {"sse2", (SVT_CPU_FLAGS_SSE2 << 1) - 1},
        {"3", (SVT_CPU_FLAGS_SSE2 << 1) - 1},
        {"sse3", (SVT_CPU_FLAGS_SSE3 << 1) - 1},
        {"4", (SVT_CPU_FLAGS_SSE3 << 1) - 1},
        {"ssse3", (SVT_CPU_FLAGS_SSSE3 << 1) - 1},
        {"5", (SVT_CPU_FLAGS_SSSE3 << 1) - 1},
        {"sse4_1", (SVT_CPU_FLAGS_SSE4_1 << 1) - 1},
        {"6", (SVT_CPU_FLAGS_SSE4_1 << 1) - 1},
        {"sse4_2", (SVT_CPU_FLAGS_SSE4_2 << 1) - 1},
        {"7", (SVT_CPU_FLAGS_SSE4_2 << 1) - 1},
        {"avx", (SVT_CPU_FLAGS_AVX << 1) - 1},
        {"8", (SVT_CPU_FLAGS_AVX << 1) - 1},
        {"avx2", (SVT_CPU_FLAGS_AVX2 << 1) - 1},
        {"9", (SVT_CPU_FLAGS_AVX2 << 1) - 1},
        {"avx512", (SVT_CPU_FLAGS_AVX512VL << 1) - 1},
        {"10", (SVT_CPU_FLAGS_AVX512VL << 1) - 1},
        {"avx512icl", (SVT_CPU_FLAGS_AVX512ICL << 1) - 1},
        {"11", (SVT_CPU_FLAGS_AVX512ICL << 1) - 1},
#elif defined(ARCH_AARCH64)
        {"neon", (SVT_CPU_FLAGS_NEON << 1) - 1},
        {"1", (SVT_CPU_FLAGS_NEON << 1) - 1},
        {"crc32", (SVT_CPU_FLAGS_ARM_CRC32 << 1) - 1},
        {"2", (SVT_CPU_FLAGS_ARM_CRC32 << 1) - 1},
        {"neon_rdm", (SVT_CPU_FLAGS_NEON_RDM << 1) - 1},
        {"3", (SVT_CPU_FLAGS_NEON_RDM << 1) - 1},
        {"neon_dotprod", (SVT_CPU_FLAGS_NEON_DOTPROD << 1) - 1},
        {"4", (SVT_CPU_FLAGS_NEON_DOTPROD << 1) - 1},
        {"neon_i8mm", (SVT_CPU_FLAGS_NEON_I8MM << 1) - 1},
        {"5", (SVT_CPU_FLAGS_NEON_I8MM << 1) - 1},
        {"sve", (SVT_CPU_FLAGS_SVE << 1) - 1},
        {"6", (SVT_CPU_FLAGS_SVE << 1) - 1},
        {"sve2", (SVT_CPU_FLAGS_SVE2 << 1) - 1},
        {"7", (SVT_CPU_FLAGS_SVE2 << 1) - 1},
#endif
        {"max", SVT_CPU_FLAGS_ALL},
        {"100", SVT_CPU_FLAGS_ALL},
    };
    const size_t simds_size = sizeof(simds) / sizeof(simds[0]);

    for (size_t i = 0; i < simds_size; i++) {
        if (!strcmp(nptr, simds[i].name)) {
            *out = simds[i].flag;
            return SVT_ErrorNone;
        }
    }

    *out = SVT_CPU_FLAGS_INVALID;

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_color_primaries(const char* nptr, SvtColorPrimaries* out) {
    const struct {
        const char*       name;
        SvtColorPrimaries primaries;
    } color_primaries[] = {
        {"bt709", SVT_CICP_CP_BT_709},
        {"bt470m", SVT_CICP_CP_BT_470_M},
        {"bt470bg", SVT_CICP_CP_BT_470_B_G},
        {"bt601", SVT_CICP_CP_BT_601},
        {"smpte240", SVT_CICP_CP_SMPTE_240},
        {"film", SVT_CICP_CP_GENERIC_FILM},
        {"bt2020", SVT_CICP_CP_BT_2020},
        {"xyz", SVT_CICP_CP_XYZ},
        {"smpte431", SVT_CICP_CP_SMPTE_431},
        {"smpte432", SVT_CICP_CP_SMPTE_432},
        {"ebu3213", SVT_CICP_CP_EBU_3213},
    };

    const size_t color_primaries_size = sizeof(color_primaries) / sizeof(color_primaries[0]);

    for (size_t i = 0; i < color_primaries_size; i++) {
        if (!strcmp(nptr, color_primaries[i].name)) {
            *out = color_primaries[i].primaries;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_transfer_characteristics(const char* nptr, SvtTransferCharacteristics* out) {
    const struct {
        const char*                name;
        SvtTransferCharacteristics tfc;
    } transfer_characteristics[] = {
        {"bt709", SVT_CICP_TC_BT_709},
        {"bt470m", SVT_CICP_TC_BT_470_M},
        {"bt470bg", SVT_CICP_TC_BT_470_B_G},
        {"bt601", SVT_CICP_TC_BT_601},
        {"smpte240", SVT_CICP_TC_SMPTE_240},
        {"linear", SVT_CICP_TC_LINEAR},
        {"log100", SVT_CICP_TC_LOG_100},
        {"log100-sqrt10", SVT_CICP_TC_LOG_100_SQRT10},
        {"iec61966", SVT_CICP_TC_IEC_61966},
        {"bt1361", SVT_CICP_TC_BT_1361},
        {"srgb", SVT_CICP_TC_SRGB},
        {"bt2020-10", SVT_CICP_TC_BT_2020_10_BIT},
        {"bt2020-12", SVT_CICP_TC_BT_2020_12_BIT},
        {"smpte2084", SVT_CICP_TC_SMPTE_2084},
        {"smpte428", SVT_CICP_TC_SMPTE_428},
        {"hlg", SVT_CICP_TC_HLG},
    };

    const size_t transfer_characteristics_size = sizeof(transfer_characteristics) / sizeof(transfer_characteristics[0]);

    for (size_t i = 0; i < transfer_characteristics_size; i++) {
        if (!strcmp(nptr, transfer_characteristics[i].name)) {
            *out = transfer_characteristics[i].tfc;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_matrix_coefficients(const char* nptr, SvtMatrixCoefficients* out) {
    const struct {
        const char*           name;
        SvtMatrixCoefficients coeff;
    } matrix_coefficients[] = {
        {"identity", SVT_CICP_MC_IDENTITY},
        {"bt709", SVT_CICP_MC_BT_709},
        {"fcc", SVT_CICP_MC_FCC},
        {"bt470bg", SVT_CICP_MC_BT_470_B_G},
        {"bt601", SVT_CICP_MC_BT_601},
        {"smpte240", SVT_CICP_MC_SMPTE_240},
        {"ycgco", SVT_CICP_MC_SMPTE_YCGCO},
        {"bt2020-ncl", SVT_CICP_MC_BT_2020_NCL},
        {"bt2020-cl", SVT_CICP_MC_BT_2020_CL},
        {"smpte2085", SVT_CICP_MC_SMPTE_2085},
        {"chroma-ncl", SVT_CICP_MC_CHROMAT_NCL},
        {"chroma-cl", SVT_CICP_MC_CHROMAT_CL},
        {"ictcp", SVT_CICP_MC_ICTCP},
    };

    const size_t matrix_coefficients_size = sizeof(matrix_coefficients) / sizeof(matrix_coefficients[0]);

    for (size_t i = 0; i < matrix_coefficients_size; i++) {
        if (!strcmp(nptr, matrix_coefficients[i].name)) {
            *out = matrix_coefficients[i].coeff;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_color_range(const char* nptr, SvtColorRange* out) {
    const struct {
        const char*   name;
        SvtColorRange range;
    } color_range[] = {
        {"studio", SVT_CR_STUDIO_RANGE},
        {"full", SVT_CR_FULL_RANGE},
    };

    const size_t color_range_size = sizeof(color_range) / sizeof(color_range[0]);

    for (size_t i = 0; i < color_range_size; i++) {
        if (!strcmp(nptr, color_range[i].name)) {
            *out = color_range[i].range;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_chroma_sample_position(const char* nptr, SvtChromaSamplePosition* out) {
    const struct {
        const char*             name;
        SvtChromaSamplePosition pos;
    } chroma_sample_positions[] = {
        {"unknown", SVT_CSP_UNKNOWN},
        {"vertical", SVT_CSP_VERTICAL},
        {"left", SVT_CSP_VERTICAL},
        {"colocated", SVT_CSP_COLOCATED},
        {"topleft", SVT_CSP_COLOCATED},
    };

    const size_t chroma_sample_positions_size = sizeof(chroma_sample_positions) / sizeof(chroma_sample_positions[0]);

    for (size_t i = 0; i < chroma_sample_positions_size; i++) {
        if (!strcmp(nptr, chroma_sample_positions[i].name)) {
            *out = chroma_sample_positions[i].pos;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_sframe_mode(const char* nptr, SvtSFrameMode* out) {
    const struct {
        const char*   name;
        SvtSFrameMode mode;
    } sframe_mode[] = {
        {"strict", SFRAME_STRICT_BASE},
        {"nearest", SFRAME_NEAREST_BASE},
        {"flexible", SFRAME_FLEXIBLE_BASE},
        {"decposi", SFRAME_DEC_POSI_BASE},
    };

    const size_t sframe_mode_size = sizeof(sframe_mode) / sizeof(sframe_mode[0]);

    for (size_t i = 0; i < sframe_mode_size; i++) {
        if (!strcmp(nptr, sframe_mode[i].name)) {
            *out = sframe_mode[i].mode;
            return SVT_ErrorNone;
        }
    }

    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_rc_mode(const char* nptr, uint8_t* out, uint8_t* aq_mode) {
    // separate rc mode enum to distinguish between cqp and crf modes
    enum rc_modes {
        RC_MODE_ZERO = 0, // unique mode in case user passes a literal 0
        RC_MODE_CQP,
        RC_MODE_CRF,
        RC_MODE_VBR,
        RC_MODE_CBR,
        RC_MODE_INVALID,
    };

    const struct {
        const char* name;
        uint32_t    mode;
    } rc_mode[] = {
        {"0", RC_MODE_ZERO},
        {"1", RC_MODE_VBR},
        {"2", RC_MODE_CBR},
        {"cqp", RC_MODE_CQP},
        {"crf", RC_MODE_CRF},
        {"vbr", RC_MODE_VBR},
        {"cbr", RC_MODE_CBR},
    };

    const size_t rc_mode_size = sizeof(rc_mode) / sizeof(rc_mode[0]);

    enum rc_modes mode = RC_MODE_INVALID;

    for (size_t i = 0; i < rc_mode_size; i++) {
        if (!strcmp(nptr, rc_mode[i].name)) {
            mode = rc_mode[i].mode;
            break;
        }
    }

    switch (mode) {
    case RC_MODE_ZERO:
        *out = 0;
        break;
    case RC_MODE_CQP:
        *out     = SVT_AV2_RC_MODE_CQP_OR_CRF;
        *aq_mode = 0;
        break;
    case RC_MODE_CRF:
        *out     = SVT_AV2_RC_MODE_CQP_OR_CRF;
        *aq_mode = 2;
        break;
    case RC_MODE_VBR:
        *out = SVT_AV2_RC_MODE_VBR;
        break;
    case RC_MODE_CBR:
        *out = SVT_AV2_RC_MODE_CBR;
        break;
    default:
        SVT_ERROR("Invalid rc mode: %s\n", nptr);
        return SVT_ErrorBadParameter;
    }
    return SVT_ErrorNone;
}

static SvtErrorType str_to_pred_struct(const char* nptr, PredStructure* pred_structure) {
    const struct {
        const char*   name;
        PredStructure mode;
    } pred_structs[] = {{"0", ALL_INTRA},
                        {"all-intra", ALL_INTRA},
                        {"ai", ALL_INTRA},
                        {"1", LOW_DELAY},
                        {"low-delay", LOW_DELAY},
                        {"ld", LOW_DELAY},
                        {"2", RANDOM_ACCESS},
                        {"random-access", RANDOM_ACCESS},
                        {"ra", RANDOM_ACCESS}};

    const size_t pred_structs_size = sizeof(pred_structs) / sizeof(pred_structs[0]);

    for (size_t i = 0; i < pred_structs_size; i++) {
        if (!strcmp(nptr, pred_structs[i].name)) {
            *pred_structure = pred_structs[i].mode;
            return SVT_ErrorNone;
        }
    }

    SVT_ERROR("Invalid pred struct: %s\n", nptr);
    return SVT_ErrorBadParameter;
}

static SvtErrorType str_to_frm_resz_evts(const char* nptr, SvtAv2FrameScaleEvts* evts) {
    const uint32_t param_count = count_params(nptr);
    if ((evts->evt_num != 0 && evts->evt_num != param_count) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "frame-resz-events", evts->evt_num);
        return SVT_ErrorBadParameter;
    }
    if (evts->start_frame_nums) {
        SVT_FREE(evts->start_frame_nums);
    }
    SVT_MALLOC(evts->start_frame_nums, param_count * sizeof(uint64_t));
    evts->evt_num = param_count;
    return parse_list_uint64(nptr, evts->start_frame_nums, param_count);
}

static SvtErrorType str_to_resz_kf_denoms(const char* nptr, SvtAv2FrameScaleEvts* evts) {
    const uint32_t param_count = count_params(nptr);
    if ((evts->evt_num != 0 && evts->evt_num != param_count) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "frame-resz-kf-denoms", evts->evt_num);
        return SVT_ErrorBadParameter;
    }
    if (evts->resize_kf_denoms) {
        SVT_FREE(evts->resize_kf_denoms);
    }
    SVT_MALLOC(evts->resize_kf_denoms, param_count * sizeof(uint32_t));
    evts->evt_num = param_count;
    return parse_list_uint32(nptr, evts->resize_kf_denoms, param_count);
}

static SvtErrorType str_to_resz_denoms(const char* nptr, SvtAv2FrameScaleEvts* evts) {
    const uint32_t param_count = count_params(nptr);
    if ((evts->evt_num != 0 && evts->evt_num != param_count) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "frame-resz-denoms", evts->evt_num);
        return SVT_ErrorBadParameter;
    }
    if (evts->resize_denoms) {
        SVT_FREE(evts->resize_denoms);
    }
    SVT_MALLOC(evts->resize_denoms, param_count * sizeof(uint32_t));
    evts->evt_num = param_count;
    return parse_list_uint32(nptr, evts->resize_denoms, param_count);
}

static SvtErrorType str_to_sframe_posi(const char* nptr, SvtAv2SFramePositions* posis) {
    const uint32_t param_count = count_params(nptr);
    if ((posis->sframe_num != 0 && posis->sframe_num != param_count) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "sframe-posi", posis->sframe_num);
        return SVT_ErrorBadParameter;
    }
    if (posis->sframe_posis) {
        SVT_FREE(posis->sframe_posis);
    }
    SVT_MALLOC(posis->sframe_posis, param_count * sizeof(uint64_t));
    posis->sframe_num = param_count;
    return parse_list_uint64(nptr, posis->sframe_posis, param_count);
}

static SvtErrorType str_to_sframe_qp(const char* nptr, SvtAv2SFramePositions* posis, uint8_t* qp) {
    const uint32_t param_count = count_params(nptr);
    if ((posis->sframe_num != 0 && posis->sframe_num != param_count && param_count != 1) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "sframe-qp", posis->sframe_num);
        return SVT_ErrorBadParameter;
    }
    if (posis->sframe_qps) {
        SVT_FREE(posis->sframe_qps);
    }
    SVT_MALLOC(posis->sframe_qps, param_count * sizeof(uint8_t));
    posis->sframe_qp_num = param_count;
    SvtErrorType err     = parse_list_uint8(nptr, posis->sframe_qps, param_count);
    // check if the q-index values are valid
    for (uint32_t i = 0; i < posis->sframe_qp_num; ++i) {
        if (posis->sframe_qps[i] > svt_av2_get_max_config_qindex()) {
            SVT_ERROR("Error: Invalid S-Frame q-index value. Q-index values must be [0 - %d]\n",
                      svt_av2_get_max_config_qindex());
            SVT_FREE(posis->sframe_qps);
            posis->sframe_qp_num = 0;
            err                  = SVT_ErrorBadParameter;
        }
    }
    // If sframe-qp parameter contains only one value, apply it to all S-frames
    if (err == SVT_ErrorNone && param_count == 1) {
        *qp = posis->sframe_qps[0];
    }
    return err;
}

static SvtErrorType str_to_sframe_qp_offset(const char* nptr, SvtAv2SFramePositions* posis, int8_t* qp_offset) {
    const uint32_t param_count = count_params(nptr);
    if ((posis->sframe_num != 0 && posis->sframe_num != param_count && param_count != 1) || param_count == 0) {
        SVT_ERROR("Error: Size for the list passed to %s doesn't match %u\n", "sframe-qp-offset", posis->sframe_num);
        return SVT_ErrorBadParameter;
    }
    if (posis->sframe_qp_offsets) {
        SVT_FREE(posis->sframe_qp_offsets);
    }
    SVT_MALLOC(posis->sframe_qp_offsets, param_count * sizeof(int8_t));
    posis->sframe_qp_num = param_count;
    SvtErrorType err     = parse_list_int8(nptr, posis->sframe_qp_offsets, param_count);
    // check if the q-index offset values are valid
    for (uint32_t i = 0; i < posis->sframe_qp_num; ++i) {
        if (posis->sframe_qp_offsets[i] < -63 || posis->sframe_qp_offsets[i] > 63) {
            SVT_ERROR("Error: Invalid S-Frame q-index offset value. q-index offsets must be [-63 - 63]\n");
            SVT_FREE(posis->sframe_qp_offsets);
            posis->sframe_qp_num = 0;
            err                  = SVT_ErrorBadParameter;
        }
    }
    // If sframe-qp-offset parameter contains only one value, apply it to all S-frames
    if (err == SVT_ErrorNone && param_count == 1) {
        *qp_offset = posis->sframe_qp_offsets[0];
    }
    return err;
}

#define COLOR_OPT(par, opt)                                          \
    do {                                                             \
        if (!strcmp(name, par)) {                                    \
            return_error = str_to_##opt(value, &config_struct->opt); \
            if (return_error == SVT_ErrorNone)                       \
                return return_error;                                 \
            uint32_t val;                                            \
            return_error = str_to_uint(value, &val, NULL);           \
            if (return_error == SVT_ErrorNone)                       \
                config_struct->opt = val;                            \
            return return_error;                                     \
        }                                                            \
    } while (0)

#define COLOR_METADATA_OPT(par, opt)                                                                        \
    do {                                                                                                    \
        if (!strcmp(name, par))                                                                             \
            return svt_av2_parse_##opt(&config_struct->opt, value) ? SVT_ErrorNone : SVT_ErrorBadParameter; \
    } while (0)

SVT_API SvtErrorType svt_av2_enc_parse_parameter(SvtAv2EncConfiguration* config_struct, const char* name,
                                                 const char* value) {
    if (config_struct == NULL || name == NULL || value == NULL) {
        return SVT_ErrorBadParameter;
    }

    SvtErrorType return_error = SVT_ErrorBadParameter;

    if (!strcmp(name, "keyint")) {
        return str_to_keyint(value, &config_struct->intra_period_length, &config_struct->multiply_keyint);
    }

    if (!strcmp(name, "tbr")) {
        return str_to_bitrate(value, &config_struct->target_bit_rate);
    }

    if (!strcmp(name, "mbr")) {
        return str_to_bitrate(value, &config_struct->max_bit_rate);
    }

    if (!strcmp(name, "rc")) {
        return str_to_rc_mode(value, &config_struct->rate_control_mode, &config_struct->aq_mode);
    }

    // q-index aliases: qp is the same as q, crf / cqp also select the matching rate control mode (see str_to_rc_mode)
    if (!strcmp(name, "qp")) {
        return str_to_int(value, &config_struct->qp, NULL);
    }

    if (!strcmp(name, "crf") || !strcmp(name, "cqp")) {
        return_error = str_to_int(value, &config_struct->qp, NULL);
        if (return_error == SVT_ErrorNone) {
            config_struct->rate_control_mode = SVT_AV2_RC_MODE_CQP_OR_CRF;
            config_struct->aq_mode           = !strcmp(name, "crf") ? 2 : 0;
        }
        return return_error;
    }

    // -1 selects the automatic lookahead distance
    if (!strcmp(name, "lookahead")) {
        int32_t val;
        return_error = str_to_int(value, &val, NULL);
        if (return_error != SVT_ErrorNone || val < -1) {
            return SVT_ErrorBadParameter;
        }
        config_struct->look_ahead_distance = val == -1 ? (uint32_t)~0 : (uint32_t)val;
        return SVT_ErrorNone;
    }

    // custom enum fields
    if (!strcmp(name, "profile")) {
        return str_to_profile(value, &config_struct->profile) == SVT_ErrorBadParameter
            ? str_to_uint(value, (uint32_t*)&config_struct->profile, NULL)
            : SVT_ErrorNone;
    }

    if (!strcmp(name, "color-format")) {
        return str_to_color_fmt(value, &config_struct->encoder_color_format) == SVT_ErrorBadParameter
            ? str_to_uint(value, (uint32_t*)&config_struct->encoder_color_format, NULL)
            : SVT_ErrorNone;
    }

    if (!strcmp(name, "irefresh-type")) {
        return str_to_intra_rt(value, &config_struct->intra_refresh_type) == SVT_ErrorBadParameter
            ? str_to_uint(value, (uint32_t*)&config_struct->intra_refresh_type, NULL)
            : SVT_ErrorNone;
    }

    if (!strcmp(name, "sframe-mode")) {
        return str_to_sframe_mode(value, &config_struct->sframe_mode) == SVT_ErrorBadParameter
            ? str_to_uint(value, (uint32_t*)&config_struct->sframe_mode, NULL)
            : SVT_ErrorNone;
    }

    if (!strcmp(name, "asm")) {
        return str_to_asm(value, &config_struct->use_cpu_flags);
    }

    if (!strcmp(name, "pred-struct")) {
        return str_to_pred_struct(value, &config_struct->pred_structure);
    }

    COLOR_OPT("color-primaries", color_primaries);
    COLOR_OPT("transfer-characteristics", transfer_characteristics);
    COLOR_OPT("matrix-coefficients", matrix_coefficients);
    COLOR_OPT("color-range", color_range);
    COLOR_OPT("chroma-sample-position", chroma_sample_position);

    // custom struct fields
    COLOR_METADATA_OPT("mastering-display", mastering_display);
    COLOR_METADATA_OPT("content-light", content_light_level);

    // arrays
    if (!strcmp(name, "qindex-offsets")) {
        return parse_list_int32(value, config_struct->qindex_offsets, SVT_MAX_TEMPORAL_LAYERS);
    }

    if (!strcmp(name, "chroma-qindex-offsets")) {
        return parse_list_int32(value, config_struct->chroma_qindex_offsets, SVT_MAX_TEMPORAL_LAYERS);
    }

    if (!strcmp(name, "lambda-scale-factors")) {
        return parse_list_int32(value, config_struct->lambda_scale_factors, SVT_AV2_FRAME_UPDATE_TYPES);
    }

    if (!strcmp(name, "multiview-view-types")) {
        return parse_multiview_view_list(value, config_struct->multiview_view_types, true);
    }

    if (!strcmp(name, "multiview-view-ids")) {
        return parse_multiview_view_list(value, config_struct->multiview_view_ids, false);
    }

    if (!strcmp(name, "frame-resz-events")) {
        return str_to_frm_resz_evts(value, &config_struct->frame_scale_evts);
    }

    if (!strcmp(name, "frame-resz-kf-denoms")) {
        return str_to_resz_kf_denoms(value, &config_struct->frame_scale_evts);
    }

    if (!strcmp(name, "frame-resz-denoms")) {
        return str_to_resz_denoms(value, &config_struct->frame_scale_evts);
    }

    if (!strcmp(name, "sframe-posi")) {
        return str_to_sframe_posi(value, &config_struct->sframe_posi);
    }

    if (!strcmp(name, "sframe-qp")) {
        return str_to_sframe_qp(value, &config_struct->sframe_posi, &config_struct->sframe_qp);
    }

    if (!strcmp(name, "sframe-qp-offset")) {
        return str_to_sframe_qp_offset(value, &config_struct->sframe_posi, &config_struct->sframe_qp_offset);
    }

    // uint32_t fields
    const struct {
        const char* name;
        uint32_t*   out;
    } uint_opts[] = {
        {"w", &config_struct->source_width},
        {"width", &config_struct->source_width},
        {"h", &config_struct->source_height},
        {"height", &config_struct->source_height},
        {"film-grain", &config_struct->film_grain_denoise_strength},
        {"hierarchical-levels", &config_struct->hierarchical_levels},
        {"tier", &config_struct->tier},
        {"level", &config_struct->level},
        {"lp", &config_struct->level_of_parallelism},
        {"fps-num", &config_struct->frame_rate_numerator},
        {"fps-denom", &config_struct->frame_rate_denominator},
        {"scd", &config_struct->scene_change_detection},
        {"minsection-pct", &config_struct->vbr_min_section_pct},
        {"maxsection-pct", &config_struct->vbr_max_section_pct},
        {"undershoot-pct", &config_struct->under_shoot_pct},
        {"overshoot-pct", &config_struct->over_shoot_pct},
        {"mbr-overshoot-pct", &config_struct->mbr_over_shoot_pct},
        {"max-intra-bitrate-pct", &config_struct->max_intra_bitrate_pct},
        {"max-inter-bitrate-pct", &config_struct->max_inter_bitrate_pct},
        {"recode-loop", &config_struct->recode_loop},
        {"enable-stat-report", &config_struct->stat_report},
        {"scm", &config_struct->screen_content_mode},
        {"input-depth", &config_struct->encoder_bit_depth},
        {"forced-max-frame-width", &config_struct->forced_max_frame_width},
        {"forced-max-frame-height", &config_struct->forced_max_frame_height},
    };

    const size_t uint_opts_size = sizeof(uint_opts) / sizeof(uint_opts[0]);

    for (size_t i = 0; i < uint_opts_size; i++) {
        if (!strcmp(name, uint_opts[i].name)) {
            return str_to_uint(value, uint_opts[i].out, NULL);
        }
    }

    // uint8_t fields
    const struct {
        const char* name;
        uint8_t*    out;
    } uint8_opts[] = {
        {"aq-mode", &config_struct->aq_mode},
        {"tune", &config_struct->tune},
        {"film-grain-denoise", &config_struct->film_grain_denoise_apply},
        {"enable-dlf", &config_struct->enable_dlf_flag},
        {"resize-mode", &config_struct->resize_mode},
        {"resize-denom", &config_struct->resize_denom},
        {"resize-kf-denom", &config_struct->resize_kf_denom},
        {"qm-min", &config_struct->min_qm_level},
        {"qm-max", &config_struct->max_qm_level},
        {"chroma-qm-min", &config_struct->min_chroma_qm_level},
        {"chroma-qm-max", &config_struct->max_chroma_qm_level},
        {"use-fixed-qindex-offsets", &config_struct->use_fixed_qindex_offsets},
        {"startup-mg-size", &config_struct->startup_mg_size},
        {"variance-boost-strength", &config_struct->variance_boost_strength},
        {"variance-octile", &config_struct->variance_octile},
        {"variance-boost-curve", &config_struct->variance_boost_curve},
        {"qp-scale-compress-strength", &config_struct->qp_scale_compress_strength},
        {"fast-decode", &config_struct->fast_decode},
        {"luminance-qp-bias", &config_struct->luminance_qp_bias},
        {"enable-tf", &config_struct->enable_tf},
        {"tf-strength", &config_struct->tf_strength},
        {"max-tx-size", &config_struct->max_tx_size},
        {"num-views", &config_struct->num_views},
    };

    const size_t uint8_opts_size = sizeof(uint8_opts) / sizeof(uint8_opts[0]);

    for (size_t i = 0; i < uint8_opts_size; i++) {
        if (!strcmp(name, uint8_opts[i].name)) {
            uint32_t val;
            return_error = str_to_uint(value, &val, NULL);
            if (return_error == SVT_ErrorNone) {
                // add protection if the input param is roll-over
                if (val > 255) {
                    return SVT_ErrorBadParameter;
                }
                *uint8_opts[i].out = val;
            }
            return return_error;
        }
    }

    // int64_t fields
    const struct {
        const char* name;
        int64_t*    out;
    } int64_opts[] = {
        {"buf-initial-sz", &config_struct->starting_buffer_level_ms},
        {"buf-optimal-sz", &config_struct->optimal_buffer_level_ms},
        {"buf-sz", &config_struct->maximum_buffer_size_ms},
    };

    const size_t int64_opts_size = sizeof(int64_opts) / sizeof(int64_opts[0]);

    for (size_t i = 0; i < int64_opts_size; i++) {
        if (!strcmp(name, int64_opts[i].name)) {
            return str_to_int64(value, int64_opts[i].out, NULL);
        }
    }

    // double fields
    const struct {
        const char* name;
        double*     out;
    } double_opts[] = {
        {"ac-bias", &config_struct->ac_bias},
    };

    const size_t double_opts_size = sizeof(double_opts) / sizeof(double_opts[0]);

    for (size_t i = 0; i < double_opts_size; i++) {
        if (!strcmp(name, double_opts[i].name)) {
            return str_to_double(value, double_opts[i].out, NULL);
        }
    }

    // int32_t fields
    const struct {
        const char* name;
        int32_t*    out;
    } int_opts[] = {
        {"q", &config_struct->qp},
        {"max-qp", &config_struct->max_qp_allowed},
        {"min-qp", &config_struct->min_qp_allowed},
        {"key-frame-chroma-qindex-offset", &config_struct->key_frame_chroma_qindex_offset},
        {"key-frame-qindex-offset", &config_struct->key_frame_qindex_offset},
        {"luma-y-dc-qindex-offset", &config_struct->luma_y_dc_qindex_offset},
        {"chroma-u-dc-qindex-offset", &config_struct->chroma_u_dc_qindex_offset},
        {"chroma-u-ac-qindex-offset", &config_struct->chroma_u_ac_qindex_offset},
        {"chroma-v-dc-qindex-offset", &config_struct->chroma_v_dc_qindex_offset},
        {"chroma-v-ac-qindex-offset", &config_struct->chroma_v_ac_qindex_offset},
        {"pass", &config_struct->pass},
        {"enable-cdef", &config_struct->cdef_level},
        {"enable-restoration", &config_struct->enable_restoration_filtering},
        {"enable-gdf", &config_struct->enable_gdf},
        {"enable-mfmv", &config_struct->enable_mfmv},
        {"intra-period", &config_struct->intra_period_length},
        {"tile-rows", &config_struct->tile_rows},
        {"tile-columns", &config_struct->tile_columns},
        {"sframe-dist", &config_struct->sframe_dist},
    };

    const size_t int_opts_size = sizeof(int_opts) / sizeof(int_opts[0]);

    for (size_t i = 0; i < int_opts_size; i++) {
        if (!strcmp(name, int_opts[i].name)) {
            return str_to_int(value, int_opts[i].out, NULL);
        }
    }

    // int8_t fields
    const struct {
        const char* name;
        int8_t*     out;
    } int8_opts[] = {
        {"preset", &config_struct->enc_mode},
        {"sharpness", &config_struct->sharpness},
        {"startup-qp-offset", &config_struct->startup_qp_offset},
        {"multiview-dep-qindex-offset", &config_struct->multiview_dep_qindex_offset},
    };

    const size_t int8_opts_size = sizeof(int8_opts) / sizeof(int8_opts[0]);

    for (size_t i = 0; i < int8_opts_size; i++) {
        if (!strcmp(name, int8_opts[i].name)) {
            int32_t val;
            return_error = str_to_int(value, &val, NULL);
            if (return_error == SVT_ErrorNone) {
                // add protection if the input param is roll-over
                if (val > 127 || val < -128) {
                    return SVT_ErrorBadParameter;
                }
                *int8_opts[i].out = val;
            }
            return return_error;
        }
    }

    // bool fields
    const struct {
        const char* name;
        bool*       out;
    } bool_opts[] = {
        {"use-qp-file", &config_struct->use_qp_file},
        {"use-q-file", &config_struct->use_qp_file},
        {"enable-overlays", &config_struct->enable_overlays},
        {"enable-force-key-frames", &config_struct->force_key_frames},
#if CONFIG_ENABLE_QUANT_MATRIX
        {"enable-qm", &config_struct->enable_qm},
#endif
        {"enable-dg", &config_struct->enable_dg},
        {"gop-constraint-rc", &config_struct->gop_constraint_rc},
        {"enable-variance-boost", &config_struct->enable_variance_boost},
        {"lossless", &config_struct->lossless},
        {"avif", &config_struct->avif},
        {"rtc", &config_struct->rtc},
        {"adaptive-film-grain", &config_struct->adaptive_film_grain},
        {"enable-kf-tf", &config_struct->enable_tf_key},
    };
    const size_t bool_opts_size = sizeof(bool_opts) / sizeof(bool_opts[0]);

    for (size_t i = 0; i < bool_opts_size; i++) {
        if (!strcmp(name, bool_opts[i].name)) {
            return str_to_bool(value, bool_opts[i].out);
        }
    }

    return return_error;
}
