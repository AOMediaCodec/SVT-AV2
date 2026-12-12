[Top level](../README.md)

# Deblocking Loop Filter (DLF) Appendix

## 1. Description of the algorithm

The deblocking filter is the first in-loop filter. It smooths prediction and
transform block edges of the reconstructed frame. Its output feeds CDEF, CCSO
and loop restoration
([7.2](https://av2.aomedia.org/v1.0.0/index.html#decode_frame_wrapup_process)).
The process is specified in
[7.17](https://av2.aomedia.org/v1.0.0/index.html#deblocking_filter_process).

**Edges and order.** For each plane, all vertical edges are filtered first,
then all horizontal edges. An edge on the 4x4 grid is filtered when it is a
transform block edge, or a sub-PU edge when sub-PU deblocking is on
([7.17.2](https://av2.aomedia.org/v1.0.0/index.html#edge_deblocking_filter_process)).
A transform edge inside a skipped block is filtered only when it is also a
prediction block edge. For chroma, blocks in an intra region (or in intra
frames with SDP) are never treated as skipped. Edges between two lossless
blocks are not filtered.

**Strength from the quantizer.** AV2 has no filter level syntax as in AV1.
The thresholds are derived from the quantizer of each block
([7.17.5](https://av2.aomedia.org/v1.0.0/index.html#adaptive_filter_strength_process),
[7.17.6](https://av2.aomedia.org/v1.0.0/index.html#adaptive_filter_strength_selection_process)):

- `lvl = q_clamped(qindex + chroma AC delta) + DF_DELTA_SCALE * DfDeltaQ[i]`,
  with `DF_DELTA_SCALE = 8`. Here `qindex` is the block qindex, so it follows
  segmentation and delta q. `i` selects luma vertical, luma horizontal, U or V.
- `qThr = Round2(get_q(lvl, 0), QUANT_TABLE_BITS) >> 6` limits the filter
  correction.
- `side` comes from the `Side_Thresholds` table, indexed by
  `lvl - 24 * (BitDepth - 8)`. It limits the second derivative allowed across
  the edge.
- The values of the two sides of the edge are averaged. On a sub-PU edge that
  is not a transform edge, both thresholds are divided by 8.

`DfDeltaQ[i]` is the only frame-level strength control. It is coded in
`df_par_bits_minus_2 + 2` bits
([5.18.5.2](https://av2.aomedia.org/v1.0.0/index.html#deblocking_filter_params_syntax)).

**Filter length.** The largest allowed length follows from the smaller of the
two transform sizes across the edge
([7.17.4](https://av2.aomedia.org/v1.0.0/index.html#filter_size_process)).
It allows up to 8 modified samples per side for luma and 4 for chroma
([7.17.3](https://av2.aomedia.org/v1.0.0/index.html#filter_maximum_width_process)).
On horizontal edges of the 64-row grid, and on vertical tile edges, the
negative side is limited to 6 luma or 2 chroma samples. The filter choice process
([7.17.7.2](https://av2.aomedia.org/v1.0.0/index.html#filter_choice_process))
estimates second derivatives on the first and last line of the 4-sample edge
segment. It compares them with `qThr` and `side` and returns a width from 0 to
the maximum.

**Sample filtering.** A single correction,
`clip(4 * (p1 - q1 + 3 * (q0 - p0)), ±qThr * Q_Thresh_Mults[width - 1])`, is
spread over up to `width` samples on each side. The weights decrease linearly
from the edge, and each side can have its own width
([7.17.7](https://av2.aomedia.org/v1.0.0/index.html#sample_filtering_process)).
Samples in lossless blocks are not modified.

**Sub-PU deblocking.** When `enable_df_sub_pu` (sequence) and
`allow_df_sub_pu` (inter frame) are set, edges between motion sub-blocks inside
a prediction unit are also filtered
([6.17.2](https://av2.aomedia.org/v1.0.0/index.html#frame_header_info_semantics)).

**TIP frames.** A frame output directly as a TIP frame
(`TIP_FRAME_AS_OUTPUT`) uses a separate fixed-grid deblocking process
([7.16](https://av2.aomedia.org/v1.0.0/index.html#deblocking_filter_tip)),
enabled by `apply_deblocking_filter_tip`.

## 2. Implementation of the algorithm

### Process and data flow

DLF runs in the DLF process (`dlf_process.c: svt_aom_dlf_kernel_iter()`),
between EncDec and CDEF. The DLF process receives one EncDec result per
picture. It processes the whole picture in one task: there are no DLF
segments, so parallelism comes only from several pictures running at once
(`dlf_process_init_count` threads). After DLF, the process saves the deblocked
rows used as stripe-boundary context when loop restoration or GDF is on for the
picture (`enc_rest.c: svt_av2_loop_restoration_save_boundary_lines()`),
prepares the CDEF input, and posts one CDEF task per CDEF segment.

When `dlf_ctrls.enabled` is set, the kernel runs these steps:

1. `deblocking_filter.c: svt_aom_dlf_build_shadows()` builds three 16-bit
   copies of each plane, with mi-aligned strides: the recon (filtered during
   the search), an untouched copy of the recon, and the source. The AVM
   filter code works on 16-bit samples, so 8-bit content is widened here.
2. `deblocking_filter.c: svt_av2_dlf_search()` calls
   `picklpf.c: av2_pick_filter_level()` with the frame RD multiplier
   (`av2_compute_rd_mult()` on `base_q_idx`). The search sets `cm->lf`:
   `apply_deblocking_filter[0..1]`, `apply_deblocking_filter_u/v`, and the
   delta q of each direction and plane.
3. `deblocking_filter.c: svt_av2_dlf_frame()` filters the untouched copy with
   `av2_loopfilter.c: av2_loop_filter_frame()` and writes it back to the recon
   picture (16 to 8 bits when needed).
4. `svt_aom_dlf_free_shadows()` releases the copies.

`md_config_process.c` clears `dlf_ctrls.enabled` for a picture that is coded
as TIP output without a normal encode (TIP-first, see
[Appendix-TIP.md](Appendix-TIP.md)), since a TIP output frame has no in-loop
filters.

When DLF is disabled, `cm->lf` is cleared, so that the frame header signals
deblocking off.

### Filter-offset search

`av2_pick_filter_level()` measures the SSE against the source over the whole
plane and minimizes an RD cost:

- **Luma, same offset.** `search_filter_offsets()` searches one offset used for
  both directions (`dir = 2`).
- **Luma, separate offsets.** It then searches the vertical offset and then
  the horizontal offset (`dir = 0`, `dir = 1`).
- **Luma decision.** The search keeps the cheapest of no deblocking, one
  shared offset and two offsets.
- **Chroma.** Each chroma plane is searched (two passes, the second one
  starting from the result of the first) only when luma deblocking is on for
  at least one direction. The chroma lambda is multiplied by
  `CHROMA_LAMBDA_MULT` (6). A chroma plane is turned off when not filtering is
  cheaper.
- **Offset search.** `search_filter_offsets()` is a step search in the range
  allowed by `df_par_bits` (`[-4, 3]` with the SVT-AV2 setting of 3 bits). It
  starts at 0 with a step of `DF_SEARCH_STEP_SIZE` (2) and halves the step when
  the center stays best. With `dlf_ctrls.early_exit_convergence` = 1, the
  search stops the first time the center stays best, without the step-1
  refinement. Each trial (`try_filter_frame()`) filters the plane, measures
  the SSE and restores the plane from the untouched copy.
- **Rate.** The rate is the number of header bits that `encode_loopfilter()`
  writes for the offsets: a presence flag, plus `df_par_bits` when the offset
  differs from its reference value.
- **Validity.** `is_filter_valid()` turns a direction or plane off when the
  offset gives a zero `qThr` or `side` at the frame qindex (including the
  chroma AC delta for chroma).
- **Same delta for both thresholds.** The search always sets `delta_side`
  equal to `delta_q`. The bitstream has a single `DfDeltaQ` per direction and
  plane, and `encode_loopfilter()` asserts that the two are equal.
- **Fast search** (`dlf_ctrls.fast_search`). Luma searches only the shared
  offset of both directions, and each chroma plane is searched in one pass.
- **Pick from q** (`dlf_ctrls.pick_from_q`). There is no search: all offsets
  are 0. Luma is on when the filter is valid at the frame qindex, and each
  chroma plane is on when luma is on and the filter is valid at the chroma
  qindex.

### Deblocking-aware partition search

At MRS to M2, the partition search accounts for deblocking:

- `md_config_process.c` sets `pcs->md_dlk_rd` from
  `enc_mode_config.c: svt_av2_get_md_dlk_rd()` when DLF is enabled. It then
  calls `deblocking_filter.c: svt_av2_dlf_init_for_md()`, which sets a neutral
  luma deblocking state (both directions on, offsets 0).
- In PD pass 1, `product_coding_loop.c` lowers the distortion of the
  PARTITION_NONE candidate by the amount that deblocking its top and left
  edges removes (`partition_search.c: get_dist_offset_by_deblock()`). The
  distortions are measured over the part of the block inside the visible
  frame.
- This is skipped for fixed partitions and screen content class 1
  (`dlk_rd_allowed()`).

### Not implemented

- **Sub-PU deblocking.** `enable_lf_sub_pu` (the code name of
  `enable_df_sub_pu`) is left at 0 in
  `resource_coordination_process.c: av2_fill_sequence_header_defaults()`.
  `allow_df_sub_pu` is therefore never signaled, and sub-PU edges are never
  filtered.
- **TIP deblocking.** The TIP deblocking code (`loop_filter_tip_frame()` and
  related code in `av2_loopfilter.c`) and its search
  (`search_tip_filter_level()` in `picklpf.c`) are commented out.
  `apply_deblocking_filter_tip` is never signaled, because it requires
  `allow_df_sub_pu`.
- **Multi-frame header deblocking parameters** are not used.

### Control tokens/flags

##### Table 1. Control flags for the deblocking filter.

| **Flag**                         | **Level (Sequence/Picture)** | **Description**                                                                                                                                                                                    |
| -------------------------------- | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| --enable-dlf (`enable_dlf_flag`) | Sequence                     | 0: off. 1: on (default). 2: "more accurate" mode, which takes the DLF level of the preset 3 steps slower. This gives level 1 (full search) at MRS-M5, unless `--fast-decode 2` applies above 360p. |
| `dlf_ctrls`                      | Picture                      | Set from the DLF level by `svt_aom_set_dlf_controls()`: `enabled`, `early_exit_convergence`, `fast_search` and `pick_from_q` (section 3).                                                          |
| `md_dlk_rd`                      | Picture                      | Deblocking-aware partition search (section 2).                                                                                                                                                     |
| `df_par_bits_minus2`             | Sequence                     | Set to 1: offsets are coded in 3 bits, range `[-4, 3]`.                                                                                                                                            |
| `SHUT_DLF`                       | Build                        | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it forces the DLF level to 0.                                                                                                                   |

## 3. Optimization of the algorithm

The DLF level is set per picture by `enc_mode_config.c: get_dlf_level_default()`
(random access, and low delay, which is experimental),
`get_dlf_level_allintra()` (all intra, experimental) and `get_dlf_level_rtc()`
(rtc, not supported). `svt_aom_set_dlf_controls()` maps the level to the
search controls. Presets above M5 are mapped to M5.

##### Table 2. DLF levels.

| **Level** | **Search**                                                |
| --------- | --------------------------------------------------------- |
| 0         | DLF off                                                   |
| 1         | Full search                                               |
| 2         | Full search, `early_exit_convergence` = 1                 |
| 3         | Fast search (`fast_search`), `early_exit_convergence` = 1 |
| 4         | Pick from q (`pick_from_q`), no search                    |

##### Table 3. DLF levels for the supported presets.

| **Configuration**                                                                           | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ------------------------------------------------------------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access / low delay, `--fast-decode` 0-1 or <= 360p, temporal layer 0                 | 1       | 1      | 1      | 1      | 1      | 2      | 2      | 3      |
| Random access / low delay, `--fast-decode` 0-1 or <= 360p, middle temporal layers           | 1       | 1      | 1      | 1      | 1      | 2      | 2      | 4      |
| Random access / low delay, `--fast-decode` 0-1 or <= 360p, highest temporal layer           | 1       | 1      | 1      | 1      | 1      | 4      | 4      | 4      |
| Random access / low delay, `--fast-decode` 2 and > 360p, all but the highest temporal layer | 2       | 2      | 2      | 2      | 2      | 2      | 2      | 2      |
| Random access / low delay, `--fast-decode` 2 and > 360p, highest temporal layer             | off     | off    | off    | off    | off    | off    | off    | off    |
| All intra, `--fast-decode` 0-1 or <= 360p                                                   | 1       | 1      | 1      | 1      | 1      | 1      | 1      | 1      |
| All intra, `--fast-decode` 2 and > 360p                                                     | off     | off    | off    | off    | off    | off    | off    | off    |
| Deblocking-aware partition search (`md_dlk_rd`)                                             | on      | on     | on     | on     | on     | off    | off    | off    |

Other rules:

- With `--fast-decode 2` above 360p, the level does not depend on the preset:
  the highest temporal layer is not deblocked, so the decoder skips the
  filter on it.
- In all intra, MRS and MR are mapped to M0. `get_dlf_level_allintra()`
  returns a non-zero level, and the caller maps any non-zero level to level 1.
- The modulation by the skip area of the references (`dlf_level_modulation()`)
  is not active (`modulation_mode` 0).
- DLF does not depend on the bit depth or the chroma format (4:2:0, 4:2:2 and
  4:4:4 use the same levels). The thresholds themselves depend on the bit
  depth through the spec formulas.

## 4. Signaling

##### Table 4. Deblocking syntax written by SVT-AV2.

| **Syntax element**                       | **Level** | **Value written by SVT-AV2**                                                                                                |
| ---------------------------------------- | --------- | --------------------------------------------------------------------------------------------------------------------------- |
| `disable_loopfilters_across_tiles`       | Sequence  | 0                                                                                                                           |
| `enable_df_sub_pu`                       | Sequence  | 0                                                                                                                           |
| `df_par_bits_minus_2`                    | Sequence  | 1                                                                                                                           |
| `allow_df_sub_pu`                        | Frame     | Not present (`enable_df_sub_pu` = 0)                                                                                        |
| `apply_deblocking_filter[0]`, `[1]`      | Frame     | Luma vertical / horizontal on/off from the search                                                                           |
| `apply_deblocking_filter[2]`, `[3]`      | Frame     | U / V on/off, present when luma is on in one direction                                                                      |
| `df_delta_q_present[i]`, `df_delta_q[i]` | Frame     | Present for each enabled `i`. Luma horizontal is coded against luma vertical, the others against 0. Written as `delta + 4`. |
| `apply_deblocking_filter_tip`            | Frame     | Not present                                                                                                                 |

`encode_loopfilter()` in `avm_bitstream.c` writes the frame syntax. The sequence
syntax is written by `write_sequence_filter_group_tool_flags()` and the
inter-tool flags of the sequence header.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file**                                                          | **Origin**                                                                                                                                                                                                                                                                                                                                                                                       |
| ------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `avm_compat/av2/common/av2_loopfilter.c`                                  | Ported from libavm `av2/common/av2_loopfilter.c`. The TIP deblocking functions are commented out.                                                                                                                                                                                                                                                                                                |
| `avm_compat/avm_dsp/loopfilter.c`                                         | Ported from libavm `avm_dsp/loopfilter.c` (generic asymmetric filters).                                                                                                                                                                                                                                                                                                                          |
| `ASM_SSE4_1/loopfilter_sse4_1.c`                                          | Ported from libavm `avm_dsp/x86/loopfilter_sse4.c`.                                                                                                                                                                                                                                                                                                                                              |
| `avm_compat/av2/encoder/picklpf.c`                                        | Ported from libavm `av2/encoder/picklpf.c`, with changes. The rate counts the bits that `encode_loopfilter()` writes. Chroma is searched only when luma is on. The chroma validity check includes the chroma AC delta. The `LPF_PICK_MINIMAL_LPF` and `LPF_PICK_FROM_Q` paths and the TIP search are commented out. The early exit, the fast search and the pick-from-q path are new in SVT-AV2. |
| `avm_compat/av2/encoder/partition_search.c: get_dist_offset_by_deblock()` | SVT-AV2 adaptation of the libavm function of the same name (`av2/encoder/partition_search.c`).                                                                                                                                                                                                                                                                                                   |
| `deblocking_filter.c`, `dlf_process.c`                                    | SVT-AV2. The process structure comes from SVT-AV1. The 16-bit shadow buffers and the search/apply glue are new.                                                                                                                                                                                                                                                                                  |
| DLF levels in `enc_mode_config.c`                                         | SVT-AV2 (level structure from SVT-AV1).                                                                                                                                                                                                                                                                                                                                                          |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream & Decoding Process Specification v1.0.0, sections 5.18.5.2,
  7.16 and 7.17. https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software). https://github.com/AOMediaCodec/avm
