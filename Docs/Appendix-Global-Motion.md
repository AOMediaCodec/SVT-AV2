[Top level](../README.md)

# Global Motion Compensation

## 1. Description of the algorithm

Global motion (GM) compensation models motion that affects the whole frame,
such as camera pan, rotation and zoom. For each reference frame, the encoder
estimates one parametric warp model and signals it in the frame header. Blocks
coded with `GLOBALMV` (single reference) or `GLOBAL_GLOBALMV` (compound) then
use this model instead of a coded motion vector. Figure 1 shows an example:
matched features in two pictures indicate a translation and a rotation.

![gm_fig1](./img/gm_fig1.svg)

##### Figure 1. Example of global motion between two frames involving translation and rotation motion.

The model maps a pixel position $`(x, y)`$ in the current frame to a position
$`(x_r, y_r)`$ in the reference frame:

$`\begin{bmatrix} x_r \\ y_r \end{bmatrix} = \begin{bmatrix} h_{11} & h_{12} & h_{13} \\ h_{21} & h_{22} & h_{23}
\end{bmatrix} \begin{bmatrix} x \\ y \\ 1 \end{bmatrix}`$

AV2 global motion supports three model types (`GmType`):

- `IDENTITY`: no global motion for this reference.
- `ROTZOOM`: rotation and zoom, $`h_{11}=h_{22}`$ and $`h_{12}=-h_{21}`$
  (four parameters).
- `AFFINE`: general affine model (six parameters).

Unlike AV1, AV2 has no `TRANSLATION` global motion type: the frame header can
only signal `IDENTITY`, `ROTZOOM` or `AFFINE`
([5.18.9.1](https://av2.aomedia.org/v1.0.0/index.html#global_motion_params_syntax)).

The main normative points of AV2 global motion are:

- **Enable.** `enable_global_motion` in the sequence header
  ([5.4.6](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax))
  allows global motion. Each inter frame then sends `use_global_motion`; when
  it is 0, all references use `IDENTITY`.
- **Parameter prediction from a base model.** AV2 codes the parameters
  relative to a base model instead of the previous frame's parameters. The base
  model is selected with `our_ref` (a reference of the current frame, or
  `NumTotalRefs` for the identity model) and `their_ref` (a reference used by
  `our_ref`). The base model is then scaled to the temporal distance of each
  reference (`scale_warp_model()`), and the result (`PrevGmParams`) is the
  reference value for the sub-exponential coding of each parameter
  ([5.18.9.2](https://av2.aomedia.org/v1.0.0/index.html#global_param_syntax),
  [6.17.9.1](https://av2.aomedia.org/v1.0.0/index.html#global_motion_params_semantics)).
- **Restrictions.** No model is coded for a reference at the same temporal
  instant as the current frame (distance 0) or for a restricted reference.
- **Block level.** `GLOBALMV` is one of the single-reference modes and
  `GLOBAL_GLOBALMV` one of the compound modes
  ([5.20.7.6](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)).
  The block motion vector is the projection of the block center with the
  global model
  ([7.12.2.1](https://av2.aomedia.org/v1.0.0/index.html#setup_global_mv_process)).
  The prediction is warped with the global model when `GmType` is greater than
  `IDENTITY` and the smaller block dimension is at least 8; otherwise it is a
  translational prediction with that motion vector
  ([7.13.3.14](https://av2.aomedia.org/v1.0.0/index.html#predict_subblock_process)).

### Estimation

The model of each reference is estimated in two steps:

1. **Correspondences.** Pairs of matching points between the current frame
   and the reference are collected. They come either from feature matching
   (FAST corners matched with normalized cross-correlation) or, in the
   SVT-AV2 default path, from the open-loop ME motion vectors.
2. **Model fitting.** The random sample consensus (RANSAC) algorithm fits the
   model on random subsets of the correspondences and keeps the model with the
   most inliers. The parameters are then refined by a local search that
   minimizes the warp error, and the model is kept only if it reduces the
   frame error enough to pay for its signaling cost.

## 2. Implementation of the algorithm

### Inputs and outputs

- **Input to motion estimation:** source pictures (open loop) and the ME
  results of the current picture.
- **Output of motion estimation:** one warp model per reference
  (`cm->global_motion[ref]`).
- **Input to mode decision:** the warp models.
- **Output of mode decision:** blocks coded with `GLOBALMV` or
  `GLOBAL_GLOBALMV` when they win the RD decision.

### Functions

##### Table 1. Main global motion functions.

| **Process**                 | **Function**                                           | **Purpose**                                                                                                |
| --------------------------- | ------------------------------------------------------ | ---------------------------------------------------------------------------------------------------------- |
| Picture decision            | `svt_aom_set_gm_controls()` (`enc_mode_config.c`)      | Sets the GM controls from `svt_aom_derive_gm_level()`.                                                     |
| Motion estimation (TF task) | `svt_aom_gm_pre_processor()` (`global_me.c`)           | Optional pre-processing pass that detects GM activity on the base layer (`pp_enabled`).                    |
| Motion estimation           | `perform_gm_detection()` (`motion_estimation.c`)       | Per 64x64 block, flags blocks whose ME MVs are uniform enough for GM (`rc_me_allow_gm`).                   |
| Motion estimation           | `svt_aom_global_motion_estimation()` (`global_me.c`)   | Runs the GM search for the frame once ME is done for all 64x64 blocks.                                     |
| Motion estimation           | `compute_global_motion()` (`global_me.c`)              | Per reference: correspondences, RANSAC, refinement and model selection.                                    |
| Picture manager             | `apply_implicit_ref_order()` (`pic_manager_process.c`) | Permutes the models together with the references when the references are reordered to the decoder ranking. |
| Mode decision               | `av2_inject_global_candidates()` (`mode_decision.c`)   | Injects `GLOBALMV` and `GLOBAL_GLOBALMV` candidates.                                                       |
| Entropy coding              | `write_global_motion()` (`avm_bitstream.c`)            | Writes the frame-level GM syntax.                                                                          |

### Global motion estimation

`svt_aom_global_motion_estimation()` is called by the ME kernel
(`me_process.c`) after the last 64x64 block of the picture has been processed,
when `gm_ctrls.enabled` is set and either the pre-processor is off or it
detected global motion. It computes the models for the whole frame:

1. **Bypass.** When `bypass_based_on_me` is set, the search is skipped if the
   average ME SAD per pixel is below 1, or if fewer than half of the 64x64
   blocks were flagged by `perform_gm_detection()`.
2. **Resolution.** `downsample_level` selects the full, quarter or sixteenth
   resolution source pictures. The translation parameters found on a
   downsampled picture are scaled back by `svt_aom_upscale_wm_params()`.
3. **References.** Models are searched for the first
   `min(num_total_refs, max_ref_frames)` references (`max_ref_frames` is 2).
   The other references keep `IDENTITY`.
4. **Correspondences** (`gm_compute_correspondence()`, `global_motion.c`):
   - `CORNERS`: FAST-9 corners (`svt_av2_fast_corner_detect()`,
     `corner_detect.c`, using `third_party/fastfeat`) are detected in both
     pictures. A fraction of them (`corners`) is matched with
     `svt_av2_determine_correspondence()` (`corner_match.c`), which keeps the
     match with the highest normalized cross-correlation over a `match_sz` x
     `match_sz` window if it exceeds `THRESHOLD_NCC`, then refines it in
     `improve_correspondence()`.
   - `MV_8x8`, `MV_16x16`, `MV_32x32`, `MV_64x64`: each ME block of that size
     gives one correspondence, its position and its position displaced by the
     ME motion vector (`correspondence_from_mvs()`).
5. **Model fitting.** For each model from `search_start_model` to
   `search_end_model`, `determine_gm_params()` runs `svt_aom_ransac()`
   (`ransac.c`). One motion is kept (`RANSAC_NUM_MOTIONS` = 1).
6. **Refinement.** `svt_av2_refine_integerized_param()` (`global_motion.c`)
   refines each parameter with a step that halves at each of the
   `params_refinement_steps` iterations. The error is the SAD of the warped
   reference against the source (`svt_av2_warp_error()`,
   `enc_warped_motion.c`), computed in 32x32 blocks with an early exit against
   the best error. `chess_rfn` evaluates only half of the blocks, in a chess
   pattern, and doubles the error. `rfn_early_exit` stops the refinement when the starting model does
   not give enough error advantage.
7. **Selection.** `svt_av2_is_enough_erroradvantage()` keeps the model only if
   the ratio of warped error to unwarped SAD, and its product with the
   parameter cost (`svt_aom_gm_get_params_cost()`), are below thresholds. A
   model that falls back to `TRANSLATION` or below is discarded. The search
   stops at the first valid model, so `ROTZOOM` is preferred over `AFFINE`.
8. **Validity.** The selected model is stored in `cm->global_motion[ref]` and
   reset to the default (identity) model if its shear parameters are not
   allowed (`svt_is_affine_shear_allowed()`).

The search runs on the luma of the source pictures used by ME (8-bit; for
10-bit input, the 8 most significant bits).

### Injection in mode decision

`av2_inject_global_candidates()` (`mode_decision.c`) runs when
`ctx->global_mv_injection` is set. It is 0 in PD_PASS_0 and equal to
`gm_ctrls.enabled` otherwise (`svt_aom_sig_deriv_enc_dec_default()`). For each
reference frame type allowed by the reference pruning (`GLOBAL_GROUP`):

- **Single reference:** one `GLOBALMV` candidate with the global motion
  vector `xd->global_mvs[ref]`, at the frame MV precision. An inter-intra
  variant is also injected (`av2_inject_interintra_candidates()`).
- **Compound** (when bi-prediction is allowed for the block): one
  `GLOBAL_GLOBALMV` candidate with average compound
  (`determine_compound_mode()` with `MD_COMP_AVG`).

The candidates are injected for every allowed reference, including references
whose model is `IDENTITY` (in which case the global motion vector is (0,0)
and the prediction is translational). The prediction itself is built by the
AVM inter prediction path (`av2_enc_build_inter_predictor()`,
`enc_inter_prediction.c`, and `avm_compat/av2/common/reconinter.c`), which
applies the warp when `is_global_mv_block()` is true.

### Control tokens/flags

Global motion has no command line token.

##### Table 2. Control flags for global motion.

| **Flag**               | **Level**       | **Description**                                                                                                                                                      | **Where set**                                                             |
| ---------------------- | --------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------- |
| `enable_global_motion` | Sequence        | 1 when `svt_aom_get_gm_core_level()` is nonzero (MRS only).                                                                                                          | `av2_fill_sequence_header_defaults()` (`resource_coordination_process.c`) |
| `gm_level`             | Picture         | 0 for I slices, when `enable_global_motion` is 0, or when reference scaling (`resize_mode` other than `RESIZE_NONE`) is on; `svt_aom_get_gm_core_level()` otherwise. | `svt_aom_derive_gm_level()` (`enc_mode_config.c`)                         |
| `gm_ctrls`             | Picture         | Search controls derived from `gm_level` (Table 3).                                                                                                                   | `svt_aom_set_gm_controls()`                                               |
| `global_mv_injection`  | Block (MD pass) | Injection of `GLOBALMV` / `GLOBAL_GLOBALMV` candidates.                                                                                                              | `svt_aom_sig_deriv_enc_dec_default()`                                     |

## 3. Optimization of the algorithm

`svt_aom_set_gm_controls()` turns `gm_level` into the signals of Table 3. It is
called in picture decision (`pd_process.c`) and, assuming no resize, at the
start of `svt_aom_sig_deriv_multi_processes_default()` and
`svt_aom_sig_deriv_multi_processes_rtc()`.

##### Table 3. Global motion search signals.

| **Signal**                               | **Description**                                                                                                                                 |
| ---------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `enabled`                                | Enables the GM search and the injection of GM candidates.                                                                                       |
| `max_ref_frames`                         | Maximum number of references searched (first references in the list).                                                                           |
| `search_start_model`, `search_end_model` | Range of models searched (`ROTZOOM`, `AFFINE`). `TRANSLATION` is not allowed.                                                                   |
| `bypass_based_on_me`                     | Skips the search when the ME MVs do not show uniform motion (see section 2).                                                                    |
| `params_refinement_steps`                | Number of refinement iterations.                                                                                                                |
| `downsample_level`                       | `GM_FULL`, `GM_DOWN` (1/2 per dimension), `GM_DOWN16` (1/4 per dimension), or adaptive (`GM_ADAPT_0`, `GM_ADAPT_1`) based on the ME distortion. |
| `corners`                                | Fraction of the detected corners used (1: 1/4 to 4: all). Corner method only.                                                                   |
| `chess_rfn`                              | Evaluates the refinement error on half of the blocks.                                                                                           |
| `match_sz`                               | Window size for the cross-correlation (odd). Corner method only.                                                                                |
| `pp_enabled`                             | Enables the pre-processor pass (forced to 0 with MV-based correspondences).                                                                     |
| `rfn_early_exit`                         | Early exit from the refinement.                                                                                                                 |
| `correspondence_method`                  | `CORNERS` or MV-based (`MV_8x8` ... `MV_64x64`).                                                                                                |

##### Table 4. Global motion levels.

| **Level** | **Models**      | **Bypass on ME** | **Correspondences**                                           | **corners / match_sz** | **chess_rfn** | **pp_enabled** | **rfn_early_exit** |
| --------- | --------------- | ---------------- | ------------------------------------------------------------- | ---------------------- | ------------- | -------------- | ------------------ |
| 0         | GM off          |                  |                                                               |                        |               |                |                    |
| 1         | ROTZOOM, AFFINE | 0                | CORNERS                                                       | 4 / 13                 | 0             | 0              | 0                  |
| 2         | ROTZOOM         | 0                | CORNERS                                                       | 2 / 7                  | 0             | 1              | 0                  |
| 3         | ROTZOOM         | 1                | MV_8x8 (up to 480p), MV_16x16 (up to 1080p), MV_32x32 (above) | not used               | 1             | 0              | 1                  |
| 4         | Same as level 3 |                  |                                                               |                        |               |                |                    |

All levels use `max_ref_frames` = 2, `params_refinement_steps` = 5 and
`GM_FULL`.

##### Table 5. Global motion level per preset.

| **Preset**                             | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| -------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| `gm_level` (all prediction structures) | 3       | 0      | 0      | 0      | 0      | 0      | 0      | 0      |

`svt_aom_get_gm_core_level()` depends only on the preset, so global motion is
on only at MRS, and only on inter frames without reference scaling. At MR and
M0 to M5,
`enable_global_motion` is 0, and since `global_mv_injection` follows
`gm_ctrls.enabled`, no `GLOBALMV` or `GLOBAL_GLOBALMV` candidate is evaluated.
At MRS the pre-processor and the corner-based matching are not used (level 3
uses ME-based correspondences); they are only reachable with levels 1 and 2.
There is no difference between 8-bit and 10-bit encoding, or between 4:2:0,
4:2:2 and 4:4:4 input.

## 4. Signaling

- **Sequence header:** `enable_global_motion` (1 at MRS, 0 otherwise).
- **Frame header** (`global_motion_params()`, written by
  `write_global_motion()`):
  - `use_global_motion`: 1 if at least one reference has a non-identity
    model.
  - `our_ref`: SVT always writes `NumTotalRefs` (set in `pd_process.c`), that
    is, the base model is the identity model and `their_ref` is not sent. The
    parameters are therefore coded relative to the default model; SVT does not
    use the base-model prediction from a reference frame.
  - Per reference (skipped for distance-0 and restricted references):
    `is_global`, `is_rot_zoom`, then the parameters with
    `avm_wb_write_signed_primitive_refsubexpfin()`: `wmmat[2]` and `wmmat[3]`
    for `ROTZOOM`, plus `wmmat[4]` and `wmmat[5]` for `AFFINE`, then the
    translation `wmmat[0]` and `wmmat[1]`.
- **Block level:** `GLOBALMV` through `single_mode`, and `GLOBAL_GLOBALMV`
  through the compound mode syntax. No motion vector difference or DRL index
  is coded for these modes.

## 5. Code provenance

##### Table 6. Code provenance.

| **SVT-AV2 file / function**                                                                                                   | **Origin**            | **Notes**                                                                                                                                                                                                                                                                     |
| ----------------------------------------------------------------------------------------------------------------------------- | --------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `global_me.c` (`svt_aom_global_motion_estimation()`, `compute_global_motion()`, `svt_aom_gm_pre_processor()`)                 | SVT-AV1               | Adapted for AV2: `TRANSLATION` models rejected, parameter cost computed with the AVM sub-exponential coder (`avm_count_signed_primitive_refsubexpfin()`), MV-based correspondences indexed per AV2 reference. The libavm counterpart is `av2/encoder/global_motion_facade.c`. |
| `global_motion.c` (`svt_av2_refine_integerized_param()`, `svt_av2_is_enough_erroradvantage()`, `gm_compute_correspondence()`) | SVT-AV1 (from libaom) | libavm counterpart: `av2/encoder/global_motion.c`. SVT keeps three error-advantage threshold sets and the chess-pattern refinement.                                                                                                                                           |
| `corner_detect.c`, `corner_match.c` (+ SIMD in `ASM_SSE4_1`, `ASM_AVX2`, `ASM_NEON`, `ASM_NEON_DOTPROD`, `ASM_SVE`)           | SVT-AV1 (from libaom) | libavm counterparts: `avm_dsp/flow_estimation/corner_detect.c`, `corner_match.c`. SVT adds the configurable `match_sz`.                                                                                                                                                       |
| `ransac.c` (`svt_aom_ransac()`)                                                                                               | libaom / libavm       | Same code as libavm `avm_dsp/flow_estimation/ransac.c` (`avm_ransac()`) up to includes and naming.                                                                                                                                                                            |
| `third_party/fastfeat`                                                                                                        | libaom                | FAST-9 corner detector.                                                                                                                                                                                                                                                       |
| `enc_warped_motion.c` (`svt_av2_warp_error()`), `warped_motion.c`                                                             | SVT-AV1 (from libaom) | SAD-based warp error used by the search.                                                                                                                                                                                                                                      |
| `motion_estimation.c: perform_gm_detection()`, `enc_mode_config.c: svt_aom_set_gm_controls()`                                 | SVT-AV1               | GM level and ME-based bypass.                                                                                                                                                                                                                                                 |
| `mode_decision.c: av2_inject_global_candidates()`                                                                             | SVT-AV2               | Candidate injection on the AV2 mode set.                                                                                                                                                                                                                                      |
| `avm_bitstream.c: write_global_motion()`, `write_global_motion_params()`                                                      | libavm                | From `av2/encoder/bitstream.c`.                                                                                                                                                                                                                                               |
| `avm_compat/av2/common/reconinter.c`, `blockd.h: is_global_mv_block()`                                                        | libavm                | Global warp prediction.                                                                                                                                                                                                                                                       |
| `pic_manager_process.c: apply_implicit_ref_order()`                                                                           | SVT-AV2               | Reorders the models with the references.                                                                                                                                                                                                                                      |

The libavm base-model selection (`pick_base_gm_params()` in
`av2/encoder/global_motion_facade.c`) is not ported.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

[1] AV2 Bitstream and Decoding Process Specification v1.0.0,
<https://av2.aomedia.org/v1.0.0/index.html>.

[2] libavm (AV2 reference software), <https://github.com/AOMediaCodec/avm>.

[3] Sarah Parker, Yue Chen, David Barker, Peter de Rivaz, Debargha
Mukherjee, "Global and Locally Adaptive Warped Motion Compensation in Video
Compression," International Conference on Image Processing, pp. 275-279,
2017.
