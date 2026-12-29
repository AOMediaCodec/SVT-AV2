[Top level](../README.md)

# Cross-Component Sample Offset (CCSO) Appendix

## 1. Description of the algorithm

Cross-component sample offset (CCSO) is an AV2 in-loop filter that runs after
CDEF and before loop restoration
([7.2](https://av2.aomedia.org/v1.0.0/index.html#decode_frame_wrapup_process)).
It adds an offset to each sample of the CDEF output. The offset is read from
a look-up table indexed by a class derived from the co-located **deblocked
luma** samples, before CDEF. The same mechanism applies to all three planes:
for chroma it is a cross-component filter, and for luma it is a luma-guided
offset. The process is specified in
[7.19](https://av2.aomedia.org/v1.0.0/index.html#ccso_process).

For each sample of a plane where CCSO is enabled
([7.19.1](https://av2.aomedia.org/v1.0.0/index.html#apply_ccso_filter_process)):

- `c` is the co-located deblocked luma sample.
- **Band.** `band = c >> (BitDepth - ccso_max_band_log2)`. Up to 64 bands are
  allowed for band-only mode and up to 8 otherwise.
- **Edge classes.** In edge mode, two luma neighbors at `±(dx, dy)` are
  compared with `c`. The offset `(dx, dy)` is one of 7 positions chosen by
  `ccso_ext_filter` (`Ccso_Pos`). Each difference is quantized by
  `ccso_score()` against `quantStep = CCSO_Quant_Sz[ccso_scale_idx][ccso_quant_idx]`
  into 3 classes (below, near, above). With `ccso_edge_clf` = 1 it uses 2
  classes ("above" merged with "near"). This gives `cls0` and `cls1`.
- **Band-only mode.** With `ccso_bo_only`, there are no edge classes
  (`cls0 = cls1 = 0`).
- **Output.**
  `CdefFrame += CcsoFilterOffset[plane][band][cls0][cls1]`, then clipped. The
  offsets are `Ccso_Offset[ccso_offset_idx] * (ccso_scale_idx + 1)`, with
  `Ccso_Offset = {0, 1, -1, 3, -3, 7, -7, -10}`.
- Lossless blocks are not modified. With `disable_loopfilters_across_tiles`,
  the luma reads are clamped to the tile.

**Block control.** CCSO is enabled per plane and per CCSO unit
(`ccso_blk`, [5.20.10.2](https://av2.aomedia.org/v1.0.0/index.html#read_ccso_syntax)).
A CCSO unit is `1 << CcsoLumaSizeLog2` luma samples. Its size is the
superblock size when `ccso_unit_matches_sb_size` is 1. Otherwise it follows the
tile alignment: 256, 128 or 64
([5.18.7.12](https://av2.aomedia.org/v1.0.0/index.html#ccso_params_syntax)).

**Reuse from references.** In inter frames, a plane can take its parameters
from a reference frame (`reuse_ccso`), its unit on/off map (`sb_reuse_ccso`),
or both. `ccso_ref_idx` selects the reference. The map can be reused only when
the frame size and the unit size match and the unit size is 256
(`CCSO_LUMA_SIZE_LOG2`)
([6.17.7.8](https://av2.aomedia.org/v1.0.0/index.html#ccso_params_semantics)).

## 2. Implementation of the algorithm

### Process and data flow

CCSO runs in the CDEF process (`cdef_process.c: svt_aom_cdef_kernel_iter()`),
in the thread that completes the last CDEF segment of the picture. The search
and the filter are frame-level and single-threaded per picture. Several
pictures can run in parallel. The steps are:

1. **Pre-CDEF luma.** Before the CDEF decision,
   `enc_ccso.c: svt_aom_ccso_build_ext_rec_y()` copies the deblocked luma,
   with a `CCSO_PADDING_SIZE` border, into the classifier input. 10-bit
   encodes copy it from the CDEF 16-bit recon copy into `pcs->ccso_ext_rec_y`
   (`extend_ccso_border()`). 8-bit encodes copy it from the 8-bit recon into
   `pcs->ccso_ext_rec_y8` (`extend_ccso_border_lbd()`).
2. CDEF is decided and applied (see [CDEF Appendix](Appendix-CDEF.md)). For
   8-bit encodes, the CDEF output is written back to the 8-bit recon and the
   16-bit CDEF copies are freed before CCSO.
3. `enc_ccso.c: svt_av2_ccso_search_and_frame()`:
    - runs `pickccso.c: ccso_search()`. The search reads the post-CDEF recon
      and the source in place: the CDEF 16-bit copies for 10-bit encodes, the
      8-bit recon and source pictures for 8-bit encodes;
    - applies the result: `ccso.c: ccso_frame()` filters the 16-bit copy,
      which is then written back to the recon picture (10-bit encodes), and
      `ccso_frame_lbd()` filters the 8-bit recon in place (8-bit encodes).
4. The CCSO parameters and unit maps are stored in the CcsoInfo of the current
   frame buffer, so later frames can reuse them. The per-buffer unit maps are
   allocated once (`svt_aom_ccso_alloc_frame_info()`).

**Dependency on CDEF.** CCSO runs inside the CDEF step. It runs only when CDEF
is searched for the picture (`seq_header.cdef_level` and `pcs->cdef_level`
non-zero). When CDEF is off for a picture, CCSO is off too, and later frames
cannot reuse its parameters. <!-- REVIEW: CCSO is independent of CDEF in the spec; is this coupling intended? -->
When CDEF is searched and CCSO is enabled for the picture, CDEF is always
applied before the CCSO search (see the CDEF appendix), so CCSO is searched
on the post-CDEF samples, also on non-reference pictures.

### Search

`ccso_search()` searches the chroma planes first (U, then V, with the RD
multiplier scaled by 7/8), then luma. With `ccso_luma_bypass`, luma is searched
only if a chroma plane enabled CCSO.

For each plane, `derive_ccso_filter()` runs these steps:

1. It measures the distortion without CCSO, per unit
   (`compute_distortion()`).
2. It goes through the candidate parameters, in one of two orders:
   - **Ranked search** (`ccso_ranked_search`, ported from libavm PR #5674):
     `ccso_param_search()` takes the (band-only, `ccso_scale_idx`,
     `ccso_ext_filter`, `ccso_quant_idx`, `ccso_edge_clf`) combinations from
     a table ranked by their expected gain (`ccso_ranked_params_lut`, 221
     entries). The table depends on the frame q-index (below 135, below 185,
     or above, +48 at 10-bit). The search stops after
     `ccso_terminate_search_luma_pass_count` (luma) or
     `ccso_terminate_search_chroma_pass_count` (chroma) consecutive entries
     that do not lower the best cost by at least 0.01% of the cost without
     CCSO. In edge mode, only the `ccso_max_band_log2` values set in
     `ccso_eo_band_mask` are tested.
   - **Nested search** (the other levels): nested loops over all the
     parameters:
     - `ccso_scale_idx` 0-3;
     - band-only or edge mode;
     - for edge mode: `ccso_ext_filter` 0-6, `ccso_quant_idx` 0-3 and
       `ccso_edge_clf` 0-1 (`edge_clf` 1 is skipped when the quantizer step
       is 0);
     - `ccso_max_band_log2`: 0-6 for band-only, 0-3 for edge mode.

   For edge mode, the edge classes of the luma samples are computed once per
   (scale, filter position, quantizer, classifier) (`ccso_derive_src_info()`), and
   the per-class error and count of each unit are accumulated
   (`ccso_pre_compute_class_err()`, `ccso_pre_compute_class_err_bo()`).
3. For each candidate, it evaluates new parameters. When `ccso_param_reuse` is
   set in an inter frame, it also tries each reference frame with CCSO on that
   plane:
    - its unit map with the new parameters (`sb_reuse_ccso`), when the frame
      and unit sizes allow it;
    - its parameters (`reuse_ccso`), with or without its unit map, only when
      they equal the current candidate.

   References that share a reuse root (`reuse_root_ref`) are tried once.
4. New parameters are trained iteratively, for up to `CCSO_MAX_ITERATIONS`
   (15) rounds:
    - `derive_lut_offset()` picks the offset of each class from the
      `Ccso_Offset` table;
    - with `ccso_dist_from_stats` (set at every level), the distortion of
      each unit after filtering is computed from the class statistics, without
      filtering the plane (`dist_from_class_stats()`): the unfiltered
      distortion plus offset * (offset * count - 2 * error) of every class.
      It is exact except where the filter clips a sample to the pixel range.
      Without it, the plane is filtered and the distortion measured;
    - `derive_blk_md()` turns each unit on or off by RD cost, including the
      `ccso_blk` symbol cost from the frame CDFs;
    - the loop stops when the cost no longer improves.
5. It keeps the candidate with the lowest RD cost, and keeps CCSO on for the
   plane only if it beats the cost without CCSO.

Speed features of the nested search, all added by SVT-AV2:

- **`ccso_early_termination`.**
    - Level 1 evaluates band-only before edge mode, so the search has a finite
      bound early. After each (filter position, quantizer, classifier)
      combination, if the best cost did not improve by more than 0.1%, a miss
      is counted. After 3 consecutive misses, the search skips to the next
      (scale, mode) pair.
    - Level 2 also ends the plane search as soon as a band-count candidate does
      not improve the best cost found before the current combination by more
      than 0.1%.
- **`ccso_max_band_candidates`** ends the plane search after this many
  band-count candidates (32 at levels 3 and 4, 8 at levels 5 and 6).
- **`ccso_reuse_bo_class_stats`** gathers the band-only statistics once, at 64
  bands, and sums them for the coarser band counts. The result is bit-exact.

The ranked search runs without `ccso_early_termination`, `ccso_luma_bypass`
and `ccso_max_band_candidates`.

### Control tokens/flags

CCSO has no command line token.

##### Table 1. Control flags for CCSO.

| **Flag**                                  | **Level (Sequence/Picture)** | **Description**                                                                                              |
| ----------------------------------------- | ---------------------------- | ------------------------------------------------------------------------------------------------------------ |
| `enable_ccso`                             | Sequence                     | 1 when the CCSO level of the preset is non-zero (`av2_fill_sequence_header_defaults()`).                     |
| `ccso_unit_matches_sb_size`               | Sequence                     | 0: the unit size follows the tile alignment. With the single-tile layout of SVT-AV2, units are 256x256 luma. |
| `ccso_ctrls.enabled`                      | Picture                      | Runs the CCSO search and filter for the picture.                                                             |
| `ccso_early_termination`                  | Picture                      | 0, 1 or 2 (section 2).                                                                                       |
| `ccso_luma_bypass`                        | Picture                      | Searches luma only if a chroma plane enabled CCSO.                                                           |
| `ccso_param_reuse`                        | Picture                      | Evaluates `reuse_ccso` / `sb_reuse_ccso` from the references.                                                |
| `ccso_reuse_bo_class_stats`               | Picture                      | Reuses the 64-band statistics for coarser band counts.                                                       |
| `ccso_max_band_candidates`                | Picture                      | Maximum number of band-count candidates per plane (0: no limit).                                             |
| `ccso_ranked_search`                      | Picture                      | 1: ranked parameter search, 0: nested search.                                                                |
| `ccso_terminate_search_luma_pass_count`   | Picture                      | Ranked search, luma: stop after this many entries without gain (0: search the whole table).                  |
| `ccso_terminate_search_chroma_pass_count` | Picture                      | Same for the chroma planes.                                                                                  |
| `ccso_eo_band_mask`                       | Picture                      | Ranked search: bit n set tests `ccso_max_band_log2` = n in edge mode (15: all).                              |
| `skip_top_layers`                         | Picture                      | No CCSO on this many top temporal layers (2 at level 5, 3 at level 6).                                       |
| `ccso_dist_from_stats`                    | Picture                      | Training distortion from the class statistics instead of a filtered plane (1 at every level).                |
| `SHUT_CCSO`                               | Build                        | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it forces the CCSO level to 0.                            |

## 3. Optimization of the algorithm

`enc_mode_config.c: svt_aom_set_ccso_ctrls()` turns the level into the signals
of Table 2. The level comes from `svt_aom_get_ccso_level_default()` (random
access, and low delay, which is experimental) or
`svt_aom_get_ccso_level_allintra()` (all intra, experimental). Presets above
M5 are mapped to M5.

##### Table 2. CCSO levels.

| **Level** | **enabled** | **ranked_search (luma / chroma pass count, eo_band_mask)** | **early_termination** | **luma_bypass** | **param_reuse** | **reuse_bo_class_stats** | **max_band_candidates** | **skip_top_layers** |
| --------- | ----------- | ---------------------------------------------------------- | --------------------- | --------------- | --------------- | ------------------------ | ----------------------- | ------------------- |
| 0         | 0           | -                                                          | -                     | -               | -               | -                        | -                       | -                   |
| 1         | 1           | 1 (16 / 32, 15: all)                                       | 0                     | 0               | 1               | 1                        | 0                       | 0                   |
| 2         | 1           | 1 (8 / 16, 9: `ccso_max_band_log2` 0 and 3)                | 0                     | 0               | 1               | 1                        | 0                       | 0                   |
| 3         | 1           | 0                                                          | 1                     | 1               | 1               | 1                        | 32                      | 0                   |
| 4         | 1           | 0                                                          | 2                     | 1               | 1               | 1                        | 32                      | 0                   |
| 5         | 1           | 0                                                          | 2                     | 1               | 1               | 1                        | 8                       | 2                   |
| 6         | 1           | 0                                                          | 2                     | 1               | 1               | 1                        | 8                       | 3                   |

`skip_top_layers` N > 0 turns CCSO off on the top N temporal layers
(`svt_aom_set_ccso_ctrls()` clears the controls when
`temporal_layer_index + N > hierarchical_levels`).

##### Table 3. CCSO level per preset.

| **Configuration**         | **MRVS** | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3**                           | **M4**                           | **M5**  |
| ------------------------- | -------- | ------- | ------ | ------ | ------ | ------ | -------------------------------- | -------------------------------- | ------- |
| Random access / low delay | 1        | 1       | 2      | 2      | 4      | 4      | 4 (base layer), 5 (other layers) | 4 (base layer), 5 (other layers) | 6       |
| All intra                 | 3        | 3       | 3      | 3      | 4      | 4      | 4                                | 0 (off)                          | 0 (off) |

Other rules:

- In all intra, MRVS, MRS and MR are mapped to M0.
- At M3 and M4, level 5 turns CCSO off on the two highest temporal layers.
  At M5, level 6 turns it off on the three highest temporal layers.
- In all intra, CCSO is off at M4 and M5, and `enable_ccso` is 0 in the
  sequence header.
- With `--tune 5` (VMAF), CCSO is off on the highest temporal layer.
- CCSO is also off on any picture where CDEF is off (section 2), and on a
  picture coded as TIP output without a normal encode (TIP-first, see
  [Appendix-TIP.md](Appendix-TIP.md)).
- The levels do not depend on the chroma format: 4:2:2 and 4:4:4 use CCSO
  at the same levels as 4:2:0.
- The levels do not depend on the bit depth. 10-bit encodes run CCSO on
  16-bit samples, 8-bit encodes on 8-bit samples, with 8-bit versions of the
  classification and filter kernels (C and AVX2). The 8-bit kernels give the
  same output as the 16-bit ones (`test/AvmLbdCcsoTest.cc`).

## 4. Signaling

##### Table 4. CCSO syntax written by SVT-AV2.

| **Syntax element**                                   | **Level** | **Value written by SVT-AV2**                                                                           |
| ---------------------------------------------------- | --------- | ------------------------------------------------------------------------------------------------------ |
| `enable_ccso`                                        | Sequence  | 1 at the presets in Table 3 where the level is non-zero                                                |
| `ccso_unit_matches_sb_size`                          | Sequence  | 0                                                                                                      |
| `ccso_frame_flag`                                    | Frame     | 1 when at least one plane uses CCSO                                                                    |
| `ccso_planes[plane]`                                 | Frame     | Per-plane decision of the search                                                                       |
| `reuse_ccso`, `sb_reuse_ccso`                        | Frame     | Inter frames only, from the search                                                                     |
| `ccso_ref_idx`                                       | Frame     | Reference index when one of the reuse flags is set (present when more than one reference is available) |
| `ccso_bo_only`, `ccso_scale_idx`                     | Frame     | Chosen mode and scale, when the parameters are not reused                                              |
| `ccso_quant_idx`, `ccso_ext_filter`, `ccso_edge_clf` | Frame     | Edge mode only. `ccso_edge_clf` is present when the quantizer step is non-zero.                        |
| `ccso_max_band_log2`                                 | Frame     | 3 bits in band-only mode, 2 bits in edge mode                                                          |
| `ccso_offset_idx`                                    | Frame     | One truncated-unary index per (band, class0, class1)                                                   |
| `ccso_blk`                                           | Block     | Per plane and CCSO unit, when `sb_reuse_ccso` is 0 (`entropy_coding.c: write_ccso()`)                  |

`encode_ccso()` in `avm_bitstream.c` writes the frame syntax.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file**                    | **Origin**                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/ccso.c`      | Ported from libavm `av2/common/ccso.c`.                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `avm_compat/av2/encoder/pickccso.c` | Ported from libavm `av2/encoder/pickccso.c`, with the search refactors up to libavm 9c72cb56a7 and the ranked parameter search of libavm PR #5674. SVT-AV2 kept the nested search of libavm before 32383acba for the other levels, and added the chroma-first plane order with luma bypass, the early termination levels, the `ccso_param_reuse` switch (always on in libavm), the band-only statistics reuse, the band-candidate limit, and persistent search buffers (`CcsoCtx`). |
| `ASM_AVX2/avm_highbd_ccso_avx2.c`   | Ported from libavm `av2/common/x86/highbd_ccso_avx2.c`. The 8-bit kernels (and their C versions in `ccso.c` and `pickccso.c`) are new in SVT-AV2.                                                                                                                                                                                                                                                                                                                                   |
| `enc_ccso.c`                        | SVT-AV2 original (buffers, integration into the CDEF process, 8-bit path, recon write-back).                                                                                                                                                                                                                                                                                                                                                                                        |
| CCSO levels in `enc_mode_config.c`  | SVT-AV2 original.                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream & Decoding Process Specification v1.0.0, sections 5.18.7.12,
  5.20.10.2, 6.17.7.8 and 7.19. https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software). https://github.com/AOMediaCodec/avm
