[Top level](../README.md)

# Entropy Coding

## 1. Description of the algorithm

### 1.1 Arithmetic coding with adaptive CDFs

AV2 codes almost every syntax element of the tile data with a multi-symbol
arithmetic (range) coder. Each element is coded with a cumulative distribution
function (CDF) of 15-bit probabilities chosen by a context. After each symbol,
the CDF adapts towards the coded value. The adaptation rate depends on how many
times the CDF has been used: each CDF keeps a counter (up to 32) and the rate
changes when the counter passes 15 and 31, so a CDF adapts fast at the start
of a tile and more slowly later. Elements with a flat distribution (most
coefficient signs, the extra bits of large values) are coded as bypass bits
with probability 1/2. See the AV2 specification,
[symbol decoding process](https://av2.aomedia.org/v1.0.0/index.html#symbol_decoding_process).

### 1.2 CDF initialization and saving

Each tile starts from the same CDFs:

- **Default CDFs** when the frame has no primary reference frame (intra
  frames) or when cross-frame CDF initialization is disabled.
- **Saved CDFs of the primary reference frame** otherwise. The primary
  reference frame is derived by the decoder from the reference q-indexes
  (`choose_primary_secondary_ref_frame()` in the specification): the reference
  with the closest q-index wins, ties are broken by distance. A secondary
  reference is derived the same way.

At the end of the frame, the decoder saves the CDFs of the frame for later
frames that use it as primary reference.

### 1.3 CDF averaging

The sequence header has two flags
([semantics](https://av2.aomedia.org/v1.0.0/index.html#general_sequence_header_obu_semantics)):

- `enable_avg_cdf` = 1: the CDFs are based on an average.
- `avg_cdf_type`:
  - 0: at the start of a frame, the CDFs loaded from the primary reference are
    blended with the CDFs saved for the secondary reference (`blend_cdfs()`),
    with weights 7:1.
  - 1: at the end of a frame, the saved CDFs are the average of the final CDFs
    of up to 8 tiles, instead of the CDFs of one tile.

When `enable_avg_cdf` is 0 or `avg_cdf_type` is 0, multi-tile frames signal
`context_update_tile_id`: the tile whose final CDFs are saved.

### 1.4 Coefficient coding

A transform block is coded as follows
([coefficients syntax](https://av2.aomedia.org/v1.0.0/index.html#coefficients_syntax)):

1. `all_zero`: the block has no non-zero coefficient. Its context comes from
   the neighboring transform blocks (`txb_skip_ctx`); for V it also depends on
   whether U had coefficients.
2. The end of block (EOB): a class (`eob_pt_16` ... `eob_pt_1024`, depending
   on the block size), then `eob_extra` and bypass `eob_extra_bit`s.
3. The transform type (luma) or the cross-component transform type
   (`cctx_type`, U), and the secondary transform set/type when allowed.
4. The coefficient levels, in reverse scan order from the EOB:
   - `coeff_base_eob` for the last coefficient, `coeff_base` for the others,
     with contexts from the already coded neighbors. The low-frequency region
     uses its own CDFs and more base levels (`coeff_base_lf`).
   - With trellis coded quantization (TCQ), the luma base-level CDF also
     depends on the TCQ state.
   - `coeff_br` codes the base range above the base levels.
   - With parity hiding, the DC level parity is hidden in the sum of the other
     levels (`coeff_base_ph`).
5. Signs and remainders: the DC sign is context coded (luma), the other signs
   are bypass bits; levels above the base range use an adaptive Golomb-Rice
   code.

Forward skip coding (FSC) blocks code the beginning of block (BOB) instead of
the EOB, with their own CDFs (`coeff_base_bob`, `coeff_base_idtx`,
`coeff_br_idtx`); see [Appendix-Forward-Skip-Coding.md](Appendix-Forward-Skip-Coding.md).

## 2. Implementation of the algorithm

### 2.1 Bitstream and OBU writing

The Entropy Coding process codes the tiles; the Packetization process
assembles the OBUs of each frame and the temporal units
(`packetization_process.c`). The OBU writers are in `avm_bitstream.c`.

##### Table 1. OBUs emitted by SVT-AV2.

| **OBU**                               | **When**                                                                                     | **Function**                                     |
| ------------------------------------- | -------------------------------------------------------------------------------------------- | ------------------------------------------------ |
| `OBU_TEMPORAL_DELIMITER`              | Before every frame (one temporal unit per frame, `USE_IMPLICIT_OUTPUT`).                     | `svt_avm_encode_td()`                            |
| `OBU_SEQUENCE_HEADER`                 | Before every key frame.                                                                      | `svt_avm_encode_sps()`                           |
| `OBU_CLOSED_LOOP_KEY`                 | Key frames (frame header and tile data).                                                     | `svt_avm_write_frame_obu()`                      |
| `OBU_REGULAR_TILE_GROUP`              | Inter frames (frame header and tile data).                                                   | `svt_avm_write_frame_obu()`                      |
| `OBU_REGULAR_TIP` / `OBU_LEADING_TIP` | Frames coded as a TIP output frame (`TIP_FRAME_AS_OUTPUT`): frame header only, no tile data. | `svt_avm_write_frame_obu()`                      |
| Metadata OBU                          | Never. Metadata attached to input pictures through the API is dropped with a warning.        | `entropy_coding.c: svt_aom_write_metadata_av1()` |

Notes:

- Each OBU is written as `leb128(OBU size)`, the 1-byte OBU header (5-bit
  type, 2-bit temporal id, no extension) and the payload: the length-delimited
  format of [Annex B](https://av2.aomedia.org/v1.0.0/index.html) of the AV2
  specification. Sizes are inserted after the payload is written
  (`obu_mem_move_avm()`, `write_uleb_obu_size_avm()`).
- The frame header is part of the tile group OBU (`write_tilegroup_header()`).
  All tiles of a frame go into one tile group; each tile except the last is
  preceded by its size (`tile_size_bytes_minus_1 + 1` bytes).
- No show-existing frame (SEF) OBU is emitted: frames coded ahead of their
  display position are marked `implicit_output_frame` = 1. The SEF path of
  `svt_avm_write_frame_obu()` is compiled out with `USE_IMPLICIT_OUTPUT`.
- A content interpretation OBU follows the sequence header of every key frame
  when a color description or a chroma sample position is configured
  (`svt_avm_encode_ci()`). Scan type, aspect ratio and timing are not signaled.
- HDR metadata options are rejected (`--mastering-display`,
  `--content-light`).
  Metadata attached to input pictures through the API (for example ITU-T T.35)
  is dropped with a warning: `svt_aom_write_metadata_av1()` wrote AV1-style
  metadata OBUs, which are not valid in an AV2 stream.

### 2.2 Entropy Coding process

`ec_process.c: svt_aom_entropy_coding_kernel()` codes each tile independently:

1. Initialize the tile CDFs (`ec->fc`): default CDFs
   (`svt_av2_set_default_frame_contexts()`) when `primary_ref_frame` is
   `PRIMARY_REF_NONE` or cross-frame contexts are disabled; otherwise a copy
   of `frame_context` from the reference object of the primary reference,
   blended with the secondary reference when CDF averaging type 0 is on
   (`get_secondary_reference_frame_idx()`,
   `avg_primary_secondary_references()`, `svt_av2_avg_cdf_symbols()`).
2. Start the coder (`avm_start_encode()`) with `allow_update_cdf` = 1
   (`disable_cdf_update` is 0).
3. Code the superblocks of the tile (`entropy_coding.c:
   svt_avm_write_modes_sb()`): partition, mode info (`write_mbmi_b()`), and
   transform blocks (`write_tokens_b()`, `av2_write_coeffs_txb_facade()`).
4. Stop the coder (`avm_stop_encode()`).

With the primary reference frame search (section 2.3), steps 1-4 run once per
candidate primary reference for each tile (`pri_ref_search_code_tile()`), and
once more for every tile after the selection (`pri_ref_search_finalize()`).

When all tiles are done, the TIP output decision is finalized
(`svt_av2_finalize_tip_mode()`), the CDF symbol counters are reset
(`svt_av2_reset_cdf_symbol_counters()`), and the CDFs of the last tile are
stored in the reference object (`ref->frame_context`) for frames that will use
this frame as primary reference.

<!-- REVIEW: ec_process.c saves the CDFs of the last tile (ec_info[tile_cnt - 1]), while write_tile_info() in avm_bitstream.c signals context_update_tile_id = 0 for multi-tile frames when CDF averaging type 1 is off. Per the specification, the decoder saves the CDFs of tile context_update_tile_id. Confirm that these match for multi-tile encodes. -->

### 2.3 Primary reference frame and frame contexts

- `md_config_process.c: set_primary_ref_frame()` runs in the Mode Decision
  Configuration process, after rate control, because the derivation depends on
  the frame q-index. It calls `choose_primary_secondary_ref_frame()` (AVM).
  A recode re-derives it from the new q-index (`mdc_init_qp_update()`).
  Mode decision builds its rate tables from this derived primary reference
  (section 2.5).
- **Primary reference frame search** (`pri_ref_search`, on for random access
  and low delay at MRS to M3, off at M4 and M5 and for all intra and rtc;
  `ec_process.c`). For each inter
  frame that has a primary reference and cross-frame contexts, every tile is
  coded once from the frame context of each candidate reference (without the
  secondary-reference blend, as in libavm). The candidates are the active
  references that are inter frames, not restricted, and not the BRU update
  reference (`is_pri_ref_cand()`). `pri_ref_search_finalize()` picks the
  candidate with the fewest bits over all tiles, counting `PRIMARY_REF_BITS`
  for a candidate other than the derived one; ties keep the derived
  reference. When the pick differs from the derived reference,
  `signal_primary_ref_frame` is 1 and the index is signaled. The tiles are
  then coded a final time from the selected context, blended with the
  secondary reference. Bridge frames skip the search. The per-block side
  effects of coding (average q-index, palette buffers, partition trees) are
  applied only in the final pass (`pri_ref_cand_pass`). The search is ported
  from libavm `encode_frame_to_data_rate()`; it codes each tile up to
  `num_total_refs` + 1 times.
- `cross_frame_context` is `CROSS_FRAME_CONTEXT_FORWARD`
  (`resource_coordination_process.c`). Since the primary reference is only
  known after rate control, the Picture Manager waits until the frame contexts
  of all references of an inter frame are available
  (`pic_manager_process.c`). This dependency on the entropy coding of the
  references limits the parallelism between frames.

### 2.4 Coefficient writing

`av2_write_coeffs_txb_facade()` (`entropy_coding.c`) prepares the contexts
of a transform block (`get_txb_ctx()`: `txb_skip_ctx`, `dc_sign_ctx`) and
calls the AVM writers in `avm_compat/av2/encoder/encodetxb.c`:

| **Function**                  | **Codes**                                                                                                                                                                       |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `av2_write_sig_txtype()`      | `all_zero`, EOB or BOB (`code_eob()`), transform type (`av2_write_tx_type()`), `cctx_type`.                                                                                     |
| `av2_write_coeffs_txb()`      | Secondary transform type, base levels and base range with TCQ-state and low-frequency contexts, parity hiding, signs, high range (`write_high_range()`, `write_adaptive_hr()`). |
| `av2_write_coeffs_txb_skip()` | FSC blocks (luma IDTX with `fsc_mode`, and inter/IntraBC luma IDTX when FSC is enabled).                                                                                        |

After the block, the cumulative level (`av2_get_txb_entropy_context()`) is
written into the above/left entropy contexts for the next blocks.

The quantized coefficients, EOB and BOB come from EncDec
(`coding_loop.c: record_block_coeffs()`,
`av2_update_and_record_txb_context()`), so the entropy coder only writes.

### 2.5 Rate estimation in mode decision

Mode decision needs the rate of each candidate. SVT-AV2 estimates it from cost
tables derived from CDFs:

- **Frame start.** `md_config_process.c: init_frame_rate_tables()` builds the
  frame CDFs the way the decoder will (default, or primary reference blended
  with the secondary reference) into `md_frame_context`, then fills the cost
  tables: mode costs (`svt_av2_fill_mode_rates()`), restoration costs
  (`svt_av2_fill_lr_rates()`), MV costs (`svt_av2_fill_mv_costs()`), IntraBC
  vector costs (`svt_av2_fill_dv_costs()`) and coefficient costs
  (`svt_av2_fill_coeff_costs()`), all in `avm_compat/av2/encoder/rd.c`.
  `svt_av2_fill_mv_costs()` skips the rebuild when the MV CDFs and the MV
  precisions are the same as at its last build. Without per-block MV
  precision, it builds only the table of the frame precision.
- **Per-superblock update** (`update_cdf_level` 1). EncDec keeps one CDF set
  per superblock (`pcs->ec_ctx_array`). Each coded block updates it with the
  final decisions (`coding_loop.c: svt_aom_update_stats()` calling the AVM
  `update_stats()` and `av2_update_txfm_stats()` in `cdf_update.c`, and the
  coefficient CDFs through `av2_update_and_record_txb_context()`). At the
  start of each superblock, `enc_dec_process.c: update_sb_cdf_and_rate_est()`
  takes the CDFs of the left superblock, averages them with the above-right
  superblock (weights 3:1, `svt_av2_avg_cdf_symbols()`), or restores the row
  context at the first column, and refreshes the mode/MV costs (`update_se`)
  and the coefficient costs (`update_coef`). These per-superblock CDFs are an
  encoder-side approximation that allows superblocks to be processed in
  parallel; they are not the normative CDFs of the entropy coder.
- **No update** (`update_cdf_level` 0). The frame-start tables are used for
  the whole frame.

Rates are computed with the cost tables:

- **Coefficients** (`USE_AV2_COEFF_COST` = 1, `svt_av2_debug_macros.h`):
  the coding functions of `avm_compat/av2/encoder/encodemb.c` compute the
  rate of each transform block with the AVM `av2_cost_coeffs_txb()`
  (`encodetxb.c`), or take it from the AVM RDOQ (`av2_optimize_b()`,
  `USE_AV2_RDOQ`), which uses the same costs. The rates are accumulated per
  plane in `x->svt_rdoq_rate[]`. The same model covers all-zero blocks, TCQ,
  parity hiding, and FSC blocks (`warehouse_efficients_txb_skip()`). The
  SVT-AV1 coefficient rate path (`svt_av2_cost_coeffs_txb()`,
  `av1_cost_skip_txb()`) was removed.
- **Mode information**: `rd_cost.c: svt_av2_fast_rate()` adds the costs of the
  mode syntax (`intra_frame_mode_info_rate()`,
  `inter_frame_mode_info_rate()`); `svt_aom_full_cost()` adds the coefficient
  rate and the `skip_txfm` rate. `get_tip_output_rate()` (`avm_bitstream.c`)
  measures the size of a TIP output frame header.

`CDF_MD_EC_DBG` (debug macro, off) compares the CDFs seen by mode decision and
by the entropy coder block by block (`--lp 1`, one tile).

### Control tokens/flags

No command line option controls entropy coding.

##### Table 2. Control flags.

| **Flag**             | **Level** | **Description**                                                                                                                                                                       |
| -------------------- | --------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| enable_avg_cdf       | Sequence  | CDF averaging on/off (`svt_aom_get_avg_cdf_level()`).                                                                                                                                 |
| avg_cdf_type         | Sequence  | 0: blend primary and secondary reference CDFs. 1: average the tile CDFs (used only with `single_picture_header_flag`).                                                                |
| cross_frame_context  | Frame     | Always `CROSS_FRAME_CONTEXT_FORWARD`.                                                                                                                                                 |
| disable_cdf_update   | Frame     | Always 0 (CDFs adapt), except for BRU-inactive or bridge frames (not produced by SVT-AV2).                                                                                            |
| primary_ref_frame    | Frame     | Derived (`set_primary_ref_frame()`), then searched at entropy coding (`pri_ref_search`). Signaled only when the search picks another reference.                                       |
| pri_ref_search       | Picture   | 1: code the tiles once per candidate primary reference and keep the smallest (random access and low delay, MRS to M3). 0: use the derived primary reference (M4, M5, all intra, rtc). |
| cdf_ctrl.update_se   | Picture   | Update the mode decision CDFs and the mode/MV cost tables per superblock.                                                                                                             |
| cdf_ctrl.update_coef | Picture   | Update the coefficient CDFs and cost tables per superblock.                                                                                                                           |
| USE_AV2_COEFF_COST   | Build     | 1: AVM coefficient cost model in mode decision (default).                                                                                                                             |

## 3. Optimization of the algorithm

##### Table 3. Levels at the supported presets.

| **Preset** | **enable_avg_cdf (avg_cdf_level)** | **update_cdf_level (RA, LD)**                         | **update_cdf_level (all intra)** | **pri_ref_search (RA, LD)** |
| ---------- | ---------------------------------- | ----------------------------------------------------- | -------------------------------- | --------------------------- |
| MRS        | 1                                  | 1                                                     | - (mapped to M0)                 | 1                           |
| MR         | 1                                  | 1                                                     | - (mapped to M0)                 | 1                           |
| M0         | 1                                  | 1                                                     | 1                                | 1                           |
| M1         | 1                                  | 1                                                     | 1                                | 1                           |
| M2         | 1                                  | 1                                                     | 1                                | 1                           |
| M3         | 1                                  | 1                                                     | 1                                | 1                           |
| M4         | 1                                  | 0 (1 at 4K and above, and on screen content pictures) | 0                                | 0                           |
| M5         | 1                                  | 0 (1 at 4K and above, and on screen content pictures) | 0                                | 0                           |

Presets above M5 are mapped to M5 (all intra: MRS and MR to M0, above M9 to M9).

`svt_aom_get_avg_cdf_level()` and `svt_aom_get_update_cdf_level_default()` /
`svt_aom_get_update_cdf_level_allintra()` are in `enc_mode_config.c`.
`pri_ref_search` is set in `svt_aom_sig_deriv_mode_decision_config_default()`. When
`enable_avg_cdf` is 1, SVT-AV2 uses `avg_cdf_type` 0, except for single picture
headers, which require `enable_avg_cdf` = 1 and `avg_cdf_type` = 1.
`update_cdf_level` 1 sets both `update_se` and `update_coef`; level 0 clears
both (`set_cdf_controls()`).

## 4. Signaling

- Sequence header: `enable_avg_cdf`, and `avg_cdf_type` when
  `enable_avg_cdf` is 1 (not written with `single_picture_header_flag`).
- Frame header (inter frames): `signal_primary_ref_frame` (1 when the primary
  reference frame search picked a reference other than the derived one,
  followed by its index), the cross-frame context flag (`cross_frame_context` disabled = 0), and
  `disable_cdf_update` = 0.
- Tile info: `context_update_tile_id` (written as 0) for multi-tile frames
  when tile CDF averaging (`avg_cdf_type` 1) is not used.

## 5. Code provenance

- Ported from libavm (vendored in `Source/Lib/Codec/avm_compat/`):
  - The arithmetic coder and CDF adaptation (`avm_dsp/entenc.c`,
    `bitwriter.h`, `prob.h`), the default CDF tables
    (`av2/common/entropy_inits_*.h`), and the CDF averaging
    (`svt_av2_avg_cdf_symbols()`, `avg_primary_secondary_references()`).
  - The primary/secondary reference derivation
    (`choose_primary_secondary_ref_frame()`, `pred_common.c`), and the
    primary reference frame search (libavm `encode_frame_to_data_rate()`,
    adapted to the per-tile SVT entropy coding in `ec_process.c`).
  - The coefficient writers and the coefficient cost model (`encodetxb.c`),
    the CDF update functions (`cdf_update.c`, from AVM
    `encodeframe_utils.c`), and the cost table builders (`rd.c`).
  - The sequence header, frame header and tile group writers in
    `avm_bitstream.c` (ported from AVM `bitstream.c`).
- SVT-AV1 heritage: the Entropy Coding and Packetization processes, the
  per-tile threading, and the per-superblock CDF propagation in EncDec with
  left/above-right averaging.
- SVT-AV2 original: the bridge between the SVT block data and the AVM
  writers (`av2_write_coeffs_txb_facade()`), the per-superblock MD CDF update flow
  (`svt_aom_update_stats()`, `update_sb_cdf_and_rate_est()`), the direct
  length-delimited OBU framing, and the one-temporal-unit-per-frame output
  with implicit output frames.

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.
