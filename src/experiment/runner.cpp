#include "faulthex/experiment/scenario.hpp"

#include "evidence.hpp"

#include "faulthex/build_info.hpp"
#include "faulthex/chaos/one_shot_fault.hpp"
#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/trace/journal.hpp"
#include "faulthex/trace/journal_observer.hpp"
#include "faulthex/wire/proxy.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace faulthex::experiment {
namespace {

using Clock = std::chrono::steady_clock;
using Records = std::vector<Evidence::Record>;

/// The execution the whole of M0 is built around.
constexpr const char *kExecId = "TRADE-001";
constexpr model::Quantity kLastQty = 40;

std::chrono::milliseconds remaining(Clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
  return left > std::chrono::milliseconds::zero() ? left : std::chrono::milliseconds::zero();
}

model::NewOrder fixture_order() {
  const model::FixtureOrder fixture;
  return model::NewOrder{
      .cl_ord_id = fixture.cl_ord_id,
      .symbol = fixture.symbol,
      .side = fixture.side,
      .order_qty = fixture.order_qty,
      .price = fixture.price,
  };
}

chaos::FaultSpec trade_spec() {
  return chaos::FaultSpec{
      .id = "drop-first-partial-fill",
      .direction = wire::Direction::BrokerToClient,
      .msg_type = "8",
      .exec_type = "F",
      .exec_id = kExecId,
      .cum_qty = kLastQty,
      .require_not_poss_dup = true,
      .max_hits = 1,
  };
}

// ---------------------------------------------------------------------------
// Queries over recorded events
// ---------------------------------------------------------------------------

/// Frame events of one kind, in one direction, optionally of one MsgType.
std::vector<const Evidence::Record *> frames(
    const Records &records,
    std::string_view event_type,
    std::string_view direction,
    std::string_view msg_type = {}) {
  std::vector<const Evidence::Record *> out;
  for (const auto &record : records) {
    if (!is_type(record, event_type) || text(record.context, "direction") != direction) {
      continue;
    }
    if (!msg_type.empty() && text(frame_of(record), "msg_type") != msg_type) {
      continue;
    }
    out.push_back(&record);
  }
  return out;
}

/// Trade reports for one execution, in arrival order.
std::vector<const Evidence::Record *> executions(const Records &records, std::string_view event_type) {
  std::vector<const Evidence::Record *> out;
  for (const auto *record : frames(records, event_type, "b2c", "8")) {
    if (text(frame_of(*record), "exec_id") == kExecId) {
      out.push_back(record);
    }
  }
  return out;
}

std::size_t count_type(const Records &records, std::string_view type) {
  return static_cast<std::size_t>(
      std::ranges::count_if(records, [&](const auto &r) { return is_type(r, type); }));
}

std::vector<std::uint64_t> ids(const std::vector<const Evidence::Record *> &records) {
  std::vector<std::uint64_t> out;
  out.reserve(records.size());
  for (const auto *record : records) {
    out.push_back(record->id);
  }
  return out;
}

std::vector<std::uint64_t> ids_of_type(const Records &records, std::string_view type) {
  std::vector<std::uint64_t> out;
  for (const auto &record : records) {
    if (is_type(record, type)) {
      out.push_back(record.id);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Checklist
// ---------------------------------------------------------------------------

class Checklist {
public:
  void evidence(
      std::string id, std::string statement, bool satisfied, std::string observed,
      std::vector<std::uint64_t> citations = {}) {
    add(CheckKind::evidence, std::move(id), std::move(statement), satisfied, std::move(observed),
        std::move(citations));
  }

  void invariant(
      std::string id, std::string statement, bool satisfied, std::string observed,
      std::vector<std::uint64_t> citations = {}) {
    add(CheckKind::invariant, std::move(id), std::move(statement), satisfied, std::move(observed),
        std::move(citations));
  }

  [[nodiscard]] std::vector<Check> take() { return std::move(checks_); }

private:
  void add(
      CheckKind kind, std::string id, std::string statement, bool satisfied, std::string observed,
      std::vector<std::uint64_t> citations) {
    checks_.push_back(Check{
        .id = std::move(id),
        .kind = kind,
        .statement = std::move(statement),
        .satisfied = satisfied,
        .observed = std::move(observed),
        .evidence = std::move(citations)});
  }

  std::vector<Check> checks_;
};

/// Missing evidence outranks a violated invariant, always.
///
/// A run that could not establish what happened has not proved a violation,
/// however suggestive its numbers are. Reporting it as FAIL would be the
/// false positive this project exists to avoid.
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
// Topology
// ---------------------------------------------------------------------------

/// Broker, relay and client, wired exactly as the integration tests wire them
/// -- the same classes, the same ports, the same relay in the middle. The
/// runner is not a second implementation of the experiment; it is the same
/// one, driven from a binary instead of from Catch2.
class Topology {
public:
  Topology(const std::filesystem::path &out, model::ClientMode mode, wire::FaultPredicate predicate)
      : run_(fixtures::RunDirectory::ExactPath{}, out),
        journal_(out),
        evidence_(journal_),
        observer_(journal_, &evidence_) {
    auto started = fixtures::start_broker(
        run_.broker_store(), run_.broker_log(), dictionary());
    if (!started) {
      throw std::runtime_error(std::format("cannot start the broker: {}", started.error()));
    }
    broker_ = std::move(started->engine);
    broker_port_ = started->port;

    proxy_ = std::make_unique<wire::Proxy>(
        wire::ProxyConfig{}, broker_port_, std::move(predicate), observer_);
    proxy_port_ = proxy_->start();

    client_ = std::make_unique<fixtures::ClientEngine>(
        fixtures::client_settings(
            run_.client_store(), run_.client_log(), dictionary(), proxy_port_),
        mode);
    client_->start();
  }

  ~Topology() { shut_down(); }

  Topology(const Topology &) = delete;
  Topology &operator=(const Topology &) = delete;

  /// Stops the message producers, then the transport they produce through, so
  /// no callback can fire into a half-destroyed relay. Idempotent: the runner
  /// calls it before reading the journal, and the destructor calls it again
  /// on the error paths that never got that far.
  void shut_down() noexcept {
    // The engine stops are not noexcept: they go through QuickFIX's own
    // teardown, which flushes and closes its store and log and throws
    // FIX::IOException when that fails. A throw escaping here would be a
    // terminate -- no checklist, no summary, no exit code anyone can read --
    // on exactly the runs where the disk is the problem. Latching it into the
    // journal makes it an ERROR instead, which is what it is.
    //
    // ~Topology calls this too, so it also runs while unwinding from run()'s
    // catch handler; a throw from there would terminate just as hard.
    const auto quietly = [this](auto stop, const char *what) noexcept {
      try {
        stop();
      } catch (const std::exception &e) {
        journal_.fail(std::format("the {} could not be stopped cleanly: {}", what, e.what()));
      } catch (...) {
        journal_.fail(std::format("the {} could not be stopped cleanly", what));
      }
    };
    if (client_) {
      quietly([this] { client_->stop(); }, "client engine");
    }
    if (broker_) {
      quietly([this] { broker_->stop(); }, "broker engine");
    }
    if (proxy_) {
      proxy_->stop(); // already noexcept
    }
  }

  [[nodiscard]] static std::filesystem::path dictionary() {
    return std::filesystem::path{build_info().fix44_dictionary};
  }

  [[nodiscard]] fixtures::BrokerEngine &broker() noexcept { return *broker_; }
  [[nodiscard]] fixtures::ClientEngine &client() noexcept { return *client_; }
  [[nodiscard]] Evidence &evidence() noexcept { return evidence_; }
  [[nodiscard]] trace::Journal &journal() noexcept { return journal_; }
  [[nodiscard]] std::uint16_t broker_port() const noexcept { return broker_port_; }
  [[nodiscard]] std::uint16_t proxy_port() const noexcept { return proxy_port_; }

private:
  fixtures::RunDirectory run_;
  trace::Journal journal_;
  Evidence evidence_;
  trace::JournalObserver observer_;
  std::unique_ptr<fixtures::BrokerEngine> broker_;
  std::unique_ptr<wire::Proxy> proxy_;
  std::unique_ptr<fixtures::ClientEngine> client_;
  std::uint16_t broker_port_{};
  std::uint16_t proxy_port_{};
};

// ---------------------------------------------------------------------------
// Scenario drivers
// ---------------------------------------------------------------------------

/// What a driver could not get done. Returned rather than thrown: every one
/// of these becomes a failed evidence check, which is an ERROR, and never a
/// verdict about the system under test.
using Progress = std::expected<void, std::string>;

Progress drive_common(Topology &topology, Clock::time_point deadline) {
  auto &broker = topology.broker();
  auto &client = topology.client();
  auto &evidence = topology.evidence();

  if (!client.wait_logon(remaining(deadline)) || !broker.wait_logon(remaining(deadline))) {
    return std::unexpected("the session never logged on");
  }
  evidence.note("session_established", {{"broker_port", topology.broker_port()},
                                        {"proxy_port", topology.proxy_port()}});

  const auto order = fixture_order();
  if (const auto sent = client.send_order(order); !sent) {
    return std::unexpected(std::format("the order was not sent: {}", sent.error()));
  }
  evidence.note("order_sent", {{"cl_ord_id", order.cl_ord_id},
                               {"symbol", order.symbol},
                               {"order_qty", order.order_qty},
                               {"price", order.price.to_string()}});

  if (!broker.wait_order(remaining(deadline))) {
    return std::unexpected("the broker never received the order");
  }
  if (const auto acknowledged = broker.acknowledge(); !acknowledged) {
    return std::unexpected(std::format("the order was not acknowledged: {}", acknowledged.error()));
  }
  if (!client.wait_for(
          [&] { return client.snapshot().order_status == model::OrdStatus::New; },
          remaining(deadline))) {
    return std::unexpected("the acknowledgement never reached the client application");
  }
  evidence.note("order_acknowledged", {{"cl_ord_id", order.cl_ord_id}});
  return {};
}

Progress fill_once(Topology &topology) {
  auto &broker = topology.broker();
  const auto filled = broker.fill(kExecId, kLastQty, model::Price::from_scaled(1000));
  if (!filled) {
    return std::unexpected(std::format("the broker could not execute: {}", filled.error()));
  }
  // The economic execution is in the broker's ledger before the report
  // leaves, so this event marks truth, not a message.
  const auto snapshot = broker.snapshot();
  topology.evidence().note("broker_executed", {{"exec_id", kExecId},
                                               {"last_qty", kLastQty},
                                               {"executed_qty", snapshot.executed_qty},
                                               {"executions", snapshot.applied_execution_count}});
  return {};
}

Progress drive_baseline(Topology &topology, Clock::time_point deadline) {
  if (const auto common = drive_common(topology, deadline); !common) {
    return common;
  }
  if (const auto filled = fill_once(topology); !filled) {
    return filled;
  }
  if (!topology.client().wait_applied(1, remaining(deadline))) {
    return std::unexpected("the client never applied the execution");
  }
  return {};
}

Progress drive_recovery(Topology &topology, Clock::time_point deadline) {
  if (const auto common = drive_common(topology, deadline); !common) {
    return common;
  }
  if (const auto filled = fill_once(topology); !filled) {
    return filled;
  }

  auto &evidence = topology.evidence();
  // Everything after this point is the engines' own doing. The runner sends
  // no ResendRequest, replays no report and resets no sequence number; it
  // only waits for what QuickFIX decides to do.
  if (!evidence.wait_until(
          [](const Records &r) { return count_type(r, "fault_injected") >= 1; }, deadline)) {
    return std::unexpected("the fault never fired, so nothing was lost to recover");
  }
  if (!evidence.wait_until(
          [](const Records &r) { return count_type(r, "connection_open") >= 2; }, deadline)) {
    return std::unexpected("the client never reconnected");
  }
  if (!evidence.wait_until(
          [](const Records &r) { return !frames(r, "frame_observed", "c2b", "2").empty(); },
          deadline)) {
    return std::unexpected("no ResendRequest was ever sent");
  }
  if (!evidence.wait_until(
          [](const Records &r) {
            return std::ranges::any_of(executions(r, "frame_observed"), [](const auto *record) {
              return flag(frame_of(*record), "poss_dup");
            });
          },
          deadline)) {
    return std::unexpected("the execution was never retransmitted");
  }
  if (!topology.client().wait_applied(1, remaining(deadline))) {
    return std::unexpected("the replayed execution never reached the client application");
  }
  return {};
}

Progress drive_duplicate(Topology &topology, Clock::time_point deadline) {
  if (const auto common = drive_common(topology, deadline); !common) {
    return common;
  }
  if (const auto filled = fill_once(topology); !filled) {
    return filled;
  }

  auto &client = topology.client();
  // The first report has to land before the second is sent. Otherwise a
  // client that applied once might simply have received once, and the
  // duplicate would never have been tested at all.
  if (!client.wait_reports(1, remaining(deadline))) {
    return std::unexpected("the first execution report never reached the client application");
  }
  if (const auto repeated = topology.broker().repeat(kExecId); !repeated) {
    return std::unexpected(std::format("the report could not be repeated: {}", repeated.error()));
  }
  topology.evidence().note("execution_reported_again", {{"exec_id", kExecId}});

  if (!client.wait_reports(2, remaining(deadline))) {
    return std::unexpected("the repeated report never reached the client application");
  }
  return {};
}

// ---------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------

/// Nothing was rejected by either engine (deviation C12).
///
/// A Reject(3) or BusinessMessageReject(j) means a message the experiment
/// depends on was refused, and a scenario that quietly ends in rejections can
/// still look tidy from the ledgers' side -- nothing applied twice because
/// nothing arrived at all. Anti-vacuity: the run must have been about the
/// messages it claims to be about.
void check_nothing_was_rejected(Checklist &checks, const Records &records) {
  // The oracle itself lives in evidence.cpp, where it can be tested against a
  // rejection without a scenario that can produce one.
  const auto refused = rejections(records);
  checks.evidence(
      "protocol.nothing_was_rejected",
      "no Reject(35=3) or BusinessMessageReject(35=j) crossed the wire",
      refused.empty(), std::format("rejections observed: {}", refused.size()), ids(refused));
}

/// True when the relay carried everything it decoded, on one connection that
/// was never torn down. Shared by the scenarios that expect a healthy
/// transport, because "the ledgers disagree" means nothing if the wire was
/// dropping messages.
void check_transport_intact(Checklist &checks, const Records &records) {
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded");
  const auto abandoned = count_type(records, "frame_abandoned");
  const auto failed_writes = count_type(records, "frame_write_failed");
  const auto injected = count_type(records, "fault_injected");
  const auto closes = count_type(records, "connection_close");
  const auto errors = count_type(records, "proxy_error");

  checks.evidence(
      "transport.intact",
      "every frame the relay decoded was written downstream, on a connection that stayed up",
      observed == forwarded && abandoned == 0 && failed_writes == 0 && injected == 0 && closes == 0
          && errors == 0,
      std::format(
          "observed={} forwarded={} abandoned={} write_failed={} injected={} closed={} errors={}",
          observed, forwarded, abandoned, failed_writes, injected, closes, errors),
      ids_of_type(records, "connection_open"));
}

void check_client_counted_once(
    Checklist &checks, const model::ClientSnapshot &client, const Records &records) {
  checks.invariant(
      "client.counts_execution_once",
      "the client application counted the execution exactly once",
      client.applied_execution_count == 1 && client.executed_qty == kLastQty,
      std::format(
          "applied={} executed_qty={} leaves_qty={} received_reports={} unique_exec_ids={}",
          client.applied_execution_count, client.executed_qty, client.leaves_qty,
          client.received_trade_report_count, client.unique_exec_ids.size()),
      ids(executions(records, "frame_forwarded")));
}

void check_ledgers_agree(
    Checklist &checks, const model::BrokerSnapshot &broker, const model::ClientSnapshot &client) {
  checks.invariant(
      "ledgers.agree",
      "broker truth and client truth, derived separately, describe the same position",
      broker.executed_qty == client.executed_qty && broker.leaves_qty == client.leaves_qty,
      std::format(
          "broker executed={} leaves={} | client executed={} leaves={}", broker.executed_qty,
          broker.leaves_qty, client.executed_qty, client.leaves_qty));
}

void check_broker_executed_once(
    Checklist &checks, const model::BrokerSnapshot &broker, const Records &records) {
  checks.invariant(
      "broker.executes_once",
      "the broker executed once, however many times it described the execution",
      broker.applied_execution_count == 1 && broker.executed_qty == kLastQty,
      std::format(
          "executions={} executed_qty={} exec_ids={}", broker.applied_execution_count,
          broker.executed_qty, broker.unique_exec_ids.size()),
      ids_of_type(records, "broker_executed"));
}

void build_baseline_checks(
    Checklist &checks, const Records &records, const model::BrokerSnapshot &broker,
    const model::ClientSnapshot &client) {
  const auto orders = frames(records, "frame_forwarded", "c2b", "D");
  checks.evidence(
      "wire.order_delivered", "the order crossed the relay to the broker", orders.size() == 1,
      std::format("NewOrderSingle frames forwarded c2b: {}", orders.size()), ids(orders));

  const auto reports = executions(records, "frame_forwarded");
  checks.evidence(
      "wire.execution_delivered", "the execution report crossed the relay to the client",
      reports.size() == 1, std::format("ExecutionReport({}) frames forwarded b2c: {}", kExecId,
                                       reports.size()),
      ids(reports));

  checks.evidence(
      "application.report_received",
      "the client's FIX engine handed the report to the application",
      client.received_trade_report_count == 1,
      std::format("trade reports delivered: {}", client.received_trade_report_count));

  check_transport_intact(checks, records);
  check_broker_executed_once(checks, broker, records);
  check_client_counted_once(checks, client, records);
  check_ledgers_agree(checks, broker, client);
}

void build_recovery_checks(
    Checklist &checks, const Records &records, const model::BrokerSnapshot &broker,
    const model::ClientSnapshot &client, const std::vector<fixtures::ResentMessage> &resent,
    const fixtures::EngineCounters &broker_counters) {
  // 1. The original existed and was suppressed, in that order.
  const auto injected = frames(records, "fault_injected", "b2c", "8");
  checks.evidence(
      "fault.suppressed_the_original", "the relay suppressed exactly one original execution report",
      injected.size() == 1 && !injected.empty() && text(frame_of(*injected.front()), "exec_id") == kExecId
          && !flag(frame_of(*injected.front()), "poss_dup"),
      std::format("fault_injected events: {}", injected.size()), ids(injected));

  const std::uint64_t lost_seq =
      injected.empty() ? 0 : number(frame_of(*injected.front()), "seq_num");
  const std::uint64_t lost_connection =
      injected.empty() ? 0 : number(injected.front()->context, "connection");

  // 2. Suppressed, not merely decided against: nothing of it was written.
  const auto written_on_first = frames(records, "frame_forwarded", "b2c");
  const bool never_written = std::ranges::none_of(written_on_first, [&](const auto *record) {
    return number(record->context, "connection") == lost_connection
        && number(frame_of(*record), "seq_num") == lost_seq && !flag(frame_of(*record), "poss_dup");
  });
  const auto partial = count_type(records, "frame_write_failed");
  checks.evidence(
      "fault.nothing_was_written",
      "not one byte of the suppressed report was written to the client's socket",
      never_written && partial == 0,
      std::format(
          "connection={} seq={} forwarded_b2c={} partial_writes={}", lost_connection, lost_seq,
          written_on_first.size(), partial));

  // 3. A real disconnect and a real reconnect.
  const auto opens = ids_of_type(records, "connection_open");
  const auto closes = count_type(records, "connection_close");
  checks.evidence(
      "session.reconnected", "the connection was torn down and the client reconnected",
      opens.size() >= 2 && closes >= 1,
      std::format("connections opened={} closed={}", opens.size(), closes), opens);

  // 4. The gap was detected by the client's engine, not by the harness.
  const auto requests = frames(records, "frame_observed", "c2b", "2");
  std::string range_observed = "no ResendRequest";
  const bool covers_the_gap = !requests.empty() && [&] {
    const auto &first = frame_of(*requests.front());
    // Both tags have to be there. `number` reads an absent field as 0, and a
    // ResendRequest carrying neither would then read as "from the beginning,
    // open ended" -- a check that passes without having seen a range at all.
    const auto begin = integer_at(first, "begin_seq_no");
    const auto end = integer_at(first, "end_seq_no");
    range_observed = std::format(
        "BeginSeqNo={} EndSeqNo={}", begin ? std::to_string(*begin) : "absent",
        end ? std::to_string(*end) : "absent");
    if (!begin || !end) {
      return false;
    }
    // EndSeqNo 0 is FIX's open-ended range, which does cover the gap.
    return *begin <= lost_seq && (*end == 0 || *end >= lost_seq);
  }();
  checks.evidence(
      "recovery.resend_requested",
      "the client's FIX engine asked for a range covering the gap; nothing in the fixture "
      "sends admin messages",
      covers_the_gap, std::format("ResendRequest frames: {}, {}", requests.size(), range_observed),
      ids(requests));

  // 5. The broker's engine replayed it from its own store.
  const auto replayed = std::ranges::find_if(resent, [](const fixtures::ResentMessage &message) {
    return message.exec_id == std::optional<std::string>{kExecId};
  });
  checks.evidence(
      "recovery.native_replay",
      "the replay came from QuickFIX's own store, not from anything the fixture sent",
      replayed != resent.end() && replayed->seq_num == lost_seq
          && broker_counters.app_messages_out > broker_counters.app_messages_requested,
      std::format(
          "requested={} sent={} resent={}", broker_counters.app_messages_requested,
          broker_counters.app_messages_out, broker_counters.app_messages_resent));

  // 6. And it looked like a retransmission on the wire.
  const auto replays = executions(records, "frame_observed");
  const auto replay = std::ranges::find_if(replays, [](const auto *record) {
    return flag(frame_of(*record), "poss_dup");
  });
  const bool well_formed = replay != replays.end() && [&] {
    const auto &f = frame_of(**replay);
    return number(f, "seq_num") == lost_seq && !text(f, "orig_sending_time").empty()
        && text(f, "exec_type") == "F" && number(f, "cum_qty") == kLastQty
        && number((*replay)->context, "connection") != lost_connection;
  }();
  checks.evidence(
      "recovery.replay_is_well_formed",
      "the replayed frame carried the original sequence number, PossDupFlag and OrigSendingTime",
      well_formed, std::format("ExecutionReport({}) frames observed b2c: {}", kExecId, replays.size()),
      ids(replays));

  checks.evidence(
      "application.report_received",
      "the client's FIX engine handed the replayed report to the application",
      client.received_trade_report_count == 1,
      std::format("trade reports delivered: {}", client.received_trade_report_count));

  check_broker_executed_once(checks, broker, records);
  check_client_counted_once(checks, client, records);
  check_ledgers_agree(checks, broker, client);
}

void build_duplicate_checks(
    Checklist &checks, const Records &records, const model::BrokerSnapshot &broker,
    const model::ClientSnapshot &client, const fixtures::EngineCounters &broker_counters) {
  const auto reports = executions(records, "frame_observed");
  checks.evidence(
      "wire.execution_reported_twice", "the same execution crossed the relay twice",
      reports.size() == 2, std::format("ExecutionReport({}) frames observed b2c: {}", kExecId,
                                       reports.size()),
      ids(reports));

  // The crux: the second message must be one the session layer has no reason
  // to filter. A repeated MsgSeqNum would be dropped by QuickFIX before the
  // application saw it, and this scenario would be measuring the engine.
  const bool is_a_new_message = reports.size() == 2 && [&] {
    const auto &first = frame_of(*reports.front());
    const auto &second = frame_of(*reports.back());
    return number(second, "seq_num") > number(first, "seq_num") && !flag(first, "poss_dup")
        && !flag(second, "poss_dup");
  }();
  checks.evidence(
      "duplicate.is_a_new_application_message",
      "the repeat carried a new MsgSeqNum and no PossDupFlag, so no session rule could filter it",
      is_a_new_message,
      reports.size() == 2
          ? std::format(
                "seq {} then {}, poss_dup {} then {}", number(frame_of(*reports.front()), "seq_num"),
                number(frame_of(*reports.back()), "seq_num"),
                flag(frame_of(*reports.front()), "poss_dup"),
                flag(frame_of(*reports.back()), "poss_dup"))
          : std::format("reports observed: {}", reports.size()),
      ids(reports));

  checks.evidence(
      "application.report_received_twice",
      "the client's FIX engine handed both reports to the application",
      client.received_trade_report_count == 2,
      std::format("trade reports delivered: {}", client.received_trade_report_count));

  checks.evidence(
      "broker.sent_both_itself",
      "both reports were messages the broker fixture asked for; the engine retransmitted nothing",
      broker_counters.app_messages_resent == 0
          && broker_counters.app_messages_out == broker_counters.app_messages_requested,
      std::format(
          "requested={} sent={} resent={}", broker_counters.app_messages_requested,
          broker_counters.app_messages_out, broker_counters.app_messages_resent));

  check_transport_intact(checks, records);
  check_broker_executed_once(checks, broker, records);
  check_client_counted_once(checks, client, records);
  check_ledgers_agree(checks, broker, client);
}

// ---------------------------------------------------------------------------
// Serialisation
// ---------------------------------------------------------------------------

nlohmann::json to_json(const Check &check) {
  return nlohmann::json{
      {"id", check.id},
      {"kind", to_string(check.kind)},
      {"statement", check.statement},
      {"satisfied", check.satisfied},
      {"observed", check.observed},
      {"evidence", check.evidence}};
}

nlohmann::json to_json(const model::BrokerSnapshot &snapshot) {
  return nlohmann::json{
      {"order_accepted", snapshot.order_accepted},
      {"cl_ord_id", snapshot.cl_ord_id},
      {"order_id", snapshot.order_id},
      {"original_qty", snapshot.original_qty},
      {"executed_qty", snapshot.executed_qty},
      {"leaves_qty", snapshot.leaves_qty},
      {"applied_execution_count", snapshot.applied_execution_count},
      {"unique_exec_ids", snapshot.unique_exec_ids}};
}

nlohmann::json to_json(const model::ClientSnapshot &snapshot) {
  return nlohmann::json{
      {"order_sent", snapshot.order_sent},
      {"cl_ord_id", snapshot.cl_ord_id},
      {"order_id", snapshot.order_id},
      {"original_qty", snapshot.original_qty},
      {"executed_qty", snapshot.executed_qty},
      {"leaves_qty", snapshot.leaves_qty},
      {"applied_execution_count", snapshot.applied_execution_count},
      {"received_trade_report_count", snapshot.received_trade_report_count},
      {"unique_exec_ids", snapshot.unique_exec_ids},
      {"last_reported_cum_qty", snapshot.last_reported_cum_qty}};
}

nlohmann::json manifest(const Options &options, const Topology &topology) {
  const auto &build = build_info();
  return nlohmann::json{
      {"tool", "faulthex"},
      {"version", build.faulthex_version},
      {"scenario", to_string(options.scenario)},
      {"client_mode", model::to_string(options.client_mode)},
      {"timeout_ms", options.timeout.count()},
      // The directory the caller named, as they named it. Where the run's own
      // output went is not something the artifacts can usefully hide, and the
      // caller already knows it.
      {"artifacts", options.out.string()},
      {"ports", {{"broker", topology.broker_port()}, {"proxy", topology.proxy_port()}}},
      {"pins",
       {{"quickfix", build.quickfix_commit},
        {"asio", build.asio_commit},
        {"json", build.json_commit}}},
      {"build", {{"compiler", build.compiler}, {"type", build.build_type}}},
      // The file name, not the path it was staged at. A manifest is written to
      // be handed to someone else as evidence; the build tree it came from is
      // not provenance, it is the author's home directory. Which dictionary
      // was used is already pinned by the QuickFIX commit above.
      {"dictionary", std::filesystem::path{build.fix44_dictionary}.filename().string()}};
}

/// One sentence that matches the status exactly. Never softer than the
/// verdict: a FAIL that reads like a warning is how a violation gets ignored.
std::string summarise(Status status, const std::vector<Check> &checks, Scenario scenario) {
  switch (status) {
  case Status::pass:
    return std::format("{}: every invariant held", to_string(scenario));
  case Status::fail: {
    const auto violated = std::ranges::find_if(checks, [](const Check &c) {
      return c.kind == CheckKind::invariant && !c.satisfied;
    });
    if (violated == checks.end()) {
      // classify() cannot produce FAIL without one, but a summary that
      // crashed while explaining a failure would be the worst of both.
      return std::format("{}: a business invariant was violated", to_string(scenario));
    }
    return std::format(
        "{}: invariant {} does not hold -- expected that {}; observed {}", to_string(scenario),
        violated->id, violated->statement, violated->observed);
  }
  case Status::error: {
    const auto missing = std::ranges::find_if(checks, [](const Check &c) {
      return c.kind == CheckKind::evidence && !c.satisfied;
    });
    if (missing == checks.end()) {
      return std::format("{}: the experiment could not be completed", to_string(scenario));
    }
    return std::format(
        "{}: no verdict -- could not establish that {}; observed {}", to_string(scenario),
        missing->statement, missing->observed);
  }
  }
  return "unknown status";
}

} // namespace

std::string_view to_string(Scenario scenario) noexcept {
  switch (scenario) {
  case Scenario::baseline:  return "baseline";
  case Scenario::recovery:  return "recovery";
  case Scenario::duplicate: return "duplicate";
  }
  return "unknown";
}

std::optional<Scenario> parse_scenario(std::string_view name) noexcept {
  if (name == "baseline") { return Scenario::baseline; }
  if (name == "recovery") { return Scenario::recovery; }
  if (name == "duplicate") { return Scenario::duplicate; }
  return std::nullopt;
}

std::string_view to_string(Status status) noexcept {
  switch (status) {
  case Status::pass:  return "pass";
  case Status::fail:  return "fail";
  case Status::error: return "error";
  }
  return "unknown";
}

std::string_view to_string(CheckKind kind) noexcept {
  return kind == CheckKind::evidence ? "evidence" : "invariant";
}

Outcome run(const Options &options) noexcept try {
  const auto deadline = Clock::now() + options.timeout;

  auto fault = std::make_unique<chaos::OneShotFault>(trade_spec());
  wire::FaultPredicate predicate;
  if (options.scenario == Scenario::recovery) {
    fault->arm();
    predicate = fault->as_predicate();
  }

  Topology topology{options.out, options.client_mode, std::move(predicate)};

  Progress progress;
  switch (options.scenario) {
  case Scenario::baseline:  progress = drive_baseline(topology, deadline); break;
  case Scenario::recovery:  progress = drive_recovery(topology, deadline); break;
  case Scenario::duplicate: progress = drive_duplicate(topology, deadline); break;
  }

  // Read both ledgers before anything is torn down, then stop the engines so
  // no further callback can reach the journal.
  const auto broker_snapshot = topology.broker().snapshot();
  const auto client_snapshot = topology.client().snapshot();
  const auto broker_counters = topology.broker().counters();
  const auto broker_errors = topology.broker().errors();
  const auto client_errors = topology.client().errors();
  const auto resent = topology.broker().resent();

  topology.evidence().note("broker_ledger", to_json(broker_snapshot));
  topology.evidence().note("client_ledger", to_json(client_snapshot));
  // Marks the end of the scenario. Tearing the topology down closes the
  // relay's connection, and that close is the runner's own doing -- counting
  // it as something the scenario observed would make every healthy run look
  // like a disconnection.
  const auto end_of_scenario =
      topology.evidence().note("scenario_complete", {{"scenario", to_string(options.scenario)}});
  topology.shut_down();

  const auto records = topology.evidence().records();
  const Records during = before(records, end_of_scenario);

  Checklist checks;
  checks.evidence(
      "experiment.completed", "the scenario ran to completion within its deadline",
      progress.has_value(), progress ? "completed" : progress.error());

  if (progress) {
    switch (options.scenario) {
    case Scenario::baseline:
      build_baseline_checks(checks, during, broker_snapshot, client_snapshot);
      break;
    case Scenario::recovery:
      build_recovery_checks(
          checks, during, broker_snapshot, client_snapshot, resent, broker_counters);
      break;
    case Scenario::duplicate:
      build_duplicate_checks(checks, during, broker_snapshot, client_snapshot, broker_counters);
      break;
    }
  }

  check_nothing_was_rejected(checks, during);
  checks.evidence(
      "evidence.complete", "the run's events were kept whole, not truncated by a memory bound",
      !topology.evidence().truncated(),
      std::format("{} events kept", records.size()));
  checks.evidence(
      "engines.reported_no_errors", "neither FIX engine rejected or failed to parse anything",
      broker_errors.empty() && client_errors.empty(),
      std::format("broker errors={} client errors={}", broker_errors.size(), client_errors.size()));

  // The journal is checked last and counts as evidence like anything else.
  // An artifact that failed to write is a run with no proof, whatever the
  // ledgers happen to say.
  const auto finished = topology.journal().finish();
  checks.evidence(
      "journal.complete", "every evidence event was written to the run's artifacts",
      finished.has_value(),
      finished ? std::format("{} events recorded", topology.journal().events_recorded())
               : finished.error());

  Outcome outcome;
  outcome.checks = checks.take();
  outcome.status = classify(outcome.checks);
  outcome.summary = summarise(outcome.status, outcome.checks, options.scenario);
  outcome.artifacts = options.out;

  nlohmann::json summary{
      {"status", to_string(outcome.status)},
      {"summary", outcome.summary},
      {"scenario", to_string(options.scenario)},
      {"client_mode", model::to_string(options.client_mode)},
      {"events_recorded", topology.journal().events_recorded()},
      {"broker_ledger", to_json(broker_snapshot)},
      {"client_ledger", to_json(client_snapshot)},
      {"checks", nlohmann::json::array()}};
  for (const auto &check : outcome.checks) {
    summary["checks"].push_back(to_json(check));
  }

  // The terminal and the artifact must say the same thing, so a failure to
  // write the artifact changes the verdict rather than being noted beside it.
  for (const auto &[name, document] :
       {std::pair{"manifest.json", manifest(options, topology)}, std::pair{"summary.json", summary}}) {
    if (const auto written = topology.journal().write_json(name, document); !written) {
      // The checklist has to agree with the verdict. Without this the terminal
      // prints a clean sheet of [ok] lines and then an ERROR, and a reader
      // scanning the checks sees nothing wrong. There is no satisfied twin of
      // this check on the happy path: a check claiming its own file was
      // written, inside that file, proves nothing.
      Check unrecorded;
      unrecorded.id = "result.recorded";
      unrecorded.kind = CheckKind::evidence;
      unrecorded.statement = "the run's verdict and manifest were written to its artifacts";
      unrecorded.satisfied = false;
      unrecorded.observed = written.error();
      outcome.checks.push_back(std::move(unrecorded));
      outcome.status = Status::error;
      outcome.summary = std::format("the result could not be recorded: {}", written.error());
      return outcome;
    }
  }
  return outcome;
} catch (const std::exception &e) {
  return Outcome{
      .status = Status::error,
      .summary = std::format("the experiment could not be set up: {}", e.what()),
      .checks = {},
      .artifacts = options.out};
} catch (...) {
  return Outcome{
      .status = Status::error,
      .summary = "the experiment could not be set up",
      .checks = {},
      .artifacts = options.out};
}

} // namespace faulthex::experiment
