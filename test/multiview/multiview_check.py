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
"""Checks the high-level syntax of a multi-view stream of SVT-AV2.

  multiview_check.py --stream s.obu --views N [--tus T] [--expect-profile P]
              [--expect-level L] [--fps F] [--size WxH] [--hl H]
              [--pred-struct ra|ld|ai] [--ref-stream n1.obu]
              [--view-types 4,4] [--view-ids 0,1] [--list K]
      Parses the Section-5 OBUs (obu_size leb128 first, then the header) and
      checks the temporal units (one temporal delimiter each, the frames of the
      views in view order, the layer ids of the OBU headers, the key temporal
      units with the layer configuration record (LCR) and the sequence header
      (SH)), and the SH and LCR values the encoder writes. The SH is decoded
      completely (every field, extension, trailing bits) with a bit reader that
      follows read_sequence_header_obu() of the AV2 reference decoder, the LCR
      with one that follows obu_lcr.c. --size, --hl/--pred-struct and
      --ref-stream (the SH of a single-view encode with the same settings)
      extend the SH value checks; --tus, --fps and --expect-level enable the
      TU-count and level checks (SKIP otherwise; --fps: the level the encoder
      selects for the frame rate). With N=1 a single-view stream is checked
      (no LCR).

  multiview_check.py --golden-selftest
      Decodes and verifies the golden LCR OBUs, checks the golden OBU header
      bytes with the header parser and writer, runs negative tests (corrupted
      LCRs must be rejected) and recomputes the level of worked examples.

Every check prints one PASS/FAIL/SKIP line; the last line is a summary.
Exit status 1 when any check fails.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import multiview_lib as M  # noqa: E402

MAX_DETAILS = 6


class Report(object):
    def __init__(self):
        self.rows = []

    def add(self, rule, ok, desc, details=None, skip=False):
        st = "SKIP" if skip else ("PASS" if ok else "FAIL")
        details = details or []
        if isinstance(details, str):
            details = [details]
        self.rows.append((st, rule))
        msg = "%s %-15s %s" % (st, rule, desc)
        if details:
            shown = details[:MAX_DETAILS]
            more = len(details) - len(shown)
            msg += ": " + "; ".join(shown) + (" (+%d more)" % more if more > 0 else "")
        print(msg)
        return ok

    def info(self, text):
        print("INFO %s" % text)

    def summary(self, what):
        fails = [r for s, r in self.rows if s == "FAIL"]
        npass = sum(1 for s, _ in self.rows if s == "PASS")
        nskip = sum(1 for s, _ in self.rows if s == "SKIP")
        if fails:
            print("SUMMARY %s: FAIL (%d failed, %d passed, %d skipped): %s"
                  % (what, len(fails), npass, nskip, " ".join(fails)))
            return 1
        print("SUMMARY %s: PASS (%d passed, %d skipped)" % (what, npass, nskip))
        return 0


def parse_view_types(s, n):
    if s is None:
        return M.default_view_types(n)[0]
    names = {v: k for k, v in M.VIEW_TYPE_NAMES.items()}
    out = []
    for t in s.split(","):
        t = t.strip().lower()
        out.append(names[t] if t in names else int(t))
    if len(out) != n:
        raise SystemExit("--view-types needs %d entries" % n)
    return out


def parse_view_ids(s, n):
    if s is None:
        return list(range(n))
    out = [int(t) for t in s.split(",")]
    if len(out) != n:
        raise SystemExit("--view-ids needs %d entries" % n)
    return out


def fmt_temporal_unit(tu):
    return "TU %d [%s]" % (tu.index, " ".join(
        "%s%s:%d" % (o.name, ("m%d" % o.mlayer) if o.ext else "", o.total_len) for o in tu.obus))


# ----------------------------------------------------------------------------
# Expected LCR and SH values
def lcr_mismatches(d, n, profile, level, view_types, view_ids, purpose=None):
    """Differences between a decoded LCR and the values the encoder writes."""
    if purpose is None:
        purpose = M.expected_purpose(n, view_types)
    bad = []

    def exp(name, got, want):
        if got != want:
            bad.append("%s=%s (expected %s)" % (name, got, want))

    exp("kind", d.get("kind"), "local")
    if d.get("kind") != "local":
        return bad
    exp("lcr_global_id", d["lcr_global_id"], 0)
    exp("lcr_local_id", d["lcr_local_id"], 1)
    exp("lcr_profile_tier_level_info_present_flag",
        d["lcr_profile_tier_level_info_present_flag"], 1 if n <= 7 else 0)
    if d["lcr_profile_tier_level_info_present_flag"]:
        p = d["seq_ptl"]
        exp("lcr_seq_profile_idc", p["lcr_seq_profile_idc"], profile)
        exp("lcr_max_level_idx", p["lcr_max_level_idx"], level)
        exp("lcr_tier_flag", p["lcr_tier_flag"], 0)
        exp("lcr_max_mlayer_count", p["lcr_max_mlayer_count"], n)
        exp("lcr_reserved_2bits", p["lcr_reserved_2bits"], 0)
    exp("lcr_local_atlas_id_present_flag", d["lcr_local_atlas_id_present_flag"], 0)
    exp("lcr_reserved_zero_3bits", d.get("lcr_reserved_zero_3bits"), 0)
    exp("lcr_reserved_zero_5bits", d["lcr_reserved_zero_5bits"], 0)
    x = d["xlayer_info"]
    exp("lcr_rep_info_present_flag", x["lcr_rep_info_present_flag"], 0)
    exp("lcr_xlayer_purpose_present_flag", x["lcr_xlayer_purpose_present_flag"], 1)
    exp("lcr_xlayer_purpose_id", x.get("lcr_xlayer_purpose_id"), purpose)
    exp("lcr_xlayer_color_info_present_flag", x["lcr_xlayer_color_info_present_flag"], 0)
    exp("lcr_embedded_layer_info_present_flag", x["lcr_embedded_layer_info_present_flag"], 1)
    exp("xlayer alignment bits", x["align_bits_value"], 0)
    if x["lcr_embedded_layer_info_present_flag"]:
        exp("lcr_mlayer_map", "0x%02x" % x["lcr_mlayer_map"], "0x%02x" % ((1 << n) - 1))
        for L in x["mlayers"]:
            i = L["mlayer"]
            if i >= n:
                continue
            exp("m%d lcr_tlayer_map" % i, L["lcr_tlayer_map"], 1)
            exp("m%d lcr_layer_type" % i, L["lcr_layer_type"], 0)
            exp("m%d lcr_view_type" % i, L["lcr_view_type"], view_types[i])
            if view_types[i] == 4:
                exp("m%d lcr_view_id" % i, L.get("lcr_view_id"), view_ids[i])
            if i > 0:
                exp("m%d lcr_dependent_layer_map" % i, L.get("lcr_dependent_layer_map"),
                    (1 << i) - 1)
            exp("m%d lcr_same_sh_max_resolution_flag" % i,
                L["lcr_same_sh_max_resolution_flag"], 1)
            exp("m%d alignment bits" % i, L["align_bits_value"], 0)
    exp("lcr_extension_present_flag", d["lcr_extension_present_flag"], 0)
    if not d["trailing_ok"]:
        bad.append("trailing bits invalid")
    if d["extra_bytes"]:
        bad.append("%d bytes after the trailing bits" % d["extra_bytes"])
    return bad


def lcr_summary(d):
    if d.get("kind") != "local":
        return "global LCR id %d xlayer_map 0x%x" % (d.get("lcr_global_config_record_id", -1),
                                                     d.get("lcr_xlayer_map", 0))
    s = "local LCR: global_id=%d local_id=%d ptl=%d" % (
        d["lcr_global_id"], d["lcr_local_id"], d["lcr_profile_tier_level_info_present_flag"])
    if d["lcr_profile_tier_level_info_present_flag"]:
        p = d["seq_ptl"]
        s += "(profile %d level %s tier %d max_mlayer_count %d rsv %d)" % (
            p["lcr_seq_profile_idc"], M.level_name(p["lcr_max_level_idx"]), p["lcr_tier_flag"],
            p["lcr_max_mlayer_count"], p["lcr_reserved_2bits"])
    x = d["xlayer_info"]
    s += " atlas=%d rep=%d purpose=%s color=%d embedded=%d" % (
        d["lcr_local_atlas_id_present_flag"], x["lcr_rep_info_present_flag"],
        ("%d(%s)" % (x["lcr_xlayer_purpose_id"], M.PURPOSE_NAMES.get(
            x["lcr_xlayer_purpose_id"], "?"))) if x["lcr_xlayer_purpose_present_flag"] else "-",
        x["lcr_xlayer_color_info_present_flag"], x["lcr_embedded_layer_info_present_flag"])
    if x["lcr_embedded_layer_info_present_flag"]:
        s += " mlayer_map=0x%02x" % x["lcr_mlayer_map"]
        for L in x["mlayers"]:
            s += " [m%d tmap=%d type=%d view=%s%s dep=%s same_sh=%d]" % (
                L["mlayer"], L["lcr_tlayer_map"], L["lcr_layer_type"],
                M.VIEW_TYPE_NAMES.get(L["lcr_view_type"], str(L["lcr_view_type"])),
                (":%d" % L["lcr_view_id"]) if "lcr_view_id" in L else "",
                ("0x%x" % L["lcr_dependent_layer_map"]) if "lcr_dependent_layer_map" in L else "-",
                L["lcr_same_sh_max_resolution_flag"])
    s += " ext=%d trailing=%s extra_bytes=%d" % (d["lcr_extension_present_flag"],
                                                 "ok" if d["trailing_ok"] else "BAD",
                                                 d["extra_bytes"])
    return s


def sh_summary(sh):
    return ("seq_header_id=%d profile=%d(%s) level=%s(idx %d) tier=%d %s %d-bit %dx%d "
            "seq_lcr_id=%d still=%d max_tlayer_id=%d max_mlayer_id=%d seq_max_mlayer_cnt=%d "
            "monotonic=%d display_delay_m1=%s mlayer_dep_present=%d dep_map=%s sb=%d "
            "order_hint_bits=%s explicit_ref_map=%d ref_frames=%d short_refresh=%d scc=%d "
            "tiles=%s film_grain=%d ext=%d trailing=%s extra_bytes=%d" % (
                sh["seq_header_id"], sh["seq_profile_idc"],
                M.PROFILE_NAMES.get(sh["seq_profile_idc"], "reserved"),
                M.level_name(sh["seq_max_level_idx"]), sh["seq_max_level_idx"], sh["seq_tier"],
                M.CHROMA_NAMES[sh["chroma_format_idc"]], sh["bit_depth"], sh["max_frame_width"],
                sh["max_frame_height"], sh["seq_lcr_id"], sh["still_picture"],
                sh["max_tlayer_id"], sh["max_mlayer_id"], sh["seq_max_mlayer_cnt"],
                sh["monotonic_output_order_flag"],
                sh["seq_max_initial_display_delay_minus_1"] if sh.get(
                    "seq_max_display_model_info_present_flag") else "-",
                sh["mlayer_dependency_present_flag"],
                "/".join("".join(map(str, r)) for r in sh["mlayer_dependency_map"]),
                sh["sb_size"], sh.get("order_hint_bits", "-"), sh["enable_explicit_ref_frame_map"],
                sh["ref_frames"], sh["enable_short_refresh_frame_flags"],
                sh["force_screen_content_tools"],
                ("%dx%d" % (sh["tile_info"]["cols"], sh["tile_info"]["rows"]))
                if sh["seq_tile_info_present_flag"] else "-", sh["film_grain_params_present"],
                sh["seq_extension_present_flag"], "ok" if sh["trailing_ok"] else "BAD",
                sh["extra_bytes"]))


def expected_profile(n):
    return {1: 0, 2: 1, 3: 2}.get(n, 31)


# Cap on hierarchical_levels per number of views in random access (N=1: the SVT maximum)
HL_CAP = {1: 5, 2: 5, 3: 3, 4: 2}


def display_delay_mismatches(sh, n, hl, pred_struct, rep):
    """seq_max_initial_display_delay_minus_1: RA only (SVT signals the display model for
    neither low delay nor all intra); N=1 min(hl+1, 10)-1, N>1 N*(hl+1)-1 <= 15.
    Without --hl the value must at least be of that form for an hl within the cap."""
    det = []
    present = sh["seq_max_display_model_info_present_flag"]
    d = sh["seq_max_initial_display_delay_minus_1"]
    if pred_struct in ("ld", "ai"):
        if present:
            det.append("display model info present (delay-1 %d); SVT signals it for random "
                       "access only" % d)
        return det
    if not present:
        if pred_struct == "ra" or hl is not None:
            det.append("no display model info: random access signals "
                       "seq_max_initial_display_delay_minus_1")
        return det
    if hl is not None:
        want = n * (hl + 1) - 1 if n > 1 else min(hl + 1, 10) - 1
        if d != want:
            det.append("seq_max_initial_display_delay_minus_1=%d, expected %d for hl %d, "
                       "N=%d" % (d, want, hl, n))
    elif n > 1:
        cap = HL_CAP.get(n, 1)
        if (d + 1) % n or not 0 <= (d + 1) // n - 1 <= cap:
            det.append("seq_max_initial_display_delay_minus_1=%d is not N*(hl+1)-1 for any hl "
                       "0..%d (N=%d)" % (d, cap, n))
        else:
            rep.info("display delay-1 %d = N*(hl+1)-1 with hl %d (pass --hl to require a "
                     "value)" % (d, (d + 1) // n - 1))
    elif d > 5:  # N=1: min(hl+1, 10)-1 with SVT's hl <= 5
        det.append("seq_max_initial_display_delay_minus_1=%d > 5 (min(hl+1, 10)-1 with hl <= 5)"
                   % d)
    return det


# fields that are not compared by sh_vs_n1: bookkeeping, the level (it depends on N*fps)
# and the maps whose size follows max_mlayer_id
SH_NOCMP = {"_bitpos", "parsed_bits", "dependency_info_end_bit", "ref_frames_end_bit",
            "short_refresh_end_bit", "trailing_ok", "extra_bytes", "extra_nonzero",
            "seq_max_level_idx", "seq_max_mlayer_cnt_minus_1_bits", "mlayer_dependency_map",
            "tlayer_dependency_map", "tile_info"}


def sh_vs_n1(sh, ref, n, profile):
    """Differences between an N-view SH and the SH of an N=1 encode with the same settings:
    the multi-view fields (profile, seq_lcr_id, layer ids and count, DPB size, display
    delay) must follow from the N=1 values, everything else (frame size, conformance
    window, colour, every tool flag, tiles, ...) must be equal."""
    exp = dict(ref)
    if n > 1:
        exp.update(seq_profile_idc=profile, seq_lcr_id=1, max_mlayer_id=n - 1,
                   seq_max_mlayer_cnt=n, ref_frames=16, ref_frames_present=1, ref_frames_log2=4)
        if ref.get("seq_max_display_model_info_present_flag"):
            exp["seq_max_initial_display_delay_minus_1"] = n * (
                ref["seq_max_initial_display_delay_minus_1"] + 1) - 1
    det = []
    for k in sorted((set(sh) | set(exp)) - SH_NOCMP):
        if sh.get(k) != exp.get(k):
            det.append("%s=%s (N=1 SH %s -> expected %s)" % (k, sh.get(k), ref.get(k),
                                                            exp.get(k)))
    t, rt = sh.get("tile_info"), ref.get("tile_info")
    if t != rt:
        det.append("sequence tile info %s (N=1 SH %s)" % (
            t and "%dx%d uniform=%d" % (t["cols"], t["rows"], t["uniform_spacing"]),
            rt and "%dx%d uniform=%d" % (rt["cols"], rt["rows"], rt["uniform_spacing"])))
    return det


# ----------------------------------------------------------------------------
def check_stream(a):
    rep = Report()
    n = a.views
    data, obus, errors, pre, tus = M.read_stream(a.stream)
    keys = [t for t in tus if t.is_key]
    hist = {}
    for o in obus:
        k = o.name + ("(ext)" if o.ext else "")
        hist[k] = hist.get(k, 0) + 1
    print("stream %s: %d bytes, %d OBUs, %d TUs (%d key TUs: %s), N=%d" % (
        a.stream, len(data), len(obus), len(tus), len(keys),
        M.ranges([t.index for t in keys]) or "-", n))
    print("  OBU types: " + " ".join("%s=%d" % kv for kv in sorted(hist.items())))
    for t in tus[:a.list]:
        print("  " + fmt_temporal_unit(t))

    # SH / LCR decode
    sh_obus = [o for o in obus if o.type == M.OBU_SEQUENCE_HEADER]
    lcr_obus = [o for o in obus if o.type == M.OBU_LAYER_CONFIGURATION_RECORD]
    sh_variants = []  # (obu, decoded SH or None, error) per distinct SH OBU
    for o in sh_obus:
        if o.raw not in [v[0].raw for v in sh_variants]:
            try:
                sh_variants.append((o, M.parse_sequence_header(o.payload), None))
            except M.BitstreamError as e:
                sh_variants.append((o, None, str(e)))
    sh = sh_variants[0][1] if sh_variants else None
    sh_err = sh_variants[0][2] if sh_variants else None
    for k, (o, d, err) in enumerate(sh_variants):
        print("  SH%s (%d bytes, %d copies): %s" % (
            (" variant %d" % (k + 1)) if len(sh_variants) > 1 else "", o.total_len,
            sum(1 for x in sh_obus if x.raw == o.raw),
            sh_summary(d) if d else "decode error: %s" % err))
    if not sh_obus:
        print("  SH: absent")
    lcr_variants = []
    for o in lcr_obus:
        if o.raw not in [v[0].raw for v in lcr_variants]:
            try:
                d = M.parse_lcr(o.payload, o.xlayer)
                err = None
            except M.BitstreamError as e:
                d, err = None, str(e)
            lcr_variants.append((o, d, err))
    lcr = lcr_variants[0][1] if lcr_variants else None
    for o, d, err in lcr_variants:
        print("  LCR (%d bytes, hex %s): %s" % (o.total_len, o.raw.hex(),
                                               lcr_summary(d) if d else "decode error: " + err))
    if not lcr_obus:
        print("  LCR: absent")

    # parse
    rep.add("parse", not errors and not pre and bool(data),
            "Section-5 OBU framing (leb128 obu_size incl. header, then header)",
            errors + (["%d OBUs before the first TD" % len(pre)] if pre else []) +
            ([] if data else ["empty file"]))

    # R2
    det = []
    if obus and obus[0].type != M.OBU_TEMPORAL_DELIMITER:
        det.append("stream does not start with a TD (first OBU %s)" % obus[0].name)
    for k, t in enumerate(tus):
        if not t.frames:
            det.append("TU %d has no frame (TD followed by %s)" % (
                t.index, " ".join(o.name for o in t.obus[1:]) or "nothing"))
            continue
        prev = tus[k - 1] if k > 0 else None
        # a TD between the views of one instant splits it: TU k-1 = views 0..j-1, TU k = j..
        if (t.frames[0].mlayer != 0 and prev is not None and prev.frames and
                prev.frames[-1].mlayer < t.frames[0].mlayer and len(prev.frames) < n):
            det.append("TU %d continues the views of TU %d at mlayer %d (extra TD inside a "
                       "temporal unit)" % (t.index, prev.index, t.frames[0].mlayer))
        # a missing TD merges instants: views 0..j-1, then the sequence restarts at mlayer 0
        ml = [f.mlayer for f in t.frames]
        for j in range(1, len(ml)):
            if ml[j] == 0 and ml[:j] == list(range(j)):
                det.append("TU %d restarts at mlayer 0 at frame unit %d (missing TD: more than "
                           "one instant in a TU)" % (t.index, j))
    rep.add("td", not det and bool(tus), "exactly one TD, first in every TU (%d TUs)"
            % len(tus), det)

    # layer ids of the OBU headers
    det = []
    maxm = sh["max_mlayer_id"] if sh else n - 1
    for t in tus:
        for o in t.obus:
            where = "TU %d %r" % (t.index, o)
            if o.type == M.OBU_TEMPORAL_DELIMITER:
                if o.raw != M.unhex(M.GOLDEN_TD):  # the TD of svt_avm_encode_td()
                    det.append(where + ": TD is '%s', must be '%s' (1-byte obu_size, no "
                               "extension, tlayer 0, no payload)" % (o.raw.hex(" "), M.GOLDEN_TD))
                continue
            if o.tlayer != 0:
                det.append(where + ": tlayer %d" % o.tlayer)
            if o.xlayer != 0:
                det.append(where + ": xlayer %d" % o.xlayer)
            if o.ext and o.mlayer == 0:
                det.append(where + ": extension byte with mlayer 0")
            if o.type in (M.OBU_SEQUENCE_HEADER, M.OBU_LAYER_CONFIGURATION_RECORD,
                          M.OBU_OPERATING_POINT_SET, M.OBU_ATLAS_SEGMENT) and o.mlayer:
                det.append(where + ": must have mlayer 0")
            if o.type in M.METADATA_TYPES and o.mlayer:
                # the encoder drops the metadata attached to views > 0, so the only
                # metadata is view 0's, written without an extension byte
                det.append(where + ": metadata at mlayer %d (the metadata of views > 0 is "
                           "dropped; metadata has mlayer 0, no extension byte)" % o.mlayer)
            if o.mlayer > maxm or o.mlayer >= n:
                det.append(where + ": mlayer %d > max_mlayer_id %d / N-1 %d" % (
                    o.mlayer, maxm, n - 1))
    rep.add("layer-ids", not det, "extension byte iff mlayer>0; xlayer 0 and tlayer 0 "
            "everywhere; TD = 01 08; SH/LCR/metadata at mlayer 0", det)

    # frame order
    det = []
    for t in tus:
        ml = [f.mlayer for f in t.frames]
        if ml != list(range(n)):
            det.append("TU %d frames at mlayers %s (types %s)" % (
                t.index, ml, ",".join(f.obus[0].name for f in t.frames)))
        for f in t.frames:
            for e in f.errors:
                det.append("TU %d: %s" % (t.index, e))
    rep.add("frame-order", not det and bool(tus),
            "frame units in mlayer order 0..%d, each exactly once per TU" % (n - 1), det)

    # One VCL OBU per frame, which is what SVT writes (svt_avm_write_frame_obu:
    # num_tilegroups 1, all tiles in one OBU). Continuation tile groups are legal AV2, but
    # their tile ranges are not parsed here: a repeated continuation of the right mlayer and
    # type passes frame-order.
    det = []
    for t in tus:
        for f in t.frames:
            if len(f.obus) > 1:
                det.append("TU %d m%d: one frame in %d VCL OBUs (%s: continuation tile groups)"
                           % (t.index, f.mlayer, len(f.obus), " ".join(o.name for o in f.obus)))
    rep.add("one-tile-group", not det, "every frame is one VCL OBU (each mlayer's VCL OBU "
            "once per TU; SVT writes one tile group per frame)", det)

    # no non-VCL after VCL
    det = []
    for t in tus:
        seen = False
        for o in t.obus:
            if o.is_vcl:
                seen = True
            elif seen:
                det.append("TU %d: %r after a VCL OBU" % (t.index, o))
    rep.add("non-vcl-order", not det, "no non-VCL OBU after a VCL OBU inside a TU", det)

    # allowed OBU types
    det = []
    allowed_nonvcl = {M.OBU_TEMPORAL_DELIMITER, M.OBU_SEQUENCE_HEADER,
                      M.OBU_LAYER_CONFIGURATION_RECORD} | M.METADATA_TYPES
    allowed_vcl = {M.OBU_CLOSED_LOOP_KEY, M.OBU_REGULAR_TILE_GROUP, M.OBU_REGULAR_TIP,
                   M.OBU_REGULAR_SEF}
    for t in tus:
        for o in t.obus:
            if (o.is_vcl and o.type not in allowed_vcl) or (not o.is_vcl and o.type not in
                                                            allowed_nonvcl):
                det.append("TU %d: %r" % (t.index, o))
    rep.add("obu-types", not det, "only TD/LCR/SH/metadata and CLK/TG/TIP/SEF OBUs "
            "(no OPS/MFH/QM/FGM/CI/OLK/leading/S-frame/RAS/bridge)", det)

    # closed-loop key frames
    det = []
    for t in tus:
        for k, f in enumerate(t.frames):
            if f.type == M.OBU_CLOSED_LOOP_KEY and (k != 0 or f.mlayer != 0):
                det.append("TU %d: CLK as frame unit %d at mlayer %d" % (t.index, k, f.mlayer))
            if f.mlayer > 0 and f.type in (M.OBU_OPEN_LOOP_KEY, M.OBU_SWITCH, M.OBU_RAS_FRAME):
                det.append("TU %d: %s at mlayer %d" % (t.index, f.obus[0].name, f.mlayer))
    if tus and not tus[0].is_key:
        det.append("first TU does not start with a CLK")
    rep.add("clk", not det, "CLK only as the first frame unit of a TU, at mlayer 0", det)

    # headers of the key TUs
    det = []
    want = ([M.OBU_LAYER_CONFIGURATION_RECORD] if n > 1 else []) + [M.OBU_SEQUENCE_HEADER]
    for t in tus:
        hdr = [o.type for o in t.obus if o.type in (M.OBU_SEQUENCE_HEADER,
                                                    M.OBU_LAYER_CONFIGURATION_RECORD)]
        first_vcl_idx = next((i for i, o in enumerate(t.obus) if o.is_vcl), len(t.obus))
        late = [o for o in t.obus[first_vcl_idx:] if o.type in (
            M.OBU_SEQUENCE_HEADER, M.OBU_LAYER_CONFIGURATION_RECORD)]
        if t.is_key:
            if hdr != want:
                det.append("key TU %d carries [%s], expected [%s]" % (
                    t.index, " ".join(M.obu_name(x) for x in hdr),
                    " ".join(M.obu_name(x) for x in want)))
            # metadata must follow the SH (TD, LCR, SH, metadata..., frames)
            pre_vcl = [o.type for o in t.obus[1:first_vcl_idx]]
            md_before = [i for i, x in enumerate(pre_vcl) if x in M.METADATA_TYPES]
            hd_after = [i for i, x in enumerate(pre_vcl) if x in want]
            if md_before and hd_after and min(md_before) < max(hd_after):
                det.append("key TU %d: metadata before LCR/SH" % t.index)
        else:
            if hdr:
                det.append("TU %d (first VCL %s) carries %s" % (
                    t.index, t.first_vcl.name if t.first_vcl else "none",
                    " ".join(M.obu_name(x) for x in hdr)))
            # Metadata only in key TUs. Metadata after the frames is reported by
            # non-vcl-order; this catches metadata before the frames of a non-key TU.
            md = [o for o in t.obus[:first_vcl_idx] if o.type in M.METADATA_TYPES]
            if md:
                det.append("non-key TU %d carries %d metadata OBU(s) (%s) before its frames: "
                           "metadata only in key TUs" % (t.index, len(md),
                                                         " ".join(o.name for o in md)))
        if late:
            det.append("TU %d: %s after frame data" % (t.index, " ".join(o.name for o in late)))
    rep.add("key-headers", not det and bool(keys),
            "%s exactly once in every key TU (first VCL = CLK) before any VCL OBU, never in "
            "other TUs; metadata only in key TUs, after them (%d key TUs)" % (
                "LCR then SH" if n > 1 else "SH", len(keys)), det)

    # repeated headers are identical
    det = []
    for name, lst in (("SH", sh_obus), ("LCR", lcr_obus)):
        var = sorted(set(o.raw for o in lst))
        if len(var) > 1:
            det.append("%d distinct %s variants among %d copies" % (len(var), name, len(lst)))
    rep.add("header-repeats", not det and bool(sh_obus),
            "SH (%d copies) and LCR (%d copies) bit-identical across repeats" % (
                len(sh_obus), len(lcr_obus)), det or ([] if sh_obus else ["no SH"]))

    view_types = parse_view_types(a.view_types, n)
    view_ids = parse_view_ids(a.view_ids, n)
    if n > 1:
        # LCR syntax
        det = []
        if not lcr_obus:
            det.append("no LCR OBU (Annex A: IOP1/IOP2 streams with >1 embedded layer need a "
                       "local LCR)")
        for o, d, err in lcr_variants:
            if err:
                det.append("decode error: " + err)
                continue
            if d["kind"] != "local":
                det.append("LCR is global (xlayer 31), expected a local LCR (xlayer 0)")
            if o.ext:
                det.append("LCR header has an extension byte")
            if not d["trailing_ok"]:
                det.append("invalid trailing bits")
            if d["extra_bytes"]:
                det.append("%d %s bytes after the trailing bits" % (
                    d["extra_bytes"], "non-zero" if d["extra_nonzero"] else "zero"))
        rep.add("lcr-syntax", not det, "LCR decodes with the obu_lcr.c syntax "
                "(local, trailing bits, nothing after them)", det)
        # LCR values
        if lcr and sh:
            mism = lcr_mismatches(lcr, n, sh["seq_profile_idc"], sh["seq_max_level_idx"],
                                  view_types, view_ids)
            rep.add("lcr-fields", not mism, "LCR fields equal the encoder's (views %s)" %
                    ",".join("%s%s" % (M.VIEW_TYPE_NAMES.get(t, t), (":%d" % i) if t == 4 else "")
                             for t, i in zip(view_types, view_ids)), mism)
            exp_bytes = M.write_local_lcr(n, sh["seq_profile_idc"], sh["seq_max_level_idx"],
                                          view_types, view_ids)
            got = lcr_variants[0][0].raw
            rep.add("lcr-bytes", got == exp_bytes, "LCR OBU equals the output of "
                    "multiview_lib.write_local_lcr()",
                    [] if got == exp_bytes else ["got %s expected %s" % (got.hex(),
                                                                         exp_bytes.hex())])
            g = M.GOLDEN_LCR.get(n)
            if (g and sh["seq_profile_idc"] == g["profile"] and sh["seq_max_level_idx"] ==
                    g["level"] and view_types == [4] * n and view_ids == list(range(n))):
                gb = M.unhex(g["hex"])
                rep.add("lcr-golden", got == gb, "LCR equals the golden N=%d OBU" % n,
                        [] if got == gb else ["got %s golden %s" % (got.hex(), gb.hex())])
            else:
                rep.add("lcr-golden", True, "golden comparison (N=2: profile 1 level 3.0; N=3: "
                        "profile 2 level 3.1; explicit ids 0..N-1)", "parameters differ",
                        skip=True)
        else:
            rep.add("lcr-fields", False, "LCR fields equal the encoder's",
                    "no decodable %s" % ("LCR" if not lcr else "SH"))
        # activation of the LCR by the SH, closure under the dependency map
        det = []
        if not (lcr and sh):
            det.append("needs a decodable LCR and SH")
        elif lcr["kind"] == "local":
            if sh["seq_lcr_id"] == 0:
                det.append("seq_lcr_id 0: the LCR is never activated")
            elif sh["seq_lcr_id"] != lcr["lcr_local_id"]:
                det.append("seq_lcr_id %d != lcr_local_id %d" % (sh["seq_lcr_id"],
                                                                 lcr["lcr_local_id"]))
            x = lcr["xlayer_info"]
            if not x["lcr_embedded_layer_info_present_flag"]:
                det.append("no embedded layer info (mlayer map unknown)")
            else:
                mmap = x["lcr_mlayer_map"]
                dm = sh["mlayer_dependency_map"]
                for cur in range(sh["max_mlayer_id"] + 1):
                    if not mmap & (1 << cur):
                        det.append("mlayer %d (<= max_mlayer_id) missing from lcr_mlayer_map"
                                   % cur)
                    for ref in range(cur):
                        if dm[cur][ref] and mmap & (1 << cur) and not mmap & (1 << ref):
                            det.append("mlayer %d depends on %d, absent from the LCR"
                                       % (cur, ref))
                for L in x["mlayers"]:
                    i = L["mlayer"]
                    if 0 < i <= sh["max_mlayer_id"]:
                        want_dep = sum(dm[i][j] << j for j in range(i))
                        if L.get("lcr_dependent_layer_map") != want_dep:
                            det.append("m%d lcr_dependent_layer_map 0x%x != SH map 0x%x" % (
                                i, L.get("lcr_dependent_layer_map"), want_dep))
            if lcr["lcr_profile_tier_level_info_present_flag"]:
                p = lcr["seq_ptl"]
                if p["lcr_seq_profile_idc"] != sh["seq_profile_idc"]:
                    det.append("LCR profile %d != SH profile %d" % (p["lcr_seq_profile_idc"],
                                                                    sh["seq_profile_idc"]))
                if p["lcr_max_level_idx"] != sh["seq_max_level_idx"]:
                    det.append("LCR level %d != SH level %d" % (p["lcr_max_level_idx"],
                                                                sh["seq_max_level_idx"]))
                if p["lcr_max_mlayer_count"] < sh["seq_max_mlayer_cnt"]:
                    det.append("lcr_max_mlayer_count %d < seq_max_mlayer_cnt %d" % (
                        p["lcr_max_mlayer_count"], sh["seq_max_mlayer_cnt"]))
        else:
            det.append("global LCR: activation checks need a local LCR")
        rep.add("lcr-activation", not det, "seq_lcr_id activates the LCR; LCR closed under the "
                "SH dependency map; LCR PTL == SH", det)
    else:
        det = ["%d LCR OBUs in a single-view stream" % len(lcr_obus)] if lcr_obus else []
        rep.add("lcr-syntax", not det, "no LCR in a single-view (N=1) stream", det)

    # SH syntax: the whole OBU, as read_sequence_header_obu() reads it
    det = []
    if not sh_obus:
        det.append("no SH")
    for o, d, err in sh_variants:
        tag = "" if len(sh_variants) == 1 else "SH variant at byte %d: " % o.offset
        if err:
            det.append(tag + "decode error: " + err)
            continue
        if not d["trailing_ok"]:
            det.append(tag + "invalid trailing bits after bit %d (the decoder rejects the SH)"
                       % d["parsed_bits"])
        elif d["extra_bytes"] and d["extra_nonzero"]:
            det.append(tag + "%d bytes after the trailing bits, not all zero (the decoder "
                       "rejects the SH)" % d["extra_bytes"])
        elif d["extra_bytes"]:
            det.append(tag + "%d zero padding byte(s) after the trailing bits (accepted by the "
                       "decoder, but the SVT writer never pads)" % d["extra_bytes"])
        if d["seq_extension_present_flag"]:
            det.append(tag + "seq_extension_present_flag 1 with %d extension bits (the SVT "
                       "writer asserts 0)" % d.get("extension_bits", 0))
    rep.add("sh-syntax", not det, "SH decodes completely with the decoder's syntax (every "
            "field, valid trailing bits, nothing after them, no extension)", det)

    # SH values
    det = []
    if not sh:
        det.append("no decodable SH" + (": " + sh_err if sh_err else ""))
    else:
        prof = a.expect_profile if a.expect_profile is not None else expected_profile(n)
        exp = [("single_picture_header_flag", 0), ("still_picture", 0),
               ("seq_profile_idc", prof), ("seq_tier", 0),
               ("seq_lcr_id", 1 if n > 1 else 0), ("max_tlayer_id", 0),
               ("max_mlayer_id", n - 1), ("seq_max_mlayer_cnt", n),
               ("mlayer_dependency_present_flag", 0), ("ref_frames", 16 if n > 1 else 8),
               ("monotonic_output_order_flag", 0), ("chroma_format_idc", 0),
               ("enable_explicit_ref_frame_map", 1)]
        for k, v in exp:
            if sh[k] != v:
                det.append("%s=%s (expected %s)" % (k, sh[k], v))
        if sh["bit_depth"] not in (8, 10):
            det.append("bit_depth %d" % sh["bit_depth"])
        if a.size:
            w, h = a.size
            if (sh["max_frame_width"], sh["max_frame_height"]) != (w, h):
                det.append("max frame size %dx%d (expected --size %dx%d)" % (
                    sh["max_frame_width"], sh["max_frame_height"], w, h))
            if sh["conf_win_enabled_flag"]:
                det.append("conformance window %s (SVT writes none)" % sh["conf_win"])
        det += display_delay_mismatches(sh, n, a.hl, a.pred_struct, rep)
        sr = sh["enable_short_refresh_frame_flags"]
        if a.pred_struct == "ra" and not sr:
            det.append("enable_short_refresh_frame_flags=0 (as with one view, random access "
                       "with key-frame refresh signals 1)")
        if a.pred_struct in ("ld", "ai") and sr:
            det.append("enable_short_refresh_frame_flags=1 (SVT signals it for RA only)")
    rep.add("sh-fields", not det, "SH fields equal the encoder's (profile, tier, seq_lcr_id, "
            "max_tlayer_id, max_mlayer_id, seq_max_mlayer_cnt, dependency flag, ref_frames, "
            "explicit ref map, display delay%s%s)" % (
                ", short refresh flags" if a.pred_struct else "",
                ", frame size" if a.size else ""), det)

    # every other SH field against the SH of an N=1 encode with the same settings
    if a.ref_stream:
        rsh, rerr = None, None
        r_obus = [o for o in M.read_stream(a.ref_stream)[1] if o.type == M.OBU_SEQUENCE_HEADER]
        if not r_obus:
            rerr = "no SH in %s" % a.ref_stream
        else:
            try:
                rsh = M.parse_sequence_header(r_obus[0].payload)
                if rsh["max_mlayer_id"]:
                    rerr = "%s has max_mlayer_id %d: --ref-stream must be an N=1 encode" % (
                        a.ref_stream, rsh["max_mlayer_id"])
            except M.BitstreamError as e:
                rerr = "%s: SH decode error: %s" % (a.ref_stream, e)
        prof = a.expect_profile if a.expect_profile is not None else expected_profile(n)
        det = [rerr] if rerr else (["no decodable SH"] if not sh else
                                   sh_vs_n1(sh, rsh, n, prof))
        rep.add("sh-vs-n1", not det, "every SH field equals the N=1 SH of %s, except the "
                "multi-view fields, which follow from it" % os.path.basename(a.ref_stream),
                det)
    else:
        rep.add("sh-vs-n1", True, "SH fields vs an N=1 encode", "--ref-stream not given",
                skip=True)

    # profile
    det = []
    if sh:
        det += M.profile_interop_errors(sh)  # annexA.c, run by the decoder's SH reader
        dist = sorted(set(o.mlayer for o in obus if o.is_vcl))
        if len(dist) > 1 and len(dist) > sh["seq_max_mlayer_cnt"]:
            det.append("%d distinct mlayers > seq_max_mlayer_cnt %d" % (
                len(dist), sh["seq_max_mlayer_cnt"]))
    else:
        det.append("no decodable SH")
    rep.add("profile", not det, "profile interop (annexA.c): mlayer count allowed by the "
            "profile (IP0 1, IP1 2, IP2 3, 31: 8), chroma format, 8/10-bit; distinct mlayers "
            "<= seq_max_mlayer_cnt", det)

    # level
    if sh and (a.expect_level is not None or a.fps):
        det = []
        lv = sh["seq_max_level_idx"]
        if a.expect_level is not None:
            if lv != a.expect_level:
                det.append("level %s, expected %s" % (M.level_name(lv),
                                                      M.level_name(a.expect_level)))
        # N=1: set_bitstream_level_tier(); N>1: the multi-view level selection
        rule = "the multi-view level selection" if n > 1 else "set_bitstream_level_tier()"
        if a.fps:
            sel = M.expected_level(sh["max_frame_width"], sh["max_frame_height"], a.fps, n,
                                   sh["ref_frames"])
            if lv != sel:
                det.append("level %s, %s gives %s for %dx%d@%g N=%d" % (
                    M.level_name(lv), rule, M.level_name(sel), sh["max_frame_width"],
                    sh["max_frame_height"], a.fps, n))
        rep.add("level", not det, "seq_max_level_idx %s%s%s" % (
            M.level_name(lv), (" == --expect-level %s" % M.level_name(a.expect_level))
            if a.expect_level is not None else "",
            (" == %s at %g fps" % (rule, a.fps)) if a.fps else ""), det)
    else:
        rep.add("level", True, "level check (--expect-level / --fps)",
                "not requested" if sh else "no SH", skip=True)

    # DPB size (level.c av2_get_max_level_ref_frames, checked per frame by the decoder)
    if sh and sh["seq_max_level_idx"] < M.SEQ_LEVELS:
        w, h = sh["max_frame_width"], sh["max_frame_height"]
        lv, rf = sh["seq_max_level_idx"], sh["ref_frames"]
        lim0 = M.level_max_ref_frames(lv, w, h, rf, intrabc_reserve=False)
        lim1 = M.level_max_ref_frames(lv, w, h, rf, intrabc_reserve=True)
        what = "ref_frames %d, level %s, %dx%d: limit %d, %d with the global-IntraBC -1" % (
            rf, M.level_name(lv), w, h, lim0, lim1)
        if sh["max_mlayer_id"] > 0:
            # N>1: the decoder applies the -1 to any frame with global IntraBC and filters
            # (CLKs included); the level selection reserves it for every multi-view stream
            rep.add("dpb-size", rf <= lim1, what + " (reserved for every multi-view stream)")
        elif rf <= lim1 or rf > lim0:
            rep.add("dpb-size", rf <= lim1, what)
        elif sh["force_screen_content_tools"] == 0:
            rep.add("dpb-size", True, what + " (screen-content tools off in the SH: no IntraBC, "
                    "so no -1)")
        else:
            # N=1: the -1 applies only to non-CLK frames (OLK / intra-only) that use global
            # IntraBC with filters on, which frame headers would show
            rep.add("dpb-size", True, what, "at the limit and screen-content tools allowed: "
                    "legal only if no non-CLK intra frame uses global IntraBC with filters; "
                    "undecidable without frame headers (the decoder checks it per frame: a "
                    "complete decode proves it)", skip=True)
    else:
        rep.add("dpb-size", True, "DPB size vs level", "no SH" if not sh else
                "level 31: decoder skips the check", skip=True)

    if a.tus is not None:
        rep.add("tus", len(tus) == a.tus, "TU count %d == --tus %d" % (len(tus), a.tus))
    else:
        rep.add("tus", True, "TU count %d" % len(tus), "--tus not given", skip=True)
    return rep.summary(os.path.basename(a.stream))


# ----------------------------------------------------------------------------
def golden_selftest():
    rep = Report()
    det = []
    for label, hx, typ, tl, ml in M.GOLDEN_HEADERS:
        b = M.unhex(hx)
        h = M.parse_obu_header(b)
        got = (h["type"], h["tlayer"], h["mlayer"], h["xlayer"], h["ext"], h["hdr_len"])
        want = (typ, tl, ml, 0, 1 if ml else 0, 2 if ml else 1)
        wb = M.write_obu_header(typ, tl, ml)
        print("  header %-7s %-6s -> type %2d (%s) tlayer %d mlayer %d xlayer %d ext %d; "
              "writer -> %s" % (label, hx, h["type"], M.obu_name(h["type"]), h["tlayer"],
                                h["mlayer"], h["xlayer"], h["ext"], wb.hex(" ").upper()))
        if got != want:
            det.append("%s %s parsed as %s, expected %s" % (label, hx, got, want))
        if wb != b:
            det.append("%s writer gives %s, golden %s" % (label, wb.hex(), b.hex()))
    td = M.unhex(M.GOLDEN_TD)
    obus, err = M.parse_obus(td)
    if err or len(obus) != 1 or obus[0].type != M.OBU_TEMPORAL_DELIMITER or \
            obus[0].xlayer != 31 or obus[0].obu_size != 1:
        det.append("TD 01 08 parsed as %s %s" % (obus, err))
    if M.leb128_encode(1) + M.write_obu_header(M.OBU_TEMPORAL_DELIMITER, 0, 0) != td:
        det.append("TD writer mismatch")
    print("  TD %s -> %s" % (M.GOLDEN_TD, obus))
    rep.add("golden-headers", not det, "golden OBU header bytes (SH 04, LCR 40, CLK m0 10, "
            "TG m0 1C, TG m1 9C 20, TIP m1 B8 20, TG m3 9C 60, TD 01 08) parse and re-encode",
            det)

    for n, g in sorted(M.GOLDEN_LCR.items()):
        gb = M.unhex(g["hex"])
        det = []
        obus, err = M.parse_obus(gb)
        if err or len(obus) != 1:
            det.append("framing: %s %s" % (obus, err))
        o = obus[0]
        if (o.type, o.ext, o.tlayer, o.mlayer, o.xlayer) != (M.OBU_LAYER_CONFIGURATION_RECORD,
                                                             0, 0, 0, 0):
            det.append("header %r" % o)
        try:
            d = M.parse_lcr(o.payload, o.xlayer)
        except M.BitstreamError as e:
            d = None
            det.append("decode error %s" % e)
        if d:
            print("  golden N=%d: %s" % (n, lcr_summary(d)))
            vt, vi = M.default_view_types(n)
            det += lcr_mismatches(d, n, g["profile"], g["level"], vt, vi, 6)
            ptl = d.get("seq_ptl", {})
            want = dict(lcr_seq_profile_idc=g["profile"], lcr_max_level_idx=g["level"],
                        lcr_max_mlayer_count=n)
            for k, v in want.items():
                if ptl.get(k) != v:
                    det.append("%s=%s expected %s" % (k, ptl.get(k), v))
        wb = M.write_local_lcr(n, g["profile"], g["level"])
        if wb != gb:
            det.append("the LCR writer gives %s" % wb.hex())
        rep.add("golden-lcr-N%d" % n, not det, "golden LCR N=%d (profile %d, level %s, purpose "
                "6, explicit ids 0..%d) decodes to the encoder's values and equals the writer "
                "output" % (n, g["profile"], M.level_name(g["level"]), n - 1), det)

    # negative tests: the checks must catch corrupted LCRs
    det = []
    g = M.GOLDEN_LCR[2]
    gb = bytearray(M.unhex(g["hex"]))
    cases = []
    c = bytearray(gb)
    c[16] ^= 0x10  # view 1 lcr_view_id 1 -> 0 (bits 4..7 of byte 16 are its low nibble)
    cases.append(("view id 1 -> 0", bytes(c)))
    c = bytearray(gb)
    c[15] ^= 0x10  # view 1 lcr_view_type 4 -> 5 (reserved): no view id, misaligned rest
    cases.append(("view type 4 -> 5", bytes(c)))
    c = bytearray(gb)
    c[-1] = 0x00  # trailing bits removed
    cases.append(("trailing bits zeroed", bytes(c)))
    c = bytearray(gb)
    c[0] -= 4
    c = c[:-4]  # truncated payload
    cases.append(("truncated", bytes(c)))
    c = bytearray(gb)
    c[4] ^= 0x40  # lcr_max_level_idx 2 -> 3
    cases.append(("level idx 2 -> 3", bytes(c)))
    c = bytearray(gb)
    c[8] = 0x07  # lcr_mlayer_map 0x3 -> 0x7 (third layer read from the following bytes)
    cases.append(("mlayer map 3 -> 7", bytes(c)))
    vt, vi = M.default_view_types(2)
    for name, b in cases:
        obus, err = M.parse_obus(b)
        rejected = bool(err)
        why = err[:]
        if obus:
            try:
                d = M.parse_lcr(obus[0].payload, obus[0].xlayer)
                mm = lcr_mismatches(d, 2, g["profile"], g["level"], vt, vi, 6)
                if mm:
                    rejected, why = True, mm
            except M.BitstreamError as e:
                rejected, why = True, [str(e)]
        print("  negative test %-22s -> %s (%s)" % (name, "rejected" if rejected else
                                                     "ACCEPTED", "; ".join(why)[:110]))
        if not rejected:
            det.append("%s accepted" % name)
    rep.add("negative", not det, "corrupted golden LCRs are rejected", det)

    # The level selection against worked results (test/MultiviewTest.cc has them too): the
    # header rate (N=3), the DPB size with the global-IntraBC reserve (640x500, 1080p), the
    # tile area times the header rate (4K above 33 fps, 1440p120) and the tile width (8K)
    det = []
    for (w, h, fps, n, want) in (
            (464, 264, 60, 2, "3.0"), (448, 264, 60, 3, "4.0"), (432, 264, 60, 4, "4.0"),
            (640, 360, 60, 2, "3.1"), (1280, 720, 30, 2, "4.0"), (1920, 1080, 60, 2, "5.0"),
            (640, 500, 30, 2, "3.1"), (3840, 2160, 30, 2, "6.0"), (3840, 2160, 60, 2, "7.0"),
            (2560, 1440, 120, 2, "7.0"), (7680, 4320, 30, 2, "8.0"), (1904, 1080, 30, 2, "5.0"),
            (480, 264, 50, 2, "3.0")):
        got = M.level_name(M.select_level(w, h, fps, n))
        print("  level %dx%d@%g N=%d -> %s (expected %s)" % (w, h, fps, n, got, want))
        if got != want:
            det.append("%dx%d@%g N=%d -> %s, expected %s" % (w, h, fps, n, got, want))
    rep.add("level-table", not det, "the level selection gives the level of every worked "
            "example", det)
    return rep.summary("golden-selftest")


def parse_size(s):
    try:
        w, h = (int(x) for x in s.lower().split("x"))
        if w > 0 and h > 0:
            return w, h
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("expected WxH, e.g. 464x264")


def parse_level(s):
    try:
        return M.level_index(s)
    except ValueError as e:
        raise argparse.ArgumentTypeError(str(e))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--stream", help="Section-5 .obu stream")
    g.add_argument("--golden-selftest", action="store_true")
    ap.add_argument("--views", type=int, help="number of views N")
    ap.add_argument("--tus", type=int, help="expected number of temporal units")
    ap.add_argument("--expect-profile", type=int)
    ap.add_argument("--expect-level", type=parse_level, help="e.g. 3.0, 5.0 (3 = 3.0)")
    ap.add_argument("--fps", type=float, help="frame rate: check the SH level (N=1: "
                    "set_bitstream_level_tier(), N>1: the multi-view level selection)")
    ap.add_argument("--size", type=parse_size, help="WxH: the SH max frame size must equal it")
    ap.add_argument("--hl", type=int, help="hierarchical levels of the encode (capped value "
                    "for N>=3): seq_max_initial_display_delay_minus_1 must be N*(hl+1)-1 "
                    "(N=1: min(hl+1, 10)-1)")
    ap.add_argument("--pred-struct", choices=("ra", "ld", "ai"), help="prediction structure "
                    "of the encode: ra requires the display model and short refresh flags, "
                    "ld/ai require neither")
    ap.add_argument("--ref-stream", help="SH of an N=1 encode with identical settings (capped "
                    "hl for N>=3): every SH field must match it, the multi-view fields as "
                    "they follow from it")
    ap.add_argument("--view-types", help="expected lcr_view_type per view (numbers or "
                    "unspecified/center/left/right/explicit); default explicit")
    ap.add_argument("--view-ids", help="expected lcr_view_id per view; default 0..N-1")
    ap.add_argument("--list", type=int, default=2, help="print the first K TUs (default 2)")
    a = ap.parse_args(argv)
    if a.golden_selftest:
        return golden_selftest()
    if not a.views or a.views < 1 or a.views > 8:
        ap.error("--views N (1..8) is required")
    if a.hl is not None and not 0 <= a.hl <= 5:
        ap.error("--hl must be 0..5")
    return check_stream(a)


if __name__ == "__main__":
    sys.exit(main())
