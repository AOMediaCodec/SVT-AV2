#!/usr/bin/env bash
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
# Fetch and build the decoders used by param_check.py:
#   avmdec  libavm, the AV2 reference decoder (gates conformance)
#   dav2d   second decoder (advisory unless param_check.py --strict)
#
# Usage: build_decoders.sh [install_dir]   (default: ./param_check_tools)
# Then:  param_check.py --avmdec <dir>/avmdec --dav2d <dir>/dav2d
# Requirements: git, cmake, a C compiler; python3 for meson/ninja (dav2d).

set -euo pipefail

# Pinned revisions. SVT-AV2 targets libavm v1.0.0, the first AV2 release (same decoder as research-v15.0.0).
AVM_REPO=https://github.com/AOMediaCodec/avm.git
AVM_TAG=v1.0.0
DAV2D_REPO=https://code.videolan.org/salomethirot-arm/dav2d.git
DAV2D_REV=d0c7beaf # demo_branch_gitlab, includes the explicit_ref_frame_map fix (86ca0fdb)

dir=$(mkdir -p "${1:-param_check_tools}" && cd "${1:-param_check_tools}" && pwd)
src="$dir/src"
mkdir -p "$src"
jobs=$(getconf _NPROCESSORS_ONLN 2> /dev/null || echo 4)

echo "== libavm $AVM_TAG"
if [ ! -d "$src/avm" ]; then
    git clone --depth 1 --branch "$AVM_TAG" "$AVM_REPO" "$src/avm"
fi
cmake -S "$src/avm" -B "$src/avm-build" -DCMAKE_BUILD_TYPE=Release -DCONFIG_AV2_ENCODER=0 \
    -DENABLE_TESTS=0 -DENABLE_DOCS=0 -DENABLE_TOOLS=0 > /dev/null
cmake --build "$src/avm-build" -j "$jobs" --target avmdec > /dev/null
cp "$src/avm-build/avmdec" "$dir/avmdec"

echo "== dav2d $DAV2D_REV"
if [ ! -d "$src/dav2d" ]; then
    git clone "$DAV2D_REPO" "$src/dav2d"
fi
git -C "$src/dav2d" fetch -q origin '+refs/heads/*:refs/remotes/origin/*'
git -C "$src/dav2d" checkout -q "$DAV2D_REV"
if ! command -v meson > /dev/null || ! command -v ninja > /dev/null; then
    python3 -m venv "$src/venv"
    "$src/venv/bin/pip" -q install meson ninja
    export PATH="$src/venv/bin:$PATH"
fi
(cd "$src/dav2d" && meson setup build --buildtype release -Ddefault_library=static -Denable_tests=false --reconfigure > /dev/null &&
    meson compile -C build > /dev/null)
cp "$src/dav2d/build/tools/dav2d" "$dir/dav2d"

echo "Decoders installed in $dir:"
echo "  --avmdec $dir/avmdec --dav2d $dir/dav2d"
