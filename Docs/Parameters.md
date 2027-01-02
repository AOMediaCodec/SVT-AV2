[Top level](../README.md)

# SVT-AV2 Parameters

This page lists every option of the sample application `svtav2`, which
maps one to one onto the library configuration (`SvtAv2EncConfiguration` in
`Source/API/svt_av2_enc.h`). The defaults, ranges and messages below come from
the code: `Source/App/app_config.c` (command line), `Source/Lib/Globals/enc_settings.c`
(`svt_av2_set_default_params()`, `svt_av2_verify_settings()`,
`svt_av2_enc_parse_parameter()`), and `Source/Lib/Globals/enc_handle.c`
(`copy_api_from_app()`, which applies forced settings).

Every value in these tables is exercised by [test/param_check](../test/param_check/README.md).
By default it checks in a few seconds, without encoding, that valid values are
accepted and invalid values rejected. Its `quick` and `full` modes also encode
every valid value and require the AV2 reference decoder to reproduce the
encoder reconstruction. Keep the tables,
the code and `test/param_check/param_table.py` in sync.

## Usage

```bash
svtav2 -i input.y4m -b output.ivf --preset 3 --crf 140
```

Options can be given in three ways:

- On the command line, as listed below.
- In a configuration file passed with `-c`, one `Key : value` per line, using
  the "Config file key" column (see `Config/Sample.cfg`).
- With `--svtav2-params key=value:key=value`, or through the library call
  `svt_av2_enc_parse_parameter()`, where the key is the long option name without
  the leading dashes, for example `--svtav2-params preset=2:crf=120`.

To check a configuration without encoding, add `--check-config`. The encoder
validates the options and prints its warnings and errors, then exits: exit code
0 means the configuration is accepted. With `--passes 2`, only the first pass
is checked. `test/param_check/param_check.py` uses it to check every case of
its parameter table in a few seconds.

## Scope

- **Presets:** MRVS (-3), MRS (-2), MR (-1), M0, M1, M2, M3, M4, M5. Presets
  above 5 are mapped to 5 with a warning. The default is 5. Where a
  document does not name MRVS, what it says about MRS applies to MRVS, and MRS
  uses the settings of MR, with the MRLS level of MRVS.
- **Prediction structures:** random access (default) is supported. Low delay
  (`--pred-struct 1`) and all intra (`--pred-struct 0`, `--keyint 1`, `--avif 1`)
  are experimental and print a warning. Real-time mode (`--rtc 1`) is rejected.
- **Input:** 8-bit or 10-bit, any size up to 16384x8704. 4:2:0, 4:2:2 and
  4:4:4 (4:2:2 and 4:4:4 limit intra blocks to 64x64; see
  [AV2 Feature Support](AV2-Feature-Support.md#24-formats-profiles-and-levels)).
- **Multi-view:** 2 to 4 views (`--num-views`) of 4:2:0 input, in random
  access with CRF or CQP; see [Multi-view Options](#multi-view-options).
- **Rate control:** CRF/CQP (default), capped CRF (`--mbr`), VBR (1-pass and
  2-pass). Capped CRF and VBR need random access. CBR is only available with
  low delay.

## Rules between options

The encoder rejects these combinations (`svt_av2_verify_settings()`):

| Rule                                                                                                                                                                                                                                                                               | Message prefix                                                               |
| ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------- |
| `--tbr` needs `--rc 1` or `--rc 2`.                                                                                                                                                                                                                                                | Target Bitrate only supported when --rc is 1/2                               |
| `--mbr` needs `--rc 0` (capped CRF), random access and adaptive quantization: it is rejected with all intra, low delay and `--aq-mode 0`.                                                                                                                                          | Max Bitrate ...                                                              |
| `--rc 2` (CBR) needs `--pred-struct 1`; `--rc 1` (VBR) does not allow it, nor all intra (`--pred-struct 0`, `--keyint 1`, `--avif 1`).                                                                                                                                             | CBR / VBR Rate control is currently not supported for ...                    |
| `--force-key-frames` is not available with VBR.                                                                                                                                                                                                                                    | Force key frames is not supported for VBR mode                               |
| `--aq-mode 0` needs `--rc 0`.                                                                                                                                                                                                                                                      | Adaptive quantization can not be turned OFF when RC ON                       |
| `--passes 2` and `--pass` need VBR, closed GOP (`--irefresh-type 2`) and random access.                                                                                                                                                                                            | CRF does not support multi-pass / Multi-pass encode only supports closed-gop |
| `--keyint -1` is CRF only.                                                                                                                                                                                                                                                         | keyint = -1 is not supported for modes other than CRF                        |
| `--startup-mg-size`, `--startup-qp-offset` are CRF only; the startup mini-GOP must not be deeper than `--hierarchical-levels`.                                                                                                                                                     | Startup MG size / q-index offset only supports CRF/CQP                       |
| `--gop-constraint-rc` needs VBR and a GOP longer than 119 frames.                                                                                                                                                                                                                  | Gop constraint rc is only supported with VBR mode                            |
| `--tune 2` (SSIM), `3` (IQ), `4` (MS-SSIM), `5` (VMAF) need CRF. SSIM and MS-SSIM do not allow low delay; VMAF needs random access; IQ needs all intra or low delay.                                                                                                               | Tune ... only supports ...                                                   |
| `--key-frame-qindex-offset` needs `--use-fixed-qindex-offsets 1` or `2`.                                                                                                                                                                                                           | key-frame-qindex-offset only applies with use-fixed-qindex-offsets           |
| `--min-qp` must not exceed `--max-qp`; `--qm-min` must not exceed `--qm-max`.                                                                                                                                                                                                      | MinQIndexAllowed must be smaller than or equal to MaxQIndexAllowed           |
| 4:2:2 input needs `--profile 3` or `31`, 4:4:4 input `--profile 4` or `31` (the encoder raises a lower profile first, so only `--profile 4` with 4:2:2 input is rejected). `--color-format 0` is rejected.                                                                         | 4:2:2 color format requires profile 3 or 31                                  |
| `--num-views` 2 to 4 needs random access with CRF or CQP (no capped CRF, VBR, CBR or multi-pass) and 4:2:0 input, and allows at most 5, 3 or 2 hierarchical levels for 2, 3 or 4 views. Forward key frames, the q-index file and the ROI map are not available with several views. | Multi-view coding does not support ...                                       |

## Values the encoder sets for you

Some options are changed by the encoder before encoding. Where this happens it
prints a warning.

| Situation                                                                          | What happens                                                                                                                                          |
| ---------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--preset` above 5                                                                 | Mapped to 5.                                                                                                                                          |
| All intra (`--pred-struct 0`, `--keyint 1`, `--avif 1`) with `--preset -3` to `-1` | Mapped to preset 0. Presets 6 to 9 are kept in all intra, and presets above 9 are mapped to 9.                                                        |
| `--tune 3` (IQ) or `--tune 4` (MS-SSIM)                                            | Sharpness, variance boost strength and curve, quantization matrix levels (and for IQ the transform size and screen content mode) are set by the tune. |
| Low delay with `--tune 0`                                                          | Tune is set to 1.                                                                                                                                     |
| Sources smaller than 64x64                                                         | `--aq-mode` is set to 0 and loop restoration is turned off.                                                                                           |
| `--enable-dg 1` with VBR/CBR, 4K and above, low delay or all intra, or multi-pass  | Dynamic mini-GOP is turned off.                                                                                                                       |
| `--enable-tf 0`                                                                    | `--enable-kf-tf` is turned off. All intra turns temporal filtering off.                                                                               |
| `--hierarchical-levels` with all intra                                             | Set to 2 (it has no effect).                                                                                                                          |
| 4:2:2 or 4:4:4 input                                                               | The encoder raises `--profile` to 3 (4:2:2) or 4 (4:4:4) if the given profile does not allow the chroma format.                                       |
| `--num-views` 2 to 4 without `--hierarchical-levels`                               | The hierarchical levels are lowered to 5, 3 or 2 for 2, 3 or 4 views (an info message), so that the DPB holds the hidden pictures of every view.      |
| `--profile` with `--num-views` 2 to 4                                              | The encoder lowers `--profile` to 1                                                                                                                   |

## Not supported yet

These options are kept for API stability but every value other than the default
is rejected with an "is not supported yet in SVT-AV2" error. Each of them either
crashed, produced streams that the AV2 reference decoder rejects or decodes
differently from the encoder, or had no effect on the output.

| Option                                                                                                                         | Reason                                                                                                              |
| ------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------- |
| `--rtc 1`                                                                                                                      | Real-time mode forces preset M7 or above, which is not supported.                                                   |
| `--aq-mode 1`                                                                                                                  | Segmentation is not implemented for AV2.                                                                            |
| `--roi-map-file`                                                                                                               | ROI maps use segmentation, which is not implemented for AV2.                                                        |
| `--lossless 1`                                                                                                                 | Lossless coding is not implemented for AV2.                                                                         |
| `--film-grain`, `--fgs-table`                                                                                                  | Film grain synthesis is not implemented for AV2.                                                                    |
| `--enable-overlays 1`                                                                                                          | Overlay frames produce non-conformant streams.                                                                      |
| `--recode-loop 3`                                                                                                              | Recoding all frames produces non-conformant streams.                                                                |
| `--resize-mode`, `--frame-resz-events`, `--frame-resz-*denoms`                                                                 | Reference scaling crashes.                                                                                          |
| `--sframe-dist`, `--sframe-posi`                                                                                               | Switch frames crash.                                                                                                |
| `--forced-max-frame-width/height` different from the source size                                                               | Crashes.                                                                                                            |
| `--mastering-display`, `--content-light`                                                                                       | The AV2 metadata OBUs are not implemented. Metadata attached to pictures through the API is dropped with a warning. |
| `--luma-y-dc-qindex-offset`, `--chroma-u/v-dc/ac-qindex-offset`, `--chroma-qindex-offsets`, `--key-frame-chroma-qindex-offset` | Not applied to the bitstream.                                                                                       |
| `--enable-qm 1`                                                                                                                | Not applied to the bitstream.                                                                                       |
| `--max-tx-size 32`                                                                                                             | Not applied.                                                                                                        |
| `--scd 1`                                                                                                                      | Scene changes are handled in mode decision; no key frame is inserted.                                               |
| `--color-primaries`, `--transfer-characteristics`, `--matrix-coefficients`, `--color-range`, `--chroma-sample-position`        | Accepted, but ignored with a warning: the AV2 content interpretation OBU is not implemented.                        |

## Options

### Encoder Global Options

| Option                      | Config file key            | Description                                                                                                                                                                                                            |
| --------------------------- | -------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--width`, `-w`             | `SourceWidth`              | Frame width in pixels, inferred if y4m, default is 0 [1-16384]                                                                                                                                                         |
| `--height`, `-h`            | `SourceHeight`             | Frame height in pixels, inferred if y4m, default is 0 [1-8704]                                                                                                                                                         |
| `--forced-max-frame-width`  | `ForcedMaximumFrameWidth`  | Maximum frame width value to force, only the source width is supported, default is 0 [0: source width]                                                                                                                 |
| `--forced-max-frame-height` | `ForcedMaximumFrameHeight` | Maximum frame height value to force, only the source height is supported, default is 0 [0: source height]                                                                                                              |
| `--frames`, `-n`            | `FrameToBeEncoded`         | Number of frames to encode. Regular files loop if needed. Y4M pipes must supply all requested frames. A partial Y4M frame on a pipe is an error even with `-n 0`. Default is 0 [0: until EOF, 1-`(2^63)-1`]            |
| `--skip`                    | `FrameToBeSkipped`         | Number of frames to skip. Default is 0 [0: don`t skip, 1-`(2^63)-1`]                                                                                                                                                   |
| `--nb`                      | `BufferedInput`            | Buffer `n` input frames into memory and use them to encode, default is -1 [-1: no frames buffered, 1-`(2^31)-1`]                                                                                                       |
| `--color-format`            | `EncoderColorFormat`       | Color format, yuv400 is not supported at this time, default is 1 [0: yuv400, 1: yuv420, 2: yuv422, 3: yuv444]                                                                                                          |
| `--profile`                 | `Profile`                  | Bitstream profile, default is 0 [0-2: main 4:2:0 10-bit interoperability point 0-2, 3: main 4:2:2 10-bit, 4: main 4:4:4 10-bit, 31: configurable]                                                                      |
| `--level`                   | `Level`                    | Bitstream level, defined in Annex A of the AV2 spec, default is 0 [0: autodetect from input, 2.0-7.3]                                                                                                                  |
| `--fps-num`                 | `FrameRateNumerator`       | Input video frame rate numerator, inferred if y4m, default is 60000 [1-2^32-1], frame rate up to 240 fps                                                                                                               |
| `--fps-denom`               | `FrameRateDenominator`     | Input video frame rate denominator, inferred if y4m, default is 1000 [1-2^32-1]                                                                                                                                        |
| `--input-depth`             | `EncoderBitDepth`          | Input video file and output bitstream bit-depth, default is 8 [8, 10]                                                                                                                                                  |
| `--inj`                     | `Injector`                 | Inject pictures to the library at defined frame rate, default is 0 [0-1]                                                                                                                                               |
| `--inj-frm-rt`              | `InjectorFrameRate`        | Set injector frame rate, only applicable with `--inj 1`, default is 60 [0-240]                                                                                                                                         |
| `--enable-stat-report`      | `StatReport`               | Calculates and outputs PSNR SSIM metrics at the end of encoding, default is 0 [0-1]                                                                                                                                    |
| `--asm`                     | `Asm`                      | Limit assembly instruction set, default is max [x86-64: c, mmx, sse, sse2, sse3, ssse3, sse4_1, sse4_2, avx, avx2, avx512, avx512icl, max; AArch64: c, neon, crc32, neon_rdm, neon_dotprod, neon_i8mm, sve, sve2, max] |
| `--lp`                      | `LevelOfParallelism`       | Amount of parallelism to use. 0 means choose the level based on machine core count. Refer to Appendix A.1 of the user guide, default is 0 [0, 6]                                                                       |

### Rate Control Options

| Option                             | Config file key              | Description                                                                                                                                                                                                                                                             |
| ---------------------------------- | ---------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--rc`                             | `RateControlMode`            | Rate control mode, default is 0 [0: CRF or CQP (if `--aq-mode` is 0), 1: VBR, 2: CBR]                                                                                                                                                                                   |
| `-q`                               | `QP`                         | Initial q-index value, default is 140 (effective: 8-bit 140, 10-bit 188), range depends on bit-depth [8-bit: 0-255, 10-bit: -48-255]                                                                                                                                    |
| `--tbr`                            | `TargetBitRate`              | Target Bitrate (kbps), only applicable for VBR encoding, default is 2000 [1-100000]                                                                                                                                                                                     |
| `--mbr`                            | `MaxBitRate`                 | Maximum Bitrate (kbps) only applicable for CRF encoding, default is 0 [1-100000]                                                                                                                                                                                        |
| `--use-q-file`                     | `UseQpFile`                  | Overwrite the encoder default picture based QP assignments and use QP values from `--qpfile`, default is 0 [0-1]                                                                                                                                                        |
| `--qpfile`                         | `QpFile`                     | Path to a file containing per picture QP value separated by newlines                                                                                                                                                                                                    |
| `--max-qp`                         | `MaxQpAllowed`               | Maximum (highest) q-index, only applicable for VBR, default is 255, range depends on bit-depth [8-bit: 0-255, 10-bit: -48-255]                                                                                                                                          |
| `--min-qp`                         | `MinQpAllowed`               | Minimum (lowest) q-index, only applicable for VBR, default is 1 (10-bit: -47), range depends on bit-depth [8-bit: 0-255, 10-bit: -48-255]                                                                                                                               |
| `--aq-mode`                        | `AdaptiveQuantization`       | Set adaptive QP level, default is 2 [0: off, 2: deltaq pred efficiency], 1 (segmentation based) is not supported yet                                                                                                                                                    |
| `--use-fixed-qindex-offsets`       | `UseFixedQIndexOffsets`      | Overwrite the encoder default hierarchical layer based QP assignment and use fixed Q index offsets, default is 0 [0-2]                                                                                                                                                  |
| `--key-frame-qindex-offset`        | `KeyFrameQIndexOffset`       | Overwrite the encoder default keyframe Q index assignment, only with --use-fixed-qindex-offsets, default is 0 [-64-63]                                                                                                                                                  |
| `--key-frame-chroma-qindex-offset` | `KeyFrameChromaQIndexOffset` | Chroma keyframe Q index offset, not supported yet, default is 0 [0]                                                                                                                                                                                                     |
| `--qindex-offsets`                 | `QIndexOffsets`              | list of luma Q index offsets per hierarchical layer, separated by `,` with each offset in the range of [-64-63], only applicable with --use-fixed-qindex-offsets, default is `0,0,..,0`                                                                                 |
| `--chroma-qindex-offsets`          | `ChromaQIndexOffsets`        | list of chroma Q index offsets per hierarchical layer, separated by `,` with each offset in the range of [-64-63], not supported yet, default is `0,0,..,0`                                                                                                             |
| `--luma-y-dc-qindex-offset`        | `LumaYDCQindexOffset`        | Luma Y DC Qindex Offset, not supported yet, default is 0 [0]                                                                                                                                                                                                            |
| `--chroma-u-dc-qindex-offset`      | `ChromaUDCQindexOffset`      | Chroma U DC Qindex Offset, not supported yet, default is 0 [0]                                                                                                                                                                                                          |
| `--chroma-u-ac-qindex-offset`      | `ChromaUACQindexOffset`      | Chroma U AC Qindex Offset, not supported yet, default is 0 [0]                                                                                                                                                                                                          |
| `--chroma-v-dc-qindex-offset`      | `ChromaVDCQindexOffset`      | Chroma V DC Qindex Offset, not supported yet, default is 0 [0]                                                                                                                                                                                                          |
| `--chroma-v-ac-qindex-offset`      | `ChromaVACQindexOffset`      | Chroma V AC Qindex Offset, not supported yet, default is 0 [0]                                                                                                                                                                                                          |
| `--lambda-scale-factors`           | `LambdaScaleFactors`         | list of scale factor for lambda values used for different frame types defined by SvtAv2FrameUpdateType, separated by `,` with each scale factor as integer. value divided by 128 is the actual scale factor in float, must be non-negative, default is `128,128,..,128` |
| `--undershoot-pct`                 | `UnderShootPct`              | Only for VBR, allowable datarate undershoot (min) target (percentage), default is 25, but can change based on rate control [0-100]                                                                                                                                      |
| `--overshoot-pct`                  | `OverShootPct`               | Only for VBR, allowable datarate overshoot (max) target (percentage), default is 25, but can change based on rate control [0-100]                                                                                                                                       |
| `--mbr-overshoot-pct`              | `MbrOverShootPct`            | Only for Capped CRF, allowable datarate overshoot (max) target (percentage), default is 50, but can change based on rate control [0-100]                                                                                                                                |
| `--max-intra-bitrate-pct`          | `MaxIntraBitratePct`         | Max bitrate for intra frames as a percentage of the target bitrate, 0 to disable, default is 300                                                                                                                                                                        |
| `--max-inter-bitrate-pct`          | `MaxInterBitratePct`         | Max bitrate for inter frames as a percentage of the target bitrate, 0 to disable, default is 0                                                                                                                                                                          |
| `--gop-constraint-rc`              | `GopConstraintRc`            | Enable GoP constraint rc. When enabled, the rate control matches the target rate for each GoP, default is 0 [0-1]                                                                                                                                                       |
| `--buf-sz`                         | `BufSz`                      | Client buffer size (ms), only applicable for CBR, default is 1000 [20-10000]                                                                                                                                                                                            |
| `--buf-initial-sz`                 | `BufInitialSz`               | Client initial buffer size (ms), only applicable for CBR, default is 600 [20-10000]                                                                                                                                                                                     |
| `--buf-optimal-sz`                 | `BufOptimalSz`               | Client optimal buffer size (ms), only applicable for CBR, default is 600 [20-10000]                                                                                                                                                                                     |
| `--recode-loop`                    | `RecodeLoop`                 | Recode loop level, default is 4 [0: off, 1: key frames and frames over the maximum bandwidth, 2: key and ARF frames, 4: preset based], 3 (all frames) is not supported yet                                                                                              |
| `--minsection-pct`                 | `MinSectionPct`              | GOP min bitrate (expressed as a percentage of the target rate), default is 0 [0-100]                                                                                                                                                                                    |
| `--maxsection-pct`                 | `MaxSectionPct`              | GOP max bitrate (expressed as a percentage of the target rate), default is 2000 [0-10000]                                                                                                                                                                               |
| `--enable-qm`                      | `EnableQM`                   | Quantisation matrices, not supported yet, default is 0 [0]                                                                                                                                                                                                              |
| `--qm-min`                         | `MinQmLevel`                 | Min quant matrix flatness, default is 8 [0-15]                                                                                                                                                                                                                          |
| `--qm-max`                         | `MaxQmLevel`                 | Max quant matrix flatness, default is 15 [0-15]                                                                                                                                                                                                                         |
| `--chroma-qm-min`                  | `MinChromaQmLevel`           | Min chroma quant matrix flatness, default is 8 [0-15]                                                                                                                                                                                                                   |
| `--chroma-qm-max`                  | `MaxChromaQmLevel`           | Max chroma quant matrix flatness, default is 15 [0-15]                                                                                                                                                                                                                  |
| `--roi-map-file`                   | `RoiMapFile`                 | Enable Region Of Interest and specify a picture based QP Offset map file, not supported yet, default is off                                                                                                                                                             |
| `--tf-strength`                    | `TemporalFilteringStrength`  | Adjust temporal filtering strength, default is automatic: 1 up to q-index 135, 3 from q-index 160, faded from 1 to 3 in between [0-4]                                                                                                                                   |
| `--luminance-qp-bias`              | `LuminanceQpBias`            | Adjusts a frame's QP based on its average luma value, default is 0 [0-100]                                                                                                                                                                                              |
| `--sharpness`                      | `Sharpness`                  | Bias towards decreased/increased sharpness, default is 0 [-7 to 7]                                                                                                                                                                                                      |

### Multi-pass Options

| Option     | Config file key | Description                                                                                                                 |
| ---------- | --------------- | --------------------------------------------------------------------------------------------------------------------------- |
| `--pass`   | `Pass`          | Multi-pass selection, pass 2 is only available for VBR, default is 0 [0: single pass encode, 1: first pass, 2: second pass] |
| `--stats`  | `Stats`         | Filename for multi-pass encoding, default is "svtav2_2pass.log"                                                             |
| `--passes` | `Passes`        | Number of encoding passes, default is 1 [1: one pass encode, 2: multi-pass encode, VBR only]                                |

### GOP size and type Options

| Option                  | Config file key        | Description                                                                                                                                                                           |
| ----------------------- | ---------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--keyint`              | `Keyint`               | GOP size (frames), default is -2 [-2: ~5 seconds, -1: "infinite" and only applicable for CRF, 0: same as -1]                                                                          |
| `--irefresh-type`       | `IntraRefreshType`     | Intra refresh type, default is 2 [1: FWD Frame (Open GOP), 2: KEY Frame (Closed GOP)]                                                                                                 |
| `--scd`                 | `SceneChangeDetection` | Scene change detection is not supported, default is 0 [0]                                                                                                                             |
| `--lookahead`           | `Lookahead`            | Number of frames in the future to look ahead, not including minigop, temporal filtering, and rate control, default is -1 [-1: auto, 0-120]                                            |
| `--hierarchical-levels` | `HierarchicalLevels`   | Set hierarchical levels beyond the base layer, default is chosen by the encoder [0: flat, 1: 2 temporal layers, 2: 3 temporal layers, 3: 4 temporal layers, 4: 5 layers, 5: 6 layers] |
| `--pred-struct`         | `PredStructure`        | Set prediction structure, default is 2 [0: all intra (experimental), 1: low delay (experimental), 2: random access]                                                                   |
| `--rtc`                 | `RealTime`             | Real-time mode, not supported yet, default is 0 [0]                                                                                                                                   |
| `--force-key-frames`    | `ForceKeyFrames`       | Force key frames at the comma separated specifiers. `#f` for frames, `#.#s` for seconds                                                                                               |
| `--startup-mg-size`     | `StartupMgSize`        | Specify another mini-gop configuration for the first mini-gop after the key-frame, CRF only, default is 0 [0: OFF, 2: 3 temporal layers, 3: 4 temporal layers, 4: 5 temporal layers]  |
| `--startup-qp-offset`   | `StartupGopQpOffset`   | Specify an offset to the input-qp of the startup GOP prior to the picture-qp derivation, CRF only, default is 0 [-63,63]                                                              |

### AV2 Specific Options

| Option                   | Config file key       | Description                                                                                                                                                                                                                                                                                                                                  |
| ------------------------ | --------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--tile-rows`            | `TileRow`             | Number of tile rows to use, `TileRow == log2(x)`, default is 0 [0-6]                                                                                                                                                                                                                                                                         |
| `--tile-columns`         | `TileCol`             | Number of tile columns to use, `TileCol == log2(x)`, default is 0 [0-4]                                                                                                                                                                                                                                                                      |
| `--enable-dlf`           | `LoopFilterEnable`    | Deblocking loop filter control, default is 1 [0-2]                                                                                                                                                                                                                                                                                           |
| `--enable-cdef`          | `CDEFLevel`           | Enable Constrained Directional Enhancement Filter, default is preset based [0: off, 1: preset based]                                                                                                                                                                                                                                         |
| `--enable-restoration`   | `EnableRestoration`   | Enable loop restoration filter, default is -1 [-1: preset based, 0-1]                                                                                                                                                                                                                                                                        |
| `--enable-gdf`           | `EnableGdf`           | Enable Guided Detail Filter, default is -1 [-1: preset based, 0-1]                                                                                                                                                                                                                                                                           |
| `--enable-mfmv`          | `Mfmv`                | Motion Field Motion Vector control, default is -1 [-1: auto, 0-1]                                                                                                                                                                                                                                                                            |
| `--enable-dg`            | `EnableDg`            | Dynamic GoP control, default is 1 [0-1]                                                                                                                                                                                                                                                                                                      |
| `--fast-decode`          | `FastDecode`          | Fast Decoder levels, default is 0 [0-2]                                                                                                                                                                                                                                                                                                      |
| `--enable-tf`            | `EnableTf`            | Enable ALT-REF (temporally filtered) frames, default is 1 [0-2]                                                                                                                                                                                                                                                                              |
| `--enable-kf-tf`         | `EnableTfKey`         | Enable MCTF for key frames, default is 1 [0-1]                                                                                                                                                                                                                                                                                               |
| `--enable-overlays`      | `EnableOverlays`      | Overlay pictures, not supported yet, default is 0 [0]                                                                                                                                                                                                                                                                                        |
| `--tune`                 | `Tune`                | Optimize the encoding process for different desired outcomes [0 = VQ, 1 = PSNR, 2 = SSIM, 3 = IQ (Image Quality), all intra only], 4 = MS_SSIM (MS_SSIM and SSIMULACRA2 optimized mode), 5 = VMAF, default is 1 [0-5]                                                                                                                        |
| `--scm`                  | `ScreenContentMode`   | Set screen content detection level, default is 2 [0: off, 1: on, 2: content adaptive (anti-alias aware)]                                                                                                                                                                                                                                     |
| `--film-grain`           | `FilmGrain`           | Film grain synthesis, not supported yet, default is 0 [0]                                                                                                                                                                                                                                                                                    |
| `--film-grain-denoise`   | `FilmGrainDenoise`    | Apply denoising when film grain is ON, default is 0 [0: no denoising, film grain data is still in frame header, 1: level of denoising is set by the film-grain parameter]                                                                                                                                                                    |
| `--fgs-table`            | `FilmGrainTable`      | Film grain model table path, not supported yet                                                                                                                                                                                                                                                                                               |
| `--sframe-dist`          | `SframeInterval`      | S-Frame interval (frames), switch frames are not supported yet, default is 0 [0]                                                                                                                                                                                                                                                             |
| `--sframe-mode`          | `SframeMode`          | S-Frame insertion mode ([1-3], 1: the considered frame will be made into an S-Frame only if it is an altref frame, 2: the next altref frame will be made into an S-Frame[default], 3: adjust minigop size to make an S-Frame at specific position, 4: adjust minigop size to make an S-Frame inserting at specific position in decode order) |
| `--sframe-posi`          | `SframePositions`     | S-Frame insertion positions, a list separated by ',', S-Frame process inserts by the specified frame numbers (0 based), only applicable for mode 3                                                                                                                                                                                           |
| `--sframe-qp`            | `SframeQPs`           | S-Frame setup qp, a list separated by ',', QP value(s) set with S-Frame insertion                                                                                                                                                                                                                                                            |
| `--sframe-qp-offset`     | `SframeQPOffsets`     | S-Frame setup qp offset, a list separated by ',', QP offset value(s) set with S-Frame insertion                                                                                                                                                                                                                                              |
| `--resize-mode`          | `ResizeMode`          | Resize mode, reference scaling is not supported yet, default is 0 [0: none]                                                                                                                                                                                                                                                                  |
| `--resize-denom`         | `ResizeDenom`         | Resize denominator, only applicable for mode == 1 [8-16]                                                                                                                                                                                                                                                                                     |
| `--resize-kf-denom`      | `ResizeKfDenom`       | Resize denominator for key frames, only applicable for mode == 1 [8-16]                                                                                                                                                                                                                                                                      |
| `--frame-resz-events`    | `ResizeFrameEvts`     | Resize frame events, in a list separated by ',', a reference scaling process starts from the given frame number with new denominators, only applicable for mode == 4                                                                                                                                                                         |
| `--frame-resz-kf-denoms` | `ResizeFrameKFDenoms` | Resize denominator for key frames in event, in a list separated by ',', only applicable for mode == 4                                                                                                                                                                                                                                        |
| `--frame-resz-denoms`    | `ResizeFrameDenoms`   | Resize denominator in event, in a list separated by ',', only applicable for mode == 4                                                                                                                                                                                                                                                       |
| `--lossless`             | `Lossless`            | Lossless coding, not supported yet, default is 0 [0]                                                                                                                                                                                                                                                                                         |
| `--avif`                 | `Avif`                | Enable still-picture coding (experimental), default is 0 [0-1]                                                                                                                                                                                                                                                                               |

### Color Description Options

| Option                       | Config file key           | Description                                                                                                          |
| ---------------------------- | ------------------------- | -------------------------------------------------------------------------------------------------------------------- |
| `--color-help`               | -                         | Metadata help from user guide Appendix A.2                                                                           |
| `--color-primaries`          | `ColorPrimaries`          | Color primaries, not signaled in the bitstream yet, refer to --color-help. Default is 2 [0-12, 22]                   |
| `--transfer-characteristics` | `TransferCharacteristics` | Transfer characteristics, not signaled in the bitstream yet, refer to --color-help. Default is 2 [0-22]              |
| `--matrix-coefficients`      | `MatrixCoefficients`      | Matrix coefficients, not signaled in the bitstream yet, refer to --color-help. Default is 2 [0-14]                   |
| `--color-range`              | `ColorRange`              | Color range, not signaled in the bitstream yet, default is 0 [0: Studio, 1: Full]                                    |
| `--chroma-sample-position`   | `ChromaSamplePosition`    | Chroma sample position, default is 'unknown' ['unknown', 'vertical'/'left', 'colocated'/'topleft']                   |
| `--mastering-display`        | `MasteringDisplay`        | Mastering display metadata in the format of "G(x,y)B(x,y)R(x,y)WP(x,y)L(max,min)", HDR metadata is not supported yet |
| `--content-light`            | `ContentLightLevel`       | Set content light level in the format of "max_cll,max_fall", HDR metadata is not supported yet                       |

### Psychovisual Options

| Option                         | Config file key           | Description                                                                                                 |
| ------------------------------ | ------------------------- | ----------------------------------------------------------------------------------------------------------- |
| `--enable-variance-boost`      | `EnableVarianceBoost`     | Enable Variance Boost, default is 0 [0-1]                                                                   |
| `--variance-boost-strength`    | `VarianceBoostStrength`   | Variance Boost strength, default is 2 [1-4]                                                                 |
| `--variance-octile`            | `VarianceOctile`          | Octile for Variance Boost, default is 5 [1-8]                                                               |
| `--variance-boost-curve`       | `VarianceBoostCurve`      | Curve for Variance Boost, default is 0 [0-2]                                                                |
| `--qp-scale-compress-strength` | `QpScaleCompressStrength` | QP scale compress strength, default is 0 [0-3]                                                              |
| `--adaptive-film-grain`        | `AdaptiveFilmGrain`       | Adapts film grain blocksize based on video resolution (film grain is not supported yet), default is 1 [0-1] |
| `--max-tx-size`                | `MaxTxSize`               | Limits the allowed transform sizes, not supported yet, default is 64 [64]                                   |
| `--ac-bias`                    | `AcBias`                  | Strength of AC bias in rate distortion, not applied yet, default is 0.0 [0.0-8.0]                           |

### Multi-view Options

| Option                          | Config file key             | Description                                                                                                                                                                                                                                     |
| ------------------------------- | --------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `--num-views`                   | `NumViews`                  | Number of views (cameras) coded as the embedded layers of one stream; 2-4 views are supported, in random access with CRF or CQP. With several views, `-i` is given once per view, and `-n` and `--skip` count time instants, default is 1 [1-8] |
| `--multiview-interleaved-input` | `MultiviewInterleavedInput` | Read all the views from one input file or pipe that holds the pictures of each time instant one after the other, in view order, default is 0 [0-1]                                                                                              |
| `--multiview-recon-interleaved` | `MultiviewReconInterleaved` | Write all the views to one recon file in decoder output order (view 0, view 1, ... of each time instant) instead of one file per view, default is 0 [0-1]                                                                                       |
| `--multiview-view-types`        | `MultiviewViewTypes`        | View type of each view, signalled in the layer configuration record: a list separated by `,` of names or numbers [0: `unspecified`, 1: `center`, 2: `left`, 3: `right`, 4: `explicit`], default is `explicit` for every view                    |
| `--multiview-view-ids`          | `MultiviewViewIds`          | View id of each view whose view type is `explicit`, a list separated by `,` [0-255], default is the view index                                                                                                                                  |
| `--multiview-dep-qindex-offset` | `MultiviewDepQIndexOffset`  | Q-index offset of the views > 0 relative to view 0 of the same time instant, default is 0 [-64-64]                                                                                                                                              |

#### Multi-view input, recon and more information

Multi-view coding is described in the [multi-view appendix](./Appendix-Multi-View.md).
With `--num-views N` (N > 1) the encoder application works as follows:

- The k-th `-i` of the command line is the input of view k. With
  `--multiview-interleaved-input 1`, a single `-i` holds view 0, view 1, ... of each
  time instant; this is the only way to read the views from a pipe. In a
  configuration file, `NumViews` must come before the `InputFile` lines, and
  each `InputFile` then opens the input of the next view.
- The inputs are all y4m files or all raw files. The y4m header of every view
  must match view 0 (width, height, frame rate, bit depth, 4:2:0).
- `-n` and `--skip` count time instants. Without `-n`, the encode ends with the
  shortest input (with interleaved input, at the last complete time instant).
  When `-n` asks for more time instants than the inputs hold, all the inputs
  are rewound together for regular files. A Y4M pipe must supply all requested time instants.
- `-o rec.yuv` writes one recon file per view: `rec_v0.yuv`, `rec_v1.yuv`, ...
  (`_v<k>` is inserted before the extension of the file name, or appended when
  it has none). A device such as `/dev/null`, or `NUL` on Windows, gets all the
  views in one file, as with `--multiview-recon-interleaved 1`. The recon pictures are
  written at their place in display order, so a pipe cannot be the recon
  output.
- The number of views must be set with `--num-views` (or `NumViews`), not with
  `--svtav2-params`, because the input and recon options depend on it.
  `--multiview-view-types`, `--multiview-view-ids` and `--multiview-dep-qindex-offset` can also be
  given in `--svtav2-params` (`multiview-view-types=left,right`).
- In `--multiview-view-types` and `--multiview-view-ids`, the views that are not listed keep
  their default (`explicit`, id = view index). The view ids of the views of type
  `explicit` should be distinct.
- `--nb` (buffered input) is not supported.
- The per-frame and summary PSNR and SSIM of `--enable-stat-report 1` cover all
  the views of a time instant.

An example with two views:

```bash
svtav2 --num-views 2 -i left.y4m -i right.y4m --multiview-view-types left,right \
  -q 140 --preset 5 -b stereo.obu -o rec.yuv
```

## Level of parallelism

`--lp` does not set a number of threads. It selects one of six thread
configurations, described in the [encoder design](svt-av2-encoder-design.md#5-parallelism).
0 picks a level from the number of cores. Up to 1080p (below 5.46 million luma
samples per picture), levels 4 to 6 use the thread counts of level 3, except in
the first pass of a 2-pass encode.

VBR, CBR and capped CRF code one picture at a time, in decode order, so that
their output does not depend on the number of threads.

## Library-only fields

These configuration fields have no command line option:

| Field             | Description                                                                                     |
| ----------------- | ----------------------------------------------------------------------------------------------- |
| `rc_stats_buffer` | First-pass statistics for the second pass of a 2-pass encode (the app fills it from `--stats`). |
| `recon_enabled`   | Output reconstructed pictures through `svt_av2_get_recon()` (the app sets it with `--recon`).   |
| `enable_roi_map`  | Region of interest maps (the app sets it with `--roi-map-file`). Not supported yet: rejected.   |
| `multiply_keyint` | `--keyint` is in seconds (the app sets it when the value ends with `s`).                        |
