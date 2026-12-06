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
#include "pd_process.h"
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
// Most views of a random access stream: with more views, the DPB plan holds less than 2 hierarchical levels
#define MULTIVIEW_MAX_RA_VIEWS 4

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

uint8_t svt_multiview_select_level(uint32_t width, uint32_t height, double fps, uint8_t num_views, uint8_t ref_frames,
                                   uint32_t sb_size) {
    const int64_t w        = width;
    const int64_t h        = height;
    const int64_t pic_size = w * h;
    // Every defined level requires a frame width and height of at least 16 (Annex A)
    if (w < 16 || h < 16) {
        return SEQ_LEVEL_MAX;
    }
    // Every frame is one tile (av2_set_seq_tile_info()). The decoder counts the tile width and area in whole
    // superblocks (read_tile_info() in AVM v1.0.0 av2/decoder/decodeframe.c), so the tile is the frame size rounded up
    // to the SB size, or to a multiple of 8 (whole mode-info units) while the SB size is not known yet.
    const int64_t align      = sb_size ? (int64_t)sb_size : 8;
    const int64_t tile_width = (w + align - 1) / align * align;
    const int64_t tile_size  = tile_width * ((h + align - 1) / align * align);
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
                                      REF_FRAMES,
                                      scs->super_block_size);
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

SvtErrorType svt_multiview_check_config(const SequenceControlSet* scs) {
    const SvtAv2EncConfiguration* config = &scs->static_config;
    SvtErrorType                  ret    = SVT_ErrorNone;
    // Prediction structure: random access, where the DPB plan holds the hierarchy of up to MULTIVIEW_MAX_RA_VIEWS views
    if (scs->allintra || config->pred_structure == ALL_INTRA) {
        SVT_ERROR(
            "Multi-view coding predicts the views from each other in inter frames: all-intra coding (keyint 1, intra "
            "period 0 or avif) is not supported\n");
        ret = SVT_ErrorBadParameter;
    } else if (config->pred_structure != RANDOM_ACCESS) {
        SVT_ERROR("Multi-view coding does not support the low delay prediction structure yet\n");
        ret = SVT_ErrorBadParameter;
    } else if (config->num_views > MULTIVIEW_MAX_RA_VIEWS) {
        SVT_ERROR("Multi-view coding in random access supports [2-%d] views\n", MULTIVIEW_MAX_RA_VIEWS);
        ret = SVT_ErrorBadParameter;
    }
    // Rate control: the dependent pictures take the q-index of the view-0 picture of their time instant
    if (config->rate_control_mode == SVT_AV2_RC_MODE_VBR) {
        SVT_ERROR("Multi-view coding does not support VBR rate control (nor its look-ahead pass)\n");
        ret = SVT_ErrorBadParameter;
    } else if (config->rate_control_mode != SVT_AV2_RC_MODE_CQP_OR_CRF) {
        SVT_ERROR("Multi-view coding does not support CBR rate control\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->max_bit_rate) {
        SVT_ERROR("Multi-view coding does not support capped CRF (maximum bit rate)\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->pass != ENC_SINGLE_PASS || config->rc_stats_buffer.buf) {
        SVT_ERROR("Multi-view coding does not support 2-pass encoding\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->rtc || scs->use_flat_ipp) {
        SVT_ERROR("Multi-view coding does not support the RTC mode (flat prediction structure)\n");
        ret = SVT_ErrorBadParameter;
    }
    // Key frames and frame types: closed GOPs, every frame shown or output implicitly, one frame size
    if (config->intra_refresh_type != SVT_AV2_KF_REFRESH) {
        SVT_ERROR(
            "Multi-view coding supports closed GOPs (intra refresh type 2) only: forward key frames are not "
            "supported\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->sframe_dist || config->sframe_posi.sframe_posis) {
        SVT_ERROR("Multi-view coding does not support switch frames\n");
        ret = SVT_ErrorBadParameter;
    }
    // Without switch frames too, these modes make every mini-GOP after a key frame flat (decide_sframe_mg() in
    // pd_process.c), and a flat mini-GOP can refresh slots outside the base slot set of the DPB plan
    if (IS_SFRAME_FLEXIBLE_INSERT(config->sframe_mode)) {
        SVT_ERROR(
            "Multi-view coding does not support switch frame modes 3 and 4, which change the mini-GOP structure\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->enable_overlays) {
        SVT_ERROR("Multi-view coding does not support overlay frames\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->resize_mode != RESIZE_NONE) {
        SVT_ERROR("Multi-view coding does not support resize or reference scaling\n");
        ret = SVT_ErrorBadParameter;
    }
    // Coding tools and inputs
    if (config->aq_mode == 1) {
        // Its decoded pictures differ from the reconstructed ones with a single view too
        SVT_ERROR("Multi-view coding does not support variance AQ (aq-mode 1)\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->film_grain_denoise_strength || config->fgs_table) {
        SVT_ERROR("Multi-view coding does not support film grain synthesis\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->lossless) {
        SVT_ERROR("Multi-view coding does not support lossless coding\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->use_qp_file) {
        SVT_ERROR("Multi-view coding does not support q-index files\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->enable_roi_map) {
        SVT_ERROR("Multi-view coding does not support ROI maps\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->encoder_color_format != SVT_YUV420) {
        SVT_ERROR("Multi-view coding supports 4:2:0 input only\n");
        ret = SVT_ErrorBadParameter;
    }
    if (config->encoder_bit_depth > SVT_TEN_BIT) {
        SVT_ERROR("Multi-view coding supports 8-bit and 10-bit input only\n");
        ret = SVT_ErrorBadParameter;
    }
    return ret;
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

// Number of slots the single-view random-access reference structure gives to the temporal layers below a layer
// (av1_generate_rps_info() in pd_process.c): the layer-0 ring {0, 1, 2}, {3, 4} for layer 1, then slots 5, 6 and 7
// for layers 2, 3 and 4
static const uint8_t multiview_slots_below_layer[MAX_HIERARCHICAL_LEVEL] = {0, 3, 5, 6, 7, 8};

bool svt_multiview_build_plan(MultiviewConfig* multiview, uint8_t num_views, PredStructure pred_structure,
                              uint8_t hierarchical_levels, uint8_t referencing_scheme) {
    assert(num_views >= 1 && num_views <= SVT_AV2_MAX_NUM_VIEWS);
    assert(hierarchical_levels < MAX_HIERARCHICAL_LEVEL);
    memset(multiview->pool_first, 0, sizeof(multiview->pool_first));
    memset(multiview->pool_size, 0, sizeof(multiview->pool_size));
    memset(multiview->vis, 0, sizeof(multiview->vis));
    multiview->scratch_slot = -1;
    if (num_views == 1) {
        multiview->ref_frames     = SV1_REF_FRAMES;
        multiview->base_slot_mask = (uint16_t)((1 << SV1_REF_FRAMES) - 1);
        multiview->vis[0]         = multiview->base_slot_mask;
        return true;
    }

    // Pictures of the top temporal layer of a mini-GOP, and how many of them are references
    uint32_t top_pics = 0;
    uint32_t top_refs = 0;
    for (uint32_t pic_idx = 0; pic_idx < (1u << hierarchical_levels); pic_idx += 2) {
        top_pics++;
        top_refs += svt_aom_is_pic_used_as_ref(
            hierarchical_levels, hierarchical_levels, pic_idx, referencing_scheme, false);
    }
    // Base slot set: the slots of the layers below the top layer, plus the slot of the top layer when its pictures are
    // references. Low delay uses slots 0 to 7: the layer-0 ring, the slots of the other layers, the long-term slot 7
    // and the multi-slot refreshes that free buffers (ld_reduce_ref_buffs). So does the flat structure (a ring of 8).
    int next = SV1_REF_FRAMES;
    if (pred_structure == RANDOM_ACCESS && hierarchical_levels) {
        next =
            multiview_slots_below_layer[AOMMIN(hierarchical_levels + (top_refs ? 1 : 0), MAX_HIERARCHICAL_LEVEL - 1)];
    }
    multiview->ref_frames     = REF_FRAMES;
    multiview->base_slot_mask = (uint16_t)((1 << next) - 1);
    multiview->vis[0]         = multiview->base_slot_mask;
    // Scratch slot: the lowest slot after the base slot set, when view 0 has pictures that are not references
    uint16_t vis = multiview->base_slot_mask;
    if (top_refs < top_pics) {
        multiview->scratch_slot = (int8_t)next;
        vis |= (uint16_t)(1 << next);
        next++;
    }
    // One contiguous pool per view > 0 in the remaining slots; the lower views get the slots left over by the split.
    // A view sees its pool, the scratch slot, the base slot set and the pools of the lower views.
    const int views      = num_views - 1;
    const int free_slots = REF_FRAMES - next;
    const int need       = pred_structure == RANDOM_ACCESS ? hierarchical_levels + 1 : 1;
    bool      fits       = true;
    for (int v = 1; v < num_views; v++) {
        const int size           = free_slots / views + (v <= free_slots % views ? 1 : 0);
        multiview->pool_first[v] = (uint8_t)next;
        multiview->pool_size[v]  = (uint8_t)size;
        vis |= (uint16_t)(((1 << size) - 1) << next);
        multiview->vis[v] = vis;
        next += size;
        if (size < need) {
            fits = false;
        }
    }
    return fits;
}

uint8_t svt_multiview_cap_hierarchy(uint8_t num_views, PredStructure pred_structure, uint8_t hierarchical_levels,
                                    uint8_t referencing_scheme) {
    MultiviewConfig plan;
    uint8_t         levels = hierarchical_levels;
    while (levels > 0 && !svt_multiview_build_plan(&plan, num_views, pred_structure, levels, referencing_scheme)) {
        levels--;
    }
    return levels;
}

uint8_t svt_multiview_config_hierarchy_cap(uint8_t num_views, PredStructure pred_structure,
                                           uint8_t hierarchical_levels) {
    const uint8_t cap_rs0 = svt_multiview_cap_hierarchy(num_views, pred_structure, hierarchical_levels, 0);
    const uint8_t cap_rs1 = svt_multiview_cap_hierarchy(num_views, pred_structure, hierarchical_levels, 1);
    return (uint8_t)AOMMIN(cap_rs0, cap_rs1);
}

SvtErrorType svt_multiview_check_hierarchy(const SequenceControlSet* scs) {
    const SvtAv2EncConfiguration* config = &scs->static_config;
    // Hierarchies that are not supported at all are reported by svt_av2_verify_settings()
    if (config->hierarchical_levels > MAX_HIERARCHICAL_LEVEL - 1) {
        return SVT_ErrorNone;
    }
    const uint8_t cap = svt_multiview_config_hierarchy_cap(
        config->num_views, config->pred_structure, MAX_HIERARCHICAL_LEVEL - 1);
    if (config->hierarchical_levels <= cap) {
        return SVT_ErrorNone;
    }
    SVT_ERROR("Hierarchical levels %u is above the cap for %d views: hierarchical levels must be [0-%d]\n",
              config->hierarchical_levels,
              config->num_views,
              cap);
    return SVT_ErrorBadParameter;
}

void svt_multiview_init(SequenceControlSet* scs) {
    const SvtAv2EncConfiguration* config    = &scs->static_config;
    MultiviewConfig*              multiview = &scs->multiview;

    memset(multiview, 0, sizeof(*multiview));
    multiview->num_views = config->num_views;
    memcpy(multiview->view_types, config->multiview_view_types, sizeof(multiview->view_types));
    memcpy(multiview->view_ids, config->multiview_view_ids, sizeof(multiview->view_ids));
    multiview->dep_qindex_offset = config->multiview_dep_qindex_offset;

    // Inter-view coding knobs
    multiview->iv_me_dist   = 4;
    multiview->max_iv_refs  = 2;
    multiview->dep_iv_first = true;
    multiview->iv_min_share = 20;

    // DPB plan of the configured prediction structure, with the referencing scheme set_mrp_ctrl() has set: with a
    // single view, the single-view plan. With several views the plan fits: copy_api_from_app() lowers an automatic
    // hierarchy to svt_multiview_config_hierarchy_cap(), at most the cap of either scheme, and
    // svt_multiview_check_hierarchy() rejects a configured one above it.
    const bool fits = svt_multiview_build_plan(multiview,
                                               multiview->num_views,
                                               config->pred_structure,
                                               (uint8_t)config->hierarchical_levels,
                                               scs->mrp_ctrls.referencing_scheme);
    assert(fits);
    (void)fits;

    if (multiview->num_views > 1) {
        // Sequence header and layer configuration record, computed once so that every copy of the sequence header is
        // identical. A configured level is used: svt_multiview_check_level(), run after this with the same SB size,
        // rejects one below the lowest level.
        multiview->profile   = svt_multiview_profile(multiview->num_views);
        const uint8_t lowest = lowest_level(scs);
        const int     level  = config_level_idx(config->level);
        multiview->level     = config->level && level >= lowest ? (uint8_t)level : lowest;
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

/* Decoder-output model */

// Output order of a picture: num_views * display time + view (derive_output_order_idx() of the decoder)
static uint64_t out_idx(const MultiviewDpbModel* model, uint64_t picture_number, uint8_t view_id) {
    return model->num_views * picture_number + view_id;
}

void svt_multiview_dpb_init(MultiviewDpbModel* model, uint8_t num_views) {
    memset(model, 0, sizeof(*model));
    model->num_views = num_views;
}

bool svt_multiview_dpb_apply(MultiviewDpbModel* model, const MultiviewDpbPic* pic) {
    bool ok = true;
    if (pic->key_frame) {
        // A closed-loop key frame starting a temporal unit outputs every pending picture and empties every slot it
        // does not refresh (obu.c, decodeframe.c); refreshing several slots, it is stored in the first one only.
        memset(model->slot, 0, sizeof(model->slot));
    }
    // A hidden picture must refresh a slot (decodeframe.c)
    if (!pic->show_frame && !pic->refresh_mask) {
        ok = false;
    }
    for (int s = 0; s < REF_FRAMES; s++) {
        if (!((pic->refresh_mask >> s) & 1)) {
            continue;
        }
        MultiviewDpbSlot* slot = &model->slot[s];
        // The decoder would output a pending picture of a refreshed slot at once, ahead of the pictures that precede
        // it in output order and are not decoded yet
        if (slot->valid && slot->out_pending) {
            ok = false;
        }
        slot->valid          = true;
        slot->out_pending    = !pic->show_frame;
        slot->view_id        = pic->view_id;
        slot->temporal_layer = pic->temporal_layer;
        slot->picture_number = pic->picture_number;
        slot->decode_order   = pic->decode_order;
        if (pic->key_frame) {
            break;
        }
    }
    if (pic->show_frame) {
        // Output of a shown picture (av2_output_frame_buffers()): first the pending pictures that precede it in output
        // order, then the pending pictures that follow it without a gap (the same picture may be in several slots)
        const uint64_t idx = out_idx(model, pic->picture_number, pic->view_id);
        for (int s = 0; s < REF_FRAMES; s++) {
            MultiviewDpbSlot* slot = &model->slot[s];
            if (slot->valid && slot->out_pending && out_idx(model, slot->picture_number, slot->view_id) < idx) {
                slot->out_pending = false;
            }
        }
        bool found = true;
        for (uint64_t next = idx + 1; found && next <= idx + REF_FRAMES; next++) {
            found = false;
            for (int s = 0; s < REF_FRAMES; s++) {
                MultiviewDpbSlot* slot = &model->slot[s];
                if (slot->valid && slot->out_pending && out_idx(model, slot->picture_number, slot->view_id) == next) {
                    slot->out_pending = false;
                    found             = true;
                }
            }
        }
    }
    return ok;
}

bool svt_multiview_dpb_matches(const MultiviewDpbModel* model, const DpbEntry* dpb) {
    for (int s = 0; s < REF_FRAMES; s++) {
        const MultiviewDpbSlot* slot = &model->slot[s];
        // A key frame leaves its picture in the slots it empties: only the valid slots are compared
        if (slot->valid != dpb[s].ref_valid) {
            return false;
        }
        if (slot->valid &&
            (slot->picture_number != dpb[s].picture_number || slot->view_id != dpb[s].view_id ||
             slot->decode_order != dpb[s].decode_order || slot->temporal_layer != dpb[s].temporal_layer_index)) {
            return false;
        }
    }
    return true;
}

/* Slot allocator and storage of dependent pictures */

// Whether a slot of view 0 holds the picture of the display time. Once none does, no later view-0 picture references
// that time, so no later dependent picture references the pictures of the time either.
static bool base_slots_hold_time(const MultiviewDpbModel* model, const MultiviewConfig* multiview,
                                 uint64_t picture_number) {
    for (int s = 0; s < REF_FRAMES; s++) {
        if (((multiview->vis[0] >> s) & 1) && model->slot[s].valid && model->slot[s].picture_number == picture_number) {
            return true;
        }
    }
    return false;
}

int svt_multiview_alloc_slot(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view) {
    assert(view > 0 && view < model->num_views && multiview->pool_size[view]);
    const int first = multiview->pool_first[view];
    const int end   = first + multiview->pool_size[view];
    // Protected pictures, the likely references of the next pictures of the view: its two newest temporal layer 0
    // pictures and its newest temporal layer 1 picture
    int newest_tl0[2] = {-1, -1};
    int newest_tl1    = -1;
    for (int s = first; s < end; s++) {
        const MultiviewDpbSlot* slot = &model->slot[s];
        if (!slot->valid) {
            continue;
        }
        if (slot->temporal_layer == 0) {
            if (newest_tl0[0] < 0 || slot->decode_order > model->slot[newest_tl0[0]].decode_order) {
                newest_tl0[1] = newest_tl0[0];
                newest_tl0[0] = s;
            } else if (newest_tl0[1] < 0 || slot->decode_order > model->slot[newest_tl0[1]].decode_order) {
                newest_tl0[1] = s;
            }
        } else if (slot->temporal_layer == 1 &&
                   (newest_tl1 < 0 || slot->decode_order > model->slot[newest_tl1].decode_order)) {
            newest_tl1 = s;
        }
    }
    // Rank 0: empty slot, 1: picture no later picture references, 2: unprotected picture, 3: protected picture. The
    // lowest rank wins, then the oldest picture in decode order. A pending picture is never replaced.
    int best      = -1;
    int best_rank = 0;
    for (int s = first; s < end; s++) {
        const MultiviewDpbSlot* slot = &model->slot[s];
        if (!slot->valid) {
            return s;
        }
        if (slot->out_pending) {
            continue;
        }
        const int rank = !base_slots_hold_time(model, multiview, slot->picture_number) ? 1
            : s == newest_tl0[0] || s == newest_tl0[1] || s == newest_tl1              ? 3
                                                                                       : 2;
        if (best < 0 || rank < best_rank ||
            (rank == best_rank && slot->decode_order < model->slot[best].decode_order)) {
            best      = s;
            best_rank = rank;
        }
    }
    return best;
}

int svt_multiview_dep_storage(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view,
                              bool base_is_ref, bool* is_ref, bool* iv_ref) {
    *is_ref = false;
    *iv_ref = false;
    if (base_is_ref) {
        // A reference, in the pool of the view, like its view-0 picture (every hidden view-0 picture is a reference)
        const int slot = svt_multiview_alloc_slot(model, multiview, view);
        *is_ref        = slot >= 0;
        return slot;
    }
    if (view + 1 < model->num_views && multiview->scratch_slot >= 0) {
        // The next view predicts from this picture: it replaces the picture of the lower view it predicts from in the
        // scratch slot
        *iv_ref = true;
        return multiview->scratch_slot;
    }
    return -1;
}

/* References of dependent pictures */

// Lowest slot of mask holding the picture of view at display time picture_number, -1 when none does
static int find_pic(const MultiviewDpbModel* model, uint16_t mask, uint64_t picture_number, uint8_t view) {
    for (int s = 0; s < REF_FRAMES; s++) {
        const MultiviewDpbSlot* slot = &model->slot[s];
        if (((mask >> s) & 1) && slot->valid && slot->view_id == view && slot->picture_number == picture_number) {
            return s;
        }
    }
    return -1;
}

// Appends a slot to the reference list unless it is in the list already or the list is full
static void add_ref(const MultiviewDpbModel* model, int slot, int max_refs, MultiviewDepRefs* refs) {
    if (slot < 0 || refs->count >= max_refs) {
        return;
    }
    for (int i = 0; i < refs->count; i++) {
        if (refs->slot[i] == slot) {
            return;
        }
    }
    refs->slot[refs->count]           = (uint8_t)slot;
    refs->view_id[refs->count]        = model->slot[slot].view_id;
    refs->picture_number[refs->count] = model->slot[slot].picture_number;
    refs->count++;
}

void svt_multiview_build_dep_refs(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view,
                                  uint64_t picture_number, const uint64_t* base_ref_time, int base_ref_count,
                                  int max_refs, bool inter_view, MultiviewDepRefs* refs) {
    assert(view > 0 && view < model->num_views && multiview->max_iv_refs >= 1);
    const uint16_t vis       = multiview->vis[view];
    const uint16_t pool      = (uint16_t)(((1 << multiview->pool_size[view]) - 1) << multiview->pool_first[view]);
    const int      max_count = AOMMIN(max_refs, INTER_REFS_PER_FRAME);
    // Inter-view references, at the same time instant: the nearest lower view stored (normally view - 1: in its pool,
    // in the scratch slot or, for view 0, in a base slot), and view 0
    int iv = -1;
    for (int v = view - 1; v >= 0 && iv < 0; v--) {
        iv = find_pic(model, vis, picture_number, (uint8_t)v);
    }
    const int iv0 = view >= 2 && multiview->max_iv_refs >= 2 ? find_pic(model, vis, picture_number, 0) : -1;
    // Temporal references: the pictures of the view at the display times of the references of view 0, in their order
    int temporal = -1;
    int i        = 0;
    while (temporal < 0 && i < base_ref_count) {
        temporal = find_pic(model, pool, base_ref_time[i++], view);
    }
    memset(refs, 0, sizeof(*refs));
    // Without inter_view, only a picture without a temporal reference keeps the inter-view references
    const bool use_iv = inter_view || temporal < 0;
    // The lower view first, or after the nearest temporal reference without dep_iv_first. When used, it is never left
    // out: with room for one reference only, it is the reference.
    if (use_iv && (multiview->dep_iv_first || temporal < 0 || max_count < 2)) {
        add_ref(model, iv, max_count, refs);
    }
    add_ref(model, temporal, max_count, refs);
    if (use_iv) {
        add_ref(model, iv, max_count, refs);
        add_ref(model, iv0, max_count, refs);
    }
    for (; i < base_ref_count; i++) {
        add_ref(model, find_pic(model, pool, base_ref_time[i], view), max_count, refs);
    }
    // svt_aom_finalize_rps() reads every entry: the unused ones repeat the first reference, as set_ref_count() does
    for (int j = refs->count; j < INTER_REFS_PER_FRAME; j++) {
        refs->slot[j]           = refs->slot[0];
        refs->view_id[j]        = refs->view_id[0];
        refs->picture_number[j] = refs->picture_number[0];
    }
}
