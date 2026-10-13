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

#ifndef tx_loop_h
#define tx_loop_h

#include "full_loop.h"

#ifdef __cplusplus
extern "C" {
#endif

void av2_full_loop_core(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                        PictureBufferDesc* input_pic, BlockLocation* loc);
// SDP chroma tree: chroma-only mode decision and encode of one chroma-tree block
void svt_av2_sdp_chroma_search(PictureControlSet* pcs, ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf,
                               PictureBufferDesc* input_pic, BlockLocation* loc);

#ifdef __cplusplus
}
#endif

#endif // tx_loop_h
