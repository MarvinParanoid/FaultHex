# ADR 0003: Native Windows build with MSVC, and a patched QuickFIX

- **Status:** accepted
- **Date:** 2026-12-22
- **Scope:** M0.9. Supersedes the "Linux only" limitation and deviation C8.

## Context

Until M0.8 FaultHex built on Linux only. Two things stood in the way of
Windows. The code used a handful of POSIX interfaces. The QuickFIX/C++ pin
v1.16.0 had acceptor defects that make a loopback-only, repeatable experiment
impossible on either platform: listeners on `INADDR_ANY` (C8), listeners
leaked or closed twice after a failed start, a use-after-free at shutdown
(C25, QF-01a). A separate research round (QF-Preflight) wrote six patches for
those defects and verified them on Linux and Windows. This ADR records how
M0.9 takes both steps.

## Decisions

### 1. MSVC, not clang-cl or MinGW

Windows builds use MSVC 19.44 (Visual Studio 2022 17.14) or newer, with
`/W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /Zc:inline` on
FaultHex's own targets and `/WX` under `FAULTHEX_WERROR`. CMake rejects any
other compiler on Windows. The floor is the version the port was built and
tested with. Older versions were not tried.

### 2. Static C runtime

Every target, QuickFIX included, links the static runtime
(`CMAKE_MSVC_RUNTIME_LIBRARY`). `faulthex.exe` then needs no Visual C++
Redistributable: its only imports are Windows system DLLs. QuickFIX's
`cmake_minimum_required(3.5)` predates policy CMP0091, so the policy default is
set before QuickFIX is added.

### 3. Presets

`msvc` (RelWithDebInfo), `msvc-debug` and `msvc-asan`. The ASan preset builds
every target, QuickFIX included, with `/fsanitize=address` and runs
RelWithDebInfo, because `/RTC1` in Debug cannot be combined with ASan.
Use-after-return detection is off: with the static runtime it reports a false
stack-buffer-underflow in the `std::cout` initializer before `main` runs. MSVC has no UBSan. The `vptr` check
and the ignorelist stay a Linux gate.

### 4. QuickFIX patched at configure time, verified byte for byte

The six patches live in `cmake/patches/quickfix` with a `series` file and
`SHA256SUMS`, unchanged from the research. CMake checks the stack before
downloading anything, applies it with `git apply` one patch at a time, and
checks the result against the patched-tree hash the research recorded. On
every configure it checks again that the tree is the patched one.
`faulthex --version` prints the stack id. The mechanism needs CMake and Git
only. `cmake/patches/quickfix/README.md` has the details.

### 5. Loopback only, enforced

The broker acceptor binds `SocketAcceptAddress=127.0.0.1` (patch 0002). The
relay already bound `127.0.0.1`. C8 is closed.

### 6. No second owner for a listening port

On Windows a socket that sets `SO_REUSEADDR` can bind a port another socket
already listens on, unless the owner set `SO_EXCLUSIVEADDRUSE`. On Linux
that is never possible. The broker gets `SocketReuseAddress=N` on Windows,
which with patch 0003 sets `SO_EXCLUSIVEADDRUSE`. The relay sets the same
option itself on Windows and keeps `SO_REUSEADDR` on Linux. Windows still
lets a wildcard (`0.0.0.0`) listener share the port with a `127.0.0.1` one.
Connections to `127.0.0.1` still go to the specific listener, which is the
guarantee the tests check.

## Consequences

- Four journal tests use a POSIX FIFO to stall or break the sink. Windows has
  no equivalent that the journal can open as a file. On Windows they are
  reported as skipped, with that reason, and they still run on Linux. The
  behaviour they cover is platform-independent code.
- The run manifest does not record the patch stack. `--version` does. Adding a
  manifest field is a format change that this milestone does not make.
- QF-01b to QF-01d (TSan races) and QF-02 (type confusion) are untouched by
  the stack and stay open.
