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

#include <nlohmann/json_fwd.hpp>

namespace faulthex::trace {

/// Journal-shaped description of a frame, used by every event that mentions
/// one. Kept in one function so the original and its replay are described by
/// the same fields and can be compared without special cases.
[[nodiscard]] nlohmann::json describe(const wire::FrameMeta &meta);

[[nodiscard]] Stream stream_of(wire::Direction direction) noexcept;

/// Records every relay event into a Journal, then forwards the call to an
/// optional next observer.
///
/// Chaining matters for test discipline: the experiment's own assertions read
/// a separate in-memory observer, so a journal that silently recorded nothing
/// cannot make the assertions pass, and assertions that pass cannot by
/// themselves vouch for the artifact.
class JournalObserver final : public wire::ProxyObserver {
public:
  explicit JournalObserver(Journal &journal, wire::ProxyObserver *next = nullptr) noexcept;

  void on_connection_open(wire::ConnectionId connection) override;
  void on_frame_observed(wire::ConnectionId, wire::Direction, const wire::Frame &) override;
  void on_fault_decision(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         wire::Decision) override;
  void on_fault_injected(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         std::string_view bytes) override;
  void on_frame_enqueued(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                         std::size_t bytes) override;
  void on_frame_forwarded(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                          std::size_t bytes) override;
  void on_frame_write_failed(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                             std::size_t written, std::size_t expected,
                             std::string_view reason) override;
  void on_frame_abandoned(wire::ConnectionId, wire::Direction, const wire::FrameMeta &,
                          std::size_t bytes) override;
  void on_connection_close(wire::ConnectionId, wire::CloseReason, std::string_view detail) override;
  void on_error(wire::ConnectionId, std::string_view detail) override;

private:
  Journal &journal_;
  wire::ProxyObserver *next_;
};

} // namespace faulthex::trace
