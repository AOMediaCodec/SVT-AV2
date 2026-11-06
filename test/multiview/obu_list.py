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
"""List OBUs of an AV2 Section-5 stream: obu_size(leb128, includes header)
then header byte (ext_flag f(1), obu_type f(5), tlayer f(2)) [+ ext byte
(mlayer f(3), xlayer f(5))]. Prints payload hex for small parameter OBUs.

usage: obu_list.py stream.obu [max_tus]
"""
import sys

NAMES = {1: "SEQ_HDR", 2: "TD", 3: "MFH", 4: "CLK", 5: "OLK", 6: "LEAD_TG",
         7: "TG", 8: "META_S", 9: "META_G", 10: "SWITCH", 11: "LEAD_SEF",
         12: "SEF", 13: "LEAD_TIP", 14: "TIP", 15: "BRT", 16: "LCR",
         17: "ATLAS", 18: "OPS", 19: "BRIDGE", 20: "MSDO", 21: "RAS", 22: "QM",
         23: "FGM", 24: "CI", 25: "PAD"}


def leb128(b, i):
    v, s = 0, 0
    while True:
        x = b[i]
        i += 1
        v |= (x & 0x7F) << s
        s += 7
        if not x & 0x80:
            return v, i


def main():
    b = open(sys.argv[1], "rb").read()
    max_tus = int(sys.argv[2]) if len(sys.argv) > 2 else 3
    i, tu = 0, -1
    while i < len(b):
        sz, j = leb128(b, i)
        h = b[j]
        ext = h >> 7
        typ = (h >> 2) & 31
        tl = h & 3
        ml, xl = 0, (31 if typ in (2, 20) else 0)
        hl = 1
        if ext:
            e = b[j + 1]
            ml, xl = e >> 5, e & 31
            hl = 2
        if typ == 2:
            tu += 1
            if tu >= max_tus:
                break
            print("TU %d" % tu)
        pl = b[j + hl:j + sz]
        extra = (" payload=" + pl.hex()) if typ in (16, 18, 17) else ""
        print("  %-8s ext=%d mlayer=%d xlayer=%d tlayer=%d size=%d%s"
              % (NAMES.get(typ, str(typ)), ext, ml, xl, tl, sz, extra))
        i = j + sz


if __name__ == "__main__":
    main()
