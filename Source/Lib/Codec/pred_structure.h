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

#ifndef pred_structure_h
#define pred_structure_h

#include "definitions.h"
#include "object.h"
#ifdef __cplusplus
extern "C" {
#endif

/************************************************
     * Prediction Structure Entry
     *   Contains the reference and dependent lists
     *   for a particular picture in the Prediction
     *   Structure.
     ************************************************/
typedef struct PredictionStructureEntry {
    uint32_t temporal_layer_index;
    uint32_t decode_order;
} PredictionStructureEntry;

/************************************************
     * Prediction Structure
     *   Contains a collection of control and RPS
     *   data types for an entire Prediction Structure
     ************************************************/
typedef struct PredictionStructure {
    Dctor                      dctor;
    uint32_t                   pred_struct_entry_count;
    PredictionStructureEntry** pred_struct_entry_ptr_array;
    PredStructure              pred_type;
    // Section Indices
    uint32_t init_pic_index;
} PredictionStructure;

/************************************************
     * Prediction Structure Group
     *   Contains the control structures for all
     *   supported prediction structures.
     ************************************************/
typedef struct PredictionStructureGroup {
    Dctor                 dctor;
    PredictionStructure** prediction_structure_ptr_array;
    uint32_t              prediction_structure_count;
} PredictionStructureGroup;

/************************************************
     * Declarations
     ************************************************/
PredictionStructure* svt_aom_get_prediction_structure(PredictionStructureGroup* prediction_structure_group_ptr,
                                                      PredStructure pred_structure, uint32_t levels_of_hierarchy);

typedef enum { LAST = 0, LAST2 = 1, LAST3 = 2, GOLD = 3, BWD = 4, ALT2 = 5, ALT = 6 } REF_FRAME_MINUS1;

typedef struct Av1RpsNode {
#if UPDATE_DPB
    uint16_t refresh_frame_mask;
    // Slots are in priority order (lowest slot = most important reference)
    uint16_t ref_dpb_index[INTER_REFS_PER_FRAME];
#else
    uint8_t refresh_frame_mask;
    // Slots are in priority order (lowest slot = most important reference), NOT indexed by
    // REF_FRAME_MINUS1: 0=LAST, 1=BWD, 2=LAST2, 3=ALT2, 4=LAST3, 5=ALT, 6=GOLD
    uint8_t ref_dpb_index[7];
#endif
    // Same slot layout as ref_dpb_index above (decoder based ref poc array)
    uint64_t ref_poc_array[INTER_REFS_PER_FRAME];
    // View of each reference, same layout (0 with one view): reference i is (ref_poc_array[i], ref_view[i])
    uint8_t ref_view[INTER_REFS_PER_FRAME];
} Av1RpsNode;

// DPB slot info used by the implicit ref ranking
typedef struct ImplicitRefSlot {
    bool     valid;
    uint64_t decode_order; // a frame held in several slots is ranked once
    int32_t  disp_order;
    int32_t  base_q_idx;
} ImplicitRefSlot;

struct AV2Common;
void svt_av2_get_implicit_ref_frames(struct AV2Common* cm, const ImplicitRefSlot* slots);
bool svt_av2_implicit_ref_frame_map_allowed(const struct AV2Common* cm, FRAME_TYPE frame_type);

#ifdef __cplusplus
}
#endif
#endif // pred_structure_h
