[Top level](../README.md)

# Sub-pel Motion Search and Interpolation Filter Search

## 1. Description of the algorithm

### Sub-pel interpolation in AV2

AV2 luma motion vectors have up to 1/8-pel precision. The frame MV precision
and the per-block precision (flexible MV resolution) are described in the
[MV prediction and coding appendix](Appendix-MV-Prediction-and-Coding.md).
The prediction of a translational inter block is built by separable
interpolation: a horizontal pass into an intermediate buffer, then a vertical
pass. Each pass uses an 8-tap kernel picked from a 1/16-sample phase table
(`Subpel_Filters`, AV2 spec section
[7.13.3.18, Block inter prediction process](https://av2.aomedia.org/v1.0.0/index.html#block_inter_prediction_process)).
Positions are computed with the motion vector scaling process (section
[7.13.3.17](https://av2.aomedia.org/v1.0.0/index.html#motion_vector_scaling_process)).
A zero fractional phase is a plain sample copy.

![csifsa_fig2](./img/csifsa_fig2.svg)

##### Figure 1. Full-pel, half-pel, quarter-pel and eighth-pel luma positions around a full-pel sample.

##### Table 1. AV2 interpolation filters.

| **Value** | **Spec name**   | **SVT-AV2 / AVM name** | **Use**                                                                                    |
| --------- | --------------- | ---------------------- | ------------------------------------------------------------------------------------------ |
| 0         | EIGHTTAP        | `EIGHTTAP_REGULAR`     | Switchable. Default filter.                                                                |
| 1         | EIGHTTAP_SMOOTH | `EIGHTTAP_SMOOTH`      | Switchable.                                                                                |
| 2         | EIGHTTAP_SHARP  | `MULTITAP_SHARP`       | Switchable. Forced for skip mode, optical flow refinement, refinemv and TIP blocks.        |
| 3         | BILINEAR        | `BILINEAR`             | Frame-level value only, not a per-block choice. SVT-AV2 never selects it for inter frames. |
| 4         | SWITCHABLE      | `SWITCHABLE`           | Frame-level value: the filter is signaled per block.                                       |

The kernels are the same as in AV1. When the block dimension in the filtered
direction is 4 or less, EIGHTTAP and EIGHTTAP_SHARP use the 4-tap regular
kernel and EIGHTTAP_SMOOTH uses the 4-tap smooth kernel.

AV2 has no dual filter. A block carries a single `interp_filter`, used for
both the horizontal and the vertical pass, and the AV1 `enable_dual_filter`
sequence flag no longer exists.

The decoder infers the filter without reading it in these cases
(section [5.20.7.6, Inter block mode info syntax](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)):

- EIGHTTAP_SHARP for skip mode, optical flow refinement (`use_optflow`),
  `use_refinemv` and TIP blocks.
- EIGHTTAP when `needs_interp_filter()` is 0: local warp, warp delta or
  extended warp motion modes, and GLOBALMV / GLOBAL_GLOBALMV blocks of at
  least 8x8.

### Encoder-side searches

The encoder chooses two things per inter candidate:

- **The sub-pel MV.** It refines a full-pel MV around its best integer
  position. The search compares predictions built with a short or long
  interpolation kernel; this kernel only serves the search and is not
  signaled.
- **The interpolation filter.** For a fixed MV, it compares the compliant
  switchable filters (regular, smooth, sharp) by RD cost and keeps the
  cheapest.

## 2. Implementation of the algorithm

### 2.1 Sub-pel search in mode decision

The open-loop ME (see [Open-Loop Motion Estimation](Appendix-Open-Loop-Motion-Estimation.md))
produces full-pel MVs from source pictures. Mode decision refines them against
the reconstructed references in `product_coding_loop.c`:

- **ME MVs.** `read_refine_me_mvs()` reads the ME MV of each reference,
  optionally refines it at full-pel (`md_me_refinement()`), then calls
  `md_subpel_search(SPEL_ME, ...)` when `md_subpel_me_ctrls.enabled` is set.
  The result is the ME candidate MV (`sub_me_mv`), and its error is used for
  reference pruning and PME (`fp_me_dist`, `post_subpel_me_mv_cost`). With
  `skip_pruned_refs` and MD reference pruning on, `read_refine_me_mvs()` stops
  at full-pel, and the sub-pel search runs after the pruning, only for the
  references that are kept (`md_subpel_me_unpruned_refs()`).
- **PME MVs.** The predictive ME (`pme_search()`) runs a full-pel search
  around the MV predictors, then calls `md_subpel_search(SPEL_PME, ...)`
  with `md_subpel_pme_ctrls`.

`md_subpel_search()` points the search at the reference of the block at the
bit depth of the encode: the 8-bit reference (`svt_aom_get_ref_pic8_buffer()`)
for 8-bit encodes, the 16-bit reference (`svt_aom_get_ref_pic16b_buffer()`)
for 10-bit encodes. The source views of the block are set at the start of
the block at the bit depth of MD (`setup_src_planes()`,
`adaptive_mv_pred.c`): the 8-bit views on `ppcs->enhanced_pic` for 8-bit
encodes, which have no 16-bit source picture, and `pcs->input_frame16bit`
for 10-bit encodes. It fills the AVM search parameters with
`av2_make_default_subpel_ms_params()` (`avm_compat/av2/encoder/mcomp2.c`),
which also sets the 8-bit kernel table (`var_params.vfp_lbd`,
`svt_get_avm_vfp_lbd()`), then overrides three of them from the SVT control:
`forced_stop` (`max_precision`), `iters_per_step` and
`var_params.subpel_search_type`. It aligns the start MV with the phase of the
reference MV (`get_phase_from_mv()`) and runs
`av2_find_best_sub_pixel_tree_lbd()` when `xd->bd` is 8,
`av2_find_best_sub_pixel_tree()` otherwise.

`av2_find_best_sub_pixel_tree()` is the AVM iterative tree search:

1. Compute the error at the start MV (`upsampled_setup_center_error()`).
2. For each round, at step 1/2, then 1/4, then 1/8 pel:
   `first_level_check()` tests left, right, up and down, then the diagonal
   between the two best directions. If the best MV moved and
   `iters_per_step > 1`, `second_level_check_v2()` tests more positions
   around the new best.
3. The number of rounds is
   `min(FULL_PEL - forced_stop, fr_mv_precision - MV_PRECISION_ONE_PEL)`, so
   the search never goes finer than the frame MV precision. With a 1/4-pel
   frame precision, an `EIGHTH_PEL` stop gives 2 rounds.

Each tested position costs the variance of the residual
(`upsampled_pref_error()`, through `avm_highbd_upsampled_pred()`; in the 8-bit search `upsampled_pref_error_lbd()`, through `avm_upsampled_pred()`) plus the
MV rate (`mv_cost_params`). The prediction kernel is
`av2_get_filter(subpel_search_type)`: `USE_8_TAPS` is the 8-tap regular
filter, `USE_4_TAPS` the 4-tap regular filter and `USE_2_TAPS` bilinear.

`av2_find_best_sub_pixel_tree_lbd()` is the same search on the 8-bit views
(`buf8`, `stride8`) with the 8-bit kernels. Each helper has an 8-bit twin
(`upsampled_setup_center_error_lbd()`, `first_level_check_lbd()`,
`second_level_check_v2_lbd()`, `check_better_lbd()`). So 8-bit encodes run
the ME and PME sub-pel searches at 8 bits, and 10-bit encodes at 16 bits.

The compound, JMVD and AMVD searches of MD (`motion_search_facade.c`) use
the AVM defaults of `av2_make_default_subpel_ms_params()` (8-tap, 1/8-pel
stop, 2 iterations per step), set up by `svt2_setup_subpel_ms_params()`
(`mode_decision.c`). They run at the bit depth of the encode: 8-bit encodes
call the 8-bit twins (`av2_joint_motion_search_lbd()`,
`av2_compound_single_motion_search_lbd()`,
`av2_amvd_single_motion_search_lbd()` and the other `*_lbd()` functions of
`motion_search_facade.c` and `mcomp2.c`). The MVD sign derivation search uses `svt2_setup_subpel_ms_params()`
only for its MV limits (`av2_is_subpelmv_in_range()`) and does not run a
sub-pel search. The warp, IntraBC and TPL searches are described in their own
appendices.

### 2.2 Interpolation filter search (IFS)

IFS is the AVM search `av2_interpolation_filter_search()` from
`avm_compat/av2/encoder/interp_search.c`. It is called from
`svt_aom_inter_pu_prediction_av2()` (`enc_inter_prediction.c`) when all of
the following hold:

- `ctx->mds_do_ifs` is set (the current MD stage is the IFS stage, section 3);
- the frame-level filter is `SWITCHABLE`;
- `av2_is_interp_needed()` returns 1: not skip mode, not WARPMV, not
  optical flow refinement, not refinemv, not a warp motion mode, not a
  non-translational global MV, not a TIP reference;
- the candidate is not IntraBC.

The search:

1. Sets the default filter (`set_default_interp_filters()`: regular, or
   sharp for the forced cases) and builds the luma and chroma predictions.
2. Computes a model RD cost for each plane with
   `model_rd_for_sb_with_curvfit()` (curve-fit rate/distortion model, no
   transform), plus the switchable filter rate
   (`switchable_interp_costs`).
3. `calc_interp_skip_pred_flag()` checks whether the MV has a zero
   fractional part in each direction. Those directions need no new
   prediction for the other filters.
4. `find_best_non_dual_interp_filter()` evaluates `EIGHTTAP_SMOOTH` and
   `MULTITAP_SHARP` with `interpolation_filter_rd()`. A filter is dropped
   early when its filter rate alone, or its luma cost before chroma, already
   exceeds the best cost. The filter with the lowest model RD cost is kept.

The search covers only the planes that the candidate predicts at that stage
(`num_planes` = `pu->plane_to + 1`, passed by `svt_aom_inter_pu_prediction_av2()`).
At MRS, IFS runs at MD stage 1, where the candidates are predicted in luma
only, so the search models the luma cost only.

The best filter is written to `cand->mbmi.interp_fltr`, and its switchable
rate is added to
`fast_luma_rate`. The prediction is then rebuilt with this filter. The filter
stays with the candidate in the later MD stages and in EncDec.

Compared with AVM, the SVT-AV2 port has no reuse of earlier filter search
results (`av2_find_interp_filter_match()`) and no compound early exit based
on the single-reference modelled RD (`args->modelled_rd`).

Candidates that are not searched keep the default filter set in MD stage 0
by `set_default_interp_filters()` (`md_stage_0()` in
`product_coding_loop.c`).

### 2.3 8-bit and 16-bit paths

- **8-bit encodes** (`hbd_md` = 0, 8-bit input) predict at 8 bits into
  `cand_bf->pred` (`inter_pu_prediction_lbd()`). IFS runs
  `av2_interpolation_filter_search_lbd()`: same algorithm, with 8-bit
  predictions (`av2_enc_build_inter_predictor_lbd()`), the 8-bit source
  views of the block (`x->plane[].src.buf8`, on `ppcs->enhanced_pic`) and `model_rd_for_sb_with_curvfit_lbd()`. The 8-bit
  convolution goes through `av2_convolve_2d_facade_lbd()`
  (`avm_compat/av2/common/convolve2.c`), which calls the SVT-AV1 derived
  `svt_av2_convolve_*` / `svt_av2_jnt_convolve_*` kernels (C, SSE2, AVX2,
  AVX-512, NEON).
- **10-bit encodes** (`hbd_md` = 1) predict at 16 bits straight into
  `cand_bf->pred` (`inter_pu_prediction_hbd()`) with
  `av2_enc_build_inter_predictor()` and run
  `av2_interpolation_filter_search()`. The convolution uses the AVM
  `av2_highbd_convolve_*_sr` kernels (C, SSSE3, AVX2).
- The ME and PME sub-pel searches (section 2.1) follow the encode:
  `av2_find_best_sub_pixel_tree_lbd()` on 8-bit buffers for 8-bit encodes,
  `av2_find_best_sub_pixel_tree()` on 16-bit buffers for 10-bit encodes. The
  other AVM motion searches of MD (compound, JMVD, AMVD, warp, TIP `NEWMV`)
  also run on 8-bit buffers in 8-bit encodes. See the [bit depth section of the design
  document](svt-av2-encoder-design.md#bit-depth).

### 2.4 Control tokens/flags

No command line token controls these searches.

##### Table 2. Control flags.

| **Flag**                     | **Level (Sequence/Picture/Block)** | **Description**                                                      | **Where set**                                                       |
| ---------------------------- | ---------------------------------- | -------------------------------------------------------------------- | ------------------------------------------------------------------- |
| `features.interp_filter`     | Picture                            | Frame-level filter. Always `SWITCHABLE` on inter frames.             | `svt_aom_sig_deriv_mode_decision_config_default()` (and `_rtc()`)   |
| `interpolation_search_level` | Picture                            | IFS level: 0 off, 1 to 4 run IFS at MD stage 0 to 3 (Table 4).       | `svt_aom_sig_deriv_mode_decision_config_default()`                  |
| `ifs_ctrls.level`            | Block (MD context)                 | `IFS_OFF`, `IFS_MDS0`..`IFS_MDS3`. Forced to `IFS_OFF` in PD_PASS_0. | `set_interpolation_search_level_ctrls()`                            |
| `mds_do_ifs`                 | Block (MD stage)                   | 1 when the current MD stage runs IFS.                                | `md_stage_0()`, `md_stage_1()`, `md_stage_2()`, `md_stage_3()`      |
| `md_subpel_me_ctrls`         | Block (MD context)                 | Sub-pel search of the ME MVs (Table 3).                              | `md_subpel_me_controls()`                                           |
| `md_subpel_pme_ctrls`        | Block (MD context)                 | Sub-pel search of the PME MVs (Table 3).                             | `md_subpel_pme_controls()`                                          |
| `interp_fltr`                | Block                              | Selected filter of the block.                                        | `svt_aom_inter_pu_prediction_av2()`, `set_default_interp_filters()` |

## 3. Optimization of the algorithm

### 3.1 Sub-pel search levels

##### Table 3. Sub-pel search signals.

| **Signal**              | **Description**                                                                                                          |
| ----------------------- | ------------------------------------------------------------------------------------------------------------------------ |
| `enabled`               | 0: no sub-pel refinement. 1: refine.                                                                                     |
| `subpel_search_type`    | Kernel used for the search predictions: `USE_2_TAPS` (bilinear), `USE_4_TAPS`, `USE_8_TAPS`.                             |
| `max_precision`         | Finest step (`forced_stop`): `EIGHTH_PEL`, `QUARTER_PEL`, `HALF_PEL`, `FULL_PEL`. Also capped by the frame MV precision. |
| `subpel_iters_per_step` | 1: only `first_level_check()` per round. 2: also `second_level_check_v2()` when the best MV moved.                       |
| `skip_pruned_refs`      | ME MVs only: the sub-pel search runs after the MD reference pruning, for the kept references only.                       |

| **ME level** | **subpel_search_type** | **iters_per_step** | **max_precision** | **skip_pruned_refs** |
| ------------ | ---------------------- | ------------------ | ----------------- | -------------------- |
| 0            | off                    |                    |                   |                      |
| 1            | `USE_8_TAPS`           | 2                  | `EIGHTH_PEL`      | 0                    |
| 2            | `USE_8_TAPS`           | 2                  | `EIGHTH_PEL`      | 1                    |
| 3            | `USE_4_TAPS`           | 2                  | `EIGHTH_PEL`      | 1                    |
| 4            | `USE_4_TAPS`           | 2                  | `QUARTER_PEL`     | 1                    |
| 5            | `USE_4_TAPS`           | 1                  | `QUARTER_PEL`     | 1                    |
| 6            | `USE_4_TAPS`           | 1                  | `HALF_PEL`        | 1                    |

| **PME level** | **subpel_search_type** | **iters_per_step** | **max_precision** |
| ------------- | ---------------------- | ------------------ | ----------------- |
| 0             | off                    |                    |                   |
| 1             | `USE_8_TAPS`           | 2                  | `EIGHTH_PEL`      |
| 2             | `USE_8_TAPS`           | 2                  | `QUARTER_PEL`     |
| 3             | `USE_8_TAPS`           | 2                  | `HALF_PEL`        |

### 3.2 IFS levels

##### Table 4. IFS levels.

| **interpolation_search_level** | **ifs_ctrls.level** | **IFS stage**                                                                     |
| ------------------------------ | ------------------- | --------------------------------------------------------------------------------- |
| 0                              | `IFS_OFF`           | No search: default filter only.                                                   |
| 1                              | `IFS_MDS0`          | MD stage 0                                                                        |
| 2                              | `IFS_MDS1`          | MD stage 1; MD stage 2 if MD stage 1 is bypassed; MD stage 3 if both are bypassed |
| 3                              | `IFS_MDS2`          | MD stage 2; MD stage 3 if MD stage 2 is bypassed                                  |
| 4                              | `IFS_MDS3`          | MD stage 3                                                                        |

An earlier IFS stage searches more candidates, because fewer candidates
survive to the later MD stages.

### 3.3 Levels per preset

Default path (random access; low delay uses the same functions and is
experimental). Presets above M5 are mapped to M5.

##### Table 5. Levels used by the supported presets.

| **Signal**                   | **MRS (-2)** | **MR (-1)** | **M0**   | **M1**   | **M2**   | **M3**   | **M4**   | **M5**   | **Set in**                                         |
| ---------------------------- | ------------ | ----------- | -------- | -------- | -------- | -------- | -------- | -------- | -------------------------------------------------- |
| ME sub-pel level, PD_PASS_1  | 1            | 1           | 1        | 1        | 1        | 1        | 1        | 1        | `svt_aom_sig_deriv_enc_dec_default()`              |
| ME sub-pel level, PD_PASS_0  | -            | -           | -        | 6        | 6        | 6        | 6        | 6        | `svt_aom_sig_deriv_enc_dec_default()`              |
| PME sub-pel level            | 1            | 1           | 1        | 1        | 1        | 1        | 1        | 1        | `svt_aom_sig_deriv_enc_dec_default()`              |
| `interpolation_search_level` | 2 (MDS1)     | 4 (MDS3)    | 4 (MDS3) | 4 (MDS3) | 4 (MDS3) | 4 (MDS3) | 4 (MDS3) | 4 (MDS3) | `svt_aom_sig_deriv_mode_decision_config_default()` |
| IFS in PD_PASS_0             | -            | -           | -        | off      | off      | off      | off      | off      | `svt_aom_sig_deriv_enc_dec_default()`              |

"-": MRS to M0 run a single partitioning pass (multi-pass PD is off,
`multi_pass_pd_level` in `svt_aom_sig_deriv_multi_processes_default()`), so
they have no PD_PASS_0. Screen content pictures also have no PD_PASS_0 at M1
and M2.

The PME sub-pel level only matters when PME is enabled (`md_pme_level`, set
in the same function). All intra: `interpolation_search_level` is 0
(`svt_aom_sig_deriv_mode_decision_config_allintra()`).

8-bit and 10-bit encodes, and the 4:2:0, 4:2:2 and 4:4:4 chroma formats, use
the same levels. The bit depths differ only in the IFS prediction path
(section 2.3).

The final sub-pel precision is also bounded by the frame MV precision,
`fr_mv_precision` (`set_frame_mv_precision()` in `md_config_process.c`). It
is 1/8 pel only when the q-index on the 8-bit scale (`base_q_idx` minus the
10-bit offset, so 8-bit and 10-bit encodes use the same thresholds) is below
128, or below 196 when more than 50 % of the coded area of the two nearest
references used 1/8 pel (`ref_hp_percentage`, `rc_process.c`). It is never 1/8 pel with flexible MV resolution at 4K
and above (1080p and above with screen content tools). Otherwise it is
1/4 pel, which removes the 1/8-pel round.

## 4. Signaling

- Frame header (section
  [5.18.5.1, Interpolation filter syntax](https://av2.aomedia.org/v1.0.0/index.html#interpolation_filter_syntax),
  semantics in
  [6.17.5.1](https://av2.aomedia.org/v1.0.0/index.html#interpolation_filter_semantics)):
  `is_filter_switchable` f(1), then `interpolation_filter` f(2) when it is 0.
  SVT-AV2 writes `is_filter_switchable` = 1 on every inter frame
  (`write_frame_interp_filter()` in `avm_bitstream.c`).
- Block level (section
  [5.20.7.6](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)):
  `interp_filter` S() is coded with `switchable_interp_cdf[ctx]` (3 symbols:
  regular, smooth, sharp) when the frame filter is SWITCHABLE and
  `av2_is_interp_needed()` is 1 (`write_mb_interp_filter()` in
  `entropy_coding.c`). Only one filter is coded per block. In the other
  cases the filter is inferred (section 1).
- The sub-pel search kernel (`subpel_search_type`) is an encoder choice and is
  never signaled. The MV itself is coded as described in the
  [MV prediction and coding appendix](Appendix-MV-Prediction-and-Coding.md).

## 5. Code provenance

| **SVT-AV2 file / function**                                                                                                                                                                                | **Origin**                                                                                                                                        |
| ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/encoder/interp_search.c`: `av2_interpolation_filter_search()`, `interpolation_filter_rd()`, `interp_model_rd_eval()`, `find_best_non_dual_interp_filter()`, `calc_interp_skip_pred_flag()` | libavm `av2/encoder/interp_search.c`. `AV2_COMP` replaced by `AV2_COMMON`. Filter-stat reuse and the modelled-RD compound exit are commented out. |
| `avm_compat/av2/encoder/interp_search.c`: `av2_interpolation_filter_search_lbd()` and the other `*_lbd()` functions                                                                                        | SVT-AV2 original (8-bit versions of the libavm functions).                                                                                        |
| `avm_compat/av2/encoder/model_rd.h`: `model_rd_for_sb_with_curvfit()`                                                                                                                                      | libavm `av2/encoder/model_rd.h`. `model_rd_for_sb_with_curvfit_lbd()` is SVT-AV2 original.                                                        |
| `avm_compat/av2/common/filter.h`: filter kernels, `av2_get_interp_filter_params_with_block_size()`, `av2_get_filter()`                                                                                     | libavm `av2/common/filter.h`.                                                                                                                     |
| `avm_compat/av2/common/reconinter.h`: `set_default_interp_filters()`, `av2_is_interp_needed()`                                                                                                             | libavm `av2/common/reconinter.h`.                                                                                                                 |
| `avm_compat/av2/common/convolve2.c`: `av2_highbd_convolve_*_sr_c()`, `av2_highbd_convolve_2d_facade()`                                                                                                     | libavm `av2/common/convolve.c`.                                                                                                                   |
| `avm_compat/av2/common/convolve2.c`: `av2_convolve_2d_facade_lbd()`                                                                                                                                        | SVT-AV2 original. Calls the `svt_av2_convolve_*` kernels (`inter_prediction.c`, `ASM_*`), which come from SVT-AV1.                                |
| `avm_compat/av2/encoder/reconinter_enc.c`: `av2_enc_build_inter_predictor()`                                                                                                                               | libavm `av2/encoder/reconinter_enc.c`. `av2_enc_build_inter_predictor_lbd()` is SVT-AV2 original.                                                 |
| `avm_compat/av2/encoder/mcomp2.c`: `av2_make_default_subpel_ms_params()`, `av2_find_best_sub_pixel_tree()`, `first_level_check()`, `second_level_check_v2()`, `upsampled_pref_error()`                     | libavm `av2/encoder/mcomp.c`. `AV2_COMP` replaced by `AV2_COMMON`; speed-feature fields are fixed to the libavm defaults.                         |
| `avm_compat/avm_dsp/variance.c`: `avm_highbd_upsampled_pred_c()`                                                                                                                                           | libavm `avm_dsp/variance.c`.                                                                                                                      |
| `avm_bitstream.c`: `write_frame_interp_filter()`; `entropy_coding.c`: `write_mb_interp_filter()`                                                                                                           | libavm `av2/encoder/bitstream.c`.                                                                                                                 |
| `product_coding_loop.c`: `md_subpel_search()`, `read_refine_me_mvs()`, `pme_search()`                                                                                                                      | SVT-AV1 structure, adapted in SVT-AV2 to call the libavm sub-pel search (10-bit encodes) or its 8-bit twin (8-bit encodes).                       |
| `avm_compat/av2/encoder/mcomp2.c`: `av2_find_best_sub_pixel_tree_lbd()` and the other `*_lbd()` functions                                                                                                  | SVT-AV2 original (8-bit versions of the libavm functions).                                                                                        |
| `avm_compat/avm_dsp/variance.c`: `avm_upsampled_pred_c()`, `avm_comp_avg_upsampled_pred_c()`, `avm_comp_mask_upsampled_pred()`; `avm_compat/av2/encoder/encoder_utils.c`: `svt_get_avm_vfp_lbd()`          | SVT-AV2 original (8-bit versions).                                                                                                                |
| `enc_inter_prediction.c`: `svt_aom_inter_pu_prediction_av2()`                                                                                                                                              | SVT-AV2 original (wires the MD buffers to the libavm prediction and IFS).                                                                         |
| `enc_mode_config.c`: `md_subpel_me_controls()`, `md_subpel_pme_controls()`, `set_interpolation_search_level_ctrls()`                                                                                       | SVT-AV1, with SVT-AV2 preset levels. `skip_pruned_refs` and `md_subpel_me_unpruned_refs()` (`product_coding_loop.c`) are SVT-AV2.                 |

## Notes

- `md_subpel_search()` overrides `subpel_search_type` after
  `av2_make_default_subpel_ms_params()`. The libavm cap to `USE_2_TAPS` for
  blocks with a 256-sample side is therefore not applied to the ME and PME
  sub-pel searches; it still applies to the searches that keep the defaults.
- TIP has its own frame-level filter (`tip_interp_filter`), which is not part
  of these searches.

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. For the
most up-to-date settings, review the code implementing this feature.

## References

[1] AV2 Bitstream and Decoding Process Specification, v1.0.0,
https://av2.aomedia.org/v1.0.0/index.html

[2] AVM (AV2 reference software), v1.0.0,
https://github.com/AOMediaCodec/avm

[3] Ching-Han Chiang, Jingning Han, Stan Vitvitskyy, Debargha Mukherjee, and
Yaowu Xu, "Adaptive interpolation filter scheme in AV1," International
Conference on Image Processing, 2017.
