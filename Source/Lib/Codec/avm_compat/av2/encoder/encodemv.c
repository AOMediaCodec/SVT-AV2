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

#include <assert.h>

#include "../common/cost.h"
#include "../common/entropymv.h"
#include "encodemv.h"

void av2_build_vq_amvd_nmv_cost_table(MvCosts *mv_costs,
                                      const nmv_context *ctx) {
    int amvd_joints_costs[MV_JOINTS];
    int amvd_indices_costs[2][MAX_AMVD_INDEX];

    av2_cost_tokens_from_cdf(amvd_joints_costs, ctx->amvd_joints_cdf, MV_JOINTS,
                             NULL);
    for (int i = 0; i < 2; i++) {
        av2_cost_tokens_from_cdf(amvd_indices_costs[i],
                                 ctx->comps[i].amvd_indices_cdf, MAX_AMVD_INDEX,
                                 NULL);
        mv_costs->amvd_index_sign_cost[i][0] = av2_cost_literal(1);
        mv_costs->amvd_index_sign_cost[i][1] = av2_cost_literal(1);
    }

    for (int row_index = 0; row_index <= MAX_AMVD_INDEX; row_index++) {
        for (int col_index = 0; col_index <= MAX_AMVD_INDEX; col_index++) {
            mv_costs->amvd_index_mag_cost[row_index][col_index] = 0;

            // In current AMVD encoder, one of the row_index or col_index has to be 0
            if (row_index && col_index) continue;
            const Mv mv_diff_index = { .y = row_index, .x = col_index };
            const MV_JOINT_TYPE j = av2_get_mv_joint(&mv_diff_index);
            assert(j < MV_JOINTS);
            mv_costs->amvd_index_mag_cost[row_index][col_index] +=
                amvd_joints_costs[j];
            int code_row = mv_joint_vertical(j);
            int code_col = mv_joint_horizontal(j);

            if (code_row) {
                const int sign = mv_diff_index.y < 0;
                const int mag = sign ? -mv_diff_index.y : mv_diff_index.y;
                assert(mag <= MAX_AMVD_INDEX);
                assert(mag > 0);
                mv_costs->amvd_index_mag_cost[row_index][col_index] +=
                    amvd_indices_costs[0][mag - 1];
            }
            if (code_col) {
                const int sign = mv_diff_index.x < 0;
                const int mag = sign ? -mv_diff_index.x : mv_diff_index.x;
                assert(mag <= MAX_AMVD_INDEX);
                assert(mag > 0);
                // supress GCC warning on older versions
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
                mv_costs->amvd_index_mag_cost[row_index][col_index] +=
                    amvd_indices_costs[1][mag - 1];
#pragma GCC diagnostic pop
            }
        }
    }
}

void av2_build_vq_nmv_cost_table(MvCosts *mv_costs, const nmv_context *ctx,
                                 MvSubpelPrecision precision,
                                 IntraBCMvCosts *dv_costs, int is_ibc) {
    int joint_shell_set_cost[2];
    int joint_shell_class_cost_0[FIRST_SHELL_CLASS];
    int joint_shell_class_cost_1[SECOND_SHELL_CLASS];

    int joint_shell_last_two_classes_cost[2];

    int shell_offset_low_class_cost[2][2];

    int shell_offset_class2_cost[2];

    int shell_offset_other_class_cost[NUM_CTX_CLASS_OFFSETS][SHELL_INT_OFFSET_BIT]
                                     [2];

    assert(IMPLIES(is_ibc, dv_costs != NULL));

    int *shell_cost = is_ibc ? dv_costs->dv_joint_shell_cost[precision]
                             : mv_costs->nmv_joint_shell_cost[precision];

    int start_lsb = (MV_PRECISION_ONE_EIGHTH_PEL - precision);

    // Symbols related to shell index
    av2_cost_tokens_from_cdf(joint_shell_set_cost, ctx->joint_shell_set_cdf, 2,
                             NULL);
    av2_cost_tokens_from_cdf(joint_shell_class_cost_0,
                             ctx->joint_shell_class_cdf_0[precision],
                             FIRST_SHELL_CLASS, NULL);
    av2_cost_tokens_from_cdf(joint_shell_class_cost_1,
                             ctx->joint_shell_class_cdf_1[precision],
                             SECOND_SHELL_CLASS, NULL);

    if (precision == MV_PRECISION_ONE_EIGHTH_PEL) {
        av2_cost_tokens_from_cdf(joint_shell_last_two_classes_cost,
                                 ctx->joint_shell_last_two_classes_cdf, 2, NULL);
    }

    for (int i = 0; i < 2; i++) {
        av2_cost_tokens_from_cdf(shell_offset_low_class_cost[i],
                                 ctx->shell_offset_low_class_cdf[i], 2, NULL);
    }
    av2_cost_tokens_from_cdf(shell_offset_class2_cost,
                             ctx->shell_offset_class2_cdf, 2, NULL);
    for (int j = 0; j < NUM_CTX_CLASS_OFFSETS; j++) {
        for (int i = 0; i < SHELL_INT_OFFSET_BIT; i++) {
            av2_cost_tokens_from_cdf(shell_offset_other_class_cost[j][i],
                                     ctx->shell_offset_other_class_cdf[j][i], 2,
                                     NULL);
        }
    }
    int col_mv_greater_flags_cost[NUM_CTX_COL_MV_GTX][2];
    for (int i = 0; i < NUM_CTX_COL_MV_GTX; i++) {
        av2_cost_tokens_from_cdf(col_mv_greater_flags_cost[i],
                                 ctx->col_mv_greater_flags_cdf[i], 2, NULL);
    }

    for (int i = 0; i < NUM_CTX_COL_MV_INDEX; i++) {
        av2_cost_tokens_from_cdf(is_ibc
                                     ? dv_costs->dv_col_mv_index_cost[precision][i]
                                     : mv_costs->col_mv_index_cost[precision][i],
                                 ctx->col_mv_index_cdf[i], 2, NULL);
    }

    if (is_ibc) {
        for (int i = 0; i < 2; i++) {
            dv_costs->dv_sign_cost[precision][i][0] = av2_cost_literal(1);
            dv_costs->dv_sign_cost[precision][i][1] = av2_cost_literal(1);
        }
    }

    if (!is_ibc) {
        for (int i = 0; i < 2; i++) {
            mv_costs->nmv_sign_cost[i][0] = av2_cost_literal(1);
            mv_costs->nmv_sign_cost[i][1] = av2_cost_literal(1);
        }
    }

    int max_shell_idx = (2 * MV_MAX) >> start_lsb;

#ifndef NDEBUG
    const int num_mv_class = get_default_num_shell_class(precision);
#endif

    const int max_trunc_unary_value = MAX_COL_TRUNCATED_UNARY_VAL;
    for (int max_idx_bits = 1; max_idx_bits <= max_trunc_unary_value;
         max_idx_bits++) {
        for (int coded_col = 0; coded_col <= max_trunc_unary_value; coded_col++) {
            assert(max_idx_bits > 0);
            int cost = 0;
            for (int bit_idx = 0; bit_idx < max_idx_bits; ++bit_idx) {
                int context_index =
                    bit_idx < NUM_CTX_COL_MV_GTX ? bit_idx : NUM_CTX_COL_MV_GTX - 1;
                assert(context_index < NUM_CTX_COL_MV_GTX);
                cost += col_mv_greater_flags_cost[context_index][coded_col != bit_idx];
                if (coded_col == bit_idx) break;
            }
            if (is_ibc) {
                dv_costs->dv_col_mv_greater_flags_costs[precision][max_idx_bits]
                                                       [coded_col] = cost;
            } else {
                mv_costs
                    ->col_mv_greater_flags_costs[precision][max_idx_bits][coded_col] =
                    cost;
            }
        }
    }

    // Precompute all possible shell cost
    for (int shell_index = 0; shell_index <= max_shell_idx; shell_index++) {
        shell_cost[shell_index] = 0;
        int shell_cls_offset;
        const int shell_class =
            get_shell_class_with_precision(shell_index, &shell_cls_offset);
        const int check_num_mv_class = get_default_num_shell_class(precision);
        int num_mv_class_0, num_mv_class_1;
        split_num_shell_class(check_num_mv_class, &num_mv_class_0, &num_mv_class_1);
        if (shell_class < num_mv_class_0) {
            shell_cost[shell_index] += joint_shell_set_cost[0];
            shell_cost[shell_index] += joint_shell_class_cost_0[shell_class];
        } else {
            shell_cost[shell_index] += joint_shell_set_cost[1];
            if (precision == MV_PRECISION_ONE_EIGHTH_PEL) {
                const int map_shell_class = get_map_shell_class(shell_class);
                shell_cost[shell_index] +=
                    joint_shell_class_cost_1[map_shell_class - num_mv_class_0];
                if (shell_class >= MAX_NUM_SHELL_CLASS - 2) {
                    const int is_last_class = (shell_class == MAX_NUM_SHELL_CLASS - 1);
                    shell_cost[shell_index] +=
                        joint_shell_last_two_classes_cost[is_last_class];
                }
            } else {
                shell_cost[shell_index] +=
                    joint_shell_class_cost_1[shell_class - num_mv_class_0];
            }
        }
        assert(shell_class >= 0 && shell_class < num_mv_class);

        // Shell offset cost
        if (shell_class < 2) {
            assert(shell_cls_offset == 0 || shell_cls_offset == 1);
            shell_cost[shell_index] +=
                shell_offset_low_class_cost[shell_class][shell_cls_offset];

        } else if (shell_class == 2) {
            int max_idx_bits_local = 3;
            int coded_value = shell_cls_offset;
            for (int bit_idx = 0; bit_idx < max_idx_bits_local; ++bit_idx) {
                shell_cost[shell_index] +=
                    bit_idx ? av2_cost_literal(1)
                            : shell_offset_class2_cost[coded_value != bit_idx];

                if (coded_value == bit_idx) break;
            }
        } else {
            const int num_of_bits_for_this_offset = shell_class;
            assert(num_of_bits_for_this_offset <= SHELL_INT_OFFSET_BIT);
            for (int i = 0; i < num_of_bits_for_this_offset; ++i) {
                shell_cost[shell_index] +=
                    shell_offset_other_class_cost[0][i][(shell_cls_offset >> i) & 1];
            }
        }
    }
}

