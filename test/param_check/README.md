# Parameter bound checks

`param_check.py` runs the encoder once per case in `param_table.py` and checks the
outcome. It is the executable form of the parameter contract in
[Docs/Parameters.md](../../Docs/Parameters.md): every user-facing option is tested
at its default, its limits, and just outside its limits.

Each case expects one of three outcomes:

| Expect    | Pass condition |
|-----------|----------------|
| `conform` | The encode succeeds and the reference decoder reproduces the encoder reconstruction (`--recon`) bit-exactly. |
| `reject`  | The encoder refuses the configuration with an error. A crash does not count as a rejection. |
| `encode`  | The encode succeeds. Decoding is not checked. |

A case can also require a warning, for example when a preset above the supported
range is mapped down to the fastest supported preset.

By default the script only checks the parameters. It passes `--check-config` to
the encoder, which validates the configuration and exits without encoding: `reject`
cases must be refused, and every other case must be accepted with its expected
warnings. This takes a few seconds and needs no decoder. The `quick` and `full`
modes encode every case and decode the output, which takes minutes to hours.

The script needs only the Python 3 standard library. It writes its own synthetic
clips (4:2:0, 4:2:2 and 4:4:4, 8-bit and 10-bit), which have texture, global
motion, and a moving object, so no test vectors are needed. The multi-view cases
read all the views from one clip (`--multiview-interleaved-input 1`) and write the
reconstruction of all the views to one file (`--multiview-recon-interleaved 1`),
in the order in which libavm outputs them. dav2d does not decode multi-view
streams.

## Quick start

```bash
# 1. Build the encoder
cmake -B Build -DCMAKE_BUILD_TYPE=Release && cmake --build Build -j

# 2. Check every case at every supported preset without encoding (a few seconds)
test/param_check/param_check.py
```

To also check conformance, build the decoders and encode:

```bash
# libavm reference decoder + dav2d, about 5 minutes
test/param_check/build_decoders.sh /tmp/svtav2-decoders

# preset 5 (the default) only, a few minutes on a laptop with every core busy
test/param_check/param_check.py --mode quick \
    --avmdec /tmp/svtav2-decoders/avmdec --dav2d /tmp/svtav2-decoders/dav2d
```

The script exits with a non-zero status if any case fails. Results go to
`param_check_out/`:

- `report.md`: failures, advisory decoder mismatches, and every run with its timing
- `results.json`: the same data in machine-readable form
- `work/<case>_p<preset>/log.txt`: the full command lines and output of each failed case

## Y4M pipe regression test

Run `python3 test/param_check/y4m_pipe.py Bin/Release/svtav2` to check the
encoder's exit status and reconstructed frame count for complete and truncated
8-bit and 10-bit Y4M streams. This test runs real encodes without a decoder.

## Options

| Option | Description |
|--------|-------------|
| `--mode check` | Validate the parameters of every case at every supported preset without encoding (default). About 2 seconds. |
| `--mode quick` | Encode and decode every case at preset 5, the default. A few minutes. |
| `--mode full` | Encode and decode every case at every supported preset (MRVS, MRS, MR, M0-M5). Several hours: MRVS, MRS, MR and M0 are slow. |
| `--presets -1,0,3` | Sweep an explicit list of presets. |
| `--filter REGEX` | Run only the cases whose id matches, for example `--filter 'qindex\|qm'`. |
| `--list` | Print the cases and their command lines without running them. |
| `--strict` | Make every decoder gate the result. By default only libavm, the reference decoder, gates it, and dav2d mismatches are reported as advisory. |
| `--no-decode` | Skip decoding; `conform` cases become `encode`. |
| `--encoder PATH` | Encoder binary. Default: `Bin/Release/svtav2`. |
| `--avmdec PATH`, `--dav2d PATH` | Decoder binaries. The `AVMDEC` and `DAV2D` environment variables also work. |
| `--table FILE` | Use another case table with the same layout, for experiments. |
| `-j N` | Parallel runs. Default: the CPU count in check mode, half of it in quick mode, a quarter in full mode. MR and M0 use more than 1 GB of memory per encode, so too many parallel MR encodes can exhaust memory and show up as crashes. |
| `--frames N`, `--width W`, `--height H` | Size of the synthetic clip. Default: 10 frames of 176x144. |
| `--timeout S` | Per-process timeout. Default: 30 seconds in check mode, 900 otherwise. |
| `--keep` | Keep the work directories of passing cases. |

## Adding or changing a parameter

Edit `param_table.py` in the same change that adds or changes the option.

```python
ok("--tf-strength", [0, 4])        # each value must encode and decode bit-exactly
bad("--tf-strength", [5])          # each value must be rejected
ok("--max-qp", [100, 255], VBR)    # with prerequisite arguments
case("passes=2_vbr", ["--passes", "2"] + VBR, "conform")   # hand-written case
```

When a feature that is listed as not supported yet in `svt_av2_verify_settings()`
gets fixed, move its cases from `bad(...)` to `ok(...)` and remove its entry from
the "not supported yet" block in `Source/Lib/Globals/enc_settings.c`.

## Decoders

`build_decoders.sh` pins both decoders:

- **libavm** `v1.0.0`, the AV2 reference decoder (the first AV2 release). It decides conformance.
- **dav2d** `d0c7beaf`, from the `demo_branch_gitlab` branch of
  `code.videolan.org/salomethirot-arm/dav2d`. It includes the per-frame
  `explicit_ref_frame_map` fix. Its mismatches are reported but do not fail a run
  unless `--strict` is given.

Film grain synthesis is turned off in both decoders, because the encoder
reconstruction does not include grain.
