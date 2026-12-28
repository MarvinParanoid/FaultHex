#include "checks.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <string>

namespace faulthex::experiment {
namespace {

std::string list(const std::vector<std::string> &values) {
  std::string out;
  for (const auto &value : values) {
    if (!out.empty()) {
      out += ",";
    }
    out += value;
  }
  return out.empty() ? "none" : out;
}

std::vector<std::string> sorted(std::vector<std::string> values) {
  std::ranges::sort(values);
  return values;
}

/// The close events of one connection, in id order.
std::vector<const Evidence::Record *> closes_of(
    const std::vector<Evidence::Record> &records, std::uint64_t connection) {
  std::vector<const Evidence::Record *> out;
  for (const auto &record : records) {
    if (is_type(record, "connection_close") && number(record.context, "connection") == connection) {
      out.push_back(&record);
    }
  }
  return out;
}

// What the journal says became of each frame decoded during the scenario.
//
// The relay gives every decoded frame exactly one ending: forwarded, write
// failed, abandoned, or -- for the one the fault takes -- injected. Totals
// cannot hold anyone to that. A frame that ended twice balances one that never
// ended, and two endings that contradict each other say nothing true about the
// frame, whichever was recorded first. So each frame is accounted for on its
// own, and the judgement is made from counts, never from the order in which
// endings happened to be recorded.
//
// The scenario can end while the relay is still writing a frame that followed
// its last effect -- the GapFill after a resend, or the replay itself -- and
// that frame went somewhere. Its ending is recorded after the end, and is read
// from `after_end`. Nothing else there is: frames decoded after the end belong
// to the runner's teardown.
//
// A frame is known by its connection, direction and decoded metadata. Nothing
// makes that unique -- FIX repeats a sequence number on a PossDup resend, and
// SendingTime is to the millisecond -- so uniqueness is checked rather than
// assumed. Endings that two decoded frames could both claim prove neither.
//
// The transport checks and the recovery chain read a frame's ending from this
// one account, so a late write means the same thing to both.

bool is_ending(const Evidence::Record &record) noexcept {
  return is_type(record, "frame_forwarded") || is_type(record, "frame_abandoned")
      || is_type(record, "frame_write_failed") || is_type(record, "fault_injected");
}

std::string frame_key(const Evidence::Record &record) {
  return std::format("{}|{}|{}", number(record.context, "connection"),
                     text(record.context, "direction"), frame_of(record).dump());
}

struct FrameTrail {
  std::size_t decoded{};       // during the scenario
  std::size_t decoded_after{}; // after it, by the teardown
  std::vector<const Evidence::Record *> endings;       // during the scenario
  std::vector<const Evidence::Record *> endings_after; // after it

  [[nodiscard]] bool ambiguous() const noexcept { return decoded + decoded_after > 1; }
  [[nodiscard]] bool repeated() const noexcept {
    return endings.size() + endings_after.size() > decoded;
  }
};

struct FrameTrails {
  std::map<std::string, FrameTrail> frames;
  std::size_t unmatched{}; ///< endings during the scenario of no frame decoded in it
};

FrameTrails trace_frames(const std::vector<Evidence::Record> &records,
                         const std::vector<Evidence::Record> &after_end) {
  FrameTrails out;
  for (const auto &record : records) {
    if (is_type(record, "frame_observed")) {
      ++out.frames[frame_key(record)].decoded;
    }
  }
  for (const auto &record : after_end) {
    if (is_type(record, "frame_observed")) {
      ++out.frames[frame_key(record)].decoded_after;
    }
  }
  for (const auto &record : records) {
    if (!is_ending(record)) {
      continue;
    }
    const auto it = out.frames.find(frame_key(record));
    if (it == out.frames.end() || it->second.decoded == 0) {
      ++out.unmatched;
    } else {
      it->second.endings.push_back(&record);
    }
  }
  for (const auto &record : after_end) {
    if (!is_ending(record)) {
      continue;
    }
    // An ending of a frame the scenario never decoded is the teardown's own.
    const auto it = out.frames.find(frame_key(record));
    if (it != out.frames.end() && it->second.decoded > 0) {
      it->second.endings_after.push_back(&record);
    }
  }
  return out;
}

/// The one ending of a frame decoded during the scenario, wherever it was
/// recorded. Absent when the frame has none, more than one, or shares its
/// identity with another decoded frame.
struct SoleEnding {
  const Evidence::Record *record{};
  bool late{};
};

std::optional<SoleEnding> sole_ending(const FrameTrails &trails, const Evidence::Record &observed) {
  const auto it = trails.frames.find(frame_key(observed));
  if (it == trails.frames.end()) {
    return std::nullopt;
  }
  const FrameTrail &frame = it->second;
  if (frame.decoded != 1 || frame.ambiguous() || frame.repeated()) {
    return std::nullopt;
  }
  if (frame.endings.size() == 1) {
    return SoleEnding{.record = frame.endings.front(), .late = false};
  }
  if (frame.endings_after.size() == 1) {
    return SoleEnding{.record = frame.endings_after.front(), .late = true};
  }
  return std::nullopt;
}

} // namespace

Status classify(const std::vector<Check> &checks) noexcept {
  const bool evidence_missing = std::ranges::any_of(checks, [](const Check &c) {
    return c.kind == CheckKind::evidence && !c.satisfied;
  });
  if (evidence_missing) {
    return Status::error;
  }
  const bool violated = std::ranges::any_of(checks, [](const Check &c) {
    return (c.kind == CheckKind::invariant || c.kind == CheckKind::expectation) && !c.satisfied;
  });
  return violated ? Status::fail : Status::pass;
}

// ---------------------------------------------------------------------------
// Ledgers
// ---------------------------------------------------------------------------

LedgerAgreement compare_ledgers(
    const model::BrokerSnapshot &broker, const model::ClientSnapshot &client) {
  LedgerAgreement out;

  out.quantities.held =
      broker.executed_qty == client.executed_qty && broker.leaves_qty == client.leaves_qty;
  out.quantities.observed = std::format(
      "broker executed={} leaves={} | client executed={} leaves={}", broker.executed_qty,
      broker.leaves_qty, client.executed_qty, client.leaves_qty);

  out.order_identity.held = broker.cl_ord_id == client.cl_ord_id
      && broker.order_id == client.order_id && broker.symbol == client.symbol
      && broker.original_qty == client.original_qty;
  out.order_identity.observed = std::format(
      "broker {}/{} {} qty {} | client {}/{} {} qty {}", broker.cl_ord_id, broker.order_id,
      broker.symbol, broker.original_qty, client.cl_ord_id, client.order_id, client.symbol,
      client.original_qty);

  out.order_status.held = broker.order_status == client.order_status;
  out.order_status.observed = std::format(
      "broker {} | client {}", model::to_string(broker.order_status),
      model::to_string(client.order_status));

  out.execution_ids.held = sorted(broker.unique_exec_ids) == sorted(client.unique_exec_ids);
  out.execution_ids.observed =
      std::format("broker [{}] | client [{}]", list(sorted(broker.unique_exec_ids)),
                  list(sorted(client.unique_exec_ids)));

  out.client_claim.held = client.last_reported_cum_qty == client.executed_qty;
  out.client_claim.observed = std::format(
      "the broker's last claimed CumQty was {}; the client accumulated {} from LastQty",
      client.last_reported_cum_qty, client.executed_qty);

  out.client_accounting.held = client.applied_execution_count == client.unique_exec_ids.size();
  out.client_accounting.observed = std::format(
      "applied={} distinct execution ids={}", client.applied_execution_count,
      client.unique_exec_ids.size());

  return out;
}

// ---------------------------------------------------------------------------
// Recovery
// ---------------------------------------------------------------------------

RecoveryEvidence evaluate_recovery(
    const std::vector<Evidence::Record> &records, std::string_view exec_id,
    std::uint64_t cum_qty, const std::vector<Evidence::Record> &after_end) {
  RecoveryEvidence out;

  // 1. One original was suppressed, and it was the one this run is about.
  const auto injected = frames(records, "fault_injected", "b2c", "8");
  const bool suppressed = injected.size() == 1
      && text(frame_of(*injected.front()), "exec_id") == exec_id
      && !flag(frame_of(*injected.front()), "poss_dup");
  out.suppressed_the_original = {
      .held = suppressed,
      .observed = std::format("fault_injected events for {}: {}", exec_id, injected.size()),
      .evidence = ids(injected)};
  if (!suppressed) {
    // Everything below is stated relative to the suppressed frame. Without
    // one there is nothing to anchor them to, and a chain anchored to
    // defaults is a chain that can be satisfied by an empty journal.
    const std::string unanchored = "no suppressed original to reason from";
    out.nothing_was_written.observed = unanchored;
    out.session_reconnected.observed = unanchored;
    out.resend_requested.observed = unanchored;
    out.native_replay_is_well_formed.observed = unanchored;
    out.replay_was_delivered.observed = unanchored;
    return out;
  }

  const std::uint64_t fault_event = injected.front()->id;
  const std::uint64_t lost_seq = number(frame_of(*injected.front()), "seq_num");
  const std::uint64_t lost_connection = number(injected.front()->context, "connection");
  out.lost_seq = lost_seq;
  out.lost_connection = lost_connection;

  // 2. Suppressed, not merely decided against: nothing of it was written.
  const auto written_b2c = frames(records, "frame_forwarded", "b2c");
  const bool never_written = std::ranges::none_of(written_b2c, [&](const auto *record) {
    return number(record->context, "connection") == lost_connection
        && number(frame_of(*record), "seq_num") == lost_seq && !flag(frame_of(*record), "poss_dup");
  });
  const auto partial = count_type(records, "frame_write_failed");
  out.nothing_was_written = {
      .held = never_written && partial == 0,
      .observed = std::format(
          "connection={} seq={} forwarded_b2c={} partial_writes={}", lost_connection, lost_seq,
          written_b2c.size(), partial),
      .evidence = {}};

  // 3. That connection ended because of the fault, and the client came back
  // on a different one. "Two connections and a close somewhere" is what this
  // used to say, which an unrelated reconnect satisfies just as well.
  const auto lost_closes = closes_of(records, lost_connection);
  const auto *const lost_close = lost_closes.empty() ? nullptr : lost_closes.front();
  const bool closed_by_the_fault = lost_close != nullptr && lost_close->id > fault_event
      && text(lost_close->context, "reason") == "fault_injected";
  // Which connection carried the recovery is not decided here. An initiator
  // can open a connection and drop it before sending anything -- a stillborn
  // attempt shows up as an open and a `peer_eof` close with no frames between
  // them -- and the session then comes up on the next one. Taking the first
  // reopen and demanding the rest of the chain on it would be a strictness
  // the architecture does not promise: in a run out of twenty-five that is
  // exactly what happens, and an experiment that worked perfectly would be
  // reported as one that could not be read. So every connection opened after
  // the close is a candidate, and the ResendRequest below picks one.
  std::map<std::uint64_t, std::uint64_t> reopened; // connection -> when it opened
  std::string reopened_as;
  for (const auto &record : records) {
    if (!is_type(record, "connection_open") || !closed_by_the_fault || record.id <= lost_close->id) {
      continue;
    }
    const auto connection = number(record.context, "connection");
    if (connection != lost_connection && reopened.emplace(connection, record.id).second) {
      if (!reopened_as.empty()) {
        reopened_as += ",";
      }
      reopened_as += std::to_string(connection);
    }
  }
  out.session_reconnected = {
      .held = closed_by_the_fault && !reopened.empty(),
      .observed = std::format(
          "connection {} closed: {}; reconnected as {}", lost_connection,
          lost_close == nullptr ? "never" : text(lost_close->context, "reason"),
          reopened_as.empty() ? "never" : reopened_as),
      .evidence = ids_of_type(records, "connection_open")};
  if (reopened.empty()) {
    const std::string unanchored = "no reconnection to reason from";
    out.resend_requested.observed = unanchored;
    out.native_replay_is_well_formed.observed = unanchored;
    out.replay_was_delivered.observed = unanchored;
    return out;
  }

  // 4. The client's own engine asked for the gap, after losing it, on the
  // connection it reconnected over. A ResendRequest seen before the fault, or
  // on the connection that died, says nothing about this gap -- the previous
  // version took whichever came first and read its range.
  const auto requests = frames(records, "frame_observed", "c2b", "2");
  const Evidence::Record *qualifying = nullptr;
  std::uint64_t new_connection = 0;
  std::string ranges;
  for (const auto *record : requests) {
    // Both tags have to be there. `number` reads an absent field as 0, and a
    // ResendRequest carrying neither would then read as "from the beginning,
    // open ended" -- a range that covers any gap without having been sent.
    const auto begin = integer_at(frame_of(*record), "begin_seq_no");
    const auto end = integer_at(frame_of(*record), "end_seq_no");
    const auto connection = number(record->context, "connection");
    if (!ranges.empty()) {
      ranges += "; ";
    }
    ranges += std::format(
        "conn {} [{},{}]", connection, begin ? std::to_string(*begin) : "absent",
        end ? std::to_string(*end) : "absent");
    const auto opened = reopened.find(connection);
    if (qualifying != nullptr || opened == reopened.end() || record->id <= opened->second) {
      continue;
    }
    // EndSeqNo 0 is FIX's open-ended range, which does cover the gap.
    if (begin && end && *begin <= lost_seq && (*end == 0 || *end >= lost_seq)) {
      qualifying = record;
      new_connection = connection;
    }
  }
  out.resend_requested = {
      .held = qualifying != nullptr,
      .observed = std::format(
          "ResendRequests: {} ({}); gap at seq {}, connections opened after the loss: {}",
          requests.size(), ranges.empty() ? "none" : ranges, lost_seq, reopened_as),
      .evidence = ids(requests)};
  if (qualifying == nullptr) {
    const std::string unanchored = "no request covering the gap to reason from";
    out.native_replay_is_well_formed.observed = unanchored;
    out.replay_was_delivered.observed = unanchored;
    return out;
  }

  // 5. The answer to that request, and it looked like a retransmission.
  const auto replays = executions(records, "frame_observed", exec_id);
  const Evidence::Record *replay = nullptr;
  for (const auto *record : replays) {
    if (record->id > qualifying->id && number(record->context, "connection") == new_connection
        && flag(frame_of(*record), "poss_dup")) {
      replay = record;
      break;
    }
  }
  const bool well_formed = replay != nullptr && [&] {
    const auto &f = frame_of(*replay);
    return number(f, "seq_num") == lost_seq && !text(f, "orig_sending_time").empty()
        && text(f, "exec_type") == "F" && number(f, "cum_qty") == cum_qty;
  }();
  out.native_replay_is_well_formed = {
      .held = well_formed,
      .observed = std::format(
          "ExecutionReport({}) frames observed b2c: {}; retransmission after the request on "
          "connection {}: {}",
          exec_id, replays.size(), new_connection,
          replay == nullptr ? "none" : std::format("seq {}", number(frame_of(*replay), "seq_num"))),
      .evidence = ids(replays)};
  if (!well_formed) {
    out.replay_was_delivered.observed = "no well-formed retransmission to reason from";
    return out;
  }

  // 6. And it was written to the client, not merely seen by the relay. The
  // two are different events for a reason (C18); a check that stops at
  // `frame_observed` has proved the relay decoded the replay and nothing
  // about whether the client could have received it. The replay is the one
  // found above, decoded during the scenario; its single ending may have been
  // recorded after the end, as for any other frame of the scenario (N-1).
  const auto delivered = executions(records, "frame_forwarded", exec_id);
  const auto ending = sole_ending(trace_frames(records, after_end), *replay);
  const bool written = ending && is_type(*ending->record, "frame_forwarded");
  auto evidence = ids(delivered);
  if (written && ending->late) {
    evidence.push_back(ending->record->id);
  }
  out.replay_was_delivered = Finding{
      .held = written,
      .observed = std::format(
          "ExecutionReport({}) frames forwarded b2c: {}; the retransmission was {}", exec_id,
          evidence.size(), written ? "written downstream" : "never written"),
      .evidence = std::move(evidence)};
  return out;
}

// ---------------------------------------------------------------------------
// Delivery of one execution report
// ---------------------------------------------------------------------------

Finding evaluate_execution_delivered(const std::vector<Evidence::Record> &records,
                                     std::string_view exec_id,
                                     const std::vector<Evidence::Record> &after_end) {
  // Written during the scenario: counted as it always was.
  const auto written = executions(records, "frame_forwarded", exec_id);
  auto evidence = ids(written);
  // Decoded during the scenario and written after it ended (W01). The client
  // applying the report is what ends the scenario, and it can do so before the
  // relay's thread records the completion of the write that carried it. Only
  // the frame's one ending counts, read from the same account as the
  // transport checks.
  const FrameTrails trails = trace_frames(records, after_end);
  for (const auto *observed : executions(records, "frame_observed", exec_id)) {
    const auto ending = sole_ending(trails, *observed);
    if (ending && ending->late && is_type(*ending->record, "frame_forwarded")) {
      evidence.push_back(ending->record->id);
    }
  }
  return Finding{
      .held = evidence.size() == 1,
      .observed = std::format("ExecutionReport({}) frames forwarded b2c: {}", exec_id,
                              evidence.size()),
      .evidence = std::move(evidence)};
}

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

namespace {

struct Endings {
  std::size_t forwarded{};
  std::size_t abandoned{};
  std::size_t failed_writes{};
  std::size_t injected{};
};

struct FrameAccounting {
  Endings late;            ///< endings after the end, of frames that had none by then
  std::size_t repeated{};  ///< frames with more than one ending, alike or not
  std::size_t unmatched{}; ///< endings during the scenario of no frame decoded in it
  std::size_t ambiguous{}; ///< identities shared by more than one decoded frame

  [[nodiscard]] bool unambiguous() const noexcept {
    return repeated == 0 && unmatched == 0 && ambiguous == 0;
  }
  /// Empty when there is nothing to say, so a healthy run reads as it always has.
  [[nodiscard]] std::string describe() const {
    if (unambiguous()) {
      return {};
    }
    return std::format(" repeated_endings={} unmatched_endings={} ambiguous_frames={}",
                       repeated, unmatched, ambiguous);
  }
};

FrameAccounting account_for_frames(const std::vector<Evidence::Record> &records,
                                   const std::vector<Evidence::Record> &after_end) {
  const FrameTrails trails = trace_frames(records, after_end);
  FrameAccounting out;
  out.unmatched = trails.unmatched;
  for (const auto &[key, frame] : trails.frames) {
    if (frame.decoded == 0) {
      continue;
    }
    if (frame.ambiguous()) {
      ++out.ambiguous;
      continue;
    }
    if (frame.repeated()) {
      ++out.repeated;
      continue;
    }
    for (const auto *ending : frame.endings_after) {
      if (is_type(*ending, "frame_forwarded")) {
        ++out.late.forwarded;
      } else if (is_type(*ending, "frame_abandoned")) {
        ++out.late.abandoned;
      } else if (is_type(*ending, "frame_write_failed")) {
        ++out.late.failed_writes;
      } else {
        ++out.late.injected;
      }
    }
  }
  return out;
}

} // namespace

Finding evaluate_transport_intact(const std::vector<Evidence::Record> &records,
                                  const std::vector<Evidence::Record> &after_end) {
  const FrameAccounting accounting = account_for_frames(records, after_end);
  const Endings &late = accounting.late;
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded") + late.forwarded;
  const auto abandoned = count_type(records, "frame_abandoned") + late.abandoned;
  const auto failed_writes = count_type(records, "frame_write_failed") + late.failed_writes;
  const auto injected = count_type(records, "fault_injected") + late.injected;
  const auto closes = count_type(records, "connection_close");
  const auto errors = count_type(records, "proxy_error");
  return {
      .held = observed == forwarded && abandoned == 0 && failed_writes == 0 && injected == 0
          && closes == 0 && errors == 0 && accounting.unambiguous(),
      .observed = std::format(
          "observed={} forwarded={} abandoned={} write_failed={} injected={} closed={} errors={}{}",
          observed, forwarded, abandoned, failed_writes, injected, closes, errors,
          accounting.describe()),
      .evidence = ids_of_type(records, "connection_open")};
}

Finding evaluate_only_expected_disruption(const std::vector<Evidence::Record> &records,
                                          const std::vector<Evidence::Record> &after_end) {
  const FrameAccounting accounting = account_for_frames(records, after_end);
  const Endings &late = accounting.late;
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded") + late.forwarded;
  const auto abandoned = count_type(records, "frame_abandoned") + late.abandoned;
  const auto failed_writes = count_type(records, "frame_write_failed") + late.failed_writes;
  const auto injected = count_type(records, "fault_injected") + late.injected;
  const auto errors = count_type(records, "proxy_error");

  // One close, and it is the one the experiment asked for. Any other reason
  // is the test rig failing, which is an ERROR about the run and never a
  // verdict about the system under test.
  std::vector<std::string> reasons;
  for (const auto &record : records) {
    if (is_type(record, "connection_close")) {
      reasons.push_back(text(record.context, "reason"));
    }
  }
  // Exactly one close caused by the fault. Any number of clean ones beside
  // it: an initiator that opens a connection and drops it before sending
  // anything leaves a `peer_eof` behind, and that is how reconnecting
  // sometimes looks rather than something going wrong. What must not appear
  // is a close for any other reason -- io_error, framing_error,
  // resource_limit, callback_error, upstream_connect_failed, replaced -- each
  // of which is the rig failing rather than the system under test. Nothing is
  // lost by allowing `peer_eof`: a clean close that dropped a frame would
  // still break the accounting identity below.
  const auto faults = std::ranges::count(reasons, "fault_injected");
  const bool only_the_fault = faults == 1 && std::ranges::all_of(reasons, [](const auto &r) {
    return r == "fault_injected" || r == "peer_eof";
  });
  // Every decoded frame was either written downstream or is the one that was
  // deliberately suppressed. Nothing else went missing.
  const bool all_accounted_for = observed == forwarded + injected;

  return {
      .held = injected == 1 && only_the_fault && all_accounted_for && abandoned == 0
          && failed_writes == 0 && errors == 0 && accounting.unambiguous(),
      .observed = std::format(
          "observed={} forwarded={} suppressed={} abandoned={} write_failed={} errors={} "
          "closes=[{}]{}",
          observed, forwarded, injected, abandoned, failed_writes, errors, list(reasons),
          accounting.describe()),
      .evidence = ids_of_type(records, "connection_close")};
}

} // namespace faulthex::experiment
