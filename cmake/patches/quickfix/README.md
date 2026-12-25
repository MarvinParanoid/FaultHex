# QuickFIX patch stack

FaultHex builds QuickFIX from the pinned upstream revision with the patches in this
directory applied on top. The patches come unchanged from the cross-platform research
(branch `research/quickfix-cross-platform`, commit
`35e56198e9784e8760accdd1f8dd5c76199e9165`, directory `research/quickfix/patches`). That
research verified them on Linux and Windows. Upstream acceptance of these changes is
tracked separately.

## Pin

| | |
|---|---|
| Repository | `https://github.com/quickfix/quickfix.git` |
| Commit | `2ce8a60667d95a55cdc57a210f165e19cb757126` (tag `v1.16.0`) |
| Archive SHA-256 | `b912d0d387920049144c58916c3e0ab7ca51290fd1bf96e20ed0b707005a5777` |

## Patches

Applied in the order of `series`. The SHA-256 of each one is listed in `SHA256SUMS`.

| # | Defect | Change |
|---|---|---|
| 0001 | QF-01a, QF-07 | `Acceptor::stop` calls `onStop()` after joining the acceptor thread. The code change of upstream pull request #740 by Nikolay Bolgurtsev; see [Origin of the patches](#origin-of-the-patches) |
| 0002 | QF-03 | Session setting `SocketAcceptAddress`: the IPv4 literal an acceptor listens on. An invalid, empty or unsupported value, or two values for one port, is a `ConfigError` raised before any socket is created. Without the setting, the acceptor listens on `INADDR_ANY` as before |
| 0003 | QF-04, QF-06 | `socket_createAcceptor` closes its socket when `bind` or `listen` fails and keeps the error code. On Windows, `SocketReuseAddress=N` sets `SO_EXCLUSIVEADDRUSE` |
| 0004 | QF-04, QF-07 | Both acceptors release every listener created before a failed `onInitialize`, exceptions included, so a second `start()` works |
| 0005 | QF-05 | `SocketServer::close` drops listeners from the `SocketMonitor`, so `~SocketMonitor` does not close the same handles again |
| 0006 | QF-03 | Windows only: the temporary listener of the `SocketMonitor` signal pair binds to `127.0.0.1` instead of `INADDR_ANY` |

The stack does not touch QF-02 (type confusion, see `tests/data/ubsan-ignorelist.txt`)
or the data races QF-01b to QF-01d. These defects stay open.

## Origin of the patches

**0001** carries a change proposed to QuickFIX by Nikolay Bolgurtsev (GitHub
`nkbolg`) in pull request
[quickfix/quickfix#740](https://github.com/quickfix/quickfix/pull/740),
"Fix race in Acceptor::stop() by calling onStop() after thread_join()",
commit `446181e7b3e40af0169a1bb36a33db9866792f13` of 2026-06-08. Applied to the
pinned revision, 0001 produces exactly the `src/C++/Acceptor.cpp` of that
commit: the diff hunks and the resulting file are identical. The patch file's
`From:`, `Date:` and `Subject:` lines are not the original commit's. They were
written when the stack was exported, and the name `preflight` in them is the
placeholder identity of that export, not an author. The pull request was open
and not merged when the stack was made, so no QuickFIX release contains the
change yet. It was submitted to the QuickFIX repository, whose licence is the
QuickFIX Software License, Version 1.0; FaultHex distributes it on those terms,
like the rest of QuickFIX. Crediting the author does not imply that the author
or the QuickFIX project endorses FaultHex.

The headers of 0002 to 0006 carry the same placeholder identity.

## Identity

- Stack id: `700b81415d42f56fb138cde0246c23eace9a13ee3d5e4ff2a969840cb45e8cd8`. It is the
  SHA-256 of the lines `<sha256>  <file>` for the patches in series order. With the files
  here, that equals the SHA-256 of `SHA256SUMS`. `faulthex --version` prints it.
- Patched tree: `e27b01489a4623b262d668e1d760b818ff7eb8d9e0e2f6f23ab46210350706cc`. It is the
  SHA-256 of the sorted lines `<sha256>  ./<path>` over every file of the source tree,
  except `.git/` and `src/python3/`. The research used the same definition.
- Patched sources: `668654028de25d7fb9219653aad04b03bb6e3616f10c97064ca8ac59f01a4069`. It is
  the same hash without `include/` and `src/C++/config.h`. QuickFIX's own configure writes
  these two into its source directory, so this is the hash that can be checked after it
  has run. Off Windows it also writes `src/C++/Allocator.h` as an empty stub when the file
  is absent; that file is left out too, but only while it holds exactly the stub text.

All three values are fixed in `cmake/FaultHexQuickfixPatches.cmake`. Any change to a patch, to
the order or to the set of patches has to update them there and in `SHA256SUMS`, and has
to go through a new verification round.

## How the stack is applied

At configure time, `cmake/FaultHexDependencies.cmake` takes these steps:

1. Checks the stack before anything is downloaded: `series` and `SHA256SUMS` exist, the
   `*.patch` files are exactly the ones listed in `series`, each patch matches its
   checksum, and the stack id matches the pinned one.
2. Downloads the archive, verifies its SHA-256 and runs the patch step
   (`cmake -P cmake/FaultHexQuickfixPatches.cmake`). The patch step reads the tree state
   from the hashes of the 13 files the stack changes. A patched tree is left as it is. A
   tree that is neither upstream nor patched stops the build. An upstream tree is
   patched in a staging copy of those files with
   `git -c core.autocrlf=false -c core.eol=lf apply`, one patch at a time, `--check`
   first. The patch step does not read the system and global git configuration. The
   result is compared file by file, copied back and checked against the patched tree
   hash.
3. On every configure, including the ones that reuse a populated tree or a
   `FETCHCONTENT_SOURCE_DIR_QUICKFIX` override, the tree is checked again: the 13 files
   against their patched hashes and the rest against the patched-sources hash. A tree of
   another revision therefore fails on every configure, not only on the first one.

The steps use CMake and Git only, with no shell and no Python, and run the same way on
Linux and Windows. Each failure stops the configure with a message that starts with
`QuickFIX patch stack:`.

`.gitattributes` marks this directory `-text`, so a checkout never converts line endings
and changes the checksums.

## Applying by hand

```sh
git clone -c core.autocrlf=false https://github.com/quickfix/quickfix.git
cd quickfix
git checkout 2ce8a60667d95a55cdc57a210f165e19cb757126
for p in $(cat <faulthex>/cmake/patches/quickfix/series); do
  git apply --check "<faulthex>/cmake/patches/quickfix/$p" && git apply "<faulthex>/cmake/patches/quickfix/$p"
done
```

To build FaultHex against such a tree, pass `-DFETCHCONTENT_SOURCE_DIR_QUICKFIX=<tree>`.
