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

#ifndef pic_manager_queue_h
#define pic_manager_queue_h

#include "definitions.h"
#include "sys_resource_manager.h"
#include "pred_structure.h"
#include "object.h"

#ifdef __cplusplus
extern "C" {
#endif
/************************************************
     * Input Queue Entry
     ************************************************/
struct ReferenceQueueEntry; // empty struct definition

typedef struct InputQueueEntry {
    Dctor          dctor;
    ObjectWrapper* input_object_ptr;
    uint32_t       use_count;
    bool           memory_mgmt_loop_done;
    bool           rate_control_loop_done;
    bool           encoding_has_begun;
} InputQueueEntry;

/************************************************
     * Reference Queue Entry
     ************************************************/
typedef struct ReferenceQueueEntry {
    Dctor dctor;

    uint64_t       picture_number;
    uint8_t        view_id; // the entry's picture is (picture_number, view_id)
    uint64_t       decode_order;
    ObjectWrapper* reference_object_ptr;
    bool           release_enable;
    bool           reference_available;
    bool           is_ref;
    uint64_t       rc_group_index;
    bool           is_alt_ref;
    bool           feedback_arrived;
    SliceType      slice_type;
    uint8_t        temporal_layer_index;
    bool           frame_context_updated;
    uint16_t       refresh_frame_mask;
    // decode order of the last frame to use the current entry as a reference
    uint64_t dec_order_of_last_ref;
    bool is_valid;
} ReferenceQueueEntry;

SvtErrorType svt_aom_input_queue_entry_ctor(InputQueueEntry* entry_ptr);

SvtErrorType svt_aom_reference_queue_entry_ctor(ReferenceQueueEntry* entry_ptr);

#ifdef __cplusplus
}
#endif
#endif // pic_manager_queue_h
