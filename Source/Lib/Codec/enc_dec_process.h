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

#ifndef enc_dec_process_h
#define enc_dec_process_h

#include "definitions.h"
#include "md_process.h"
#include "sys_resource_manager.h"
#include "pic_buffer_desc.h"
#include "mode_decision.h"
#include "enc_inter_prediction.h"
#include "entropy_coding.h"
#include "reference_object.h"
#include "neighbor_arrays.h"
#include "coding_unit.h"
#include "object.h"

#ifdef __cplusplus
extern "C" {
#endif

/**************************************
     * Enc Dec Context
     **************************************/
typedef struct EncDecContext {
    Fifo*                mode_decision_input_fifo_ptr;
    Fifo*                enc_dec_output_fifo_ptr;
    Fifo*                enc_dec_feedback_fifo_ptr;
    Fifo*                picture_demux_output_fifo_ptr; // to picture-manager
    ModeDecisionContext* md_ctx;
    const BlockGeom*     blk_geom;
    // Coding Unit Workspace---------------------------
    PictureBufferDesc* input_samples;
    PictureBufferDesc* input_sample16bit_buffer;
    // temporary buffers for decision making of LF (LPF_PICK_FROM_FULL_IMAGE).
    // Since recon switches between reconPtr and referencePtr, the temporary buffers sizes used the referencePtr's which has padding,...
    uint32_t pic_rdmult[2];

    //  Context Variables---------------------------------
    BlkStruct* blk_ptr;
    //const CodedBlockStats                *cu_stats;
    uint16_t blk_org_x; // within the picture
    uint16_t blk_org_y; // within the picture
    uint32_t sb_index;
    bool     is_16bit; //enable 10 bit encode in CL
    uint32_t bit_depth;
    uint64_t tot_intra_coded_area;
    uint64_t tot_inter_coded_area;
    uint64_t tot_warp_coded_area;
    uint64_t tot_skip_coded_area;
    uint64_t tot_far_coded_area; // coded with a reference past the two closest
    uint64_t tot_hp_coded_area;
    uint64_t tot_cnt_zero_mv;
    uint64_t tot_total_rate;
    uint64_t tot_bawp_eligible_area;
    uint64_t tot_bawp_used_area;

    // Destination (AV2 CB_COEFF_BUFFER) luma base offset of the current block within the
    // superblock. Advances by the block area for every block, chroma-referencing or not.
    uint16_t coded_area_sb;
    // Destination (AV2 CB_COEFF_BUFFER) chroma base offset, mirroring libavm's own per-block
    // MB_MODE_INFO_EXT_FRAME::cb_offset[plane] bookkeeping (see write_modes_b, entropy_coding.c):
    // this only ever advances on the chroma-referencing block, by the merged chroma-reference
    // region's luma-equivalent area (chroma_ref_info.bsize_base) - so it must be tracked
    // independently from the luma destination offset (coded_area_sb), which advances for every
    // block regardless of chroma-reference status.
    uint16_t coded_area_sb_cb_offset_uv;

    uint16_t tile_group_index;
    uint16_t tile_index;
    uint32_t coded_sb_count;
} EncDecContext;

/**************************************
 * Extern Function Declarations
 **************************************/
SvtErrorType svt_aom_enc_dec_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                          int tasks_index);

SvtErrorType svt_aom_mode_decision_kernel_iter(void* context);
void*        svt_aom_mode_decision_kernel(void* input_ptr);

#ifdef __cplusplus
}
#endif

// Computes the SSIM score from the five per-block integer sums (used by the C and
// SIMD svt_ssim_* kernels).
double svt_aom_similarity(uint32_t sum_s, uint32_t sum_r, uint32_t sum_sq_s, uint32_t sum_sq_r, uint32_t sum_sxr,
                          int count, uint32_t bd);
#endif // enc_dec_process_h
