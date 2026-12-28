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
| `share/faulthex/FIX44.xml` | QuickFIX `spec/FIX44.xml` at the pinned commit, byte for byte (SHA-256 `a82655b54363aa9c6d1b2f21f294f1198c0d7125d7b44c26d93d3179f3358425`) | Distributed as part of the QuickFIX source tree, whose licence is the QuickFIX Software License (`quickfix-LICENSE`). See below. |

The file has no notice of its own. Its message and field definitions come from
the FIX Repository of FIX Protocol Limited: QuickFIX generates its dictionaries
from that machine-readable repository with `spec/generate_spec.rb`, and its
history records the regenerations. The last one, commit
[`e5b928c7`](https://github.com/quickfix/quickfix/commit/e5b928c7a83d) of 2023-07-17,
"Regenerate from latest fix orchestra specs", generated it with a script that reads
the Unified Repository's `FixRepository.xml`; commit `aa198556` of 2026-01-31 then
corrected values by hand. FIX Protocol Limited
[states](https://www.fixtrading.org/standards/fix-repository/) that the Apache
License, Version 2.0 (the same text as FaultHex's [LICENSE](LICENSE)) applies to the
current format, which includes the Unified Repository and the Orchestra format, and
that the Unified Repository was first published under a proprietary licence. The
statement is older than that generation: the page said the same on
[2018-03-05](https://web.archive.org/web/20180305114911/https://www.fixtrading.org/standards/fix-repository/).
The notice it gives is "© Copyright FIX Protocol Limited. Licensed under the Apache
License, Version 2.0". QuickFIX does not record which download its generation used.
QuickFIX's `spec/COPYRIGHT.xml` is the header template its code generators copy into generated source files; it is not a
notice for this file. FaultHex does not modify the file.

## QuickFIX patches

FaultHex builds QuickFIX with seven patches (`cmake/patches/quickfix`; a kit
carries them in `share/doc/faulthex/quickfix-patches/`). They are changes to
QuickFIX source files, applied before QuickFIX is compiled.

Patch 0001 carries a change proposed to QuickFIX by Nikolay Bolgurtsev (GitHub
`nkbolg`): pull request
[quickfix/quickfix#740](https://github.com/quickfix/quickfix/pull/740), commit
`446181e7b3e40af0169a1bb36a33db9866792f13`. Its diff and the file it produces
are identical to that commit. The `From:` line of the patch file names the
placeholder identity used to export the stack, not the author. Details are in
the `README.md` next to the patches. This credit does not imply that the author
or the QuickFIX project endorses FaultHex.

## Build and test only

| Component | Version / pin | Licence | Note |
|---|---|---|---|
| Catch2 | v3.16.1, commit `08092139210881f01a34e60c5f2fd6afa0ea4024` | Boost Software License 1.0 | Test framework. Never linked into `faulthex`, not in a kit. |
| CMake, compilers, Ninja | not pinned by the project | their own | Tools used to build; nothing of them is in a kit except the language runtime below. |

## Language runtime

- **Linux kit:** `faulthex` links dynamically against the system's C++ runtime
  (`libstdc++`, `libgcc_s`) and C library (`glibc`). The kit does not carry them;
  they come from the operating system. A kit built in AlmaLinux 8 with
  gcc-toolset-14, as the release workflow does, also contains the parts of GCC's
  `libstdc++` that the system's older library lacks: the toolset links them into
  the program. They are licensed under GPL version 3 with the
  [GCC Runtime Library Exception](https://www.gnu.org/licenses/gcc-exception-3.1.html),
  version 3.1.
- **Windows kit:** `faulthex.exe` is linked with the static Microsoft C/C++
  runtime (`/MT`), so it needs no separate Visual C++ Redistributable and the kit
  contains no Microsoft file. The runtime's code in the executable comes from the
  Visual Studio installation named in the kit's `BUILD-INFO.txt`, under that
  product's licence terms.

## Trademarks

FIX Protocol is a trademark of FIX Protocol Ltd. FaultHex is an independent
project and is not affiliated with, endorsed by, or sponsored by FIX Protocol
Ltd or quickfixengine.org.
