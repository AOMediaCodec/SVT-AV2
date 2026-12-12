[Top level](../README.md)

# Chroma from Luma (CfL) and Multi-Hypothesis Cross-Component Prediction (MHCCP)

## 1. Description of the algorithm

All section numbers refer to the [AV2 specification v1.0.0][spec].

AV2 predicts chroma from the reconstructed luma of the same block in three
ways. They share the chroma mode `UV_CFL_PRED` and are selected by
`cfl_index`:

| **cfl_index**       | **Prediction**                                       |
| ------------------- | ---------------------------------------------------- |
| `CFL_EXPLICIT`      | CfL with signaled scaling factors (as in AV1)        |
| `CFL_DERIVED_ALPHA` | CfL with a scaling factor derived from the neighbors |
| `CFL_MULTI`         | MHCCP                                                |

### Luma downsampling

For 4:2:0, the co-located luma samples are downsampled with one of three
filters selected for the whole sequence by `cfl_ds_filter_index`
(`Cfl_Filters_420`,
[section 7.13.5](https://av2.aomedia.org/v1.0.0/index.html#predict_chroma_from_luma_process)):

| **cfl_ds_filter_index** | **Filter**                                                    |
| ----------------------- | ------------------------------------------------------------- |
| 0                       | 2x2 average of the co-located samples                         |
| 1                       | 6-tap [1 2 1; 1 2 1]                                          |
| 2                       | 5-tap cross centered on the co-located sample (1, 1, 4, 1, 1) |
| 3                       | Same as 0                                                     |

For 4:2:2, the luma is only downsampled horizontally, with the matching
horizontal filters selected by the same index: a 2-sample average (0), a
3-tap [1 2 1] (1), or the co-located sample (2)
(`cfl_adaptive_luma_subsampling_422_hbd_c()`). 4:4:4 does not downsample the
luma.

The specification also uses this index for the luma downsampling of the
loop restoration filtering process.

### CfL (explicit and derived scaling factor)

The decoder ([section 7.13.5](https://av2.aomedia.org/v1.0.0/index.html#predict_chroma_from_luma_process)):

1. Predicts the chroma block with `DC_PRED`.
2. Computes the downsampled luma `L` of the block and the average luma
   `lumaAvg` of the downsampled above and left luma neighbors (not of the
   block itself, unlike AV1).
3. Gets the scaling factor:
   - `CFL_EXPLICIT`: `CflAlphaU` / `CflAlphaV`, coded with
     `cfl_alpha_signs` and `cfl_alpha_u` / `cfl_alpha_v` (magnitudes 1 to 8,
     in steps of 1/8).
   - `CFL_DERIVED_ALPHA`: a least squares fit between up to
     `NUM_REF_SAM_CFL` = 8 downsampled luma neighbors and the co-located
     reconstructed chroma neighbors. No scaling factor is coded.
4. Adds `alpha * (L - lumaAvg)` to the DC prediction.

### MHCCP

MHCCP ([sections 7.13.6](https://av2.aomedia.org/v1.0.0/index.html#mhccp_process)
and [7.13.7](https://av2.aomedia.org/v1.0.0/index.html#derive_multi_param_process))
predicts each chroma sample with a 3-parameter model: a downsampled luma
sample, its square (scaled by the bit depth) and a constant. `cfl_mh_dir`
(0, 1 or 2) selects whether the first term is the co-located luma sample or
the one above or to the left of it. The decoder derives the parameters by
least squares on the reconstructed luma and chroma samples of a 2-sample band
above and to the left of the block. No parameter is coded.

### Allowed block sizes

- CfL (`cflAllowed`): `enable_cfl_intra` is 1 and the chroma block is at most
  64x64. In lossless, only 4x4 chroma blocks.
- MHCCP (`is_mhccp_allowed()`): `enable_mhccp` is 1 and the chroma block is
  at most 32x32 and larger than 4x4.
- Both depend on `CflAllowedInSdp` for chroma tree blocks in intra frames
  ([section 5.20.5.6](https://av2.aomedia.org/v1.0.0/index.html#read_intra_uv_mode_syntax)).

## 2. Implementation of the algorithm

### Where the search runs

CfL and MHCCP are evaluated against the chroma mode already chosen for an
intra candidate:

- **Shared tree** (inter frames, and intra frames without SDP): in MD stage 3
  (MDS3), `av2_encode_intra_planes()` (`tx_loop.c`) calls
  `av2_cfl_prediction()` after the luma of the candidate is coded. The conditions are: `cfl_ctrls`
  enabled, `enable_cfl_intra` or `enable_mhccp` set in the sequence header,
  the block has chroma, the block passes the complexity check below, and its
  largest dimension is at most `CFL_BUF_LINE` (128). The chroma mode it
  competes with is the best mode of the chroma intra mode search
  (`av2_search_uv_mode()`) when that search is on (MRS; all intra: M0),
  and the luma mode of the candidate otherwise (see the
  [intra prediction appendix](Appendix-Intra-Prediction.md#chroma-mode)).
- **SDP chroma tree** (intra frames with `enable_sdp` = 1):
  `svt_av2_sdp_chroma_search()` (`tx_loop.c`) first picks the best chroma mode
  of the mode list, then calls `av2_cfl_prediction()`. The co-located luma is
  the final luma tree reconstruction from the recon picture.

### Complexity check

When `cfl_ctrls.cplx_th` is nonzero, `chroma_complexity_check_pred()`
(`product_coding_loop.c`) computes the variance of the U and V source blocks
and the search runs only if one exceeds `cplx_th`. All supported presets use
`cplx_th` = 0 (no check).

### `av2_cfl_prediction()` (`tx_loop.c`)

1. **Stage the reference samples.** `av2_cfl_stage_neighbor_luma()` (or the
   8-bit `av2_cfl_stage_neighbor_luma_lbd()`) copies the luma neighbors from
   the recon picture and the luma reconstruction of the candidate into a
   scratch window. For MHCCP it also copies the above-right and below-left
   neighbors (up to twice the block size).
2. **Non-CfL cost.** The chroma of the current mode is coded with
   `uv_txfm_rd()` and its cost is the starting best cost.
3. **DC base and AC term.** The chroma `DC_PRED` prediction is built and
   cached (`av2_cfl_store_dc_pred()`). `av2_compute_cfl_ac_components()` then
   downsamples the luma (`cfl_store()` with the sequence
   `cfl_ds_filter_index`), fetches the luma neighbors
   (`cfl_implicit_fetch_neighbor_luma()`) and computes `lumaAvg` and the AC
   buffer once for both planes.
4. **Explicit scaling factors.** `av2_cfl_rd_pick_alpha()` searches the joint
   sign and the magnitudes with the transform RD of each plane
   (`cfl_predict_and_txfm_rd()` adds the cached DC and alpha times the cached
   AC, then runs `av2_txfm_rd_in_plane()`). It follows libavm's
   `cfl_rd_pick_alpha()`:
   - U with alpha 0, for the joint signs whose U sign is zero.
   - U with each nonzero magnitude, for each U sign. The magnitude loop stops
     early (after magnitude 2) when the cost stops improving.
   - V for each joint sign, with the best U magnitude of that sign. The joint
     sign with the lowest U + V cost (including the `is_cfl` flag rate) wins.

   The winner is then coded with both planes (`uv_txfm_rd()`) and replaces
   the non-CfL mode if its cost is lower or equal.
5. **Derived scaling factor.** The `CFL_DERIVED_ALPHA` prediction is built
   (`av2_compute_cfl_derived()`) and coded. It wins if its cost is lower than
   the best so far (or equal, when the best so far is the non-CfL mode).
6. **MHCCP.** If `mhccp_ctrls.enabled` and `is_mhccp_allowed()`, each of the
   3 directions is predicted (`av2_compute_cfl_mhccp()`) and coded, and each
   competes with the best so far in the same way.
7. **Commit.** The winning chroma mode and CfL parameters are written to the
   candidate, its CCTX type is set, the chroma prediction is rebuilt and
   the coefficients of the winner are restored (`cfl_win_restore()`) for the
   final chroma coding.

Every cost in steps 2 to 6 is the full chroma RD cost: coefficient rate and
distortion from `uv_txfm_rd()` (with CCTX when enabled) plus the chroma mode
rate from `intra_uv_mode_rate()` (`rd_cost.c`), which includes `is_cfl`,
`cfl_mhccp`, `cfl_index`, `cfl_mh_dir` and the alpha rates.

### Choice of `cfl_ds_filter_index`

`resource_coordination_process.c: av2_set_downsample_filter_options()` is a
port of the libavm function of the same name (`av2/encoder/encoder.c`). On
the source picture:

1. For each 16x16 luma block (2-sample margin from the picture edges), for
   each of the 3 filters and each chroma plane, the luma is downsampled and a
   scaling factor is derived from the co-located source chroma
   (`cfl_derive_block_implicit_scaling_factor()`).
2. The chroma is predicted as the average of the source chroma row above and
   column to the left plus alpha times the luma AC, and the SAD against the
   source chroma is accumulated.
3. The filter with the lowest total SAD is selected.

For 4:2:2, the luma of step 1 is downsampled with the horizontal filters
(`cfl_adaptive_luma_subsampling_422_hbd_c()`). 4:4:4 returns 0 without
analysis: its luma is not downsampled, but the index is still signaled.
10-bit sources are unpacked to 16 bits first. Pictures smaller than 20x20 and
pictures without chroma use filter 0.

Differences from libavm: libavm runs the analysis on every closed-loop key
frame. SVT-AV2 runs it once, on the first picture that reaches resource
coordination, and stores the result in `scs->cfl_ds_filter_index_auto`, so
every copy of the sequence header carries the same value.
`SELECT_CFL_DS_FILTER` (in the same file) forces filter 0, 1 or 2; the
default (3) is the automatic choice.

### Prediction and SIMD

- `avm_compat/av2/common/cfl.c` holds the CfL and MHCCP prediction: luma
  downsampling (`cfl_luma_subsampling_420_*`), neighbor fetch,
  `cfl_derive_implicit_scaling_factor()`, `av2_mhccp_derive_multi_param_hv_c()`,
  `mhccp_predict_hv_hbd_c()` and their 8-bit (`_lbd`) versions.
- `recon_intra.c` holds the MHCCP neighbor fetch
  (`mhccp_implicit_fetch_neighbor_luma()`,
  `av2_mhccp_implicit_fetch_neighbor_chroma_c()`) and calls the CfL path from
  `av2_predict_intra_block_facade()`.
- SIMD kernels are in `Source/Lib/ASM_AVX2/cfl_avx2.c` (CfL and MHCCP),
  `Source/Lib/ASM_SSSE3/cfl_ssse3.c` and `Source/Lib/ASM_NEON/cfl_neon.c`
  (high bit depth CfL downsampling and prediction).

### Control tokens/flags

There is no command line option for CfL or MHCCP.

##### Table 1. Control flags for CfL and MHCCP.

| **Signal**             | **Level / values** | **Description**                                                           | **Where set**                                                           |
| ---------------------- | ------------------ | ------------------------------------------------------------------------- | ----------------------------------------------------------------------- |
| `enable_cfl_intra`     | Sequence, 0/1      | 1 when `svt_aom_get_cfl_level_default()` is nonzero.                      | `resource_coordination_process.c: av2_fill_sequence_header_defaults()`  |
| `enable_mhccp`         | Sequence, 0/1      | 1 when `svt_aom_get_mhccp_level_default()` is nonzero (8-bit and 10-bit). | `av2_fill_sequence_header_defaults()`                                   |
| `cfl_ds_filter_index`  | Sequence, 0 to 2   | Luma downsampling filter, chosen once per sequence.                       | `av2_set_downsample_filter_options()`                                   |
| `SELECT_CFL_DS_FILTER` | Build, 0 to 3      | 0 to 2 force a filter, 3 (default) selects it automatically.              | `resource_coordination_process.c`                                       |
| `cfl_level`            | Picture, 0 to 5    | Sets `CflCtrls` (`enabled`, `cplx_th`).                                   | `enc_mode_config.c: svt_aom_get_cfl_level_default()`, `set_cfl_ctrls()` |
| `mhccp_level`          | Picture, 0/1       | Sets `MhccpCtrls.enabled`.                                                | `svt_aom_get_mhccp_level_default()`, `set_mhccp_ctrls()`                |

In PD pass 0 (the first partitioning pass), `cfl_level` and `mhccp_level` are
0 (`svt_aom_sig_deriv_enc_dec_default()`).

## 3. Optimization of the algorithm

##### Table 2. CfL levels (`set_cfl_ctrls()`).

| **cfl_level** | **enabled** | **cplx_th**             |
| ------------- | ----------- | ----------------------- |
| 0             | 0           | -                       |
| 1             | 1           | 0 (no complexity check) |
| 2             | 1           | 0                       |
| 3             | 1           | 5                       |
| 4             | 1           | 10                      |
| 5             | 1           | 55                      |

MHCCP has two levels: 0 (off) and 1 (all 3 directions evaluated).

##### Table 3. Levels per supported preset.

| **Signal**         | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ------------------ | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| `cfl_level`        | 1       | 1      | 1      | 1      | 1      | 1      | 1      | 1      |
| `mhccp_level`      | 1       | 1      | 1      | 1      | 1      | 1      | 0      | 0      |
| `enable_cfl_intra` | 1       | 1      | 1      | 1      | 1      | 1      | 1      | 1      |
| `enable_mhccp`     | 1       | 1      | 1      | 1      | 1      | 1      | 0      | 0      |

Random access, low delay and all intra (experimental) all use the default
level functions for CfL and MHCCP, for 8-bit and 10-bit input, and for 4:2:0,
4:2:2 and 4:4:4 input.

8-bit encodes run the search at 8 bits (`_lbd` staging and prediction, 8-bit
transform RD). 10-bit encodes run it on 16-bit samples.

## 4. Signaling

| **Syntax element**                              | **Level**                                                                                  | **Value written by SVT-AV2**                                 |
| ----------------------------------------------- | ------------------------------------------------------------------------------------------ | ------------------------------------------------------------ |
| `enable_cfl_intra`                              | Sequence ([5.4.5](https://av2.aomedia.org/v1.0.0/index.html#sequence_intra_config_syntax)) | 1 at MRS to M5                                               |
| `cfl_ds_filter_index`                           | Sequence (2 bits, not for monochrome)                                                      | Result of `av2_set_downsample_filter_options()`              |
| `enable_mhccp`                                  | Sequence                                                                                   | 1 at MRS to M3, 0 at M4 and M5                               |
| `is_cfl`                                        | Block ([5.20.5.6](https://av2.aomedia.org/v1.0.0/index.html#read_intra_uv_mode_syntax))    | When CfL or MHCCP is allowed for the block                   |
| `cfl_mhccp`                                     | Block ([5.20.7.32](https://av2.aomedia.org/v1.0.0/index.html#read_cfl_alphas_syntax))      | When both CfL and MHCCP are allowed                          |
| `cfl_index`                                     | Block                                                                                      | `CFL_EXPLICIT` or `CFL_DERIVED_ALPHA` when MHCCP is not used |
| `cfl_mh_dir`                                    | Block                                                                                      | MHCCP direction (0 to 2)                                     |
| `cfl_alpha_signs`, `cfl_alpha_u`, `cfl_alpha_v` | Block                                                                                      | Explicit CfL only                                            |

The block syntax is written by `write_intra_uv_mode()`,
`write_cfl_mhccp_switch()`, `write_cfl_index()`, `write_mh_dir()` and
`write_cfl_alphas()` (`entropy_coding.c`). The sequence flags are written by
`write_sequence_intra_group_tool_flags()` (`avm_bitstream.c`).

## 5. Code provenance

| **SVT-AV2 file / function**                                                                                                                     | **Origin**                                                                                                                                                                                       |
| ----------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `Source/Lib/Codec/avm_compat/av2/common/cfl.c`, `cfl.h`, `cfl_simd.h`                                                                           | Ported from libavm `av2/common/cfl.c`, `cfl.h`, `x86/cfl_simd.h`. The 8-bit (`_lbd`) functions and the neighbor staging changes are SVT-AV2 additions. Unused libavm code is kept commented out. |
| `Source/Lib/Codec/recon_intra.c` (`mhccp_implicit_fetch_neighbor_luma()`, `av2_mhccp_implicit_fetch_neighbor_*()`, CfL DC subsampled predictor) | Ported from libavm `av2/common/reconintra.c`; `_lbd` versions and the edge repetition in `mhccp_implicit_fetch_neighbor_luma*()` are SVT-AV2 additions                                           |
| `Source/Lib/ASM_AVX2/cfl_avx2.c`                                                                                                                | High bit depth CfL and MHCCP kernels ported from libavm `av2/common/x86/cfl_avx2.c`; the 8-bit kernels are SVT-AV2 additions                                                                     |
| `Source/Lib/Codec/tx_loop.c: av2_cfl_rd_pick_alpha()`                                                                                           | SVT-AV2 code that follows libavm `av2/encoder/intra_mode_search.c: cfl_rd_pick_alpha()` (same search order and early termination)                                                                |
| `Source/Lib/Codec/tx_loop.c: av2_cfl_prediction()`, `svt_av2_sdp_chroma_search()`                                                               | SVT-AV2 original. libavm evaluates CfL, derived CfL and the 3 MHCCP directions as extra entries of the chroma mode loop in `av2_rd_pick_intra_sbuv_mode()`.                                      |
| `Source/Lib/Codec/resource_coordination_process.c: av2_set_downsample_filter_options()` and helpers                                             | Ported from libavm `av2/encoder/encoder.c` (same names). Called once per sequence instead of per key frame.                                                                                      |
| `Source/Lib/Codec/rd_cost.c: intra_uv_mode_rate()`                                                                                              | SVT-AV2 code after libavm `get_uv_mode_cost()` and the CfL rate terms of `av2_rd_pick_intra_sbuv_mode()`                                                                                         |
| `Source/Lib/Codec/entropy_coding.c` CfL writers                                                                                                 | Ported from libavm `av2/encoder/bitstream.c`                                                                                                                                                     |
| `Source/Lib/Codec/enc_mode_config.c` (`set_cfl_ctrls()`, `set_mhccp_ctrls()`)                                                                   | `CflCtrls` comes from SVT-AV1; `MhccpCtrls` is SVT-AV2 original                                                                                                                                  |

## Notes

- For a block that crosses the picture (tile) edge, the luma rows and columns
  past the edge are not fetched, but the MHCCP prediction covers the whole
  transform block. `mhccp_implicit_fetch_neighbor_luma()` and its `_lbd`
  version repeat the last fetched row and column there, so the prediction of
  those invisible samples, and with it the encoder decisions, do not depend
  on stale buffer contents. Without it, encodes were not reproducible from
  run to run.
- In the shared tree, CfL and MHCCP compete with the best mode of the chroma
  intra mode search at MRS (all intra: M0). At the other presets they
  only compete with the chroma mode equal to the luma mode (see the
  [intra prediction appendix](Appendix-Intra-Prediction.md)).
- The CfL alphas of each block are reset when the block is initialized
  (`svt_aom_init_xd()` in `adaptive_mv_pred.c`): the CDF update reads them
  for every CfL block, including the derived-alpha and MHCCP blocks that do
  not set them, and without the reset they held the values left by the
  previous picture, which broke run-to-run reproducibility.
- `cfl_ds_filter_index` is chosen from the first picture only. A scene change
  does not trigger a new choice.

## References

- [AV2 specification v1.0.0][spec]
- libavm (AV2 reference software): https://github.com/AOMediaCodec/avm,
  tag v1.0.0
- L. N. Trudeau, N. E. Egge and D. Barr, "Predicting Chroma from Luma in
  AV1", Data Compression Conference, 2017.

[spec]: https://av2.aomedia.org/v1.0.0/index.html
