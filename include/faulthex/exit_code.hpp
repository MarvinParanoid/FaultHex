#pragma once

namespace faulthex {

/// Process exit codes. This mapping is part of the CLI contract (spec section 9)
/// and is deliberately defined once, here, so no call site can invent its own.
///
/// The distinction between `fail` and `error` is load-bearing: `fail` means every
/// required piece of evidence was collected and a business invariant was violated;
/// `error` means the run could not establish what happened. Missing evidence is
/// never a pass and never a business failure.
enum class ExitCode : int {
  pass = 0,   ///< All required evidence collected, all invariants hold.
  fail = 1,   ///< All required evidence collected, a business invariant is violated.
  error = 2,  ///< I/O, timeout, missing evidence, or otherwise inconclusive run.
  usage = 64, ///< Invalid command line or configuration (sysexits.h EX_USAGE).
};

[[nodiscard]] constexpr int to_int(ExitCode code) noexcept { return static_cast<int>(code); }

} // namespace faulthex
