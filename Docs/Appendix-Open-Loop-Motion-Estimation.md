[Top level](../README.md)

# Open-Loop Motion Estimation

The Motion Estimation (ME) process generates inter-prediction candidates using
highly parallelizable, open loop, neighbor-independent methods. In the current
SVT-AV2 encoder, the ME process is based on the input pictures, i.e. the
reference pictures are replaced by the corresponding source pictures. As a
result, the ME is an open loop operation. The Motion Estimation (ME) process
has access to the current input picture as well as to the input pictures the
current picture uses as references according to the hierarchical prediction
structure under consideration. The ME process is multithreaded, so pictures can
be processed out of order as long as corresponding reference input pictures are
available. The ME process generates motion estimation information for all
square blocks from 8x8 up to 64x64. ME works on 64x64 blocks (`b64_size` is
64) whatever the superblock (SB) size (64x64, 128x128 or 256x256); in this
document, "SB" refers to these 64x64 ME blocks. The motion
vector information is generated at full-pel precision. The candidates’ costs
generated in the ME processes are further refined in downstream processes and
as more neighbor information becomes available allowing for more accurate costs
to be calculated.

ME process involves four components: Pre-Hierarchical Motion Estimation
(pre-HME), Hierarchical Motion Estimation (HME), Search Center Selection, and
Motion Estimation (ME). The pre-HME/HME performs a quick search on down-sampled
pictures to converge to a candidate search center for full-pel motion
estimation search at the full picture resolution. Search center selection
selects a single search center from several pre-HME/HME candidates and external
search center candidates (in the current configuration (0,0) is always
considered as a search centre candidate). One goal of this design is to
eliminate the need for large search areas with search center selection and then
to fully search a smaller search area with the refinement stage. Motion
Estimation finds the best motion vector around the SB search center for each of
the partitions being considered.


## Description of the Algorithm

### Pre-Hierarchical Motion Estimation (pre-HME)

The goal of pre-HME is to catch very high motion along the horizontal or
vertical directions. A narrow, long search is performed along each direction on
the sixteenth-downsampled pictures (i.e. downsampling by a factor of 4 in each
direction) as shown in Figure 1.

The best overall pre-HME search centre/SAD pair is saved from the search. After
HME-level-0, if the best pre-HME result is better than any of the HME-level-0
search centres (based on SAD), the worst HME-level-0 search centre is replaced
by the best pre-HME result (to be considered in the next HME stages). As such,
HME-level-1 must be enabled to use pre-HME.

![me_fig1](./img/me_fig1.png)

##### Figure 1. Example of a pre-HME search area around point X. The search region is long and narrow in the horizontal and vertical direction.

### Hierarchical Motion Estimation (HME)

Hierarchical Motion Estimation (HME) takes as input an enhanced input picture
and reference picture and produces a search center for each SB, to be searched
at ME. The enhanced input picture is the temporally filtered source picture.
The HME consists of up to three stages: a one-sixteenth resolution Level-0 full
search, a one-quarter resolution Level-1 refinement search, and a
base-resolution Level-2 refinement search as depicted in Figure 2. In addition,
the total search area is subdivided into N-search areas, where each of the
Level-0, Level-1, and Level-2 searches are performed independently to produce
N-search centers. Of the N-search centers, one search center is finally
selected. Having multiple search centers prevents the Level-0 and Level-1
searches from choosing local minima and missing the true center of motion
completely. Currently, N is 4 for all presets (the search region at HME-level-0
is divided into a 2x2 grid, `num_hme_sa_w` = `num_hme_sa_h` = 2). All search and selection decisions are based on a
pure SAD distortion metric. Figure 3 depicts an example HME full search and
refinement data flow through Level-0, Level-1, and Level-2.

![me_fig2](./img/me_fig2.png)

##### Figure 2: Illustration of the different search levels in HME.

![me_fig3](./img/me_fig3.png)

##### Figure 3: Search center selection in HME.

### Search Centre Selection

Search Center Selection chooses the best SB search center for Motion Estimation
based on a SAD distortion metric. Search center candidates may be generated
from HME or other sources of candidate search centers. A diagram showing search
center selection and the Motion Estimation is given in Figure 4.

![me_fig4](./img/me_fig4.png)

##### Figure 4: Search centre selection and motion estimation. Reference N search centre candidates come from HME (or other sources, if applicable).

### Motion Estimation (ME)

Motion Estimation (ME) takes as input an enhanced input picture, reference
picture, and search center for each SB. ME produces Motion Vectors (MVs), one
for each of the 8x8 and larger square blocks in an SB. ME is an integer full
search around the search centre on the full resolution picture and is performed
for square blocks only. The integer full search produces an integer MV
candidate for each 8x8 and larger square blocks and the SB SAD estimation using
the base 8x8 block SAD data. As shown in Figure 5, the ME search is performed
on 8x8 blocks, and the MV/SAD information for larger block sizes are derived
from the 8x8 results (by adding together all the 8x8 SADs that make up a given
block).

![me_fig5](./img/me_fig_new.png)

##### Figure 5: ME search for the case of a 64x64 SB. The SAD is computed for each 8x8 block. For larger square blocks, the 8x8 SADs are summed to produce the output SAD of the larger blocks.

## Implementation of the Algorithm

**Inputs**: Source pictures: the current frame and all its references in
one-sixteenth resolution, one-quarter resolution, and base resolution

**Outputs**: MVs for each 8x8 and larger square blocks and SB distortion (SAD)
values.

The flow of data in open-loop ME is illustrated in Figure 6, along with the
relevant functions that are associated with each part of the algorithm.

![me_fig6](./img/me_fig5.png)

##### Figure 6: Open-loop ME flow diagram for each SB.


## Optimization

### Pre-HME Optimization

| **Signal**       | **Description**                                                                |
| ---------------- | ------------------------------------------------------------------------------ |
| enable           | Enables pre-HME                                                                |
| prehme_sa_cfg    | Minimum and maximum search areas of the vertical and horizontal search regions |
| skip_search_line | If true, skips every other search region line                                  |

Pre-HME is disabled when HME level 1 is disabled. In the default (random
access) path, `prehme_level` is 2 for all supported presets (MRS to M5).

### Search Area Sizes

The search areas of pre-HME, HME and ME can be adjusted for quality/complexity
trade-offs. Larger search areas will capture more motion, thereby improving
quality, while smaller search areas will require less computation and favour
speedups.

For ME and HME, a maximum and a minimum search area are specified. Closer
frames are expected to have less motion relative to the current frame, thus the
search areas are scaled-up more for distant frames. The actual area searched
for each reference frame depends on the distance of the reference frame to the
current frame (and will always be greater than or equal to the minimum area and
less than or equal to the maximum area). Closer frames are expected to have
less motion relative to the current frame, thus the search areas are scaled-up
more for distant frames.

Pre-HME level is set with ```prehme_level``` in ```svt_aom_sig_deriv_me()```,
and the search areas are set in ```svt_aom_set_prehme_ctrls()```. ME and HME
search areas are set in ```set_me_search_params()``` and
```set_hme_search_params()``` (`enc_mode_config.c`). The search areas are also
scaled with the QP when `qp_based_th_scaling_ctrls` is enabled (the HME and
ME scaling is on from M1, off at MRS to M0).

When `mv_based_sa_adj` is enabled (level 2), the ME search width (height) of
the first two references of the list is doubled when the horizontal
(vertical) HME search center is above 25.

##### Table 1. ME settings per preset (random access, before the QP scaling).

| **Setting**                                                       | **MRVS**                     | **MRS**                      | **MR**                       | **M0**                       | **M1**                       | **M2**                       | **M3**              | **M4**              | **M5**              |
| ----------------------------------------------------------------- | ---------------------------- | ---------------------------- | ---------------------------- | ---------------------------- | ---------------------------- | ---------------------------- | ------------------- | ------------------- | ------------------- |
| `prehme_level`                                                    | 2                            | 2                            | 2                            | 2                            | 2                            | 2                            | 2                   | 2                   | 2                   |
| HME level 0 area, min / max                                       | 32 / 192 (240 / 480 from 4K) | 32 / 192 (240 / 480 from 4K) | 32 / 192 (240 / 480 from 4K) | 32 / 192 (240 / 480 from 4K) | 32 / 192 (240 / 480 from 4K) | 32 / 192 (240 / 480 from 4K) | 32 / 192            | 32 / 192            | 32 / 192            |
| HME level 2                                                       | On                           | On                           | On                           | Screen content only          | Screen content only          | Screen content only          | Screen content only | Screen content only | Screen content only |
| HME level 1 and 2 areas                                           | 16x16                        | 16x16                        | 16x16                        | 8x3                          | 8x3                          | 8x3                          | 8x3                 | 8x3                 | 8x3                 |
| ME area, min / max                                                | 96 / 256                     | 84 / 224                     | 84 / 224                     | 84 / 224                     | 84 / 224                     | 24 / 88                      | 24 / 88             | 24 / 88             | 24 / 88             |
| ME search region adjustment level (`distance_based_hme_resizing`) | 1 (0)                        | 1 (0)                        | 3 (1)                        | 3 (1)                        | 3 (1)                        | 3 (1)                        | 3 (1)               | 3 (1)               | 3 (1)               |
| `mv_based_sa_adj` level                                           | 2                            | 2                            | 2                            | 2                            | 2                            | 2                            | 2                   | 2                   | 2                   |
| HME/ME reference pruning level, base / other layers               | 0 / 0                        | 0 / 4                        | 0 / 4                        | 0 / 4                        | 0 / 4                        | 0 / 4                        | 0 / 4               | 1 / 7               | 1 / 7               |
| `prune_me_candidates_th`, base / other layers                     | 0                            | 0                            | 0                            | 0                            | 0                            | 0                            | 0                   | 0 / 65              | 65                  |
| `me_early_exit_th`                                                | 0                            | 0                            | 0                            | 0                            | 0                            | 0                            | 0                   | 0                   | 64x64x8             |

A single number is a square area (width = height). HME level 1 is on at every
preset; HME level 2 runs on screen content (class 1) pictures at M0 to M5, and
on every picture at MRVS to MR. Presets above M5 are mapped to M5. Low delay is
experimental; the rtc path has its own areas.

### HME Level 0 Search Area Adjustment

The HME-level-0 search region can also be adjusted. HME adjustment is done
based on the distance of the reference frames and the results of previously
processed reference frames. Reducing the search area based on distance from the
current frame is controlled by ```distance_based_hme_resizing``` (a field of
the ME search region adjustment controls; 0 at MRVS and MRS, 1 at MR to M5). When
it is set, the HME-level-0 search area is also divided by a factor that grows
with the reference index.

Search region adjustment is also done based on the HME search centre chosen by
the first reference frame (list 0, index 0). Subsequent frames can see whether
the motion on the first reference frame was mainly vertical, mainly horizontal,
or still. If the motion is vertical (horizontal), the horizontal (vertical)
search area will be reduced. If the motion is still (i.e. low motion) then both
dimensions are reduced. The thresholds for characterising motion as vertical,
horizontal, or still are set by ```reduce_hme_l0_sr_th_min``` and
```reduce_hme_l0_sr_th_max```. Both are currently set to 0 in
```svt_aom_sig_deriv_me()```, so this direction-based reduction is not
active.

### ME Search Area Adjustment

The ME search region can be adjusted based on the HME results. Specifically, if
the HME distortions are low, the block is expected to have low motion, so the
ME search region is reduced. Similarly, if the HME output search centre is
close to (0,0) the ME search region can be reduced.

```
IF (HME_search_centre_x <= MV_TH &&
     HME_search_centre_y <= MV_TH &&
     HME_SAD < stationary_sad_th)
    Divide ME search width and height by stationary_divisor
ELSE IF (HME_SAD < general_sad_th)
    Divide ME search width and height by general_divisor
```

Where the variables in the pseudo-code above correspond to the following
signals in the code (set in ```svt_aom_set_me_sr_adjustment_ctrls()```):

| **Signal in code**                   | **Name in pseudo-code** | **Description**                                                            |
| ------------------------------------ | ----------------------- | -------------------------------------------------------------------------- |
| reduce_me_sr_based_on_mv_length_th   | MV_TH                   | Reduce the ME search region if HME MVs and HME sad are small               |
| stationary_hme_sad_abs_th            | stationary_sad_th       | Reduce the ME search region if HME MVs and HME sad are small               |
| stationary_me_sr_divisor             | stationary_divisor      | Reduction factor for the ME search region if HME MVs and HME sad are small |
| reduce_me_sr_based_on_hme_sad_abs_th | general_sad_th          | Reduce the ME search region if HME sad is small                            |
| me_sr_divisor_for_low_hme_sad        | general_divisor         | Reduction factor for the ME search region if HME sad is small              |


### HME/ME-based reference pruning

Reference frames can be pruned at early stages of open-loop ME to save the cost
of searching them at subsequent, more expensive stages and MD. Pruning is
performed on a per-SB basis after HME (before ME) and after ME (so that
candidates will not be passed to MD). Pruning decisions are based on the
relative SAD of each reference frame (relative to the best SAD), as follows:

$`\frac{`Curr\_frame\_SAD - Best\_frame\_SAD`}{Best\_frame\_SAD}>TH`$

Reference pruning controls are set in ```svt_aom_set_me_hme_ref_prune_ctrls()```,
with the following controls. The first two references in the list are never
pruned. The pruning level is 0 at MRS. At MR to M3 it is 0 for base-layer
pictures and 4 for the other pictures. At M4 and M5 it is 1 for base-layer
pictures and 7 for the other pictures. Level 1 prunes on an HME SAD
deviation above 80%. Level 4 uses an HME SAD deviation of 15% and an ME SAD
deviation of 60%. Level 7 uses 5% and 40%, and adds the zero-MV rule
(`zz_sad_th` = 40x64x64, `zz_sad_pct` = 5) and the pre-HME rule
(`phme_sad_th` = 20x64x64, `phme_sad_pct` = 5).

| **Signal**                              | **Description**                                                                                                                                |
| --------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------- |
| enable_me_hme_ref_pruning               | Enables HME/ME-based reference pruning                                                                                                         |
| prune_ref_if_hme_sad_dev_bigger_than_th | TH used to prune references based on HME sad deviation                                                                                         |
| prune_ref_if_me_sad_dev_bigger_than_th  | TH used to prune references based on ME sad deviation                                                                                          |
| zz_sad_th, zz_sad_pct                   | Zero-MV SAD based pruning: enabled if the zero-MV SAD is below zz_sad_th; prunes references whose SAD deviation to the best exceeds zz_sad_pct |
| phme_sad_th, phme_sad_pct               | Same as above, based on the pre-HME SAD                                                                                                        |

After ME, `construct_me_candidate_array()` (`motion_estimation.c`) also drops,
per block, the ME candidate of a reference whose SAD is more than
`prune_me_candidates_th` percent above the best SAD of the block (65 at M5 and
on the non-base layers of M4, off otherwise and on screen content pictures). A reference without a result
keeps the sentinel MV `ME_CAND_INVALID_MV`.


### ME Early Exit

If the (0,0) SAD is low, pre-HME and HME can be skipped, and the ME search area
can be reduced. The feature is controlled by ```me_early_exit_th```, which is
the threshold used to determine if the (0,0) SAD is low enough to apply the
optimizations. It is 0 (off) at MRS to M4. At M5 it is 64x64x8 (a mean
(0,0) SAD of 8 per pixel over a 64x64 block). For each reference, the (0,0) SAD of the
64x64 block is compared with the threshold: pre-HME is skipped below the
threshold, HME level 0 below a quarter of it, and the ME search area is
reduced to one position below a sixth of it.

## Code provenance

The open-loop ME (`motion_estimation.c`, `me_process.c`, `me_context.c`,
`me_sad_calculation.c` and the ME settings in `enc_mode_config.c`) comes from
SVT-AV1. SVT-AV2 adapts it to the AV2 reference list (references indexed
`0..num_total_refs-1` in a single ranked list) and to the AV2 picture
structures. It has no libavm counterpart: libavm uses closed-loop motion
search, and ME is not normative. The 8x8 and 16x16 SAD kernel of the ME
search (`svt_ext_all_sad_calculation_8x8_16x16()`) has C, SSE4.1, AVX2,
AVX-512 and Neon versions.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
