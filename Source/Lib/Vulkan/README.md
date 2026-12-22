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
only. Queue idle is used once for the standalone test.

## Next phase — encoder integration

Profile representative clips first. Capture actual HME windows from
motion_estimation.c, compare batches with the active SIMD implementation,
then schedule independent searches from me_process.c with persistent
buffers and CPU fallback. Keep origin adjustment and subsampling compensation
in the existing encoder. Check bitstream equality and end-to-end throughput
on the target APU before enabling the backend by default.
