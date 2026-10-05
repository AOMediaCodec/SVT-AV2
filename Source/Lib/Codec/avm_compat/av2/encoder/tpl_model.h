/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef AVM_AV2_ENCODER_TPL_MODEL_H_
#define AVM_AV2_ENCODER_TPL_MODEL_H_

/* clang-format off */
#include "av2/encoder/block.h"
#include "av2/common/av2_common_int.h"

#ifdef __cplusplus
extern "C" {
#endif

void tpl_fwd_txfm(const int16_t *src_diff, int stride, tran_low_t *coeff,
                     TX_SIZE tx_size, int bit_depth);
void tpl_inv_txfm(const tran_low_t *dqcoeff, uint16_t *dst, int dst_stride,
                  TX_SIZE tx_size, int eob, int bit_depth);
int64_t tpl_get_satd_cost(int bit_depth, int16_t *src_diff, int diff_stride,
                            const uint16_t *src, int src_stride,
                            const uint16_t *pred, int pred_stride,
                            tran_low_t *coeff, int bw, int bh, TX_SIZE tx_size);
void get_quantize_error(const MACROBLOCK_PLANE *p, int bit_depth,
                              const tran_low_t *coeff, tran_low_t *qcoeff,
                              tran_low_t *dqcoeff, TX_SIZE tx_size,
                              uint16_t *eob, int64_t *recon_error, int64_t *sse);
int rate_estimator(const tran_low_t *qcoeff, int eob, TX_SIZE tx_size);
void txfm_quant_rdcost(const MACROBLOCK_PLANE *p, int bit_depth,
                             int16_t *src_diff, int diff_stride,
                             const uint16_t *src, int src_stride,
                             uint16_t *dst, int dst_stride, tran_low_t *coeff,
                             tran_low_t *qcoeff, tran_low_t *dqcoeff,
                             int bw, int bh, TX_SIZE tx_size, int *rate_cost,
                             int64_t *recon_error, int64_t *sse);

#if 0
/*!\cond */

struct AV2_COMP;
struct EncodeFrameParams;
struct EncodeFrameInput;

#include "av2/encoder/encoder.h"
#endif

static INLINE BLOCK_SIZE convert_length_to_bsize(int length) {
  switch (length) {
    case 64: return BLOCK_64X64;
    case 32: return BLOCK_32X32;
    case 16: return BLOCK_16X16;
    case 8: return BLOCK_8X8;
    case 4: return BLOCK_4X4;
    default:
      assert(0 && "Invalid block size for tpl model");
      return BLOCK_16X16;
  }
}

#if 0
typedef struct AV2TplRowMultiThreadSync {
#if CONFIG_MULTITHREAD
  // Synchronization objects for top-right dependency.
  pthread_mutex_t *mutex_;
  pthread_cond_t *cond_;
#endif
  // Buffer to store the macroblock whose encoding is complete.
  // num_finished_cols[i] stores the number of macroblocks which finished
  // encoding in the ith macroblock row.
  int *num_finished_cols;
  // Number of extra macroblocks of the top row to be complete for encoding
  // of the current macroblock to start. A value of 1 indicates top-right
  // dependency.
  int sync_range;
  // Number of macroblock rows.
  int rows;
  // Number of threads processing the current tile.
  int num_threads_working;
} AV2TplRowMultiThreadSync;

typedef struct AV2TplRowMultiThreadInfo {
  // Row synchronization related function pointers.
  void (*sync_read_ptr)(AV2TplRowMultiThreadSync *tpl_mt_sync, int r, int c);
  void (*sync_write_ptr)(AV2TplRowMultiThreadSync *tpl_mt_sync, int r, int c,
                         int cols);
} AV2TplRowMultiThreadInfo;

// TODO(jingning): This needs to be cleaned up next.

// TPL stats buffers are prepared for every frame in the GOP,
// including (internal) overlays and (internal) arfs.
// In addition, frames in the lookahead that are outside of the GOP
// are also used.
// Thus it should use
// (gop_length) + (# overlays) + (MAX_LAG_BUFFERS - gop_len) =
// MAX_LAG_BUFFERS + (# overlays)
// 2 * MAX_LAG_BUFFERS is therefore a safe estimate.
// TODO(bohanli): test setting it to 1.5 * MAX_LAG_BUFFER
#define MAX_TPL_FRAME_IDX (2 * MAX_LAG_BUFFERS)
// The first REF_FRAMES + 1 buffers are reserved.
// tpl_data->tpl_frame starts after REF_FRAMES + 1
#define MAX_LENGTH_TPL_FRAME_STATS (MAX_TPL_FRAME_IDX + REF_FRAMES + 1)
#define MAX_TPL_EXTEND (MAX_LAG_BUFFERS - MAX_GF_INTERVAL)
#endif
#define TPL_DEP_COST_SCALE_LOG2 4

struct PictureBufferDesc;

typedef struct TplDepStats {
  int64_t intra_cost;
  int64_t inter_cost;
  int64_t srcrf_dist;
  int64_t recrf_dist;
  int64_t srcrf_rate;
  int64_t recrf_rate;
  int64_t mc_dep_rate;
  int64_t mc_dep_dist;
  int_mv mv[INTER_REFS_PER_FRAME];
  int ref_frame_index;
  int64_t pred_error[INTER_REFS_PER_FRAME];
} TplDepStats;

typedef struct TplBlockInput {
  const uint16_t *src;
  int src_stride;
  uint16_t *dst;
  int dst_stride;
  void *opaque;
  void (*predict_intra)(void *opaque, PREDICTION_MODE mode, int use_recon,
                        uint16_t *dst, int stride);
  int (*predict_inter)(void *opaque, int ref, int use_recon, int_mv *mv,
                       uint16_t *dst, int stride);
  const PREDICTION_MODE *intra_modes;
  int intra_mode_count;
  TplDepStats *src_stats;
  int src_data_ready;
  PREDICTION_MODE best_mode;
  PREDICTION_MODE best_intra_mode;
} TplBlockInput;

void mode_estimation(/*AV2_COMP *cpi, MACROBLOCK *x,*/
                     const MACROBLOCK_PLANE *p, int bit_depth,
                     int mi_row, int mi_col, BLOCK_SIZE bsize, TX_SIZE tx_size,
                     TplDepStats *tpl_stats, TplBlockInput *input);

typedef struct TplDepFrame {
  uint8_t is_valid;
  TplDepStats *tpl_stats_ptr;
  //const YV12_BUFFER_CONFIG *gf_picture;
  const struct PictureBufferDesc *gf_picture;
  //YV12_BUFFER_CONFIG *rec_picture;
  struct PictureBufferDesc *rec_picture;
  int ref_map_index[REF_FRAMES];
  int stride;
  int width;
  int height;
  int mi_rows;
  int mi_cols;
  int base_rdmult;
  //uint32_t frame_display_index;
  uint64_t frame_display_index;
} TplDepFrame;

/*!\endcond */
/*!
 * \brief Params related to temporal dependency model.
 */
typedef struct TplParams {
  /*!
   * Block granularity of tpl score storage.
   */
  uint8_t tpl_stats_block_mis_log2;

  /*!
   * Tpl motion estimation block 1d size. tpl_bsize_1d >= 16.
   */
  uint8_t tpl_bsize_1d;

  /*!
   * Buffer to store the frame level tpl information for each frame in a gf
   * group. tpl_stats_buffer[i] stores the tpl information of ith frame in a gf
   * group
   */
  //TplDepFrame tpl_stats_buffer[MAX_LENGTH_TPL_FRAME_STATS];

  /*!
   * Buffer to store tpl stats at block granularity.
   * tpl_stats_pool[i][j] stores the tpl stats of jth block of ith frame in a gf
   * group.
   */
  //TplDepStats *tpl_stats_pool[MAX_LAG_BUFFERS];

  /*!
   * Buffer to store tpl reconstructed frame.
   * tpl_rec_pool[i] stores the reconstructed frame of ith frame in a gf group.
   */
  //YV12_BUFFER_CONFIG tpl_rec_pool[MAX_LAG_BUFFERS];

  /*!
   * Pointer to tpl_stats_buffer.
   */
  //TplDepFrame *tpl_frame;
  TplDepFrame *const *tpl_frame;

  /*!
   * Scale factors for the current frame.
   */
  struct scale_factors sf;

  /*!
   * GF group index of the current frame.
   */
  int frame_idx;

  /*!
   * Array of pointers to the frame buffers holding the source frame.
   * src_ref_frame[i] stores the pointer to the source frame of the ith
   * reference frame type.
   */
  //const YV12_BUFFER_CONFIG *src_ref_frame[INTER_REFS_PER_FRAME];
  const struct PictureBufferDesc *src_ref_frame[INTER_REFS_PER_FRAME];

  /*!
   * Array of pointers to the frame buffers holding the tpl reconstructed frame.
   * ref_frame[i] stores the pointer to the tpl reconstructed frame of the ith
   * reference frame type.
   */
  //const YV12_BUFFER_CONFIG *ref_frame[INTER_REFS_PER_FRAME];
  const struct PictureBufferDesc *ref_frame[INTER_REFS_PER_FRAME];

  /*!
   * Parameters related to synchronization for top-right dependency in row based
   * multi-threading of tpl
   */
  //AV2TplRowMultiThreadSync tpl_mt_sync;

  /*!
   * Frame border for tpl frame.
   */
  //int border_in_pixels;
} TplParams;

int av2_tpl_ptr_pos(int mi_row, int mi_col, int stride, uint8_t right_shift);
void tpl_model_update(const TplParams *const tpl_data, int mi_row,
                      int mi_col, BLOCK_SIZE bsize, int frame_idx,
                      int frames_in_sw);
void tpl_model_store(TplDepStats *tpl_stats_ptr, int mi_row, int mi_col,
                     BLOCK_SIZE bsize, int stride, const TplDepStats *src_stats,
                     uint8_t block_mis_log2);
void tpl_reset_src_ref_frames(TplParams *tpl_data);

#if 0
/*!\brief Allocate buffers used by tpl model
 *
 * \param[in]    Top-level encode/decode structure
 * \param[in]    enable_tpl_model flag
 * \param[in]    lag_in_frames number of lookahead frames
 *
 * \param[out]   tpl_data  tpl data structure
 */

void setup_tpl_buffers(AV2_COMMON *const cm, TplParams *const tpl_data,
                       int enable_tpl_model, int lag_in_frames);

/*!\brief Implements temporal dependency modelling for a GOP (GF/ARF
 * group) and selects between 16 and 32 frame GOP structure.
 *
 *\ingroup tpl_modelling
 *
 * \param[in]    cpi           Top - level encoder instance structure
 * \param[in]    gop_eval      Flag if it is in the GOP length decision stage
 * \param[in]    frame_params  Per frame encoding parameters
 * \param[in]    frame_input   Input frame buffers
 *
 */
void av2_tpl_setup_stats(struct AV2_COMP *cpi, int gop_eval,
                         const struct EncodeFrameParams *const frame_params,
                         const struct EncodeFrameInput *const frame_input);

/*!\cond */

int av2_tpl_ptr_pos(int mi_row, int mi_col, int stride, uint8_t right_shift);

void av2_init_tpl_stats(TplParams *const tpl_data);

void av2_tpl_rdmult_setup(struct AV2_COMP *cpi);

void av2_tpl_rdmult_setup_sb(struct AV2_COMP *cpi, MACROBLOCK *const x,
                             BLOCK_SIZE sb_size, int mi_row, int mi_col);

void av2_mc_flow_dispenser_row(struct AV2_COMP *cpi, MACROBLOCK *x, int mi_row,
                               BLOCK_SIZE bsize, TX_SIZE tx_size);
/*!\endcond */
#endif
#ifdef __cplusplus
}  // extern "C"
#endif
/* clang-format on */
#endif // AVM_AV2_ENCODER_TPL_MODEL_H_
