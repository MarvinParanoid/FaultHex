#include "faulthex/trace/journal_observer.hpp"

#include <nlohmann/json.hpp>

namespace faulthex::trace {
namespace {

/// Runs a callback body and converts any escape into a journal failure.
///
/// The relay treats a throwing observer as a diagnosable close, which is
/// right for a predicate that disagreed with a frame and wrong for an
/// allocation that failed: that is a journal problem, and it has to come out
/// as one or the experiment would report a transport event instead.
template <typename Body>
void guarded(Journal &journal, Body body) noexcept {
  try {
    body();
  } catch (const std::exception &e) {
    try {
      journal.fail(std::string{"a relay event could not be recorded: "} + e.what());
    } catch (...) {
    }
  } catch (...) {
    try {
      journal.fail("a relay event could not be recorded");
    } catch (...) {
    }
  }
}

nlohmann::json base(wire::ConnectionId connection, wire::Direction direction,
                    const wire::FrameMeta &meta) {
  nlohmann::json context;
  context["connection"] = static_cast<std::uint64_t>(connection);
  context["direction"] = wire::to_string(direction);
  context["frame"] = describe(meta);
  return context;
}

} // namespace

nlohmann::json describe(const wire::FrameMeta &meta) {
  nlohmann::json frame;
  frame["msg_type"] = meta.msg_type;
  frame["seq_num"] = meta.seq_num;
  frame["poss_dup"] = meta.poss_dup;
  // Optionals are emitted as null rather than omitted: a reader comparing an
  // original with its replay should see which fields a message lacked, not
  // have to infer it from an absent key.
  const auto text = [&frame](const char *name, const std::optional<std::string> &value) {
    if (value.has_value()) {
      frame[name] = *value;
    } else {
      frame[name] = nullptr;
    }
  };
  text("cl_ord_id", meta.cl_ord_id);
  text("exec_id", meta.exec_id);
  text("exec_type", meta.exec_type);
  text("sending_time", meta.sending_time);
  text("orig_sending_time", meta.orig_sending_time);
  if (meta.cum_qty.has_value()) {
    frame["cum_qty"] = *meta.cum_qty;
  } else {
    frame["cum_qty"] = nullptr;
  }
  if (meta.begin_seq_no.has_value()) {
    frame["begin_seq_no"] = *meta.begin_seq_no;
  }
  if (meta.end_seq_no.has_value()) {
    frame["end_seq_no"] = *meta.end_seq_no;
  }
  return frame;
}

Stream stream_of(wire::Direction direction) noexcept {
  return direction == wire::Direction::ClientToBroker ? Stream::client_to_broker
                                                      : Stream::broker_to_client;
}

JournalObserver::JournalObserver(Journal &journal, JournalListener *listener) noexcept
    : journal_(journal), listener_(listener) {}

void JournalObserver::emit(std::string_view type, const nlohmann::json &context) {
  const std::uint64_t id = journal_.record(type, context);
  if (listener_ != nullptr) {
    listener_->on_journal_event(id, type, context);
  }
}

void JournalObserver::on_connection_open(wire::ConnectionId connection) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context;
    context["connection"] = static_cast<std::uint64_t>(connection);
    emit("connection_open", context);
  });
}

void JournalObserver::on_frame_observed(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::Frame &frame) noexcept {
  guarded(journal_, [&] {
    // The bytes go to the raw stream exactly once, here, where the frame is
    // first seen whole. Every later event about this frame refers back to that
    // span rather than copying the bytes again.
    const Span span = journal_.append_wire(stream_of(direction), frame.bytes);
    nlohmann::json context = base(connection, direction, frame.meta);
    context["wire"] = {{"stream", to_string(stream_of(direction))},
                       {"offset", span.offset},
                       {"length", span.length}};
    emit("frame_observed", context);
  });
}

void JournalObserver::on_fault_decision(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, wire::Decision decision) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["decision"] = wire::to_string(decision);
    emit("fault_decision", context);
  });
}

void JournalObserver::on_fault_injected(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, std::string_view bytes) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["suppressed_bytes"] = bytes.size();
    emit("fault_injected", context);
  });
}

void JournalObserver::on_frame_enqueued(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, std::size_t bytes) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["bytes"] = bytes;
    emit("frame_enqueued", context);
  });
}

void JournalObserver::on_frame_forwarded(wire::ConnectionId connection, wire::Direction direction,
                                         const wire::FrameMeta &meta, std::size_t bytes) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["bytes"] = bytes;
    // "written" names what actually happened: the local write completed. It is
    // not a claim that the peer application received anything.
    context["written"] = bytes;
    emit("frame_forwarded", context);
  });
}

void JournalObserver::on_frame_write_failed(wire::ConnectionId connection,
                                            wire::Direction direction,
                                            const wire::FrameMeta &meta, std::size_t written,
                                            std::size_t expected, std::string_view reason) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["written"] = written;
    context["expected"] = expected;
    context["reason"] = reason;
    // The distinction C21 exists for: a frame that went out in part is not a
    // suppressed frame, and the peer's socket holds the difference.
    context["partial"] = written > 0 && written < expected;
    emit("frame_write_failed", context);
  });
}

void JournalObserver::on_frame_abandoned(wire::ConnectionId connection, wire::Direction direction,
                                         const wire::FrameMeta &meta, std::size_t bytes) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context = base(connection, direction, meta);
    context["bytes"] = bytes;
    context["written"] = 0;
    emit("frame_abandoned", context);
  });
}

void JournalObserver::on_connection_close(wire::ConnectionId connection, wire::CloseReason reason,
                                          std::string_view detail) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context;
    context["connection"] = static_cast<std::uint64_t>(connection);
    context["reason"] = wire::to_string(reason);
    context["detail"] = detail;
    emit("connection_close", context);
  });
}

void JournalObserver::on_error(wire::ConnectionId connection, std::string_view detail) noexcept {
  guarded(journal_, [&] {
    nlohmann::json context;
    context["connection"] = static_cast<std::uint64_t>(connection);
    context["detail"] = detail;
    emit("proxy_error", context);
  });
}

} // namespace faulthex::trace
