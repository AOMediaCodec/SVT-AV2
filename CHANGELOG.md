# Changelog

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
