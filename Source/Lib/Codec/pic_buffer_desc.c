/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at www.aomedia.org/license/patent.
*/

#include <stdlib.h>

#include "pic_buffer_desc.h"

static void svt_picture_buffer_desc_dctor(Ptr p) {
    PictureBufferDesc* obj = (PictureBufferDesc*)p;
    SVT_FREE_ALIGNED_ARRAY(obj->buffer_alloc);
    obj->buffer_alloc_sz  = 0;
    obj->y_buffer         = NULL;
    obj->u_buffer         = NULL;
    obj->v_buffer         = NULL;
    obj->y_buffer_bit_inc = NULL;
    obj->u_buffer_bit_inc = NULL;
    obj->v_buffer_bit_inc = NULL;
}

/*****************************************
 * svt_picture_buffer_desc_ctor
 *  Initializes the Buffer Descriptor's
 *  values that are fixed for the life of
 *  the descriptor.
 *****************************************/
SvtErrorType svt_picture_buffer_desc_ctor_noy8b(PictureBufferDesc* pic_buf, const Ptr object_init_data_ptr) {
    const PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;

    //for 10bit we force split mode + 2b-compressed
    uint32_t       bytes_per_pixel = 1;
    const uint16_t ss_x            = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    pic_buf->dctor = svt_picture_buffer_desc_dctor;

    // Set the Picture Buffer Static variables
    pic_buf->width        = pic_buf_init_data->max_width;
    pic_buf->height       = pic_buf_init_data->max_height;
    pic_buf->max_width    = pic_buf_init_data->max_width;
    pic_buf->max_height   = pic_buf_init_data->max_height;
    pic_buf->bit_depth    = pic_buf_init_data->bit_depth;
    pic_buf->color_format = pic_buf_init_data->color_format;
    pic_buf->y_stride     = pic_buf_init_data->max_width + (2 * pic_buf_init_data->border) /*left + right border*/;

    svt_aom_assert_err(pic_buf->y_stride % 8 == 0, "Luma Stride should be n*8 to accommodate 2b-compression flow \n");

    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;

    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);
    pic_buf->packed_flag = false;

    if (pic_buf_init_data->split_mode) {
        pic_buf->y_stride_bit_inc = pic_buf->y_stride;
        pic_buf->u_stride_bit_inc = pic_buf->u_stride;
        pic_buf->v_stride_bit_inc = pic_buf->v_stride;
    }
    pic_buf->buffer_enable_mask = pic_buf_init_data->buffer_enable_mask;

    pic_buf->y_buffer = NULL;
    // Get frame size to alloc
    uint32_t alloc_sz               = 0;
    uint32_t buffer_size[3]         = {0};
    uint32_t buffer_bit_inc_size[3] = {0};
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        //alloc_sz += buffer_size[0] = pic_buf->luma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[0] = pic_buf->luma_size * bytes_per_pixel / 4;
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        alloc_sz += buffer_size[1] = pic_buf->chroma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[1] = pic_buf->chroma_size * bytes_per_pixel / 4;
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        alloc_sz += buffer_size[2] = pic_buf->chroma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[2] = pic_buf->chroma_size * bytes_per_pixel / 4;
        }
    }

    // Allocate the Picture Buffers (luma & chroma)
    if (alloc_sz) {
        SVT_MALLOC_ALIGNED_ARRAY(pic_buf->buffer_alloc, alloc_sz);
    } else {
        pic_buf->buffer_alloc = NULL;
    }
    pic_buf->buffer_alloc_sz = alloc_sz;
    uint32_t assigned_space  = 0;
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        //pic_buf->y_buffer = pic_buf->buffer_alloc + pic_buf->border + (pic_buf->y_stride * pic_buf->border);
        //assigned_space += buffer_size[0];
        pic_buf->y_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->y_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                ((pic_buf->border + (pic_buf->y_stride_bit_inc * pic_buf->border)) / 4) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[0];
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        pic_buf->u_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->u_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[1];
        pic_buf->u_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->u_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                (((pic_buf->border >> ss_x) + (pic_buf->u_stride_bit_inc * (pic_buf->border >> ss_y))) / 4) *
                    bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[1];
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        pic_buf->v_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->v_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[2];
        pic_buf->v_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->v_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                (((pic_buf->border >> ss_x) + (pic_buf->v_stride_bit_inc * (pic_buf->border >> ss_y))) / 4) *
                    bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[2];
        }
    }
    assert(assigned_space == alloc_sz);

    return SVT_ErrorNone;
}

/*****************************************
 * svt_picture_buffer_desc_noy8b_update
 * update the parameters in PictureBufferDesc for changing the resolution
 * on the fly similar to svt_picture_buffer_desc_ctor_noy8b, but no allocation is done.
 *****************************************/
SvtErrorType svt_picture_buffer_desc_noy8b_update(PictureBufferDesc* pic_buf, const Ptr object_init_data_ptr) {
    const PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;

    const uint16_t ss_x = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    // Set the Picture Buffer Static variables
    pic_buf->width        = pic_buf_init_data->max_width;
    pic_buf->height       = pic_buf_init_data->max_height;
    pic_buf->max_width    = pic_buf_init_data->max_width;
    pic_buf->max_height   = pic_buf_init_data->max_height;
    pic_buf->bit_depth    = pic_buf_init_data->bit_depth;
    pic_buf->color_format = pic_buf_init_data->color_format;
    pic_buf->y_stride     = pic_buf_init_data->max_width + (2 * pic_buf_init_data->border) /*left + right border*/;

    svt_aom_assert_err(pic_buf->y_stride % 8 == 0, "Luma Stride should be n*8 to accommodate 2b-compression flow \n");

    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;

    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);
    pic_buf->packed_flag = false;

    if (pic_buf_init_data->split_mode == true) {
        pic_buf->y_stride_bit_inc = pic_buf->y_stride;
        pic_buf->u_stride_bit_inc = pic_buf->u_stride;
        pic_buf->v_stride_bit_inc = pic_buf->v_stride;
    }
    pic_buf->buffer_enable_mask = pic_buf_init_data->buffer_enable_mask;

    return SVT_ErrorNone;
}

/*
svt_picture_buffer_desc_update: update the parameters in PictureBufferDesc for changing the resolution on the fly
similar to svt_picture_buffer_desc_ctor, but no allocation is done.
*/
SvtErrorType svt_picture_buffer_desc_update(PictureBufferDesc* pic_buf, const Ptr object_init_data_ptr) {
    const PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;

    const uint16_t ss_x = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    // Set the Picture Buffer Static variables
    pic_buf->width      = pic_buf_init_data->max_width;
    pic_buf->height     = pic_buf_init_data->max_height;
    pic_buf->max_width  = pic_buf_init_data->max_width;
    pic_buf->max_height = pic_buf_init_data->max_height;
    pic_buf->y_stride   = pic_buf_init_data->max_width + (2 * pic_buf_init_data->border) /*left + right border*/;
    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;

    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);

    if (pic_buf_init_data->split_mode) {
        pic_buf->y_stride_bit_inc = pic_buf->y_stride;
        pic_buf->u_stride_bit_inc = pic_buf->u_stride;
        pic_buf->v_stride_bit_inc = pic_buf->v_stride;
    }

    return SVT_ErrorNone;
}

SvtErrorType svt_picture_buffer_desc_ctor(PictureBufferDesc* pic_buf, const Ptr object_init_data_ptr) {
    const PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;

    uint32_t       bytes_per_pixel = (pic_buf_init_data->bit_depth == SVT_EIGHT_BIT) ? 1
              : (pic_buf_init_data->bit_depth <= SVT_SIXTEEN_BIT)                    ? 2
                                                                                     : 4;
    const uint16_t ss_x            = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    pic_buf->dctor = svt_picture_buffer_desc_dctor;

    if (pic_buf_init_data->bit_depth > SVT_EIGHT_BIT && pic_buf_init_data->bit_depth <= SVT_SIXTEEN_BIT &&
        pic_buf_init_data->split_mode) {
        bytes_per_pixel = 1;
    }

    // Set the Picture Buffer Static variables
    pic_buf->width        = pic_buf_init_data->max_width;
    pic_buf->height       = pic_buf_init_data->max_height;
    pic_buf->max_width    = pic_buf_init_data->max_width;
    pic_buf->max_height   = pic_buf_init_data->max_height;
    pic_buf->bit_depth    = pic_buf_init_data->bit_depth;
    pic_buf->color_format = pic_buf_init_data->color_format;
    pic_buf->y_stride     = pic_buf_init_data->max_width + 2 * pic_buf_init_data->border /*left + right border*/;
    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;
    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);

    pic_buf->packed_flag = bytes_per_pixel > 1 ? true : false;

    if (pic_buf_init_data->split_mode) {
        pic_buf->y_stride_bit_inc = pic_buf->y_stride;
        pic_buf->u_stride_bit_inc = pic_buf->u_stride;
        pic_buf->v_stride_bit_inc = pic_buf->v_stride;
    }
    pic_buf->buffer_enable_mask = pic_buf_init_data->buffer_enable_mask;

    // Get frame size to alloc
    uint32_t alloc_sz               = 0;
    uint32_t buffer_size[3]         = {0};
    uint32_t buffer_bit_inc_size[3] = {0};
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        alloc_sz += buffer_size[0] = pic_buf->luma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[0] = pic_buf->luma_size * bytes_per_pixel;
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        alloc_sz += buffer_size[1] = pic_buf->chroma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[1] = pic_buf->chroma_size * bytes_per_pixel;
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        alloc_sz += buffer_size[2] = pic_buf->chroma_size * bytes_per_pixel;
        if (pic_buf_init_data->split_mode) {
            alloc_sz += buffer_bit_inc_size[2] = pic_buf->chroma_size * bytes_per_pixel;
        }
    }

    // Allocate the Picture Buffers (luma & chroma)
    if (alloc_sz) {
        SVT_MALLOC_ALIGNED_ARRAY(pic_buf->buffer_alloc, alloc_sz);
    } else {
        pic_buf->buffer_alloc = NULL;
    }
    pic_buf->buffer_alloc_sz = alloc_sz;
    uint32_t assigned_space  = 0;
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        pic_buf->y_buffer = pic_buf->buffer_alloc +
            (pic_buf->border + (pic_buf->y_stride * pic_buf->border)) * bytes_per_pixel;
        assigned_space += buffer_size[0];
        pic_buf->y_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->y_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                (pic_buf->border + (pic_buf->y_stride_bit_inc * pic_buf->border)) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[0];
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        pic_buf->u_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->u_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[1];
        pic_buf->u_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->u_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                ((pic_buf->border >> ss_x) + (pic_buf->u_stride_bit_inc * (pic_buf->border >> ss_y))) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[1];
        }
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        pic_buf->v_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->v_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[2];
        pic_buf->v_buffer_bit_inc = NULL;
        if (pic_buf_init_data->split_mode) {
            pic_buf->v_buffer_bit_inc = pic_buf->buffer_alloc + assigned_space +
                ((pic_buf->border >> ss_x) + (pic_buf->v_stride_bit_inc * (pic_buf->border >> ss_y))) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[2];
        }
    }
    assert(assigned_space == alloc_sz);

    return SVT_ErrorNone;
}

static size_t svt_pic_buf_desc_pool_init_desc(PictureBufferDesc* pic_buf, const PictureBufferDescInitData* init_data,
                                              uint8_t* base) {
    uint32_t bytes_per_pixel = init_data->bit_depth == SVT_EIGHT_BIT ? 1
        : init_data->bit_depth <= SVT_SIXTEEN_BIT                    ? 2
                                                                     : 4;
    if (init_data->bit_depth > SVT_EIGHT_BIT && init_data->bit_depth <= SVT_SIXTEEN_BIT && init_data->split_mode) {
        bytes_per_pixel = 1;
    }
    const uint16_t ss_x = init_data->color_format == SVT_YUV444 ? 0 : 1;
    const uint16_t ss_y = init_data->color_format == SVT_YUV444 || init_data->color_format == SVT_YUV422 ? 0 : 1;

    pic_buf->dctor              = NULL;
    pic_buf->width              = init_data->max_width;
    pic_buf->height             = init_data->max_height;
    pic_buf->max_width          = init_data->max_width;
    pic_buf->max_height         = init_data->max_height;
    pic_buf->bit_depth          = init_data->bit_depth;
    pic_buf->color_format       = init_data->color_format;
    pic_buf->y_stride           = init_data->max_width + 2 * init_data->border;
    pic_buf->u_stride           = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->v_stride           = pic_buf->u_stride;
    pic_buf->border             = init_data->border;
    pic_buf->luma_size          = pic_buf->y_stride * (init_data->max_height + 2 * init_data->border);
    pic_buf->chroma_size        = pic_buf->u_stride * ((init_data->max_height + ss_y + 2 * init_data->border) >> ss_y);
    pic_buf->packed_flag        = bytes_per_pixel > 1;
    pic_buf->buffer_enable_mask = init_data->buffer_enable_mask;
    if (init_data->split_mode) {
        pic_buf->y_stride_bit_inc = pic_buf->y_stride;
        pic_buf->u_stride_bit_inc = pic_buf->u_stride;
        pic_buf->v_stride_bit_inc = pic_buf->v_stride;
    }

    size_t buffer_size[3]         = {0};
    size_t buffer_bit_inc_size[3] = {0};
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        buffer_size[0] = (size_t)pic_buf->luma_size * bytes_per_pixel;
        if (init_data->split_mode) {
            buffer_bit_inc_size[0] = buffer_size[0];
        }
    }
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        buffer_size[1] = (size_t)pic_buf->chroma_size * bytes_per_pixel;
        if (init_data->split_mode) {
            buffer_bit_inc_size[1] = buffer_size[1];
        }
    }
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        buffer_size[2] = (size_t)pic_buf->chroma_size * bytes_per_pixel;
        if (init_data->split_mode) {
            buffer_bit_inc_size[2] = buffer_size[2];
        }
    }

    const size_t alloc_size = buffer_size[0] + buffer_size[1] + buffer_size[2] + buffer_bit_inc_size[0] +
        buffer_bit_inc_size[1] + buffer_bit_inc_size[2];
    pic_buf->buffer_alloc_sz = alloc_size;
    pic_buf->buffer_alloc    = base;
    if (!base) {
        return alloc_size;
    }

    size_t assigned_space = 0;
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        pic_buf->y_buffer = base + (pic_buf->border + pic_buf->y_stride * pic_buf->border) * bytes_per_pixel;
        assigned_space += buffer_size[0];
        if (init_data->split_mode) {
            pic_buf->y_buffer_bit_inc = base + assigned_space +
                (pic_buf->border + pic_buf->y_stride_bit_inc * pic_buf->border) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[0];
        }
    }
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        pic_buf->u_buffer = base + assigned_space +
            ((pic_buf->border >> ss_x) + pic_buf->u_stride * (pic_buf->border >> ss_y)) * bytes_per_pixel;
        assigned_space += buffer_size[1];
        if (init_data->split_mode) {
            pic_buf->u_buffer_bit_inc = base + assigned_space +
                ((pic_buf->border >> ss_x) + pic_buf->u_stride_bit_inc * (pic_buf->border >> ss_y)) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[1];
        }
    }
    if (init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        pic_buf->v_buffer = base + assigned_space +
            ((pic_buf->border >> ss_x) + pic_buf->v_stride * (pic_buf->border >> ss_y)) * bytes_per_pixel;
        assigned_space += buffer_size[2];
        if (init_data->split_mode) {
            pic_buf->v_buffer_bit_inc = base + assigned_space +
                ((pic_buf->border >> ss_x) + pic_buf->v_stride_bit_inc * (pic_buf->border >> ss_y)) * bytes_per_pixel;
            assigned_space += buffer_bit_inc_size[2];
        }
    }
    assert(assigned_space == alloc_size);
    return alloc_size;
}

static SvtErrorType svt_pic_buf_desc_pool_build(SvtPicBufDescPool* pool, const PictureBufferDescInitData* init_data,
                                                size_t init_stride, uint32_t count) {
    pool->backing = NULL;
    pool->descs   = NULL;
    pool->count   = 0;
    if (!count) {
        return SVT_ErrorNone;
    }

    SVT_CALLOC_ARRAY_NO_CHECK(pool->descs, count);
    if (!pool->descs) {
        return SVT_ErrorInsufficientResources;
    }

    size_t total_size = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PictureBufferDescInitData* desc_init = (const PictureBufferDescInitData*)((const uint8_t*)init_data +
                                                                                        (size_t)i * init_stride);
        const size_t                     size      = svt_pic_buf_desc_pool_init_desc(&pool->descs[i], desc_init, NULL);
        if (size > SIZE_MAX - (ALVALUE - 1)) {
            SVT_FREE_ARRAY(pool->descs);
            return SVT_ErrorInsufficientResources;
        }
        const size_t padded_size = (size + ALVALUE - 1) & ~(size_t)(ALVALUE - 1);
        if (padded_size > SIZE_MAX - total_size || total_size + padded_size > AOM_MAX_ALLOCABLE_MEMORY) {
            SVT_FREE_ARRAY(pool->descs);
            return SVT_ErrorInsufficientResources;
        }
        total_size += padded_size;
    }

    if (total_size) {
        pool->backing = svt_aom_memalign(ALVALUE, total_size);
        SVT_NO_THROW_ADD_MEM(pool->backing, total_size, SVT_N_PTR);
        if (!pool->backing) {
            SVT_FREE_ARRAY(pool->descs);
            return SVT_ErrorInsufficientResources;
        }
    }

    size_t offset = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PictureBufferDescInitData* desc_init = (const PictureBufferDescInitData*)((const uint8_t*)init_data +
                                                                                        (size_t)i * init_stride);
        const size_t                     size      = pool->descs[i].buffer_alloc_sz;
        svt_pic_buf_desc_pool_init_desc(&pool->descs[i], desc_init, size ? pool->backing + offset : NULL);
        offset += (size + ALVALUE - 1) & ~(size_t)(ALVALUE - 1);
    }
    assert(offset == total_size);
    pool->count = count;
    return SVT_ErrorNone;
}

SvtErrorType svt_aom_pic_buf_desc_pool_ctor(SvtPicBufDescPool* pool, const PictureBufferDescInitData* init_data,
                                            uint32_t count) {
    return svt_pic_buf_desc_pool_build(pool, init_data, 0, count);
}

SvtErrorType svt_aom_pic_buf_desc_pool_ctor_var(SvtPicBufDescPool* pool, const PictureBufferDescInitData* init_data_arr,
                                                uint32_t count) {
    return svt_pic_buf_desc_pool_build(pool, init_data_arr, sizeof(*init_data_arr), count);
}

void svt_aom_pic_buf_desc_pool_dctor(SvtPicBufDescPool* pool) {
    if (!pool) {
        return;
    }
    if (pool->backing) {
        SVT_REMOVE_MEM_ENTRY(pool->backing, SVT_N_PTR);
        svt_aom_free(pool->backing);
        pool->backing = NULL;
    }
    SVT_FREE_ARRAY(pool->descs);
    pool->count = 0;
}

static void svt_recon_picture_buffer_desc_dctor(Ptr p) {
    PictureBufferDesc* obj = (PictureBufferDesc*)p;
    SVT_FREE_ALIGNED_ARRAY(obj->buffer_alloc);
    obj->buffer_alloc_sz = 0;
    obj->y_buffer        = NULL;
    obj->u_buffer        = NULL;
    obj->v_buffer        = NULL;
}

/*****************************************
Update the parameters in pic_buf for changing the resolution on the fly
similar to svt_recon_picture_buffer_desc_ctor, but no allocation is done.
 *****************************************/
SvtErrorType svt_recon_picture_buffer_desc_update(PictureBufferDesc* pic_buf, Ptr object_init_data_ptr) {
    PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;
    const uint16_t             ss_x              = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t             ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    // Set the Picture Buffer Static variables
    pic_buf->width        = pic_buf_init_data->max_width;
    pic_buf->height       = pic_buf_init_data->max_height;
    pic_buf->max_width    = pic_buf_init_data->max_width;
    pic_buf->max_height   = pic_buf_init_data->max_height;
    pic_buf->bit_depth    = pic_buf_init_data->bit_depth;
    pic_buf->color_format = pic_buf_init_data->color_format;
    pic_buf->y_stride     = pic_buf_init_data->max_width + (2 * pic_buf_init_data->border) /*left + right borders*/;
    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;

    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);
    pic_buf->packed_flag = (pic_buf_init_data->bit_depth > SVT_EIGHT_BIT) ? true : false;

    pic_buf->buffer_enable_mask = pic_buf_init_data->buffer_enable_mask;

    return SVT_ErrorNone;
}

/*****************************************
 * svt_recon_picture_buffer_desc_ctor
 *  Initializes the Buffer Descriptor's
 *  values that are fixed for the life of
 *  the descriptor.
 *****************************************/
SvtErrorType svt_recon_picture_buffer_desc_ctor(PictureBufferDesc* pic_buf, Ptr object_init_data_ptr) {
    PictureBufferDescInitData* pic_buf_init_data = (PictureBufferDescInitData*)object_init_data_ptr;
    const uint16_t             ss_x              = (pic_buf_init_data->color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t             ss_y =
        ((pic_buf_init_data->color_format == SVT_YUV444 || pic_buf_init_data->color_format == SVT_YUV422) ? 0 : 1);

    uint32_t bytes_per_pixel = (pic_buf_init_data->bit_depth == SVT_EIGHT_BIT) ? 1 : 2;

    pic_buf->dctor = svt_recon_picture_buffer_desc_dctor;
    // Set the Picture Buffer Static variables
    pic_buf->width        = pic_buf_init_data->max_width;
    pic_buf->height       = pic_buf_init_data->max_height;
    pic_buf->max_width    = pic_buf_init_data->max_width;
    pic_buf->max_height   = pic_buf_init_data->max_height;
    pic_buf->bit_depth    = pic_buf_init_data->bit_depth;
    pic_buf->color_format = pic_buf_init_data->color_format;
    pic_buf->y_stride     = pic_buf_init_data->max_width + (2 * pic_buf_init_data->border) /*left + right border*/;
    pic_buf->u_stride = pic_buf->v_stride = (pic_buf->y_stride + ss_x) >> ss_x;
    pic_buf->border                       = pic_buf_init_data->border;

    pic_buf->luma_size   = pic_buf->y_stride * (pic_buf_init_data->max_height + (2 * pic_buf_init_data->border));
    pic_buf->chroma_size = pic_buf->u_stride *
        ((pic_buf_init_data->max_height + ss_y + (2 * pic_buf_init_data->border)) >> ss_y);
    pic_buf->packed_flag = (pic_buf_init_data->bit_depth > SVT_EIGHT_BIT) ? true : false;

    pic_buf->buffer_enable_mask = pic_buf_init_data->buffer_enable_mask;

    // Get frame size to alloc
    uint32_t alloc_sz       = 0;
    uint32_t buffer_size[3] = {0};
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        alloc_sz += buffer_size[0] = pic_buf->luma_size * bytes_per_pixel;
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        alloc_sz += buffer_size[1] = pic_buf->chroma_size * bytes_per_pixel;
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        alloc_sz += buffer_size[2] = pic_buf->chroma_size * bytes_per_pixel;
    }

    // Allocate the Picture Buffers (luma & chroma)
    SVT_CALLOC_ALIGNED_ARRAY(pic_buf->buffer_alloc, alloc_sz);
    pic_buf->buffer_alloc_sz = alloc_sz;
    uint32_t assigned_space  = 0;
    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Y_FLAG) {
        pic_buf->y_buffer = pic_buf->buffer_alloc +
            (pic_buf->border + (pic_buf->y_stride * pic_buf->border)) * bytes_per_pixel;
        assigned_space += buffer_size[0];
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cb_FLAG) {
        pic_buf->u_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->u_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[1];
    }

    if (pic_buf_init_data->buffer_enable_mask & PICTURE_BUFFER_DESC_Cr_FLAG) {
        pic_buf->v_buffer = pic_buf->buffer_alloc + assigned_space +
            ((pic_buf->border >> ss_x) + (pic_buf->v_stride * (pic_buf->border >> ss_y))) * bytes_per_pixel;
        assigned_space += buffer_size[2];
    }
    assert(assigned_space == alloc_sz);

    return SVT_ErrorNone;
}

void svt_aom_link_eb_to_aom_buffer_desc_8bit(PictureBufferDesc* picBuffDsc, Yv12BufferConfig* aomBuffDsc) {
    // Forces an 8 bit version
    // Note: Not all fields are connected. Add more connections as needed.
    {
        aomBuffDsc->y_buffer = picBuffDsc->y_buffer;
        aomBuffDsc->u_buffer = picBuffDsc->u_buffer;
        aomBuffDsc->v_buffer = picBuffDsc->v_buffer;

        aomBuffDsc->y_width  = picBuffDsc->width;
        aomBuffDsc->uv_width = picBuffDsc->width >> get_chroma_ssx(picBuffDsc->color_format);

        aomBuffDsc->y_height  = picBuffDsc->height;
        aomBuffDsc->uv_height = picBuffDsc->height >> get_chroma_ssy(picBuffDsc->color_format);

        aomBuffDsc->y_stride  = picBuffDsc->y_stride;
        aomBuffDsc->uv_stride = picBuffDsc->u_stride;

        aomBuffDsc->border = picBuffDsc->border;

        aomBuffDsc->subsampling_x = get_chroma_ssx(picBuffDsc->color_format);
        aomBuffDsc->subsampling_y = get_chroma_ssy(picBuffDsc->color_format);

        aomBuffDsc->y_crop_width   = aomBuffDsc->y_width;
        aomBuffDsc->uv_crop_width  = aomBuffDsc->uv_width;
        aomBuffDsc->y_crop_height  = aomBuffDsc->y_height;
        aomBuffDsc->uv_crop_height = aomBuffDsc->uv_height;

        aomBuffDsc->flags = 0;
    }
}

void svt_aom_link_eb_to_aom_buffer_desc(PictureBufferDesc* picBuffDsc, Yv12BufferConfig* aomBuffDsc, uint16_t pad_right,
                                        uint16_t pad_bottom, bool is_16bit) {
    (void)is_16bit;

    const int32_t ss_x = get_chroma_ssx(picBuffDsc->color_format);
    const int32_t ss_y = get_chroma_ssy(picBuffDsc->color_format);
    if (picBuffDsc->bit_depth == SVT_EIGHT_BIT) {
        aomBuffDsc->y_buffer = picBuffDsc->y_buffer;
        aomBuffDsc->u_buffer = picBuffDsc->u_buffer;
        aomBuffDsc->v_buffer = picBuffDsc->v_buffer;

        aomBuffDsc->y_width  = picBuffDsc->width;
        aomBuffDsc->uv_width = (picBuffDsc->width + ss_x) >> ss_x;

        aomBuffDsc->y_height  = picBuffDsc->height;
        aomBuffDsc->uv_height = (picBuffDsc->height + ss_y) >> ss_y;

        aomBuffDsc->y_stride  = picBuffDsc->y_stride;
        aomBuffDsc->uv_stride = picBuffDsc->u_stride;

        aomBuffDsc->border = picBuffDsc->border;

        aomBuffDsc->subsampling_x = ss_x;
        aomBuffDsc->subsampling_y = ss_y;

        aomBuffDsc->y_crop_width   = aomBuffDsc->y_width - pad_right;
        aomBuffDsc->uv_crop_width  = (aomBuffDsc->y_crop_width + ss_x) >> ss_x;
        aomBuffDsc->y_crop_height  = aomBuffDsc->y_height - pad_bottom;
        aomBuffDsc->uv_crop_height = (aomBuffDsc->y_crop_height + ss_y) >> ss_y;

        aomBuffDsc->widths[0]       = aomBuffDsc->y_width;
        aomBuffDsc->widths[1]       = aomBuffDsc->uv_width;
        aomBuffDsc->heights[0]      = aomBuffDsc->y_height;
        aomBuffDsc->heights[1]      = aomBuffDsc->uv_height;
        aomBuffDsc->crop_widths[0]  = aomBuffDsc->y_crop_width;
        aomBuffDsc->crop_widths[1]  = aomBuffDsc->uv_crop_width;
        aomBuffDsc->crop_heights[0] = aomBuffDsc->y_crop_height;
        aomBuffDsc->crop_heights[1] = aomBuffDsc->uv_crop_height;
        aomBuffDsc->strides[0]      = aomBuffDsc->y_stride;
        aomBuffDsc->strides[1]      = aomBuffDsc->uv_stride;
        aomBuffDsc->buffers[0]      = aomBuffDsc->y_buffer;
        aomBuffDsc->buffers[1]      = aomBuffDsc->u_buffer;
        aomBuffDsc->buffers[2]      = aomBuffDsc->v_buffer;

        aomBuffDsc->bit_depth     = 8;
        aomBuffDsc->render_width  = aomBuffDsc->y_crop_width;
        aomBuffDsc->render_height = aomBuffDsc->y_crop_height;
        aomBuffDsc->flags = 0;
    } else {
        /*
        Moving within a 16bit memory area: 2 possible mecanisms:

        1. to move from one location to another by an offset x, using 16bit pointers
           int32_t x;
           U16* Base16b;
           U16* NewAdd16b = Base16b + x
           int32_t data = NewAdd16b[0];

         2. to move from one location to another by an offset x, using 8bit pointers

            int32_t x;
            U16* Base16b;

            U16* baseAd8b = Base16b/2; //convert the base address into 8bit
            U16* newAd8b  = baseAd8b + x;

            then before reading the data, we need to convert the pointer back to 16b
            U16* NewAdd16b = newAd8b*2 ;
            int32_t data = NewAdd16b[0];

            NewAdd16b = Base16b + off
                      = Base16b_asInt + 2*off
                      =(Base16b_asInt/2 +off)*2
        */

        aomBuffDsc->y_buffer = CONVERT_TO_BYTEPTR(picBuffDsc->y_buffer);
        aomBuffDsc->u_buffer = CONVERT_TO_BYTEPTR(picBuffDsc->u_buffer);
        aomBuffDsc->v_buffer = CONVERT_TO_BYTEPTR(picBuffDsc->v_buffer);

        aomBuffDsc->y_width  = picBuffDsc->width;
        aomBuffDsc->uv_width = (picBuffDsc->width + ss_x) >> ss_x;

        aomBuffDsc->y_height  = picBuffDsc->height;
        aomBuffDsc->uv_height = (picBuffDsc->height + ss_y) >> ss_y;

        aomBuffDsc->y_stride  = picBuffDsc->y_stride;
        aomBuffDsc->uv_stride = picBuffDsc->u_stride;

        aomBuffDsc->border = picBuffDsc->border;

        aomBuffDsc->subsampling_x = ss_x;
        aomBuffDsc->subsampling_y = ss_y;

        aomBuffDsc->y_crop_width   = aomBuffDsc->y_width - pad_right;
        aomBuffDsc->uv_crop_width  = (aomBuffDsc->y_crop_width + ss_x) >> ss_x;
        aomBuffDsc->y_crop_height  = aomBuffDsc->y_height - pad_bottom;
        aomBuffDsc->uv_crop_height = (aomBuffDsc->y_crop_height + ss_y) >> ss_y;
        aomBuffDsc->widths[0]       = aomBuffDsc->y_width;
        aomBuffDsc->widths[1]       = aomBuffDsc->uv_width;
        aomBuffDsc->heights[0]      = aomBuffDsc->y_height;
        aomBuffDsc->heights[1]      = aomBuffDsc->uv_height;
        aomBuffDsc->crop_widths[0]  = aomBuffDsc->y_crop_width;
        aomBuffDsc->crop_widths[1]  = aomBuffDsc->uv_crop_width;
        aomBuffDsc->crop_heights[0] = aomBuffDsc->y_crop_height;
        aomBuffDsc->crop_heights[1] = aomBuffDsc->uv_crop_height;
        aomBuffDsc->strides[0]      = aomBuffDsc->y_stride;
        aomBuffDsc->strides[1]      = aomBuffDsc->uv_stride;
        aomBuffDsc->buffers[0]      = aomBuffDsc->y_buffer;
        aomBuffDsc->buffers[1]      = aomBuffDsc->u_buffer;
        aomBuffDsc->buffers[2]      = aomBuffDsc->v_buffer;
        aomBuffDsc->bit_depth       = picBuffDsc->bit_depth;
        aomBuffDsc->render_width    = aomBuffDsc->y_crop_width;
        aomBuffDsc->render_height   = aomBuffDsc->y_crop_height;
        aomBuffDsc->flags          = YV12_FLAG_HIGHBITDEPTH;
    }
}

/*
point the AVM/AV2 YV12_BUFFER_CONFIG (avm_ref_buf.buf) at the already-padded 16-bit pixel data in ref_buf (svt-style).

Pass bit_depth separately because the SVT buffers have the bitdepth at which the buffers are allocated
while libavm expects the bitdepth of the actual picture (and always packs the data as 16bit).
*/
void svt_av2_link_svt_to_avm_buffers(PictureBufferDesc* ref_buf, YV12_BUFFER_CONFIG* avm_buf, uint32_t bit_depth) {
    const int ss_x = (ref_buf->color_format == SVT_YUV444) ? 0 : 1;
    const int ss_y = (ref_buf->color_format >= SVT_YUV422) ? 0 : 1;

    // ref_buf's y/u/v_buffer already point past the border to sample (0,0); negative indexing
    // (used for sub-pel filter taps and mv-driven border reads) accesses the padding.
    avm_buf->y_buffer = (uint16_t*)ref_buf->y_buffer;
    avm_buf->u_buffer = (uint16_t*)ref_buf->u_buffer;
    avm_buf->v_buffer = (uint16_t*)ref_buf->v_buffer;

    avm_buf->y_stride  = ref_buf->y_stride;
    avm_buf->uv_stride = ref_buf->u_stride;

    avm_buf->y_width   = ref_buf->width;
    avm_buf->uv_width  = (ref_buf->width + ss_x) >> ss_x;
    avm_buf->y_height  = ref_buf->height;
    avm_buf->uv_height = (ref_buf->height + ss_y) >> ss_y;

    avm_buf->y_crop_width   = avm_buf->y_width;
    avm_buf->uv_crop_width  = avm_buf->uv_width;
    avm_buf->y_crop_height  = avm_buf->y_height;
    avm_buf->uv_crop_height = avm_buf->uv_height;

    avm_buf->render_width  = avm_buf->y_crop_width;
    avm_buf->render_height = avm_buf->y_crop_height;

    avm_buf->border        = ref_buf->border;
    avm_buf->subsampling_x = ss_x;
    avm_buf->subsampling_y = ss_y;

    // Pass bit_depth separately because the SVT buffers have the bitdepth at which the buffers are allocated
    // while libavm expects the bitdepth of the actual picture (and always packs the data as 16bit).
    avm_buf->bit_depth  = bit_depth;
    avm_buf->monochrome = (ref_buf->color_format == SVT_YUV400);
    avm_buf->flags      = 0;
}

#define yv12_align_addr(addr, align) (void*)(((size_t)(addr) + ((align) - 1)) & (size_t)-(align))

int32_t svt_aom_realloc_frame_buffer(Yv12BufferConfig* ybf, int32_t width, int32_t height, int32_t ss_x, int32_t ss_y,
                                     int32_t use_highbitdepth, int32_t border, int32_t byte_alignment,
                                     AomCodecFrameBuffer* fb, AomGetFrameBufferCbFn cb, void* cb_priv) {
    if (ybf) {
        const int32_t  aom_byte_align = (byte_alignment == 0) ? 1 : byte_alignment;
        const int32_t  aligned_width  = (width + 7) & ~7;
        const int32_t  aligned_height = (height + 7) & ~7;
        const int32_t  y_stride       = ((aligned_width + 2 * border) + 31) & ~31;
        const uint64_t yplane_size    = (aligned_height + 2 * border) * (uint64_t)y_stride + byte_alignment;
        const int32_t  uv_width       = aligned_width >> ss_x;
        const int32_t  uv_height      = aligned_height >> ss_y;
        const int32_t  uv_stride      = y_stride >> ss_x;
        const int32_t  uv_border_w    = border >> ss_x;
        const int32_t  uv_border_h    = border >> ss_y;
        const uint64_t uvplane_size   = (uv_height + 2 * uv_border_h) * (uint64_t)uv_stride + byte_alignment;

        const uint64_t frame_size = (1 + use_highbitdepth) * (yplane_size + 2 * uvplane_size);

        uint8_t* buf = NULL;

        if (cb != NULL) {
            const int32_t  align_addr_extra_size = 31;
            const uint64_t external_frame_size   = frame_size + align_addr_extra_size;

            assert(fb != NULL);

            if (external_frame_size != (size_t)external_frame_size) {
                return -1;
            }

            // Allocation to hold larger frame, or first allocation.
            if (cb(cb_priv, (size_t)external_frame_size, fb) < 0) {
                return -1;
            }

            if (fb->data == NULL || fb->size < external_frame_size) {
                return -1;
            }

            ybf->buffer_alloc = (uint8_t*)yv12_align_addr(fb->data, 32);

#if defined(__has_feature)
#if __has_feature(memory_sanitizer)
            // This memset is needed for fixing the issue of using uninitialized
            // value in msan test. It will cause a perf loss, so only do this for
            // msan test.
            memset(ybf->buffer_alloc, 0, (int32_t)frame_size);
#endif
#endif
        } else if (frame_size > (size_t)ybf->buffer_alloc_sz) {
            // Allocation to hold larger frame, or first allocation.
            if (ybf->buffer_alloc_sz > 0) {
                SVT_FREE_ARRAY(ybf->buffer_alloc);
            }
            if (frame_size != (size_t)frame_size) {
                return -1;
            }
            SVT_MALLOC_ARRAY(ybf->buffer_alloc, frame_size);

            if (!ybf->buffer_alloc) {
                return -1;
            }

            ybf->buffer_alloc_sz = (size_t)frame_size;

            // This memset is needed for fixing valgrind error from C loop filter
            // due to access uninitialized memory in frame border. It could be
            // removed if border is totally removed.
            memset(ybf->buffer_alloc, 0, ybf->buffer_alloc_sz);
        }

        /* Only support allocating buffers that have a border that's a multiple
        * of 32. The border restriction is required to get 16-byte alignment of
        * the start of the chroma rows without introducing an arbitrary gap
        * between planes, which would break the semantics of things like
        * aom_img_set_rect(). */
        if (border & 0x1f) {
            return -3;
        }

        ybf->y_crop_width  = width;
        ybf->y_crop_height = height;
        ybf->y_width       = aligned_width;
        ybf->y_height      = aligned_height;
        ybf->y_stride      = y_stride;

        ybf->uv_crop_width  = (width + ss_x) >> ss_x;
        ybf->uv_crop_height = (height + ss_y) >> ss_y;
        ybf->uv_width       = uv_width;
        ybf->uv_height      = uv_height;
        ybf->uv_stride      = uv_stride;

        ybf->border        = border;
        ybf->frame_size    = (size_t)frame_size;
        ybf->subsampling_x = ss_x;
        ybf->subsampling_y = ss_y;

        buf = ybf->buffer_alloc;
        if (use_highbitdepth) {
            // Store uint16 addresses when using 16bit framebuffers
            buf        = CONVERT_TO_BYTEPTR(ybf->buffer_alloc);
            ybf->flags = YV12_FLAG_HIGHBITDEPTH;
        } else {
            ybf->flags = 0;
        }
        ybf->y_buffer = (uint8_t*)yv12_align_addr(buf + (border * y_stride) + border, aom_byte_align);
        ybf->u_buffer = (uint8_t*)yv12_align_addr(buf + yplane_size + (uv_border_h * uv_stride) + uv_border_w,
                                                  aom_byte_align);
        ybf->v_buffer = (uint8_t*)yv12_align_addr(
            buf + yplane_size + uvplane_size + (uv_border_h * uv_stride) + uv_border_w, aom_byte_align);

        ybf->use_external_refernce_buffers = 0;

        ybf->corrupted = 0; /* assume not corrupted by errors */
        return 0;
    }
    return -2;
}
