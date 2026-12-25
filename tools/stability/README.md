# Serve stability matrix

`run_stability.py` runs `faulthex serve` many times against the synthetic
initiator and records every run. Each run is classified against the expected
outcome of its series (`serve_matrix.json`). The same matrix is used on Linux
and Windows.

This is developer tooling. It needs Python 3.9+ (standard library only) and
CMake on `PATH`. Neither is a runtime dependency of FaultHex.

## What it runs

Every run is a synthetic session on `127.0.0.1`. Ports are chosen free per
run, except `serve-start-stop`, which reuses one port for the whole series on
purpose.

| Series | What | Expected |
|---|---|---|
| `serve-market` | new-then-fill, Market Buy, checked end to end by the separate-process driver | exit 0, `pass`, `initiator_logout` |
| `serve-limit` | the same, Limit Buy | exit 0, `pass`, `initiator_logout` |
| `serve-refused` | an order above `max_qty`; the driver reads the ExecutionReport Rejected itself | exit 1, `fail`, `profile_violation` |
| `serve-relative-out` | Market Buy, with `--config` and `--out` relative to another working directory | exit 0, `pass`, `initiator_logout` |
| `serve-start-stop` | listen, nobody logs on (logon timeout 1 s), on the same port every time | exit 2, `error`, `logon_timeout` |
| `session-only` | hold 2 s; the broker ends the session | exit 0, `pass`, `hold_completed` |

The `sequence` group (field `group` in the matrix) covers the FIX session
sequence policy:

| Series | What | Expected |
|---|---|---|
| `serve-sequence-mismatch` | an initiator whose store carries MsgSeqNum 5 logs on without a reset; refused before any answer | exit 2, `error`, `logon_rejected` |
| `serve-persistent-reset` | the same store, with ResetOnLogon=Y (Logon MsgSeqNum 1, ResetSeqNumFlag=Y); Market Buy executed | exit 0, `pass`, `initiator_logout` |
| `serve-resend-first` | the run's first order carries PossResend=Y; not executed, not refused | exit 2, `error`, `unconfirmed_order_origin` |
| `session-only-mismatch` | the session-only profile, Logon with MsgSeqNum 5; refused, no hold | exit 2, `error`, `logon_rejected` |

The `scenario` group covers the M1.1 scenario profile (`--scenario`):

| Series | What | Expected |
|---|---|---|
| `scenario-partial-delay` | the example `new-partial-filled.json`: ack, 40 @ 100.00 after 500 ms, the rest @ 101.00 after 500 ms; checked end to end by the separate-process driver | exit 0, `pass`, `broker_initiated_logout` |
| `scenario-multi-order` | two concurrent orders: interleaved timers; identical orders under different ClOrdIDs | both cases pass |
| `scenario-hold-interrupt` | a hold interrupted by the initiator's Logout; a hold, then an expire | both cases pass |
| `scenario-unmatched` | `unmatched_orders: end_run`; extra orders refused while a script runs | both cases pass |
| `scenario-venue-cancel` | a venue cancel after a partial; a cancel request answered with 35=9 | the case passes |
| `scenario-disconnect-during-delay` | a disconnect during a delay; a step due after the session ended | both cases pass |

All but `scenario-partial-delay` are of kind `catch2`. Each run starts the
integration test binary (`--integration`, `faulthex_integration_tests`) once
for the series' cases. serve then runs on a thread of that process, driven by
the same synthetic initiator. The tests' barriers make the order of events
deterministic, so these series look for crashes, hangs, leaks and sanitizer
findings, not for timing luck. A run counts as expected when the process
exits 0 and Catch2 reports every case passed. The cases assert their own
artifacts.

`runs.release` and `runs.asan` set how many runs each series gets in an
optimised build (`--build-kind release`: Release or RelWithDebInfo; record
which in the report, `environment.json` has it under `faulthex_version`) and
in a sanitizer build (`--build-kind asan`). The `base` group has 200 and 70
runs; the `sequence` group 120 and 40; the `scenario` group 100 and 32.
`--series` selects a subset, for example a short control series.

A run counts as expected only if all of these hold:

- the exit codes match;
- `summary.json` gives the expected status and termination;
- `external_business` is `not_evaluated`;
- the driver reported `DRIVER PASS` (end-to-end series);
- no sanitizer diagnostic was printed;
- nothing is still listening on the run's port afterwards.

There are no retries: every attempt is recorded, whatever its outcome.

## Usage

From a source checkout, with a build that has the tests (for the driver):

```
python3 tools/stability/run_stability.py \
  --faulthex   <faulthex binary: a build's or an installed kit's bin/faulthex> \
  --driver     <build>/tests/integration/faulthex_serve_driver \
  --dictionary <the FIX44.xml next to that faulthex: <kit>/share/faulthex/FIX44.xml> \
  --build-kind release|asan \
  [--sanitizer none|asan-ubsan|msvc-asan] \
  [--series serve-market session-only ...] \
  [--integration <build>/tests/integration/faulthex_integration_tests] \
  --out <a new directory outside the source tree>
```

- `--integration` is needed only for series of kind `catch2` (the
  `scenario` group except `scenario-partial-delay`).

- `--sanitizer` sets the same `ASAN_OPTIONS`, `UBSAN_OPTIONS` and
  `LSAN_OPTIONS` as the CMake test presets.
- For `msvc-asan`, run from a developer prompt, so that the ASan runtime is
  on `PATH`.
- On Windows, the binaries end in `.exe`.

The driver is test-only and is never installed. To check an installed kit,
point `--faulthex` and `--dictionary` into the kit, and take the driver from
any build of the same sources.

## Output

Everything goes to `--out`, which must not exist or must be empty. Nothing is
written into the source tree.

- `environment.json`: platform, `faulthex --version`, the build kind, the
  sanitizer, and the faulthex processes running before the series.
- `runs.jsonl`: one line per run (series, index, exit codes, seconds, kind,
  problems).
- `runs/<series>/<NNN>/`: each run's directory, kept as it was.
- `summary.json` and `summary.txt`: per series, the counts of expected,
  unexpected, timed-out and crashed runs, sanitizer diagnostics and leftover
  listeners, with median, p95 and maximum duration; also the faulthex
  processes left over after the series.

The exit code is 0 when every run was as expected and no faulthex process was
left over, 1 otherwise, and 64 on a usage error.
