[Top level](../README.md)

# Dynamic Mini-GoP

## 1. Description of the algorithm

A long hierarchical prediction structure (6 layers, 32-frame mini-GOP) codes
static and slow content efficiently, but loses efficiency when the motion is
complex: the base layer pictures are far apart and predict poorly from each
other. Dynamic mini-GoP (DG) decides, for each 32-frame mini-GOP, whether to
keep the 6-layer structure or to split it into two 16-frame, 5-layer
mini-GOPs. The decision uses a fast motion analysis made before the main
motion estimation.

DG only chooses between 6 layers and 5 layers. It is only active when the
configured structure is 6 layers (`hierarchical_levels` 5).

## 2. Implementation of the algorithm

### 2.1 Reference frame management

The mini-GOP structure can change at any mini-GOP, so the encoder tracks
references with a decoded picture buffer (DPB) model instead of fixed
reference patterns. AV2 allows up to 16 reference slots; SVT-AV2 uses 8
(`ref_frames` in the sequence header, signaled implicitly). A frame enters the
DPB through a non-zero `refresh_frame_mask` and leaves it when it is
overwritten.

#### Open loop (Picture Decision)

<img src="./img/open_loop_fig1.png" width=100%>

##### Figure 1. Open-loop reference tracking.

When a frame enters the Resource Coordination process, it gets an open-loop
reference buffer (a buffer where source pictures act as references) with a
live count of 1, for its own processing. Picture Decision tracks the open-loop
DPB (`enc_ctx->pd_dpb`) by walking the pictures in decode order, as a decoder
would:

- A frame added to the DPB gets one more live count and is marked as a
  reference, so a reconstruction buffer is reserved for it in the closed loop.
- Each frame that references a DPB frame increments the live count of that
  frame.
- A frame overwritten in the DPB loses the count held by the DPB. Each
  picture records the frames it overwrites, which is needed to release frames
  that are processed out of decode order in the closed loop.

The open-loop buffer is released when its live count reaches 0: the picture
itself and all pictures that reference it have completed the open loop, and
the picture has left the DPB.

#### Closed loop (Picture Manager)

In the closed loop, frames can be processed out of decode order. The Picture
Manager keeps a consecutive decode order (`consecutive_dec_order`): the highest
decode order up to which all pictures have been started.

<img src="./img/four_layer_minigop.svg" width=100%>

##### Figure 2. Two 4-layer mini-GOPs, each picture labeled with its decode order. Green pictures have been started by the Picture Manager. The consecutive decode order is 4. Pictures 9 and 10 only reference picture 1 (the previous base), so they can start, but they do not advance the consecutive decode order until picture 8 starts.

When a reference frame enters the Picture Manager, it gets a reconstruction
buffer and is added to the closed-loop reference list with a live count of 2
(one for its own processing, one for the list). Each frame that references it
adds one. When the consecutive decode order reaches the picture that
overwrites this reference in the DPB, every frame that could use the
reference has been assigned its references, so the list count is released.
The reconstruction buffer is freed when its live count reaches 0.

Inter frames also wait for the frame contexts (CDFs) of their references,
because `cross_frame_context` is `CROSS_FRAME_CONTEXT_FORWARD` and the primary
reference is chosen later, from the frame q-index (see
[Appendix-Entropy-Coding.md](Appendix-Entropy-Coding.md)).

### 2.2 Early motion analysis

The prediction structure is decided in Picture Decision, before the main
motion estimation. Running the full ME for each candidate structure would be
too slow, so DG runs a fast HME-level-0 search on the 1/16-resolution (1/4 per
dimension) source pictures (`pd_process.c: early_hme()`,
`dg_detector_hme_level0()`, `early_hme_b64()`):

- One 16x16 block per 64x64 block of the picture, searched in a window of
  16x16, 64x64 or 128x128 (1/16-resolution samples) for inputs up to 360p, up
  to 480p, and above.
- The search runs in segments on the ME threads (`TASK_DG_DETECTOR_HME`), or
  inline with `--lp 1`.
- Per picture pair it returns the normalized distortion (`norm_dist`), the
  percentage of complex blocks (`perc_cplx`, SAD above 16 x 16 x 30), the
  percentage of active blocks (`perc_active`, non-zero vector), and an in/out
  vector count (`mv_in_out_count`) that measures zoom-like motion (vectors
  pointing towards or away from the picture center).

For a 32-frame mini-GOP with first picture `start`, middle picture `mid` and
last picture `end` in the pre-assignment buffer, `eval_sub_mini_gop()` runs
three searches:

| **Search**   | **Represents**                            |
| ------------ | ----------------------------------------- |
| (end, start) | The 6-layer mini-GOP (`top`).             |
| (mid, start) | The first 5-layer sub-mini-GOP (`sub0`).  |
| (end, mid)   | The second 5-layer sub-mini-GOP (`sub1`). |

### 2.3 Prediction structure selection

`calc_mini_gop_activity()` splits the 6-layer mini-GOP into two 5-layer
mini-GOPs when `cond1 && (cond2 || cond3)`:

- **cond1 (activity)**: `top` has at least 95 % active blocks, and the two
  sub-mini-GOPs do not differ strongly in activity (not one >= 95 % and the
  other < 75 %).
- **cond2 (distortion and complexity)**: `top` distortion above
  `LOW_DIST_TH`, both sub-mini-GOP distortions below `HIGH_DIST_TH`, `top` has
  complex blocks, both sub-mini-GOPs have less than 25 % complex blocks, and
  `(dist_sub0 + dist_sub1) / 2 < bias * dist_top / 100`.
- **cond3 (zoom)**: both sub-mini-GOP in/out counts above 40, and one above
  55.

`bias` is 25 when the previous mini-GOP of the same GOP was 6 layers, and 75
otherwise: once 6 layers are used in a GOP, a split needs a much larger
distortion gain.

When the split is selected, `mini_gop_activity_array` marks the two 5-layer
mini-GOPs as active, and `generate_picture_window_split()` builds them.
Incomplete mini-GOPs (end of sequence, key frame) are split into smaller
structures by `initialize_mini_gop_activity_array()` and
`handle_incomplete_picture_window_map()`, independently of DG.

### 2.4 When dynamic mini-GoP is forced off

`set_param_based_on_input()` sets `scs->enable_dg` to 0, whatever `--enable-dg`
is, for:

- VBR and CBR rate control,
- input resolution 4K and above,
- prediction structures other than random access (low delay, all intra),
- multi-pass encodes (`--pass 1` or `--pass 2`).

DG also has no effect when the configured structure is not 6 layers. The
default structure for random access CRF/CQP below 8K is 6 layers at the
supported presets; VBR defaults to 5 layers.

### Control tokens/flags

##### Table 1. Control options and flags.

| **Flag**                  | **Level**        | **Description**                                                         |
| ------------------------- | ---------------- | ----------------------------------------------------------------------- |
| `--enable-dg`             | Sequence         | 0-1, default 1. Enables DG when the conditions of section 2.4 allow it. |
| `scs->enable_dg`          | Sequence         | Effective DG switch.                                                    |
| `mini_gop_activity_array` | Picture Decision | Selected mini-GOP partition of the pre-assignment buffer.               |

## 3. Optimization of the algorithm

DG has no preset levels. It is on at every supported preset (MRS, MR, M0 to M5)
when the conditions of section 2.4 allow it.

## 4. Signaling

DG is not signaled. The chosen structure only changes which frames are coded
and how they reference each other (reference indices and refresh masks in the
frame headers).

## 5. Code provenance

DG, the early HME analysis and the open-loop/closed-loop reference
management are SVT-AV1 heritage. In SVT-AV2, the reference structure is mapped
to the AV2 reference signaling (`remapped_ref_idx`, implicit output frames),
but the DG decision itself is unchanged. Nothing in this feature is ported from
libavm.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
