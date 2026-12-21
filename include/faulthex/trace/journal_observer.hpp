#pragma once

// The adapter that turns relay events into journal entries.
//
// It is the only place that knows both `wire` and `trace`, and the dependency
// points one way: `wire` does not know a journal can exist. The adapter adds
// no interpretation -- it records the stage the relay reported, under the name
// the relay used for it. Deciding what those stages mean for an experiment is
// somebody else's job.

#include "faulthex/trace/journal.hpp"
#include "faulthex/wire/proxy.hpp"

#include <cstdint>

#include <nlohmann/json_fwd.hpp>

namespace faulthex::trace {

/// Journal-shaped description of a frame, used by every event that mentions
/// one. Kept in one function so the original and its replay are described by
/// the same fields and can be compared without special cases.
[[nodiscard]] nlohmann::json describe(const wire::FrameMeta &meta);

[[nodiscard]] Stream stream_of(wire::Direction direction) noexcept;

/// Receives each event as it is journalled, with the id it was given.
///
/// This is how a caller cites the exact artifact line that evidences a claim.
/// It is handed the recorded context rather than the relay's arguments on
/// purpose: a consumer that reads the journal's own content cannot assert
/// something the artifact does not actually say.
///
/// Called on whatever thread recorded the event -- for relay events, the
/// proxy's io thread. Implementations must not block. A throw is caught by
/// JournalObserver and latched as a journal failure, so it ends the
/// experiment with an ERROR rather than reaching the relay.
class JournalListener {
public:
  JournalListener() = default;
  JournalListener(const JournalListener &) = delete;
  JournalListener &operator=(const JournalListener &) = delete;
  JournalListener(JournalListener &&) = delete;
  JournalListener &operator=(JournalListener &&) = delete;
  virtual ~JournalListener() = default;

  virtual void on_journal_event(
      std::uint64_t event_id, std::string_view type, const nlohmann::json &context) = 0;
};

/// Records every relay event into a Journal and tells an optional listener
/// what id each one got.
///
/// The listener seam matters for test discipline: an experiment that decides
/// its verdict from the journalled events cannot pass on evidence that never
/// reached the artifact.
///
/// Nothing here throws. The relay would survive it -- a throwing observer is
/// a diagnosable close (deviation C20) -- but a close is a transport event,
/// and an allocation failure while building an event is not. It is recorded
/// as what it is: a journal failure, which the experiment must then report.
class JournalObserver final : public wire::ProxyObserver {
public:
  explicit JournalObserver(Journal &journal, JournalListener *listener = nullptr) noexcept;

  void on_connection_open(wire::ConnectionId connection) noexcept override;
  void on_frame_observed(wire::ConnectionId, wire::Direction, const wire::Frame &) noexcept override;
  void on_fault_decision(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         wire::Decision) noexcept override;
  void on_fault_injected(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         std::string_view bytes) noexcept override;
  void on_frame_enqueued(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         std::size_t bytes) noexcept override;
  void on_frame_forwarded(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                          std::size_t bytes) noexcept override;
  void on_frame_write_failed(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                             std::size_t written, std::size_t expected,
                             std::string_view reason) noexcept override;
  void on_frame_abandoned(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                          std::size_t bytes) noexcept override;
  void on_connection_close(wire::ConnectionId, wire::CloseReason, std::string_view detail) noexcept override;
  void on_error(wire::ConnectionId, std::string_view detail) noexcept override;

private:
  /// Records one event and passes its id to the listener. The listener sees
  /// the event before the next relay callback arrives, so ids stay in the
  /// same order as the events they name.
  void emit(std::string_view type, const nlohmann::json &context);

  Journal &journal_;
  JournalListener *listener_;
};

} // namespace faulthex::trace
