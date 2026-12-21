#pragma once

// The experiment's view of its own journal.
//
// Checks are evaluated against the events that were recorded, not against
// the live objects that produced them. That is deliberate: a check that reads
// the artifact's content cannot pass on evidence the artifact never received,
// so "the test passed" and "the evidence exists" stop being separate claims.

#include "faulthex/trace/journal.hpp"
#include "faulthex/trace/journal_observer.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::experiment {

class Evidence final : public trace::JournalListener {
public:
  struct Record {
    std::uint64_t id{};
    std::string type;
    nlohmann::json context;
  };

  /// Backstop on how many events are held in memory.
  ///
  /// Looser than the journal's own byte budget, which latches first for any
  /// plausible run, so this is what stops a flood the journal would have
  /// accepted from growing the heap without limit. Reaching it is latched as
  /// a journal failure: truncated evidence must not produce a verdict.
  static constexpr std::size_t kMaxRecords = 50'000;

  explicit Evidence(trace::Journal &journal) noexcept : journal_(journal) {}

  /// Records an experiment-level event -- something the runner knows that the
  /// relay cannot see, such as an execution reaching the client's ledger.
  std::uint64_t note(std::string_view type, nlohmann::json context);

  void on_journal_event(
      std::uint64_t id, std::string_view type, const nlohmann::json &context) override;

  /// Blocks until a predicate over the recorded events holds, or the deadline
  /// passes. The predicate is handed the records with the lock already held.
  template <typename Pred>
  [[nodiscard]] bool wait_until(Pred pred, std::chrono::steady_clock::time_point deadline) const {
    std::unique_lock lock(mutex_);
    return condition_.wait_until(lock, deadline, [&] { return pred(records_); });
  }

  [[nodiscard]] std::vector<Record> records() const {
    const std::lock_guard lock(mutex_);
    return records_;
  }

  /// True once the bound was reached and events stopped being kept.
  [[nodiscard]] bool truncated() const noexcept {
    const std::lock_guard lock(mutex_);
    return truncated_;
  }

private:
  void store(std::uint64_t id, std::string_view type, const nlohmann::json &context);

  trace::Journal &journal_;
  mutable std::mutex mutex_;
  mutable std::condition_variable condition_;
  std::vector<Record> records_;
  bool truncated_{false};
};

/// Reading helpers over recorded events. They never throw on a missing or
/// mistyped field; an event that does not carry what is asked for simply does
/// not match, which keeps a malformed journal from being read as a pass.
[[nodiscard]] bool is_type(const Evidence::Record &record, std::string_view type) noexcept;
[[nodiscard]] std::string text(const nlohmann::json &object, std::string_view key);
[[nodiscard]] std::uint64_t number(const nlohmann::json &object, std::string_view key);
/// The value of an integer field, or nothing when the field is absent or is
/// not a non-negative integer. `number` collapses both of those onto 0, which
/// is fine for a count and wrong for a field whose 0 means something -- FIX
/// writes an open-ended EndSeqNo as 0, and a check cannot tell that apart
/// from a tag the frame never carried.
[[nodiscard]] std::optional<std::uint64_t> integer_at(
    const nlohmann::json &object, std::string_view key);
[[nodiscard]] bool flag(const nlohmann::json &object, std::string_view key);
/// The "frame" sub-object of a frame event, or an empty object.
[[nodiscard]] const nlohmann::json &frame_of(const Evidence::Record &record);

/// Frame events of one kind, in one direction, optionally of one MsgType.
///
/// These queries live beside the readers above rather than in the runner so
/// that the checks built on them can be exercised against a written-down
/// sequence of events, with no scenario and no sockets.
[[nodiscard]] std::vector<const Evidence::Record *> frames(
    const std::vector<Evidence::Record> &records, std::string_view event_type,
    std::string_view direction, std::string_view msg_type = {});

/// Frame events of one kind, b2c, that describe one execution.
[[nodiscard]] std::vector<const Evidence::Record *> executions(
    const std::vector<Evidence::Record> &records, std::string_view event_type,
    std::string_view exec_id);

[[nodiscard]] std::size_t count_type(
    const std::vector<Evidence::Record> &records, std::string_view type);

[[nodiscard]] std::vector<std::uint64_t> ids(const std::vector<const Evidence::Record *> &records);

[[nodiscard]] std::vector<std::uint64_t> ids_of_type(
    const std::vector<Evidence::Record> &records, std::string_view type);

/// The records of events that were observed before `marker`, by event id.
///
/// Cutting by id rather than by position in the vector is load-bearing. An
/// event id is allocated under the journal's lock, so ids order observations
/// exactly; the order records arrive in memory does not, because a thread can
/// be handed its id and then be preempted before it stores the record. A cut
/// by position therefore drops events that happened before the marker -- and
/// the events most likely to be dropped are the ones the relay emits under
/// load: a failed write, a proxy error, a rejection. Dropping one of those
/// turns an ERROR into a PASS.
[[nodiscard]] std::vector<Evidence::Record> before(
    const std::vector<Evidence::Record> &records, std::uint64_t marker);

/// The observed frames that mean a FIX engine refused something: Reject(35=3)
/// and BusinessMessageReject(35=j). This is the oracle behind the
/// `protocol.nothing_was_rejected` check (deviation C12).
///
/// It lives here, apart from the runner, so its sensitivity can be tested
/// against a rejection directly. No M0 scenario can provoke one end to end,
/// so there is no whole-run positive control to lean on; what can be pinned
/// is that the oracle does see a rejection when one is in the record, and
/// does not see one anywhere else. The other half of that claim -- that a
/// real Reject on the wire is recorded with msg_type "3" -- is pinned by the
/// relay's own integration test.
[[nodiscard]] std::vector<const Evidence::Record *> rejections(
    const std::vector<Evidence::Record> &records);

} // namespace faulthex::experiment
