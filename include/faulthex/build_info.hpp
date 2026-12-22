#pragma once

#include <filesystem>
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
  /// The patch stack applied on top of the commit: "0001-0006", how many
  /// patches, and the SHA-256 that identifies their content and order.
  std::string_view quickfix_patch_range;
  int quickfix_patch_count;
  std::string_view quickfix_patch_stack;
  std::string_view asio_commit;
  std::string_view asio_version;
  std::string_view json_commit;
  std::string_view json_version;
  std::string_view compiler;
  std::string_view build_type;
  std::string_view fix44_dictionary;
};

[[nodiscard]] const BuildInfo &build_info() noexcept;

/// The FIX 4.4 dictionary this executable uses: share/faulthex/FIX44.xml next
/// to the directory the executable is in, which holds for the build tree and
/// for an installed copy alike, or else the file the build staged.
[[nodiscard]] std::filesystem::path fix44_dictionary_path();

/// Multi-line human-readable rendering used by `faulthex --version`.
[[nodiscard]] std::string build_info_text();

} // namespace faulthex
