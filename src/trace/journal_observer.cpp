#include "faulthex/trace/journal_observer.hpp"

#include <nlohmann/json.hpp>

namespace faulthex::trace {
namespace {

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

JournalObserver::JournalObserver(Journal &journal, wire::ProxyObserver *next) noexcept
    : journal_(journal), next_(next) {}

void JournalObserver::on_connection_open(wire::ConnectionId connection) {
  nlohmann::json context;
  context["connection"] = static_cast<std::uint64_t>(connection);
  journal_.record("connection_open", context);
  if (next_ != nullptr) {
    next_->on_connection_open(connection);
  }
}

void JournalObserver::on_frame_observed(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::Frame &frame) {
  // The bytes go to the raw stream exactly once, here, where the frame is
  // first seen whole. Every later event about this frame refers back to that
  // span rather than copying the bytes again.
  const Span span = journal_.append_wire(stream_of(direction), frame.bytes);
  nlohmann::json context = base(connection, direction, frame.meta);
  context["wire"] = {{"stream", to_string(stream_of(direction))},
                     {"offset", span.offset},
                     {"length", span.length}};
  journal_.record("frame_observed", context);
  if (next_ != nullptr) {
    next_->on_frame_observed(connection, direction, frame);
  }
}

void JournalObserver::on_fault_decision(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, wire::Decision decision) {
  nlohmann::json context = base(connection, direction, meta);
  context["decision"] = wire::to_string(decision);
  journal_.record("fault_decision", context);
  if (next_ != nullptr) {
    next_->on_fault_decision(connection, direction, meta, decision);
  }
}

void JournalObserver::on_fault_injected(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, std::string_view bytes) {
  nlohmann::json context = base(connection, direction, meta);
  context["suppressed_bytes"] = bytes.size();
  journal_.record("fault_injected", context);
  if (next_ != nullptr) {
    next_->on_fault_injected(connection, direction, meta, bytes);
  }
}

void JournalObserver::on_frame_enqueued(wire::ConnectionId connection, wire::Direction direction,
                                        const wire::FrameMeta &meta, std::size_t bytes) {
  nlohmann::json context = base(connection, direction, meta);
  context["bytes"] = bytes;
  journal_.record("frame_enqueued", context);
  if (next_ != nullptr) {
    next_->on_frame_enqueued(connection, direction, meta, bytes);
  }
}

void JournalObserver::on_frame_forwarded(wire::ConnectionId connection, wire::Direction direction,
                                         const wire::FrameMeta &meta, std::size_t bytes) {
  nlohmann::json context = base(connection, direction, meta);
  context["bytes"] = bytes;
  // "written" names what actually happened: the local write completed. It is
  // not a claim that the peer application received anything.
  context["written"] = bytes;
  journal_.record("frame_forwarded", context);
  if (next_ != nullptr) {
    next_->on_frame_forwarded(connection, direction, meta, bytes);
  }
}

void JournalObserver::on_frame_write_failed(wire::ConnectionId connection,
                                            wire::Direction direction,
                                            const wire::FrameMeta &meta, std::size_t written,
                                            std::size_t expected, std::string_view reason) {
  nlohmann::json context = base(connection, direction, meta);
  context["written"] = written;
  context["expected"] = expected;
  context["reason"] = reason;
  // The distinction C21 exists for: a frame that went out in part is not a
  // suppressed frame, and the peer's socket holds the difference.
  context["partial"] = written > 0 && written < expected;
  journal_.record("frame_write_failed", context);
  if (next_ != nullptr) {
    next_->on_frame_write_failed(connection, direction, meta, written, expected, reason);
  }
}

void JournalObserver::on_frame_abandoned(wire::ConnectionId connection, wire::Direction direction,
                                         const wire::FrameMeta &meta, std::size_t bytes) {
  nlohmann::json context = base(connection, direction, meta);
  context["bytes"] = bytes;
  context["written"] = 0;
  journal_.record("frame_abandoned", context);
  if (next_ != nullptr) {
    next_->on_frame_abandoned(connection, direction, meta, bytes);
  }
}

void JournalObserver::on_connection_close(wire::ConnectionId connection, wire::CloseReason reason,
                                          std::string_view detail) {
  nlohmann::json context;
  context["connection"] = static_cast<std::uint64_t>(connection);
  context["reason"] = wire::to_string(reason);
  context["detail"] = detail;
  journal_.record("connection_close", context);
  if (next_ != nullptr) {
    next_->on_connection_close(connection, reason, detail);
  }
}

void JournalObserver::on_error(wire::ConnectionId connection, std::string_view detail) {
  nlohmann::json context;
  context["connection"] = static_cast<std::uint64_t>(connection);
  context["detail"] = detail;
  journal_.record("proxy_error", context);
  if (next_ != nullptr) {
    next_->on_error(connection, detail);
  }
}

} // namespace faulthex::trace
