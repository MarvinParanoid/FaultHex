#include "checks.hpp"

#include <algorithm>
#include <format>
#include <optional>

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

} // namespace

Status classify(const std::vector<Check> &checks) noexcept {
  const bool evidence_missing = std::ranges::any_of(checks, [](const Check &c) {
    return c.kind == CheckKind::evidence && !c.satisfied;
  });
  if (evidence_missing) {
    return Status::error;
  }
  const bool violated = std::ranges::any_of(checks, [](const Check &c) {
    return c.kind == CheckKind::invariant && !c.satisfied;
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
    std::uint64_t cum_qty) {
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
  std::uint64_t new_connection = 0;
  std::uint64_t reopened_at = 0;
  for (const auto &record : records) {
    if (!is_type(record, "connection_open") || !closed_by_the_fault || record.id <= lost_close->id) {
      continue;
    }
    if (number(record.context, "connection") != lost_connection) {
      new_connection = number(record.context, "connection");
      reopened_at = record.id;
      break;
    }
  }
  out.session_reconnected = {
      .held = closed_by_the_fault && new_connection != 0,
      .observed = std::format(
          "connection {} closed: {}; reconnected as {}", lost_connection,
          lost_close == nullptr ? "never" : text(lost_close->context, "reason"),
          new_connection == 0 ? "never" : std::to_string(new_connection)),
      .evidence = ids_of_type(records, "connection_open")};
  if (new_connection == 0) {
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
    if (qualifying != nullptr || record->id <= reopened_at || connection != new_connection) {
      continue;
    }
    // EndSeqNo 0 is FIX's open-ended range, which does cover the gap.
    if (begin && end && *begin <= lost_seq && (*end == 0 || *end >= lost_seq)) {
      qualifying = record;
    }
  }
  out.resend_requested = {
      .held = qualifying != nullptr,
      .observed = std::format(
          "ResendRequests: {} ({}); gap at seq {} on connection {}", requests.size(),
          ranges.empty() ? "none" : ranges, lost_seq, new_connection),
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
  // about whether the client could have received it.
  const auto delivered = executions(records, "frame_forwarded", exec_id);
  const auto written = std::ranges::find_if(delivered, [&](const auto *record) {
    return record->id > replay->id && number(record->context, "connection") == new_connection
        && number(frame_of(*record), "seq_num") == lost_seq;
  });
  out.replay_was_delivered = Finding{
      .held = written != delivered.end(),
      .observed = std::format(
          "ExecutionReport({}) frames forwarded b2c: {}; the retransmission was {}", exec_id,
          delivered.size(), written != delivered.end() ? "written downstream" : "never written"),
      .evidence = ids(delivered)};
  return out;
}

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

Finding evaluate_transport_intact(const std::vector<Evidence::Record> &records) {
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded");
  const auto abandoned = count_type(records, "frame_abandoned");
  const auto failed_writes = count_type(records, "frame_write_failed");
  const auto injected = count_type(records, "fault_injected");
  const auto closes = count_type(records, "connection_close");
  const auto errors = count_type(records, "proxy_error");
  return {
      .held = observed == forwarded && abandoned == 0 && failed_writes == 0 && injected == 0
          && closes == 0 && errors == 0,
      .observed = std::format(
          "observed={} forwarded={} abandoned={} write_failed={} injected={} closed={} errors={}",
          observed, forwarded, abandoned, failed_writes, injected, closes, errors),
      .evidence = ids_of_type(records, "connection_open")};
}

Finding evaluate_only_expected_disruption(const std::vector<Evidence::Record> &records) {
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded");
  const auto abandoned = count_type(records, "frame_abandoned");
  const auto failed_writes = count_type(records, "frame_write_failed");
  const auto injected = count_type(records, "fault_injected");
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
  const bool only_the_fault = reasons.size() == 1 && reasons.front() == "fault_injected";
  // Every decoded frame was either written downstream or is the one that was
  // deliberately suppressed. Nothing else went missing.
  const bool all_accounted_for = observed == forwarded + injected;

  return {
      .held = injected == 1 && only_the_fault && all_accounted_for && abandoned == 0
          && failed_writes == 0 && errors == 0,
      .observed = std::format(
          "observed={} forwarded={} suppressed={} abandoned={} write_failed={} errors={} "
          "closes=[{}]",
          observed, forwarded, injected, abandoned, failed_writes, errors, list(reasons)),
      .evidence = ids_of_type(records, "connection_close")};
}

} // namespace faulthex::experiment
