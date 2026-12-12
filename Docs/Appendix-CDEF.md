[Top level](../README.md)

# Constrained Directional Enhancement Filter (CDEF) Appendix

## 1. Description of the algorithm

The constrained directional enhancement filter (CDEF) runs after the
deblocking filter and reduces ringing artifacts. It takes the deblocked frame
and produces a filtered frame, which CCSO then modifies
([7.2](https://av2.aomedia.org/v1.0.0/index.html#decode_frame_wrapup_process)).
CDEF combines the directional deringing filter of the Daala codec (Mozilla) and
the Constrained Low Pass Filter (CLPF) of the Thor codec (Cisco). The filter
itself is unchanged from AV1. AV2 changes how it is enabled on skipped blocks
and how the strengths are signaled. The process is specified in
[7.18](https://av2.aomedia.org/v1.0.0/index.html#cdef_process).

The filter works on 8x8 blocks. An 8x8 block has enough pixels to detect an
edge reliably, which is not the case for a 4x4 block, and it is small enough to
rarely contain more than one edge direction. Both luma and chroma are filtered.
For each 8x8 block, the algorithm has two steps:

1. Find the direction **d** of the block (the direction of its edges), one of
   eight directions {0,…,7}, using the luma samples.
2. Filter the block:
    * a nonlinear filter along the edge in the detected direction (primary
      filter), which removes ringing;
    * a milder filter at 45 degrees from the edge (secondary filter).

***Step 1 – Identification of edge direction***. The eight directions are
indexed with d=0,…,7 as shown in Figure 1.

![image24](./img/image24.svg)

##### Figure 1. Block directions.

For a given input block, the direction is found as follows
([7.18.2](https://av2.aomedia.org/v1.0.0/index.html#cdef_direction_process)):

  - The pixels along each line k=0,1,… of the direction are averaged, and each
    pixel is replaced by the average of its line. The result is called the
    averaged block.

  - The error between the source block and the averaged block is computed.

  - These steps are repeated for each of the eight directions.

  - The direction with the smallest error is selected. The difference between
    the best cost and the cost of the orthogonal direction gives the block
    variance `var`, which scales the luma primary strength.

In the example of Figure 2, direction 0 has the smallest error and is
selected.

![image25](./img/image25.svg)

##### Figure 2. Example of block direction identification.

***Step 2 – Filtering***. Filtering has a primary filter, along the detected
direction, and a secondary filter, at $`45^o`$ from it. In Figure 3 the block
direction is d=0 ($`45^o`$) and the sample to be filtered is shown in red. The
primary filter uses the four green samples, and the secondary filter uses the
eight blue samples.

![image26](./img/image26.svg)

##### Figure 3. Example of primary and secondary filtering directions.

The nonlinear low-pass filter is
([7.18.3](https://av2.aomedia.org/v1.0.0/index.html#cdef_filter_process),
[\[1\]](#ref-1)):

$`P_{filtered}(i,j)=p(i,j)+\sum_{m,n}w_{m,n}f(p(m,n)-p(i,j),S,D)`$

where $`p(i,j)`$ is the sample to filter, $`P_{filtered}(i,j)`$ is the filtered
sample, $`w`$ are the filter weights, $`f`$ is the constraint function, $`S`$ is
the filter strength and $`D`$ is the damping. When $`|p(m,n)-p(i,j)|`$ is
small, $`f`$ returns the difference itself and the filter acts as an FIR
filter. When it is large, $`f`$ returns 0 and the neighbor is ignored. The
strength and damping control where this transition happens. The result is
clipped to the range of the samples used.

The primary filter uses the primary strength. Its weights are shown in
Figure 4 (sample to filter in blue): a = 2 and b = 4 for even strengths, and
a = 3 and b = 3 for odd strengths.

![image27](./img/image27.svg)

##### Figure 4. Filter weights for primary filtering.

The secondary filter uses the secondary strength. Its weights depend on the
block direction, as shown in Figure 5.

![image28](./img/image28.svg)

##### Figure 5. Filter weights for secondary filtering.

### AV2 parameters and block control

- **Strength sets.** The frame header carries 1 to 8 strength sets
  (`cdef_strengths_minus_1`)
  ([5.18.7.10](https://av2.aomedia.org/v1.0.0/index.html#cdef_params_syntax)).
  Each set has a luma and a chroma (primary, secondary) pair. Primary strengths
  are 0 to 15 and secondary strengths are 0, 1, 2 or 4. A flag
  (`cdef_y_pri_zero`, `cdef_uv_pri_zero`) codes a zero primary strength
  without the 4-bit value. The damping is set per frame
  (`cdef_damping_minus_3`, damping 3 to 6), and chroma uses the luma damping
  minus 1.
- **Index per 64x64 block.** Each 64x64 luma block selects one strength set
  with `cdef_idx`
  ([5.20.10.1](https://av2.aomedia.org/v1.0.0/index.html#read_cdef_syntax)).
  The index is coded with adaptive symbols: `cdef_index0`, coded with a context
  from the left and above 64x64 blocks, and then `cdef_index_minus_1`. A coding
  block larger than 64x64 sets the same index for all the 64x64 blocks it
  covers.
- **CDEF on skipped blocks.** The sequence header sets `CdefOnSkipTxfm`
  ([5.4.10](https://av2.aomedia.org/v1.0.0/index.html#sequence_filter_config_syntax)):
  always on, disabled, or adaptive with the frame flag
  `cdef_on_skip_txfm_frame_enable`. When it is off, an 8x8 block whose four
  4x4 blocks are all skipped is not filtered, and the index is not read for
  skipped blocks.
- **Lossless.** 8x8 blocks in lossless segments are never filtered. CDEF is
  off when the frame is coded lossless.

## 2. Implementation of the algorithm

### Process and data flow

CDEF runs in the CDEF process (`cdef_process.c: svt_aom_cdef_kernel_iter()`),
between the DLF process and the restoration process. CCSO also runs inside
this process (see [CCSO Appendix](Appendix-CCSO.md)).

**Input preparation.** At the end of the DLF process, when CDEF is enabled for
the picture, `enc_cdef.c: svt_aom_cdef_build_shadows()` builds 16-bit copies of
the deblocked recon and of the source. All the CDEF steps then work on these
copies. The CCSO steps of 10-bit encodes also use them; 8-bit encodes run CCSO
on the 8-bit recon and source (see the CCSO appendix).

**Segments.** The CDEF search is split into segments, one CDEF task each. The
segment grid is set by `enc_handle.c: set_segments_numbers()`:

- Rows: 1 for a single-thread level (`lp` = 1) or when
  `(height + 32) / 64 < 6`; otherwise 2 up to 1080p and 4 above.
- Columns: 1 for `lp` = 1 or when `(width + 32) / 64 < 10`; otherwise 3 up to
  1080p and 6 above.

Several CDEF threads (`cdef_process_init_count`) handle the segments.

The steps for a picture are:

1. **Segment search.** Each segment runs `enc_cdef.c: svt_av2_cdef_search()`.
   It calls `pickcdef.c: av2_cdef_search()` on the 64x64 filter blocks of the
   segment. For each block and plane, the input window (block plus borders) is
   copied once. Then each candidate strength is applied with
   `cdef_block.c: av2_cdef_filter_fb()`, and the SSE against the source is
   stored in shared per-block arrays (`pcs->mse_seg[0]` for luma,
   `pcs->mse_seg[1]` for U+V). The arrays are indexed by the absolute block
   position, so segments can run in any order. Blocks inside a coding block
   larger than 64x64 are searched once, at the top-left 64x64 position. When
   the search level restricts the candidates (`cdef_search_ctrls.cand_mask`,
   section 3), the strengths outside the mask are not filtered and get a cost
   that no searched strength can reach (`CDEF_SKIPPED_STRENGTH_MSE`).
2. **Frame decision.** The thread that completes the last segment (counted
   under `cdef_search_mutex`) runs `enc_cdef.c: svt_av2_cdef_finish()`, which
   calls `pickcdef.c: av2_cdef_finish()`:
    - It gathers the searched blocks. For each number of strength sets from 1
      to 8, `joint_strength_search_dual()` chooses the luma/chroma sets with a
      greedy search followed by a refinement pass (4 x the number of sets).
      The greedy search only considers the strengths that were searched.
    - For each block, it picks the set with the lowest RD cost. The rate of
      `cdef_index0` / `cdef_index_minus_1` comes from the frame CDFs, which are
      updated block by block as the decoder would, using the same context
      (`get_cdef_context()`).
    - It adds the frame header bits and keeps the number of sets with the
      lowest RD cost. It then compares that cost with turning CDEF off.
    - The damping is
      `min(3 + (clamp(base_q_idx - offset, 0, 255) >> 6), 6)`, with `offset` 0
      for 8-bit and 48 for 10-bit.
    - It writes `cdef_strength` into the mode info of each 64x64 block and
      fills `cm->cdef_info`.
3. **Apply.** `enc_cdef.c: svt_av2_cdef_frame()` applies CDEF to the recon copy
   with `cdef.c: av2_cdef_frame()` and writes it back to the recon. This
   happens only when at least one strength is non-zero and the CDEF output is
   read: the picture is a reference, a later in-loop filter search reads it
   (CCSO is enabled for the picture, loop restoration is on for the picture,
   or the sequence enables GDF), TIP direct output is possible, or recon
   output or statistics are requested.
4. CCSO runs next (see the CCSO appendix). The shadows are then freed, the
   post-CDEF stripe boundaries for loop restoration and GDF are saved, and one
   restoration task is posted per restoration segment.

**CDEF on skipped blocks.** SVT-AV2 sets `CdefOnSkipTxfm` to always on, so
`cdef_on_skip_txfm_frame_enable` is 1 for every frame. All 8x8 blocks are
searched and filtered, including skipped ones, and the skip test in
`av2_cdef_search()` (`sb_all_skip()`) never triggers. The exception is
`--fast-decode 2` above 360p (`svt_aom_get_cdef_on_skip_txfm_level()` returns
0): `CdefOnSkipTxfm` is then disabled, `cdef_on_skip_txfm_frame_enable` is 0,
skipped 8x8 blocks are not filtered, and 64x64 blocks that are all skipped are
not searched. The decoder then skips CDEF on every 8x8 block without
coefficients.

**Frame-level shortcuts.** `md_config_process.c` can turn CDEF off for a
picture before the search:

- the skip-area detector (`use_skip_detector`, search level 7): CDEF is off
  when the average skip area of the two nearest references
  (`pcs->ref_skip_percentage`, set in `rc_process.c`) is above 75%;
- the ME-based skip (`me_based_cdef_skip()`, through `cdef_recon_ctrls`): CDEF
  is off on an inter picture when its average ME SAD per 64x64 block is below
  a threshold that grows with the resolution and the temporal layer. It is
  used only with `--fast-decode 2` above 360p (`cdef_recon_level` 3, which
uses twice the thresholds of level 2).

Two paths exist in the code but are not used at any level: the QP-based
strengths (`use_qp_strength`, `pick_cdef_from_qp()`) and reusing the reference
strengths (`use_reference_cdef_fs`,
`md_config_process.c: update_cdef_filters_on_ref_info()`).

**Tune VQ.** With `--tune 0`, `md_config_process.c` turns CDEF off for frames
detected as noisy (`is_noise_level`).

**TIP-first.** `md_config_process.c` also turns CDEF (and CCSO) off for a
picture that is coded as TIP output without a normal encode (see
[Appendix-TIP.md](Appendix-TIP.md)), since a TIP output frame has no in-loop
filters.

### Control tokens/flags

##### Table 1. Control flags for CDEF.

| **Flag**                     | **Level (Sequence/Picture)** | **Description**                                                                                                                                                                                                                                                                                                      |
| ---------------------------- | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| --enable-cdef (`cdef_level`) | Sequence                     | 0: off. 1: on with preset-based levels (default). Through the API, `cdef_level` 1-3 forces a search level (section 3).                                                                                                                                                                                               |
| `scs->seq_header.cdef_level` | Sequence                     | 1 unless CDEF is disabled. It sets `enable_cdef` in the sequence header.                                                                                                                                                                                                                                             |
| `pcs->cdef_level`            | Picture                      | CDEF search level (section 3). 0 skips the search and signals `cdef_frame_enable` = 0.                                                                                                                                                                                                                               |
| `cdef_search_ctrls`          | Picture                      | Set by `enc_mode_config.c: set_cdef_search_controls()`: `enabled`, `cdef_pick_method`, the candidate reductions `ref_strength_cands`, `sec0_only` and `best_ref_fs` (section 3), `use_skip_detector`, and the inactive flags listed above. `md_config_process.c: set_cdef_cand_masks()` turns them into `cand_mask`. |
| `cdef_recon_ctrls`           | Picture                      | Set by `set_cdef_recon_controls()`: `zero_filter_strength_lvl`, the threshold level of `me_based_cdef_skip()` (0: off).                                                                                                                                                                                              |
| `enable_cdef_on_skip_txfm`   | Sequence                     | Set in `av2_fill_sequence_header_defaults()` from `svt_aom_get_cdef_on_skip_txfm_level()`: `CDEF_ON_SKIP_TXFM_ALWAYS_ON`, or `CDEF_ON_SKIP_TXFM_DISABLED` with `--fast-decode 2` above 360p.                                                                                                                         |
| `SHUT_CDEF`                  | Build                        | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it disables CDEF at the sequence level.                                                                                                                                                                                                                           |

## 3. Optimization of the algorithm

The search level sets how many candidate strengths each 64x64 block tests
(`pickcdef.c: get_cdef_filter_strengths()`). The joint frame decision is the
same at every level, over the searched strengths. Secondary strength index 3
means strength 4.

##### Table 2. CDEF search levels.

| **Level** | **`cdef_pick_method`**  | **Primary strengths tested** | **Secondary strengths tested** | **Candidates per plane** | **Candidate reductions**                         |
| --------- | ----------------------- | ---------------------------- | ------------------------------ | ------------------------ | ------------------------------------------------ |
| 0         | -                       | CDEF off                     | -                              | 0                        | -                                                |
| 1         | `CDEF_FULL_SEARCH`      | 0-15                         | 0, 1, 2, 4                     | 64                       | None                                             |
| 2         | `CDEF_FAST_SEARCH_LVL1` | 0, 1, 2, 3, 5, 7, 10, 13     | 0, 1, 2, 4                     | 32                       | None                                             |
| 3         | `CDEF_FAST_SEARCH_LVL3` | 0, 2, 4, 8, 14               | 0, 2                           | 10                       | None                                             |
| 4         | `CDEF_FAST_SEARCH_LVL3` | 0, 2, 4, 8, 14               | 0, 2                           | 10 or fewer              | `ref_strength_cands`                             |
| 5         | `CDEF_FAST_SEARCH_LVL3` | 0, 2, 4, 8, 14               | 0, 2                           | 5 or fewer               | `sec0_only`, `best_ref_fs`                       |
| 6         | `CDEF_FAST_SEARCH_LVL3` | 0, 2, 4, 8, 14               | 0, 2                           | 5 or fewer               | `ref_strength_cands`, `sec0_only`, `best_ref_fs` |
| 7         | `CDEF_FAST_SEARCH_LVL3` | 0, 2, 4, 8, 14               | 0, 2                           | 5 or fewer               | Level 6 and `use_skip_detector`                  |

`md_config_process.c: set_cdef_cand_masks()` applies the candidate reductions
of `CDEF_FAST_SEARCH_LVL3`:

- `best_ref_fs`: an inter picture of the highest temporal layer tests no
  filtering and the best strength of each of the two nearest references, the
  same set for luma and chroma. CDEF is off for the picture when the
  references picked no filtering.
- `ref_strength_cands`: the other inter pictures test no filtering and all
  the strengths picked by the two nearest references, per plane.
- `ref_strength_cands` and `best_ref_fs` are not used on intra pictures, and
  not when a reference strength is one that `CDEF_FAST_SEARCH_LVL3` cannot
  test. With `sec0_only`, such pictures (and the inter pictures below the
  highest layer at level 5) test only the five strengths with secondary
  strength 0. Without it they test the 10 strengths.
- `use_skip_detector`: see the frame-level shortcuts in section 2.

The level is set by `svt_aom_sig_deriv_multi_processes_default()` (random
access, and low delay, which is experimental) and
`svt_aom_sig_deriv_multi_processes_allintra()` (all intra, experimental) in
`enc_mode_config.c`. Presets above M5 are mapped to M5.

##### Table 3. CDEF search level per preset.

| **Configuration**                              | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ---------------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access / low delay, temporal layer 0    | 1       | 2      | 2      | 2      | 2      | 2      | 2      | 2      |
| Random access / low delay, temporal layers 1-2 | 1       | 2      | 5      | 5      | 5      | 5      | 5      | 5      |
| Random access / low delay, temporal layer >= 3 | 1       | 3      | 5      | 5      | 5      | 5      | 5      | 5      |
| All intra                                      | 3       | 3      | 3      | 3      | 3      | 3      | 5      | 5      |

Other rules:

- In all intra, MRS and MR are mapped to M0.
- With `--tune 5` (VMAF) and the default `cdef_level`, CDEF is off on the
  highest temporal layer.
- With `--tune 0` (VQ), CDEF is off on frames detected as noisy.
- With `--fast-decode 2` above 360p (random access), the ME-based skip is on
  (`cdef_recon_level` 3) and CDEF is not applied to skipped blocks (section 2).
- The level does not depend on the bit depth or the chroma format (4:2:0,
  4:2:2 and 4:4:4 use the same levels). The damping and the strength scaling
  follow the bit depth as the spec requires.

## 4. Signaling

##### Table 4. CDEF syntax written by SVT-AV2.

| **Syntax element**                                                 | **Level**     | **Value written by SVT-AV2**                                                                                                                             |
| ------------------------------------------------------------------ | ------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `enable_cdef`                                                      | Sequence      | 1 unless CDEF is disabled                                                                                                                                |
| `cdef_on_skip_txfm_always_on`                                      | Sequence      | 1 (`cdef_on_skip_txfm_disabled` is not present); with `--fast-decode 2` above 360p, 0 followed by `cdef_on_skip_txfm_disabled` = 1                       |
| `cdef_frame_enable`                                                | Frame         | 1 when more than one set is used or the first set is non-zero                                                                                            |
| `cdef_damping_minus_3`                                             | Frame         | Damping from `base_q_idx` and the bit depth, minus 3                                                                                                     |
| `cdef_strengths_minus_1`                                           | Frame         | Number of sets chosen (1-8), minus 1                                                                                                                     |
| `cdef_on_skip_txfm_frame_enable`                                   | Frame         | Not present (inferred 1, or 0 with `--fast-decode 2` above 360p)                                                                                         |
| `cdef_y_pri_zero`, `cdef_y_pri_strength`, `cdef_y_sec_strength`    | Frame         | Per set. SVT stores a set as `pri * 4 + sec_idx`. The zero flag is `index < 4`, and then either the 2-bit secondary index or the 6-bit index is written. |
| `cdef_uv_pri_zero`, `cdef_uv_pri_strength`, `cdef_uv_sec_strength` | Frame         | Same as luma, for chroma                                                                                                                                 |
| `cdef_index0`, `cdef_index_minus_1`                                | Block (64x64) | Written in the first coding block of each 64x64 unit (`entropy_coding.c: write_cdef()`), only when more than one set is used                             |

`encode_cdef()` in `avm_bitstream.c` writes the frame syntax.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file**                                                    | **Origin**                                                                                                                                                                                                                                                                                    |
| ------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/cdef.c`, `cdef_block.c`                      | Ported from libavm `av2/common/cdef.c` and `av2/common/cdef_block.c`.                                                                                                                                                                                                                         |
| `avm_compat/av2/encoder/pickcdef.c`                                 | Ported from libavm `av2/encoder/pickcdef.c`. SVT-AV2 split the libavm `av2_cdef_search()` into a per-segment `av2_cdef_search()` (distortion only) and a frame-level `av2_cdef_finish()` (joint decision), and copies the input window once per block and plane instead of once per strength. |
| `ASM_SSE2`, `ASM_SSSE3`, `ASM_SSE4_1`, `ASM_AVX2` `cdef_block_*.c`  | Ported from the libavm x86 CDEF kernels.                                                                                                                                                                                                                                                      |
| `ASM_NEON/cdef_block_neon.c`                                        | Carried over from the SVT-AV1 NEON CDEF code (repository history) and adapted to AV2.                                                                                                                                                                                                         |
| `ASM_SVE/cdef_block_sve.c`                                          | New in SVT-AV2.                                                                                                                                                                                                                                                                               |
| `cdef_process.c`, `enc_cdef.c`                                      | SVT-AV2. The process and segment structure comes from SVT-AV1. The 16-bit shadow buffers and the search/finish/apply glue are new.                                                                                                                                                            |
| `md_config_process.c` CDEF shortcuts, levels in `enc_mode_config.c` | From SVT-AV1, adapted. The QP-based and reference-based strength paths are inactive. The candidate reductions (`set_cdef_cand_masks()`) are new in SVT-AV2.                                                                                                                                   |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

<a name="ref-1"></a>
\[1\] Steiner Midtskogen and Jean-Marc Valin, The AV1 Constrained
Directional Enhancement Filter (CDEF), 2017.

- AV2 Bitstream & Decoding Process Specification v1.0.0, sections 5.18.7.10,
  5.20.10.1 and 7.18. https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software). https://github.com/AOMediaCodec/avm
