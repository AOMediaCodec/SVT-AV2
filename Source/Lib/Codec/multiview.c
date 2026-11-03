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

#include <string.h>

#include "multiview.h"
#include "sequence_control_set.h"

// Every view is an embedded layer, and the slot masks of MultiviewConfig have one bit per DPB slot
typedef char multiview_views_fit_in_mlayers[SVT_AV2_MAX_NUM_VIEWS <= MAX_NUM_MLAYERS ? 1 : -1];
typedef char multiview_slot_masks_fit_in_16_bits[REF_FRAMES <= 16 ? 1 : -1];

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
}

bool svt_multiview_slot_visible(const SequenceControlSet* scs, uint8_t view, int slot) {
    return (scs->multiview.vis[view] >> slot) & 1;
}
