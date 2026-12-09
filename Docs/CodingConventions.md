[Top level](../README.md)

# SVT-AV2 Coding Conventions

This page gives the guidelines for writing code in SVT-AV2 and describes how
symbols and files are named. Formatting rules are in the
[code style guide](../STYLE.md); `.clang-format` in the repository root is the
reference.

## Code guidelines

The goal is code that stays homogeneous, concise and easy to read. These
guidelines apply to every change, whether a person wrote it or an LLM agent
generated it; see also
[Contributions made with AI agents](../CONTRIBUTING.md#contributions-made-with-ai-agents).

### Match the existing code

- Read the surrounding code before you change it, and follow its structure,
  naming, formatting and error handling. A change should look as if it had
  always been part of the file.
- Make the smallest change that fixes the problem or adds the feature. Keep
  refactoring and reformatting of unrelated code out of the pull request.
- Format with clang-format 21 and the repository's `.clang-format` (CI uses
  21.1.2). Lines are at most 120 columns.

### Be concise

- Do not add a lot of code for a small effect. Prefer extending an existing
  function, table or control structure over adding a near copy of it.
- Do not add one-use wrappers, helper layers or configuration options that
  nothing needs, and do not add checks for cases that cannot happen.
- Remove code that is no longer used instead of leaving it disabled.

### Comments

- Keep comments short: a line or two that says why the code does something,
  not what each line does. Do not restate the code.
- Do not write long explanations, change histories or issue narratives in
  comments. The cause of a bug and the reason for a fix go in the commit
  message.

### Naming

Follow the names already used in the code. Common objects have short names,
which keep the code compact and familiar:

| Name                                | Meaning                                                                                                                                                                    |
| ----------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `scs`                               | `SequenceControlSet`                                                                                                                                                       |
| `pcs`                               | `PictureControlSet`                                                                                                                                                        |
| `ppcs`                              | `PictureParentControlSet`                                                                                                                                                  |
| `ctx`                               | the context of the current process, e.g. `ModeDecisionContext` in mode decision; `md_ctx`, `ed_ctx` (`EncDecContext`) and `me_ctx` (`MeContext`) when several are in scope |
| `cm`                                | `AV2_COMMON`                                                                                                                                                               |
| `xd`                                | `MACROBLOCKD`                                                                                                                                                              |
| `mbmi`                              | `MB_MODE_INFO`                                                                                                                                                             |
| `blk_geom`, `blk_ptr`               | `BlockGeom`, `BlkStruct`                                                                                                                                                   |
| `bsize`, `tx_size`                  | block size, transform size                                                                                                                                                 |
| `sb`, `md`, `me`, `tf`, `tpl`, `rc` | superblock, mode decision, motion estimation, temporal filtering, temporal dependency model, rate control                                                                  |
| `*_ctrls`, `*_lvl`                  | the control structure of a feature and the level that selects it                                                                                                           |

- Code ported from libavm keeps the libavm names, so that it can be compared
  with the reference.
- New names are short, descriptive and in `under_score` case; types are
  `CamelCase`. Do not add new prefixes.

### Before writing new code or SIMD

New code, and new SIMD for Arm or x86 in particular, increases the binary size
and the maintenance work. Before you write it:

1. Check whether it already exists: in SVT-AV2 (`Source/Lib/C_DEFAULT`, the
   `Source/Lib/ASM_*` directories and the dispatch tables in
   `common_dsp_rtcd.c` and `aom_dsp_rtcd.c`), and in
   [SVT-AV1](https://github.com/AOMediaCodec/SVT-AV1), which has kernels for
   many of the same functions.
2. Check the open [issues](https://github.com/AOMediaCodec/SVT-AV2/issues) and
   pull requests, in particular the optimization work, so that the work is not
   done twice.
3. Reuse or port what exists rather than writing new code. Write new code only
   for a specific, clear improvement, and show the gain in the pull request
   (for SIMD, the speed-up on real encodes).
4. If you copy code from another project, its license must be compatible
   with the license of SVT-AV2 (BSD 3-Clause Clear and the AOMedia Patent
   License 1.0). Keep its copyright notice, and state in the commit message
   where it comes from: the project and file, the commit (hash) or version it
   was copied from, and the name of its original author when it is known.
   SVT-AV1, libavm, libaom, dav1d and dav2d are the usual sources.

SIMD kernels must match the C reference bit-exactly for every input they
accept, fall back to the C function for the sizes they do not handle, be
registered in the dispatch tables, and have a unit test in `test/` that
compares them with the C function.

## Symbol Naming Prefixes

SVT-AV2 uses the following naming conventions for symbols in the public
API (headers in `Source/API/`):

| Category      | Prefix | Example                                                        |
| ------------- | ------ | -------------------------------------------------------------- |
| Macros        | `SVT_` | `SVT_API`, `SVT_AV2_KEY_PICTURE`, `SVT_CPU_FLAGS_AVX2`         |
| Types         | `Svt`  | `SvtAv2EncConfiguration`, `SvtBufferHeaderType`                |
| Enums         | `Svt`  | `SvtColorFormat`, `SvtBitDepth`, `SvtAv2PictureType`           |
| Enum values   | `SVT_` | `SVT_YUV420`, `SVT_ErrorNone`, `SVT_AV2_METADATA_TYPE_HDR_CLL` |
| Error codes   | `SVT_` | `SVT_ErrorNone`, `SVT_ErrorInsufficientResources`              |
| DLL macros    | `SVT_` | `SVT_API`, `SVT_DLL`, `SVT_BUILDING_SHARED_LIBS`               |
| API functions | `svt_` | `svt_av2_enc_init`, `svt_av2_enc_send_picture`                 |

### Internal symbols

Internal symbols (not part of the public API) follow different conventions:

- `svt_aom_*` functions: internal encoder functions, many originating from libaom.
  These use the lowercase `svt_` prefix and are not part of the public API.
- Internal types use no prefix (e.g. `PictureBufferDesc`, `ObjectWrapper`, `Fifo`,
  `SystemResource`).
- Internal utility macros use the `SVT_` prefix (e.g. `SVT_MALLOC`, `SVT_FREE`,
  `SVT_CREATE_THREAD`), matching the public API convention.
- Internal lookup tables use the `svt_` prefix (e.g. `svt_aom_eob_offset_bits`,
  `svt_av2_rate_factor_deltas`) to avoid collisions with libaom symbols.

Internal symbols are not guaranteed to be stable across releases.

## File Naming

| Category           | Convention    | Example         |
| ------------------ | ------------- | --------------- |
| Public API headers | `svt_av2_*.h` | `svt_av2_enc.h` |
| Library name       | `svtav2`      | `libsvtav2.so`  |
| Application name   | `svtav2`      | `svtav2`        |
