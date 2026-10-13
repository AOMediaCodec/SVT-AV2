/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#ifndef ENC_REST_H_
#define ENC_REST_H_

#include <math.h>
#include "definitions.h"
#include "pic_buffer_desc.h"
#include "av1_structs.h"

#ifdef __cplusplus
extern "C" {
#endif

struct SequenceControlSet;
struct PictureControlSet;
void svt_aom_lr_build_shadows(struct SequenceControlSet* scs, struct PictureControlSet* pcs);
void svt_aom_lr_free_shadows(struct PictureControlSet* pcs);
struct AV2Common;
struct EcBlkStruct;
// tree_type: SHARED_PART / LUMA_PART (SDP luma tree, luma only) / CHROMA_PART (SDP chroma tree, chroma only; bsize and
// chroma_ref_info are those of the chroma-tree block)
void svt_aom_lr_set_block_txskip(struct AV2Common* av2cm, const struct EcBlkStruct* blk, int mr, int mc, int tree_type,
                                 int bsize, const void* chroma_ref_info);
void svt_av2_lr_search(struct SequenceControlSet* scs, struct PictureControlSet* pcs);
void svt_av2_lr_frame(struct SequenceControlSet* scs, struct PictureControlSet* pcs);

#define CLIP(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define REAL_PTR(hbd, d) ((hbd) ? (uint8_t*)CONVERT_TO_SHORTPTR(d) : (d))

// The SV1 versions of RestorationStripeBoundaries and RestorationInfo are kept because they hold
// 8bit pixels, while the new AV2 versions of the struct only holds 16bit pixels. Since our recon
// (for 8bit pics) is in 8bits, the SV1 versions are kept for storing the boundary stripes after
// DLF/CDEF, and the boundaries are copied to the 16bit AV2 versions in lr_bridge_boundaries.
typedef struct Sv1RestorationStripeBoundaries {
    uint8_t* stripe_boundary_above;
    uint8_t* stripe_boundary_below;
    int32_t  stripe_boundary_stride;
    int32_t  stripe_boundary_size;
} Sv1RestorationStripeBoundaries;

typedef struct Sv1RestorationInfo {
    Sv1RestorationStripeBoundaries boundaries;
} Sv1RestorationInfo;

struct Av1Common;

void svt_av2_loop_restoration_save_boundary_lines(const Yv12BufferConfig* frame, struct Av1Common* cm,
                                                  int32_t after_cdef);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // ENC_REST_H_
