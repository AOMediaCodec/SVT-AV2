[Top level](../README.md)

# Anti-Aliasing Aware Screen Content Detection

## 1. Description of the algorithm

SVT-AV2 decides per key frame whether the content is screen content, and
enables the screen content tools (palette mode and IntraBC) and the screen
content encoder settings accordingly. The default detector (`--scm 2`) finds
text and graphics with very few colors, and also text and graphics rendered
with anti-aliasing (for example ClearType, or the grayscale anti-aliasing of
macOS, iOS and Android).

Simple detectors only count blocks with very few colors. Anti-aliased text
has many intermediate shades, so these detectors classify it as natural
content and turn the screen content tools off. The anti-aliasing aware
detector first removes the anti-aliasing pixels with a dilation, then counts
colors.

The algorithm:

1. Split the luma plane into 8x8 blocks.
2. Classify each block as simple, complex or photo-like.
3. Decide whether the block is a palette and/or IntraBC candidate, from its
   class and its per-pixel variance.
4. Count the candidates over the picture and over each of its four
   quadrants, and decide with a set of thresholds.

## 2. Implementation of the algorithm

### 2.1 When detection runs

`--scm` selects the mode (`screen_content_mode`):

| **--scm**   | **Behavior**                                                                                              |
| ----------- | --------------------------------------------------------------------------------------------------------- |
| 0           | Screen content tools off (`sc_class1` = 0).                                                               |
| 1           | Screen content tools forced on (`sc_class1` = 1).                                                         |
| 2 (default) | Anti-aliasing aware detection (`pic_analysis_process.c: svt_aom_is_screen_content_antialiasing_aware()`). |

The decision is made on intra pictures and kept for the following inter
pictures until the next intra picture (`pd_process.c:
perform_sc_detection()`). With `--lp` other than 1, the detector runs in the
Picture Analysis process; with `--lp 1`, it runs in Picture Decision.

`copy_api_from_app()` keeps `--scm` for presets up to M8 (all supported
presets); at M9 and above it forces `--scm 0`. In all intra coding, `--scm 2`
is kept up to M7. `--tune 3` (IQ) forces `--scm 2`. 4:2:2 and 4:4:4 input
uses the same screen content tools as 4:2:0. The detector works on
8-bit samples; for 10-bit input it uses the 8 most significant bits
(`enhanced_pic`).

### 2.2 Block classification

`svt_aom_sc_AA_collect_counts()` classifies each 8x8 block from its number of
distinct luma values (`svt_av2_count_colors_with_threshold()`):

| **Class**    | **Distinct values** | **Candidate for**                                                                                                                                                      |
| ------------ | ------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Single value | 1                   | Nothing.                                                                                                                                                               |
| Simple       | 2 to 4              | Palette always; IntraBC too when the per-pixel variance is above 50.                                                                                                   |
| Complex      | 5 to 40             | Dilated first (below). If the dilated block has at most 8 values and the per-pixel variance of the original block is above 50: palette and IntraBC. Otherwise nothing. |
| Photo-like   | More than 40        | Nothing (counted in `count_photo`).                                                                                                                                    |

The thresholds are `simple_color_thresh` (4), `complex_initial_color_thresh`
(40), `complex_final_color_thresh8` (8) and `var_thresh8` (50). Complex blocks
with low variance are not candidates: they were found to be poor candidates
for both tools.

### 2.3 Dominant value and dilation

`svt_av2_find_dominant_value()` builds a histogram of the 256 luma values of
the block and returns the most frequent value (on a tie, the first value to
reach the highest count).

`svt_av2_dilate_block()` copies the block, then extends every occurrence of the
dominant value to its 8 neighbors (4 sides and 4 corners). Example on a 9x6
block with an anti-aliased dot:

![Zoomed-in view of anti-aliased dot](img/aa-aware-scd-mode-dot.png)

- `D`: dominant value (black).
- `a` to `p`: anti-aliased pixels (shades of gray).
- `-`: second most frequent value (white).

```
Before dilation:       After dilation:
- - a b D c d - -     - - D D D D D - -
- e f D D D g h -     D D D D D D D D D
- D D D D D D D -     D D D D D D D D D
- D D D D D D D -     D D D D D D D D D
- i j D D D k l -     D D D D D D D D D
- - m n D o p - -     - - D D D D D - -
```

After dilation, only the dominant and the second value remain, so the block
looks like what it is: two-color text. Anti-aliasing pixels usually sit within
one pixel between the glyph and the background, so one dilation removes most
of them, whether the dominant value is the glyph or the background.

### 2.4 Decision

With `area` the picture area, `blk_area8` = 64, and the counts collected over
the picture and its four quadrants (`region_palette[]`, `region_intrabc[]`):

```c
    const int64_t region_area = area >> 2; // area/4 for 2x2 regions
    int           pass        = 0;

    for (int i = 0; i < 4; ++i) {
        if ((counts_8X8.region_palette[i] * blk_area8 * 10 > region_area) &&
            (counts_8X8.region_intrabc[i] * blk_area8 * 25 > region_area)) {
            pass++;
        }
    }
    pcs->sc_class1 = (pass >= 3) &&
        ((count_palette8 * blk_area8 * 10 > area) && (count_intrabc8 * blk_area8 * 23 > area));
```

`sc_class1` is set when all of the following hold:

- At least 3 of the 4 quadrants pass. A quadrant passes when palette
  candidates cover more than 10 % of it and IntraBC candidates more than 4 %.
  This requires screen content over most of the picture.
- Palette candidates cover more than 10 % of the picture.
- IntraBC candidates cover more than 1/23 (about 4.3 %) of the picture.

The thresholds were set experimentally. The function also computes
`sc_class2`, a less strict class (1 quadrant, 1/33 of the picture for IntraBC).
`sc_class2` is experimental and no tool uses it.

**Fast detection.** When `fast_aa_aware_screen_detection_mode` is 1, only
every other block is analyzed, in a checkerboard pattern, and the counts are
doubled. It is set at M3 to M5 (`set_param_based_on_input()`: `enc_mode >= ENC_M3`).

### 2.5 What sc_class1 controls

`sc_class1` is the single screen content decision of the encoder:

- **Palette and IntraBC** (`enc_mode_config.c:
  svt_aom_sig_deriv_multi_processes_default()` for random access and low
  delay, `svt_aom_sig_deriv_multi_processes_allintra()` for all intra), see
  section 3. `allow_screen_content_tools` is set when palette or IntraBC is
  on for the frame. IntraBC in inter frames is local only
  (`allow_global_intrabc` = 0). Natural content I pictures also use IntraBC
  at MRS to M2 (level 2 at MRS to M0, level 3 at M1 and M2; all intra: M0 and
  M1, level 3), without palette.
- **Optical flow MV search**: with `allow_screen_content_tools`, the AVM
  full-pel search adds optical flow iterations for `NEWMV`, `WARP_NEWMV` and
  `WARPMV` (see the
  [optical flow appendix](Appendix-Optical-Flow-and-MV-Refinement.md)).
- **Frame MV precision**: with `allow_screen_content_tools` and flexible MV
  resolution, eighth-pel is not used from 1080p (`set_frame_mv_precision()`).
- **Motion estimation**: HME level 2 is enabled up to M5 (instead of MRS
  only), and `sc_class_me_boost` is set: 1 at MRS to M3, 2 at M4 and M5
  (`svt_aom_sig_deriv_me()`). The AVM full-pel MV search keeps the NSTEP
  search: `fast_mv_search` (diamond search) is used at MR to M5 for natural
  content only (`svt_aom_sig_deriv_mode_decision_config_default()`).
- **Partition search**: Multi-Pass PD is off at MRS to M2 (natural content:
  MRS to M0), and its depth refinement level is 2 at M3 to M5 instead of the
  natural content levels; the QP banding of the level (higher levels at low
  sequence q-index) is not applied (see the
  [mode decision appendix](Appendix-Mode-Decision.md),
  `svt_aom_sig_deriv_enc_dec_common()`). At MRS, MR and M0 the extended
  recursive depth is off (`ext_recur_depth_level` = 0,
  `svt_aom_sig_deriv_enc_dec_default()`). The deblocking-aware partition
  search is not used (`dlk_rd_allowed()`, `product_coding_loop.c`).
- **Transform partition search**: the QP banding of the TXS level is not
  applied, M2 to M4 use TXS level 6 and M5 TXS level 8 (square transform
  partitions only) instead of no TXS search
  (`svt_aom_get_txs_level_default()`), and blocks with a 4:1 or larger aspect
  ratio keep the inter TX partition search
  (`aspect_ratio_th`, see the [TX search appendix](Appendix-TX-Search.md)).
- **Transform type search**: at MRS to M0, IDTX and the 1D DCTs are still
  tested after the SATD early exit (`satd_early_exit_keep_idtx_1d`).
- **Inter tools**: a separate warp level ladder at M0 to M4
  (`svt_aom_get_wm_level_default()`), CWP at MRS to M3 (MRS to M4 with
  `--scm 1`) instead of MRS and MR (`svt_aom_get_cwp_level_default()`),
  inter-intra at MRS to M3 instead of
  MRS to M1 (`svt_aom_get_inter_intra_level()`), BAWP at MRS to M5 instead
  of MRS to M3 (`svt_aom_get_bawp_level_default()`), and no SAD early
  termination in the one-sided optical flow MV refinement at MRS to M1
  (`svt_omvs_early_term_off`).
- **Reference pruning**: the distance-based reference pruning is off at MR
  and M0 and level 2 at M1, except on the highest temporal layer (level 3)
  (`svt_aom_sig_deriv_mode_decision_config_default()`).
- **TPL**: lighter TPL group level at MR to M4 (2,
  `svt_aom_get_tpl_group_level()`) and parameter level at MR to M2 (3,
  `get_tpl_params_level()`), the TPL superblock q-index offset clamped to
  ±16 (`svt_aom_sb_qp_derivation_tpl_la()`), and the TPL lambda scaling
  dependency term capped at 2 (`generate_lambda_scaling_factor()`).
- **Rate control**: screen content rate model in `svt_av2_rc_bits_per_mb()`
  (lower bits per block), lower key frame q-index in CRF (above q-index 135,
  the key-frame qstep ratio ramps to 0.85 instead of 1.0, `crf_qindex_calc()`),
  in CQP
  (`get_intra_q_and_bounds()`) and in one-pass VBR (`rc_pick_q_and_bounds()`),
  and a larger cyclic refresh in CBR (`svt_aom_cyclic_refresh_init()`).

`--scm` 1 or 2 also sets sequence header flags that do not depend on
`sc_class1` (`av2_fill_sequence_header_defaults()`): at M1 to M5 in random
access and low delay, the sequence header allows 8:1 partitions
(`max_pb_aspect_ratio_log2_m1` = 2) instead of 4:1, and the enables of warped
motion, inter-intra, CWP, masked compound and BAWP follow the screen content
levels (see the appendices of these tools).

### Control tokens/flags

##### Table 1. Options and flags.

| **Flag**                            | **Level** | **Description**                                                                 |
| ----------------------------------- | --------- | ------------------------------------------------------------------------------- |
| `--scm`                             | Sequence  | 0-2 (`svt_av2_verify_settings()`), default 2.                                   |
| fast_aa_aware_screen_detection_mode | Sequence  | 1: checkerboard fast detection (M3 to M5).                                      |
| sc_class1                           | Picture   | Screen content decision, set on intra pictures and inherited by inter pictures. |
| sc_class2                           | Picture   | Less strict class, unused.                                                      |

## 3. Optimization of the algorithm

##### Table 2. Screen content settings at the supported presets (random access and low delay, `sc_class1` = 1).

| **Preset** | **Detection** | **Palette level**     | **IntraBC level, intra frames** | **IntraBC level, base layer inter frames** | **IntraBC level, other inter frames** |
| ---------- | ------------- | --------------------- | ------------------------------- | ------------------------------------------ | ------------------------------------- |
| MRS        | Full          | 1                     | 1                               | 1                                          | 1                                     |
| MR         | Full          | 1                     | 2                               | 4                                          | 5                                     |
| M0         | Full          | 1                     | 2                               | 4                                          | 5                                     |
| M1         | Full          | 1                     | 2                               | 4                                          | Off                                   |
| M2         | Full          | 1                     | 2                               | 4                                          | Off                                   |
| M3         | Fast          | 1                     | 3                               | 5                                          | Off                                   |
| M4         | Fast          | 2 (intra frames only) | 3                               | 5                                          | Off                                   |
| M5         | Fast          | 2 (intra frames only) | 3                               | 5                                          | Off                                   |

Palette level 1 is the most thorough palette search (all frames). Level 2
uses every second palette size for the dominant colors. In 10-bit
encodes, the palette level is 0 above M1. IntraBC
levels (`set_intrabc_level()`): the mesh range is 256 at level 1, 128 at
level 2 and 64 at levels 3 to 5; level 1 also runs the diamond and mesh
search after a hash hit; levels 4 and 5 skip IntraBC in inter frames when
the per-pixel ME distortion of the block is below 64 and 96
(`mode_decision.c`). See [Appendix-Palette-Prediction.md](Appendix-Palette-Prediction.md)
and [Appendix-Intra-Block-Copy.md](Appendix-Intra-Block-Copy.md).

In all intra coding (experimental): IntraBC level 2 at M0 and 3 at M1 to M5,
palette level 1 (0 above M0 in 10-bit encodes; MRS and MR are mapped to M0
in all intra).

## 4. Signaling

The detection is not signaled. Its outcome sets `allow_screen_content_tools`
and the IntraBC flags in the frame header, and enables palette and IntraBC
syntax in the blocks.

## 5. Code provenance

The anti-aliasing aware detector is SVT-AV1 heritage; libavm has no
equivalent. SVT-AV2 made it the `--scm 2` default, removed the older detector
and the extra classes (leaving `sc_class1` and the unused `sc_class2`), and set
the palette and IntraBC levels of section 3 for the AV2 tools (for example
local IntraBC in inter frames) and the screen content partition search
settings of section 2.5.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
