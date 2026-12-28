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
  /// The commit the executable was built from: a full commit id, the same with
  /// "-modified" if tracked files had local changes, or "unknown".
  std::string_view source_revision;
  /// "linux-x86_64" or "windows-x86_64".
  std::string_view platform;
  std::string_view quickfix_commit;
  /// The patch stack applied on top of the commit: "0001-0007", how many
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
  /// Where the FIX 4.4 dictionary belongs, relative to the installation
  /// prefix (the directory above bin/). Never an absolute path.
  std::string_view fix44_dictionary;
};

[[nodiscard]] const BuildInfo &build_info() noexcept;

/// The FIX 4.4 dictionary this executable uses: share/faulthex/FIX44.xml
/// under the directory above the one the executable is in. That holds for an
/// installed or extracted kit wherever it is moved, and for the build tree,
/// which stages the dictionary the same way. There is no other location: the
/// path is returned whether or not the file exists, and is empty only if the
/// executable's own location cannot be determined.
[[nodiscard]] std::filesystem::path fix44_dictionary_path();

/// Whether fix44_dictionary_path() names a regular file.
[[nodiscard]] bool fix44_dictionary_available();

/// Multi-line human-readable rendering used by `faulthex --version`.
[[nodiscard]] std::string build_info_text();

} // namespace faulthex
