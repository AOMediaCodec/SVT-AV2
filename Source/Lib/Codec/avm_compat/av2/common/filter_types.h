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

// filter_types.h — lightweight header for InterpFilter enum and InterpFilterParams struct.
// This header is included from enums.h so these types are available to all translation units
// without pulling in the static filter tables in filter.h.
//
// Requirements before inclusion:
//   - ATTRIBUTE_PACKED must be defined (done in enums.h)
//   - SWITCHABLE_FILTERS must be defined as a numeric constant (done in enums.h)

#ifndef AVM_AV2_COMMON_FILTER_TYPES_H_
#define AVM_AV2_COMMON_FILTER_TYPES_H_

#include <stdint.h>

/* clang-format off */
typedef enum ATTRIBUTE_PACKED {
  EIGHTTAP_REGULAR,
  EIGHTTAP_SMOOTH,
  MULTITAP_SHARP,
  BILINEAR,
  // Encoder side only filters
  MULTITAP_SHARP2,

  INTERP_FILTERS_ALL,
  // SWITCHABLE_FILTERS == BILINEAR == 3, defined as a numeric #define in enums.h
  SWITCHABLE = SWITCHABLE_FILTERS + 1, /* the last switchable one */
  EXTRA_FILTERS = INTERP_FILTERS_ALL - SWITCHABLE_FILTERS,
} InterpFilter;

typedef struct InterpFilterParams {
  const int16_t *filter_ptr;
  uint16_t taps;
  InterpFilter interp_filter;
} InterpFilterParams;

// SUBPEL_SEARCH_TYPE lives here rather than in filter.h so that av2_get_filter() in
// filter.h can see it: definitions.h reaches filter.h (via convolve2.h) before it
// would have defined these constants itself.
typedef enum ATTRIBUTE_PACKED {
  FILTER_UNUSED = 0,
  USE_2_TAPS_ORIG = 0,  // This is used in temporal filtering.
  USE_2_TAPS,
  USE_4_TAPS,
  USE_8_TAPS,
} SUBPEL_SEARCH_TYPE;

/* clang-format on */

#endif // AVM_AV2_COMMON_FILTER_TYPES_H_
