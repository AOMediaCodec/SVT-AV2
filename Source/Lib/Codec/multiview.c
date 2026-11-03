/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdio.h>
#include <string.h>

#include "multiview.h"
#include "sequence_control_set.h"
#include "svt_log.h"
#include "avm_compat/av2/common/level.h"

// Every view is an embedded layer, and the slot masks of MultiviewConfig have one bit per DPB slot
typedef char multiview_views_fit_in_mlayers[SVT_AV2_MAX_NUM_VIEWS <= MAX_NUM_MLAYERS ? 1 : -1];
typedef char multiview_slot_masks_fit_in_16_bits[REF_FRAMES <= 16 ? 1 : -1];
// Multi-view temporal units rely on every frame being shown or output implicitly (no show-existing frames) and on the
// encoder's model of the DPB
typedef char multiview_needs_implicit_output_and_dpb_update[USE_IMPLICIT_OUTPUT && UPDATE_DPB ? 1 : -1];

// lcr_local_id of the layer configuration record, activated by seq_lcr_id in the sequence header
#define MULTIVIEW_LCR_ID 1

uint8_t svt_multiview_profile(uint8_t num_views) {
    // Main_420_10_IP1 allows 2 embedded layers, Main_420_10_IP2 allows 3 and the configurable profile allows 8
    if (num_views <= 1) {
        return MAIN_420_10_IP0;
    }
    if (num_views == 2) {
        return MAIN_420_10_IP1;
    }
    return num_views == 3 ? MAIN_420_10_IP2 : CONFIGURABLE;
}

// Tile scaling factors of the levels at tier 0, the tier of the sequence header: the tier-0 rows of
// Tile_Width_Scaling_Factor and Tile_Area_Scaling_Factor (AV2 v1.0.0 section 9; av2_tile_width_scaling_factor and
// av2_tile_area_scaling_factor in AVM v1.0.0 av2/common/tile_common.h), indexed by seq_level_idx. A level allows tiles
// of width up to scale * MAX_TILE_WIDTH / 4 and of area up to scale * MAX_TILE_AREA / 4.
static const uint8_t multiview_tile_width_scale[SEQ_LEVELS] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
                                                               4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8};
static const uint8_t multiview_tile_area_scale[SEQ_LEVELS]  = {4, 4, 4, 4, 4, 4, 4, 4,  4,  4,  4,
                                                               4, 4, 4, 8, 8, 8, 8, 16, 16, 16, 16};
// Limit of the largest tile area times the frame header rate at area scale 4 (Annex A): the decode luma sample rate
// of 3840x2160 at 60 fps, times 1.1
#define MULTIVIEW_TILE_SIZE_HEADER_RATE 547430400

uint8_t svt_multiview_select_level(uint32_t width, uint32_t height, double fps, uint8_t num_views, uint8_t ref_frames) {
    const int64_t w        = width;
    const int64_t h        = height;
    const int64_t pic_size = w * h;
    if (!pic_size) {
        return SEQ_LEVEL_MAX;
    }
    // Every frame is one tile (av2_set_seq_tile_info()). A tile spans whole 4x4 mode-info units, and a frame has
    // MiCols = 2 * ((FrameWidth + 7) >> 3) of them: the tile is the frame size rounded up to a multiple of 8.
    const int64_t tile_width = (w + 7) & ~7;
    const int64_t tile_size  = tile_width * ((h + 7) & ~7);
    // The single-view level of the frame size at the frame rate of all views is a lower bound
    const int lower = set_bitstream_level_tier((int)width, (int)height, fps * num_views, NULL);
    for (int idx = lower; idx < SEQ_LEVELS; idx++) {
        const AV2LevelSpec* spec = &av2_level_defs[idx];
        if (!spec->max_picture_size) {
            continue; // undefined level
        }
        if (pic_size > spec->max_picture_size || w > spec->max_h_size || h > spec->max_v_size) {
            continue;
        }
        // Every view is a picture to decode and to display, and every frame has its own frame header
        const double sample_rate = (double)pic_size * num_views * fps;
        if (sample_rate > (double)spec->max_display_rate || sample_rate > (double)spec->max_decode_rate ||
            num_views * fps > spec->max_header_rate) {
            continue;
        }
        // Tile limits (Annex A): the tile width, the tile area, and the tile area times the frame header rate. Up to
        // level 5.1 the sample and header rates above imply the last one, which check_level_constraints()
        // (AVM v1.0.0 av2/common/level.c) checks only above level 5.1.
        if (tile_width > (int64_t)multiview_tile_width_scale[idx] * MAX_TILE_WIDTH / 4 ||
            tile_size > (int64_t)multiview_tile_area_scale[idx] * MAX_TILE_AREA / 4 ||
            (double)tile_size * num_views * fps >
                (double)multiview_tile_area_scale[idx] * MULTIVIEW_TILE_SIZE_HEADER_RATE / 4) {
            continue;
        }
        // DPB size: the decoder lowers the limit by one for a frame that uses global IntraBC
        // (av2_get_max_level_ref_frames() in AVM v1.0.0 av2/common/level.c)
        if ((int64_t)spec->max_picture_size * 8 / pic_size - 1 < ref_frames) {
            continue;
        }
        return (uint8_t)idx;
    }
    return SEQ_LEVEL_MAX;
}

void svt_multiview_fill_lcr(LayerConfigurationRecord* lcr, uint8_t num_views, const uint8_t* view_types,
                            const uint8_t* view_ids, uint8_t profile, uint8_t level) {
    assert(num_views >= 1 && num_views <= MAX_NUM_MLAYERS);
    memset(lcr, 0, sizeof(*lcr));
    lcr->valid     = 1;
    lcr->is_global = false;
    lcr->xlayer_id = 0;
    lcr->lcr_id    = MULTIVIEW_LCR_ID;

    // A local LCR without a global LCR. lcr_max_mlayer_count is a 3-bit count, so 8 views have no PTL information.
    LocalLayerConfigurationRecord* llcr            = &lcr->local_lcr;
    llcr->lcr_global_id                            = LCR_ID_UNSPECIFIED;
    llcr->lcr_local_id                             = MULTIVIEW_LCR_ID;
    llcr->lcr_profile_tier_level_info_present_flag = num_views <= 7;
    if (llcr->lcr_profile_tier_level_info_present_flag) {
        llcr->seq_ptl.lcr_seq_profile_idc  = profile;
        llcr->seq_ptl.lcr_max_level_idx    = level;
        llcr->seq_ptl.lcr_tier_flag        = 0;
        llcr->seq_ptl.lcr_max_mlayer_count = num_views;
    }

    // One extended layer of num_views texture layers. Two views typed left and right are a stereo pair.
    LCRXLayerInfo* xlayer_info                   = &llcr->xlayer_info;
    xlayer_info->lcr_xlayer_purpose_present_flag = 1;
    xlayer_info->lcr_xlayer_purpose_id = num_views == 2 && view_types[0] == VIEW_LEFT && view_types[1] == VIEW_RIGHT
        ? STEREOSCOPIC_VIEWPORTS
        : MULTIVIEW_PLAYBACK;
    xlayer_info->lcr_embedded_layer_info_present_flag = 1;

    EmbeddedLayerInfo* mlayer_params = &xlayer_info->mlayer_params;
    mlayer_params->lcr_mlayer_map    = (1 << num_views) - 1;
    for (int v = 0; v < num_views; v++) {
        mlayer_params->lcr_tlayer_map[v] = 1; // temporal layer 0 only
        mlayer_params->lcr_layer_type[v] = TEXTURE_LAYER;
        mlayer_params->lcr_view_type[v]  = view_types[v];
        mlayer_params->lcr_view_id[v]    = view_types[v] == VIEW_EXPLICIT ? view_ids[v] : 0;
        // Every lower view, as in the default dependency map of the sequence header
        mlayer_params->lcr_dependent_layer_map[v]         = (1 << v) - 1;
        mlayer_params->lcr_same_sh_max_resolution_flag[v] = 1;
    }
    lcr->lcr_extension_present_flag = 0;
}

// AV2 seq_level_idx of a configured level (major * 10 + minor), -1 when AV2 does not define the level. The highest
// level the configuration accepts, 9.3 (seq_level_idx 31 in the configuration's numbering), is the unconstrained level.
static int config_level_idx(uint32_t level) {
    const uint32_t major = level / 10;
    const uint32_t minor = level % 10;
    if (major >= 2 && major <= 4 && minor <= 1) {
        return (int)(SEQ_LEVEL_2_0 + (major - 2) * 2 + minor);
    }
    if (major >= 5 && major <= 8 && minor <= 3) {
        return (int)(SEQ_LEVEL_5_0 + (major - 5) * 4 + minor);
    }
    return major == LEVEL_MAJOR_MAX && minor == LEVEL_MINOR_MAX ? SEQ_LEVEL_MAX : -1;
}

// Lowest level that allows the views of the sequence: frame size of the sequence header, frame rate, multi-view DPB
static uint8_t lowest_level(const SequenceControlSet* scs) {
    return svt_multiview_select_level(scs->seq_header.max_frame_width,
                                      scs->seq_header.max_frame_height,
                                      scs->frame_rate,
                                      scs->static_config.num_views,
                                      REF_FRAMES);
}

SvtErrorType svt_multiview_check_level(const SequenceControlSet* scs) {
    const uint32_t level = scs->static_config.level;
    const int      idx   = config_level_idx(level);
    // Levels that are not defined are reported by svt_av2_verify_settings()
    if (!level || idx < 0) {
        return SVT_ErrorNone;
    }
    const uint8_t lowest = lowest_level(scs);
    if (idx >= lowest) {
        return SVT_ErrorNone;
    }
    SVT_ERROR(
        "Level %u.%u does not allow %d views of %dx%d at %.2f fps with one tile per frame. The lowest level that does "
        "is %s\n",
        level / 10,
        level % 10,
        scs->static_config.num_views,
        scs->seq_header.max_frame_width,
        scs->seq_header.max_frame_height,
        scs->frame_rate,
        svt_multiview_level_name(lowest));
    return SVT_ErrorBadParameter;
}

// Levels 2 to 4 have two sub-levels, the higher levels have four
const char* svt_multiview_level_name(uint8_t seq_level_idx) {
    if (seq_level_idx >= SEQ_LEVELS) {
        return "max";
    }
    static char ret[24];
    if (seq_level_idx < SEQ_LEVEL_5_0) {
        snprintf(ret, sizeof(ret), "%d.%d", 2 + seq_level_idx / 2, seq_level_idx % 2);
    } else {
        snprintf(
            ret, sizeof(ret), "%d.%d", 5 + (seq_level_idx - SEQ_LEVEL_5_0) / 4, (seq_level_idx - SEQ_LEVEL_5_0) % 4);
    }
    return ret;
}

void svt_multiview_init(SequenceControlSet* scs) {
    const SvtAv2EncConfiguration* config    = &scs->static_config;
    MultiviewConfig*              multiview = &scs->multiview;

    memset(multiview, 0, sizeof(*multiview));
    multiview->num_views = config->num_views;
    memcpy(multiview->view_types, config->multiview_view_types, sizeof(multiview->view_types));
    memcpy(multiview->view_ids, config->multiview_view_ids, sizeof(multiview->view_ids));
    multiview->dep_qindex_offset = config->multiview_dep_qindex_offset;

    // The DPB of the single-view reference structure: 8 slots, all seen by view 0
    multiview->ref_frames = SV1_REF_FRAMES;
    multiview->vis[0]     = (uint16_t)((1 << SV1_REF_FRAMES) - 1);

    if (multiview->num_views > 1) {
        // Sequence header and layer configuration record, computed once so that every copy of the sequence header is
        // identical. A configured level is used: svt_multiview_check_level() rejects one below the lowest level.
        multiview->ref_frames = REF_FRAMES;
        multiview->profile    = svt_multiview_profile(multiview->num_views);
        const uint8_t lowest  = lowest_level(scs);
        const int     level   = config_level_idx(config->level);
        multiview->level      = config->level && level >= lowest ? (uint8_t)level : lowest;
        if (multiview->level == SEQ_LEVEL_MAX && !config->level) {
            SVT_WARN(
                "No defined level allows %d views of %dx%d at %.2f fps with one tile per frame: the sequence header "
                "signals level 31 (no level constraints)\n",
                multiview->num_views,
                scs->seq_header.max_frame_width,
                scs->seq_header.max_frame_height,
                scs->frame_rate);
        }
        // The profile follows from the number of views
        if (config->profile != SVT_PROFILE_MAIN_420_10_IP0 && config->profile != multiview->profile) {
            SVT_WARN("Multi-view coding of %d views uses profile %d, not the configured profile %d\n",
                     multiview->num_views,
                     multiview->profile,
                     config->profile);
        }
        svt_multiview_fill_lcr(&multiview->lcr,
                               multiview->num_views,
                               multiview->view_types,
                               multiview->view_ids,
                               multiview->profile,
                               multiview->level);
    }
}

bool svt_multiview_slot_visible(const SequenceControlSet* scs, uint8_t view, int slot) {
    return (scs->multiview.vis[view] >> slot) & 1;
}
