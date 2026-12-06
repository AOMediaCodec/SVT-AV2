/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef multiview_h
#define multiview_h

#include <stdbool.h>
#include <stdint.h>

#include "svt_av2_enc.h"
#include "avm_compat/av2/common/av2_common_int.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Multi-view coding: the N views of a time instant are coded as the N embedded layers of one stream (view v is
 * mlayer v). View 0 is coded by the single-view machinery. Views > 0 are dependent pictures: they predict from the
 * lower views of the same time instant and from their own previously coded pictures, which are kept in a per-view
 * pool of DPB slots.
 *
 * MultiviewConfig holds the sequence-level state of a multi-view stream (num_views > 1): the configuration, the DPB
 * plan and the internal coding knobs. Every svt_av2_enc_set_parameter() call of a multi-view stream fills it:
 * set_param_based_on_input() ends with svt_multiview_init(), which clears it first, so values stored in scs->multiview
 * before that call are lost. A single-view stream leaves it empty and reads none of it. */
typedef struct MultiviewConfig {
    // Configuration
    uint8_t num_views; // number of views, 1 for a single view
    uint8_t view_types[SVT_AV2_MAX_NUM_VIEWS]; // view type of each view (layer configuration record)
    uint8_t view_ids[SVT_AV2_MAX_NUM_VIEWS]; // view identifier of each view with an explicit view type
    int8_t  dep_qindex_offset; // q-index offset of the views > 0 relative to view 0 of the same time instant

    // Sequence header and layer configuration record of a multi-view stream (not used with a single view)
    uint8_t                  profile; // seq_profile_idc
    uint8_t                  level; // seq_max_level_idx
    LayerConfigurationRecord lcr; // local layer configuration record, written before every sequence header

    // DPB plan. Slot masks have one bit per DPB slot.
    uint8_t  ref_frames; // number of DPB slots
    uint16_t base_slot_mask; // slots refreshed by the single-view reference structure of view 0
    // Slot storing the non-reference pictures (of view 0 and of the views below the last one) that the next view of the
    // same time instant predicts from, -1: none
    int8_t   scratch_slot;
    uint8_t  pool_first[SVT_AV2_MAX_NUM_VIEWS]; // first slot of the pool of each view > 0
    uint8_t  pool_size[SVT_AV2_MAX_NUM_VIEWS]; // number of slots in the pool of each view > 0 (0: no pool)
    uint16_t vis[SVT_AV2_MAX_NUM_VIEWS]; // slots each view may reference

    // Inter-view coding knobs
    uint8_t iv_me_dist; // picture distance assumed by motion estimation for inter-view (distance 0) references
    uint8_t max_iv_refs; // maximum number of inter-view references of a dependent picture (1 or 2)
    bool    dep_iv_first; // put the inter-view reference first in the reference list of a dependent picture
    // A dependent picture above the base layer keeps its inter-view references only when inter-view prediction beats
    // its nearest temporal references on at least this percentage of its 64x64 blocks (source pictures, open loop)
    uint8_t iv_min_share;
} MultiviewConfig;

struct SequenceControlSet;

/* Clears scs->multiview and fills it from the static configuration. The encoder calls it for multi-view streams only (a
 * single-view stream reads none of scs->multiview); with num_views == 1 it sets the single-view values. */
void svt_multiview_init(struct SequenceControlSet* scs);

/* Whether the pictures of view `view` can reference DPB slot `slot`: a picture references the slots of its view and of
 * the lower views only (scs->multiview.vis). */
bool svt_multiview_slot_visible(const struct SequenceControlSet* scs, uint8_t view, int slot);

/* seq_profile_idc of a stream of num_views views: the Annex A profile that allows num_views embedded layers. */
uint8_t svt_multiview_profile(uint8_t num_views);

/* Lowest AV2 level (seq_max_level_idx), at or above the single-view level of the summed sample rate, whose limits allow
 * num_views views of width x height at fps frames per second, every frame coded as one tile, with a DPB of ref_frames
 * frames, or SEQ_LEVEL_MAX (no limit) when no defined level does. The limits are those of tier 0: picture size and
 * dimensions, display and decode sample rates, frame header rate (num_views * fps), tile width and area, tile area
 * times frame header rate, and the DPB size with the frame a global IntraBC frame takes. The tile is counted in
 * superblocks of sb_size (0: not known yet, multiples of 8). */
uint8_t svt_multiview_select_level(uint32_t width, uint32_t height, double fps, uint8_t num_views, uint8_t ref_frames,
                                   uint32_t sb_size);

/* Fills the local layer configuration record of a stream of num_views views, with the profile and level of its
 * sequence header. */
void svt_multiview_fill_lcr(LayerConfigurationRecord* lcr, uint8_t num_views, const uint8_t* view_types,
                            const uint8_t* view_ids, uint8_t profile, uint8_t level);

/* Checks the configured level of a multi-view configuration: a level below the one svt_multiview_select_level() selects
 * for the views is an error. Call it once the SB size is set: the tile area is counted in superblocks. */
SvtErrorType svt_multiview_check_level(const struct SequenceControlSet* scs);

/* Checks that a multi-view configuration uses only what multi-view coding supports: 2 to 4 views coded in random access
 * with CQP or CRF, from 8- or 10-bit 4:2:0 input. Every other mode or feature (all-intra, low delay, more views, VBR,
 * CBR, capped CRF, 2-pass, RTC, forward key frames, switch frames and the switch frame modes that change the mini-GOP
 * structure, overlays, resize and reference scaling, variance AQ, film grain, lossless, q-index files, ROI maps, other
 * chroma formats, 12-bit) is an error, reported with its own message. Changes on the fly are rejected when they are
 * sent (svt_av2_enc_send_picture()). */
SvtErrorType svt_multiview_check_config(const struct SequenceControlSet* scs);

/* Name of an AV2 seq_level_idx, "max" for SEQ_LEVEL_MAX. */
const char* svt_multiview_level_name(uint8_t seq_level_idx);

/* DPB plan of a multi-view stream, over the 16 slots of the DPB. View 0 uses the slots its single-view reference
 * structure refreshes (the base slot set) and sees only those. A scratch slot stores the view-0 pictures that are not
 * references, so that the views > 0 can predict from them. The remaining slots form one contiguous pool per view > 0,
 * where the view stores its pictures. View v sees its pool, the scratch slot, the base slot set and the pools of the
 * lower views.
 *
 * Fills the DPB plan fields of multiview (ref_frames, base_slot_mask, scratch_slot, pool_first, pool_size, vis) for
 * num_views views coded with pred_structure, hierarchical_levels and the MRP referencing scheme. Returns true when the
 * pool of every view holds the pictures the view needs at the same time: hierarchical_levels hidden pictures waiting
 * for output plus one anchor picture in random access, one picture in low delay. With a single view it sets the
 * single-view plan (8 slots, all used and seen by view 0). */
bool svt_multiview_build_plan(MultiviewConfig* multiview, uint8_t num_views, PredStructure pred_structure,
                              uint8_t hierarchical_levels, uint8_t referencing_scheme);

/* Highest hierarchical_levels, at most the given one, whose DPB plan holds the pictures every view needs. */
uint8_t svt_multiview_cap_hierarchy(uint8_t num_views, PredStructure pred_structure, uint8_t hierarchical_levels,
                                    uint8_t referencing_scheme);

/* Hierarchy cap of a configuration whose referencing scheme is not set yet (set_mrp_ctrl() sets it from the preset,
 * after the hierarchy is chosen): the lower of the caps of the two schemes the MRP levels use, 0 and 1, so the plan
 * fits with either. The two caps differ only from 7 views on. */
uint8_t svt_multiview_config_hierarchy_cap(uint8_t num_views, PredStructure pred_structure,
                                           uint8_t hierarchical_levels);

/* Checks the hierarchical_levels of a multi-view configuration: above svt_multiview_config_hierarchy_cap() is an error.
 * (copy_api_from_app() lowers an automatic hierarchy to the cap.) */
SvtErrorType svt_multiview_check_hierarchy(const struct SequenceControlSet* scs);

/* Decoder-output model of the multi-view DPB: the encoder's copy of the DPB slots and of the output state the AV2
 * v1.0.0 decoder keeps for them (update_frame_buffers() and av2_output_frame_buffers() in av2/decoder/decoder.c).
 * Every picture is an implicit output picture: a hidden picture stays pending in its slot until the decoder outputs it.
 * The decoder outputs the pictures in the order of num_views * display time + view. Refreshing the slot of a pending
 * picture would make the decoder output it before the pictures that precede it, so the slots of pending pictures must
 * not be refreshed. */
typedef struct MultiviewDpbSlot {
    bool     valid; // the slot holds a picture
    bool     out_pending; // the picture has not been output yet
    uint8_t  view_id;
    uint8_t  temporal_layer;
    uint64_t picture_number; // display time
    uint64_t decode_order;
} MultiviewDpbSlot;

typedef struct MultiviewDpbModel {
    uint8_t          num_views;
    MultiviewDpbSlot slot[REF_FRAMES];
} MultiviewDpbModel;

// A picture applied to the decoder-output model
typedef struct MultiviewDpbPic {
    uint64_t picture_number; // display time
    uint64_t decode_order;
    uint8_t  view_id;
    uint8_t  temporal_layer;
    bool     key_frame; // key frame of view 0, the first frame of its temporal unit
    bool     show_frame; // output when decoded, otherwise output later (implicit output)
    uint16_t refresh_mask; // slots the picture refreshes
} MultiviewDpbPic;

/* Empties the decoder-output model of a stream of num_views views. */
void svt_multiview_dpb_init(MultiviewDpbModel* model, uint8_t num_views);

/* Applies a picture to the decoder-output model, in decode order, as the decoder updates its DPB after decoding it: a
 * key frame outputs every pending picture and empties the DPB, the picture is stored in the slots it refreshes (a key
 * frame in the first one only), and a shown picture outputs the pending pictures that precede it in output order,
 * then the pending pictures that follow it without a gap. Returns false when the picture breaks the output rules: it
 * refreshes the slot of a pending picture, or it is hidden and refreshes no slot. The caller asserts the result. */
bool svt_multiview_dpb_apply(MultiviewDpbModel* model, const MultiviewDpbPic* pic);

struct DpbEntry;

/* Whether the model holds the pictures the DPB array of picture decision (REF_FRAMES entries, see
 * svt_aom_update_dpb() in pd_process.c) holds: the same valid slots, and the same picture_number, view, decode_order
 * and temporal layer in each valid slot. Picture decision applies every picture to both, so the caller asserts that
 * they match. */
bool svt_multiview_dpb_matches(const MultiviewDpbModel* model, const struct DpbEntry* dpb);

/* Slot of the pool of view (> 0) that a dependent picture of the view refreshes, chosen from the slots that do not hold
 * a pending picture: an empty slot, else the oldest picture (in decode order) whose display time no slot of view 0
 * holds any more (no later picture references it), else the oldest picture other than the view's two newest temporal
 * layer 0 pictures and its newest temporal layer 1 picture, else the oldest of these. Returns -1 when every slot of the
 * pool holds a pending picture. */
int svt_multiview_alloc_slot(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view);

/* Storage of the dependent picture of view (> 0) of a time instant whose view-0 picture is a reference (base_is_ref)
 * or not. A dependent picture of a reference instant is a reference stored in the pool of its view
 * (svt_multiview_alloc_slot()). At a non-reference instant, a dependent picture followed by a higher view is stored in
 * the scratch slot, for inter-view prediction of the next view only, and the highest view is not stored. Returns the
 * slot the picture refreshes, -1 when it is not stored, and sets *is_ref (stored as a reference) and *iv_ref (stored
 * for inter-view prediction only). A hidden picture must be stored: the caller asserts a slot >= 0. */
int svt_multiview_dep_storage(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view,
                              bool base_is_ref, bool* is_ref, bool* iv_ref);

/* References of a dependent picture, in priority order. Every entry is set: the entries from count on repeat the first
 * reference, as set_ref_count() leaves the unused references of a view-0 picture, because svt_aom_finalize_rps() reads
 * all INTER_REFS_PER_FRAME of them. */
typedef struct MultiviewDepRefs {
    uint8_t  count;
    uint8_t  slot[INTER_REFS_PER_FRAME];
    uint8_t  view_id[INTER_REFS_PER_FRAME];
    uint64_t picture_number[INTER_REFS_PER_FRAME]; // display time
} MultiviewDepRefs;

/* Reference list of the dependent picture of view (> 0) at display time picture_number, from the decoder-output model
 * before the picture is coded, in priority order:
 * - the nearest lower view stored at the same time instant (normally view - 1), first, or second after the first
 *   temporal reference when multiview->dep_iv_first is 0. It is never left out: with room for one reference only, it is
 *   the reference;
 * - for each reference of the view-0 picture of the time instant, given by its display time in base_ref_time[] in
 *   priority order, the picture of the view at that time, when the pool of the view holds it;
 * - for views >= 2, view 0 of the time instant, after the first temporal reference (multiview->max_iv_refs >= 2).
 * Duplicates are removed and the list is capped at max_refs (at most INTER_REFS_PER_FRAME). Every reference is a
 * picture of the view or of a lower view at the same time instant. multiview->max_iv_refs must be at least 1.
 * Without inter_view, a picture that has a temporal reference gets temporal references only (the lower views are
 * kept when the view holds no picture at the reference times). */
void svt_multiview_build_dep_refs(const MultiviewDpbModel* model, const MultiviewConfig* multiview, uint8_t view,
                                  uint64_t picture_number, const uint64_t* base_ref_time, int base_ref_count,
                                  int max_refs, bool inter_view, MultiviewDepRefs* refs);

#ifdef __cplusplus
}
#endif
#endif // multiview_h
