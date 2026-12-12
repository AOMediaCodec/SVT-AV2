[Top level](../README.md)

# System Requirements

## Operating systems

SVT-AV2 is built in continuous integration on:

- Linux (x86-64), with GCC and Clang.
- macOS (Apple Silicon and x86-64), with Apple Clang.
- Windows (x86-64), with Visual Studio 2019 and with MinGW-w64 GCC.

Other 64-bit platforms with a C99 compiler and CMake may work but are not
tested. 32-bit targets are not supported. See the [Build Guide](Build-Guide.md)
and the [Arm Build Guide](ARM-Build-Guide.md).

## CPU

The encoder runs on any 64-bit CPU through its C code, and has SIMD code for:

- **x86-64:** SSE2, SSSE3, SSE4.1, AVX2 and AVX-512.
- **AArch64:** Neon (including RDM, DotProd and I8MM), SVE and SVE2.

The fastest code that the CPU supports is selected at run time; `--asm` limits
it (see [Parameters](Parameters.md#encoder-global-options)). The supported
presets (MRS to M5) are slow; a CPU with AVX2, or an AArch64 CPU with Neon, and
many cores is recommended.

## Threads

`--lp` selects the level of parallelism (0 to 6). It is not a thread count.
0, the default, picks a level from the number of cores. The
[encoder design](svt-av2-encoder-design.md#5-parallelism) gives the number of
threads at each level.

## Memory

Memory use depends on the resolution, the bit depth (`--input-depth`), the
preset, the lookahead (`--lookahead`), the number of hierarchical levels
(`--hierarchical-levels`) and the level of parallelism (`--lp`), which together
set the number of pictures in flight. At presets MRS to M0, an encode of a small
clip can use more than 1 GB. Lower `--lp` to reduce memory use.
