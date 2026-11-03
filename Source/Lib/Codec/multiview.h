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

#ifndef multiview_h
#define multiview_h

#include <stdbool.h>
#include <stdint.h>

#include "svt_av2_enc.h"
#include "avm_compat/av2/common/av2_common_int.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Multi-view coding: the N views of a time instant are coded as the N embedded layers of one stream (view v is
 * mlayer v). View 0 is coded by the single-view machinery. Views > 0 are dependent pictures: they predict from the
 * lower views of the same time instant and from their own previously coded pictures, which are kept in a per-view
 * pool of DPB slots.
 *
 * MultiviewConfig holds the sequence-level state of a multi-view stream (num_views > 1). Every
 * svt_av2_enc_set_parameter() call of a multi-view stream fills it: set_param_based_on_input() ends with
 * svt_multiview_init(), which clears it first, so values stored in scs->multiview before that call are lost. A
 * single-view stream leaves it empty and reads none of it. */
typedef struct MultiviewConfig {
    // Configuration
    uint8_t num_views; // number of views, 1 for a single view
    uint8_t view_types[SVT_AV2_MAX_NUM_VIEWS]; // view type of each view (layer configuration record)
    uint8_t view_ids[SVT_AV2_MAX_NUM_VIEWS]; // view identifier of each view with an explicit view type
    int8_t  dep_qindex_offset; // q-index offset of the views > 0 relative to view 0 of the same time instant

    // Sequence header and layer configuration record of a multi-view stream (not used with a single view)
    uint8_t                  profile; // seq_profile_idc
    uint8_t                  level; // seq_max_level_idx
    LayerConfigurationRecord lcr; // local layer configuration record, written before every sequence header

    // DPB plan. Slot masks have one bit per DPB slot.
    uint8_t  ref_frames; // number of DPB slots
    uint16_t vis[SVT_AV2_MAX_NUM_VIEWS]; // slots each view may reference
} MultiviewConfig;

struct SequenceControlSet;

/* Clears scs->multiview and fills it from the static configuration. The encoder calls it for multi-view streams only (a
 * single-view stream reads none of scs->multiview); with num_views == 1 it sets the single-view values. */
void svt_multiview_init(struct SequenceControlSet* scs);

/* Whether the pictures of view `view` can reference DPB slot `slot`: a picture references the slots of its view and of
 * the lower views only (scs->multiview.vis). */
bool svt_multiview_slot_visible(const struct SequenceControlSet* scs, uint8_t view, int slot);

/* seq_profile_idc of a stream of num_views views: the Annex A profile that allows num_views embedded layers. */
uint8_t svt_multiview_profile(uint8_t num_views);

/* Lowest AV2 level (seq_max_level_idx), at or above the single-view level of the summed sample rate, whose limits allow
 * num_views views of width x height at fps frames per second, every frame coded as one tile, with a DPB of ref_frames
 * frames, or SEQ_LEVEL_MAX (no limit) when no defined level does. The limits are those of tier 0: picture size and
 * dimensions, display and decode sample rates, frame header rate (num_views * fps), tile width and area, tile area
 * times frame header rate, and the DPB size with the frame a global IntraBC frame takes. */
uint8_t svt_multiview_select_level(uint32_t width, uint32_t height, double fps, uint8_t num_views, uint8_t ref_frames);

/* Fills the local layer configuration record of a stream of num_views views, with the profile and level of its
 * sequence header. */
void svt_multiview_fill_lcr(LayerConfigurationRecord* lcr, uint8_t num_views, const uint8_t* view_types,
                            const uint8_t* view_ids, uint8_t profile, uint8_t level);

/* Checks the configured level of a multi-view configuration: a level below the one svt_multiview_select_level() selects
 * for the views is an error. */
SvtErrorType svt_multiview_check_level(const struct SequenceControlSet* scs);

/* Name of an AV2 seq_level_idx, "max" for SEQ_LEVEL_MAX. */
const char* svt_multiview_level_name(uint8_t seq_level_idx);

#ifdef __cplusplus
}
#endif
#endif // multiview_h
