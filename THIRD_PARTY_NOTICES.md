# Third-party notices

FaultHex's own source code is licensed under the Apache License, Version 2.0
(see [LICENSE](LICENSE)). The `faulthex` executable also contains code from the
projects below. None of them is vendored into this repository: CMake fetches
each one at configure time from a pinned commit and checks the download against
a recorded SHA-256 (see `cmake/FaultHexDependencies.cmake`).

A distribution kit carries the licence text of every component listed under
"In the executable" in `share/doc/faulthex/licenses/`. The texts are copied
from the pinned upstream sources unchanged.

This file is a factual inventory, not legal advice.

## In the executable

| Component | Version / pin | Licence | How it is used | Text in the kit |
|---|---|---|---|---|
| QuickFIX/C++ | v1.16.0, commit `2ce8a60667d95a55cdc57a210f165e19cb757126`, with the patches in `cmake/patches/quickfix` | QuickFIX Software License, Version 1.0 (BSD-style) | Static library linked into `faulthex` | `quickfix-LICENSE` |
| pugixml | 1.14, bundled in the QuickFIX tree (`src/C++/pugixml.*`) | MIT | Compiled into the QuickFIX library | `pugixml-LICENSE.txt` (the notice at the end of `pugixml.hpp`) |
| double-conversion | bundled in the QuickFIX tree (`src/C++/double-conversion/`) | BSD-3-Clause, the V8 project authors | Compiled into the QuickFIX library (`FieldConvertors.cpp` includes the `.cc` files) | `double-conversion-LICENSE.txt` (the leading comment of `bignum.cc`) |
| scope_guard | bundled in the QuickFIX tree (`src/C++/scope_guard.hpp`) | Public-domain dedication (The Unlicense) | Header used by QuickFIX's acceptor and initiator | None needed; the dedication is in the header |
| Asio (standalone) | 1.39.0, commit `190a8d8daf1cc62909b4e0c72ff491ba264ca98e` | Boost Software License 1.0 | Header-only, compiled into `faulthex` | `asio-LICENSE_1_0.txt`, `asio-COPYING` |
| nlohmann/json | 3.12.0, commit `55f93686c01528224f448c19128836e7df245f72` | MIT | Header-only, compiled into `faulthex` | `nlohmann_json-LICENSE.MIT` |

QuickFIX's licence asks for this acknowledgment, which is also at the top of
[NOTICE](NOTICE):

> This product includes software developed by quickfixengine.org
> (http://www.quickfixengine.org/).

QuickFIX's optional SSL, MySQL, PostgreSQL and Python support is switched off
in the FaultHex build, so none of that code is in the executable.

## Data file in the kit

| File | Source | Terms |
|---|---|---|
| `share/faulthex/FIX44.xml` | QuickFIX `spec/FIX44.xml` at the pinned commit, unchanged | QuickFIX's `spec/COPYRIGHT.xml` places the specification files under the QuickFIX Software License. The file describes the FIX 4.4 protocol, whose specification is published by FIX Protocol Ltd. |

## Build and test only

| Component | Version / pin | Licence | Note |
|---|---|---|---|
| Catch2 | v3.16.1, commit `08092139210881f01a34e60c5f2fd6afa0ea4024` | Boost Software License 1.0 | Test framework. Never linked into `faulthex`, not in a kit. |
| CMake, compilers, Ninja | not pinned by the project | their own | Tools used to build; nothing of them is in a kit except the language runtime below. |

## Language runtime

- **Linux kit:** `faulthex` links dynamically against the system's C++ runtime
  (`libstdc++`, `libgcc_s`) and C library (`glibc`). The kit does not carry them;
  they come from the operating system.
- **Windows kit:** `faulthex.exe` is linked with the static Microsoft C/C++
  runtime (`/MT`), so it needs no separate Visual C++ Redistributable.

## Trademarks

FIX Protocol is a trademark of FIX Protocol Ltd. FaultHex is an independent
project and is not affiliated with, endorsed by, or sponsored by FIX Protocol
Ltd or quickfixengine.org.
