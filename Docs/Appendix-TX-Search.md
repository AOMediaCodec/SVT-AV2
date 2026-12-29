[Top level](../README.md)

# Transform Partitioning and Transform Type Search

## 1. Description of the algorithm

### Transform size and transform partitioning

The frame-level `tx_mode_select` ([read_tx_mode()](https://av2.aomedia.org/v1.0.0/index.html#tx_mode_syntax))
selects `TX_MODE_SELECT` (the transform partition is coded per block) or
`TX_MODE_LARGEST` (every block uses its largest transform size,
`Max_Tx_Size_Rect`). Transform sizes go from 4x4 to 64x64 and include the 2:1,
4:1 and 8:1 rectangular shapes.

With `TX_MODE_SELECT`, a block of at most 64x64 codes one transform partition
per maximum transform unit ([read_tx_size()](https://av2.aomedia.org/v1.0.0/index.html#tx_size_syntax),
[read_block_tx_size()](https://av2.aomedia.org/v1.0.0/index.html#block_tx_size_syntax),
[read_tx_partition()](https://av2.aomedia.org/v1.0.0/index.html#read_tx_partition_syntax)).
The partition is one level deep (the sub-blocks are not partitioned again).
Blocks wider or taller than 64 are coded with 64x64 transform units and no
partition.

##### Table 1. AV2 transform partition types.

| **Type**                 | **Transform blocks**                                                                      |
| ------------------------ | ----------------------------------------------------------------------------------------- |
| TX_PARTITION_NONE        | One transform block.                                                                      |
| TX_PARTITION_SPLIT       | Four quadrants.                                                                           |
| TX_PARTITION_HORZ/VERT   | Two halves.                                                                               |
| TX_PARTITION_HORZ4/VERT4 | Four strips of a quarter height (width).                                                  |
| TX_PARTITION_HORZ5       | Two blocks in the top quarter, one block over the middle half, two in the bottom quarter. |
| TX_PARTITION_VERT5       | Transposed HORZ5.                                                                         |

The partition is coded with `tx_do_partition`, then `tx_partition_type` when
both a horizontal and a vertical split are possible, or `tx_2or3_partition_type`
when only one direction is possible. With `reduced_tx_part_set` = 1 only NONE,
SPLIT, HORZ and VERT can be coded (`tx_2or3_partition_type` is not read and a
reduced CDF is used for `tx_partition_type`).

### Primary transforms

AV2 inverse transforms are separable matrix transforms
([1D transforms](https://av2.aomedia.org/v1.0.0/index.html#1d_transforms),
[2D inverse transform](https://av2.aomedia.org/v1.0.0/index.html#twod_matrix_transform_process)).
The 1D types are DCT, IDT (identity), ADST and FDST (flipped ADST); ADST and FDST
exist for lengths 4, 8 and 16. The 16 2D transform types keep the AV1 names
(`DCT_DCT` ... `H_FLIPADST`); the `FLIPADST` positions use FDST.

**DDT.** When `enable_inter_ddt` is 1, inter blocks (not IntraBC) replace the
ADST and FDST kernels of length 8 and 16 with the data-dependent transform
kernels DDTX and FDDT (`get_transform_1d_type()`). DDT is implicit: there is no
block-level syntax ([ddt](https://av2.aomedia.org/v1.0.0/index.html#ddt)).

**Transform sets.** `get_tx_set()` ([get transform set function](https://av2.aomedia.org/v1.0.0/index.html#get_transform_set_function))
selects the allowed types:

- Square 64x64 and 32x64/64x32 transforms, and intra 32x32: DCT_DCT only.
- 64xN, Nx64, 32xN and Nx32 rectangles: long-side sets (DCT or alternative on
  the long side, signaled with `is_long_side_dct` for the 32 sets).
- Inter 32x32: DCT_DCT and IDTX. Inter 16x16: 12 types. Other inter sizes: 16
  types.
- Intra, other sizes: a set whose types depend on the intra mode and the size
  class (`Md_Idx_To_Type[size][mode][intra_tx_type]`).

For intra luma blocks, `eob` = 1 implies DCT_DCT and `fsc_mode` = 1 implies IDTX
([transform_type()](https://av2.aomedia.org/v1.0.0/index.html#transform_type_syntax),
see [Appendix-Forward-Skip-Coding.md](Appendix-Forward-Skip-Coding.md)).

**Chroma.** The chroma transform type is not coded
([compute_tx_type()](https://av2.aomedia.org/v1.0.0/index.html#compute_transform_type_function)):
it is DCT_DCT when `enable_chroma_dctonly` is 1; otherwise inter chroma uses the
co-located luma type if it is in the chroma set, and intra chroma uses
`Mode_To_Txfm[UVMode]`.

### Intra/inter secondary transform (IST)

IST is a non-separable transform applied to the low-frequency primary
coefficients of luma DCT_DCT or ADST_ADST blocks
([secondary transform process](https://av2.aomedia.org/v1.0.0/index.html#secondary_transform_process),
[ist](https://av2.aomedia.org/v1.0.0/index.html#ist)). `sec_tx_type` (0 = off,
1 to 3 = kernel) is coded when:

- intra: `enable_intra_ist`, `eob` != 1, the luma mode is not PAETH, and `eob`
  is below a size-dependent limit; `most_probable_stx_set` then selects the
  kernel set;
- inter: `enable_inter_ist`, `eob` > 3, DCT_DCT, and width and height of at
  least 16.

### Cross-component transform (CCTX)

CCTX rotates the U and V transform coefficients jointly by one of six angles
(±30, ±45, ±60 degrees) ([cctx](https://av2.aomedia.org/v1.0.0/index.html#cctx)).
`cctx_type` is coded with the U block when the block is inter or the U `eob` is
not 1, and `is_cctx_allowed()` holds (`enable_cctx`, not lossless, not a luma
tree). For 4:2:2 and 4:4:4, a chroma block can have more than four
transform blocks; CCTX is not signaled for the transform blocks past the
fourth (`mode_decision.c`).

## 2. Implementation of the algorithm

### Where the search runs

The transform search runs inside mode decision, in `av2_full_loop_core()`
(`tx_loop.c`), which calls the libavm coding functions in
`Source/Lib/Codec/avm_compat/av2/encoder/`: `av2_encode_sb()` for inter blocks and
`av2_encode_intra_block_plane()` for intra blocks (`encodemb.c`). Each MD stage
enables a different part of the search ([Appendix-Mode-Decision.md](Appendix-Mode-Decision.md)):

##### Table 2. Transform search per MD stage (PD_PASS_1).

| **Stage** | **TX type search**   | **Inter TX partition**                | **Intra TX partition** | **Chroma / CCTX** |
| --------- | -------------------- | ------------------------------------- | ---------------------- | ----------------- |
| MDS1      | DCT_DCT only, no IST | NONE                                  | NONE                   | No                |
| MDS2      | DCT_DCT only, no IST | Rough search (fast settings, Table 5) | NONE                   | No                |
| MDS3      | Full search with IST | Full search (optionally reusing MDS2) | Full search            | Yes               |

In PD_PASS_0 the TX type, TX partition and CCTX searches are off.

### TX type search

`search_tx_type()` (`avm_compat/av2/encoder/tx_search.c`) finds the best type for
one transform block:

1. `get_tx_mask()` builds the allowed primary types from the transform set
   (`av2_get_ext_tx_set_type()`) and, for intra, the mode-dependent mask
   (`av2_md_trfm_used_flag`). IDTX is removed for intra blocks unless
   `fsc_mode` is 1. When the MD stage does not search the type
   (`svt_force_dct_luma`), only DCT_DCT is allowed.
2. For each allowed primary type (in libavm order, with
   `prune_rectangular_tx_type()` for 32-point rectangles),
   `evaluate_tx_candidate()` runs the forward transform (`av2_xform()`),
   quantization (`av2_quant()`), RDOQ or TCQ (`av2_optimize_b()`, see
   [Appendix-Quantization.md](Appendix-Quantization.md)), the coefficient rate
   (`av2_cost_coeffs_txb()`) and the distortion, and keeps the lowest RD cost.
3. For DCT_DCT and ADST_ADST luma, the IST candidates are evaluated after the
   primary trial: up to 4 kernel sets with 3 kernels each for intra (sets mapped
   from the intra mode by `get_ist_set_id()`), one set for inter DCT_DCT blocks
   of at least 16x16.
4. EOB-based prunes (`prune_tx_search_by_eob()`): for intra luma, `eob` = 1
   stops non-DCT and IST candidates; with `prune_ist_stx_zero_eob`, `eob` = 0
   stops IST candidates; for inter, IST is skipped when `eob` <= 3.
   **SATD early exit.** With `satd_early_exit_th_intra` /
   `satd_early_exit_th_inter` not 0, `evaluate_tx_candidate()` computes the
   SATD of the forward transform coefficients of each primary type
   (`svt_aom_satd()`) before quantization. A type whose SATD is more than that
   percentage above the best SATD of the transform block so far is not
   quantized or costed. The exit applies to luma blocks whose type is searched
   (no forced type), not to DC-only, FSC, lossless or cache-hit blocks. With
   `satd_early_exit_keep_idtx_1d` (screen content pictures at MRS to M0),
   IDTX, V_DCT and H_DCT of inter blocks are always evaluated.
   **Exit before the trellis.** With `pre_trellis_exit_th_best` not 0, a luma
   type is dropped before RDOQ or TCQ when its transform-domain cost, with the
   coefficients before the trellis, stays above the best cost so far even if the
   trellis saves that percentage of it. The rate is counted only up to the value
   that decides (`svt_coeff_rate_limit`). `pre_trellis_exit_th_empty` is the same
   against the cost of an empty block; when no type is coded yet, the block is
   then coded empty. Not for FSC blocks.
5. **Result cache.** Below `use_tx_result_cache_qidx_th`, the winner is stored in
   a per-thread hash table (`tx_cache.c`) keyed on the residual, the contexts and
   the search state. On a hit only the cached winner and DCT_DCT are evaluated.
   The cache is reset at each superblock (`av2_tx_cache_new_scope()`) so the
   output does not depend on threading.
6. **Inter axis search** (`inter_axis_search`, off at every TX type search
   level, Table 4). For inter luma blocks that use
   the 16-type set (`EXT_TX_SET_ALL16`) or the 12-type set
   (`EXT_TX_SET_DTT9_IDTX_1DDCT`), and are not FSC, lossless or a cache hit,
   the search runs in two passes:
    - `move_axis_search_pass1_types_to_front()` moves the types with DCT on
      either axis to the front of the search order (level 2: only the types
      with a horizontal DCT). These types are evaluated first, and the best RD
      cost of each type (primary or IST trial) is recorded.
    - Before the first remaining type, `build_axis_search_pass2_mask()` ranks
      the 1D kernels: each vertical kernel by the cost of the type that pairs it
      with a horizontal DCT, and each horizontal kernel by the cost of the type
      that pairs it with a vertical DCT. At level 1 the allowed mask keeps only
      the types built from the two best vertical and the two best horizontal
      kernels, plus ADST_ADST. At level 2 it keeps the types that use the best
      vertical kernel. The remaining types outside this mask are not
      evaluated.

DDT needs no search: `replace_adst_by_ddt()` selects the DDT kernels for inter
blocks in the forward and inverse transforms.

### TX partition search

- **Inter.** `av2_pick_recursive_tx_size_type_yrd()` calls
  `select_tx_partition_type()` for each maximum transform unit. Each allowed
  partition type (`use_tx_partition()`; NONE/SPLIT/HORZ/VERT only with
  `reduced_tx_part_set`) is coded with `search_tx_type()` on each sub-block and
  costed with the partition rate. `svt_av2_model_based_tx_search_prune()` and
  the TXS controls (Table 5) prune the search. With `aspect_ratio_th` (TXS
  levels 2 to 8: 4), blocks whose long side is at least 4 times the short side
  get no inter TX partition search, except in screen content pictures
  (`sc_class1`) (`product_coding_loop.c`).
- **Intra.** `svt_av2_pick_intra_tx_partition()` calls
  `choose_tx_size_type_from_rd()`, which predicts and codes each transform
  block in order, since intra prediction uses the reconstruction of the
  previous transform blocks. It runs when `intra_txs_allowed()` (TX_MODE_SELECT,
  no palette) and the block is at most 64x64.
- **Reuse.** With `tx_part_reuse_level`, MDS3 reuses the partition MDS2 chose
  for an inter candidate: level 1 re-costs it and searches only the multiway
  types, level 2 encodes with it.

`av2_tx_partition_rate()` (`tx_loop.c`) adds the partition rate to the luma
rate of the candidate.

### Chroma and CCTX

Chroma is coded in MDS3 only. Its transform type is derived as in the spec.
When `cctx_ctrls.enabled` and `is_cctx_allowed()`, `search_cctx_type()`
(`tx_search.c`) tests the six CCTX angles after the CCTX_NONE coding of U and V,
skipping angles from the EOBs, and keeps the best. Inter blocks run it through
`av2_txfm_uvrd()` (`av2_full_loop_core()`), intra blocks through
`av2_encode_intra_block_joint_uv()` (`av2_encode_intra_planes()` in
`tx_loop.c`).

### Control tokens/flags

There is no command line token for the TX search. `--max-tx-size` only
changes `depth_removal_ctrls`, which the partition search does not read, so
values other than 64 are rejected as not supported yet (tune IQ still sets 32
internally, without effect).

##### Table 3. Control flags.

| **Flag**                     | **Level (Sequence/Picture/Block)** | **Description**                                                                                |
| ---------------------------- | ---------------------------------- | ---------------------------------------------------------------------------------------------- |
| enable_ist, enable_inter_ist | Sequence                           | 1 when `USE_FIXED_PTX_STX` is 1 (current value), else 0.                                       |
| enable_inter_ddt             | Sequence                           | 1 (always, except single picture header).                                                      |
| enable_cctx                  | Sequence                           | 1 when the CCTX level is not 0 and the input is not monochrome.                                |
| enable_chroma_dctonly        | Sequence                           | 0: chroma uses the derived transform type.                                                     |
| reduced_tx_part_set          | Sequence                           | 1 when the sequence TXS level is 0.                                                            |
| tx_mode                      | Picture                            | `TX_MODE_SELECT` when `txs_level` is not 0, else `TX_MODE_LARGEST`.                            |
| reduced_tx_set               | Picture                            | 0.                                                                                             |
| txt_level                    | Picture                            | TX type search level (`svt_aom_set_txt_controls()`).                                           |
| txs_level                    | Picture                            | TX partition search level (`set_txs_controls()`).                                              |
| cctx_level                   | Picture                            | CCTX search level (`svt_aom_set_cctx_controls()`).                                             |
| USE_FIXED_PTX_STX            | Build                              | `svt_av2_debug_macros.h`, currently 1: enables IST in the sequence header and the forward IST. |

`svt_av2_debug_macros.h` also defines `USE_SET_IDX`, `USE_KERNEL_IDX`,
`FTR_PRIMARY_TX_*`, `AV2_PRIMARY_TX_ENABLE_MASK` and `FTR_FORCE_PRIMARY_TX`;
no code reads them.

## 3. Optimization of the algorithm

Only presets MRVS (-3), MRS (-2), MR (-1) and M0 to M5 are supported; higher
presets are mapped to M5. The values below are for the default random access path (low
delay without `--rtc` uses the same functions). All intra (experimental) maps
MRVS, MRS and MR to M0 and uses `svt_aom_get_txs_level_allintra()` (TXS level 5
at M0 and M1, 8 at M2, 0 at M3 to M5; level 0 when the sequence q-index is 120 or
lower and at least level 7 when it is 135 or lower, also for screen content),
TX type search level 1 at M0 and 5 above, and CCTX level 1 at M0 to M3 and 0
at M4 and M5 (`svt_aom_get_cctx_level_allintra()`).

##### Table 4. TX type search levels (`svt_aom_set_txt_controls()`).

| **Signal**                            | **1** | **2**   | **3**  | **4** | **5** | **7** | **Description**                                                                            |
| ------------------------------------- | ----- | ------- | ------ | ----- | ----- | ----- | ------------------------------------------------------------------------------------------ |
| enabled                               | 1     | 1       | 1      | 1     | 1     | 1     | TX type search in MDS3.                                                                    |
| prune_ist_stx_zero_eob                | 0     | 0       | 1      | 1     | 1     | 1     | Skip IST candidates of intra luma once the primary coding has `eob` = 0.                   |
| skip_tx_search_prev_no_coeff          | 0     | 0       | 1      | 1     | 1     | 1     | Skip the MDS3 type search when the MDS1 luma coding had no coefficients.                   |
| prune_tx_rd_eval_sec_tx_sse           | 0     | 0       | 1      | 1     | 1     | 1     | Skip an IST candidate when the energy it leaves uncoded already exceeds the best cost.     |
| skip_pixel_dist_calc_using_tx_dist    | 1     | 1       | 1      | 1     | 1     | 1     | Skip the pixel-domain distortion when the transform-domain estimate exceeds the best cost. |
| use_tx_result_cache_qidx_th           | 210   | 210     | 210    | 210   | 210   | 210   | Transform result cache below this q-index (8-bit scale, +48 at 10-bit).                    |
| intra_idtx_off                        | 1     | 1       | 1      | 1     | 1     | 1     | Remove IDTX from the intra mask (IDTX is only reachable through FSC).                      |
| satd_early_exit_th_intra / _inter (%) | 0 / 0 | 0 / 0   | 5 / 3  | 5 / 3 | 5 / 2 | 4 / 1 | SATD early exit (step 4 above); 0 is off, lower values exit earlier.                       |
| inter_axis_search                     | 0     | 0       | 0      | 0     | 0     | 0     | Inter luma axis search (step 6 above), off at every level.                                 |
| pre_trellis_exit_th_best / _empty (%) | 0 / 0 | 25 / 40 | 25 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | Exit before the trellis (step 4 above); 0 is off, lower values exit earlier.               |
| skip_tx_search                        | 0     | 0       | 0      | 0     | 0     | 0     | Level 8 only, not used by the supported presets.                                           |

Level 6 is level 7 with an intra SATD threshold of 5 and level 8 adds
`skip_tx_search`; no supported preset uses them.

##### Table 5. TX partition search levels (`set_txs_controls()`).

| **Signal**                                      | **1**      | **2**      | **3**      | **4**      | **5**      | **6**      | **7**      | **8**      | **9** | **10**     |
| ----------------------------------------------- | ---------- | ---------- | ---------- | ---------- | ---------- | ---------- | ---------- | ---------- | ----- | ---------- |
| Intra TX partition search                       | All frames | All frames | All frames | All frames | Base layer | Base layer | Base layer | Base layer | Off   | Base layer |
| intra_restrict_tx_partition_type_search         | 0          | 0          | 0          | 0          | 0          | 0          | 0          | 0          | 0     | 3          |
| intra_prune_tx_part_rd_eval                     | 0          | 0          | 0          | 0          | 4          | 2          | 1          | 1          | 0     | 1          |
| restrict_tx_partition_type_search               | 0          | 0          | 0          | 0          | 0          | 0          | 1          | 2          | 2     | 3          |
| txb_split_cap                                   | 0          | 0          | 0          | 0          | 0          | 0          | 0          | 0          | 1     | 0          |
| prune_inter_tx_part_rd_eval                     | 0          | 0          | 0          | 0          | 0          | 1          | 1          | 1          | 1     | 1          |
| prune_tx_part_stationarity                      | 0          | 0          | 0          | 0          | 0          | 2          | 2          | 2          | 2     | 2          |
| adaptive_tx_partition_type_search_idx           | 0          | 0          | 5          | 5          | 5          | 5          | 5          | 5          | 5     | 5          |
| aspect_ratio_th                                 | 0          | 0          | 4          | 4          | 4          | 4          | 4          | 4          | 4     | 4          |
| disable_multiway_tx_part_in_rough_mode          | 0          | 0          | 1          | 1          | 1          | 1          | 1          | 1          | 1     | 1          |
| tx_part_reuse_level                             | 0          | 0          | 0          | 0          | 0          | 1          | 1          | 1          | 2     | 1          |
| early_mds_inter_level                           | -1         | -1         | 3          | 3          | 3          | 3          | 3          | 3          | 3     | 3          |
| mds3_inter_first                                | 0          | 1          | 1          | 0          | 0          | 0          | 0          | 0          | 0     | 0          |
| mds3_drop_on_luma_cost                          | 0          | 1          | 1          | 0          | 0          | 0          | 0          | 0          | 0     | 0          |
| limit_intra_tx_part, limit_inter_tx_part        | 0          | 1          | 1          | 0          | 0          | 0          | 0          | 0          | 0     | 0          |
| intra_tx_part_exit_th / fsc_tx_part_exit_th (%) | 0 / 0      | 20 / 12    | 20 / 12    | 0 / 0      | 0 / 0      | 0 / 0      | 0 / 0      | 0 / 0      | 0 / 0 | 0 / 0      |

- `restrict_tx_partition_type_search`: skip the 4-way and 5-way types unless the
  matching HORZ/VERT type is the best so far. Level 3 (TXS level 10, inter and
  intra) tests only NONE and SPLIT: a square transform partition search.
- `txb_split_cap`: skip the other types when NONE has no coefficients.
- `aspect_ratio_th`: no inter TX partition search for blocks whose long side is
  at least that many times the short side, except in screen content pictures.
- `prune_*_tx_part_rd_eval`: search the other types only if the NONE cost is
  among the N best NONE costs of the MD stage.
- `prune_tx_part_stationarity`: skip types that split the residual along a
  direction where it is flat.
- `adaptive_tx_partition_type_search_idx`: stop when the NONE cost is above the
  best cost of the MD stage.
- `early_mds_inter_level` 3 applies to MDS2 only: it uses
  `restrict_tx_partition_type_search` of at least 2,
  `adaptive_tx_partition_type_search_idx` of at least 5,
  `prune_inter_tx_part_rd_eval` 1 and stationarity 2 (or the stricter level
  values), and turns `txb_split_cap` off. `early_mds_intra_level` is also set
  to 3 but has no effect, since MDS2 never runs the intra search.
- The inter RD prune is turned off when screen content tools are on.
- Cost limits (levels 2 and 3, MRVS and MRS): the cost of the best mode of MDS3 so
  far stops the search of a candidate that can no longer win. With
  `mds3_inter_first`, the inter candidates are searched first, by increasing cost
  (`construct_best_sorted_arrays_md_stage_3()`). With `mds3_drop_on_luma_cost`, a
  candidate whose luma alone costs more than the best mode is dropped before its
  final luma pass, or before its chroma (`luma_exceeds_best()`). With
  `limit_intra_tx_part`, an intra TX partition stops once it costs more than the
  best partition so far or than the best mode; with `limit_inter_tx_part`, an
  inter one stops at the first TX block that puts it above its limit. With
  `intra_tx_part_exit_th` (inter frames) and `fsc_tx_part_exit_th` (FSC pass), the
  other partitions are not searched when the NONE cost stays above the best mode
  even if a partition saves that percentage of it.
- Level 1 is level 2 without the cost limits. Only lossless pictures use it
  (`mimic_only_tx_4x4`).

##### Table 6. Levels per preset.

| **Level**       | **MRVS** | **MRS** | **MR** | **M0**                     | **M1**                     | **M2**                   | **M3**                           | **M4**                           | **M5**                           |
| --------------- | -------- | ------- | ------ | -------------------------- | -------------------------- | ------------------------ | -------------------------------- | -------------------------------- | -------------------------------- |
| txt_level       | 2        | 2       | 3      | 4                          | 4                          | 4                        | 5                                | 5                                | 7                                |
| txs_level       | 2        | 3       | 4      | 5 (6 on the highest layer) | 5 (base), 6 (other layers) | 0 (8 for screen content) | 0 (8 for screen content)         | 0 (8 for screen content)         | 0 (10 for screen content)        |
| cctx_level      | 1        | 1       | 1      | 1                          | 1                          | 1                        | 1 (base layer), 0 (other layers) | 1 (base layer), 0 (other layers) | 1 (base layer), 0 (other layers) |
| IST in sequence | On       | On      | On     | On                         | On                         | On                       | On                               | On                               | On                               |

At M2 to M5 `txs_level` is 0 for every frame of natural content: there is no TX
partition search, `tx_mode` is `TX_MODE_LARGEST` (every block uses its largest
transform size), and `reduced_tx_part_set` is 1 in the sequence header. At M2
to M5, screen content pictures (`sc_class1` = 1) search TX partitions with
`TX_MODE_SELECT`: TXS level 8 at M2 to M4, and at M5 TXS level 10, a square
(NONE or SPLIT) TX partition search; the sequence TXS level, derived without
the screen content class, stays 0, so `reduced_tx_part_set` is still 1. TXS
level 9 is not used by the supported presets; level 7 is only reached through
the QP banding below.

QP banding in `svt_aom_get_txs_level_default()` (not at MRVS to MR, and not
for screen content pictures, `sc_class1` = 1): at M0 and M1, frames with base
q-index of 113 or lower use at least level 7, and frames with base q-index of
135 or lower use at least level 6. At M2 to M5, `txs_level` is 0 when the
sequence q-index is 120 or lower, as it already is for natural content. The
thresholds are on the 8-bit scale (+48 at 10-bit). 8-bit encodes run the
transform and quantization path at 8 bits (the 8-bit views `buf_2d::buf8`,
used when `MACROBLOCKD::bd` is 8); 10-bit encodes run it at 10 bits.

## 4. Signaling

| **Syntax element**                                                   | **Where**            | **Value / writer**                                                                    |
| -------------------------------------------------------------------- | -------------------- | ------------------------------------------------------------------------------------- |
| enable_intra_ist, enable_inter_ist                                   | Sequence header      | 1, 1 (`write_sequence_transform_quant_entropy_group_tool_flags()`, `avm_bitstream.c`) |
| enable_chroma_dctonly                                                | Sequence header      | 0                                                                                     |
| enable_inter_ddt                                                     | Sequence header      | 1                                                                                     |
| reduced_tx_part_set                                                  | Sequence header      | 1 when the sequence TXS level is 0 (M2 to M5), else 0                                 |
| enable_cctx                                                          | Sequence header      | 1 (random access: MRS to M5; all intra: M0 to M3)                                     |
| tx_mode_select                                                       | Frame header         | 1 when `txs_level` is not 0 (0 at M2 to M5, except screen content pictures)           |
| reduced_tx_set                                                       | Frame header         | 0                                                                                     |
| tx_do_partition, tx_partition_type, tx_2or3_partition_type           | Block                | `write_tx_partition()` (`entropy_coding.c`)                                           |
| is_long_side_dct, inter_tx_type, inter_tx_type_offset, intra_tx_type | Luma transform block | `av2_write_tx_type()` (`avm_bitstream.c`)                                             |
| sec_tx_type, most_probable_stx_set                                   | Luma transform block | `av2_write_sec_tx_type()` (`entropy_coding.c`)                                        |
| cctx_type                                                            | U transform block    | `av2_write_cctx_type()` (`avm_bitstream.c`)                                           |

The per-transform-block elements are written from `av2_write_sig_txtype()`
(`avm_compat/av2/encoder/encodetxb.c`).

## 5. Code provenance

| **SVT-AV2 code**                                                                                                                                                                                         | **Origin**                                                                                                                                                                  |
| -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/encoder/tx_search.c` (`search_tx_type()`, `get_tx_mask()`, `select_tx_partition_type()`, `choose_tx_size_type_from_rd()`, `search_cctx_type()`, `av2_pick_recursive_tx_size_type_yrd()`) | libavm `av2/encoder/tx_search.c`; speed features read from `TxtControls`/`TxsControls` instead of `cpi->sf`.                                                                |
| Stationarity prune, `tx_part_reuse_level`, `svt_av2_pick_intra_tx_partition()`, early-MDS TXS settings                                                                                                   | SVT-AV2 additions in `tx_search.c` and `product_coding_loop.c`.                                                                                                             |
| Inter axis search (`move_axis_search_pass1_types_to_front()`, `select_best_bases_mask()`, `build_axis_search_pass2_mask()`)                                                                              | SVT-AV2 addition in `tx_search.c` (not in libavm v1.0.0).                                                                                                                   |
| SATD early exit (`satd_early_exit_th_intra`, `satd_early_exit_th_inter`, `evaluate_tx_candidate()`)                                                                                                      | SVT-AV2 addition in `tx_search.c`, following the SVT-AV1 TX type search controls of the same names.                                                                         |
| `prune_ist_stx_zero_eob`                                                                                                                                                                                 | Ported from libavm after v1.0.0 (not in that tag). <!-- REVIEW: confirm the libavm source commit for the IST zero-EOB prune. -->                                            |
| `avm_compat/av2/encoder/tx_cache.c`                                                                                                                                                                      | SVT-AV2 original (not in libavm v1.0.0).                                                                                                                                    |
| `avm_compat/av2/encoder/encodemb.c`, `hybrid_fwd_txfm.c`, `av2_fwd_txfm2d.c`                                                                                                                             | libavm `av2/encoder/` files of the same names, with SVT MD hooks in `encodemb.c`.                                                                                           |
| `fwd_txfm_avx2()` (`ASM_AVX2/avm_highbd_fwd_txfm_avx2.c`), `fwd_txfm_avx512()` (`ASM_AVX512/avm_highbd_fwd_txfm_avx512.c`)                                                                               | AVX2: ported from libavm, aligned with the libavm C forward transform (64-bit products). AVX-512: SVT-AV2 original. Both match `fwd_txfm_c()` (`test/AvmFwdTxfm2dTest.cc`). |
| `avm_compat/av2/common/secondary_tx.h`, `av2_inv_txfm2d.c`, `idct.c`, `scan.c`                                                                                                                           | libavm `av2/common/` files of the same names.                                                                                                                               |
| `av2_full_loop_core()`, `av2_encode_intra_planes()` (`tx_loop.c`)                                                                                                                                        | SVT-AV2 original.                                                                                                                                                           |
| Level tables (`enc_mode_config.c`)                                                                                                                                                                       | SVT-AV2.                                                                                                                                                                    |
| `av2_write_tx_type()`, `av2_write_cctx_type()` (`avm_bitstream.c`), `write_tx_partition()`, `av2_write_sec_tx_type()` (`entropy_coding.c`)                                                               | Ported from libavm `av2/encoder/bitstream.c`.                                                                                                                               |

The SVT-AV1 TX search (TX type groups, partial frequency transforms, residual
subsampling) is not used by the AV2 path. Its code (`full_loop.c`) and the
AV1 forward and inverse transforms were removed. `tx_shortcut_level` is still
set per picture but not read.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream and Decoding Process Specification v1.0.0,
  https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software), v1.0.0,
  https://github.com/AOMediaCodec/avm
