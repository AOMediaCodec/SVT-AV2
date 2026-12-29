[Top level](../README.md)

# Partitioning and Mode Decision

## 1. Description of the algorithm

### Superblocks

AV2 codes a frame in superblocks (SB) of 64x64, 128x128 or 256x256 luma
samples ([sequence partition config](https://av2.aomedia.org/v1.0.0/index.html#sequence_partition_config_syntax),
[get_seq_sb_size()](https://av2.aomedia.org/v1.0.0/index.html#get_seq_sb_size_function)).
When `use_256x256_superblock` is 1, intra frames still use 128x128
superblocks (`SbSize = FrameIsIntra ? BLOCK_128X128 : BLOCK_256X256`).

### Partition tree

Each superblock is the root of a recursive partition tree
([decode_partition()](https://av2.aomedia.org/v1.0.0/index.html#decode_partition_syntax),
[read_partition()](https://av2.aomedia.org/v1.0.0/index.html#read_partition_syntax)).
At every node the partition is one of the types in Table 1. Sub-blocks are
partitioned again, so a quad split below 128x128 is coded as HORZ followed by
VERT in each half (or the reverse).

##### Table 1. AV2 partition types.

| **Partition**          | **Sub-blocks**                                                                                    |
| ---------------------- | ------------------------------------------------------------------------------------------------- |
| PARTITION_NONE         | The block is coded as one block.                                                                  |
| PARTITION_HORZ / VERT  | Two halves.                                                                                       |
| PARTITION_HORZ_3       | Top quarter, two side-by-side blocks of half height in the middle, bottom quarter (4 sub-blocks). |
| PARTITION_VERT_3       | Transposed HORZ_3.                                                                                |
| PARTITION_HORZ_4A / 4B | Four horizontal strips with heights 1:2:4:1 (4A) or 1:4:2:1 (4B).                                 |
| PARTITION_VERT_4A / 4B | Four vertical strips with widths 1:2:4:1 (4A) or 1:4:2:1 (4B).                                    |
| PARTITION_SPLIT        | Four squares. Allowed only for 128x128 and 256x256 blocks.                                        |

The partition is coded as a short decision tree: `do_split` (NONE or not),
`do_square_split` (SPLIT, 128x128 and 256x256 only), `rect_type` (horizontal or
vertical), `do_ext_partition` (2-way or extended), `do_uneven_4way_partition`
(3-way or uneven 4-way) and `uneven_4way_partition_type` (4A or 4B). Syntax
elements whose value is implied by the allowed set are not coded.

The allowed set (`init_allowed_partitions()` / `is_partition_allowed()` in the
spec) depends on:

- `enable_ext_partitions` (HORZ_3/VERT_3) and `enable_uneven_4way_partitions`
  (4A/4B, only when extended partitions are enabled).
- `MaxPbAspectRatio` (2, 4 or 8): a block whose aspect ratio exceeds it cannot
  be coded as NONE and must be split further. When it is below 8, partitions
  that produce sub-blocks of 8:1 or more are not allowed.
- 4x4 sub-blocks are not allowed in inter frames outside an intra region.
- Picture boundaries: a block crossing the bottom or right edge has an implied
  partition (`partition_implied_at_boundary()`).
- Chroma constraints (the chroma block of a split must be valid).

### Semi-decoupled partitioning (SDP)

With `enable_sdp`, intra frames code a separate luma tree and chroma tree for
every 64x64 node ([decode_partition()](https://av2.aomedia.org/v1.0.0/index.html#decode_partition_syntax),
[sdp](https://av2.aomedia.org/v1.0.0/index.html#sdp)). Above 64x64 the two
planes share the partition. At a 64x64 node, the chroma partition is inferred
from the luma partition when luma is not split into blocks smaller than 32x32
(`ChromaFollowsLuma`, `ChromaPartitionKnown`).

With `enable_extended_sdp`, inter frames may code `region_type` after the
partition of a node of 8x8 to 64x64 (not the SB root, not NONE, not the uneven
4-way types). `INTRA_REGION` means the node is coded as a luma-only intra
partition tree followed by one chroma block that covers the whole node; all
blocks in the region are intra.

## 2. Implementation of the algorithm

### Pipeline

Partitioning and mode decision run per superblock in the EncDec process
(`enc_dec_process.c`). For each SB:

1. `svt_aom_mode_decision_configure_sb()` (`md_process.c`) sets the SB q-index
   and lambda.
2. `svt_aom_sig_deriv_enc_dec_common()` (`enc_mode_config.c`) sets the per-SB
   signals that do not change between PD passes (depth refinement).
3. When Multi-Pass PD is on, PD_PASS_0 runs `svt_av2_pick_partition()` with
   light tools, `svt_aom_record_pd0_info()` stores its decision, and the tree and
   neighbor state are reset.
4. PD_PASS_1 runs `svt_av2_pick_partition()` with the full tools.
5. `svt_aom_encode_sb()` (`coding_loop.c`) walks the chosen tree and stores the
   final mode info, coefficients and reconstruction for entropy coding. The
   EncDec encode pass is bypassed (`BYPASS_ENCDEC` = 1, except on frames with
   segmentation enabled): the last MD stage of PD_PASS_1 produces the
   conformant coefficients and reconstruction.
6. Intra frames with SDP: steps 3 to 5 code the luma tree (`LUMA_PART`). The
   chroma tree (`CHROMA_PART`) is then searched in one pass with
   `svt_av2_pick_partition()`, using the luma tree as `ptree_luma`, and encoded.

### Superblock size

`select_sb_size()` (`Source/Lib/Globals/enc_handle.c`) picks, at MRS to M2,
128x128 below the 720p resolution class (fewer than about 0.66 M luma samples)
and 256x256 otherwise; at M3 to M5, 128x128 below the 4K class and 256x256
from 4K up. 4:2:2 and 4:4:4 use the same sizes as 4:2:0. It then reduces the size until it fits the shorter frame side. The
size is forced to 64x64 when resize, rtc, variance boost or switch frames are
used. `svt_aom_get_frame_sb_bsize()` (`pcs.c`) returns 128x128 for intra frames
of a 256x256 sequence, as the spec requires.

### Partition search

`svt_av2_pick_partition()` (`product_coding_loop.c`) is a recursive
rate-distortion search over the AV2 partition types. For each node:

1. **Allowed partitions.** `get_allowed_partitions()` calls the normative
   `init_allowed_partitions_for_signaling()` and
   `av2_get_normative_forced_partition_type()` (boundaries, SDP chroma tree).
2. **PD_PASS_0 constraint.** In PD_PASS_1, `pd0_allowed_partitions()` keeps only
   the partitions whose sub-blocks stay within the size window derived from the
   PD_PASS_0 decision (see Multi-Pass PD).
3. **Reuse and revisit bound.** With `reuse_prev_partition`, a node searched
   again in the same PD_PASS_1 (same size and position) keeps the partition it
   chose before. With `reuse_mode_cache` (on at every partition level), the
   NONE search of a block stores its two best modes (`MD_NUM_CACHED_MODES`) per
   block size and position when their cost fits the budget left by the parent.
   When the same block is searched again in the same pass,
   `filter_by_mode_cache()` (`mode_decision.c`) keeps only the MDS0 candidates
   that match a cached mode (same inter mode or same references,
   `skip_inter_mode_with_cached_mode()`; same intra mode, palette, DIP, MRL or
   IntraBC choice), and the FSC and intra TX searches follow the cached intra
   winner. TIP, skip mode and WARPMV candidates are always kept. With `skip_revisit_by_rd_bound`, each sub-block is searched
   with an RD budget: the best cost of its parent node so far minus the cost of
   the sub-blocks of the shape already coded. After the search,
   `update_prev_rd_bound()` stores, per block size and position in the SB, the
   best cost found, or the largest budget under which no valid partition was
   found. A node reached again is not searched (it returns invalid) when the
   stored bound is at least its budget. `use_revisit_check()` limits this to
   inter frames, PD_PASS_1, shared-tree nodes outside intra regions, not the SB
   root, that lie fully inside the picture. The bounds are reset per SB and
   per PD pass.
4. **Rates.** `svt_aom_init_partition_costs()` (`rd_cost.c`) computes the
   signaling rate of each allowed partition, plus the `region_type` rate at
   nodes where extended SDP codes it.
5. **Search order.** The types are tested in enum order (NONE, HORZ, VERT,
   HORZ_3, VERT_3, HORZ_4A, HORZ_4B, VERT_4A, VERT_4B, SPLIT). With
   `adaptive_partition_search_order`, NONE is tested after HORZ/VERT next to much
   smaller neighbors and skipped if a sub-block of the best shape splits
   (`svt_av2_try_none_after_rect()`, `svt_av2_prune_none_after_rect()`).
6. **Pruning.** `is_valid_av2_split_partition()` applies the speed features of
   the partition level (Table 5), and `update_ext_part_prunes()` the libavm
   extended-partition prunes (`svt_av2_prune_ext_part_rect()`,
   `svt_av2_prune_part_4_with_part_3()`,
   `svt_av2_prune_part_4_with_partition_boundary()`, 4B after a losing 4A).
   With `prune_part_3_with_rect` = 2 (levels 2 to 12), HORZ_3 (VERT_3) is
   skipped when HORZ (VERT) was allowed but not searched, was cut short, or
   was fully searched and lost (`prune_part_3_rect_loss_margin` = 0). With
   `keep_part_3_with_sub_split` (levels 2 to 4), these HORZ_3 (VERT_3) prunes
   are not applied in intra-only frames, or when the best of NONE, HORZ and VERT
   is HORZ or VERT and one of its sub-blocks splits in the HORZ_3 (VERT_3)
   direction. With `H_vs_V_keep_with_sub_split` (levels 2 to 4, inter frames
   whose references are less than 50% intra), when `H_vs_V_split_rate_th` skips
   HORZ (VERT), the other shape is searched first, and HORZ (VERT) is still
   searched if a sub-block of that other shape splits in the HORZ (VERT)
   direction. With
   `pd0_leaf_zero_res` (levels 9 to 12, PD_PASS_1 of Multi-Pass PD only), a
   square block of 8x8 to 64x64 that lies inside one PD_PASS_0 leaf and whose
   NONE winner is inter without luma coefficients searches only NONE in the
   sub-blocks of HORZ and VERT (`hv_sub_none_only`).
7. **Evaluation.** NONE runs mode decision on the block (`md_encode_block()`, or
   `md_encode_chroma_block()` in an SDP chroma tree). Other types recurse into
   their sub-blocks; the recursion depth below a 3-way or uneven 4-way node is
   capped by `svt_av2_get_ext_partitions_recur_depth()`. A shape is abandoned as
   soon as its accumulated cost exceeds a fraction of the best cost of the node
   or of the parent (`current_depth_*_th`, `parent_depth_*_th`). At levels 2 to 6,
   two rules use the earlier searches of the SB (PD_PASS_1):
   - **Known costs** (`known_cost_exit_shift` = 7, inter frames): the lowest cost
     found for each block size and position is kept (`known_cost`). A shape stops
     when its cost so far plus the known costs of its remaining sub-blocks
     (`known_shape_cost()`) is above the best cost of the node by 1/128 of it.
   - **Repeats** (`reuse_searched_blks`): a NONE search of the same block, with the
     same coded area around it and the same MV and warp banks
     (`searched_blk_key()`), takes over the result of the earlier one.
8. **Deblock-aware NONE cost.** When `md_dlk_rd` is set, the NONE distortion is
   lowered by what deblocking its top and left edges removes
   (`get_dist_offset_by_deblock()`).
9. **Extended SDP.** After the regular search, `sdp_search_intra_region()` codes
   the node as an intra region (luma tree plus one chroma block) and keeps it if
   cheaper. It is skipped when more than half of the blocks of the chosen tree
   are inter. With `region_intra_margin`, it is also skipped when, summed over
   the intra blocks of the chosen tree that had both intra and inter MDS0
   candidates, the best inter MDS0 luma prediction
   distortion is at most `region_intra_margin` percent of the best intra one
   (`sdp_intra_inter_dist()`). With `region_follow_tree`, the luma tree of the
   region follows the partition of the normal tree. With `region_cost_bound`
   (only with `region_follow_tree`), the luma search gets a budget of
   `region_cost_bound` percent of the normal tree cost (`region_budget`, passed
   down to the sub-blocks); a shape is abandoned once its accumulated cost
   reaches it. At 100 the decision is unchanged, because a region whose luma
   cost reaches the normal tree cost cannot win. The blocks of an intra region
   have no inter candidates: their MV reference lists are not built, and the
   ME refinement and PME are skipped when the MDS0 pruning does not read their
   distortions (MDS0 levels 0 and 2). Both are kept when IntraBC is allowed.

The best partition is kept, the losing shapes (and the trees of a losing intra
region) are freed, and the neighbor arrays are re-committed for the chosen
subtree.

### Multi-Pass PD

When `multi_pass_pd_level` is `MULTI_PASS_PD_ON`, each SB is searched twice.

- **PD_PASS_0** uses partition level 12, NIC level 11, no TX type or TX size
  search, no RDOQ/TCQ, no chroma, no interpolation filter search and only the
  basic candidates (no warp, CWP, BAWP, MRLS, DIP, FSC, IntraBC, palette, global
  or NEAR injection, no TIP; the two closest references only; half-pel
  sub-pel ME, level 6) (`svt_aom_sig_deriv_enc_dec_default()`). Multi-Pass PD
  is on at M1 to M5 only (M3 to M5 for screen content class 1). TIP would be
  injected in PD_PASS_0 only at MRS, which has no PD_PASS_0.
- `svt_aom_record_pd0_info()` stores, for every 4x4 unit of the SB, the size of
  the PD_PASS_0 block and how many levels PD_PASS_1 may refine up and down. The
  levels come from `get_refine_up_level()` and `get_refine_down_level()`: a
  level is allowed only if the cost of the alternative (the NONE cost of a
  square ancestor, or the best split below the block) is within a percentage of
  the chosen cost (Table 8). With `down_density_th[]` (levels 3 to 13), the
  down window of a block is capped at 2 levels when
  `pd0_rd_density_score()`, 10 times the log of the PD_PASS_0 NONE rate times
  distortion per squared pixel count, is below the threshold (145). At level 3
  the threshold is lowered by `down_density_tl_step` (20) per temporal layer.
  The cap only acts at level 3, the only one of these levels that allows 3
  levels down. At depth refinement levels 5 to 13 (the first two
  rules from level 6), three rules then keep the PD_PASS_0 block size:
  - **Trusted skip blocks** (`trust_skip_min_size`): an inter block coded
    without coefficients, with width and height of at least
    `trust_skip_min_size`, gets no refinement up or down. The rule is off when
    the sequence q-index (`static_config.qp`) is `trust_skip_max_qp` or more.
  - **Reference block sizes** (`ref_min_sq_size_down`, `ref_min_sq_size_up`):
    `svt_aom_get_ref_sb_min_sq_size()` returns the smallest square size
    (`sq_size`, the size of the parent square) that the co-located SB used in
    the first reference of list 0 and, in B slices, of list 1 (references of
    the same frame size only; 0 in I slices). Each reference records it per SB
    at encode time (`sb_min_sq_size`). When it is at least
    `ref_min_sq_size_down`, no refinement down is allowed; the same applies
    up with `ref_min_sq_size_up`.
  - **Low-cost blocks** (`cost_band_th`): a block whose PD_PASS_0 NONE cost is
    at most `RDCOST(lambda, 16, cost_band_th * width * height)` gets no
    refinement up or down.
  <!-- REVIEW: svt_aom_get_ref_sb_min_sq_size() indexes the reference's sb_min_sq_size[] with the current frame's SB index. In a 256x256-SB sequence, intra frames are coded with 128x128 SBs (svt_aom_get_frame_sb_bsize()), so when the reference is an intra frame its array uses a different SB grid and the index points to another area. Is this intended, or should intra references be skipped (or the index remapped)? -->
- **PD_PASS_1** searches only the block sizes within that window
  (`pd0_allowed_partitions()`).

### Mode decision stages

`md_encode_block()` (`product_coding_loop.c`) evaluates the candidates of a block
in four MD stages (MDS). The distortions are computed over the part of the
block inside the visible frame (`md_dist_extent()`, `tx_loop.c`). Candidates
are generated by
`generate_md_stage_0_cand()` (`mode_decision.c`) and grouped in classes
(Table 2). After each stage, `post_mds0_nic_pruning()`,
`post_mds1_nic_pruning()` and `post_mds2_nic_pruning()` keep at most the number
of candidates (NIC) of the next stage per class and prune classes and
candidates whose cost deviates too much from the best.

At MRVS and MRS, MDS3 searches the inter candidates first and uses the cost of the
best mode so far as a limit for the next candidates (the cost limits of the TXS
level, see [Appendix-TX-Search.md](Appendix-TX-Search.md)).

##### Table 2. Candidate classes.

| **Class**    | **Candidates**                                |
| ------------ | --------------------------------------------- |
| CAND_CLASS_0 | Intra, default reference line                 |
| CAND_CLASS_1 | Inter without a new MV (NEAR, GLOBAL, TIP...) |
| CAND_CLASS_2 | Inter with a new MV (NEWMV modes)             |
| CAND_CLASS_3 | Palette                                       |
| CAND_CLASS_4 | IntraBC                                       |
| CAND_CLASS_5 | Intra with a non-zero MRL index               |

##### Table 3. MD stages.

| **Stage** | **Function**                           | **Processing**                                                                                                                                                                     |
| --------- | -------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| MDS0      | `md_stage_0()`, `fast_loop_core()`     | Luma prediction, luma distortion (variance kernel), fast rate (`svt_av2_fast_rate()`). Candidates are sorted per class by fast cost.                                               |
| MDS1      | `md_stage_1()`, `av2_full_loop_core()` | Luma transform, quantization and reconstruction with DCT_DCT and no TX partition; no RDOQ/TCQ, no chroma. Interpolation filter search at `IFS_MDS1`; FSC when `allow_fsc_in_mds1`. |
| MDS2      | `md_stage_2()`, `av2_full_loop_core()` | Rough inter TX partition search (multiway partitions restricted). Only inter candidates that need it are re-coded; the others keep their MDS1 cost.                                |
| MDS3      | `md_stage_3()`, `av2_full_loop_core()` | Full coding: TX type search with IST, inter and intra TX partition search, RDOQ, TCQ, chroma (CfL, MHCCP, CCTX), FSC. Produces the final coefficients and reconstruction.          |

`svt_aom_product_full_mode_decision()` (`mode_decision.c`) picks the candidate
with the lowest MDS3 cost. The NIC level sets `md_staging_mode`: mode 2 runs
MDS1, MDS2 and MDS3, mode 1 bypasses MDS2. With `enable_skipping_mds1`, MDS1 and
MDS2 are skipped when one candidate is left after MDS0. The TX search done in
each stage is described in [Appendix-TX-Search.md](Appendix-TX-Search.md).

The MD stages before `opfl_ctrls.md_start_stage` build the inter predictions
without the optical-flow refinement (`mds_skip_opfl`, `svt_md_use_opfl()`). The
first later stage that runs the full loop re-predicts these candidates
(`pred_without_opfl`); MDS3 always uses the refinement. When OPFL is on, every
stage uses it at MRS to M3 (OPFL level 1), and MDS0 predicts without it at M4
and M5 (OPFL level 3; at M5 from the 4K class, level 4, MDS1 too).
The OPFL levels are described in
[Appendix-Optical-Flow-and-MV-Refinement.md](Appendix-Optical-Flow-and-MV-Refinement.md).

`fast_loop_core()` can drop a candidate in MDS0 before its rate is computed,
by comparing its luma distortion cost to the best fast costs found so far
(`mds0_ctrls`, Table 10).

### Depth removal

`set_depth_removal_level_controls()` (`enc_mode_config.c`) derives the
per-SB `depth_removal_ctrls` (the smallest block size allowed in the SB) from
the ME distortions, the SB q-index and the picture q-index, and
`depth_removal_rejects()` (`product_coding_loop.c`) drops the partitions that
would go below that size. Depth removal is off on I-slices, on pictures with a
scene transition, at MRS to M3, and for screen content (`sc_class1`) at every
supported preset. At M4 and M5,
`pic_depth_removal_level` is set per picture (Table 11). An SB coded with a
lower q-index than the picture (TPL or delta q) lowers the level by 1 to 4.
The level sets cost thresholds that disallow 4x4 blocks and blocks below 16x16,
32x32 or 64x64 when the ME distortion of the larger size is low enough, and the
allowed 32x32-to-16x16 and 16x16-to-8x8 ME distortion deviations, both scaled
by the q-index (`qp_scale_factor`) and by the minimum block size of the nearest
references.

##### Table 11. Depth removal levels used at M4 and M5 (`set_depth_removal_level_controls()`).

| **Level** | **Used by**                                                | **Cost th multiplier: 4x4 / below 16x16 / below 32x32 / below 64x64** | **Deviation th 16x16-8x8 / 32x32-16x16** | **qp_scale_factor** |
| --------- | ---------------------------------------------------------- | --------------------------------------------------------------------- | ---------------------------------------- | ------------------- |
| 2         | Up to 360p: base layer; all layers, high coefficient level | 64 / 0 / 0 / 0                                                        | 10 / 0                                   | 1                   |
| 6         | Up to 360p, other layers, coefficient level not high       | 64 / 6 / 6 / 0                                                        | 50 / 25                                  | 1                   |
| 8         | Above 360p, all layers                                     | 64 / 16 / 8 / 8                                                       | 100 / 50                                 | 3                   |

### Intra block size limit

In I-slices, `is_valid_av2_split_partition()` does not test NONE for blocks
larger than `svt_aom_get_intra_max_dim()` (64, 128 or 256, set by
`intra_max_size_level`), and `generate_md_stage_0_cand()` does not inject intra
candidates for them. For 4:2:2 and 4:4:4, `intra_max_size_level` is 0 (64x64) at every
preset (`md_config_process.c`): above 64x64 their chroma has several transform
units, each predicted from the reconstruction of the previous ones, which only
the luma intra path supports yet.

### Control tokens/flags

There is no command line token for partitioning or MD; the settings follow the
preset (`--preset`).

##### Table 4. Control flags.

| **Flag**               | **Level (Sequence/Picture/Block)** | **Description**                                                                                                                                              |
| ---------------------- | ---------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| super_block_size       | Sequence                           | 64, 128 or 256 (`select_sb_size()`).                                                                                                                         |
| sdp_ctrls              | Sequence                           | `intra_sdp`, `ext_sdp`, `max_region_size`, `region_follow_tree`, `region_cost_bound`, `region_intra_margin`, `base_layer_only` (`set_sdp_ctrls()`, Table 7). |
| multi_pass_pd_level    | Picture                            | `MULTI_PASS_PD_OFF`: PD_PASS_1 only. `MULTI_PASS_PD_ON`: PD_PASS_0 then PD_PASS_1.                                                                           |
| part_ctrls             | Block (per PD pass)                | Partition level controls (`set_partition_ctrls()`).                                                                                                          |
| depth_refinement_ctrls | SB                                 | PD_PASS_1 refinement window around PD_PASS_0 (`set_block_based_depth_refinement_controls()`).                                                                |
| nic_level              | Picture                            | NIC scaling, pruning and staging mode (`svt_aom_set_nic_controls()`).                                                                                        |
| mds0_level             | Picture                            | MDS0 distortion-based pruning (`set_mds0_controls()`).                                                                                                       |
| intra_max_size_level   | Picture                            | Largest intra block in I-slices.                                                                                                                             |
| md_dlk_rd              | Picture                            | Deblock-aware NONE cost.                                                                                                                                     |
| BYPASS_ENCDEC          | Build                              | `svt_av2_debug_macros.h`, currently 1: the EncDec encode pass is always bypassed.                                                                            |
| DISALLOW_4X4           | Build                              | `svt_av2_debug_macros.h`, currently 0. When 1, disables 4xN blocks.                                                                                          |

## 3. Optimization of the algorithm

Only presets MRVS (-3), MRS (-2), MR (-1) and M0 to M5 are supported; higher
presets are mapped to M5. The
default prediction structure is random access. Low delay (without `--rtc`)
uses the same settings; all intra uses the `*_allintra` functions and is
experimental. rtc is not supported.

### Partition levels

`get_partition_level_default()` selects the level and `set_partition_ctrls()`
sets the controls. PD_PASS_0 (M1 to M5) uses level 12
(`MAX(part_level, 12)`). The level also sets the sequence header flags
(`av2_fill_sequence_header_defaults()`).

##### Table 5. Partition levels (levels used by MRVS to M5 and PD_PASS_0).

| **Level** | **Used by**                                 | **3-way** | **Uneven 4-way** | **Max PB aspect ratio** | **use_split_only**     | **Split cost th current / parent (per mille)** | **H_vs_V_split_rate_th** | **dist / rate exit th** | **Partition / NONE rate th (%), non-TIP / TIP** | **Other prunes**                                                                                                                                                                       |
| --------- | ------------------------------------------- | --------- | ---------------- | ----------------------- | ---------------------- | ---------------------------------------------- | ------------------------ | ----------------------- | ----------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0         | -                                           | 0         | 0                | 4                       | 1                      | 50 / 50                                        | 0                        | 2 / 2500                | 200 / 15                                        | Square blocks only (`use_sq_only`): NONE, SPLIT, or HORZ then VERT to reach four squares; no 4x4, 4x8 or 8x4 blocks; skip breakout (TIP NONE only); no reuse of the previous partition |
| 2         | MRVS                                        | 1         | 1                | 8                       | 0                      | 0 (off) / 110                                  | 16                       | 150 / 2500              | 200 / off                                       | 4B after 4A, 4-way boundary prune, reuse, adaptive order, ext recursion cap, skip breakout (TIP NONE only); less pruning of the 2-way and extended shapes (below)                      |
| 3         | MRS, up to 240p                             | 1         | 1                | 8                       | 1 (0 from q-index 200) | 0 (off) / 110                                  | 16                       | 150 / 2500              | 200 / off                                       | Level 7 with less pruning of the 2-way and extended shapes (below)                                                                                                                     |
| 4         | MRS, above 240p                             | 1         | 0                | 8                       | 1 (0 from q-index 200) | 0 (off) / 110                                  | 16                       | 150 / 2500              | 200 / off                                       | Level 8 with less pruning of the 2-way and extended shapes (below)                                                                                                                     |
| 5         | MR, up to 240p                              | 1         | 1                | 8                       | 1 (0 from q-index 200) | 60 / 110                                       | 16                       | 150 / 2500              | 200 / off                                       | As level 7                                                                                                                                                                             |
| 6         | MR, above 240p                              | 1         | 0                | 8                       | 1 (0 from q-index 200) | 60 / 110                                       | 16                       | 150 / 2500              | 200 / off                                       | As level 8                                                                                                                                                                             |
| 7         | M0, up to 240p                              | 1         | 1                | 8                       | 1                      | 60 / 110                                       | 16                       | 150 / 2500              | 200 / off                                       | Level 2 without the less pruning, plus: ext prune when NONE wins, H3/V3 prune, 4-way after 3-way prune, no 4-way in top layer                                                          |
| 8         | M0, above 240p                              | 1         | 0                | 8                       | 1                      | 60 / 110                                       | 16                       | 150 / 2500              | 200 / off                                       | Level 7 plus: skip revisit by RD bound                                                                                                                                                 |
| 9         | M1 to M4, except the highest temporal layer | 0         | 0                | 4                       | 1                      | 50 / 100                                       | 30                       | 150 / 2500              | 200 / 15                                        | Level 8 plus: skip breakout also skips SPLIT                                                                                                                                           |
| 10        | M1 to M4 highest temporal layer, M5         | 0         | 0                | 4                       | 1                      | 50 / 50                                        | 60                       | 300 / 3000              | 200 / 15                                        | As level 9                                                                                                                                                                             |
| 11        | -                                           | 0         | 0                | 4                       | 1                      | 50 / 50                                        | 60                       | 450 / 4250              | 400 / 15                                        | Level 10 plus: skip breakout on every NONE (not only TIP); no 4x4, 4x8 or 8x4 sub-blocks in inter frames                                                                               |
| 12        | PD_PASS_0                                   | 0         | 0                | 4                       | 1                      | 50 / 50                                        | 90                       | 300 / 3000              | 200 / 15                                        | As level 10; 4x4, 4x8 and 8x4 sub-blocks in inter frames only when the NONE of the block is intra                                                                                      |

`enable_4xN_blocks` is 1 at levels 2 to 12 and 0 at level 0. `reuse_mode_cache`
is on at all these levels. At levels 2 to 6, `skip_uncached_modes` also skips the
search of the variants of the modes that the cache drops, and
`known_cost_exit_shift` and `reuse_searched_blks` are on (step 7 of the partition
search). `bslice_4xN_level` restricts the
partitions whose sub-blocks are 4x4, 4x8 or 8x4 in inter frames: 1 (levels 2
to 10) allows them, 0 (level 11) does not test them, and 2 (level 12) tests them
only when the NONE of the block is not inter. The partition / NONE rate
threshold skips a partition when the rate of the NONE block is below that
percentage of the partition signaling rate (`part_rate_vs_none_rate_th`; the
TIP threshold applies when NONE is a TIP block). Skip breakout skips all
partitions but SPLIT (and SPLIT too with `skip_breakout_split`) when NONE has
no coefficients and a low rate and distortion (`skip_breakout()`). The TIP
breakouts are forced off when the TIP level has no `part_breakout`. At MRS to
M5 (`partition_qp_based_th_scaling`), the thresholds are offset by up to 25:
30 times 1 minus a q-index based weight of at least 40/255
(`svt_aom_get_qp_based_th_scaling_factors()`). The
split cost and 4B prune cost thresholds are lowered, but not below 30; the H/V
rate threshold is raised up to 60 and the extended-partition rate threshold up
to 30; the partition / NONE rate threshold is raised by twice the offset, up
to 300. At levels 2 to 4, the less pruning is `keep_part_3_with_sub_split`,
`H_vs_V_keep_with_sub_split` (step 6 of the partition search) and
`ext_part_rate_qp_only`: the extended-partition rate threshold (10) counts as 0
before the offset is added, except in inter frames whose references are at least
50% intra. Without the offset (MRVS), 0 turns the limit off. At levels 3 to 6,
`use_split_only_off_qp` turns `use_split_only` off from q-index 200 on (8-bit
scale). For screen content pictures
(`sc_class1`) at MRVS to M0, the extended-partition recursion cap is off
in PD_PASS_1 (`ext_recur_depth_level` = 0). For all intra, the levels are 7
(M0; MRVS to MR are mapped to M0 in all intra) and 9 (M1 to M5).

### Superblock size, SDP and intra block size

##### Table 6. Per-preset settings.

| **Setting**                                    | **MRVS**         | **MRS**           | **MR**            | **M0**            | **M1**                      | **M2**                      | **M3**                                                              | **M4**                      | **M5**                                                          |
| ---------------------------------------------- | ---------------- | ----------------- | ----------------- | ----------------- | --------------------------- | --------------------------- | ------------------------------------------------------------------- | --------------------------- | --------------------------------------------------------------- |
| SB size, below 720p class                      | 128              | 128               | 128               | 128               | 128                         | 128                         | 128                                                                 | 128                         | 128                                                             |
| SB size, 720p class to below 4K                | 256              | 256               | 256               | 256               | 256                         | 256                         | 128                                                                 | 128                         | 128                                                             |
| SB size, 4K class and above                    | 256              | 256               | 256               | 256               | 256                         | 256                         | 256                                                                 | 256                         | 256                                                             |
| SDP level (Table 7)                            | 2 (intra + ext.) | 2 (intra + ext.)  | 3 (intra + ext.)  | 5 (intra + ext.)  | 5 (intra + ext.)            | 5 (intra + ext.)            | 5 (intra + ext.)                                                    | 1 (intra)                   | 1 (intra)                                                       |
| Max intra block in I-slices, < 720p            | 64               | 64                | 64                | 64                | 64                          | 64                          | 64                                                                  | 64                          | 64                                                              |
| Max intra block in I-slices, ≥ 720p            | 256              | 128               | 128               | 128               | 128                         | 128                         | 128                                                                 | 64                          | 64                                                              |
| Multi-Pass PD                                  | Off              | Off               | Off               | Off               | On (SC class 1: Off)        | On (SC class 1: Off)        | On                                                                  | On                          | On                                                              |
| Partition level (Table 5)                      | 2                | 3 (up to 240p), 4 | 5 (up to 240p), 6 | 7 (up to 240p), 8 | 9 (10 on the highest layer) | 9 (10 on the highest layer) | 9 (10 on the highest layer)                                         | 9 (10 on the highest layer) | 10                                                              |
| Depth refinement level                         | -                | -                 | -                 | -                 | 3                           | 3                           | 4 (highest layer: 6, at 4K 12, or 7 for the low coefficient levels) | As M3                       | High coefficient level: 13; others: 7 (12 on the highest layer) |
| Depth refinement level, screen content class 1 | -                | -                 | -                 | -                 | -                           | -                           | 2                                                                   | 2                           | 2                                                               |
| Depth refinement level, QP banding (not SC)    | -                | -                 | -                 | -                 | At least 5 (q-index ≤ 125)  | At least 5 (q-index ≤ 170)  | At least 10 / 9 / 8 / 6 / 5 (q-index ≤ 125 / 150 / 160 / 170 / 180) | As M3                       | At least 11 / 8 (q-index ≤ 150 / 170)                           |
| Depth removal (Table 11)                       | Off              | Off               | Off               | Off               | Off                         | Off                         | Off                                                                 | On                          | On                                                              |
| Deblock-aware NONE cost                        | On               | On                | On                | On                | On                          | On                          | Off                                                                 | Off                         | Off                                                             |
| MDS0 level (base layer / other layers)         | 0                | 0                 | 0                 | 0                 | 0                           | 0 / 2                       | 0 / 2                                                               | 1 / 2 (SC: 0 / 2)           | 1 / 2 (SC: 0 / 2)                                               |
| Interpolation filter search stage              | MDS1             | MDS3              | MDS3              | MDS3              | MDS3                        | MDS3                        | MDS3                                                                | MDS3                        | MDS3                                                            |

The QP banding row applies when QP banding is on (`seq_qp_mod`):
`svt_aom_sig_deriv_enc_dec_common()` raises the level to at least the given
level when the sequence q-index is at or below the given q-index (8-bit scale,
48 higher at 10-bit). A level of 0 stays 0. The QP banding does not apply to
screen content class 1, which keeps its own levels: the levels of the low QP
band prune the depths that text and graphics need. The depth refinement level
is only used with Multi-Pass PD (M1 to M5, M3 to M5 for screen content class
1). It depends on the picture coefficient level (`coeff_lvl`) at M5, and at
M3 and M4 for the 4K class only. The deblock-aware cost also requires the
deblocking filter to be on and is off for screen content class 1.

##### Table 7. SDP levels (`svt_aom_get_sdp_level()`, `set_sdp_ctrls()`).

| **Level** | **Used by** | **intra_sdp** | **ext_sdp** | **max_region_size** | **region_follow_tree** | **region_cost_bound (%)** | **region_intra_margin (%)** | **base_layer_only** |
| --------- | ----------- | ------------- | ----------- | ------------------- | ---------------------- | ------------------------- | --------------------------- | ------------------- |
| 0         | -           | 0             | 0           | -                   | -                      | -                         | -                           | -                   |
| 1         | M4, M5      | 1             | 0           | -                   | -                      | -                         | -                           | -                   |
| 2         | MRVS, MRS   | 1             | 1           | 64                  | 0                      | -                         | 0 (off)                     | 0                   |
| 3         | MR          | 1             | 1           | 64                  | 1                      | 100                       | 0 (off)                     | 0                   |
| 4         | -           | 1             | 1           | 64                  | 1                      | 90                        | 0 (off)                     | 0                   |
| 5         | M0 to M3    | 1             | 1           | 64                  | 1                      | 90                        | 50                          | 0                   |
| 6         | -           | 1             | 1           | 64                  | 1                      | 90                        | 50                          | 1                   |

The SDP level is set per sequence from `--preset`, the same for 4:2:0, 4:2:2
and 4:4:4. `region_follow_tree` = 1
means the luma tree of an intra region follows the partition of the normal
tree at the same place and only the intra modes are searched. With 0, the intra
region has its own partition search; its nodes searched again in the same pass
keep the partition they chose before in an intra region (`prev_partition[1]`).
`region_cost_bound` and `region_intra_margin` are described in step 9 of the
partition search. With `base_layer_only`, intra regions are searched only on
base-layer frames.

### Depth refinement

##### Table 8. Depth refinement levels (`set_block_based_depth_refinement_controls()`).

| **Level** | **Levels up / down** | **Up thresholds (%)** | **Down thresholds (%)** | **QP weight** | **down_rd_density_th** | **trust_skip_min_size** | **ref_min_sq_size_down** | **cost_band_th** |
| --------- | -------------------- | --------------------- | ----------------------- | ------------- | ---------------------- | ----------------------- | ------------------------ | ---------------- |
| 0         | 0 / 0                | -                     | -                       | -             | -                      | -                       | -                        | -                |
| 1         | 3 / 3                | none                  | none                    | No            | off                    | off                     | off                      | off              |
| 2         | 2 / 3                | none, 125             | none, 100, 50           | Yes           | off                    | off                     | off                      | off              |
| 3         | 2 / 3                | none, 125             | none, 100, 50           | Yes           | 145                    | off                     | off                      | off              |
| 4         | 2 / 2                | 150, 125              | 125, 100                | Yes           | 145                    | off                     | off                      | off              |
| 5         | 2 / 2                | 150, 125              | 125, 100                | Yes           | 145                    | off                     | off                      | 50               |
| 6         | 2 / 2                | 150, 125              | 125, 100                | Yes           | 145                    | 32                      | 64                       | 50               |
| 7         | 2 / 2                | 100, 75               | 75, 50                  | Yes           | 145                    | 32                      | 64                       | 50               |
| 8         | 1 / 2                | 100                   | 75, 50                  | Yes           | 145                    | 32                      | 64                       | 50               |
| 9         | 1 / 2                | 100                   | 75, 25                  | Yes           | 145                    | 32                      | 64                       | 50               |
| 10        | 1 / 2                | 100                   | 75, 8                   | Yes           | 145                    | 32                      | 64                       | 50               |
| 11        | 1 / 1                | 75                    | 50                      | Yes           | 145                    | 32                      | 64                       | 50               |
| 12        | 1 / 1                | 40                    | 20                      | Yes           | 145                    | 32                      | 64                       | 100              |
| 13        | 0 / 1                | -                     | 10                      | Yes           | 145                    | 32                      | 64                       | 400              |

The QP weight only lowers the thresholds, most at low q-index.
`trust_skip_max_qp` is 200 at levels 6 to 13, and `ref_min_sq_size_up` is 0
(off) at all levels. The three rules are described in Multi-Pass PD.

### NIC levels

`svt_aom_get_nic_level_default()` selects the NIC level. The base NIC per class
(`MD_STAGE_NICS` in `definitions.h`) is 64/0/0/64/64/40 for I-slices,
32/32/32/32/4/32 for reference frames and 16/16/16/16/4/16 for the highest
temporal layer (classes 0 to 5); MDS2 uses half and MDS3 a quarter of it. The
scaling numerators below (out of 16) are applied, then a q-index based weight
(`nic_max_qp_based_th_scaling`, at MRS to M5). At MRS and MR, the weight rises in equal
steps from 135/255 at q-index 135 to 1 at q-index 160 and stays 1 above (8-bit
scale, `nic_max_fade_start_qp`, `nic_max_fade_end_qp`);
the minimum is 1 candidate (2 for I-slices and reference frames when the
numerator is not 0).

##### Table 9. NIC levels.

| **NIC level** | **MDS1 / MDS2 / MDS3 scaling** | **Staging mode** | **Skip MDS1 with 1 candidate** | **MDS1 class prune th (%)** | **Used by (base layer / other layers)** |
| ------------- | ------------------------------ | ---------------- | ------------------------------ | --------------------------- | --------------------------------------- |
| 3             | 16 / 16 / 16                   | 2                | No                             | Off                         | MRS, MR; M0, M1 base                    |
| 4             | 12 / 12 / 12                   | 2                | No                             | Off                         | M2 base                                 |
| 5             | 10 / 10 / 10                   | 2                | No                             | 300                         | M0, M1 other layers                     |
| 6             | 6 / 6 / 6                      | 2                | No                             | 300                         | M3, M4 base; M2 other layers            |
| 7             | 4 / 4 / 4                      | 2                | No                             | 200                         | M5 base                                 |
| 8             | 2 / 1 / 1                      | 2                | Yes                            | 200                         | -                                       |
| 9             | 2 / 0 / 0                      | 2                | Yes                            | 200                         | M3, M4, M5 other layers                 |
| 11            | 0 / 0 / 0                      | 1                | Yes                            | 75                          | PD_PASS_0                               |

Levels 6 and 7 also prune more candidates than level 5 between the stages
(`mds1_cand_th_rank_factor` = 3, `mds2_cand_base_th` = 15,
`mds2_cand_th_rank_factor` = 1, `mds2_relative_dev_th` = 5).

### MDS0 pruning

`set_mds0_controls()` sets the MDS0 pruning of `fast_loop_core()`. A pruned
candidate is dropped: no rate is computed for it, it does not reach the next
MD stages, and its buffer is reused by the next candidate. The distortion cost is the RD cost of the luma prediction distortion with a rate
of 0.

##### Table 10. MDS0 levels.

| **Level** | **Used by**                                                          | **Rule**                                                                                                                                                                                                                                                                                                                                                   |
| --------- | -------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0         | MRS to M1, M2 and M3 base layer, M4 and M5 base layer of SC pictures | No pruning.                                                                                                                                                                                                                                                                                                                                                |
| 1         | M4 and M5 base layer (not SC)                                        | `pruning_method_th` = 100. When the best ME or PME distortion of the block (`md_me_dist`, `md_pme_dist`) is above 100 per pixel, a candidate is pruned when its distortion cost exceeds the best fast cost of its class by more than `per_class_dist_to_cost_th`: 50% for classes 0, 3 and 5, 10% for classes 1 and 2. Otherwise the level 2 rule applies. |
| 2         | M2 to M5, other layers                                               | A candidate is pruned when its distortion cost exceeds the best fast cost of the block so far (`dist_to_cost_th` = 0).                                                                                                                                                                                                                                     |

<!-- REVIEW: set_mds0_controls() level 1 does not set dist_to_cost_th or per_class_dist_to_cost_th[CAND_CLASS_4]. Both keep the 0 of the zero-allocated MD context (level 2 also sets dist_to_cost_th to 0), so at level 1 the blocks with a low ME/PME distortion are pruned with the level 2 rule, and IntraBC candidates use a 0% class threshold. Is this intended? -->

The re-costing of the warp delta winners (`svt_aom_warp_delta_winner_search()`)
runs `fast_loop_core()` with the MDS0 pruning off.

### 8-bit and 10-bit

MD runs at 8 bits for 8-bit input and at 10 bits for 10-bit input (`hbd_md`). 10-bit input always uses the 16-bit MD: there is no 8-bit MD of 10-bit input. See the [bit depth section of the design document](svt-av2-encoder-design.md#bit-depth).
Q-index based thresholds are given on the 8-bit scale and offset by 48 at
10 bits.

## 4. Signaling

Sequence header (`av2_fill_sequence_header_defaults()` in
`resource_coordination_process.c`, written by
`write_sequence_partition_group_tool_flags()` in `avm_bitstream.c`):

| **Syntax element**                                       | **Value written by SVT-AV2**                                                                                                                                                                      |
| -------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| use_256x256_superblock, use_128x128_superblock           | From `super_block_size`.                                                                                                                                                                          |
| enable_sdp                                               | 1 (`intra_sdp`) at MRS to M5, 0 for monochrome.                                                                                                                                                   |
| enable_extended_sdp                                      | 1 (`ext_sdp`) at MRS to M3, 0 at M4 and M5; 0 when `enable_sdp` is 0 or with a single picture header.                                                                                             |
| enable_ext_partitions                                    | 1 at MRS, MR and M0, 0 at M1 to M5.                                                                                                                                                               |
| enable_uneven_4way_partitions                            | 1 at MRS, and at MR and M0 up to 240p, 0 otherwise.                                                                                                                                               |
| reduce_pb_aspect_ratio, max_pb_aspect_ratio_log2_minus_1 | 0 (ratio 8) at MRS, MR and M0; 1 and 1 (ratio 4) at M1 to M5. In random access and low delay with `--scm` 1 or 2 (the default), 0 (ratio 8) at MRS to M5 (`av2_fill_sequence_header_defaults()`). |

Per node, `write_partition()` (`entropy_coding.c`) codes `do_split`,
`do_square_split`, `rect_type`, `do_ext_partition`, `do_uneven_4way_partition`
and `uneven_4way_partition_type` as needed, and `svt_avm_write_modes_sb()` codes
`region_type` where `svt_av2_region_type_coded()` is true.

## 5. Code provenance

| **Component**                                                                                                                                                                | **Origin**                                                                                                                                                                                                                                                                                                                                           |
| ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `svt_av2_pick_partition()`, `is_valid_av2_split_partition()`, `pd0_allowed_partitions()`, `svt_aom_record_pd0_info()`, `sdp_search_intra_region()` (`product_coding_loop.c`) | SVT-AV2 original, including the extended SDP controls (`region_cost_bound`, `region_intra_margin`) and the depth refinement rules (`trust_skip_min_size`, `ref_min_sq_size_*`, `cost_band_th`, `down_rd_density_th`). The PD pass, depth refinement and early-exit concepts come from SVT-AV1.                                                       |
| Mode cache (`reuse_mode_cache`, `filter_by_mode_cache()`, `skip_inter_mode_with_cached_mode()`, `mode_decision.c`)                                                           | Port of the libavm `reuse_erp_mode_flag` / `skip_inter_mode_with_cached_mode()` speed feature, adapted to the SVT candidate lists. The libavm value 2 (keep the simple-translation form of the single-reference candidate a cached compound mode builds on) is not ported. `skip_uncached_modes` (`dropped_by_mode_cache()`) is an SVT-AV2 addition. |
| Skip revisit by RD bound (`use_revisit_check()`, `update_prev_rd_bound()`, `product_coding_loop.c`)                                                                          | Port of the libavm `skip_revisit_by_rd_bound` speed feature (libavm `use_revisit_check()` and `update_prev_rd_bound()`), adapted to the SVT tree.                                                                                                                                                                                                    |
| Known costs and repeats (`known_shape_cost()`, `searched_blk_key()`, `product_coding_loop.c`)                                                                                | SVT-AV2 original. The ideas come from libavm (quadrant-pair RD estimate, `av2_look_for_counterpart_block()`).                                                                                                                                                                                                                                        |
| Cost limits of MDS3 (`luma_exceeds_best()`, `tx_loop.c`)                                                                                                                     | SVT-AV2 original, after the checks of libavm `av2_txfm_search()`.                                                                                                                                                                                                                                                                                    |
| OPFL skip in the early MD stages (`svt_md_use_opfl()` in `avm_compat/av2/common/reconinter.c`, `mds_skip_opfl`)                                                              | SVT-AV2 original, a hook added to the libavm inter prediction.                                                                                                                                                                                                                                                                                       |
| Extended-partition prunes, `try_none_after_rect()`, `get_ext_partitions_recur_depth()`, deblock-aware NONE cost (`avm_compat/av2/encoder/partition_search.c`)                | libavm `av2/encoder/partition_search.c`, with `svt_av2_*` wrappers for the SVT tree.                                                                                                                                                                                                                                                                 |
| Allowed/forced partitions (`init_allowed_partitions_for_signaling()`, `av2_get_normative_forced_partition_type()`, `avm_compat/av2/common/av2_common_int.h`)                 | libavm `av2/common/av2_common_int.h`.                                                                                                                                                                                                                                                                                                                |
| MD stages, candidate classes, NIC scaling and pruning, MDS0 pruning (`product_coding_loop.c`, `mode_decision.c`, `enc_mode_config.c`)                                        | SVT-AV1, adapted to AV2 (MDS2 rough TX partition stage, CAND_CLASS_5 for MRL).                                                                                                                                                                                                                                                                       |
| `av2_full_loop_core()` (`tx_loop.c`)                                                                                                                                         | SVT-AV2 original, calling the libavm coding functions in `avm_compat/av2/encoder/`.                                                                                                                                                                                                                                                                  |
| `svt_aom_init_partition_costs()` (`rd_cost.c`)                                                                                                                               | SVT-AV2.                                                                                                                                                                                                                                                                                                                                             |
| `write_partition()` (`entropy_coding.c`)                                                                                                                                     | Ported from libavm `av2/encoder/bitstream.c` (`write_partition()`).                                                                                                                                                                                                                                                                                  |
| `svt_avm_write_modes_sb()` (`entropy_coding.c`)                                                                                                                              | SVT-AV2, following libavm `write_modes_sb()`.                                                                                                                                                                                                                                                                                                        |
| `write_sequence_partition_group_tool_flags()` (`avm_bitstream.c`)                                                                                                            | Ported from libavm `av2/encoder/bitstream.c`.                                                                                                                                                                                                                                                                                                        |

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
