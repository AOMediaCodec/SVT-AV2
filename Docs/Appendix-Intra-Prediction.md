[Top level](../README.md)

# Intra Prediction

This appendix covers the AV2 luma and chroma intra prediction modes and the
intra prediction tools that refine them: wide-angle prediction, the intra edge
filter, multiple reference line selection (MRLS), intra bi-prediction (IBP)
and data-driven intra prediction (DIP). Chroma from luma (CfL) and
multi-hypothesis cross-component prediction (MHCCP) are described in the
[CfL appendix](Appendix-CfL.md), palette in the
[palette appendix](Appendix-Palette-Prediction.md), intra block copy in the
[IntraBC appendix](Appendix-Intra-Block-Copy.md) and forward skip coding in the
[FSC appendix](Appendix-Forward-Skip-Coding.md).

## 1. Description of the algorithm

All section numbers refer to the [AV2 specification v1.0.0][spec].

### Intra modes and mode coding

AV2 keeps the 13 AV1 intra modes: `DC_PRED`, eight directional modes
(`V_PRED`, `H_PRED`, `D45_PRED`, `D135_PRED`, `D113_PRED`, `D157_PRED`,
`D203_PRED`, `D67_PRED`), `SMOOTH_PRED`, `SMOOTH_V_PRED`, `SMOOTH_H_PRED` and
`PAETH_PRED`. Each directional mode has an angle delta `AngleDeltaY` in
[-3, 3] with a step of `ANGLE_STEP` = 3 degrees. A luma mode and its angle
delta form one joint mode (`IntraJointMode`): 5 non-directional modes plus
8 x 7 directional modes, 61 joint modes in total.

The joint mode is coded as an index into a mode list built per block
(`get_intra_y_mode_set()`,
[section 5.20.5.5](https://av2.aomedia.org/v1.0.0/index.html#read_intra_y_mode_syntax)):

1. The 5 non-directional modes, in the order `DC`, `SMOOTH`, `SMOOTH_V`,
   `SMOOTH_H`, `PAETH`.
2. For blocks of 8x8 and larger, the directional joint modes of the above and
   left neighbors.
3. For blocks larger than 64 samples, the joint modes within +/-1 to +/-4
   steps of those neighbor modes.
4. The remaining directional joint modes in the order of
   `Default_Mode_List_Y`.

The index is coded with `y_mode_set`. Set 0 holds the first 13 entries
(`FIRST_MODE_COUNT`), coded with `y_mode_index` and, for the last value,
`y_mode_offset`. Sets 1 to 3 hold 16 entries each, coded with `y_second_mode`.

The chroma mode list
([section 5.20.5.6](https://av2.aomedia.org/v1.0.0/index.html#read_intra_uv_mode_syntax))
starts with the luma mode when it is directional, followed by
`Default_Mode_List_Uv`. The index is coded with `uv_mode` and `uv_mode_idx`.
There is no chroma angle delta syntax: `AngleDeltaUV` equals `AngleDeltaY`
when the chroma mode equals the luma mode and is 0 otherwise. CfL is signaled
separately with `is_cfl` before `uv_mode`.

### Directional prediction and wide-angle mapping

Directional luma prediction interpolates the reference samples with a 4-tap
filter (`Dr_Interp_Filter`, called IDIF). Chroma uses the 2-tap linear
interpolation of AV1
([section 7.13.2.8](https://av2.aomedia.org/v1.0.0/index.html#dr_predictor_process)).

For a rectangular transform block, `wide_angle_mapping()` replaces angles that
point toward the short side by angles beyond 45 or 203 degrees
([section 7.13.2.7](https://av2.aomedia.org/v1.0.0/index.html#directional_intra_prediction_process)).
The thresholds are 61, 73, 82 and 86 degrees for aspect ratios 2, 4, 8 and 16.
The mapping is implicit (no syntax) and also changes the mode used to derive
the transform type.

### Intra edge filter

When `enable_intra_edge_filter` is 1 and `mrl_index` is 0, the above and left
reference samples of a directional prediction are low-pass filtered before
prediction
([sections 7.13.2.14 to 7.13.2.18](https://av2.aomedia.org/v1.0.0/index.html#intra_edge_filter_process)).
The strength depends on the block size, the prediction angle and whether the
neighbors use smooth modes. The AV2 specification has no edge upsampling
process.

### Multiple reference line selection (MRLS)

When `enable_mrls` is 1, a directional luma block signals `mrl_index` in
[0, 3] (`MRL_LINE_NUMBER` = 4). The prediction uses the reference line at
distance `mrl_index` from the block
([section 7.13.2.1](https://av2.aomedia.org/v1.0.0/index.html#intra_prediction_process_general)).
`Mrl_Index_To_Delta` = {0, 1, -1, 0} adds an angle offset in degrees. At a
superblock top boundary the above line falls back to the nearest line. When
`mrl_index` > 0, `mrl_sec_index` = 1 averages the prediction with the
prediction from the nearest line (not for 4x4). A block with `mrl_index` > 0
uses neither the edge filter nor IBP.

### Intra bi-prediction (IBP)

IBP is enabled with `enable_ibp` and has no block-level syntax.

- Directional luma blocks (not 4x4) with an even angle delta, `mrl_index` 0
  and an angle below 90 or above 180 degrees blend the prediction with a
  second prediction from the opposite direction (angle +/-180 degrees), with
  position-dependent weights
  ([sections 7.13.2.7 and 7.13.2.9](https://av2.aomedia.org/v1.0.0/index.html#ibp_weights_process)).
- `DC_PRED` blocks (not 4x4) blend the first quarter of the rows and columns
  with the above and left reference samples
  ([section 7.13.2.12](https://av2.aomedia.org/v1.0.0/index.html#ibp_dc_process)).
  This also applies to chroma, except to the DC prediction used as the base of
  CfL.

### Data-driven intra prediction (DIP)

When `enable_dip` is 1, a luma block coded with `DC_PRED`, without palette,
with width and height above 4 and at least 128 samples signals `use_dip`
([section 5.20.7.9](https://av2.aomedia.org/v1.0.0/index.html#dip_mode_info_syntax)).
A DIP block also signals `dip_transpose` (1 bit) and `dip_mode`. The decoder
([sections 7.13.2.3 to 7.13.2.6](https://av2.aomedia.org/v1.0.0/index.html#data_driven_intra_prediction_process)):

1. Builds 11 features: the above-left sample and 5 averages each of the above
   and left reference samples (swapped when `dip_transpose` is 1).
2. Multiplies them with the `Dip_Weights[dip_mode]` matrix to get an 8x8
   prediction (transposed when `dip_transpose` is 1).
3. Resamples the 8x8 prediction to the block size, interpolating from the
   reference samples.

The code uses 6 DIP modes (`INTRA_DIP_MODE_CNT`).

## 2. Implementation of the algorithm

### Data flow

Intra prediction runs in mode decision (MD) and in the reconstruction of the
selected candidates. MD has four stages (MDS0 to MDS3) and processes the
candidates by class:

| **Class**      | **Candidates**                                               |
| -------------- | ------------------------------------------------------------ |
| `CAND_CLASS_0` | Regular intra candidates, including DIP                      |
| `CAND_CLASS_3` | Palette ([palette appendix](Appendix-Palette-Prediction.md)) |
| `CAND_CLASS_4` | IntraBC ([IntraBC appendix](Appendix-Intra-Block-Copy.md))   |
| `CAND_CLASS_5` | MRLS candidates (`mrl_index` > 0)                            |

- **MDS0**: prediction and a fast cost (prediction distortion plus the
  estimated mode rate).
- **MDS1**: luma transform and quantization without transform type search,
  RDOQ or chroma.
- **MDS2**: not recomputed for intra candidates.
- **MDS3**: full luma coding (transform type search, RDOQ/TCQ, FSC), then
  chroma, including the CfL/MHCCP search.

Between the stages, `post_mds0_nic_pruning()` and the later NIC pruning
(`product_coding_loop.c`) keep the best candidates of each class.

### Candidate injection

`generate_md_stage_0_cand()` (`mode_decision.c`) calls
`inject_intra_candidates()` when intra is enabled for the block and the
largest block dimension does not exceed `svt_aom_get_intra_max_dim()`
(`intra_max_size_level`, section 3).

`inject_intra_candidates()`:

1. Builds the luma and chroma mode lists of the block with
   `get_y_intra_mode_set()` and `get_uv_intra_mode_set()` (`recon_intra.c`),
   so each candidate carries its list index (`y_mode_idx`) and the exact mode
   rate can be computed. The chroma list depends only on the luma mode, so it
   is built once per luma mode and reused for its angle deltas.
2. Loops over the 61 list indices. `av2_set_y_mode_and_delta_angle()` gives
   the mode and angle delta. Candidates whose mode is above
   `intra_ctrls.intra_mode_end` are skipped. The enum order is the AV1 order,
   so `intra_mode_end` = `SMOOTH_H_PRED` drops only `PAETH_PRED`.
   Directional candidates are also skipped by `skip_directional_mode()`
   according to `intra_ctrls.angular_pred_level`: 0 drops every directional
   mode, 1 keeps all of them, 2 keeps the angle deltas 0 and +/-3, 3 keeps
   angle delta 0 only, and 4 keeps only `V_PRED` and `H_PRED` with angle
   delta 0.
3. Sets the chroma mode of each candidate to its luma mode (and luma angle
   delta). Blocks without chroma use `UV_DC_PRED`. The chroma mode is
   revisited in MDS3 (see "Chroma mode" below).
4. After the `DC_PRED` candidate, injects the DIP candidates when DIP is
   enabled and `av2_intra_dip_allowed_bsize()` allows the block size:
   `max_intra_dip_modes` (6) modes x 2 transposes, each with
   `use_intra_dip` = 1 and `intra_dip_mode` = `(transpose << 4) | mode`.
5. After each directional candidate, injects its MRLS candidates with
   `svt_av2_inject_mrl_candidates()` when `mrl_injected_with_mode()` says the
   mode is injected up front. Otherwise the MRLS candidates are injected after
   MDS0 (see below).

`svt_av2_inject_mrl_candidates()` copies the regular candidate for
`mrl_index` 1 to 3 and, when `allow_multi_line_mrl` is set and the block is
not 4x4, for `multi_line_mrl` (`mrl_sec_index`) 0 and 1: up to 6 MRLS
candidates per directional candidate.

When `intra_ctrls.tpl_no_intra_ang_off_th` is not 0, `set_intra_ctrls()`
sets `angular_pred_level` to 0 for a superblock when TPL found no intra block
in it (`get_sb_tpl_intra_count()`) and the intra percentage of the reference
pictures (`ref_intra_percentage`) is below the threshold.

### Angle delta pruning in MDS0

When any `skip_angular_delta*_th` is set, `md_stage_0()`
(`product_coding_loop.c`) evaluates `CAND_CLASS_0` in two passes. The first
pass evaluates the candidates with angle delta 0. In the second pass,
`process_cand_itr()` skips a candidate with angle delta d when the delta-0
candidate of the same mode costs more than `skip_angular_delta|d|_th` percent
above the best delta-0 cost.

### MRLS pruning

The MRLS candidates are pruned with the costs of the regular candidates
(`MrlCtrls`, `md_process.h`):

- After MDS0 of `CAND_CLASS_0`, `inject_pruned_mrl_candidates()` injects the
  MRLS candidates of the directional modes not injected up front, if
  `mrl_cand_allowed()` accepts them. The same check runs again in MDS0 for
  `CAND_CLASS_5`.
- `mrl_cand_allowed()` drops a candidate when (in order): `parent_survived`
  is set and its delta-matching regular candidate was not kept for MDS1;
  `first_list_modes` is set and the mode is in the first mode set (accept);
  `mode_survived` is set and no regular candidate of the mode was kept for
  MDS1; its regular candidate costs more than `mds0_prune_th` percent above
  the best regular cost.
- `skip_mrl_class()` drops the whole class when `skip_if_reg_pruned` is set
  and the regular intra class is class-pruned after MDS0.
- `mrl_rank_prune()` (`rank_prune`) keeps only the MRLS candidates that cost
  no more than the last regular candidate kept for MDS1 (and for MDS3).
- In MDS3, `md_stage_3()` stops evaluating MRLS candidates once one costs more
  than `mds3_exit_th` percent above the best cost so far.

### Chroma mode

The independent chroma mode search inherited from SVT-AV1 was removed. The
chroma intra modes are searched as follows:

- Shared luma/chroma tree (inter frames, and intra frames without SDP): when
  the chroma mode search is on (`uv_mode_search_ctrls.enabled`, MRS only in
  random access and low delay, M0 in all intra), MDS3 tests every entry
  of the chroma mode list of the candidate (`av2_search_uv_mode()`,
  `svt_av2_pick_uv_intra_mode()`, `tx_loop.c`). Each mode is costed with a
  chroma transform RD (`uv_txfm_rd()`) plus its mode rate. The coefficient
  rate and distortion of a mode do not depend on the luma candidate, so they
  are computed once per block (`ctx->uv_rd_*`); only the mode rate is
  computed per candidate. When the search is off, the chroma mode is the luma
  mode. In both cases, `av2_cfl_prediction()` (`tx_loop.c`) then compares it
  with CfL and MHCCP.
- Intra frames with semi-decoupled partitioning (SDP, `enable_sdp` = 1):
  `svt_av2_sdp_chroma_search()` (`tx_loop.c`) codes each chroma tree block
  with every entry of the chroma mode list (`svt_av2_pick_uv_intra_mode()`
  without the per-block cache), then compares the best one with CfL and
  MHCCP.

In PD pass 0, chroma is not tested (`ctx->chroma_blind`).

### Prediction

- `svt_av2_intra_prediction()` and `svt2_build_av2_intra_prediction()`
  (`enc_intra_prediction.c`) stage the reference samples (including the extra
  lines for MRLS) and call `av2_predict_intra_block_facade()` or
  `av2_predict_intra_block_facade_lbd()` (`recon_intra.c`).
- `recon_intra.c` implements the AV2 prediction process: mode list
  derivation, `wide_angle_mapping()` (`recon_intra.h`), IDIF directional
  prediction, MRLS, IBP, edge filtering and DIP (through
  `avm_compat/av2/common/intra_dip.c`). Each path has a high bit depth
  (16-bit) and an 8-bit (`_lbd`) version. 8-bit encodes run MD at 8 bits.
- IBP needs no encoder decision. It is applied by the prediction whenever
  `enable_ibp` is 1. The directional weights are initialized by
  `init_ibp_info()` when a picture control set is created
  (`pcs.c: init_av2_cm_data()`).
- The intra edge filter needs no encoder decision. `get_intra_edge_info()`
  (`recon_intra.c`) sets `disable_edge_filter` from
  `enable_intra_edge_filter`, which is 1 (section 4). The 16-bit and 8-bit
  predictors filter the above and left samples of directional blocks with
  `mrl_index` 0 (`intra_edge_filter_strength()`,
  `filter_intra_edge_corner_high()` / `_lbd()`,
  `svt_av2_filter_intra_edge_high()` and `svt_av2_filter_intra_edge()`, C,
  SSE4.1 and NEON). The TPL intra prediction (`src_ops_process.c`) also
  follows the flag.

### Rate estimation and entropy coding

- `intra_y_mode_rate()`, `intra_uv_mode_rate()` and `get_dip_mode_cost()`
  (`rd_cost.c`) estimate the rates of `read_intra_y_mode()` (including
  `fsc_mode`, `mrl_index` and `mrl_sec_index`), `read_intra_uv_mode()` and
  `dip_mode_info()`.
- `write_intra_luma_mode()`, `write_intra_uv_mode()`, `write_mrl_index()`,
  `write_multi_line_mrl()` and `write_intra_dip_mode_info()`
  (`entropy_coding.c`) write the syntax.

### Control tokens/flags

There is no command line option for these tools. They are set per preset.

##### Table 1. Control flags for intra prediction.

| **Signal**                     | **Level / values**      | **Description**                                                                                                                                                                       | **Where set**                                                                        |
| ------------------------------ | ----------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------ |
| `enable_intra_edge_filter`     | Sequence, 1             | Intra edge filter. Always 1.                                                                                                                                                          | `resource_coordination_process.c: av2_fill_sequence_header_defaults()`               |
| `enable_mrls`                  | Sequence, 0/1           | 1 when `svt_aom_get_mrls_level_default()` is nonzero.                                                                                                                                 | `av2_fill_sequence_header_defaults()`                                                |
| `enable_ibp`                   | Sequence, 1             | IBP. Always 1.                                                                                                                                                                        | `av2_fill_sequence_header_defaults()`                                                |
| `enable_intra_dip`             | Sequence, 0/1           | Writes `enable_dip`. 1 when the DIP level of the coding mode is nonzero.                                                                                                              | `av2_fill_sequence_header_defaults()`                                                |
| `intra_level`                  | Picture, 0 to 4         | Sets `IntraCtrls` (`enable_intra`, `intra_mode_end`, `angular_pred_level`, `tpl_no_intra_ang_off_th`).                                                                                | `enc_mode_config.c: svt_aom_get_intra_mode_levels_default()`, `set_intra_ctrls()`    |
| `dist_based_ang_intra_level`   | Picture, 0/1            | Angle delta pruning thresholds in MDS0.                                                                                                                                               | same as above                                                                        |
| `intra_max_size_level`         | Picture, 0 to 2         | Largest block dimension with regular intra candidates: 64, 256, 128. Forced to 0 for 4:2:2 and 4:4:4 (`md_config_process.c`).                                                         | `svt_aom_get_intra_max_size_level()`, `mode_decision.c: svt_aom_get_intra_max_dim()` |
| `mrls_level`                   | Picture, 0 to 4         | Sets `MrlCtrls`.                                                                                                                                                                      | `svt_aom_get_mrls_level_default()`, `svt_aom_set_mrls_controls()`                    |
| `dip_level`                    | Picture, 0/1            | Sets `DipCtrls`.                                                                                                                                                                      | `svt_aom_get_intra_dip_level_default()`, `svt_aom_set_intra_dip_controls()`          |
| `uv_mode_search_ctrls.enabled` | Block (MD context), 0/1 | Chroma intra mode search in the shared tree. 1 at MRS (all intra: M0), 0 in PD pass 0.                                                                                                | `svt_aom_sig_deriv_enc_dec_default()`, `set_uv_mode_search_ctrls()`                  |
| `skip_intra`                   | Picture, 0/1            | 1 skips the intra candidates of the picture. 0 at all supported presets. From M6, 1 on non-reference inter pictures whose references have at most 50% intra (`ref_intra_percentage`). | `svt_aom_sig_deriv_mode_decision_config_default()`                                   |
| `ALWAYS_USE_INTRA`             | Build, 1                | Forces `skip_intra` to 0 in the rtc path only.                                                                                                                                        | `svt_av2_debug_macros.h`, `svt_aom_sig_deriv_mode_decision_config_rtc()`             |

In PD pass 0 (the first partitioning pass), MRLS and DIP are off and the
intra level is `MAX_INTRA_LEVEL - 1` (DC only),
`svt_aom_sig_deriv_enc_dec_default()`.

## 3. Optimization of the algorithm

Random access and low delay use the default functions (`*_default`). All
intra uses the `*_allintra` functions and is experimental. The rtc functions
are not described because rtc is not supported. Presets above M5 are mapped
to M5. In all intra, MRS and MR are mapped to M0, and presets above M9 to M9
(`copy_api_from_app()` in `enc_handle.c`); the all intra tables list MRS to M5.

### Intra mode levels

##### Table 2. Intra levels (`set_intra_ctrls()`).

| **intra_level** | **enable_intra** | **intra_mode_end** | **angular_pred_level**             | **tpl_no_intra_ang_off_th** | **Luma joint modes**                             |
| --------------- | ---------------- | ------------------ | ---------------------------------- | --------------------------- | ------------------------------------------------ |
| 0               | 0                | -                  | -                                  | -                           | 0                                                |
| 1               | 1                | `PAETH_PRED`       | 1 (all deltas)                     | 0 (off)                     | 61                                               |
| 2               | 1                | `SMOOTH_H_PRED`    | 1 (all deltas)                     | 0 (off)                     | 60 (no `PAETH_PRED`)                             |
| 3               | 1                | `SMOOTH_H_PRED`    | 4 (`V_PRED` and `H_PRED`, delta 0) | 30                          | 6 (`DC`, the 3 smooth modes, `V_PRED`, `H_PRED`) |
| 4               | 1                | `DC_PRED`          | 1                                  | 0 (off)                     | 1 (PD pass 0 only)                               |

##### Table 3. Angle delta pruning (`dist_based_ang_intra_level`).

| **Level** | **skip_angular_delta1/2/3_th (%)** |
| --------- | ---------------------------------- |
| 0         | off                                |
| 1         | 25 / 25 / 25                       |

### MRLS levels

##### Table 4. MRLS levels (`svt_aom_set_mrls_controls()`).

| **Level** | **max_mrls_idx** | **allow_multi_line_mrl** | **first_list_modes** | **mds0_prune_th** | **rank_prune** | **skip_if_reg_pruned** | **mode_survived** | **parent_survived** | **mds3_exit_th** |
| --------- | ---------------- | ------------------------ | -------------------- | ----------------- | -------------- | ---------------------- | ----------------- | ------------------- | ---------------- |
| 0         | off              |                          |                      |                   |                |                        |                   |                     |                  |
| 1         | 4                | 1                        | 1                    | -1 (off)          | 0              | 0                      | 0                 | 0                   | -1 (off)         |
| 2         | 4                | 1                        | 1                    | -1 (off)          | 1              | 0                      | 1                 | 0                   | 10               |
| 3         | 4                | 1                        | 1                    | 0                 | 1              | 1                      | 1                 | 1                   | 10               |
| 4         | 4                | 0                        | 0                    | 0                 | 1              | 1                      | 1                 | 1                   | 10               |

`max_mrls_idx` = 4 means `mrl_index` 1 to 3 are searched. At level 2, the
MRLS candidates of the first-set modes are injected with the regular
candidates and the others after MDS0. At levels 3 and 4 they are all injected
after MDS0.

### DIP levels

| **Level** | **enabled** | **max_intra_dip_modes** | **allow_intra_dip_transpose** |
| --------- | ----------- | ----------------------- | ----------------------------- |
| 0         | 0           | 0                       | 0                             |
| 1         | 1           | 6                       | 1                             |

### Levels per preset

##### Table 5. Levels per supported preset (random access / low delay).

| **Signal**                                  | **MRS**                 | **MR**                  | **M0**     | **M1**                     | **M2**                     | **M3**                           | **M4**                           | **M5**                           |
| ------------------------------------------- | ----------------------- | ----------------------- | ---------- | -------------------------- | -------------------------- | -------------------------------- | -------------------------------- | -------------------------------- |
| `intra_level`                               | 1                       | 1                       | 1          | 1 (2 on the highest layer) | 1 (2 on the highest layer) | 2                                | 2 (base layer), 3 (other layers) | 2 (base layer), 3 (other layers) |
| `dist_based_ang_intra_level`                | 0                       | 0                       | 0          | 0 (1 on the highest layer) | 0 (1 on the highest layer) | 0 (base layer), 1 (other layers) | 0 (base layer), 1 (other layers) | 0 (base layer), 1 (other layers) |
| `skip_intra`                                | 0                       | 0                       | 0          | 0                          | 0                          | 0                                | 0                                | 0                                |
| chroma mode search (`uv_mode_search_ctrls`) | 1                       | 0                       | 0          | 0                          | 0                          | 0                                | 0                                | 0                                |
| `intra_max_size_level`                      | 0 (< 720p), 1 (>= 720p) | 0 (< 720p), 2 (>= 720p) | same as MR | same as MR                 | same as MR                 | same as MR                       | 0                                | 0                                |
| `mrls_level`                                | 2                       | 3                       | 3          | 3                          | 3                          | 3                                | 3                                | 3                                |
| `dip_level`                                 | 1                       | 1                       | 1          | 1                          | 1                          | 1                                | 1                                | 1                                |
| `enable_mrls` / `enable_ibp` / `enable_dip` | 1 / 1 / 1               | 1 / 1 / 1               | 1 / 1 / 1  | 1 / 1 / 1                  | 1 / 1 / 1                  | 1 / 1 / 1                        | 1 / 1 / 1                        | 1 / 1 / 1                        |
| `enable_intra_edge_filter`                  | 1                       | 1                       | 1          | 1                          | 1                          | 1                                | 1                                | 1                                |

For 4:2:2 and 4:4:4 input, `intra_max_size_level` is 0 at every preset: intra
blocks are limited to 64x64, because above it the chroma has several transform
units, each predicted from the reconstruction of the previous ones, which only
the luma intra path supports yet (`CHKN_UV422_TEMP` in `md_config_process.c`).

##### Table 6. Levels per supported preset (all intra, experimental).

MRS and MR are mapped to M0 in all intra.

| **Signal**                                  | **MRS** | **MR** | **M0**        | **M1**        | **M2**        | **M3**        | **M4** | **M5** |
| ------------------------------------------- | ------- | ------ | ------------- | ------------- | ------------- | ------------- | ------ | ------ |
| `intra_level`                               | as M0   | as M0  | 1             | 1             | 1             | 1             | 1      | 1      |
| `dist_based_ang_intra_level`                | as M0   | as M0  | 0             | 0             | 0             | 0             | 0      | 0      |
| `intra_max_size_level`                      | as M0   | as M0  | as in Table 5 | as in Table 5 | as in Table 5 | as in Table 5 | 0      | 0      |
| `mrls_level`                                | as M0   | as M0  | 3             | 0             | 0             | 0             | 0      | 0      |
| `dip_level` / `enable_dip`                  | as M0   | as M0  | 1             | 1             | 1             | 0             | 0      | 0      |
| `enable_mrls`                               | as M0   | as M0  | 1             | 1             | 1             | 1             | 1      | 1      |
| chroma mode search (`uv_mode_search_ctrls`) | as M0   | as M0  | 1             | 0             | 0             | 0             | 0      | 0      |

In all intra, `enable_mrls` comes from the default MRLS level, so it is 1 at
M1 to M5 although MD never tests MRLS there. `mrl_index` is still signaled
(always 0) for directional blocks.

The levels do not depend on the bit depth. 8-bit encodes run the intra search
on 8-bit samples (`_lbd` paths), 10-bit encodes on 16-bit samples.

## 4. Signaling

| **Syntax element**                                             | **Level**                                                                                  | **Value written by SVT-AV2**                            |
| -------------------------------------------------------------- | ------------------------------------------------------------------------------------------ | ------------------------------------------------------- |
| `enable_dip`                                                   | Sequence ([5.4.5](https://av2.aomedia.org/v1.0.0/index.html#sequence_intra_config_syntax)) | 1 at MRS to M5 (all intra: M0 to M2)                    |
| `enable_intra_edge_filter`                                     | Sequence                                                                                   | 1 (all presets and coding modes)                        |
| `enable_mrls`                                                  | Sequence                                                                                   | 1 at MRS to M5                                          |
| `enable_ibp`                                                   | Sequence                                                                                   | 1                                                       |
| `y_mode_set`, `y_mode_index`, `y_mode_offset`, `y_second_mode` | Block ([5.20.5.5](https://av2.aomedia.org/v1.0.0/index.html#read_intra_y_mode_syntax))     | Index of the selected joint mode in the block mode list |
| `mrl_index`, `mrl_sec_index`                                   | Block                                                                                      | Directional luma blocks when `enable_mrls` is 1         |
| `uv_mode`, `uv_mode_idx`                                       | Block ([5.20.5.6](https://av2.aomedia.org/v1.0.0/index.html#read_intra_uv_mode_syntax))    | Index of the chroma mode in the chroma mode list        |
| `use_dip`, `dip_transpose`, `dip_mode`                         | Block ([5.20.7.9](https://av2.aomedia.org/v1.0.0/index.html#dip_mode_info_syntax))         | `DC_PRED` luma blocks that pass the DIP size check      |

The sequence flags are written by `write_sequence_intra_group_tool_flags()`
(`avm_bitstream.c`) in the order of section 5.4.5. Wide-angle mapping and IBP
have no syntax.

## 5. Code provenance

| **SVT-AV2 file**                                                                                                                                                                       | **Origin**                                                                                                                                                                                                                             |
| -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Source/Lib/Codec/recon_intra.c`, `recon_intra.h`                                                                                                                                      | Ported from libavm `av2/common/reconintra.c` / `reconintra.h` (prediction, mode lists, wide-angle mapping, MRLS, IBP, edge filter, DIP glue). The 8-bit `_lbd` variants and `av2_predict_intra_block_facade*()` are SVT-AV2 additions. |
| `Source/Lib/Codec/avm_compat/av2/common/intra_dip.c`, `intra_dip.h`, `intra_matrix.c`, `intra_matrix.h`                                                                                | libavm `av2/common/intra_dip.*` and `intra_matrix.*`                                                                                                                                                                                   |
| `Source/Lib/Codec/avm_compat/avm_dsp/intrapred.c`, `intrapred.h`, `intrapred_common.h`                                                                                                 | libavm `avm_dsp/intrapred.*` (DC, smooth, Paeth and IBP DC predictors)                                                                                                                                                                 |
| `Source/Lib/ASM_AVX2/avm_highbd_intrapred_avx2.c`                                                                                                                                      | Ported from libavm `avm_dsp/x86/intrapred_avx2.c`                                                                                                                                                                                      |
| `Source/Lib/ASM_AVX2/avm_intra_matrix_avx2.c`                                                                                                                                          | libavm `av2/common/x86/intra_matrix_avx2.c`, rewritten for speed by SVT-AV2 (same output)                                                                                                                                              |
| `Source/Lib/ASM_AVX512/avm_intra_matrix_avx512.c`                                                                                                                                      | SVT-AV2 original (AVX-512 DIP matrix multiplication)                                                                                                                                                                                   |
| `Source/Lib/ASM_AVX2/avm_intrapred_avx2.c`                                                                                                                                             | SVT-AV2 original (8-bit smooth / DC / IDIF kernels)                                                                                                                                                                                    |
| `Source/Lib/Codec/entropy_coding.c` (`write_intra_luma_mode()`, `write_intra_uv_mode()`, `write_mrl_index()`, `write_intra_dip_mode_info()`)                                           | SVT-AV1 file; these writers are ported from libavm `av2/encoder/bitstream.c`                                                                                                                                                           |
| `Source/Lib/Codec/avm_bitstream.c` (`write_sequence_intra_group_tool_flags()`)                                                                                                         | Ported from libavm `av2/encoder/bitstream.c`                                                                                                                                                                                           |
| `Source/Lib/Codec/rd_cost.c` (`intra_y_mode_rate()`, `intra_uv_mode_rate()`, `get_dip_mode_cost()`)                                                                                    | SVT-AV1 file; the AV2 rate functions are SVT-AV2 code written after the libavm mode cost tables (`av2/encoder/rd.c`, ported in `avm_compat/av2/encoder/rd.c`)                                                                          |
| `Source/Lib/Codec/mode_decision.c` (`inject_intra_candidates()`, `svt_av2_inject_mrl_candidates()`), `product_coding_loop.c` (MDS0 iterations, MRLS pruning), `enc_intra_prediction.c` | SVT-AV1 MD framework; the AV2 candidate injection and pruning are SVT-AV2 original                                                                                                                                                     |
| `Source/Lib/Codec/enc_mode_config.c` (`IntraCtrls`, `MrlCtrls`, `DipCtrls` levels)                                                                                                     | SVT-AV1 framework; `IntraCtrls` and the angle delta pruning come from SVT-AV1 (applied to the AV2 mode list), `MrlCtrls` and `DipCtrls` are SVT-AV2 original                                                                           |

## Notes

- At MR to M5 (all intra: M1 to M5), the chroma intra mode is not searched
  in the shared tree: it follows the luma mode, and only CfL/MHCCP are tested
  against it.
- Lossless DPCM intra modes (`use_dpcm_y`, `use_dpcm_uv`) are not searched.

## References

- [AV2 specification v1.0.0][spec]
- libavm (AV2 reference software): https://github.com/AOMediaCodec/avm,
  tag v1.0.0

[spec]: https://av2.aomedia.org/v1.0.0/index.html
