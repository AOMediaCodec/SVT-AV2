[Top level](../README.md)

# Common Questions

- [What can decode SVT-AV2 output?](#what-can-decode-svt-av2-output)
- [Is the output conformant?](#is-the-output-conformant)
- [What do presets do?](#what-do-presets-do)
- [Which rate control modes are available?](#which-rate-control-modes-are-available)
- [When is multi-pass encoding useful?](#when-is-multi-pass-encoding-useful)
- [How do I choose the GOP size?](#how-do-i-choose-the-gop-size)
- [Does the encoder insert key frames at scene changes?](#does-the-encoder-insert-key-frames-at-scene-changes)
- [8-bit or 10-bit?](#8-bit-or-10-bit)
- [Can I encode HDR video?](#can-i-encode-hdr-video)
- [Is film grain synthesis supported?](#is-film-grain-synthesis-supported)
- [How does SVT-AV2 use threads?](#how-does-svt-av2-use-threads)
- [How do I check a configuration without encoding?](#how-do-i-check-a-configuration-without-encoding)
- [Can I use SVT-AV2 with FFmpeg or other tools?](#can-i-use-svt-av2-with-ffmpeg-or-other-tools)
- [Why build with LTO?](#why-build-with-lto)

## What can decode SVT-AV2 output?

SVT-AV2 produces AV2 bitstreams, which AV1 decoders cannot decode. Use `avmdec`,
the AV2 reference decoder from libavm `v1.0.0`. dav2d can also decode
the output, but its AV2 support is experimental. The
[user guide](svt-av2_encoder_user_guide.md#decoding-and-verifying) shows how to
build `avmdec` and decode.

## Is the output conformant?

Conformance is checked against libavm `v1.0.0`: the reference decoder
must reproduce the encoder reconstruction bit-exactly.
[test/param_check](../test/param_check/README.md) runs this check for every
value of every option. Options that produced non-conformant streams are rejected
by the encoder (see [Parameters](Parameters.md#not-supported-yet)).

## What do presets do?

Presets control which coding tools the encoder searches and how thoroughly.
Lower presets use more tools and produce smaller files at the same quality, at
the cost of more encoding time.

SVT-AV2 supports presets MRVS (-3), MRS (-2), MR (-1) and M0 to M5. The default
is M5, the fastest; faster presets are mapped to M5 with a warning. MRVS, MRS
and MR are research presets, slower than M0. The tools enabled at each preset are
listed in [AV2 Feature Support](AV2-Feature-Support.md), and the search levels
of each tool in its appendix.

## Which rate control modes are available?

- **CRF** (`--crf`, the default mode) targets a constant quality. Use it when no
  target bitrate is needed.
- **CQP** (`--cqp`) uses a fixed q-index per picture, with offsets that depend
  only on the prediction structure.
- **Capped CRF** (`--crf` with `--mbr`) is CRF with a maximum bitrate, in
  random access.
- **VBR** (`--rc 1 --tbr <kbps>`) targets an average bitrate, in one or two
  passes, in random access. `--undershoot-pct` and `--overshoot-pct` control
  how far the rate may move from the target. `--gop-constraint-rc 1` matches
  the target over each GOP instead of over the whole sequence; it needs a GOP
  longer than 119 frames.
- **CBR** (`--rc 2`) is only available with low delay (`--pred-struct 1`), which
  is experimental.

See [Rate control](svt-av2_encoder_user_guide.md#rate-control) in the user guide.

## When is multi-pass encoding useful?

Only VBR supports two passes (`--passes 2`). The first pass collects statistics
that help the second pass distribute the bits and reach the target bitrate.
CRF, CQP and CBR are always one pass.

## How do I choose the GOP size?

`--keyint` sets the distance between key frames. Key frames are coded without
reference to other pictures, so they cost many more bits than other pictures: a
longer GOP gives a smaller file at the same quality. Shorter GOPs make seeking
faster, because a decoder must start from the previous key frame, and limit how
long an error propagates.

Streaming services commonly use GOPs of one to a few seconds. `--keyint` accepts
a duration in seconds with an `s` suffix, for example `--keyint 2s`. The default
(`-2`) is about 5 seconds.

## Does the encoder insert key frames at scene changes?

No. `--scd 1` is rejected, and the GOP structure does not change at scene
changes. Mode decision still adapts to them: after a scene change, blocks rely
less on the pictures before it. To place key frames at scene changes, split the
video at the scene changes and encode each part separately, or use
`--force-key-frames` with the frame numbers or times.

## 8-bit or 10-bit?

The encoder keeps the bit depth of the input: 8-bit input gives an 8-bit stream
and 10-bit input a 10-bit stream. There is no option to change it. To encode an
8-bit source at 10 bits, convert it first, for example with FFmpeg:

```bash
ffmpeg -i input.y4m -pix_fmt yuv420p10le -f yuv4mpegpipe -strict -1 - | svtav2 -i stdin -b output.ivf
```

10-bit coding can reduce banding, at a higher encoding and decoding cost.

## Can I encode HDR video?

SVT-AV2 can encode 10-bit PQ or HLG content, but it does not signal the color
description (primaries, transfer characteristics, matrix coefficients, range)
or the HDR metadata (mastering display, content light level) in the bitstream
yet. The color options are ignored with a warning and `--mastering-display` and
`--content-light` are rejected. A player must get this information elsewhere to
display the video correctly.

## Is film grain synthesis supported?

Not yet. `--film-grain` and `--fgs-table` are rejected.

## How does SVT-AV2 use threads?

SVT-AV2 runs its processing stages in parallel, on several pictures at once and
on segments of each picture. It does not need tiles for parallelism; tiles
(`--tile-rows`, `--tile-columns`) are off by default.

`--lp` (0 to 6) selects the level of parallelism. It is not a thread count. 0,
the default, picks a level from the number of cores. Higher levels use more
threads and more memory. The
[encoder design](svt-av2-encoder-design.md#5-parallelism) describes the levels.
VBR, CBR and capped CRF code one picture at a time, so that their output does
not depend on the number of threads.

The slowest presets have more dependencies between stages, so they use the
available cores less fully. To use many cores, encode several parts of a video
in parallel.

## How do I check a configuration without encoding?

Add `--check-config`. The encoder validates the options, prints its warnings
and errors, and exits with code 0 if the configuration is accepted. See
[Checking a configuration](svt-av2_encoder_user_guide.md#checking-a-configuration).

## Can I use SVT-AV2 with FFmpeg or other tools?

Upstream FFmpeg does not support SVT-AV2 yet. `ffmpeg_plugin/` has a patch
series for FFmpeg n9.0 that adds a `libsvtav2` encoder (and AV2 in the IVF
muxer and demuxer); CI builds it together with `libsvtav1`. See
[its README](../ffmpeg_plugin/README.md). Without the patches, FFmpeg can still
decode a source and pipe it to `svtav2` (see
[Input](svt-av2_encoder_user_guide.md#input)). GStreamer, HandBrake and
libavif do not support SVT-AV2.

## Why build with LTO?

Link-time optimization lets the compiler inline functions across source files,
which makes the encoder faster at the cost of a longer build. It is enabled by
default with GCC 9 or later and LLVM Clang 12 or later; see the
[Build Guide](Build-Guide.md#build-options).
