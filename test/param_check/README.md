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

The script needs only the Python 3 standard library. It writes its own synthetic
clips, which have texture, global motion, and a moving object, so no test vectors
are needed.

## Quick start

```bash
# 1. Build the encoder
cmake -B Build -DCMAKE_BUILD_TYPE=Release && cmake --build Build -j

# 2. Build the decoders (libavm reference decoder + dav2d), about 5 minutes
test/param_check/build_decoders.sh /tmp/svtav2-decoders

# 3. Run the quick sweep (preset 3, a few minutes on a laptop)
test/param_check/param_check.py \
    --avmdec /tmp/svtav2-decoders/avmdec --dav2d /tmp/svtav2-decoders/dav2d
```

The script exits with a non-zero status if any case fails. Results go to
`param_check_out/`:

- `report.md`: failures, advisory decoder mismatches, and every run with its timing
- `results.json`: the same data in machine-readable form
- `work/<case>_p<preset>/log.txt`: the full command lines and output of each failed case

## Options

| Option | Description |
|--------|-------------|
| `--mode quick` | Sweep preset 3 only (default). |
| `--mode full` | Sweep every supported preset (MR, M0-M3). MR and M0 are slow. |
| `--presets -1,0,3` | Sweep an explicit list of presets. |
| `--filter REGEX` | Run only the cases whose id matches, for example `--filter 'qindex\|qm'`. |
| `--list` | Print the cases and their command lines without running them. |
| `--strict` | Make every decoder gate the result. By default only libavm, the reference decoder, gates it, and dav2d mismatches are reported as advisory. |
| `--no-decode` | Skip decoding; `conform` cases become `encode`. |
| `--encoder PATH` | Encoder binary. Default: `Bin/Release/svtav2`. |
| `--avmdec PATH`, `--dav2d PATH` | Decoder binaries. The `AVMDEC` and `DAV2D` environment variables also work. |
| `--table FILE` | Use another case table with the same layout, for experiments. |
| `-j N` | Parallel encodes. Default: half the CPU count, a quarter in full mode. MR and M0 use more than 1 GB of memory per encode, so too many parallel MR encodes can exhaust memory and show up as crashes. |
| `--frames N`, `--width W`, `--height H` | Size of the synthetic clip. Default: 10 frames of 176x144. |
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

- **libavm** `v1.0.0`, the AV2 reference decoder (the first AV2 release; same decoder as `research-v15.0.0`). It decides conformance.
- **dav2d** `d0c7beaf`, from the `demo_branch_gitlab` branch of
  `code.videolan.org/salomethirot-arm/dav2d`. It includes the per-frame
  `explicit_ref_frame_map` fix. Its mismatches are reported but do not fail a run
  unless `--strict` is given.

Film grain synthesis is turned off in both decoders, because the encoder
reconstruction does not include grain.
