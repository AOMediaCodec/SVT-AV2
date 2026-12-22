#!/bin/sh
# Compare complete IVF files and ensure the Vulkan path actually ran.
set -eu
encoder=${1:-./Bin/Release/svtav2}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ffmpeg -v error -f lavfi -i testsrc2=size=128x96:rate=24 -frames:v 4 "$work/input.y4m"

encode() {
    "$encoder" -i "$work/input.y4m" -b "$work/$1.ivf" --preset 5 --lp 1 >"$work/$1.log" 2>&1 ||
        { cat "$work/$1.log"; exit 1; }
    test -s "$work/$1.ivf"
}

export SVT_AV2_VULKAN=0
encode cpu
export SVT_AV2_VULKAN=1
encode compute
grep -q 'SVT Vulkan HME batch completed' "$work/compute.log" ||
    { cat "$work/compute.log"; exit 1; }
if grep -q 'using CPU search' "$work/compute.log"; then
    cat "$work/compute.log"
    exit 1
fi
cmp "$work/cpu.ivf" "$work/compute.ivf"

# Force the Linux loader to see no usable drivers.
export VK_DRIVER_FILES="$work/missing.json" VK_ICD_FILENAMES="$work/missing.json"
encode fallback
grep -q 'using CPU search' "$work/fallback.log" ||
    { cat "$work/fallback.log"; exit 1; }
cmp "$work/cpu.ivf" "$work/fallback.ivf"
echo "CPU, Vulkan and CPU fallback produced identical IVF files"
