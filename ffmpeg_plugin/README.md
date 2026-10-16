# FFmpeg patches for SVT-AV2

FFmpeg does not support SVT-AV2 yet. This directory contains a patch series
that adds an `AV_CODEC_ID_AV2` codec ID, AV2 support to the IVF muxer and
demuxer, and a `libsvtav2` encoder wrapper based on `libsvtav1`.

## Patches

### n9.0

- `0001-avcodec-add-AV2-codec-ID.patch`: adds `AV_CODEC_ID_AV2`
- `0002-avformat-ivfenc-riff-add-AV2-support.patch`: maps AV2 to the `AV02`
  FourCC written by `SvtAv2EncApp`
- `0003-avcodec-add-SVT-AV2-encoder-wrapper.patch`: adds the `libsvtav2`
  encoder and `--enable-libsvtav2`

## Building

```sh
git clone --branch n9.0 https://github.com/FFmpeg/FFmpeg.git
cd FFmpeg
git am /path/to/SVT-AV2/ffmpeg_plugin/n9.0/*.patch
./configure --enable-libsvtav2 [--enable-libsvtav1 ...]
make
```

`libsvtav2` and `libsvtav1` can be linked into the same FFmpeg binary. For
static builds this relies on `SVT_AV2_LOCALIZE_SYMBOLS` (enabled by default on
ELF platforms), which keeps only the public `svt_av2_` API global in
`libSvtAv2Enc.a`, since SVT-AV2 shares many internal symbol names with SVT-AV1.

## Usage notes

- `-crf`, `-qp`, `-qmin` and `-qmax` use the AV2 q-index scale (0-255 for
  8-bit input), not the 0-63 scale used by `libsvtav1`.
- Encoder parameters can be passed with `-svtav2-params key=value:...`, using
  the parameter names accepted by `svt_av2_enc_parse_parameter()`
  (for example `q` rather than `crf`).
- AV2 implicit output frames are displayed without coded data, so a stream has
  fewer packets than frames.
- IVF is the recommended container; there is no standard AV2 mapping for MP4
  or Matroska yet.
- FFmpeg has no AV2 parser, so keyframes are not detected when demuxing IVF.
  Stream copy (`-c copy`) drops all packets unless `-copyinkf` is given.
