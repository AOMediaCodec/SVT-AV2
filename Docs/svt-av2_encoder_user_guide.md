[Top level](../README.md)

# SVT-AV2 Encoder User Guide

This guide explains how to encode with the sample application `svtav2`
(`svtav2.exe` on Windows), and how to decode and verify its output. The
[Parameters](Parameters.md) page lists every option, with its range, default and
configuration file key. To build the encoder, see the [Build Guide](Build-Guide.md).

SVT-AV2 is a work-in-progress encoder: it is improved continuously, and more
AV2 features are being implemented. The supported configurations are
described in [Scope](Parameters.md#scope); the encoder rejects options that are
not supported yet (see [Not supported yet](Parameters.md#not-supported-yet)).

## Contents

- [Basic usage](#basic-usage)
- [Input](#input)
- [Output](#output)
- [Presets](#presets)
- [Rate control](#rate-control)
- [GOP and prediction structure](#gop-and-prediction-structure)
- [Multi-view coding](#multi-view-coding)
- [Other common options](#other-common-options)
- [Configuration files and parameter strings](#configuration-files-and-parameter-strings)
- [Checking a configuration](#checking-a-configuration)
- [Decoding and verifying](#decoding-and-verifying)
- [Examples](#examples)
- [Appendix A](#appendix-a)

## Basic usage

```bash
svtav2 -i input.y4m -b output.ivf
```

This encodes the whole input at the default settings: preset M5, random access,
CRF rate control at q-index 140 (8-bit input). The encoder prints a progress
line and a summary at the end. Run `svtav2 --help` for the list of
options.

## Input

SVT-AV2 encodes 8-bit and 10-bit video in 4:2:0, 4:2:2 or 4:4:4.

| Input             | What the encoder needs                                                                                                                                                                        |
| ----------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Y4M file (`.y4m`) | Nothing else: the frame size, frame rate, bit depth and chroma format are read from the header.                                                                                               |
| Raw YUV file      | `-w` and `-h` (frame size), `--fps-num` and `--fps-denom` (frame rate, default 60 fps), `--input-depth 10` for 10-bit input, and `--color-format 2` (4:2:2) or `3` (4:4:4) for those formats. |

Raw YUV files are planar 4:2:0: the Y plane, then the U plane, then the V plane,
for each frame. 8-bit input uses one byte per sample (`yuv420p`):

_8-bit yuv420p_\
![8-bit yuv420p](img/8bit_yuv420p.svg "8-bit yuv420p")

10-bit input uses two bytes per sample, little-endian, with the value in the
low 10 bits (`yuv420p10le`):

_10-bit yuv420p10le_\
![10-bit yuv420p10le](img/10bit_yuv420p.svg "10-bit yuv420p10le")

The output has the same bit depth and chroma format as the input. 4:2:2 and
4:4:4 raw files have the same plane layout, with chroma planes of half width
and full height (4:2:2) or full size (4:4:4). For 4:2:2 and 4:4:4 the encoder
uses the same coding tools as for 4:2:0, with intra blocks limited to 64x64
(see [AV2 Feature Support](AV2-Feature-Support.md#24-formats-profiles-and-levels)),
and the stream uses profile 3 (4:2:2) or 4 (4:4:4): if `--profile` does not
allow the chroma format, the encoder changes it with a warning.

Related options:

- `-n` encodes only the first `n` frames. If `n` is larger than the number of
  frames in the input, the encoder loops back to the first frame.
- `--skip` skips frames at the start of the input.
- `-i stdin` (or `-i -`) reads from a pipe. For example, to encode any file that
  FFmpeg can decode:

  ```bash
  ffmpeg -i input.mp4 -pix_fmt yuv420p -f yuv4mpegpipe - | svtav2 -i stdin -b output.ivf
  ffmpeg -i input.mp4 -pix_fmt yuv420p10le -f yuv4mpegpipe -strict -1 - | svtav2 -i stdin -b output.ivf
  ```

  The second command produces a 10-bit encode. Two-pass encoding is not
  possible from a pipe.

## Output

- `-b file` writes the bitstream. A `.obu` extension writes raw OBUs (Open
  Bitstream Units) without a container; any other name writes IVF. `--ivf` and
  `--obu` select the format explicitly and override the extension.
  `-b stdout` (or `-b -`) writes to a pipe. Without `-b`, no bitstream is
  written.
- `-o file` writes the reconstructed pictures, as raw planar YUV in display
  order, in the same layout as the input (two bytes per sample for 10-bit).
  This is what a conformant decoder must output; see
  [Decoding and verifying](#decoding-and-verifying).
- `--enable-stat-report 1` prints the PSNR and SSIM of the encode at the end.
  Add `--stat-file file` to also write the values for each picture.

If a write to the bitstream, recon or statistics file fails (for example on a
full disk), the encoder reports it and exits with a non-zero code.

## Presets

`--preset` trades encoding speed against compression efficiency. Lower presets
are slower and give smaller files at the same quality.

| Preset        | Notes                                             |
| ------------- | ------------------------------------------------- |
| `-2` (MRS)    | Research preset, slowest, highest quality.        |
| `-1` (MR)     | Research preset, faster than MRS.                 |
| `0` to `4`    | M0 to M4.                                         |
| `5`           | M5, the default and the fastest supported preset. |
| `6` and above | Mapped to M5 with a warning.                      |

With all intra coding (experimental), presets MRS and MR are mapped to M0,
presets 6 to 9 are used as they are, and presets above 9 are mapped to M9. The
coding tools used at each preset are listed in
[AV2 Feature Support](AV2-Feature-Support.md).

## Rate control

The q-index scale is 0-255 for 8-bit input and -48-255 for 10-bit input. Lower
values give higher quality. The default q-index is 140 for 8-bit and 188 for
10-bit input.

### CRF (default)

```bash
svtav2 -i input.y4m -b output.ivf --crf 120
```

`--crf` sets the q-index and selects CRF mode: the encoder adapts the
quantization to the content, with adaptive quantization (`--aq-mode 2`, the
default) and the temporal dependency model, for a roughly constant quality.

### CQP

```bash
svtav2 -i input.y4m -b output.ivf --cqp 120
```

`--cqp` sets the q-index and turns adaptive quantization off (`--aq-mode 0`):
each picture uses the q-index plus an offset that depends on its position in
the prediction structure, not on the content. It is the same as
`--rc 0 --aq-mode 0 -q 120`. `--use-fixed-qindex-offsets`,
`--qindex-offsets` and `--key-frame-qindex-offset` override the offsets per
temporal layer.

`-q` and `--qp` set the q-index without changing the rate control mode.

### Capped CRF

```bash
svtav2 -i input.y4m -b output.ivf --crf 120 --mbr 2000
```

`--mbr` (kbps) caps the bitrate of a CRF encode. `--mbr-overshoot-pct` sets
how much the rate may exceed the cap (default 50%). Capped CRF needs random
access and adaptive quantization: `--mbr` is rejected with all intra, low
delay and `--cqp` (`--aq-mode 0`).

### VBR, one pass

```bash
svtav2 -i input.y4m -b output.ivf --rc 1 --tbr 2000
```

`--rc 1` selects VBR and `--tbr` sets the target bitrate in kbps.
`--undershoot-pct`, `--overshoot-pct`, `--min-qp`, `--max-qp` and
`--gop-constraint-rc` tune it; see [Parameters](Parameters.md#rate-control-options).
VBR needs random access and a finite GOP (`--keyint` greater than 1, or the
default): it is rejected with low delay and all intra coding.

### VBR, two passes

The first pass collects statistics that the second pass uses to distribute
the bits. In one command:

```bash
svtav2 -i input.y4m -b output.ivf --rc 1 --tbr 2000 --passes 2 --stats stats.log
```

Or as two commands:

```bash
svtav2 -i input.y4m --rc 1 --tbr 2000 --pass 1 --stats stats.log
svtav2 -i input.y4m -b output.ivf --rc 1 --tbr 2000 --pass 2 --stats stats.log
```

Two-pass encoding needs VBR, random access and closed GOPs (`--irefresh-type 2`,
the default), and a file input rather than a pipe. CRF is always one pass.
The second pass rejects a statistics file that is not the output of a first
pass, and ends the stream with an error at the first picture that has no
first-pass statistics.

### CBR

CBR (`--rc 2`) is only available with low delay (`--pred-struct 1`), which is
experimental.

## GOP and prediction structure

- `--keyint` sets the distance between key frames, in frames. Append `s` to give
  it in seconds, for example `--keyint 5s`. The default, `-2`, is about 5
  seconds. `-1` (CRF only) inserts no key frame after the first.
- `--irefresh-type` selects closed GOPs with key frames (`2`, the default) or
  open GOPs with forward key frames (`1`).
- `--force-key-frames` inserts key frames at given frames (`100f`) or times
  (`4.5s`, or `4.5` without a suffix), as a comma-separated list; any other
  specifier is an error. With `--irefresh-type 1` the forced key frames are
  forward key frames. It is not available with VBR.
- `--hierarchical-levels` sets the depth of the hierarchical prediction
  structure; the mini-GOP has `2^levels` pictures. By default the encoder
  chooses it, and with `--enable-dg 1` (default) it adapts the mini-GOP size to
  the content.
- `--pred-struct` selects the prediction structure: `2` random access (default,
  supported), `1` low delay (experimental), `0` all intra (experimental).
  `--keyint 1` and `--avif 1` also select all intra coding.

The encoder does not insert key frames at scene changes; `--scd 1` is rejected.
Mode decision adapts to scene changes inside the GOP.

## Multi-view coding

`--num-views` codes 2 to 4 views of one scene, for example the left and right
cameras of a stereo rig, into one stream. Each view is an embedded layer of the
stream; view 0 decodes alone, and the other views are also predicted from the
lower views of the same time instant. Multi-view coding needs 8-bit or 10-bit
4:2:0 input, random access, and CRF or CQP rate control.

```bash
svtav2 --num-views 2 -i left.y4m -i right.y4m --multiview-view-types left,right \
  --crf 140 -b stereo.ivf -o rec.yuv
```

- Give one `-i` per view, in view order, or one input that holds view 0, view 1,
  ... of each time instant with `--multiview-interleaved-input 1` (the only way
  to read the views from a pipe).
- `-n` and `--skip` count time instants, not pictures.
- `-o rec.yuv` writes one file per view (`rec_v0.yuv`, `rec_v1.yuv`, ...).
  `--multiview-recon-interleaved 1` writes all the views to one file, in the
  order in which a decoder outputs them.
- `--multiview-view-types` and `--multiview-view-ids` set the view types and ids
  signaled in the layer configuration record, and
  `--multiview-dep-qindex-offset` sets the q-index of the views above 0 relative
  to view 0.
- The stream uses profile IP1 for 2 views, IP2 for 3 views and the configurable
  profile for 4 views.

[Multi-view Options](Parameters.md#multi-view-options) describes the input and
recon files in detail, and the [multi-view appendix](Appendix-Multi-View.md)
describes how the views are coded.

## Other common options

- `--lp` sets the level of parallelism; see [Appendix A.1](#a1-level-of-parallelism).
- `--tune` selects what the encoder optimizes for: `1` PSNR (default), `0`
  visual quality, and, with CRF only, `2` SSIM, `3` image quality (all intra or
  low delay only), `4` MS-SSIM and `5` VMAF. The
  [rules between options](Parameters.md#rules-between-options) list the other
  restrictions.
- `--enable-variance-boost 1` gives more bits to low-variance (flat) areas.
- `--tile-rows` and `--tile-columns` split the picture into tiles (log2 of the
  number of tile rows and columns). Tiles allow parallel decoding and cost some
  compression efficiency.
- `--progress 0` turns off the progress output; `--progress 2` prints more
  detail.

## Configuration files and parameter strings

Options can also be given:

- In a configuration file passed with `-c file`, one `Key : value` per line.
  [Parameters](Parameters.md) gives the key of each option, and
  [Config/Sample.cfg](../Config/Sample.cfg) is an example.
- As `--svtav2-params key=value:key=value`, where each key is a long option name
  without the leading dashes, for example `--svtav2-params preset=2:crf=120`.

## Checking a configuration

Add `--check-config` to validate the options without encoding:

```bash
svtav2 -i input.y4m --rc 1 --tbr 2000 --passes 2 --check-config
```

The encoder prints the warnings and errors it would print for the encode, then
exits. The exit code is 0 if the configuration is accepted. The input file
must exist and be readable. With `--passes 2`, only the first pass is
checked. Warnings show the values the encoder changes, for example a preset
above 5 mapped to M5.

## Decoding and verifying

The AV2 reference decoder is `avmdec`, from libavm. SVT-AV2 is checked against
libavm `v1.0.0`. To build it:

```bash
git clone --depth 1 --branch v1.0.0 https://github.com/AOMediaCodec/avm.git avm
cmake -S avm -B avm-build -DCMAKE_BUILD_TYPE=Release -DCONFIG_AV2_ENCODER=0 \
    -DENABLE_TESTS=0 -DENABLE_DOCS=0 -DENABLE_TOOLS=0
cmake --build avm-build --target avmdec
```

`avmdec` reads IVF and raw OBU files. It writes Y4M by default, or raw YUV with
`--rawvideo`:

```bash
avm-build/avmdec -o decoded.y4m output.ivf
avm-build/avmdec --rawvideo -o decoded.yuv output.ivf
```

`--md5` prints the MD5 of the decoded pictures instead of writing them, and
`--summary` prints the decoding speed.

To verify an encode, compare the encoder reconstruction with the decoder output.
They must be identical:

```bash
svtav2 -i input.y4m -b output.ivf -o recon.yuv
avm-build/avmdec --rawvideo -o decoded.yuv output.ivf
cmp recon.yuv decoded.yuv
```

[test/param_check](../test/param_check/README.md) runs this check for every
value of every option, and `test/param_check/build_decoders.sh` builds the
pinned decoders.

`avmdec` decodes every view of a multi-view stream and writes view 0, view 1,
... of each time instant to one file. Compare it with the reconstruction written
with `--multiview-recon-interleaved 1`, or split it per view with
[test/multiview](../test/multiview/README.md)`/multiview_split.py`.

dav2d can also decode SVT-AV2 output, but its AV2 support is experimental; it
does not decode 4:2:2, 4:4:4 or multi-view streams.

## Examples

CRF at preset M2:

```bash
svtav2 -i input.y4m -b output.ivf --preset 2 --crf 120
```

10-bit raw input, 1920x1080 at 30 fps, preset MR:

```bash
svtav2 -i input.yuv -w 1920 -h 1080 --fps-num 30 --fps-denom 1 --input-depth 10 --preset -1 --crf 160 -b output.ivf
```

Two-pass VBR at 1000 kbps with a key frame every 2 seconds:

```bash
svtav2 -i input.y4m -b output.ivf --rc 1 --tbr 1000 --passes 2 --keyint 2s
```

Raw OBU output with the reconstruction:

```bash
svtav2 -i input.y4m -b output.obu -o recon.yuv
```

## Appendix A

### A.1 Level of parallelism

`--lp` (0 to 6) selects one of six thread configurations; it is not a thread
count. 0, the default, picks a level from the number of cores. Lower levels use
fewer threads and less memory. Up to 1080p, levels 4 to 6 use the thread
counts of level 3, except in the first pass of a 2-pass encode. The
[encoder design](svt-av2-encoder-design.md#5-parallelism) lists the number of
threads of each process at each level.

VBR, CBR and capped CRF code one picture at a time, in decode order, so that
their output does not depend on the number of threads.

### A.2 Color description and HDR metadata

`svtav2 --color-help` lists the values of `--color-primaries`,
`--transfer-characteristics`, `--matrix-coefficients`, `--color-range` and
`--chroma-sample-position`. The values are written in the content interpretation
OBU of every key frame; they are not read from the input file, so set them to
match the source. `--mastering-display` and `--content-light` (HDR metadata) are
rejected.
