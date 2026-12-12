[Top level](../README.md)

# Optical Flow Refinement and Decoder-Side MV Refinement

## 1. Description of the algorithm

AV2 has two decoder-side tools that refine the motion of compound blocks
without extra MV bits. Both apply to compound blocks whose two references are
on opposite sides of the current frame. Both also apply to TIP blocks (see
[Appendix-TIP.md](Appendix-TIP.md)).

### Optical flow refinement (OPFL)

The decoder builds the two predictions of the block. It computes their
difference and gradients and solves, per sub-block, a least-squares optical
flow equation for an MV offset. The offset is applied in opposite directions
to the two MVs, scaled by the relative temporal distances. The block is then
predicted again with the refined sub-block MVs.

- **Sub-blocks.** Luma blocks of 8x8 or smaller use 4x4 sub-blocks; larger
  blocks use 8x8. TIP always uses 8x8.
- **Spec processes.** Section 7.13.3.8,
  [Predict optflow block process](https://av2.aomedia.org/v1.0.0/index.html#predict_optflow_block_process);
  7.13.3.9,
  [Get optflow based mv process](https://av2.aomedia.org/v1.0.0/index.html#get_optflow_based_mv_process);
  and 7.13.3.12,
  [Compute optflow motion vector process](https://av2.aomedia.org/v1.0.0/index.html#compute_opfl_mv_process).
- **TIP blocks.** OPFL is skipped when the SAD between the two predictions is
  below a threshold.
- **Block conditions.** OPFL is allowed for compound-average blocks with
  equal weights (`CwpIdx` = `CWP_EQUAL`), simple translation, both dimensions
  at least 8, references on opposite sides, unscaled references, outside
  S-frames, and a mode other than `GLOBAL_GLOBALMV`.
- **Frame mode.** `opfl_refine_type` selects how OPFL is used per frame:
  - `REFINE_NONE`: off.
  - `REFINE_SWITCHABLE`: each eligible compound block codes a `use_optflow`
    flag.
  - `REFINE_ALL`: every eligible compound-average block uses OPFL without a
    flag.

  The sequence flag `enable_opfl_refine` fixes the frame mode, or lets each
  frame choose it with `REFINE_AUTO` (section 5.18.3.2,
  [Frame optical flow refine type syntax](https://av2.aomedia.org/v1.0.0/index.html#frame_opfl_refine_type_syntax)).
- **Encoder modes.** In the AVM code base (and in SVT-AV2), a block with
  `use_optflow` = 1 is carried as a separate mode: `NEAR_NEARMV_OPTFLOW`,
  `NEAR_NEWMV_OPTFLOW`, `NEW_NEARMV_OPTFLOW`, `NEW_NEWMV_OPTFLOW` or
  `JOINT_NEWMV_OPTFLOW`. An OPFL block has a single DRL index, uses
  `COMPOUND_AVERAGE`, and uses the sharp interpolation filter.

### Decoder-side MV refinement (RefineMV, DMVR)

For each 16x16 sub-block, the decoder tests 24 integer offsets (dx, dy) in a
5x5 window. Each offset is applied as +(dx, dy) to the first MV and
-(dx, dy) to the second MV. The decoder keeps the offset with the lowest SAD
between the two predictions:

- The SAD skips every other row.
- The center position gets a 1/8 bias. When it is searched and its SAD is
  below a threshold, the search stops.

The center is searched only when the flag is not switchable, or for TIP. The
refined MVs are used for the prediction, possibly followed by OPFL (section
7.13.3.3,
[Predict refine mv process](https://av2.aomedia.org/v1.0.0/index.html#predict_refinemv_process),
and 7.13.3.6,
[Search refine mv process](https://av2.aomedia.org/v1.0.0/index.html#search_refinemv_process)).

RefineMV (`use_refinemv`, section 5.20.7.17,
[Read refine mv syntax](https://av2.aomedia.org/v1.0.0/index.html#read_refinemv_syntax))
requires all of the following:

- `enable_refinemv` = 1.
- A compound block of at least 8x8, with one dimension of at least 16.
- References at equal and opposite distances (d0 = -d1), unscaled, outside
  S-frames.
- Simple translation and a mode other than `GLOBAL_GLOBALMV`. Under
  `REFINE_SWITCHABLE`, a mode with a NEWMV part is allowed only with
  `use_optflow` = 1.

The flag is inferred to 1 for `NEAR_NEARMV`, for `JOINT_NEWMV` with
`use_optflow` = 1 under `REFINE_SWITCHABLE`, and for skip mode. It is coded in
all other cases. A masked compound type (`comp_group_idx` = 1) cancels an
inferred RefineMV.

The refined MVs of OPFL, RefineMV and TIP blocks are stored in the TMVP
buffer for later frames.

## 2. Implementation of the algorithm

### Prediction

Both tools are part of the normative inter prediction, ported from libavm
into `avm_compat/av2/common/reconinter.c`:

- `apply_mv_refinement()` and `build_inter_predictors_8x8_and_bigger_refinemv()`
  implement RefineMV.
- `av2_get_optflow_based_mv()`, `av2_opfl_build_inter_predictor()` and
  `av2_opfl_rebuild_inter_predictor()` implement OPFL.

SVT-AV2 adds an 8-bit version of each function (`*_lbd()`), used by 8-bit
encodes in MD. It gives the same values as the 16-bit code at bit depth 8.
The kernels are dispatched through RTCD:

- `av2_bicubic_grad_interpolation_highbd`, `av2_opfl_mv_refinement_nxn`,
  `av2_opfl_mv_refinement_8x8` and `av2_copy_pred_array_highbd`.
- `av2_copy_pred_array_lbd`.
- `refinemv_highbd_pad_mc_border` and `refinemv_pad_mc_border_lbd`.
- `avm_highbd_sad<W>x<H>_ds` and `avm_sad_ds_lbd` (the RefineMV SAD), and
  `avm_refinemv_sad24_lbd` and `avm_refinemv_sad24_highbd`, which compute the
  24 SADs of a RefineMV search in one call.

The padded reference copies of a sub-block are kept for its final 8-tap and
OPFL builds, so they are not padded again (`reconinter.c`).

On x86 the kernels are SSE4.1, AVX2 and AVX512. On Arm only C is used.

MD builds every inter candidate through `svt_aom_inter_pu_prediction_av2()`
(`enc_inter_prediction.c`), which calls the AVM prediction
(`av2_enc_build_inter_predictor()` or `av2_enc_build_inter_predictor_lbd()`).
RefineMV is therefore applied exactly in every MD stage, without an
approximation. OPFL is applied exactly from the MD stage set by
`opfl_ctrls.md_start_stage`:

- In the MD stages before `md_start_stage`, `ctx->mds_skip_opfl` is set and
  the prediction is built without the OPFL refinement
  (`xd->svt_skip_opfl`, read by `svt_md_use_opfl()` in `reconinter.c`; this
  includes TIP blocks, and the TIP unit memo keys on it). The candidate is
  marked `pred_without_opfl`, and these stages rank the candidates on the
  unrefined prediction.
- The first full loop that uses OPFL (`av2_full_loop_core()`, `tx_loop.c`)
  predicts the marked candidates again. MD stage 3 always uses OPFL, so the
  coded prediction is always refined. `svt_refinemv_rebuild_subblock_mvs()`
  also predicts with OPFL.

`md_start_stage` is `MD_STAGE_0` (every stage) at MRS to M3, and
`MD_STAGE_1` at M4 and M5, where only MD stage 0 skips OPFL (`MD_STAGE_2` at
M5 from 4K, where MD stages 0 and 1 skip it; see also
[Appendix-Mode-Decision.md](Appendix-Mode-Decision.md)). At M4 and M5, MD
stage 0 TIP candidates can also take the TIP frame instead of a prediction (see
[Appendix-TIP.md](Appendix-TIP.md)); the approximate ones are marked
`pred_without_opfl` too. Blocks that use OPFL
or RefineMV have no interpolation filter search (the filter is sharp).

After MD, the per-sub-block refined MVs are not kept. For a reference frame,
the encode pass (`coding_loop.c`) calls `svt_refinemv_rebuild_subblock_mvs()`
(`mode_decision.c`) for every block where `enable_refined_mvs_in_tmvp()` is
true. This function predicts the luma again to regenerate the refined MVs, and
`av2_copy_frame_refined_mvs()` stores them in the TMVP buffer.

### Optical flow candidates in MD

OPFL is searched only under `REFINE_SWITCHABLE`, by injecting OPFL variants
of compound candidates in `generate_md_stage_0_cand()` (`mode_decision.c`):

- `av2_inject_optflow_candidates()` runs after all other inter injections.
  It copies every injected compound candidate that is compound average,
  equal weight and simple translation, in one of the modes `NEW_NEARMV`,
  `NEW_NEWMV` and `JOINT_NEWMV`. The copy gets the matching `*_OPTFLOW` mode
  and the same MVs. This mirrors libavm, which evaluates the OPFL modes as
  separate entries and reuses the MVs of the base mode
  (`reuse_comp_mv_for_opfl`). The candidate is skipped when:
  - `opfl_allowed_cur_refs_bsize()` or `is_translational_refinement_allowed()`
    fails;
  - the reference pair is pruned for `OPTFLOW_GROUP`
    (`is_valid_bipred_ref()`);
  - the MVD sign derivation check (`svt2_mvd_sign_derive_adjust()`) fails.

  AMVD candidates are copied only when `amvd_ctrls.inj_opfl` is set.
- `NEAR_NEARMV_OPTFLOW` (in `av2_inject_near_candidates()`) and
  `NEAR_NEWMV_OPTFLOW` (in `av2_inject_new_near_candidates()`, and
  `av2_inject_amvd_candidates()` when `amvd_ctrls.inj_near_new_opfl` is set)
  are built from the compound MV stack with a single DRL index, because their
  base modes have a second DRL index that the OPFL modes do not have.
- The `use_optflow` rate is added in `rd_cost.c`.

### RefineMV in MD

Every compound candidate gets
`refinemv_flag = get_default_refinemv_flag()`. The flag is 1 only where
RefineMV is inferred (`NEAR_NEARMV`, `NEAR_NEARMV_OPTFLOW`,
`JOINT_NEWMV_OPTFLOW`, skip mode, when allowed). SVT-AV2 does not search the
switchable `use_refinemv` flag: blocks where the flag is switchable always
code `use_refinemv` = 0. Under `REFINE_ALL` (M4 and M5), there are no `*_OPTFLOW`
modes, and the compound modes with a NEWMV part (`NEAR_NEWMV`, `NEW_NEARMV`,
`NEW_NEWMV`, `JOINT_NEWMV`) allow RefineMV with a switchable flag
(`is_refinemv_allowed_mode_precision()`), so these blocks code
`use_refinemv` = 0 when RefineMV is allowed. The flag rate is included in the
candidate cost
(`rd_cost.c`). libavm searches both values (`refinemv_loop` in
`av2/encoder/rdopt.c`).
<!-- REVIEW: is skipping the switchable use_refinemv search intended (speed), or is it still to be ported? -->

### Optical flow MV search for screen content

When `allow_screen_content_tools` is 1, the AVM full-pel search
`av2_single_motion_search()` (`motion_search_facade.c`) runs up to 3 extra
iterations for `NEWMV`, `WARP_NEWMV` and `WARPMV` (`get_opfl_mv_iterations()`,
`mcomp2.c`). Each iteration derives an MV delta with a one-sided optical flow
solver between the source block and the prediction at the best MV
(`opfl_refine_fullpel_mv_one_sided()`), and restarts the full-pel search from
the refined MV; it stops early when the SAD is already small, except on
screen content pictures (`sc_class1`) at MRS to M1
(`x->svt_omvs_early_term_off`). 8-bit encodes run the 8-bit twin
(`opfl_refine_fullpel_mv_one_sided_lbd()`). In SVT-AV2 this
search is used by the TIP `NEWMV` search and the full-pel search of WARPMV
with MVD (see the [TIP](Appendix-TIP.md) and
[warped motion](Appendix-Local-Warped-Motion.md) appendices). It is an encoder
search only and has no syntax.

### Control tokens/flags

There is no command line token for these tools. `--fast-decode` (1 or 2)
turns OPFL off above 360p, and `--fast-decode 2` selects RefineMV level 2
above 360p.

##### Table 1. Control flags.

| **Flag**                                               | **Level**               | **Values**                   | **Description**                                                        | **Where set**                                                                            |
| ------------------------------------------------------ | ----------------------- | ---------------------------- | ---------------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| `opfl_ctrls.refine` (`OpflCtrls`)                      | Sequence                | 0, 1, 2                      | `REFINE_NONE`, `REFINE_SWITCHABLE`, `REFINE_ALL` (Table 2).            | `enc_handle.c` via `set_opfl_ctrls()` / `svt_aom_get_opfl_level()` (`enc_mode_config.c`) |
| `opfl_ctrls.md_start_stage`                            | Sequence (encoder only) | `MD_STAGE_0` to `MD_STAGE_3` | First MD stage whose predictions use OPFL (Table 2).                   | `set_opfl_ctrls()`                                                                       |
| `refinemv_ctrls.enabled` (`RefinemvCtrls`)             | Sequence                | 0, 1                         | RefineMV on/off.                                                       | `enc_handle.c` via `set_refinemv_ctrls()` / `svt_aom_get_refinemv_level()`               |
| `refinemv_ctrls.srch_bias`, `refinemv_ctrls.exit_bias` | Sequence (encoder only) | %                            | MD cost bias against the decoder work of RefineMV (Table 3).           | `set_refinemv_ctrls()`                                                                   |
| `enable_opfl_refine`                                   | Sequence                | 0-3                          | Equal to `opfl_ctrls.refine`. `REFINE_AUTO` (3) is not used.           | `av2_fill_sequence_header_defaults()`                                                    |
| `enable_refinemv`                                      | Sequence                | 0, 1                         | Equal to `refinemv_ctrls.enabled`.                                     | `av2_fill_sequence_header_defaults()`                                                    |
| `enable_tip_refinemv`                                  | Sequence                | 0, 1                         | `(enable_refinemv \|\| enable_opfl_refine) && tip_ctrls.tip_refinemv`. | `av2_fill_sequence_header_defaults()`                                                    |
| `opfl_refine_type`                                     | Frame                   | 0-2                          | Equal to `enable_opfl_refine` on every frame.                          | `av2_fill_common_from_svt2()` (`resource_coordination_process.c`)                        |
| `amvd_ctrls.inj_opfl`, `amvd_ctrls.inj_near_new_opfl`  | MD                      | 0, 1                         | Inject OPFL variants of AMVD candidates.                               | `set_amvd_controls()`                                                                    |

## 3. Optimization of the algorithm

##### Table 2. OPFL levels (`svt_aom_get_opfl_level()`).

| **Level** | **refine**          | **md_start_stage** | **MD behavior**                                                      |
| --------- | ------------------- | ------------------ | -------------------------------------------------------------------- |
| 0         | `REFINE_NONE`       | `MD_STAGE_0`       | No OPFL.                                                             |
| 1         | `REFINE_SWITCHABLE` | `MD_STAGE_0`       | OPFL candidates injected as described in section 2.                  |
| 2         | `REFINE_ALL`        | `MD_STAGE_0`       | No OPFL candidates; every eligible compound-average block uses OPFL. |
| 3         | `REFINE_ALL`        | `MD_STAGE_1`       | As level 2, but MD stage 0 predicts without OPFL.                    |
| 4         | `REFINE_ALL`        | `MD_STAGE_2`       | As level 2, but MD stages 0 and 1 predict without OPFL.              |
| 5         | `REFINE_ALL`        | `MD_STAGE_3`       | As level 2, but only MD stage 3 predicts with OPFL.                  |

##### Table 3. RefineMV levels (`svt_aom_get_refinemv_level()`).

| **Level** | **enabled** | **srch_bias** | **exit_bias** |
| --------- | ----------- | ------------- | ------------- |
| 0         | 0           | 0             | 0             |
| 1         | 1           | 0             | 0             |
| 2         | 1           | 5             | 2             |

##### Table 4. Settings per supported preset (random access).

| **Preset** | **OPFL level**                                       | **RefineMV level**                      | **AMVD OPFL injection**                                |
| ---------- | ---------------------------------------------------- | --------------------------------------- | ------------------------------------------------------ |
| MRS, MR    | 1 (0 with `--fast-decode` 1/2 above 360p)            | 1 (2 with `--fast-decode 2` above 360p) | `inj_opfl` = 1, `inj_near_new_opfl` = 1 (AMVD level 1) |
| M0, M1     | 1 (0 with `--fast-decode` 1/2 above 360p)            | 1 (2 with `--fast-decode 2` above 360p) | `inj_opfl` = 1, `inj_near_new_opfl` = 0 (AMVD level 3) |
| M2, M3     | 1 (0 with `--fast-decode` 1/2 above 360p)            | 1 (2 with `--fast-decode 2` above 360p) | AMVD off                                               |
| M4         | 3 (0 with `--fast-decode` 1/2 above 360p)            | 1 (2 with `--fast-decode 2` above 360p) | AMVD off (no OPFL candidates under `REFINE_ALL`)       |
| M5         | 3, 4 from 4K (0 with `--fast-decode` 1/2 above 360p) | 1 (2 with `--fast-decode 2` above 360p) | AMVD off (no OPFL candidates under `REFINE_ALL`)       |

OPFL levels 2 and 5 are not used by any supported preset. RefineMV level 2
(`--fast-decode 2` above 360p, `svt_aom_get_refinemv_level()`) adds a bias
against decoder work to the MD cost: the cost of a
candidate grows by `srch_bias` % times the share of its pixels in 16x16
sub-blocks that run the full RefineMV search, and by `exit_bias` % times the
share in sub-blocks that stop at the center test (`refinemv_bias`,
`enc_inter_prediction.c`, added in `rd_cost.c`). The levels do not depend on
the bit depth or the chroma format (4:2:2 and 4:4:4 use the same levels).
Only the data path differs: 8-bit encodes predict at 8 bits in
MD. The low delay and all intra
paths use the same sequence levels. Without inter frames, the tools have no
effect in all intra.

OPFL candidates are pruned like the other compound candidates. OPFL uses the
`OPTFLOW_GROUP` entry of the distance-based reference pruning. At MRS the
pruning is off. At MR to M3 the levels used (0, 2 and 3) keep all references
for `OPTFLOW_GROUP`. At M4 and M5 (`REFINE_ALL`) no OPFL candidates are
injected.

## 4. Signaling

Sequence header (5.4.6,
[Sequence inter config syntax](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax)):

| **Syntax element**            | **SVT-AV2 value**                                                                                      |
| ----------------------------- | ------------------------------------------------------------------------------------------------------ |
| `enable_opfl_refine` (2 bits) | 1 (`REFINE_SWITCHABLE`) at MRS to M3, 2 (`REFINE_ALL`) at M4 and M5; 0 with `--fast-decode` above 360p |
| `enable_refinemv`             | 1                                                                                                      |
| `enable_tip_refinemv`         | 1 (present when `enable_tip` = 1)                                                                      |

Frame header: `frame_opfl_refine_type()` writes no bits, because
`enable_opfl_refine` is never `REFINE_AUTO` (`write_frame_opfl_refine_type()`
in `avm_bitstream.c`).

Block level (5.20.7.6,
[Inter block mode info syntax](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)):

- `use_optflow` is coded after the compound mode under `REFINE_SWITCHABLE`
  for eligible blocks. SVT-AV2 writes 1 for the `*_OPTFLOW` modes. Under
  `REFINE_ALL` (M4 and M5) it is not coded: every eligible compound-average block
  (`opfl_allowed_cur_pred_mode()`) uses OPFL.
- `use_refinemv` is coded when RefineMV is allowed and switchable. SVT-AV2
  always writes 0 (`write_refinemv_flag()` in `entropy_coding.c`).
- When `use_optflow` or an inferred `use_refinemv` is 1, the interpolation
  filter is not coded.
- When `use_optflow` = 1, the compound type is not coded.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                        | **Origin**                                                                                         | **Notes**                                                                                                                |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------ |
| `avm_compat/av2/common/reconinter.c`, `reconinter.h` (OPFL, RefineMV, `get_default_refinemv_flag()`, `switchable_refinemv_flag()`, `enable_refined_mvs_in_tmvp()`) | libavm `av2/common/reconinter.c`, `reconinter.h`                                                   | Ported. The `*_lbd()` 8-bit path is SVT-AV2.                                                                             |
| `avm_compat/av2/common/av2_common_int.h` (`opfl_allowed_cur_refs_bsize()`, `opfl_allowed_cur_pred_mode()`)                                                         | libavm `av2/common/av2_common_int.h`                                                               | Ported. The scaled-reference checks are commented out in the port (marked TODO).                                         |
| `ASM_SSE4_1/avm_optflow_refine_sse4.c`, `ASM_AVX2/avm_affine_optflow_refine_avx2.c`, `ASM_AVX2/avm_reconinter_avx2.c`                                              | libavm `av2/common/x86/optflow_refine_sse4.c`, `affine_optflow_refine_avx2.c`, `reconinter_avx2.c` | Ported.                                                                                                                  |
| `ASM_AVX512/avm_affine_optflow_refine_avx512.c`, `av2_copy_pred_array_lbd_avx2()`, `avm_sad_ds_lbd_avx2()`                                                         | SVT-AV2                                                                                            | New kernels. Tested by `test/AvmOptflowRefineTest.cc`, `test/AvmRefinemvPadMcBorderTest.cc` and `test/AvmHbdSadTest.cc`. |
| `avm_compat/av2/common/mvref_common.c: av2_copy_frame_refined_mvs()`                                                                                               | libavm `av2/common/mvref_common.c`                                                                 | Ported.                                                                                                                  |
| `mode_decision.c: av2_inject_optflow_candidates()`, OPFL injection in the NEAR, NEW-NEAR and AMVD injectors, `svt_refinemv_rebuild_subblock_mvs()`                 | SVT-AV2                                                                                            | Follows the libavm mode list (`reuse_comp_mv_for_opfl`).                                                                 |
| `rd_cost.c` (`use_optflow` and `use_refinemv` rates), `entropy_coding.c`, `avm_bitstream.c`                                                                        | libavm `av2/encoder/bitstream.c`, `rdopt.c`                                                        | Ported.                                                                                                                  |
| `enc_mode_config.c: svt_aom_get_opfl_level()`, `set_opfl_ctrls()`, `svt_aom_get_refinemv_level()`, `set_refinemv_ctrls()`                                          | SVT-AV2                                                                                            |                                                                                                                          |

## Notes

- `REFINE_AUTO` (a per-frame choice of the OPFL mode) is not used.
- The switchable `use_refinemv` flag is not searched (section 2).

## References

[1] AV2 Bitstream and Decoding Process Specification v1.0.0,
<https://av2.aomedia.org/v1.0.0/index.html>.

[2] libavm (AV2 reference software), <https://github.com/AOMediaCodec/avm>,
tag v1.0.0.
