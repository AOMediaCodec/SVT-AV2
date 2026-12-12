[Top level](../README.md)

# Variance Boost

## 1. Description of the algorithm

Variance Boost is a variance-based adaptive quantization (VAQ). It lowers the
q-index of 64x64 superblocks with low variance, which a fixed quantization
tends to code poorly:

- Low-contrast areas: clouds, skin, delicate textures.
- Low-contrast scenes: night, fog, overexposed shots.

The eye sees detail in low-contrast areas about as well as in high-contrast
areas. With a fixed q-index, low-contrast superblocks lose their high
frequencies first, show transform-basis patterns, and can collapse into flat
blocks. Variance Boost moves bits from high-contrast to low-contrast
superblocks to keep the quality even.

## 2. Implementation of the algorithm

### 2.1 Algorithm

| **Step**                                                                                                                                                                                                                                                                      | **Illustration**                     |
| ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------ |
| 1. `rc_aq.c: svt_av2_variance_adjust_qp()` loops over the 64x64 superblocks of the frame.                                                                                                                                                                                     | ![orig](./img/vb_rock_sb_orig.png)   |
| 2. Each superblock is split into 64 8x8 blocks. Their variances are computed in Picture Analysis (`ppcs->variance`).                                                                                                                                                          | ![grid](./img/vb_rock_sb_grid.png)   |
| 3. A low variance means low contrast. The boost starts below a variance of 256 (curves 0 and 1) or 1024 (curve 2).                                                                                                                                                            | ![var](./img/vb_rock_sb_var.png)     |
| 4. `av1_get_deltaq_sb_variance_boost()` sorts the 64 variances and takes three of them: the last value of the octile set by `--variance-octile`, and the last values of the previous and next octiles. They are averaged with 1:2:1 weights. A variance of 0 is treated as 1. | ![ord](./img/vb_rock_sb_var_ord.png) |
| 5. The variance gives a q step ratio through the curve selected by `--variance-boost-curve` and the strength set by `--variance-boost-strength` (section 2.2). The ratio is converted to a q-index boost between 0 and 80.                                                    |                                      |
| 6. The boost is subtracted from the superblock q-index.                                                                                                                                                                                                                       | ![enc](./img/vb_rock_sb_enc.png)     |

The octile sets how much of the superblock must be low-contrast for a boost:
with octile 1, the lowest eighth of the 8x8 variances decides (a small
low-contrast area is enough); with octile 8, the highest variances decide (the
whole superblock must be low-contrast). Low octiles boost more superblocks and
cost more bits; high octiles can leave low-quality holes inside partly
low-contrast superblocks.

### 2.2 Curves and strength

With `v` the averaged variance and `s` the strength (1 to 4),
`av1_get_deltaq_sb_variance_boost()` computes the q step ratio:

| **Curve**   | **q step ratio**                                                    | **Intended use**                                 |
| ----------- | ------------------------------------------------------------------- | ------------------------------------------------ |
| 0 (default) | `1.018 ^ (k[s] * (80 - 10 * log2(v)))`, `k` = {0.65, 1.1, 1.6, 2.5} | General purpose.                                 |
| 1           | `0.25 * s * (8 - log2(v)) + 1`                                      | Low-medium contrast boosting.                    |
| 2           | `0.15 * s * (10 - log2(v)) + 1`                                     | Still pictures (tuned for SSIMULACRA2 on CID22). |

The ratio is clipped to [1, 8]. The target q step is the q step of the frame
q-index divided by the ratio, and the boost is the q-index difference to the
target, weighted towards high q-index:

- Curves 0 and 1: `boost = (base_q_idx + 40) * qdelta / (255 + 40)`.
- Curve 2: `boost = (base_q_idx + 544) * qdelta / (255 + 1024)`.

The boost is capped at 80 (`VAR_BOOST_MAX_DELTAQ_RANGE`).

Strength guidance (inherited from SVT-AV1): 1 suits simple or smooth
animation, 2 most live action and textured animation, 3 still images and
content mixing very high and very low contrast, 4 is aggressive and triggers a
warning in `set_param_based_on_input()`.

### 2.3 Frame-level normalization

After all superblocks are boosted, `svt_av2_variance_adjust_qp()` limits the
spread of the superblock q-index values: it takes the midpoint between the
lowest and highest superblock q-index and clamps every superblock to +/-40
around it (an 80-wide window). The frame `base_q_idx` is not changed. The
superblock q-index stays in [1, 255] at 8-bit and [1, 303] at 10-bit, the
range the decoder clamps it to (`sb_max_qindex()` in `rc_aq.c`): q-index 0
(lossless) is never used.

`delta_q_present_flag` is set for the frame, and `delta_q_res` is chosen from
the input q-index (`resource_coordination_process.c: get_delta_q_res()`): 8 for
q-index >= 160, 4 for >= 120, 2 for >= 80, otherwise 1. The coarser resolution
at high q-index reduces the delta q signaling cost.
`svt_av2_normalize_sb_delta_q()` then aligns the superblock q-index values on
that resolution.

### 2.4 Interaction with other features

- Variance Boost runs first in `svt_av2_rc_init_sb_qindex()`; TPL QP
  modulation (with `--aq-mode 2`) is added on top.
- Variance Boost forces 64x64 superblocks (`set_param_based_on_input()`),
  instead of the 128x128 or 256x256 superblocks that MRS to M5 use otherwise.
  It also enables the 8x8 variance computation (`calculate_variance`).
- It is disabled with CBR (warning). `--aq-mode 1` is rejected in SVT-AV2.
- `--tune 3` (IQ) and `--tune 4` (MS-SSIM) force Variance Boost on with
  strength 3 and curve 2 (`copy_api_from_app()`).
- It works with CRF, CQP and VBR.

### Control tokens/flags

##### Table 1. Options (ranges as validated by `svt_av2_verify_settings()`).

| **Option**                  | **Range** | **Default** | **Description**                                                                                                     |
| --------------------------- | --------- | ----------- | ------------------------------------------------------------------------------------------------------------------- |
| `--enable-variance-boost`   | 0-1       | 0           | Enable Variance Boost.                                                                                              |
| `--variance-boost-strength` | 1-4       | 2           | Boost strength. 4 triggers a warning.                                                                               |
| `--variance-octile`         | 1-8       | 5           | Octile of the sorted 8x8 variances used for the superblock. Unused when Variance Boost is off, but still validated. |
| `--variance-boost-curve`    | 0-2       | 0           | Boost curve: 0 default, 1 low-medium contrast, 2 still picture.                                                     |

## 3. Optimization of the algorithm

Variance Boost has no preset levels; it behaves the same at MRS, MR and M0 to M5.

## 4. Signaling

- `delta_q_present_flag` = 1 and `delta_q_res` in the frame header.
- A delta q-index per superblock in the tile data.

## 5. Code provenance

Variance Boost, including the three curves and `--variance-boost-curve`, is
SVT-AV1 heritage. In SVT-AV2, the q-index to q step conversions use the AV2
quantizer tables (`svt_av2_convert_qindex_to_q_fp8()`,
`svt_av2_compute_qdelta_fp()`). Nothing is ported from libavm.

## References

- \[1\] https://en.wikipedia.org/wiki/Variance_Adaptive_Quantization
- \[2\] https://people.xiph.org/~xiphmont/demo/theora/demo9.html
- \[3\] https://x264-devel.videolan.narkive.com/eFxZMbt1/variance-based-adaptive-quantization

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
