# FFmpeg patches for SVT-AV2

FFmpeg does not support SVT-AV2 yet. This directory contains a patch series
that adds an `AV_CODEC_ID_AV2` codec ID, AV2 support to the IVF muxer and
demuxer, and a `libsvtav2` encoder wrapper based on `libsvtav1`.

## Patches

### n9.0

- `0001-avcodec-add-AV2-codec-ID.patch`: adds `AV_CODEC_ID_AV2`
- `0002-avformat-ivfenc-riff-add-AV2-support.patch`: maps AV2 to the `AV02`
  FourCC written by `svtav2`
- `0003-avcodec-add-SVT-AV2-encoder-wrapper.patch`: adds the `libsvtav2`
  encoder and `--enable-libsvtav2`. It takes `yuv420p`, `yuv420p10le`,
  `yuv422p`, `yuv422p10le`, `yuv444p` and `yuv444p10le`.

## Building

```sh
git clone --branch n9.0 https://github.com/FFmpeg/FFmpeg.git
cd FFmpeg
git am /path/to/SVT-AV2/ffmpeg_plugin/n9.0/*.patch
./configure --enable-libsvtav2 [--enable-libsvtav1 ...]
make
```

`libsvtav2` and `libsvtav1` can be linked into the same FFmpeg binary. For
static builds this relies on `SVT_AV2_LOCALIZE_SYMBOLS` (enabled by default for
GCC and Clang, except on macOS), which keeps only the public `svt_av2_` API
global in `libsvtav2.a`, since SVT-AV2 shares many internal symbol names with
SVT-AV1.

## Usage notes

- `-crf`, `-qp`, `-qmin` and `-qmax` use the AV2 q-index scale (0-255 for
  8-bit input), not the 0-63 scale used by `libsvtav1`.
- `-preset` takes -2 (MRS) to 5; faster presets are mapped to 5. Without it the
  library default (5) is used.
- `-profile` takes `main_420_10_ip0` (the default), `main_420_10_ip1`,
  `main_420_10_ip2`, `main_422_10_ip1`, `main_444_10_ip1` and `configurable`.
  The library raises a 4:2:0 profile to `main_422_10_ip1` or `main_444_10_ip1`
  for 4:2:2 or 4:4:4 input.
- `-g` sets the key frame interval. `-g 1` selects all intra coding, as
  `--keyint 1` does in `svtav2`.
- Encoder parameters can be passed with `-svtav2-params key=value:...`, using
  the parameter names accepted by `svt_av2_enc_parse_parameter()`, the long
  option names of `svtav2` without the dashes (for example `crf=120:lp=2`).
- HDR metadata (mastering display, content light level) is not written yet; the
  side data of an HDR source is ignored with a warning.
- Multi-view coding (`num-views`) is not supported: the wrapper sends one
  picture at a time.
- With `lp=1` the library runs on the calling thread, which needs more stack
  than the 512 KB that macOS gives FFmpeg's encoder thread: 10-bit encodes
  crash there. Use the default `lp` or 2 and above on macOS.
- AV2 implicit output frames are displayed without coded data, so a stream has
  fewer packets than frames.
- IVF is the recommended container; there is no standard AV2 mapping for MP4
  or Matroska yet.
- FFmpeg has no AV2 parser, so keyframes are not detected when demuxing IVF.
  Stream copy (`-c copy`) drops all packets unless `-copyinkf` is given.
