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

#ifndef app_config_h
#define app_config_h

#include <stdio.h>
#include <stdbool.h>

#include "svt_av2_enc.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define fseeko _fseeki64
#define ftello _ftelli64
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Horizontal / vertical chroma subsampling (log2) of a color format, as in the library
static inline uint8_t get_chroma_ssx(SvtColorFormat color_format) {
    return color_format == SVT_YUV444 ? 0 : 1;
}

static inline uint8_t get_chroma_ssy(SvtColorFormat color_format) {
    return color_format >= SVT_YUV422 ? 0 : 1;
}

// Define Cross-Platform 64-bit fseek() and ftell()
/** The AppExitConditionType type is used to define the App main loop exit
conditions.
*/
typedef enum AppExitConditionType {
    APP_ExitConditionNone = 0,
    APP_ExitConditionFinished,
    APP_ExitConditionError
} AppExitConditionType;

/** The AppPortActiveType type is used to define the state of output ports in
the App.
*/
typedef enum AppPortActiveType { APP_PortActive = 0, APP_PortInactive } AppPortActiveType;

typedef enum EncPass {
    ENC_SINGLE_PASS, //single pass mode
    ENC_FIRST_PASS, // first pass of multi pass mode
    ENC_SECOND_PASS, // second pass of multi pass mode
    MAX_ENC_PASS = 2,
} EncPass;

typedef enum OutputFormat {
    OUTPUT_FORMAT_IVF = 0,
    OUTPUT_FORMAT_OBU,
} OutputFormat;

#define WARNING_LENGTH 100

#define MAX_NUM_TOKENS 210

#ifdef _WIN32
#define FOPEN(f, s, m) fopen_s(&f, s, m)
#else
#define FOPEN(f, s, m) f = fopen(s, m)
#endif

typedef struct PerformanceContext {
    /****************************************
     * Computational Performance Data
     ****************************************/
    uint64_t lib_start_time[2]; // [sec, micro_sec] including init time
    uint64_t encode_start_time[2]; // [sec, micro_sec] first frame sent

    double total_execution_time; // includes init
    double total_encode_time; // not including init

    uint64_t total_latency;
    uint32_t max_latency;
    uint64_t starts_time;
    uint64_t startu_time;
    uint64_t frame_count;

    double average_speed;
    double average_latency;

    uint64_t byte_count;
    double   sum_luma_psnr;
    double   sum_cr_psnr;
    double   sum_cb_psnr;

    double sum_luma_sse;
    double sum_cr_sse;
    double sum_cb_sse;

    double sum_luma_ssim;
    double sum_cr_ssim;
    double sum_cb_ssim;

    uint64_t sum_qp;

    double vbv_buffer_bits;
    double vbv_delay_max_s;
    double vbv_delay_sum_s;
    int    vbv_delay_violations;

} PerformanceContext;

typedef struct MemMapFile {
    bool     allow; //allow mem mapped file
    bool     enable; //enable mem mapped file
    size_t   file_size; //size of the input file
    uint64_t align_mask; //page size alignment mask
    int      fd; //file descriptor
    size_t   y4m_seq_hdr; //y4m seq length
    size_t   y4m_frm_hdr; //y4m frame length
    uint64_t file_frame_it; //frame iterator within the input file
#ifdef _WIN32
    HANDLE map_handle; //file mapping handle
#endif
    uint64_t cur_offset; // the current offset from the file start
} MemMapFile;

// list of frames that are forced to be key frames
// pairs with force_key_frames
struct forced_key_frames {
    char**    specifiers; // list of specifiers to use to convert into frames
    uint64_t* frames;
    size_t    count;
};

typedef struct Config {
    /****************************************
     * File I/O
     ****************************************/
    // input_files[0], or with config.num_views > 1 one input file per view unless multiview_interleaved_input is set
    FILE*      input_files[SVT_AV2_MAX_NUM_VIEWS];
    MemMapFile mmap; //memory mapped file handler
    bool       input_file_is_fifo; // input_files[0] is stdin or a FIFO, then it is the only input file
    FILE*      bitstream_file;
    // recon_files[0], or one recon file per view with config.num_views > 1 and multiview_recon_interleaved off
    FILE*      recon_files[SVT_AV2_MAX_NUM_VIEWS];
    char*      recon_path; // the recon file path, the recon files of several views are named after it
    bool       recon_deferred; // recon_path was read with several views: it is opened once all the options are read
    FILE*      error_log_file;
    FILE*      stat_file;
    FILE*      qp_file;
    /* two pass */
    const char* stats;
    FILE*       input_stat_file;
    FILE*       output_stat_file;
    bool        y4m_input; // the input files are y4m files (with several input files, all or none of them)
    char        y4m_buf[9];

    /****************************************
     * Multi-view (config.num_views > 1)
     ****************************************/
    bool multiview_interleaved_input; // input_files[0] holds the views of each time instant one after the other
    // recon_files[0] holds all the pictures in decoder output order (pts order): set by the option, or for a recon path
    // that is a device or a pipe
    bool multiview_recon_interleaved;
    // Frames in the input file(s) (time instants with several views), -1 if unknown. With several views, the input
    // files are rewound together after that many time instants so that the views stay aligned.
    int32_t  input_frame_count;
    uint64_t time_instants_read; // time instants read from the input files, including the skipped ones

    uint8_t progress; // 0 = no progress output, 1 = normal, 2 = detailed progress
    /****************************************
     * Computational Performance Data
     ****************************************/
    PerformanceContext performance_context;

    uint32_t input_padded_width;
    uint32_t input_padded_height;
    // -1 indicates unknown (auto-detect at earliest opportunity)
    // auto-detect is performed on load for files and at end of stream for pipes
    // With several views, the frame counts (-n, --skip, the processed and encoded frames) count time instants
    int64_t frames_to_be_encoded;
    int64_t frames_to_be_skipped;
    bool    need_to_skip;

    int32_t   frames_encoded;
    int32_t   buffered_input;
    uint8_t** sequence_buffer;

    uint32_t injector_frame_rate;
    uint32_t injector;
    uint32_t speed_control_flag;

    bool stop_encoder; // to signal CTRL+C Event, need to stop encoding.

    uint64_t processed_frame_count;
    uint64_t processed_byte_count;

    uint64_t ivf_count;
    // Number of frame records written to the ivf file: pictures that are output implicitly have no record
    uint64_t ivf_frame_records;
    bool     outputs_finished; // svt_config_finish_outputs() was done
    bool     write_error_reported; // a failed write to an output file was reported
    bool     picture_refused; // the encoder refused a picture (the stream was ended there)
    // The stats of the first pass read from the stats file (--pass 2), which the config points to
    void* stats_in_buf;

    OutputFormat output_format;

    bool check_config; // --check-config: stop after the parameters are validated, do not encode

    struct forced_key_frames forced_keyframes;

    /****************************************
     * On-the-fly Testing
     ****************************************/
    bool eos_flag;

    SvtAv2EncConfiguration config;
    // Output Ports Active Flags
    AppPortActiveType output_stream_port_active;

    // Component Handle
    SvtComponentType* svt_encoder_handle;

    // Buffer Pools
    SvtBufferHeaderType* input_buffer_pool; // config.num_views input buffers, one per view
    SvtBufferHeaderType* recon_buffer;
    // With resize, each recon picture has the size of its frame: they are written one after the other in pts order, as
    // the decoder outputs them (avmdec --rawvideo), the ones that come before their turn held here
    int64_t              recon_next_pts;
    struct ReconPicture* recon_held;
    uint32_t             recon_held_count;

    FILE*         roi_map_file;
    SvtAv2RoiMap* roi_map;

    char* fgs_table_path;
} Config;

typedef struct EncChannel {
    Config*              app_cfg; // Encoder Configuration
    SvtErrorType         return_error; // Error Handling
    AppExitConditionType exit_cond_output; // Processing loop exit condition
    AppExitConditionType exit_cond_recon; // Processing loop exit condition
    AppExitConditionType exit_cond_input; // Processing loop exit condition
    AppExitConditionType exit_cond; // Processing loop exit condition
    bool                 active;
} EncChannel;

typedef enum MultiPassModes {
    SINGLE_PASS, //single pass mode
    TWO_PASS, // two pass: Same Pred + final
} MultiPassModes;

typedef struct EncApp {
    SvtAv2FixedBuf rc_twopasses_stats;
} EncApp;

Config* svt_config_ctor();
void    svt_config_dtor(Config* app_cfg);
void    svt_config_report_write_error(Config* app_cfg, const char* file_desc);
bool    svt_config_finish_outputs(Config* app_cfg);

SvtErrorType    enc_channel_ctor(EncChannel* c);
void            enc_channel_dctor(EncChannel* c);
SvtErrorType    read_command_line(int32_t argc, char* const argv[], EncChannel* channel);
int             get_version(int argc, char* const argv[]);
extern uint32_t get_help(int32_t argc, char* const argv[]);
extern uint32_t get_color_help(int32_t argc, char* const argv[]);
uint32_t        get_passes(int32_t argc, char* const argv[], EncPass enc_pass[MAX_ENC_PASS]);
SvtErrorType    handle_stats_file(Config* app_cfg, EncPass pass, const SvtAv2FixedBuf* rc_stats_buffer);
uint32_t        svt_get_num_input_files(const Config* app_cfg);

#ifdef __cplusplus
}
#endif

#endif //app_config_h
