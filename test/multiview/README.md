# Multi-view stream tools

Tools to check the multi-view streams of SVT-AV2 (`--num-views`, see
[the multi-view appendix](../../Docs/Appendix-Multi-View.md)) and to compare
their decoding with the recon pictures of the encoder. They are not part of the
build or of the unit tests. They need Python 3 and its standard library only
(`multiview_split.py --cmp-frames` uses numpy to describe differing frames), and they
read streams in the low-overhead OBU format of the encoder's `.obu` output
(`-b stream.obu`), not IVF.

| Tool                   | Purpose                                                                                                        |
| ---------------------- | -------------------------------------------------------------------------------------------------------------- |
| `multiview_check.py`   | Checks the temporal units, the OBU headers, the sequence header and the layer configuration record of a stream |
| `multiview_split.py`   | Splits the decoded pictures of all the views into one file per view; compares YUV files                        |
| `multiview_extract.py` | Keeps the embedded layers (views) 0..k of a stream                                                             |
| `multiview_cut.py`     | Cuts a stream at a key temporal unit; compares the decoding of the cut with the recon tail                     |
| `obu_list.py`          | Lists the OBUs of each temporal unit                                                                           |
| `multiview_lib.py`     | Shared module: OBU parsing, sequence header and layer configuration record readers, levels                     |

Every tool prints its usage with `--help` (`obu_list.py` takes the stream and an
optional number of temporal units). The examples below run from the root of the
repository, with 2 views of 1920x1080 at 30 fps and 17 time instants.

## Decoding and comparing with the recon pictures

The decoded pictures of a stream must be identical to the recon pictures of the
encoder. The decoder of the AV2 reference software (`$DEC` below) decodes every
view; with `--rawvideo` it writes them to one file in output order: view 0,
view 1, ... of each time instant (add `--output-bit-depth=10` for a 10-bit
stream).

```bash
svtav2 --num-views 2 -i left.yuv -i right.yuv -w 1920 -h 1080 \
  --fps-num 30 --fps-denom 1 -n 17 -q 140 --preset 5 -b stereo.obu -o stereo.yuv
$DEC --rawvideo -o stereo.dec.yuv stereo.obu
python3 test/multiview/multiview_split.py stereo.dec.yuv 1920 1080 2
cmp stereo.dec_v0.yuv stereo_v0.yuv && cmp stereo.dec_v1.yuv stereo_v1.yuv
```

`-o stereo.yuv` writes the recon pictures of view k to `stereo_v<k>.yuv`, and
`multiview_split.py` writes view k of the decoding to `stereo.dec_v<k>.yuv`. It finds
`stereo.obu` by the name of the decoded file (`X.dec.yuv` is a decoding of
`X.obu`) and checks that the decoding has one picture per view and temporal
unit, with the bit depth of the stream: the decoder can end early without an
error on a damaged stream. A decoding that is complete but differs from the
recon pictures fails `cmp`; `multiview_split.py --cmp-frames A B W H` lists the frames
that differ.

With `--multiview-recon-interleaved 1`, the encoder writes all the recon pictures to
one file in output order, which `cmp` compares with the decoded file directly.

## Checking the structure of a stream

```bash
python3 test/multiview/multiview_check.py --stream stereo.obu --views 2 --tus 17 --fps 30 --size 1920x1080 --pred-struct ra
```

`multiview_check.py` prints an overview of the stream, the decoded sequence header and
layer configuration record, then one `PASS`, `FAIL` or `SKIP` line per check and
a summary line; its exit status is 1 when a check fails.

| Check            | What it checks                                                                                                    |
| ---------------- | ----------------------------------------------------------------------------------------------------------------- |
| `parse`          | OBU framing: obu_size, then the OBU header, without truncation                                                    |
| `td`             | One temporal delimiter at the start of every temporal unit                                                        |
| `layer-ids`      | Extension byte with the embedded layer id exactly on the OBUs of the views > 0; temporal and extended layer ids 0 |
| `frame-order`    | One frame per view in every temporal unit, in view order                                                          |
| `one-tile-group` | Every frame is one OBU                                                                                            |
| `non-vcl-order`  | No header or metadata OBU after a frame OBU in a temporal unit                                                    |
| `obu-types`      | Only the OBU types the encoder writes                                                                             |
| `clk`            | Key frames (closed-loop key) only as the first frame of a temporal unit, in view 0; the stream starts with one    |
| `key-headers`    | The layer configuration record then the sequence header in every key temporal unit, and only there                |
| `header-repeats` | The repeated sequence headers and layer configuration records are identical                                       |
| `lcr-syntax`     | The layer configuration record decodes completely (no record in a single-view stream)                             |
| `lcr-fields`     | The values of the layer configuration record: ids, profile, level, purpose, view types and ids, dependent layers  |
| `lcr-bytes`      | The record equals the one `multiview_lib.write_local_lcr()` writes for the stream                                 |
| `lcr-golden`     | The record equals a known byte string, for 2 views at level 3.0 and 3 views at level 3.1                          |
| `lcr-activation` | The sequence header activates the record, which covers its embedded layers and their dependencies                 |
| `sh-syntax`      | The sequence header decodes completely with the syntax of the reference decoder                                   |
| `sh-fields`      | The sequence header values: profile, layer ids and count, DPB size, display delay, frame size                     |
| `sh-vs-n1`       | With `--ref-stream`: every other field equals the sequence header of a single-view encode with the same settings  |
| `profile`        | The profile allows the number of views                                                                            |
| `level`          | With `--fps` or `--expect-level`: the level the encoder selects                                                   |
| `dpb-size`       | The DPB size fits the level                                                                                       |
| `tus`            | With `--tus`: the number of temporal units                                                                        |

Streams encoded with other view types or ids need `--view-types` and
`--view-ids` (for example `--view-types left,right`). With `--views 1`, a
single-view stream is checked, and `--golden-selftest` checks the tool itself.

## View 0 alone

View 0 references only view 0, so it decodes on its own:

```bash
python3 test/multiview/multiview_extract.py stereo.obu --keep-mlayers 0 -o view0.obu
$DEC --rawvideo -o view0.dec.yuv view0.obu
cmp view0.dec.yuv stereo.dec_v0.yuv
```

## Random access

Every key temporal unit carries the layer configuration record and the
sequence header, so the stream can be decoded from any of them. For a stream
encoded with a key frame every 8 time instants (`--keyint 8`):

```bash
python3 test/multiview/multiview_cut.py stereo.obu --key-tu 2 -o cut2.obu
$DEC --rawvideo -o cut2.dec.yuv cut2.obu
python3 test/multiview/multiview_split.py cut2.dec.yuv 1920 1080 2
python3 test/multiview/multiview_cut.py --cmp-tail cut2.dec_v0.yuv stereo_v0.yuv 1920 1080
python3 test/multiview/multiview_cut.py --cmp-tail cut2.dec_v1.yuv stereo_v1.yuv 1920 1080
```

`multiview_cut.py --cmp-tail` checks that the decoding of the cut equals the last
recon pictures of the view, as many as the cut has temporal units.

## Stereo test vectors and the gain test

The test vectors `bbb3d_0102`, `bbb3d_0201` and `bbb3d_0301` are three stereo
clips, each a `_left` and a `_right` y4m file: 512x288, 60 fps, 32 frames,
8-bit 4:2:0, BT.709 limited range. They are taken from Big Buck Bunny 3D,
(c) copyright 2008, Blender Foundation / www.bigbuckbunny.org, licensed under
the Creative Commons Attribution 3.0 license. The source is the set of cropped
4000x4500 PNG frames on media.xiph.org/BBB/bbb3d/video/png (left eye on top,
right eye below): scene 01_02 frames 50 to 81, scene 02_01 frames 300 to 331,
scene 03_01 frames 60 to 91. Each eye is scaled to 512x288, for example:

```bash
S="scale=512:288:flags=lanczos:out_color_matrix=bt709:out_range=tv,format=yuv420p"
ffmpeg -framerate 60 -start_number 60 -i 03_01/%04d.png -filter_complex \
  "[0]split[a][b];[a]crop=4000:2250:0:0,$S[l];[b]crop=4000:2250:0:2250,$S[r]" \
  -map "[l]" -frames:v 32 bbb3d_0301_512x288_60_left.y4m \
  -map "[r]" -frames:v 32 bbb3d_0301_512x288_60_right.y4m
```

`MultiviewGainTest` in `SvtAv2UnitTests` codes `bbb3d_0301` as a two-view
stream and as two single-view streams at four q-indices. It fails when the
BD-rate of view 0 of the two-view stream against its single-view encode leaves
±3%, or when the BD-rate of multi-view coding against simulcast rises above its
limit. It is skipped when `SVT_AV2_TEST_VECTOR_PATH` does not hold the clip.
The clips are added to `test/e2e_test/test_vector_list.txt` once they are
uploaded to the test data storage (storage.googleapis.com/aom-test-data), in a
change of that list alone: CI caches the test vectors from master.
