#pragma once

#include <string>
#include <string_view>

namespace faulthex {

/// Provenance of the binary: FaultHex's own version plus the exact pinned revision
/// of every third-party component it was built against. Reported by `--version`
/// and embedded in every experiment manifest so an artifact can be traced back
/// to a reproducible build.
struct BuildInfo {
  std::string_view faulthex_version;
  std::string_view quickfix_commit;
  std::string_view asio_commit;
  std::string_view asio_version;
  std::string_view json_commit;
  std::string_view json_version;
  std::string_view compiler;
  std::string_view build_type;
  std::string_view fix44_dictionary;
};

[[nodiscard]] const BuildInfo &build_info() noexcept;

/// Multi-line human-readable rendering used by `faulthex --version`.
[[nodiscard]] std::string build_info_text();

} // namespace faulthex
