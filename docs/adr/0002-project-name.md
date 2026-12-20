# ADR 0002 — Project name: FaultHex

- **Status:** accepted
- **Date:** 2026-12-20
- **Scope:** naming and identifiers only. No functional, architectural,
  dependency-version or dependency-pin changes.

## Context

The project was bootstrapped under the working title *FIXLab*, recorded in
ADR 0001 and in `README.md` as explicitly provisional and unchecked for
trademark conflicts. A permanent name was required before the codebase grew
further: every additional milestone would multiply the identifiers, paths,
target names and environment variables that a later rename would have to touch.

## Decision

The project is named **FaultHex**. The owner selected the name; this ADR records
it and fixes the derived spellings so they cannot drift.

| Surface | Value |
|---|---|
| Product name | FaultHex |
| Executable | `faulthex` |
| C++ namespace | `faulthex` |
| Public include directory | `include/faulthex/` |
| CMake project and target namespace | `faulthex`, `faulthex::` |
| CMake cache/option prefix | `FAULTHEX_` |
| Environment variable prefix | `FAULTHEX_` |
| Licence | Apache-2.0 (unchanged) |

CMake module files follow the product spelling: `FaultHexDependencies.cmake`,
`FaultHexStrictFlags.cmake`, `FaultHexExpectExit.cmake`.

### What is deliberately not renamed

`FIXLab-M0.md` keeps its filename. It is owner-maintained input to the work, not
an artifact of it; it is not tracked in this repository and is left unchanged.

ADR 0001 and `docs/M0-deviations.md` retain the historical name where they refer
to the project as it was called at the time. Identifier and path references
inside those documents were updated to current spellings, because a stale
`fixlab::quickfix` or `include/fixlab/` reference would be a documentation
defect rather than a historical record. Each carries a note pointing here.

## Consequences

- The old executable `fixlab` no longer exists. Nothing provides a compatibility
  alias: there are no external consumers at M0.1, so a shim would be dead weight.
- `FAULTHEX_TIMEOUT_SCALE` replaces `FIXLAB_TIMEOUT_SCALE` before it acquires any
  behaviour (it is consumed from M0.4), so no scripted usage is broken.
- Dependency pins, versions, warning sets, presets and test content are
  byte-for-byte unchanged apart from the identifier substitution.

## On trademark and brand clearance

This ADR records the owner's choice of name. It makes no representation that
the name is free of trademark, domain or project-name conflicts in any
jurisdiction, and no clearance search has been performed as part of this work.
Verifying that is outside the scope of M0 and remains the owner's decision.
