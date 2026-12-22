#pragma once

// Per-run storage for the two QuickFIX engines.
//
// Sequence numbers and persisted messages are the subject of the experiment,
// not incidental state, so every run gets its own directory and no run ever
// inherits another's store. Reusing a store would make a recovery look like a
// success that the previous run had already paid for.

#include <cstdint>
#include <filesystem>
#include <string>

namespace faulthex::fixtures {

/// The id of the running process, for names that must not collide between
/// concurrent processes.
[[nodiscard]] std::uint64_t current_process_id() noexcept;

/// Owns a directory tree for one run:
///
///     <root>/quickfix/client/{store,log}
///     <root>/quickfix/broker/{store,log}
///
/// The tree is created on construction. Whether it survives is explicit:
/// tests discard it, a real run keeps it as an artifact.
class RunDirectory {
public:
  enum class OnDestroy : std::uint8_t { keep, remove };

  /// Tag for "this exact path, no generated suffix", which is what a
  /// caller-supplied --out directory has to be.
  struct ExactPath {};

  /// Creates a uniquely named directory under `parent`. Fails loudly if the
  /// path exists and is not empty -- overwriting someone's data to make a test
  /// pass is never the right trade.
  explicit RunDirectory(
      const std::filesystem::path &parent,
      std::string run_name,
      OnDestroy on_destroy = OnDestroy::keep);

  /// Uses `root` verbatim. Same refusal to reuse a non-empty directory: an
  /// experiment that overwrote somebody's previous artifacts would destroy
  /// the evidence it exists to produce.
  RunDirectory(ExactPath, std::filesystem::path root, OnDestroy on_destroy = OnDestroy::keep);

  ~RunDirectory();

  RunDirectory(const RunDirectory &) = delete;
  RunDirectory &operator=(const RunDirectory &) = delete;
  RunDirectory(RunDirectory &&) = delete;
  RunDirectory &operator=(RunDirectory &&) = delete;

  [[nodiscard]] const std::filesystem::path &root() const noexcept { return root_; }
  [[nodiscard]] std::filesystem::path client_store() const { return root_ / "quickfix/client/store"; }
  [[nodiscard]] std::filesystem::path client_log() const { return root_ / "quickfix/client/log"; }
  [[nodiscard]] std::filesystem::path broker_store() const { return root_ / "quickfix/broker/store"; }
  [[nodiscard]] std::filesystem::path broker_log() const { return root_ / "quickfix/broker/log"; }

  /// A directory under the system temp area, for tests. Never a fixed path:
  /// two runs must not collide.
  [[nodiscard]] static std::filesystem::path temporary_parent();

private:
  std::filesystem::path root_;
  OnDestroy on_destroy_;
};

} // namespace faulthex::fixtures
