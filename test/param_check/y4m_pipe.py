#!/usr/bin/env python3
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
"""Check Y4M pipe handling: python3 test/param_check/y4m_pipe.py Bin/Release/svtav2."""

import subprocess
import sys
import tempfile
from pathlib import Path

from param_check import write_y4m


def check(encoder, directory, depth):
    source = directory / "input.y4m"
    write_y4m(source, 128, 128, 5, depth, flat=True)
    clip = source.read_bytes()
    frame_size = 128 * 128 * 3 // 2 * (1 if depth == 8 else 2)
    recon = directory / "recon.yuv"

    def run(name, data, frames, expected, error=None, extra=()):
        if recon.exists():
            recon.unlink()
        cmd = [encoder, "-i", "stdin" if data is not None else str(source),
               "-b", str(directory / "out.ivf"), "-o", str(recon),
               "--preset", "5", "--lp", "1", "--frames", str(frames), *extra]
        result = subprocess.run(cmd, input=data, capture_output=True, timeout=30)
        log = result.stderr.decode(errors="replace")
        if error is None:
            ok = result.returncode == 0 and "Failed to read" not in log
        else:
            ok = result.returncode == 1 and error in log
        if error == "Skipped all":
            ok = ok and "Unexpected end of Y4M input" not in log
        if not ok or recon.stat().st_size != expected * frame_size:
            raise RuntimeError(f"{name} ({depth}-bit), exit {result.returncode}: {log}")

    run("first frame truncated", clip[:100], 0, 0, "Incomplete Y4M frame")
    run("until EOF", clip, 0, 5)
    run("exact count", clip, 5, 5)
    run("stop early", clip, 3, 3)
    run("short input", clip, 7, 5, "Unexpected end of Y4M input")
    run("partial frame", clip[:-1], 5, 4, "Incomplete Y4M frame")
    run("missing payload", clip + b"FRAME\n", 0, 5, "Incomplete Y4M frame")
    run("broken delimiter", clip + b"FRA", 0, 5, "delimiter")
    run("skip", clip, 0, 3, extra=("--skip", "2"))
    run("short after skip", clip, 4, 3, "Unexpected end of Y4M input", ("--skip", "2"))
    run("short skip", clip, 1, 0, "Skipped all", ("--skip", "6"))
    run("short raw skip", bytes(3 * frame_size), 1, 0, "Skipped all",
        ("-w", "128", "-h", "128", "--input-depth", str(depth), "--skip", "4"))
    run("regular file loops", None, 7, 7)
    stereo = ("--num-views", "2", "--multiview-interleaved-input", "1",
              "--multiview-recon-interleaved", "1")
    run("last complete pair", clip, 0, 4, extra=stereo)
    run("missing second view", clip, 3, 4, "Unexpected end of Y4M input", stereo)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for bit_depth in (8, 10):
            check(sys.argv[1], Path(tmp), bit_depth)
