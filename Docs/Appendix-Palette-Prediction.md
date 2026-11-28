[Top level](../README.md)

# Palette Prediction

## 1. Description of the algorithm

All section numbers refer to the [AV2 specification v1.0.0][spec].

Palette prediction represents a block with a small set of colors and a map
that gives the color index of each sample. It suits screen content, where
blocks often contain few distinct colors and sharp edges.

In AV2, palette is a luma-only tool. There is no chroma palette.

### Palette mode info

`palette_mode_info()`
([section 5.20.8.1](https://av2.aomedia.org/v1.0.0/index.html#palette_mode_info_syntax))
is present when `allow_screen_content_tools` is 1, the luma mode is
`DC_PRED`, and the block is at least 8x8 and at most 64x64:

- `has_palette_y` signals that the block uses a palette.
- `palette_size_y_minus_2` gives the palette size, 2 to 8 colors.
- **Color cache.** `get_palette_cache()` interleaves the palette colors of the
  above block and the left block. The above palette is not used across a
  64-sample row boundary. For each cache entry, `use_palette_color_cache_y`
  signals whether the entry is reused.
- **Remaining colors.** The first color not taken from the cache is coded
  with `BitDepth` bits. The next ones are coded as increasing deltas with
  `palette_num_extra_bits_y` and `palette_delta_y`. The palette is then
  sorted.

### Color index map

`palette_tokens()`
([section 5.20.8.4](https://av2.aomedia.org/v1.0.0/index.html#palette_tokens_syntax))
codes the map line by line:

- `palette_direction` (1 bit, only when both block dimensions are below 64)
  selects row by row (0) or column by column (1).
- `identity_row_y`, coded per line:
  - 0: each sample is coded.
  - 1: the line has a single color: only its first sample is coded.
  - 2: the line is a copy of the previous line.
- The first sample of the block is coded with `color_index_map_y`. The other
  coded samples use `palette_color_idx_y`, an index into a color order built
  from the left, above and above-left neighbors in the map
  (`get_palette_color_context()`,
  [section 5.20.8.5](https://av2.aomedia.org/v1.0.0/index.html#palette_color_context_function)).
- The map is extended to the samples outside the visible picture.

The prediction is the palette color of each map entry
([section 7.13.4](https://av2.aomedia.org/v1.0.0/index.html#palette_prediction_process)).
Chroma is predicted with the chroma mode coded for the block
(`read_intra_uv_mode()`), which is independent of the palette.

Compared with AV1: no chroma palette, the row/column direction and the
identity-row flags replace the AV1 wavefront scan, and the palette size range
(2 to 8) is unchanged.

## 2. Implementation of the algorithm

### Screen content gating

Palette is only searched in pictures classified as screen content
(`sc_class1`). The classification depends on `--scm`:

| **--scm**   | **Behavior**                                                                                                                                                                                                |
| ----------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0           | `sc_class1` = 0 for all pictures.                                                                                                                                                                           |
| 1           | `sc_class1` = 1 for all pictures.                                                                                                                                                                           |
| 2 (default) | `svt_aom_is_screen_content_antialiasing_aware()` classifies each I picture (see the [anti-aliasing aware screen content detection appendix](Appendix-Antialiasing-Aware-Screen-Content-Detection-Mode.md)). |

The detection runs in the picture analysis process (in picture decision
with `--lp 1`). Only the result of I pictures is used: other pictures take
the class of the last I picture (`pd_process.c: perform_sc_detection()`). `--tune` IQ forces
`--scm 2` (`enc_handle.c`).

Per picture, `svt_aom_sig_deriv_multi_processes_default()`
(`enc_mode_config.c`; `svt_aom_sig_deriv_multi_processes_allintra()` in all
intra) sets `palette_level` and the frame flag
`allow_screen_content_tools = (palette_level != 0) || allow_intrabc`. The
entropy coder may later clear `allow_intrabc` when no block uses IntraBC
(see the [IntraBC appendix](Appendix-Intra-Block-Copy.md)), but it does not
change `allow_screen_content_tools`. In 8-bit encodes, and in 10-bit encodes
at MRS to M1, the palette level is nonzero in every screen content picture at
MRS to M4. At M5 (random access and low delay), it is nonzero only in the I
pictures. In 10-bit encodes at M2 to M5 (all intra: M1 to M5),
`palette_level` is 0 and the flag follows `allow_intrabc`. The flag is also 1
in the I pictures of natural content at MRS to M2 (all intra: M0 and M1),
where IntraBC is on (see the
[IntraBC appendix](Appendix-Intra-Block-Copy.md)) but palette is not
searched.

4:2:2 and 4:4:4 encodes do not use the screen content tools yet: the encoder
forces `--scm 0` (`copy_api_from_app()` in `enc_handle.c`) and turns IntraBC
off, so `palette_level` and `allow_screen_content_tools` are 0
(`CHKN_UV422_TEMP` in `pd_process.c`).

### Candidate injection

`generate_md_stage_0_cand()` (`mode_decision.c`) calls
`inject_palette_candidates()` when:

- `md_palette_level` is nonzero (it is 0 in PD pass 0), and
- `av2_allow_palette()` accepts the block (8x8 to 64x64,
  `allow_screen_content_tools` = 1).

`inject_palette_candidates()` takes the regular `DC_PRED` candidate of the
block as the template (no palette candidate is injected if there is none) and
calls `svt_av2_search_palette_luma()` (`avm_compat/av2/encoder/palette.c`) on
the 8-bit source luma, or `svt_av2_search_palette_luma_hbd()` on the 16-bit
source luma (`input_frame16bit`) when MD runs at high bit depth (`hbd_md` = 1).
Both share `search_palette_luma_cands()`:

1. Count the distinct colors of the visible part of the block
   (`svt_av2_count_colors()`; `count_colors_highbd()` in 10-bit). Stop if
   there are fewer than 2 or more than 64. In 10-bit, this check counts the
   colors of the 8 most significant bits, as libavm does; the histogram used
   for the dominant colors has the full 10-bit values.
2. Get the color cache of the block (`av2_get_palette_cache()`).
3. **Dominant colors.** Take the `max_n` = min(colors, 8) most frequent
   colors. For each palette size n from `max_n` down to 2, in steps of
   `dominant_color_step`, use the n most frequent colors as the palette.
4. **K-means.** For each palette size n from `max_n` down to 2, in steps of
   `kmean_color_step`, start from n centroids evenly spread between the
   smallest and largest sample values and run `av2_k_means()` (at most 50
   iterations). With exactly 2 colors, the centroids are the two values. Each
   centroid within `4 << (bit_depth - 8)` of a cache color is replaced by that
   color (`optimize_palette_colors()`).
5. For each palette, remove duplicate colors (`av2_remove_duplicates()`),
   drop it if fewer than 2 colors remain, compute the color map
   (`av2_calc_indices()`) and extend it to the full block
   (`extend_palette_color_map()`).

With `coarse_sweep`, both searches go up from a start size
(`pal_coarse_start_n`) in steps of 3 instead of going down. Up to
`MAX_PAL_CAND` = 14 candidates are produced (7 per search). Each candidate is
a copy of the `DC_PRED` candidate with its `palette_mode_info` and an index
into the per-block map array `ctx->palette_cand_map`. Palette candidates form
`CAND_CLASS_3` and go through MDS0 to MDS3 like the other intra classes
(see the [intra prediction appendix](Appendix-Intra-Prediction.md)).

### Prediction, rate and coding

- `svt_av2_intra_prediction()` (`enc_intra_prediction.c`) points
  `xd->plane[0].color_index_map` at the map of the candidate. The palette
  branch of `av2_predict_intra_block()` / `av2_predict_intra_block_lbd()`
  (`recon_intra.c`) writes the palette colors.
- `palette_y_rate()` (`rd_cost.c`) adds the `has_palette_y` rate, the palette
  size rate, the first map index, the color rate with the cache
  (`av2_palette_color_cost_y()`) and the map rate (`av2_cost_color_map()`,
  the cheaper of the two directions).
- FSC is also evaluated for palette candidates (see the
  [FSC appendix](Appendix-Forward-Skip-Coding.md)). The chroma mode of a
  palette candidate is the `UV_DC_PRED` of its template, and it goes through
  the CfL/MHCCP search in MDS3.
- When a palette candidate is selected,
  `svt_aom_product_full_mode_decision()` (`mode_decision.c`) copies its map to
  the block and tokenizes it with `av2_tokenize_color_map()`
  (`avm_compat/av2/encoder/tokenize.c`), which picks the direction with the
  lower cost.
- `write_palette_mode_info()` and `pack_map_tokens()` (`entropy_coding.c`)
  write the palette and the map tokens.

### Control tokens/flags

##### Table 1. Control tokens and flags for palette prediction.

| **Signal**                   | **Level / values**   | **Description**                                                                                     | **Where set**                                                                           |
| ---------------------------- | -------------------- | --------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------- |
| `--scm`                      | Command line, 0 to 2 | Screen content mode (see above). Default 2.                                                         | `enc_settings.c`, `enc_handle.c`                                                        |
| `sc_class1`                  | Picture, 0/1         | Screen content class of the picture.                                                                | `pic_analysis_process.c`, `pd_process.c`                                                |
| `palette_level`              | Picture, 0 to 4      | Sets `PaletteCtrls`. 0 when `sc_class1` is 0, and in 10-bit encodes above M1 (all intra: above M0). | `enc_mode_config.c: svt_aom_sig_deriv_multi_processes_default()`, `set_palette_level()` |
| `allow_screen_content_tools` | Frame, 0/1           | `palette_level != 0` or `allow_intrabc`.                                                            | same as above                                                                           |
| `md_palette_level`           | Block (MD context)   | `palette_level`, or 0 in PD pass 0.                                                                 | `svt_aom_sig_deriv_enc_dec_default()`                                                   |
| `force_screen_content_tools` | Sequence, 2          | `seq_choose_screen_content_tools` = 1: the frame flag is signaled per frame.                        | `resource_coordination_process.c: av2_fill_sequence_header_defaults()`                  |

## 3. Optimization of the algorithm

##### Table 2. Palette levels (`set_palette_level()`).

| **Level** | **dominant_color_step** | **kmean_color_step** | **coarse_sweep** | **Description**                                |
| --------- | ----------------------- | -------------------- | ---------------- | ---------------------------------------------- |
| 0         | -                       | -                    | -                | Off                                            |
| 1         | 1                       | 1                    | 0                | All sizes, both searches (up to 14 candidates) |
| 2         | 2                       | 1                    | 0                | Every second size for the dominant colors      |
| 3         | 1                       | 1                    | 1                | Coarse sweep (steps of 3) for both searches    |
| 4         | off                     | 1                    | 1                | K-means only, coarse sweep                     |

##### Table 3. Palette level per supported preset (screen content pictures).

| **Mode**                          | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5**                             |
| --------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ---------------------------------- |
| Random access / low delay, 8-bit  | 1       | 1      | 1      | 1      | 1      | 1      | 1      | 2 (I pictures), 0 (other pictures) |
| Random access / low delay, 10-bit | 1       | 1      | 1      | 1      | 0      | 0      | 0      | 0                                  |
| All intra (experimental), 8-bit   | as M0   | as M0  | 1      | 1      | 1      | 1      | 1      | 1                                  |
| All intra (experimental), 10-bit  | as M0   | as M0  | 1      | 0      | 0      | 0      | 0      | 0                                  |

At MRS to M4 the level is the same for all picture types. Pictures with
`sc_class1` = 0 use level 0. In all intra, MRS and MR are mapped to M0.

### Bit depth

In 10-bit encodes, palette is only searched at MRS to M1: the palette level is
0 above M1 (`svt_aom_sig_deriv_multi_processes_default()`), and above M0 in
all intra (`svt_aom_sig_deriv_multi_processes_allintra()`). Where it is on, the
search runs on the 16-bit source (`svt_av2_search_palette_luma_hbd()`) and
uses the same levels as in 8-bit. At M2 to M5, a 10-bit screen content picture that uses
IntraBC still has `allow_screen_content_tools` = 1, so `has_palette_y` = 0 is
coded for every eligible `DC_PRED` block.

## 4. Signaling

| **Syntax element**                                                                                                                        | **Level**                                                                                  | **Value written by SVT-AV2**             |
| ----------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------ | ---------------------------------------- |
| `seq_choose_screen_content_tools`                                                                                                         | Sequence ([5.4.7](https://av2.aomedia.org/v1.0.0/index.html#sequence_scc_config_syntax))   | 1                                        |
| `seq_choose_integer_mv`                                                                                                                   | Sequence                                                                                   | 1                                        |
| `allow_screen_content_tools`                                                                                                              | Frame ([5.18.3.3](https://av2.aomedia.org/v1.0.0/index.html#screen_content_params_syntax)) | `palette_level != 0` or `allow_intrabc`  |
| `force_integer_mv`                                                                                                                        | Frame                                                                                      | 0 when `allow_screen_content_tools` is 1 |
| `has_palette_y`, `palette_size_y_minus_2`, `use_palette_color_cache_y`, `palette_colors_y`, `palette_num_extra_bits_y`, `palette_delta_y` | Block ([5.20.8.1](https://av2.aomedia.org/v1.0.0/index.html#palette_mode_info_syntax))     | From the selected candidate              |
| `palette_direction`, `identity_row_y`, `color_index_map_y`, `palette_color_idx_y`                                                         | Block ([5.20.8.4](https://av2.aomedia.org/v1.0.0/index.html#palette_tokens_syntax))        | From `av2_tokenize_color_map()`          |

`allow_screen_content_tools` and `force_integer_mv` are written by
`write_screen_content_params()` (`avm_bitstream.c`).

## 5. Code provenance

| **SVT-AV2 file / function**                                                                                                                                                                         | **Origin**                                                                                                                                                                                       |
| --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `Source/Lib/Codec/avm_compat/av2/encoder/palette.c`: `av2_remove_duplicates()`, `av2_index_color_cache()`, `av2_palette_color_cost_y()`, `extend_palette_color_map()`, `optimize_palette_colors()`  | libavm `av2/encoder/palette.c`                                                                                                                                                                   |
| `Source/Lib/Codec/avm_compat/av2/encoder/palette.c`: `svt_av2_search_palette_luma()`, `svt_av2_search_palette_luma_hbd()`, `search_palette_luma_cands()`, `count_colors_highbd()`, `palette_rd_y()` | SVT-AV2 original. It replaces libavm's `av2_rd_pick_palette_intra_sby()` (kept commented out) and produces MD candidates instead of running RD inside the search, like SVT-AV1's palette search. |
| `Source/Lib/Codec/avm_compat/av2/encoder/palette.h`, `k_means_template.h`                                                                                                                           | libavm `av2/encoder/palette.h`, `k_means_template.h`                                                                                                                                             |
| `Source/Lib/Codec/avm_compat/av2/encoder/tokenize.c` (`av2_tokenize_color_map()`, `av2_cost_color_map()`)                                                                                           | libavm `av2/encoder/tokenize.c`; SVT-AV2 skips the direction-1 cost when the direction is not allowed                                                                                            |
| `Source/Lib/Codec/avm_compat/av2/common/pred_common.c` (`av2_get_palette_cache()`), `avm_compat/av2/common/entropymode.c` (`av2_get_palette_color_index_context()`)                                 | libavm `av2/common/pred_common.c`, `av2/common/entropymode.c`                                                                                                                                    |
| `Source/Lib/Codec/recon_intra.c` (palette branch of `av2_predict_intra_block()`)                                                                                                                    | libavm `av2/common/reconintra.c`; the 8-bit branch is an SVT-AV2 addition                                                                                                                        |
| `Source/Lib/Codec/entropy_coding.c` (`write_palette_mode_info()`, `write_palette_colors_y()`, `pack_map_tokens()`)                                                                                  | SVT-AV1 file; these writers are ported from libavm `av2/encoder/bitstream.c`                                                                                                                     |
| `Source/Lib/Codec/rd_cost.c: palette_y_rate()`                                                                                                                                                      | SVT-AV2 code after the palette terms of libavm `av2/encoder/intra_mode_search_utils.h: intra_mode_info_cost_y()`                                                                                 |
| `Source/Lib/Codec/pic_analysis_process.c: svt_av2_count_colors()`                                                                                                                                   | SVT-AV1 color counting, also used by screen content detection                                                                                                                                    |
| `Source/Lib/Codec/mode_decision.c: inject_palette_candidates()`, `enc_mode_config.c: set_palette_level()`                                                                                           | SVT-AV1 framework adapted to AV2. `dominant_color_step` and `kmean_color_step` come from SVT-AV1; `coarse_sweep` is SVT-AV2.                                                                     |

## Notes

- 10-bit encodes use palette at MRS to M1 only (all intra: M0; section 3).
- 4:2:2 and 4:4:4 encodes do not use palette yet (section 2).
- The palette search uses the source samples and does not run RD inside the
  search. The RD decision is made by MD.
- The figures of the AV1-era version of this appendix (wavefront scan) do not
  apply to AV2 and were removed.

## References

- [AV2 specification v1.0.0][spec]
- libavm (AV2 reference software): https://github.com/AOMediaCodec/avm,
  tag v1.0.0

[spec]: https://av2.aomedia.org/v1.0.0/index.html
