/*
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include "av1me.h"
#include "mcomp.h"
#include "utility.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "aom_dsp_rtcd.h"
#include "md_process.h"
#include "adaptive_mv_pred.h"
#include "definitions.h"
#include "avm_compat/av2/common/mvref_common.h"

AomVarianceFnPtr svt_aom_mefn_ptr[SV1_BLOCK_SIZES_ALL];

void init_fn_ptr(void) {
#if CONFIG_ENABLE_HIGH_BIT_DEPTH
#define BFP0(w, h)                                                                         \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].sdf       = svt_aom_sad##w##x##h;                \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].vf        = svt_aom_variance##w##x##h;           \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].vf_hbd_10 = svt_aom_highbd_10_variance##w##x##h; \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].svf       = svt_aom_sub_pixel_variance##w##x##h; \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].sdx4df    = svt_aom_sad##w##x##h##x4d;
#else
#define BFP0(w, h)                                                                      \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].sdf    = svt_aom_sad##w##x##h;                \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].vf     = svt_aom_variance##w##x##h;           \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].svf    = svt_aom_sub_pixel_variance##w##x##h; \
    svt_aom_mefn_ptr[SV1_BLOCK_##w##X##h].sdx4df = svt_aom_sad##w##x##h##x4d;
#endif
    BFP0(4, 16)
    BFP0(16, 4)
    BFP0(8, 32)
    BFP0(32, 8)
    BFP0(16, 64)
    BFP0(64, 16)
    BFP0(128, 128)
    BFP0(128, 64)
    BFP0(64, 128)
    BFP0(32, 16)
    BFP0(16, 32)
    BFP0(64, 32)
    BFP0(32, 64)
    BFP0(32, 32)
    BFP0(64, 64)
    BFP0(16, 16)
    BFP0(16, 8)
    BFP0(8, 16)
    BFP0(8, 8)
    BFP0(8, 4)
    BFP0(4, 8)
    BFP0(4, 4)
}

static INLINE const uint8_t* get_buf_from_mv(const Buf2D* buf, const Mv* mv) {
    return &buf->buf[mv->y * buf->stride + mv->x];
}

void svt_av2_set_mv_search_range(MvLimits* mv_limits, const Mv* mv) {
    int col_min = (mv->x >> 3) - SV1_MAX_FULL_PEL_VAL + !!(mv->x & 7);
    int row_min = (mv->y >> 3) - SV1_MAX_FULL_PEL_VAL + !!(mv->y & 7);
    int col_max = (mv->x >> 3) + SV1_MAX_FULL_PEL_VAL;
    int row_max = (mv->y >> 3) + SV1_MAX_FULL_PEL_VAL;

    col_min = AOMMAX(col_min, (MV_LOW >> 3) + 1);
    row_min = AOMMAX(row_min, (MV_LOW >> 3) + 1);
    col_max = AOMMIN(col_max, (MV_UPP >> 3) - 1);
    row_max = AOMMIN(row_max, (MV_UPP >> 3) - 1);

    // Get intersection of UMV window and valid MV window to reduce # of checks
    // in diamond search.
    if (mv_limits->col_min < col_min) {
        mv_limits->col_min = col_min;
    }
    if (mv_limits->col_max > col_max) {
        mv_limits->col_max = col_max;
    }
    if (mv_limits->row_min < row_min) {
        mv_limits->row_min = row_min;
    }
    if (mv_limits->row_max > row_max) {
        mv_limits->row_max = row_max;
    }
}

#define PIXEL_TRANSFORM_ERROR_SCALE 4

int svt_aom_mv_err_cost_light(const Mv* mv, const Mv* ref) {
    const uint32_t factor     = 50;
    const uint32_t absmvdiffx = ABS(mv->x - ref->x);
    const uint32_t absmvdiffy = ABS(mv->y - ref->y);
    const uint32_t mv_rate    = 1296 + (factor * (absmvdiffx + absmvdiffy));
    return mv_rate;
}

static int mvsad_err_cost_light(const Mv* mv, const Mv* ref) {
    const uint32_t factor     = 50;
    const uint32_t absmvdiffx = ABS(mv->x - ref->x) * 8;
    const uint32_t absmvdiffy = ABS(mv->y - ref->y) * 8;
    const uint32_t mv_rate    = 1296 + (factor * (absmvdiffx + absmvdiffy));
    return mv_rate;
}

int svt_aom_mv_err_cost(const Mv* mv, const Mv* ref, const int* mvjcost, const int* mvcost[2], int error_per_bit) {
    if (mvcost) {
        const Mv diff = (Mv){{mv->x - ref->x, mv->y - ref->y}};
        return (int)ROUND_POWER_OF_TWO_64(
            (int64_t)svt_mv_cost(&diff, mvjcost, mvcost) * error_per_bit,
            RDDIV_BITS + AV2_PROB_COST_SHIFT - RD_EPB_SHIFT + PIXEL_TRANSFORM_ERROR_SCALE);
    }
    return 0;
}

static int mvsad_err_cost(const IntraBcContext* x, const Mv* mv, const Mv* ref, int sad_per_bit) {
    if (x->approx_inter_rate) {
        return mvsad_err_cost_light(mv, ref);
    }
    const Mv diff = (Mv){{(mv->x - ref->x) * 8, (mv->y - ref->y) * 8}};
    return ROUND_POWER_OF_TWO(
        (unsigned)svt_mv_cost(&diff, x->nmv_vec_cost, (const int* const*)x->mv_cost_stack) * sad_per_bit,
        AV2_PROB_COST_SHIFT);
}

void svt_av2_init3smotion_compensation(SearchSiteConfig* cfg, int stride) {
    int len, ss_count = 1;

    cfg->ss[0].mv.as_int = 0;
    cfg->ss[0].offset    = 0;

    for (len = SV1_MAX_FIRST_STEP; len > 0; len /= 2) {
        // Generate offsets for 8 search sites per step.
        const Mv ss_mvs[8] = {{{0, -len}},
                              {{0, len}},
                              {{-len, 0}},
                              {{len, 0}},
                              {{-len, -len}},
                              {{len, -len}},
                              {{-len, len}},
                              {{len, len}}};
        int      i;
        for (i = 0; i < 8; ++i) {
            SearchSite* const ss = &cfg->ss[ss_count++];
            ss->mv               = ss_mvs[i];
            ss->offset           = ss->mv.y * stride + ss->mv.x;
        }
    }

    cfg->ss_count          = ss_count;
    cfg->searches_per_step = 8;
}

static INLINE int is_mv_in(const MvLimits* mv_limits, const Mv* mv) {
    return (mv->x >= mv_limits->col_min) && (mv->x <= mv_limits->col_max) && (mv->y >= mv_limits->row_min) &&
        (mv->y <= mv_limits->row_max);
}

int svt_av2_get_mvpred_var(const IntraBcContext* x, const Mv* best_mv, const Mv* center_mv, const AomVarianceFnPtr* vfp,
                           int use_mvcost) {
    const Buf2D* const what    = &x->plane[0].src;
    const Buf2D* const in_what = &x->xdplane[0].pre[0];
    const Mv           mv      = {{best_mv->x * 8, best_mv->y * 8}};
    unsigned int       unused;
    // TODO: Update mv_bit_cost function
    return vfp->vf(what->buf, what->stride, get_buf_from_mv(in_what, best_mv), in_what->stride, &unused) +
        (use_mvcost ? svt_aom_mv_err_cost_light(&mv, center_mv) : 0);
}

// Exhaustive motion search around a given centre position with a given
// step size.
static int exhaustive_mesh_search(IntraBcContext* x, Mv* ref_mv, Mv* best_mv, int range, int step, int sad_per_bit,
                                  const AomVarianceFnPtr* fn_ptr, const Mv* center_mv) {
    const Buf2D* const what       = &x->plane[0].src;
    const Buf2D* const in_what    = &x->xdplane[0].pre[0];
    Mv                 fcenter_mv = {.as_int = center_mv->as_int};
    unsigned int       best_sad   = INT_MAX;
    int                r, c, i;
    int                start_col, end_col, start_row, end_row;
    int                col_step = (step > 1) ? step : 4;

    assert(step >= 1);

    SV1_clamp_mv(&fcenter_mv, x->mv_limits.col_min, x->mv_limits.col_max, x->mv_limits.row_min, x->mv_limits.row_max);
    *best_mv = fcenter_mv;
    best_sad = fn_ptr->sdf(what->buf, what->stride, get_buf_from_mv(in_what, &fcenter_mv), in_what->stride) +
        mvsad_err_cost(x, &fcenter_mv, ref_mv, sad_per_bit);
    start_row = AOMMAX(-range, x->mv_limits.row_min - fcenter_mv.y);
    start_col = AOMMAX(-range, x->mv_limits.col_min - fcenter_mv.x);
    end_row   = AOMMIN(range, x->mv_limits.row_max - fcenter_mv.y);
    end_col   = AOMMIN(range, x->mv_limits.col_max - fcenter_mv.x);

    for (r = start_row; r <= end_row; r += step) {
        for (c = start_col; c <= end_col; c += col_step) {
            // Step > 1 means we are not checking every location in this pass.
            if (step > 1) {
                const Mv     mv  = {{fcenter_mv.x + c, fcenter_mv.y + r}};
                unsigned int sad = fn_ptr->sdf(what->buf, what->stride, get_buf_from_mv(in_what, &mv), in_what->stride);
                if (sad < best_sad) {
                    sad += mvsad_err_cost(x, &mv, ref_mv, sad_per_bit);
                    if (sad < best_sad) {
                        best_sad          = sad;
                        x->second_best_mv = *best_mv;
                        *best_mv          = mv;
                    }
                }
            } else {
                // 4 sads in a single call if we are checking every location
                if (c + 3 <= end_col) {
                    unsigned int   sads[4];
                    const uint8_t* addrs[4];
                    for (i = 0; i < 4; ++i) {
                        const Mv mv = {{fcenter_mv.x + c + i, fcenter_mv.y + r}};
                        addrs[i]    = get_buf_from_mv(in_what, &mv);
                    }
                    fn_ptr->sdx4df(what->buf, what->stride, addrs, in_what->stride, sads);

                    for (i = 0; i < 4; ++i) {
                        if (sads[i] < best_sad) {
                            const Mv           mv  = {{fcenter_mv.x + c + i, fcenter_mv.y + r}};
                            const unsigned int sad = sads[i] + mvsad_err_cost(x, &mv, ref_mv, sad_per_bit);
                            if (sad < best_sad) {
                                best_sad          = sad;
                                x->second_best_mv = *best_mv;
                                *best_mv          = mv;
                            }
                        }
                    }
                } else {
                    for (i = 0; i < end_col - c; ++i) {
                        const Mv     mv  = {{fcenter_mv.x + c + i, fcenter_mv.y + r}};
                        unsigned int sad = fn_ptr->sdf(
                            what->buf, what->stride, get_buf_from_mv(in_what, &mv), in_what->stride);
                        if (sad < best_sad) {
                            sad += mvsad_err_cost(x, &mv, ref_mv, sad_per_bit);
                            if (sad < best_sad) {
                                best_sad          = sad;
                                x->second_best_mv = *best_mv;
                                *best_mv          = mv;
                            }
                        }
                    }
                }
            }
        }
    }

    return best_sad;
}

int svt_av2_diamond_search_sad_c(IntraBcContext* x, const SearchSiteConfig* cfg, Mv* ref_mv, Mv* best_mv,
                                 int search_param, int sad_per_bit, int* num00, const AomVarianceFnPtr* fn_ptr,
                                 const Mv* center_mv) {
    int i, j, step;

    uint8_t*       what        = x->plane[0].src.buf;
    const int      what_stride = x->plane[0].src.stride;
    const uint8_t* in_what;
    const int      in_what_stride = x->xdplane[0].pre[0].stride;
    const uint8_t* best_address;

    unsigned int bestsad;
    int          best_site = 0;
    int          last_site = 0;

    int ref_row;
    int ref_col;

    // search_param determines the length of the initial step and hence the number
    // of iterations.
    // 0 = initial step (SV1_MAX_FIRST_STEP) pel
    // 1 = (SV1_MAX_FIRST_STEP/2) pel,
    // 2 = (SV1_MAX_FIRST_STEP/4) pel...
    const SearchSite* ss        = &cfg->ss[search_param * cfg->searches_per_step];
    const int         tot_steps = (cfg->ss_count / cfg->searches_per_step) - search_param;

    const Mv fcenter_mv = {{center_mv->x >> 3, center_mv->y >> 3}};
    SV1_clamp_mv(ref_mv, x->mv_limits.col_min, x->mv_limits.col_max, x->mv_limits.row_min, x->mv_limits.row_max);
    ref_row    = ref_mv->y;
    ref_col    = ref_mv->x;
    *num00     = 0;
    best_mv->y = ref_row;
    best_mv->x = ref_col;

    // Work out the start point for the search
    in_what      = x->xdplane[0].pre[0].buf + ref_row * in_what_stride + ref_col;
    best_address = in_what;

    // Check the starting position
    bestsad = fn_ptr->sdf(what, what_stride, in_what, in_what_stride) +
        mvsad_err_cost(x, best_mv, &fcenter_mv, sad_per_bit);

    i = 1;

    for (step = 0; step < tot_steps; step++) {
        int all_in = 1;

        // All_in is true if every one of the points we are checking are within
        // the bounds of the image.
        all_in &= ((best_mv->y + ss[i].mv.y) > x->mv_limits.row_min);
        all_in &= ((best_mv->y + ss[i + 1].mv.y) < x->mv_limits.row_max);
        all_in &= ((best_mv->x + ss[i + 2].mv.x) > x->mv_limits.col_min);
        all_in &= ((best_mv->x + ss[i + 3].mv.x) < x->mv_limits.col_max);

        // If all the pixels are within the bounds we don't check whether the
        // search point is valid in this loop,  otherwise we check each point
        // for validity..
        if (all_in) {
            unsigned int sad_array[4];

            for (j = 0; j < cfg->searches_per_step; j += 4) {
                unsigned char const* block_offset[4];

                for (int t = 0; t < 4; t++) {
                    block_offset[t] = ss[i + t].offset + best_address;
                }

                fn_ptr->sdx4df(what, what_stride, block_offset, in_what_stride, sad_array);

                for (int t = 0; t < 4; t++, i++) {
                    if (sad_array[t] < bestsad) {
                        const Mv this_mv = {{best_mv->x + ss[i].mv.x, best_mv->y + ss[i].mv.y}};
                        sad_array[t] += mvsad_err_cost(x, &this_mv, &fcenter_mv, sad_per_bit);
                        if (sad_array[t] < bestsad) {
                            bestsad   = sad_array[t];
                            best_site = i;
                        }
                    }
                }
            }
        } else {
            for (j = 0; j < cfg->searches_per_step; j++) {
                // Trap illegal vectors
                const Mv this_mv = {{best_mv->x + ss[i].mv.x, best_mv->y + ss[i].mv.y}};

                if (is_mv_in(&x->mv_limits, &this_mv)) {
                    const uint8_t* const check_here = ss[i].offset + best_address;
                    unsigned int         thissad    = fn_ptr->sdf(what, what_stride, check_here, in_what_stride);

                    if (thissad < bestsad) {
                        thissad += mvsad_err_cost(x, &this_mv, &fcenter_mv, sad_per_bit);
                        if (thissad < bestsad) {
                            bestsad   = thissad;
                            best_site = i;
                        }
                    }
                }
                i++;
            }
        }
        if (best_site != last_site) {
            x->second_best_mv = *best_mv;
            best_mv->y += ss[best_site].mv.y;
            best_mv->x += ss[best_site].mv.x;
            best_address += ss[best_site].offset;
            last_site = best_site;
#if defined(NEW_DIAMOND_SEARCH)
            while (1) {
                const Mv this_mv = {{best_mv->x + ss[best_site].mv.x, best_mv->y + ss[best_site].mv.y}};
                if (is_mv_in(&x->mv_limits, &this_mv)) {
                    const uint8_t* const check_here = ss[best_site].offset + best_address;
                    unsigned int         thissad    = fn_ptr->sdf(what, what_stride, check_here, in_what_stride);
                    if (thissad < bestsad) {
                        thissad += mvsad_err_cost(x, &this_mv, &fcenter_mv, sad_per_bit);
                        if (thissad < bestsad) {
                            bestsad = thissad;
                            best_mv->y += ss[best_site].mv.y;
                            best_mv->x += ss[best_site].mv.x;
                            best_address += ss[best_site].offset;
                            continue;
                        }
                    }
                }
                break;
            }
#endif
        } else if (best_address == in_what) {
            (*num00)++;
        }
    }
    return bestsad;
}

static int svt_av2_refining_search_sad(IntraBcContext* x, Mv* ref_mv, int error_per_bit, int search_range,
                                       const AomVarianceFnPtr* fn_ptr, const Mv* center_mv) {
    const Mv           neighbors[4] = {{{0, -1}}, {{-1, 0}}, {{1, 0}}, {{0, 1}}};
    const Buf2D* const what         = &x->plane[0].src;
    const Buf2D* const in_what      = &x->xdplane[0].pre[0];
    const Mv           fcenter_mv   = {{center_mv->x >> 3, center_mv->y >> 3}};
    const uint8_t*     best_address = get_buf_from_mv(in_what, ref_mv);
    unsigned int       best_sad     = fn_ptr->sdf(what->buf, what->stride, best_address, in_what->stride) +
        mvsad_err_cost(x, ref_mv, &fcenter_mv, error_per_bit);
    for (int i = 0; i < search_range; i++) {
        int       best_site = -1;
        const int all_in    = (ref_mv->y - 1) > x->mv_limits.row_min && (ref_mv->y + 1) < x->mv_limits.row_max &&
            (ref_mv->x - 1) > x->mv_limits.col_min && (ref_mv->x + 1) < x->mv_limits.col_max;

        if (all_in) {
            unsigned int         sads[4];
            const uint8_t* const positions[4] = {
                best_address - in_what->stride, best_address - 1, best_address + 1, best_address + in_what->stride};

            fn_ptr->sdx4df(what->buf, what->stride, positions, in_what->stride, sads);

            for (int j = 0; j < 4; ++j) {
                if (sads[j] < best_sad) {
                    const Mv mv = {{ref_mv->x + neighbors[j].x, ref_mv->y + neighbors[j].y}};
                    sads[j] += mvsad_err_cost(x, &mv, &fcenter_mv, error_per_bit);
                    if (sads[j] < best_sad) {
                        best_sad  = sads[j];
                        best_site = j;
                    }
                }
            }
        } else {
            for (int j = 0; j < 4; ++j) {
                const Mv mv = {{ref_mv->x + neighbors[j].x, ref_mv->y + neighbors[j].y}};

                if (is_mv_in(&x->mv_limits, &mv)) {
                    unsigned int sad = fn_ptr->sdf(
                        what->buf, what->stride, get_buf_from_mv(in_what, &mv), in_what->stride);
                    if (sad < best_sad) {
                        sad += mvsad_err_cost(x, &mv, &fcenter_mv, error_per_bit);
                        if (sad < best_sad) {
                            best_sad  = sad;
                            best_site = j;
                        }
                    }
                }
            }
        }

        if (best_site == -1) {
            break;
        } else {
            x->second_best_mv = *ref_mv;
            ref_mv->y += neighbors[best_site].y;
            ref_mv->x += neighbors[best_site].x;
            best_address = get_buf_from_mv(in_what, ref_mv);
        }
    }

    return best_sad;
}

/* do_refine: If last step (1-away) of n-step search doesn't pick the center
              point as the best match, we will do a final 1-away diamond
              refining search  */
static int full_pixel_diamond(PictureControlSet* pcs, IntraBcContext /*MACROBLOCK*/* x, Mv* mvp_full, int step_param,
                              int sadpb, int further_steps, int do_refine, int* cost_list,
                              const AomVarianceFnPtr* fn_ptr, const Mv* ref_mv) {
    Mv  temp_mv;
    int thissme, n, num00 = 0;
    (void)cost_list;
    /*int bestsme = cpi->diamond_search_sad(x, &cpi->ss_cfg, mvp_full, &temp_mv,
                                        step_param, sadpb, &n, fn_ptr, ref_mv);*/
    int bestsme = svt_av2_diamond_search_sad_c(
        x, &pcs->ss_cfg, mvp_full, &temp_mv, step_param, sadpb, &n, fn_ptr, ref_mv);

    if (bestsme < INT_MAX) {
        bestsme = svt_av2_get_mvpred_var(x, &temp_mv, ref_mv, fn_ptr, 1);
    }
    x->best_mv = temp_mv;

    // If there won't be more n-step search, check to see if refining search is
    // needed.
    if (n > further_steps) {
        do_refine = 0;
    }

    while (n < further_steps) {
        ++n;

        if (num00) {
            num00--;
        } else {
            /*thissme = cpi->diamond_search_sad(x, &cpi->ss_cfg, mvp_full, &temp_mv,
                                        step_param + n, sadpb, &num00, fn_ptr,
                                        ref_mv);*/
            thissme = svt_av2_diamond_search_sad_c(
                x, &pcs->ss_cfg, mvp_full, &temp_mv, step_param + n, sadpb, &num00, fn_ptr, ref_mv);

            if (thissme < INT_MAX) {
                thissme = svt_av2_get_mvpred_var(x, &temp_mv, ref_mv, fn_ptr, 1);
            }

            // check to see if refining search is needed.
            if (num00 > further_steps - n) {
                do_refine = 0;
            }

            if (thissme < bestsme) {
                bestsme    = thissme;
                x->best_mv = temp_mv;
            }
        }
    }

    // final 1-away diamond refining search
    if (do_refine) {
        const int search_range = 8;
        Mv        best_mv      = x->best_mv;
        thissme                = svt_av2_refining_search_sad(x, &best_mv, sadpb, search_range, fn_ptr, ref_mv);
        if (thissme < INT_MAX) {
            thissme = svt_av2_get_mvpred_var(x, &best_mv, ref_mv, fn_ptr, 1);
        }
        if (thissme < bestsme) {
            bestsme    = thissme;
            x->best_mv = best_mv;
        }
    }

    // Return cost list.
    /* if (cost_list) {
    calc_int_cost_list(x, ref_mv, sadpb, fn_ptr, &x->best_mv.as_mv, cost_list);
  }*/
    return bestsme;
}

#define MIN_RANGE 7
#define MAX_RANGE 256
#define MIN_INTERVAL 1

// Runs an limited range exhaustive mesh search using a pattern set
// according to the encode speed profile.
static int intrabc_full_pixel_exhaustive(PictureControlSet* pcs, IntraBcContext* x, const Mv* center_mv, int sadpb,
                                         const AomVarianceFnPtr* fn_ptr, const Mv* ref_mv, Mv* dst_mv) {
    const IntrabcCtrls* ctrls = &pcs->ppcs->intrabc_ctrls;

    Mv search_mv = *center_mv;
    Mv ref_mv_fp = {{ref_mv->x >> 3, ref_mv->y >> 3}};

    int range     = ctrls->mesh_patterns[0].range;
    int interval  = ctrls->mesh_patterns[0].interval;
    int best_cost = INT_MAX;

    // Validate parameters
    if (range < MIN_RANGE || range > MAX_RANGE || interval < MIN_INTERVAL || interval > range) {
        return INT_MAX;
    }

    const int base_interval_div = range / interval;

    // Adapt search range based on center MV magnitude
    int mv_mag = AOMMAX(abs(search_mv.x), abs(search_mv.y));
    range      = AOMMAX(range, (5 * mv_mag) / 4);
    range      = AOMMIN(range, MAX_RANGE);
    interval   = AOMMAX(interval, range / base_interval_div);

    // Initial coarse search
    best_cost = exhaustive_mesh_search(x, &ref_mv_fp, &search_mv, range, interval, sadpb, fn_ptr, &search_mv);

    // Progressive refinement
    if (interval > MIN_INTERVAL && range > MIN_RANGE) {
        for (int i = 1; i < MAX_MESH_STEP; i++) {
            const MeshPattern* pattern = &ctrls->mesh_patterns[i];

            if (pattern->range == 0) {
                break;
            }

            best_cost = exhaustive_mesh_search(
                x, &ref_mv_fp, &search_mv, pattern->range, pattern->interval, sadpb, fn_ptr, &search_mv);

            if (pattern->interval == 1) {
                break;
            }
        }
    }

    // Final cost evaluation
    if (best_cost < INT_MAX) {
        best_cost = svt_av2_get_mvpred_var(x, &search_mv, ref_mv, fn_ptr, 1);
    }

    *dst_mv = search_mv;

    return best_cost;
}

void svt_av2_intrabc_hash_search(PictureControlSet* pcs, IntraBcContext* x, BlockSize bsize, int x_pos, int y_pos,
                                 const Mv* ref_mv, int intra, const AomVarianceFnPtr* fn_ptr, int* best_hash_cost,
                                 Mv* best_hash_mv, const AV2_COMMON* av2cm, const MACROBLOCKD* av2xd) {
    const int block_width  = SV1_block_size_wide[bsize];
    const int block_height = SV1_block_size_high[bsize];

    if (block_width != block_height || block_width > pcs->ppcs->intrabc_ctrls.max_block_size_hash) {
        return;
    }

    uint8_t* src_buf    = x->plane[0].src.buf;
    int      src_stride = x->plane[0].src.stride;

    uint32_t hash_value1, hash_value2;

    svt_av2_get_block_hash_value(src_buf, src_stride, block_width, &hash_value1, &hash_value2, 0, pcs, x);

    HashTable* ref_frame_hash = &pcs->hash_table;
    int        count          = svt_av2_hash_table_count(ref_frame_hash, hash_value1);

    if (count <= (intra ? 1 : 0)) {
        return;
    }

    Iterator iterator = svt_av2_hash_get_first_iterator(ref_frame_hash, hash_value1);

    const int mi_col = x_pos / MI_SIZE;
    const int mi_row = y_pos / MI_SIZE;

    for (int i = 0; i < count; i++, svt_aom_iterator_increment(&iterator)) {
        BlockHash ref_block_hash = *(BlockHash*)(svt_aom_iterator_get(&iterator));

        if (hash_value2 != ref_block_hash.hash_value2) {
            continue;
        }

        if (intra) {
            Mv dv = {{8 * (ref_block_hash.x - x_pos), 8 * (ref_block_hash.y - y_pos)}};

            const MV dv_av2 = {(MV_COMP_DATA_TYPE)dv.y, (MV_COMP_DATA_TYPE)dv.x};
            if (!av2_is_dv_valid(dv_av2,
                                 av2cm,
                                 av2xd,
                                 mi_row,
                                 mi_col,
                                 av1_to_av2_bsize[bsize],
                                 av2cm->mib_size_log2)) { // AV2: mib_size_log2 (SB size in MI), not seq sb_size_log2
                continue;
            }
        }

        Mv hash_mv = {{ref_block_hash.x - x_pos, ref_block_hash.y - y_pos}};

        if (!is_mv_in(&x->mv_limits, &hash_mv)) {
            continue;
        }

        int ref_cost = svt_av2_get_mvpred_var(x, &hash_mv, ref_mv, fn_ptr, 1);

        if (ref_cost < *best_hash_cost) {
            *best_hash_cost = ref_cost;
            *best_hash_mv   = hash_mv;
        }
    }
}

int svt_av2_full_pixel_search(PictureControlSet* pcs, IntraBcContext* x, BlockSize bsize, Mv* mvp_full, int step_param,
                              int error_per_bit, int* cost_list, const Mv* ref_mv) {
    const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[bsize];
    int                     var    = 0;

    // Initialize cost list if requested
    if (cost_list) {
        for (int i = 0; i < 5; i++) {
            cost_list[i] = INT_MAX;
        }
    }

    // Primary diamond search
    var = full_pixel_diamond(pcs,
                             x,
                             mvp_full,
                             step_param,
                             error_per_bit,
                             SV1_MAX_MVSEARCH_STEPS - 1 - step_param,
                             1,
                             cost_list,
                             fn_ptr,
                             ref_mv);

    // Decide whether to run exhaustive refinement
    bool run_mesh_search = 0;

    int exhaustive_mesh_thresh = (int)pcs->ppcs->intrabc_ctrls.exhaustive_mesh_thresh;

    // Scale threshold by block size
    exhaustive_mesh_thresh >>= 10 - (SV1_mi_size_wide_log2[bsize] + SV1_mi_size_high_log2[bsize]);

    if (var > exhaustive_mesh_thresh) {
        run_mesh_search = 1;
    }
    const int32_t full_pel_mv_diff = MAX(abs(mvp_full->x - x->best_mv.x), abs(mvp_full->y - x->best_mv.y));
    if (full_pel_mv_diff <= pcs->ppcs->intrabc_ctrls.mesh_search_mv_diff_threshold) {
        run_mesh_search = 0;
    }
    // Exhaustive (Mesh) Search
    if (run_mesh_search) {
        int var_ex;
        Mv  mv_ex;

        var_ex = intrabc_full_pixel_exhaustive(pcs, x, &x->best_mv, error_per_bit, fn_ptr, ref_mv, &mv_ex);

        if (var_ex < var) {
            x->best_mv = mv_ex;
        }
    }

    return 0;
}
