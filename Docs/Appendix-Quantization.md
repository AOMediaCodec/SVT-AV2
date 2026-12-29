[Top level](../README.md)

# Quantization

## 1. Description of the algorithm

### Q-index and quantizer step

The frame header codes `base_q_idx` with 8 bits for 8-bit video and 9 bits for
10-bit video ([quantization params](https://av2.aomedia.org/v1.0.0/index.html#quantization_params_syntax)).
`MaxQ` is `MAXQ_8_BITS` (255) at 8 bits and `MAXQ_10_BITS` (255 + 2 x 24 = 303)
at 10 bits. The quantizer step is derived from the q-index by `get_q()`
([dequantization functions](https://av2.aomedia.org/v1.0.0/index.html#dequantization_functions)):
a 25-entry table `Ac_Qlookup` for q-index 0 to 24, then the step doubles every
24 q-index values. The same table is used for DC and AC; they differ only by
their delta. q-index 0 with no positive delta is lossless.

The dequantized coefficient is `level * step` scaled down by `dqDenom`, which
grows with the transform area and gains one extra bit for TCQ blocks
([dequantization process](https://av2.aomedia.org/v1.0.0/index.html#dequant_process)).

### DC, AC and chroma deltas

The sequence header ([sequence transform quant entropy config](https://av2.aomedia.org/v1.0.0/index.html#sequence_transform_quant_entropy_config_syntax))
codes `equal_ac_dc_q`, base deltas (`base_y_dc_delta_q`, `base_uv_dc_delta_q`,
`base_uv_ac_delta_q`), `separate_uv_delta_q`, and the `*_delta_q_enabled` flags
that allow frame-level deltas (`DeltaQYDc`, `DeltaQUDc`, `DeltaQUAc`,
`DeltaQVDc`, `DeltaQVAc`, coded with
[read_delta_q()](https://av2.aomedia.org/v1.0.0/index.html#delta_quantizer_syntax)).
The effective step of each plane and coefficient position is
`get_q(qindex, frame delta + base delta)`.

### Superblock delta q-index

When `base_q_idx` > 0, `delta_q_present` enables a per-superblock q-index delta
and `delta_q_res` (0 to 3) its left shift
([delta_q_params()](https://av2.aomedia.org/v1.0.0/index.html#quantizer_index_delta_parameters_syntax)).
At the start of a superblock (unless it is one skipped block of SB size),
[read_delta_qindex()](https://av2.aomedia.org/v1.0.0/index.html#quantizer_index_delta_syntax)
codes `delta_q_abs` (with `delta_q_rem_bits` and `delta_q_abs_bits` for large
values) and `delta_q_sign_bit`, and
`CurrentQIndex = Clip3(1, MaxQ, CurrentQIndex + (delta << delta_q_res))`.

### Trellis coded quantization (TCQ)

TCQ ([tcq](https://av2.aomedia.org/v1.0.0/index.html#tcq)) uses two scalar
quantizers, Q0 and Q1, and an 8-state machine. The state before each
coefficient selects the quantizer and the parity of the coefficient level
selects the next state (`Tcq_Next_State`), so the dequantized value of a level
depends on the levels coded before it. The state also selects the context set
of the coefficient base level
([coefficients syntax](https://av2.aomedia.org/v1.0.0/index.html#coefficients_syntax)).
TCQ applies to luma blocks that are not lossless, use a 2D transform class and
do not use FSC. `enable_tcq` turns it on for the sequence; with
`choose_tcq_per_frame` = 0, `allow_tcq` equals `enable_tcq` for every frame
([frame header info](https://av2.aomedia.org/v1.0.0/index.html#frame_header_info_syntax)).

### Parity hiding

With `allow_parity_hiding`, the parity of the coefficient at scan position 0 of
a luma block (not IDTX, not lossless) is not coded when at least `PHTHRESH`
(4) other coefficients are nonzero: it is inferred from the parity of the sum
of the other levels. Parity hiding and TCQ are mutually exclusive:
`enable_parity_hiding` is inferred to be 0 when `enable_tcq` = 1 and
`choose_tcq_per_frame` = 0, and `allow_parity_hiding` is 0 when `allow_tcq` is 1.

### Quantization matrices

With `using_qmatrix`, per-coefficient weights selected by the `qm_y`, `qm_u`
and `qm_v` levels scale the dequantizer ([setup_qm_params()](https://av2.aomedia.org/v1.0.0/index.html#setup_qm_params_syntax),
[quantizer matrix tables](https://av2.aomedia.org/v1.0.0/index.html#quantizer_matrix_tables)).

## 2. Implementation of the algorithm

### Q-index range

`--qp` (also `-q`, `--crf`, `--cqp`) takes a q-index in [0, 255] for 8-bit
input and [-48, 255] for 10-bit input. The library adds
`svt_av2_get_qindex_bit_depth_offset()` (`utility.h`; 0 at 8 bits, 48 at
10 bits) and stores the internal q-index, so internal values are [0, 255] at
8 bits and [0, 303] at 10 bits (`Source/Lib/Globals/enc_handle.c`,
`enc_settings.c`). The minimum internal q-index is 1: lossless coding is not
supported. The default is 140 (188 internal at 10 bits). Q-index thresholds in
the encoder are given on the 8-bit scale and offset by 48 at 10 bits.

### Quantizer tables

`av2_init_quantizer()` (`avm_compat/av2/encoder/av2_quantize.c`) is called once,
for picture 0 (`initial_rc_process.c`). `av2_build_quantizer()` fills the
quantizer, rounding, zero-bin and dequantizer tables for every q-index with
the frame deltas of `cm->quant_params`, which are 0. For each block, MD calls
`av2_frame_init_quantizer()` (`adaptive_mv_pred.c`), and
`av2_init_plane_quantizers()` selects the q-index: `base_qindex` +
`x->delta_qindex` when `delta_q_present_flag` is set, else `base_qindex`,
clipped to the bit-depth range.

### Quantization and RDOQ in mode decision

All quantization runs in mode decision, inside the transform search
([Appendix-TX-Search.md](Appendix-TX-Search.md)). The EncDec encode pass is
bypassed, so the MDS3 result is final.

1. `av2_xform_quant()` / `av2_quant()` (`avm_compat/av2/encoder/encodemb.c`)
   quantize with the FP quantizer (round to nearest) when RDOQ follows, or with
   the dead-zone B quantizer otherwise (`USE_B_QUANT_NO_TRELLIS` = 1).
2. `av2_optimize_b()` (`encodemb.c`) runs RDOQ when the MD stage enables it:
   - blocks with `eob` = 0 or lossless only get the skip rate;
   - blocks where `tcq_enable()` is true (luma, 2D transform class, TCQ on in the
     frame and in the MD stage) use the TCQ trellis `av2_trellis_quant()`
     (`avm_compat/av2/encoder/trellis_quant.c`): starting at the EOB, it keeps
     the best RD path into each of the 8 states, tests a new EOB at each
     position, and backtracks from the best final state;
   - other blocks (chroma, 1D and identity transforms) use the RDOQ
     `av2_optimize_txb_new()` (`avm_compat/av2/encoder/encodetxb.c`);
   - FSC blocks use `av2_optimize_fsc()` ([Appendix-Forward-Skip-Coding.md](Appendix-Forward-Skip-Coding.md)).
3. The coefficient rate comes from `av2_cost_coeffs_txb()` (`encodetxb.c`,
   `USE_AV2_COEFF_COST` = 1).

RDOQ and TCQ run only in MDS3 (`md_stage_3()` in `product_coding_loop.c`):
`mds_do_rdoq` follows `rdoq_ctrls.enabled` (off for lossless segments), and
`mds_do_tcq = mds_do_rdoq && tcq_ctrls.enabled`. MDS1, MDS2 and PD_PASS_0 use
plain quantization. In `av2_encode_intra_planes()` (`tx_loop.c`), the U levels
are copied to `xd->tmp_sign` before the V RDOQ so that the V DC sign cost uses
the cross-component context.

**TCQ dead zone.** When `tcq_ctrls.dead_zoning_q_th` is not 0 and the frame
q-index is below it, the quantizer before the trellis raises its dead-zone
threshold to 10/9 of the step (`use_tcq_deadzone_boost` in
`highbd_quantize_fp_helper_c()`, `av2_quantize.c`, and the SIMD quantizers).

**Parity hiding.** `USE_AV2_PH` = 1 compiles the parity hiding path
(`parity_hiding_trellis_off()`, parity hiding inside `av2_optimize_txb_new()`),
and parity hiding and `TCQ_8ST` are mutually exclusive. SVT-AV2 enables TCQ
(`TCQ_8ST`) at every preset of random access and low delay, and in all intra
up to M7: there `enable_parity_hiding` and `allow_parity_hiding` are 0. All
intra at M8 and M9 disables TCQ (`TCQ_DISABLE`) and signals
`enable_parity_hiding` and `allow_parity_hiding` 1, so the encoder hides the
parity of the coefficients: in the trellis on pictures with RDOQ, with
`parity_hiding_trellis_off()` on the others.

The SVT-AV1 quantization and RDOQ path (`svt_aom_quantize_inv_quantize()`,
`full_loop.c`) and the AV1 quantization matrices of the picture control set
were removed with the old independent chroma search. `rdoq_ctrls` only has the
`enabled` field.

The TCQ trellis kernels are dispatched through RTCD (`aom_dsp_rtcd.c`): C,
AVX2 (`ASM_AVX2/trellis_quant_avx2.c`) and NEON
(`ASM_NEON/trellis_quant_neon.c`).

### Superblock delta q-index

`svt_av2_rc_init_sb_qindex()` (`rc_aq.c`, called from `rc_process.c`, and the
same steps in the recode path of `enc_dec_process.c`) sets every SB q-index to
`base_q_idx`, then:

- **Variance boost** (`--enable-variance-boost`): `svt_av2_variance_adjust_qp()`
  lowers the q-index of low-variance SBs and sets `delta_q_present_flag` (see
  [Appendix-Variance-Boost.md](Appendix-Variance-Boost.md)).
- **TPL** (`--aq-mode 2`, the default with CRF): `svt_aom_sb_qp_derivation_tpl_la()`
  scales the quantizer of each SB by `1 / sqrt(tpl_beta)`
  (`svt_av2_get_deltaq_offset()`), clips the offset to ±35 (±16 in screen
  content pictures) and the q-index to
  [1, MAXQ], and updates the SB lambda scaling (`sb_setup_lambda()`).
  `delta_q_present_flag` is set only when `r0_delta_qp_quant` is set (the base
  layer with 5 or 6 temporal layers, I-slices with 4 or fewer). On the other
  frames with `r0_delta_qp_md`, the SB q-index only changes the MD lambda.
- When `delta_q_res` is not 1, `svt_av2_normalize_sb_delta_q()` moves each SB
  q-index to `base_q_idx` plus a multiple of `delta_q_res`.

`delta_q_res` is 1 (coded as 0) unless variance boost is on, in which case
`get_delta_q_res()` (`resource_coordination_process.c`) uses 8, 4, 2 or 1 from
the sequence q-index. In MD, `svt_aom_mode_decision_configure_sb()`
(`md_process.c`) uses the SB q-index for the lambda when `delta_q_present_flag`
or `r0_delta_qp_md` is set. `write_delta_qindex()` (`entropy_coding.c`) codes the
delta.

### DC, AC and chroma deltas in SVT-AV2

`av2_fill_sequence_header_defaults()` (`resource_coordination_process.c`) sets
`equal_ac_dc_q` = 1 and leaves `separate_uv_delta_q`, the base deltas and the
`*_delta_q_enabled` flags at 0, so no frame-level delta is coded and every plane
and position uses `base_q_idx` (plus the SB delta). The options
`--luma-y-dc-qindex-offset`, `--chroma-u-dc-qindex-offset`,
`--chroma-u-ac-qindex-offset`, `--chroma-v-dc-qindex-offset`,
`--chroma-v-ac-qindex-offset`, `--key-frame-chroma-qindex-offset` and
`--chroma-qindex-offsets` (and the TUNE_IQ chroma boost) are written to the
SVT frame header structure (`frm_hdr.quantization_params`) only; neither the
AV2 quantizer nor the bitstream reads them. Non-zero values are therefore
rejected as not supported yet (`svt_av2_verify_settings()`).

### Quantization matrices in SVT-AV2

`--enable-qm` sets `frm_hdr.quantization_params.using_qmatrix`, and
`md_config_process.c` derives QM levels into the same structure, but the AV2
`cm->quant_params.using_qmatrix` is never set. The frame header is written with
`using_qmatrix` = 0, `av2_use_qmatrix()` returns false, and the QM setup in
`av2_init_plane_quantizers()` is commented out. Quantization matrices are not
used, including with `--tune` IQ and MS-SSIM, which force `--enable-qm 1`.
`--enable-qm 1` given by the user is rejected as not supported yet.

### Q-index per frame

The frame `base_q_idx` is set by rate control (see
[Appendix-Rate-Control.md](Appendix-Rate-Control.md)). For CRF/CQP,
`svt_av2_rc_calc_qindex_crf_cqp()` (`rc_crf_cqp.c`) uses TPL-based
`crf_qindex_calc()` when TPL is on, and the libavm q-index hierarchy
(`set_avm_q_qps_rc_defaults()`, `rc_pick_q_and_bounds()`, `AVM_Q_QPS_CORE` = 1)
otherwise; `--use-fixed-qindex-offsets` with `--qindex-offsets` and
`--key-frame-qindex-offset` set fixed per-layer offsets.

### Control tokens/flags

##### Table 1. Control tokens and flags.

| **Token / flag**                  | **Level (Sequence/Picture/Block)** | **Description**                                                                                 |
| --------------------------------- | ---------------------------------- | ----------------------------------------------------------------------------------------------- |
| --qp, --crf, --cqp                | Sequence                           | Q-index (see Q-index range).                                                                    |
| --min-qp, --max-qp                | Sequence                           | Q-index bounds (VBR).                                                                           |
| --aq-mode                         | Sequence                           | 0: off, 2: TPL-based SB delta q (1 is rejected).                                                |
| --enable-variance-boost           | Sequence                           | Variance-based SB delta q; forces 64x64 superblocks.                                            |
| --enable-qm, QM levels            | Sequence                           | `--enable-qm 1` is rejected (not supported yet); the QM levels are validated (0-15) but unused. |
| DC/chroma q-index offsets         | Sequence                           | No effect (see above).                                                                          |
| rdoq_level                        | Picture                            | `set_rdoq_controls()`: `enabled` (levels 0 and 1).                                              |
| tcq_level                         | Picture                            | `set_tcq_controls()`: `enabled`, `dead_zoning_q_th`.                                            |
| delta_q_present_flag, delta_q_res | Picture                            | SB delta q (`cm->delta_q_info`).                                                                |
| USE_AV2_RDOQ                      | Build                              | `svt_av2_debug_macros.h`, 1: RDOQ through `av2_optimize_b()` after `av2_xform_quant()`.         |
| USE_AV2_PH                        | Build                              | `svt_av2_debug_macros.h`, 1: compiles the parity hiding path (inactive with TCQ).               |
| USE_AV2_COEFF_COST                | Build                              | `svt_av2_debug_macros.h`, 1: libavm coefficient rate model in MD.                               |
| AVM_Q_QPS_CORE                    | Build                              | `svt_av2_debug_macros.h`, 1: libavm q-index hierarchy for CQP.                                  |

## 3. Optimization of the algorithm

Only presets MRVS (-3), MRS (-2), MR (-1) and M0 to M5 are supported; higher
presets are mapped to M5.

##### Table 2. RDOQ and TCQ levels.

| **Level**    | **Settings**                                                                 |
| ------------ | ---------------------------------------------------------------------------- |
| rdoq_level 0 | RDOQ off (PD_PASS_0).                                                        |
| rdoq_level 1 | RDOQ on.                                                                     |
| tcq_level 0  | TCQ off: in MD (PD_PASS_0), and on the whole picture at all intra M8 and M9. |
| tcq_level 1  | TCQ on, no dead-zone boost.                                                  |
| tcq_level 2  | TCQ on, dead-zone boost below q-index 185 (233 at 10 bits).                  |

##### Table 3. Levels per preset (random access and low delay).

| **Level**  | **MRS** | **MR**                     | **M0**                     | **M1**                     | **M2**                     | **M3**                     | **M4** | **M5** |
| ---------- | ------- | -------------------------- | -------------------------- | -------------------------- | -------------------------- | -------------------------- | ------ | ------ |
| rdoq_level | 1       | 1                          | 1                          | 1                          | 1                          | 1                          | 1      | 1      |
| tcq_level  | 1       | 1 (base layer), 2 (others) | 1 (base layer), 2 (others) | 1 (base layer), 2 (others) | 1 (base layer), 2 (others) | 1 (base layer), 2 (others) | 2      | 2      |

All intra (experimental) maps MRS and MR to M0 and runs presets M6 to M9
without mapping them to M5. It uses tcq_level 1 at M0, 2 at M1 to M7 and 0 at
M8 and M9, and rdoq_level 1 (at M8 and M9, 0 for pictures with a high
coefficient level). TCQ is enabled in the sequence header for every preset and
bit depth, except all intra at M8 and M9: TCQ only runs with RDOQ, which these
presets turn off on some pictures, and `TCQ_8ST` has no per-frame flag, so they
signal `TCQ_DISABLE` and use parity hiding instead.

## 4. Signaling

| **Syntax element**                                                | **Value written by SVT-AV2**                                                              |
| ----------------------------------------------------------------- | ----------------------------------------------------------------------------------------- |
| enable_tcq / choose_tcq_per_frame                                 | 1 / 0 (`TCQ_8ST`); all intra M8 and M9: 0 (`TCQ_DISABLE`), choose_tcq_per_frame not coded |
| enable_parity_hiding                                              | Not coded, inferred 0; all intra M8 and M9: 1                                             |
| separate_uv_delta_q                                               | 0                                                                                         |
| equal_ac_dc_q                                                     | 1 (no DC base deltas coded)                                                               |
| base_uv_ac_delta_q / uv_ac_delta_q_enabled                        | 0 / 0                                                                                     |
| base_q_idx                                                        | Frame q-index, f(8) at 8 bits, f(9) at 10 bits                                            |
| DeltaQ*                                                           | Not coded (the `*_delta_q_enabled` flags are 0)                                           |
| using_qmatrix                                                     | 0                                                                                         |
| delta_q_present, delta_q_res                                      | 1 with SB delta q (see above), `delta_q_res` = log2 of the resolution                     |
| allow_tcq / allow_parity_hiding                                   | Not coded, inferred 1 / 0; all intra M8 and M9: TCQ off / 1 (coded)                       |
| delta_q_abs, delta_q_rem_bits, delta_q_abs_bits, delta_q_sign_bit | Per SB when `delta_q_present` is 1 (`write_delta_qindex()`)                               |

The sequence elements are written by
`write_sequence_transform_quant_entropy_group_tool_flags()` and the frame
elements by `encode_quantization()`, `encode_qm_params()` and the delta q code in
`avm_bitstream.c`.

## 5. Code provenance

| **SVT-AV2 code**                                                                                                            | **Origin**                                                                                                                       |
| --------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/encoder/av2_quantize.c` (`av2_build_quantizer()`, `av2_init_plane_quantizers()`, quantizer facades)         | libavm `av2/encoder/av2_quantize.c`.                                                                                             |
| TCQ dead-zone boost (`use_tcq_deadzone_boost`)                                                                              | Ported from libavm after v1.0.0 (not in that tag). <!-- REVIEW: confirm the libavm source commit of the TCQ dead-zone boost. --> |
| `avm_compat/av2/encoder/trellis_quant.c` (`av2_trellis_quant()`)                                                            | libavm `av2/encoder/trellis_quant.c`.                                                                                            |
| `ASM_AVX2/trellis_quant_avx2.c`                                                                                             | libavm `av2/encoder/x86/trellis_quant_avx2.c`.                                                                                   |
| `ASM_NEON/trellis_quant_neon.c`                                                                                             | SVT-AV2 original.                                                                                                                |
| `av2_optimize_b()`, `av2_xform_quant()`, `av2_quant()`, `parity_hiding_trellis_off()` (`avm_compat/av2/encoder/encodemb.c`) | libavm `av2/encoder/encodemb.c` (AV2_COMP replaced by AV2_COMMON and the MD context).                                            |
| `av2_optimize_txb_new()`, `av2_cost_coeffs_txb()` (`avm_compat/av2/encoder/encodetxb.c`)                                    | libavm `av2/encoder/encodetxb.c`.                                                                                                |
| `avm_compat/av2/common/quant_common.c` (q lookup, `tcq_enable()`, TCQ state functions)                                      | libavm `av2/common/quant_common.c`.                                                                                              |
| SB delta q (`rc_aq.c`), CRF/CQP q-index (`rc_crf_cqp.c`)                                                                    | SVT-AV1, adapted to AV2 (AV2 quantizer tables; the `AVM_Q_QPS_CORE` path follows libavm `ratectrl.c`).                           |
| `encode_quantization()`, `encode_qm_params()` (`avm_bitstream.c`), `write_delta_qindex()` (`entropy_coding.c`)              | Ported from libavm `av2/encoder/bitstream.c`.                                                                                    |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream and Decoding Process Specification v1.0.0,
  https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software), v1.0.0,
  https://github.com/AOMediaCodec/avm
