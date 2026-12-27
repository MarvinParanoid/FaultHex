#pragma once

// The run journal: typed events and the raw bytes they refer to.
//
// Module boundary (spec section 4.1): `trace` is output. It does not drive a
// scenario and decides nothing. The dependency runs trace -> wire, for the
// observer adapter and the Direction type, and never the other way: the relay
// must be able to work with no journal attached at all.
//
// Threading. Events arrive on the relay's io thread, on QuickFIX's threads and
// on the experiment thread. `record` and `append_wire` take a short lock,
// append to a bounded queue and return; a single writer thread does the file
// I/O. The io thread is therefore never blocked by a disk, which matters
// because a blocked observer stalls the relay -- that is not a hypothesis,
// it is a bug this project has already had.
//
// Failure. The journal never silently loses anything. A full queue, an
// exceeded byte budget or a failed write all latch a failure that the
// experiment must consult before reporting a result. Missing evidence is
// never a pass.
//
// And it never hangs. A sink that stops accepting data would otherwise block
// the writer thread inside write(), and a `finish` that waited for it would
// take the whole process down with it. `finish` waits only as long as
// JournalLimits::finish_timeout, then reports the stall as a failure and
// abandons the writer rather than joining it -- an ERROR the caller can
// print beats a process nobody can kill.

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace faulthex::trace {

/// Which raw byte stream a frame belongs to. Named for the direction of
/// travel as the proxy sees it, matching `wire::Direction`.
enum class Stream : std::uint8_t {
  client_to_broker,
  broker_to_client,
};

[[nodiscard]] std::string_view to_string(Stream stream) noexcept;

/// Where a frame's bytes landed in its raw stream file.
struct Span {
  std::uint64_t offset{};
  std::uint64_t length{};
};

struct JournalLimits {
  /// Total artifact budget for one run. Exceeding it is an explicit error,
  /// never a silent truncation.
  std::uint64_t max_bytes = 10U * 1024 * 1024;
  /// How far the writer thread may fall behind before the journal gives up.
  /// Bounded so a stalled disk cannot grow the queue without limit.
  std::size_t max_queued_items = 65536;
  /// How long `finish` waits for the writer to drain before giving up on it.
  /// This is the bound that keeps a stuck sink from becoming a stuck process.
  std::chrono::milliseconds finish_timeout{5000};
};

/// Writes `events.jsonl`, `wire.c2b.fix` and `wire.b2c.fix` into a directory.
class Journal {
public:
  explicit Journal(std::filesystem::path directory, JournalLimits limits = {});
  ~Journal();

  Journal(const Journal &) = delete;
  Journal &operator=(const Journal &) = delete;
  Journal(Journal &&) = delete;
  Journal &operator=(Journal &&) = delete;

  /// Records one event and returns its id. Ids are assigned under the same
  /// lock that orders the queue, so they are monotonic and unique; they
  /// describe local observation order, not cross-thread causality.
  ///
  /// Never throws and never blocks on I/O. If the journal has already failed
  /// the event is still counted as lost rather than quietly ignored.
  std::uint64_t record(std::string_view type, const nlohmann::json &context) noexcept;

  /// Appends raw frame bytes to a stream and says where they went. The offset
  /// is assigned here, synchronously, so it is exact no matter when the writer
  /// thread catches up.
  ///
  /// Exact, that is, on a journal that has not failed. Once a budget or a
  /// queue bound has rejected a payload the file is missing bytes that the
  /// offsets already counted, and every later span is off by that much. There
  /// is no way to un-reserve an offset another thread may already have read
  /// past, so the guarantee is stated rather than patched: spans mean
  /// something only while `failed()` is false, which is exactly when a result
  /// may be reported at all.
  [[nodiscard]] Span append_wire(Stream stream, std::string_view bytes) noexcept;

  /// Latches a failure raised outside the journal -- an observer that could
  /// not build an event, evidence that outgrew its bound. It belongs here
  /// because this is what the experiment consults before reporting a result.
  void fail(std::string reason) noexcept;

  /// Writes a JSON file into the run directory, via a temporary and a rename
  /// so a reader never sees half of one.
  ///
  /// Deliberately not noexcept. The caller runs inside a handler that turns
  /// any escape into an ERROR, and an ERROR a human can read beats the
  /// std::terminate that a noexcept violation would produce here.
  [[nodiscard]] std::expected<void, std::string>
  write_json(std::string_view filename, const nlohmann::json &document);

  /// The same for a file others are waiting for while the run goes on: it
  /// appears whole or not at all, and an existing file of that name is never
  /// replaced -- that is a failure, and the file is left as it was.
  [[nodiscard]] std::expected<void, std::string>
  publish_json(std::string_view filename, const nlohmann::json &document);

  [[nodiscard]] bool failed() const noexcept;
  /// Why the journal failed, or empty. Reading this is how an experiment
  /// refuses to report a result it cannot evidence.
  [[nodiscard]] std::string failure() const;

  [[nodiscard]] std::uint64_t events_recorded() const noexcept;
  [[nodiscard]] std::uint64_t bytes_written() const noexcept;
  [[nodiscard]] const std::filesystem::path &directory() const noexcept;
  /// True when `finish` gave up waiting for the writer. The journal has then
  /// failed, and how much of it reached the files cannot be known: a reader
  /// should treat its completeness as unknown rather than as merely
  /// incomplete.
  [[nodiscard]] bool writer_abandoned() const noexcept;

  /// Drains the queue, flushes and closes. Idempotent, and bounded by
  /// JournalLimits::finish_timeout. Call it before reporting any result: a
  /// flush that fails must not be discovered after a PASS has been printed.
  ///
  /// If the writer does not finish in time the artifact files are left alone
  /// -- the writer may still be inside one -- and the stall is returned as
  /// the failure. Nothing is reported as complete that is not.
  ///
  /// What happens to the process when the writer is genuinely blocked, stated
  /// because a bound on one function is not a bound on a program:
  ///
  ///   * `finish()` returns after `finish_timeout`, having latched the stall.
  ///     The writer is detached, not joined. It holds its own reference to the
  ///     shared state, so it cannot write into a destroyed journal.
  ///   * `~Journal` therefore does not wait for it either.
  ///   * The caller gets a failed journal, which is a failed evidence check,
  ///     which is an ERROR. A blocked sink never yields a verdict.
  ///   * The process then exits normally: a detached thread parked in
  ///     `write(2)` does not hold up `exit()`. Measured on a FIFO nobody
  ///     drains -- exit 0 at ~311 ms against a 300 ms timeout, over sixty
  ///     runs, including runs where the sink starts accepting again while the
  ///     process is tearing down, and under ASan+UBSan+LSan with no report.
  ///
  /// What is NOT claimed: that the detached writer is safe to let run to
  /// completion. If it wakes during static destruction it touches an
  /// `ofstream` while the iostreams machinery is being torn down. Sixty runs
  /// did not provoke it; sixty runs are not a proof. The window is narrow,
  /// it only opens on a journal that has already failed, and closing it needs
  /// a writer that can be cancelled rather than only abandoned.
  [[nodiscard]] std::expected<void, std::string> finish() noexcept;

private:
  struct Impl;
  /// Shared, not unique: an abandoned writer thread keeps its own reference,
  /// so a journal that outlived its `finish` cannot be written into after it
  /// is destroyed.
  std::shared_ptr<Impl> impl_;
};

} // namespace faulthex::trace
