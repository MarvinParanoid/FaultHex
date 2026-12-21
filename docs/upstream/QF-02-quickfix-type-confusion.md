# QF-02 — QuickFIX/C++ v1.16.0 treats objects as types they are not

**Status:** open, upstream. Not blocking the v0.1.0-alpha.1 prototype release;
**blocking before any external corporate pilot**, on the same footing as
[QF-01](QF-01-quickfix-thread-safety.md).

**Component:** QuickFIX/C++ v1.16.0, the pin recorded in
`cmake/FaultHexDependencies.cmake`.

**Found by:** UndefinedBehaviorSanitizer's `vptr` check, Clang 19, on
`ubuntu-24.04`, during the first CI run after the repository was published.

---

## What was found

Two sites, both on the path that every FIX session takes, both reported on
every run that starts a session:

| Site | Report |
|---|---|
| `src/C++/Session.cpp:664` | `member call on address … which does not point to an object of type 'FIX::UInt64Field'`; the object `is of type 'FIX::FieldBase'` |
| `include/quickfix/fix44/Message.h:70` | `downcast of address … which does not point to an object of type 'Header'`; the object `is of type 'FIX::Header'` |

Both are the same mistake in two shapes. A `FieldBase` is reinterpreted as a
typed field, and a `FIX::Header` is downcast to the `Header` nested inside
`FIX44::Message`, which the object was never created as. Accessing an object
through a type it does not have is undefined behaviour in C++, regardless of
whether the layouts happen to agree today — and when the compiler assumes the
cast succeeded, "happens to agree" is not a guarantee it has to keep.

No FaultHex frame appears above either report. FaultHex cannot avoid them:
they are inside the engine, reached by ordinary session traffic, and no
argument or configuration steers around them.

## Why it was not caught earlier

It could not have been, locally, and that is the more useful half of this
finding.

The sanitizer preset asks for `-fsanitize=address,undefined`. The `vptr` check
belongs to the `undefined` group on Clang 19 — but **not** on Clang 23, which
is what development uses. Verified both ways on the development machine with a
four-line program containing a deliberate `static_cast` of a base to a derived
type it is not:

| Build | Known violation | `__ubsan_handle_dynamic_type_cache_miss` in binary |
|---|---|---|
| Clang 23.1.7, `-fsanitize=undefined` | **not reported**, exit 0 | 0 |
| Clang 23.1.7, `-fsanitize=vptr` | reported | 2 |

So every local sanitizer run that was reported as clean was clean *of the
checks it was actually performing*. "ASan+UBSan, zero reports" was true and
also weaker than it sounded. A gate named after a group whose membership moves
between compiler releases does not state what it checks.

The preset now asks for `vptr` by name, so the check no longer depends on
which Clang is in front of it, and the local gate and CI agree.

## What was done, and what it does not do

`tests/data/ubsan-ignorelist.txt` excludes `*quickfix-src/*` from the `vptr`
check **only**. AddressSanitizer and every other UndefinedBehaviorSanitizer
check still instrument those files. The policy in that file is the one already
in `tests/data/lsan.supp`: only pinned third-party code may be excluded, every
entry names its component and reason, and excluding FaultHex's own code to
turn a gate green is prohibited.

Scope was checked in both directions before adoption, and the second check is
the one that matters:

- a deliberate `vptr` violation in a third-party file is **not** reported;
- a deliberate `vptr` violation in a first-party file **is** reported — 2
  reports, against the real ignorelist file, not a stand-in.

The match is on the file the code is written in, not the translation unit, so
it covers a dependency's headers included into our own sources. That is where
the `Message.h` report comes from, and it was verified separately.

This narrows one check in one dependency. It does not fix the undefined
behaviour, and it does not make the dependency safe. It stops a known defect
in someone else's code from standing between this project and a signal about
its own.

## Plan

1. **Minimal reproducer**, independent of FaultHex: a program that opens a
   FIX 4.4 session against a QuickFIX acceptor and sends one order, built with
   `-fsanitize=vptr`. Expected to be well under a hundred lines, since both
   sites are on the ordinary path.
2. **Read the two sites properly** and decide, for each, whether the fix is a
   `dynamic_cast`, a redesign of the field accessor, or a change to how the
   header type is constructed. The `Session.cpp` one looks like it wants a
   typed accessor that constructs the field rather than reinterpreting it; the
   `Message.h` one looks like it wants the nested `Header` to be what is
   actually created.
3. **Submit upstream**, after QF-01, as a separate report. They are unrelated
   defects and should not share a thread.
4. **Decision point.** If upstream does not move, the options are a patched
   pin or a different engine, and both are decisions for the project owner,
   not for the build system. Neither is in M0's scope.

## Links

- `tests/data/ubsan-ignorelist.txt` — the exclusion and its policy
- `docs/M0-deviations.md` — C25, which now covers QF-01 and QF-02
- [QF-01](QF-01-quickfix-thread-safety.md) — the thread-safety findings
