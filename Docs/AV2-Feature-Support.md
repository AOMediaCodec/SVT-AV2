[Top level](../README.md)

# AV2 Feature Support in SVT-AV2

This page lists the features of the AV2 bitstream specification and states which
of them SVT-AV2 can encode today. It is meant for reviewers and contributors who
need to know what the encoder produces, and what is still missing.

- Reference: [AV2 Bitstream & Decoding Process Specification v1.0.0](https://av2.aomedia.org/v1.0.0/index.html).
  Section numbers below refer to that document.
- Conformance is checked with libavm `v1.0.0`
  (<https://github.com/AOMediaCodec/avm>), the AV2 reference decoder. v1.0.0 is
  the first AV2 release; its codec code is the same as `research-v15.0.0`. The
  decoder must reproduce the encoder reconstruction bit-exactly. See
  [test/param_check](../test/param_check/README.md).
- Supported presets are **MR (-1), M0, M1, M2, M3, M4 and M5**. Faster presets
  are mapped to M5. Random access is the supported prediction structure; low delay
  and all intra are experimental.

## How to read the tables

| Status | Meaning |
|--------|---------|
| **Yes** | The encoder signals the tool and searches it in rate-distortion optimization at the listed presets. |
| **Partial** | The tool is used, but with a fixed decision, a restricted search, or only for some content or configurations (see Notes). |
| **No** | The encoder never uses the tool: its enable flag is written as 0 or the related syntax is never emitted. |

A sequence-level enable flag only allows a tool. Mode decision chooses per frame
and per block whether to use it. The "Presets" column gives the presets at
which the tool is enabled in the sequence header for random access. It was
read from the encoder (`av2_fill_sequence_header_defaults()` in
`Source/Lib/Codec/resource_coordination_process.c`) for 8-bit and 10-bit input.
The per-preset search levels are in each tool's appendix.

## 1. Core coding tools

### 1.1 Partitioning and block structure

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| 64x64 / 128x128 / 256x256 superblocks | 5.4.3 | `use_256x256_superblock`, `use_128x128_superblock` | Yes | MR-M5 | MR-M3: 128x128 below 720p, 256x256 from 720p. M4, M5: 128x128 below 4K, 256x256 from 4K. Reduced to fit the shorter frame side. | [Mode decision](Appendix-Mode-Decision.md) |
| Recursive partition tree (NONE/HORZ/VERT/SPLIT) | 5.20.3.2 | always on | Yes | MR-M5 | | [Mode decision](Appendix-Mode-Decision.md) |
| Extended 3-way partitions (HORZ_3/VERT_3) | 5.20.3.2 | `enable_ext_partitions` | Yes | MR, M0 | | [Mode decision](Appendix-Mode-Decision.md) |
| Uneven 4-way partitions (HORZ_4A/4B, VERT_4A/4B) | 5.20.3.2 | `enable_uneven_4way_partitions` | Yes | MR, M0 | At M0 only up to 240p. | [Mode decision](Appendix-Mode-Decision.md) |
| Maximum PB aspect ratio | 5.4.3 | `max_pb_aspect_ratio_log2_minus_1` | Yes | MR-M5 | 8:1 at MR-M3 with `--scm` 1 or 2 (the default), 4:1 at M4 and M5. With `--scm 0`: 8:1 at MR and M0, 4:1 at M1-M5. | [Mode decision](Appendix-Mode-Decision.md) |
| Semi-decoupled partitioning (SDP), intra frames | 5.4.3, 6.4.3 | `enable_sdp` | Yes | MR-M5 | | [Mode decision](Appendix-Mode-Decision.md) |
| Extended SDP, inter frames | 5.20.3.1 | `enable_extended_sdp` | Yes | MR, M0, M1 | | [Mode decision](Appendix-Mode-Decision.md) |
| Backwards reference update (BRU) | 5.18.2, 5.20.5.2 | `enable_bru` | No | - | | |

### 1.2 Intra prediction

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Directional, smooth, Paeth and DC modes, angle deltas, mode list coding | 5.20.5.5 | always on | Yes | MR-M5 | | [Intra](Appendix-Intra-Prediction.md) |
| Wide-angle intra prediction | 7.13.2.7 | always on | Yes | MR-M5 | Implicit. | [Intra](Appendix-Intra-Prediction.md) |
| Intra edge filter | 7.13.2.17 | `enable_intra_edge_filter` | Yes | MR-M5 | | [Intra](Appendix-Intra-Prediction.md) |
| Multiple reference line selection (MRLS) | 5.20.5.5 | `enable_mrls` | Yes | MR-M5 | | [Intra](Appendix-Intra-Prediction.md) |
| Intra bi-prediction (IBP) | 7.13.2.9 | `enable_ibp` | Yes | MR-M5 | Implicit. | [Intra](Appendix-Intra-Prediction.md) |
| Data-driven intra prediction (DIP) | 5.20.7.9 | `enable_dip` | Yes | MR-M4 | | [Intra](Appendix-Intra-Prediction.md) |
| Chroma from luma (CfL), explicit and derived alpha | 5.20.7.32 | `enable_cfl_intra`, `cfl_ds_filter_index` | Yes | MR-M5 | The downsampling filter is chosen once per sequence. | [CfL](Appendix-CfL.md) |
| Multi-hypothesis cross-component prediction (MHCCP) | 7.13.6 | `enable_mhccp` | Yes | MR-M3 | 8-bit and 10-bit. | [CfL](Appendix-CfL.md) |
| Palette (luma) | 5.20.8.1 | `allow_screen_content_tools` | Partial | MR-M5 | Screen content only (`--scm`). 8-bit input: I pictures only at M4 and M5. 10-bit input: MR and M0 only. | [Palette](Appendix-Palette-Prediction.md) |
| DPCM for lossless blocks | 5.20.5.5 | lossless segment | No | - | Lossless coding is not supported. | |

### 1.3 Inter prediction

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Up to 7 active references out of 8 slots, single and compound | 5.20.7.10 | `explicit_ref_frame_map`, `num_total_refs` | Yes | MR-M5 | Up to 7 references at MR-M4, up to 5 at M5. Implicit (decoder-ranked) map when the ranking matches the encoder's list, explicit otherwise. At MR-M4 the encoder reorders its list to the decoder's ranking where it can; at M5 it does not. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Dynamic reference list (DRL) and DRL reordering | 5.20.7.8 | `disable_drl_reorder`, `constrain_drl_reorder`, `def_max_drl_bits` | Yes | MR-M5 | Reordering always on. `def_max_drl_bits` is 3 at MR-M4 and 1 at M5. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Reference MV bank | 5.20.4.1 | `enable_refmvbank` | Yes | MR-M4 | MR-M2; M3 and M4 from 1080p. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Temporal MV projection (TMVP) | 7.9 | `enable_ref_frame_mvs` | Yes | MR-M5 | On every inter frame at MR-M4 and at M5 up to 360p. Adaptive per frame above 360p at M5 and with `--fast-decode`. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| MV trajectory | 7.9.2 | `enable_mv_traj` | Yes | MR-M5 | | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Adaptive MVD (AMVD) | 5.20.7.21 | `enable_adaptive_mvd` | Yes | MR | | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Joint MVD (JOINT_NEWMV) | 5.20.7.6 | `enable_joint_mvd` | Yes | MR-M2 | MR-M1; M2 from 4K. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| MVD sign derivation | 5.20.7.13 | `enable_mvd_sign_derive` | Yes | MR, M0 | | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Flexible MV resolution | 5.20.7.6 | `enable_flex_mvres` | Yes | MR-M4 | MR-M2; M3 and M4 from 1080p. | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Skip mode | 5.20.5.9 | `skip_mode_present` | Yes | MR-M5 | | [MV prediction](Appendix-MV-Prediction-and-Coding.md) |
| Global motion | 5.18.9 | `enable_global_motion` | Yes | MR | | [Global motion](Appendix-Global-Motion.md) |
| Local warp (LOCALWARP) | 5.20.7.14 | `seq_enabled_motion_modes` | Yes | MR-M5 | | [Warped motion](Appendix-Local-Warped-Motion.md) |
| Warp delta, WARPMV / WARP_NEWMV (DELTAWARP), 6-parameter delta | 5.20.7.6-7 | `seq_enabled_motion_modes`, `enable_six_param_warp_delta` | Yes | MR-M5 | | [Warped motion](Appendix-Local-Warped-Motion.md) |
| Extended warp (EXTENDWARP) | 7.13.3.20 | `seq_enabled_motion_modes` | Yes | MR-M5 | | [Warped motion](Appendix-Local-Warped-Motion.md) |
| Inter-intra (smooth and wedge) | 5.20.7.15 | `seq_enabled_motion_modes` | Yes | MR-M4 | Enabled at MR-M4 with `--scm` 1 or 2 (the default), at MR-M2 with `--scm 0`. At M3 and M4, MD searches it only in screen content pictures. | [Compound](Appendix-Compound-Mode-Prediction.md) |
| Masked compound (wedge, difference weighted) | 5.20.7.16 | `enable_masked_compound` | Yes | MR-M3 | | [Compound](Appendix-Compound-Mode-Prediction.md) |
| Compound weighted prediction (CWP) | 5.20.7.6 | `enable_cwp` | Yes | MR-M2 | Enabled at MR-M2 with `--scm` 1 or 2 (the default), at MR and M0 with `--scm 0`. At M1 and M2, MD searches it only in screen content pictures. | [Compound](Appendix-Compound-Mode-Prediction.md) |
| Implicit mask blending | 7.13.3.13 | `enable_imp_msk_bld` | Yes | MR-M5 | | [Compound](Appendix-Compound-Mode-Prediction.md) |
| Same-reference compound | 5.20.7.6 | `num_same_ref_compound` | No | - | Set to 0; enabling it did not improve BD-rate. | [Compound](Appendix-Compound-Mode-Prediction.md) |
| Block adaptive weighted prediction (BAWP) | 7.13.3.25 | `enable_bawp` | Yes | MR-M2 | | [BAWP](Appendix-BAWP.md) |
| Optical flow refinement | 7.13.3.8 | `enable_opfl_refine` | Yes | MR-M5 | REFINE_SWITCHABLE at MR-M2, REFINE_ALL at M3-M5 (`use_optflow` not coded). Off with `--fast-decode` above 360p. | [Optical flow](Appendix-Optical-Flow-and-MV-Refinement.md) |
| Decoder-side MV refinement | 7.13.3.6 | `enable_refinemv` | Yes | MR-M5 | | [Optical flow](Appendix-Optical-Flow-and-MV-Refinement.md) |
| Temporally interpolated prediction (TIP), as a reference | 7.10 | `enable_tip` | Yes | MR-M5 | | [TIP](Appendix-TIP.md) |
| TIP hole fill, TIP with MV refinement | 7.10.3 | `enable_tip_hole_fill`, `enable_tip_refinemv` | Yes | MR-M5 | | [TIP](Appendix-TIP.md) |
| TIP as an output frame (TIP OBUs) | 5.18.2 | `disable_tip_output` | Partial | MR-M5 | Searched per frame against the regular coding of the frame, or before the normal encode (TIP-first) when the previous frame of the same temporal layer was TIP output. On the `test/param_check` clips (code of 2026-10-29), TIP output was never selected. | [TIP](Appendix-TIP.md) |
| TIP explicit QP | 5.18.2 | `enable_tip_explicit_qp` | No | - | | [TIP](Appendix-TIP.md) |
| Switchable interpolation filters | 5.18.5.1 | `is_filter_switchable` | Yes | MR-M5 | | [Interpolation filter search](Appendix-Compliant-Subpel-Interpolation-Filter-Search.md) |
| Reference picture resampling (scaled references) | 7.13.3.17 | `frame_size_override_flag` | No | - | Reference scaling (`--resize-mode`) is rejected. | |

### 1.4 Transform

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Transform sizes 4x4 to 64x64, including 4:1 and 16:1 shapes | 5.18.8.1 | `TxMode` | Yes | MR-M5 | | [TX search](Appendix-TX-Search.md) |
| Transform partitioning (split, horizontal, vertical, 4-way, 5-way) | 5.20.6.3 | `reduced_tx_part_set` | Yes | MR-M4 | MR-M2: full partition set, reduced set when the sequence q-index is 120 or lower. M3-M5: reduced set; at M3 and M4 only screen content pictures search TX partitions (NONE and SPLIT), other pictures use `TX_MODE_LARGEST`. Off at M5. | [TX search](Appendix-TX-Search.md) |
| Primary transforms (DCT, ADST, FDST, IDTX) | 5.20.8.2 | always on | Yes | MR-M5 | | [TX search](Appendix-TX-Search.md) |
| Data-dependent transform (DDT) for inter | 7.15.2 | `enable_inter_ddt` | Yes | MR-M5 | | [TX search](Appendix-TX-Search.md) |
| Intra and inter secondary transform (IST) | 7.15.3 | `enable_intra_ist`, `enable_inter_ist` | Yes | MR-M5 | | [TX search](Appendix-TX-Search.md) |
| Cross-component transform (CCTX) | 5.20.7.27 | `enable_cctx` | Yes | MR-M5 | M5: base layer pictures only. | [TX search](Appendix-TX-Search.md) |
| Forward skip coding (FSC) | 5.20.7.27 | `enable_fsc`, `enable_idtx_intra` | Yes | MR-M4 | | [FSC](Appendix-Forward-Skip-Coding.md) |
| Chroma DCT only | 5.4.8 | `enable_chroma_dctonly` | No | - | | |
| Lossless (WHT) | 5.20.6.1 | lossless segment | No | - | Lossless coding is not supported. | |

### 1.5 Quantization

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Extended q-index range (8-bit and 10-bit) | 5.18.6.1 | always on | Yes | MR-M5 | | [Quantization](Appendix-Quantization.md) |
| DC/AC delta q-index | 5.4.8, 5.18.6.1 | `equal_ac_dc_q`, `*_delta_q` | No | - | The DC/AC and chroma q-index offset options are rejected: they were never applied to the bitstream. | [Quantization](Appendix-Quantization.md) |
| Superblock delta q-index | 5.18.7.8 | `delta_q_present` | Yes | MR-M5 | With `--aq-mode 2` (default) and variance boost. | [Quantization](Appendix-Quantization.md) |
| Trellis coded quantization (TCQ) | 5.18.2 | `enable_tcq` | Yes | MR-M5 | 8-state TCQ on every frame; per-frame selection is not used. | [Quantization](Appendix-Quantization.md) |
| Parity hiding | 5.18.2 | `enable_parity_hiding` | No | - | Mutually exclusive with TCQ, which is always on. | [Quantization](Appendix-Quantization.md) |
| Quantization matrices | 5.18.6.2 | `using_qmatrix` | No | - | `--enable-qm` is rejected: it was never applied to the bitstream. The QM OBU is not emitted. | [Quantization](Appendix-Quantization.md) |
| Segmentation features (ALT_Q, SKIP, GLOBALMV) | 5.18.7.1 | `segmentation_enabled` | No | - | `--aq-mode 1` (segmentation based) is rejected. | |

### 1.6 Entropy coding

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| AV2 coefficient coding (EOB, BOB, region contexts) | 5.20.7.27 | always on | Yes | MR-M5 | | [Entropy coding](Appendix-Entropy-Coding.md) |
| CDF averaging | 5.4.8 | `enable_avg_cdf`, `avg_cdf_type` | Yes | MR-M4 | Type 0 (primary and secondary reference CDFs). | [Entropy coding](Appendix-Entropy-Coding.md) |

### 1.7 In-loop filters

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Deblocking filter | 7.17 | `apply_deblocking_filter` | Yes | MR-M5 | | [Deblocking](Appendix-DLF.md) |
| Sub-PU deblocking | 6.17.4 | `enable_df_sub_pu` | No | - | | [Deblocking](Appendix-DLF.md) |
| CDEF, including CDEF on skipped blocks | 7.18 | `enable_cdef`, `cdef_on_skip_txfm_always_on` | Yes | MR-M5 | | [CDEF](Appendix-CDEF.md) |
| Cross-component sample offset (CCSO) | 7.19 | `enable_ccso` | Yes | MR-M5 | | [CCSO](Appendix-CCSO.md) |
| Guided detail filter (GDF) | 7.20.5 | `enable_gdf` | Yes | MR-M5 | | [GDF](Appendix-GDF.md) |
| Loop restoration: non-separable Wiener, pixel-classified Wiener | 7.20.3-4 | `enable_restoration`, `lr_tools_disable` | Yes | MR-M5 | | [Restoration](Appendix-Restoration-Filter.md) |

### 1.8 Screen content

| Tool | Spec | Enable flag | Status | Presets | Notes | Doc |
|------|------|-------------|--------|---------|-------|-----|
| Screen content tools and integer MV, chosen per frame | 5.18.3.3 | `seq_choose_screen_content_tools`, `seq_choose_integer_mv` | Yes | MR-M5 | Adaptive (`force_screen_content_tools` and `force_integer_mv` = 2 in the encoder), driven by `--scm`. | [Screen content detection](Appendix-Antialiasing-Aware-Screen-Content-Detection-Mode.md) |
| IntraBC, global and local | 5.18.3.4 | `allow_intrabc` | Partial | MR-M5 | Screen content: global and local on I pictures; local only on inter pictures (all temporal layers at MR and M0, base layer only at M1-M3, none at M4 and M5). Natural content: I pictures only, at MR-M2. `allow_intrabc` is cleared when no block uses it (single tile). | [IntraBC](Appendix-Intra-Block-Copy.md) |
| Morphological prediction for IntraBC | 7.13.3.26 | `enable_bawp` | Partial | MR-M2 | Intra frames of screen content only. | [IntraBC](Appendix-Intra-Block-Copy.md) |

## 2. High-level and system features

### 2.1 OBUs emitted

Measured on encoded streams: SVT-AV2 emits `OBU_SEQUENCE_HEADER`,
`OBU_TEMPORAL_DELIMITER`, `OBU_CLOSED_LOOP_KEY` and `OBU_REGULAR_TILE_GROUP`.
The sequence header is repeated with every key frame. TIP output frames are
searched but were not selected on the test clips. No other OBU type is emitted.

| OBU (Table 6.1) | Status | Notes |
|-----------------|--------|-------|
| Sequence header, temporal delimiter | Yes | One sequence header (`seq_header_id` 0). |
| Closed-loop key frame (CLK) | Yes | Every key frame. |
| Regular tile group | Yes | One tile group per frame. |
| Open-loop key frame (OLK), leading tile groups, leading SEF/TIP | No | `--irefresh-type 1` (open GOP) codes its refresh frames as regular frames, not as OLK random-access points. |
| Show existing frame (SEF) | No | The implicit output model is used instead. |
| TIP output frame | Partial | Searched per frame; see 1.3. |
| Switch frame, RAS frame, bridge frame | No | Switch frames (`--sframe-*`) are rejected. |
| Multi-frame header | No | |
| Metadata (short and group) | No | HDR metadata (`--mastering-display`, `--content-light`) is rejected, and metadata attached to pictures through the API is dropped with a warning: the old AV1 metadata OBU writer produced non-conformant streams. |
| Content interpretation (color description, timing) | No | Color options are accepted with a warning and ignored. |
| Quantization matrix, film grain | No | Film grain synthesis is rejected. |
| Operating point set, layer configuration record, atlas segment, MSDO, buffer removal timing | No | |
| Padding | No | |

### 2.2 Reference management and random access

| Feature | Spec | Status | Notes |
|---------|------|--------|-------|
| 8 reference slots, up to 7 active references | 5.4.6, 5.18.2 | Yes | `explicit_ref_frame_map` is set, so each frame can choose the explicit or the implicit map. |
| Implicit reference selection by the decoder | 7.7 | Yes | Frames whose references can be put in the decoder's ranked order use the implicit map; with `--use-fixed-qindex-offsets 1`, inter frames take the decoder's ranking directly. See the [MV prediction appendix](Appendix-MV-Prediction-and-Coding.md). |
| Short refresh frame flags | 5.18.2 | Yes | Random access with closed GOPs (not flat IPP or all intra). |
| Primary reference frame signaling | 5.18.2 | Yes | At MR-M3, the encoder codes the tiles once per candidate primary reference and signals the smallest when it differs from the derived one. At M4 and M5 the derived primary reference is used. See the [entropy coding appendix](Appendix-Entropy-Coding.md). |
| Long-term references | 7.3.9 | No | |
| Closed GOP key frames (`--keyint`) | 7.4.3 | Yes | |
| Open GOP (OLK and leading frames) | 7.4.4 | No | See 2.1. |
| Switch frames, RAS frames, multistream random access | 7.4.5-6 | No | |

### 2.3 Frame size, tiles, layers

| Feature | Spec | Status | Notes |
|---------|------|--------|-------|
| Any frame size up to 16384x8704 | 5.4.1 | Yes | Widths and heights that are not a multiple of 8 are supported. |
| Reference picture resampling, frame size changes | 5.18.4 | No | `--resize-mode`, `--frame-resz-*` and a forced maximum frame size larger than the source are rejected. |
| Bridge frames | 5.18.4.2 | No | |
| Cropping window | 5.4.1 | No | |
| Tiles, uniform spacing (`--tile-rows`, `--tile-columns`) | 5.18.7.2 | Yes | Defined per frame; sequence-level tile info is not used. |
| `disable_loopfilters_across_tiles` | 5.4.10 | No | |
| Temporal layers (`obu_tlayer_id`, dependency maps) | 5.4.1 | No | The hierarchical GOP is internal; every OBU has temporal layer 0. |
| Embedded layers (spatial, quality, auxiliary) | 5.4.1 | No | |
| Extended layers, multistream, MSDO | 5.6, 6.2.2 | No | |
| Multi-view, stereo, alpha, depth (LCR, atlas, operating point sets) | 5.8-5.11 | No | |

### 2.4 Formats, profiles and levels

| Feature | Spec | Status | Notes |
|---------|------|--------|-------|
| Profile Main_420_10_IP0 | Annex A | Yes | The only profile written. |
| Profiles IP1, IP2, 4:2:2 and 4:4:4 profiles, configurable profile | Annex A | No | |
| 8-bit and 10-bit | 5.4.1 | Yes | AV2 has no 12-bit. |
| 4:2:0 | 5.4.1 | Yes | |
| 4:0:0 (monochrome), 4:2:2, 4:4:4 | 5.4.1 | No | `--color-format` only accepts 4:2:0. |
| Levels and tiers | Annex A | Yes | The level is derived from the frame size and rate unless `--level` is given. |
| Still picture / single picture header | 5.4.1 | No | `--avif 1` runs all intra coding with regular headers (experimental). |
| Lossless coding | 5.18.2 | No | `--lossless` is rejected. |
| Initial display delay | 5.4.1 | Yes | Signaled for random access. |
| Decoder model, buffer removal timing | 5.4.13, Annex E | No | |

## 3. Encoder features

These features are encoder choices, not AV2 syntax. They are listed for
completeness; see [Parameters](Parameters.md) for the options.

| Feature | Status | Notes |
|---------|--------|-------|
| Presets MR, M0-M5 | Yes | Presets above M5 are mapped to M5. The faster SVT-AV1 presets (M6-M13) are still in the code but not supported. |
| Random access prediction structure, hierarchical levels 0-5 | Yes | |
| Low delay, all intra | Experimental | Conformant, not tuned. |
| Real-time mode (`--rtc`) | No | Rejected. |
| CRF / CQP | Yes | |
| VBR, 1-pass and 2-pass | Yes | |
| CBR | Experimental | Low delay only. |
| Capped CRF (`--mbr`) | Yes | |
| Temporal filtering (ALT-REF) | Yes | Overlay frames are not supported. |
| Temporal dependency model (TPL) | Yes | |
| Variance boost, sharpness, luminance QP bias | Yes | |
| AC bias (`--ac-bias`) | No | Accepted, but not applied: no encoder code reads it. |
| Region of interest map | Yes | |
| Film grain denoising and synthesis | No | Rejected. |

## 4. Not supported yet: summary

Core coding tools:
- BRU (backwards reference update)
- Same-reference compound
- TIP explicit QP
- Sub-PU deblocking
- Chroma DCT only
- Parity hiding (TCQ is used instead)
- DC/AC and chroma q-index offsets, quantization matrices
- Segmentation
- Lossless coding (DPCM, WHT)
- Reference picture resampling

High-level features:
- Open-loop key frames and leading frames; switch, RAS and bridge frames
- Show existing frames, multi-frame headers, cropping window, long-term references
- Frame size changes and RPR
- Temporal, embedded and extended layer signaling, multistream, multi-view (LCR, atlas, operating point sets)
- Metadata OBUs (HDR, ITU-T T.35), content interpretation OBU (color description and timing), quantization matrix OBU, film grain
- Profiles other than Main_420_10_IP0; monochrome, 4:2:2 and 4:4:4
- Single picture header for still images; decoder model and buffer removal timing
