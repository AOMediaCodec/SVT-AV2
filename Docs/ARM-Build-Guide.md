[Top level](../README.md)

# Arm Build Guide

SVT-AV2 has Neon, SVE and SVE2 code for AArch64 (64-bit Arm). This page covers
native builds and cross compilation for AArch64 Linux. The general build steps,
options and install are in the [Build Guide](Build-Guide.md).

## Requirements

- CMake 3.16 or later.
- GCC or Clang. Use a recent compiler: the CMake configure step disables the
  extensions (RDM, DotProd, I8MM, SVE, SVE2) that the compiler cannot build.
- NASM is not needed.

## Native builds

On an AArch64 Linux machine, or on a Mac with Apple Silicon:

```bash
cmake -S . -B Build -DCMAKE_BUILD_TYPE=Release
cmake --build Build --parallel
```

The binaries are written to `Bin/Release`. For a Debug build, use
`-DCMAKE_BUILD_TYPE=Debug`; the binaries go to `Bin/Debug`.

On macOS, see also the [macOS section](Build-Guide.md#macos) of the Build Guide.

## Cross compilation for AArch64 Linux

### GCC

Install an AArch64 GCC cross toolchain that provides `aarch64-linux-gnu-gcc`
and `aarch64-linux-gnu-g++` (for example the Debian/Ubuntu packages
`gcc-aarch64-linux-gnu` and `g++-aarch64-linux-gnu`, or the
[Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads)),
then use the toolchain file in the repository:

```bash
cmake -S . -B Build-aarch64 -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64_toolchain.cmake
cmake --build Build-aarch64 --parallel
```

### Clang

Create a toolchain file, for example `aarch64_clang_toolchain.cmake`. Set the
compiler names to the Clang version you use:

```cmake
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(TRIPLE aarch64-linux-gnu)
set(CMAKE_C_COMPILER clang)
set(CMAKE_C_COMPILER_TARGET ${TRIPLE})
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_CXX_COMPILER_TARGET ${TRIPLE})
set(CMAKE_ASM_FLAGS "--target=${TRIPLE}")
```

Clang also needs an AArch64 sysroot (C library and headers), for example from
the GCC cross toolchain packages. Then configure with
`-DCMAKE_TOOLCHAIN_FILE=aarch64_clang_toolchain.cmake` and build as for GCC.

### Android

`cmake/toolchains/android_aarch64_toolchain.cmake` targets Android arm64-v8a
with the Android NDK:

```bash
cmake -S . -B Build-android -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/android_aarch64_toolchain.cmake \
    -DCMAKE_ANDROID_NDK=<path to the NDK>
cmake --build Build-android --parallel
```

## Build options

Each extension can be turned off at configure time. They are all `ON` by
default, and turned off automatically when the compiler does not support them.

| Option                | Extension              |
| --------------------- | ---------------------- |
| `ENABLE_NEON`         | Armv8-A Neon           |
| `ENABLE_NEON_RDM`     | Armv8.1-A Neon RDM     |
| `ENABLE_NEON_DOTPROD` | Armv8.2-A Neon DotProd |
| `ENABLE_NEON_I8MM`    | Armv8.2-A Neon I8MM    |
| `ENABLE_SVE`          | Armv8.2-A SVE          |
| `ENABLE_SVE2`         | Armv9-A SVE2           |

`-DCOMPILE_C_ONLY=ON` builds without any SIMD code.

## Run time

The encoder detects the CPU features at run time and uses the fastest code that
the CPU supports. To limit the instruction set, for example to compare
outputs or measure speed, use `--asm` with one of `c`, `neon`, `crc32`,
`neon_rdm`, `neon_dotprod`, `neon_i8mm`, `sve`, `sve2` or `max` (the default).
