#!/usr/bin/env python3
# Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
#
# This source code is subject to the terms of the BSD 2 Clause License and
# the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
# was not distributed with this source code in the LICENSE file, you can
# obtain it at https://www.aomedia.org/license/software-license. If the
# Alliance for Open Media Patent License 1.0 was not distributed with this
# source code in the PATENTS file, you can obtain it at
# https://www.aomedia.org/license/patent-license.
"""Split / compare multi-view raw YUV.

  multiview_split.py <dec.yuv> W H N [bitdepth] [--stream s.obu | --frames K]
      Split the raw output of the AV2 reference decoder (all the embedded
      layers in output order, view 0 to N-1 of each time instant: frame i ->
      view i mod N) into <dec>_v<k>.yuv, where <dec> is dec.yuv without the
      .yuv suffix.
      Exit 1 when the frame count is not a multiple of N (files are still written).
      --frames K: the decode must hold exactly N*K frames (one output picture
      per view per temporal unit; the decoder can exit 0 on a truncated stream).
      --stream s.obu: K = the TU count of the decoded stream, and the bit depth (if
      not given) is taken from its sequence header; a given bit depth or W x H that
      contradicts the SH is an error. Without either option, X.dec.yuv is checked
      against X.obu when that file exists, else the count is not verified (a
      WARNING says so) and a wrong bit depth can go unnoticed (a 10-bit decode is
      a whole number of 8-bit "frames").

  multiview_split.py --cmp-frames A B W H [bitdepth] [--max-report K]
      List the frame indices that differ between two I420 files (per-plane
      count of differing samples and max |diff| for the first K differing
      frames). Exit 0 iff both files hold the same number of frames and all
      frames are identical.

bitdepth 8 (default) = 1 byte/sample, >8 = 2 bytes/sample little-endian.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import multiview_lib  # noqa: E402


def split(path, w, h, n, bd, expect=None):
    fs = multiview_lib.frame_bytes(w, h, bd)
    nf, rem = multiview_lib.yuv_frame_count(path, fs)
    if rem:
        print("ERROR: %s: size %d is not a multiple of the %dx%d %d-bit frame size %d"
              % (path, os.path.getsize(path), w, h, bd, fs))
        return 1
    base = path[:-4] if path.endswith(".yuv") else path
    outs = ["%s_v%d.yuv" % (base, k) for k in range(n)]
    fo = [open(p, "wb") for p in outs]
    try:
        for i, b in enumerate(multiview_lib.iter_frames(path, fs)):
            fo[i % n].write(b)
    finally:
        for f in fo:
            f.close()
    counts = [(nf - k + n - 1) // n for k in range(n)]
    print("%s: %d frames %dx%d %d-bit -> %d views: %s" % (
        path, nf, w, h, bd, n, ", ".join("%s (%d)" % (os.path.basename(p), c)
                                         for p, c in zip(outs, counts))))
    if nf % n:
        print("WARNING: %d frames is not a multiple of N=%d (incomplete last temporal unit)"
              % (nf, n))
        return 1
    if expect is not None and nf != n * expect:
        print("ERROR: %d frames, expected N x %d TUs = %d (%s)" % (
            nf, expect, n * expect, "frames lost: truncated or failed decode" if nf < n * expect
            else "too many frames: wrong bit depth or size?"))
        return 1
    return 0


def plane_stats(a, b, w, h, bd):
    """Per plane: (differing samples, max |diff|)."""
    np = multiview_lib.import_numpy()
    dt = np.uint16 if bd > 8 else np.uint8
    x = np.frombuffer(a, dtype=dt).astype(np.int32)
    y = np.frombuffer(b, dtype=dt).astype(np.int32)
    out, o = [], 0
    for sz in multiview_lib.plane_sizes(w, h):
        d = np.abs(x[o:o + sz] - y[o:o + sz])
        out.append((int(np.count_nonzero(d)), int(d.max()) if sz else 0))
        o += sz
    return out


def cmp_frames(pa, pb, w, h, bd, max_report):
    fs = multiview_lib.frame_bytes(w, h, bd)
    na, ra = multiview_lib.yuv_frame_count(pa, fs)
    nb, rb = multiview_lib.yuv_frame_count(pb, fs)
    bad = 0
    for p, r in ((pa, ra), (pb, rb)):
        if r:
            print("WARNING: %s has %d trailing bytes (not a whole %dx%d %d-bit frame)"
                  % (p, r, w, h, bd))
            bad = 1
    n = min(na, nb)
    diff = []
    reports = []
    for i, (a, b) in enumerate(zip(multiview_lib.iter_frames(pa, fs, count=n),
                                   multiview_lib.iter_frames(pb, fs, count=n))):
        if a != b:
            diff.append(i)
            if len(reports) < max_report:
                reports.append((i, plane_stats(a, b, w, h, bd)))
    print("A=%s (%d frames)  B=%s (%d frames)  %dx%d %d-bit" % (pa, na, pb, nb, w, h, bd))
    for i, st in reports:
        print("  frame %d differs: %s" % (i, "  ".join(
            "%s %d samples max|d| %d" % (pl, c, m) for pl, (c, m) in zip("YUV", st))))
    if len(diff) > len(reports):
        print("  ... %d more differing frames" % (len(diff) - len(reports)))
    if na != nb:
        print("FRAME COUNT DIFFERS: %d vs %d (compared the first %d)" % (na, nb, n))
        bad = 1
    if diff:
        print("DIFFERING FRAMES (%d of %d): %s" % (len(diff), n, multiview_lib.ranges(diff)))
        bad = 1
    elif not bad:
        print("IDENTICAL: %d frames" % n)
    else:
        print("first %d frames identical" % n)
    return bad


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--cmp-frames":
        ap = argparse.ArgumentParser(prog="multiview_split.py --cmp-frames")
        ap.add_argument("a")
        ap.add_argument("b")
        ap.add_argument("w", type=int)
        ap.add_argument("h", type=int)
        ap.add_argument("bitdepth", type=int, nargs="?", default=8)
        ap.add_argument("--max-report", type=int, default=20)
        a = ap.parse_args(sys.argv[2:])
        return cmp_frames(a.a, a.b, a.w, a.h, a.bitdepth, a.max_report)
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 usage="%(prog)s dec.yuv W H N [bitdepth] [--stream s.obu | "
                                       "--frames K] | --cmp-frames A B W H [bitdepth]")
    ap.add_argument("dec")
    ap.add_argument("w", type=int)
    ap.add_argument("h", type=int)
    ap.add_argument("n", type=int)
    ap.add_argument("bitdepth", type=int, nargs="?")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--stream", help="decoded .obu: expect N x its TU count frames, bit depth "
                   "from its SH")
    g.add_argument("--frames", type=int, help="expected frames per view (TU count)")
    a = ap.parse_args()
    if a.n < 1:
        ap.error("N must be >= 1")
    bd, expect = a.bitdepth, a.frames
    if not a.stream and a.frames is None:
        a.stream = multiview_lib.sibling_stream(a.dec)
        if a.stream:
            print("expected frame count and bit depth from %s (same prefix; --frames K "
                  "overrides)" % a.stream)
        else:
            print("WARNING: frame count not verified (no --stream/--frames and no %s)"
                  % "X.obu next to X.dec.yuv")
    if a.stream:
        try:
            expect, sh_bd, sh_size = multiview_lib.stream_info(a.stream)
        except ValueError as e:
            print("ERROR: %s" % e)
            return 1
        if bd is None:
            bd = sh_bd
        elif (bd > 8) != (sh_bd > 8):
            print("ERROR: bitdepth %d given, but %s is %d-bit (the decoder writes 16-bit samples "
                  "for >8-bit streams unless --output-bit-depth=8; then use --frames)" % (
                      bd, a.stream, sh_bd))
            return 1
        if (a.w, a.h) != sh_size:
            print("ERROR: %dx%d given, but the SH of %s says %dx%d" % (a.w, a.h, a.stream,
                                                                     sh_size[0], sh_size[1]))
            return 1
    return split(a.dec, a.w, a.h, a.n, bd if bd is not None else 8, expect)


if __name__ == "__main__":
    sys.exit(main())
