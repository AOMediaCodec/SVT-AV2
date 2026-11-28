[Top level](../README.md)

# Intra Block Copy

## 1. Description of the algorithm

All section numbers refer to the [AV2 specification v1.0.0][spec].

Intra block copy (IntraBC, IBC) predicts a block by copying an already
decoded block of the same frame, located by a block vector (BV). It suits
screen content with repeated text, icons and patterns. The reference samples
are the reconstruction before any loop filtering, so in AV2 IntraBC does not
turn off the loop filters of the frame (it did in AV1).

### Frame-level enables

`intrabc_params()`
([section 5.18.3.4](https://av2.aomedia.org/v1.0.0/index.html#intrabc_params_syntax),
semantics in
[section 6.17.3.3](https://av2.aomedia.org/v1.0.0/index.html#intrabc_params_semantics))
signals `allow_intrabc` and two reference areas:

- **Global IntraBC** (`allow_global_intrabc`): the decoded part of the
  current and previous superblock rows of the tile, excluding the local area,
  with a wavefront delay of `INTRABC_DELAY_SB64` = 4 64x64 units.
- **Local IntraBC** (`allow_local_intrabc`): the four most recently decoded
  64x64 regions (`IBC_NUM_BUFFERS` x `IBC_BUFFER_SIZE`), including the
  decoded part of the current one. This allows a decoder with an on-chip
  cache of 4 64x64 regions.

Intra frames (key and intra-only) signal `allow_global_intrabc`, and
`allow_local_intrabc` when global is on (local is inferred to 1 otherwise).
Inter frames can also use IntraBC, with the local area only (global = 0,
local = 1, inferred). `is_mv_valid()`
([section 6.19.7.12](https://av2.aomedia.org/v1.0.0/index.html#assign_mv_semantics))
gives the exact validity rules for a BV.

### Block-level coding

`use_intrabc` is coded for luma (or shared tree) blocks up to 64x64, except
64x64 itself
([section 5.20.5.3](https://av2.aomedia.org/v1.0.0/index.html#intra_frame_mode_info_syntax)).
In inter frames it is coded after `is_inter` = 0. An IntraBC block is a
`DC_PRED`, single reference (`INTRA_FRAME`) block with bilinear
interpolation. `read_intrabc_info()`
([section 5.20.5.4](https://av2.aomedia.org/v1.0.0/index.html#read_intra_bc_syntax))
codes:

- `intrabc_mode`: 1 uses a BV predictor directly, 0 adds a BV difference.
- `intrabc_drl_mode`: selects the BV predictor in the reference BV stack, up
  to `max_bvp_drl_bits_minus_1` + 1 flags.
- `intrabc_precision` (only when `intrabc_mode` is 0 and `force_integer_mv`
  is 0): integer-pel or quarter-pel BV. With `force_integer_mv` = 1, BVs are
  integer.
- `morph_pred` (intra frames with `allow_screen_content_tools` and
  `enable_bawp`): morphological prediction.

### Morphological prediction

With `morph_pred` = 1, the luma prediction is adjusted with a linear model
(`alpha`, `beta`) fitted between the samples above and to the left of the
current block and the samples above and to the left of the reference block
([sections 7.13.3.25 and 7.13.3.26](https://av2.aomedia.org/v1.0.0/index.html#build_morph_pred_process)).
This is the block adaptive weighted prediction (BAWP) process with the
current frame as the reference. The BV offset by (-1, -1) must also be valid,
so the template samples are available.

## 2. Implementation of the algorithm

### Frame setup

- `svt_aom_sig_deriv_multi_processes_default()` (`enc_mode_config.c`, random
  access and low delay) and `svt_aom_sig_deriv_multi_processes_allintra()`
  (all intra) set `intrabc_level` from the preset, the picture type, the
  temporal layer and the screen content class (`sc_class1`, see the
  [palette appendix](Appendix-Palette-Prediction.md#screen-content-gating)).
  `set_intrabc_level()` fills `IntrabcCtrls`. The frame flags are then set
  outside the levels: `allow_intrabc` = `IntrabcCtrls.enabled`,
  `allow_global_intrabc` = `allow_intrabc` on I pictures (0 on inter
  pictures, all pictures in all intra), `allow_local_intrabc` =
  `allow_intrabc`, and `max_bvp_drl_bits` = `def_max_bvp_drl_bits`.
  `enable_intra_bawp` (morph) is `allow_intrabc && enable_bawp`.
- `md_config_process.c: generate_ibc_data()` builds the frame hash table when
  `allow_intrabc` is set and `max_block_size_hash` is nonzero. On the source
  picture (the 8-bit `enhanced_pic` for 8-bit encodes with
  `av2_generate_block_2x2_hash_value_lbd()`, the 16-bit `input_frame16bit`
  for 10-bit encodes), it computes two 24-bit CRC hashes for
  each 2x2 block, then combines them into 4x4 to 32x32
  (`max_block_size_hash`) block hashes
  (`av2_generate_block_2x2_hash_value()`, `av2_generate_block_hash_value()`)
  and adds every position to the table
  (`av2_add_to_hash_map_by_row_with_precal_data()`) for the sizes from
  `min_block_size_hash` up. 4x4 hashes are added only when the partition
  level also allows 4xN blocks. The table is destroyed in
  `packetization_process.c` whenever it was built, even if the entropy coder
  has since cleared `allow_intrabc` (see below).
- `ec_process.c: reset_entropy_coding_picture()`: in single-tile frames, if
  no block of the frame uses IntraBC (`use_intrabc` of the luma or chroma
  tree), `allow_intrabc`, `allow_global_intrabc` and `allow_local_intrabc`
  are reset to 0 before the frame header is written, so the blocks do not
  code `use_intrabc`. `allow_screen_content_tools` is not changed.
- The BV cost tables are filled by `svt_av2_fill_dv_costs()`
  (`avm_compat/av2/encoder/rd.c`) at the frame level and per superblock.

### Candidate injection

`generate_md_stage_0_cand()` (`mode_decision.c`) calls
`inject_intra_bc_candidates()` when `md_allow_intrabc` is set and
`av2_allow_intrabc()` (`recon_intra.h`) accepts the block (luma or shared
tree, both dimensions at most 64 except 64x64, and on inter frames not in an
intra region of extended SDP). On inter frames, the search is skipped when
`inter_skip_dist_th` is nonzero and the best ME or PME distortion per sample
of the block is below it.

`intra_bc_search()` (`mode_decision.c`):

1. **BV predictors.** `av2_find_mv_refs()` builds the reference BV stack.
   `av2_find_best_ref_mv_from_stack()` gives the starting BV `dv_ref`
   (rounded to integer). If it is zero, `svt_aom_find_ref_dv()` gives a
   default BV.
2. **Search zones.** The search loops over the global zone (intra frames with
   `allow_global_intrabc`) and the local zone (`allow_local_intrabc`), and
   for each over two directions:
   - global, above: the tile area above the current superblock row;
   - global, left: left of the current superblock, from the tile top to the
     bottom of the current superblock row;
   - local, above and left: the current superblock and the superblocks to
     its left that fit in the 4 x 64x64 local buffer, above or left of the
     block.
   Each zone gives an integer BV window (`mv_limits`).
3. **Hash search.** For square blocks with a width of at least
   `min_block_size_hash` (4x4 to 32x32 at all levels),
   `av2_intrabc_hash_search()` looks up the hash of the source block in the
   frame table and keeps the cheapest match (variance plus BV rate,
   `get_mvpred_var_cost()`) that passes `av2_is_dv_valid()` and lies in the
   window. Non-square blocks have no hash search.
4. **Full-pixel search.** On a hash miss, or also after a hash hit when
   `hash_hit_search` is nonzero, `av2_full_pixel_search()` runs a full-pixel
   search from `dv_ref`: the n-step diamond search (`NSTEP`) when `use_nstep`
   is 1, otherwise the MV search method of the frame (`NSTEP` in screen
   content pictures and at MRS and MR, `DIAMOND` in natural content pictures
   at M0 to M5, `NSTEP` in all intra). Only `NSTEP` is followed by an
   exhaustive mesh search with `mesh_patterns` (+-range full pels around the diamond
   result) when the residual variance exceeds `exhaustive_mesh_thresh`
   (scaled by the block size). The mesh is skipped when the diamond result
   is within `mesh_search_mv_diff_threshold` full pels of the start (0: never
   skipped for this reason). A 4-row block wider than `mesh_max_w_h4`, or a
   4-column block taller than `mesh_max_h_w4`, skips the mesh (diamond only).
   The result must pass `av2_is_dv_valid()`, and is dropped if it equals the
   hash BV. With `hash_hit_search` = 1, only the cheaper of the hash and the
   diamond/mesh BVs (by search cost) is kept; with 2, both are kept.
5. **Emit.** `ibc_emit_candidate()` picks the DRL predictor of the BV with
   `av2_pick_ref_bv()` (dropped if no predictor is in range) and adds the
   integer candidate. When the BV precision is active (`force_integer_mv` is
   0), `ibc_try_emit_subpel()` refines the BV to quarter-pel
   (`av2_refine_low_precision_intraBC_dv()`, or its `_lbd` version for 8-bit
   encodes) on the reconstruction,
   picks its predictor (`av2_pick_ref_bv_subpel()`) and adds it if it differs
   from the integer BV.
6. **Ranking.** Each searched BV (one per hash or diamond/mesh result, with
   its quarter-pel variant) is ranked by its search cost (1 = cheapest).
   `search_cands_level` keeps only the best 4 - `search_cands_level` of them
   (0: all).
7. **Predictor-only candidates.** Each valid nonzero entry of the BV stack
   (up to `max_bvp_drl_bits` + 1) that is not already a candidate is added
   with `intrabc_mode` = 1.

The hash table and the hash of the current block are computed on the source.
The match cost of the hash search and the diamond and mesh searches compare
the source block with the reconstruction of the current picture, at the bit
depth of the encode: the 8-bit source and recon for 8-bit encodes
(`av2_intrabc_hash_search_lbd()`, `av2_full_pixel_search_lbd()`), the
16-bit source and `recon_pic_16bit` for 10-bit encodes. The search
therefore uses the same samples that MD predicts the candidates from. The
source picture is the reference only if no reconstruction is available.

`inject_intra_bc_candidates()` turns each BV (at most 16) into a
`CAND_CLASS_4` candidate (`DC_PRED`, `INTRA_FRAME`, bilinear filter, BV, DRL
index, precision, `intrabc_mode`). `use_intrabc` is set for the luma tree
only; the chroma flag stays 0, as in the decoder. When
`av2_allow_intrabc_morph_pred()` is true, `ibc_morph_allowed()` accepts the
candidate for `morph_cands_level`, and `is_bv_valid_for_morph()` accepts
the BV, a second candidate with `morph_pred` = 1 is added.

### Mode decision

- IntraBC candidates follow the inter prediction path
  (`enc_inter_prediction.c`). The reference is the in-progress
  reconstruction of the current picture: the 8-bit recon for 8-bit encodes,
  the 16-bit recon for 10-bit encodes.
- The full-pel and sub-pel searches run on the reconstruction at the bit
  depth of the encode (`intra_bc_search()`, `mode_decision.c`). 8-bit
  encodes search at 8 bits, on the 8-bit recon and the 8-bit source, with
  8-bit versions of the hash and BV searches (`_lbd` functions in
  `hash_motion.c` and `mcomp2.c`, e.g.
  `av2_refine_low_precision_intraBC_dv_lbd()`). 10-bit encodes search on the
  16-bit recon and source.
- The full-pel searches check `av2_is_dv_valid()` at each position, as
  libavm does: the mesh search, the NSTEP diamond search and its cost list
  (`diamond_search_sad()`, `calc_int_sad_list()`, `mcomp2.c`). Invalid
  positions get the cost `INT_MAX`, so the search does not read samples of
  the reconstruction that are not final.
- **BVs into the current superblock.** MD does not reconstruct the blocks in
  the decoder order, so `av2_is_dv_valid()` (`mvref_common.h`) has an
  SVT-AV2 restriction: a local BV accepted by `av2_is_dv_in_local_range()`
  is only valid if its reference block ends in a superblock column to the
  left of the current one or in a superblock row above it, i.e. in a
  finished superblock. Every search result, sub-pel refinement
  (`is_sub_pel_bv_valid()`) and predictor-only candidate goes through this
  check, so no candidate reads samples of the current superblock that are
  not final. The restriction is lifted when `xd->ibc_cur_sb` is 1: then
  every BV accepted by `av2_is_dv_in_local_range()` is valid, including the
  coded blocks of the current superblock. `svt_aom_init_sb_data()`
  (`product_coding_loop.c`) sets `ibc_cur_sb` per superblock when the MD
  reconstruction is final: `allow_intrabc` and `allow_local_intrabc`,
  EncDec bypassed (`bypass_encdec`), PD pass 1, no fixed partition, a
  reconstruction buffer at the bit depth of the encode, and MD at the bit
  depth of the encode. Each block MD commits is then written to the
  reconstruction (`copy_blk_recon_to_recon_pic()`). EncDec is not bypassed
  up to M4 for 8-bit and up to M7 for 10-bit
  (`svt_aom_get_bypass_encdec_default()`), and up to M3 in all intra
  (`..._allintra()`), or when segmentation is on. So `ibc_cur_sb` is 0 at
  MRS to M3. It can be 1 at M5 in 8-bit random access and low delay encodes,
  and at M4 and M5 in all intra encodes.
- `md_update_all_neighbour_arrays_recursive()` restores the pseudo-coded
  mark (`av2_mark_block_as_pseudo_coded()`) of the sub-blocks that lie fully
  outside the picture, which a partition shape tested after the winning one
  may have cleared. The local range check reads these marks, and without
  this the encoder could choose a BV that the decoder finds invalid.
- Morph candidates are predicted with `apply_ibc_morph_pred()` /
  `apply_ibc_morph_pred_lbd()`, which call `av2_build_morph_pred()` /
  `av2_build_morph_pred_lbd()` (`avm_compat/av2/common/reconinter.c`).
- On inter frames, `CAND_CLASS_4` is exempt from the NIC pruning between the
  MD stages, so the IntraBC candidates reach the full RD stage (their count
  is capped by the class NIC).
- The rate is `intra_frame_mode_info_rate()` / `get_intrabc_info_rate()`
  (`rd_cost.c`): `use_intrabc`, `intrabc_mode`, the DRL index
  (`av2_get_intrabc_drl_idx_cost()`), the precision flag, the BV difference
  (`av2_intrabc_mv_bit_cost()`, which rounds the reference BV to the BV
  precision first, as `av2_encode_dv()` does) and `morph_pred`.
- FSC does not apply to IntraBC candidates as a mode, but their luma IDTX
  transform blocks use the FSC coefficient coder (see the
  [FSC appendix](Appendix-Forward-Skip-Coding.md)).
- `write_intrabc_info()` (`entropy_coding.c`) writes the block syntax.

### Control tokens/flags

There is no command line option for IntraBC level. The `-intrabc-mode`
option of the AV1-era documentation does not exist.

##### Table 1. Control tokens and flags for IntraBC.

| **Signal**                   | **Level / values**                      | **Description**                                                                                                                                                                                       | **Where set**                                                                                                                           |
| ---------------------------- | --------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------- |
| `--scm`                      | Command line, 0 to 2                    | Screen content mode. Inter pictures only use IntraBC when `sc_class1` = 1; I pictures also use it in natural content at MRS to M2 (all intra: M0 and M1). Forced to 0 for 4:2:2 and 4:4:4.            | `enc_settings.c`, `enc_handle.c`                                                                                                        |
| `intrabc_level`              | Picture, 0 to 5                         | Sets `IntrabcCtrls` (Table 2).                                                                                                                                                                        | `enc_mode_config.c: svt_aom_sig_deriv_multi_processes_default()`, `svt_aom_sig_deriv_multi_processes_allintra()`, `set_intrabc_level()` |
| `allow_intrabc`              | Frame, 0/1                              | `IntrabcCtrls.enabled`. Reset to 0 by the entropy coder when no block of a single-tile frame uses IntraBC.                                                                                            | `svt_aom_sig_deriv_multi_processes_default()` / `_allintra()`, `ec_process.c: reset_entropy_coding_picture()`                           |
| `allow_global_intrabc`       | Frame, 0/1                              | `allow_intrabc` in I pictures (all pictures in all intra), 0 in inter frames.                                                                                                                         | same as above                                                                                                                           |
| `allow_local_intrabc`        | Frame, 0/1                              | `allow_intrabc`.                                                                                                                                                                                      | same as above                                                                                                                           |
| `max_bvp_drl_bits`           | Frame, 3                                | Equal to `def_max_bvp_drl_bits` (3). Not changed per frame.                                                                                                                                           | `svt_aom_sig_deriv_multi_processes_default()` / `_allintra()`, `av2_fill_sequence_header_defaults()`                                    |
| `enable_intra_bawp`          | Frame, 0/1                              | Morph prediction allowed: `allow_intrabc && enable_bawp`.                                                                                                                                             | `svt_aom_sig_deriv_multi_processes_default()` / `_allintra()`                                                                           |
| `cur_frame_force_integer_mv` | Frame, 0                                | Always 0, so quarter-pel BVs are allowed.                                                                                                                                                             | `resource_coordination_process.c`                                                                                                       |
| `md_allow_intrabc`           | Block (MD context)                      | `allow_intrabc`, or 0 in PD pass 0.                                                                                                                                                                   | `svt_aom_sig_deriv_enc_dec_default()`                                                                                                   |
| `ibc_cur_sb`                 | Superblock (MD context, copied to `xd`) | Local BVs may point into the coded blocks of the current superblock. 0 at MRS to M3 (EncDec not bypassed). 1 when EncDec is bypassed (M5 in 8-bit random access / low delay, M4 and M5 in all intra). | `product_coding_loop.c: svt_aom_init_sb_data()`                                                                                         |

## 3. Optimization of the algorithm

The `IntrabcCtrls` fields (`pcs.h`):

- `max_block_size_hash`, `min_block_size_hash`: largest and smallest block
  sizes in the hash table and in the hash search (0 for the largest turns
  the hash off).
- `hash_hit_search`: after a hash hit, 0 stops; 1 also runs the diamond and
  mesh search and keeps the cheaper BV by search cost; 2 also runs it and
  keeps both.
- `use_nstep`: 1 forces the `NSTEP` full-pixel search (and so allows the
  mesh); 0 uses the MV search method of the frame (section 2).
- `mesh_max_w_h4`, `mesh_max_h_w4`: largest width of a 4-row block and
  largest height of a 4-column block that may run the mesh (32: all).
- `exhaustive_mesh_thresh`, `mesh_search_mv_diff_threshold`,
  `mesh_patterns`: mesh trigger, mesh skip, and mesh range and interval
  (section 2).
- `search_cands_level`: searched BVs sent to MD, ranked by search cost
  (0: all, 1, 2, 3: best 3, 2, 1).
- `morph_cands_level`: candidates that also get a morph copy (0: all; 1, 2:
  the best 2 or 1 searched BVs and the predictor-only candidates; 3:
  predictor-only candidates; 4: predictor-only candidates of DRL index 0
  and 1; 5: none).
- `inter_skip_dist_th`: skip the search on inter frames when the best ME or
  PME distortion per sample is below it (0: never skip).

##### Table 2. IntraBC levels (`set_intrabc_level()`).

| **Level** | **Hash sizes (min_block_size_hash to max_block_size_hash)** | **hash_hit_search** | **use_nstep** | **mesh_max_w_h4 / mesh_max_h_w4** | **mesh_patterns (range, interval)** | **mesh_search_mv_diff_threshold** | **inter_skip_dist_th** |
| --------- | ----------------------------------------------------------- | ------------------- | ------------- | --------------------------------- | ----------------------------------- | --------------------------------- | ---------------------- |
| 0         | IntraBC off                                                 |                     |               |                                   |                                     |                                   |                        |
| 1         | 4 to 32                                                     | 1                   | 1             | 32 / 32                           | (256, 1), (256, 1)                  | 0                                 | 0                      |
| 2         | 4 to 32                                                     | 0                   | 1             | 8 / 32                            | (128, 1), (128, 1)                  | 0                                 | 0                      |
| 3         | 4 to 32                                                     | 0                   | 0             | 8 / 32                            | (64, 1), (64, 1)                    | 16                                | 0                      |
| 4         | 4 to 32                                                     | 0                   | 0             | 8 / 32                            | (64, 1), (64, 1)                    | 16                                | 64                     |
| 5         | 4 to 32                                                     | 0                   | 0             | 8 / 32                            | (64, 1), (64, 1)                    | 16                                | 96                     |

All levels use `exhaustive_mesh_thresh` = 1 << 20, `search_cands_level` = 0
and `morph_cands_level` = 0. `inter_skip_dist_th` only applies to inter
frames. At levels 2 to 5, 4-row blocks wider than 8 (16x4 and wider) skip
the mesh.

##### Table 3. IntraBC level per supported preset.

| **Mode / picture**                                                     | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ---------------------------------------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access / low delay, screen content, I picture                   | 1       | 2      | 2      | 2      | 2      | 3      | 3      | 3      |
| Random access / low delay, screen content, inter picture, base layer   | 1       | 4      | 4      | 4      | 4      | 5      | 5      | 0      |
| Random access / low delay, screen content, inter picture, other layers | 1       | 5      | 5      | 0      | 0      | 0      | 0      | 0      |
| Random access / low delay, natural content, I picture                  | 2       | 2      | 2      | 3      | 3      | 0      | 0      | 0      |
| Random access / low delay, natural content, inter picture              | 0       | 0      | 0      | 0      | 0      | 0      | 0      | 0      |
| All intra (experimental), screen content                               | as M0   | as M0  | 2      | 3      | 3      | 3      | 3      | 3      |
| All intra (experimental), natural content                              | as M0   | as M0  | 3      | 3      | 0      | 0      | 0      | 0      |

Screen content pictures are those with `sc_class1` = 1. In all intra, MRS and
MR are mapped to M0 (`enc_handle.c`), so level 1 is not used. 4:2:2 and 4:4:4
encodes do not use IntraBC yet: `pd_process.c` clears `IntrabcCtrls.enabled`,
the IntraBC frame flags and `enable_intra_bawp` after the levels
(`CHKN_UV422_TEMP`), and the encoder forces `--scm 0`.

##### Table 4. Morph prediction per supported preset.

| **Mode**                                  | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| ----------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access / low delay (`enable_bawp`) | 1       | 1      | 1      | 1      | 1      | 1      | 0      | 0      |
| All intra                                 | 0       | 0      | 0      | 0      | 0      | 0      | 0      | 0      |

Morph prediction is only used in intra frames with IntraBC on. `enable_bawp`
comes from `svt_aom_get_bawp_level_default()` (random access / low delay)
or `svt_aom_get_bawp_level_allintra()` (all intra, always 0).

The levels do not depend on the bit depth. 10-bit encodes search and predict
on the 16-bit reconstruction, 8-bit encodes on the 8-bit reconstruction.

## 4. Signaling

| **Syntax element**                                                                   | **Level**                                                                                  | **Value written by SVT-AV2**                                                 |
| ------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------ | ---------------------------------------------------------------------------- |
| `seq_max_bvp_drl_bits_minus_1`                                                       | Sequence                                                                                   | 2 (`def_max_bvp_drl_bits` = 3, up to 4 BV predictors)                        |
| `allow_frame_max_bvp_drl_bits`                                                       | Sequence                                                                                   | 0                                                                            |
| `enable_bawp`                                                                        | Sequence                                                                                   | 1 at MRS to M3 (random access / low delay), else 0                           |
| `seq_choose_screen_content_tools`, `seq_choose_integer_mv`                           | Sequence ([5.4.7](https://av2.aomedia.org/v1.0.0/index.html#sequence_scc_config_syntax))   | 1, 1                                                                         |
| `allow_screen_content_tools`, `force_integer_mv`                                     | Frame ([5.18.3.3](https://av2.aomedia.org/v1.0.0/index.html#screen_content_params_syntax)) | `palette_level != 0 \|\| allow_intrabc`; 0                                   |
| `allow_intrabc`                                                                      | Frame ([5.18.3.4](https://av2.aomedia.org/v1.0.0/index.html#intrabc_params_syntax))        | `intrabc_level != 0`, or 0 when no block of a single-tile frame uses IntraBC |
| `allow_global_intrabc`, `allow_local_intrabc`                                        | Frame (intra frames only, when `allow_intrabc` is 1)                                       | 1, 1 (inter frames infer 0, 1)                                               |
| `use_intrabc`                                                                        | Block ([5.20.5.3](https://av2.aomedia.org/v1.0.0/index.html#intra_frame_mode_info_syntax)) | From MD                                                                      |
| `intrabc_mode`, `intrabc_drl_mode`, `intrabc_precision`, BV difference, `morph_pred` | Block ([5.20.5.4](https://av2.aomedia.org/v1.0.0/index.html#read_intra_bc_syntax))         | From MD                                                                      |

The frame syntax is written by `write_screen_content_params()` and
`write_intrabc_params()` (`avm_bitstream.c`). No `change_bvp_drl` is written
because `allow_frame_max_bvp_drl_bits` is 0.

## 5. Code provenance

| **SVT-AV2 file / function**                                                                                                                                                                                                                  | **Origin**                                                                                                                                                                                                                                                                                                       |
| -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Source/Lib/Codec/avm_compat/av2/encoder/mcomp2.c`: `av2_intrabc_hash_search()`, `av2_full_pixel_search()`, `av2_pick_ref_bv()`, `av2_refine_low_precision_intraBC_dv()`, `av2_intrabc_mv_bit_cost()`, `av2_get_intrabc_drl_idx_cost()`      | libavm `av2/encoder/mcomp.c`. The 8-bit (`_lbd`) versions are SVT-AV2 additions. SVT-AV2 changes: `prune_mesh_search` (`mesh_search_mv_diff_threshold`) also applies to IntraBC; `av2_intrabc_mv_bit_cost()` rounds the reference BV to the BV precision, as `av2_encode_dv()` does.                             |
| `Source/Lib/Codec/avm_compat/av2/encoder/rdopt.c: av2_pick_ref_bv_subpel()`                                                                                                                                                                  | libavm `av2/encoder/rdopt.c`                                                                                                                                                                                                                                                                                     |
| `Source/Lib/Codec/avm_compat/av2/encoder/hash_motion.c`, `hash_motion.h`, `hash.c`, `hash.h`                                                                                                                                                 | libavm `av2/encoder/hash_motion.*`, `hash.*`; the 8-bit (`_lbd`) versions are SVT-AV2 additions                                                                                                                                                                                                                  |
| `Source/Lib/Codec/avm_compat/av2/common/mvref_common.c`, `mvref_common.h` (`av2_find_mv_refs()`, `av2_is_dv_valid()`, `av2_is_dv_in_local_range()`, `is_bv_valid_for_morph()`)                                                               | libavm `av2/common/mvref_common.*`. SVT-AV2 change in `av2_is_dv_valid()`: local BVs restricted to finished superblocks unless `xd->ibc_cur_sb` (encoder-only field added to `MACROBLOCKD` in `blockd.h`).                                                                                                       |
| `Source/Lib/Codec/avm_compat/av2/encoder/encodemv.c: av2_find_best_ref_mv_from_stack()`                                                                                                                                                      | libavm `av2/encoder/encodemv.c`                                                                                                                                                                                                                                                                                  |
| `Source/Lib/Codec/avm_compat/av2/common/reconinter.c`: `av2_build_morph_pred()`, `is_intraBC_bv_precision_active()`                                                                                                                          | libavm `av2/common/reconinter.c`; `av2_build_morph_pred_lbd()` is an SVT-AV2 addition                                                                                                                                                                                                                            |
| `Source/Lib/Codec/avm_compat/av2/encoder/rd.c: svt_av2_fill_dv_costs()`                                                                                                                                                                      | libavm `av2/encoder/rd.c` (`av2_fill_dv_costs()`)                                                                                                                                                                                                                                                                |
| `Source/Lib/Codec/entropy_coding.c: write_intrabc_info()`, `avm_bitstream.c: write_intrabc_params()`, `write_screen_content_params()`                                                                                                        | Ported from libavm `av2/encoder/bitstream.c`                                                                                                                                                                                                                                                                     |
| `Source/Lib/Codec/mode_decision.c`: `intra_bc_search()`, `inject_intra_bc_candidates()`, `ibc_pick_ref_bv()`, `ibc_pick_subpel_candidate()`, `ibc_emit_candidate()`, `ibc_morph_allowed()`                                                   | SVT-AV2 original, built on the SVT-AV1 IntraBC search structure (zones x directions, hash then diamond) and calling the libavm functions above. The search on the reconstruction, `hash_hit_search`, the sub-8x8 mesh limits, and the candidate ranking (`search_cands_level`, `morph_cands_level`) are SVT-AV2. |
| `Source/Lib/Codec/md_config_process.c: generate_ibc_data()`                                                                                                                                                                                  | SVT-AV1 function, rewritten for the libavm hash functions                                                                                                                                                                                                                                                        |
| `Source/Lib/Codec/enc_inter_prediction.c: apply_ibc_morph_pred*()`                                                                                                                                                                           | SVT-AV2 original                                                                                                                                                                                                                                                                                                 |
| `Source/Lib/Codec/product_coding_loop.c`: `ibc_cur_sb` in `svt_aom_init_sb_data()`, the per-block copy in `copy_blk_recon_to_recon_pic()` / `update_ctx_na_from_blk()`, the pseudo-coded fix in `md_update_all_neighbour_arrays_recursive()` | SVT-AV2 original                                                                                                                                                                                                                                                                                                 |
| `Source/Lib/Codec/ec_process.c: reset_entropy_coding_picture()` (reset of `allow_intrabc` when unused)                                                                                                                                       | SVT-AV2 original                                                                                                                                                                                                                                                                                                 |
| `Source/Lib/Codec/inter_prediction.c: svt_aom_find_ref_dv()`, `av1me.c: svt_av2_set_mv_search_range()`                                                                                                                                       | SVT-AV1                                                                                                                                                                                                                                                                                                          |
| `Source/Lib/Codec/rd_cost.c: get_intrabc_info_rate()`                                                                                                                                                                                        | SVT-AV2 code following `read_intrabc_info()` and the libavm IntraBC rate terms                                                                                                                                                                                                                                   |
| `Source/Lib/Codec/enc_mode_config.c: set_intrabc_level()`                                                                                                                                                                                    | SVT-AV1 framework; the levels, the controls added for AV2 (`min_block_size_hash`, `hash_hit_search`, `mesh_max_w_h4`, `mesh_max_h_w4`, `search_cands_level`, `morph_cands_level`, `inter_skip_dist_th`) and the AV2 frame flags set after it are SVT-AV2                                                         |

## Notes

- IntraBC is used in screen content pictures (`sc_class1` = 1), and in the
  I pictures of natural content at MRS to M2 (level 2 at MRS to M0, level 3
  at M1 and M2; all intra: M0 and M1, level 3).
- Inter frame IntraBC (local only) is searched in all inter pictures at MRS
  to M0, and in base layer inter pictures only at M1 to M4. At M5 only I
  pictures use IntraBC.
- At MRS to M3, local BVs never point into the current superblock
  (`ibc_cur_sb` = 0).
- 4:2:2 and 4:4:4 encodes do not use IntraBC yet (section 3).
- The AV1-era figures of this appendix (256-pixel delay, call graph) do not
  describe AV2 and were removed.

## References

- [AV2 specification v1.0.0][spec]
- libavm (AV2 reference software): https://github.com/AOMediaCodec/avm,
  tag v1.0.0

[spec]: https://av2.aomedia.org/v1.0.0/index.html
