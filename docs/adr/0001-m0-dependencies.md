# ADR 0001 — M0 toolchain, dependencies and build approach

- **Status:** accepted
- **Date:** 2026-12-20
- **Scope:** M0.1 only. Supersedes nothing.
- **Note:** written while the project was named FIXLab. It was renamed to
  FaultHex in ADR 0002; identifier and path references below have been updated
  to their current spelling so this document stays accurate as a reference. The
  decisions themselves are unchanged. `FIXLab-M0.md` keeps its original filename
  because it is owner-maintained input, not a project artifact.

## Context

`FIXLab-M0.md` §3 requires a reproducible build on GCC *and* Clang, pinned
dependencies with no floating refs, C++23 for FaultHex's own targets, and an
explicit decision on how QuickFIX/C++ is consumed. Several of the spec's
assumptions were hedges written before any build had been attempted. This ADR
records what was actually measured on the development host and what was decided
as a result.

Host used for all measurements: Linux 7.3.9-arch1-1 x86_64, GCC 16.2.1,
Clang 23.1.7, CMake 4.5.2, Ninja 1.13.2, 16 cores.

## Decisions

### 1. QuickFIX/C++ pinned to v1.16.0 (`2ce8a60667d95a55cdc57a210f165e19cb757126`)

v1.16.0 (2026-05-09) is the current stable release. The gap to the previous
release (v1.15.1, 2018) is large, so the choice was validated by building rather
than by reputation: **49 translation units, zero errors and zero warnings on both
GCC 16.2.1 and Clang 23.1.7**, ~31 s wall clock.

`cmake_minimum_required(VERSION 3.5 FATAL_ERROR)` in upstream sits exactly on
CMake 4.x's lower bound and is accepted by CMake 4.5.2 — but with a deprecation
notice that names the next bump explicitly:

```
CMake Warning (deprecated) at _deps/quickfix-src/CMakeLists.txt:1:
  Compatibility with CMake < 3.10 will be removed from a future version of CMake.
```

This is a **scheduled** future breakage of the pin, not a hypothetical one. When
it lands, the options are to move the pin to a QuickFIX revision that raises its
own floor, or to configure QuickFIX with `CMAKE_POLICY_VERSION_MINIMUM` set to
the then-current minimum. Neither is applied now: the warning is upstream's and
pre-emptively overriding a policy floor would silently change how QuickFIX is
configured for no present benefit.

### 2. FaultHex's own code is C++23 throughout — no C++17 adapter layer

§3 allowed for isolating QuickFIX behind a C++17 target "if C++23 is
incompatible with the QuickFIX headers". It is not. A probe translation unit
compiling `std::expected`, `std::println` and `std::span` alongside
`quickfix/Application.h`, `SocketInitiator.h`, `SocketAcceptor.h`, `FileStore.h`,
`FileLog.h`, `Session.h` and the generated `fix44/*` classes compiled and ran
under `-std=c++23` on both compilers.

QuickFIX itself continues to build with its own internal `CMAKE_CXX_STANDARD 17`;
that setting is directory-scoped and does not leak into our targets. The planned
adapter layer is therefore **not built** — it would have been pure overhead.

### 3. FetchContent is the only option for QuickFIX; `find_package` is not

Upstream's install rule is `install(TARGETS quickfix DESTINATION lib)` with **no
`EXPORT`**, and `quickfix.pc.in` is only processed by the autotools path. A
completed `cmake --install` produces no `*Config.cmake` and no `*.pc` file.
`find_package(QuickFIX)` cannot work at any version without a hand-written
`FindQuickFIX.cmake`, which would itself be an unpinned local approximation.

### 4. Source archives pinned by commit SHA *and* SHA-256, not git clones

Dependencies are fetched from `codeload.github.com/<repo>/tar.gz/<full-commit-sha>`
with `URL_HASH SHA256=...`. This gives two independent pins: the URL names an
immutable commit, the hash rejects any byte-level change.

Measured alternatives for a clean configure of all four dependencies:

| Approach | Transfer | Configure wall clock |
|---|---|---|
| `GIT_TAG <sha>`, full history | ~360 MB and climbing | killed at 600 s |
| `GIT_TAG <sha>` + `GIT_SHALLOW TRUE` | ~360 MB (json fetches ~175 MB of tag objects at depth 1) | 447 s |
| Archive + `URL_HASH` | ~22 MB | **41 s** |

Archive content was diffed against the git checkout for the pinned QuickFIX
commit and is identical for all tracked files (the only difference is
`Allocator.h`, which upstream generates at configure time).

Risk accepted: GitHub's generated archives are not contractually byte-stable
forever. The failure mode is a loud `URL_HASH` mismatch, never a silent
substitution. The equivalent git form is recorded here as the fallback:

```cmake
GIT_REPOSITORY https://github.com/quickfix/quickfix.git
GIT_TAG        2ce8a60667d95a55cdc57a210f165e19cb757126
GIT_SHALLOW    TRUE
```

### 5. Standalone Asio 1.39.0, not Boost.Asio

Owner-approved. Functionally identical for our use (`asio::` namespace,
`ASIO_STANDALONE`), and avoids a 151 MiB Boost dependency for one header-only
library. Verified: compiles under `-Wall -Wextra -Werror -std=c++23` on both
compilers, binds `127.0.0.1:0` and completes a loopback connect.

`asio-1-39-0` is an **annotated** tag: the tag object is `d71c2ba8…` but the
commit is `190a8d8daf1cc62909b4e0c72ff491ba264ca98e`. The commit is what is
pinned. asio-1-40-0 exists but was tagged 2026-12-19, one day before this ADR;
too fresh for a reproducibility-focused spike.

### 6. Three upstream QuickFIX quirks are neutralised in our build

1. **Source-tree pollution.** Upstream sets its output directories from
   `CMAKE_SOURCE_DIR`, not `CMAKE_CURRENT_SOURCE_DIR`. Consumed via
   `add_subdirectory`, it would write `libquickfix.a` into *FaultHex's* source
   root. Neutralised by pre-seeding `QUICKFIX_LIB_OUTPUT_DIR` in the cache.
2. **Non-SYSTEM include directory.** Upstream exports
   `target_include_directories(quickfix INTERFACE …)` without `SYSTEM`, which
   would feed third-party diagnostics into our `-Werror` build. Re-exported as
   `SYSTEM` through the `faulthex::quickfix` wrapper target.
3. **Header-publication race (real, intermittent).** Upstream publishes its
   public headers by copying `src/C++/*.h` into `<src>/include/quickfix` from a
   standalone `add_custom_target(QUICKFIX_HEADERS_COPY ALL …)` that *nothing
   depends on*. Under `-j16` this reproducibly failed with
   `Exceptions.h:26: fatal error: Utility.h: No such file or directory` — the
   copy had reached `Exceptions.h` but not yet `Utility.h`. Every FaultHex target
   now takes an explicit dependency on that custom target via
   `faulthex_add_target_defaults()`, and the configure step hard-errors if the
   target disappears in a future pin.

Note that upstream also generates `Allocator.h` and the entire `include/` tree
into its own source directory. With archive-based FetchContent that directory
lives under `build/`, so nothing mutable lands in the repository.

### 7. `-Wnull-dereference` is excluded from the strict set, deliberately

GCC emits it from the middle end after inlining, so the `-isystem` suppression
that shields us from third-party header diagnostics does not apply. At `-O2` it
fires inside `asio/detail/impl/scheduler.ipp`; at `-O0` it does not fire at all.
A warning that cannot be scoped to our own code, and whose presence depends on
build type, is not a usable `-Werror` gate. All other strict warnings are kept.

### 8. Strict flags are per-target; sanitizer flags are intentionally global

§3 forbids global compiler flags that affect dependencies. FaultHex's warning set
is therefore attached to an INTERFACE target (`faulthex::strict_flags`) and applied
only to FaultHex-owned targets.

Sanitizers are the deliberate exception: the `clang-asan-ubsan` preset sets them
through `CMAKE_CXX_FLAGS` so that QuickFIX is instrumented too. Partial
instrumentation would leave the engine — the component most likely to harbour
a memory bug relevant to M0 — unchecked. This is a build-mode choice, not a
semantic flag change, and it is confined to one preset.

### 9. Licensing

FaultHex's own code is Apache-2.0 (owner decision). QuickFIX ships under the
QuickFIX Software License v1.0, a BSD-style licence whose clause 3 requires an
acknowledgment; it is reproduced in `NOTICE`. The FIX 4.4 dictionary carries the
same terms. No third-party source is vendored into this repository — everything
is fetched at configure time — so no redistribution obligation is triggered by
the repository itself.

## Verification performed

| Gate | Result |
|---|---|
| `cmake --preset gcc` + build + `ctest` | configure 41 s, 14/14 tests pass |
| `cmake --preset clang` + build + `ctest` | 14/14 pass; one warning, inside QuickFIX's own TU |
| `cmake --preset clang-asan-ubsan` + build + `ctest` | 14/14 pass, **no suppressions required** |
| Sanitizers genuinely active | `__asan_init` + 49 `__ubsan_handle_*` symbols present; a deliberate-leak probe under the same options exits non-zero with a LeakSanitizer report |
| FaultHex-owned code warnings under `-Werror` | zero, all three presets |

## Consequences

- No adapter layer, no `FindQuickFIX.cmake`, no vendored sources to maintain.
- The `URL_HASH` values must be regenerated whenever a pin changes; the procedure
  is in `README.md`.
- `tests/data/lsan.supp` exists but is empty. Policy: it may only ever suppress
  leaks in pinned third-party code, never in FaultHex's own.
