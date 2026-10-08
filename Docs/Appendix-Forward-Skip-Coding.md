[Top level](../README.md)

# Forward Skip Coding

## 1. Description of the algorithm

Forward skip coding (FSC) is an AV2 intra coding tool for residuals that are
better coded in the pixel domain than in the transform domain. An intra block
coded with FSC uses the identity transform (IDTX) for luma and codes its
residual with a dedicated FSC coefficient coder instead of the regular one.

FSC has three parts:

- An intra block-level flag, `fsc_mode`. When it is set, the luma transform is
  IDTX: no transform type is signaled and no intra secondary transform (IST) is
  applied.
- The FSC residual coder. Instead of the end of block (EOB), it signals the
  first nonzero scan position, called the beginning of block (BOB). It uses its
  own contexts and never uses trellis coded quantization (TCQ) or parity hiding.
- The FSC coder also codes inter and IntraBC luma blocks that use IDTX whenever
  FSC is enabled in the sequence header.

FSC helps both natural and screen content. The gains are largest on screen
content, where sharp edges and flat regions leave sparse pixel-domain
residuals: about 7% to 14% luma BD-rate at M1 to M5. Natural content also
gains: about 0.5% to 1.5% luma BD-rate on average, and over 2% on some clips
(section 5).

## 2. Implementation of the algorithm

### Mode decision

The FSC search follows the AVM `search_fsc_mode()` search, mapped onto the SVT
mode decision stages: MDS0 (prediction and fast cost), MDS1 (luma-only RD) and
MDS3 (full RD with chroma, transform search and RDOQ/TCQ).

- **Candidate injection.** `inject_fsc_candidates()` adds an FSC copy
  (`fsc_mode = 1`) of each regular intra candidate, including the multiple
  reference line (MRL) candidates. DIP, palette and IntraBC candidates are not
  copied. FSC candidates form their own candidate class, `CAND_CLASS_5`, so
  that they have their own candidate budget and ranking.
- **Deferred search.** MDS0 for the FSC class runs after the regular intra
  MDS1 winner (non-DIP) is known. `fsc_winner_search()` then selects the
  candidates the way AVM does:
  - Intra frames: all first-list luma modes, second-list modes only at the
    regular winner's angle delta, and reference line 0 followed by the winner's
    reference line.
  - Inter frames: reference line 0 only. The search is skipped when the best
    regular intra cost is more than 1.5 times the best cost so far.
- **Model prune.** `fsc_prune_intra_y_mode()` keeps a running list of the 6
  best candidates on the fast cost without the `fsc_mode` flag rate
  (`fsc_model_cost()`), as AVM `prune_intra_y_mode()` does. The list starts
  empty in intra frames and is seeded with the regular intra modes in inter
  frames.
- **RD.** Every candidate surviving the model prune gets MDS1. How many of them
  get MDS3 depends on the FSC level (section 3). The FSC class is exempt from
  the regular NIC pruning.

The `fsc_mode` flag rate is added to the intra luma mode rate in
`intra_y_mode_rate()`.

### Residual coding

The FSC coefficient functions come from AVM and are activated in the vendored
tree (`Source/Lib/Codec/avm_compat/av2/encoder/`):

- `av2_write_coeffs_txb_skip()` writes FSC transform blocks. Both coefficient
  writers in `entropy_coding.c` (`av2_write_intra_coeffs_mb()` and
  `av2_write_coeffs_txb_facade()`) route intra FSC and inter/IntraBC luma IDTX
  blocks to it.
- `warehouse_efficients_txb_skip()` estimates the FSC coefficient rate, called
  from `av2_cost_coeffs_txb()`.
- `av2_optimize_fsc()` and `av2_optimize_fsc_block()` optimize FSC
  coefficients. All trellis call sites in `encodemb.c` and `tx_search.c` route
  FSC blocks to them, so TCQ is never applied to FSC blocks.
- The BOB is derived from the final quantized coefficients in
  `record_block_coeffs()` (`coding_loop.c`), right before
  `av2_update_and_record_txb_context()` records it for entropy coding along
  with the EOB.

`av2_txb_init_levels_signs()` is dispatched through RTCD, with C, SSE4.1,
AVX2 and NEON kernels. The SSE4.1 and AVX2 kernels come from AVM. The NEON
kernel is new. `test/AvmTxbInitLevelsSignsTest.cc` checks the kernels against
the C reference.

### Control tokens/flags

FSC has no command line token. It is on at every preset.

##### Table 1. Control flags for the FSC feature.

| **Flag**                       | **Level (Sequence/Picture/Block)** | **Description**                                                                                                         |
| ---                            | ---                                | ---                                                                                                                     |
| enable_idtx_intra              | Sequence                           | Allows `fsc_mode` (IDTX-only intra luma). Set to 1 when the FSC level is nonzero.                                       |
| enable_fsc                     | Sequence                           | Enables the FSC residual coder. Set to 1 when `enable_idtx_intra` is 1 and `FTR_FSC_RESIDUAL` is set.                  |
| fsc_level                      | Picture                            | FSC search level: 0 is off, 1 to 3 trade search effort for speed (section 3).                                           |
| fsc_mode                       | Block                              | Signaled per intra block. 1: the block uses IDTX for luma and the FSC residual coder.                                   |
| FTR_FSC / FTR_FSC_RESIDUAL     | Build                              | Feature macros in `svt_av2_debug_macros.h`. With both set to 0, the encoder output is the same as without FSC.          |

## 3. Optimization of the algorithm

The FSC level is set per preset by `svt_aom_get_fsc_level_default()`,
`svt_aom_get_fsc_level_allintra()` and `svt_aom_get_fsc_level_rtc()`.
`svt_aom_set_fsc_controls()` turns the level into the signals of Table 2.

##### Table 2. Optimization signals associated with the FSC feature.

| **Signal**     | **Description**                                                                                                                                         |
| ---            | ---                                                                                                                                                     |
| enabled        | 0: no FSC candidates are searched.                                                                                                                      |
| max_mds3_cands | 0: every FSC candidate surviving the model prune gets the full RD (MDS3). N: only the best N FSC candidates by MDS1 (luma) cost get MDS3.               |
| mds1_gate_th   | -1: off. Otherwise FSC goes to MDS3 only if its best MDS1 cost is within `mds1_gate_th` percent of the best regular intra MDS1 cost. AVM likewise keeps the FSC winner only when it beats the regular intra winner. |
| second_list    | 1: search second-list luma modes (in intra frames, at the regular winner's angle delta). 0: first-list modes only.                                      |

##### Table 3. FSC levels and presets.

| **Level** | **enabled** | **max_mds3_cands** | **mds1_gate_th** | **second_list** | **Presets**              |
| ---       | ---         | ---                | ---              | ---             | ---                      |
| 0         | 0           |                    |                  |                 | FSC off (`FTR_FSC` = 0)  |
| 1         | 1           | 0 (all)            | -1 (off)         | 1               | MR, M0                   |
| 2         | 1           | 1                  | -1 (off)         | 1               | M1 to M4                 |
| 3         | 1           | 1                  | 0                | 0               | M5 to M13, rtc           |

Level 1 is the full AVM search. Level 2 keeps the same search but gives the
full RD only to the best FSC candidate, as AVM keeps a single FSC winner from
its luma-only search and searches chroma once. Level 3 also requires FSC to
beat regular intra on luma before the full RD and searches first-list modes
only.

## 4. Signaling

- The sequence header carries `enable_fsc`. When `enable_fsc` is 1, the decoder
  infers `enable_idtx_intra` = 1.
- `fsc_mode` is signaled after the intra luma mode and before the MRL index,
  for intra blocks with width and height between 4 and 32. Its context is the
  number of neighbors coded with FSC in intra-only frames and intra regions,
  and 3 otherwise.
- When `fsc_mode` is 1, no luma transform type or IST is signaled, and the luma
  residual is coded with the FSC coder (BOB in place of the EOB).
- When `enable_fsc` is 1, every inter or IntraBC luma transform block that uses
  IDTX is also coded with the FSC coder.

## 5. Results

### Test conditions

- BD-rate: cubic fit of log rate against PSNR over qindex 110, 140, 170 and
  200, with `--rc 0 --aq-mode 0`. PSNR is measured on the decoded output.
  Negative is better.
- All intra (AI): `--keyint 1`, first 15 frames. Random access (RA): default
  GOP, first 17 frames.
- CPU: total encoder user+sys time over all clips and QPs, with one encode at a
  time.
- Every FSC bitstream was decoded with the AVM reference decoder, and the
  decoded output matched the encoder reconstruction.
- Anchor: master at the same preset (commit d8c7e4b35). After a rebase onto
  master 6ff414b6d, M3 gives -7.35% Y at +5.2% CPU, against -7.43% Y at +4.7%
  before.

### Results per preset

The 23-clip set (Table 6) has 9 screen content and 12 natural clips in AI
(the two 10-bit clips are not run in AI) and 9 screen content and 13 natural
clips in RA. The 8-clip set has 4 screen content and 4 natural clips, so its
averages weigh screen content more heavily.

##### Table 4. FSC vs master at the same preset.

| **Preset** | **FSC level** | **Test**  | **Clips** | **Y**   | **U**   | **V**   | **Screen content Y** | **Natural Y** | **CPU** |
| ---        | ---           | ---       | ---       | ---     | ---     | ---     | ---                  | ---           | ---     |
| M1         | 2             | AI        | 8         | -6.86%  | -5.98%  | -6.59%  | -12.71%              | -1.00%        | +8.9%   |
| M2         | 2             | AI        | 21        | -4.41%  | -3.06%  | -3.35%  | -9.34%               | -0.71%        | +8.0%   |
| M2         | 2             | RA        | 22        | -3.42%  | -6.54%  | -3.89%  | -7.71%               | -0.46%        | +1.7%   |
| M2         | 2             | AI        | 8         | -6.66%  | -5.25%  | -5.72%  | -12.24%              | -1.08%        | +9.7%   |
| M3         | 2             | AI        | 8         | -7.43%  | -5.81%  | -6.63%  | -13.70%              | -1.15%        | +4.7%   |
| M5         | 3             | AI        | 8         | -6.44%  | -4.67%  | -4.68%  | -11.83%              | -1.05%        | -4.5%   |
| M8         | 3             | AI        | 8         | -13.32% | -11.14% | -10.13% | -25.17%              | -1.48%        | +8.2%   |

FSC helps both content types. Screen content gains 7.7% to 13.7% luma BD-rate
at M1 to M5 and 25% at M8. Natural content gains 0.5% to 1.5% on average; on
the 23-clip AI set, the largest natural-content gains are BlueSky (-2.05%),
WestWindEasy (-1.42%) and RedKayak (-1.23%). At M5, the FSC encoder is faster
than master.

Level 1 (MR, M0) was not measured on these sets. On a 5-clip AI set (3
frames) at M2, the full search gave -6.69% Y at +44.3% CPU against master;
level 2 gave up 0.16% Y for 21% less CPU.

### FSC level per preset

Each preset was run on the 8-clip set (AI) with master and FSC levels 2 and 3.
A level step was taken only if it gains more BD-rate per unit of CPU than
moving to the next slower preset.

##### Table 5. FSC levels 2 and 3 at each preset (8-clip set, AI).

| **Preset** | **FSC level** | **Y vs master** | **Screen content Y** | **Natural Y** | **CPU vs master** | **Used in code** |
| ---        | ---           | ---             | ---                  | ---           | ---               | ---              |
| M1         | 2             | -6.86%          | -12.71%              | -1.00%        | +8.9%             | yes              |
| M1         | 3             | -6.68%          | -12.44%              | -0.93%        | +4.9%             |                  |
| M2         | 2             | -6.66%          | -12.24%              | -1.08%        | +9.7%             | yes              |
| M2         | 3             | -6.57%          | -12.16%              | -0.97%        | +9.1%             |                  |
| M5         | 2             | -6.58%          | -12.07%              | -1.09%        | -2.7%             |                  |
| M5         | 3             | -6.44%          | -11.83%              | -1.05%        | -4.5%             | yes              |
| M8         | 2             | -13.86%         | -26.15%              | -1.57%        | +14.8%            |                  |
| M8         | 3             | -13.32%         | -25.17%              | -1.48%        | +8.2%             | yes              |

### Test clips

##### Table 6. Test clips (SVT-AV2 guardrail set).

| **Clip**                                  | **Class** | **Content** | **Resolution** | **8-clip set** | **23-clip AI** | **23-clip RA** |
| ---                                       | ---       | ---         | ---            | ---            | ---            | ---            |
| ControlledBurn_1280x720p30_420            | A3 720p   | Natural     | 1280x720       | yes            | yes            | yes            |
| DrivingPOV_1280x720p_5994_10bit_420       | A3 720p   | Natural     | 1280x720       |                | no (10-bit)    | yes            |
| Johnny_1280x720_60                        | A3 720p   | Natural     | 1280x720       | yes            | yes            | yes            |
| KristenAndSara_1280x720_60                | A3 720p   | Natural     | 1280x720       |                | yes            | no (see note)  |
| RollerCoaster_1280x720p_5994_10bit_420    | A3 720p   | Natural     | 1280x720       |                | no (10-bit)    | yes            |
| Vidyo3_1280x720p_60fps                    | A3 720p   | Natural     | 1280x720       |                | yes            | yes            |
| Vidyo4_1280x720p_60fps                    | A3 720p   | Natural     | 1280x720       |                | yes            | yes            |
| WestWindEasy_1280x720p30_420              | A3 720p   | Natural     | 1280x720       |                | yes            | yes            |
| BlueSky_360p25_v2                         | A4 360p   | Natural     | 640x360        | yes            | yes            | yes            |
| RedKayak_360_2997                         | A4 360p   | Natural     | 640x360        | yes            | yes            | yes            |
| SnowMountain_640x360_2997                 | A4 360p   | Natural     | 640x360        |                | yes            | yes            |
| SpeedBag_640x360_2997                     | A4 360p   | Natural     | 640x360        |                | yes            | yes            |
| Stockholm_640x360_5994                    | A4 360p   | Natural     | 640x360        |                | yes            | yes            |
| TouchdownPass_640x360_2997                | A4 360p   | Natural     | 640x360        |                | yes            | yes            |
| Debugging_1920x1080_30fps_8bit_420        | B2 SCC    | Screen      | 1920x1080      |                | yes            | yes            |
| MissionControlClip3_1920x1080_60_420      | B2 SCC    | Screen      | 1920x1080      | yes            | yes            | yes            |
| MobileDeviceScreenSharing                 | B2 SCC    | Screen      | 1078x2220      |                | yes            | yes            |
| SceneComposition_1                        | B2 SCC    | Screen      | 1920x1080      | yes            | yes            | yes            |
| SceneComposition_2                        | B2 SCC    | Screen      | 1920x1080      |                | yes            | yes            |
| Slides1_1920x1080_30fps_8bit_420          | B2 SCC    | Screen      | 1920x1080      | yes            | yes            | yes            |
| Slides2r_1920x1080_30fps_8bit_420         | B2 SCC    | Screen      | 1920x1080      |                | yes            | yes            |
| Spreadsheet_1920x1080_30fps_8bit_420_130f | B2 SCC    | Screen      | 1920x1080      |                | yes            | yes            |
| Wikipedia_1920x1080p30                    | B2 SCC    | Screen      | 1920x1080      | yes            | yes            | yes            |

The two 10-bit clips were not run in AI because the master encoder fails on
10-bit all intra at M2. KristenAndSara is excluded from the RA average because
one of its master encodes crashed.

## Notes

The feature settings that are described in this document were compiled at
v0.1.0 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
