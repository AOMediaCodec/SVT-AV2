[Top level](../README.md)

# Temporal Filtering and ALTREF Pictures

## 1. Description of the algorithm

Motion compensated temporal filtering (MCTF) replaces a source picture with a
denoised version of itself before it is coded. The filtered picture is built
from the source picture (the central picture) and several neighboring source
pictures: each neighbor is motion compensated towards the central picture, and
the motion compensated blocks are blended with per-pixel weights that depend
on how well they match. Noise is removed and real content is kept, so the
filtered picture is a better reference for the pictures that predict from it.

In SVT-AV2, the filtered picture is coded in place of the source picture. The
pictures that can be filtered are:

- Key frames (delayed intra pictures of the random access structure), filtered
  with future pictures only.
- Base layer pictures (temporal layer 0) of each mini-GOP, filtered with past
  and future pictures.
- Layer 1 pictures of each mini-GOP, filtered with past and future pictures.

Figure 1 shows the general idea with two past and two future pictures.

![altref_fig1](./img/altref_fig1.svg)

##### Figure 1. Motion estimation between the central picture and two past and two future pictures.

### Overlays are not supported

In SVT-AV1, a filtered base layer picture could be followed by an overlay
picture that codes the original source using the filtered picture as its only
reference. Overlays are not supported in SVT-AV2: `--enable-overlays 1` is
rejected by `svt_av2_verify_settings()`. A filtered picture is therefore also
the picture that is output: the decoder displays the reconstruction of the
filtered picture.

## 2. Implementation of the algorithm

### Where temporal filtering runs

| **Step**                                                   | **Process**       | **Function**                                                                                   |
| ---------------------------------------------------------- | ----------------- | ---------------------------------------------------------------------------------------------- |
| Sequence-level TF level and per-type parameters            | API / setup       | `enc_handle.c: derive_tf_params()`, `tf_controls()`, `tf_ld_controls()`                        |
| Per-picture parameter selection (key frame, base, L1, off) | Picture Decision  | `pd_process.c: copy_tf_params()`                                                               |
| Noise estimation and number of filtering pictures          | Picture Decision  | `pd_process.c: derive_tf_window_params()`, `ref_pics_modulation()`                             |
| Dispatch of 64x64-block segments to the ME threads         | Picture Decision  | `pd_process.c: mctf_frame()`                                                                   |
| Filtering of one segment                                   | Motion Estimation | `temporal_filtering.c: svt_av2_init_temporal_filtering()`, `produce_temporally_filtered_pic()` |

### Picture selection

`copy_tf_params()` maps the sequence-level parameter sets to the picture:

- Delayed intra pictures use the I_SLICE set (`tf_params_per_type[0]`).
  Key frames are skipped when `--enable-kf-tf 0`.
- Base layer pictures use the BASE set (`tf_params_per_type[1]`).
- Layer 1 pictures use the L1 set (`tf_params_per_type[2]`).
- Overlay pictures and pictures in the highest temporal layer are never
  filtered (this matters for 2-layer structures).

Temporal filtering only runs in random access:

- All intra: `enable_tf` is forced to 0 in `copy_api_from_app()`.
- Low delay: `derive_tf_params()` enables the low delay filter
  (`tf_ld_controls()`) only in real-time mode. Real-time mode (`--rtc`) is
  rejected in SVT-AV2, so TF is off in low delay.
- `derive_tf_params()` also turns TF off for flat prediction structures
  (`hierarchical_levels` 0).

### Number of filtering pictures

`derive_tf_window_params()` estimates the noise level of the central picture
(`svt_estimate_noise_fp16()` / `svt_estimate_noise_highbd_fp16()`, luma and,
when chroma is filtered, chroma). The estimator follows [1]: the noise sigma is
estimated with a Laplacian operator, and edge pixels (strong Sobel gradient)
are excluded. Each filtered picture estimates its own noise level; when
`use_intra_for_noise_est` is 1 (not used by the supported presets), non-intra
pictures reuse the level of the last intra picture.

`ref_pics_modulation()` then adds an offset to `num_past_pics` and
`num_future_pics`:

- Key frames: the offset grows as the noise level drops (6, 4, 2 or 0
  pictures for `log1p(noise)` below `log1p(0.5)`, `log1p(1)`, `log1p(2)`, or
  above). Low-noise frames use more pictures, so that the filtered key frame
  predicts more frames well.
- Base and L1 pictures: the offset depends on the ratio between
  `filt_to_unfilt_diff` (the distortion between the filtered and the original
  key frame, computed by `filt_unfilt_dist()`) and the key frame noise level.
  A large ratio means that filtering changed the key frame a lot, and more
  pictures are used. Base and L1 pictures inherit `filt_to_unfilt_diff` from
  the last key frame; when the key frame was not filtered
  (`filt_to_unfilt_diff` is `~0`), the ratio is 0. The noise level of an
  unfiltered key frame (`--enable-kf-tf 0`) is still estimated in
  `mctf_frame()` for the pictures of its GOP. The thresholds depend on
  `modulate_pics`.
- When `qp_opt` is 1, the offset is scaled by the input q-index
  (`svt_aom_get_qp_based_th_scaling_factors()`).

The result is clipped to `max_num_past_pics` / `max_num_future_pics`
(`svt_aom_tf_max_ref_per_struct()`): the mini-GOP size for key frames,
`TF_MAX_BASE_REF_PICS` (7) per side for base pictures, and
`TF_MAX_L1_REF_PICS_SUB_6L` (1) or `TF_MAX_L1_REF_PICS_6L` (2, 6-layer
structure) per side for L1 pictures. Future pictures are taken from the picture decision reorder queue
and the pre-assignment buffer, so the lookahead and `scd_delay` include the
future TF pictures (`set_param_based_on_input()`). Pictures with a different
resolution are never used.

### Block-based motion search and compensation

The central picture is split into 64x64 blocks. For each block and each
neighboring picture, `produce_temporally_filtered_pic()`:

1. Skips outlier neighbors: a neighbor is not used when its accumulated
   absolute histogram difference to the central picture
   (`tf_ahd_error_to_central`, `calc_ahd()`) is much larger than the average
   over the neighbors, or when its brightness changed in most of the picture
   analysis regions.
2. Runs the open-loop ME (`svt_aom_motion_estimation_b64()`): HME, then
   full-pel search. The HME levels follow `hme_me_level`
   (`svt_aom_sig_deriv_multi_processes_default()`).
3. Runs the sub-pel search at 64x64, then at 32x32 and 16x16 (and 8x8 when
   `enable_8x8_pred` is 1) in each 32x32 quadrant: `tf_sub_pel_search()`.
   Each block (`tf_get_block()`) starts from its ME MV and is refined with the
   mode decision sub-pel search, `av2_find_best_sub_pixel_tree()`
   (`avm_compat/av2/encoder/mcomp2.c`), or its 8-bit twin
   `av2_find_best_sub_pixel_tree_lbd()` for 8-bit input and with
   `use_8bit_subpel`. As in the libavm temporal filter, the search compares
   distortion only (`MV_COST_NONE`). `max_precision` sets the last refinement
   step, and `use_2tap` selects the bilinear filter for the 64x64 and 32x32
   searches. The 16x16 search is skipped for a 32x32 block whose error is
   below `pred_error_32x32_th`.
4. Selects the partition of the 64x64 block (inter-depth decision) and builds
   the final motion compensated prediction for all filtered planes
   (`tf_inter_prediction()`, which descends into split 32x32 and 16x16
   blocks). `tf_av2_build_predictor()` uses the AV2 inter prediction
   (`av2_enc_build_one_inter_predictor()`, or
   `av2_enc_build_one_inter_predictor_lbd()` for 8-bit input) with the
   `MULTITAP_SHARP` filter, after libavm's `tf_build_predictor()`. 8-bit input
   is predicted from the 8-bit reference picture, 10-bit input from its 16-bit
   copy (`altref_buffer_highbd`). The MV is clamped to the picture border as
   the decoder-side predictors do (`tf_clamp_mv_to_umv_border()`).

The full-pel motion search is the SVT open-loop ME inherited from SVT-AV1.
Temporal filtering is encoder-side pre-processing and does not need to match
any AV2 coding tool.

### Filtering

The prediction of each neighbor is blended with the central block
(`apply_filtering_block_plane_wise()`, `svt_av2_apply_temporal_filter_planewise_medium()`
and its high bit depth variant). The weight of a pixel decreases with the
squared error between the prediction and the central block, using a decay
factor computed per plane:

`tf_decay_factor = (n_decay * n_decay * q_decay) >> shift_factor`

- `n_decay = decay_control * (0.7 + log1p(noise_level))`. `decay_control` is
  3 for luma and 6 for chroma, plus 1 for luma of non-intra pictures when
  `filt_to_unfilt_diff` is large. With `--tune 0` (VQ), noisy low-variance
  pictures use `decay_control` 1 (weaker filtering).
- `q_decay` grows with the q-index: the input q-index is first adjusted by a
  fixed per-layer offset (filtering runs before rate control) and brought to
  the 8-bit q-index scale (minus 48 for 10-bit input,
  `svt_av2_get_qindex_bit_depth_offset()`), then
  `q_decay = q * q >> 5` above `TF_QINDEX_CUTOFF` (128) and `q << 2` below.
  Stronger filtering is used at high q-index, where detail is lost anyway.
- `shift_factor` sets the strength:
  - `--enable-tf 1`: `shift_factor = 10 + (4 - tf_strength)`. When
    `--tf-strength` is not set, `derive_tf_params()` picks strength 1 (shift
    factor 13, weaker filtering) when the input q-index is 135 or lower on the
    8-bit scale (183 for 10-bit), and strength 3 (shift factor 11) from 160
    (208 for 10-bit). In between, it uses strength 3 with the decay scaled
    (`tf_strength_scale_fp8`) linearly from 1/4 (the decay of strength 1) at
    q-index 135 to 1 at 160, so the filter does not get 4 times stronger in one
    q-index step. Each step of `--tf-strength` halves or doubles the
    filtering. Key frames use `shift_factor + 1` with `--tune 0`, and are not
    filtered when their shift factor reaches 14.
  - `--enable-tf 2` (adaptive): `calculate_tf_shift_factor()` picks 12, 13
    or 14 from the 64x64 prediction error of the block (`tf_64x64_block_error`);
    key frames use one step weaker.

`svt_aom_get_final_filtered_pixels()` normalizes the accumulator by the
weight count and writes the filtered block into the central picture buffer.

`chroma_lvl` controls chroma filtering: 0 filters luma only, 1 filters all
planes, 2 filters chroma only when the chroma noise level is higher than the
luma noise level. The low-delay path also has a zero-motion variant
(`use_zz_based_filter`), which is unused in SVT-AV2 because low delay TF is off.

### Data handling

- The filtered picture overwrites the source picture (`enhanced_pic`). The
  original is saved when PSNR/SSIM are computed (`save_src_pic_buffers()`),
  and the luma is saved for key frames (`save_y_src_pic_buffers()`), which is
  needed by `filt_unfilt_dist()`.
- For 10-bit input, the 8-bit MSB and the 2-bit LSB buffers are packed into
  16-bit buffers (`svt_aom_pack_highbd_pic()`) before filtering and unpacked
  after. With `use_8bit_subpel`, the sub-pel search runs on the 8-bit MSBs.
- `pad_and_decimate_filtered_pic()` pads the filtered picture and rebuilds the
  1/4 and 1/16 decimated pictures used by the open-loop ME.
- Multi-threading: the picture is split into `tf_segment_column_count` x
  `tf_segment_row_count` segments of 64x64 blocks, processed by the ME
  threads. The per-picture preparation (packing, saving the source) runs once,
  protected by `temp_filt_mutex` and `temp_filt_prep_done`.
- 8-bit and 10-bit input, in 4:2:0, 4:2:2 and 4:4:4, are filtered. For 4:2:2
  and 4:4:4 the chroma blocks of the filter follow the chroma subsampling.

### Control tokens/flags

##### Table 1. Command line options.

| **Option**          | **Range (validated)**             | **Default**                                                                                      | **Description**                                                                                                           |
| ------------------- | --------------------------------- | ------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------- |
| `--enable-tf`       | 0-2 (`svt_av2_verify_settings()`) | 1                                                                                                | 0: off, 1: on with fixed strength, 2: on with adaptive strength. Forced to 0 for all intra and for 4:2:2 and 4:4:4 input. |
| `--enable-kf-tf`    | 0-1                               | 1                                                                                                | Filter key frames. Has no effect when `--enable-tf 0`.                                                                    |
| `--tf-strength`     | 0-4 (`svt_av2_verify_settings()`) | auto (`TF_STRENGTH_AUTO`): 1 at q-index 135 or lower (8-bit scale), 3 from 160, faded in between | Fixed strength used by `--enable-tf 1`. 4 is the strongest. The app help still says "default is 3".                       |
| `--enable-overlays` | 0                                 | 0                                                                                                | 1 is rejected (not supported yet).                                                                                        |

##### Table 2. Main TF control signals (`TfControls`, `definitions.h`).

| **Signal**                             | **Description**                                                                    |
| -------------------------------------- | ---------------------------------------------------------------------------------- |
| enabled                                | Filter the picture (0: off, 1: on).                                                |
| chroma_lvl                             | 0: luma only, 1: all planes, 2: chroma depending on the chroma noise level.        |
| num_past_pics, num_future_pics         | Default number of past/future pictures.                                            |
| modulate_pics                          | Mode used to adjust the number of pictures (0: off).                               |
| max_num_past_pics, max_num_future_pics | Maximum number of past/future pictures after adjustment.                           |
| use_intra_for_noise_est                | Reuse the key frame noise level instead of estimating it for each picture.         |
| hme_me_level                           | HME levels used by the TF motion search.                                           |
| max_precision                          | Last sub-pel refinement step (`SUBPEL_FORCE_STOP`: 1/8, 1/4, 1/2 pel or full pel). |
| use_8bit_subpel                        | Sub-pel search on the 8-bit MSBs for 10-bit input.                                 |
| use_2tap                               | Bilinear filter in the 64x64 and 32x32 sub-pel searches.                           |
| avoid_2d_qpel                          | Set by `tf_controls()`, but no longer read.                                        |
| pred_error_32x32_th                    | 32x32 prediction error under which the 16x16 sub-pel search is skipped.            |
| enable_8x8_pred                        | Also test 8x8 blocks.                                                              |
| me_exit_th, use_pred_64x64_only_th     | Early exits of the motion search.                                                  |
| ref_frame_factor                       | Use every n-th neighboring picture.                                                |
| qp_opt                                 | Scale the number of pictures with the q-index.                                     |
| use_zz_based_filter                    | Zero-motion filtering (low delay path only).                                       |

## 3. Optimization of the algorithm

`derive_tf_params()` selects the TF level from the preset. Only levels 0, 1
(MRS to M3) and 2 (M4 and M5) are reached with the supported presets.

##### Table 3. TF level per configuration.

| **Configuration**        | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ------------------------ | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access            | 1       | 1      | 1      | 1      | 1      | 1      | 2      | 2      |
| Low delay (experimental) | 0       | 0      | 0      | 0      | 0      | 0      | 0      | 0      |
| All intra (experimental) | off     | off    | off    | off    | off    | off    | off    | off    |

The first pass of a two-pass VBR encode runs at an internal preset (M9, see
`set_multi_pass_params()`) and therefore uses TF level 9.

##### Table 4. TF level 1 parameters.

| **Signal**                                       | **Key frame**               | **Base**              | **L1**                                    |
| ------------------------------------------------ | --------------------------- | --------------------- | ----------------------------------------- |
| num_past_pics / num_future_pics                  | 0 / 24                      | 1 / 1                 | 1 / 1                                     |
| modulate_pics                                    | 1                           | 1                     | 1                                         |
| max pictures per side                            | mini-GOP size (future only) | min(mini-GOP size, 7) | min(mini-GOP size / 2, 1), 2 for 6 layers |
| hme_me_level                                     | 1                           | 1                     | 1                                         |
| max_precision                                    | `EIGHTH_PEL`                | `EIGHTH_PEL`          | `EIGHTH_PEL`                              |
| chroma_lvl                                       | 1                           | 1                     | 1                                         |
| pred_error_32x32_th                              | 0                           | 0                     | 0                                         |
| enable_8x8_pred                                  | 1                           | 1                     | 1                                         |
| use_8bit_subpel                                  | 1                           | 1                     | 1                                         |
| use_2tap, avoid_2d_qpel                          | 0                           | 0                     | 0                                         |
| early exits (me_exit_th, use_pred_64x64_only_th) | 0                           | 0                     | 0                                         |
| ref_frame_factor                                 | 1                           | 1                     | 1                                         |
| qp_opt                                           | 0                           | 0                     | 0                                         |

At level 1, base pictures use 1 + 5 pictures per side, or 1 + 6
(`TF_MAX_EXTENSION`) when the key frame filtering ratio is high, capped by the
maximum.

Level 2 (M4 and M5) keeps the number of pictures, the maximums and `chroma_lvl` of
level 1, and changes these signals (`tf_controls()`):

| **Signal**                      | **Level 2 (M4 and M5)** |
| ------------------------------- | ----------------------- |
| modulate_pics (key / base / L1) | 1 / 2 / 1               |
| pred_error_32x32_th             | 8 * 32 * 32             |

The other signals of Table 4 are the same at level 2.

## 4. Signaling

Temporal filtering is not signaled: the filtered picture is coded as a regular
frame. AV2 has no ALTREF frame type and SVT-AV2 does not emit show-existing
frame (SEF) OBUs. Frames coded ahead of their display position (base and
layer 1 pictures of a random access mini-GOP, filtered or not) have
`immediate_output_frame` = 0 and `implicit_output_frame` = 1, and the decoder
outputs them in display order (`pd_process.c`, `USE_IMPLICIT_OUTPUT`). Key
frames have `immediate_output_frame` = 1.

## 5. Code provenance

- Temporal filtering is SVT-AV1 heritage (the noise estimator and the
  filter weights originate from libaom). The open-loop ME, the filtering
  kernels and their SIMD versions are the SVT-AV1 ones.
- The sub-pel search and the motion compensated prediction use the AV2 code
  of mode decision (`av2_find_best_sub_pixel_tree()` and the AV2 inter
  predictors, from libavm); `tf_sub_pel_search()`, `tf_inter_prediction()`
  and `tf_av2_build_predictor()` are SVT-AV2 code modeled on the libavm
  temporal filter.
- SVT-AV2 changes are configuration-level: overlays and real-time mode are
  rejected (so TF only runs in random access), and only TF levels 1 and 2 are reached by the supported presets. The automatic `--tf-strength` (weaker
  filtering at low q-index) is SVT-AV2 code.
- The AV2 output signaling
  (`implicit_output_frame`) is part of the SVT-AV2 frame header code, not of
  the filter.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

<a name="ref-1"></a>
\[1\] Tai, Shen-Chuan, and Shih-Ming Yang. "A fast method for image
noise estimation using Laplacian operator and adaptive edge detection."
In *2008 3rd International Symposium on Communications, Control and
Signal Processing*, pp. 1077-1081. IEEE, 2008.
