[Top level](../README.md)

# Local Warped Motion Compensation

## 1. Description of the algorithm

A warped (affine) prediction maps each pixel position $`(x, y)`$ of the
current block to a position $`(x_r, y_r)`$ in the reference frame:

$`\begin{bmatrix}x_r \\ y_r\end{bmatrix}=
\begin{bmatrix}h_{11} & h_{12} & h_{13} \\ h_{21} & h_{22} & h_{23} \end{bmatrix}\begin{bmatrix}x \\ y \\ 1\end{bmatrix}`$

The translational part $`(h_{13}, h_{23})`$ follows the block MV. AV1 had
one local warp tool, in which the decoder derives the non-translational part
from the MVs of the neighbors. AV2 keeps that tool and adds several ways to
predict, refine and signal the model. Global motion, the frame-level model,
is described in the [global motion appendix](Appendix-Global-Motion.md).

### 1.1 Warp modes

AV2 has two single-reference warp prediction modes
([5.20.7.6](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)),
selected by `is_warp` and then `warp_mv` when `allow_warpmv_mode` is 1 and
both block dimensions are at least 8:

- `WARPMV`: the model is taken from the warp reference list (WRL), and the MV
  is the motion of the block center under that model
  ([7.12.2.2](https://av2.aomedia.org/v1.0.0/index.html#get_warp_motion_vector_process)).
  No MVD is coded unless `warpmv_with_mvd` is set, which is only possible for
  the first two WRL entries. The motion mode is always `DELTAWARP`, with no
  coded delta.
- `WARP_NEWMV`: an MVD is coded, and `read_motion_mode()`
  ([5.20.7.14](https://av2.aomedia.org/v1.0.0/index.html#read_motion_mode_syntax))
  selects one of three ways to build the model:
  - `EXTENDWARP` (`use_extend_warp`): the warp model of a neighbor is extended
    to the current block MV (extend warp estimation process,
    [7.13.3.24](https://av2.aomedia.org/v1.0.0/index.html#extend_warp_estimation_process)).
  - `LOCALWARP` (`use_local_warp`): the model is a least-squares fit of the
    neighbor samples (the AV1 tool). The find warp samples process
    ([7.12.3](https://av2.aomedia.org/v1.0.0/index.html#find_warp_samples_process))
    collects up to 8 samples from the above, left, top-left and top-right
    neighbors that use the same reference. The warp estimation process
    ([7.13.3.23](https://av2.aomedia.org/v1.0.0/index.html#warp_estimation_process))
    fits the model.
  - `DELTAWARP` (the default): the base model is the WRL entry selected by
    `warp_idx`. For WRL entry 0, and for entry 1 when
    `enable_six_param_warp_delta` is 1, a delta is coded on the
    non-translational parameters (`read_warp_delta()`,
    [5.20.7.7](https://av2.aomedia.org/v1.0.0/index.html#read_warp_delta_syntax)):
    two parameters (rotation-zoom) or, for entry 1 with six-parameter delta,
    four parameters (affine). `warp_delta_precision` selects the delta step
    size and range.

`EXTENDWARP` and `LOCALWARP` need at least one warp sample
(`WarpSampleFound`). `LOCALWARP` is also allowed on compound `NEW_NEWMV`
blocks of two distinct references, when both references have samples, the
block is at least 8x8, and optical flow refinement is not used.

AVM and SVT-AV2 name the motion modes `SIMPLE_TRANSLATION`, `INTERINTRA`,
`WARP_CAUSAL` (spec `LOCALWARP`), `WARP_DELTA` (`DELTAWARP`) and `WARP_EXTEND`
(`EXTENDWARP`).

### 1.2 Warp reference list and warp bank

The find MV stack process builds, for each single reference, a WRL of up to
`MAX_WARP_REF_CANDIDATES` = 4 models
([7.12.2.9](https://av2.aomedia.org/v1.0.0/index.html#add_warp_motion_vector_process),
[7.12.2.11](https://av2.aomedia.org/v1.0.0/index.html#insert_warp_candidate_process)).
The candidates come from the warp models of spatial neighbors, models
derived from the MVs at the block corners, the global motion model, and a
warp parameter bank of recently used models (`WARP_PARAM_BANK_SIZE` = 4 per
reference). Default entries fill the rest of the list.

### 1.3 Warp filter

The model is turned into shear parameters $`\alpha, \beta, \gamma, \delta`$
(setup shear process,
[7.13.3.21](https://av2.aomedia.org/v1.0.0/index.html#setup_shear_process)).
When the shears are valid and the block is at least 8x8, the block warp
process
([7.13.3.19](https://av2.aomedia.org/v1.0.0/index.html#block_warp_process))
predicts each 8x8 unit with a horizontal then a vertical 8-tap shear filter at
1/64-pel precision (Figure 1). Otherwise, the extended block warp process
([7.13.3.20](https://av2.aomedia.org/v1.0.0/index.html#ext_block_warp_process))
translates each 4x4 unit by the model motion at its center, with a 6-tap
filter at 1/64-pel precision. This handles any model the bitstream can code.

![local_warped_motion_fig2](./img/local_warped_motion_fig2.png)

##### Figure 1. The horizontal, vertical and combined shears.

## 2. Implementation of the algorithm

### 2.1 Mode decision

The warp candidates are injected in MD stage 0 by `generate_md_stage_0_cand()`
(`mode_decision.c`) when `wm_ctrls.enabled` is set and both block dimensions
are at least 8 (`is_warpmv_allowed_bsize()`). The WRLs are built for every
block in `svt2_generate_mvp_table()` (`product_coding_loop.c`) through AVM's
`av2_find_mv_refs()`. Warp is never searched in PD_PASS_0.

Each warp mode has its own search stage in `wm_ctrls`:
`causal_refinement_stage` (`WARP_CAUSAL`, single and compound),
`warpmv_mvd_refinement_stage` (`WARPMV` with MVD), `extend_refinement_stage`
(`WARP_EXTEND`), `delta_refinement_stage` (`WARP_DELTA` with a signaled delta:
the delta search) and `delta_base_refinement_stage` (`WARP_DELTA` without a
signaled delta: the MV search on the base model). At MD stage 0 the candidate
is refined when it is injected, as described below. At MD stage 1, MD stage 0
sees the unrefined candidate and only the survivors are refined (deferred
refinement, below). `WARP_STAGE_OFF` means that the mode is not injected.
`WARPMV` candidates without MVD are injected at every non-zero warp level.

- **WARPMV** (`av2_inject_warp_candidates()`). For each single reference and
  each WRL entry that is not a default entry, a `WARPMV` candidate is injected
  with the WRL model and the MV derived from it (`get_mv_from_wrl()`). For the
  first `warpmv_mvd_refs` entries where the bitstream allows it, a second
  candidate with `warpmv_with_mvd_flag` = 1 is also built (none when
  `warpmv_mvd_refinement_stage` is off). With `prune_warp_delta_modes`, at
  most the first 2 entries get this candidate, and none on temporal layer 3
  and above. When `warpmv_mvd_refinement_stage`
  is MD stage 0:
  - With `warpmv_mvd_fullpel`, the MV first gets a full-pel search with AVM's
    `av2_single_motion_search()` (range 16), which adds the optical flow
    MV iterations when screen content tools are on (see the
    [optical flow appendix](Appendix-Optical-Flow-and-MV-Refinement.md)).
    The search pattern follows `fast_mv_search`: diamond at MR to M5 on
    pictures that are not screen content, NSTEP otherwise. Blocks with a
    256-sample side change pattern as in the other AVM motion searches (NSTEP
    on temporal layers 0 and 1 when the shorter side of the picture is 2160
    or more; see the
    [MV prediction appendix](Appendix-MV-Prediction-and-Coding.md)).
  - It is then refined with `av2_refine_mv_for_base_param_warp_model()`.

  Candidates whose prediction would leave the frame are skipped
  (`is_warp_candidate_inside_of_frame()`). Inter-intra variants are added by
  `av2_inject_interintra_candidates()`.
- **WARP_NEWMV** (`av2_inject_warp_new_candidates()`). Two passes start from
  the PA-ME MV of each single reference (refined in MD), then from the PME MV
  when it differs. For each start MV:
  - **WARP_CAUSAL** (unless `causal_refinement_stage` is off):
    `av2_findSamples()` collects the samples and `av2_find_projection()` fits
    the model. When `causal_refinement_stage` is MD stage 0 and the block
    precision is at least full-pel,
    `av2_refine_warped_mv()` refines the MV, re-fitting the model at each
    position. The search uses the `warp_search_method` pattern (square or
    diamond), up to `refinement_iterations` steps.
  - **WARP_DELTA** (unless both delta stages are off; references above
    index 2 are skipped with `prune_warp_delta_by_ref_idx`): one candidate per WRL entry
    and per `warp_delta_precision` value. With `prune_warp_delta_modes`, the
    second precision value is skipped for WRL entries 2 and 3, and on
    temporal layer 2 and above. Six-parameter candidates (WRL entry 1) are
    only built when `six_param_warp_delta` is set, because the six-parameter
    flag is inferred by the decoder and cannot be turned off per block. Three
    cases apply:
    - When no delta can be signaled for that entry, the MV is refined for the
      base model with `av2_refine_mv_for_base_param_warp_model()`. With
      `delta_base_refinement_stage` at MD stage 1, the base model is set
      without refinement (`set_warp_base_model()`).
    - When the delta search is deferred (`is_warp_delta_deferred()`:
      `delta_refinement_stage` is not MD stage 0, or `delta_winner_cands` is
      non-zero), the candidate is injected with the start model
      (`set_warp_delta_start_model()`).
    - Otherwise, the delta and the MV are searched jointly with AVM's
      `av2_pick_warp_delta()`, which steps each coded parameter up and down
      and refines the MV.
  - **WARP_EXTEND** (unless `extend_refinement_stage` is off): the neighbor
    of the selected DRL entry gives the base model (`get_extend_base_pos()`,
    `av2_get_neighbor_warp_model()`). `av2_extend_warp_model()` extends it to
    the MV. If the model is invalid, the MV predicted by the neighbor model
    is used instead. With `extend_refinement_stage` at MD stage 0,
    `av2_refine_mv_for_warp_extend()` then refines the MV. Blocks with a
    precision below full-pel are skipped.
  - The DRL index of each candidate is chosen by `svt2_choose_best_warp_mvref()`
    (DRL rate plus MVD rate). `svt2_is_valid_new_mv()` drops candidates whose
    MVD cannot be signaled.
  - `av2_inject_flex_mv_warp_new_candidates()` adds the same candidate at the
    lower MV precisions allowed by the flexible MV resolution controls (not
    below full-pel). It rebuilds the model at each precision.
- **Compound WARP_CAUSAL** (`av2_inj_non_simple_modes()`). After each
  `NEW_NEWMV` candidate, unless `causal_refinement_stage` is off and when
  the motion mode is allowed, a copy with `WARP_CAUSAL` is injected. Both
  models are fitted from the samples of each reference. With
  `causal_refinement_stage` at MD stage 0, they are refined with
  `av2_refine_warped_mv()`.
- **Winner delta search** (`warp_delta_winner_search()` in
  `product_coding_loop.c`, only when `delta_refinement_stage` is MD stage 0
  and `delta_winner_cands` is non-zero). After the MD stage 0 pruning, the
  first `delta_winner_cands` surviving `WARP_DELTA` candidates whose delta can
  be signaled (classes 1 and 2) run `svt_aom_warp_delta_winner_search()`
  (`av2_pick_warp_delta()`). They are re-predicted and re-costed, and the
  class is re-sorted. This mirrors AVM's `motion_mode_for_winner_cand`.
- **Deferred refinement** (`refine_warp_candidate()` in
  `product_coding_loop.c`, `svt_aom_refine_warp_candidate()` in
  `mode_decision.c`, for the modes whose stage is MD stage 1). The warp
  candidates that reach MD stage 1 are refined there. When MD stage 1 is
  bypassed, the refinement moves to MD stage 2, or to MD stage 3. A `WARPMV`
  candidate without MVD is not refined. The refinement depends on the mode:
  - `WARP_CAUSAL`, single or compound: `av2_refine_warped_mv()` per
    reference;
  - `WARPMV` with MVD: the full-pel search (with `warpmv_mvd_fullpel`), then
    `av2_refine_mv_for_base_param_warp_model()`;
  - `WARP_DELTA`: `av2_pick_warp_delta()` when a delta can be signaled, else
    `av2_refine_mv_for_base_param_warp_model()`;
  - `WARP_EXTEND`: `av2_refine_mv_for_warp_extend()`.

  The refined candidate is predicted again, its fast rate is recomputed, and
  its earlier TX decisions are dropped. The start candidate is kept when the
  refined model is invalid or its MVD cannot be signaled.

Every warp candidate calls `assign_warpmv()` so that the sub-block MVs follow
the model. The final model is committed with the block, and
`av2_update_warp_param_bank()` updates the warp bank
(`svt_aom_update_mi_map()`, `adaptive_mv_pred.c`).

### 2.2 Prediction

The warp predictions are built through AVM's `av2_enc_build_inter_predictor()`
(`avm_compat/av2/encoder/reconinter_enc.c`), or its SVT-AV2 8-bit version
`av2_enc_build_inter_predictor_lbd()`. These call `av2_make_inter_predictor()`
and `av2_make_inter_predictor_lbd()` (`avm_compat/av2/common/reconinter.c`):

- 10-bit: `av2_warp_plane()`, with `av2_highbd_warp_affine()` (C, SSE4.1,
  AVX2, AVX-512) for the affine filter and `av2_ext_highbd_warp_affine()`
  (C, SSE4.1) for the extended filter.
- 8-bit: `av2_warp_plane_lbd()`, with `av2_warp_affine_lbd()` (C, AVX2) and
  `av2_ext_warp_affine_lbd()` (C, SSE4.1). The AVX2 kernel filters on 16-bit
  lanes. This 8-bit path is SVT-AV2 original; libavm only has the 16-bit
  kernels.

On Arm, these AVM kernels use the C versions.

### 2.3 Frame and sequence settings

- **Sequence.** `av2_fill_sequence_header_defaults()`
  (`resource_coordination_process.c`) computes a sequence warp level with
  `svt_aom_get_wm_level_default()`, assuming a base-layer picture, with the
  screen content levels when `screen_content_mode` is not 0. When it is
  non-zero (MRS to M5 in the default path), it adds `WARP_CAUSAL`,
  `WARP_DELTA` and `WARP_EXTEND` to `seq_enabled_motion_modes` and sets
  `enable_six_param_warp_delta` = 1. `seq_frame_motion_modes_present_flag`
  is 0, so every frame uses the sequence motion modes. The all-intra and rtc
  paths disable warp. The motion modes are the same for 4:2:0, 4:2:2 and
  4:4:4 input.
- **Picture.** `svt_aom_sig_deriv_mode_decision_config_default()` sets
  `pcs->wm_level`:
  - 0 for key frames, intra-only frames, error resilient frames and frames
    with reference scaling or super-resolution (`frame_resize_enabled`).
  - 0 at M4 and M5 on temporal layer 3 and above when the parent picture
    coded less than 6% of its inter area with warp (`get_parent_warp_usage()`).
    The parent is the first list 0 reference, or the first list 1 reference
    when it is on a higher temporal layer. The usage (`warp_usage`, in 1/1000
    of the inter area) is computed in `rest_process.c` and stored in the
    reference object.
  - Otherwise from `svt_aom_get_wm_level_default()`, with the screen content
    levels when `sc_class1` is set.

  `allow_warpmv_mode` is 1 when the level is non-zero and 0 otherwise. The
  frame keeps the sequence motion modes either way; a frame with level 0
  only has no warp candidates in MD.
- **Block.** `svt_aom_set_wm_controls()` turns `pcs->wm_level` into `WmCtrls`
  (level 0 in PD_PASS_0). `refine_early_term` is forced to 0 for temporal
  layers 0 and 1.

### 2.4 Control tokens/flags

Warped motion has no command line token.

##### Table 1. Control flags for the local warp tools.

| **Flag**                            | **Level (Sequence/Picture/Block)** | **Description**                                                                                                                                        | **Where set**                                      |
| ----------------------------------- | ---------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------- |
| seq_enabled_motion_modes            | Sequence                           | `SIMPLE_TRANSLATION`, plus `WARP_CAUSAL`, `WARP_DELTA` and `WARP_EXTEND` when the sequence warp level is non-zero (and `INTERINTRA` per its own level) | `av2_fill_sequence_header_defaults()`              |
| enable_six_param_warp_delta         | Sequence                           | 1 when warp is enabled                                                                                                                                 | `av2_fill_sequence_header_defaults()`              |
| seq_frame_motion_modes_present_flag | Sequence                           | 0: the frames use the sequence motion modes                                                                                                            | `av2_fill_sequence_header_defaults()`              |
| wm_level                            | Picture                            | Warp search level (section 3); 0 disables the warp search for the frame                                                                                | `svt_aom_sig_deriv_mode_decision_config_default()` |
| features.enabled_motion_modes       | Picture                            | The sequence modes                                                                                                                                     | `svt_aom_sig_deriv_mode_decision_config_default()` |
| features.allow_warpmv_mode          | Picture                            | 1 when `wm_level` > 0                                                                                                                                  | `svt_aom_sig_deriv_mode_decision_config_default()` |
| wm_ctrls                            | Block (MD context)                 | Search controls (Table 2)                                                                                                                              | `svt_aom_set_wm_controls()`                        |

## 3. Optimization of the algorithm

### 3.1 Search controls

##### Table 2. WmCtrls signals.

| **Signal**                           | **Description**                                                                                                                                                                                      |
| ------------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| enabled                              | Inject warp candidates                                                                                                                                                                               |
| causal_refinement_stage              | Search stage of `WARP_CAUSAL` (`WARP_NEWMV` and compound `NEW_NEWMV`): MD stage 0, MD stage 1, or off                                                                                                |
| warpmv_mvd_refinement_stage          | Search stage of the `WARPMV` with MVD candidates; off disables them                                                                                                                                  |
| extend_refinement_stage              | Search stage of `WARP_EXTEND`; off disables it                                                                                                                                                       |
| delta_refinement_stage               | Search stage of the `WARP_DELTA` delta search (delta signaled)                                                                                                                                       |
| delta_base_refinement_stage          | Search stage of the MV search on the base model of the `WARP_DELTA` candidates without a signaled delta; with `delta_refinement_stage`, off for both disables `WARP_DELTA`                           |
| delta_winner_cands                   | With `delta_refinement_stage` at MD stage 0: 0 searches the delta at injection, N searches it for the first N MD stage 0 survivors (winner delta search)                                             |
| refinement_iterations                | Max steps of the warp MV refinement; 0 is no refinement                                                                                                                                              |
| warp_search_method                   | Refinement pattern: square (with diagonals) or diamond                                                                                                                                               |
| warpmv_mvd_refs                      | Number of leading WRL entries that also get a `WARPMV` candidate with MVD; 0 disables it                                                                                                             |
| warpmv_mvd_fullpel                   | Full-pel search before the refinement of the `WARPMV` with MVD candidates                                                                                                                            |
| six_param_warp_delta                 | Build the six-parameter `WARP_DELTA` candidates                                                                                                                                                      |
| fast_warp_delta_decoupled_search     | Search the MV and the delta parameters one after the other with a cost early-out (0 at all levels)                                                                                                   |
| early_term_warp_delta_refine_th_perc | Early termination threshold of the delta refinement; 0 is off                                                                                                                                        |
| prune_warp_delta_by_ref_idx          | No `WARP_DELTA` search for references above index 2                                                                                                                                                  |
| prune_warp_delta_modes               | 3: `WARPMV` with MVD for the first 2 WRL entries only and not on temporal layer 3 and above; no second `warp_delta_precision` value for WRL entries 2 and 3 or on temporal layer 2 and above. 0: off |
| refine_early_term                    | Stop the warp MV refinement when an iteration improves the cost by less than 5% (temporal layer 2 and above)                                                                                         |

##### Table 3. Warp levels (`svt_aom_set_wm_controls()`).

| **Level** | **causal** | **warpmv_mvd** | **extend** | **delta** | **delta_base** | **delta_winner_cands** | **iterations** | **method** | **mvd_refs** | **mvd_fullpel** | **six_param** | **prune_by_ref_idx** | **prune_delta_modes** | **refine_early_term** |
| --------- | ---------- | -------------- | ---------- | --------- | -------------- | ---------------------- | -------------- | ---------- | ------------ | --------------- | ------------- | -------------------- | --------------------- | --------------------- |
| 0         | off        | off            | off        | off       | off            | 0                      | 0              | -          | 0            | 0               | 0             | 0                    | 0                     | 0                     |
| 1         | MDS0       | MDS0           | MDS0       | MDS0      | MDS0           | 0                      | 16             | square     | 4            | 1               | 1             | 0                    | 0                     | 0                     |
| 2         | MDS0       | MDS0           | MDS0       | MDS1      | MDS0           | 0                      | 16             | square     | 4            | 1               | 1             | 0                    | 0                     | 0                     |
| 3         | MDS0       | MDS0           | MDS0       | MDS1      | MDS1           | 0                      | 16             | square     | 4            | 1               | 1             | 0                    | 3                     | 0                     |
| 4         | MDS0       | MDS0           | MDS0       | MDS0      | MDS0           | 2                      | 16             | square     | 4            | 1               | 1             | 0                    | 3                     | 0                     |
| 5         | MDS1       | MDS1           | MDS1       | MDS1      | MDS1           | 2                      | 16             | square     | 4            | 1               | 1             | 0                    | 3                     | 0                     |
| 6         | MDS1       | MDS1           | MDS1       | MDS1      | MDS1           | 2                      | 16             | square     | 4            | 1               | 1             | 1                    | 3                     | 0                     |
| 7         | MDS1       | MDS1           | MDS1       | MDS1      | MDS1           | 2                      | 8              | diamond    | 0            | 0               | 0             | 1                    | 3                     | 1                     |
| 8         | MDS1       | MDS1           | off        | off       | off            | 2                      | 4              | diamond    | 0            | 0               | 0             | 1                    | 3                     | 1                     |

MDS0 and MDS1 are MD stages 0 and 1. A stage that is bypassed for the block
moves the refinement to the next active MD stage.
`early_term_warp_delta_refine_th_perc` is 95 at levels 1 to 8, and
`fast_warp_delta_decoupled_search` is 0 at all levels. `delta_winner_cands`
is only used at level 4, the only level with the delta search at MD stage 0
and a non-zero count: the first 2 surviving `WARP_DELTA` candidates get the
delta search after MD stage 0. Level 8 (`MAX_WARP_LVL`) is only used through
the QP banding below. At levels 7 and 8 `six_param_warp_delta` is 0, so
`WARP_DELTA` candidates are injected only where
`get_default_six_param_flag()` infers a four-parameter model.

### 3.2 Levels per preset

`svt_aom_get_wm_level_default()` gives the level for the default (random
access) path. "Top layer" is the highest temporal layer of the mini-GOP.
Screen content pictures (`sc_class1`) use their own levels.

##### Table 4. Warp level per preset.

| **Preset** | **Base layer** | **Middle layers** | **Top layer** | **Screen content: base / middle / top** |
| ---------- | -------------- | ----------------- | ------------- | --------------------------------------- |
| MRS        | 1              | 1                 | 1             | 1 / 1 / 1                               |
| MR         | 2              | 2                 | 2             | 2 / 2 / 2                               |
| M0         | 3              | 3                 | 7             | 4 / 4 / 0                               |
| M1         | 4              | 5                 | 7             | 4 / 5 / 0                               |
| M2         | 4              | 5                 | 7             | 5 / 7 / 0                               |
| M3         | 6              | 7                 | 0             | 5 / 7 / 0                               |
| M4         | 6              | 7                 | 0             | 5 / 7 / 0                               |
| M5         | 6              | 7                 | 0             | 6 / 7 / 0                               |

At M4 and M5, a picture on temporal layer 3 or above uses level 0 when its
parent coded less than 6% of its inter area with warp (section 2.3).

QP banding (`seq_qp_mod`), on the sequence QP (`static_config.qp`) plus the
bit-depth qindex offset (`svt_av2_get_qindex_bit_depth_offset()`): at M1, when
the QP is at or below 190, every non-zero level is raised to at least 5; at
M3 to M5, when it is at or below 120, every non-zero level becomes 8
(`MAX_WARP_LVL`). MRS to M0 and M2 have no QP banding.

Presets above M5 are mapped to M5. Low delay uses the same function and is
experimental. The all-intra and rtc paths set the level to 0.

### 3.3 8-bit and 10-bit

The levels are the same for both bit depths; the QP-banding thresholds
include the bit-depth offset, so they are the same in the 8-bit qindex domain.
The predictions use the 8-bit or 16-bit kernels of section 2.2. The warp
searches of 8-bit encodes run at 8 bits, on the 8-bit source and references,
with the 8-bit twins of the `mcomp2.c` searches: `av2_refine_warped_mv_lbd()`,
`av2_refine_mv_for_base_param_warp_model_lbd()`, `av2_pick_warp_delta_lbd()`,
`av2_refine_mv_for_warp_extend_lbd()`, and `av2_single_motion_search_lbd()`
for the `WARPMV` full-pel search. 10-bit encodes use the 16-bit versions
(`svt2_setup_subpel_ms_params()` sets the buffers). The levels are also the
same for 4:2:0, 4:2:2 and 4:4:4 input.

## 4. Signaling

##### Table 5. Warp syntax elements and the values SVT-AV2 writes.

| **Syntax element**                                             | **Level** | **Value written by SVT-AV2**                                                             |
| -------------------------------------------------------------- | --------- | ---------------------------------------------------------------------------------------- |
| `seq_enabled_motion_modes[LOCALWARP / DELTAWARP / EXTENDWARP]` | Sequence  | 1 at MRS to M5 in the default path, 0 in all intra                                       |
| `seq_frame_motion_modes_present_flag`                          | Sequence  | 0 (sent when a motion mode other than simple translation is enabled)                     |
| `enable_six_param_warp_delta`                                  | Sequence  | 1 when warp is enabled                                                                   |
| `frame_enabled_motion_modes[...]`                              | Frame     | Not sent (`seq_frame_motion_modes_present_flag` is 0): the frame uses the sequence modes |
| `allow_warpmv_mode`                                            | Frame     | 1 when `wm_level` > 0 (sent when `DELTAWARP` is enabled for the frame)                   |
| `is_warp`, `warp_mv`                                           | Block     | Chosen by MD (`WARPMV` / `WARP_NEWMV`)                                                   |
| `use_extend_warp`, `use_local_warp`                            | Block     | Chosen by MD; `use_local_warp` also for compound `NEW_NEWMV`                             |
| `warp_idx`                                                     | Block     | WRL index (`warp_ref_idx`) for `WARPMV` and `DELTAWARP`                                  |
| `warpmv_with_mvd`                                              | Block     | Chosen by MD for WRL entries 0 and 1                                                     |
| `warp_delta_precision`, `warp_delta_param_low/high/sign`       | Block     | Delta found by `av2_pick_warp_delta()`                                                   |

The block syntax is written by `write_motion_mode()`, `write_warp_ref_idx()`,
`write_warpmv_with_mvd_flag()` and `write_warp_delta()` in
`entropy_coding.c: pack_inter_mode_mvs()`. The frame and sequence fields are
written in `avm_bitstream.c`.

## 5. Code provenance

##### Table 6. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                                                                                                                               | **Origin**                                                                                                    |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/warp_motion2.c`: `av2_find_projection()`, `av2_extend_warp_model()`, `av2_reduce_warp_model()`, `av2_get_shear_params()`, `av2_warp_plane()`, `av2_highbd_warp_affine_c()`, `av2_ext_highbd_warp_affine_c()`                                       | libavm `av2/common/warped_motion.c`                                                                           |
| `avm_compat/av2/common/warp_motion2.c`: `av2_warp_plane_lbd()`, `av2_warp_affine_lbd_c()`, `av2_ext_warp_affine_lbd_c()`                                                                                                                                                  | SVT-AV2 original (8-bit versions of the libavm functions)                                                     |
| `ASM_SSE4_1/avm_highbd_warp_plane_sse4.c`, `ASM_AVX2/avm_highbd_warp_affine_avx2.c`: 16-bit kernels                                                                                                                                                                       | libavm `av2/common/x86/highbd_warp_plane_sse4.c`, `highbd_warp_affine_avx2.c`                                 |
| `ASM_AVX512/avm_highbd_warp_affine_avx512.c`: `av2_highbd_warp_affine_avx512()`                                                                                                                                                                                           | SVT-AV2 original                                                                                              |
| `ASM_SSE4_1/avm_highbd_warp_plane_sse4.c`: `av2_ext_warp_affine_lbd_sse4_1()`; `ASM_AVX2/av2_warp_affine_lbd_avx2.c`: `av2_warp_affine_lbd_avx2()`                                                                                                                        | SVT-AV2 original (8-bit versions)                                                                             |
| `avm_compat/av2/common/mvref_common.c`: `av2_findSamples()`, `assign_warpmv()`, `av2_update_warp_param_bank()`, `get_extend_base_pos()`, warp list construction in `av2_find_mv_refs()`                                                                                   | libavm `av2/common/mvref_common.c`                                                                            |
| `avm_compat/av2/common/mvref_common.h`: `get_mv_from_wrl()`, `av2_get_neighbor_warp_model()`, `av2_get_warp_base_params()`                                                                                                                                                | libavm `av2/common/mvref_common.h`                                                                            |
| `avm_compat/av2/encoder/mcomp2.c`: `av2_refine_warped_mv()`, `av2_refine_mv_for_base_param_warp_model()`, `av2_pick_warp_delta()`, `av2_refine_mv_for_warp_extend()`                                                                                                      | libavm `av2/encoder/mcomp.c` (with the SVT search-method, iteration and early-termination parameters exposed) |
| `avm_compat/av2/encoder/mcomp2.c`: the `_lbd()` versions of these searches                                                                                                                                                                                                | SVT-AV2 original (8-bit versions)                                                                             |
| `avm_compat/av2/encoder/reconinter_enc.c`: `av2_enc_build_inter_predictor()`; `avm_compat/av2/common/reconinter.c`: `av2_make_inter_predictor()`                                                                                                                          | libavm `av2/encoder/reconinter_enc.c`, `av2/common/reconinter.c`                                              |
| `av2_enc_build_inter_predictor_lbd()`, `av2_make_inter_predictor_lbd()`                                                                                                                                                                                                   | SVT-AV2 original (8-bit path)                                                                                 |
| `entropy_coding.c`: `write_motion_mode()`, `write_warp_ref_idx()`, `write_warpmv_with_mvd_flag()`, `write_warp_delta()`                                                                                                                                                   | Ported from libavm `av2/encoder/bitstream.c`                                                                  |
| `mode_decision.c`: `av2_inject_warp_candidates()`, `av2_inject_warp_new_candidates()`, `av2_inject_flex_mv_warp_new_candidates()`, `av2_inj_non_simple_modes()`, `svt2_choose_best_warp_mvref()`, `svt_aom_warp_delta_winner_search()`, `svt_aom_refine_warp_candidate()` | SVT-AV2 original (search flow modeled on libavm `rdopt.c`)                                                    |
| `product_coding_loop.c`: `warp_delta_winner_search()`, `refine_warp_candidate()`                                                                                                                                                                                          | SVT-AV2 original (`warp_delta_winner_search()` modeled on libavm `motion_mode_for_winner_cand`)               |
| `enc_mode_config.c`: `svt_aom_get_wm_level_default()`, `svt_aom_set_wm_controls()`                                                                                                                                                                                        | SVT-AV1 structure, AV2 levels and signals                                                                     |

The SVT-AV1 warp files (`warped_motion.c`, `enc_warped_motion.c`) are not
part of the local warp path; global motion estimation still uses
`svt_av2_warp_error()` from `enc_warped_motion.c`.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

[1] AV2 Bitstream and Decoding Process Specification, v1.0.0,
https://av2.aomedia.org/v1.0.0/index.html

[2] AVM, the AV2 reference software (v1.0.0),
https://github.com/AOMediaCodec/avm

[3] Sarah Parker, Yue Chen, David Barker, Peter de Rivaz, Debargha Mukherjee,
"Global and Locally Adaptive Warped Motion Compensation in Video
Compression," IEEE International Conference on Image Processing (ICIP),
pp. 275-279, 2017.
