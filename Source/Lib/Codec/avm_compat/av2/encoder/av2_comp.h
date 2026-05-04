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

#ifndef AVM_AV2_ENCODER_AV2_COMP_H_
#define AVM_AV2_ENCODER_AV2_COMP_H_

// AV2_COMP is intentionally not ported as an owning encoder object in SVT.
// Its live fields are placed directly on the SVT owners that match their
// lifetime, for example EncodeContext, PictureControlSet, and per-thread
// scratch contexts.

#endif  // AVM_AV2_ENCODER_AV2_COMP_H_
