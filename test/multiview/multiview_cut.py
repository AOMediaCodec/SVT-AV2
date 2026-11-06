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
"""Random-access cut of a multi-view stream.

  multiview_cut.py s.obu --key-tu k -o cut.obu
      Keep the stream from the TD of the k-th key TU onwards (k is 1-based; a key
      TU is a TU whose first VCL OBU is a CLK). The bytes are copied unchanged.
      Exit 1 when the stream has fewer than k key TUs.

  multiview_cut.py --cmp-tail dec_vk.yuv rec_vk.yuv W H [bitdepth] (--stream cut.obu | --frames K)
      Compare a cut decode (one view) with the tail of the same view's full
      reconstruction. The cut decode must hold exactly K frames, K = the number of
      TUs of the cut stream (--stream; every TU outputs one frame per view) or
      --frames K (the "kept K TUs" of the cut step), and they must equal the last K
      recon frames. Without either, cutK.dec_v<k>.yuv is checked against cutK.obu
      when that file exists; otherwise it is an error:
      lining the decode up with the end of the recon alone would accept a cut
      decode that lost its first pictures. With a cut stream (--stream or by name)
      the bit depth defaults to its SH bit depth, and a given bit depth or W x H
      that contradicts the SH is an error; with --frames it defaults to 8.
      bitdepth > 8 means 16-bit LE samples.
      Exit 0 iff the count matches and the frames are identical.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import multiview_lib as M  # noqa: E402


def cut(path, k, out):
    data, obus, errors, pre, tus = M.read_stream(path)
    if errors:
        print("ERROR: %s: %s" % (path, "; ".join(errors)))
        return 1
    keys = [t for t in tus if t.is_key]
    print("%s: %d bytes, %d TUs, %d key TUs at TU %s" % (
        path, len(data), len(tus), len(keys), M.ranges([t.index for t in keys]) or "-"))
    if k < 1 or k > len(keys):
        print("ERROR: --key-tu %d out of range (1..%d)" % (k, len(keys)))
        return 1
    t = keys[k - 1]
    hdr = [o.name for o in t.obus if not o.is_vcl]
    with open(out, "wb") as f:
        f.write(data[t.offset:])
    print("%s: key TU %d = TU %d at byte %d (%s), kept %d TUs, %d bytes" % (
        out, k, t.index, t.offset, " ".join(hdr), len(tus) - t.index, len(data) - t.offset))
    if M.OBU_SEQUENCE_HEADER not in [o.type for o in t.obus]:
        print("WARNING: the cut TU carries no sequence header; the cut is not decodable")
        return 1
    return 0


def cmp_tail(dec, rec, w, h, bd, expect):
    fs = M.frame_bytes(w, h, bd)
    nd, rd = M.yuv_frame_count(dec, fs)
    nr, rr = M.yuv_frame_count(rec, fs)
    print("cut decode %s: %d frames; recon %s: %d frames; %dx%d %d-bit; expected %d frames" % (
        dec, nd, rec, nr, w, h, bd, expect))
    if rd or rr:
        print("ERROR: file size not a multiple of the frame size %d (wrong size or bit depth?)"
              % fs)
        return 1
    if nd != expect:
        print("ERROR: the cut decode has %d frames, the cut stream has %d TUs (one output "
              "frame per view per TU): %s" % (nd, expect, "pictures lost" if nd < expect else
                                              "extra pictures"))
        return 1
    if nd == 0 or nd > nr:
        print("ERROR: cut decode has %d frames, recon %d" % (nd, nr))
        return 1
    off = nr - nd
    bad = [i for i, (a, b) in enumerate(zip(M.iter_frames(dec, fs),
                                            M.iter_frames(rec, fs, start=off))) if a != b]
    if bad:
        print("MISMATCH: %d of %d frames differ (cut frame index; recon index = +%d): %s" % (
            len(bad), nd, off, M.ranges(bad)))
        return 1
    print("MATCH: cut decode (%d frames) == recon frames %d..%d" % (nd, off, nr - 1))
    return 0


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--cmp-tail":
        ap = argparse.ArgumentParser(prog="multiview_cut.py --cmp-tail")
        ap.add_argument("dec")
        ap.add_argument("rec")
        ap.add_argument("w", type=int)
        ap.add_argument("h", type=int)
        ap.add_argument("bitdepth", type=int, nargs="?", help="default: the SH bit depth of the "
                        "cut stream (8 with --frames)")
        g = ap.add_mutually_exclusive_group()
        g.add_argument("--stream", help="the cut .obu: expected frames = its TU count, bit depth "
                       "from its SH")
        g.add_argument("--frames", type=int, help="expected frames per view (TUs kept by the "
                       "cut)")
        a = ap.parse_args(sys.argv[2:])
        bd, expect = a.bitdepth, a.frames
        if a.stream is None and a.frames is None:
            a.stream = M.sibling_stream(a.dec)
            if a.stream is None:
                ap.error("the expected frame count is required: --stream cut.obu or --frames K "
                         "(no cut .obu next to %s by the X.dec_v<k>.yuv -> X.obu naming)" % a.dec)
            print("expected frame count and bit depth from %s (same prefix)" % a.stream)
        if a.stream:
            try:
                expect, sh_bd, sh_size = M.stream_info(a.stream)
            except ValueError as e:
                print("ERROR: %s" % e)
                return 1
            if bd is None:
                bd = sh_bd
            elif (bd > 8) != (sh_bd > 8):
                print("ERROR: bitdepth %d given, but %s is %d-bit (a decode of a >8-bit stream "
                      "has 16-bit samples unless the decoder ran with --output-bit-depth=8; then "
                      "use --frames)" % (bd, a.stream, sh_bd))
                return 1
            if (a.w, a.h) != sh_size:
                print("ERROR: %dx%d given, but the SH of %s says %dx%d" % (
                    a.w, a.h, a.stream, sh_size[0], sh_size[1]))
                return 1
        return cmp_tail(a.dec, a.rec, a.w, a.h, bd if bd is not None else 8, expect)
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("stream")
    ap.add_argument("--key-tu", type=int, required=True, help="1-based key TU index")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    return cut(a.stream, a.key_temporal_unit, a.out)


if __name__ == "__main__":
    sys.exit(main())
