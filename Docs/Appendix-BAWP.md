[Top level](../README.md)

# Block Adaptive Weighted Prediction (BAWP)

## 1. Description of the algorithm

Block adaptive weighted prediction (BAWP) compensates local illumination
changes in single-reference inter blocks. The inter prediction P of the block
is replaced by

`P' = Clip1((P * alpha + beta) >> 8)`

The parameters `alpha` and `beta` are derived at the decoder from a template:

- the reconstructed row above and the reconstructed column to the left of the
  current block;
- the same row and column next to the reference block, at the full-pel
  position of the block MV.

Section 7.13.3.25,
[Block adaptive weighted prediction process](https://av2.aomedia.org/v1.0.0/index.html#block_adaptive_weighted_prediction_process),
specifies the derivation:

- **Template.** Up to 16 samples above and 16 to the left are used for luma,
  and up to 8 for chroma, depending on the block size and on which neighbors
  are available.
- **Implicit BAWP** (`explicit_bawp` = 0). `alpha` is the least-squares slope
  between the reference template and the reconstructed template. It is
  computed with a division approximation (`resolve_division()`), in 1/256
  units. `beta` is the matching offset.
- **Explicit BAWP** (`explicit_bawp` = 1, `NEARMV` and `NEWMV` only).
  `alpha` = 256 + 16 * scale. The magnitude of `scale` depends on the mode:
  1 for `NEARMV`, 2 for `NEWMV` with AMVD, 3 otherwise. It is increased by 1
  when the reference is more than 4 frames away. `explicit_bawp_scale` gives
  the sign. `beta` is still derived from the template.
- **Chroma BAWP** (`use_bawp_chroma` = 1). The chroma planes use the luma
  `alpha` and their own `beta` from the chroma template. When
  `use_bawp_chroma` = 0, chroma is not adapted.

BAWP is allowed when all of the following hold:

- `allow_bawp` = 1 in the frame header.
- The block is a single-reference translational block in mode `NEARMV` or
  `NEWMV`. It is not `GLOBALMV`, warped or TIP.
- The block is at least 8x8 and its reference is not scaled.
- The frame is not an S-frame.

A BAWP block cannot be inter-intra or use another motion mode. The same
process with the current frame as reference is used by IntraBC morphological
prediction (`morph_pred`), enabled per frame with `enable_intra_bawp`. That
tool is not covered here.

## 2. Implementation of the algorithm

### Mode decision

BAWP is evaluated as separate MD candidates. For each eligible base
candidate, `av2_inject_bawp_candidates()` (`mode_decision.c`) adds the
following copies with `bawp_flag[0]` set:

| **`bawp_flag[0]`** | **Meaning**                                                | **Injected for**         |
| ------------------ | ---------------------------------------------------------- | ------------------------ |
| 1                  | Implicit BAWP                                              | Every eligible candidate |
| 2                  | Explicit BAWP, `explicit_bawp_scale` = 0 (alpha below 256) | `NEARMV`, `NEWMV`        |
| 3                  | Explicit BAWP, `explicit_bawp_scale` = 1 (alpha above 256) | `NEARMV`, `NEWMV`        |

Eligibility is checked with `av2_allow_bawp()` and
`av2_allow_explicit_bawp()`. The base candidates are:

- single-reference `NEARMV` (`av2_inject_near_candidates()`);
- ME `NEWMV` (`av2_inject_new_candidates()`);
- AMVD `NEWMV` (`av2_inject_amvd_candidates()`);
- unipred 3x3 refinement and PME candidates;
- flexible MV precision variants (`av2_inject_flex_mv_candidates()`).

In `av2_inject_new_candidates()`, the BAWP copies of an ME `NEWMV` are
injected even when the plain candidate is a duplicate of an earlier one, as
long as its MVD is nonzero and the same `NEWMV` is not already in the list.

The BAWP candidates go through the regular MD stages. Their prediction is
built by the AVM prediction code (`av2_build_one_bawp_inter_predictor()` and
`derive_bawp_parameters()` in `avm_compat/av2/common/reconinter.c`), called
from `svt_aom_inter_pu_prediction_av2()` (`enc_inter_prediction.c`). The
template needs the reconstructed neighbors of the block, which in MD live in
the neighbor arrays. `stage_bawp_window()` (`stage_bawp_window_lbd()` for
8-bit encodes) copies the top row and left column from the MD neighbor
arrays into a window around the prediction buffer, so the AVM code finds
them at the usual offsets. The BAWP flag rates (`use_bawp`, `explicit_bawp`,
`explicit_bawp_scale`, `use_bawp_chroma`) are added in `rd_cost.c`.

### Chroma BAWP search

Chroma BAWP (`bawp_flag[1]`) is decided in the full loop
(`av2_full_loop_core()`, `tx_loop.c`) for a luma-BAWP candidate when
`bawp_ctrls.uv_search` is set and the block has chroma.
`search_bawp_chroma()` works as follows:

1. Code the chroma with `use_bawp_chroma` = 0 and compute the full block RD
   cost: luma rate and distortion, chroma coefficients, mode rate, and the
   skip/no-skip choice.
2. Predict chroma again with `use_bawp_chroma` = 1 (`uv_inter_comp_only`).
3. Code the chroma again and compute the cost.
4. Keep the cheaper option. If chroma BAWP loses, the chroma prediction is
   restored.

### GOP-level pruning

With `pcs->prune_bawp_by_gop_usage` set, BAWP is turned off for whole frames
of the higher temporal layers when the lower layers of the same GOP rarely
use it:

1. During the encode pass (`coding_loop.c`), each frame on temporal layer 0
   or 1 accumulates the area of BAWP-eligible inter blocks and the area of
   blocks that use BAWP.
2. In `rest_process.c`, the ratio used/eligible is stored for the layer in
   `bawp_gop_usage[layer]` and copied to the reference object with the GOP id
   (`bawp_gop_id`, the picture number of the base-layer frame).
3. For a frame on temporal layer 2 or above, `should_prune_bawp_by_gop_usage()`
   (`md_config_process.c`) takes the usage of layers 0 and 1 from a reference
   of the same GOP. If both are known and
   `bawp_gop_usage[0] + bawp_gop_usage[1] <= 1.0`, the frame gets
   `allow_bawp` = 0.

<!-- REVIEW: the usages are fractions in [0, 1], so a threshold of 1.0 on their sum prunes BAWP unless the two lower layers use it on more than half of the eligible area on average. Is the 1.0 threshold intended, or was it meant as 1% (0.01)? The code cites avm should_prune_bawp_by_gop_usage(), which is not in v1.0.0. -->

### Control tokens/flags

BAWP has no command line token.

##### Table 1. Control flags for BAWP.

| **Flag**                              | **Level** | **Values** | **Description**                                              | **Where set**                                                                             |
| ------------------------------------- | --------- | ---------- | ------------------------------------------------------------ | ----------------------------------------------------------------------------------------- |
| `enable_bawp` (sequence)              | Sequence  | 0, 1       | 1 when the SC level is nonzero (`--scm 0`: natural level).   | `av2_fill_sequence_header_defaults()`                                                     |
| `features.enable_bawp` (`allow_bawp`) | Frame     | 0, 1       | Sequence flag, cleared at BAWP level 0 and by GOP pruning.   | `av2_fill_common_from_svt2()`, `md_config_process.c`                                      |
| `pcs->bawp_level`                     | Picture   | 0-2        | BAWP level.                                                  | `svt_aom_sig_deriv_mode_decision_config_default()` via `svt_aom_get_bawp_level_default()` |
| `pcs->prune_bawp_by_gop_usage`        | Picture   | 0, 1       | GOP-level pruning.                                           | `set_bawp_pic_controls()`                                                                 |
| `bawp_ctrls.enabled`                  | MD        | 0, 1       | Inject BAWP candidates. Off in `PD_PASS_0`.                  | `set_bawp_controls()`                                                                     |
| `bawp_ctrls.uv_search`                | MD        | 0, 1       | Search `use_bawp_chroma`.                                    | `set_bawp_controls()`                                                                     |
| `bawp_flag[0]`, `bawp_flag[1]`        | Block     | 0-3, 0-1   | Luma BAWP type and chroma BAWP.                              | MD                                                                                        |

## 3. Optimization of the algorithm

##### Table 2. BAWP levels.

| **Level** | **enabled** | **uv_search** | **prune_bawp_by_gop_usage** |
| --------- | ----------- | ------------- | --------------------------- |
| 0         | 0           | 0             | 0                           |
| 1         | 1           | 1             | 0                           |
| 2         | 1           | 1             | 1                           |

##### Table 3. BAWP level per supported preset (random access).

| **Preset**         | **BAWP level** | **Sequence `enable_bawp`** |
| ------------------ | -------------- | -------------------------- |
| MRS                | 1              | 1                          |
| MR, M0, M1, M2, M3 | 2              | 1                          |
| M4, M5             | 0 (SC: 2)      | 1 (0 with `--scm 0`)       |

"SC" is the level of screen content pictures (`sc_class1`). The sequence
flag uses the screen content level unless `--scm 0`
(`av2_fill_sequence_header_defaults()`), and a picture at level 0 (natural
content at M4 and M5) gets `allow_bawp` = 0 (`md_config_process.c`).

The level does not depend on the bit depth, the resolution or the chroma
format: 4:2:2 and 4:4:4 use the same levels as 4:2:0. 8-bit encodes
predict BAWP candidates at 8 bits (`stage_bawp_window_lbd()` and the
`_lbd()` AVM prediction functions). Low delay uses the same level.
All intra uses level 0. RTC uses level 0 (`svt_aom_get_bawp_level_rtc()`).

## 4. Signaling

- **Sequence header** (5.4.6,
  [Sequence inter config syntax](https://av2.aomedia.org/v1.0.0/index.html#sequence_inter_config_syntax)):
  `enable_bawp`, written by `avm_bitstream.c`. It is 1 at MRS to M5 (0 at
  M4 and M5 with `--scm 0`).
- **Frame header** (5.18.2,
  [Frame header info syntax](https://av2.aomedia.org/v1.0.0/index.html#frame_header_info_syntax)):
  `allow_bawp` on inter frames when `enable_bawp` = 1. SVT-AV2 writes 0 on
  frames at BAWP level 0 (natural content at M4 and M5) and on frames
  pruned at the GOP level, and 1 otherwise.
- **Block level** (5.20.7.6,
  [Inter block mode info syntax](https://av2.aomedia.org/v1.0.0/index.html#inter_block_mode_info_syntax)),
  written by `entropy_coding.c`, after the mode and `use_amvd`:
  - `use_bawp` (`bawp_flag[0]` > 0);
  - for `NEARMV` and `NEWMV`, `explicit_bawp` (`bawp_flag[0]` > 1). Its
    context is the mode: `NEARMV`, `NEWMV` with AMVD, or other `NEWMV`;
  - when explicit, `explicit_bawp_scale` (`bawp_flag[0]` - 2);
  - `use_bawp_chroma` (`bawp_flag[1]`) when BAWP is used and the block has
    chroma.

## 5. Code provenance

##### Table 4. Code provenance.

| **SVT-AV2 file / function**                                                                                                                                                                          | **Origin**                                                             | **Notes**                                                                                                                              |
| ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/reconinter.c` (`derive_bawp_parameters()`, `av2_build_one_bawp_inter_predictor()`, `av2_make_bawp_block()`), `reconinter.h` (`av2_allow_bawp()`, `av2_allow_explicit_bawp()`) | libavm `av2/common/reconinter.c`, `reconinter.h`                       | Ported. The `_lbd()` 8-bit versions are SVT-AV2. The scaled-reference check in `av2_allow_bawp()` is commented out (TODO in the code). |
| `entropy_coding.c` (BAWP symbols), `rd_cost.c` (BAWP rates), `avm_bitstream.c` (`enable_bawp`, `allow_bawp`)                                                                                         | libavm `av2/encoder/bitstream.c`                                       | Ported.                                                                                                                                |
| `mode_decision.c: av2_inject_bawp_candidates()`                                                                                                                                                      | SVT-AV2                                                                |                                                                                                                                        |
| `enc_inter_prediction.c: stage_bawp_window()`, `stage_bawp_window_lbd()`                                                                                                                             | SVT-AV2                                                                | Template staging from the MD neighbor arrays.                                                                                          |
| `tx_loop.c: search_bawp_chroma()`, `bawp_uv_block_rd()`                                                                                                                                              | SVT-AV2                                                                | Chroma BAWP decision.                                                                                                                  |
| `md_config_process.c: should_prune_bawp_by_gop_usage()`, usage accounting in `coding_loop.c` and `rest_process.c`                                                                                    | SVT-AV2, after an AVM speed feature (see the REVIEW note in section 2) | GOP state carried in the reference objects.                                                                                            |
| `enc_mode_config.c: svt_aom_get_bawp_level_*()`, `set_bawp_controls()`, `set_bawp_pic_controls()`                                                                                                    | SVT-AV2                                                                |                                                                                                                                        |

## Notes

- `bawp_ctrls` levels 1 and 2 are identical. The levels differ only in the
  GOP-level pruning.

## References

[1] AV2 Bitstream and Decoding Process Specification v1.0.0,
<https://av2.aomedia.org/v1.0.0/index.html>.

[2] libavm (AV2 reference software), <https://github.com/AOMediaCodec/avm>,
tag v1.0.0.
