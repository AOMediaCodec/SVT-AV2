[Top level](../README.md)

# Multi-View Coding Appendix

## 1. Description

Multi-view coding compresses N views of one scene, for example the left and
right cameras of a stereo rig, into one AV2 stream. Each view is an embedded
layer of the stream: view v is embedded layer v. A decoder outputs N pictures
per time instant, one per view.

- View 0 is coded as a single-view stream would be. It references only view 0,
  so it can be decoded alone.
- A view v > 0 is predicted from the lower views of the same time instant
  (inter-view prediction) and from its own earlier pictures (temporal
  prediction).

When the views show mostly the same scene, the views after the first one cost a
fraction of what they cost as separate streams (section 9).

## 2. Supported configurations

| Setting                 | Supported                                                                       |
| ----------------------- | ------------------------------------------------------------------------------- |
| Views                   | 2 to 4                                                                          |
| Prediction structure    | Random access with closed GOPs (key frames)                                     |
| Rate control            | CRF or CQP, also with fixed q-index offsets (`--use-fixed-qindex-offsets`)      |
| Input                   | 8-bit or 10-bit 4:2:0; all the views have the size and frame rate of view 0     |
| Presets and parallelism | All presets, any `--lp`                                                          |

The views share a decoded picture buffer (DPB) of 16 frames, in which every
view keeps the hidden pictures of its mini-GOP (section 6). This caps the
number of hierarchical levels:

| Views | Hierarchical levels |
| ----- | ------------------- |
| 2     | 0 to 5 (no cap)     |
| 3     | 0 to 3              |
| 4     | 0 to 2              |

An automatic number of hierarchical levels is lowered to the cap, with an
information message. A configured number above the cap is an error.

These modes and features are rejected with multiple views, each with its own
error message:

- all-intra coding (`--pred-struct 0`, `--keyint 1`, `--avif 1`)
- low delay (`--pred-struct 1`), not supported yet
- more than 4 views
- VBR and CBR rate control, capped CRF (`--mbr`) and multi-pass encoding
- the RTC mode (`--rtc 1`)
- forward key frames (`--irefresh-type 1`)
- switch frames (`--sframe-dist`, `--sframe-posi`), and the switch frame modes
  3 and 4, which change the mini-GOP structure
- overlay frames (`--enable-overlays 1`)
- reference scaling (`--resize-mode`)
- variance AQ (`--aq-mode 1`)
- film grain synthesis (`--film-grain`, `--fgs-table`)
- lossless coding (`--lossless 1`)
- q-index files (`--use-q-file 1`) and ROI maps (`--roi-map-file`)
- 4:2:2, 4:4:4 and 12-bit input
- changes on the fly of the resolution, the rate, the frame rate, the reference
  scaling or the ROI map, which `svt_av2_enc_send_picture()` rejects
- buffered input (`--nb`) in the encoder application

## 3. Encoder application

The multi-view options are listed in the
[parameter documentation](Parameters.md#multi-view-options). With
`--num-views N`, the k-th `-i` is the input of view k, `-n` and `--skip` count
time instants, and `-o rec.yuv` writes one recon file per view (`rec_v0.yuv`,
`rec_v1.yuv`, ...).

```bash
# Two views from raw files, with the recon of view 0 in rec_v0.yuv and of view 1
# in rec_v1.yuv
svtav2 --num-views 2 -i left.yuv -i right.yuv -w 1920 -h 1080 \
  --fps-num 30 --fps-denom 1 -q 140 --preset 5 -b stereo.obu -o rec.yuv

# A stereo pair signalled as left and right views
svtav2 --num-views 2 -i left.y4m -i right.y4m --multiview-view-types left,right \
  -q 140 --preset 5 -b stereo.obu

# Three views from a pipe that sends view 0, view 1 and view 2 of each time
# instant, one after the other
cat views.yuv | svtav2 --num-views 3 --multiview-interleaved-input 1 -i stdin \
  -w 1280 -h 720 --fps-num 30 --fps-denom 1 -q 140 --preset 5 -b three.obu

# All the recon pictures in one file, in the output order of a decoder
svtav2 --num-views 2 -i left.yuv -i right.yuv -w 1920 -h 1080 \
  --fps-num 30 --fps-denom 1 -q 140 --preset 5 -b stereo.obu \
  -o rec.yuv --multiview-recon-interleaved 1
```

The encoder log shows the multi-view settings of the stream in one line, here
for two 1920x1080 views of types left and right at preset 5:

```
Svt[info]: SVT [config]: views / profile / level / DPB size / hierarchical levels / view types : 2 / 1 / 5.0 / 16 / 5 / left, right
```

## 4. Library interface

`SvtAv2EncConfiguration` has four multi-view fields, which
`svt_av2_enc_parse_parameter()` also sets:

| Field                         | Key                           | Description                                                                                                              |
| ----------------------------- | ----------------------------- | ------------------------------------------------------------------------------------------------------------------------ |
| `num_views`                   | `num-views`                   | Number of views, 1 (default) for a single-view stream                                                                    |
| `multiview_view_types[v]`     | `multiview-view-types`        | View type of each view in the layer configuration record: 0 unspecified, 1 center, 2 left, 3 right, 4 explicit (default) |
| `multiview_view_ids[v]`       | `multiview-view-ids`          | View id of each view of type explicit, by default the view index                                                         |
| `multiview_dep_qindex_offset` | `multiview-dep-qindex-offset` | Q-index offset of the views > 0 relative to view 0 of the same time instant, [-64, 64], default 0                        |

With one view the other multi-view fields do not change the stream, but they
are still validated: the view type of view 0 must be at most 4 and the q-index
offset in [-64, 64].

### Input

- Every time instant is sent as N calls of `svt_av2_enc_send_picture()`, view 0
  first.
- The attributes of the time instant are taken from view 0: the pts, a forced
  key frame (`pic_type`) and the PSNR/SSIM request of a `COMPUTE_QUALITY_EVENT`.
  The values set on the views > 0 are ignored. The metadata attached to a view
  v > 0 is freed, with a one-time warning.
- The end of stream is accepted only after a complete time instant. Otherwise
  the call returns `SVT_ErrorBadParameter` and the end of stream is not
  consumed: the missing views can still be sent, then the end of stream.
- A failed `svt_av2_enc_send_picture()` call can leave a time instant
  incomplete, so the application should stop on it (as `svtav2` does).

### Output

- **Packets.** As with a single view, one packet per shown time instant
  carries every temporal unit up to and including that instant. A temporal
  unit is a temporal delimiter followed by the frames of all the views. A
  zero-size packet flagged `SVT_BUFFERFLAG_IMPLICIT_FRAME` is emitted once per
  hidden time instant. `pts`, `pic_type`, `temporal_layer_index`, `qp` and
  `avg_qp` describe view 0 of the time instant; `luma_sse`, `cb_sse` and
  `cr_sse` are summed over the views, and `luma_ssim`, `cb_ssim` and `cr_ssim`
  are averaged over them.
- **Recon pictures.** `svt_av2_get_recon()` returns one picture per view of
  each time instant: view v of the time instant with the single-view recon pts
  t has pts `t * N + v`. The pictures can arrive in any order, and the end of
  stream is flagged on the last one. Receiving up to N recon pictures for each
  time instant sent (as `svtav2` does) keeps the recon queue from filling
  up.
- **Stream header.** `svt_av2_enc_stream_header()` returns the sequence header
  OBU alone, as the global header of the AV2 reference encoder does, so that it
  can serve as a codec configuration record. The layer configuration record is
  written in-band only, before the sequence header of every key temporal unit.
  As with a single view, the stream header is made before the first picture is
  sent, so the tool flags that the encoder sets from the first picture (CDEF,
  loop restoration and the CfL downsampling filter) can differ from those of
  the in-band sequence header.

A multi-view encode needs about N times the memory of a single-view encode,
and in random access the encoder holds back one time instant of input (N
pictures) instead of one picture.

## 5. Bitstream

### Temporal units

```
TD | LCR SH (key temporal units) | view 0 frame | view 1 frame | ... | view N-1 frame
```

- Every temporal unit has one temporal delimiter (TD), then one frame per view
  in view order. The frames of a temporal unit share the order hint.
- The frames of a hidden time instant, output later, form a temporal unit of
  their own with all the views.
- The OBU headers of the frames of the views > 0 carry the extension byte with
  the embedded layer id (`9C 20` for a tile group of view 1). The temporal and
  extended layer ids are 0.
- In a key temporal unit, the temporal delimiter is followed by the layer
  configuration record (LCR) and the sequence header (SH), then by the key
  frame of view 0. The views > 0 of a key temporal unit are inter frames
  predicted from the key frame.
- Every frame is shown, or output later in display order: the decoder outputs
  view 0, view 1, ... of each time instant.

### Sequence header

| Field                                   | Value                                                       |
| --------------------------------------- | ----------------------------------------------------------- |
| `seq_profile_idc`                       | 1 for 2 views, 2 for 3 views, 31 (configurable) for 4 views |
| `seq_max_level_idx`                     | The level selected for the views (below)                    |
| `seq_lcr_id`                            | 1: the layer configuration record                           |
| `max_mlayer_id`, `seq_max_mlayer_cnt`   | N - 1, N                                                    |
| Embedded layer dependencies             | The default map: every view may reference the lower views   |
| `ref_frames`                            | 16                                                          |
| `seq_max_initial_display_delay_minus_1` | N * (hierarchical levels + 1) - 1                           |

### Layer configuration record

The encoder writes a local LCR (`lcr_local_id` 1) with:

- the profile, tier and level of the sequence header and N embedded layers;
- the purpose of the stream: stereoscopic viewports for 2 views of types left
  and right, multiview playback otherwise;
- for each view: a texture layer, its view type and, for the type explicit,
  its view id; the lower views as its dependent layers.

### Level

The encoder signals the lowest level whose limits allow all the views: the
picture size, N times the sample rate, N times the frame rate as the frame
header rate, the tile limits (every frame is one tile, counted in whole
superblocks, as the decoder counts it), and the 16-frame DPB with one more
frame, which the decoder reserves for frames that use global IntraBC. Examples,
with the default superblock size:

| Views | Size      | Frames per second | Level |
| ----- | --------- | ----------------- | ----- |
| 2     | 640x360   | 60                | 3.1   |
| 3     | 448x264   | 60                | 4.0   |
| 2     | 1280x720  | 30                | 4.0   |
| 2     | 1920x1080 | 30 or 60          | 5.0   |
| 2     | 3840x2160 | up to 30          | 6.0   |
| 2     | 3840x2160 | 60                | 7.0   |
| 2     | 7680x4320 | 30                | 8.0   |

Every level needs frames at least 16 samples wide and high: smaller views get
level 31 (no level limits). Single-view encodes choose their level with the
same function (`svt_multiview_select_level()` with one view).

A level set with `--level` must allow the views: a lower one is an error that
names the lowest level that does. `--level` accepts the levels up to 6.3 and
9.3 (no level limits), so the levels from 7.0 on are only selected
automatically.

## 6. Prediction structure and DPB

The mini-GOPs, key frames and q-indices of a time instant are decided for
view 0, and the views > 0 follow them:

- View 0 uses the DPB slots that its single-view prediction structure uses and
  references only them. It is coded with the decisions of a single-view encode
  of view 0 with the same settings and hierarchical levels. Its frame headers
  carry a few more bits (explicit reference maps), which can rarely change a
  decision that depends on the size of the frame.
- A scratch slot keeps a picture that is not a reference (of view 0, or of a
  view below the last one) while the next view of the same time instant
  predicts from it.
- The other slots form one pool per view > 0, where the view keeps its own
  pictures: as many hidden pictures as there are hierarchical levels, plus one
  anchor picture.
- A view v > 0 references the view v - 1 of the same time instant (first in its
  reference list) and its own pictures of the time instants that view 0
  references. From view 2 on, it also references view 0 of the same time
  instant when that picture is a reference: at the other time instants, the
  scratch slot holds the view v - 1 instead. A view never references another
  view at another time instant.
- Above the base temporal layer, a picture of a view v > 0 keeps its
  inter-view references only where inter-view prediction helps. Picture
  decision compares, for each 64x64 block of the 1/16 source pictures, the best
  match in view 0 of the time instant with the best match in the nearest past
  and future pictures of the view. When inter-view prediction wins on fewer
  than 20% of the blocks, the picture references its own pictures only, so the
  temporal tools (compound pairs, skip mode, TIP) work as in a single view. Key
  temporal units and the base layer always keep the inter-view references. The
  decision reads source pictures only, so it does not depend on `--lp`.
- The q-index of a view v > 0 is that of view 0 of the same time instant plus
  `--multiview-dep-qindex-offset`.
- The temporal dependency model (TPL) runs on view 0 only. A picture of a
  view v > 0 is temporally filtered when view 0 of its time instant is, over
  the same time instants, with the pictures of view v and the filtering
  settings of view 0.

The slots of the default configurations at preset 5:

| Views | Hierarchical levels | View 0 | Scratch slot | View 1 | View 2 | View 3 |
| ----- | ------------------- | ------ | ------------ | ------ | ------ | ------ |
| 2     | 5                   | 0-7    | 8            | 9-15   |        |        |
| 3     | 3                   | 0-6    |              | 7-11   | 12-15  |        |
| 4     | 2                   | 0-5    |              | 6-9    | 10-12  | 13-15  |

At preset 5 most pictures of the top temporal layer are references. With 5
hierarchical levels some are not, and view 0 keeps those in the scratch slot.
With fewer levels all of them are: view 0 stores them in one more slot, and
there is no scratch slot.

## 7. Decoding and checking a stream

The decoder of the AV2 reference software decodes a multi-view stream; with
`--rawvideo` it writes all the views to one file, in output order (view 0,
view 1, ... of each time instant). The recon pictures of the encoder are
identical to the decoded pictures:

```bash
svtav2 --num-views 2 -i left.yuv -i right.yuv -w 1920 -h 1080 \
  --fps-num 30 --fps-denom 1 -q 140 --preset 5 -b stereo.obu -o stereo.yuv
$DEC --rawvideo -o stereo.dec.yuv stereo.obu   # $DEC: the AV2 reference decoder
python3 test/multiview/multiview_split.py stereo.dec.yuv 1920 1080 2
cmp stereo.dec_v0.yuv stereo_v0.yuv && cmp stereo.dec_v1.yuv stereo_v1.yuv
```

`test/multiview` also has tools to check the structure of a stream, to extract
view 0 (which decodes alone) and to cut a stream at a key temporal unit; its
[README](../test/multiview/README.md) describes them.

## 8. Limitations and future work

- Low delay is not supported yet. With it, all the views of a time instant
  would have to be sent before `svt_av2_enc_get_packet()` is called, because
  that call blocks in low delay.
- Random access with more than 4 views would need fewer hierarchical levels.
- VBR, CBR and multi-pass rate control, and per-view rate control beyond
  `--multiview-dep-qindex-offset`.
- TPL for the views > 0, and inter-view tuning of the motion search, the
  reference order and the coding tools (TIP, optical flow) of the views > 0.
- Views with their own resolution, frame rate or bit depth; time instants
  without some of the views; key frames of the views > 0.
- Metadata of the views > 0, and operating point signalling for the decoding
  of a subset of the views.
- The 16-frame DPB and the single tile per frame raise the level (5.0 for 1080p
  stereo, 7.0 for 4K stereo at 60 fps). A mode with a smaller DPB, or several
  tiles per frame, would lower it.
- Changes of the configuration on the fly.

## 9. Typical results

BD-rate of multi-view coding against coding each view as a separate
single-view stream, for 2 views of 130 frames (128 for ParkJoy) at preset 8,
random access CQP with q-indices 110 to 200 (negative numbers are savings). The
views are pseudo-stereo pairs made from 2D test sequences. These results were
measured when the multi-view support was added; presets above M5 are now
mapped to M5, so current encodes at `--preset 8` are M5 encodes and can give
different numbers:

| Views                                                  | Total  | View 0 | View 1 | CPU time |
| ------------------------------------------------------ | ------ | ------ | ------ | -------- |
| FourPeople 464x264, shifted by 16 pixels               | -39.4% | +0.4%  | -80.2% | 0.78     |
| Johnny 640x360, shifted by 32 pixels                   | -35.1% | +0.6%  | -69.9% | 0.80     |
| Johnny 640x360, shifted by 32.5 pixels, with noise     | -25.5% | +0.6%  | -55.2% | 0.93     |
| ParkJoy 480x264, 2 frames apart in a camera pan        | -9.3%  | +0.1%  | -19.6% | 0.95     |

The CPU time is that of the multi-view encode relative to the two single-view
encodes. View 0 costs slightly more than as a single-view stream, for the layer
configuration record and the explicit reference maps. The savings depend on
how much the views overlap and how much the cameras differ: the shifted views
are an easy case, while the panned views have parallax and occlusions.
