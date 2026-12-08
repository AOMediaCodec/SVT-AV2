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

#ifndef reference_object_h
#define reference_object_h

#include "definitions.h"
#include "object.h"
#include "coding_unit.h"
#include "sequence_control_set.h"

typedef struct ReferenceObject {
    Dctor              dctor;
    PictureBufferDesc* reference_picture;
    PictureBufferDesc* reference_picture16b; // 16-bit (uint16_t per sample) copy, used by AVM inter pred
    PictureBufferDesc* downscaled_reference_picture[NUM_RESIZE_SCALES + 1];
    // 10-bit encodes: 16-bit copies of the downscaled reference pictures, for the 16-bit motion searches
    PictureBufferDesc* downscaled_reference_picture16b[NUM_RESIZE_SCALES + 1];

    uint64_t downscaled_picture_number[NUM_RESIZE_SCALES + 1]; // save the picture_number for each denom
    uint32_t downscaled_users[NUM_RESIZE_SCALES + 1]; // the frames that use each downscaled picture

    Handle   resize_mutex[NUM_RESIZE_SCALES + 1];
    uint64_t ref_poc;
    uint8_t            view_id; // the reference picture is (ref_poc, view_id)
    uint16_t base_q_idx;
    SliceType          slice_type;
    uint8_t            intra_coded_area; //percentage of intra coded area 0-100%
    uint16_t           warp_usage;
    uint8_t            skip_coded_area;
    uint8_t            hp_coded_area;
    uint8_t            is_mfmv_used;
    uint8_t            tmp_layer_idx;
    uint64_t           bawp_gop_id;
    double             bawp_gop_usage[2];
    bool               is_scene_change;
    uint16_t           pic_avg_variance;
    AomFilmGrain       film_grain_params; //Film grain parameters for a reference frame
    RefCntBuffer       avm_ref_buf;
    FRAME_CONTEXT      frame_context;
    MV_REF*            mvs;
    FrameType          frame_type;
    uint32_t           order_hint;
    int                ref_order_hint[INTER_REFS_PER_FRAME];
    double             r0;
    uint32_t           ref_cdef_strengths_num;
    uint8_t            ref_cdef_strengths[2][TOTAL_STRENGTHS];
    uint8_t*           sb_intra;
    uint32_t*          sb_me_64x64_dist;
    uint32_t*          sb_me_8x8_cost_var;
    uint16_t*          sb_min_sq_size;
    uint16_t*          sb_max_sq_size;
    int32_t            mi_cols;
    int32_t            mi_rows;
} ReferenceObject;

typedef struct ReferenceObjectDescInitData {
    PictureBufferDescInitData reference_picture_desc_init_data;
    int8_t                    hbd_md;
    SvtAv2EncConfiguration*   static_config;
} ReferenceObjectDescInitData;

typedef struct PaReferenceObject {
    Dctor              dctor;
    PictureBufferDesc* input_padded_pic;
    PictureBufferDesc* tpl_source_picture; // 16-bit luma source for TPL; high bit depth only
    PictureBufferDesc* quarter_downsampled_picture_ptr;
    PictureBufferDesc* sixteenth_downsampled_picture_ptr;
    // downscaled reference pointers
    // indexed by [resize scale]
    PictureBufferDesc* downscaled_input_padded_picture_ptr[NUM_RESIZE_SCALES + 1];
    PictureBufferDesc* downscaled_quarter_downsampled_picture_ptr[NUM_RESIZE_SCALES + 1];
    PictureBufferDesc* downscaled_sixteenth_downsampled_picture_ptr[NUM_RESIZE_SCALES + 1];

    uint64_t downscaled_picture_number[NUM_RESIZE_SCALES + 1]; // save the picture_number for each denom
    uint32_t downscaled_users[NUM_RESIZE_SCALES + 1]; // the frames that use each downscaled picture
    Handle   resize_mutex[NUM_RESIZE_SCALES + 1];
    uint64_t picture_number;
    uint8_t  view_id; // the picture is (picture_number, view_id)
    uint64_t avg_luma;
    uint8_t  dummy_obj;
} PaReferenceObject;

typedef struct PaReferenceObjectDescInitData {
    PictureBufferDescInitData reference_picture_desc_init_data;
    PictureBufferDescInitData quarter_picture_desc_init_data;
    PictureBufferDescInitData sixteenth_picture_desc_init_data;
    PictureBufferDescInitData tpl_source_desc_init_data;
    SvtAv2EncConfiguration*   static_config;
} PaReferenceObjectDescInitData;

typedef struct TplReferenceObject {
    Dctor              dctor;
    PictureBufferDesc* ref_picture_ptr;
} TplReferenceObject;

typedef struct TplReferenceObjectDescInitData {
    PictureBufferDescInitData reference_picture_desc_init_data;
} TplReferenceObjectDescInitData;

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
uint16_t     svt_aom_get_ref_border(uint16_t sb_size, bool resize);
SvtErrorType svt_reference_object_reset(ReferenceObject* obj, SequenceControlSet* scs, uint16_t width, uint16_t height);

SvtErrorType svt_pa_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
void         svt_pa_reference_object_reset(PaReferenceObject* obj);
SvtErrorType svt_tpl_reference_object_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
void         svt_aom_release_pa_reference_objects(SequenceControlSet* scs, PictureParentControlSet* pcs);
SvtErrorType svt_pa_reference_param_update(PaReferenceObject* pa_ref_obj_, SequenceControlSet* scs);
SvtErrorType svt_tpl_reference_param_update(TplReferenceObject* tpl_ref_obj, SequenceControlSet* scs);
SvtErrorType svt_reference_param_update(ReferenceObject* ref_object, SequenceControlSet* scs);
void         svt_av2_link_ref_frame_pixel_buffers(ReferenceObject* ref_obj, uint32_t bit_depth);

#endif //reference_object_h
