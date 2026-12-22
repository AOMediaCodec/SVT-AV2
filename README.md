# GPU-accelerated AV2 encoding and decoding with Vulkan

This fork aims to build a portable Vulkan compute implementation for **AV2
encoding and decoding**. It targets integrated and discrete GPUs across
vendors, including devices without dedicated AV2 hardware. Compute shaders
run pixel operations on general-purpose GPU cores. The project requires
neither Vulkan Video nor a vendor-specific video API.

## What works today

- **Encoding** uses SVT-AV2. An experimental backend batches the first
  level of hierarchical motion estimation on Vulkan. The CPU still makes
  coding decisions and writes the bitstream. CPU encoding remains the default.
- **Decoding** is planned. This repository does not yet include a Vulkan
  decoder. See the decoding instructions below for external decoders.
- **Performance** is unmeasured on physical GPUs. The current backend waits
  for each batch and can be slower than CPU encoding.

## Build and test with Docker

The [Dockerfile](Dockerfile) compiles the current checkout on Debian 13
(Trixie). Run these commands from the repository root with Docker installed.
The test image includes FFmpeg and the shader checks. The default encoder
image reuses the compiled binaries and omits the test tools.

```sh
docker build --target test -t svtav2:test .
docker run --rm -e VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json svtav2:test
docker build -t svtav2:encoder .
docker run --rm svtav2:encoder --help
```

The test command selects Mesa's software Vulkan driver (Lavapipe), so it
works without a GPU. It checks 48 searches against the C implementation,
then compares complete IVF files from CPU, Vulkan and forced CPU fallback
runs. A failure returns a nonzero exit code. Both builds default to three
compile jobs. Add `--build-arg JOBS=2` to each build for a smaller machine.

### Run on an AMD GPU under Linux

The host needs the AMD kernel driver and a render node. Check
`ls -l /dev/dri/renderD*` and set `render` to the node for your GPU.
The following commands pass that device to Docker and select Mesa's RADV
driver. Check the device name printed by the test before encoding.

```sh
render=/dev/dri/renderD128
docker run --rm --device "$render" \
  -e VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.json svtav2:test
```

Put `input.y4m` in the current directory. The encoder writes `output.ivf`
beside it using your Linux user and group IDs.

```sh
docker run --rm --device "$render" --group-add "$(stat -c %g "$render")" \
  --user "$(id -u):$(id -g)" -v "$PWD:/data" \
  -e VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.json \
  -e SVT_AV2_VULKAN=1 svtav2:encoder \
  -i input.y4m -b output.ivf --preset 4
```

For a CPU baseline, use the same image without enabling Vulkan.

```sh
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/data" \
  svtav2:encoder -i input.y4m -b cpu.ivf --preset 4
```

## Build and run without Docker

On Linux, install the normal build dependencies plus Vulkan development
headers, a Vulkan loader and driver, and `glslangValidator`. From this branch
run the following commands.

```sh
cmake -S . -B build-vulkan -DCMAKE_BUILD_TYPE=Release -DSVT_AV2_VULKAN=ON
cmake --build build-vulkan --parallel
SVT_AV2_VULKAN=1 ./Bin/Release/svtav2 -i input.y4m -b output.ivf --preset 4
```

The build option compiles the backend. The environment variable enables it
for that run. Look for `SVT Vulkan HME batch completed` on an inter-frame
encode. If initialization or submission fails, the worker continues on CPU.
See [Vulkan tests and limitations](Source/Lib/Vulkan/README.md).

## Development priorities

1. Compare motion vectors, costs and complete bitstreams against CPU results.
2. Batch more blocks per submission and overlap GPU work with CPU encoding.
3. Develop shared reconstruction primitives for inverse transforms, prediction
   and filtering. Validate decoded frames against a reference AV2 decoder.
4. Integrate a decoder and benchmark throughput and power across GPU vendors.

## Upstream SVT-AV2

The following documentation describes the upstream encoder and its tools.
The Vulkan work is specific to this fork.

SVT-AV2 is an open software encoder for AV2, the video coding format of the
Alliance for Open Media (AOMedia).

**SVT-AV2 is an AOMedia project, developed under the AOMedia
[Software Implementation Working Group](https://aomedia.org/about/organization/#software-implementation-working-group)
(SIWG).**

SVT-AV2 targets production use of video and image encoding: video on demand
(VOD), real-time communication (RTC), live streaming and still images. It
implements AV2 with a focus on productization, to lower the barrier to adopting
AV2 and to make AV2 easy for everyone to use. It consists of the encoder library
and the command-line application, both named `svtav2`.

SVT-AV2 is a work in progress, and the team continues to develop it.
Contributions are welcome: at this stage, a pull request or a precise bug
report helps the project more than criticism. See
[Contributing](#contributing).

SVT-AV2 implements AV2 on the Scalable Video Technology (SVT) architecture,
which the project started from with
[SVT-AV1](https://github.com/AOMediaCodec/SVT-AV1): the multi-threaded,
process-based encoder pipeline, picture analysis, motion estimation, the
multi-stage mode decision, the presets and rate control. The AV2 coding tools
are ported from libavm, the AV2 reference software, then adapted and optimized
for the SVT architecture: their searches run inside the SVT mode decision and
are tuned per preset, many have faster searches and early exits, and the
encoder adds 8-bit paths and SIMD kernels for x86-64 and AArch64. The
[encoder design](Docs/svt-av2-encoder-design.md) and its appendices describe
each tool and where its code comes from.

The canonical URL for this project is <https://github.com/AOMediaCodec/SVT-AV2>.

## Status

This is v0.1-rc2, the second release candidate of the first version; the
[changelog](CHANGELOG.md) summarizes it. The encoder is improved continuously,
and more AV2 coding tools and features are being implemented (see
[AV2 Feature Support](Docs/AV2-Feature-Support.md)). Not every target use case
is supported yet: random access (VOD) is the supported prediction structure
today, and real-time mode is not available yet. The output, the command-line
options and the library API can change between commits.

- **Bitstream:** AV2, checked against libavm `v1.0.0`, the AV2
  reference decoder. The decoder must reproduce the encoder reconstruction
  bit-exactly.
- **Presets:** MRS (-2), MR (-1), M0, M1, M2, M3, M4 and M5. The default is
  M5. Presets above 5 are mapped to M5 with a warning.
- **Prediction structures:** random access (the default) is supported. Low
  delay and all intra are experimental. Real-time mode (`--rtc`) is rejected.
- **Rate control:** CRF (default), CQP, capped CRF, and VBR in one or two
  passes. Capped CRF and VBR need random access. CBR is only available with
  low delay.
- **Input:** 8-bit or 10-bit, as raw YUV or Y4M. 4:2:0, 4:2:2 and 4:4:4.
- **Multi-view:** 2 to 4 views of 4:2:0 input coded into one stream
  (`--num-views`), in random access with CRF or CQP; see
  [Multi-View Coding](Docs/Appendix-Multi-View.md).
- **Output:** IVF (default) or raw OBUs.
- **Not supported yet:** film grain synthesis, HDR metadata, color description
  signaling, resize and reference scaling, switch frames, lossless coding and
  segmentation (`--aq-mode 1`, ROI maps). The encoder rejects these options;
  see [Parameters](Docs/Parameters.md#not-supported-yet).

[AV2 Feature Support](Docs/AV2-Feature-Support.md) lists which AV2 coding tools
the encoder uses at each preset.

## Build

SVT-AV2 builds with CMake on Linux, macOS and Windows, on x86-64 and AArch64.
x86-64 builds also need NASM.

```bash
cmake -S . -B Build -DCMAKE_BUILD_TYPE=Release
cmake --build Build --parallel
```

The library and the application are written to `Bin/Release`. See the
[Build Guide](Docs/Build-Guide.md) for each platform, the build scripts and the
build options.

## Quick start

Encode a Y4M file with the default settings (preset M5, CRF at q-index 140 for
8-bit input):

```bash
./Bin/Release/svtav2 -i input.y4m -b output.ivf
```

Choose the preset and the quality. `--crf` takes a q-index (0-255 for 8-bit
input); lower values give higher quality and larger files:

```bash
./Bin/Release/svtav2 -i input.y4m -b output.ivf --preset 2 --crf 120
```

Raw YUV input needs the frame size, and the bit depth if it is not 8:

```bash
./Bin/Release/svtav2 -i input.yuv -w 1920 -h 1080 --fps-num 30 --fps-denom 1 -b output.ivf
```

To check a configuration without encoding, add `--check-config`. The encoder
prints its warnings and errors and exits with code 0 if the configuration is
accepted.

The [user guide](Docs/svt-av2_encoder_user_guide.md) covers rate control, GOP
settings and the other common options.

## Decode and verify

Build `avmdec`, the AV2 reference decoder, from libavm `v1.0.0`:

```bash
git clone --depth 1 --branch v1.0.0 https://github.com/AOMediaCodec/avm.git avm
cmake -S avm -B avm-build -DCMAKE_BUILD_TYPE=Release -DCONFIG_AV2_ENCODER=0 \
    -DENABLE_TESTS=0 -DENABLE_DOCS=0 -DENABLE_TOOLS=0
cmake --build avm-build --target avmdec
```

Decode to Y4M:

```bash
avm-build/avmdec -o decoded.y4m output.ivf
```

To verify an encode, write the encoder reconstruction with `-o` and compare it
with the raw output of the decoder. The two files must be identical:

```bash
./Bin/Release/svtav2 -i input.y4m -b output.ivf -o recon.yuv
avm-build/avmdec --rawvideo -o decoded.yuv output.ivf
cmp recon.yuv decoded.yuv
```

dav2d can also decode SVT-AV2 output, but its AV2 support is experimental.

Upstream FFmpeg does not support SVT-AV2 yet. `ffmpeg_plugin/` has a patch
series for FFmpeg n9.0 that adds an AV2 codec ID, AV2 in the IVF muxer and
demuxer, and a `libsvtav2` encoder; CI builds it together with `libsvtav1`.
See [its README](ffmpeg_plugin/README.md). There is no GStreamer, HandBrake or
libavif support.

## Documentation

**Guides**
- [System Requirements](Docs/System-Requirements.md)
- [Build Guide](Docs/Build-Guide.md)
- [Arm Build Guide](Docs/ARM-Build-Guide.md)
- [Encoder User Guide](Docs/svt-av2_encoder_user_guide.md)
- [Parameters](Docs/Parameters.md)
- [Common Questions](Docs/CommonQuestions.md)

**Design**
- [Encoder Design](Docs/svt-av2-encoder-design.md)
- [AV2 Feature Support](Docs/AV2-Feature-Support.md)
- [Technical appendices](Docs/README.md#technical-appendices), one per coding tool

**Contributing**
- [Contributing](CONTRIBUTING.md)
- [Coding Conventions](Docs/CodingConventions.md) and [Code Style](STYLE.md)

## Contributing

Contributions are welcome, including the ones made with the help of LLM agents
and other AI tools. In short: a person on the team reviews every pull request,
so keep pull requests small (very large ones are closed); review your pull
request yourself before you submit it; follow the
[code guidelines](Docs/CodingConventions.md#code-guidelines); and the project
keeps at most 10 pull requests open. See [CONTRIBUTING.md](CONTRIBUTING.md),
which also covers the contributor agreement and the AOMedia policy on
[contributions in the context of AI tools](https://aomedia.org/about/legal/#contributions-in-the-context-of-ai-tools).

## Previous publications and awards

SVT-AV2 has no publications of its own yet. AV2 results, such as the common
test conditions (CTC) results, will be added here when they are ready.

SVT-AV2 builds on the SVT architecture of SVT-AV1. SVT-AV1 was founded by Intel
in partnership with Netflix and was
[adopted](https://aomedia.org/press%20releases/aomedia-software-implementation-working-group-to-bring-av1-to-more-video-platforms/)
by the AOMedia Software Implementation Working Group in August 2020. The
following presentations, papers and awards are about SVT-AV1 and the SVT
architecture, not about SVT-AV2.

**Presentations**
- [Big Apple Video 2019: SVT-AV1 Overview, Latest Performance Results and Roadmap](https://www.youtube.com/watch?v=lXqOaYNo8m0)
- [Video @ Scale 2021: Highly-Efficient SVT-AV1-based Solutions for VOD Applications](https://atscaleconference.com/videos/highly-efficient-svt-av1-based-solutions-for-vod-applications/)
- [ICIP 2024: AOMedia Software Implementation Working Group Update (PDF)](https://aomedia.org/docs/Software_Implementation_Working_Group_Update_ICIP2024.pdf)

**Papers and blogs**
- [Netflix Tech Blog 2020: SVT-AV1: an open-source AV1 encoder and decoder](https://netflixtechblog.com/svt-av1-an-open-source-av1-encoder-and-decoder-ad295d9b5ca2)
- [SPIE 2020: The SVT-AV1 encoder: overview, features and speed-quality tradeoffs](https://doi.org/10.1117/12.2569270)
- [SPIE 2021: Towards much better SVT-AV1 quality-cycles tradeoffs for VOD applications](https://doi.org/10.1117/12.2595598)
- [SPIE 2022: Enhancing SVT-AV1 with LCEVC to improve quality-cycles trade-offs and enhance sustainability of VOD transcoding](https://doi.org/10.1117/12.2633882)
- [AOMedia SIWG: Adaptive Streaming Common Test Conditions (PDF)](https://aomedia.org/docs/SIWG-D001o.pdf)
- [ICIP 2023: Encoder Complexity Control in SVT-AV1 by Speed-Adaptive Preset Switching](https://arxiv.org/abs/2307.05208)
- [SPIE 2024: Benchmarking hardware and software encoder quality and performance](https://doi.org/10.1117/12.3031754)

**Awards**
- [IBC 2025 Innovation Award, Content Everywhere category: SVT-AV1](https://aomedia.org/blog%20posts/SVT-AV1-Wins-IBC-2025-Innovation-Award-in-Content-Everywhere-Category/)

## License

SVT-AV2 is licensed under the BSD 3-Clause Clear License and the Alliance for
Open Media Patent License 1.0. See [LICENSE](LICENSE.md) and
[PATENTS](PATENTS.md).
