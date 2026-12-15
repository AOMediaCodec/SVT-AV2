[Top level](../README.md)

# Temporal Dependency Model (TPL)

## 1. Description of the algorithm

### 1.1 Introduction

The temporal dependency model (TPL) is an extension of the MB-tree algorithm of
x264. It measures how much each block of a reference picture contributes to
the quality and rate of the pictures that predict from it, directly or through
a chain of references. The encoder then spends more bits on the pictures and
blocks that many other blocks depend on.

TPL has three parts:

- The **dispenser** codes the pictures of a TPL group with a simple encoder and
  records prediction statistics per block.
- The **synthesizer** propagates these statistics backwards along the
  references, from the last picture in decode order to the first.
- The **optimizer** turns the propagated statistics into a picture factor
  (`r0`), a superblock factor (`beta`) and per-block lambda scaling factors,
  used for picture QP scaling (QPS), superblock QP modulation (QPM) and lambda
  modulation.

### 1.2 High level idea

For each block, the dispenser compares two codings:

- Source-based: prediction from the source pictures (`srcrf_dist`,
  `srcrf_rate`).
- Reconstruction-based: prediction from the TPL reconstructions
  (`recrf_dist`, `recrf_rate`).

The difference between the two is the degradation caused by coding the
references. The synthesizer moves this degradation back to the reference
blocks that provided the prediction samples, in proportion to:

- the distortion ratio `(recrf_dist - srcrf_dist) / recrf_dist`, and
- the overlap between the prediction block and each reference block.

A reference block collects the degradation of every block that predicts from
it, plus the degradation already collected by those blocks. After the
backward pass, a block with a large collected degradation (`mc_dep_dist`,
`mc_dep_rate`) is a block whose quality matters for many other blocks.

## 2. Implementation of the algorithm

### 2.1 When TPL is enabled

`enc_handle.c: get_tpl()` sets `scs->tpl`. TPL is enabled only when all of the
following hold:

| **Condition**         | **TPL off when**                                       |
| --------------------- | ------------------------------------------------------ |
| Prediction structure  | All intra, or low delay.                               |
| Adaptive quantization | `--aq-mode 0` (CQP: `--rc 0 --aq-mode 0`, or `--cqp`). |
| Reference scaling     | `resize_mode` other than 0 (rejected in SVT-AV2).      |

In practice, TPL runs in random access with CRF (`--crf`, or `--rc 0` with the
default `--aq-mode 2`) and with VBR. CBR requires low delay, so CBR never uses
TPL. `--aq-mode 1` is rejected.

### 2.2 TPL API

##### Table 1. Main TPL functions.

| **Process**             | **Function**                                                                       | **Purpose**                                                                                              |
| ----------------------- | ---------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- |
| Initial Rate Control    | `initial_rc_process.c: svt_aom_set_tpl_group()`                                    | Set the TPL group controls (`tpl_ctrls`) and the r0 adjustment factor.                                   |
| Initial Rate Control    | `initial_rc_process.c: store_extended_group()`, `validate_pic_for_tpl()`           | Build the TPL group and mark the pictures that TPL processes.                                            |
| Initial Rate Control    | `initial_rc_process.c: set_tpl_params()`                                           | Set the dispenser controls of each picture of the group.                                                 |
| Source Based Operations | `src_ops_process.c: tpl_mc_flow()`                                                 | Run the dispenser on the group, then the synthesizer. Runs for base layer pictures.                      |
| TPL Dispenser           | `src_ops_process.c: tpl_mc_flow_dispenser()`, `tpl_mc_flow_dispenser_sb_generic()` | Code the 64x64 blocks of one picture and store the statistics.                                           |
| Source Based Operations | `src_ops_process.c: tpl_mc_flow_synthesizer()`                                     | Propagate the statistics of one picture into its references (`tpl_model_update()`).                      |
| Rate Control            | `src_ops_process.c: svt_aom_generate_r0beta()`                                     | Compute `r0`, `beta` and the lambda scaling factors (called from `rc_process.c: rc_init_frame_stats()`). |
| Rate Control            | `rc_crf_cqp.c: crf_qindex_calc()`                                                  | CRF picture q-index from `r0`.                                                                           |
| Rate Control            | `rc_vbr_cbr.c: process_tpl_stats_frame_kf_gfu_boost()`, `rc_pick_q_and_bounds()`   | VBR boosts and picture q-index from `r0`.                                                                |
| Rate Control            | `rc_aq.c: svt_aom_sb_qp_derivation_tpl_la()`, `sb_setup_lambda()`                  | SB q-index from `beta`, block lambda from the scaling factors.                                           |

### 2.3 TPL group and r0 generation flags

The TPL group of a base layer picture holds the pictures of its mini-GOP and of
`tpl_lad_mg` following mini-GOPs (Appendix A). `tpl_lad_mg` is 1 when TPL is on
and the lookahead covers at least one mini-GOP, and 0 otherwise or for 8K
input (`set_param_based_on_input()`). The group stops at the next key frame.

`svt_aom_set_tpl_group()` controls which pictures are processed:
`reduced_tpl_group` = -1 keeps all of them; other values drop the pictures of
the higher temporal layers. When pictures are dropped, or when there is no
lookahead, `r0_adjust_factor` compensates for the missing pictures (Appendix
D). In VBR the factor is multiplied by 1.25 and capped at 3.

Initial Rate Control then sets the per-picture flags:

- `r0_gen`: generate `r0` for the picture.
- `r0_qps`: use the r0-based QPS. For 4-, 5- and 6-layer structures this is
  set for every picture that TPL processed; for 2- and 3-layer structures, for
  base layer pictures only.
- `r0_delta_qp_md`: apply QPM in mode decision. Set for temporal layers 0 to 3
  (6 layers), 0 to 2 (5 layers), 0 to 1 (4 layers), base only (3 layers).
- `r0_delta_qp_quant`: signal the QPM delta q-index in the bitstream. Set for
  base layer pictures (6 and 5 layers) or intra pictures (4 and 3 layers).
  For the other pictures, QPM only changes the lambda used in mode decision.
  When Variance Boost is on, delta q-index is signaled anyway.

### 2.4 Dispenser

`tpl_mc_flow()` processes the pictures of the group in decode order. Each
picture is split into 64x64 superblocks, coded by the TPL dispenser threads
(`svt_aom_tpl_disp_kernel()`). Within a superblock, blocks of 16x16, 32x32 or
64x64 are coded (`dispenser_search_level`; 16x16 at the supported presets).
High bit depth content is processed at its native bit depth from a 16-bit copy
of the source (`prepare_tpl_source()`).

For each block (`tpl_mc_flow_dispenser_sb_generic()`):

1. **Intra search.** The AV2 intra predictors are tested from `DC_PRED` to
   `intra_mode_end` (`tpl_av2_intra_pred()`), using source neighbors or, when
   `intra_use_recon_neighbours` is 1, TPL reconstruction neighbors. The cost
   is the SATD of the DCT of the residual (`tpl_fwd_txfm()`), or the SAD when
   `use_sad_in_src_search` is 1. With source neighbors, the result is cached
   and reused by later TPL groups. Intra is skipped in non-reference pictures
   when `disable_intra_pred_nref` is 1.
2. **Inter search** (source references, done once per picture). For each
   reference with a valid open-loop ME candidate, the start points are the ME
   motion vector and the TPL motion vectors of the above and left blocks for
   that reference, up to `max_mv_starts` distinct full-pel start points (3, or
   1 at TPL level 6, where only the ME vector is used). From each start
   point, the AVM sub-pel search
   (`tpl_av2_subpel_search()`, `av2_find_best_sub_pixel_tree()`) refines the
   vector down to `subpel_depth` (Table 3: 1/8 pel at MRS and for natural
   content at MR to M2, 1/4 pel for screen content at MR to M2, at M3 and on
   the base layer at M4 and M5, 1/2 pel or full pel on the other layers at M4
   and M5) within
   +/-2 pels, using `subpel_search_type` taps. The prediction uses the AVM
   8-tap regular filter (`tpl_av2_inter_pred()`). The best reference is kept
   (SATD of the DCT residual, or SAD).
3. **Source-based statistics.** For the best inter candidate, the DCT
   coefficients are quantized with the AV2 quantizer at the TPL q-index
   (`get_quantize_error()`), giving `srcrf_dist` and, when `compute_rate` is
   1, `srcrf_rate` (`rate_estimator()`).
4. **Mode selection.** Inter is selected when its cost is lower than the intra
   cost.
5. **Reconstruction-based coding.** The selected mode is coded again with the
   TPL reconstructions as references (inter) or neighbors (intra): residual,
   DCT, quantization, inverse transform (`tpl_inv_txfm()`), and the block is
   written into the TPL reconstruction. This gives `recrf_dist` and
   `recrf_rate`.
6. **Storage.** For intra blocks, `srcrf_*` are set equal to `recrf_*`. Then
   `recrf_dist = max(recrf_dist, srcrf_dist)` and
   `recrf_rate = max(recrf_rate, srcrf_rate)`. The statistics are normalized
   per 4x4 and stored on the synthesizer grid (`synth_blk_size`, 16x16 or
   32x32) with `tpl_model_store()`.

The TPL q-index is the input q-index, lowered for intra pictures (q step x 0.25)
and per temporal layer (`delta_rate_new` table in `tpl_mc_flow_dispenser()`).
The lambda is `av2_compute_rd_mult_based_on_qindex_bit_depth()` at that
q-index (`base_rdmult`).

Only intra blocks or inter blocks with `recrf_dist > srcrf_dist` (or
`recrf_rate > srcrf_rate`) contribute to the propagation.

### 2.5 Synthesizer

After the dispenser, `tpl_mc_flow()` runs `tpl_mc_flow_synthesizer()` on the
pictures of the group in reverse decode order. For each block of the
synthesizer grid, `tpl_model_update()` (AVM) adds to each overlapped block of
the reference picture:

`mc_dep_dist(ref) += (recrf_dist + mc_dep_dist) * DistRatio * AreaRatio`

`mc_dep_rate(ref) += (delta_rate + mc_dep_rate) * AreaRatio`

with `DistRatio = (recrf_dist - srcrf_dist) / recrf_dist`,
`delta_rate = recrf_rate - srcrf_rate`, and `AreaRatio` the overlap of the
prediction block with the reference block divided by the block area. The
rate term passes through `delta_rate_cost()`. Appendix C gives an example.

### 2.6 Optimizer

`svt_aom_generate_r0beta()` runs in the Rate Control process for each picture
with `r0_gen` set. With `mc_dep_delta = RDCOST(base_rdmult, mc_dep_rate,
mc_dep_dist)` per block:

- **r0** (picture):
  `r0 = sum(recrf_dist) / (sum(recrf_dist) + sum(mc_dep_delta))`, over the
  picture. `r0` is between 0 and 1. A small `r0` means that the picture
  strongly affects the pictures that reference it, and its q-index should be
  lowered. If a single block holds most of the propagated cost (more than 90 %
  of the total and more than 100 times the average), `r0` is set to 1 because
  the result is not reliable.
- **beta** (superblock): the same ratio computed over the superblock (`rk`),
  then `beta = r0 / rk`. `beta > 1` means that the superblock matters more
  than the average of the picture.
- **tpl_rdmult_scaling_factors** (synthesizer block):
  `factor = rk / r0 + 1.2`, with `rk` computed over the block
  (`generate_lambda_scaling_factor()`). In screen content pictures
  (`sc_class1`), `rk / r0` is capped at 2, because `r0` is very small on
  static screens, and a block that TPL reconstructed exactly gets
  `factor = 2.2`.

### 2.7 Picture QP scaling (QPS)

CRF uses `crf_qindex_calc()`, VBR uses `rc_pick_q_and_bounds()`. When
`r0_qps` is set:

1. `r0` is adjusted (Appendix D).
2. `qstep_ratio = sqrt(r0) * weight`, with weight 0.75 for intra pictures, 0.9
   for base layer pictures and 1.0 for other pictures (`svt_av2_r0_weight`).
   With a lookahead, base layer pictures of a short TPL group use weight +
   0.1 (at most 1). `--qp-scale-compress-strength` multiplies the ratio by 1,
   1.125, 1.25 or 1.375 and caps it at the weight. In CRF, intra pictures
   multiply the ratio by 0.80 when the input q-index (on the 8-bit scale) is
   135 or lower, by a factor that ramps linearly from 0.80 to 1.0 (0.85 for
   screen content) between 135 and 160, and above 160 by 0.85 for screen
   content only (`crf_qindex_calc()`).
3. Starting from the input q-index, `svt_av2_get_q_index_from_qstep_ratio()`
   returns the first q-index whose DC quantization step reaches
   `qstep_ratio` times the DC step of the input q-index. The result is
   clamped to [min q-index, input q-index].
4. `active_worst_quality = (active_best_quality + 3 * active_worst_quality + 2) / 4`.

When `r0_qps` is not set (CRF, 2- and 3-layer structures), a reference picture
above the base layer starts from the highest base q-index of its references
and moves towards the input q-index once per temporal layer of distance:
`q = (w1 * q + w2 * cq_level + (w1 + w2) / 2) / (w1 + w2)`
(`svt_av2_non_base_qindex_weight_ref`, `svt_av2_non_base_qindex_weight_wq`).
Non-reference pictures keep the input q-index.

In VBR, `r0` is used for base layer pictures only. CRF and VBR then clamp the
result with `adjust_active_best_and_worst_quality()` /
`adjust_active_best_and_worst_quality_org()`. `r0` also sets the GF boost used
by the AVM lambda scaling (`set_avm_gfu_boost()`), and the MFMV level uses it
to decide whether to enable motion field MVs on base pictures
(`mfmv_controls()`).

### 2.8 Superblock QP modulation and lambda modulation

`svt_aom_sb_qp_derivation_tpl_la()` runs when `--aq-mode 2`, TPL is on, `r0`
is non-zero and `r0_delta_qp_md` is set:

- For each superblock, the new DC quantization step is the current one divided
  by `sqrt(beta)` (`svt_av2_get_deltaq_offset()`); the q-index offset is
  clamped to [-35, 35] ([-16, 16] for screen content pictures) and added to
  the superblock q-index. `beta > 1` lowers
  the q-index, `beta < 1` raises it.
- `sb_setup_lambda()` scales the lambda of each synthesizer block:
  `tpl_sb_rdmult_scaling_factors = (sb_rdmult / pic_rdmult) * (factor / geometric_mean(factor over the SB))`.
  Mode decision uses these factors to derive the block lambda.

The superblock q-index is signaled as a delta q-index only when
`r0_delta_qp_quant` is set (or Variance Boost is on); otherwise it only
affects mode decision.

### 2.9 Other uses of the TPL statistics

Mode decision reads the cached TPL intra and inter decisions of the
superblock (`get_sb_tpl_intra_stats()` in `enc_mode_config.c`,
`get_sb_tpl_inter_stats()` in `product_coding_loop.c`) to adapt its intra and
inter search, and the reference pruning can use a TPL-based offset
(`use_tpl_info_offset`).

## 3. Optimization of the algorithm

Two levels control TPL: the group level (`svt_aom_get_tpl_group_level()`,
applied by `svt_aom_set_tpl_group()`) and the dispenser level
(`get_tpl_params_level()`, applied by `set_tpl_params()`).

##### Table 2. TPL control signals.

| **Signal**                 | **Level** | **Description**                                                                                                                       |
| -------------------------- | --------- | ------------------------------------------------------------------------------------------------------------------------------------- |
| scs->tpl                   | Sequence  | TPL on/off (`get_tpl()`).                                                                                                             |
| enable                     | Picture   | TPL on for the picture (group level > 0).                                                                                             |
| reduced_tpl_group          | Picture   | -1: use all pictures of the group; n: use only temporal layers <= n.                                                                  |
| r0_adjust_factor           | Picture   | Factor that compensates `r0` for missing pictures or lookahead.                                                                       |
| synth_blk_size             | Picture   | Synthesizer grid: 16 or 32 (32 only at group level 4 for >= 720p).                                                                    |
| compute_rate               | Picture   | Estimate the coefficient rate in the dispenser.                                                                                       |
| disable_intra_pred_nref    | Picture   | Skip intra in non-reference pictures.                                                                                                 |
| intra_mode_end             | Picture   | Last intra mode tested (`DC_PRED` or `PAETH_PRED`).                                                                                   |
| intra_use_recon_neighbours | Picture   | Intra search with TPL reconstruction neighbors instead of source neighbors.                                                           |
| use_sad_in_src_search      | Picture   | SAD instead of SATD in the source search.                                                                                             |
| dispenser_search_level     | Picture   | Dispenser block size: 0: 16x16, 1: 32x32, 2: 64x64.                                                                                   |
| subpel_depth               | Picture   | Sub-pel precision: `FULL_PEL`, `HALF_PEL`, `QUARTER_PEL` or `EIGHTH_PEL`.                                                             |
| subpel_search_type         | Picture   | Sub-pel filter taps (`USE_2_TAPS`, `USE_4_TAPS`).                                                                                     |
| max_mv_starts              | Picture   | Maximum number of sub-pel search start points: the ME vector, then the above and left TPL vectors (3 at levels 0 to 5, 1 at level 6). |

##### Table 3. TPL levels for the supported presets.

| **Preset**               | **Group level**       | **reduced_tpl_group**                                     | **synth_blk_size** | **Dispenser level**                                | **compute_rate** | **intra_mode_end** | **intra_use_recon_neighbours** | **subpel_depth / taps**                                          |
| ------------------------ | --------------------- | --------------------------------------------------------- | ------------------ | -------------------------------------------------- | ---------------- | ------------------ | ------------------------------ | ---------------------------------------------------------------- |
| MRS                      | 1                     | -1                                                        | 16                 | 1                                                  | 1                | PAETH_PRED         | 1                              | 1/8 pel, 4 taps                                                  |
| MR to M2                 | 1                     | -1                                                        | 16                 | 2                                                  | 1                | PAETH_PRED         | 0                              | 1/8 pel, 4 taps                                                  |
| MR to M2, screen content | 2                     | -1 (intra); 4 (6 layers) or 3 (other inter base pictures) | 16                 | 3                                                  | 0                | DC_PRED            | 0                              | 1/4 pel, 2 taps                                                  |
| M3                       | 1 (screen content: 2) | -1 (screen content: as M5)                                | 16                 | 3                                                  | 0                | DC_PRED            | 0                              | 1/4 pel, 2 taps                                                  |
| M4                       | 1 (screen content: 2) | -1 (screen content: as M5)                                | 16                 | 3 (base layer), 6 (layers 1-3), 5 (layers 4 and 5) | 0                | DC_PRED            | 0                              | 1/4 pel (level 3), 1/2 pel (level 6), full pel (level 5); 2 taps |
| M5                       | 2                     | -1 (intra); 4 (6 layers) or 3 (other inter base pictures) | 16                 | As M4                                              | 0                | DC_PRED            | 0                              | As M4                                                            |

The group level depends on the preset and, at MR to M4, on the screen content
class of the base layer picture (`sc_class1`, `svt_aom_get_tpl_group_level()`).
The dispenser level depends on the preset and, at MR to M2, on the screen
content class of each TPL picture, and at M4 and M5 on its temporal layer
(`get_tpl_params_level()`). Dispenser level 5 uses 32x32 dispenser blocks
(`dispenser_search_level` 1) and level 6 a single sub-pel start point
(`max_mv_starts` 1); the other levels use 16x16 and 3. Dispenser levels 1 and
2 set `use_sad_in_src_search` 0 and `disable_intra_pred_nref` 0; levels 3, 5
and 6 set both to 1. Dispenser level 4 (M7) and group level 3 (M7 and M8) are
only used by presets above M5, which random access and low delay map to M5;
group level 4 is used by the first pass of a two-pass encode (below).

At group level 2 (M5, and screen content at MR to M4), the TPL group of a
base layer inter picture drops the highest temporal layer of 5- and 6-layer
structures (`reduced_tpl_group` 4 with 6 layers, 3 otherwise; with 4 layers or
fewer nothing is dropped). The TPL group of an intra picture uses all pictures.
The dropped pictures are compensated by `r0_adjust_factor` (Appendix D).

The first pass of a two-pass VBR encode runs at an internal preset (M9,
`set_multi_pass_params()`) and uses group level 4 and dispenser level 5.

## 4. Signaling

TPL is not signaled. Its results reach the bitstream through the picture
`base_q_idx` and, when enabled, the superblock delta q-index
(`delta_q_present_flag`).

## 5. Code provenance

- The TPL framework (group construction, dispenser and synthesizer threads,
  `r0`/`beta` optimizer, QPS, QPM and lambda modulation) is SVT-AV1 heritage.
  The algorithm itself derives from libaom.
- SVT-AV2 rewrote the dispenser around AV2 tools: AV2 intra prediction up to
  `PAETH_PRED` with optional reconstruction neighbors, the AV2 transform and
  quantizer, native 10-bit processing, AVM sub-pel search down to 1/8 pel,
  AVM 8-tap interpolation, and the above/left TPL vectors as extra start
  points. The source-neighbor intra results are cached across TPL groups.
- Ported from libavm (`avm_compat/av2/encoder/tpl_model.c`):
  `get_quantize_error()`, `tpl_fwd_txfm()`, `tpl_inv_txfm()`,
  `rate_estimator()`, the `TplDepStats`/`TplDepFrame` grid,
  `tpl_model_store()`, `tpl_model_update()` and `delta_rate_cost()`. The
  rdmult (`av2_compute_rd_mult_based_on_qindex_bit_depth()`) and the GF boost
  used by the lambda scaling (`set_avm_gfu_boost()`) also come from libavm.

## Appendix A: TPL group

The TPL group is the set of pictures, in decode order, that limits the
analysis of a base layer picture. The example uses a three-layer prediction
structure.

![tpl_fig3](./img/tpl_fig3.png)

- `tpl_lad_mg` = 0:
  - Delayed intra (IDR): the IDR picture and the following mini-GOP, including
    the next base layer picture. Example: IDR 0 gives 0, 4, 2, 1, 3.
  - Base layer picture: the picture and the preceding pictures of its
    mini-GOP. Example: picture 8 gives 8, 6, 5, 7.
- `tpl_lad_mg` = n > 0:
  - Delayed intra: the IDR picture and the following n + 1 mini-GOPs. Example
    with n = 1: IDR 0 gives 0, 4, 2, 1, 3, 8, 6, 5, 7.
  - Base layer picture: the picture, its mini-GOP and the next n mini-GOPs.
    Example with n = 1: picture 8 gives 8, 6, 5, 7, 12, 10, 9, 11.
- The group stops at the next key frame. With `--startup-mg-size`, the first
  mini-GOP after the key frame is shorter and the group size follows it.

## Appendix B: Dispenser statistics

##### Table 4. Statistics stored per block after the dispenser.

| **Variable**        | **Intra block**                      | **Inter block**                  |
| ------------------- | ------------------------------------ | -------------------------------- |
| srcrf_dist          | Same as recrf_dist                   | From the source-based coding     |
| recrf_dist          | From the reconstruction-based coding | max(recrf_dist, srcrf_dist)      |
| srcrf_rate          | Same as recrf_rate                   | From the source-based coding     |
| recrf_rate          | From the reconstruction-based coding | max(recrf_rate, srcrf_rate)      |
| mv, ref_frame_index | -                                    | Best motion vector and reference |

## Appendix C: Example of synthesizer operations

Consider a three-layer prediction structure with `tpl_lad_mg` = 0, and base
picture 8. The TPL group is 8, 6, 5, 7 in decode order, so the synthesizer
processes 7, 5, 6, 8.

![tpl_fig4](./img/tpl_fig4.png)

Assume 64x64 pictures split into sixteen 16x16 blocks, indexed in raster
order. Block (i, j) is block j of picture i.

![tpl_fig5](./img/tpl_fig5.png)

| **Picture** | **References** |
| ----------- | -------------- |
| 7           | 6 and 8        |
| 5           | 6              |
| 6           | 8              |

- Picture 7: assume block (7, 0) predicts from picture 8 and its prediction
  block (the blue block) overlaps blocks (8, 0), (8, 1), (8, 4) and (8, 5).
  - `DistRatio(7,0) = (recrf_dist(7,0) - srcrf_dist(7,0)) / recrf_dist(7,0)`
  - `mc_dep_dist(8,i) += (recrf_dist(7,0) + mc_dep_dist(7,0)) * DistRatio(7,0) * AreaRatio(8,i)`,
    for i = 0, 1, 4, 5. `mc_dep_dist(7,0)` is 0 because picture 7 is not a
    reference.
  - `mc_dep_rate(8,i) += (delta_rate(7,0) + mc_dep_rate(7,0)) * AreaRatio(8,i)`.
  - The other blocks of picture 7 are processed the same way, with picture 6
    or 8 as reference.
- Picture 5 propagates into picture 6, then picture 6 into picture 8.

At the end, each block of picture 8 has `mc_dep_dist` and `mc_dep_rate`
values that measure how much the other pictures of the group depend on it.

## Appendix D: r0 adjustment

Before QPS, `r0` is adjusted for the pictures that TPL did not see:

- Intra pictures: `r0 /= r0_adjust_factor` (when non-zero), then
  `r0 /= svt_av2_tpl_hl_islice_div_factor[hierarchical_levels]`.
- Other pictures (when `r0_qps` is set): when `r0_adjust_factor` is non-zero,
  `r0 /= r0_adjust_factor` and `r0 /= svt_av2_tpl_hl_base_frame_div_factor[hierarchical_levels]`.

##### Table 5. Division factors (`rc_process.c`).

| **hierarchical_levels**              | **0** | **1** | **2** | **3** | **4** | **5** |
| ------------------------------------ | ----- | ----- | ----- | ----- | ----- | ----- |
| svt_av2_tpl_hl_islice_div_factor     | 1     | 2     | 2     | 1     | 1     | 0.7   |
| svt_av2_tpl_hl_base_frame_div_factor | 1     | 3     | 3     | 2     | 1     | 1     |

`r0_adjust_factor` (`svt_aom_set_tpl_group()`):

- All pictures of the group used (`reduced_tpl_group` = -1: group level 1,
  and intra pictures or structures with 4 layers or fewer at group level 2): 0, except
  for intra pictures without lookahead
  (`tpl_lad_mg` = 0): 0.4, 0.8 or 1.6 for 3-, 4- and 5- or 6-layer structures.
- Reduced group: a value that grows with the number of dropped layers
  (0.4 to 6.0), multiplied by 1.25 without lookahead.
- VBR: multiplied by 1.25 and capped at 3.

At group level 1 (MRS to M4, natural content), with a lookahead of at least
one mini-GOP, `r0_adjust_factor` is 0, so only intra pictures are scaled, by
the intra division factor. At group level 2 (M5, and screen content at MR to
M4), the base layer inter pictures of 5- and 6-layer structures drop one layer,
so `r0_adjust_factor` is 1.6 (2.0 without lookahead; VBR multiplies by 1.25,
capped at 3).

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
