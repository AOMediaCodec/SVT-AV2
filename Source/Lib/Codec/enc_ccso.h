/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef enc_ccso_h
#define enc_ccso_h

#include "definitions.h"
#include "pcs.h"

#ifdef __cplusplus
extern "C" {
#endif

// Copy padded pre-CDEF luma recon into pcs->ccso_ext_rec_y. Must be called
// Called after svt_aom_cdef_build_shadows() and before svt_av2_cdef_frame()
void svt_aom_ccso_build_ext_rec_y(struct SequenceControlSet* scs, PictureControlSet* pcs);
void svt_aom_ccso_free_ext_rec_y(PictureControlSet* pcs);

void svt_aom_ccso_free_pcs_buffers(PictureControlSet* pcs);

// Allocate / free the per-plane CCSO unit on/off maps of a frame buffer's CcsoInfo
SvtErrorType svt_aom_ccso_alloc_frame_info(CcsoInfo* info, uint32_t mi_rows, uint32_t mi_cols);
void         svt_aom_ccso_free_frame_info(CcsoInfo* info);

// Search + apply CCSO for the whole frame. Called after svt_av2_cdef_frame()
// ordering (CDEF search -> CDEF frame -> CCSO search -> CCSO frame -> restoration).
void svt_av2_ccso_search_and_frame(struct SequenceControlSet* scs, PictureControlSet* pcs, void* xd);

#ifdef __cplusplus
}
#endif
#endif // enc_ccso_h
