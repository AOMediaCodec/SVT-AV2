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

#ifndef pd_process_internal_h
#define pd_process_internal_h

#include "pd_process.h"

/* Picture decision helpers of pd_process.c that pd_multiview.c also applies to the dependent pictures of a multi-view
 * stream. Internal to picture decision. */

// Derive the settings used to encode the picture (normative frame header fields and feature levels)
void svt_aom_init_pic_settings(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureDecisionContext* ctx);
// Apply the refresh of the picture to the DPB of picture decision
void svt_aom_update_dpb(PictureParentControlSet* pcs, PictureDecisionContext* ctx);
// Set the frame update type and the layer depth of the picture
void svt_aom_set_gf_group_param(PictureParentControlSet* ppcs);
// Set the layer depth of the picture
void svt_aom_set_layer_depth(PictureParentControlSet* ppcs);
// Set the frame header fields that follow from the final RPS of the picture
void svt_aom_finalize_rps(PictureParentControlSet* pcs);
// Send the picture to motion estimation
SvtErrorType svt_aom_send_picture_out(SequenceControlSet* scs, PictureParentControlSet* pcs,
                                      PictureDecisionContext* ctx);

#endif // pd_process_internal_h
