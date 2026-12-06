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

// main.cpp
//  -Constructs the following resources needed during the encoding process
//      -memory
//      -threads
//      -semaphores
//  -Configures the encoder
//  -Calls the encoder via the API
//  -Destructs the resources

/***************************************
 * Includes
 ***************************************/
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include "app_config.h"
#include "app_context.h"
#include "svt_time.h"
#include <fcntl.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h> /* _setmode() */
#else
#include <pthread.h>
#include <semaphore.h>
#include <errno.h>
#endif

#if !defined(_WIN32) || !defined(HAVE_STRNLEN_S)
#include "third_party/safestringlib/safe_str_lib.h"
#endif

#ifdef __GLIBC__
#include <malloc.h>
#endif

#ifndef _WIN32
#include <unistd.h>
#endif

#if LOG_ENC_DONE
int tot_frames_done = 0;
#endif
/***************************************
 * External Functions
 ***************************************/
void process_input_buffer(EncChannel* c);

bool process_output_recon_buffer(EncChannel* c);

void process_output_stream_buffer(EncChannel* c, EncApp* enc_app, int32_t* frame_count);

void init_reader(Config* app_cfg);

volatile int32_t keep_running = 1;

void event_handler(int32_t dummy) {
    (void)dummy;
    keep_running = 0;

    // restore default signal handler
    signal(SIGINT, SIG_DFL);
}

typedef struct EncContext {
    EncChannel channel;
    char*      warning[MAX_NUM_TOKENS];
    EncPass    enc_pass;
    int32_t    passes;
    int32_t    total_frames;
} EncContext;

//initilize memory mapped file handler
static void init_memory_file_map(Config* app_cfg) {
    if (app_cfg->mmap.allow) {
        // a single input file (the views of separate input files are read without memory mapping)
        app_cfg->mmap.enable = app_cfg->buffered_input == -1 && !app_cfg->input_file_is_fifo &&
            svt_get_num_input_files(app_cfg) == 1;
    }

    if (!app_cfg->mmap.enable) {
        return;
    }
    // app_cfg->mmap.y4m_seq_hdr   = 0; // already initialized to 0 or some value in read_y4m_header()
    app_cfg->mmap.y4m_frm_hdr   = 0;
    app_cfg->mmap.file_frame_it = 0;
    // The cur_offset shows the current offset to be read. Initially set to 0 or y4m hdr
    // After each frame, the offset is updated. The changes were made to support changing the resolution on the fly
    app_cfg->mmap.cur_offset = app_cfg->mmap.y4m_seq_hdr;
    const int64_t curr_loc   = ftello(app_cfg->input_files[0]); // get current fp location
    fseeko(app_cfg->input_files[0], 0L, SEEK_END); // seek to end of file
    app_cfg->mmap.file_size = ftello(app_cfg->input_files[0]); // get file size
    fseeko(app_cfg->input_files[0], curr_loc, SEEK_SET); // seek back to that location
#ifdef _WIN32
    SYSTEM_INFO sys_info;
    GetSystemInfo(&sys_info);
    app_cfg->mmap.fd         = _fileno(app_cfg->input_files[0]);
    app_cfg->mmap.align_mask = sys_info.dwAllocationGranularity > sys_info.dwPageSize
        ? sys_info.dwAllocationGranularity - 1
        : sys_info.dwPageSize - 1;
    HANDLE fhandle           = (HANDLE)_get_osfhandle(app_cfg->mmap.fd);
    app_cfg->mmap.map_handle = CreateFileMapping(fhandle, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!app_cfg->mmap.map_handle) {
        app_cfg->mmap.enable = false;
        return;
    }
#else
    app_cfg->mmap.fd = fileno(app_cfg->input_files[0]);
#if defined(__linux__)
    posix_fadvise(app_cfg->mmap.fd, 0, 0, POSIX_FADV_NOREUSE);
#endif
    app_cfg->mmap.align_mask = sysconf(_SC_PAGESIZE) - 1;
#endif
}

static void deinit_memory_file_map(Config* app_cfg) {
    if (!app_cfg->mmap.enable) {
        return;
    }
#ifdef _WIN32
    CloseHandle(app_cfg->mmap.map_handle);
#endif
}

static int compar_uint64(const void* a, const void* b) {
    const uint64_t x = *(const uint64_t*)a;
    const uint64_t y = *(const uint64_t*)b;
    return (x < y) ? -1 : (x > y) ? 1 : 0;
}

static SvtErrorType enc_context_ctor(EncApp* enc_app, EncContext* enc_context, int32_t argc, char* const argv[],
                                     EncPass enc_pass, int32_t passes) {
#if LOG_ENC_DONE
    tot_frames_done = 0;
#endif

    memset(enc_context, 0, sizeof(*enc_context));
    enc_context->enc_pass = enc_pass;
    enc_context->passes   = passes;

    EncChannel* c = &enc_context->channel;

    SvtErrorType return_error = enc_channel_ctor(c);
    if (return_error != SVT_ErrorNone) {
        return return_error;
    }

    char** warning = enc_context->warning;

    for (int token_id = 0; token_id < MAX_NUM_TOKENS; token_id++) {
        warning[token_id] = (char*)malloc(WARNING_LENGTH);
        if (!warning[token_id]) {
            return SVT_ErrorInsufficientResources;
        }
        strcpy_s(warning[token_id], WARNING_LENGTH, "");
    }
    // Process any command line options, including the configuration file
    // Read all configuration files.
    return_error = read_command_line(argc, argv, c);
    if (return_error != SVT_ErrorNone) {
        fprintf(stderr, "Error in configuration, could not begin encoding! ... \n");
        fprintf(stderr, "Run %s --help for a list of options\n", argv[0]);
        return return_error;
    }

    // Init the Encoder
    if (c->return_error != SVT_ErrorNone) {
        c->active = false;
        return c->return_error;
    }
    Config* app_cfg               = c->app_cfg;
    app_cfg->config.recon_enabled = app_cfg->recon_files[0] ? true : false;

    // set force_key_frames frames
    if (app_cfg->config.force_key_frames) {
        const double fps = (double)app_cfg->config.frame_rate_numerator / app_cfg->config.frame_rate_denominator;
        struct forced_key_frames* forced_keyframes = &app_cfg->forced_keyframes;

        for (size_t i = 0; i < forced_keyframes->count; ++i) {
            char*  p;
            double val = strtod(forced_keyframes->specifiers[i], &p);
            switch (*p) {
            case 'f':
            case 'F':
                break;
            case 's':
            case 'S':
            default:
                val *= fps;
                break;
            }
            // A frame number that does not fit is past the end of any sequence (its conversion is undefined)
            forced_keyframes->frames[i] = val >= (double)UINT64_MAX ? UINT64_MAX : (uint64_t)val;
        }
        qsort(forced_keyframes->frames, forced_keyframes->count, sizeof(forced_keyframes->frames[0]), compar_uint64);
    }
    init_memory_file_map(app_cfg);
    init_reader(app_cfg);

    app_svt_av2_get_time(&app_cfg->performance_context.lib_start_time[0],
                         &app_cfg->performance_context.lib_start_time[1]);
    // Update pass
    app_cfg->config.pass = passes == 1 ? app_cfg->config.pass // Single-Pass
                                       : (int)enc_pass; // Multi-Pass

    c->return_error = handle_stats_file(app_cfg, enc_pass, &enc_app->rc_twopasses_stats);
    if (c->return_error == SVT_ErrorNone) {
        c->return_error = init_encoder(app_cfg);
    }
    return c->return_error;
}

static void enc_context_dctor(EncContext* enc_context) {
    // DeInit Encoder
    deinit_memory_file_map(enc_context->channel.app_cfg);
    enc_channel_dctor(&enc_context->channel);

    for (uint32_t warning_id = 0; warning_id < MAX_NUM_TOKENS; warning_id++) {
        free(enc_context->warning[warning_id]);
    }
}

double get_psnr(double sse, double max);

static void print_summary_to_file(const Config* app_cfg, FILE* f) {
    if (!f) {
        return;
    }

    const PerformanceContext*     ctx = &app_cfg->performance_context;
    const SvtAv2EncConfiguration* cfg = &app_cfg->config;

    uint64_t frame_count = ctx->frame_count;
    double   frame_rate  = (double)cfg->frame_rate_numerator / cfg->frame_rate_denominator;

    double bitrate_kbps = ctx->byte_count * 8 * frame_rate / (app_cfg->frames_encoded * 1000);
    fprintf(f, "\nSUMMARY -----------------------------------------------------------------\n");
    fprintf(f, "Total Frames\t\tFrame Rate\t\tByte Count\t\tBitrate\n");
    fprintf(f,
            "%12d\t\t%4.2f fps\t\t%10.0f\t\t%5.2f kbps\n",
            (int32_t)frame_count,
            frame_rate,
            (double)ctx->byte_count,
            bitrate_kbps);

    if (cfg->stat_report) {
        double max_pix_value  = (cfg->encoder_bit_depth == 8) ? 255 : 1023;
        double max_luma_sse   = max_pix_value * max_pix_value * (cfg->source_width * cfg->source_height);
        const uint32_t ss_x           = get_chroma_ssx(cfg->encoder_color_format);
        const uint32_t ss_y           = get_chroma_ssy(cfg->encoder_color_format);
        double         max_chroma_sse = max_pix_value * max_pix_value *
            ((cfg->source_width >> ss_x) * cfg->source_height >> ss_y);
        // the SSEs of a packet are summed over the views of the time instant
        max_luma_sse *= cfg->num_views;
        max_chroma_sse *= cfg->num_views;

        fprintf(f,
                "\n\t\t\t\tAverage PSNR (using per-frame PSNR)\t\t|\tOverall PSNR (using per-frame "
                "MSE)\t\t|\tAverage SSIM\n");
        fprintf(f,
                "Total Frames\tAverage QP  \tY-PSNR   \tU-PSNR   \tV-PSNR\t\t| \tY-PSNR   \tU-PSNR   \tV-PSNR   "
                "\t|\tY-SSIM   \tU-SSIM   \tV-SSIM   \t|\tBitrate\n");
        fprintf(f,
                "%10ld  \t   %2.2f    \t%3.2f dB\t%3.2f dB\t%3.2f dB  "
                "\t|\t%3.2f dB\t%3.2f dB\t%3.2f dB \t|\t%1.5f \t%1.5f "
                "\t%1.5f\t\t|\t%.2f kbps\n",
                (long int)frame_count,
                (float)ctx->sum_qp / frame_count,
                ctx->sum_luma_psnr / frame_count,
                ctx->sum_cb_psnr / frame_count,
                ctx->sum_cr_psnr / frame_count,
                get_psnr(ctx->sum_luma_sse / frame_count, max_luma_sse),
                get_psnr(ctx->sum_cb_sse / frame_count, max_chroma_sse),
                get_psnr(ctx->sum_cr_sse / frame_count, max_chroma_sse),
                ctx->sum_luma_ssim / frame_count,
                ctx->sum_cb_ssim / frame_count,
                ctx->sum_cr_ssim / frame_count,
                bitrate_kbps);
    }
    fflush(f);
}

static void print_summary(const EncContext* const enc_context) {
    const EncChannel* const c = &enc_context->channel;
    if (c->exit_cond == APP_ExitConditionFinished && c->return_error == SVT_ErrorNone &&
        (c->app_cfg->config.pass == 0 || c->app_cfg->config.pass == 2)) {
#if LOG_ENC_DONE
        tot_frames_done = (int)c->app_cfg->performance_context.frame_count;
#endif
        print_summary_to_file(c->app_cfg, c->app_cfg->stat_file);
        print_summary_to_file(c->app_cfg, stderr);

        fflush(stdout);
    }
    fprintf(stderr, "\n");
    fflush(stdout);
}

static void print_performance(const EncContext* const enc_context) {
    const EncChannel* c = &enc_context->channel;
    if (c->exit_cond == APP_ExitConditionFinished && c->return_error == SVT_ErrorNone) {
        Config* app_cfg = c->app_cfg;
        if (app_cfg->stop_encoder == false) {
            if ((app_cfg->config.pass == 0 ||
                 (app_cfg->config.pass == 2 && app_cfg->config.rate_control_mode == SVT_AV2_RC_MODE_CQP_OR_CRF) ||
                 app_cfg->config.pass == 3)) {
                fprintf(stderr,
                        "\nAverage Speed:\t\t%.3f fps\nTotal Encoding Time:\t%.0f "
                        "ms\nTotal Execution Time:\t%.0f ms\nAverage Latency:\t%.0f ms\nMax "
                        "Latency:\t\t%u ms\n",
                        app_cfg->performance_context.average_speed,
                        app_cfg->performance_context.total_encode_time * 1000,
                        app_cfg->performance_context.total_execution_time * 1000,
                        app_cfg->performance_context.average_latency,
                        (uint32_t)(app_cfg->performance_context.max_latency));
            }
        } else {
            fprintf(stderr, "\nEncoding Interrupted\n");
        }
    } else if (c->return_error == SVT_ErrorInsufficientResources) {
        fprintf(stderr, "Could not allocate enough memory\n");
    } else {
        fprintf(stderr, "Error encoding! Check error log file for more details...\n");
    }
}

static void print_warnnings(const EncContext* const enc_context) {
    char* const* warning = enc_context->warning;
    for (uint32_t warning_id = 0;; warning_id++) {
        if (*warning[warning_id] == '-') {
            fprintf(stderr, "warning: %s\n", warning[warning_id]);
        } else if (*warning[warning_id + 1] != '-') {
            break;
        }
    }
}

static bool is_active(const EncChannel* c) {
    return c->active;
}

bool process_skip(Config* app_cfg);

static void enc_channel_step(EncChannel* c, EncApp* enc_app, EncContext* enc_context) {
    Config* app_cfg = c->app_cfg;

    if (app_cfg->need_to_skip) {
        bool skip = !process_skip(app_cfg);
        // only input_files[0] can be a pipe, whose end is not known in advance
        int next_c = fgetc(app_cfg->input_files[0]);
        if (!skip && next_c == EOF) {
            fputs("\n[SVT-Error]: Skipped all available frames!\n", stderr);
            c->exit_cond_input = APP_ExitConditionFinished;
            c->active          = false;
            return;
        }
        ungetc(next_c, app_cfg->input_files[0]);
    }

    process_input_buffer(c);
    // After an input error (with several views: a time instant sent in part, or an end of stream the encoder refused)
    // the encoder may never end the stream, so the channel stops without waiting for its output
    if (c->exit_cond_input != APP_ExitConditionError) {
        // The encoder outputs one recon picture per view of a time instant: up to num_views of them are written per
        // step (one with a single view), so that its recon queue does not fill up while all the views are sent in each
        // step
        for (uint32_t view = 0; view < app_cfg->config.num_views; ++view) {
            if (!process_output_recon_buffer(c)) {
                break;
            }
        }
        process_output_stream_buffer(c, enc_app, &enc_context->total_frames);
    }

    if (((c->exit_cond_recon == APP_ExitConditionFinished || !app_cfg->recon_files[0]) &&
         c->exit_cond_output == APP_ExitConditionFinished && c->exit_cond_input == APP_ExitConditionFinished) ||
        ((c->exit_cond_recon == APP_ExitConditionError && app_cfg->recon_files[0]) ||
         c->exit_cond_output == APP_ExitConditionError || c->exit_cond_input == APP_ExitConditionError)) {
        c->active = false;
        if (app_cfg->recon_files[0]) {
            c->exit_cond = (AppExitConditionType)(c->exit_cond_recon | c->exit_cond_output | c->exit_cond_input);
        } else {
            c->exit_cond = (AppExitConditionType)(c->exit_cond_output | c->exit_cond_input);
        }
    }
}

static const char* get_pass_name(EncPass enc_pass) {
    switch (enc_pass) {
    case ENC_FIRST_PASS:
        return "Pass 1/2 ";
    case ENC_SECOND_PASS:
        return "Pass 2/2 ";
    default:
        return "";
    }
}

static void enc_channel_start(EncChannel* c) {
    if (c->return_error == SVT_ErrorNone) {
        Config* app_cfg     = c->app_cfg;
        c->exit_cond        = APP_ExitConditionNone;
        c->exit_cond_output = APP_ExitConditionNone;
        c->exit_cond_recon  = app_cfg->recon_files[0] ? APP_ExitConditionNone : APP_ExitConditionError;
        c->exit_cond_input  = APP_ExitConditionNone;
        c->active           = true;
        app_svt_av2_get_time(&app_cfg->performance_context.encode_start_time[0],
                             &app_cfg->performance_context.encode_start_time[1]);
    }
}

static SvtErrorType encode(EncApp* enc_app, EncContext* enc_context) {
    SvtErrorType return_error = SVT_ErrorNone;

    EncPass enc_pass = enc_context->enc_pass;
    // Start the Encoder
    enc_channel_start(&enc_context->channel);
    print_warnnings(enc_context);
    fprintf(stderr, "%sEncoding          ", get_pass_name(enc_pass));

    while (is_active(&enc_context->channel)) {
        enc_channel_step(&enc_context->channel, enc_app, enc_context);
    }
    // Buffered output may only fail to be written when it is flushed. A refused picture fails the app as well: the
    // stream is complete, but it ends before the input does
    EncChannel* c = &enc_context->channel;
    if (!svt_config_finish_outputs(c->app_cfg) || c->app_cfg->picture_refused) {
        c->exit_cond = APP_ExitConditionError;
    }
    print_summary(enc_context);
    print_performance(enc_context);
    // An encode that ended on an error (reported by the encoder, a failed write to an output file, a refused picture)
    // fails the app
    if (c->exit_cond != APP_ExitConditionFinished) {
        return_error = c->return_error != SVT_ErrorNone ? c->return_error : SVT_ErrorUndefined;
    }
    return return_error;
}

SvtErrorType enc_app_ctor(EncApp* enc_app) {
    memset(enc_app, 0, sizeof(*enc_app));
    return SVT_ErrorNone;
}

void enc_app_dctor(EncApp* enc_app) {
    free(enc_app->rc_twopasses_stats.buf);
}

/***************************************
 * Encoder App Main
 ***************************************/
int main(int argc, char* argv[]) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    // GLOBAL VARIABLES
    SvtErrorType return_error = SVT_ErrorNone; // Error Handling
    uint32_t     passes;
    EncPass      enc_pass[MAX_ENC_PASS];
    EncApp       enc_app;
    EncContext   enc_context;

    signal(SIGINT, event_handler);
    if (get_version(argc, argv)) {
        return 0;
    }

    if (get_help(argc, argv)) {
        return 0;
    }

    if (get_color_help(argc, argv)) {
        return 0;
    }

    enc_app_ctor(&enc_app);
    passes = get_passes(argc, argv, enc_pass);
    // get_passes() returns 0 when the pass configuration is invalid
    if (passes == 0) {
        return_error = SVT_ErrorBadParameter;
    }
    for (uint8_t pass_idx = 0; pass_idx < passes; pass_idx++) {
        return_error = enc_context_ctor(&enc_app, &enc_context, argc, argv, enc_pass[pass_idx], passes);
        // --check-config stops after the first pass's parameters are validated: later passes need its stats
        const bool check_only = enc_context.channel.app_cfg && enc_context.channel.app_cfg->check_config;

        if (return_error == SVT_ErrorNone && check_only) {
            print_warnnings(&enc_context);
            fprintf(stderr, "Configuration accepted\n");
        } else if (return_error == SVT_ErrorNone) {
            return_error = encode(&enc_app, &enc_context);
        }

        enc_context_dctor(&enc_context);
        if (return_error != SVT_ErrorNone || check_only) {
            break;
        }

#ifdef __GLIBC__
        malloc_trim(0);
#endif
    }
    enc_app_dctor(&enc_app);

#if LOG_ENC_DONE
    fprintf(stderr, "all_done_encoding  %i frames \n", tot_frames_done);
#endif
    return return_error != SVT_ErrorNone;
}
