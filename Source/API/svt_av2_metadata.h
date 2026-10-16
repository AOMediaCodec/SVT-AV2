/*
* Copyright (c) 2021, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef SVT_AV2_METADATA_H
#define SVT_AV2_METADATA_H

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

#include <stdio.h>
#include <string.h> //for 'memcpy'
#include "svt_av2.h"
#include "svt_av2_enc.h"

struct SvtBufferHeaderType;

typedef enum SvtAv2MetadataType {
    SVT_AV2_METADATA_TYPE_AOM_RESERVED_0 = 0,
    SVT_AV2_METADATA_TYPE_HDR_CLL        = 1,
    SVT_AV2_METADATA_TYPE_HDR_MDCV       = 2,
    SVT_AV2_METADATA_TYPE_SCALABILITY    = 3,
    SVT_AV2_METADATA_TYPE_ITUT_T35       = 4,
    SVT_AV2_METADATA_TYPE_TIMECODE       = 5,
    SVT_AV2_METADATA_TYPE_FRAME_SIZE     = 6,
} SvtAv2MetadataType;

/*!\brief Metadata payload. */
typedef struct SvtMetadata {
    uint32_t type; /**< Metadata type */
    uint8_t* payload; /**< Metadata payload data */
    size_t   sz; /**< Metadata payload size */
} SvtMetadataT;

/*!\brief Array of aom_metadata structs for an image. */
typedef struct SvtMetadataArray {
    size_t         sz; /* Number of metadata structs in the list */
    SvtMetadataT** metadata_array; /* Array of metadata structs */
} SvtMetadataArrayT;

/*!\brief Frame size struct in metadata. */
typedef struct SvtMetadataFrameSize {
    uint16_t width; /**< pixel width of frame */
    uint16_t height; /**< pixel height of frame */
    uint16_t disp_width; /**< display pixel width of frame */
    uint16_t disp_height; /**< display pixel height of frame */
    uint16_t stride; /**< pixel stride of frame */
    uint16_t subsampling_x; /**< subsampling of Cb/Cr in width */
    uint16_t subsampling_y; /**< subsampling of Cb/Cr in height */
} SvtMetadataFrameSizeT;

/*!\brief Allocate memory for SvtMetadataT struct.
 *
 * Allocates storage for the metadata payload, sets its type and copies the
 * payload data into the SvtMetadataT struct. A metadata payload buffer of size
 * sz is allocated and sz bytes are copied from data into the payload buffer.
 *
 * \param[in]    type         Metadata type
 * \param[in]    data         Metadata data pointer
 * \param[in]    sz           Metadata size
 *
 * \return Returns the newly allocated SvtMetadataT struct. If data is NULL,
 * sz is 0, or memory allocation fails, it returns NULL.
 */
SVT_API SvtMetadataT* svt_av2_metadata_alloc(const uint32_t type, const uint8_t* data, const size_t sz);

/*!\brief Free metadata struct.
 *
 * Free metadata struct and its buffer.
 *
 * \param[in]    ptr       Metadata struct pointer
 */
SVT_API void svt_av2_metadata_free(void* ptr);

/*!\brief Alloc memory for SvtMetadataArrayT struct.
 *
 * Allocate memory for SvtMetadataArrayT struct.
 * If sz is 0 the SvtMetadataArrayT struct's internal buffer list will be
 * NULL, but the SvtMetadataArrayT struct itself will still be allocated.
 * Returns a pointer to the allocated struct or NULL on failure.
 *
 * \param[in]    sz       Size of internal metadata list buffer
 */
SVT_API SvtMetadataArrayT* svt_av2_metadata_array_alloc(const size_t sz);

/*!\brief Free metadata array struct.
 *
 * Free metadata array struct and all metadata structs inside.
 *
 * \param[in]    arr       Metadata array struct pointer
 */
SVT_API void svt_av2_metadata_array_free(void* arr);

/*!\brief Add metadata to image.
 *
 * Adds metadata to SvtBufferHeaderType.
 * Function makes a copy of the provided data parameter.
 * Metadata insertion point is controlled by insert_flag.
 *
 * \param[in]    buffer       Buffer descriptor
 * \param[in]    type         Metadata type
 * \param[in]    data         Metadata contents
 * \param[in]    sz           Metadata contents size
 *
 * \return Returns 0 on success. If buffer or data is NULL, sz is 0, or memory
 * allocation fails, it returns -1.
 */
SVT_API int svt_av2_add_metadata(struct SvtBufferHeaderType* buffer, const uint32_t type, const uint8_t* data,
                                 const size_t sz);

/*!\brief Return metadata size.
 *
 * Returns the metadata size of the selected metadata given by type
 *
 * \param[in]    metadata       Metadata array struct pointer
 * \param[in]    type           Metadata type descriptor
 */
SVT_API size_t svt_av2_metadata_size(SvtMetadataArrayT* metadata, const SvtAv2MetadataType type);

/*!\brief Parse string into SvtAv2MasteringDisplayInfo struct.
 *
 * Splits a string in the format of "G(x,y)B(x,y)R(x,Y)WP(x,y)L(max,min)" into
 * a SvtAv2MasteringDisplayInfo struct.
 *
 * \param[in]    mdi           Pointer to SvtAv2MasteringDisplayInfo struct
 * \param[in]    md_str       String to parse
 *
 * \return Returns 1 on success. 0 on failure.
 */
SVT_API int svt_av2_parse_mastering_display(struct SvtAv2MasteringDisplayInfo* mdi, const char* md_str);

/*!\brief Parse string into SvtContentLightLevel struct.
 *
 * Splits a string in the format of "max_cll,max_fall" into
 * a SvtContentLightLevel struct.
 *
 * \param[in]    cll           Pointer to SvtContentLightLevel struct
 * \param[in]    cll_str       String to parse
 *
 * \return Returns 1 on success. 0 on failure.
 */
SVT_API int svt_av2_parse_content_light_level(struct SvtContentLightLevel* cll, const char* cll_str);

#ifdef __cplusplus
}
#endif // __cplusplus

#endif // SVT_AV2_METADATA_H
