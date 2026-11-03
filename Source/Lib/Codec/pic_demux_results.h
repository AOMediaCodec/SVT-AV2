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

#ifndef pic_demux_results_h
#define pic_demux_results_h

#include "sys_resource_manager.h"
#include "object.h"

/**************************************
 * Enums
 **************************************/
typedef enum PicType { SVT_PIC_INVALID = 0, SVT_PIC_INPUT = 1, SVT_PIC_REFERENCE = 2, SVT_PIC_FEEDBACK = 3 } PicType;

/**************************************
 * Picture Demux Results
 **************************************/
typedef struct PictureDemuxResults {
    Dctor   dctor;
    PicType picture_type;

    // Only valid for input pictures
    ObjectWrapper* pcs_wrapper;

    // Only valid for reference pictures
    ObjectWrapper*             ref_pic_wrapper;
    struct SequenceControlSet* scs;
    uint64_t                   picture_number;
    uint8_t                    view_id; // reference and feedback messages are for picture (picture_number, view_id)
    uint64_t                   decode_order;
} PictureDemuxResults;

typedef struct PictureResultInitData {
    int32_t junk;
} PictureResultInitData;

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_picture_results_creator(Ptr* object_dbl_ptr, Ptr object_init_data_ptr);
#endif //pic_demux_results_h
