[Top level](../README.md)

# Build Guide

SVT-AV2 builds with CMake. This page covers Linux, macOS and Windows. For
AArch64, including cross compilation, see the [Arm Build Guide](ARM-Build-Guide.md).

## Requirements

- A 64-bit target. 32-bit builds are not supported.
- CMake 3.16 or later.
- A C99 and C++ compiler: GCC or Clang on Linux, Apple Clang on macOS, Visual
  Studio or MinGW-w64 GCC on Windows.
- NASM 2.14 or later on x86-64. If the NASM found is older, CMake uses YASM
  instead when it is installed. NASM is not needed on AArch64 or with
  `-DCOMPILE_C_ONLY=ON`.
- Git, to clone the repository. The build embeds the git revision in the
  version string when it is available.

## Build with CMake

The same commands work on every platform:

```bash
cmake -S . -B Build -DCMAKE_BUILD_TYPE=Release
cmake --build Build --parallel
```

The library and the application are written to `Bin/Release` (`Bin/Debug` for a
Debug build) in the source tree. Set `CMAKE_OUTPUT_DIRECTORY` to write them
elsewhere. With a multi-configuration generator such as Visual Studio, add
`--config Release` to the build command.

To install the application, the library, the headers (in `include/svt-av2`), the
pkg-config file `svtav2.pc` and the CMake package `SVT-AV2`:

```bash
cmake --install Build
```

The default prefix is `/usr/local`; change it with `-DCMAKE_INSTALL_PREFIX=<dir>`
at configure time or `--prefix <dir>` at install time.

## Build options

Pass options to the configure step as `-D<option>=<value>`.

| Option                     | Default                                                                              | Description                                                                                                       |
| -------------------------- | ------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------- |
| `CMAKE_BUILD_TYPE`         | `Release`                                                                            | `Release`, `Debug` or `RelWithDebInfo` (single-configuration generators).                                         |
| `BUILD_SHARED_LIBS`        | `ON`                                                                                 | Build the `svtav2` library as a shared library. `OFF` builds a static library.                                    |
| `BUILD_APPS`               | `ON`                                                                                 | Build the `svtav2` application (CMake target `svtav2app`).                                                        |
| `BUILD_TESTING`            | `OFF`                                                                                | Build the unit tests: `SvtAv2UnitTests`, `SvtAv2ApiTests` and `SvtAv2SingleThreadTests`.                          |
| `SVT_AV2_LTO`              | `ON` with GCC 9+ or LLVM Clang 12+, `OFF` otherwise (including Apple Clang and MSVC) | Enable link-time optimization when the compiler supports it.                                                      |
| `NATIVE`                   | `OFF`                                                                                | Build with `-march=native` (not available with MSVC). The binaries then only run on CPUs like the build machine.  |
| `COMPILE_C_ONLY`           | `OFF`                                                                                | Build only the C code, without SIMD.                                                                              |
| `ENABLE_AVX512`            | `ON` if the compiler supports AVX-512                                                | Build the AVX-512 code (x86-64).                                                                                  |
| `LOG_QUIET`                | `OFF`                                                                                | Disable all logging from the encoder library.                                                                     |
| `SVT_AV2_LOCALIZE_SYMBOLS` | `ON` for static GCC/Clang builds, except on macOS                                    | Keep only the public `svt_av2_` API global in the static library, so that it can be linked together with SVT-AV1. |

On Windows (MinGW), `SVT_AV2_LOCALIZE_SYMBOLS` renames the internal symbols to `svtav2_<name>` instead of making them
local, and turns LTO off.

The AArch64 options are listed in the [Arm Build Guide](ARM-Build-Guide.md#build-options).

## Linux

Install the tools. On Debian or Ubuntu:

```bash
sudo apt-get install build-essential cmake git nasm
```

Then build with the [CMake commands](#build-with-cmake) above, or with the
script `Build/linux/build.sh`:

```bash
cd Build/linux
./build.sh release
```

The script configures in `Build/linux/Release` and writes the binaries to
`Bin/Release`. Unlike a plain CMake build, it enables `-march=native` by
default; add `--disable-native` to build binaries that run on other machines.
Other useful arguments:

| Argument                          | Effect                                                    |
| --------------------------------- | --------------------------------------------------------- |
| `release`, `debug`, `all`         | Build type (default `release`). `all` builds both.        |
| `static`, `shared`                | Static or shared library.                                 |
| `test`                            | Also build the unit tests.                                |
| `--disable-native`                | Do not use `-march=native`.                               |
| `--disable-lto`                   | Disable link-time optimization.                           |
| `cc=<compiler>`, `cxx=<compiler>` | Choose the compilers, for example `cc=clang cxx=clang++`. |
| `jobs=<n>`                        | Number of parallel jobs.                                  |
| `install`, `prefix=<dir>`         | Install after building, to the given prefix.              |
| `-- <cmake options>`              | Pass the remaining arguments to CMake.                    |

Run `./build.sh --help` for the full list.

## macOS

Install the Xcode Command Line Tools, CMake and, on Intel Macs, NASM. With
Homebrew:

```bash
xcode-select --install
brew install cmake nasm
```

Then build with the [CMake commands](#build-with-cmake) above. On Apple
Silicon this produces an arm64 build. To build for one architecture explicitly,
add `-DCMAKE_OSX_ARCHITECTURES=arm64` or `-DCMAKE_OSX_ARCHITECTURES=x86_64`
(the x86_64 build needs NASM). A universal binary can be made by building both
in separate build directories and combining the results with `lipo -create`.

## Windows

Requirements:

- Visual Studio 2019 or 2022 with the C++ workload.
- CMake.
- NASM 2.14 or later, with `nasm.exe` in a directory listed in `PATH`.

### With the build script

From a command prompt:

```bat
cd Build\windows
build.bat 2022 release
```

The first argument selects the Visual Studio version (`2022` or `2019`). The
script builds a **Debug** build unless `release` is given. Other arguments:
`static` or `shared` (default shared), `test` (unit tests), `lto`, `c-only`,
`no-avx512`, `no-apps`, `nobuild` (generate the solution only) and `clean`.
Run `build.bat help` for the full list.

### With CMake

```bat
cmake -S . -B Build -G "Visual Studio 17 2022" -A x64
cmake --build Build --config Release --parallel
```

Use `-G "Visual Studio 16 2019"` for Visual Studio 2019. MinGW-w64 GCC (for
example the MSYS2 UCRT64 environment) also works, with the
[CMake commands](#build-with-cmake) and the Ninja or MinGW Makefiles generator.

The binaries are written to `Bin\Release`. With the default shared build, keep
`svtav2.dll` in the same directory as `svtav2.exe`.

## Check the build

```bash
./Bin/Release/svtav2 --version
./Bin/Release/svtav2 --help
```

The [user guide](svt-av2_encoder_user_guide.md) explains how to encode, and how
to decode and verify the output with the AV2 reference decoder.
