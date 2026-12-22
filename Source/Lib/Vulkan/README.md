# Vulkan compute motion search prototype

Run from the repository root on Linux with a C11 compiler, GNU Make,
Vulkan development files, a Vulkan driver and glslangValidator installed.

```sh
make -C Source/Lib/Vulkan check
```

The check uses the first enumerated device and prints its name. On systems
with multiple drivers, set VK_DRIVER_FILES to the desired ICD JSON path.
The standalone test needs a coherent host-visible storage buffer. It exits
on Vulkan errors. No Vulkan dependency is added to the encoder.

## Phase 1 — search kernel

One workgroup searches one padded 8-bit block. The buffer starts with
12-word Search records followed by packed little-endian pixel data.
The caller supplies positive dimensions, valid byte ranges and strides.
The raw reference stride advances candidate rows independently of the
pixel sampling stride. Results are unscaled SAD and relative coordinates.
This covers HME calls with skip_search_line disabled.

## Phase 2 — comparison with the encoder

The test submits 48 searches together and checks every result against
svt_sad_loop_kernel_c. Cases cover 16, 32 and 64 pixel blocks, full and
alternate rows, unaligned offsets, unequal pitches, ties, maximal differences
and windows spanning multiple candidates per lane. This measures correctness
only. The test waits for submission completion before reading the results.

## Phase 3 — experimental encoder integration

Follow the [build instructions](../../../README.md) to enable the encoder
backend. Each motion estimation worker creates its own device, command pool,
pipeline and 1 MiB mapped buffer on demand. A submission covers up to four
level-zero regions for one block and reference. The CPU packs the source and
reference windows and applies the original subsampling and origin corrections.
The Vulkan build requires a loader even when GPU search is disabled.

The current implementation uses synchronous submissions. Many workers may
consume significant device resources. The next performance step is sharing
a device and batching across blocks. This shader performs encoder search only.

Run `Source/Lib/Vulkan/check-encode.sh` from the repository root with FFmpeg
installed. It generates a short clip, verifies successful compute dispatch,
forces driver failure in a separate process and compares both IVF files with
CPU output. Pass an alternate encoder executable as the first argument.
