/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef enc_gdf_h
#define enc_gdf_h

#include "definitions.h"

#ifdef __cplusplus
extern "C" {
#endif

/**************************************
 * Extern Function Declarations
 **************************************/
struct SequenceControlSet;
struct PictureControlSet;

void svt_av2_gdf_prepare(struct SequenceControlSet* scs, struct PictureControlSet* pcs);
void svt_av2_gdf_search(struct SequenceControlSet* scs, struct PictureControlSet* pcs);
void svt_av2_gdf_frame(struct SequenceControlSet* scs, struct PictureControlSet* pcs);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // enc_gdf_h
