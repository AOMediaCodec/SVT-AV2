[Top level](../README.md)

# SVT-AV2 Encoder Design

This document describes the architecture of the SVT-AV2 encoder library: how the
library is driven, how a picture moves through the encoder, how the work is
parallelized, and where each part lives in the source tree. The coding tools
themselves are described in the appendices listed in [section 11](#11-appendices).

## Table of contents

1. [Introduction](#1-introduction)
2. [Terminology](#2-terminology)
3. [Library API and configuration flow](#3-library-api-and-configuration-flow)
4. [Process pipeline](#4-process-pipeline)
5. [Parallelism](#5-parallelism)
6. [Inter-process communication and data structures](#6-inter-process-communication-and-data-structures)
7. [Prediction structure and reference management](#7-prediction-structure-and-reference-management)
8. [Processing of a picture, stage by stage](#8-processing-of-a-picture-stage-by-stage)
9. [Presets and feature levels](#9-presets-and-feature-levels)
10. [Source code organization and provenance](#10-source-code-organization-and-provenance)
11. [Appendices](#11-appendices)

## 1. Introduction

SVT-AV2 is an encoder for the AV2 video coding format
([AV2 specification v1.0.0](https://av2.aomedia.org/v1.0.0/index.html)). It is
derived from SVT-AV1: the process-based architecture, the picture analysis,
motion estimation, rate control and most of the encoder-side search framework come
from SVT-AV1. The AV2 coding tools, and much of the AV2 common code (prediction,
transforms, in-loop filters, bitstream syntax), are ported from libavm, the AV2
reference software (`research-v15.0.0`), and live under
`Source/Lib/Codec/avm_compat`.

Current scope:

- Presets MR (-1), M0, M1, M2 and M3. Faster presets are mapped to M3
  (`SVT_AV2_MAX_SUPPORTED_PRESET` in `Source/API/svt_av2_enc.h`).
- Random access is the supported prediction structure. Low delay and all intra
  work and are conformant but experimental. Real-time mode is not supported.
- 8-bit and 10-bit 4:2:0 input.
- The output is checked against libavm: the reference decoder must reproduce the
  encoder reconstruction bit-exactly (`test/param_check`).

[AV2 feature support](AV2-Feature-Support.md) lists which AV2 tools and features
the encoder uses.

## 2. Terminology

| Term | Meaning |
|------|---------|
| Superblock (SB) | The largest coding block: 256x256, 128x128 or 64x64 in AV2. SVT-AV2 uses 128x128 below 720p and 256x256 from 720p at presets M3 and slower, reduced to fit the shorter frame side (`select_sb_size()` in `enc_handle.c`). |
| B64 | A 64x64 block. Picture analysis, motion estimation and TPL work on a 64x64 grid regardless of the SB size. |
| Mini-GOP | The group of pictures coded with one hierarchical prediction structure, `2^hierarchical_levels` pictures. |
| Temporal layer | The depth of a picture in the hierarchical prediction structure. Layer 0 is the base layer. |
| Segment | A rectangular group of B64s or SBs that one thread processes as a unit inside a picture-level process (section 5). |
| SCS | Sequence control set: sequence-wide state and the validated configuration. |
| PPCS | Picture parent control set: per-picture state for the pre-analysis part of the pipeline. |
| PCS | Picture control set: per-picture state for the coding part of the pipeline (mode decision to entropy coding). |
| MD | Mode decision: the rate-distortion search that picks partitions, prediction modes and transforms. |
| PD pass | Partitioning decision pass. MD runs a fast first pass (PD_PASS_0) that prunes the partition tree, then the final pass (PD_PASS_1). |
| MDS0 to MDS3 | The mode decision stages: candidates are evaluated with an increasingly accurate (and costly) cost at each stage, and pruned between stages. |
| TPL | Temporal dependency model: estimates how much each block is referenced by future pictures to modulate the quantizer. |
| TF | Temporal filtering of the source of ALT-REF (base layer) and key pictures. |
| `lp` | Level of parallelism, `--lp` (section 5). |

## 3. Library API and configuration flow

The public API is in `Source/API/svt_av2_enc.h`. A client calls:

| Call | What it does (`Source/Lib/Globals/enc_handle.c`) |
|------|-----------------------------------------------|
| `svt_av2_enc_init_handle()` | Allocates the encoder handle and fills the configuration with defaults (`svt_av2_set_default_params()` in `enc_settings.c`). |
| `svt_av2_enc_set_parameter()` | Copies the client configuration into the sequence control set (`copy_api_from_app()`), validates it (`svt_av2_verify_settings()` in `enc_settings.c`), derives the sequence-level settings (`set_param_based_on_input()`), and sizes the buffer pools (`load_default_buffer_configuration_settings()`). An invalid or unsupported configuration is rejected here with `SVT_ErrorBadParameter`. |
| `svt_av2_enc_init()` | Allocates the object pools and FIFOs, creates the process contexts and starts the threads. |
| `svt_av2_enc_stream_header()` | Returns the sequence header OBU. |
| `svt_av2_enc_send_picture()` | Copies an input picture into an input buffer (8-bit samples, or 10-bit samples split into 8 most significant and 2 least significant bits) and posts it to the pipeline. A buffer with the end-of-stream flag ends the stream. |
| `svt_av2_enc_get_packet()` | Returns the next output packet (blocking at the end of the stream and in low delay). |
| `svt_av2_enc_release_out_buffer()` | Returns a packet buffer to the pool. |
| `svt_av2_get_recon()` | Returns a reconstructed picture when `recon_enabled` is set (`--recon` in the app). |
| `svt_av2_enc_deinit()`, `svt_av2_enc_deinit_handle()` | Drain the pipeline, stop the threads and free everything. |

Parameters can also be set by name with `svt_av2_enc_parse_parameter()`, which
is what the sample application (`Source/App`) and `--svtav2-params` use. The
parameters, their ranges and their validation are documented in
[Parameters](Parameters.md).

`copy_api_from_app()` also applies forced settings, for example the mapping of
presets above M3 to M3, the all intra switch when `--keyint 1` or `--avif 1` is
given, and the overrides of the IQ and MS-SSIM tunes. `set_param_based_on_input()`
pads the frame size to a multiple of 8 internally, picks the superblock size,
and derives the lookahead, temporal filtering, TPL, and the sequence-level tool
controls (TIP, optical flow, MV refinement, SDP, reference counts).

## 4. Process pipeline

The encoder is a set of processes connected by FIFOs. Each process runs in its
own thread or pool of threads and works on one picture, or one segment of a
picture, at a time. A picture enters at the top and leaves as a packet at the
bottom. Several pictures are in flight at once, at different stages.

```mermaid
flowchart TD
    APP([svt_av2_enc_send_picture]) --> RC[Resource coordination]
    RC --> PA[Picture analysis]
    PA --> PD[Picture decision]
    PD --> ME[Motion estimation]
    ME --> IRC[Initial rate control]
    IRC --> SBO[Source-based operations]
    SBO --> TPL[TPL dispenser]
    TPL --> SBO
    SBO --> PM[Picture manager]
    PM --> RCT[Rate control]
    RCT --> MDC[Mode decision configuration]
    MDC --> MD[Mode decision / EncDec]
    MD --> DLF[Deblocking filter]
    DLF --> CDEF[CDEF + CCSO]
    CDEF --> REST[Restoration + GDF]
    REST --> EC[Entropy coding]
    EC --> PKT[Packetization]
    PKT --> OUT([svt_av2_enc_get_packet])
    PKT -. rate feedback .-> RCT
    PKT -. reference release .-> PM
    REST -. reconstructed reference .-> PM
    EC -. reference release .-> PM
```

| Process | Kernel / file | Threads | Role |
|---------|---------------|---------|------|
| Resource coordination | `svt_aom_resource_coordination_kernel()`, `resource_coordination_process.c` | 1 | Takes input pictures, allocates the PPCS, applies configuration changes, and fills the AV2 sequence header (`av2_fill_sequence_header_defaults()`). |
| Picture analysis | `svt_aom_picture_analysis_kernel()`, `pic_analysis_process.c` | N | Pads the source, builds the 1/4 and 1/16 downsampled pictures, computes statistics (variance, histograms) and detects screen content. |
| Picture decision | `svt_aom_picture_decision_kernel()`, `pd_process.c` | 1 | Reorders pictures into mini-GOPs, decides frame types, temporal layers and reference lists, and runs temporal filtering of the base layer and key pictures. |
| Motion estimation | `svt_aom_motion_estimation_kernel()`, `me_process.c` | N (segments) | Hierarchical and integer open-loop motion estimation on B64s; global motion estimation. |
| Initial rate control | `svt_aom_initial_rate_control_kernel()`, `initial_rc_process.c` | 1 | Gathers the motion estimation statistics in lookahead order. |
| Source-based operations | `svt_aom_source_based_operations_kernel()`, `src_ops_process.c` | N | Per-picture source statistics and TPL setup. |
| TPL dispenser | `svt_aom_tpl_disp_kernel()`, `src_ops_process.c` | N (segments) | Runs the TPL model on 64x64 units in a wavefront. |
| Picture manager | `svt_aom_picture_manager_kernel()`, `pic_manager_process.c` | 1 | Keeps the decoded picture buffer, starts a picture once its references are available, and releases references. |
| Rate control | `svt_aom_rate_control_kernel()`, `rc_process.c` | 1 | Picks the picture q-index (CRF/CQP, VBR, CBR) and updates the model with the actual size from packetization. |
| Mode decision configuration | `svt_aom_mode_decision_configuration_kernel()`, `md_config_process.c` | N | Picture-level setup for MD: superblock q-indexes, CDF and rate tables, TIP frame build, picture-level tool decisions. |
| Mode decision / EncDec | `svt_aom_mode_decision_kernel()`, `enc_dec_process.c`, `md_process.c`, `product_coding_loop.c` | N (segments) | Partition and mode search, transform and quantization, reconstruction, in superblock waves. |
| Deblocking filter | `svt_aom_dlf_kernel()`, `dlf_process.c` | N | Deblocking filter level search and filtering. |
| CDEF | `svt_aom_cdef_kernel()`, `cdef_process.c` | N (segments) | CDEF search and filtering, then the CCSO search. |
| Restoration | `svt_aom_rest_kernel()`, `rest_process.c` | N (segments) | Loop restoration search and filtering, GDF search, and the TIP output frame cost. |
| Entropy coding | `svt_aom_entropy_coding_kernel()`, `ec_process.c` | N (tiles) | Writes the tile data with the AV2 entropy coder. |
| Packetization | `svt_aom_packetization_kernel()`, `packetization_process.c` | 1 | Writes the frame headers and OBUs, restores display order, and outputs packets. |

The thread and buffer counts are set in
`load_default_buffer_configuration_settings()` (`enc_handle.c`). The processes
are created in `svt_av2_enc_init()`.

## 5. Parallelism

SVT-AV2 parallelizes at three levels:

- **Pictures.** Several pictures are processed at the same time in different
  processes, and in the same process when it has several threads. The picture
  manager releases a picture to the coding processes once its references are
  reconstructed, so independent pictures of a mini-GOP are coded concurrently.
- **Segments.** Inside a picture, motion estimation, temporal filtering, TPL,
  mode decision, CDEF and restoration split the picture into segments that
  threads take from a shared queue (`set_segments_numbers()` in `enc_handle.c`).
  Mode decision processes superblocks in diagonal waves, because a superblock
  depends on its left, top and top-right neighbors (Figure 1).
- **Tiles.** Entropy coding runs one task per tile.

![image5](./img/image5.png)

##### Figure 1. Segment-based processing. Light yellow segments are done; dark yellow segments are being processed in parallel.

The level of parallelism, `--lp` (0 to 6), selects the number of threads per
process. 0 picks a level from the number of cores: 1 core gives 1, 2 cores give
2, up to 5 cores give 3, up to 11 give 4, up to 23 give 5, and more give 6
(`get_default_level_of_parallelism()`). The level is not a thread count.

| Process | lp 1 | lp 2 | lp 3 | lp 4-5, or lp 6 up to 1080p | lp 6 above 1080p |
|---------|------|------|------|---------------------------|------------------|
| Picture analysis | 1 | 1 | 1 | 4 | 16 |
| Motion estimation | 1 | 20 | 25 | 25 | 25 |
| TPL dispenser | 1 | 6 | 6 | 6 | 12 |
| Mode decision configuration | 1 | 1 | 2 | 3 | 8 |
| Mode decision / EncDec | 1 | 3 | 5 | 6 | 8 |
| Deblocking | 1 | 1 | 2 | 3 | 8 |
| CDEF | 1 | 6 | 6 | 6 | 8 |
| Restoration | 1 | 1 | 2 | 4 | 10 |
| Entropy coding | 1 | 1 | 2 | 4 | 10 |

Each count is also capped by the amount of work available (segments and pictures
in flight). The six single-instance processes (resource coordination, picture
decision, initial rate control, picture manager, rate control, packetization)
always have one thread.

With `--lp 1`, the kernels run in the calling thread through a kernel dispatcher
instead of separate threads (`CONFIG_SINGLE_THREAD_KERNEL`, on by default in
`Source/API/svt_av2_config_macros.h`). The output is the same.

Memory scales with the number of pictures in flight, which grows with the
lookahead and the level of parallelism. At presets MR and M0 an encode of a small
clip can use more than 1 GB.

## 6. Inter-process communication and data structures

### System resource manager

Processes exchange work through system resource managers (SRMs,
`sys_resource_manager.c`). An SRM owns a pool of objects and two sets of FIFOs. A
producer takes an empty object, fills it and posts it as full; a consumer takes a
full object, processes it and releases it. Objects are reference counted, so an
object shared by several consumers (a reference picture, for example) returns to
its pool when the last one releases it.

![image6](./img/image6.svg)

##### Figure 2. System resource manager dataflow.

### Main objects

| Object | Defined in | Lifetime and content |
|--------|-----------|----------------------|
| `SequenceControlSet` | `sequence_control_set.h` | One per encoder instance: the validated configuration (`static_config`), the AV2 sequence header, the sequence-level tool controls and the pool sizes. |
| `PictureParentControlSet` (PPCS) | `pcs.h` | One per input picture, from resource coordination to the end of coding: frame type, temporal layer, reference lists, motion estimation results, TPL statistics, picture-level tool levels, and the libavm `AV2_COMMON` state of the picture. |
| `PictureControlSet` (PCS) | `pcs.h` | Allocated by the picture manager when a picture starts coding: per-superblock state, neighbor arrays for MD, CDEF/CCSO/restoration state, entropy coder contexts. |
| `PictureBufferDesc` | `pic_buffer_desc.h` | A picture buffer: plane pointers, strides, borders. Used for input pictures, references and reconstructions. |
| `ReferenceObject` | `reference_object.h` | A reconstructed reference picture with its 8-bit and 16-bit copies, motion field and the libavm reference buffer used for MV projection and TIP. |
| Results objects (`*_results.c`) | | Small messages that carry a picture (and a segment index) from one process to the next. |

## 7. Prediction structure and reference management

### Prediction structures

| Structure | `--pred-struct` | Status |
|-----------|-----------------|--------|
| Random access: hierarchical mini-GOPs with forward and backward references | 2 (default) | Supported |
| Low delay: hierarchical layers, references in the past only | 1 | Experimental |
| All intra: every picture is a key frame | 0, or `--keyint 1`, or `--avif 1` | Experimental |

`--hierarchical-levels` (0 to 5) sets the depth of the hierarchy; a mini-GOP has
`2^levels` pictures. The default for random access is 5 levels (6 temporal
layers, mini-GOPs of 32 pictures) with CRF/CQP and 4 levels with VBR
(`copy_api_from_app()`). With dynamic mini-GOP (`--enable-dg`, CRF only), picture
decision can switch to 4 levels for a mini-GOP
([Dynamic mini-GOP](Appendix-Dynamic-Mini-GoP.md)).

The prediction structure tables are in `pred_structure.c`. Picture decision
(`pd_process.c`) assigns each picture its temporal layer, decode order and
reference list.

### References

- The decoder picture buffer has 8 slots. At presets MR to M3 a picture uses up
  to 7 references, in both the base and the other layers (`set_mrp_ctrl()` in
  `enc_handle.c`, levels 1 and 2).
- SVT-AV2 signals the reference indices explicitly
  (`explicit_ref_frame_map` = 1 in the sequence header).
- The TIP frame, built from two references, can be used as an extra reference
  ([TIP](Appendix-TIP.md)).
- Key frames are closed-loop key frames (`OBU_CLOSED_LOOP_KEY`). The default key
  frame interval is about 5 seconds, aligned to the mini-GOP size
  (`compute_default_intra_period()`); `--keyint` overrides it.

### Lookahead

Picture decision buffers pictures ahead of coding for scene analysis, temporal
filtering and TPL. The default lookahead is derived from the mini-GOP size
(`compute_default_look_ahead()`, at most 120 pictures); `--lookahead` overrides
it. TPL needs at least one future mini-GOP. TPL is disabled in low delay, in all
intra, and with `--aq-mode 0` (`get_tpl()`).

## 8. Processing of a picture, stage by stage

1. **Resource coordination.** The input buffer gets a PPCS, and the AV2
   sequence header is filled. The sequence header is written with every key
   frame.
2. **Picture analysis.** Padding, downsampling (1/4 and 1/16), block variance
   and histograms. Screen content detection runs here (`--scm`,
   [screen content detection](Appendix-Antialiasing-Aware-Screen-Content-Detection-Mode.md)).
3. **Picture decision.** Pictures are grouped into mini-GOPs, frame types and
   references are set, and the base layer and key pictures are temporally
   filtered ([ALT-REF](Appendix-Alt-Refs.md)).
4. **Motion estimation.** Open-loop hierarchical motion estimation on the
   source, per B64, against each reference
   ([open-loop motion estimation](Appendix-Open-Loop-Motion-Estimation.md)), and
   global motion estimation where enabled
   ([global motion](Appendix-Global-Motion.md)).
5. **Initial rate control, source-based operations, TPL.** The motion statistics
   feed the TPL model, which propagates block importance backwards through the
   lookahead ([TPL](Appendix-TPL.md)).
6. **Picture manager.** The picture waits until its references are
   reconstructed, then gets a PCS.
7. **Rate control.** The picture q-index is computed
   ([rate control](Appendix-Rate-Control.md)).
8. **Mode decision configuration.** Superblock q-indexes (TPL-based delta q,
   variance boost), rate tables and CDF initialization, the TIP frame, and the
   picture-level tool levels.
9. **Mode decision and encoding.** For each superblock: PD_PASS_0 prunes the
   partition tree, then PD_PASS_1 searches partitions, prediction modes,
   transform types and sizes through MDS0 to MDS3, and the chosen blocks are
   reconstructed ([mode decision](Appendix-Mode-Decision.md),
   [transform search](Appendix-TX-Search.md),
   [quantization](Appendix-Quantization.md)).
10. **In-loop filters.** Deblocking ([DLF](Appendix-DLF.md)), then CDEF
    ([CDEF](Appendix-CDEF.md)) followed by CCSO ([CCSO](Appendix-CCSO.md)) in the
    CDEF process, then loop restoration
    ([restoration](Appendix-Restoration-Filter.md)) and GDF ([GDF](Appendix-GDF.md))
    in the restoration process. The restoration process also computes the cost
    of coding the picture as a TIP output frame. The filtered picture becomes the
    reference.
11. **Entropy coding.** The tile data is written with the AV2 multi-symbol
    arithmetic coder ([entropy coding](Appendix-Entropy-Coding.md)).
12. **Packetization.** The frame header and OBUs are written
    (`avm_bitstream.c`), pictures are put back in display order, and the packet
    is returned to the client. The packet size updates rate control.

SVT-AV2 emits `OBU_TEMPORAL_DELIMITER`, `OBU_SEQUENCE_HEADER` (with every key
frame), `OBU_CLOSED_LOOP_KEY` and `OBU_REGULAR_TILE_GROUP`. Pictures are output
with the implicit output model, so no show-existing-frame OBUs are needed.

## 9. Presets and feature levels

A preset selects a level for every speed/quality feature. The levels are derived
in `Source/Lib/Codec/enc_mode_config.c`, at three scopes:

- **Sequence.** `set_param_based_on_input()` in `enc_handle.c` sets the
  sequence-wide controls (TIP, optical flow, MV refinement, SDP, reference
  counts). `av2_fill_sequence_header_defaults()` turns them into the AV2 sequence
  header enable flags.
- **Picture.** `svt_aom_sig_deriv_multi_processes_default()` and
  `svt_aom_sig_deriv_mode_decision_config_default()` set the picture-level
  levels, which can depend on the temporal layer, the q-index and the
  resolution.
- **Block.** `svt_aom_sig_deriv_enc_dec_default()` and the MD context setup set
  the levels used inside mode decision.

Each `*_default` function has `*_allintra` and `*_rtc` variants, used for all
intra coding and for the (unsupported) real-time mode. The level-to-setting
tables are in the `set_*_ctrls()` functions of the same file. The appendices give
the levels each tool uses at MR to M3.

## 10. Source code organization and provenance

| Path | Content | Origin |
|------|---------|--------|
| `Source/API` | Public headers. `svt_av2_debug_macros.h` holds development switches. | SVT-AV1, renamed |
| `Source/App` | Sample application `SvtAv2EncApp`: command line, Y4M/YUV input, IVF/OBU output. | SVT-AV1 |
| `Source/Lib/Globals` | API entry points (`enc_handle.c`), configuration defaults and validation (`enc_settings.c`). | SVT-AV1, extended |
| `Source/Lib/Codec` | Encoder processes, mode decision, rate control, motion estimation, TPL, temporal filtering, reference management, the libavm glue, and the bitstream writer (`avm_bitstream.c`). | SVT-AV1 framework, AV2 code added |
| `Source/Lib/Codec/avm_compat` | Code ported from libavm `research-v15.0.0`, in libavm's `av2/common`, `av2/encoder` and `avm_dsp` layout: AV2 prediction (including TIP, optical flow, warped motion, DIP), transforms, quantization (TCQ, trellis), CDEF, CCSO, GDF, loop restoration, and encoder searches (interpolation filter, CCSO, restoration, palette). | libavm |
| `Source/Lib/C_DEFAULT`, `Source/Lib/ASM_*` | C reference kernels and SIMD kernels (SSE2 to AVX-512, Neon, SVE, SVE2), selected at run time (`common_dsp_rtcd.c`, `aom_dsp_rtcd.c`). | SVT-AV1 and libavm, plus new AV2 kernels |
| `test` | Unit tests (`SvtAv2UnitTests`), API tests (`SvtAv2ApiTests`), end-to-end tests, and the parameter checks (`test/param_check`). | SVT-AV1, extended |

The appendices include a code provenance section for each tool.

## 11. Appendices

Prediction:
- [Mode decision and partitioning](Appendix-Mode-Decision.md)
- [Intra prediction](Appendix-Intra-Prediction.md)
- [Chroma from luma and MHCCP](Appendix-CfL.md)
- [Palette prediction](Appendix-Palette-Prediction.md)
- [Intra block copy](Appendix-Intra-Block-Copy.md)
- [MV prediction and coding](Appendix-MV-Prediction-and-Coding.md)
- [Compound mode prediction](Appendix-Compound-Mode-Prediction.md)
- [Block adaptive weighted prediction](Appendix-BAWP.md)
- [Temporally interpolated prediction (TIP)](Appendix-TIP.md)
- [Optical flow and MV refinement](Appendix-Optical-Flow-and-MV-Refinement.md)
- [Warped motion](Appendix-Local-Warped-Motion.md)
- [Global motion](Appendix-Global-Motion.md)
- [Sub-pel and interpolation filter search](Appendix-Compliant-Subpel-Interpolation-Filter-Search.md)
- [Open-loop motion estimation](Appendix-Open-Loop-Motion-Estimation.md)

Transform, quantization and entropy coding:
- [Transform search](Appendix-TX-Search.md)
- [Forward skip coding](Appendix-Forward-Skip-Coding.md)
- [Quantization](Appendix-Quantization.md)
- [Entropy coding](Appendix-Entropy-Coding.md)

In-loop filters:
- [Deblocking](Appendix-DLF.md)
- [CDEF](Appendix-CDEF.md)
- [CCSO](Appendix-CCSO.md)
- [GDF](Appendix-GDF.md)
- [Loop restoration](Appendix-Restoration-Filter.md)

Encoder control:
- [Rate control](Appendix-Rate-Control.md)
- [TPL](Appendix-TPL.md)
- [ALT-REF and temporal filtering](Appendix-Alt-Refs.md)
- [Dynamic mini-GOP](Appendix-Dynamic-Mini-GoP.md)
- [Variance boost](Appendix-Variance-Boost.md)
- [Screen content detection](Appendix-Antialiasing-Aware-Screen-Content-Detection-Mode.md)
