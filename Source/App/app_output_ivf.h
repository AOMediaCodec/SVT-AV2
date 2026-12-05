/*
* Copyright(c) 2022 Intel Corporation
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef app_output_ivf_h
#define app_output_ivf_h

#include <stdint.h>

#include "app_config.h"

// Both return whether the header was written
bool write_ivf_stream_header(Config* app_cfg, int32_t length);
bool write_ivf_frame_header(Config* app_cfg, uint32_t byte_count);

#endif
