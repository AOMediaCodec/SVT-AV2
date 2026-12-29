[Top level](../README.md)

# Compound Mode Prediction

## 1. Description of the algorithm

A compound prediction blends two predictions P0 and P1 of the same block
with a per-sample weight m:

`P(i,j) = m(i,j) * P0(i,j) + (1 - m(i,j)) * P1(i,j)`

![comp_mode_pred_fig1](./img/comp_mode_pred_fig1.svg)

##### Figure 1. Compound mode prediction generation.

AV2 supports the following compound tools. The decoder-side refinements of
compound blocks (optical flow and RefineMV) are described in
[Appendix-Optical-Flow-and-MV-Refinement.md](Appendix-Optical-Flow-and-MV-Refinement.md),
and TIP in [Appendix-TIP.md](Appendix-TIP.md).

### Inter-inter compound

- **Average** (`COMPOUND_AVERAGE`). Equal weights by default. Two variants
  change the weights:
  - **Compound weighted prediction (CWP).** When `enable_cwp` = 1, a
    `NEAR_NEARMV` block, or a `JOINT_NEWMV` block with `jmvd_scale_mode` = 0,
    can signal `cwp_idx`. The index selects a weight `CwpIdx` (out of 16) for
    P0 from `Cwp_Weighting_Factor`: {8, 12, 4, 10, 6} when the references are
    on opposite sides, and {8, 12, 4, 20, -4} when they are on the same side.
    CWP is not allowed with RefineMV, optical flow, masked compound or warped
    motion. Skip-mode blocks take the weight of the selected MV stack entry
    (section 5.20.7.6,
    [Inter block mode info syntax](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)).
  - **Implicit mask blending.** When `enable_imp_msk_bld` = 1, an
    equal-weight average block, outside `GLOBAL_GLOBALMV`, with unscaled
    references and without compound warp, blends per sample with weights 2:0,
    0:2 or 1:1. The weight is 2:0 when only P0 points inside the reference
    frame, 0:2 when only P1 does, and 1:1 otherwise (the `get_mask()`
    function of section 7.13.3.14,
    [Predict subblock process](https://av2.aomedia.org/v1.0.0/index.html#predict_subblock_process)).
    TIP blocks use the same rule. There is no syntax element at block level.
- **Wedge** (`COMPOUND_WEDGE`). The mask is a soft split of the block along a
  line. `WedgeIndex` (one of 68 wedges, coded as a quadrant, an angle and a
  distance) selects the line and `wedge_sign` selects the side. Blocks up to
  16x16 use a sharp boundary and larger blocks a smooth one. Wedge is
  available for the block sizes from 8x8 to 64x64 with a nonzero
  `Wedge_Bits` (section 7.13.3.27,
  [Wedge mask process](https://av2.aomedia.org/v1.0.0/index.html#wedge_mask_process)).
- **Difference weighted** (`COMPOUND_DIFFWTD`). The mask is
  `m = Clip3(0, 64, 38 + |P0 - P1| / 16)`, or `64 - m` when
  `mask_type` = 1. It is not allowed for 4xN and Nx4 blocks with N ≥ 16
  (section 7.13.3.28,
  [Difference weight mask process](https://av2.aomedia.org/v1.0.0/index.html#difference_weight_mask_process)).
- **Same-reference compound.** `num_same_ref_compound` (0 to 3) sets how many
  references can be paired with themselves in a compound block (two MVs
  from the same frame).

Distance-weighted compound (`COMPOUND_DISTANCE` in AV1) does not exist in
AV2.

Masked blending (wedge, difference weighted and inter-intra) is specified in
section 7.13.3.30,
[Mask blend process](https://av2.aomedia.org/v1.0.0/index.html#mask_blend_process).
Chroma uses the subsampled luma mask.

### Inter-intra

A single-reference inter prediction is blended with an intra prediction of
the same block (section 5.20.7.15,
[Read inter intra syntax](https://av2.aomedia.org/v1.0.0/index.html#read_inter_intra_syntax)):

- **Smooth inter-intra.** The intra mode is `II_DC_PRED`, `II_V_PRED`,
  `II_H_PRED` or `II_SMOOTH_PRED`. The intra weight decays with the distance
  to the top and/or left edge, following `Ii_Weights_1d` (constant 32/64 for
  DC) (7.13.3.29,
  [Intra mode variant mask process](https://av2.aomedia.org/v1.0.0/index.html#intra_mode_variant_mask_process)).
- **Wedge inter-intra.** A wedge mask with `wedge_sign` = 0.

Inter-intra is a motion mode (`INTERINTRA`). It is allowed for single
references, blocks from 8x8 to 64x64, outside skip mode, BAWP and TIP. A
`WARPMV` block of at most 64x64 can also use inter-intra
(`warp_inter_intra`).

## 2. Implementation of the algorithm

All compound tools are searched in mode decision (MD). The candidates are
generated in MD stage 0 (`generate_md_stage_0_cand()`, `mode_decision.c`) and
go through the regular MD stages. Their predictions are built by
`svt_aom_inter_pu_prediction_av2()` (`enc_inter_prediction.c`) with the AVM
prediction code (`avm_compat/av2/common/reconinter.c`). None of the compound
tools is evaluated in `PD_PASS_0` (all levels are forced to 0 there).

### Inter-inter masked compound (wedge, difference weighted)

`inter_comp_ctrls.search_stage` sets where the masked compound search runs.
At inter compound levels 1 to 3 it is MD stage 0: `inj_comp_modes()` searches
each compound-average candidate right after it is injected. At levels 1 and 2
(`inj_separate`), the best masked type is a new candidate next to the average
one, also at the lower MV precisions of the flexible MV resolution. When wedge
wins, `wedge_mv_search` adds a second wedge candidate whose NEW MVs are searched
again under the wedge mask (`svt2_compound_new_mv_search()`). At level 3, the
best masked type replaces the average candidate. At levels 4 and above
it is MD stage 1: MD stage 0 only sees the average candidates, and the
search runs on the survivors (deferred search, below). The search covers the
candidate types enabled in `inter_comp_ctrls`:

| **Candidate type**         | **Control**           |
| -------------------------- | --------------------- |
| `NEAR_NEARMV`              | `do_near_near`        |
| `NEW_NEARMV`, `NEAR_NEWMV` | `do_nearest_near_new` |
| ME `NEW_NEWMV`             | `do_me`               |
| PME                        | `do_pme`              |
| bipred 3x3                 | `do_3x3_bi`           |

The bipred 3x3 candidates are not injected: `EN_3X3_INJECTION`
(`svt_av2_debug_macros.h`) is 0, which compiles out the unipred and bipred
3x3 injections.
| `GLOBAL_GLOBALMV` | `do_global` |

The search (`pick_comp_type()`) works as follows:

1. `get_tot_comp_types_bsize()` limits the types to what the block size and
   `enable_masked_compound` allow. Wedge is dropped when the block has no
   wedge.
2. The search is skipped when any of these holds:
   - the reference pair is pruned for `INTER_COMP_GROUP`
     (`is_valid_bipred_ref()`);
   - `skip_on_ref_info` is set and the neighbors use other references
     (`skip_compound_on_ref_types()`);
   - an MV component exceeds `max_mv_length`.
3. `svt_aom_calc_pred_masked_compound()` builds the two luma predictions,
   cached per MV in `ctx->cmp_store`. It computes `residual1 = src - P1` and
   `diff10 = P1 - P0`. The search stops when
   `SAD(P0, P1) < width * height * pred0_to_pred1_mult`.
4. `svt_aom_determine_best_compound_type()` compares the costs
   `RDCOST(rdmult, type rate, SSE << 4)` of:
   - average: the SSE of a 1/2 mask;
   - difference weighted: `pick_interinter_seg()` tests both mask types;
   - wedge: `pick_interinter_wedge()` tests every wedge. With
     `fast_wedge_sign`, the sign of each wedge is derived from the residuals
     (`svt_av2_wedge_sign_from_residuals()`) instead of testing both.

   The SSE is computed from the residuals with
   `svt_av2_wedge_sse_from_residuals()`. SVT-AV2 uses the SSE directly,
   instead of the libavm model RD (`model_rd_sse_fn`), which did not improve
   BD-rate and was slower.
5. If a masked type wins, the average candidate is changed into that type
   (`determine_compound_mode()`). Only one compound type per MV pair goes to
   the next MD stages.

Deferred search (`refine_comp_type()` in `product_coding_loop.c`,
`svt_aom_refine_masked_comp_candidate()` in `mode_decision.c`). In MD stage
1, or in the next active stage when MD stage 1 or 2 is bypassed, each
surviving compound-average candidate of a searched mode runs
`pick_comp_type()`. AMVD, skip mode, CWP and warped candidates are skipped.
The deferred search selects the modes by type: `NEAR_NEARMV`
(`do_near_near`), `NEW_NEARMV` and `NEAR_NEWMV` (`do_nearest_near_new`),
`NEW_NEWMV` (`do_me`, `do_pme` or `do_3x3_bi`) and `GLOBAL_GLOBALMV`
(`do_global`). When a masked type wins, the candidate is predicted again
(luma only) and costed with the MD stage 0 cost function. The masked type is
kept only if this cost is below the MD stage 0 cost of the average
candidate; otherwise the average is restored.

With `use_8bit_search` and an 8-bit encode, the predictions and the mask
search run at 8 bits (`calc_pred_masked_compound_8bit()`), for every block
size. The two single-reference predictions are built by the AV2 prediction
(`av2_build_inter_predictor_single_buf_y_lbd()`) from the 8-bit reference
pictures, with the mode information of the candidate (`cand->mbmi`). 10-bit
encodes use the 16-bit path.

### Compound weighted prediction

`av2_inject_cwp_candidates()` runs after each `NEAR_NEARMV` candidate, each
`JOINT_NEWMV` candidate (`av2_inject_jmvd_candidates()`) and each AMVD
`JOINT_NEWMV` candidate (`av2_inject_amvd_candidates()`, AMVD is on at MRS
to M1) when
`cwp_ctrls.enabled` and `enable_cwp` are set and `is_cwp_allowed()` holds.
`is_cwp_allowed()` also requires `jmvd_scale_mode` = 0.
`is_cwp_allowed()` fails for a `NEAR_NEARMV` candidate that uses RefineMV.
`NEAR_NEARMV` infers RefineMV whenever RefineMV is allowed for the block
(references at equal and opposite distances, block size), so CWP is mostly
tested on blocks with unequal reference distances.

The search works as follows:

1. `set_cwp_search_mask()` (`set_cwp_search_mask_lbd()` for 8-bit encodes)
   builds the two luma predictions. It estimates the RD cost of each of the
   four non-equal weights from the residual SSE (model RD plus the
   `cwp_idx` rate), and keeps the two best.
2. One candidate is injected per kept weight, with `cwp_idx` set. It keeps
   the MVs of the base candidate. The MV searches of the `JOINT_NEWMV` and
   AMVD candidates (`svt2_jmvd_mv_search()`, `svt2_amvd_*_mv_search()`) run
   with the weight in `cwp_idx`, as in the libavm `handle_newmv()`.
3. With `first_drl_only`, CWP is only searched for DRL indices (0, 0).

### Inter-intra

`av2_inject_interintra_candidates()` runs after each single-reference
candidate: `NEARMV`, `NEWMV` (ME, AMVD, PME, flexible MV
precision; unipred 3x3 is compiled out), `GLOBALMV`, and `WARPMV`. It works as follows:

1. The candidate is checked: the block size is allowed, the reference is not
   pruned for `INTER_INTRA_GROUP`, `INTERINTRA` is allowed
   (`motion_mode_allowed()`, or `allow_warp_inter_intra()` for `WARPMV`), and
   the MVD is nonzero.
2. The luma inter prediction is built and `ii_off_cost` (inter-intra off) is
   computed. With `skip_ii_on_reg_th`, inter-intra is skipped when
   `ii_off_cost` is below the cost of a per-sample SSE of that threshold plus
   the inter-intra rate.
3. The four intra predictors are built once per block
   (`av2_build_intra_predictors_for_interintra()`), from the neighbors copied
   by `svt_av2_copy_interintra_neighbors()`.
4. `svt_av2_pick_interintra()` (`compound_type.c`) tests the smooth modes
   `II_DC_PRED` to `max_ii_mode` by SSE plus rate. It then tests wedge
   inter-intra (`pick_interintra_wedge()`), either for every mode or only for
   the best smooth mode (`wedge_test_best_reg_ii_only`). The wedge search is
   skipped when `ii_off_cost` is below `skip_wedge_search_th` percent of the
   best smooth cost.
5. The smooth and wedge winners are injected as candidates. With
   `skip_ii_inj_level` 1, only the better of the two is injected. With 2,
   nothing is injected when `ii_off_cost` is lower than both.

8-bit encodes run this search at 8 bits (`svt_av2_pick_interintra_lbd()`).

### Compound MV search

With `comp_mv_search_ctrls.enabled`, `svt2_compound_new_mv_search()`
(`mode_decision.c`) refines the NEWMV part of compound candidates against the
prediction of the other reference:

- For `NEW_NEARMV`, `NEAR_NEWMV` and `NEAR_NEWMV_OPTFLOW`, one side is
  searched with the libavm `av2_compound_single_motion_search_interinter()`.
  This search is skipped with `reuse_single_newmv`.
- For ME `NEW_NEWMV`, both MVs are searched with `av2_joint_motion_search()`.

The candidate keeps its MVs if the refined ones cannot be signaled. 8-bit
encodes run these searches at 8 bits, on the 8-bit source and references
(`av2_compound_single_motion_search_interinter_lbd()`,
`av2_joint_motion_search_lbd()`).

### Same-reference compound

`num_same_ref_compound` is part of the inter compound level: 1 at level 1, 0 at
the other levels. `av2_fill_sequence_header_defaults()` writes the value of the
sequence level to the sequence header. It acts on:

- the compound reference pairs in `pd_process.c`;
- the `NEAR_NEARMV` DRL ordering in `av2_inject_near_candidates()`;
- the reference rates in `rd_cost.c` and `entropy_coding.c`.

### Implicit mask blending

There is no encoder decision. `enable_imp_msk_bld` is set per preset, and the
AVM prediction applies the rule to every eligible average block
(`use_border_aware_compound()` in `reconinter.h`, the BACP path in
`reconinter.c` and `tip.c`), in MD and in the final reconstruction.

### Distance-weighted compound removed

`CONFIG_REMOVE_DIST_WTD_COMP` (`svt_av2_debug_macros.h`) is 1. It removes
`MD_COMP_DIST` from the MD compound types. The SVT-AV1
`order_hint_info.enable_jnt_comp` field has been removed. The
`fwd_offset`/`bwd_offset` and `use_dist_wtd_comp_avg` fields remain in the
code; the macro comment marks them for removal.

### Control tokens/flags

The compound tools have no command line token.

##### Table 1. Control flags.

| **Flag**                               | **Level** | **Values** | **Description**                                                                                                                         | **Where set**                                |
| -------------------------------------- | --------- | ---------- | --------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------- |
| `enable_masked_compound`               | Sequence  | 0, 1       | 1 when the inter compound level is nonzero.                                                                                             | `av2_fill_sequence_header_defaults()`        |
| `seq_enabled_motion_modes[INTERINTRA]` | Sequence  | 0, 1       | Set when the inter-intra level is nonzero (not in all intra or RTC). Uses the screen content level when `screen_content_mode` is not 0. | `av2_fill_sequence_header_defaults()`        |
| `enable_cwp`                           | Sequence  | 0, 1       | 1 when the CWP level is nonzero. Uses the screen content level when `screen_content_mode` is not 0.                                     | `av2_fill_sequence_header_defaults()`        |
| `enable_imp_msk_bld`                   | Sequence  | 0, 1       | `svt_aom_get_imp_msk_bld_level()`.                                                                                                      | `av2_fill_sequence_header_defaults()`        |
| `num_same_ref_compound`                | Sequence  | 0, 1       | 1 at inter compound level 1 (`svt_aom_get_num_same_ref_compound()`).                                                                    | `av2_fill_sequence_header_defaults()`        |
| `pcs->inter_compound_mode`             | Picture   | 0-6        | `inter_comp_ctrls` level.                                                                                                               | `get_inter_compound_level()`                 |
| `pcs->inter_intra_level`               | Picture   | 0-3        | `inter_intra_comp_ctrls` level, 0 on I slices.                                                                                          | `svt_aom_get_inter_intra_level()`            |
| `pcs->cwp_level`                       | Picture   | 0-2        | `cwp_ctrls` level.                                                                                                                      | `svt_aom_get_cwp_level_default()`            |
| `pcs->comp_mv_search_level`            | Picture   | 0-2        | `comp_mv_search_ctrls` level.                                                                                                           | `svt_aom_get_comp_mv_search_level_default()` |
| `CONFIG_REMOVE_DIST_WTD_COMP`          | Build     | 1          | Removes distance-weighted compound.                                                                                                     | `svt_av2_debug_macros.h`                     |

The MD controls are set per partitioning pass in
`svt_aom_sig_deriv_enc_dec_default()` (`enc_mode_config.c`).

## 3. Optimization of the algorithm

##### Table 2. Inter-inter compound levels (`set_inter_comp_controls()`).

| **Signal**                     | **0**    | **1**            | **2**            | **3**            | **4**            | **5**            | **6**            |
| ------------------------------ | -------- | ---------------- | ---------------- | ---------------- | ---------------- | ---------------- | ---------------- |
| num_same_ref_compound          | 0        | 1                | 0                | 0                | 0                | 0                | 0                |
| tot_comp_types                 | AVG only | AVG, DIFF, WEDGE | AVG, DIFF, WEDGE | AVG, DIFF, WEDGE | AVG, DIFF, WEDGE | AVG, DIFF, WEDGE | AVG, DIFF, WEDGE |
| search_stage                   | -        | MD stage 0       | MD stage 0       | MD stage 0       | MD stage 1       | MD stage 1       | MD stage 1       |
| inj_separate                   | -        | 1                | 1                | 0                | -                | -                | -                |
| wedge_mv_search                | -        | 1                | 1                | 0                | -                | -                | -                |
| do_near_near, do_me, do_global | 0        | 1                | 1                | 1                | 1                | 1                | 1                |
| do_pme                         | 0        | 1                | 1                | 1                | 1                | 0                | 0                |
| do_nearest_near_new, do_3x3_bi | 0        | 1                | 1                | 1                | 1                | 0                | 0                |
| skip_on_ref_info               | -        | 0                | 0                | 0                | 0                | 1                | 1                |
| pred0_to_pred1_mult            | -        | 0                | 0                | 0                | 0                | 1                | 4                |
| max_mv_length                  | -        | 0 (off)          | 0 (off)          | 0 (off)          | 0                | 0                | 32               |
| fast_wedge_sign                | -        | 1                | 1                | 1                | 1                | 1                | 1                |
| use_8bit_search                | -        | 1                | 1                | 1                | 1                | 1                | 1                |

Level 2 is level 1 without same-reference compound. Level 3 is level 2 with the
masked type in place of the average one. Level 4 is level 3 with the
search moved to MD stage 1. With the deferred
search, `do_me`, `do_pme` and `do_3x3_bi` all enable the search of every
`NEW_NEWMV` candidate.

`use_rate` and `do_nearest_nearest` are set but not read.

##### Table 3. Inter-intra levels (`set_inter_intra_ctrls()`).

| **Signal**                  | **0** | **1**            | **2**       | **3**       |
| --------------------------- | ----- | ---------------- | ----------- | ----------- |
| enabled                     | 0     | 1                | 1           | 1           |
| max_ii_mode                 | -     | `II_SMOOTH_PRED` | `II_H_PRED` | `II_H_PRED` |
| enable_interintra_wedge     | 0     | 1                | 1           | 1           |
| wedge_test_best_reg_ii_only | 0     | 0                | 1           | 1           |
| skip_ii_on_reg_th           | 0     | 0                | 60          | 120         |
| skip_ii_inj_level           | 0     | 0                | 2           | 2           |
| skip_wedge_search_th        | 0     | 0                | 100         | 200         |

##### Table 4. CWP and compound MV search levels.

| **Level** | **CWP (`svt_aom_set_cwp_controls()`)** | **Compound MV search (`set_comp_mv_search_controls()`)** |
| --------- | -------------------------------------- | -------------------------------------------------------- |
| 0         | Off                                    | Off                                                      |
| 1         | On, all DRL indices                    | On: one-sided and joint searches                         |
| 2         | On, DRL (0, 0) only                    | On: joint search only (`reuse_single_newmv`)             |

##### Table 5. Levels per supported preset (random access).

| **Preset** | **Inter compound** | **Inter-intra**        | **CWP**   | **Compound MV search** | **`enable_imp_msk_bld`** |
| ---------- | ------------------ | ---------------------- | --------- | ---------------------- | ------------------------ |
| MRVS       | 1                  | 1                      | 2         | 1                      | 1                        |
| MRS        | 1                  | 1 (SC: 2)              | 2         | 2                      | 1                        |
| MR         | 2                  | 2                      | 2         | 2                      | 1                        |
| M0         | 3                  | 2                      | 0 (SC: 2) | 2                      | 1                        |
| M1         | 3                  | 2                      | 0 (SC: 2) | 2                      | 1                        |
| M2         | 3                  | 0 (SC: 2, top layer 3) | 0 (SC: 2) | 2                      | 1                        |
| M3         | 4 (SC: 3)          | 0 (SC: 2, top layer 3) | 0 (SC: 2) | 0                      | 1                        |
| M4         | 4 (SC: 3)          | 0                      | 0 (SC: 2) | 0                      | 1                        |
| M5         | 0 (SC: 3)          | 0                      | 0         | 0                      | 1                        |

"SC" is the level of screen content pictures (`sc_class1`) when it differs.
Presets above M5 are mapped to M5.

At M3 and M4, inter compound level 4 searches the masked types in MD stage 1.
At M5, inter compound level 0 keeps
only the average compound candidates: no difference-weighted or wedge
candidate is built. Inter-intra level 0
injects no inter-intra candidate.

The sequence header follows these levels. Its inter compound and inter-intra
levels use the screen content levels whenever `screen_content_mode` is not 0,
as with the default `--scm 2`; its CWP level uses them with `--scm 1`, and
with `--scm 2` at MRS to M3 only:

- `enable_cwp` = 1 at MRS to M3 (MRS to M4 with `--scm 1`, MRS and MR with
  `--scm 0`);
- `enable_masked_compound` = 1 at MRS to M5 (MRS to M4 with `--scm 0`);
- inter-intra (`seq_enabled_motion_modes[INTERINTRA]`) is enabled at MRS to
  M3 (MRS to M1 with `--scm 0`).

The levels do not depend on the bit depth. 8-bit encodes run the masked
compound, inter-intra and CWP searches at 8 bits. 4:2:2 and 4:4:4 use the
same levels; they force `screen_content_mode` to 0 (`copy_api_from_app()`),
so their sequence header follows the `--scm 0` values.

The candidate reference pairs are also pruned by the distance-based
reference pruning (`svt_aom_set_dist_based_ref_pruning_controls()`):

- MRVS: off.
- M0 to M5, frames with more than two references: level 4 on the base layer,
  where `INTER_COMP_GROUP` and `INTER_INTRA_GROUP` keep the references within
  30% of the best distortion. Level 5 on the other layers, where they keep
  only the best reference.
- MRS and MR: levels 2 and 3, which are levels 4 and 5 with the far reference probe
  (see [Reference pruning](Appendix-MV-Prediction-and-Coding.md#23-mode-decision-search)).
- At these levels, the two closest references are always kept.
- Screen content pictures (`sc_class1` = 1) use level 0 at MRVS to M0 and
  level 4 at M1, except on the highest temporal layer (level 3 at MRS and MR,
  level 5 at M0 and M1, level 0 at MRVS). At M2 to M5 they use the levels of the other
  pictures.

Low delay uses the same levels. All intra uses no inter tools.

## 4. Signaling

Sequence header (5.4.6,
[Sequence inter config syntax](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax)):

| **Syntax element**                     | **MRVS** | **MRS** | **MR** | **M0**               | **M1**               | **M2**               | **M3**               | **M4**               | **M5**               |
| -------------------------------------- | -------- | ------- | ------ | -------------------- | -------------------- | -------------------- | -------------------- | -------------------- | -------------------- |
| `seq_enabled_motion_modes[INTERINTRA]` | 1        | 1       | 1      | 1                    | 1                    | 1 (0 with `--scm 0`) | 1 (0 with `--scm 0`) | 0                    | 0                    |
| `enable_masked_compound`               | 1        | 1       | 1      | 1                    | 1                    | 1                    | 1                    | 1                    | 1 (0 with `--scm 0`) |
| `num_same_ref_compound` (2 bits)       | 1        | 1       | 0      | 0                    | 0                    | 0                    | 0                    | 0                    | 0                    |
| `enable_cwp`                           | 1        | 1       | 1      | 1 (0 with `--scm 0`) | 1 (0 with `--scm 0`) | 1 (0 with `--scm 0`) | 1 (0 with `--scm 0`) | 0 (1 with `--scm 1`) | 0                    |
| `enable_imp_msk_bld`                   | 1        | 1       | 1      | 1                    | 1                    | 1                    | 1                    | 1                    | 1                    |

`seq_frame_motion_modes_present_flag` is 0, so every inter frame uses the
sequence motion modes, `INTERINTRA` included. A picture with inter-intra
level 0 only has no inter-intra candidates in MD.

Block level, written by `entropy_coding.c`:

- `inter_intra`, `interintra_mode`, `wedge_interintra` and `read_wedge_mode()`
  (5.20.7.15). For `WARPMV`, `warp_inter_intra` is used.
- `comp_group_idx`, `compound_type`, then `read_wedge_mode()` and
  `wedge_sign`, or `mask_type` (5.20.7.16,
  [Read compound type syntax](https://av2.aomedia.org/v1.0.0/index.html#read_compound_type_syntax);
  5.20.7.18,
  [Read wedge mode syntax](https://av2.aomedia.org/v1.0.0/index.html#read_wedge_mode_syntax)).
  They are not coded for skip mode, `use_optflow`, `JOINT_NEWMV` with AMVD,
  or a switchable RefineMV block with `use_refinemv` = 1.
- `cwp_idx` (5.20.7.6). It is coded for average `NEAR_NEARMV` and
  `JOINT_NEWMV` (scale mode 0) blocks without RefineMV, optical flow or warp.

## 5. Code provenance

##### Table 6. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                                                                                                                                       | **Origin**                                       | **Notes**                                                                                          |
| --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------ | -------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/reconinter.c`, `reconinter.h` (wedge masks, difference-weighted masks, masked blending, inter-intra blending, CWP blending, implicit mask blending)                                                                                                        | libavm `av2/common/reconinter.c`, `reconinter.h` | Ported. The `_lbd()` 8-bit paths are SVT-AV2.                                                      |
| `avm_compat/av2/common/blockd.h` (`is_cwp_allowed()`, `is_interintra_allowed_bsize()`)                                                                                                                                                                                            | libavm `av2/common/blockd.h`                     | Ported.                                                                                            |
| `avm_compat/av2/encoder/compound_type.c`: `pick_wedge()`, `pick_interinter_wedge()`, `pick_interinter_seg()`, `pick_interintra_wedge()`                                                                                                                                           | libavm `av2/encoder/compound_type.c`             | Modified: SSE in place of model RD; residual-based wedge sign (`fast_wedge_sign`); 8-bit variants. |
| `compound_type.c: svt_av2_pick_interintra()`, `svt_av2_pick_interintra_lbd()`                                                                                                                                                                                                     | SVT-AV2                                          | Inter-intra mode and wedge search with the skip thresholds.                                        |
| `avm_compat/av2/encoder/rdopt.c: set_cwp_search_mask()`                                                                                                                                                                                                                           | libavm `av2/encoder/rdopt.c`                     | Ported. `set_cwp_search_mask_lbd()` is SVT-AV2.                                                    |
| `avm_compat/av2/encoder/motion_search_facade.c: av2_joint_motion_search()`, `av2_compound_single_motion_search_interinter()`                                                                                                                                                      | libavm `av2/encoder/motion_search_facade.c`      | Ported. The `_lbd()` 8-bit versions are SVT-AV2.                                                   |
| `enc_inter_prediction.c: svt_av2_wedge_sign_from_residuals_c()`, `svt_av2_wedge_compute_delta_squares_c()`, `svt_av2_wedge_sse_from_residuals` (+ SSE2, AVX2, NEON, SVE)                                                                                                          | SVT-AV1 (from libaom)                            | Wedge search kernels.                                                                              |
| `enc_inter_prediction.c: svt_aom_determine_best_compound_type()`, `svt_aom_calc_pred_masked_compound()`                                                                                                                                                                           | SVT-AV2, structure from SVT-AV1                  | Rewritten on the AVM predictions and masks.                                                        |
| `mode_decision.c: inj_comp_modes()`, `pick_comp_type()`, `svt_aom_refine_masked_comp_candidate()`, `determine_compound_mode()`, `av2_inject_cwp_candidates()`, `av2_inject_interintra_candidates()`, `svt2_compound_new_mv_search()`; `product_coding_loop.c: refine_comp_type()` | SVT-AV2, structure from SVT-AV1                  |                                                                                                    |
| `enc_mode_config.c: set_inter_comp_controls()`, `set_inter_intra_ctrls()`                                                                                                                                                                                                         | SVT-AV1                                          | Adapted to the AV2 compound types.                                                                 |
| `enc_mode_config.c: svt_aom_get_cwp_level_*()`, `svt_aom_set_cwp_controls()`, `svt_aom_get_comp_mv_search_level_*()`, `svt_aom_get_imp_msk_bld_level()`                                                                                                                           | SVT-AV2                                          |                                                                                                    |
| `entropy_coding.c`, `avm_bitstream.c`, `rd_cost.c` (compound syntax and rates)                                                                                                                                                                                                    | libavm `av2/encoder/bitstream.c`, `rdopt.c`      | Ported.                                                                                            |

## Notes

- At inter compound levels 3 and above, masked compound replaces the average
  candidate based on an SSE estimate: the average and masked versions of the
  same MVs are never both fully evaluated in the later MD stages. At levels 1
  and 2, both are candidates.
- CWP is searched at MRS and MR, and up to M4 on screen content pictures,
  for `NEAR_NEARMV` and `JOINT_NEWMV` (AMVD included).
- Inter-intra is off in the sequence header at M4 and M5 (M2 to M5 with
  `--scm 0`). With `--scm 0`, masked compound is off in the sequence header
  at M5.
- Same-reference compound is used at MRVS and MRS only (`num_same_ref_compound`).

## References

[1] AV2 Bitstream and Decoding Process Specification v1.0.0,
<https://av2.aomedia.org/v1.0.0/index.html>.

[2] libavm (AV2 reference software), <https://github.com/AOMediaCodec/avm>,
tag v1.0.0.
