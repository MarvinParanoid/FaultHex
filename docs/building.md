# Building, testing and packaging FaultHex

This page is for building FaultHex from source. To run a prebuilt kit, see
[quickstart.md](quickstart.md).

## Requirements

**Linux x86_64:** CMake ≥ 3.25, Ninja, Git, and one of

- **GCC ≥ 14**. The floor is `<print>`, which libstdc++ gained in 14.
- **Clang ≥ 19** with a **libstdc++ from GCC ≥ 14**. Clang on Linux compiles
  against libstdc++, which switches `<expected>` off unless the compiler
  reports `__cpp_concepts` as `202002L` or higher. Clang said `201907L` until
  19. Installing a newer Clang alone is not enough if the GCC it picks up is
  older.

Configuration compiles a short program using `std::expected`, `std::format`
and `std::print` before it builds anything, so an unusable pairing stops there
with a diagnosis rather than failing later inside a header.

**Windows x64:** Visual Studio 2022 17.14 or newer (MSVC 19.44) with the C++
x64 tools, its CMake and Ninja, and Git for Windows. Run the commands from a
Developer Command Prompt for x64, or after `vcvars64.bat`.

Network access is needed at **configure time only**, to fetch the pinned
dependencies. Nothing is downloaded while tests run. Git is needed at
configure time on both platforms: it applies the QuickFIX patch stack
(`cmake/patches/quickfix/README.md`). The first configure of a build directory
downloads about 22 MB.

## Build and test

```bash
cmake --preset gcc
cmake --build --preset gcc
ctest --preset gcc
./build/gcc/src/faulthex demo baseline --out runs/baseline
```

```bat
cmake --preset msvc
cmake --build --preset msvc
ctest --preset msvc
build\msvc\src\faulthex.exe demo baseline --out runs\baseline
```

Presets:

| Preset | Platform | Build type | Use |
|---|---|---|---|
| `gcc`, `clang` | Linux | RelWithDebInfo | development and CI |
| `gcc-debug` | Linux | Debug | debugging |
| `clang-asan-ubsan` | Linux | Debug, AddressSanitizer + UBSan | CI |
| `gcc-release` | Linux | Release | distribution kit |
| `msvc` | Windows | RelWithDebInfo | development and CI |
| `msvc-debug` | Windows | Debug | debugging |
| `msvc-asan` | Windows | RelWithDebInfo, AddressSanitizer | CI |
| `msvc-release` | Windows | Release | distribution kit |

`msvc-asan` instruments QuickFIX as well as FaultHex. Its test preset puts the
ASan runtime DLL from the compiler directory on `PATH`. To run its test
binaries by hand, do the same.

### Running each test binary whole

`ctest` runs every case in its own process, which hides anything that leaks
between cases: shared state, a thread left running, a gauge read before the io
thread has ordered it. One flaky relay test once failed 22 runs out of 25 this
way while passing under CTest every time. So a second gate runs each binary as
a single process:

```bash
./build/gcc/tests/unit/faulthex_unit_tests
./build/gcc/tests/integration/faulthex_integration_tests
```

Both gates are required, under every preset. Catch2 randomises case order per
run, so repeating the whole-binary run is worthwhile.

Catch2 splits its command-line filter on commas, so a test whose name contains
one needs the parts quoted separately or a wildcard. A filter that silently
matches nothing otherwise looks like a pass.

### Portable test code

Two rules that the supported compilers do not enforce alike, and that have
broken CI before:

- **Compare a `nlohmann::json` with a string as `json`.** Write
  `value == json(text)` or compare with `std::string`. `value == text` with a
  `std::string_view` is ambiguous under MSVC (C2666), while GCC and Clang
  accept it.
- **No range-`for` over a member of a temporary.** `for (auto &e :
  read_json(path).at("lifecycle"))` relies on C++23's lifetime extension of
  temporaries in the range initializer (P2718). GCC implements it from 15 and
  Clang from 19, but the GCC 14 used in CI does not, and the loop then reads a
  destroyed object. Bind the document to a named variable first.

No compiler warning catches either one on the compilers that accept the code.
CI builds with GCC 14, Clang 19 and MSVC, so both are caught there, but only
after a push. Before pushing a change to test code, building with the oldest
supported GCC (14) or with MSVC catches them locally.

## Dependencies

All four are pinned twice over: the download URL names an immutable commit
SHA, and the archive is verified against a recorded SHA-256. Nothing floats.

| Component | Version | Commit | In the binary |
|---|---|---|---|
| QuickFIX/C++ | v1.16.0, patched | `2ce8a60667d95a55cdc57a210f165e19cb757126` | yes, static |
| Asio (standalone) | 1.39.0 | `190a8d8daf1cc62909b4e0c72ff491ba264ca98e` | yes, header-only |
| nlohmann/json | v3.12.0 | `55f93686c01528224f448c19128836e7df245f72` | yes, header-only |
| Catch2 | v3.16.1 | `08092139210881f01a34e60c5f2fd6afa0ea4024` | no, tests only |

[THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) lists the licences,
including the code QuickFIX bundles. `faulthex --version` reports every pin and
the QuickFIX patch stack, and each run's `manifest.json` records them. To
change a pin, update both the commit and the hash in
`cmake/FaultHexDependencies.cmake`:

```bash
curl -sSL "https://codeload.github.com/<owner>/<repo>/tar.gz/<full-commit-sha>" | sha256sum
```

To reuse an already-populated dependency tree instead of downloading again for
each build directory:

```bash
cmake --preset clang \
  -DFETCHCONTENT_SOURCE_DIR_QUICKFIX=$PWD/build/gcc/_deps/quickfix-src \
  -DFETCHCONTENT_SOURCE_DIR_ASIO=$PWD/build/gcc/_deps/asio-src
```

These overrides are machine-local and never committed. A QuickFIX override
has to point at a tree that already carries the patch stack; configure checks
that and stops otherwise.

## Version

The product version is set in one place, `FAULTHEX_VERSION` at the top of
`CMakeLists.txt`, as `MAJOR.MINOR.PATCH` with an optional prerelease suffix
(`0.2.0-alpha.1`). `faulthex --version`, every run's `manifest.json`, the kit's
name and its `BUILD-INFO.txt` take it from there. Tests check that the binary
reports it.

## Installing

```bash
cmake --install build/gcc-release --component faulthex --prefix <dir>
```

Pass `--component faulthex`: without it CMake also installs what QuickFIX's own
build declares (headers, a static library). The installed layout:

```
bin/faulthex                       faulthex.exe on Windows
share/faulthex/FIX44.xml           the FIX 4.4 dictionary the binary loads
share/doc/faulthex/                README, LICENSE, NOTICE, THIRD_PARTY_NOTICES.md,
                                   serve.md, order-model.md,
                                   examples/serve/*.json, licenses/, quickfix-patches/
```

The binary looks for the dictionary at `share/faulthex/FIX44.xml` under the
directory above its own `bin/`, and nowhere else, so the installed tree can be
moved as a whole. On Windows the binary links the C runtime statically and
imports only system DLLs.

## Distribution kit

A kit is the installed tree plus `README.md`, `LICENSE`, `NOTICE`,
`THIRD_PARTY_NOTICES.md` and `BUILD-INFO.txt` at its top, archived as
`faulthex-<version>-<os>-<arch>.tar.gz` (Linux) or `.zip` (Windows).

```bash
cmake --preset gcc-release
cmake --build --preset gcc-release
ctest --preset gcc-release
cmake -D BUILD_DIR=build/gcc-release -P cmake/FaultHexPackage.cmake
```

```bat
cmake --preset msvc-release
cmake --build --preset msvc-release
ctest --preset msvc-release
cmake -D BUILD_DIR=build/msvc-release -P cmake/FaultHexPackage.cmake
```

`cmake/FaultHexPackage.cmake` installs into a fresh staging directory, checks
that the kit holds exactly the expected files and that no file names a
directory of the build machine, archives it, writes `<archive>.sha256` and
`SHA256SUMS`, then extracts the archive into a fresh directory and runs
`faulthex --version` and `faulthex demo baseline` from there. The archive goes
to `<build>/dist` unless `-D OUTPUT_DIR=<dir>` is given. The header of the
script lists the other options.

Archive entries are sorted, carry the commit time of the source revision (or
`SOURCE_DATE_EPOCH`) and no owner names. The tar.gz form needs GNU tar and
gzip. This makes the packaging step repeatable for the same binary; whether
two builds produce the same binary has not been established.

`BUILD-INFO.txt` records the product version, source revision, build type,
target, compiler, C++ standard, dependency pins and patch stack, and the
dictionary's SHA-256. It holds no paths, host or user names.

## Repository layout

```
cmake/          pinned dependency manifest, strict flags, test helpers,
                packaging, and the QuickFIX patch stack (cmake/patches/quickfix)
docs/           user and design documentation, ADRs, the deviation record
include/        public headers for FaultHex's own targets
src/wire/       streaming FIX 4.4 frame decoder and the loopback TCP relay
src/chaos/      the one-shot fault predicate
src/model/      broker and client ledgers: pure domain, no FIX, no sockets
src/fixtures/   the QuickFIX acceptor and initiator, and FIX44 ⇄ domain mapping
src/trace/      the run journal and the relay-to-journal adapter
src/experiment/ the scenario runner and the pass/fail/error classification
src/serve/      `faulthex serve`: configuration, the two profiles, the lifecycle,
                order comparison, the run
src/cli/        the command line
examples/       serve configurations to start from
tools/stability the serve stability matrix and its runner (development only)
tests/          unit tests, plus integration tests over real loopback TCP
```
