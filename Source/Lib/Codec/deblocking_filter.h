/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include "neighbor_arrays.h"
#include "enc_dec_process.h"
#include "dlf_process.h"
#include "common_dsp_rtcd.h"
#ifndef deblocking_filter_h
#define deblocking_filter_h
#ifdef __cplusplus
extern "C" {
#endif

// Forward-declared so the block context can be typed without pulling in blockd.h.
struct macroblockd;

// Per-picture 16-bit DLF shadows (recon + source + backup)
void svt_aom_dlf_build_shadows(struct SequenceControlSet* scs, PictureControlSet* pcs);
void svt_aom_dlf_free_shadows(PictureControlSet* pcs);

// Per-thread block context (xd)
struct macroblockd* svt_aom_dlf_xd_alloc(void);
void                svt_aom_dlf_xd_free(struct macroblockd* xd);

void svt_av2_dlf_search(PictureControlSet* pcs, struct macroblockd* xd);
void svt_av2_dlf_frame(struct SequenceControlSet* scs, PictureControlSet* pcs, struct macroblockd* xd);

// Luma deblocking state for the MD trial deblock (partition search); svt_av2_dlf_search() resets it later.
void svt_av2_dlf_init_for_md(PictureControlSet* pcs);

#ifdef __cplusplus
}
#endif
#endif
