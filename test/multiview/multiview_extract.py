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
"""Embedded-layer (view) extraction of a multi-view stream.

  multiview_extract.py s.obu --keep-mlayers 0[,1,..] -o out.obu

Drops every OBU whose mlayer is not kept (frame OBUs CLK/TG/TIP/SEF/... and any
OBU carrying an extension byte with such an mlayer). TD, SH, LCR and other
mlayer-0 OBUs (metadata included) are kept unchanged; the SH and LCR still
describe all N layers, which the decoder accepts (fewer mlayers than
max_mlayer_id). Warns when the kept set is not closed under the default
lower-triangular dependency map (any kept mlayer m needs all mlayers < m).
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import multiview_lib as M  # noqa: E402

STRUCTURAL = {M.OBU_TEMPORAL_DELIMITER, M.OBU_SEQUENCE_HEADER,
              M.OBU_LAYER_CONFIGURATION_RECORD, M.OBU_OPERATING_POINT_SET,
              M.OBU_ATLAS_SEGMENT, M.OBU_MULTI_STREAM_DECODER_OPERATION}


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("stream")
    ap.add_argument("--keep-mlayers", required=True, help="comma list, e.g. 0 or 0,1")
    ap.add_argument("-o", "--out", required=True)
    a = ap.parse_args()
    keep = sorted(set(int(x) for x in a.keep_mlayers.split(",")))
    data, obus, errors, pre, tus = M.read_stream(a.stream)
    if errors:
        print("ERROR: %s: %s" % (a.stream, "; ".join(errors)))
        return 1
    rc = 0
    if keep != list(range(len(keep))):
        print("WARNING: kept mlayers %s are not 0..k; with the default dependency map "
              "(every mlayer depends on all lower ones) the result is not decodable" % keep)
        rc = 1
    kept, dropped = {}, {}
    out = bytearray()
    for o in obus:
        if o.type in STRUCTURAL or o.mlayer in keep:
            out += o.raw
            kept[o.name] = kept.get(o.name, 0) + 1
        else:
            k = "%s/m%d" % (o.name, o.mlayer)
            dropped[k] = dropped.get(k, 0) + 1
    with open(a.out, "wb") as f:
        f.write(out)
    print("%s: kept mlayers %s: %d -> %d bytes; kept %s; dropped %s" % (
        a.out, ",".join(map(str, keep)), len(data), len(out),
        " ".join("%s=%d" % kv for kv in sorted(kept.items())),
        " ".join("%s=%d" % kv for kv in sorted(dropped.items())) or "nothing"))
    return rc


if __name__ == "__main__":
    sys.exit(main())
