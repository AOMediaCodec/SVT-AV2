[Top level](../README.md)

# Forward Skip Coding

## 1. Description of the algorithm

Forward skip coding (FSC) is an AV2 intra coding tool for residuals that are
better coded in the pixel domain than in the transform domain. An intra block
coded with FSC uses the identity transform (IDTX) for luma and codes its
residual with a dedicated FSC coefficient coder instead of the regular one.

FSC has three parts:

- An intra block-level flag, `fsc_mode`. When it is set, the luma transform is
  IDTX: no transform type is signaled and no intra secondary transform (IST) is
  applied.
- The FSC residual coder. Instead of the end of block (EOB), it signals the
  first nonzero scan position, called the beginning of block (BOB). It uses its
  own contexts and never uses trellis coded quantization (TCQ) or parity hiding.
- The FSC coder also codes inter and IntraBC luma blocks that use IDTX whenever
  FSC is enabled in the sequence header.

FSC helps both natural and screen content. The gains are largest on screen
content, where sharp edges and flat regions leave sparse pixel-domain
residuals (section 5).

## 2. Implementation of the algorithm

### Mode decision

FSC is evaluated as an alternative coding of the luma of an intra candidate.
The search runs in MD stage 3 and, depending on the FSC level, also in MD
stage 1.

- **FSC search.** After the luma of a candidate is coded, `fsc_search()`
  (`tx_loop.c`) codes it again with `fsc_mode = 1` (IDTX and the FSC
  coefficient coder) using the same prediction. The coding with the lower luma
  RD cost (coefficient rate, `fsc_mode` flag rate and distortion) is kept, and
  chroma is coded on the kept luma.
- **MD stage 3.** The FSC coding is compared with the transform type and
  transform size selected for the candidate.
- **MD stage 1.** When `allow_fsc_in_mds1` is set, the FSC search also runs in
  MD stage 1, and the resulting cost is used to rank the candidates for
  MD stage 3. In MD stage 3, `fsc_mode` is reset to 0, the flag rate is
  removed, and FSC is evaluated again.
- **PD_PASS_0.** The FSC level is 0 in PD_PASS_0; FSC is only searched in
  PD_PASS_1.
- **Eligible candidates.** `fsc_search_allowed()` enables the search for
  regular and palette intra candidates whose block size allows `fsc_mode`.
  DIP, IntraBC and lossless segments are excluded. When a block is searched
  again with `reuse_mode_cache` and its cached intra winner did not use FSC,
  FSC is not searched (see
  [Appendix-Mode-Decision.md](Appendix-Mode-Decision.md)).
- **Inter and IntraBC blocks.** These blocks have no `fsc_mode` flag. Their
  luma transform blocks that use IDTX are coded with the FSC coefficient coder
  (section 4).

The `fsc_mode` flag rate is added to the intra luma mode rate in
`intra_y_mode_rate()`.

### Residual coding

The FSC coefficient functions come from AVM and are activated in the vendored
tree (`Source/Lib/Codec/avm_compat/av2/encoder/`):

- `av2_write_coeffs_txb_skip()` writes FSC transform blocks. Both coefficient
  writers in `entropy_coding.c` (`av2_write_intra_coeffs_mb()` and
  `av2_write_coeffs_txb_facade()`) route intra FSC and inter/IntraBC luma IDTX
  blocks to it.
- `warehouse_efficients_txb_skip()` estimates the FSC coefficient rate, called
  from `av2_cost_coeffs_txb()`.
- `av2_optimize_fsc()` and `av2_optimize_fsc_block()` optimize FSC
  coefficients. All trellis call sites in `encodemb.c` and `tx_search.c` route
  FSC blocks to them, so TCQ is never applied to FSC blocks.
- The BOB is derived from the final quantized coefficients in
  `record_block_coeffs()` (`coding_loop.c`), right before
  `av2_update_and_record_txb_context()` records it for entropy coding along
  with the EOB.

`av2_txb_init_levels_signs()` is dispatched through RTCD, with C, SSE4.1,
AVX2 and NEON kernels. The SSE4.1 and AVX2 kernels come from AVM. The NEON
kernel is new. `test/AvmTxbInitLevelsSignsTest.cc` checks the kernels against
the C reference.

### Control tokens/flags

FSC has no command line token. In random access and low delay it is on at
MR to M4 and off at M5 (`svt_aom_get_fsc_level_default()`). In all intra it is
on at every preset.

##### Table 1. Control flags for the FSC feature.

| **Flag**                       | **Level (Sequence/Picture/Block)** | **Description**                                                                                                         |
| ---                            | ---                                | ---                                                                                                                     |
| enable_idtx_intra              | Sequence                           | Allows `fsc_mode` (IDTX-only intra luma). Set to 1 when the FSC level is nonzero.                                       |
| enable_fsc                     | Sequence                           | Enables the FSC residual coder. Set to 1 when `enable_idtx_intra` is 1.                                                 |
| fsc_level                      | Picture                            | FSC search level: 0 is off, 1 and 2 set the MD stages where FSC is evaluated (section 3).                              |
| fsc_mode                       | Block                              | Signaled per intra block. 1: the block uses IDTX for luma and the FSC residual coder.                                   |
| SHUT_FSC                       | Build                              | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it forces the FSC level to 0.                                        |

## 3. Optimization of the algorithm

The FSC level is set per preset by `svt_aom_get_fsc_level_default()`,
`svt_aom_get_fsc_level_allintra()` and `svt_aom_get_fsc_level_rtc()`.
`svt_aom_set_fsc_controls()` turns the level into the signals of Table 2.

##### Table 2. Optimization signals associated with the FSC feature.

| **Signal**        | **Description**                                                                                          |
| ---               | ---                                                                                                      |
| enabled           | 0: FSC is not evaluated. 1: FSC is evaluated in MD stage 3 for the regular and palette intra candidates. |
| allow_fsc_in_mds1 | 1: FSC is also evaluated in MD stage 1 (ranking only; the final decision is made in MD stage 3).         |

##### Table 3. FSC levels and presets.

| **Level** | **enabled** | **allow_fsc_in_mds1** | **Presets**                 |
| ---       | ---         | ---                   | ---                         |
| 0         | 0           | 0                     | M5 (RA, LD); every preset with `SHUT_FSC` = 1 |
| 1         | 1           | 1                     | MR to M4 (RA, LD); MR to M5 (AI) |
| 2         | 1           | 0                     |                             |

Level 1 gains more than level 2 because more candidates that benefit from FSC
survive the pruning between MD stage 1 and MD stage 3. It costs one more luma
coding per intra candidate in MD stage 1. At M5 (random access and low delay)
the level is 0: `enable_fsc` and `enable_idtx_intra` are 0 in the sequence
header.

## 4. Signaling

- The sequence header carries `enable_fsc`. When `enable_fsc` is 1, the decoder
  infers `enable_idtx_intra` = 1.
- `fsc_mode` is signaled after the intra luma mode and before the MRL index,
  for intra blocks with width and height between 4 and 32. Its context is the
  number of neighbors coded with FSC in intra-only frames and intra regions,
  and 3 otherwise.
- When `fsc_mode` is 1, no luma transform type or IST is signaled, and the luma
  residual is coded with the FSC coder (BOB in place of the EOB).
- When `enable_fsc` is 1, every inter or IntraBC luma transform block that uses
  IDTX is also coded with the FSC coder.

## 5. Results

### Test conditions

- Random access (RA), presets M0 and M3.
- Natural content: AOM CTC classes A3, A4 and A5. Screen content: AOM CTC
  class B2, encoded with `--scm 1`.
- Anchor: master 366aee127 at the same preset.
- BD-rate: negative is better. Speed deviation: negative is slower.
- The FSC bitstreams were decoded with the AVM reference decoder, and the
  decoded output matched the encoder reconstruction.

### Results

##### Table 4. FSC level 1 vs master at the same preset (RA).

| **Content**     | **Preset** | **PSNR YUV** | **SSIM Y** | **VMAF** | **Speed dev** |
| ---             | ---        | ---          | ---        | ---      | ---           |
| Natural (A3-A5) | M0         | -0.18%       | -0.44%     | +0.44%   | +0.32%        |
| Natural (A3-A5) | M3         | -0.32%       | -0.45%     | +0.40%   | -1.02%        |
| Screen (B2)     | M0         | -3.13%       | -2.51%     | -0.76%   | -0.95%        |
| Screen (B2)     | M3         | -3.70%       | -2.98%     | -1.16%   | -0.50%        |

## Notes

The feature settings that are described in this document were compiled at
v0.1.0 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
