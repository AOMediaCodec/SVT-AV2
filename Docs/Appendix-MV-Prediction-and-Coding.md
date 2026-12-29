[Top level](../README.md)

# Motion Vector Prediction and Coding

This appendix covers how SVT-AV2 sets up the reference frames of an inter
frame, how motion vectors (MVs) are predicted, and how they are coded. Warped
motion, global motion and the sub-pel/interpolation filter search have their
own appendices ([local warped motion](Appendix-Local-Warped-Motion.md),
[global motion](Appendix-Global-Motion.md),
[sub-pel and interpolation filter search](Appendix-Compliant-Subpel-Interpolation-Filter-Search.md)).
The open-loop ME that produces the starting MVs is described in
[open-loop motion estimation](Appendix-Open-Loop-Motion-Estimation.md).
TIP, optical flow refinement and decoder-side MV refinement are covered in
[TIP](Appendix-TIP.md) and
[optical flow and MV refinement](Appendix-Optical-Flow-and-MV-Refinement.md).

## 1. Description of the algorithm

### 1.1 Reference frames

AV2 keeps a decoded picture buffer (DPB) of `NumRefFrames` slots (8 unless
`explicit_num_ref_frames` is set). An inter frame uses up to `REFS_PER_FRAME`
= 7 references, held in one ranked list: reference index 0 is the most
important one. There are no fixed AV1-style names (LAST, GOLDEN, ...).

The list can be built in two ways:

- **Implicit.** The decoder ranks the distinct DPB frames with the get ref
  frames process
  ([7.7](https://av2.aomedia.org/v1.0.0/index.html#get_ref_frames_process)).
  The score combines the temporal distance and the `base_q_idx` of each
  frame. No reference index is sent.
- **Explicit.** The frame header sends `num_total_refs` and one
  `ref_frame_idx[i]` per reference
  ([5.18.2](https://av2.aomedia.org/v1.0.0/index.html#frame_header_info_syntax)).
  This is allowed per frame (`frame_explicit_ref_frame_map`) only when the
  sequence header sets `explicit_ref_frame_map`
  ([5.4.6](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax)).

Compound prediction uses a pair of references from the same list, including
the same reference twice when `num_same_ref_compound` allows it.

### 1.2 MV prediction

The find MV stack process
([7.12.2](https://av2.aomedia.org/v1.0.0/index.html#find_mv_stack_process))
builds, for each reference (or reference pair), a list of up to
`MAX_REF_MV_STACK_SIZE` = 6 MV predictors. The dynamic reference list (DRL)
index `drl_mode` selects one of the first `max_drl_bits_minus_1 + 2` entries
([5.20.7.8](https://av2.aomedia.org/v1.0.0/index.html#read_drl_idx_syntax)).
The candidates come from:

- **Spatial neighbors.** Scans of the above and left rows/columns and of
  further positions (scan col, scan point,
  [7.12.2.5](https://av2.aomedia.org/v1.0.0/index.html#scan_col_process),
  [7.12.2.6](https://av2.aomedia.org/v1.0.0/index.html#scan_point_process)).
  Each candidate gets a weight.
- **Temporal MVs (TMVP).** When `use_ref_frame_mvs` is 1, the motion field
  estimation process
  ([7.9](https://av2.aomedia.org/v1.0.0/index.html#motion_field_estimation_process))
  projects the stored MVs of the references onto the current frame. The
  temporal scan
  ([7.12.2.7](https://av2.aomedia.org/v1.0.0/index.html#temporal_scan_process))
  then adds projected candidates. AV2 can project with a 1x or 2x sampling
  step (`tmvp_sample_step_minus_1`, only signaled for SB sizes above 64x64).
- **MV trajectory.** When `enable_mv_traj` is 1, the projection process
  ([7.9.3](https://av2.aomedia.org/v1.0.0/index.html#projection_process))
  also records MV trajectories across the references. The derived candidate
  processes use them to map a neighbor MV that points to another reference
  onto the current reference.
- **Derived candidates.** Single-reference MVs of the neighbors are combined
  or scaled into extra candidates
  ([7.12.2.14](https://av2.aomedia.org/v1.0.0/index.html#compound_add_derived_process),
  [7.12.2.16](https://av2.aomedia.org/v1.0.0/index.html#single_add_derived_process),
  [7.12.2.22](https://av2.aomedia.org/v1.0.0/index.html#fill_mvp_from_derived_smvp_process)).
- **Reference MV bank.** When `enable_refmvbank` is 1, a bank of recently
  coded MVs (`REF_MV_BANK_SIZE` = 4 entries per reference or reference pair)
  fills the stack when it is not full
  ([7.12.2.21](https://av2.aomedia.org/v1.0.0/index.html#fill_mvp_from_ref_mv_bank_process)).
  The bank is cleared at the start of each superblock row
  (`clear_left_context()`). At the start of each superblock,
  `reset_refmv_bank()` resets the hit counters and, outside the first row of
  the tile, adds up to four inter blocks of the row above the superblock
  ([5.20.2.2](https://av2.aomedia.org/v1.0.0/index.html#reset_refmv_bank_function)).
  A warp parameter bank is maintained the same way for the warp modes.

**DRL reorder.** `disable_drl_reorder` and `constrain_drl_reorder` in the
sequence header select `DrlReorder`. With `DRL_REORDER_ALWAYS`, the candidate
with the highest weight among the nearest (adjacent) candidates is moved to
index 0, and TMVP candidates are never given priority over the adjacent
spatial candidates. With `DRL_REORDER_CONSTRAINT`, the reorder only happens
when TMVP has no priority and there are at least four nearest candidates.

### 1.3 Inter modes

Single reference: `NEARMV`, `NEWMV`, `GLOBALMV`, `WARPMV` and `WARP_NEWMV`.
Compound: `NEAR_NEARMV`, `NEAR_NEWMV`, `NEW_NEARMV`, `NEW_NEWMV`,
`GLOBAL_GLOBALMV` and `JOINT_NEWMV`, plus their optical flow variants when
`use_optflow` is set
([5.20.7.6](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)).
`NEAR_NEARMV` and `NEAR_NEWMV` code two DRL indices, one per reference list
(`has_second_drl()`); the other modes code one. AV2 has no `NEARESTMV`.

### 1.4 MV coding tools

The MV difference (MVD) is coded with `read_mv()`
([5.20.7.20](https://av2.aomedia.org/v1.0.0/index.html#mv_syntax)) and
applied by `assign_mv()`
([5.20.7.13](https://av2.aomedia.org/v1.0.0/index.html#assign_mv_syntax)).
AV2 adds the following tools on top of the AV1 scheme:

- **MV precision.** The frame header selects `FrameMvPrecision`: quarter-pel
  (`use_qtr_precision_mv`), eighth-pel or half-pel
  (`allow_high_precision_mv`), or full-pel when `force_integer_mv` is set.
- **Flexible MV resolution.** When `enable_flex_mvres` is 1, a block with a
  NEWMV component sends `use_most_probable_precision`, and, if it is 0,
  `pb_mv_precision`. This lets the block code its MVD at a lower precision
  than the frame precision (down to 8-pel). Below half-pel, the predictor is
  rounded to the block precision before the MVD is added.
- **Adaptive MVD (AMVD).** When `enable_adaptive_mvd` is 1, `use_amvd` is
  sent for the modes allowed by `allow_amvd_mode()` (the modes with a NEWMV
  component, except the warp modes). An AMVD block uses the frame precision
  and codes its MVD with `mv_joint` and, for each non-zero component, an
  `amvd_index` into the magnitude table {2, 4, 6, 8, 16, 32, 64, 128} (1/8-pel
  units) instead of the shell-based coder
  ([5.20.7.21](https://av2.aomedia.org/v1.0.0/index.html#mv_component_syntax)).
- **Joint MVD (`JOINT_NEWMV`).** For a pair of distinct references, only the
  MVD of the base list (the reference farther from the current frame) is
  coded. The MVD of the other list is the projection of the coded MVD by the
  ratio of the frame distances, optionally scaled by `jmvd_scale_mode`
  (five scale modes, three with AMVD). `JOINT_NEWMV` is selected by `is_joint`
  and is always available for distinct-reference compound blocks; it has no
  sequence flag.
- **MVD sign derivation.** When `enable_mvd_sign_derive` is 1, the sign of the
  last non-zero MVD component is not coded: it is the parity of the sum of
  the MVD magnitudes (`is_mvd_sign_derive_allowed()` in
  [5.20.7.13](https://av2.aomedia.org/v1.0.0/index.html#assign_mv_syntax)).
  It applies only to non-AMVD, simple-translation blocks with a NEWMV
  component and no NEAR component, with `MvPrecision` below quarter-pel and
  `FrameMvPrecision` not above quarter-pel, outside screen content tools.
  `NEW_NEWMV` needs at least four non-zero components, and compound blocks
  need DRL index 0.

### 1.5 Skip mode

Skip mode codes a compound `NEAR_NEARMV` block with no residual, no mode
information, and the DRL index as the only side information. The frame
header enables it with `skip_mode_present`
([5.18.8.2](https://av2.aomedia.org/v1.0.0/index.html#skip_mode_params_syntax)).
In AV2, the skip mode references are the references with index 0 and 1 when
their distances to the current frame differ by at most 1, and reference 0
twice otherwise. The skip mode MV candidates come from a dedicated stack,
and the compound weight (`CwpIdx`) is taken from the selected stack entry.
The interpolation filter is inferred (`EIGHTTAP_SHARP`).

## 2. Implementation of the algorithm

### 2.1 Reference frame setup

The reference structure is set in the picture decision process
(`pd_process.c`) and finalized in the picture manager process
(`pic_manager_process.c`):

- The prediction structure (`pred_structure.c`) gives each picture a list of
  DPB slots in priority order. `set_ref_count()` (`pd_process.c`) removes the
  duplicate references and caps the list at `base_ref_count` (temporal layer 0)
  or `non_base_ref_count` (other layers) of the MRP controls.
- With `implicit_ref_ctrls.ranked_refs`, `set_ref_count()` first appends the
  DPB frames that are missing from the list, so that up to 7 distinct frames
  are used.
- After ME, `apply_implicit_ref_order()` (`pic_manager_process.c`) ranks the
  DPB as the decoder does with `svt_av2_get_implicit_ref_frames()`
  (`pred_structure.c`). That function builds the AVM reference map pairs and
  calls AVM's `av2_get_ref_frames()`. If the ranking selects the same frames,
  the references are reordered to the decoder's order and the ME results,
  global motion parameters and order hints are permuted accordingly. The
  frame then uses the implicit mapping. As in the decoder, the DPB slots
  emptied by a key frame (stored in the first slot it refreshes only) are not
  ranked.
  The ranking may contain one frame that is not in the encoder's list. That
  frame then takes the place of the encoder reference that the ranking left
  out: it has no ME results (its ME candidates are marked invalid) and
  default global motion parameters. With two or more such frames, the
  explicit map is kept.
- With fixed q-index offsets (`--use-fixed-qindex-offsets 1`), the
  `base_q_idx` of every frame is known in picture decision
  (`svt_av2_fixed_offsets_qindex()`, `rc_crf_cqp.c`), so `set_ranked_refs()`
  (`pd_process.c`) replaces the reference list of each inter B-frame with the
  decoder's ranking of the picture decision DPB, as long as it has between 1
  and the MRP maximum number of references.
- For frames that were not reordered, `implicit_ref_frame_map_matches()`
  checks whether the decoder's ranking happens to give the encoder's list.
  If it does, the implicit mapping is used.
- `svt_av2_implicit_ref_frame_map_allowed()` restricts the implicit mapping to
  single-layer `INTER_FRAME`s at the full frame size, outside bridge frames.
  When `cm->implicit_ref_frame_map` is 0, the frame header sends the explicit
  map.
- The ranking reads the `base_q_idx` and the size of every DPB slot picture.
  With implicit references on, the picture manager therefore starts a picture
  only once all its DPB slot pictures are available, not only its references,
  so the reference list does not depend on thread timing.
- Short refresh frame flags (`enable_short_refresh_frame_flags`) are on for
  random access with closed GOPs (`--irefresh-type 2`), except flat IPP and
  all intra (`av2_fill_sequence_header_defaults()`). Each frame then refreshes
  at most one DPB slot and the frame header signals its index instead of the
  8-bit refresh mask.
- `av2_set_all_ref_frame_type()` (`pd_process.c`) lists the reference types
  searched by MD: every single reference, and the compound pairs with
  `ref0 < RANKED_REF0_TO_PRUNE` (3) and `ref1 > ref0`. Same-reference compound
  is not used (`num_same_ref_compound` = 0).

#### MRP levels

`set_mrp_ctrl()` (`enc_handle.c`) sets the multi-reference controls.

##### Table 1. MRP controls used by the supported presets.

| **Signal**         | **Description**                                      | **Level 1 (MRS)** | **Level 2 (MR-M5)** |
| ------------------ | ---------------------------------------------------- | ----------------- | ------------------- |
| referencing_scheme | 1: top-layer pictures may also be used as references | 1                 | 1                   |
| base_ref_count     | Max references for temporal layer 0 pictures         | 7                 | 7                   |
| non_base_ref_count | Max references for the other pictures                | 7                 | 7                   |
| more_5L_refs       | Use extra references in 5-layer and deeper mini-GOPs | 1                 | 1                   |
| safe_limit_nref    | Limit the references based on the ME zero-MV SAD     | 0                 | 0                   |
| safe_limit_zz_th   | Zero-MV SAD threshold of `safe_limit_nref`           | 0                 | 0                   |
| pme_ref0_only      | PME only on reference 0 for non-base pictures        | 0                 | 0                   |

Levels 1 and 2 are identical: every supported preset uses up to 7
references.

#### Implicit reference levels

`set_implicit_ref_ctrls()` (`enc_mode_config.c`). The level comes from
`svt_aom_get_implicit_ref_level_default()`: level 1 for MRS to M5 (level 2
is used by the faster, unsupported presets). It is 0 (off) when S-frames are enabled (`sframe_dist` or `sframe_posi`) and in the
all-intra path.

##### Table 2. Implicit reference controls.

| **Level** | **enabled** | **ranked_refs** | **Description**                                                                                 |
| --------- | ----------- | --------------- | ----------------------------------------------------------------------------------------------- |
| 0         | 0           | 0               | Explicit map on every inter frame                                                               |
| 1         | 1           | 1               | Fill the list with the missing DPB frames, then reorder the references to the decoder's ranking |
| 2         | 1           | 0               | Implicit map only when the decoder's ranking matches the encoder's list (M6 and above, rtc)     |

### 2.2 MV prediction

MD builds the MV stacks once per block, before candidate injection, in
`svt2_generate_mvp_table()` (`product_coding_loop.c`). For each reference type
of the frame, and for TIP when it is allowed, it calls AVM's
`av2_find_mv_refs()` and `av2_find_mode_ctx()` (`avm_compat/av2/common/mvref_common.c`).
This fills `xd->ref_mv_stack`, `xd->ref_mv_count`, `xd->weight`, the global MVs and
the warp reference list (`xd->warp_param_stack`). The stack is not built when
the fast rate is off (`ctx->shut_fast_rate`).

- **Skip mode stack.** `av2_inject_skip_mode_candidates()` (`mode_decision.c`)
  calls `av2_find_mv_refs()` again with `skip_mode` set to fill
  `xd->skip_mvp_candidate_list`.
- **Banks.** The reference MV bank and the warp parameter bank are carried in
  `xd->ref_mv_bank` and `xd->warp_param_bank`. Each block saves the bank state
  on entry (`initial_ref_mv_bank`). When the final mode is committed,
  `svt_aom_update_mi_map()` (`adaptive_mv_pred.c`) restores it and calls
  `av2_update_ref_mv_bank()` and `av2_update_warp_param_bank()`. In
  `enc_dec_process.c`, the banks are cleared at the first SB of each SB row
  and otherwise inherited from the previous SB (`pcs->ref_mv_bank_array`),
  then `av2_reset_refmv_bank()` runs as in the decoder.
- **Motion field.** In the MD configuration process (`md_config_process.c`),
  `av2_setup_ref_frame_sides()` runs on every frame. When
  `allow_ref_frame_mvs` is 1, `av2_setup_motion_field()` projects the stored
  MVs of the references, including the MV trajectory maps. SVT pins
  `tmvp_sample_step` to 1, because AVM's `av2_fill_tpl_mvs_sample_gap()`
  (needed for step 2) is not ported.
- **MV storage.** After the final coding of each block of a reference
  picture, `av2_copy_frame_mvs()` (or `av2_copy_frame_refined_mvs()` for
  blocks with refined sub-block MVs) in `coding_loop.c` stores the MVs used by
  later frames' projection. The buffer is only allocated when `mfmv_enabled`
  is set.

#### MFMV (TMVP) levels

`svt_aom_set_mfmv_config()` sets `scs->mfmv_enabled` from `--enable-mfmv`
(-1: on for M10 and below in the non-rtc paths). The sequence header always
sets `enable_ref_frame_mvs` = 1. The per-frame flag `allow_ref_frame_mvs` is
set by `mfmv_controls()` with the level chosen in
`svt_aom_sig_deriv_mode_decision_config_default()`. The level is 0 for intra
frames, in error resilient mode, or when `mfmv_enabled` is 0.

##### Table 3. MFMV levels.

| **Level** | **allow_ref_frame_mvs**                                                                                                                                                  |
| --------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 0         | 0                                                                                                                                                                        |
| 1         | 1 on every inter frame                                                                                                                                                   |
| 2 to 6    | 1 on a base-layer frame whose TPL r0 is below 0.15, 0.13, 0.10, 0.07 or 0.05 (levels 2 to 6), or when reference 0 or 1 used MFMV; 1 on every inter frame when TPL is off |

### 2.3 Mode decision search

`generate_md_stage_0_cand()` (`mode_decision.c`) injects the inter
candidates in this order. 4x4 blocks have no inter candidates. Compound candidates need `reference_mode` = `REFERENCE_MODE_SELECT`
and a block size that allows compound.

| **Injector**                                                              | **Modes**                                                                                  | **MV source**                                                |
| ------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------ | ------------------------------------------------------------ |
| `av2_inject_skip_mode_candidates()`                                       | skip mode `NEAR_NEARMV`                                                                    | Every DRL entry of the skip mode stack                       |
| `av2_inject_near_candidates()`                                            | `NEARMV`, `NEAR_NEARMV`, `NEAR_NEARMV_OPTFLOW`                                             | Every DRL entry (compound: every pair of the two DRL lists)  |
| `av2_inject_tip_near_candidates()`                                        | TIP NEAR                                                                                   | TIP reference                                                |
| `av2_inject_global_candidates()`                                          | `GLOBALMV`, `GLOBAL_GLOBALMV`                                                              | Global motion (see the GM appendix)                          |
| `av2_inject_amvd_candidates()`                                            | AMVD `NEWMV`, `NEW_NEARMV`, `NEAR_NEWMV`, `NEW_NEWMV`, `JOINT_NEWMV`, `NEAR_NEWMV_OPTFLOW` | AVM AMVD searches around each DRL predictor                  |
| `av2_inject_new_near_candidates()`                                        | `NEW_NEARMV`, `NEAR_NEWMV`, `NEAR_NEWMV_OPTFLOW`                                           | ME MV for the NEW side, DRL entry for the NEAR side          |
| `av2_inject_new_candidates()`                                             | `NEWMV`, `NEW_NEWMV` (+ compound `WARP_CAUSAL`)                                            | ME MV refined in MD (full-pel refinement and sub-pel search) |
| `av2_inject_tip_new_candidates()`                                         | TIP NEWMV                                                                                  | TIP reference                                                |
| `av2_inject_jmvd_candidates()`                                            | `JOINT_NEWMV`                                                                              | AVM single-side compound search on the base list             |
| `av2_inject_warp_candidates()`, `av2_inject_warp_new_candidates()`        | `WARPMV`, `WARP_NEWMV`                                                                     | See the local warped motion appendix                         |
| `av2_inject_bipred3x3_candidates()`, `av2_inject_unipred3x3_candidates()` | 3x3 refinements                                                                            | Disabled                                                     |
| `av2_inject_pme_candidates()`                                             | `NEWMV`, `NEW_NEWMV`                                                                       | PME MV (search around the MV predictors)                     |
| `av2_inject_optflow_candidates()`                                         | `*_OPTFLOW` copies                                                                         | Same MVs as the compound-average base candidate              |

Notes on the search:

- **MV rate.** The MD motion searches (full-pel refinement, sub-pel search,
  PME) cost the MV with the entropy-based model: `svt_mv_cost()` (`mcomp.h`)
  calls `av2_get_mvd_rate()` (`mcomp2.c`), which rounds the predictor to the
  frame MV precision (`fr_mv_precision`) and reads the MVD rate from the MD
  MV cost tables (`md_rate_est_ctx->mv_costs`, `get_vq_mvd_cost()` from AVM).
  The full-pel SAD cost (`svt_aom_fp_mvsad_err_cost()`) uses the full-pel
  predictor, as AVM `mvsad_err_cost()` does.
- **DRL index of a NEWMV component.** `av2_choose_best_mvref()` picks the DRL
  index with the lowest DRL rate plus MVD rate. At half-pel and quarter-pel,
  each DRL entry is costed with the MV moved to the phase of that predictor.
  `make_mv_precision_compliant()` then moves the MV so that its MVD can be
  coded at the block precision.
- **Conformance checks.** `svt2_is_valid_new_mv()` drops a candidate whose MVD
  cannot be signaled (`is_valid_mv_diff()`, at most `1 << MV_IN_USE_BITS` per
  component) or cannot satisfy the MVD sign derivation.
  `av2_check_newmv_joint_nonzero()` drops NEWMV-type candidates with an
  all-zero MVD.
- **Compound NEW search.** With `comp_mv_search_ctrls.enabled`,
  `svt2_compound_new_mv_search()` refines the NEW MV(s) of `NEW_NEARMV`,
  `NEAR_NEWMV` and `NEW_NEWMV` against the other prediction. It uses AVM's
  `av2_compound_single_motion_search_interinter()` or
  `av2_joint_motion_search()` (`motion_search_facade.c`). With
  `reuse_single_newmv`, only `NEW_NEWMV` is refined.
- **JOINT_NEWMV.** The candidates are injected for the reference pairs that
  are on opposite sides of the current frame at equal distance (as AVM's
  `handle_newmv()`), with ME data on the base list. For each DRL index up to
  `jmvd_ctrls.max_drl` and each of the five `jmvd_scale_mode` values, the
  base-list MV is searched with `av2_compound_single_motion_search_interinter()`.
  The other MV is derived with `get_othermv_for_jointmv_mode()`, as the
  decoder does. A reference pair is skipped when the larger MVP distortion
  of the two references (`best_fp_mvp_dist`) is below `dist_vs_mvd_th` times
  an MVD rate estimate, or below `mvp_dist_th` per pixel. Each candidate
  also gets its CWP weight variants (`av2_inject_cwp_candidates()`, see the
  [compound appendix](Appendix-Compound-Mode-Prediction.md)).
- **AMVD.** For each DRL index up to `amvd_ctrls.max_drl`, the AMVD MVs are
  searched with AVM's `av2_amvd_single_motion_search()`,
  `av2_compound_single_motion_search_interinter()` (AMVD branch) and
  `av2_amvd_joint_motion_search()`. The search starts from the DRL
  predictor, not from the ME MV. The AMVD `JOINT_NEWMV` candidates also get
  their CWP weight variants.
- **Flexible MV resolution.** `av2_inject_flex_mv_candidates()` copies each
  translational NEWMV-type candidate that is at the frame precision to the
  lower precisions allowed by `FlexMvCtrls`, including the PME candidates. It
  rounds the coded MV(s), picks the DRL index again and re-derives the other
  MV of `JOINT_NEWMV`. No new search is done. Duplicates are skipped.
- **MVD sign derivation.** `svt2_mvd_sign_derive_adjust()` (`mode_decision.c`)
  runs at injection, when `is_mvd_sign_derive_allowed()` holds but the
  candidate's MVD does not satisfy the parity rule:
  - With one coded MVD, it tries the 3x3 neighborhood of the MVD at the block
    precision.
  - With two coded MVDs (`NEW_NEWMV`), it changes one component at a time by
    +1 or -1 step, as AVM's `av2_adjust_mvs_for_derive_sign()`.

  Each valid position is costed with a luma prediction, the curve-fit model
  RD (`model_rd_for_sb_with_curvfit()`, or `model_rd_for_sb_with_curvfit_lbd()`
  on an 8-bit prediction in 8-bit encodes) and the MV rate without the derived
  sign. The candidate is dropped when no valid position exists. In practice
  the tool only acts on flexible-MV-resolution candidates, since it needs a
  block precision below quarter-pel.
- **Skip mode.** Skip mode candidates are injected in every partitioning pass,
  including PD_PASS_0. They are not added to the duplicate list, so the
  regular `NEAR_NEARMV` with the same MVs is still evaluated.
- **NEAR_NEARMV for the same reference** requires the second DRL index to be
  larger than the first, as in `write_drl_idx()`.
- **NEAR DRL caps.** At M5, in PD_PASS_1, `NEARMV` is injected for at
  most the first 3 DRL entries (`near_drl_cap`) and `NEAR_NEARMV` for at most
  the first 2 entries of each list (`near_near_drl_cap`).
- **Full-pel search pattern.** The full-pel searches of the AVM motion
  searches (TIP `NEWMV`, compound, JMVD, AMVD, warp) use the diamond pattern
  at MR to M5 (`cm->fast_mv_search`, `mv_search_method` = `DIAMOND`) and the
  n-step pattern (`NSTEP`) at MRS and on screen content pictures
  (`sc_class1`). Blocks with a 256-sample side take the next faster pattern
  (`get_faster_search_method()`, `mcomp2.c`): `DIAMOND` instead of `NSTEP`,
  and the big diamond (`BIGDIA`) instead of `DIAMOND`. Flexible MV precision
  (on at MRS to M5) supports `BIGDIA` only at one-pel precision with
  `cm->fast_mv_search` 1: otherwise these blocks fall back to `DIAMOND`, or to
  `NSTEP` when `cm->fast_mv_search` is 0. When the shorter side of the picture
  is 2160 or more, `cm->fast_mv_search` is turned off on temporal layers 0 and
  1 while the search method stays `DIAMOND`, so only the blocks with a
  256-sample side change: they use `NSTEP`.
- **Reference pruning.** `svt_aom_set_dist_based_ref_pruning_controls()`
  prunes, per candidate group, the references whose ME/PME distortion
  deviates from the best one by more than `max_dev_to_best` percent;
  references 0 and 1 are kept (`closest_refs`). With pruning on,
  `is_valid_comp_ref_priority()` limits the compound pairs of the NEW-type
  modes (and of `NEAR_NEARMV` above M0) to the first `reduce_comp_refs` = 2
  pairs of `comp_ref_priority`, i.e. (0, 1) and (0, 2).
- **Far reference probe** (pruning levels 2 and 3, MRS and MR). In a block that the two
  closest references predict badly, `probe_far_refs()` keeps all references, and
  the compound pairs of the far ones, if a far reference (past the two closest)
  predicts the block better. All errors are full-pel variances. Badly: the ME
  error of the better closest reference, per 16x16 area, is at least
  `far_ref_near_err_th` = 400% of the picture median of the same error
  (`init_far_ref_probe()`). Better: the error of the far reference, alone or
  averaged with the better closest one, is more than `far_ref_margin` = 10%
  below the best of the two closest ones, alone and averaged. From the third
  mini-GOP after a key frame, a picture runs the probe only if its references
  coded at least `far_ref_min_usage` = 9.5% of their area with far references
  (`ref_far_usage`; the pictures of the first mini-GOP are not counted).

### 2.4 Frame-level MV settings

- `set_frame_mv_precision()` (`md_config_process.c`) sets `fr_mv_precision`.
  It uses eighth-pel when the q-index is below 128, or below 196 when more
  than 50% of the area of the two nearest references was coded with
  eighth-pel MVs. The q-index is `base_q_idx` in the 8-bit scale: the
  bit-depth offset (48 at 10-bit, `svt_av2_get_qindex_bit_depth_offset()`)
  is subtracted, so 8-bit and 10-bit use the same thresholds. Otherwise it
  uses quarter-pel. As in libavm, quarter-pel is always used when
  `enable_flex_mvres` is 1 (MRS to M5) and the input is 4K or larger, or
  1080p or larger with screen content tools on.
  Integer MVs are never forced (`cur_frame_force_integer_mv` = 0).
  `use_pb_mv_precision` follows `enable_flex_mvres`, as the decoder derives
  it.
- `max_drl_bits` = `def_max_drl_bits`, from
  `svt_aom_get_max_drl_bits_default()`: 3 at MRS to M2 (up to 4 DRL entries
  per reference) and 1 at M3 to M5 (2 DRL entries). The rtc and all intra
  paths use 3 (`svt_aom_get_max_drl_bits_rtc()`,
  `svt_aom_get_max_drl_bits_allintra()`). The frame-level change is not used
  (`allow_frame_max_drl_bits` = 0).
- `skip_mode_flag` is set to `skip_mode_allowed`, which comes from AVM's
  `av2_setup_skip_mode_allowed()` (`md_config_process.c`).
- `reference_mode` is `REFERENCE_MODE_SELECT` on every inter frame.

### 2.5 Control tokens/flags

##### Table 4. Control tokens/flags for MV prediction and coding.

| **Flag**                                                    | **Level (Sequence/Picture/Block)** | **Description**                                                                                                                                 | **Where set**                                      |
| ----------------------------------------------------------- | ---------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------- |
| `--enable-mfmv`                                             | Sequence (CLI)                     | -1: auto (on for M10 and below), 0: off, 1: on. Controls `scs->mfmv_enabled`                                                                    | `svt_aom_set_mfmv_config()`                        |
| mrp_ctrls                                                   | Sequence                           | Number of references per picture (Table 1)                                                                                                      | `set_mrp_ctrl()` (`enc_handle.c`)                  |
| implicit_ref_ctrls                                          | Sequence                           | Implicit reference ranking (Table 2)                                                                                                            | `set_implicit_ref_ctrls()`                         |
| enable_explicit_ref_frame_map                               | Sequence                           | Always 1, so each frame can choose the explicit or implicit map                                                                                 | `av2_fill_sequence_header_defaults()`              |
| order_hint_info.enable_ref_frame_mvs                        | Sequence                           | Always 1                                                                                                                                        | `av2_fill_sequence_header_defaults()`              |
| enable_mv_traj                                              | Sequence                           | Always 1                                                                                                                                        | `av2_fill_sequence_header_defaults()`              |
| enable_drl_reorder                                          | Sequence                           | Always `DRL_REORDER_ALWAYS`                                                                                                                     | `av2_fill_sequence_header_defaults()`              |
| def_max_drl_bits                                            | Sequence                           | 3 (4 DRL entries) at MRS to M2, 1 (2 DRL entries) at M3 to M5                                                                                   | `av2_fill_sequence_header_defaults()`              |
| enable_refmvbank                                            | Sequence                           | `svt_aom_get_refmvbank_level()`; 0 in all intra                                                                                                 | `av2_fill_sequence_header_defaults()`              |
| enable_adaptive_mvd                                         | Sequence                           | 1 when the AMVD level is non-zero                                                                                                               | `av2_fill_sequence_header_defaults()`              |
| enable_joint_mvd                                            | Sequence (encoder only)            | 1 when the JMVD level is non-zero; not signaled                                                                                                 | `av2_fill_sequence_header_defaults()`              |
| enable_flex_mvres                                           | Sequence                           | 1 when the flexible MV level is non-zero                                                                                                        | `av2_fill_sequence_header_defaults()`              |
| enable_mvd_sign_derive                                      | Sequence                           | `mvd_sign_derive_ctrls.enabled`                                                                                                                 | `set_mvd_sign_derive_ctrls()`                      |
| allow_ref_frame_mvs                                         | Picture                            | Per-frame TMVP (Table 3)                                                                                                                        | `mfmv_controls()`                                  |
| implicit_ref_frame_map                                      | Picture                            | 1: no reference map in the frame header                                                                                                         | `pic_manager_process.c`                            |
| fr_mv_precision                                             | Picture                            | Frame MV precision                                                                                                                              | `set_frame_mv_precision()`                         |
| skip_mode_flag                                              | Picture                            | Equal to `skip_mode_allowed`                                                                                                                    | `md_config_process.c`                              |
| amvd_level, jmvd_level, flex_mv_level, comp_mv_search_level | Picture                            | MD levels (section 3)                                                                                                                           | `svt_aom_sig_deriv_mode_decision_config_default()` |
| dist_based_ref_pruning                                      | Picture                            | Reference pruning level; 0 when there are 2 references or fewer                                                                                 | `svt_aom_sig_deriv_mode_decision_config_default()` |
| skip_mode_injection, near_injection, new_near_injection     | Block (MD context)                 | Skip mode is injected in all passes; NEAR and NEW_NEAR are off in PD_PASS_0; NEW_NEAR is on base pictures only at M1 to M3 and off at M4 and M5 | `svt_aom_sig_deriv_enc_dec_default()`              |
| near_drl_cap, near_near_drl_cap                             | Block (MD context)                 | 3 and 2 in PD_PASS_1 at M5, else 0 (no cap)                                                                                                     | `svt_aom_sig_deriv_enc_dec_default()`              |
| fast_mv_search, mv_search_method                            | Picture                            | Diamond full-pel pattern at MR to M5 outside screen content, n-step otherwise                                                                   | `svt_aom_sig_deriv_mode_decision_config_default()` |
| reduce_max_drl_refmvs                                       | Block (MD context)                 | 1 above MRS (0 at MRVS and MRS): `NEAR_NEARMV` and `NEAR_NEWMV` search one DRL index less per list                                              | `svt_aom_sig_deriv_enc_dec_default()`              |
| reduce_comp_refs_near_near                                  | Block (MD context)                 | 1 above M0: the compound pair limit also applies to `NEAR_NEARMV`                                                                               | `svt_aom_sig_deriv_enc_dec_default()`              |

All MD levels are forced to 0 in PD_PASS_0.

## 3. Optimization of the algorithm

### 3.1 Levels

##### Table 5. AMVD controls (`set_amvd_controls()`).

| **Level** | **inj_new** | **inj_near_new** | **inj_new_new** | **inj_joint_new** | **inj_near_new_opfl** | **inj_opfl** | **max_drl** | **dist_vs_mvd_th** |
| --------- | ----------- | ---------------- | --------------- | ----------------- | --------------------- | ------------ | ----------- | ------------------ |
| 0         | off         | -                | -               | -                 | -                     | -            | -           | -                  |
| 1         | 1           | 1                | 1               | 1                 | 1                     | 1            | max         | 0                  |
| 2         | 1           | 0                | 1               | 1                 | 0                     | 1            | 2           | 0                  |
| 3         | 1           | 0                | 0               | 1                 | 0                     | 1            | 2           | 0                  |

##### Table 6. JMVD controls (`set_jmvd_controls()`).

| **Level** | **enabled** | **max_drl** | **mvp_dist_th** | **dist_vs_mvd_th** |
| --------- | ----------- | ----------- | --------------- | ------------------ |
| 0         | 0           | -           | -               | -                  |
| 1         | 1           | max         | 0               | 0                  |
| 2         | 1           | 1           | 10              | 20                 |

##### Table 7. Compound NEW MV search controls (`set_comp_mv_search_controls()`).

| **Level** | **enabled** | **reuse_single_newmv**                               |
| --------- | ----------- | ---------------------------------------------------- |
| 0         | 0           | -                                                    |
| 1         | 1           | 0: refine `NEW_NEARMV`, `NEAR_NEWMV` and `NEW_NEWMV` |
| 2         | 1           | 1: refine `NEW_NEWMV` only                           |

##### Table 8. Flexible MV resolution controls (`svt_aom_set_flex_mv_controls()`).

| **Level** | **enabled** | **min_precision** | **max_levels** |
| --------- | ----------- | ----------------- | -------------- |
| 0         | 0           | -                 | -              |
| 1         | 1           | 8-pel             | no limit       |
| 2         | 1           | 1-pel             | 1              |

Level 2 injects one extra precision below the frame precision, and never
below full-pel. The PME candidates get the lower precisions at both levels.

### 3.2 Levels per preset

The table gives the levels of the default (random access) path. Low delay
uses the same functions and is experimental. The all-intra path has no inter
tools, and rtc is not supported.

##### Table 9. MV prediction and coding settings per preset.

| **Setting**                                    | **MRVS**  | **MRS**   | **MR**    | **M0**      | **M1**      | **M2**    | **M3**                  | **M4**                  | **M5**                  |
| ---------------------------------------------- | --------- | --------- | --------- | ----------- | ----------- | --------- | ----------------------- | ----------------------- | ----------------------- |
| MRP level (Table 1)                            | 1         | 2         | 2         | 2           | 2           | 2         | 2                       | 2                       | 2                       |
| Implicit reference level                       | 1         | 1         | 1         | 1           | 1           | 1         | 1                       | 1                       | 1                       |
| Reference pruning level (base / non-base)      | 0         | 2 / 3 (1) | 2 / 3 (1) | 4 / 5 (1)   | 4 / 5 (1)   | 4 / 5     | 4 / 5                   | 4 / 5                   | 4 / 5                   |
| MFMV level                                     | 1         | 1         | 1         | 1           | 1           | 1         | 1 (<= 360p), 4 (> 360p) | 1 (<= 360p), 4 (> 360p) | 1 (<= 360p), 4 (> 360p) |
| Reference MV bank (`enable_refmvbank`)         | 1         | 1         | 1         | 1           | 1           | 1         | 1                       | 1                       | 1                       |
| AMVD level                                     | 1         | 1         | 3         | 3           | 3           | 0         | 0                       | 0                       | 0                       |
| JMVD level                                     | 1         | 2         | 2         | 2 (base), 0 | 2 (base), 0 | 0         | 0                       | 0                       | 0                       |
| Compound NEW MV search level                   | 1         | 2         | 2         | 2           | 2           | 2         | 0                       | 0                       | 0                       |
| Flexible MV resolution level                   | 2         | 2         | 2         | 2           | 2           | 2         | 2                       | 2                       | 2                       |
| MVD sign derivation (`enable_mvd_sign_derive`) | 1         | 1         | 1         | 1           | 1           | 0         | 0                       | 0                       | 0                       |
| `def_max_drl_bits`                             | 3         | 3         | 3         | 3           | 3           | 3         | 1                       | 1                       | 1                       |
| `NEW_NEARMV` / `NEAR_NEWMV` injection          | all       | all       | all       | all         | base        | base      | base                    | off                     | off                     |
| NEAR / NEAR_NEAR DRL caps (PD_PASS_1)          | -         | -         | -         | -           | -           | -         | -                       | -                       | 3 / 2                   |
| Full-pel search pattern (2)                    | `NSTEP`   | `NSTEP`   | `DIAMOND` | `DIAMOND`   | `DIAMOND`   | `DIAMOND` | `DIAMOND`               | `DIAMOND`               | `DIAMOND`               |
| `reduce_max_drl_refmvs`                        | 0         | 0         | 1         | 1           | 1           | 1         | 1                       | 1                       | 1                       |
| `reduce_comp_refs_near_near`                   | 0         | 0         | 0         | 0           | 1           | 1         | 1                       | 1                       | 1                       |
| MD ME refinement level (full-pel area)         | 1 (32x16) | 1 (32x16) | 1 (32x16) | 1 (32x16)   | 3 (8x4)     | 3 (8x4)   | 3 (8x4)                 | 3 (8x4)                 | 3 (8x4)                 |
| PME level                                      | 1         | 1         | 1         | 1           | 2           | 3         | 3                       | 3                       | 3                       |

(1) Screen content pictures (`sc_class1` = 1) prune less at MRS to M1: level 0 at
MRS to M0 and 4 at M1, except on the highest temporal layer, which uses level 3
at MRS and MR and level 5 at M0 and M1.

(2) `NSTEP` on screen content pictures at every preset.

The 3x3 uni-pred and bi-pred refinement candidates are compiled out
(`EN_3X3_INJECTION` = 0 in `svt_av2_debug_macros.h`).

With `--fast-decode` 1 or 2 at resolutions above 360p, the MFMV level is 5.
When a sequence flag is 0 (for example `enable_mvd_sign_derive` at M2 to M5),
the tool is not used by the bitstream at all. When the JMVD level is 0, `JOINT_NEWMV` is simply not searched.

The levels are the same for 4:2:0, 4:2:2 and 4:4:4 input.

### 3.3 8-bit and 10-bit

The levels do not depend on the bit depth. The differences are in the data
path:

- 10-bit MD runs fully at 16 bits (`hbd_md` = 1). 8-bit MD builds the
  predictions with the 8-bit kernels.
- The motion searches called from MD run at the MD bit depth. 8-bit encodes
  use `av2_find_best_sub_pixel_tree_lbd()` for the ME and PME sub-pel
  searches (`md_subpel_search()`), the 8-bit twins of the AVM compound, JMVD,
  AMVD, warp and TIP `NEWMV` searches (`av2_joint_motion_search_lbd()`,
  `av2_compound_single_motion_search_lbd()`,
  `av2_amvd_single_motion_search_lbd()`, `av2_single_motion_search_lbd()` and
  the other `*_lbd()` functions of `motion_search_facade.c` and `mcomp2.c`),
  and build the MVD sign search predictions and model RD at 8 bits
  (`av2_enc_build_inter_predictor_lbd()`,
  `model_rd_for_sb_with_curvfit_lbd()`). 8-bit encodes have no 16-bit source
  or reference pictures (see
  [svt-av2-encoder-design.md](svt-av2-encoder-design.md#bit-depth)).
- The frame MV precision thresholds are applied to the q-index in the 8-bit
  scale (section 2.4), so they are the same for both bit depths.

## 4. Signaling

##### Table 10. Syntax elements and the values SVT-AV2 writes.

| **Syntax element**                                                            | **Level** | **Value written by SVT-AV2**                                                  |
| ----------------------------------------------------------------------------- | --------- | ----------------------------------------------------------------------------- |
| `enable_ref_frame_mvs`, `reduced_ref_frame_mvs_mode`                          | Sequence  | 1, 0                                                                          |
| `enable_refmvbank`                                                            | Sequence  | 1 at MRS to M5                                                                |
| `disable_drl_reorder`, `constrain_drl_reorder`                                | Sequence  | 0, 0 (`DRL_REORDER_ALWAYS`)                                                   |
| `explicit_ref_frame_map`                                                      | Sequence  | 1                                                                             |
| `enable_short_refresh_frame_flags`                                            | Sequence  | 1 for random access with closed GOPs (not flat IPP or all intra), 0 otherwise |
| `explicit_num_ref_frames`                                                     | Sequence  | 0 (8 DPB slots)                                                               |
| `seq_max_drl_bits_minus_1`, `allow_frame_max_drl_bits`                        | Sequence  | 2 at MRS to M2 and 0 at M3 to M5; 0                                           |
| `num_same_ref_compound`                                                       | Sequence  | 0                                                                             |
| `enable_mv_traj`                                                              | Sequence  | 1                                                                             |
| `enable_adaptive_mvd`                                                         | Sequence  | 1 at MRS to M1, 0 otherwise                                                   |
| `enable_mvd_sign_derive`                                                      | Sequence  | 1 at MRS to M1, 0 otherwise                                                   |
| `enable_flex_mvres`                                                           | Sequence  | 1 at MRS to M5                                                                |
| `frame_explicit_ref_frame_map`                                                | Frame     | 0 when the implicit map gives the encoder's list, 1 otherwise                 |
| `num_total_refs`, `ref_frame_idx[i]`                                          | Frame     | Sent with the explicit map; up to 7 references                                |
| `use_ref_frame_mvs`                                                           | Frame     | `allow_ref_frame_mvs` (Table 3)                                               |
| `tmvp_sample_step_minus_1`                                                    | Frame     | 0 (only sent for SB sizes above 64x64)                                        |
| `use_qtr_precision_mv`, `allow_high_precision_mv`                             | Frame     | Quarter-pel or eighth-pel (section 2.4)                                       |
| `skip_mode_present`                                                           | Frame     | 1 when skip mode is allowed                                                   |
| `skip_mode`, `drl_mode`                                                       | Block     | Chosen by MD                                                                  |
| `single_mode`, `is_joint`, `compound_mode_non_joint`, `use_optflow`           | Block     | Chosen by MD                                                                  |
| `use_amvd`, `jmvd_scale_mode`                                                 | Block     | Chosen by MD                                                                  |
| `use_most_probable_precision`, `pb_mv_precision`                              | Block     | Chosen by MD (flexible MV resolution)                                         |
| MVD (`shell_set`, `shell_class`, ..., or `mv_joint`, `amvd_index`; `mv_sign`) | Block     | Coded by AVM's `av2_encode_mv()`; the derived sign is not written             |

The block-level syntax is written by `entropy_coding.c: pack_inter_mode_mvs()`
(ported from the AVM function of the same name), and the sequence and frame
headers by `avm_bitstream.c`.

## 5. Code provenance

##### Table 11. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                                                                                                                                                         | **Origin**                                                                                  |
| --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/mvref_common.c`: `av2_find_mv_refs()`, `av2_find_mode_ctx()`, `av2_setup_motion_field()`, `av2_setup_ref_frame_sides()`, `av2_copy_frame_mvs()`, `av2_copy_frame_refined_mvs()`, `av2_update_ref_mv_bank()`, `av2_update_warp_param_bank()`, `av2_setup_skip_mode_allowed()` | libavm `av2/common/mvref_common.c`                                                          |
| `avm_compat/av2/common/pred_common.c`: `av2_get_ref_frames()`                                                                                                                                                                                                                                       | libavm `av2/common/pred_common.c`                                                           |
| `avm_compat/av2/common/mv2.h`, `reconinter.h` (`is_mvd_sign_derive_allowed()`, `get_joint_mvd_base_ref_list()`, ...)                                                                                                                                                                                | libavm `av2/common/mv.h`, `av2/common/reconinter.h`                                         |
| `avm_compat/av2/encoder/motion_search_facade.c`: `av2_single_motion_search()`, `av2_compound_single_motion_search_interinter()`, `av2_joint_motion_search()`, `av2_amvd_single_motion_search()`                                                                                                     | libavm `av2/encoder/motion_search_facade.c`                                                 |
| `avm_compat/av2/encoder/mcomp2.c`: `av2_amvd_joint_motion_search()`, `av2_make_default_subpel_ms_params()`                                                                                                                                                                                          | libavm `av2/encoder/mcomp.c`                                                                |
| `avm_compat/av2/encoder/rdopt.c`: `get_othermv_for_jointmv_mode()`                                                                                                                                                                                                                                  | libavm `av2/encoder/rdopt.c`                                                                |
| `avm_compat/av2/encoder/encodemv.c`: `av2_encode_mv()`, `av2_check_newmv_joint_nonzero()`                                                                                                                                                                                                           | libavm `av2/encoder/encodemv.c`                                                             |
| `entropy_coding.c`: `pack_inter_mode_mvs()`, `write_drl_idx()`, `write_jmvd_scale_mode()`, `write_pb_mv_precision()`, ...                                                                                                                                                                           | Ported from libavm `av2/encoder/bitstream.c` into the SVT-AV1 file                          |
| `avm_bitstream.c`: sequence and frame header writer                                                                                                                                                                                                                                                 | Ported from libavm `av2/encoder/bitstream.c`                                                |
| `pred_structure.c`: `svt_av2_get_implicit_ref_frames()`, `svt_av2_implicit_ref_frame_map_allowed()`                                                                                                                                                                                                 | SVT-AV2 original (mirrors libavm `init_ref_map_pair()` and the decoder conditions)          |
| `pic_manager_process.c`: `apply_implicit_ref_order()`, `implicit_ref_frame_map_matches()`                                                                                                                                                                                                           | SVT-AV2 original                                                                            |
| `pd_process.c`: `set_ref_count()`, `av2_set_all_ref_frame_type()`; `enc_handle.c`: `set_mrp_ctrl()`                                                                                                                                                                                                 | SVT-AV1, adapted to the AV2 ranked reference list                                           |
| `mode_decision.c`: injectors of section 2.3, `av2_choose_best_mvref()`, `make_mv_precision_compliant()`, `svt2_compound_new_mv_search()`, `av2_inject_flex_mv_candidates()`                                                                                                                         | SVT-AV2 original, built on the SVT-AV1 MD candidate framework and calling the AVM searches  |
| `mode_decision.c`: `svt2_mvd_sign_derive_adjust()`; `rd_cost.c`: `svt_av2_get_coded_mvds()`, `svt_av2_get_mvd_sign_state()`, `svt_av2_mvd_sign_is_derivable()`                                                                                                                                      | SVT-AV2 original (search modeled on libavm `av2_adjust_mvs_for_derive_sign()` in `rdopt.c`) |
| `product_coding_loop.c`: `svt2_generate_mvp_table()`, `read_refine_me_mvs()`, `pme_search()`                                                                                                                                                                                                        | SVT-AV1 MD flow, adapted to the AVM MV stack                                                |
| `adaptive_mv_pred.c`: `svt_aom_init_xd()`, `svt_aom_update_mi_map()`                                                                                                                                                                                                                                | SVT-AV1 file, rewritten for the AVM block state and banks                                   |
| `enc_mode_config.c`: `set_amvd_controls()`, `set_jmvd_controls()`, `set_comp_mv_search_controls()`, `svt_aom_set_flex_mv_controls()`, `set_implicit_ref_ctrls()`, `mfmv_controls()`                                                                                                                 | SVT-AV2 (the MFMV levels come from SVT-AV1)                                                 |
| `md_config_process.c`: `set_frame_mv_precision()`                                                                                                                                                                                                                                                   | SVT-AV2 original                                                                            |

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
