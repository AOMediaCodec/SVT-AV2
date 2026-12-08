#
# Copyright (c) 2026, Alliance for Open Media. All rights reserved
#
# This source code is subject to the terms of the BSD 3-Clause Clear License
# and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
# License was not distributed with this source code in the LICENSE file, you
# can obtain it at aomedia.org/license/software-license/bsd-3-c-c/. If the
# Alliance for Open Media Patent License 1.0 was not distributed with this
# source code in the PATENTS file, you can obtain it at
# aomedia.org/license/patent-license/.
#
"""Parameter table for param_check.py.

This file is the contract for every user-facing encoder parameter: which values
must encode conformantly, which must be rejected, and which must be clamped
with a warning. Keep it in sync with Docs/Parameters.md.

Helpers:
  ok(flag, values, base)       each value must encode and decode bit-exactly
  bad(flag, values, base)      each value must be rejected
  case(ident, args, expect)    a single hand-written case
"""

import os
import platform
import re
from dataclasses import dataclass, field

# Presets that are supported and therefore swept. MRS (-2) and MR (-1) are the research presets.
SUPPORTED_PRESETS = [-2, -1, 0, 1, 2, 3, 4, 5]
PRESETS = {"check": SUPPORTED_PRESETS, "quick": [5], "full": SUPPORTED_PRESETS}

# Extra synthetic inputs: name -> (width, height, bit depth[, chroma format, 420 by default]).
EXTRA_INPUTS = {
    "odd_w": (101, 72, 8),    # odd width
    "odd_h": (99, 67, 8),     # odd height, not a multiple of 8
    "h270": (96, 270, 8),     # height of 480x270 / 960x540 style content (not a multiple of 8)
    "small": (64, 64, 8),     # smallest size with restoration and AQ enabled
    "tiny": (16, 16, 8),      # below 64x64: AQ and restoration are disabled
    "wide": (352, 96, 8),     # wide aspect, several superblocks across
    "422": (176, 144, 8, "422"),
    "444": (176, 144, 8, "444"),
    "444_10bit": (176, 144, 10, "444"),
}
MAX_FRAMES = 40  # longest clip any case needs

# Random access is the supported prediction structure. Low delay and all intra
# conform but are flagged as experimental.
RA = ["--pred-struct", "2"]
EXPERIMENTAL = r"experimental"
NOT_SIGNALED = r"color description is not signaled"
VBR = ["--rc", "1", "--tbr", "400"]
CRF = ["--rc", "0"]


@dataclass
class Case:
    ident: str
    args: list
    expect: str  # reject | conform | encode
    warn: str = None  # regex that must appear in the encoder output
    input: str = "8bit"
    frames: int = None
    files: dict = field(default_factory=dict)
    preset_arg: bool = True  # prepend --preset <p> for each swept preset
    presets: list = None  # override the swept preset list



_CASES = []


def _ident(flag, value, base):
    text = flag.lstrip("-") + "=" + str(value)
    if base:
        text += "@" + "_".join(a.lstrip("-") for a in base)
    return re.sub(r"[^A-Za-z0-9_.=@+-]", "_", text)


def case(ident, args, expect, **kw):
    if kw.get("input", "8bit") != "8bit":
        ident += "[%s]" % kw["input"]
    if any(c.ident == ident for c in _CASES):
        raise ValueError("duplicate case id: " + ident)
    _CASES.append(Case(ident, list(args), expect, **kw))


def ok(flag, values, base=(), **kw):
    for v in values:
        case(_ident(flag, v, base), list(base) + [flag, str(v)], "conform", **kw)


def bad(flag, values, base=(), **kw):
    kw.setdefault("presets", [3])
    for v in values:
        case(_ident(flag, v, base), list(base) + [flag, str(v)], "reject", **kw)


def asm_values():
    machine = platform.machine().lower()
    if machine in ("arm64", "aarch64"):
        return ["c", "neon", "neon_dotprod", "neon_i8mm", "max"]
    return ["c", "sse2", "ssse3", "sse4_1", "avx2", "max"]


def cases():
    return list(_CASES)


# ---------------------------------------------------------------------------
# Defaults and presets
# ---------------------------------------------------------------------------
case("default", [], "conform", preset_arg=False)
case("default_10bit", [], "conform", preset_arg=False, input="10bit")
for p in SUPPORTED_PRESETS:
    case("preset=%d" % p, ["--preset", str(p)], "conform", preset_arg=False)
    case("preset=%d" % p, ["--preset", str(p)], "conform", preset_arg=False, input="10bit")
for p in (6, 8, 11, 13, 20):
    case("preset=%d_clamped" % p, ["--preset", str(p)], "conform", preset_arg=False,
         warn=r"preset .*M5")
for p in (-3, -128, 128):
    case("preset=%d" % p, ["--preset", str(p)], "reject", preset_arg=False)

# ---------------------------------------------------------------------------
# Input formats and sizes
# ---------------------------------------------------------------------------
for name in EXTRA_INPUTS:
    case("input=%s" % name, [], "conform", input=name)
case("input=10bit", [], "conform", input="10bit")
# Only a forced maximum equal to the source size is supported
ok("--forced-max-frame-width", [176], ["--forced-max-frame-height", "144"])
ok("--forced-max-frame-height", [144], ["--forced-max-frame-width", "176"])
bad("--forced-max-frame-width", [100, 1024, 16385])
bad("--forced-max-frame-height", [100, 1024, 8705])
ok("--color-format", [1, "420"])
# The raw inputs, where the color format comes from the command line (a Y4M header overrides it)
for name in ("422", "444", "444_10bit"):
    case("input=%s_yuv" % name, [], "conform", input=name + "_yuv")
bad("--color-format", [0, 4, "mono", "400"], input="8bit_yuv")
ok("--profile", [0, 1, 2, 3, 4, 31, "main_420_10_ip0", "configurable"])
bad("--profile", [5, 30, 32, "main"])
ok("--profile", [31], input="422")
bad("--profile", [4], input="422_yuv")
ok("--level", [0, "4.0", "5.1"])
bad("--level", ["1.0", "9.0", "4.4"])
ok("--tier", [0, 1])
bad("--tier", [2])
# Frame rate and bit depth are taken from the Y4M header, so test them with raw input
ok("--fps-num", [1, 24, 240], ["--fps-denom", "1"], input="8bit_yuv")
ok("--fps-denom", [1001, 240000], ["--fps-num", "30000"], input="8bit_yuv")
bad("--fps-num", [0, 241], ["--fps-denom", "1"], input="8bit_yuv")
bad("--fps-denom", [0, 124], ["--fps-num", "30000"], input="8bit_yuv")
ok("--input-depth", [10], input="10bit_yuv")
bad("--input-depth", [9, 12], input="8bit_yuv")
ok("--enable-stat-report", [0, 1])
bad("--enable-stat-report", [2])
ok("--asm", asm_values())
bad("--asm", ["foo"])
ok("--lp", [0, 1, 3, 6])
bad("--lp", [7])
case("frames=1", ["-n", "1"], "conform")
# A value that overflows the type of its option is rejected, not wrapped around (4294967301 is 2^32 + 5)
bad("--preset", ["44444444444444444444", "-44444444444444444444", "4294967301"], preset_arg=False)
bad("-q", ["4294967396"])
bad("--lp", ["4294967297"])
bad("-n", ["44444444444444444444"])
bad("--tile-rows", ["4294967297"])
case("skip=3", ["--skip", "3"], "conform")

# ---------------------------------------------------------------------------
# Prediction structure / coding modes (random access only)
# ---------------------------------------------------------------------------
ok("--pred-struct", [2, "ra", "random-access"])
ok("--pred-struct", [0, 1, "ld", "ai"], warn=EXPERIMENTAL, frames=20)
ok("--pred-struct", [0, 1], warn=EXPERIMENTAL, frames=20, input="10bit")
case("ld_hl0", ["--pred-struct", "1", "--hierarchical-levels", "0"], "conform", warn=EXPERIMENTAL, frames=20)
bad("--pred-struct", [3])
ok("--rtc", [0])
bad("--rtc", [1])
ok("--avif", [0])
ok("--avif", [1], warn=EXPERIMENTAL, frames=1)

# ---------------------------------------------------------------------------
# Rate control
# ---------------------------------------------------------------------------
ok("--rc", [0])
case("rc=1", VBR, "conform")
bad("--rc", [2, 3])
ok("-q", [1, 63, 140, 255])
bad("-q", [-1, 256])
ok("-q", [-48, 0, 255], input="10bit")
bad("-q", [-49, 256], input="10bit")
ok("--qp", [40])
ok("--crf", [40])
ok("--cqp", [40], ["--aq-mode", "0"])
ok("--tbr", [50, 1000, 100000], ["--rc", "1"])
bad("--tbr", [0, 100001], ["--rc", "1"])
bad("--tbr", [1000], ["--rc", "0"])
ok("--mbr", [300, 100000], CRF)
bad("--mbr", [100001], CRF)
bad("--mbr", [500], VBR)
# Capped CRF needs TPL, which is off in all intra, in low delay and without adaptive quantization
bad("--mbr", [500], CRF + ["--pred-struct", "0"])
bad("--mbr", [500], CRF + ["--keyint", "1"])
bad("--mbr", [500], CRF + ["--pred-struct", "1"])
bad("--mbr", [500], CRF + ["--aq-mode", "0"])
ok("--max-qp", [100, 255], VBR)
bad("--max-qp", [256], VBR)
ok("--min-qp", [1, 100], VBR)
bad("--min-qp", [256], VBR)
case("min-qp_gt_max-qp", VBR + ["--min-qp", "120", "--max-qp", "100"], "reject", presets=[3])
ok("--aq-mode", [0, 2], CRF)
bad("--aq-mode", [1, 3], CRF)
bad("--aq-mode", [0], VBR)
ok("--use-fixed-qindex-offsets", [0, 1, 2])
bad("--use-fixed-qindex-offsets", [3])
# The key frame offset applies with fixed q-index offsets only
FIXED = ["--use-fixed-qindex-offsets", "1"]
ok("--key-frame-qindex-offset", [-64, 0, 63], FIXED)
bad("--key-frame-qindex-offset", [-65, 64], FIXED)
bad("--key-frame-qindex-offset", [10])
# DC/AC and chroma q-index offsets are not applied to the bitstream yet
for flag in ("--key-frame-chroma-qindex-offset", "--luma-y-dc-qindex-offset", "--chroma-u-dc-qindex-offset",
             "--chroma-u-ac-qindex-offset", "--chroma-v-dc-qindex-offset", "--chroma-v-ac-qindex-offset"):
    ok(flag, [0])
    bad(flag, [-65, -64, 63, 64])
HL4 = ["--hierarchical-levels", "4", "--use-fixed-qindex-offsets", "1"]
ok("--qindex-offsets", ["0,4,8,12,16", "-64,-32,0,32,63"], HL4)
bad("--qindex-offsets", ["0,4,8,12,64"], HL4)
ok("--chroma-qindex-offsets", ["0,0,0,0,0"], HL4)
bad("--chroma-qindex-offsets", ["0,-4,-8,-12,-16", "0,0,0,0,-65"], HL4)
ok("--lambda-scale-factors", ["128,128,128,128,128,128,128", "64,128,256,128,128,128,512"])
bad("--lambda-scale-factors", ["-1,128,128,128,128,128,128"])
for flag in ("--undershoot-pct", "--overshoot-pct", "--mbr-overshoot-pct"):
    ok(flag, [0, 50, 100], VBR if flag != "--mbr-overshoot-pct" else CRF + ["--mbr", "500"])
    bad(flag, [101], VBR if flag != "--mbr-overshoot-pct" else CRF + ["--mbr", "500"])
ok("--max-intra-bitrate-pct", [0, 300], VBR)
ok("--max-inter-bitrate-pct", [0, 300], VBR)
ok("--recode-loop", [0, 1, 2, 4], VBR)
bad("--recode-loop", [3, 5], VBR)
ok("--minsection-pct", [0, 100], VBR)
bad("--minsection-pct", [101], VBR)
ok("--maxsection-pct", [0, 10000], VBR)
bad("--maxsection-pct", [10001], VBR)
for flag in ("--buf-sz", "--buf-initial-sz", "--buf-optimal-sz"):
    bad(flag, [19, 10001])
case("passes=2_vbr", ["--passes", "2"] + VBR + ["--stats", "{work}/stats.log"], "conform")
case("passes=2_crf", ["--passes", "2", "--rc", "0"], "reject", presets=[3])
bad("--passes", [3])
case("use-q-file=1", ["--use-q-file", "1", "--qpfile", "{qp_txt}"], "conform",
     files={"qp.txt": "\n".join(str(100 + 5 * (i % 4)) for i in range(MAX_FRAMES)) + "\n"})
# Quantization matrices are not applied to the bitstream yet; the level ranges are still validated
ok("--enable-qm", [0])
bad("--enable-qm", [1])
ok("--qm-min", [0, 8, 15], ["--qm-max", "15"])
ok("--qm-max", [0, 15], ["--qm-min", "0"])
bad("--qm-max", [16])
bad("--qm-min", [16])
ok("--chroma-qm-min", [0, 15], ["--chroma-qm-max", "15"])
bad("--chroma-qm-max", [16])

# ---------------------------------------------------------------------------
# GOP
# ---------------------------------------------------------------------------
# keyint N gives an intra period of N - 1: 0 and -1 mean no periodic key frames, 1 means all intra
ok("--keyint", [-2, -1, 0, 8, 16, 32, "1s"], frames=40)
ok("--keyint", [1], warn=EXPERIMENTAL)
bad("--keyint", [-3])
ok("--irefresh-type", [1, 2], ["--keyint", "16"], frames=40)
bad("--irefresh-type", [0, 3])
ok("--scd", [0])
bad("--scd", [1])
ok("--lookahead", [-1, 0, 16, 120])
bad("--lookahead", [121])
ok("--hierarchical-levels", [0, 1, 2, 3, 4, 5], frames=40)
bad("--hierarchical-levels", [6])
ok("--enable-dg", [0, 1])
ok("--startup-mg-size", [0, 2, 3, 4], frames=40)
bad("--startup-mg-size", [1, 5])
ok("--startup-qp-offset", [-63, 0, 63])
bad("--startup-qp-offset", [-64, 64])
bad("--startup-qp-offset", [10], VBR)
ok("--force-key-frames", ["5f", "5f,12f"], frames=20)
bad("--force-key-frames", ["abc", "2,,5", "-3", "5x", "nan"])
ok("--enable-overlays", [0])
bad("--enable-overlays", [1])
ok("--fast-decode", [0, 1, 2])
bad("--fast-decode", [3])
ok("--tune", [0, 1, 2, 4, 5])
ok("--tune", [3], ["--pred-struct", "0"], warn=EXPERIMENTAL)
bad("--tune", [3, 6])
bad("--gop-constraint-rc", [1], CRF)

# ---------------------------------------------------------------------------
# Coding tools and filters
# ---------------------------------------------------------------------------
ok("--tile-columns", [0, 1, 2], input="wide")
ok("--tile-rows", [0, 1], input="wide")
bad("--tile-columns", [5, 7])
bad("--tile-rows", [7])
ok("--enable-dlf", [0, 1, 2])
bad("--enable-dlf", [3])
ok("--enable-cdef", [0, 1])
bad("--enable-cdef", [2, 5])
ok("--enable-restoration", [0, 1])
bad("--enable-restoration", [2])
ok("--enable-gdf", [0, 1])
bad("--enable-gdf", [2])
ok("--enable-mfmv", [0, 1])
bad("--enable-mfmv", [2])
ok("--enable-tf", [0, 1, 2])
bad("--enable-tf", [3])
ok("--enable-kf-tf", [0, 1])
ok("--tf-strength", [0, 4])
bad("--tf-strength", [5])
ok("--scm", [0, 1, 2])
bad("--scm", [3])
# Film grain synthesis is not supported yet
ok("--film-grain", [0])
bad("--film-grain", [1, 50, 51])
ok("--film-grain-denoise", [0, 1])
bad("--film-grain-denoise", [2])
ok("--adaptive-film-grain", [0, 1])
case("fgs-table", ["--fgs-table", "{grain_tbl}"], "reject", presets=[3],
     files={"grain.tbl": open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Config",
                                           "ExampleFilmGrainTable.tbl")).read()})
# ROI maps use segmentation, which is not supported yet (a uniform +8 map for the 3x3 64x64 blocks of the clip)
case("roi-map-file", ["--roi-map-file", "{roi_map_txt}"], "reject", presets=[3],
     files={"roi_map.txt": "0 " + " ".join(["8"] * 9) + "\n"})
ok("--lossless", [0])
bad("--lossless", [1])
ok("--enable-variance-boost", [0, 1])
ok("--variance-boost-strength", [1, 4], ["--enable-variance-boost", "1"])
bad("--variance-boost-strength", [0, 5], ["--enable-variance-boost", "1"])
ok("--variance-octile", [1, 8], ["--enable-variance-boost", "1"])
bad("--variance-octile", [0, 9], ["--enable-variance-boost", "1"])
ok("--variance-boost-curve", [0, 1, 2], ["--enable-variance-boost", "1"])
bad("--variance-boost-curve", [3], ["--enable-variance-boost", "1"])
ok("--qp-scale-compress-strength", [0, 3])
bad("--qp-scale-compress-strength", [4])
ok("--luminance-qp-bias", [0, 100])
bad("--luminance-qp-bias", [101])
ok("--sharpness", [-7, 0, 7])
bad("--sharpness", [-8, 8])
# Limiting the transform size is not applied yet
ok("--max-tx-size", [64])
bad("--max-tx-size", [16, 32, 128])
ok("--ac-bias", [0, 1.5, 8])
bad("--ac-bias", [-1, 8.5])
# Fixed, random and pattern resize are supported, with references of a different size; dynamic and random access
# resize and frame resize events are not supported yet
ok("--resize-mode", [0, 1, 2, 5])
ok("--resize-denom", [8, 16])
ok("--resize-kf-denom", [8, 16])
bad("--resize-mode", [3, 4, 6])
bad("--resize-denom", [7, 17])
for denom in (9, 16):
    case("resize-mode=1@resize-denom=%d" % denom,
         ["--resize-mode", "1", "--resize-denom", str(denom), "--resize-kf-denom", str(denom)], "conform")
case("resize-mode=1@resize-denom=12", ["--resize-mode", "1", "--resize-denom", "12", "--resize-kf-denom", "12"],
     "conform", input="10bit")
for kf_denom, denom in ((8, 16), (16, 9)):
    case("resize-kf-denom=%d@resize-denom=%d" % (kf_denom, denom),
         ["--resize-mode", "1", "--resize-denom", str(denom), "--resize-kf-denom", str(kf_denom), "--keyint", "8"],
         "conform")
case("resize-kf-denom=8@resize-denom=13", ["--resize-mode", "1", "--resize-denom", "13", "--resize-kf-denom", "8",
                                           "--keyint", "8"], "conform", input="10bit")
case("resize-mode=2", ["--resize-mode", "2"], "conform", input="10bit")
# The AVM CTC pattern changes the size at frames 17 and 33 in random access, at every frame up to 8 in low delay
case("resize-mode=5@frames=40", ["--resize-mode", "5"], "conform", frames=40)
case("resize-mode=5@pred-struct=1", ["--resize-mode", "5", "--pred-struct", "1"], "conform", warn=EXPERIMENTAL,
     frames=20)
case("resize-mode=5@pred-struct=1", ["--resize-mode", "5", "--pred-struct", "1"], "conform", warn=EXPERIMENTAL,
     frames=20, input="10bit")
case("frame-resz-events", ["--resize-mode", "4", "--frame-resz-events", "5,10", "--frame-resz-kf-denoms", "8,12",
                           "--frame-resz-denoms", "16,8"], "reject", presets=[3])
case("frame-resz-denoms=17", ["--resize-mode", "4", "--frame-resz-events", "5", "--frame-resz-kf-denoms", "8",
                              "--frame-resz-denoms", "17"], "reject", presets=[3])
# Switch frames are not supported yet
ok("--sframe-dist", [0])
for mode in (1, 2):
    case("sframe-mode=%d" % mode, ["--sframe-dist", "8", "--sframe-mode", str(mode)], "reject", presets=[3])
bad("--sframe-dist", [-1, 8])
bad("--sframe-mode", [0, 5], ["--sframe-dist", "8"])

# ---------------------------------------------------------------------------
# Color description and HDR metadata
# ---------------------------------------------------------------------------
# Color description is accepted but not signaled yet; HDR metadata is not supported yet
ok("--color-primaries", [1, 9, "bt709"], warn=NOT_SIGNALED)
ok("--transfer-characteristics", [1, 16, "smpte2084"], warn=NOT_SIGNALED)
ok("--matrix-coefficients", [1, 9, "bt709"], warn=NOT_SIGNALED)
ok("--color-range", [1, "full"], warn=NOT_SIGNALED)
ok("--color-range", [0])
bad("--color-range", [2])
ok("--chroma-sample-position", [1, 2, "left"], warn=NOT_SIGNALED)
ok("--chroma-sample-position", [0])
case("hdr10_colors", ["--color-primaries", "bt2020", "--transfer-characteristics", "smpte2084",
                      "--matrix-coefficients", "bt2020-ncl"], "conform", input="10bit", warn=NOT_SIGNALED)
bad("--mastering-display", ["G(0.2650,0.6900)B(0.1500,0.0600)R(0.6800,0.3200)WP(0.3127,0.3290)L(1000.0,1)"],
    input="10bit")
bad("--content-light", ["1000,400"], input="10bit")

# ---------------------------------------------------------------------------
# Multi-view
# ---------------------------------------------------------------------------
# Multi-view coding supports 2-4 views of 4:2:0 input in random access with CRF or CQP. The views are read from one
# interleaved input (-n counts time instants: 10 time instants of 4 views take the 40 frames of the clip) and the recon
# pictures of all the views go to one file, in the output order of the decoder.
MV = ["--multiview-interleaved-input", "1", "--multiview-recon-interleaved", "1"]
MV2 = ["--num-views", "2"] + MV
ok("--num-views", [1])
ok("--num-views", [2, 3, 4], MV)
ok("--num-views", [2], MV, input="10bit")
bad("--num-views", [0, 5, 8, 9], MV)
bad("--num-views", [2])  # one input file for two views
bad("--num-views", [2], MV, input="422")
ok("--multiview-view-types", ["left,right", "0,1", "explicit"], MV2)
bad("--multiview-view-types", [5, "foo"], MV2)
ok("--multiview-view-ids", ["5,7", "0,255"], MV2)
bad("--multiview-view-ids", [256], MV2)
ok("--multiview-dep-qindex-offset", [-64, 0, 64], MV2)
bad("--multiview-dep-qindex-offset", [-65, 65], MV2)
bad("--multiview-interleaved-input", [2], ["--num-views", "2"])
bad("--multiview-recon-interleaved", [2], ["--num-views", "2", "--multiview-interleaved-input", "1"])
# The DPB caps the hierarchy: 5 levels with 2 views, 3 with 3 views, 2 with 4 views
ok("--hierarchical-levels", [5], MV2)
ok("--hierarchical-levels", [2], ["--num-views", "4"] + MV)
bad("--hierarchical-levels", [4], ["--num-views", "3"] + MV)
bad("--pred-struct", [0, 1], MV2)
bad("--keyint", [1], MV2)
case("num-views=2@vbr", MV2 + VBR, "reject", presets=[3])
