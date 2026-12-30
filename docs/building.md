# Building, testing and packaging FaultHex

How to build FaultHex, to use it or to work on it.
[quickstart.md](quickstart.md) has the short version for users and goes on to the
first run.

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

**Windows x64:** Visual Studio 2022 17.14 or newer (MSVC 19.44 or newer) with
the C++ x64 tools, its CMake and Ninja, and Git for Windows. Run the commands
from a Developer Command Prompt for x64, or after `vcvars64.bat`.

These are the oldest versions the project supports. They are not the versions
of any particular build:

- **Checked by hand** for 0.2.0-alpha.1 on Windows: Visual Studio Community
  2022 17.14.22, MSVC 19.44.35222.0, Windows SDK 10.0.26100.0.
- **CI** runs on GitHub's `ubuntu-24.04` and `windows-2025` images. GitHub
  updates them under the same name, so the name does not tell the toolchain.
  Every Windows job reports the one it used in its *Toolchain* step: on
  2026-12-25 that was Visual Studio 2026 18.13.0 with MSVC 19.52.
- **A distribution kit** names its own toolchain in
  [`BUILD-INFO.txt`](#build-infotxt).

Making a distribution kit needs CMake ≥ 3.28.

Network access is needed at **configure time only**, to fetch the pinned
dependencies. Nothing is downloaded while tests run. Git is needed at
configure time on both platforms: it applies the QuickFIX patch stack
(`cmake/patches/quickfix/README.md`). The first configure of a build directory
downloads about 22 MB.

## User build

Only the program, optimised, for running FaultHex or using it in tests:

```bash
cmake --preset user-release
cmake --build --preset user-release
./build/user-release/src/faulthex --version
```

```bat
cmake --preset msvc-user-release
cmake --build --preset msvc-user-release
build\msvc-user-release\src\faulthex.exe --version
```

Compared with the presets below, it

- leaves out FaultHex's own tests (`FAULTHEX_BUILD_TESTING=OFF`), and with them
  the download and build of Catch2;
- reports warnings without stopping at them (`FAULTHEX_WERROR=OFF`), so that a
  compiler newer than those in CI does not break the build;
- builds the `faulthex` target alone, with `CMAKE_BUILD_TYPE=Release`.

The program itself is the same: no option changes what it does. On Linux the
preset takes the compiler from `CC` and `CXX`, or the system's default. The build
finds its dictionary in its own tree and runs from any directory. To put it
elsewhere, [install](#installing) it rather than copying the file.

CI does not use these two presets, and `ctest` has nothing to run in them.

## Developer build and tests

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
| `user-release` | Linux | Release, no tests | [using FaultHex](#user-build) |
| `msvc` | Windows | RelWithDebInfo | development and CI |
| `msvc-debug` | Windows | Debug | debugging |
| `msvc-asan` | Windows | RelWithDebInfo, AddressSanitizer | CI |
| `msvc-release` | Windows | Release | distribution kit |
| `msvc-user-release` | Windows | Release, no tests | [using FaultHex](#user-build) |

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
cmake --install build/user-release --component faulthex --prefix <dir>
```

Pass `--component faulthex`: without it CMake also installs what QuickFIX's own
build declares (headers, a static library). The installed layout:

```
bin/faulthex                       faulthex.exe on Windows
share/faulthex/FIX44.xml           the FIX 4.4 dictionary the binary loads
share/doc/faulthex/                README, LICENSE, NOTICE, THIRD_PARTY_NOTICES.md,
                                   quickstart.md, serve.md, scenarios.md,
                                   order-model.md, examples/scenarios/*.json,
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

`cmake/FaultHexPackage.cmake` installs into a fresh staging directory and
checks the result: the executable is the one this build linked last, from the
revision the sources have now; exactly the expected files, no file that names a
directory of the build machine, LF line endings, no broken local link in the
documentation, a complete `BUILD-INFO.txt` that agrees with the executable.
It archives the kit and writes its checksums, then extracts the archive into a
fresh directory, compares every file with the one it checked, and runs
`faulthex --version` and `faulthex demo baseline` from there. Only then does the archive go to `<build>/dist`, or to
`-D OUTPUT_DIR=<dir>`; a run that fails leaves an earlier archive there as it was.
The header of the script lists the other options. `-D FORMAT=zip` makes a ZIP on
Linux too, for testing the packaging; the Windows kit has to be built on Windows.

A file added to the kit has to be installed with `COMPONENT faulthex` and
listed in the script. The kit's `README.md` is made from
`cmake/kit/README.md.in`, because the repository's README links to pages that
are not in the kit.

### Source revision

Every build asks Git for the commit of the sources and compiles it into the
program; `faulthex --version` prints it. After a commit or a checkout, the next build
relinks the program. With local changes to tracked files the revision is
`<commit>-modified`. Two different sets of local changes on one commit look the same,
and a file Git does not track does not count.

The packaging script takes the revision from the executable and stops if the sources
have another one by now: build again. `-D SOURCE_REVISION=<commit>` makes it stop
also if the revision is not that one.

A source export without `.git` has the revision `unknown`. If you know the commit,
name it with `-DFAULTHEX_SOURCE_REVISION=<full commit id>` when you configure; it is
taken as given and is not checked. Packaging then also needs
`-D SOURCE_DATE_EPOCH=<seconds>`.

### Linux kit for other distributions

A program needs at least the glibc of the system it was built on. The Linux kit
of a release is therefore built in AlmaLinux 8, with the compiler of
gcc-toolset-14, and runs on x86_64 systems from glibc 2.28. With Docker, from a
checkout:

```bash
docker run --rm -v "$PWD:/faulthex-checkout" -w /faulthex-checkout \
  "$(cat tools/release/linux-image.txt)" tools/release/build-linux-kit.sh
```

This installs the toolchain in the container, builds, runs all tests, packages into
`dist/`, and stops if the program needs a newer glibc than 2.28. The image is named
by its digest; the packages come from the distribution's current repositories, and
`dist/logs/environment.txt` lists their versions. To try an extracted kit on a
system, without a FIX client:

```bash
tools/release/check-linux-kit.sh <kit directory> <new work directory>
```

### Release archives

`.github/workflows/kits.yml` makes the archives of a release. It is started by hand,
for one commit named by its full id, and needs no tag. It packages with
`-D RELEASE=ON`, which refuses

- anything but a checkout of exactly that commit, without changed files and without
  untracked ones in `cmake/`, `docs/`, `examples/`, `include/` or `src/`;
- an executable that was not built from it;
- a build directory that was ever configured or built while there were such changes,
  also if they have been undone since. `faulthex-local-changes.txt` in it lists the
  first ones. Undoing an edit does not always undo its object file: Ninja does not
  compile a file again that was put back with its old time. Use a new build directory.

Without `RELEASE=ON` the packager makes a kit for your own use, also from changed
sources; its revision then ends in `-modified`. Do not publish such a kit, even if its
name is the same. The packager guards against mistakes, not against someone who wants
to deceive it, and it does not see compiler flags or dependencies you replaced in the
build directory. The workflow starts from a new checkout and a new build directory
on a new machine, which rules those out too.

The workflow then extracts the Windows archive in Windows PowerShell and checks the
program from there. `cmake/FaultHexWindowsImports.cmake` stops at a DLL that is not part
of Windows, such as the Visual C++ runtime. If the program comes to need another DLL of
Windows, add its name to the list there. `tools/release/Test-FaultHexManifest.ps1` reads
the manifest resource of the program and stops unless it sets the UTF-8 code page; it
needs no Visual Studio. `tools/release/check-windows-kit.ps1` compares
its SHA-256 with the one recorded after the link, and runs the kit read-only from a
directory with letters of several alphabets. The *Toolchain* step reports the system,
its code pages and the compiler; the report is kept with the logs.

The archives to publish are the files of the run that was accepted. They are not
built again after that, not even for the tag: a second build gives other files, which
nobody has tested. The tag goes on the same commit.

### Checksums

There are two kinds, both in the format of GNU `sha256sum` with LF line
endings on every platform:

- **Of one kit.** The packaging script writes `<archive>.sha256`, and a
  `SHA256SUMS` with the same line, for the archive it has just made.
- **Of a release.** One `SHA256SUMS` lists every archive that is published. That of
  0.2.0-alpha.1 has one line, for Linux. The `checksums` job of `.github/workflows/kits.yml` makes one for both
  kits of the same run. By hand, with both archives and their `.sha256` files
  in one directory and nothing else there:

  ```bash
  cmake -D INPUT_DIR=<dir> -D OUTPUT_DIR=<new dir> -P cmake/FaultHexReleaseChecksums.cmake
  ```

  It hashes each archive again, compares it with its `.sha256`, and stops on
  a missing, extra or different file, and on archives of different commits.
  With `-D REVISION=<commit>` they have to be of that commit, and
  `-D PLATFORMS=linux` or `windows` makes the file for one platform alone. To
  check a finished set before it is published:

  ```bash
  cmake -D VERIFY_DIR=<dir> -P cmake/FaultHexReleaseChecksums.cmake
  (cd <dir> && sha256sum --check --strict SHA256SUMS)
  ```

  Do not add `--ignore-missing` here: it would hide a missing archive. It is
  for a user who downloaded only one of several.

A matching sum shows that a file is the one the sum was made from. It is not a
signature; the kits are not signed.

### BUILD-INFO.txt

One `key: value` per line. It records the product version, source revision,
build type, target, compiler, C++ standard, CMake version and generator,
dependency pins, patch stack, and the SHA-256 of the executable and of the
dictionary. It is a description, not a signature. A Windows kit also has:

| Key | Example | From |
|---|---|---|
| `msvc_toolset_version` | `14.44.35207` | the path of the compiler in use |
| `visual_studio` | `2022 Community 17.14.22` | the same path (Visual Studio 2026 has `18` there instead of a year), and the developer prompt if it belongs to the same installation |
| `windows_sdk_version` | `10.0.26100.0` | the developer prompt |
| `crt_linkage` | `static (/MT)` | the build's own setting |

The toolchain fields are taken when the build directory is first configured,
which is when CMake fixes the compiler, not when the kit is made. Packaging
stops if the executable names another compiler. The first three keys above and
`source_revision` are `unknown` when the value cannot be established; that
includes a build directory which was configured again under a different Visual
Studio or SDK. A change of the SDK environment between configuring and
building, without a new configure, is not detected.

The file holds no paths, host or user names, and no time of packaging:
`source_date_epoch` is the commit time, or the value passed in.

### Reproducibility

What is guaranteed, and what has only been observed for 0.2.0-alpha.1:

| | Linux `tar.gz` | Windows ZIP |
|---|---|---|
| Same list of files | guaranteed; the script checks it | guaranteed; the script checks it |
| Packaging one build twice gives the same file contents | guaranteed | guaranteed |
| Packaging one build twice gives the same archive, byte for byte | observed, with the same `tar` and `gzip` | **no**: the ZIP entries' metadata differ |
| Building one commit twice gives the same executable | observed on one machine with one toolchain; not guaranteed | **no**: the linker writes a time stamp, and there are other differences |
| The same result on another machine | not tested | not tested |

So the checksum of an archive identifies that archive. It cannot be confirmed
by building the kit again.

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
