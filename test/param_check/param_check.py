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
"""SVT-AV2 parameter bound checks.

Every case in param_table.py is one encoder invocation with an expected outcome:

  reject   the encoder must refuse the configuration (non-zero exit, no crash)
  conform  the encode must succeed and every available reference decoder must
           reproduce the encoder's reconstruction bit-exactly
  encode   the encode must succeed (no decoder check, e.g. first pass of 2-pass)

Cases can also require a warning to be printed (expected clamps).

The default mode, check, runs the encoder with --check-config: the parameters
are validated and the encoder exits without encoding, so reject cases must be
refused and every other case must be accepted. It takes seconds. The quick and
full modes encode every case and decode the output with the reference decoders.

Only the Python 3 standard library is used. See README.md for usage.
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field

import importlib.util

import param_table

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


# ---------------------------------------------------------------------------
# Synthetic input
# ---------------------------------------------------------------------------


CHROMA_SIZE = {"420": lambda w, h: ((w + 1) // 2, (h + 1) // 2),
               "422": lambda w, h: ((w + 1) // 2, h),
               "444": lambda w, h: (w, h)}


def write_y4m(path, width, height, frames, bit_depth, fps=30, flat=False, chroma="420"):
    """Write a deterministic clip with texture, global motion and a moving
    object so that intra, inter, and in-loop filter tools all get exercised.
    A flat clip is enough when only the parameters are checked."""
    max_val = (1 << bit_depth) - 1
    shift = bit_depth - 8
    seed = 0x1234567

    def noise():
        nonlocal seed
        seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
        return (seed >> 16) & 7

    if bit_depth == 8:
        tag = "C420jpeg" if chroma == "420" else "C" + chroma
    else:
        tag = "C%sp%d XYSCSS=%sP%d" % (chroma, bit_depth, chroma, bit_depth)
    cw, ch = CHROMA_SIZE[chroma](width, height)
    with open(path, "wb") as f:
        f.write(("YUV4MPEG2 W%d H%d F%d:1 Ip A1:1 %s\n" % (width, height, fps, tag)).encode())
        if flat:
            frame = (128 << shift).to_bytes(1 if bit_depth == 8 else 2, "little") * (width * height + 2 * cw * ch)
            f.write((b"FRAME\n" + frame) * frames)
            return
        for n in range(frames):
            f.write(b"FRAME\n")
            ox, oy = 2 * n, n  # global pan
            bx, by = (5 * n) % max(width - 24, 1), (3 * n) % max(height - 24, 1)  # moving box
            luma = []
            for y in range(height):
                row = []
                for x in range(width):
                    if bx <= x < bx + 24 and by <= y < by + 24:
                        v = 220 if ((x - bx) // 4 + (y - by) // 4) & 1 else 40
                    else:
                        xx, yy = x + ox, y + oy
                        v = ((xx * 3 + yy * 2) & 0xFF) // 2 + (64 if ((xx >> 3) ^ (yy >> 3)) & 1 else 0)
                    v = min(255, v + noise())
                    row.append(min(max_val, v << shift))
                luma.append(row)
            chroma_u = [[min(max_val, (128 + ((x + n) & 31) - 16) << shift) for x in range(cw)] for _ in range(ch)]
            chroma_v = [[min(max_val, (128 + ((y + n) & 31) - 16) << shift) for _ in range(cw)] for y in range(ch)]
            for plane in (luma, chroma_u, chroma_v):
                if bit_depth == 8:
                    f.write(bytes(v for row in plane for v in row))
                else:
                    f.write(b"".join(v.to_bytes(2, "little") for row in plane for v in row))


def y4m_to_yuv(src, dst):
    """Strip the Y4M stream and frame headers to get a raw planar file."""
    with open(src, "rb") as f:
        data = f.read()
    header, _, body = data.partition(b"\n")
    fields = dict((t[:1], t[1:]) for t in header.split()[1:])
    width, height = int(fields[b"W"]), int(fields[b"H"])
    tag = fields.get(b"C", b"420").decode()
    sample = 2 if "p10" in tag else 1
    cw, ch = CHROMA_SIZE[tag[:3] if tag[:3] in CHROMA_SIZE else "420"](width, height)
    frame_size = (width * height + 2 * cw * ch) * sample
    with open(dst, "wb") as f:
        pos = 0
        while pos < len(body):
            pos = body.index(b"\n", pos) + 1  # skip "FRAME\n"
            f.write(body[pos:pos + frame_size])
            pos += frame_size
    return width, height, 8 * sample if sample == 1 else 10


# ---------------------------------------------------------------------------
# Case execution
# ---------------------------------------------------------------------------


@dataclass
class Result:
    case: param_table.Case
    preset: int
    outcome: str  # rejected | accepted | crash | timeout | encoded | conform | mismatch | decode_error | no_output
    passed: bool
    seconds: float
    detail: str = ""
    log: str = ""
    decoders: dict = field(default_factory=dict)


def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, timeout, cwd):
    try:
        p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        return p.returncode, p.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired as e:
        return None, (e.stdout or b"").decode(errors="replace")


def decode(decoder, path, bitstream, out, timeout, cwd):
    if decoder == "avmdec":
        cmd = [path, "--rawvideo", "--skip-film-grain", "-o", out, bitstream]
    else:  # dav2d
        cmd = [path, "-q", "--filmgrain", "0", "-i", bitstream, "-o", out]
    return run(cmd, timeout, cwd)


def execute(case, preset, opts, inputs):
    tag = "%s_p%s" % (case.ident, "mr" if preset == -1 else preset)
    work = os.path.join(opts.out_dir, "work", tag)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)

    clip, raw_args = inputs[case.input]
    subst = {"work": work}
    for name, content in case.files.items():
        fpath = os.path.join(work, name)
        with open(fpath, "w") as f:
            f.write(content)
        subst[name.replace(".", "_")] = fpath

    args = [a.format(**subst) for a in case.args]
    if case.preset_arg and preset is not None:
        args = ["--preset", str(preset)] + args
    frames = case.frames or opts.frames
    bitstream = os.path.join(work, "out.ivf")
    recon = os.path.join(work, "recon.yuv")
    cmd = [opts.encoder, "-i", clip, "-b", bitstream, "-n", str(frames), "--progress", "0"]
    cmd += [a for i, a in enumerate(raw_args) if raw_args[i - i % 2] not in args]
    if opts.check:
        cmd += ["--check-config"]
    elif case.expect == "conform":
        cmd += ["-o", recon]
    cmd += args

    start = time.time()
    rc, log = run(cmd, opts.timeout, work)
    res = Result(case, preset, "", False, 0.0, log=" ".join(cmd) + "\n" + log)

    if rc is None:
        res.outcome = "timeout"
    elif rc < 0 or rc > 128:
        res.outcome = "crash"
        res.detail = "exit %d" % rc
    elif rc != 0:
        res.outcome = "rejected"
        errs = [l.strip() for l in log.splitlines() if "rror" in l]
        res.detail = errs[0] if errs else "exit %d" % rc
    elif opts.check:
        res.outcome = "accepted"
    elif not os.path.exists(bitstream) or os.path.getsize(bitstream) == 0:
        res.outcome = "no_output"
    elif case.expect != "conform":
        res.outcome = "encoded"
    else:
        res.outcome = "conform"
        ref = md5(recon) if os.path.exists(recon) else None
        for name, path in opts.decoders.items():
            out = os.path.join(work, "dec_%s.yuv" % name)
            drc, dlog = decode(name, path, bitstream, out, opts.timeout, work)
            res.log += "\n[%s] exit %s\n%s" % (name, drc, dlog)
            if drc != 0 or not os.path.exists(out):
                res.decoders[name] = "decode_error"
            elif md5(out) != ref:
                res.decoders[name] = "mismatch"
            else:
                res.decoders[name] = "ok"
        for name, status in res.decoders.items():
            if status != "ok" and name in opts.gate and res.outcome == "conform":
                res.outcome = status
        res.detail = ", ".join("%s=%s" % kv for kv in res.decoders.items() if kv[1] != "ok")
    res.seconds = time.time() - start

    if opts.check:
        expected = ("rejected",) if case.expect == "reject" else ("accepted",)
    else:
        expected = {"reject": ("rejected",), "conform": ("conform",), "encode": ("encoded",)}[case.expect]
    res.passed = res.outcome in expected
    if res.passed and case.warn and not re.search(case.warn, log, re.IGNORECASE):
        res.passed = False
        res.detail = "missing expected warning /%s/" % case.warn
    if res.passed and not opts.keep:
        shutil.rmtree(work, ignore_errors=True)
    return res


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------


def find_tool(explicit, env, names):
    for cand in [explicit, os.environ.get(env)] + [shutil.which(n) for n in names]:
        if cand and os.path.isfile(cand) and os.access(cand, os.X_OK):
            return os.path.abspath(cand)
    return None


def parse_presets(text):
    return [int(p) for p in text.split(",")] if text else None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--encoder", default=os.path.join(REPO_ROOT, "Bin", "Release", "svtav2"))
    ap.add_argument("--avmdec", help="libavm reference decoder (env AVMDEC)")
    ap.add_argument("--dav2d", help="dav2d decoder (env DAV2D)")
    ap.add_argument("--no-decode", action="store_true", help="skip decoder checks (conform cases become encode)")
    ap.add_argument("--strict", action="store_true",
                    help="every decoder gates the result; by default only avmdec (the reference) does and other "
                         "decoder mismatches are reported as advisory")
    ap.add_argument("--mode", choices=["check", "quick", "full"], default="check",
                    help="check: validate the parameters of every case at every supported preset without "
                         "encoding (seconds); quick: encode and decode at preset M5, the default (minutes); full: encode and "
                         "decode at every supported preset (hours)")
    ap.add_argument("--presets", help="comma-separated preset list, overrides --mode")
    ap.add_argument("--table", help="alternative case table (Python file with the same layout as param_table.py)")
    ap.add_argument("--filter", help="regex on case id")
    ap.add_argument("--list", action="store_true", help="list cases and exit")
    ap.add_argument("--frames", type=int, default=10)
    ap.add_argument("--width", type=int, default=176)
    ap.add_argument("--height", type=int, default=144)
    ap.add_argument("-j", "--jobs", type=int,
                    help="parallel runs (default: every CPU in check mode, half the CPUs in quick mode, a quarter "
                         "in full mode since MR and M0 use more than 1 GB each)")
    ap.add_argument("--timeout", type=int, help="per-process timeout in seconds (default: 30 in check mode, 900)")
    ap.add_argument("--out-dir", default=os.path.join(os.getcwd(), "param_check_out"))
    ap.add_argument("--keep", action="store_true", help="keep work dirs of passing cases")
    opts = ap.parse_args()

    global param_table
    if opts.table:
        spec = importlib.util.spec_from_file_location("custom_table", opts.table)
        param_table = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(param_table)
    cases = param_table.cases()
    if opts.filter:
        cases = [c for c in cases if re.search(opts.filter, c.ident)]
    presets = parse_presets(opts.presets) or param_table.PRESETS[opts.mode]
    opts.check = opts.mode == "check"
    if not opts.jobs:
        cpus = os.cpu_count() or 2
        opts.jobs = cpus if opts.check else max(1, cpus // (2 if presets == param_table.PRESETS["quick"] else 4))
    if not opts.timeout:
        opts.timeout = 30 if opts.check else 900

    jobs = []
    for c in cases:
        for p in (c.presets or presets) if c.preset_arg else [None]:
            jobs.append((c, p))
    if opts.list:
        for c, p in jobs:
            print("%-48s preset=%-4s expect=%-8s %s" % (c.ident, p, c.expect, " ".join(c.args)))
        print("%d runs" % len(jobs))
        return 0

    opts.encoder = os.path.abspath(opts.encoder)
    opts.out_dir = os.path.abspath(opts.out_dir)
    if not os.access(opts.encoder, os.X_OK):
        sys.exit("encoder not found: %s (build first or pass --encoder)" % opts.encoder)
    opts.decoders = {}
    if not opts.no_decode and not opts.check:
        for name, explicit, env in (("avmdec", opts.avmdec, "AVMDEC"), ("dav2d", opts.dav2d, "DAV2D")):
            path = find_tool(explicit, env, [name])
            if path:
                opts.decoders[name] = path
        if not opts.decoders:
            sys.exit("no reference decoder found; pass --avmdec/--dav2d (see build_decoders.sh) or --no-decode")
    opts.gate = set(opts.decoders) if opts.strict or "avmdec" not in opts.decoders else {"avmdec"}
    if opts.no_decode and not opts.check:
        for c, _ in jobs:
            if c.expect == "conform":
                c.expect = "encode"

    os.makedirs(opts.out_dir, exist_ok=True)
    inputs = {}
    sources = {"8bit": (opts.width, opts.height, 8), "10bit": (opts.width, opts.height, 10)}
    sources.update(param_table.EXTRA_INPUTS)
    for name, (w, h, d, *rest) in sources.items():
        chroma = rest[0] if rest else "420"
        path = os.path.join(opts.out_dir, "clip_%s_%dx%d_%dbit.y4m" % (name, w, h, d))
        write_y4m(path, w, h, max(opts.frames, param_table.MAX_FRAMES), d, flat=opts.check, chroma=chroma)
        inputs[name] = (path, [])
        # Raw planar variant: frame size, bit depth, color format and rate come from the command line, not a header
        raw = path[:-4] + ".yuv"
        y4m_to_yuv(path, raw)
        args = ["-w", str(w), "-h", str(h), "--input-depth", str(d)]
        if chroma != "420":
            args += ["--color-format", chroma]
        inputs[name + "_yuv"] = (raw, args)

    print("encoder : %s" % opts.encoder)
    for name, path in opts.decoders.items():
        print("decoder : %s (%s)" % (name, path))
    print("mode    : %s%s" % (opts.mode, " (parameters only, no encode)" if opts.check else ""))
    print("runs    : %d  (presets %s, %d jobs)\n" % (len(jobs), presets, opts.jobs))

    results = []
    start = time.time()
    with concurrent.futures.ThreadPoolExecutor(max_workers=opts.jobs) as pool:
        futures = [pool.submit(execute, c, p, opts, inputs) for c, p in jobs]
        for fut in concurrent.futures.as_completed(futures):
            r = fut.result()
            results.append(r)
            mark = "PASS" if r.passed else "FAIL"
            print("[%s] %-48s p=%-3s expect=%-8s got=%-12s %6.1fs %s" % (
                mark, r.case.ident, "MR" if r.preset == -1 else r.preset, r.case.expect, r.outcome,
                r.seconds, r.detail), flush=True)

    results.sort(key=lambda r: (r.case.ident, r.preset if r.preset is not None else 99))
    failed = [r for r in results if not r.passed]
    write_reports(opts, results, time.time() - start)
    print("\n%d/%d passed in %.0fs. Report: %s" % (len(results) - len(failed), len(results),
                                                 time.time() - start, os.path.join(opts.out_dir, "report.md")))
    return 1 if failed else 0


def write_reports(opts, results, elapsed):
    with open(os.path.join(opts.out_dir, "results.json"), "w") as f:
        json.dump([{
            "id": r.case.ident, "preset": r.preset, "args": r.case.args, "expect": r.case.expect,
            "outcome": r.outcome, "passed": r.passed, "seconds": round(r.seconds, 2),
            "detail": r.detail, "decoders": r.decoders,
        } for r in results], f, indent=1)
    with open(os.path.join(opts.out_dir, "report.md"), "w") as f:
        failed = [r for r in results if not r.passed]
        f.write("# SVT-AV2 parameter check report\n\n")
        f.write("- Encoder: `%s`\n" % opts.encoder)
        f.write("- Mode: %s\n" % opts.mode)
        for name, path in opts.decoders.items():
            f.write("- Decoder: %s `%s`\n" % (name, path))
        f.write("- Runs: %d, failed: %d, time: %.0fs\n\n" % (len(results), len(failed), elapsed))
        if failed:
            f.write("## Failures\n\n| Case | Preset | Expect | Got | Detail |\n|---|---|---|---|---|\n")
            for r in failed:
                f.write("| `%s` | %s | %s | %s | %s |\n" % (r.case.ident, r.preset, r.case.expect, r.outcome,
                                                          r.detail.replace("|", "/")))
            f.write("\n")
        advisory = [r for r in results if r.passed and r.detail]
        if advisory:
            f.write("## Advisory decoder mismatches\n\nThese runs conform with the reference decoder (libavm) but "
                    "not with every other decoder.\n\n| Case | Preset | Detail |\n|---|---|---|\n")
            for r in advisory:
                f.write("| `%s` | %s | %s |\n" % (r.case.ident, r.preset, r.detail))
            f.write("\n")
        f.write("## All runs\n\n| Case | Args | Preset | Expect | Got | Time (s) |\n|---|---|---|---|---|---|\n")
        for r in results:
            f.write("| `%s` | `%s` | %s | %s | %s | %.1f |\n" % (r.case.ident, " ".join(r.case.args), r.preset,
                                                             r.case.expect, r.outcome, r.seconds))
    for r in results:
        if not r.passed:
            work = os.path.join(opts.out_dir, "work", "%s_p%s" % (r.case.ident, "mr" if r.preset == -1 else r.preset))
            os.makedirs(work, exist_ok=True)
            with open(os.path.join(work, "log.txt"), "w") as f:
                f.write(r.log)


if __name__ == "__main__":
    sys.exit(main())
