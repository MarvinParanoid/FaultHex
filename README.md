# FaultHex

Protocol-aware chaos engineering laboratory for FIX integrations and electronic
trading systems.

> **Status: M0.3 of an M0 engineering spike.** This is not a product, not a
> release, and not a general-purpose tool for third-party counterparties. What
> is implemented today is the build foundation, the streaming FIX 4.4 frame
> decoder, the loopback TCP relay and the one-shot fault. The FIX fixtures and
> the experiments described in the specification do not exist yet.

## Security and environment constraints

**Do not run FaultHex outside a trusted or isolated environment.**

M0 is designed around loopback traffic, but loopback-only operation is *not
enforceable* at this layer. QuickFIX/C++ binds its acceptor socket with
`INADDR_ANY` and exposes no setting to restrict the bind address, so while every
connection FaultHex itself initiates targets `127.0.0.1`, the broker acceptor's
listening socket is reachable from any interface for the duration of a run.
FaultHex's own proxy listener does bind `127.0.0.1` explicitly.

No claim of full network isolation is made. Resolving this is a prerequisite for
any corporate pilot. See `docs/M0-deviations.md` (C8).

All fixtures and demonstrations use synthetic data only. No production systems,
no real accounts, no credentials.

## Requirements

- Linux x86_64 (developed on Arch Linux)
- GCC >= 16 or Clang >= 23 with C++23 support
- CMake >= 3.25 (verified on 4.5.2) and Ninja
- Network access at **configure time only** to fetch pinned dependencies.
  Nothing is downloaded while tests run.

No system packages are required beyond the toolchain. Every dependency is
fetched by CMake at a pinned revision.

## Dependencies

All four are pinned twice over: the download URL names an immutable commit SHA,
and the archive is verified against a recorded SHA-256. Nothing floats.

| Component | Version | Commit |
|---|---|---|
| QuickFIX/C++ | v1.16.0 | `2ce8a60667d95a55cdc57a210f165e19cb757126` |
| Asio (standalone) | 1.39.0 | `190a8d8daf1cc62909b4e0c72ff491ba264ca98e` |
| Catch2 | v3.16.1 | `08092139210881f01a34e60c5f2fd6afa0ea4024` |
| nlohmann/json | v3.12.0 | `55f93686c01528224f448c19128836e7df245f72` |

Rationale, measurements and the upstream quirks we work around are in
`docs/adr/0001-m0-dependencies.md`.

## Build and test

From a clean checkout:

```bash
cmake --preset gcc
cmake --build --preset gcc
ctest --preset gcc
```

Available presets: `gcc`, `gcc-debug`, `clang`, `clang-asan-ubsan`.

```bash
# Clang
cmake --preset clang && cmake --build --preset clang && ctest --preset clang

# ASan + UBSan
cmake --preset clang-asan-ubsan
cmake --build --preset clang-asan-ubsan
ctest --preset clang-asan-ubsan
```

The first configure of each build directory downloads ~22 MB and takes roughly
40 s. Subsequent configures reuse the populated tree.

### Running each test binary whole

`ctest` runs every case in its own process, which hides anything that leaks
between cases -- shared state, a thread left running, a gauge read before the
io thread has ordered it. One genuinely flaky relay test failed 22 runs out of
25 this way while passing under CTest every time. So a second gate runs each
binary as a single process, which is also how the cases share an io thread and
a scheduler:

```bash
./build/gcc/tests/unit/faulthex_unit_tests
./build/gcc/tests/integration/faulthex_integration_tests
```

Both gates are required, under every preset. Catch2 randomises case order per
run, so repeating the whole-binary run is worthwhile.

Note when filtering by name: Catch2 splits its command-line filter on commas,
so a test whose name contains one needs the parts quoted separately or a
wildcard.

### Faster local iteration

To reuse an already-populated dependency tree instead of re-downloading per
build directory:

```bash
cmake --preset clang \
  -DFETCHCONTENT_SOURCE_DIR_QUICKFIX=$PWD/build/gcc/_deps/quickfix-src \
  -DFETCHCONTENT_SOURCE_DIR_ASIO=$PWD/build/gcc/_deps/asio-src
```

These overrides are machine-local. They are never committed, and the M0 release
gate builds from a clean checkout with no overrides.

### Changing a pinned dependency

Update both the commit and the hash in `cmake/FaultHexDependencies.cmake`:

```bash
curl -sSL "https://codeload.github.com/<owner>/<repo>/tar.gz/<full-commit-sha>" \
  | sha256sum
```

## Commands

```bash
faulthex --version   # build provenance, including every dependency pin
faulthex --help
```

Experiment subcommands (`demo baseline | recovery | duplicate`) arrive in later
M0 steps. They are deliberately absent rather than stubbed, so an unimplemented
command exits with a usage error instead of a misleading result.

### Exit codes

| Code | Meaning |
|---|---|
| 0 | PASS — all required evidence collected, invariants hold |
| 1 | FAIL — all required evidence collected, a business invariant is violated |
| 2 | ERROR — I/O, timeout, missing evidence, inconclusive run |
| 64 | USAGE — invalid command line or configuration |

The distinction between 1 and 2 is load-bearing. A run that could not establish
what happened is never reported as a pass, and never as a business failure.

## Repository layout

```
cmake/        pinned dependency manifest, strict flags, test helpers
docs/         ADRs, the deviation record, and the observed FIX exchange
include/      public headers for FaultHex's own targets
src/wire/     streaming FIX 4.4 frame decoder and the loopback TCP relay
src/chaos/    the one-shot fault predicate
src/model/    broker and client ledgers -- pure domain, no FIX, no sockets
src/fixtures/ the QuickFIX acceptor and initiator, and FIX44 <-> domain mapping
src/          library code and the CLI
tests/        unit tests, plus integration tests over real loopback TCP
```

## Documentation

- `docs/M0-deviations.md` — every departure from the M0 specification, with
  justification. The specification itself is owner-maintained and lives outside
  this repository; it is kept unchanged and is not a project artifact.
- `docs/protocol-notes.md` — the FIX 4.4 exchange actually observed, including
  the native retransmission, and why a session replay and a duplicate
  application report are not the same thing
- `docs/adr/0001-m0-dependencies.md` — toolchain and dependency decisions

## Licence

FaultHex's own code is licensed under the Apache License 2.0; see `LICENSE`.
Third-party components are fetched at build time and remain under their own
licences; see `NOTICE` for attributions, including the acknowledgment required
by the QuickFIX Software License.
