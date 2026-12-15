[Top level](../README.md)

# Rate Control

## 1. Description of the algorithm

Rate control (RC) chooses the quantization of each frame (`base_q_idx`) and,
optionally, of each superblock (delta q-index), and scales the lambda used in
the rate-distortion decisions. Depending on the mode, it aims at a constant
quality or at a target bitrate. RC uses statistics from the lookahead (motion
estimation, TPL) or from a previous pass, and, in the bitrate modes, feedback
from packetization with the actual size of each coded frame.

##### Table 1. Rate control modes in SVT-AV2.

| **Mode**            | **Options**                                                  | **Prediction structure**                             | **Status**                     |
| ------------------- | ------------------------------------------------------------ | ---------------------------------------------------- | ------------------------------ |
| CQP                 | `--rc 0 --aq-mode 0`, or `--cqp <q>`                         | RA, LD, AI                                           | Supported in RA.               |
| CRF                 | `--rc 0` (default `--aq-mode 2`), or `--crf <q>`             | RA (in LD and AI, TPL is off and CRF behaves as CQP) | Supported in RA. Default mode. |
| Capped CRF          | CRF with `--mbr`                                             | RA                                                   | Supported.                     |
| VBR, 1 pass         | `--rc 1 --tbr`, `--passes 1`                                 | RA only                                              | Supported.                     |
| VBR, 2 passes       | `--rc 1 --tbr`, `--passes 2` (or `--pass 1` then `--pass 2`) | RA only                                              | Supported.                     |
| CBR                 | `--rc 2 --tbr`                                               | LD only                                              | Low delay is experimental.     |
| GOP-constrained VBR | VBR with `--gop-constraint-rc 1`                             | RA                                                   | Work in progress (warning).    |

Low delay and all intra are experimental in SVT-AV2; random access is the
supported prediction structure.

## 2. Implementation of the algorithm

### 2.1 Data flow

The Rate Control process sits between the Picture Manager and the Mode
Decision Configuration processes (Figure 1). It receives two kinds of tasks
(`rc_process.c: svt_aom_rate_control_kernel_iter()`):

- `RC_INPUT`, from the Picture Manager: compute the frame and superblock
  q-index of a picture.
- `RC_PACKETIZATION_FEEDBACK_RESULT`, from Packetization: update the RC state
  with the actual frame size (`rc_process_packetization_feedback()`).

In the bitrate modes (VBR, CBR, capped CRF) the pictures are coded one at a
time in decode order, and Packetization posts the feedback of a picture before
it lets the Picture Manager start the next one. The rate control so always
takes a picture with the sizes of all the pictures before it, whatever the
number of threads.

![rc_figure1](./img/rc_figure1.PNG)

###### Figure 1. Encoder process data flow.

For an `RC_INPUT` task:

1. `rc_init_frame_stats()`: compute `r0`/`beta` when the picture has TPL data
   (`svt_aom_generate_r0beta()`), set the AVM GF boost
   (`set_avm_gfu_boost()`), initialize cyclic refresh (CBR), gather reference
   statistics.
2. Frame q-index:
   - CQP/CRF (`AOM_Q`): `rc_crf_cqp.c: svt_av2_rc_calc_qindex_crf_cqp()`,
     then `svt_aom_setup_segmentation()`.
   - VBR/CBR: `rc_vbr_cbr.c: svt_av2_rc_process_rate_allocation()` (bit
     allocation) and `svt_av2_rc_calc_qindex_rate_control()` (q-index).
3. `set_rd_mult_ctrls()`: layer depth and GF boost for the AVM lambda
   (`cm->rd_mult_ctrls`).
4. `generate_sb_qindex()`: superblock q-index (`rc_aq.c:
   svt_av2_rc_init_sb_qindex()`), see section 2.8.

### 2.2 Mode selection and constraints

The RC mode is `--rc` (`rate_control_mode`) combined with `--aq-mode`:
`--aq-mode 0` turns TPL off, so `--rc 0` becomes CQP. `--crf` and `--cqp`
set both (`enc_settings.c: str_to_rc_mode()`, `svt_av2_enc_parse_parameter()`).

`svt_av2_verify_settings()` enforces:

| **Constraint**                                               | **Result**                                                      |
| ------------------------------------------------------------ | --------------------------------------------------------------- |
| `--rc` outside 0-2                                           | Rejected.                                                       |
| CBR with random access or all intra                          | Rejected ("use VBR").                                           |
| VBR with low delay                                           | Rejected ("use CBR").                                           |
| `--aq-mode 0` with `--rc 1` or `2`                           | Rejected.                                                       |
| `--aq-mode 1`                                                | Rejected (not supported yet).                                   |
| `--tbr` with `--rc 0`                                        | Rejected. `--tbr 0` with `--rc 1/2` rejected.                   |
| `--mbr` with `--rc 1/2`                                      | Rejected (capped CRF only).                                     |
| `--mbr` with all intra, low delay or `--aq-mode 0`           | Rejected (capped CRF needs TPL, which is off there).            |
| Multi-pass with CRF, CBR or low delay                        | Rejected. Multi-pass requires `--irefresh-type 2` (closed GOP). |
| VBR with `--keyint` -1 or < 0                                | Rejected.                                                       |
| `--gop-constraint-rc 1` without VBR or with `--keyint` < 119 | Rejected.                                                       |
| `--force-key-frames` with VBR                                | Rejected.                                                       |
| `--recode-loop 3`                                            | Rejected (not supported yet).                                   |
| `--startup-mg-size`, `--startup-qp-offset` with VBR/CBR      | Rejected (CRF/CQP only).                                        |
| `--tune` 2, 3, 4, 5 with `--rc 1/2`                          | Rejected (CRF only).                                            |

### 2.3 CQP

With TPL off, `svt_av2_rc_calc_qindex_crf_cqp()` uses the AVM q-index
hierarchy (`AVM_Q_QPS_CORE`): `set_avm_q_qps_rc_defaults()` sets default KF
and GF boosts, and `rc_pick_q_and_bounds()` derives `active_best_quality`
from the AVM min-q tables (`get_kf_active_quality()`,
`get_gf_active_quality()`). Pictures above layer depth 1 move halfway towards
the input q-index per layer. Leaf (highest layer) pictures and overlays keep
the input q-index. The result is clamped with
`adjust_active_best_and_worst_quality()`.

### 2.4 CRF

With TPL on (`ppcs->tpl_ctrls.enable`), the frame q-index comes from
`crf_qindex_calc()`: the r0-based QP scaling described in
[Appendix-TPL.md](Appendix-TPL.md) (section 2.7), then
`adjust_active_best_and_worst_quality()`. The CRF value is the input q-index
(`--crf` / `--qp` / `-q`). Intra pictures get a stronger boost at low
q-index: their qstep ratio is multiplied by 0.80 up to input q-index 135 (on
the 8-bit scale), by a factor ramped to 1.0 between 135 and 160, and screen
content intra pictures keep a factor of 0.85 above that.

The following options modify the frame q-index in both CRF and CQP
(`svt_av2_rc_calc_qindex_crf_cqp()`):

- `--use-fixed-qindex-offsets 1`: replaces the automatic QPS with
  `fixed_offsets_qindex()`: the q step of the input q-index is lowered by a
  fixed percentage per pyramid level (random access: 76, 61, 38, 20, 10, 4 %
  for the key frame and layer depths 1 to 5; low delay: 78, 60, 32, 15, 8,
  4 %), leaf pictures keep the input q-index, and intra and base layer pictures
  get a small q-index increase for TCQ (`tcq_shift`). Then
  `--qindex-offsets` (per layer) or `--key-frame-qindex-offset` is added.
- `--use-fixed-qindex-offsets 2`: keeps the automatic QPS and adds the same
  offsets.
- `--luminance-qp-bias`: lowers the q-index of dark frames (from the average
  luma), more for higher temporal layers.
- `--startup-qp-offset`: added to the input q-index of the first GOP
  (`is_startup_gop`).
- Chroma q-index offsets: `--key-frame-chroma-qindex-offset` and
  `--chroma-qindex-offsets` are rejected as not supported yet. The offsets
  were only applied by the SVT-AV1 quantization of the old chroma search
  (since removed) and never reached the AV2 quantizer or the bitstream.

### 2.5 Capped CRF

Capped CRF is CRF with a maximum bitrate (`--mbr`). It needs TPL (random
access, `--aq-mode 2`).

- `svt_aom_crf_assign_max_rate()` runs on every frame. It measures the bits
  spent in the current window of `rate_average_periodin_frames` frames (60
  frames in one pass), against the window budget `mbr * frames / fps` plus
  `--mbr-overshoot-pct`. For key frames and base layer frames it sets a
  maximum frame size from the KF/GF boost (`svt_av2_calculate_boost_bits()`),
  with a target at 80 % of the maximum. When the remaining budget is low
  compared to the remaining frames, it raises `active_worst_quality` (base
  layer frames), up to `--max-qp`; when the window is clearly under budget, it
  lowers it again, but not below the input q-index.
- `svt_av2_coded_frames_stat_calc()` records the actual frame sizes from the
  packetization feedback.
- The recode loop (section 2.9) runs on base layer frames:
  `capped_crf_reencode()` raises the q-index of a frame that exceeds its
  maximum size. By default (`--recode-loop 4`), capped CRF uses
  `ALLOW_RECODE_KFARFGF`.

### 2.6 VBR

#### 1-pass VBR with lookahead

With `--rc 1` and one pass, `lap_rc` is 1. The lookahead statistics come from
the Initial Rate Control process (`initial_rc_process.c: set_1pvbr_param()`):
the frame "error" is the average 64x64 ME distortion, scaled up for frames with
a high 8x8 distortion variance and for resolutions up to 480p. The average ME
distortion and the average 8x8 ME cost variance of the 64x64 blocks are also
stored (`me_dist`, `me_var`; 0 for intra frames) for the q-index model of
`get_twopass_worst_quality()` (see Frame q-index). The default
lookahead is (1 + mini-GOP size) x 3 + 7 frames, at most 120
(`compute_default_look_ahead()`, `RC_DEFAULT_LAD_MG`); the default prediction
structure for VBR is 5 layers.

#### 2-pass VBR

The first pass (`--pass 1`) is a CRF encode (`set_multi_pass_params()`):

- It runs at an internal preset M9 (the final preset is M5 or lower, so
  always M9), with the same prediction structure as the final pass, closed GOP
  and `--rc 0`.
- Its input q-index is derived from the target bitrate in bits per pixel
  (`set_param_based_on_input()`): 220, 200, 180, 160, 140 or 120 (plus the
  10-bit offset).
- The first pass input is not downscaled and non-reference pictures are not
  skipped with the supported presets: the speed-ups only apply when the final
  preset is above M8 (`first_pass_downsample`) or above M7
  (`rc_stat_gen_pass_mode`).
- Per frame it stores the picture number, temporal layer, q-index, worst
  q-index and the actual number of bits (`firstpass.c:
  update_firstpass_stats()`).

The second pass (`--pass 2`) reads these statistics
(`svt_av2_init_second_pass()`) and uses the actual bits of the first pass
instead of an error estimate. To pick the maximum q-index of the sequence and
of each mini-GOP, it scales the first pass bits, coded at the first pass
q-index with the faster preset, to the final pass as
`k * first_pass_bits * (first_pass_q / q)^1.25`, with `k` = 0.83 for the
sequence and 0.79 for a mini-GOP (`pass2_strategy.c`, `VBR_2P_*_BITS_*`). For
a mini-GOP the result is also scaled by `rc_factor`, which corrects for the
rate error so far (`vbr_bits_off_target`).

#### Bit allocation

`svt_av2_rc_process_rate_allocation()` runs `svt_aom_process_rc_stat()`
(`pass2_strategy.c`) under `stat_file_mutex`:

1. **GOP (KF group)**: `kf_group_rate_assingment()`, `get_kf_group_bits()`.
   - 1-pass, lookahead shorter than the GOP: `frames_to_key * avg_frame_bandwidth`.
   - Otherwise: `bits_left * kf_group_err / modified_error_left`. The error is
     the ME-based error in 1 pass and the first-pass bits in 2 passes.
     `--minsection-pct` and `--maxsection-pct` bound the error of a frame
     relative to the average.
2. **Mini-GOP (GF group)**: `gf_group_rate_assingment()`,
   `calculate_total_gf_group_bits()`: a share of the remaining GOP bits in
   proportion to the mini-GOP error.
3. **Frame**: in 1 pass, `allocate_gf_group_bits()` distributes the mini-GOP
   bits across layers (`layer_fraction`) and boosts key and base frames
   (`svt_av2_calculate_boost_bits()`); in 2 passes,
   `av1_gop_bit_allocation_same_pred()` splits them in proportion to the
   first-pass bits of each frame. The result is `base_frame_target`.
4. **Correction**: `av1_set_target_rate()` / `vbr_rate_correction()` add or
   remove `vbr_bits_off_target / min(16, remaining frames)`, limited to 50 %
   of the frame target, plus a fast redistribution of large undershoots on
   non-boosted frames.

`restore_param()`, `store_param()` and `restore_two_pass_param()` copy the RC
state to and from the picture to support frame-level parallelism.

#### Frame q-index

`process_tpl_stats_frame_kf_gfu_boost()` derives `kf_boost` and `gfu_boost`
from `r0` for key, GF and ARF frames. `rc_pick_q_and_bounds()` (VBR) then:

- Base layer frames: r0-based `active_best_quality` (weights 0.75 for intra,
  0.9 for base), as in CRF, from `active_worst_quality`. With a lookahead,
  base layer inter frames of a short TPL group use weight + 0.1, as in CRF.
- Other frames: the previous layer's `active_best_quality` + 1, moved towards
  `active_worst_quality` (`get_active_best_quality()` for layer depth <= 1).
  Leaf (highest layer) frames other than overlays take `active_best_quality` =
  `active_worst_quality`, as CRF codes them at the CRF q-index.
- `active_worst_quality` comes from the mini-GOP bits per 16x16 block
  (`calculate_active_worst_quality()`, `get_twopass_worst_quality()`), updated
  by `extend_minq` / `extend_maxq`. In 1 pass, `bits_per_mb_model()` gives the
  bits per block at a q-index from the error per block and
  log2(`me_var` / `me_dist`) of the mini-GOP, with a model fitted to AV2
  encodes (it replaces the AV1 `enumerator * (err / 96)^p(q) / q` model). In
  2 passes, the scaled first pass bits are used (see 2-pass VBR).
- `get_q()` / `av1_rc_regulate_q()` pick the q-index in
  [`active_best_quality`, `active_worst_quality`] whose estimated size is
  closest to the target, using `svt_av2_rc_bits_per_mb()`
  (`enumerator * correction_factor / q`, enumerator 1,400,000 for key frames
  and 1,000,000 otherwise; 1,000,000 and 750,000 for screen content) and the
  rate correction factors.

`svt_av2_rc_calc_qindex_rate_control()` then keeps the q-index of a non-base
frame at or above the lowest base q-index of its lower-layer references
(minus 8 with GOP-constrained RC), and limits how far a base frame can drop
below its references (25 x 4, or 6 x 4 on high motion or a larger `r0`).

#### Post-encode update

`svt_av2_rc_postencode_update()` and `svt_av2_twopass_postencode_update()`
(packetization feedback) update the rate correction factors,
`vbr_bits_off_target`, and `rate_error_estimate = vbr_bits_off_target * 100 /
total_actual_bits`. In 1-pass VBR, the bits that a key frame does not spend
of its target are not counted in `vbr_bits_off_target`: they are returned to
the GOP (`kf_group_bits`), for the mini-GOPs still to be allocated. An
overspend is counted as usual. When the encoder undershoots by more than
`--undershoot-pct`, `extend_minq` lowers the minimum q-index; when it
overshoots by more than `--overshoot-pct`, `extend_maxq` raises the maximum.
The VBR defaults are 50 % undershoot and 25 % overshoot.

### 2.7 CBR (low delay only, experimental)

CBR keeps a virtual buffer close to its optimal level
(`svt_aom_one_pass_rt_rate_alloc()`, `rc_pick_q_and_bounds_no_stats_cbr()`).
TPL is off in low delay, and the default prediction structure is low delay
with 3 temporal layers (`--hierarchical-levels` is limited to 0-2).

- **Buffer** (`set_rc_buffer_sizes()`): starting, optimal and maximum levels
  are `--buf-initial-sz`, `--buf-optimal-sz`, `--buf-sz` (ms) times the target
  bitrate.
- **Key frame target** (`av1_calc_iframe_target_size_one_pass_cbr()`): half
  the starting buffer level for the first frame; then
  `(16 + kf_boost) * avg_frame_bandwidth / 16` with
  `kf_boost = max(32, 2 * framerate - 16)`, reduced for key frames closer than
  half a second; capped by `--max-intra-bitrate-pct`.
- **Inter target** (`av1_calc_pframe_target_size_one_pass_cbr()`):
  `avg_frame_bandwidth`, lowered when the buffer is below the optimal level
  and raised when above, by up to `--undershoot-pct` / `--overshoot-pct` (in
  half percent steps), capped by `--max-inter-bitrate-pct`.
- **Worst q-index** (`calc_active_worst_quality_no_stats_cbr()`): from the
  average q-index (x 5/4 above the optimal level), lowered by up to a third
  when the buffer is above the optimal level, raised linearly towards
  `--max-qp` below it, and set to `--max-qp` below the critical level (1/8 of
  the optimal level).
- **Best q-index** (`calc_active_best_quality_no_stats_cbr()`): from the AVM
  min-q tables, starting from the q-index of the closest lower-layer reference
  and moved towards the worst q-index per layer.
- **Q-index**: `av1_rc_regulate_q()` with the same bits-per-block model as
  VBR. For GOPs shorter than 256 frames, key frames average their q-index
  with the q-index of the previous frame (`q + 20` for the first frame), and
  base frames get a small extra q-index (rate factor 1.1).
- **Buffer guard** (`cbr_limit_q_to_buffer()`, hierarchical structures only):
  the bits-per-block model has one correction factor for all the temporal
  layers, so it underestimates the base layer frames. The size of an inter
  frame is also estimated from the last frame of its temporal layer, scaled by
  the model to the candidate q-index, and the q-index is raised until the
  frame fits in half of what the buffer holds. Without it, hard content could
  empty the buffer and run far above the target bitrate.
- **Cyclic refresh** (`--aq-mode 2`, 64x64 superblocks): `svt_aom_cyclic_refresh_init()`
  lowers the q-index of a moving window of superblocks (20 % of the
  superblocks per frame plus an adaptive adjustment, 5 % more for screen
  content) on base layer frames (`cyclic_sb_qp_derivation()`).

### 2.8 Superblock q-index and lambda

`svt_av2_rc_init_sb_qindex()` starts every superblock at the frame q-index,
then applies, in order:

1. Variance Boost (`svt_av2_variance_adjust_qp()`, not in CBR), see
   [Appendix-Variance-Boost.md](Appendix-Variance-Boost.md).
2. TPL QP modulation and lambda modulation
   (`svt_aom_sb_qp_derivation_tpl_la()`), with `--aq-mode 2`, see
   [Appendix-TPL.md](Appendix-TPL.md) (section 2.8).
3. Cyclic refresh (CBR).

When `delta_q_res` is not 1 (Variance Boost), `svt_av2_normalize_sb_delta_q()`
aligns the superblock q-index values on multiples of `delta_q_res` around the
frame q-index.

### 2.9 Recode loop

At the end of the EncDec process (`enc_dec_process.c:
recode_loop_decision_maker()`), for VBR and capped CRF, the frame size is
estimated from the mode decision rate (`pcs_total_rate`), and
`recode_loop_update_q()` decides whether to code the frame again with a new
q-index (`recode_loop_test()`). Only mode decision and EncDec run again
(Figure 2); motion estimation, TPL and the lookahead are not redone.

![rc_figure4](./img/rc_figure4.PNG)

###### Figure 2. Recode loop.

`set_multi_pass_params()` maps `--recode-loop`:

| **Value**   | **Behavior**                                                |
| ----------- | ----------------------------------------------------------- |
| 0           | No recode.                                                  |
| 1           | Recode key frames, and frames over the maximum frame size.  |
| 2           | Recode key, golden and ARF frames (`ALLOW_RECODE_KFARFGF`). |
| 3           | Rejected (not supported yet).                               |
| 4 (default) | Capped CRF: 2. VBR: 2 at MRS to M4, 1 at M5.                |

Recode is forced off for CQP/CRF without `--mbr` and for CBR.

### 2.10 GOP-constrained RC

`--gop-constraint-rc 1` (VBR, `--keyint` >= 119, work in progress): each GOP
has its own RC state (`restore_two_pass_param()`), so extra or missing bits
are not carried to the next GOP. Overshoot and undershoot are set to 0
(`svt_aom_set_rc_param()`), and the post-encode updates use
`svt_av2_rc_postencode_update_gop_const()` /
`svt_av2_twopass_postencode_update_gop_const()`. In 1 pass, the latter also
returns the bits that a key frame does not spend of its target to the GOP
(`kf_group_bits`) instead of counting them in `vbr_bits_off_target`, as 1-pass
VBR does (2.6).

### Control tokens/flags

##### Table 2. Rate control options (ranges as validated by `svt_av2_verify_settings()`).

| **Option**                                                    | **Range**                           | **Default**              | **Description**                                                          |
| ------------------------------------------------------------- | ----------------------------------- | ------------------------ | ------------------------------------------------------------------------ |
| `--rc`                                                        | 0-2 (or `cqp`, `crf`, `vbr`, `cbr`) | 0                        | RC mode.                                                                 |
| `--crf`, `--cqp`                                              | q-index range                       | -                        | Set the q-index and the mode (CRF: `--aq-mode 2`, CQP: `--aq-mode 0`).   |
| `-q`, `--qp`                                                  | 8-bit 0-255, 10-bit -48-255         | 140                      | Input q-index (CRF/CQP value). Ignored with VBR.                         |
| `--aq-mode`                                                   | 0, 2 (1 rejected)                   | 2                        | 0: off (CQP), 2: TPL-based.                                              |
| `--tbr`                                                       | 1-100000 kbps                       | 2000                     | Target bitrate (VBR, CBR).                                               |
| `--mbr`                                                       | 0-100000 kbps                       | 0                        | Maximum bitrate (capped CRF).                                            |
| `--max-qp`, `--min-qp`                                        | q-index range, min <= max           | 255, auto                | Q-index bounds.                                                          |
| `--passes` / `--pass`                                         | 1-2 / 0-2                           | 1 / 0                    | Two passes: VBR only.                                                    |
| `--undershoot-pct`, `--overshoot-pct`                         | 0-100                               | VBR 50 / 25, CBR 25 / 25 | Allowed deviation from the target.                                       |
| `--mbr-overshoot-pct`                                         | 0-100                               | 50                       | Allowed overshoot of `--mbr` (capped CRF).                               |
| `--minsection-pct`, `--maxsection-pct`                        | 0-100, 0-10000                      | 0, 2000                  | GOP bitrate bounds (VBR).                                                |
| `--max-intra-bitrate-pct`, `--max-inter-bitrate-pct`          | -                                   | 300, 0                   | Frame size caps (percent of the average frame size, 0: off).             |
| `--buf-sz`, `--buf-initial-sz`, `--buf-optimal-sz`            | 20-10000 ms                         | 1000, 600, 600           | CBR buffer. Initial and optimal levels are forced below the buffer size. |
| `--recode-loop`                                               | 0-4 (3 rejected)                    | 4                        | Recode policy (section 2.9).                                             |
| `--gop-constraint-rc`                                         | 0-1                                 | 0                        | GOP-constrained VBR.                                                     |
| `--lookahead`                                                 | -1, 0-120                           | -1 (auto)                | Lookahead; adjusted to the TPL and RC needs (`update_look_ahead()`).     |
| `--use-fixed-qindex-offsets`                                  | 0-2                                 | 0                        | Fixed per-layer q-index offsets.                                         |
| `--qindex-offsets`, `--key-frame-qindex-offset`               | -64-63                              | 0                        | Per-layer and key frame offsets, only with `--use-fixed-qindex-offsets`. |
| `--chroma-qindex-offsets`, `--key-frame-chroma-qindex-offset` | 0                                   | 0                        | Rejected (not supported yet).                                            |
| `--luminance-qp-bias`                                         | 0-100                               | 0                        | Dark frame q-index bias.                                                 |
| `--qp-scale-compress-strength`                                | 0-3                                 | 0                        | Compresses the TPL QPS (section 2.7 of the TPL appendix).                |
| `--startup-mg-size`, `--startup-qp-offset`                    | 0, 2, 3, 4 / -63-63                 | 0                        | First GOP settings (CRF/CQP).                                            |

## 3. Optimization of the algorithm

RC has no preset levels of its own. The preset-dependent parts are:

| **Item**                                       | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ---------------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| `--recode-loop 4` resolution (VBR)             | 2       | 2      | 2      | 2      | 2      | 2      | 2      | 1      |
| TPL group / dispenser level                    | 1 / 1   | 1 / 2  | 1 / 2  | 1 / 2  | 1 / 2  | 1 / 2  | 1 / 2  | 2 / 3  |
| TPL group / dispenser level, screen content    | 1 / 1   | 2 / 3  | 2 / 3  | 2 / 3  | 2 / 3  | 2 / 3  | 2 / 3  | 2 / 3  |
| Default hierarchical levels (RA CRF, below 8K) | 5       | 5      | 5      | 5      | 5      | 5      | 5      | 5      |

VBR uses 4 hierarchical levels (5 layers) by default, and the 2-pass first
pass runs at the internal preset M9.

## 4. Signaling

- `base_q_idx` in the frame header.
- `delta_q_present_flag` and `delta_q_res` when superblock q-index values are
  signaled (TPL QPM on the pictures with `r0_delta_qp_quant`, Variance
  Boost); the delta q-index is coded per superblock in the tile data.
- `delta_q_res` is 1 by default; with Variance Boost it is 8, 4, 2 or 1 for
  input q-index >= 160, >= 120, >= 80 or below
  (`resource_coordination_process.c: get_delta_q_res()`).

## 5. Code provenance

- The RC framework (one-pass VBR with lookahead, two-pass VBR with a CRF
  first pass, CBR, capped CRF, GOP-constrained RC, recode loop, TPL-based
  QPS/QPM) is SVT-AV1 heritage. Most of the VBR and CBR algorithms
  (`pass2_strategy.c`, `rc_vbr_cbr.c`) derive from libaom.
- Ported from libavm:
  - The CQP q-index hierarchy (`AVM_Q_QPS_CORE`: `rc_pick_q_and_bounds()`,
    `get_active_best_quality()`, `get_intra_q_and_bounds()` in
    `rc_crf_cqp.c`).
  - The fixed per-level q-index offsets and the TCQ q-index increase
    (`fixed_offsets_qindex()`, from AVM `ratectrl.c`).
  - The lambda (`av2_compute_rd_mult_*()`), the layer-depth and GF-boost
    lambda scaling (`cm->rd_mult_ctrls`, `set_avm_gfu_boost()`), and the
    superblock delta q derivation alignment (`svt_av2_get_deltaq_offset()`).
  - The q-index to quantization step conversions use the AV2 quantizer tables
    (`av2_ac_quant_QTX()`, `av2_dc_quant_QTX()`).
- The min-q tables (`rc_tables.c: svt_av2_get_minq_lut()`) come from the
  AVM `ratectrl.c` vendored in `avm_compat/av2/encoder/`.
- SVT-AV2 changes: the features rejected as not supported yet (`--aq-mode 1`,
  `--recode-loop 3`, `--rtc`, presets above M5 mapped to M5). The SVT-AV1
  first-pass speed-ups are still in the code but are not reached with the
  supported presets.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
