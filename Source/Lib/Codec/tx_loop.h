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
void svt_av2_bind_tx_buffers(ModeDecisionContext* ctx, MACROBLOCK* x, ModeDecisionCandidateBuffer* cand_bf);
void svt_av2_set_tx_search_state(ModeDecisionContext* ctx, MACROBLOCK* x);

#ifdef __cplusplus
}
#endif

#endif // tx_loop_h
