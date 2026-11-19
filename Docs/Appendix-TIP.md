[Top level](../README.md)

# Temporally Interpolated Prediction (TIP)

## 1. Description of the algorithm

Temporally interpolated prediction (TIP) builds a virtual frame between two
reference frames from the temporal motion vector projection (TMVP) motion
field. The current frame can use this virtual frame in two ways:

- **TIP frame as reference** (`TIP_FRAME_AS_REF`). The TIP frame is an extra
  reference, `TIP_FRAME`. A block that selects it (`tip_mode` = 1) is
  predicted from the two TIP references. Each 8x8 unit uses its projected
  motion pair. For `NEWMV`, the block MV is added to the projection as an
  offset.
- **TIP frame as output** (`TIP_FRAME_AS_OUTPUT`, also called TIP direct
  output). The whole frame is the TIP frame. The frame is sent as a TIP OBU
  (`OBU_REGULAR_TIP` or `OBU_LEADING_TIP`). The OBU carries a frame header but
  no tile data. A global offset MV (`tip_mv_row`/`tip_mv_col`, up to ±15) and
  an interpolation filter can be signaled. The deblocking, CDEF, GDF, CCSO and
  loop restoration filters are off.

The normative steps are:

- **TIP references.** The closest past and closest future references are
  used. If the frame has no future reference, the two closest past references
  are used (`av2_setup_ref_frame_sides()`).
- **Motion field.** The TMVP motion field is scaled to the distance between
  the two TIP references (section 7.10,
  [Setup TIP motion field process](https://av2.aomedia.org/v1.0.0/index.html#setup_tip_motion_field_process),
  and 7.10.2).
- **Hole fill.** When `allow_tip_hole_fill` is 1, units without a projected
  MV are filled from their neighbors, and the field is smoothed with a block
  average filter (7.10.3,
  [TIP fill motion field holes process](https://av2.aomedia.org/v1.0.0/index.html#tip_fill_motion_field_holes_process),
  and 7.10.4,
  [TIP block average filter motion vector process](https://av2.aomedia.org/v1.0.0/index.html#tip_blk_average_filter_mv_process)).
- **Prediction.** TIP-as-reference blocks are predicted with section 7.13.3.2,
  [Predict TIP process](https://av2.aomedia.org/v1.0.0/index.html#predict_tip_process).
  TIP output frames are built with 7.10.6,
  [Build TIP process](https://av2.aomedia.org/v1.0.0/index.html#build_tip_process).
  The unit is 8x8, or 16x16 when the MV refinement of TIP is off or the TIP
  output filter is not sharp.
- **TIP weighting.** The two predictions are averaged with the weight
  `Tip_Weighting_Factor[tip_global_wtd_index]` (out of 16; 8 is equal
  weighting). The index is signaled only when the frame uses no MV
  refinement in TIP (`usesEqualWeight` = 0, for example when both TIP
  references are in the past). Otherwise the weighting is equal.
- **MV refinement in TIP.** When `enable_tip_refinemv` is 1, TIP units with
  references on both sides and equal weighting use decoder-side MV refinement
  (DMVR) and optical flow refinement. See
  [Appendix-Optical-Flow-and-MV-Refinement.md](Appendix-Optical-Flow-and-MV-Refinement.md).
- **TIP explicit QP.** With `enable_tip_explicit_qp` = 1, a TIP output frame
  signals its own quantizer. Otherwise it uses the average quantizer of the
  two TIP references.

## 2. Implementation of the algorithm

### Frame-level setup

The TIP frame is set up for every inter frame in the mode decision
configuration process, before mode decision. `md_config_process.c` calls
`av2_setup_ref_frame_sides()`, `av2_setup_motion_field()`, then
`av2_enc_setup_tip_frame()` (`avm_compat/av2/common/tip.c`):

1. `could_tip_mode_be_selected()` requires two TIP references. It accepts the
   frame when it has references on both sides, when `tip_ctrls.one_sided_all`
   is set (every TIP level), or when its display order hint is below 7. With
   `one_sided_all`, frames with past references only (the base layer of random
   access, low delay) can use TIP.
2. TMVP must be on for the frame (`allow_ref_frame_mvs`). The frame must have
   references on both sides or at least two past references.
3. `enc_decide_tip_mode()` and `enc_check_enable_tip_mode()` disable TIP on
   key, intra-only and S-frames. They also disable it when fewer than 60%
   (`TIP_ENABLE_COUNT_THRESHOLD`) of the 8x8 units have a projected MV.
   Otherwise `tip_frame_mode` = `TIP_FRAME_AS_REF`, and `allow_tip_hole_fill`
   follows the sequence flag.
4. `av2_setup_tip_motion_field()` scales the motion field and runs the hole
   fill and the smoothing.
5. `decide_tip_setting_and_setup_tip_frame()` builds the TIP frame into
   `cm->tip_ref.tip_frame` with `av2_setup_tip_frame()`. When unequal weights
   are allowed (`is_unequal_weighted_tip_allowed()`), the frame is built with
   each of the 8 weights. The weight with the lowest Y+U+V SSE against the
   source becomes `tip_global_wtd_index`.

The TIP frame buffer is allocated per picture in `pcs.c` with
`avm_realloc_tip_frame_buffer()` (`enc_rest.c`) when the TIP level is
nonzero.

TMVP gating matters for TIP. TMVP is on for every inter frame at MR to M4,
and at M5 at 360p and below (MFMV level 1, `mfmv_controls()`). Above 360p, M5
(MFMV level 4) and `--fast-decode` 1 and 2 (MFMV levels 5 and 6) turn TMVP on
adaptively: on base-layer frames whose TPL `r0` is below a threshold (0.10,
0.07 and 0.05), and on frames whose closest reference used TMVP. Without TPL,
these levels keep TMVP on. TIP is off on frames without TMVP.

### Mode decision (TIP as reference)

TIP candidates are injected in `generate_md_stage_0_cand()`
(`mode_decision.c`) when `ctx->tip_injection` is set and `is_tip_allowed()`
holds (TIP on, block at least 8x8, luma and chroma block sizes equal):

- `av2_inject_tip_near_candidates()`: one `NEARMV` candidate on `TIP_FRAME` per
  DRL entry of the TIP MV stack.
- `av2_inject_tip_new_candidates()`: one `NEWMV` candidate. It is seeded
  with DRL entry 0 (a zero MV when the fast rate is off). It is refined with
  the AVM `av2_single_motion_search()` (`av2_single_motion_search_lbd()` on
  the 8-bit TIP frame in 8-bit encodes), with the full-pel range capped by
  `tip_ctrls.newmv_search_range` (with the optical flow MV search of
  screen content frames, see the
  [optical flow appendix](Appendix-Optical-Flow-and-MV-Refinement.md)).
  Flexible MV precision variants are then
  added (`av2_inject_flex_mv_candidates()`).

The TIP MV stack is built with the other MV stacks in
`svt2_generate_mvp_table()` (`product_coding_loop.c`). TIP candidates go
through the regular MD stages. Their prediction is built by
`svt_aom_inter_pu_prediction_av2()` (`enc_inter_prediction.c`), which wires
the two TIP references itself (the 8-bit pictures of the TIP references,
`svt_aom_get_tip_ref_pic8_buffer()`, in 8-bit encodes; the 16-bit TIP
reference buffers in 10-bit encodes), and by the AVM
prediction code in `avm_compat/av2/common/reconinter.c` (per-unit TIP MVs,
DMVR, optical flow, implicit mask blending). TIP blocks use the sharp filter
and are never inter-intra, BAWP or warped. At M3 and M4
(`opfl_ctrls.md_start_stage` = `MD_STAGE_1`), MD stage 0 predicts TIP blocks
without optical flow refinement, like the other candidates; at M5
(`MD_STAGE_2`), MD stages 0 and 1 do (see
[Appendix-Optical-Flow-and-MV-Refinement.md](Appendix-Optical-Flow-and-MV-Refinement.md)). TIP blocks with MV refinement
store their refined MVs in the TMVP buffer through
`svt_refinemv_rebuild_subblock_mvs()` and `av2_copy_frame_refined_mvs()`
(`coding_loop.c`).

The following encoder-only speedups apply to TIP blocks:

- **Unit memo** (`avm_compat/av2/encoder/tip_memo.c`). MD builds the same
  8x8 TIP unit many times within a superblock, for different partitions. The
  memo keys every input of a unit build that can change within a superblock
  and stores the outputs, so a repeated build is a copy (no DMVR, optical
  flow or motion compensation). `av2_tip_memo_sb_begin()` is called per
  superblock (`enc_dec_process.c`). The hooks are called from
  `build_inter_predictors_8x8_and_bigger_facade()`. The output does not
  change. Building with `-DTIPMEMO_VERIFY=1` checks every hit.
- **Partition breakouts** (`product_coding_loop.c`). With
  `part_ctrls.skip_breakout` = 2, all partitions but SPLIT are skipped when the
  NONE block uses TIP, has no coefficients, and has a low rate and distortion.
  With `skip_breakout` = 1 (partition level 7, not used by the supported
  presets), the same test applies to every NONE block, TIP or not. With
  `skip_breakout_split` = 1, SPLIT is skipped too. With
  `part_rate_vs_none_rate_th_tip` > 0, a partition is skipped when the rate of
  the TIP NONE block is below that percentage of the partition's signaling
  rate.
- **TIP frame copy** (`tip_frame_copy()`, `enc_inter_prediction.c`). A TIP
  block without MV delta (zero MV offset) that uses the TIP filter of the
  frame has the prediction already built in `cm->tip_ref.tip_frame`. With
  `md_tip_frame_copy` = 1 (M4 and M5), MD stage 3 copies the TIP frame (luma
  and chroma) instead of predicting. The output does not change. With
  `md0_tip_frame_copy` (M5), MD stage 0 takes the luma of the TIP frame for
  the TIP candidates without MV delta (1), and also for the ones with an MV
  delta (2): the TIP frame is then shifted by the delta with the TIP frame
  filter (`tip_frame_shift()`). Near a frame edge, the TIP frame is read at
  coordinates clamped to the visible frame (`tip_frame_clamped_read()`). The
  shifted and clamped copies approximate the TIP prediction. They are marked
  `pred_without_opfl` and predicted again by the later MD stages. The exact
  copies (no MV delta) are kept.
- **MD stage 3 TIP cap.** With `mds3_max_tip_delta` = N > 0 (1 at M5), MD
  stage 3 evaluates only the N TIP candidates with an MV delta that have the
  lowest costs so far (`product_coding_loop.c`). The others are dropped.

### TIP as output frame

The TIP output decision is made per frame, after the frame is coded
normally (except for the TIP-first path below):

1. `compute_tip_direct_output_mode_RD()` (`tip.c`) searches the global
   offset and the filter. It builds the TIP frame with offset 0 and
   `MULTITAP_SHARP`. It then runs an 8-direction search with steps 8, 4, 2
   and 1 over offsets within ±15. The cost is
   `RDCOST(rdmult, rate, SSE)`, with a 1-symbol rate for offset 0 and a
   13-symbol rate otherwise. The interpolation filter is then chosen by SSE.
   With `output_reuse_ref_build` (M4 and M5), the TIP reference frame still in
   the TIP frame buffer (offset 0, `MULTITAP_SHARP`) stands for the
   zero-offset build, which is then skipped. The search builds have no border
   extension (`tip_setup_tip_frame_no_borders()`).
   The result (SSE, offset, filter) goes to `pcs->tip_direct_output_rd`. The
   rate is the size of a TIP frame header written by `get_tip_output_rate()`
   (`avm_bitstream.c`).
2. `svt_av2_finalize_tip_mode()` (`tip.c`), called from the entropy coding
   process (`ec_process.c`) once all tiles are coded, writes the normal frame
   OBU to measure its rate. It computes the SSE of the final reconstruction
   (after all loop filters) and compares the two RD costs. The lambda comes
   from `av2_compute_rd_mult_tip_output()` (`avm_compat/av2/encoder/rd.c`).
   When the search runs here (`output_early_term_margin` ≥ 0) and
   `output_pre_check_margin` = N ≥ 0 (M4 and M5), the search is skipped when
   the TIP reference frame, with its SSE lowered by N % and a 40-bit rate,
   cannot beat the coded frame.
3. If TIP output wins, `svt_av2_tip_prepare_output_state()` sets
   `TIP_FRAME_AS_OUTPUT`. It derives the quantizer (the average of the two TIP
   references), turns off the loop filters, resets the global motion, and
   derives the primary reference again. The TIP frame is then built again
   (storing the refined MVs for TMVP when the frame has an MV buffer) and
   copied over the reconstruction: the 8-bit TIP frame to the 8-bit
   reconstruction in 8-bit encodes (widened into the 16-bit one when the
   picture has one), the 16-bit TIP frame in 10-bit encodes. A non-reference
   picture skips this build when no reconstruction or statistics are written.
   The frame header is then written as a TIP OBU
   (`svt_avm_write_frame_obu()`).

Because the decision needs the final reconstruction, two things change when
TIP is enabled:

- CDEF, loop restoration and GDF also filter non-reference frames when
  `allow_tip_direct_output()` holds (`cdef_process.c`, `rest_process.c`,
  `enc_gdf.c`).
- The reconstruction is published from the entropy coding process instead of
  the restoration process (`svt_av2_publish_reconstruction()`).

TIP output is allowed (`allow_tip_direct_output()`) on inter frames with
`enable_tip` = 1, TIP on, and no BRU.

### TIP-first

With `tip_first_max_run` > 0, a frame can be coded as TIP output without a
normal encode. The state is kept per temporal layer (`TipFirstLayerState`):
whether the last frame of the layer was a TIP output frame, the number of
consecutive frames that skipped the normal encode (`run`), and the rate, SSE
and q-index of the last normal encode of the layer.

1. `svt_av2_tip_first_decide()` (`tip.c`) runs in the mode decision
   configuration process, after `av2_enc_setup_tip_frame()`. It reads the
   state left by the previous frame of the same layer. It returns without a
   search on intra-only frames, when TIP output is not allowed, at q-index 0,
   or unless the last frame of the layer was a TIP output frame, `run` is
   below `tip_first_max_run`, and the q-index equals the one of the last
   normal encode of the layer. With `tip_first_follow_parent` (every TIP
   level), a frame whose layer has no normal encode yet also searches when its
   parent was coded as TIP output. The parent is the previous picture in
   decode order when it is on the next lower temporal layer.
2. Otherwise it runs `compute_tip_direct_output_mode_RD()` without early
   termination (`tip_first_searched` = 1). With `tip_first_zero_offset` (M4
   and M5), and always for a follow-parent search, the search tests only
   offset 0 with `MULTITAP_SHARP`. A follow-parent frame skips its normal
   encode whenever the search succeeds. Otherwise, if the TIP cost is at most
   (100 - `tip_first_margin_pct`) % of the cost of the last normal encode of
   the layer (same lambda, `av2_compute_rd_mult_tip_output()`), the frame
   skips its normal encode (`tip_first_skip` = 1). The margin is 1 at MR to
   M4 (TIP must be 1 % cheaper) and -40 at M5 (TIP is accepted up to 40 %
   above the normal cost). Otherwise the TIP reference
   frame is rebuilt with offset 0 and `MULTITAP_SHARP`
   (`tip_build_ref_frame()`), because the search left its last candidate in
   the TIP frame buffer, and the frame is coded normally.
3. A skipped frame turns off DLF, CDEF, CCSO, LR and GDF. EncDec skips the
   mode decision (the last tile group to finish posts the results), and
   entropy coding writes no tiles. `svt_av2_finalize_tip_mode()` then codes
   the frame as TIP output directly and increments `run`.
4. For a frame coded normally after a TIP-first search, the TIP output search
   is not repeated (`tip_first_searched`), neither in the restoration process
   nor at entropy coding. `svt_av2_finalize_tip_mode()` compares the normal
   encode with the earlier search result as in step 2 of the previous list
   (without the margin). After every normal encode, the rate, SSE and q-index
   of the normal encode are stored with `run` = 0, and the frame is marked as
   a TIP output frame if TIP output won.
5. `svt_av2_tip_first_publish()` (`ec_process.c`) publishes the state of the
   layer. The pictures of a layer are chained in decode order
   (`set_tip_first_order()`, `pd_process.c`); a key or intra-only frame resets
   the chain of every layer. The picture manager does not start a picture
   before the previous picture of its layer has published its state, and,
   with TIP-first on, packetization sends feedback to the picture manager for
   every picture, including non-reference ones. With
   `tip_first_follow_parent`, a picture also waits for the state of its
   parent, and the next picture of the parent's layer waits until the child
   has read it. The
   output therefore does not depend on thread timing.

### Control tokens/flags

TIP has no command line token. The TIP level depends only on the preset.

##### Table 1. Control flags for TIP.

| **Flag**                                 | **Level**  | **Values**  | **Description**                                                                                                    | **Where set**                                                                          |
| ---------------------------------------- | ---------- | ----------- | ------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------------------------------------------- |
| `tip_ctrls` (`TipCtrls`)                 | Sequence   | Level 0-6   | TIP search controls (section 3).                                                                                   | `enc_handle.c` via `set_tip_ctrls()` / `svt_aom_get_tip_level()` (`enc_mode_config.c`) |
| `enable_tip`                             | Sequence   | 0, 1, 2     | `tip_ctrls.enabled`. 1: TIP as reference and output. 2: TIP as reference only (`disable_tip_output` = 1).          | `av2_fill_sequence_header_defaults()`                                                  |
| `enable_tip_hole_fill`                   | Sequence   | 0, 1        | `tip_ctrls.hole_fill`.                                                                                             | `av2_fill_sequence_header_defaults()`                                                  |
| `enable_tip_refinemv`                    | Sequence   | 0, 1        | `(refinemv_ctrls.enabled \|\| opfl_ctrls.refine) && tip_ctrls.tip_refinemv`.                                       | `av2_fill_sequence_header_defaults()`                                                  |
| `enable_tip_explicit_qp`                 | Sequence   | 0           | Not signaled: SVT-AV2 never sets `enable_df_sub_pu`.                                                               | -                                                                                      |
| `tip_frame_mode`                         | Frame      | 0, 1, 2     | Disabled / as reference / as output.                                                                               | `av2_enc_setup_tip_frame()`, `svt_av2_finalize_tip_mode()`                             |
| `allow_tip_hole_fill`                    | Frame      | 0, 1        | Copy of `enable_tip_hole_fill` when TIP is on.                                                                     | `enc_decide_tip_mode()`                                                                |
| `tip_global_wtd_index`                   | Frame      | 0-7         | SSE-based weight search when unequal weights are allowed, else 0.                                                  | `decide_tip_setting_and_setup_tip_frame()`                                             |
| `tip_global_motion`, `tip_interp_filter` | Frame      | ±15, filter | TIP output offset and filter.                                                                                      | `compute_tip_direct_output_mode_RD()`                                                  |
| `ctx->tip_injection`                     | Block (MD) | 0, 1        | Inject TIP candidates. 1 in the last partitioning pass. 0 in `PD_PASS_0` (1 only at MR, which has no `PD_PASS_0`). | `svt_aom_sig_deriv_enc_dec_default()`                                                  |

## 3. Optimization of the algorithm

##### Table 2. TIP control signals.

| **Signal**                 | **Description**                                                                                                                                                                                                                                                                                                                                                                                      |
| -------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `enabled`                  | 0: off. 1: TIP as reference and output. 2: TIP as reference only.                                                                                                                                                                                                                                                                                                                                    |
| `hole_fill`                | Sets `enable_tip_hole_fill`.                                                                                                                                                                                                                                                                                                                                                                         |
| `newmv_search_range`       | Full-pel cap of the TIP `NEWMV` search (`INT_MAX`: no cap; 0: only the last, smallest step of the full-pel search).                                                                                                                                                                                                                                                                                  |
| `tip_refinemv`             | Allows `enable_tip_refinemv`.                                                                                                                                                                                                                                                                                                                                                                        |
| `output_early_term_margin` | -1: the TIP output search runs for every eligible frame in the restoration process. N ≥ 0: the search runs at the entropy coding stage after the normal frame rate is known. It is skipped when a lower bound of the TIP cost (40 bits; the SSE of the zero-offset build divided by 1 + N/100) is not below the normal cost. In both cases the search is not repeated when TIP-first already ran it. |
| `output_pre_check_margin`  | -1: off. N ≥ 0: the TIP output search after the normal encode is skipped when the TIP reference frame, its SSE lowered by N % and with a 40-bit rate, cannot beat the coded frame.                                                                                                                                                                                                                   |
| `output_reuse_ref_build`   | The TIP reference frame in the TIP frame buffer stands for the zero-offset output build of the search (only when the frame has `enable_tip_refinemv`, offset 0 and `MULTITAP_SHARP`).                                                                                                                                                                                                                |
| `output_rank_band_period`  | 0: full-frame offset search. P > 0: the offsets are ranked on one band of 16 luma rows out of P (`tip_rank_offsets()`). The bands are built in decreasing order of zero-offset SSE, and a candidate stops once its partial cost exceeds the best cost. The winner must then beat offset 0 on the whole frame, and the filter is chosen on the whole frame (`tip_rank_pick_filter()`).                |
| `tip_first_max_run`        | TIP-first (section 2): maximum number of consecutive frames of a temporal layer that skip the normal encode. 0: TIP-first off.                                                                                                                                                                                                                                                                       |
| `tip_first_zero_offset`    | TIP-first: the search tests only offset 0 with `MULTITAP_SHARP`.                                                                                                                                                                                                                                                                                                                                     |
| `tip_first_margin_pct`     | TIP-first: the TIP cost must be at most (100 - this) % of the cost of the last normal encode of the layer. A negative value accepts a TIP cost above the normal cost.                                                                                                                                                                                                                                |
| `tip_first_follow_parent`  | TIP-first: a picture whose layer has no normal encode yet searches when its parent (the previous picture in decode order, one temporal layer lower) was coded as TIP output, and skips its normal encode when the search succeeds.                                                                                                                                                                   |
| `unit_memo`                | Memoize TIP unit predictions within a superblock (output unchanged).                                                                                                                                                                                                                                                                                                                                 |
| `part_breakout`            | 0: the TIP partition breakouts (`skip_breakout`, `part_rate_vs_none_rate_th_tip`) are forced off. 1: as set by the partition level.                                                                                                                                                                                                                                                                  |
| `one_sided_all`            | 1: try TIP on every frame whose references are all on one side (with at least two past references). 0: only on such frames with a display order hint below 7.                                                                                                                                                                                                                                        |
| `md_tip_frame_copy`        | MD stage 3 TIP predictions without MV delta copy the TIP frame (same output).                                                                                                                                                                                                                                                                                                                        |
| `md0_tip_frame_copy`       | MD stage 0 TIP luma predictions take the TIP frame. 0: off. 1: without MV delta. 2: also with an MV delta (shifted TIP frame).                                                                                                                                                                                                                                                                       |
| `mds3_max_tip_delta`       | Maximum number of TIP candidates with an MV delta evaluated at MD stage 3, the lowest-cost ones. 0: no limit.                                                                                                                                                                                                                                                                                        |

##### Table 3. TIP levels: tool and output search controls.

| **Level** | **enabled** | **hole_fill** | **newmv_search_range** | **tip_refinemv** | **output_early_term_margin** | **output_pre_check_margin** | **output_reuse_ref_build** | **output_rank_band_period** | **unit_memo** | **part_breakout** | **one_sided_all** |
| --------- | ----------- | ------------- | ---------------------- | ---------------- | ---------------------------- | --------------------------- | -------------------------- | --------------------------- | ------------- | ----------------- | ----------------- |
| 0         | 0           | 0             | 0                      | 0                | -1                           | -1                          | 0                          | 0                           | 0             | 0                 | 0                 |
| 1         | 1           | 1             | `INT_MAX`              | 1                | -1                           | -1                          | 0                          | 0                           | 1             | 0                 | 1                 |
| 2         | 1           | 1             | 4                      | 1                | -1                           | -1                          | 0                          | 8                           | 1             | 1                 | 1                 |
| 3         | 1           | 1             | 4                      | 1                | 20                           | -1                          | 0                          | 8                           | 1             | 1                 | 1                 |
| 4         | 1           | 1             | 4                      | 1                | 0                            | 20                          | 1                          | 16                          | 1             | 1                 | 1                 |
| 5         | 1           | 1             | 0                      | 1                | 0                            | 20                          | 1                          | 16                          | 1             | 1                 | 1                 |
| 6         | 2           | 1             | 0                      | 1                | 0                            | 20                          | 1                          | 16                          | 1             | 1                 | 1                 |

##### Table 4. TIP levels: TIP-first and MD controls.

| **Level** | **tip_first_max_run** | **tip_first_zero_offset** | **tip_first_margin_pct** | **tip_first_follow_parent** | **md_tip_frame_copy** | **md0_tip_frame_copy** | **mds3_max_tip_delta** |
| --------- | --------------------- | ------------------------- | ------------------------ | --------------------------- | --------------------- | ---------------------- | ---------------------- |
| 0         | 0                     | 0                         | 0                        | 0                           | 0                     | 0                      | 0                      |
| 1         | 99                    | 0                         | 1                        | 1                           | 0                     | 0                      | 0                      |
| 2         | 99                    | 0                         | 1                        | 1                           | 0                     | 0                      | 0                      |
| 3         | 99                    | 0                         | 1                        | 1                           | 0                     | 0                      | 0                      |
| 4         | 99                    | 1                         | 1                        | 1                           | 1                     | 0                      | 0                      |
| 5         | 99                    | 1                         | -40                      | 1                           | 1                     | 2                      | 1                      |
| 6         | 99                    | 1                         | -40                      | 1                           | 1                     | 2                      | 1                      |

##### Table 5. TIP settings per supported preset (random access).

| **Preset** | **TIP level** | **TIP in PD_PASS_0** | **Partition level (last pass): TIP breakouts**                                                                            |
| ---------- | ------------- | -------------------- | ------------------------------------------------------------------------------------------------------------------------- |
| MR         | 2             | - (no PD_PASS_0)     | 2: `skip_breakout` = 2                                                                                                    |
| M0         | 3             | No                   | 3 (≤240p) or 4: `skip_breakout` = 2                                                                                       |
| M1, M2     | 3             | No                   | 5 (6 on the highest temporal layer): `skip_breakout` = 2, `skip_breakout_split` = 1, `part_rate_vs_none_rate_th_tip` = 15 |
| M3         | 3             | No                   | 6: same as level 5                                                                                                        |
| M4         | 4             | No                   | 6: same as level 5                                                                                                        |
| M5         | 5             | No                   | 8: same as level 5                                                                                                        |

In PD_PASS_0 the partition level is at least 8 (`skip_breakout` = 2,
`skip_breakout_split` = 1, `part_rate_vs_none_rate_th_tip` = 15); no TIP
candidates are injected there.

Level 6 (TIP as reference only) is returned for presets above M5. These
presets are mapped to M5, so level 6 is not used. Level 1 is not used either.
The TIP level does not depend on the bit depth. For 8-bit encodes, MD
predicts TIP blocks from the 8-bit references
(`svt_aom_get_tip_ref_pic8_buffer()`), and the TIP frame is built, searched
(TIP `NEWMV` search, output search SSE) and copied at 8 bits, without a 16-bit
TIP frame. The low delay and all intra paths use the same TIP level. Since every
TIP level sets `one_sided_all`, TIP is also tried on the low delay frames and
the random access base layer frames that have at least two past references.

## 4. Signaling

Sequence header (section 5.4.6,
[Sequence inter config syntax](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax)),
written by `avm_bitstream.c`:

| **Syntax element**     | **SVT-AV2 value (MR to M5)**                               |
| ---------------------- | ---------------------------------------------------------- |
| `enable_tip`           | 1                                                          |
| `disable_tip_output`   | 0 (`enable_tip` != 1 is written)                           |
| `enable_tip_hole_fill` | 1                                                          |
| `enable_df_sub_pu`     | 0, so `enable_tip_explicit_qp` is not present (inferred 0) |
| `enable_tip_refinemv`  | 1 (present because `enable_refinemv` = 1)                  |

Frame header (5.18.2,
[Frame header info syntax](https://av2.aomedia.org/v1.0.0/index.html#frame_header_info_syntax)).
These elements are present when `enable_tip` = 1, TMVP is on, and the frame
has at least two references:

- `tip_frame_mode` (1 bit). It is absent for TIP OBUs, where it is inferred
  `TIP_FRAME_AS_OUTPUT`.
- `frame_opfl_refine_type()`. It writes no bits: SVT-AV2 never uses
  `REFINE_AUTO`, and for TIP output frames `opfl_refine_type` is inferred.
- `allow_tip_hole_fill`, when TIP is on.
- `tip_global_wtd_index` (3 bits), when TIP is on and equal weighting is not
  implied.
- For TIP output only: `tip_mv_zero`, `tip_mv_row`, `tip_mv_col` and their
  signs, then `tip_sharp` and `tip_regular`. The rest of a TIP output header
  is the quantizer (inherited, since `enable_tip_explicit_qp` = 0) and film
  grain. There is no tile data.

Block level (5.20.7.10,
[Ref frames syntax](https://av2.aomedia.org/v1.0.0/index.html#ref_frames_syntax),
and 5.20.7.6,
[Inter block mode info syntax](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)):

- `tip_mode`. It is coded when TIP is on, the block is not skip mode, its
  smaller dimension is at least 8, and its luma and chroma sizes match.
- `tip_pred_mode`: `NEARMV` or `NEWMV`.
- DRL index, and the MVD for `NEWMV`.

SVT-AV2 does not inject AMVD TIP candidates, so `use_amvd` = 0 on TIP
blocks.

## 5. Code provenance

##### Table 6. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                                               | **Origin**                                                                                                                                                                            | **Notes**                                                                                                                                                                                                         |
| ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/tip.c`: motion field setup, hole fill, smoothing, `enc_decide_tip_mode()`, `enc_check_enable_tip_mode()`, `av2_tip_setup_tip_frame_row()`, `av2_setup_tip_frame()` | libavm `av2/common/tip.c`                                                                                                                                                             | Ported. SVT buffers and scratch allocation (`tip_init_xd()`). The scale factors are fixed to identity.                                                                                                            |
| `tip.c: could_tip_mode_be_selected()`, `decide_tip_setting_and_setup_tip_frame()`, `av2_enc_setup_tip_frame()`                                                                            | libavm `av2/encoder/encodeframe.c`                                                                                                                                                    | Ported. The `refs_restricted_status` check and the `tip_mode_count` history rule (frames with only past references and order hint ≥ 7) are commented out; `one_sided_all` (SVT-AV2) accepts these frames instead. |
| `tip.c: compute_tip_direct_output_mode_RD()`, `allow_tip_direct_output()`                                                                                                                 | libavm `av2/encoder/encoder.c`                                                                                                                                                        | Adapted: the result is stored in `TipDirectOutputRD`. The TIP deblocking search is not ported (not needed: `enable_df_sub_pu` = 0).                                                                               |
| `tip.c`: early termination, band ranking (`tip_rank_*()`), `tip_rank_pick_filter()`                                                                                                       | SVT-AV2 <!-- REVIEW: the code comment cites avm "hl_sf.tip_direct_output_rank_band_period, tip_search.c", which is not in v1.0.0. Is it from a later libavm, or SVT-AV2 original? --> | Speed features of the TIP output search.                                                                                                                                                                          |
| `tip.c: svt_av2_finalize_tip_mode()`, `svt_av2_tip_prepare_output_state()`                                                                                                                | libavm `finalize_tip_mode()` (`av2/encoder/encoder.c`)                                                                                                                                | Rewritten for the SVT pipeline (decision at entropy coding, reconstruction copy).                                                                                                                                 |
| `tip.c: svt_av2_tip_first_decide()`, `tip_first_update_normal()`, `svt_av2_tip_first_publish()`; `set_tip_first_order()` (`pd_process.c`), the TIP-first wait in `pic_manager_process.c`  | Ported from the libavm TIP-first speed feature (`tip_first_max_run`, `av2_tip_first_try()`, `av2_tip_first_finalize()`), which is not in v1.0.0                                       | The per-layer state is published between pictures in decode order so that the output does not depend on threading.                                                                                                |
| `avm_compat/av2/encoder/rd.c: av2_compute_rd_mult_tip_output()`                                                                                                                           | SVT-AV2, from libavm `av2_compute_rd_mult()`                                                                                                                                          | Lambda of the TIP output decision.                                                                                                                                                                                |
| `avm_compat/av2/encoder/tip_memo.c`                                                                                                                                                       | SVT-AV2                                                                                                                                                                               | TIP unit memo. Not in libavm.                                                                                                                                                                                     |
| `enc_inter_prediction.c: tip_frame_copy()`, `tip_frame_shift()`, `tip_frame_clamped_read()`; the MD stage 3 TIP cap in `product_coding_loop.c`                                            | SVT-AV2                                                                                                                                                                               | MD TIP frame copies and cap (M4 and M5). Not in libavm.                                                                                                                                                           |
| `tip.c`: 8-bit TIP frame build and readers                                                                                                                                                | SVT-AV2                                                                                                                                                                               | 8-bit encodes build the TIP frame at 8 bits (`buffers8`). Not in libavm.                                                                                                                                          |
| `avm_compat/av2/common/reconinter.c` (TIP prediction, `TipUnitHooks`)                                                                                                                     | libavm `av2/common/reconinter.c`                                                                                                                                                      | Ported. The 8-bit (`_lbd`) prediction path and the memo hooks are SVT-AV2 additions.                                                                                                                              |
| `avm_compat/av2/common/mvref_common.c` (TIP MV stack, `av2_setup_ref_frame_sides()`, `av2_copy_frame_*mvs_tip_frame_mode()`)                                                              | libavm `av2/common/mvref_common.c`                                                                                                                                                    | Ported.                                                                                                                                                                                                           |
| `avm_bitstream.c` (sequence and frame header TIP syntax), `entropy_coding.c` (`tip_mode`, `tip_pred_mode`)                                                                                | libavm `av2/encoder/bitstream.c`                                                                                                                                                      | Ported. `get_tip_output_rate()` is SVT-AV2.                                                                                                                                                                       |
| `mode_decision.c: av2_inject_tip_near_candidates()`, `av2_inject_tip_new_candidates()`                                                                                                    | SVT-AV2                                                                                                                                                                               | `av2_single_motion_search()` comes from libavm `av2/encoder/motion_search_facade.c`.                                                                                                                              |
| `enc_mode_config.c: svt_aom_get_tip_level()`, `set_tip_ctrls()`; TIP partition breakouts in `product_coding_loop.c`                                                                       | SVT-AV2                                                                                                                                                                               | `skip_breakout_split` follows libavm `partition_search_breakout_prune_split`.                                                                                                                                     |

## Notes

- `could_tip_mode_be_selected()` does not port the libavm history rule
  (`tip_mode_count`), which enables TIP on frames with only past references
  and a display order hint of 7 or more when earlier frames used TIP. SVT-AV2
  tries TIP on all these frames instead (`one_sided_all`, every TIP level).
- The TIP deblocking filter (section 7.16) and TIP explicit QP are not used,
  because `enable_df_sub_pu` = 0.
- A TIP output frame has no tile data. Its frame context is copied from the
  primary reference (`svt_av2_finalize_tip_mode()`).

## References

[1] AV2 Bitstream and Decoding Process Specification v1.0.0,
<https://av2.aomedia.org/v1.0.0/index.html>.

[2] libavm (AV2 reference software), <https://github.com/AOMediaCodec/avm>,
tag v1.0.0.
