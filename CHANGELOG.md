# Changelog

## [v0.1] - 2026-12-22

This is the first official release of the library.

Encoder

- One-pass VBR widens the maximum q range according to the size of a large
  frame overshoot (#609).
- Optimize Cross-component transform (CCTX) using U/V coefficient correlation
  and optimize Inter Secondary Transform (IST) (#612).

Arm

- Added a Neon implementation of high-bit-depth bicubic gradient interpolation
  for optical-flow refinement (#611).

Build and CI

- The PATENTS file is re-imported from avm and renamed from `PATENTS.md` to
  `PATENTS` (#610).
- Fork pull request builds now check out the exact PR head commit (falling back
  to the triggering SHA) and locate the compile action in cone mode (#613).

## [v0.1-rc2] - 2026-12-15

Second release candidate of v0.1. The version string is `v0.1-rc2`; the
library version stays 0.1.0. It fixes the bugs found in the v0.1-rc release
tests, retunes the presets and adds Arm SIMD. Streams are still checked
against libavm `v1.0.0`.

Changes in behavior

- VBR and capped CRF are rejected for all intra coding, and capped CRF is
  rejected with low delay and with CQP (`--aq-mode 0`) (#517, #539).
- ROI maps are rejected: they need segmentation, which is not supported yet
  (#527).
- Integer option values that overflow, malformed `--force-key-frames`
  specifiers, and a regular input file with no complete frame when `-n` is
  given are rejected (#534, #540).
- The first-pass statistics are validated before the second pass uses them
  (#531).
- Bitstream, recon and statistics write errors are reported, and `svtav2`
  exits with a non-zero code (#535). The IVF header holds the number of frame
  records (#541).
- Library API calls made out of sequence, or without the buffers they need,
  return an error (#536).
- VBR, CBR and capped CRF code one picture at a time in decode order, so they
  give the same bitstream at every `--lp` and from run to run (#533, #553).
- With `--irefresh-type 1`, forced key frames (`--force-key-frames` or an API
  key picture) are coded as CRAs instead of inter frames (#573).
- `--lp` 4 to 6 use the thread counts of `--lp 3` up to 1080p.
- A q-index change on the fly is rejected on a non-key picture, as a
  resolution change is (#576).
- FFmpeg wrapper: `-g 1` selects all intra coding (#542).
- The single-view level is chosen with every Annex A limit: the maximum width
  and height, the frame header rate and the tile area times the frame header
  rate as well as the picture size, and a DPB that holds the frames of a global
  IntraBC frame. Some streams signal a higher level, for example 4.0 at
  1920x540, 2.1 at 720x200 and 7.0 at 3840x2160 and 120 fps, and frames under 16
  samples wide or high signal level 31 (#566, #607). The multi-view level counts
  the tile area in superblocks (#567).
- All intra at presets 8 and 9 (not tuned) signals no TCQ and uses parity
  hiding (#606).

Encoder

- Presets MR and M0 to M4 retuned. Adaptive MVD is used at M0.
- The encode CPU time is monotonic in the q-index at M0 to M5 (#506), and the
  QP banding of the partitioning was removed.
- The automatic TF strength fades from strength 1 at q-index 135 to strength 3
  at q-index 160, instead of jumping at q-index 136 (#538).
- VBR uses a new rate model fitted to AV2, and a CBR frame can no longer take
  more bits than the buffer holds (#537).

Fixes

- Non-conformant streams: VBR and capped CRF with recode loop level 2 (#524,
  #548), loop restoration at the bottom of the picture (#565), changes on the
  fly in low-delay CBR (#576), all intra at presets 8 and 9 (#606), and the Arm
  Neon bugs below.
- Crashes, hangs and out-of-bounds accesses: all intra 1-pass VBR hang (#517),
  low `--max-qp` (#518), 2-pass with MR or MRS (#519), cctx type map (#529),
  chroma block size of blocks without chroma (#550), warp reference lists
  (#528, #544), a NULL CDF context in mode decision (#551), AVIF with `--lp 1`
  and recon output (#569), SB256 pictures one superblock wide (#570), adjacent
  forced key frames with a short lookahead (#587).
- CRF output that depended on the thread count with several key frames (#532).
- Undefined behavior reported by UBSan on the default encode path: pointer
  arithmetic on NULL bases and negative unsigned offsets (#597).
- Rate control and quantization: the capped CRF q-index search after a recode
  (#552), the 10-bit VBR correction factor (#546), the superblock q-index range
  (#526), the TPL q-index for lossless (#547), the q-file q-index (#574), the
  `--enable-tf 2` strength (#571).
- x86: SSE4.1 high bit-depth `quantize_fp` dequantization shift (#520).
- Arm: Neon high bit-depth convolution for MV refinement block sizes (#543),
  negative CWP weights in compound averaging (#545), 10-bit variance of the
  largest blocks, TF of 4:2:2 chroma, and the tap number checks of the high
  bit-depth SR convolution.

Arm

- Neon, I8MM and SVE `warp_affine`, and Neon and SVE high bit-depth SR and
  8-tap convolutions, ported from SVT-AV1 and libaom.

Build, tests and documentation

- C-only builds (`-DCOMPILE_C_ONLY=ON`) build with the unit tests.
- The Big Buck Bunny 3D stereo test vectors are available for the multi-view
  tests.
- One contributing guide, `CONTRIBUTING.md`, with the review rules for pull
  requests and contributions made with AI tools; code guidelines in
  `Docs/CodingConventions.md`. The README states the goals and status of the
  project, an AOMedia project developed under the Software Implementation
  Working Group, and describes SVT-AV2 as AV2 on the Scalable Video Technology
  architecture. The feature table, the parameters and the appendices follow
  the code of this release.

## [v0.1-rc] - 2026-12-01

First release candidate of SVT-AV2, the open software AV2 encoder of the
Alliance for Open Media, developed under the AOMedia Software Implementation
Working Group. SVT-AV2 is derived from SVT-AV1: the encoder
architecture, picture analysis, motion estimation and rate control come from
SVT-AV1, and the AV2 coding tools are ported from libavm, the AV2 reference
software. The library and the command-line application are both named
`svtav2`. The version string is `v0.1-rc`; the library version is 0.1.0.

Conformance

- Every supported configuration is checked against the AV2 reference decoder,
  libavm `v1.0.0` (<https://github.com/AOMediaCodec/avm>): the decoder must
  reproduce the encoder reconstruction bit-exactly.
- `test/param_check` checks every user-facing option at its default, its limits
  and just outside them, without encoding by default (`--check-config`), or
  with encoding and decoding at the default preset (`--mode quick`) or at every
  supported preset (`--mode full`).

Supported configurations

- Presets MRS (-2), MR (-1) and M0 to M5. M5 is the default. Presets above M5
  are mapped to M5 with a warning; all intra coding goes up to M9.
- Random access, with hierarchical levels 0 to 5, temporal filtering (including
  key frames) and the temporal dependency model (TPL).
- Rate control: CRF (default), CQP, capped CRF, and VBR in one or two passes.
  CBR is available with low delay only.
- Adaptive quantization from TPL (`--aq-mode 2`), variance boost, and the PSNR,
  visual quality, SSIM, MS-SSIM, VMAF and image quality tunes.
- `--fast-decode` levels 0, 1 and 2.
- Input: 8-bit or 10-bit, as raw YUV or Y4M, up to 16384x8704. 4:2:0, 4:2:2 and
  4:4:4; 4:2:2 and 4:4:4 use the 4:2:0 tools, with intra blocks up to 64x64.
  The profile follows the color format: Main_420_10_IP0 by default,
  Main_422_10_IP1 and Main_444_10_IP1 for 4:2:2 and 4:4:4.
- Multi-view coding (`--num-views`): 2 to 4 views of 4:2:0 input in one stream,
  each view an embedded layer, in random access with CRF or CQP.
- Output: IVF or low-overhead OBU streams.
- Builds with CMake on Linux, macOS and Windows, with SIMD for x86-64 (SSE2 to
  AVX-512) and AArch64 (Neon, SVE).
- Experimental: low delay and all intra coding (`--pred-struct 1`, `0`,
  `--keyint 1`, `--avif 1`). They conform but are not tuned, and print a
  warning.

AV2 coding tools

The encoder uses most of the AV2 coding tools; `Docs/AV2-Feature-Support.md`
lists each tool, its status and the presets that use it. Among them:

- Partitioning: 64x64 to 256x256 superblocks, 3-way and uneven 4-way
  partitions, semi-decoupled partitioning for intra and inter frames.
- Intra: wide-angle and multiple reference line prediction, intra
  bi-prediction, data-driven intra prediction, CfL and multi-hypothesis
  cross-component prediction, palette and IntraBC for screen content.
- Inter: up to 7 references, dynamic reference lists, adaptive and joint MVD,
  flexible MV resolution, global, local, delta and extended warped motion,
  compound weighted prediction, block adaptive weighted prediction, optical
  flow and decoder-side MV refinement, temporally interpolated prediction (TIP).
- Transform and quantization: 4:1 and 16:1 transform shapes, transform
  partitioning, FDST, data-dependent and secondary transforms, cross-component
  transform, forward skip coding, trellis coded quantization.
- In-loop filters: deblocking, CDEF, cross-component sample offset (CCSO),
  guided detail filter (GDF), non-separable and pixel-classified Wiener loop
  restoration.

Not supported yet

These options are rejected with an "is not supported yet in SVT-AV2" error
(see `Docs/Parameters.md`):

- Real-time mode (`--rtc`), segmentation (`--aq-mode 1`), lossless coding, film
  grain synthesis, overlay frames, resize and reference scaling, switch frames,
  `--recode-loop 3`, HDR metadata, scene change key frames (`--scd 1`).
- Options that are not applied to the bitstream yet: the DC/AC and chroma
  q-index offsets, quantization matrices, `--max-tx-size 32`.
- Color description options are accepted, but not signaled yet.
- AV2 syntax that the encoder does not produce yet: monochrome, still picture
  and single picture headers, temporal layer signaling, embedded layers other
  than the views of multi-view coding, metadata OBUs, the decoder model.

Known limitations

- The output, the command-line options and the library API can change between
  commits.
- Resolutions above 4K need a large amount of memory at every supported preset
  and print a warning.
- Multi-view coding does not support low delay, all intra, VBR, CBR or 2-pass
  encoding, nor more than 4 views (`Docs/Appendix-Multi-View.md`).
- Upstream FFmpeg, GStreamer, HandBrake and libavif do not yet support SVT-AV2;
  `ffmpeg_plugin/` has a patch series for FFmpeg.
