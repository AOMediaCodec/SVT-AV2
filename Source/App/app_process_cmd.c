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

/***************************************
 * Includes
 ***************************************/
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <limits.h>
#include "app_context.h"
#include "app_config.h"
#include "svt_av2_error_codes.h"
#include "app_input_y4m.h"
#include "svt_time.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <sys/mman.h>
#endif

#include "app_output_ivf.h"

/***************************************
 * Macros
 ***************************************/
#define CLIP3(min_val, max_val, a) (((a) < (min_val)) ? (min_val) : (((a) > (max_val)) ? (max_val) : (a)))
#define YUV4MPEG2_IND_SIZE 9
extern volatile int32_t keep_running;

/***************************************
* Process Error Log
***************************************/
void log_error_output(FILE* error_log_file, uint32_t error_code) {
    switch (error_code) {
        // EB_ENC_AMVP_ERRORS:

    case SVT_ENC_CL_ERROR2:
        fprintf(error_log_file, "Error: Unknown coding mode!\n");
        break;

    case SVT_ENC_EC_ERROR2:
        fprintf(error_log_file, "Error: copy_payload: output buffer too small!\n");
        break;

    case SVT_ENC_EC_ERROR29:
        fprintf(error_log_file, "Error: No more than 6 SAO types\n");
        break;

        // EB_ENC_ERRORS:
    case SVT_ENC_ROB_OF_ERROR:
        fprintf(error_log_file, "Error: Recon Output Buffer Overflow!\n");
        break;

    case SVT_ENC_RC_ERROR2:
        fprintf(error_log_file, "Error: RateControlProcess: No RC interval found!\n");
        break;

        // SVT_ENC_PM_ERRORS:
    case SVT_ENC_PM_ERROR10:
        fprintf(error_log_file, "Error: svt_aom_picture_manager_kernel: ref_entry should never be null!\n");
        break;

    case SVT_ENC_PM_ERROR4:
        fprintf(error_log_file, "Error: PictureManagerProcess: Empty input queue!\n");
        break;

    case SVT_ENC_PM_ERROR5:
        fprintf(error_log_file, "Error: PictureManagerProcess: Empty reference queue!\n");
        break;

    case SVT_ENC_PM_ERROR6:
        fprintf(error_log_file,
                "Error: PictureManagerProcess: The capped elaspedNonIdrCount must be larger than "
                "the maximum supported delta ref poc!\n");
        break;

    case SVT_ENC_PM_ERROR7:
        fprintf(error_log_file, "Error: PictureManagerProcess: Reference Picture Queue Full!\n");
        break;

    case SVT_ENC_PM_ERROR8:
        fprintf(error_log_file,
                "Error: PictureManagerProcess: No reference match found - this will lead to a "
                "memory leak!\n");
        break;

    case SVT_ENC_PM_ERROR9:
        fprintf(error_log_file, "Error: PictureManagerProcess: Unknown picture type!\n");

        break;
        // picture decision Errors
    case SVT_ENC_PD_ERROR8:
        fprintf(error_log_file, "Error: PictureDecisionProcess: Picture Decision Reorder Queue overflow\n");
        break;

    default:
        fprintf(error_log_file, "Error: Others!\n");
        break;
    }

    return;
}

// Reads the picture of view `view` of the next time instant (view 0 with a single view)
static void (*read_input)(Config* app_cfg, uint32_t view, uint8_t is_16bit, SvtBufferHeaderType* header_ptr);

/* returns a RAM address from a memory mapped file  */
static void* svt_mmap(MemMapFile* h, size_t offset, size_t size) {
    if (offset + size > h->file_size) {
        return NULL;
    }

    // align our mapping to the page size
    const size_t align = offset & h->align_mask;
    offset -= align;
    size += align;
#ifdef _WIN32
    // split offset into high and low 32 bits
    const DWORD offset_high = (DWORD)(offset >> 32);
    const DWORD offset_low  = (DWORD)(offset & 0xFFFFFFFF);
    uint8_t*    base        = MapViewOfFile(h->map_handle, FILE_MAP_READ, offset_high, offset_low, size);
    if (base) {
        return base + align;
    }
#else
    uint8_t* base = mmap(NULL, size, PROT_READ, MAP_PRIVATE, h->fd, offset);
    if (base != MAP_FAILED) {
        return base + align;
    }
#endif
    return NULL;
}

/* release  memory mapped file  */
static void svt_munmap(MemMapFile* h, void* addr, int64_t size) {
    void* base = (void*)((intptr_t)addr & ~h->align_mask);
#ifdef _WIN32
    (void)size;
    UnmapViewOfFile(base);
#else
    munmap(base, size + (intptr_t)addr - (intptr_t)base);
#endif
}

/* release  memory mapped file  */
static void release_memory_mapped_file(Config* app_cfg, uint8_t is_16bit, SvtBufferHeaderType* header_ptr) {
    const uint32_t input_padded_width  = app_cfg->input_padded_width;
    const uint32_t input_padded_height = app_cfg->input_padded_height;
    uint64_t       luma_read_size      = (uint64_t)input_padded_width * input_padded_height << is_16bit;
    const uint8_t  color_format        = app_cfg->config.encoder_color_format;
    SvtIOFormat*   input_ptr           = (SvtIOFormat*)header_ptr->p_buffer;
    svt_munmap(&app_cfg->mmap, input_ptr->luma, luma_read_size);
    svt_munmap(&app_cfg->mmap, input_ptr->cb, luma_read_size >> (3 - color_format));
    svt_munmap(&app_cfg->mmap, input_ptr->cr, luma_read_size >> (3 - color_format));
}

/**
 * Reads and extracts one qp from the qp_file
 * @param qp_file file to read a value from
 * @param qp_read_from_file boolean value to check if a value was read
 * @return long value of qp. LONG_MIN is returned if eof or eol is reached without reading anything.
 * A 0 may also be returned if a line starting with '#' or '/' is found
 */
static long get_next_qp_from_qp_file(FILE* const qp_file, int* const qp_read_from_file) {
    long qp = 0;
    char line[512], *pos = line, *end = NULL;
    // Read single line until \n
    if (!fgets(line, 512, qp_file)) {
        // eof
        return LONG_MIN;
    }
    // Clear out beginning spaces
    while (isspace(*pos)) {
        ++pos;
    }
    if (!*pos) {
        // eol
        return LONG_MIN;
    }
    switch (*pos) {
    case '#':
    case '/':
        return 0;
    }
    qp = strtol(pos, &end, 0);
    if (end != pos) {
        *qp_read_from_file = 1;
    }
    return qp;
}

static int32_t send_qp_on_the_fly(FILE* const qp_file, bool* use_qp_file) {
    long tmp_qp            = 0;
    int  qp_read_from_file = 0;

    while (!qp_read_from_file) {
        tmp_qp = get_next_qp_from_qp_file(qp_file, &qp_read_from_file);
        if (tmp_qp == LONG_MIN) {
            *use_qp_file = false;
            fprintf(stderr, "\nWarning: QP File did not contain any valid QPs");
            return 0;
        }
    }

    return (int32_t)CLIP3((long)INT32_MIN, (long)INT32_MAX, tmp_qp);
}

static void injector(uint64_t processed_frame_count, uint32_t injector_frame_rate) {
    static uint64_t start_times_seconds;
    static uint64_t start_timesu_seconds;
    static int      first_time = 0;

    if (first_time == 0) {
        first_time = 1;
        app_svt_av2_get_time(&start_times_seconds, &start_timesu_seconds);
    } else {
        uint64_t current_times_seconds, current_timesu_seconds;
        app_svt_av2_get_time(&current_times_seconds, &current_timesu_seconds);
        const double elapsed_time = app_svt_av2_compute_overall_elapsed_time(
            start_times_seconds, start_timesu_seconds, current_times_seconds, current_timesu_seconds);
        const int    buffer_frames     = 0; // How far ahead of time should we let it get
        const double injector_interval = (double)(1 << 16) / injector_frame_rate; // 1.0 / injector frame rate (in this
        // case, 1.0/encodRate)
        const double predicted_time  = (processed_frame_count - buffer_frames) * injector_interval;
        const int    milli_sec_ahead = (int)(1000 * (predicted_time - elapsed_time));
        if (milli_sec_ahead > 0) {
            app_svt_av2_sleep(milli_sec_ahead);
        }
    }
}

static bool is_forced_keyframe(const Config* app_cfg, uint64_t pts) {
    if (app_cfg->forced_keyframes.frames) {
        for (size_t i = 0; i < app_cfg->forced_keyframes.count; ++i) {
            if (app_cfg->forced_keyframes.frames[i] == pts) {
                return true;
            }
            if (app_cfg->forced_keyframes.frames[i] > pts) {
                break;
            }
        }
    }
    return false;
}

// The input file of view `view`: its own input file, or input_files[0] when it holds all the views interleaved
static FILE* get_view_input_file(const Config* app_cfg, uint32_t view) {
    return app_cfg->input_files[app_cfg->multiview_interleaved_input ? 0 : view];
}

// Restarts reading the input file(s) at the first frame
static void rewind_input_files(Config* app_cfg) {
    if (app_cfg->mmap.enable) {
        app_cfg->mmap.cur_offset    = app_cfg->mmap.y4m_seq_hdr;
        app_cfg->mmap.file_frame_it = 0;
        return;
    }
    for (uint32_t input = 0; input < svt_get_num_input_files(app_cfg); ++input) {
        fseek(app_cfg->input_files[input], 0, SEEK_SET);
        if (app_cfg->y4m_input) {
            read_and_skip_y4m_header(app_cfg->input_files[input]);
        }
    }
}

// Reads the pictures of the next time instant, view v into input_buffer_pool[v] (one picture with a single view).
// Returns whether every view was read: only complete time instants are sent.
static bool read_time_instant(Config* app_cfg, uint8_t is_16bit) {
    // With several views, all the input files are rewound after the last time instant of the shortest one, so that the
    // views stay aligned. With a single view, the input file is rewound by the reader when it reaches the end of the
    // file.
    if (app_cfg->config.num_views > 1 && app_cfg->input_frame_count > 0 && app_cfg->time_instants_read > 0 &&
        app_cfg->time_instants_read % (uint64_t)app_cfg->input_frame_count == 0) {
        rewind_input_files(app_cfg);
    }
    bool complete = true;
    for (uint32_t view = 0; view < app_cfg->config.num_views; ++view) {
        SvtBufferHeaderType* header_ptr = &app_cfg->input_buffer_pool[view];
        read_input(app_cfg, view, is_16bit, header_ptr);
        if (header_ptr->n_filled_len) {
            app_cfg->mmap.file_frame_it++;
        } else {
            complete = false;
        }
    }
    if (complete) {
        app_cfg->time_instants_read++;
    }
    return complete;
}

// Releases the pictures that read_time_instant() read from a memory-mapped input file
static void release_time_instant(Config* app_cfg, uint8_t is_16bit) {
    for (uint32_t view = 0; view < app_cfg->config.num_views; ++view) {
        SvtBufferHeaderType* header_ptr = &app_cfg->input_buffer_pool[view];
        if (app_cfg->mmap.enable && header_ptr->n_filled_len) {
            release_memory_mapped_file(app_cfg, is_16bit, header_ptr);
        }
    }
}

bool process_skip(Config* app_cfg) {
    const bool is_16bit = app_cfg->config.encoder_bit_depth > 8;
    for (int64_t i = 0; i < app_cfg->frames_to_be_skipped; i++) {
        const bool complete = read_time_instant(app_cfg, is_16bit);
        release_time_instant(app_cfg, is_16bit);
        if (!complete) {
            return false;
        }
    }
    app_cfg->need_to_skip = false;
    return true;
}
#if FTR_RATE_ON_FLY_SAMPLE
// test_update_rate_info: sample test case for updating the rate info on the fly
static SvtErrorType test_update_rate_info(uint64_t pic_num, SvtBufferHeaderType* header_ptr) {
    SvtAv2RateInfo* data;
    int             interval = 180;
    if (pic_num == 0) {
        return SVT_ErrorNone;
    } else if (pic_num % (5 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->target_bit_rate = 2000;
    } else if (pic_num % (4 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->target_bit_rate = 300;
    } else if (pic_num % (3 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->target_bit_rate = 500;
    } else if (pic_num % (2 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->target_bit_rate = 1000;
    } else if (pic_num % interval == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->target_bit_rate = 200;
    } else {
        return SVT_ErrorNone;
    }
    data->target_bit_rate *= 1000;
    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));
    new_node->size            = sizeof(SvtAv2RateInfo);
    new_node->node_type       = RATE_CHANGE_EVENT;
    new_node->data            = data;
    new_node->next            = NULL;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}

// test_update_rate_info: sample test case for updating the QP on the fly
static SvtErrorType test_update_qp_info(uint64_t pic_num, SvtBufferHeaderType* header_ptr) {
    SvtAv2RateInfo* data;
    int             interval = 120;
    if (pic_num == 0) {
        return SVT_ErrorNone;
    } else if (pic_num % (5 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->seq_qp         = 80;
        header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (4 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->seq_qp         = 100;
        header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (3 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->seq_qp         = 180;
        header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (2 * interval) == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->seq_qp         = 220;
        header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % interval == 0) {
        data = (SvtAv2RateInfo*)malloc(sizeof(SvtAv2RateInfo));
        memset(data, 0, sizeof(SvtAv2RateInfo));
        data->seq_qp         = 255;
        header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
    } else {
        return SVT_ErrorNone;
    }
    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));
    new_node->size            = sizeof(SvtAv2RateInfo);
    new_node->node_type       = RATE_CHANGE_EVENT;
    new_node->data            = data;
    new_node->next            = NULL;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}
#endif
#if FTR_FRAME_RATE_ON_FLY_SAMPLE
// test_update_frame_rate_info: sample test case for updating the rate info on the fly
static SvtErrorType test_update_frame_rate_info(uint64_t pic_num, SvtBufferHeaderType* header_ptr) {
    SvtAv2FrameRateInfo* data;
    int                  interval = 500;
    if (pic_num == 0) {
        return SVT_ErrorNone;
    } else if (pic_num % (5 * interval) == 0) {
        data = (SvtAv2FrameRateInfo*)malloc(sizeof(SvtAv2FrameRateInfo));
        memset(data, 0, sizeof(SvtAv2FrameRateInfo));
        data->frame_rate_numerator   = 24000;
        data->frame_rate_denominator = 1000;
    } else if (pic_num % (4 * interval) == 0) {
        data = (SvtAv2FrameRateInfo*)malloc(sizeof(SvtAv2FrameRateInfo));
        memset(data, 0, sizeof(SvtAv2FrameRateInfo));
        data->frame_rate_numerator   = 30000;
        data->frame_rate_denominator = 1000;
    } else if (pic_num % (3 * interval) == 0) {
        data = (SvtAv2FrameRateInfo*)malloc(sizeof(SvtAv2FrameRateInfo));
        memset(data, 0, sizeof(SvtAv2FrameRateInfo));
        data->frame_rate_numerator   = 15000;
        data->frame_rate_denominator = 1000;
    } else if (pic_num % (2 * interval) == 0) {
        data = (SvtAv2FrameRateInfo*)malloc(sizeof(SvtAv2FrameRateInfo));
        memset(data, 0, sizeof(SvtAv2FrameRateInfo));
        data->frame_rate_numerator   = 60000;
        data->frame_rate_denominator = 1000;
    } else if (pic_num % interval == 0) {
        data = (SvtAv2FrameRateInfo*)malloc(sizeof(SvtAv2FrameRateInfo));
        memset(data, 0, sizeof(SvtAv2FrameRateInfo));
        data->frame_rate_numerator   = 30000;
        data->frame_rate_denominator = 1000;
    } else {
        return SVT_ErrorNone;
    }
    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));
    new_node->size            = sizeof(SvtAv2FrameRateInfo);
    new_node->node_type       = FRAME_RATE_CHANGE_EVENT;
    new_node->data            = data;
    new_node->next            = NULL;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}
#endif
#if FTR_PER_FRAME_QUALITY_SAMPLE
// test_update_psnr_per_frame_info: sample test case for computing PSNR per frame
static SvtErrorType test_update_psnr_per_frame_info(uint64_t pic_num, SvtBufferHeaderType* header_ptr) {
    int interval = 10;
    if (pic_num % (1 * interval) != 0) {
        return SVT_ErrorNone;
    }
    SvtAv2ComputeQualityInfo* data = (SvtAv2ComputeQualityInfo*)malloc(sizeof(SvtAv2ComputeQualityInfo));
    data->compute_psnr             = true;
    data->compute_ssim             = false;

    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));
    new_node->size            = sizeof(SvtAv2ComputeQualityInfo);
    new_node->node_type       = COMPUTE_QUALITY_EVENT;
    new_node->data            = data;
    new_node->next            = NULL;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}
#endif
#if FTR_RES_ON_FLY_SAMPLE
// test_update_rate_info: sample test case for updating the resolution on the fly
static SvtErrorType test_update_input_pic_def(uint64_t pic_num, SvtBufferHeaderType* header_ptr, Config* app_cfg) {
    SvtAv2InputPicDef* data;
    int                interval = 60;
    if (pic_num == 0) {
        return SVT_ErrorNone;
    } else if (pic_num % (5 * interval) == 0) {
        data                    = (SvtAv2InputPicDef*)malloc(sizeof(SvtAv2InputPicDef));
        data->input_luma_height = 360;
        data->input_luma_width  = 640;
        data->input_pad_bottom  = 0;
        data->input_pad_right   = 0;
        header_ptr->pic_type    = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (4 * interval) == 0) {
        data                    = (SvtAv2InputPicDef*)malloc(sizeof(SvtAv2InputPicDef));
        data->input_luma_height = 720;
        data->input_luma_width  = 1280;
        data->input_pad_bottom  = 0;
        data->input_pad_right   = 0;
        header_ptr->pic_type    = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (3 * interval) == 0) {
        data                    = (SvtAv2InputPicDef*)malloc(sizeof(SvtAv2InputPicDef));
        data->input_luma_height = 1080;
        data->input_luma_width  = 1920;
        data->input_pad_bottom  = 0;
        data->input_pad_right   = 0;
        header_ptr->pic_type    = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (2 * interval) == 0) {
        data                    = (SvtAv2InputPicDef*)malloc(sizeof(SvtAv2InputPicDef));
        data->input_luma_height = 720;
        data->input_luma_width  = 1280;
        data->input_pad_bottom  = 0;
        data->input_pad_right   = 0;
        header_ptr->pic_type    = SVT_AV2_KEY_PICTURE;
    } else if (pic_num % (1 * interval) == 0) {
        data                    = (SvtAv2InputPicDef*)malloc(sizeof(SvtAv2InputPicDef));
        data->input_luma_height = 360;
        data->input_luma_width  = 640;
        data->input_pad_bottom  = 0;
        data->input_pad_right   = 0;
        header_ptr->pic_type    = SVT_AV2_KEY_PICTURE;
    } else {
        return SVT_ErrorNone;
    }
    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));

    new_node->size               = sizeof(SvtAv2InputPicDef);
    new_node->node_type          = RES_CHANGE_EVENT;
    new_node->data               = data;
    new_node->next               = NULL;
    app_cfg->input_padded_width  = data->input_luma_width;
    app_cfg->input_padded_height = data->input_luma_height;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}
#endif

static SvtErrorType retrieve_roi_map_event(SvtAv2RoiMap* roi_map, uint64_t pic_num, SvtBufferHeaderType* header_ptr) {
    if (roi_map == NULL || roi_map->evt_list == NULL) {
        return SVT_ErrorNone;
    }
    SvtAv2RoiMapEvt* evt = roi_map->cur_evt != NULL ? roi_map->cur_evt->next : roi_map->evt_list;
    if (evt == NULL) {
        return SVT_ErrorUndefined;
    }

    if (pic_num != evt->start_picture_number) {
        return SVT_ErrorNone;
    } else {
        roi_map->cur_evt = evt;
    }

    SvtPrivDataNode* new_node = (SvtPrivDataNode*)malloc(sizeof(SvtPrivDataNode));
    if (new_node == NULL) {
        return SVT_ErrorInsufficientResources;
    }
    SvtAv2RoiMapEvt* data = evt; // shallow copy
    new_node->size        = sizeof(SvtAv2RoiMapEvt*);
    new_node->node_type   = ROI_MAP_EVENT;
    new_node->data        = data;
    new_node->next        = NULL;

    // append to tail
    if (header_ptr->p_app_private == NULL) {
        header_ptr->p_app_private = new_node;
    } else {
        SvtPrivDataNode* last = header_ptr->p_app_private;
        while (last->next != NULL) {
            last = last->next;
        }
        last->next = new_node;
    }

    return SVT_ErrorNone;
}

static void free_private_data_list(void* node_head) {
    while (node_head) {
        SvtPrivDataNode* node = (SvtPrivDataNode*)node_head;
        node_head             = node->next;
        if ((node->node_type != PRIVATE_DATA) && (node->node_type != ROI_MAP_EVENT)) {
            if (node->data) {
                free(node->data);
                node->data = NULL;
            }
        }
        free(node);
    };
}

// Sends the pictures of a time instant, view 0 first. View 0 carries the attributes of the time instant (pts, forced
// key frame, private data); the other views repeat its pts and q-index, the library takes the rest from view 0.
static SvtErrorType send_time_instant(Config* app_cfg, SvtComponentType* component_handle) {
    SvtBufferHeaderType* const views = app_cfg->input_buffer_pool;
    for (uint32_t view = 0; view < app_cfg->config.num_views; ++view) {
        if (view > 0) {
            views[view].pts           = views[0].pts;
            views[view].qp            = views[0].qp;
            views[view].pic_type      = SVT_AV2_INVALID_PICTURE;
            views[view].flags         = 0;
            views[view].metadata      = NULL;
            views[view].p_app_private = NULL;
        }
        const SvtErrorType err = svt_av2_enc_send_picture(component_handle, &views[view]);
        if (err != SVT_ErrorNone) {
            return err;
        }
    }
    return SVT_ErrorNone;
}

//************************************/
// process_input_buffer
// Reads yuv frames from file and copy
// them into the input buffer
// (with several views, all the views
// of a time instant)
/************************************/

void process_input_buffer(EncChannel* channel) {
    Config*              app_cfg          = channel->app_cfg;
    uint8_t              is_16bit         = (uint8_t)(app_cfg->config.encoder_bit_depth > 8);
    SvtBufferHeaderType* header_ptr       = app_cfg->input_buffer_pool; // view 0
    SvtComponentType*    component_handle = app_cfg->svt_encoder_handle;

    AppExitConditionType return_value = APP_ExitConditionNone;

    const uint64_t frames_to_be_encoded = (uint64_t)app_cfg->frames_to_be_encoded;

    if (channel->exit_cond_input != APP_ExitConditionNone) {
        return;
    }
    if (app_cfg->injector) {
        injector(app_cfg->processed_frame_count, app_cfg->injector_frame_rate);
    }

    if (frames_to_be_encoded != app_cfg->processed_frame_count && app_cfg->stop_encoder == false) {
        header_ptr->p_app_private = NULL;
        header_ptr->pic_type      = SVT_AV2_INVALID_PICTURE;
#if FTR_RES_ON_FLY_SAMPLE
        test_update_input_pic_def(app_cfg->processed_frame_count, header_ptr, app_cfg);
#endif
        if (read_time_instant(app_cfg, is_16bit)) {
            // Update the context parameters
            for (uint32_t view = 0; view < app_cfg->config.num_views; ++view) {
                app_cfg->processed_byte_count += app_cfg->input_buffer_pool[view].n_filled_len;
            }
            app_cfg->frames_encoded = (int32_t)(++app_cfg->processed_frame_count);

            // Configuration parameters changed on the fly
            if (app_cfg->config.use_qp_file && app_cfg->qp_file) {
                header_ptr->qp = send_qp_on_the_fly(app_cfg->qp_file, &app_cfg->config.use_qp_file);
            }

            if (keep_running == 0 && !app_cfg->stop_encoder) {
                app_cfg->stop_encoder = true;
            }
            // Fill in Buffers Header control data
            header_ptr->pts      = app_cfg->processed_frame_count - 1;
            header_ptr->pic_type = is_forced_keyframe(app_cfg, header_ptr->pts) ? SVT_AV2_KEY_PICTURE
                                                                                : header_ptr->pic_type;
            header_ptr->flags    = 0;
            header_ptr->metadata = NULL;
#if FTR_KF_ON_FLY_SAMPLE
            int interval = 19;
            if (header_ptr->pts % (interval) == 0) {
                header_ptr->pic_type = SVT_AV2_KEY_PICTURE;
            }
#endif
#if FTR_RATE_ON_FLY_SAMPLE
            test_update_rate_info(header_ptr->pts, header_ptr);
            //  test_update_qp_info(header_ptr->pts, header_ptr);
#endif
#if FTR_FRAME_RATE_ON_FLY_SAMPLE
            test_update_frame_rate_info(header_ptr->pts, header_ptr);
#endif
#if FTR_PER_FRAME_QUALITY_SAMPLE
            test_update_psnr_per_frame_info(header_ptr->pts, header_ptr);
#endif
            retrieve_roi_map_event(app_cfg->roi_map, header_ptr->pts, header_ptr);
            // Send the picture (the pictures of all the views)
            if (send_time_instant(app_cfg, component_handle) != SVT_ErrorNone) {
                return_value = APP_ExitConditionFinished;
                // A refused picture (e.g. a change on the fly that is not supported) leaves the stream intact: end it
                // here, the encoder only drains what it has after the end of stream (unless it ended it itself)
                if (!(header_ptr->flags & SVT_BUFFERFLAG_EOS)) {
                    fprintf(stderr,
                            "\nError: The encoder refused picture %lld, ending the stream\n",
                            (long long)header_ptr->pts);
                    app_cfg->stop_encoder    = true;
                    app_cfg->picture_refused = true;
                }
                // With several views the encoder may hold part of the time instant (a call that fails may have taken
                // its picture), and then it refuses the end of stream: stop with an input error rather than wait for
                // packets that cannot come
                if (app_cfg->config.num_views > 1) {
                    fprintf(stderr,
                            "\nError: Sending the views of time instant %lld failed: the encoder may hold part of it "
                            "and would refuse the end of stream, stopping\n",
                            (long long)header_ptr->pts);
                    return_value = APP_ExitConditionError;
                }
            }
            // p_app_private is deep copied so it's safe to free it now
            free_private_data_list(header_ptr->p_app_private);
        }
        release_time_instant(app_cfg, is_16bit);
        // the end of stream follows a complete time instant: a time instant is sent only if all its views were read
        if (return_value != APP_ExitConditionError &&
            ((app_cfg->processed_frame_count == (uint64_t)app_cfg->frames_to_be_encoded) || app_cfg->stop_encoder)) {
            header_ptr->flags             = SVT_BUFFERFLAG_EOS;
            const SvtErrorType eos_status = svt_av2_enc_send_picture(component_handle,
                                                                     &(SvtBufferHeaderType){
                                                                         .flags    = SVT_BUFFERFLAG_EOS,
                                                                         .pic_type = SVT_AV2_INVALID_PICTURE,
                                                                     });
            return_value                  = APP_ExitConditionFinished;
            // With several views the encoder refuses an end of stream that does not follow a complete time instant:
            // without it the stream never ends, so stop with an input error
            if (eos_status != SVT_ErrorNone && app_cfg->config.num_views > 1) {
                fprintf(stderr, "\nError: The encoder refused the end of stream, stopping\n");
                return_value = APP_ExitConditionError;
            }
        }
    }

    channel->exit_cond_input = return_value;
}

#define SPEED_MEASUREMENT_INTERVAL 2000

double get_psnr(double sse, double max) {
    double psnr;
    if (sse == 0) {
        psnr = 10 * log10(max / 0.1);
    } else {
        psnr = 10 * log10(max / sse);
    }

    return psnr;
}

// One input file is memory mapped: input_files[0], with all the views interleaved if there are several
static void mmap_read_input_frames(Config* app_cfg, uint32_t view, uint8_t is_16bit, SvtBufferHeaderType* header_ptr) {
    (void)view;
    const uint32_t input_padded_width  = app_cfg->input_padded_width;
    const uint32_t input_padded_height = app_cfg->input_padded_height;
    SvtIOFormat*   input_ptr           = (SvtIOFormat*)header_ptr->p_buffer;

    const uint8_t  color_format  = app_cfg->config.encoder_color_format;
    const uint8_t  subsampling_x = get_chroma_ssx(color_format);
    const uint8_t  subsampling_y = get_chroma_ssy(color_format);
    const uint32_t chroma_width  = (app_cfg->input_padded_width + subsampling_x) >> subsampling_x;
    const uint32_t chroma_height = (app_cfg->input_padded_height + subsampling_y) >> subsampling_y;

    input_ptr->y_stride  = input_padded_width;
    input_ptr->cr_stride = chroma_width;
    input_ptr->cb_stride = chroma_width;

    header_ptr->n_filled_len = 0;

    /* if input is a y4m file, read next line which contains "FRAME" */
    if (app_cfg->y4m_input && app_cfg->processed_frame_count == 0 && app_cfg->mmap.file_frame_it == 0) {
        app_cfg->mmap.y4m_frm_hdr = read_y4m_frame_delimiter(app_cfg->input_files[0], app_cfg->error_log_file);
    }
    size_t luma_read_size   = (size_t)input_padded_width * input_padded_height << is_16bit;
    size_t chroma_read_size = ((size_t)chroma_width * chroma_height << is_16bit);
    size_t read_size        = luma_read_size + 2 * chroma_read_size;

    app_cfg->mmap.cur_offset += app_cfg->mmap.y4m_frm_hdr;
    input_ptr->luma = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, luma_read_size);
    header_ptr->n_filled_len += (input_ptr->luma ? (uint32_t)luma_read_size : 0);
    app_cfg->mmap.cur_offset += (input_ptr->luma ? (uint32_t)luma_read_size : 0);

    input_ptr->cb = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, chroma_read_size);
    header_ptr->n_filled_len += (input_ptr->cb ? (uint32_t)chroma_read_size : 0);
    app_cfg->mmap.cur_offset += (input_ptr->cb ? chroma_read_size : 0);

    input_ptr->cr = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, chroma_read_size);
    header_ptr->n_filled_len += (input_ptr->cr ? (uint32_t)chroma_read_size : 0);
    app_cfg->mmap.cur_offset += (input_ptr->cr ? chroma_read_size : 0);

    if (read_size != header_ptr->n_filled_len) {
        app_cfg->mmap.file_frame_it = 0;
        app_cfg->mmap.cur_offset    = app_cfg->mmap.y4m_seq_hdr;
        ;

        app_cfg->mmap.cur_offset += app_cfg->mmap.y4m_frm_hdr;
        input_ptr->luma = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, luma_read_size);
        header_ptr->n_filled_len += (input_ptr->luma ? (uint32_t)luma_read_size : 0);
        app_cfg->mmap.cur_offset += (input_ptr->luma ? (uint32_t)luma_read_size : 0);

        input_ptr->cb = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, chroma_read_size);
        header_ptr->n_filled_len += (input_ptr->cb ? (uint32_t)chroma_read_size : 0);
        app_cfg->mmap.cur_offset += (input_ptr->cb ? chroma_read_size : 0);

        input_ptr->cr = svt_mmap(&app_cfg->mmap, app_cfg->mmap.cur_offset, chroma_read_size);
        header_ptr->n_filled_len += (input_ptr->cr ? (uint32_t)chroma_read_size : 0);
        app_cfg->mmap.cur_offset += (input_ptr->cr ? chroma_read_size : 0);
    }
}

static void normal_read_input_frames(Config* app_cfg, uint32_t view, uint8_t is_16bit,
                                     SvtBufferHeaderType* header_ptr) {
    const uint32_t input_padded_width  = app_cfg->input_padded_width;
    const uint32_t input_padded_height = app_cfg->input_padded_height;
    FILE*          input_file          = get_view_input_file(app_cfg, view);
    SvtIOFormat*   input_ptr           = (SvtIOFormat*)header_ptr->p_buffer;

    const uint8_t  color_format  = app_cfg->config.encoder_color_format;
    const uint8_t  subsampling_x = get_chroma_ssx(color_format);
    const uint8_t  subsampling_y = get_chroma_ssy(color_format);
    const uint32_t chroma_width  = (app_cfg->input_padded_width + subsampling_x) >> subsampling_x;
    const uint32_t chroma_height = (app_cfg->input_padded_height + subsampling_y) >> subsampling_y;

    input_ptr->y_stride  = input_padded_width;
    input_ptr->cr_stride = chroma_width;
    input_ptr->cb_stride = chroma_width;

    header_ptr->n_filled_len = 0;

    if (app_cfg->y4m_input) {
        /* if input is a y4m file, read next line which contains "FRAME" */
        read_y4m_frame_delimiter(input_file, app_cfg->error_log_file);
    }
    uint64_t luma_read_size   = (uint64_t)input_padded_width * input_padded_height << is_16bit;
    size_t   chroma_read_size = (size_t)chroma_width * chroma_height << is_16bit;
    uint64_t read_size        = luma_read_size + 2 * chroma_read_size;

    uint8_t* eb_input_ptr = input_ptr->luma;
    if (!app_cfg->y4m_input && app_cfg->processed_frame_count == 0 && view == 0 &&
        (input_file == stdin || app_cfg->input_file_is_fifo)) {
        /* 9 bytes were already buffered during the the YUV4MPEG2 header probe */
        memcpy(eb_input_ptr, app_cfg->y4m_buf, YUV4MPEG2_IND_SIZE);
        header_ptr->n_filled_len += YUV4MPEG2_IND_SIZE;
        eb_input_ptr += YUV4MPEG2_IND_SIZE;
        header_ptr->n_filled_len += (uint32_t)fread(eb_input_ptr, 1, luma_read_size - YUV4MPEG2_IND_SIZE, input_file);
    } else {
        header_ptr->n_filled_len += (uint32_t)fread(input_ptr->luma, 1, luma_read_size, input_file);
    }

    header_ptr->n_filled_len += (uint32_t)fread(input_ptr->cb, 1, chroma_read_size, input_file);
    header_ptr->n_filled_len += (uint32_t)fread(input_ptr->cr, 1, chroma_read_size, input_file);

    if (read_size != header_ptr->n_filled_len && !app_cfg->input_file_is_fifo) {
        fseek(input_file, 0, SEEK_SET);
        if (app_cfg->y4m_input == true) {
            read_and_skip_y4m_header(input_file);
            read_y4m_frame_delimiter(input_file, app_cfg->error_log_file);
        }
        header_ptr->n_filled_len = (uint32_t)fread(input_ptr->luma, 1, luma_read_size, input_file);
        header_ptr->n_filled_len += (uint32_t)fread(input_ptr->cb, 1, chroma_read_size, input_file);
        header_ptr->n_filled_len += (uint32_t)fread(input_ptr->cr, 1, chroma_read_size, input_file);
    }

    if (feof(input_file) != 0) {
        if ((input_file == stdin) || (app_cfg->input_file_is_fifo)) {
            //for a fifo, we only know this when we reach eof
            app_cfg->frames_to_be_encoded = app_cfg->frames_encoded;
            if (header_ptr->n_filled_len != read_size) {
                // not a completed frame
                header_ptr->n_filled_len = 0;
            }
        } else {
            // If we reached the end of file, loop over again
            fseek(input_file, 0, SEEK_SET);
        }
    }
}

// Buffered input (--nb) is single-view only
static void buffered_read_input_frames(Config* app_cfg, uint32_t view, uint8_t is_16bit,
                                       SvtBufferHeaderType* header_ptr) {
    (void)view;
    const uint32_t input_padded_width  = app_cfg->input_padded_width;
    const uint32_t input_padded_height = app_cfg->input_padded_height;
    SvtIOFormat*   input_ptr           = (SvtIOFormat*)header_ptr->p_buffer;

    const uint8_t  color_format  = app_cfg->config.encoder_color_format;
    const uint8_t  subsampling_x = get_chroma_ssx(color_format);
    const uint8_t  subsampling_y = get_chroma_ssy(color_format);
    const uint32_t chroma_width  = (app_cfg->input_padded_width + subsampling_x) >> subsampling_x;
    const uint32_t chroma_height = (app_cfg->input_padded_height + subsampling_y) >> subsampling_y;

    input_ptr->y_stride  = input_padded_width;
    input_ptr->cr_stride = chroma_width;
    input_ptr->cb_stride = chroma_width;

    //Normal unpacked mode:yuv420p10le yuv422p10le yuv444p10le
    const size_t luma_size   = (input_padded_width * input_padded_height) << is_16bit;
    const size_t chroma_size = chroma_width * chroma_height << is_16bit;

    uint8_t* base   = app_cfg->sequence_buffer[app_cfg->processed_frame_count % app_cfg->buffered_input];
    input_ptr->luma = base;
    input_ptr->cb   = base + luma_size;
    input_ptr->cr   = base + luma_size + chroma_size;

    header_ptr->n_filled_len = (uint32_t)(luma_size + 2 * chroma_size);
}

void init_reader(Config* app_cfg) {
    if (app_cfg->buffered_input != -1) {
        read_input = buffered_read_input_frames;
    } else if (app_cfg->mmap.enable) {
        read_input = mmap_read_input_frames;
    } else {
        read_input = normal_read_input_frames;
    }
}

/***************************************
* Process Output STATISTICS Buffer
***************************************/
void process_output_statistics_buffer(SvtBufferHeaderType* header_ptr, Config* app_cfg) {
    double   max_pix_value = (app_cfg->config.encoder_bit_depth == 8) ? 255 : 1023;
    uint32_t source_width  = app_cfg->config.source_width;
    uint32_t source_height = app_cfg->config.source_height;
    uint32_t luma_size     = source_width * source_height * app_cfg->config.num_views;
    uint32_t ss_x          = get_chroma_ssx(app_cfg->config.encoder_color_format);
    uint32_t ss_y          = get_chroma_ssy(app_cfg->config.encoder_color_format);
    uint32_t chroma_size   = ((source_width >> ss_x) * source_height >> ss_y) * app_cfg->config.num_views;

    // the SSEs of a packet are summed over the views of the time instant
    double max_sse = max_pix_value * max_pix_value * luma_size;

    double luma_psnr = get_psnr((double)header_ptr->luma_sse, max_sse);

    max_sse = max_pix_value * max_pix_value * chroma_size;

    double cb_psnr = get_psnr((double)header_ptr->cb_sse, max_sse);
    double cr_psnr = get_psnr((double)header_ptr->cr_sse, max_sse);

    PerformanceContext* ctx = &app_cfg->performance_context;

    ctx->sum_luma_psnr += luma_psnr;
    ctx->sum_cr_psnr += cr_psnr;
    ctx->sum_cb_psnr += cb_psnr;

    ctx->sum_luma_sse += header_ptr->luma_sse;
    ctx->sum_cr_sse += header_ptr->cr_sse;
    ctx->sum_cb_sse += header_ptr->cb_sse;

    ctx->sum_qp += header_ptr->qp;
    ctx->sum_luma_ssim += header_ptr->luma_ssim;
    ctx->sum_cr_ssim += header_ptr->cr_ssim;
    ctx->sum_cb_ssim += header_ptr->cb_ssim;

    // VBV delays computation
    double frame_duration = 1.0 * app_cfg->config.frame_rate_denominator / app_cfg->config.frame_rate_numerator;
    double bits_sent      = frame_duration * app_cfg->config.target_bit_rate;
    ctx->vbv_buffer_bits  = ctx->vbv_buffer_bits + header_ptr->n_filled_len * 8 - bits_sent;
    if (ctx->vbv_buffer_bits < 0) {
        // no underflows
        ctx->vbv_buffer_bits = 0;
    }
    double vbv_delay_s = ctx->vbv_buffer_bits / app_cfg->config.target_bit_rate;
    if (ctx->vbv_delay_max_s < vbv_delay_s) {
        ctx->vbv_delay_max_s = vbv_delay_s;
    }
    ctx->vbv_delay_sum_s += vbv_delay_s;
    if (vbv_delay_s > 0.5) {
        ctx->vbv_delay_violations++;
    }

    // Write statistic Data to file
    if (app_cfg->stat_file) {
        fprintf(app_cfg->stat_file,
                "Picture Number: %4d\tTL: %4d\t QP: %4d\t Average QP: %4u  [ "
                "PSNR-Y: %.2f dB,\tPSNR-U: %.2f dB,\tPSNR-V: %.2f dB,\t"
                "MSE-Y: %.2f,\tMSE-U: %.2f,\tMSE-V: %.2f,\t"
                "SSIM-Y: %.5f,\tSSIM-U: %.5f,\tSSIM-V: %.5f"
                " ]\t %6d bytes\t VBV delay: %.3f s\n",
                (int)header_ptr->pts,
                (int)header_ptr->temporal_layer_index,
                header_ptr->qp,
                header_ptr->avg_qp,
                luma_psnr,
                cb_psnr,
                cr_psnr,
                (double)header_ptr->luma_sse / luma_size,
                (double)header_ptr->cb_sse / chroma_size,
                (double)header_ptr->cr_sse / chroma_size,
                header_ptr->luma_ssim,
                header_ptr->cb_ssim,
                header_ptr->cr_ssim,
                (int)header_ptr->n_filled_len,
                vbv_delay_s);
        fflush(app_cfg->stat_file);
    }
}

void process_output_stream_buffer(EncChannel* channel, EncApp* enc_app, int32_t* frame_count) {
    Config*              app_cfg    = channel->app_cfg;
    AppPortActiveType*   port_state = &app_cfg->output_stream_port_active;
    SvtBufferHeaderType* header_ptr;
    SvtComponentType*    component_handle = app_cfg->svt_encoder_handle;
    AppExitConditionType return_value     = APP_ExitConditionNone;
    // Per channel variables
    FILE* stream_file = app_cfg->bitstream_file;

    uint64_t* total_latency = &app_cfg->performance_context.total_latency;
    uint32_t* max_latency   = &app_cfg->performance_context.max_latency;

    // Local variables
    uint64_t finish_s_time = 0;
    uint64_t finish_u_time = 0;
    uint8_t  is_alt_ref    = 1;
    bool     write_failed  = false;
    if (channel->exit_cond_output != APP_ExitConditionNone) {
        return;
    }
    uint8_t pic_send_done = (channel->exit_cond_input == APP_ExitConditionNone) ||
            (channel->exit_cond_recon == APP_ExitConditionNone)
        ? 0
        : 1;
    while (is_alt_ref) {
        is_alt_ref = 0;
        // If we are not in low-delay mode, this is a non-blocking call until all input frames are sent
        SvtErrorType stream_status = svt_av2_enc_get_packet(component_handle, &header_ptr, pic_send_done);

        if (stream_status == SVT_ErrorMax) {
            fprintf(stderr, "\n");
            log_error_output(app_cfg->error_log_file, header_ptr->flags);
            channel->exit_cond_output = APP_ExitConditionError;
            return;
        } else if (stream_status != SVT_NoErrorEmptyQueue) {
            uint32_t flags = header_ptr->flags;

            if (flags & SVT_BUFFERFLAG_EOS) {
                // Update Output Port Activity State
                *port_state  = APP_PortInactive;
                return_value = APP_ExitConditionFinished;
                // Release the output buffer
                svt_av2_enc_release_out_buffer(&header_ptr);

                if (app_cfg->config.pass == ENC_FIRST_PASS) {
                    SvtAv2FixedBuf first_pass_stat;
                    SvtErrorType   ret = svt_av2_enc_get_stream_info(
                        component_handle, SVT_AV2_STREAM_INFO_FIRST_PASS_STATS_OUT, &first_pass_stat);
                    if (ret == SVT_ErrorNone) {
                        if (app_cfg->output_stat_file &&
                            fwrite(first_pass_stat.buf, 1, first_pass_stat.sz, app_cfg->output_stat_file) !=
                                first_pass_stat.sz) {
                            svt_config_report_write_error(app_cfg, "stats");
                            write_failed = true;
                        }
                        enc_app->rc_twopasses_stats.buf = realloc(enc_app->rc_twopasses_stats.buf, first_pass_stat.sz);
                        if (enc_app->rc_twopasses_stats.buf) {
                            memcpy(enc_app->rc_twopasses_stats.buf, first_pass_stat.buf, first_pass_stat.sz);
                            enc_app->rc_twopasses_stats.sz = first_pass_stat.sz;
                        }
                    }
                }
            } else {
                is_alt_ref = (flags & SVT_BUFFERFLAG_IS_ALT_REF);
                if (!(flags & SVT_BUFFERFLAG_IS_ALT_REF)) {
                    ++(app_cfg->performance_context.frame_count);
                }
                *total_latency += (uint64_t)header_ptr->n_tick_count;
                *max_latency = (header_ptr->n_tick_count > *max_latency) ? header_ptr->n_tick_count : *max_latency;
                app_svt_av2_get_time(&finish_s_time, &finish_u_time);

                // total execution time, inc init time
                app_cfg->performance_context.total_execution_time = app_svt_av2_compute_overall_elapsed_time(
                    app_cfg->performance_context.lib_start_time[0],
                    app_cfg->performance_context.lib_start_time[1],
                    finish_s_time,
                    finish_u_time);

                // total encode time
                app_cfg->performance_context.total_encode_time = app_svt_av2_compute_overall_elapsed_time(
                    app_cfg->performance_context.encode_start_time[0],
                    app_cfg->performance_context.encode_start_time[1],
                    finish_s_time,
                    finish_u_time);

                // Write Stream Data to file
#if USE_IMPLICIT_OUTPUT
                if (stream_file && !(flags & SVT_BUFFERFLAG_IMPLICIT_FRAME)) {
#else
                if (stream_file) {
#endif
                    bool written = true;
                    if (app_cfg->output_format == OUTPUT_FORMAT_IVF) {
                        if (app_cfg->performance_context.frame_count == 1 && !(flags & SVT_BUFFERFLAG_IS_ALT_REF)) {
                            written = write_ivf_stream_header(
                                app_cfg,
                                app_cfg->frames_to_be_encoded == -1 ? 0 : (int32_t)app_cfg->frames_to_be_encoded);
                        }
                        written = written && write_ivf_frame_header(app_cfg, header_ptr->n_filled_len);
                    }
                    written = written &&
                        fwrite(header_ptr->p_buffer, 1, header_ptr->n_filled_len, stream_file) ==
                            header_ptr->n_filled_len;
                    // A full disk or a file size limit: stop instead of leaving a truncated stream behind a
                    // successful exit
                    if (!written && !write_failed) {
                        svt_config_report_write_error(app_cfg, "bitstream");
                        write_failed = true;
                    }
                }
#if USE_IMPLICIT_OUTPUT
                else if (stream_file) {
                    app_cfg->ivf_count++;
                }
#endif

                app_cfg->performance_context.byte_count += header_ptr->n_filled_len;

                if (app_cfg->config.stat_report && !(flags & SVT_BUFFERFLAG_IS_ALT_REF)) {
                    process_output_statistics_buffer(header_ptr, app_cfg);
                }

                // Update Output Port Activity State
                return_value = APP_ExitConditionNone;
                // Release the output buffer
                svt_av2_enc_release_out_buffer(&header_ptr);

                ++*frame_count;
            }

            const double fps        = (double)*frame_count / app_cfg->performance_context.total_encode_time;
            const double frame_rate = (double)app_cfg->config.frame_rate_numerator /
                (double)app_cfg->config.frame_rate_denominator;

            switch (app_cfg->progress) {
            case 0:
                break;
            case 1:
                if (!(flags & SVT_BUFFERFLAG_IS_ALT_REF)) {
                    fprintf(stderr, "\b\b\b\b\b\b\b\b\b%9d", *frame_count);
                }
                break;
            case 2: {
                // Detailed progress variables
                const double ete         = app_cfg->performance_context.total_encode_time;
                const int    ete_r       = (int)round(ete);
                const int    ete_hours   = ete_r / 3600;
                const int    ete_minutes = (ete_r - (ete_hours * 3600)) / 60;
                const int    ete_seconds = ete_r - (ete_hours * 3600) - (ete_minutes * 60);
                const double size        = ((double)app_cfg->performance_context.byte_count / 1000000);

                if ((int)app_cfg->frames_to_be_encoded == -1) {
                    // Encoder doesn't know how many frames are to be encoded, therefore an ETA can't be calculated
                    fprintf(stderr,
                            "\rEncoding: \x1b[33m%4d Frames\x1b[0m @ \x1b[32m%.2f\x1b[0m fp%c | \x1b[35m%.2f "
                            "kb/s\x1b[0m | Size: \x1b[31m%.2f MB\x1b[0m | Time: \x1b[36m%d:%02d:%02d\x1b[0m ",
                            *frame_count,
                            fps >= 1.0 ? fps : fps * 60,
                            fps >= 1.0 ? 's' : 'm',
                            ((double)(app_cfg->performance_context.byte_count << 3) * frame_rate /
                             (app_cfg->frames_encoded * 1000)),
                            size,
                            ete_hours,
                            ete_minutes,
                            ete_seconds);
                } else {
                    const double eta = (app_cfg->performance_context.total_encode_time / *frame_count) *
                        (app_cfg->frames_to_be_encoded - *frame_count);
                    const int    eta_r       = (int)round(eta);
                    const int    eta_hours   = eta_r / 3600;
                    const int    eta_minutes = (eta_r - (eta_hours * 3600)) / 60;
                    const int    eta_seconds = eta_r - (eta_hours * 3600) - (eta_minutes * 60);
                    const double estsz       = size * app_cfg->frames_to_be_encoded / *frame_count;

                    // Encoder knows how many frames are to be encoded, therefore an ETA can be calculated
                    fprintf(stderr,
                            "\rEncoding: \x1b[33m%4d/%d Frames\x1b[0m @ \x1b[32m%.2f\x1b[0m fp%c | \x1b[35m%.2f "
                            "kb/s\x1b[0m | Size: \x1b[31m%.2f MB\x1b[0m \x1b[38;5;248m[%.2f MB]\x1b[0m | Time: "
                            "\x1b[36m%d:%02d:%02d\x1b[0m \x1b[38;5;248m[-%d:%02d:%02d]\x1b[0m ",
                            *frame_count,
                            (int)app_cfg->frames_to_be_encoded,
                            fps >= 1.0 ? fps : fps * 60,
                            fps >= 1.0 ? 's' : 'm',
                            ((double)(app_cfg->performance_context.byte_count << 3) * frame_rate /
                             (app_cfg->frames_encoded * 1000)),
                            size,
                            estsz,
                            ete_hours,
                            ete_minutes,
                            ete_seconds,
                            eta_hours,
                            eta_minutes,
                            eta_seconds);
                }
            } break;
            default:
                break;
            }

            fflush(stderr);
            app_cfg->performance_context.average_speed = (double)app_cfg->performance_context.frame_count /
                app_cfg->performance_context.total_encode_time;
            app_cfg->performance_context.average_latency = (double)app_cfg->performance_context.total_latency /
                app_cfg->performance_context.frame_count;

            if (app_cfg->progress == 1 && !(*frame_count % SPEED_MEASUREMENT_INTERVAL)) {
                fprintf(stderr,
                        "\nAverage System Encoding Speed:        %.2f\n",
                        (double)*frame_count / app_cfg->performance_context.total_encode_time);
            }
        }
    }
    channel->exit_cond_output = write_failed ? APP_ExitConditionError : return_value;
}

// The recon file of the recon picture with pts `pts`, and its frame index in that file. With several views, view v of
// time instant t has pts t * num_views + v: frame t of recon_files[v], or frame pts of recon_files[0] (all the views in
// decoder output order) with multiview_recon_interleaved.
static FILE* get_recon_file(const Config* app_cfg, uint64_t pts, uint64_t* frame_index) {
    const uint32_t num_views = app_cfg->config.num_views;
    if (num_views <= 1 || app_cfg->multiview_recon_interleaved) {
        *frame_index = pts;
        return app_cfg->recon_files[0];
    }
    *frame_index = pts / num_views;
    return app_cfg->recon_files[pts % num_views];
}

// A recon picture held until the ones before it in pts order are written
typedef struct ReconPicture {
    int64_t  pts;
    uint32_t size;
    uint8_t* data;
} ReconPicture;

void free_held_recon_pictures(Config* app_cfg) {
    for (uint32_t i = 0; i < app_cfg->recon_held_count; i++) {
        free(app_cfg->recon_held[i].data);
    }
    free(app_cfg->recon_held);
    app_cfg->recon_held       = NULL;
    app_cfg->recon_held_count = 0;
}

// With resize the recon pictures have the size of their frame, so the file position of a picture depends on the sizes
// of the ones before it: they are written in pts order, one after the other. A picture that comes before its turn is
// held (copied), the ones held are written as their turn comes, and all of them at the end of the stream.
static bool write_recon_in_pts_order(Config* app_cfg, const SvtBufferHeaderType* header, bool eos) {
    FILE* const recon_file = app_cfg->recon_files[0];
    if (header->pts == app_cfg->recon_next_pts) {
        if (fwrite(header->p_buffer, 1, header->n_filled_len, recon_file) != header->n_filled_len) {
            return false;
        }
        app_cfg->recon_next_pts = header->pts + 1;
    } else {
        ReconPicture* const held = realloc(app_cfg->recon_held, (app_cfg->recon_held_count + 1) * sizeof(*held));
        if (!held) {
            return false;
        }
        app_cfg->recon_held     = held;
        ReconPicture* const pic = &held[app_cfg->recon_held_count];
        pic->pts                = header->pts;
        pic->size               = header->n_filled_len;
        pic->data               = malloc(header->n_filled_len);
        if (!pic->data) {
            return false;
        }
        memcpy(pic->data, header->p_buffer, header->n_filled_len);
        app_cfg->recon_held_count++;
    }
    // The held pictures whose turn came, then at the end of the stream the others in pts order
    while (app_cfg->recon_held_count) {
        uint32_t next = 0;
        for (uint32_t i = 1; i < app_cfg->recon_held_count; i++) {
            if (app_cfg->recon_held[i].pts < app_cfg->recon_held[next].pts) {
                next = i;
            }
        }
        const ReconPicture pic = app_cfg->recon_held[next];
        if (pic.pts != app_cfg->recon_next_pts && !eos) {
            break;
        }
        app_cfg->recon_held[next] = app_cfg->recon_held[--app_cfg->recon_held_count];
        const bool written        = fwrite(pic.data, 1, pic.size, recon_file) == pic.size;
        free(pic.data);
        if (!written) {
            return false;
        }
        app_cfg->recon_next_pts = pic.pts + 1;
    }
    return true;
}

// Writes the next recon picture if there is one. Returns whether a picture was written and more can follow (no end of
// stream, no error).
bool process_output_recon_buffer(EncChannel* channel) {
    Config*              app_cfg          = channel->app_cfg;
    SvtBufferHeaderType* header_ptr       = app_cfg->recon_buffer; // needs to change for buffered input
    SvtComponentType*    component_handle = (SvtComponentType*)app_cfg->svt_encoder_handle;
    AppExitConditionType return_value     = APP_ExitConditionNone;
    int32_t              fseek_return_val;
    if (channel->exit_cond_recon != APP_ExitConditionNone) {
        return false;
    }
    // non-blocking call until all input frames are sent
    SvtErrorType recon_status = svt_av2_get_recon(component_handle, header_ptr);

    if (recon_status == SVT_ErrorMax) {
        fprintf(stderr, "\n");
        log_error_output(app_cfg->error_log_file, header_ptr->flags);
        channel->exit_cond_recon = APP_ExitConditionError;
        return false;
    } else if (recon_status != SVT_NoErrorEmptyQueue && app_cfg->config.resize_mode != RESIZE_NONE) {
        if (!write_recon_in_pts_order(app_cfg, header_ptr, (header_ptr->flags & SVT_BUFFERFLAG_EOS) != 0)) {
            svt_config_report_write_error(app_cfg, "recon");
            channel->exit_cond_recon = APP_ExitConditionError;
            return false;
        }
        return_value = (header_ptr->flags & SVT_BUFFERFLAG_EOS) ? APP_ExitConditionFinished : APP_ExitConditionNone;
    } else if (recon_status != SVT_NoErrorEmptyQueue) {
        uint64_t frame_num  = 0;
        FILE*    recon_file = get_recon_file(app_cfg, header_ptr->pts, &frame_num);
        //Sets the File position to the beginning of the file.
        rewind(recon_file);
        while (frame_num > 0) {
            fseek_return_val = fseeko(recon_file, header_ptr->n_filled_len, SEEK_CUR);

            if (fseek_return_val != 0) {
                fprintf(stderr, "Error in fseeko  returnVal %i\n", fseek_return_val);
                channel->exit_cond_recon = APP_ExitConditionError;
                return false;
            }
            frame_num = frame_num - 1;
        }

        if (fwrite(header_ptr->p_buffer, 1, header_ptr->n_filled_len, recon_file) != header_ptr->n_filled_len) {
            svt_config_report_write_error(app_cfg, "recon");
            channel->exit_cond_recon = APP_ExitConditionError;
            return false;
        }

        // Update Output Port Activity State
        return_value = (header_ptr->flags & SVT_BUFFERFLAG_EOS) ? APP_ExitConditionFinished : APP_ExitConditionNone;
    }
    channel->exit_cond_recon = return_value;
    return recon_status == SVT_ErrorNone && return_value == APP_ExitConditionNone;
}
