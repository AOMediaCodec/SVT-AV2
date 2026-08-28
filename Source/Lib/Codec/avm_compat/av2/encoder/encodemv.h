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

#ifndef AVM_AV2_ENCODER_ENCODEMV_H_
#define AVM_AV2_ENCODER_ENCODEMV_H_

#include "../common/entropymv.h"
#include "../../avm_dsp/bitwriter.h"
#include "block.h"

#ifdef __cplusplus
extern "C" {
#endif
void av2_encode_mv(void* cpi, MV mv, avm_writer* w, nmv_context* mvctx, const MV mv_diff,
                   MvSubpelPrecision pb_mv_precision, int is_adaptive_mvd);
void av2_update_mv_stats(nmv_context* mvctx, const MV mv_diff, MvSubpelPrecision pb_mv_precision,
                         int is_adaptive_mvd);
void   av2_encode_dv(avm_writer* w, const MV* mv, const MV* ref, nmv_context* mvctx, MvSubpelPrecision pb_mv_precision);
int_mv av2_get_ref_mv_from_ext_stack(int ref_idx, const MV_REFERENCE_FRAME* ref_frame, int ref_mv_idx,
                                     const MB_MODE_INFO_EXT* mbmi_ext, const MB_MODE_INFO* mbmi);
int_mv av2_find_best_ref_mv_from_stack(const MB_MODE_INFO_EXT* mbmi_ext, const MB_MODE_INFO* mbmi,
                                       MV_REFERENCE_FRAME ref_frame, MvSubpelPrecision precision);
void svt_av2_build_vq_amvd_nmv_cost_table(MvCosts* mv_costs, const nmv_context* ctx);
void svt_av2_build_vq_nmv_cost_table(MvCosts* mv_costs, const nmv_context* ctx, MvSubpelPrecision precision,
                                     IntraBCMvCosts* dv_costs, int is_ibc);

int_mv av2_get_ref_mv(const MACROBLOCK* x, int ref_idx);
int_mv av2_get_ref_mv_from_stack(int ref_idx, const MV_REFERENCE_FRAME* ref_frame, int ref_mv_idx,
                                 /*const MB_MODE_INFO_EXT *mbmi_ext*/ const MACROBLOCKD* xd, const MB_MODE_INFO* mbmi);

static INLINE MV_JOINT_TYPE av2_get_mv_joint(const MV* mv) {
    // row:  Z  col:  Z  | MV_JOINT_ZERO   (0)
    // row:  Z  col: NZ  | MV_JOINT_HNZVZ  (1)
    // row: NZ  col:  Z  | MV_JOINT_HZVNZ  (2)
    // row: NZ  col: NZ  | MV_JOINT_HNZVNZ (3)
    return (!!mv->col) | ((!!mv->row) << 1);
}

// If n != 0, returns the floor of log base 2 of n. If n == 0, returns 0.
static INLINE uint8_t av2_log_in_base_2(unsigned int n) {
    // get_msb() is only valid when n != 0.
    return n == 0 ? 0 : get_msb(n);
}

// Get the shell class value from the shell_index and precision
static INLINE int get_shell_class_with_precision(const int shell_index, int* shell_cls_offset) {
    assert(shell_index >= 0);
    int shell_class = (shell_index < 2) ? 0 : (int)av2_log_in_base_2(shell_index);
    // Encode int shell offset
    const int shell_class_base_index = (shell_class == 0) ? 0 : (1 << (shell_class));
    *shell_cls_offset                = shell_index - shell_class_base_index;
    return shell_class;
}

static INLINE int get_map_shell_class(const int shell_class) {
    return shell_class >= MAX_NUM_SHELL_CLASS - 2 ? MAX_NUM_SHELL_CLASS - 2 : shell_class;
}

static INLINE int av2_check_newmv_joint_nonzero(const struct AV2Common* cm /*const AV2_COMMON *cm*/,
                                                MACROBLOCK* const       x) {
    (void)cm;
    MACROBLOCKD*          xd        = &x->e_mbd;
    MB_MODE_INFO*         mbmi      = xd->mi[0];
    const PREDICTION_MODE this_mode = mbmi->mode;

    if (this_mode == NEW_NEWMV || this_mode == NEW_NEWMV_OPTFLOW) {
        const int_mv ref_mv_0 = av2_get_ref_mv(x, 0);
        const int_mv ref_mv_1 = av2_get_ref_mv(x, 1);
        if (mbmi->mv[0].as_int == ref_mv_0.as_int || mbmi->mv[1].as_int == ref_mv_1.as_int) {
            return 0;
        }
    } else if (this_mode == NEAR_NEWMV || this_mode == NEAR_NEWMV_OPTFLOW) {
        const int_mv ref_mv_1 = av2_get_ref_mv(x, 1);

        if (mbmi->mv[1].as_int == ref_mv_1.as_int) {
            return 0;
        }
    } else if (this_mode == NEW_NEARMV || this_mode == NEW_NEARMV_OPTFLOW || is_joint_mvd_coding_mode(this_mode)) {
        const int_mv ref_mv_0 = av2_get_ref_mv(x, 0);
        if (mbmi->mv[0].as_int == ref_mv_0.as_int) {
            return 0;
        }
    } else if (this_mode == NEWMV || this_mode == WARP_NEWMV) {
        const int_mv ref_mv_0 = av2_get_ref_mv(x, 0);
        if (mbmi->mv[0].as_int == ref_mv_0.as_int) {
            return 0;
        }
    }
    return 1;
}

#ifdef __cplusplus
} // extern "C"
#endif

#endif // AVM_AV2_ENCODER_ENCODEMV_H_
