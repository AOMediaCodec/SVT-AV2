[Top level](../README.md)

# Guided Detail Filter (GDF) Appendix

## 1. Description of the algorithm

The guided detail filter (GDF) is an AV2 luma-only in-loop filter. It is part
of the loop restoration process and applies after the restoration filters of
the same block
([7.20.1](https://av2.aomedia.org/v1.0.0/index.html#loop_restore_block_process),
[7.20.5](https://av2.aomedia.org/v1.0.0/index.html#apply_gdf_filter_process)).
GDF predicts the coding error of each luma sample from a guide frame with a
fixed, trained model, and adds a scaled correction to the output of loop
restoration.

**Guide samples.** GDF reads its input like loop restoration does: luma after
CDEF and CCSO inside the current 64-row stripe, and deblocked luma outside the
stripe
([7.20.2](https://av2.aomedia.org/v1.0.0/index.html#get_source_sample_process)).
GDF runs even when loop restoration is off for the frame
([7.20](https://av2.aomedia.org/v1.0.0/index.html#loop_restoration_process)).

For each 4x4 luma unit:

1. **Gradients.** For each sample, a Laplacian (`|2b - a - c|`) is computed in
   4 directions: vertical, horizontal and the two diagonals.
2. **Classes.** Each 2x2 group gets one of 4 classes, from the sum of the
   gradients over a 4x4 window: vertical vs horizontal, and diagonal vs
   anti-diagonal.
3. **Features.** Each sample has 22 features:
    - 18 clipped sums of the differences between the sample and pairs of
      opposite neighbors (`Gdf_Coords`), clipped by `Gdf_Alpha`;
    - 4 gradient sums, capped by `Gdf_Alpha`.
4. **Model.** The features are combined with the weights `Gdf_Weight` and the
   biases `Gdf_Bias` into 3 indices, which address an error table
   (`Gdf_Intra_Error` or `Gdf_Inter_Error`).
5. **Correction.** The error read from the table, multiplied by
   `GdfPixScale = 1 + gdf_pic_scale_idx`, is added to the loop restoration
   output.

The model tables are selected by two indices:

- **`qpIdx`**, from `base_q_idx` (corrected for the bit depth) plus
  `gdf_pic_qc_idx`;
- **`refDstIdx`**, 0 for intra frames and 1 to 5 for inter frames, from the
  largest distance to the first two references.

**Block control.** GDF is enabled per frame (`gdf_frame_enable`)
([5.18.7.9](https://av2.aomedia.org/v1.0.0/index.html#gdf_params_syntax)).
With `gdf_per_block`, a `use_gdf` flag is coded per GDF block
([5.20.10.3](https://av2.aomedia.org/v1.0.0/index.html#read_gdf_syntax)). The
GDF block size is the superblock size when `gdf_unit_matches_sb_size` is 1.
Otherwise it is `max(SB size, 128)`, or 64 with 64x64 superblocks when the tile
layout requires it. `gdf_per_block` is present only when the frame is larger
than one GDF block, or when there are several tiles and loop filtering across
tiles is disabled.

## 2. Implementation of the algorithm

### Process and data flow

GDF runs in the restoration process (`rest_process.c: svt_aom_rest_kernel_iter()`).
The restoration segments only count the CDEF tasks. When all segments of a
picture are counted, the thread that counted the last one runs loop
restoration and GDF on the whole picture. GDF is single-threaded per picture,
and several pictures can run in parallel.

LR and GDF are gated separately: LR on `pcs->enable_restoration`, GDF on the
sequence flag `enable_gdf` (except on a picture coded as TIP output without a
normal encode, TIP-first, see [Appendix-TIP.md](Appendix-TIP.md)). When either
one runs, the steps are:

1. `enc_rest.c: svt_aom_lr_build_shadows()` builds the 16-bit copies of the
   post-CDEF/CCSO recon and of the source, which LR and GDF share.
2. `enc_gdf.c: svt_av2_gdf_prepare()`, before loop restoration:
    - `gdf.c: init_gdf()` sets the GDF block size, the block count and the
      stripe layout for the frame;
    - `gdf.c: gdf_copy_guided_frame()` copies the luma into the padded guide
      buffer (`gdf_info.inp_ptr`).

   This matches the AVM order, where the guide is captured right after CDEF
   and CCSO.
3. Loop restoration search and apply (see
   [Restoration Filter Appendix](Appendix-Restoration-Filter.md)).
4. `enc_gdf.c: svt_av2_gdf_search()` runs `gdf.c: gdf_optimizer()` against
   the source. The recon is the restored luma copy. The stripe boundaries
   saved after DLF and CDEF are passed in through `gdf_bridge_boundaries()`.
   The GDF search always sees the output of the previous filters, also on
   non-reference pictures: the CDEF process applies CDEF whenever the
   sequence enables GDF, and the restoration process applies LR whenever it
   runs GDF (see the CDEF and Restoration appendices).
5. `enc_gdf.c: svt_av2_gdf_frame()` applies `gdf.c: gdf_filter_frame()` to the
   luma copy and writes it back to the recon picture. It is skipped when
   nothing reads the recon: the picture is not a reference, recon output and
   statistics are off, and TIP direct output is not possible. The guide buffer
   is freed in all cases.

GDF is skipped (`gdf_mode` = 0) when `gdf_ctrls.enabled` is 0, or for frames
where AVM also skips it (BRU-inactive, bridge or all-lossless frames).

### Search

`gdf_optimizer()` processes the frame by GDF block and by stripe unit, with
the same 64-row stripes (offset by 8 rows) as loop restoration. For each unit:

- `gdf_set_lap_and_cls_unit()` computes the gradients and classes once.
- For each model candidate `qp_idx` (an offset from the model base
  `gdf_get_qp_idx_base()`, which depends on `base_q_idx` and the frame type),
  `gdf_inference_unit()` predicts the error. With `prune_qp_cands`, the
  lowest candidates are skipped (`kGdfQpIdxStart`).
- The SSE of each GDF block is accumulated without GDF, and with GDF for each
  of the 4 scales (`gdf_pic_scale_idx`) and each candidate `qp_idx`
  (`gdf_rdo_error_unit()`, C and AVX2, SVT-AV2).

The frame decision compares RD costs:

- **Mode 0** (off): 1 bit.
- **Mode 1** (on for the whole frame): one cost per (scale, `qp_idx`).
- **Mode 2** (per-block flags): one cost per (scale, `qp_idx`). Each block
  picks on or off by RD cost, with the `use_gdf` flag cost taken from the frame
  CDF and updated block by block. This mode is evaluated only when there is
  more than one GDF block.

The result is stored in `cm->gdf_info`: `gdf_mode`, `gdf_pic_qp_idx`,
`gdf_pic_scale_idx` and `gdf_block_flags`.

### Control tokens/flags

##### Table 1. Control flags for GDF.

| **Flag**                    | **Level (Sequence/Picture)** | **Description**                                                                                                                                                                  |
| --------------------------- | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| --enable-gdf (`enable_gdf`) | Sequence                     | -1: preset based (default). 0: off. 1: on at every preset and resolution.                                                                                                        |
| `seq_params.enable_gdf`     | Sequence                     | Set by `av2_fill_sequence_header_defaults()` from `svt_aom_get_gdf_level_default()` (`svt_aom_get_gdf_level_allintra()` in all intra) and `svt_aom_get_gdf_level_from_config()`. |
| `gdf_ctrls.enabled`         | Picture                      | Runs the GDF search and filter for the picture.                                                                                                                                  |
| `gdf_ctrls.prune_qp_cands`  | Picture                      | 0: evaluate the 4 `qp_idx` candidates. 1: evaluate only the 2 highest. 2: only the highest.                                                                                      |
| `gdf_unit_matches_sb_size`  | Sequence                     | 0.                                                                                                                                                                               |
| `SHUT_GDF`                  | Build                        | Debug macro in `svt_av2_debug_macros.h`. Set to 1, it forces the GDF level to 0.                                                                                                 |

## 3. Optimization of the algorithm

`enc_mode_config.c: svt_aom_get_gdf_level_default()` sets the GDF level for
random access and low delay (experimental), and
`svt_aom_get_gdf_level_allintra()` for all intra (experimental).
`svt_aom_get_gdf_level_from_config()` applies `--enable-gdf` and
`--fast-decode` on top of it. `svt_aom_set_gdf_ctrls()` turns the level into
the signals of Table 2. Presets above M5 are mapped to M5.

##### Table 2. GDF levels.

| **Level** | **enabled** | **prune_qp_cands**                     |
| --------- | ----------- | -------------------------------------- |
| 0         | 0           | -                                      |
| 1         | 1           | 1 on temporal layers >= 3, 0 otherwise |
| 2         | 1           | 2                                      |

##### Table 3. GDF level per preset.

| **Configuration**                                              | **MRS** | **MR** | **M0** | **M1** | **M2** | **M3** | **M4** | **M5** |
| -------------------------------------------------------------- | ------- | ------ | ------ | ------ | ------ | ------ | ------ | ------ |
| Random access / low delay, `--fast-decode` 0, or input <= 360p | 1       | 1      | 1      | 1      | 1      | 2      | 2      | 2      |
| All intra, `--fast-decode` 0, or input <= 360p                 | 1       | 1      | 1      | 1      | 1      | 1      | 1      | 0      |
| `--fast-decode` 1-2 and input > 360p                           | 0       | 0      | 0      | 0      | 0      | 0      | 0      | 0      |

Other rules:

- `--enable-gdf 0/1` overrides the table.
- With `--tune 5` (VMAF), GDF is off on the highest temporal layer (random
  access path).
- In all intra (experimental), MRS and MR are mapped to M0, and every picture
  is on temporal layer 0, so level 1 always evaluates the 4 `qp_idx`
  candidates. GDF is off in all intra at M5.
- The level does not depend on the bit depth or the chroma format (4:2:0,
  4:2:2 and 4:4:4 use the same levels). The model handles the bit depth
  through `qpIdx` and the sample shifts of the spec.

## 4. Signaling

##### Table 4. GDF syntax written by SVT-AV2.

| **Syntax element**         | **Level** | **Value written by SVT-AV2**                                                                                     |
| -------------------------- | --------- | ---------------------------------------------------------------------------------------------------------------- |
| `enable_gdf`               | Sequence  | GDF level of the preset (Table 3) is non-zero, or `--enable-gdf 1`                                               |
| `gdf_unit_matches_sb_size` | Sequence  | 0, written only with 64x64 superblocks                                                                           |
| `gdf_frame_enable`         | Frame     | `gdf_mode` != 0                                                                                                  |
| `gdf_per_block`            | Frame     | `gdf_mode` == 2, present when there is more than one GDF block                                                   |
| `gdf_pic_qc_idx`           | Frame     | `gdf_pic_qp_idx` chosen by the search (2 bits)                                                                   |
| `gdf_pic_scale_idx`        | Frame     | Scale chosen by the search (2 bits)                                                                              |
| `use_gdf`                  | Block     | Per GDF block, at the first superblock of the block, when `gdf_per_block` is 1 (`entropy_coding.c: write_gdf()`) |

`encode_gdf()` in `avm_bitstream.c` writes the frame syntax.

## 5. Code provenance

##### Table 5. Code provenance.

| **SVT-AV2 file**                    | **Origin**                                                                                                                                                              |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `avm_compat/av2/common/gdf.c`       | Ported from libavm `av2/common/gdf.c`. `gdf_optimizer()` was moved from libavm `av2/encoder/encoder.c` into this file, and SVT-AV2 added the `prune_qp_cands` argument. |
| `avm_compat/av2/common/gdf_block.c` | Ported from libavm `av2/common/gdf_block.c`.                                                                                                                            |
| `ASM_AVX2/gdf_block_avx2.c`         | Ported from libavm `av2/common/gdf_block_avx2.c`. `gdf_rdo_error_unit_avx2()` (and its C version in `gdf_block.c`) is SVT-AV2 original.                                 |
| `enc_gdf.c`                         | SVT-AV2 original (shadow buffers, stripe-boundary bridge, prepare/search/apply in the restoration process).                                                             |
| GDF levels in `enc_mode_config.c`   | SVT-AV2 original.                                                                                                                                                       |

## Notes

The feature settings that are described in this document were compiled at
v0.1-rc2 of the code and may not reflect the current status of the code. The
description in this document represents an example showing how features would
interact with the SVT architecture. For the most up-to-date settings, it's
recommended to review the section of the code implementing this feature.

## References

- AV2 Bitstream & Decoding Process Specification v1.0.0, sections 5.18.7.9,
  5.20.10.3, 7.20.1 and 7.20.5. https://av2.aomedia.org/v1.0.0/index.html
- libavm (AV2 reference software). https://github.com/AOMediaCodec/avm
