[Top level](../README.md)

# Loop Restoration Filter Appendix

## 1. Description of the algorithm

Loop restoration (LR) is the last in-loop filter stage of AV2
([7.2](https://av2.aomedia.org/v1.0.0/index.html#decode_frame_wrapup_process)).
It filters the output of CDEF and CCSO with filters chosen per restoration
unit (RU). The guided detail filter (GDF) is applied in the same process
([GDF Appendix](Appendix-GDF.md)). The process is specified in
[7.20](https://av2.aomedia.org/v1.0.0/index.html#loop_restoration_process).

AV2 replaced both AV1 restoration tools. The separable Wiener filter and the
self-guided filter (SGRPROJ) do not exist in AV2. The restoration types are
`RESTORE_NONE`, `RESTORE_PC_WIENER`, `RESTORE_WIENER_NONSEP` and
`RESTORE_SWITCHABLE`
([6.17.7.7](https://av2.aomedia.org/v1.0.0/index.html#loop_restoration_params_semantics)).

**Stripes.** Filtering works in stripes 64 luma rows high, offset upwards by 8
rows. Inside the current stripe, samples come from the CDEF/CCSO output.
Outside it, samples come from the deblocked frame, and at most two rows above
and below are used
([7.20.2](https://av2.aomedia.org/v1.0.0/index.html#get_source_sample_process)).

### Non-separable Wiener filter (`RESTORE_WIENER_NONSEP`)

The filter is described in
[7.20.3](https://av2.aomedia.org/v1.0.0/index.html#ns_wiener_filter_process).

- **Shape.** It is a 2-D, point-symmetric, non-separable filter applied to the
  differences between the neighbors and the center sample. Luma uses 32 taps
  (16 coefficients, `Wiener_Ns_Config_Y`). Chroma uses 12 chroma taps
  (6 coefficients). The chroma filter can also add 12 taps on the co-located,
  downsampled luma (cross-component), for up to 18 chroma coefficients.
- **Coefficients per RU.** Each RU has its own coefficients. They are coded
  against a bank of the last `LR_BANK_SIZE` (4) filters (`use_bank`), can be
  merged with a previous filter (`merged_param`), and can drop subsets of taps
  (`wiener_ns_length`)
  ([5.20.10.6](https://av2.aomedia.org/v1.0.0/index.html#read_wiener_ns_syntax)).
- **Frame filters.** Alternatively, the coefficients are sent once in the
  frame header (`frame_filters_on`). For luma, the frame filters can have 1 to
  16 classes (`num_filter_classes_idx`). Each pixel takes the filter of its
  class, given by the pixel classification of PC-Wiener.
- **Temporal prediction.** The frame filters can be copied from a reference
  frame (`temporal_pred_flag`, `rst_ref_pic_idx`). Chroma can take the filters
  of the other chroma plane of the reference.
- **Match index.** When the frame filters are coded, each class first codes a
  match index into a dictionary. The dictionary holds the previous classes,
  the reference frame filters and the PC-Wiener filters translated into
  Wiener coefficients.

### Pixel-classified Wiener filter (`RESTORE_PC_WIENER`)

The filter is described in
[7.20.4](https://av2.aomedia.org/v1.0.0/index.html#pc_wiener_filter_process).
It is luma only, and it has no coefficient side information.

- **Classes.** Each 4x4 block gets a class from local Laplacian features
  (vertical, diagonal, anti-diagonal) summed over a window, and from the
  transform-skip map. The features are adjusted by `base_q_idx` and mapped
  through `Pc_Wiener_Lut_To_Class`.
- **Filters.** The class selects a fixed, trained filter from
  `Pc_Wiener_Filters`. The filter set is chosen by `base_q_idx`
  (`get_filter_set_index()`).
- **Chroma.** `lr_tools_disable[1][RESTORE_PC_WIENER]` is always 1, so chroma
  never uses PC-Wiener.

### Switchable and unit sizes

- **Switchable.** With `RESTORE_SWITCHABLE`, each RU picks one of the enabled
  tools or none (`flex_restoration_type`)
  ([5.20.10.5](https://av2.aomedia.org/v1.0.0/index.html#read_loop_restoration_unit_syntax)).
  Switchable needs more than one enabled tool, so in practice it applies to
  luma only.
- **Unit sizes.** The RU size is coded per frame, separately for luma and
  chroma (`lr_luma_use_half_size`, `lr_luma_use_max_size`,
  `lr_luma_use_quarter_size` and the chroma equivalents)
  ([5.18.7.11](https://av2.aomedia.org/v1.0.0/index.html#loop_restoration_params_syntax)).
  The luma size is 64 to 512 samples, limited by the superblock size. RUs must
  not cross internal tile boundaries.
- **Tool set.** The sequence header enables or disables each tool per
  component (`lr_tools_disable`)
  ([5.4.10](https://av2.aomedia.org/v1.0.0/index.html#sequence_filter_config_syntax)).

## 2. Implementation of the algorithm

### Process and data flow

LR runs in the restoration process (`rest_process.c: svt_aom_rest_kernel_iter()`),
after the CDEF process and before entropy coding.

- **Segments.** The CDEF process posts one task per restoration segment
  (`enc_handle.c: set_segments_numbers()`). The per-segment LR search was
  removed, so the segments are only counted. When the last one arrives, that
  thread runs the whole-frame LR search, the LR apply and GDF under
  `rest_search_mutex`. LR is single-threaded per picture, and several pictures
  can run in parallel.
- **Stripe context.** The deblocked rows at the stripe boundaries are saved at
  the end of the DLF process, and the CDEF rows at the frame top and bottom
  edges at the end of the CDEF process
  (`enc_rest.c: svt_av2_loop_restoration_save_boundary_lines()`).
- **Transform-skip map.** EncDec records the transform-skip map used by the
  PC-Wiener classifier per 4x4 block, the same way the decoder builds it
  (`coding_loop.c` calls `enc_rest.c: svt_aom_lr_set_block_txskip()`).

When `pcs->enable_restoration` is set, the steps are:

1. `enc_rest.c: svt_aom_lr_build_shadows()` builds padded 16-bit copies of the
   post-CDEF/CCSO recon and of the source.
2. `enc_rest.c: svt_av2_lr_search()`:
    - sets the RU size limits (`restoration.c: set_restoration_unit_size()`)
      and the tool list of each plane from `lr_tools_disable_mask`
      (`av2_set_lr_tools()`);
    - maps the WN level to the search options (`LOOP_FILTER_SPEED_FEATURES`);
    - allocates the scratch buffers and the frame-filter dictionary, and
      translates the PC-Wiener filters into Wiener coefficients
      (`translate_pcwiener_filters_to_wienerns()`);
    - runs `pickrst.c: av2_pick_filter_restoration()`, which fills
      `cm->rst_info`.
3. `enc_rest.c: svt_av2_lr_frame()` applies the result with
   `restoration.c: av2_loop_restoration_filter_frame()` and writes the copy
   back to the recon picture. Before filtering, it copies the frame filters
   into every RU that uses them, as the decoder does. The apply runs only when
   the recon is needed: the picture is a reference, recon output or statistics
   are on, TIP direct output is possible, or the sequence enables GDF (the GDF
   search reads the LR output).
4. GDF search and apply (see the GDF appendix). The shadows are then freed.

When LR is off for the picture, `frame_restoration_type` is set to
`RESTORE_NONE` for all planes. A picture coded as TIP output without a normal
encode (TIP-first, see [Appendix-TIP.md](Appendix-TIP.md)) has LR and GDF
off.

**Tune VQ.** With `--tune 0`, `md_config_process.c` turns LR off for frames
detected as noisy (`is_noise_level`).

### Search

`av2_pick_filter_restoration()` searches Y, U, then V
(`search_plane_restoration()`). Chroma is skipped when `avm_search_chroma` is
0, or with `avm_chroma_base_only` on pictures above temporal layer 0
(`enc_rest.c`). For each plane:

1. **RU sizes.** Each RU size is tried, doubling from the minimum to the
   maximum (`search_unit_size()`). V uses the size chosen for U.
2. **Restoration types.** For each size, each restoration type is evaluated:
   `RESTORE_NONE`, `RESTORE_PC_WIENER`, `RESTORE_WIENER_NONSEP`, and
   `RESTORE_SWITCHABLE` when the plane has more than one RU.
    - `RESTORE_PC_WIENER` always runs for luma, because it builds the pixel
      classification that the Wiener frame filters use. For chroma its result
      is discarded.
    - For `RESTORE_WIENER_NONSEP`, the statistics (`compute_stats_for_wienerns_filter()`)
      are gathered per RU and per class.
3. **Frame filters** (`find_optimal_num_classes_and_frame_filters()`):
    - The number of classes is tried in the order 16, 12, 8, 6, 4, 3, 2, 1
      (luma; chroma has 1 class). The statistics are merged down to each
      count. With `avm_stat_class_search`, every count is first evaluated in
      the statistics domain, without filtering the frame, and only the
      winning count is then evaluated by filtering.
    - For each count, `optimize_frame_filters_for_target_classes()` solves the
      filters from the statistics and turns each RU on or off by cost. It then
      retries with only the best 90%, 80%, … 10% of the RUs, keeping the best
      result.
    - `optimize_frame_filters_with_rounding()` then refines the quantized
      coefficients.
    - Each reference whose frame filters can be used (temporal prediction) is
      also evaluated. The cheapest option is kept. With
      `avm_use_ref_frame_filters`, when a reference has frame filters for the
      plane, only the reference filters are evaluated and the class-count
      search is skipped.
4. **Per-RU filters** (`search_wienerns_visitor()`). The
   `RESTORE_WIENER_NONSEP` and `RESTORE_SWITCHABLE` costs are first computed
   with per-RU filters. Each RU solves its own filter, and
   `finer_tile_search_wienerns()` refines it (bounded by
   `wienerns_refine_iters`) and tries the bank and merge options. With
   `avm_stat_merge_eval` and single-class statistics, the merge candidates
   are evaluated in the statistics domain, calibrated with the SSE of the
   RU's own filter.
5. **Frame filters vs per-RU filters.** When evaluating `RESTORE_SWITCHABLE`,
   if the frame-filter cost is lower than both the switchable cost and the
   best cost so far, `replace_with_frame_filters()` re-runs both types with the
   frame filters and keeps the cheaper one. The frame filters can therefore
   only be selected on planes where switchable is evaluated: luma with more
   than one RU. Chroma and single-RU luma always use per-RU filters, so
   `frame_filters_on` and temporal prediction are never used for chroma. This
   is the same as in libavm.
6. **Decision.** The (size, type) with the lowest RD cost is kept, and the RU
   decisions are stored in `rsi->unit_info`. `adjust_frame_rtype()` then
   replaces `RESTORE_SWITCHABLE` with the only tool used when the RUs use
   fewer than two tools.

The distortion is the SSE against the source. The rates come from the frame
CDFs (`svt_av2_fill_lr_rates()`) and from the coefficient bit counts.

### Tools enabled by SVT-AV2

`av2_fill_sequence_header_defaults()` sets `lr_tools_disable_mask[0] = 0` and
`lr_tools_disable_mask[1] = DEF_UV_LR_TOOLS_DISABLE_MASK`:

- **Luma.** PC-Wiener, non-separable Wiener and switchable.
- **Chroma.** Non-separable Wiener only. PC-Wiener is disabled for chroma by
  the spec, and with a single tool `av2_set_lr_tools()` also disables
  switchable.

### Control tokens/flags

##### Table 1. Control flags for loop restoration.

| **Flag**                                              | **Level (Sequence/Picture)** | **Description**                                                                                                                                                                                               |
| ----------------------------------------------------- | ---------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| --enable-restoration (`enable_restoration_filtering`) | Sequence                     | -1: preset based (default). 0: off. 1: on where the preset allows it. It cannot enable LR where the WN level is 0 (for example at 8K and above), and does not change the layers skipped by `skip_top_layers`. |
| `seq_header.enable_restoration`                       | Sequence                     | Set in `enc_mode_config.c` from `svt_aom_get_enable_restoration_default()` / `_allintra()`. Also forced to 0 when the width or height is below 64.                                                            |
| `pcs->enable_restoration`                             | Picture                      | `wn_filter_ctrls.enabled`: 1 when the WN level is non-zero and the picture is not in the layers skipped by `skip_top_layers`.                                                                                 |
| `wn_filter_ctrls`                                     | Picture                      | Search options (Table 2), set by `svt_aom_set_wn_filter_ctrls()`.                                                                                                                                             |
| `lr_tools_disable_mask`                               | Sequence                     | Luma 0 (all tools). Chroma: PC-Wiener disabled.                                                                                                                                                               |
| `SHUT_RESTORATION`                                    | Build                        | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it disables LR at the sequence level.                                                                                                                      |

## 3. Optimization of the algorithm

##### Table 2. WN levels (`wn_filter_ctrls`).

| **Level** | **enabled** | **search_chroma** | **refine_iters** | **forced_ru_size** | **reduce_ru_size_by_pyr (+drop_low)** | **fast_frame_filter_opt** | **skip_frame_filter_rounding** | **skip_top_layers** | **stat_class_search** | **use_ref_frame_filters, chroma_base_only, stat_merge_eval** |
| --------- | ----------- | ----------------- | ---------------- | ------------------ | ------------------------------------- | ------------------------- | ------------------------------ | ------------------- | --------------------- | ------------------------------------------------------------ |
| 0         | 0           | -                 | -                | -                  | -                                     | -                         | -                              | -                   | -                     | -                                                            |
| 1         | 1           | 1                 | 1                | 0 (all sizes)      | 0                                     | 0                         | 0                              | 0                   | 0                     | 0                                                            |
| 2         | 1           | 1                 | 0                | 0 (all sizes)      | 1                                     | 1                         | 0                              | 0                   | 0                     | 0                                                            |
| 3         | 1           | 1                 | 0                | 128                | 1                                     | 1                         | 0                              | 0                   | 0                     | 0                                                            |
| 4         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 0                              | 0                   | 0                     | 0                                                            |
| 5         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 1                              | 1                   | 0                     | 0                                                            |
| 6         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 1                              | 3                   | 1                     | 0                                                            |
| 7         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 1                              | 3                   | 1                     | 1                                                            |
| 8         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 0                              | 0                   | 1                     | 0                                                            |
| 9         | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 1                              | 1                   | 1                     | 0                                                            |
| 10        | 1           | 1                 | 0                | 256                | 1                                     | 1                         | 1                              | 4                   | 1                     | 1                                                            |
| 11        | 1           | 0                 | 0                | 256                | 1                                     | 1                         | 1                              | 4                   | 1                     | 1, 0, 1                                                      |

Level 8 is level 4 with `stat_class_search`, level 9 is level 5 with it, and
level 10 is level 7 with no LR on the top 4 temporal layers. Level 11 is
level 10 without chroma LR (`search_chroma` 0), so the decoder runs no chroma
Wiener filter; it is used with `--fast-decode 2` above 360p.

The signals mean:

- **`refine_iters`**: the number of coefficient refinement passes in
  `finer_tile_search_wienerns()`.
- **`forced_ru_size`**: evaluate a single luma RU size. The value is clamped
  to the allowed range.
- **`fast_frame_filter_opt`**: solve the frame filters once, without the
  retries on subsets of RUs.
- **`skip_frame_filter_rounding`**: skip
  `optimize_frame_filters_with_rounding()`.
- **`stat_class_search`**: pick the number of frame-filter classes in the
  statistics domain (`avm_stat_class_search`).
- **`use_ref_frame_filters`**: reuse the frame filters of a reference when one
  has them, without a class-count search.
- **`chroma_base_only`**: search chroma on temporal layer 0 only.
- **`stat_merge_eval`**: evaluate the per-RU merge candidates in the
  statistics domain.
- **`skip_top_layers`**: no LR on the top N temporal layers. When
  `temporal_layer_index + N > hierarchical_levels` (and
  `hierarchical_levels` > 0), `svt_aom_set_wn_filter_ctrls()` clears all the
  controls, so LR is off for the picture. With N = 1 only the highest layer
  is skipped.
- **`reduce_ru_size_by_pyr`**: drop the largest RU size at pyramid level 3 and
  above, and the smallest at level 5 and above (with `drop_low`). This option
  has no effect in the current code, because `cm->current_frame.pyramid_level`
  is never set and stays 0.

The RU size range (`set_restoration_unit_size()`):

- **Luma minimum.** 64, or 128 when the frame has more than 2 x 1920 x 1080
  pixels. It is never smaller than the superblock size.
- **Luma maximum.** 512, reduced when needed so that RUs do not cross tile
  boundaries.
- **Chroma.** The luma size divided by 2 for 4:2:0 and 4:2:2 (the larger of
  the two subsampling shifts), the luma size for 4:4:4.

##### Table 3. WN level per preset.

| **Configuration**                                            | **MRS**    | **MR**     | **M0**     | **M1**                     | **M2**                     | **M3**                                                  | **M4**                           | **M5**                     |
| ------------------------------------------------------------ | ---------- | ---------- | ---------- | -------------------------- | -------------------------- | ------------------------------------------------------- | -------------------------------- | -------------------------- |
| Random access / low delay, `--fast-decode` 0-1 or <= 360p    | 1          | 8          | 8          | 9                          | 9                          | 9 (base layer), 6 (other layers)                        | 9 (base layer), 6 (other layers) | 7                          |
| LR on the highest temporal layer (random access / low delay) | Yes        | Yes        | Yes        | No (`skip_top_layers` = 1) | No (`skip_top_layers` = 1) | No (`skip_top_layers` = 3: off on the 3 highest layers) | No (`skip_top_layers` = 3)       | No (`skip_top_layers` = 3) |
| Chroma LR                                                    | All layers | All layers | All layers | All layers                 | All layers                 | All layers                                              | All layers                       | Temporal layer 0 only      |
| Random access / low delay, `--fast-decode 2` and > 360p      | 11         | 11         | 11         | 11                         | 11                         | 11                                                      | 11                               | 11                         |
| All intra                                                    | 3          | 3          | 3          | 3                          | 3                          | 3                                                       | 4                                | 4                          |

The levels come from `svt_aom_get_wn_filter_level_default()` and
`svt_aom_get_wn_filter_level_allintra()` in `enc_mode_config.c`. Presets above
M5 are mapped to M5. Other rules:

- In random access and low delay, LR is off at 8K and above (memory). The
  resolution used is the initial input resolution, also for the
  `--fast-decode 2` test.
- With `--fast-decode 2` above 360p, level 11 is used at every preset: no LR
  on the 4 highest temporal layers and no chroma LR.
- In all intra, MRS and MR are mapped to M0.
- With `--tune 0` (VQ), LR is off on frames detected as noisy.
- The levels do not depend on the bit depth or the chroma format (4:2:0,
  4:2:2 and 4:4:4 use the same levels). The search and the filter work on
  16-bit samples.

## 4. Signaling

##### Table 4. Loop restoration syntax written by SVT-AV2.

| **Syntax element**                                                                       | **Level** | **Value written by SVT-AV2**                                                                 |
| ---------------------------------------------------------------------------------------- | --------- | -------------------------------------------------------------------------------------------- |
| `enable_restoration`                                                                     | Sequence  | `seq_header.enable_restoration`                                                              |
| `lr_tools_disable[0][RESTORE_PC_WIENER]`, `[0][RESTORE_WIENER_NONSEP]`                   | Sequence  | 0, 0                                                                                         |
| `lr_tools_uv_present`                                                                    | Sequence  | 0 (chroma follows luma for the non-separable Wiener filter)                                  |
| `tool_index`                                                                             | Frame     | Per plane, the index of the chosen `FrameRestorationType` among the enabled tools            |
| `frame_filters_on`                                                                       | Frame     | For `RESTORE_WIENER_NONSEP` and `RESTORE_SWITCHABLE`                                         |
| `temporal_pred_flag`, `rst_ref_pic_idx`                                                  | Frame     | When frame filters are on in an inter frame, from the search                                 |
| `num_filter_classes_idx`                                                                 | Frame     | Luma, when frame filters are on and not temporally predicted                                 |
| `lr_luma_use_half_size`, `lr_luma_use_max_size`, `lr_luma_use_quarter_size` (and chroma) | Frame     | The chosen RU sizes                                                                          |
| Frame Wiener coefficients (`read_wienerns_filter` with frame filters)                    | Frame     | When frame filters are on and not temporally predicted (`write_wienerns_framefilters_hdr()`) |
| `use_wiener_ns`, `use_pc_wiener`, `flex_restoration_type`                                | RU        | Per RU, depending on the frame type (`entropy_coding.c: loop_restoration_write_sb_coeffs()`) |
| `merged_param`, `use_bank`, `wiener_ns_length`, `wiener_ns_uv_sym`, coefficients         | RU        | Per-RU Wiener filters (`write_wienerns_filter()`)                                            |

`encode_restoration_mode()` in `avm_bitstream.c` writes the frame syntax.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file**                                               | **Origin**                                                                                                                                                                                                                                                                                                                                       |
| -------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `avm_compat/av2/common/restoration.c`                          | Ported from libavm `av2/common/restoration.c`. SVT-AV2 added the `forced_ru_size` argument to `set_restoration_unit_size()`.                                                                                                                                                                                                                     |
| `avm_compat/av2/common/pc_wiener_filters.h`                    | Ported from libavm `av2/common/pc_wiener_filters.h`.                                                                                                                                                                                                                                                                                             |
| `avm_compat/av2/encoder/pickrst.c`                             | Ported from libavm `av2/encoder/pickrst.c`. SVT-AV2 added the RU size reduction by pyramid level, `wienerns_fast_frame_filter_opt`, `skip_wienerns_frame_filter_rounding`, `wienerns_use_ref_frame_filters`, `wienerns_stat_class_search`, `wienerns_stat_merge_eval`, and the statistics kernel `av2_wienerns_stats_batch()` (C, SSE4.1, AVX2). |
| `ASM_AVX2/avm_highbd_wiener_convolve_avx2.c`                   | Ported from libavm `av2/common/x86/highbd_wiener_convolve_avx2.c`.                                                                                                                                                                                                                                                                               |
| `ASM_SSE4_1/avm_pickrst_sse4.c`, `ASM_AVX2/avm_pickrst_avx2.c` | New in SVT-AV2 (`av2_wienerns_stats_batch`, and the AVX2 `av2_wienerns_gather_features_1x16()`).                                                                                                                                                                                                                                                 |
| `enc_rest.c`                                                   | Stripe-boundary saving adapted from SVT-AV1. The shadow buffers, transform-skip map recording, boundary bridge and search/apply glue are SVT-AV2 original.                                                                                                                                                                                       |
| `rest_process.c`                                               | SVT-AV2. The process structure comes from SVT-AV1.                                                                                                                                                                                                                                                                                               |
| WN levels in `enc_mode_config.c`                               | SVT-AV2 original.                                                                                                                                                                                                                                                                                                                                |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream & Decoding Process Specification v1.0.0, sections 5.18.7.11,
  5.20.10.4-5.20.10.6 and 7.20. https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software). https://github.com/AOMediaCodec/avm
