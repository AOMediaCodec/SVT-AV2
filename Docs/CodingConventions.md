[Top level](../README.md)

# SVT-AV2 Coding Conventions

## Symbol Naming Prefixes

SVT-AV2 uses the following naming conventions for symbols in the public
API (headers in `Source/API/`):

| Category       | Prefix     | Example                        |
| -------------- | ---------- | ------------------------------ |
| Macros         | `SVT_`     | `SVT_API`, `SVT_AV2_KEY_PICTURE`, `SVT_CPU_FLAGS_AVX2` |
| Types          | `Svt`      | `SvtAv2EncConfiguration`, `SvtBufferHeaderType` |
| Enums          | `Svt`      | `SvtColorFormat`, `SvtBitDepth`, `SvtAv2PictureType` |
| Enum values    | `SVT_`     | `SVT_YUV420`, `SVT_ErrorNone`, `SVT_AV2_METADATA_TYPE_HDR_CLL` |
| Error codes    | `SVT_`     | `SVT_ErrorNone`, `SVT_ErrorInsufficientResources` |
| DLL macros     | `SVT_`     | `SVT_API`, `SVT_DLL`, `SVT_BUILDING_SHARED_LIBS` |
| API functions  | `svt_`     | `svt_av2_enc_init`, `svt_av2_enc_send_picture` |

### Internal symbols

Internal symbols (not part of the public API) follow different conventions:

- `svt_aom_*` functions: internal encoder functions, many originating from libaom.
  These use the lowercase `svt_` prefix and are not part of the public API.
- `Eb*` types (e.g. `EbReferenceObject`, `EbObjectWrapper`, `EbFifo`): internal
  codec types used within the encoder implementation.
- `EB_*` macros (e.g. `EB_MALLOC`, `EB_FREE`, `EB_CREATE_THREAD`): internal
  utility macros like the ones from `svt_malloc.h` and `svt_threads.h`.

Internal symbols are not guaranteed to be stable across releases.

## File Naming

| Category               | Convention                          | Example                  |
| ---------------------- | ----------------------------------- | ------------------------ |
| Public API headers     | `svt_av2_*.h`                       | `svt_av2_enc.h`          |
| Library name           | `SvtAv2Enc`                         | `libSvtAv2Enc.so`        |
| Application name       | `SvtAv2EncApp`                      | `SvtAv2EncApp`           |
