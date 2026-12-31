// The scenario profile's run (M1.1): `faulthex serve --scenario`.
//
// One thread decides everything. QuickFIX callbacks only record what arrived
// and push an event into the EventQueue; the runner takes events one at a
// time by (time, priority, sequence) and acts on each -- binding an order to
// a script, executing a planned step, answering a request -- and nothing is
// sent from a callback or under a lock QuickFIX holds (F-M07).
//
// Business state has one owner: the BrokerLedger in book mode. Each step
// asks the ledger for the report (which computes CumQty, LeavesQty and AvgPx
// itself), checks the report independently before it is sent
// (pre_send_violations), then hands it to the session and records what the
// hand-off can and cannot show.
//
// Timing: a script's first step is due `after_ms` after its order was
// registered; each later step `after_ms` after the previous step actually
// completed. An interval is never shortened to catch up; how late each step
// was is recorded (planned, actual, late_by_ms).

#include "faulthex/serve/runner.hpp"

#include "faulthex/serve/evidence_text.hpp"
#include "faulthex/serve/identity.hpp"
#include "faulthex/serve/lifecycle.hpp"
#include "faulthex/serve/refusal.hpp"
#include "faulthex/serve/replay.hpp"
#include "faulthex/serve/report_check.hpp"
#include "faulthex/serve/request_routing.hpp"
#include "faulthex/serve/scenario.hpp"

#include "experiment/checks.hpp"
#include "endpoint.hpp"
#include "run_support.hpp"

#include "faulthex/build_info.hpp"
#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/event_queue.hpp"
#include "faulthex/trace/journal.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace faulthex::serve {
namespace {

using namespace detail;
using Clock = std::chrono::steady_clock;
using experiment::Check;
using experiment::CheckKind;
using experiment::Status;
using fixtures::EventQueue;
using fixtures::Inbound;
using fixtures::InboundKind;
using fixtures::QueuedEvent;
using nlohmann::json;
using namespace std::chrono_literals;

/// How long the broker waits for its own Logout to be answered when the run
/// is being cut short (stop, timeout); the orderly end uses timeouts.logout.
constexpr auto kLogoutGrace = 10s;
constexpr std::size_t kMaxEventContextBytes = 16 * 1024;
/// Unexpected orders and messages kept in the summary; the rest are counted.
constexpr std::size_t kMaxListed = 64;

/// Timer tags: kind * kTagStride + script index.
constexpr std::uint64_t kTagStride = 1'000'000;
enum class TimerKind : std::uint64_t { step = 1, deadline = 2, end_window = 3, logout_wait = 4, expect_deadline = 5 };
std::uint64_t tag(TimerKind kind, std::size_t script = 0) {
  return static_cast<std::uint64_t>(kind) * kTagStride + script;
}
TimerKind kind_of(std::uint64_t t) { return static_cast<TimerKind>(t / kTagStride); }
std::size_t script_of(std::uint64_t t) { return t % kTagStride; }

/// expectation_failed (M1.2): the script stopped at a client expectation that
/// was decided against the client. It is settled -- the run has its answer
/// for this order -- and its remaining steps are not executed.
enum class ScriptState : std::uint8_t { unbound, running, holding, completed, interrupted, failed, expectation_failed };
std::string_view to_string(ScriptState s) noexcept {
  switch (s) {
  case ScriptState::unbound:            return "unbound";
  case ScriptState::running:            return "running";
  case ScriptState::holding:            return "holding";
  case ScriptState::completed:          return "completed";
  case ScriptState::interrupted:        return "interrupted";
  case ScriptState::failed:             return "failed";
  case ScriptState::expectation_failed: return "expectation_failed";
  }
  return "unknown";
}

/// What became of one `expect` step (M1.2).
///
///   not_reached    the script never got to it
///   waiting        active: the window is open
///   met            the request came, in time, and as expected
///   mismatch       a new request about this order came and was not the one
///                  expected (kind, terms, or reference)
///   premature      a request came before the report that precedes the
///                  expectation was handed to the FIX engine: the client did
///                  not act on what the scenario puts before it (F-M48)
///   not_received   the window passed whole, the session logged on, nothing
///   not_evaluated  the window could not be observed whole (session ended,
///                  run stopped, policy end): no verdict about the client
enum class ExpectResult : std::uint8_t { not_reached, waiting, met, mismatch, premature, not_received, not_evaluated };
std::string_view to_string(ExpectResult r) noexcept {
  switch (r) {
  case ExpectResult::not_reached:   return "not_reached";
  case ExpectResult::waiting:       return "waiting";
  case ExpectResult::met:           return "met";
  case ExpectResult::mismatch:      return "mismatch";
  case ExpectResult::premature:     return "premature";
  case ExpectResult::not_received:  return "not_received";
  case ExpectResult::not_evaluated: return "not_evaluated";
  }
  return "unknown";
}
bool decided_against(ExpectResult r) noexcept {
  return r == ExpectResult::mismatch || r == ExpectResult::premature || r == ExpectResult::not_received;
}

struct ExpectRecord {
  std::size_t step{};
  model::RequestKind request{model::RequestKind::cancel};
  std::int64_t within_ms{};
  std::optional<model::Quantity> qty;
  std::optional<model::Price> limit_px;
  ExpectResult result{ExpectResult::not_reached};
  std::int64_t activated_ms{-1};
  std::int64_t deadline_ms{-1};
  /// From when a request can be the client's answer to this step: the report
  /// before it (F-M48). The window opens a moment later, or after_ms later.
  std::int64_t reacts_from_ms{-1};
  std::int64_t observed_ms{-1};
  bool early{}; ///< the request had arrived before the window opened, and was held
  // The request that decided it, if one did.
  std::optional<std::size_t> request_index;
  std::string observed_request; ///< "cancel" | "replace"
  std::string observed_qty;
  std::string observed_px;
  std::string refers_to;
  std::string route;
  std::vector<std::string> mismatch;
  std::string detail;
  // The order when it was decided.
  model::Quantity order_qty{};
  model::Quantity cum_qty{};
  model::Quantity leaves_qty{};
  std::string ord_status;
  std::string answer; ///< what the broker answered the deciding request
  std::uint64_t event_id{};
};

/// One OrderCancelRequest or OrderCancelReplaceRequest as the run handled it (M1.2).
struct RequestRecord {
  std::size_t index{};
  std::uint64_t event_id{};
  std::int64_t received_ms{};
  std::uint64_t seq_num{};
  char msg_type{'F'};
  std::string cl_ord_id;      ///< through the allow-list
  std::string orig_cl_ord_id; ///< through the allow-list
  bool poss_dup{};
  bool poss_resend{};
  std::optional<std::size_t> script;
  std::string order_id;
  std::string refers_to;
  std::string route;
  /// consumed (met an expectation), held, refused, expectation_failed,
  /// duplicate_delivery, unanswered, not_handled (M1.1 answer)
  std::string decision;
  std::string answer;  ///< order_cancel_reject | business_message_reject | none
  int cxl_rej_reason{-1};
  std::string text;
  std::string hand_off;
  /// The OrigClOrdID (41) of the OrderCancelReject the FIX engine took from
  /// the broker, through the allow-list; none when none was sent.
  std::optional<std::string> sent_orig_cl_ord_id;
  bool cl_ord_id_used{}; ///< its ClOrdID had been used before, with other content
  json cl_ord_id_used_by; ///< the first message under its ClOrdID; null when it is itself the first
};

struct StepRecord {
  std::size_t index{};
  std::int64_t planned_ms{}; ///< since the run started
  std::int64_t actual_ms{};
  std::int64_t late_by_ms{};
  std::string exec_id;
  HandOff hand_off{HandOff::not_attempted};
  std::string detail;
  std::uint64_t event_id{};
  json report;
  /// The broker's business transition for this step: not_attempted (the
  /// step did not reach the ledger), committed or refused. A committed
  /// transition stays committed whatever happens to its report.
  std::string_view transition{"not_attempted"};
  // M1.3. Of a step that sends: what toApp saw of its first transmission and
  // exactly what was sent, kept so that a repeat can be checked against it.
  std::optional<fixtures::SendReceipt> receipt;
  std::optional<model::ExecutionReport> sent_report;
  std::optional<fixtures::CancelReject> cancel_reject;
  // Of a repeat_report step.
  RepeatState repeat{RepeatState::not_reached};
  std::uint64_t source_event_id{};
};

/// F-M29: what became of one sending step, stage by stage. The transition
/// and the report are made together by the ledger; the report is then
/// checked, then submitted to the FIX engine. Delivery to the initiator is
/// never observed by serve, so it is always not_observed.
json stages_json(const StepRecord &r) {
  const bool committed = r.transition == "committed";
  const bool checked = committed && r.hand_off != HandOff::not_attempted;
  return json{{"business_transition", r.transition},
              {"report_constructed", committed},
              {"pre_send", !committed ? json(nullptr) : json(checked ? "passed" : "failed")},
              {"submission", checked ? to_string(r.hand_off) : "not_attempted"},
              {"delivery", "not_observed"}};
}

struct HeldRequest {
  std::size_t request{};     ///< index into the engine's inbound requests
  std::size_t record{};      ///< index into requests_
  Clock::time_point at{};    ///< when it was registered
  RequestFacts facts;
  Routing routing;
};

struct ScriptRun {
  ScriptState state{ScriptState::unbound};
  std::optional<std::size_t> inbound; ///< index into the engine's inbound orders
  model::NewOrder order;
  std::string order_id;
  std::size_t next{};
  Clock::time_point registered{};
  Clock::time_point last_done{};
  std::vector<StepRecord> steps;
  std::uint64_t bound_event{};
  std::string detail;
  // M1.2.
  std::vector<ExpectRecord> expects;          ///< one per expect step, in order
  std::optional<std::size_t> active;          ///< the expect whose window is open
  std::uint64_t expect_timer{};
  std::optional<HeldRequest> held;            ///< a request held for the next expect
  /// The hand-off of this script's latest report or OrderCancelReject to
  /// the FIX engine: the causal boundary of the next expect (F-M48). A
  /// repeat_report never moves it (D-M13-05).
  struct HandOffMark {
    Clock::time_point started;       ///< when the hand-off began
    std::optional<std::size_t> step; ///< the step that sent it; none for an answer to a request
  };
  std::optional<HandOffMark> handoff;
  std::vector<std::string> refused_cl_ord_ids; ///< requests about this order the broker refused
  /// Those of them refused only because another request was open (102=3). A
  /// request that names one is a late link of an overtaken chain: refused as
  /// stale, but no answer to the next expect.
  std::vector<std::string> overtaken_cl_ord_ids;
  std::vector<json> cancel_rejects;           ///< every OrderCancelReject about this order
  /// M1.3: by step, whether a repeat_report names it: only those steps keep
  /// a copy of what they sent.
  std::vector<bool> referenced;
};

class ScenarioRun {
public:
  ScenarioRun(const ServeOptions &options, const ProgressSink &progress)
      : options_(options), scenario_(*options.scenario), progress_(progress),
        journal_(options.out, options.journal_limits), queue_(clock_), scripts_(scenario_.orders.size()) {
    for (std::size_t i = 0; i < scripts_.size(); ++i) {
      const auto &steps = scenario_.orders[i].steps;
      scripts_[i].referenced.assign(steps.size(), false);
      for (const auto &st : steps) {
        if (st.action == Action::repeat_report) {
          scripts_[i].referenced.at(st.repeat_source) = true;
          has_repeats_ = true;
        }
      }
      for (std::size_t k = 0; k < steps.size(); ++k) {
        if (steps[k].action == Action::expect) {
          ExpectRecord record;
          record.step = k;
          record.request = steps[k].request;
          record.within_ms = steps[k].within_ms;
          record.qty = steps[k].expect_qty;
          record.limit_px = steps[k].expect_limit_px;
          scripts_[i].expects.push_back(std::move(record));
          has_expect_ = true;
        }
      }
    }
  }

  ServeOutcome execute();

private:
  void say(std::string_view line) const {
    if (progress_) {
      progress_(line);
    }
  }
  std::uint64_t note(std::string_view type, const json &context) {
    const auto size = context.dump(-1, ' ', false, json::error_handler_t::replace).size();
    if (size > kMaxEventContextBytes) {
      return journal_.record(type, json{{"oversized", true}, {"context_bytes", size}});
    }
    return journal_.record(type, context);
  }
  void enter(State next) {
    if (state_ == next) {
      return;
    }
    const bool ok = allowed(ProfileKind::scenario, state_, next);
    const auto id = note("state_changed", {{"from", to_string(state_)}, {"to", to_string(next)}, {"allowed", ok}});
    if (!ok && illegal_transition_.empty()) {
      illegal_transition_ = std::format("{} -> {}", to_string(state_), to_string(next));
    }
    lifecycle_.push_back(json{{"state", to_string(next)}, {"event_id", id}});
    state_ = next;
  }
  [[nodiscard]] std::int64_t ms_since_start(Clock::time_point t) const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(t - started_).count();
  }
  void drain_session(const fixtures::BrokerEngine &engine) {
    session_evidence_.take(engine.session_messages(),
                           [this](std::string_view type, const json &context) { return note(type, context); });
  }

  void session(Opened &opened);
  void run_scripts(fixtures::BrokerEngine &engine);
  void on_order(fixtures::BrokerEngine &engine, std::size_t index);
  void on_request(fixtures::BrokerEngine &engine, std::size_t index, Clock::time_point at);
  void answer_unhandled_request(fixtures::BrokerEngine &engine, std::size_t index);
  // M1.2: the interactive lifecycle.
  [[nodiscard]] std::vector<OrderView> order_views() const;
  [[nodiscard]] std::optional<std::size_t> next_expect(std::size_t script) const;
  [[nodiscard]] ExpectRecord *expect_at_step(std::size_t script, std::size_t step);
  void activate_expect(fixtures::BrokerEngine &engine, std::size_t script);
  void on_expect_deadline(fixtures::BrokerEngine &engine, std::size_t script);
  void decide_expectation(fixtures::BrokerEngine &engine, std::size_t script, const HeldRequest &request, bool early);
  void fail_expectation(std::size_t script, ExpectRecord &record, ExpectResult result, std::string detail);
  void observe(ExpectRecord &record, const HeldRequest &request, const RequestRecord &logged);
  void snapshot_order(std::size_t script, ExpectRecord &record);
  HandOff send_cancel_reject(fixtures::BrokerEngine &engine, std::optional<std::size_t> script,
                                 const RequestFacts &facts, int reason, const std::string &text,
                                 RequestRecord &logged, std::optional<std::size_t> step = std::nullopt,
                                 bool retain = false, const std::string *orig_cl_ord_id = nullptr);
  // M1.3: Application Replay.
  void repeat_step(fixtures::BrokerEngine &engine, std::size_t script, const Step &step, StepRecord &record);
  /// Records which event a MsgSeqNum of a session stands for.
  void remember_transmission(const std::optional<fixtures::SendReceipt> &receipt, std::uint64_t event_id,
                             std::string_view kind, std::optional<std::size_t> script, std::optional<std::size_t> step);
  [[nodiscard]] bool repeat_due(std::size_t script, std::size_t step) const;
  /// For summary.json: which transmission an inbound reject names (M1.3),
  /// only in a scenario with repeats.
  [[nodiscard]] detail::SessionEvidence::Transmission transmission_of() const;
  [[nodiscard]] json repeat_json(std::size_t script, const StepRecord *record, std::size_t step) const;
  void after_replace(std::size_t script);
  void answer_request_step(fixtures::BrokerEngine &engine, std::size_t script, const Step &step, StepRecord &record);
  [[nodiscard]] json client_expectations_json() const;
  [[nodiscard]] json requests_json() const;
  [[nodiscard]] std::vector<std::string> diagnosis(Status status) const;
  void explain_expectation(std::vector<std::string> &out, const ExpectRecord &e, std::size_t script) const;
  void explain_not_received(std::vector<std::string> &out, const ExpectRecord &e, std::size_t script) const;
  void explain_unmatched(std::vector<std::string> &out) const;
  void explain_open_scripts(std::vector<std::string> &out) const;
  [[nodiscard]] const ExpectRecord *first_failed_expectation(std::size_t *script = nullptr) const;
  void on_unsupported(std::size_t index);
  void on_step(fixtures::BrokerEngine &engine, std::size_t script);
  void schedule_step(std::size_t script, Clock::time_point from);
  void refuse_unbound(fixtures::BrokerEngine &engine, const fixtures::InboundOrder &inbound, const std::string &code,
                      int reason, std::string_view why, const std::optional<model::BookOrder> &about = std::nullopt);
  [[nodiscard]] std::optional<model::BookOrder> order_named(std::string_view cl_ord_id) const;
  [[nodiscard]] json used_by_json(const std::string &cl_ord_id) const;
  /// An order used it first: it stays that order's, however a request uses it.
  [[nodiscard]] bool an_orders(const std::string &cl_ord_id) const {
    const auto used = cl_ord_ids_.find(cl_ord_id);
    return used != cl_ord_ids_.end() && used->second.msg_type == 'D';
  }
  void maybe_finish();
  void end_by_policy(fixtures::BrokerEngine &engine, std::string_view why);
  void interrupt_open(std::string_view why);
  void broker_logout(fixtures::BrokerEngine &engine, const std::string &reason);
  void await_logout_answer(fixtures::BrokerEngine &engine, Clock::duration grace);
  [[nodiscard]] bool all_settled() const;

  std::vector<Check> checks(const fixtures::EngineCounters &counters, const model::BookSnapshot &book,
                            bool journal_ok, const std::string &journal_detail) const;
  [[nodiscard]] std::vector<std::string> ledger_inconsistencies(const model::BookSnapshot &book) const;
  [[nodiscard]] json scripts_json() const;
  [[nodiscard]] json broker_state(const model::BookSnapshot &book) const;
  [[nodiscard]] json summary(const ServeOutcome &outcome, const fixtures::EngineCounters &counters,
                             const model::BookSnapshot &book) const;
  [[nodiscard]] json manifest() const;
  [[nodiscard]] std::vector<std::string> warnings(Status status, const fixtures::EngineCounters &counters) const;

  const ServeOptions &options_;
  const Scenario &scenario_;
  const ProgressSink &progress_;
  trace::Journal journal_;
  fixtures::SteadyClock clock_;
  EventQueue queue_;
  model::BrokerLedger ledger_{model::BrokerLedger::Book{}};
  std::vector<ScriptRun> scripts_;
  mutable TextNotes text_;
  SessionEvidence session_evidence_;
  fixtures::SequenceObservation sequence_;
  Clock::time_point started_{Clock::now()};
  Clock::time_point logon_at_{};

  State state_{State::initializing};
  std::vector<json> lifecycle_;
  std::string illegal_transition_;
  std::string completeness_{"unknown"};
  std::string completeness_detail_;

  bool listening_{};
  std::string listen_error_;
  Endpoint endpoint_;
  fixtures::ArrivalObservation arrivals_;
  std::uint64_t listening_id_{}, logon_id_{}, end_id_{}, logon_decision_id_{};
  std::optional<fixtures::LogonDetails> logon_;
  std::optional<fixtures::LogonDecision> logon_decision_;
  Termination termination_{Termination::internal_error};
  std::string internal_error_;
  bool running_{};
  bool finishing_{};           ///< every script settled; the end window is running
  bool end_window_elapsed_{};
  bool deadline_passed_{};
  bool broker_asked_logout_{};
  std::uint64_t deadline_timer_{};

  // What the run met besides its scripts.
  std::vector<json> unmatched_;
  std::size_t unmatched_count_{};
  std::vector<json> unexpected_;
  std::size_t unexpected_count_{};
  std::size_t refused_while_pending_{}; // of unexpected_count_: refused with 102=3 (F-M81)
  std::vector<json> outside_orders_;
  // client_input (contract 4.6): how each application message from the
  // initiator was classified, counted always, listed up to kMaxListed.
  std::map<std::string, std::size_t> client_input_counts_;
  std::vector<json> client_input_;
  void classify_input(std::string_view classification, std::uint64_t event_id, std::string_view detail) {
    client_input_counts_[std::string{classification}] += 1;
    if (client_input_.size() < kMaxListed) {
      client_input_.push_back(json{{"classification", classification}, {"event_id", event_id}, {"detail", detail}});
    }
  }
  std::size_t repeated_deliveries_{};
  std::size_t conflicting_orders_{};
  std::vector<std::string> pre_send_failures_;
  std::vector<std::uint64_t> pre_send_events_;
  std::vector<std::string> ledger_errors_;
  std::vector<std::uint64_t> ledger_error_events_;
  std::vector<std::string> unconfirmed_hand_offs_;
  std::vector<std::uint64_t> hand_off_events_;
  bool broker_state_written_{};
  std::string broker_state_error_;

  // M1.2.
  bool has_expect_{};
  std::vector<RequestRecord> requests_;
  std::vector<EarlierRequest> earlier_requests_;
  /// Who used a ClOrdID first. One space for orders and requests (FIX 4.4, tag
  /// 11): what is here is spent, whatever became of the message.
  struct ClOrdIdUse {
    char msg_type{'D'};
    std::uint64_t event_id{};
    std::size_t index{}; ///< an order's, among the engine's inbound orders
    /// An order neither taken nor answered (unconfirmed origin, a later
    /// session). No request can take its ClOrdID; the order itself still can,
    /// unless a request was refused under it meanwhile.
    bool undecided{};
  };
  /// `use` has been taken or answered: its ClOrdID is spent, unless it was.
  void spend(const std::string &cl_ord_id, const ClOrdIdUse &use) {
    auto &by = cl_ord_ids_[cl_ord_id];
    if (by.event_id == 0 || by.undecided) {
      by = use;
    }
  }
  std::map<std::string, ClOrdIdUse> cl_ord_ids_;

  // M1.3.
  bool has_repeats_{};
  struct Transmission {
    std::uint64_t event_id{};
    std::string kind; ///< original or application_replay
    std::string msg_type;
    std::optional<std::size_t> script;
    std::optional<std::size_t> step;
  };
  /// Every transmission of the run whose MsgSeqNum toApp saw, by session
  /// ordinal and MsgSeqNum. Not bounded by the session message log.
  std::map<std::pair<std::size_t, std::uint64_t>, Transmission> transmissions_;
  std::vector<std::string> repeat_failures_;
  std::size_t retained_messages_{};
  std::vector<std::uint64_t> repeat_failure_events_;
  /// What the latest send_cancel_reject sent, and what toApp saw of it.
  fixtures::CancelReject last_cancel_reject_;
  std::optional<fixtures::SendReceipt> last_cancel_reject_receipt_;

  std::string tag_{run_tag()};
  std::size_t next_order_{1};
  std::size_t next_exec_{1};
  [[nodiscard]] std::string new_order_id() { return std::format("SIM-ORD-{}-{}", tag_, next_order_++); }
  [[nodiscard]] std::string new_exec_id() { return std::format("SIM-EXEC-{}-{}", tag_, next_exec_++); }
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

void ScenarioRun::session(Opened &opened) {
  const auto &config = options_.config;
  listening_ = opened.ready;
  listen_error_ = opened.error;
  listening_id_ = opened.listening_id;
  if (opened.stopped) {
    termination_ = Termination::interrupted;
    return;
  }
  if (!opened.ready) {
    termination_ = Termination::internal_error;
    internal_error_ = opened.error;
    return;
  }
  auto &engine = *opened.engine;
  enter(State::listening);
  say(std::format("Listening: {}:{}", kListenAddress, endpoint_.effective));
  enter(State::waiting_logon);
  say("Waiting for FIX Logon");

  // The first Logon, or its refusal: both are recorded facts (the logon
  // counter, the first decision), read after every event and at the
  // deadline, never "logged on now" (W-2). A refusal wakes the run with
  // logon_refused (F-M42); the policy refuses every later Logon of the run,
  // so nothing can be established after it. Anything else that arrives
  // first is left for after.
  const auto logon_deadline = Clock::now() + config.timeouts.logon;
  const auto refused_first = [&] {
    if (const auto first = engine.first_logon_decision(); first && !first->accepted) {
      logon_decision_ = first;
      logon_decision_id_ = note("logon_rejected", decision_json(*first, text_));
      termination_ = Termination::logon_rejected;
      say(std::format("Logon rejected: {}", text_.put("session.sequence.detail", first->detail, kMaxDetailText)));
      return true;
    }
    return false;
  };
  for (;;) {
    if (engine.counters().logons > 0) {
      break;
    }
    if (refused_first()) {
      return;
    }
    const auto waited = queue_.wait_next(logon_deadline, options_.stop_requested);
    if (waited.woke == EventQueue::Woke::stopped) {
      termination_ = Termination::interrupted;
      return;
    }
    if (waited.woke == EventQueue::Woke::deadline) {
      if (engine.counters().logons > 0) {
        break;
      }
      if (refused_first()) {
        return;
      }
      note("logon_timeout", {{"logon_timeout_s", config.timeouts.logon.count()},
                             {"arrivals", arrivals_json(engine.arrivals())}});
      termination_ = Termination::logon_timeout;
      say("No FIX session was established before the Logon timeout");
      return;
    }
    if (waited.event->source == QueuedEvent::Source::inbound
        && waited.event->inbound.kind == InboundKind::session_message) {
      drain_session(engine);
    }
    // Orders cannot precede the Logon; anything else before it is session-level.
  }
  logon_at_ = Clock::now();
  logon_decision_ = engine.first_logon_decision();
  logon_ = engine.logon_details();
  json logon{{"sender_comp_id", config.session.sender_comp_id}, {"target_comp_id", config.session.target_comp_id}};
  if (logon_) {
    logon["heartbeat_seconds"] = logon_->heartbeat_seconds;
    logon["reset_seq_num"] = logon_->reset_seq_num;
    logon["seq_num"] = logon_->seq_num;
  }
  if (logon_decision_) {
    logon["sequence"] = decision_json(*logon_decision_, text_);
  }
  logon_id_ = note("session_established", logon);
  logon_decision_id_ = logon_id_;
  enter(State::session_established);
  say("Session established");

  // F-M11: the scenario's time runs from the confirmed Logon.
  deadline_timer_ = queue_.schedule(logon_at_ + config.timeouts.scenario, tag(TimerKind::deadline));
  enter(State::running_scenario);
  say(std::format("Running scenario '{}': {} script(s)", scenario_.name, scenario_.orders.size()));
  run_scripts(engine);
}

void ScenarioRun::broker_logout(fixtures::BrokerEngine &engine, const std::string &reason) {
  enter(State::closing);
  broker_asked_logout_ = true;
  if (const auto asked = engine.logout(reason); !asked) {
    note("broker_logout_failed", {{"reason", reason}, {"detail", asked.error()}});
    return;
  }
  note("broker_logout_requested", {{"reason", reason}});
}

/// After the broker's Logout: waits for the session to end, taking (and
/// recording) whatever else arrives meanwhile without acting on it.
void ScenarioRun::await_logout_answer(fixtures::BrokerEngine &engine, Clock::duration grace) {
  const auto until = Clock::now() + grace;
  while (engine.logged_on()) {
    const auto waited = queue_.wait_next(until, nullptr);
    if (waited.woke != EventQueue::Woke::event) {
      break;
    }
    drain_session(engine);
  }
  drain_session(engine);
}

// ---------------------------------------------------------------------------
// The event loop
// ---------------------------------------------------------------------------

bool ScenarioRun::all_settled() const {
  return std::ranges::all_of(scripts_, [](const ScriptRun &s) {
    return s.state == ScriptState::completed || s.state == ScriptState::holding || s.state == ScriptState::failed
        || s.state == ScriptState::interrupted || s.state == ScriptState::expectation_failed;
  });
}

void ScenarioRun::maybe_finish() {
  if (finishing_ || !all_settled()) {
    return;
  }
  finishing_ = true;
  // The observation window after the last step; a hold completes at its end.
  queue_.schedule(Clock::now() + std::chrono::milliseconds{scenario_.after_last_step_ms}, tag(TimerKind::end_window));
  note("scenario_settled", {{"after_last_step_ms", scenario_.after_last_step_ms}});
}

void ScenarioRun::interrupt_open(std::string_view why) {
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    auto &script = scripts_[i];
    if (script.state == ScriptState::running || script.state == ScriptState::holding) {
      script.state = ScriptState::interrupted;
      script.detail = std::string{why};
      // An open window that could not be observed to its end says nothing
      // about the client (F-M49): not_evaluated, never not_received.
      if (script.active) {
        auto &record = script.expects[*script.active];
        record.result = ExpectResult::not_evaluated;
        record.detail = std::string{why};
        record.event_id = note("expectation_not_evaluated",
                               {{"script", scenario_.orders[i].id}, {"step", record.step}, {"reason", why}});
        queue_.cancel(script.expect_timer);
        script.active.reset();
      }
      if (script.held) {
        requests_[script.held->record].decision = "unanswered";
        script.held.reset();
      }
    }
  }
}

void ScenarioRun::end_by_policy(fixtures::BrokerEngine &engine, std::string_view why) {
  termination_ = Termination::ended_by_policy;
  note("ended_by_policy", {{"reason", why}});
  say(std::format("Ending the run: {}", why));
  interrupt_open(std::format("the run was ended by policy: {}", why));
  broker_logout(engine, std::format("scenario ended by policy: {}", why));
  await_logout_answer(engine, options_.config.timeouts.logout);
  running_ = false;
}

void ScenarioRun::run_scripts(fixtures::BrokerEngine &engine) {
  const auto &config = options_.config;
  running_ = true;
  const auto no_deadline = Clock::time_point::max();
  while (running_) {
    const auto waited = queue_.wait_next(no_deadline, options_.stop_requested);
    if (waited.woke == EventQueue::Woke::stopped) {
      termination_ = Termination::interrupted;
      interrupt_open("the run was interrupted");
      broker_logout(engine, "interrupted");
      await_logout_answer(engine, kLogoutGrace);
      return;
    }
    if (!waited.event) {
      continue;
    }
    if (queue_.overflowed()) {
      // An event was lost: nothing after it can be trusted to be complete.
      termination_ = Termination::internal_error;
      internal_error_ = std::format("more than {} inbound events were waiting at once", queue_.capacity());
      note("event_queue_overflow", {{"capacity", queue_.capacity()}});
      interrupt_open("the event queue overflowed");
      broker_logout(engine, "internal error");
      await_logout_answer(engine, kLogoutGrace);
      return;
    }
    const auto &event = *waited.event;
    if (event.source == QueuedEvent::Source::inbound) {
      switch (event.inbound.kind) {
      case InboundKind::order:           on_order(engine, event.inbound.index); break;
      case InboundKind::cancel_request:
      case InboundKind::replace_request: on_request(engine, event.inbound.index, event.at); break;
      case InboundKind::unsupported_message:
        on_unsupported(event.inbound.index);
        if (scenario_.on_unexpected == UnexpectedPolicy::end_run) {
          end_by_policy(engine, "an application message the scenario does not handle arrived");
        }
        break;
      case InboundKind::session_message: drain_session(engine); break;
      case InboundKind::logon:           break; // a later Logon: its orders are not the run's
      case InboundKind::logon_refused:   break; // a later Logon refused: the run's session stands
      case InboundKind::session_ended:
        if (event.inbound.index == 1) {
          // The run's session is over. Whatever is still open is interrupted.
          drain_session(engine);
          const auto c = engine.counters();
          if (finishing_ && end_window_elapsed_) {
            // The scenario is over and the broker was waiting for this.
            termination_ = c.logouts_received > 0 ? Termination::initiator_logout : Termination::connection_lost;
            note("session_closed", {{"session_ended_by", to_string(termination_)}});
            running_ = false;
            break;
          }
          termination_ = broker_asked_logout_ && c.logouts_sent > 0 ? Termination::broker_initiated_logout
                         : c.logouts_received > 0                   ? Termination::initiator_logout
                                                                    : Termination::connection_lost;
          interrupt_open(std::format("the session ended ({}) before the script completed", to_string(termination_)));
          note("session_closed", {{"session_ended_by", to_string(termination_)}});
          running_ = false;
        }
        break;
      case InboundKind::test: break;
      }
      continue;
    }
    // A timer.
    switch (kind_of(event.tag)) {
    case TimerKind::step: on_step(engine, script_of(event.tag)); break;
    case TimerKind::expect_deadline: on_expect_deadline(engine, script_of(event.tag)); break;
    case TimerKind::deadline:
      if (finishing_ && end_window_elapsed_) {
        break;
      }
      deadline_passed_ = true;
      termination_ = Termination::scenario_timeout;
      note("scenario_timeout", {{"scenario_timeout_s", config.timeouts.scenario.count()}});
      say("The scenario timeout elapsed before every script completed");
      interrupt_open("the scenario timeout elapsed");
      broker_logout(engine, "scenario timeout");
      await_logout_answer(engine, kLogoutGrace);
      running_ = false;
      break;
    case TimerKind::end_window: {
      end_window_elapsed_ = true;
      queue_.cancel(deadline_timer_);
      // Holds complete here, at the observation point, and only if the
      // session is still up to be observed.
      const bool up = engine.logged_on();
      for (auto &script : scripts_) {
        if (script.state == ScriptState::holding) {
          script.state = up ? ScriptState::completed : ScriptState::interrupted;
          script.detail = up ? "held until the end of the observation window" : "the session ended during the hold";
        }
      }
      note("observation_window_elapsed", {{"after_last_step_ms", scenario_.after_last_step_ms}, {"logged_on", up}});
      if (scenario_.logout == EndLogout::await_initiator && up) {
        enter(State::waiting_logout);
        say("Scenario completed; waiting for the initiator's Logout");
        queue_.schedule(Clock::now() + config.timeouts.logout, tag(TimerKind::logout_wait));
        break;
      }
      if (up) {
        say("Scenario completed; logging out");
        broker_logout(engine, "scenario completed");
        await_logout_answer(engine, config.timeouts.logout);
        termination_ = Termination::broker_initiated_logout;
      } else {
        const auto c = engine.counters();
        termination_ = c.logouts_received > 0 ? Termination::initiator_logout : Termination::connection_lost;
      }
      running_ = false;
      break;
    }
    case TimerKind::logout_wait:
      say("The initiator did not log out in time; logging out");
      broker_logout(engine, "the initiator did not log out after the scenario");
      await_logout_answer(engine, kLogoutGrace);
      termination_ = Termination::observation_window_elapsed;
      running_ = false;
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Orders
// ---------------------------------------------------------------------------

char fix_status(model::OrdStatus status) noexcept {
  switch (status) {
  case model::OrdStatus::PendingNew:      return 'A';
  case model::OrdStatus::New:             return '0';
  case model::OrdStatus::PartiallyFilled: return '1';
  case model::OrdStatus::Filled:          return '2';
  case model::OrdStatus::Rejected:        return '8';
  case model::OrdStatus::Canceled:        return '4';
  case model::OrdStatus::Expired:         return 'C';
  case model::OrdStatus::PendingCancel:   return '6';
  case model::OrdStatus::PendingReplace:  return 'E';
  }
  return '8';
}

std::string_view message_name(model::RequestKind kind) noexcept {
  return kind == model::RequestKind::cancel ? "OrderCancelRequest" : "OrderCancelReplaceRequest";
}

/// By MsgType (35): D, F or G.
std::string_view message_name(char msg_type) noexcept {
  return msg_type == 'D' ? "NewOrderSingle"
                         : message_name(msg_type == 'F' ? model::RequestKind::cancel : model::RequestKind::replace);
}

/// The order that goes by this ClOrdID or did before: a refused reuse of it is
/// answered with its status. None for a ClOrdID that only refused messages had.
std::optional<model::BookOrder> ScenarioRun::order_named(std::string_view cl_ord_id) const {
  const auto named = locate(cl_ord_id, order_views());
  if (!named.order || named.refers_to == RefersTo::refused) {
    return std::nullopt;
  }
  const auto book = ledger_.book();
  const auto found = std::ranges::find_if(
      book.orders, [&](const model::BookOrder &o) { return o.order_id == scripts_[*named.order].order_id; });
  return found == book.orders.end() ? std::nullopt : std::optional{*found};
}

json ScenarioRun::used_by_json(const std::string &cl_ord_id) const {
  const auto used = cl_ord_ids_.find(cl_ord_id);
  return used == cl_ord_ids_.end() ? json(nullptr)
                                   : json{{"msg_type", std::string(1, used->second.msg_type)},
                                          {"event_id", used->second.event_id}};
}

void ScenarioRun::refuse_unbound(fixtures::BrokerEngine &engine, const fixtures::InboundOrder &inbound,
                                 const std::string &code, int reason, std::string_view why,
                                 const std::optional<model::BookOrder> &about) {
  auto answer = refusal_answer(inbound.body, inbound.seq_num, ProfileViolation{code, std::string{why}}, new_exec_id());
  if (answer.form == fixtures::OrderRefusal::Form::execution_report) {
    answer.ord_rej_reason = reason;
    if (about) {
      answer.about = fixtures::RefusalStatus{.order_id = about->order_id,
                                             .ord_status = fix_status(model::wire_status(*about)),
                                             .cum_qty = std::to_string(about->cum_qty),
                                             .leaves_qty = std::to_string(about->leaves_qty),
                                             .avg_px = about->avg_px6.to_string()};
      answer.symbol = about->symbol;
      answer.side = about->side == model::Side::Buy ? "1" : "2";
      answer.order_qty = std::to_string(about->order_qty);
    }
  }
  const bool before = engine.logged_on();
  const auto sent = engine.refuse(answer);
  const auto hand_off = classify_hand_off(sent.has_value(), before, fixtures::logged_on_at_hand_off(sent));
  note("order_refused", {{"code", code},
                         {"form", answer.form == fixtures::OrderRefusal::Form::execution_report
                                      ? "execution_report_rejected"
                                      : "business_message_reject"},
                         {"ord_rej_reason", answer.form == fixtures::OrderRefusal::Form::execution_report
                                                ? json(answer.ord_rej_reason)
                                                : json(nullptr)},
                         {"about_order", answer.about ? json(answer.about->order_id) : json(nullptr)},
                         {"hand_off", to_string(hand_off)},
                         {"detail", sent ? std::string{} : sent.error()}});
}

void ScenarioRun::on_order(fixtures::BrokerEngine &engine, std::size_t index) {
  const auto inbound_orders = engine.inbound_orders();
  if (index >= inbound_orders.size()) {
    return;
  }
  const auto &inbound = inbound_orders[index];
  const auto origin = fixtures::order_origin(inbound.poss_dup, inbound.poss_resend, inbound.session_ordinal);
  json event{{"index", index},
             {"seq_num", inbound.seq_num},
             {"poss_dup", inbound.poss_dup},
             {"poss_resend", inbound.poss_resend},
             {"origin", fixtures::to_string(origin)},
             {"structure", structure_json(inbound.body)}};
  if (inbound.order) {
    event["fields"] = to_json(*inbound.order, text_, "orders");
  } else {
    event["unreadable"] = to_json(inbound.order.error(), text_, "orders");
  }
  const auto received_id = note("order_received", event);
  const auto cl_ord_id = inbound.order ? inbound.order->cl_ord_id : inbound.body.cl_ord_id.value_or("");
  if (!cl_ord_id.empty()) {
    cl_ord_ids_.try_emplace(cl_ord_id, ClOrdIdUse{.event_id = received_id, .index = index, .undecided = true});
  }

  // SC-2: an order of a later session is not the run's.
  if (origin == fixtures::OrderOrigin::outside_run_session) {
    if (outside_orders_.size() < kMaxListed) {
      outside_orders_.push_back(json{{"event_id", received_id}, {"seq_num", inbound.seq_num}});
    }
    note("order_outside_run_session", {{"event_id", received_id}});
    classify_input("outside_run_session", received_id, "an order of a later session");
    return;
  }

  // SC-1: a ClOrdID already spent, by an order or by a request about one. The
  // order that spent it again is a repeated delivery if the run took it, and
  // refused again if it did not (ignored if marked as a possible duplicate, as
  // such an order is never answered). Anything else under that ClOrdID is refused
  // without consuming a script.
  if (const auto used = cl_ord_ids_.find(cl_ord_id); used != cl_ord_ids_.end() && !used->second.undecided) {
    const auto by = used->second;
    const bool held = std::ranges::any_of(scripts_, [&](const ScriptRun &s) { return s.inbound == by.index; });
    OrderComparison comparison{.kind = Correspondence::different_order, .differing_fields = {}, .transact_time_differs = {}};
    bool repeat = false;
    if (by.msg_type == 'D') {
      const auto &first = inbound_orders[by.index];
      comparison = compare(first.body, inbound.body);
      const bool modelled_equal = first.order && inbound.order ? *first.order == *inbound.order
                                                               : !first.order && !inbound.order;
      repeat = decide(comparison.kind, modelled_equal) == LaterDecision::ignore_as_repeat;
    }
    if (repeat && (held || origin != fixtures::OrderOrigin::confirmed)) {
      ++repeated_deliveries_;
      note("order_repeated", {{"event_id", received_id}, {"correspondence", to_string(comparison.kind)}});
      classify_input("conformant", received_id, "repeated delivery of an order already received");
      return;
    }
    // An unreadable order without the fields an ExecutionReport repeats cannot
    // be told OrdRejReason 6: it goes on, and is refused for what it lacks.
    const bool can_say = inbound.order
                         || refusal_answer(inbound.body, inbound.seq_num, ProfileViolation{}, {}).form
                                == fixtures::OrderRefusal::Form::execution_report;
    if (!repeat && can_say) {
      ++conflicting_orders_;
      const auto why = std::format("ClOrdID already used by the {} of event {}", message_name(by.msg_type), by.event_id);
      note("order_conflicts_with_held_clordid",
           {{"event_id", received_id}, {"correspondence", to_string(comparison.kind)},
            {"differing_fields", comparison.differing_fields},
            {"cl_ord_id_used_by", used_by_json(cl_ord_id)}});
      classify_input("fix_violation", received_id, why);
      refuse_unbound(engine, inbound, "duplicate_cl_ord_id", 6, why, order_named(cl_ord_id));
      constexpr std::size_t kMostSaid = 5; // a client may loop on one ClOrdID; the warning has the count
      if (conflicting_orders_ <= kMostSaid) {
        say(std::format("Order refused: ClOrdID {} was already used by an earlier {} of this run",
                        text_.put("orders.cl_ord_id", cl_ord_id), message_name(by.msg_type)));
      }
      return;
    }
  }

  // SC-1, SC-2: a possible duplicate of an order this run never saw is
  // neither executed nor answered.
  if (origin == fixtures::OrderOrigin::poss_dup || origin == fixtures::OrderOrigin::poss_resend) {
    ++unexpected_count_;
    if (unexpected_.size() < kMaxListed) {
      unexpected_.push_back(json{{"event_id", received_id}, {"kind", "order_of_unconfirmed_origin"},
                                 {"origin", fixtures::to_string(origin)}});
    }
    note("order_origin_unconfirmed", {{"event_id", received_id}, {"origin", fixtures::to_string(origin)}});
    classify_input("unexpected_in_scenario", received_id, "unconfirmed_origin");
    return;
  }

  // From here on the broker takes the order or answers it: its ClOrdID is spent.
  if (!cl_ord_id.empty()) {
    spend(cl_ord_id, ClOrdIdUse{.event_id = received_id, .index = index});
  }

  const auto unmatched = [&](const std::string &code, int reason, std::string_view why, json candidates,
                             std::string_view classification = "unsupported_by_scenario", json unreadable = nullptr) {
    classify_input(classification, received_id, code);
    ++unmatched_count_;
    if (unmatched_.size() < kMaxListed) {
      unmatched_.push_back(json{{"event_id", received_id}, {"code", code}, {"candidates", std::move(candidates)}});
      if (!unreadable.is_null()) {
        unmatched_.back()["unreadable"] = std::move(unreadable);
      }
    }
    note("order_unmatched", {{"event_id", received_id}, {"code", code}, {"detail", why}});
    refuse_unbound(engine, inbound, code, reason, why);
    if (scenario_.unmatched_orders == UnmatchedPolicy::end_run) {
      end_by_policy(engine, "an order no script takes arrived");
    }
  };

  if (!inbound.order) {
    const auto violation = check_unreadable(inbound.order.error());
    const auto code = violation ? violation->code : std::string{"unreadable_order"};
    // A correct FIX value the scenario profile does not model is outside the
    // scenario; a missing or malformed field is the initiator's.
    const bool modelled_gap = inbound.order.error().kind == fixtures::OrderReadError::Kind::unsupported_value;
    unmatched(code, ord_rej_reason(code), "the order could not be read as one the broker models", json::array(),
              modelled_gap ? "unsupported_by_scenario" : "fix_violation",
              json{{"tag", inbound.order.error().tag},
                   {"kind", fixtures::to_string(inbound.order.error().kind)},
                   {"detail", text_.put("orders.unreadable.detail", inbound.order.error().detail, kMaxDetailText)}});
    return;
  }
  const auto &order = *inbound.order;
  if (!tif_of(order)) {
    unmatched("unsupported_time_in_force", 11, "the order's TimeInForce is outside the supported subset", json::array());
    return;
  }

  // Binding: the first unbound script, in declaration order, that matches
  // and can be executed on this order.
  json candidates = json::array();
  std::optional<std::size_t> chosen;
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    if (scripts_[i].state != ScriptState::unbound) {
      continue;
    }
    const auto result = evaluate(scenario_.orders[i], order);
    json candidate{{"script", scenario_.orders[i].id}, {"result", to_string(result.kind)}};
    if (result.kind == Applicability::Kind::field_mismatch) {
      json mismatches = json::array();
      for (const auto &m : result.mismatches) {
        mismatches.push_back(json{{"tag", m.tag},
                                  {"name", m.name},
                                  {"expected", text_.put("binding.expected", m.expected)},
                                  {"observed", text_.put("binding.observed", m.observed)}});
      }
      candidate["mismatches"] = mismatches;
    } else if (result.kind == Applicability::Kind::not_applicable) {
      candidate["code"] = result.code;
      candidate["detail"] = result.detail;
    }
    candidates.push_back(candidate);
    if (result.kind == Applicability::Kind::applicable) {
      chosen = i;
      break;
    }
  }
  if (!chosen) {
    unmatched("no_matching_script", 99, "no free script matches the order and can be executed on it", candidates);
    return;
  }

  auto &script = scripts_[*chosen];
  const auto order_id = new_order_id();
  if (const auto opened = ledger_.open(order, order_id); !opened) {
    ledger_errors_.push_back(std::format("{}: {}", model::to_string(opened.error().kind), opened.error().detail));
    ledger_error_events_.push_back(note("ledger_refused", {{"script", scenario_.orders[*chosen].id},
                                                           {"kind", model::to_string(opened.error().kind)},
                                                           {"detail", opened.error().detail}}));
    unmatched("ledger_refused", 99, "the broker's ledger could not register the order", candidates);
    return;
  }
  script.state = ScriptState::running;
  script.inbound = index;
  script.order = order;
  script.order_id = order_id;
  script.registered = Clock::now();
  script.bound_event = note("order_bound", {{"event_id", received_id},
                                            {"script", scenario_.orders[*chosen].id},
                                            {"order_id", order_id},
                                            {"candidates", candidates}});
  classify_input("conformant", received_id, scenario_.orders[*chosen].id);
  say(std::format("Order bound to script '{}'", scenario_.orders[*chosen].id));
  schedule_step(*chosen, script.registered);
}

void ScenarioRun::schedule_step(std::size_t i, Clock::time_point from) {
  auto &script = scripts_[i];
  const auto &step = scenario_.orders[i].steps[script.next];
  const auto due = from + std::chrono::milliseconds{step.after_ms};
  StepRecord record;
  record.index = script.next;
  record.planned_ms = ms_since_start(due);
  script.steps.push_back(record);
  queue_.schedule(due, tag(TimerKind::step, i));
}

void ScenarioRun::on_step(fixtures::BrokerEngine &engine, std::size_t i) {
  auto &script = scripts_[i];
  if (script.state != ScriptState::running) {
    return; // interrupted meanwhile: its timer fired anyway
  }
  const auto &plan = scenario_.orders[i];
  const auto &step = plan.steps[script.next];
  auto &record = script.steps.back();
  const auto now = Clock::now();
  record.actual_ms = ms_since_start(now);
  record.late_by_ms = std::max<std::int64_t>(0, record.actual_ms - record.planned_ms);

  if (step.action == Action::hold) {
    script.state = ScriptState::holding;
    script.last_done = now;
    record.event_id = note("hold_started", {{"script", plan.id}, {"step", script.next}, {"label", step.label}});
    maybe_finish();
    return;
  }
  // Before a step that sends: a session that is not up cannot be reported to.
  if (!engine.logged_on()) {
    script.state = ScriptState::interrupted;
    script.detail = "the session was not logged on when the step was due";
    record.detail = script.detail;
    if (step.action == Action::repeat_report) {
      record.repeat = RepeatState::not_sent;
    }
    record.event_id = note("step_not_executed", {{"script", plan.id}, {"step", script.next}, {"detail", script.detail},
                                                 {"stages", stages_json(record)}});
    maybe_finish();
    return;
  }

  if (step.action == Action::expect) {
    activate_expect(engine, i);
    return;
  }
  if (step.action == Action::reject_cancel || step.action == Action::reject_replace) {
    answer_request_step(engine, i, step, record);
    return;
  }
  if (step.action == Action::repeat_report) {
    repeat_step(engine, i, step, record);
    return;
  }

  const auto exec_id = new_exec_id();
  std::expected<model::ExecutionReport, model::LedgerError> report = std::unexpected(model::LedgerError{});
  const auto current = [&]() -> std::optional<model::BookOrder> {
    const auto book = ledger_.book();
    const auto found = std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == script.order_id; });
    return found == book.orders.end() ? std::nullopt : std::optional{*found};
  };
  const auto leaves = [&] {
    const auto o = current();
    return o ? o->leaves_qty : model::Quantity{0};
  };
  switch (step.action) {
  case Action::ack:    report = ledger_.acknowledge(script.order_id, exec_id); break;
  case Action::reject: report = ledger_.reject(script.order_id, exec_id, step.ord_rej_reason, step.text.empty() ? step.reason : step.text); break;
  case Action::cancel: report = ledger_.cancel(script.order_id, exec_id, step.text); break;
  case Action::expire: report = ledger_.expire(script.order_id, exec_id); break;
  case Action::pending_cancel:
  case Action::pending_replace: report = ledger_.acknowledge_request(script.order_id, exec_id); break;
  case Action::accept_cancel:   report = ledger_.accept_cancel(script.order_id, exec_id); break;
  case Action::accept_replace:  report = ledger_.accept_replace(script.order_id, exec_id); break;
  case Action::expect:
  case Action::reject_cancel:
  case Action::reject_replace:
  case Action::repeat_report:   break; // handled above
  case Action::trade: {
    // At the limit in force: after an accepted replace, the new one.
    const auto o = current();
    const auto px = step_px(step, o && o->ord_type == model::OrdType::Limit ? o->price : std::nullopt);
    if (!px) {
      report = std::unexpected(model::LedgerError{.kind = model::LedgerErrorKind::invalid_transition,
                                                  .detail = "the step trades at the limit of an order without one"});
      break;
    }
    report = ledger_.execute(script.order_id, exec_id, step_qty(step, leaves()), *px);
    break;
  }
  case Action::hold: break;
  }
  record.transition = report ? "committed" : "refused";
  if (!report) {
    // Static validation and binding should have made this impossible: the
    // broker would have broken its own rules. Recorded as such (FAIL).
    script.state = ScriptState::failed;
    script.detail = std::format("{}: {}", model::to_string(report.error().kind), report.error().detail);
    record.detail = script.detail;
    ledger_errors_.push_back(std::format("script '{}' step {}: {}", plan.id, script.next, script.detail));
    record.event_id = note("ledger_refused", {{"script", plan.id}, {"step", script.next}, {"detail", script.detail},
                                              {"stages", stages_json(record)}});
    ledger_error_events_.push_back(record.event_id);
    maybe_finish();
    return;
  }
  record.exec_id = exec_id;
  record.report = to_json(*report, text_);

  // ReportFactory: checked independently before it may leave.
  const auto book_now = ledger_.book();
  const auto booked = std::ranges::find_if(book_now.orders,
                                           [&](const model::BookOrder &o) { return o.order_id == script.order_id; });
  const auto violations = booked == book_now.orders.end()
                              ? std::vector<std::string>{"the book has no order for the report"}
                              : pre_send_violations(*report, *booked, script.order);
  if (!violations.empty()) {
    script.state = ScriptState::failed;
    script.detail = std::format("the report failed its pre-send check: {}", violations.front());
    record.detail = script.detail;
    record.event_id = note("report_not_sent", {{"script", plan.id}, {"step", script.next}, {"exec_id", exec_id},
                                               {"violations", violations}, {"stages", stages_json(record)}});
    pre_send_failures_.push_back(std::format("script '{}' step {}: {}", plan.id, script.next, violations.front()));
    pre_send_events_.push_back(record.event_id);
    maybe_finish();
    return;
  }

  const bool before = engine.logged_on();
  script.handoff = ScriptRun::HandOffMark{.started = Clock::now(), .step = script.next};
  const auto sent = engine.send_report_observed(*report, script.referenced.at(script.next));
  record.hand_off = classify_hand_off(sent.has_value(), before, fixtures::logged_on_at_hand_off(sent));
  if (sent) {
    record.receipt = *sent;
    record.sent_report = *report;
  }
  record.detail = sent ? std::string{} : sent.error();
  record.event_id = note(sent ? "report_sent" : "report_send_failed",
                         {{"script", plan.id}, {"step", script.next}, {"label", step.label},
                          {"action", to_string(step.action)}, {"exec_id", exec_id},
                          {"planned_ms", record.planned_ms}, {"actual_ms", record.actual_ms},
                          {"late_by_ms", record.late_by_ms}, {"hand_off", to_string(record.hand_off)},
                          {"stages", stages_json(record)}, {"report", record.report}});
  remember_transmission(record.receipt, record.event_id, "original", i, script.next);
  if (record.hand_off != HandOff::handed_to_session) {
    // The ledger keeps what happened; what was reported is unknown, so the
    // script goes no further.
    script.state = ScriptState::interrupted;
    script.detail = std::format("the {} report was not confirmed handed to the session ({})", to_string(step.action),
                                to_string(record.hand_off));
    unconfirmed_hand_offs_.push_back(std::format("script '{}' step {}: {}", plan.id, script.next, script.detail));
    hand_off_events_.push_back(record.event_id);
    maybe_finish();
    return;
  }
  script.last_done = Clock::now();
  script.next += 1;
  if (step.action == Action::accept_replace) {
    after_replace(i);
    if (script.state != ScriptState::running) {
      maybe_finish();
      return;
    }
  }
  if (script.next < plan.steps.size()) {
    schedule_step(i, script.last_done);
    return;
  }
  script.state = ScriptState::completed;
  maybe_finish();
}

/// The answer to a request in a scenario without any expect --
/// OrderCancelReject 102=1 when it names no order (or no single one), 0 for a
/// done one, 99 otherwise -- and the on_unexpected policy. Which order it names
/// is decided as in on_request(), by locate(). Unlike there, a repeated request
/// is answered again.
void ScenarioRun::answer_unhandled_request(fixtures::BrokerEngine &engine, std::size_t index) {
  const auto requests = engine.inbound_requests();
  if (index >= requests.size()) {
    return;
  }
  const auto &request = requests[index];
  const bool cancel = request.msg_type == 'F';
  ++unexpected_count_;
  const auto views = order_views();
  const auto named = locate(request.orig_cl_ord_id.value_or(""), views);
  ScriptRun *held = named.order ? &scripts_[*named.order] : nullptr;
  fixtures::CancelReject reject;
  reject.cl_ord_id = request.cl_ord_id.value_or("");
  reject.orig_cl_ord_id = request.orig_cl_ord_id.value_or("");
  reject.response_to = cancel ? '1' : '2';
  reject.text = cancel ? "cancel_requests_not_supported" : "replace_requests_not_supported";
  char status = '8';
  if (held == nullptr) {
    reject.order_id = "NONE";
    reject.reason = 1; // unknown order
  } else {
    const auto &view = views[*named.order];
    reject.order_id = view.order_id;
    reject.orig_cl_ord_id = view.cl_ord_id; // the last accepted one, whichever the request named
    status = fix_status(view.status);
    reject.reason = view.done ? 0 : 99; // too late / other
  }
  reject.ord_status = status;
  const auto cl_ord_id = text_.put("requests.cl_ord_id", request.cl_ord_id.value_or(""));
  const auto orig_cl_ord_id = text_.put("requests.orig_cl_ord_id", request.orig_cl_ord_id.value_or(""));
  json event{{"msg_type", std::string(1, request.msg_type)},
             {"seq_num", request.seq_num},
             {"cl_ord_id", cl_ord_id},
             {"orig_cl_ord_id", orig_cl_ord_id},
             {"order_known", held != nullptr},
             {"refers_to", to_string(named.refers_to)},
             {"sent_orig_cl_ord_id", nullptr},
             {"cxl_rej_reason", reject.reason},
             {"answer", "order_cancel_reject"}};
  std::string error;
  if (reject.cl_ord_id.empty() || reject.orig_cl_ord_id.empty()) {
    error = "the request lacks ClOrdID or OrigClOrdID; no OrderCancelReject can name it";
  } else {
    const bool before = engine.logged_on();
    const auto sent = engine.send_cancel_reject_observed(reject, false);
    event["hand_off"] = to_string(classify_hand_off(sent.has_value(), before, fixtures::logged_on_at_hand_off(sent)));
    if (!sent) {
      error = sent.error();
    } else {
      last_cancel_reject_receipt_ = *sent;
      event["sent_orig_cl_ord_id"] = text_.put("requests.sent_orig_cl_ord_id", reject.orig_cl_ord_id);
    }
  }
  event["detail"] = error;
  const auto id = note(cancel ? "cancel_request_refused" : "replace_request_refused", event);
  if (named.refers_to != RefersTo::unknown && !reject.cl_ord_id.empty()) {
    spend(reject.cl_ord_id, ClOrdIdUse{.msg_type = request.msg_type, .event_id = id});
  }
  if (held != nullptr && !reject.cl_ord_id.empty()) {
    if (!an_orders(reject.cl_ord_id)
        && std::ranges::find(held->refused_cl_ord_ids, reject.cl_ord_id) == held->refused_cl_ord_ids.end()) {
      held->refused_cl_ord_ids.push_back(reject.cl_ord_id);
    }
    held->cancel_rejects.push_back(
        json{{"cl_ord_id", cl_ord_id},
             {"orig_cl_ord_id", orig_cl_ord_id},
             {"sent_orig_cl_ord_id", event["sent_orig_cl_ord_id"]},
             {"cxl_rej_reason", reject.reason},
             {"ord_status", std::string(1, reject.ord_status)},
             {"text", reject.text},
             {"hand_off", event["hand_off"]},
             {"event_id", id}});
  }
  if (error.empty()) {
    remember_transmission(last_cancel_reject_receipt_, id, "original", std::nullopt, std::nullopt);
  }
  classify_input("unsupported_by_scenario", id, cancel ? "order_cancel_request" : "order_cancel_replace_request");
  if (unexpected_.size() < kMaxListed) {
    unexpected_.push_back(json{{"event_id", id}, {"kind", cancel ? "order_cancel_request" : "order_cancel_replace_request"}});
  }
  if (scenario_.on_unexpected == UnexpectedPolicy::end_run) {
    end_by_policy(engine, cancel ? "an OrderCancelRequest arrived" : "an OrderCancelReplaceRequest arrived");
  }
}

std::vector<OrderView> ScenarioRun::order_views() const {
  std::vector<OrderView> views(scripts_.size());
  const auto book = ledger_.book();
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    const auto &s = scripts_[i];
    auto &v = views[i];
    if (!s.inbound) {
      continue; // unbound: no order; an empty view never matches (ClOrdIDs are never empty)
    }
    const auto found = std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == s.order_id; });
    if (found == book.orders.end()) {
      continue;
    }
    v.order_id = found->order_id;
    v.cl_ord_id = found->cl_ord_id;
    for (const auto &version : found->versions) {
      if (version.cl_ord_id != found->cl_ord_id) {
        v.earlier_cl_ord_ids.push_back(version.cl_ord_id);
      }
    }
    v.refused_cl_ord_ids = s.refused_cl_ord_ids;
    v.request_open = found->request.has_value() || s.held.has_value();
    v.open_cl_ord_id = found->request ? found->request->cl_ord_id
                       : s.held       ? s.held->facts.cl_ord_id.value_or("")
                                      : std::string{};
    v.status = found->status;
    v.done = model::is_terminal(found->status);
    v.side = found->side;
    v.symbol = found->symbol;
    v.ord_type = found->ord_type;
  }
  return views;
}

std::optional<std::size_t> ScenarioRun::next_expect(std::size_t script) const {
  const auto &s = scripts_[script];
  for (std::size_t k = 0; k < s.expects.size(); ++k) {
    if (s.expects[k].result == ExpectResult::not_reached && s.expects[k].step >= s.next) {
      return k;
    }
  }
  return std::nullopt;
}

ExpectRecord *ScenarioRun::expect_at_step(std::size_t script, std::size_t step) {
  for (auto &e : scripts_[script].expects) {
    if (e.step == step) {
      return &e;
    }
  }
  return nullptr;
}

void ScenarioRun::snapshot_order(std::size_t script, ExpectRecord &record) {
  const auto book = ledger_.book();
  const auto found =
      std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == scripts_[script].order_id; });
  if (found != book.orders.end()) {
    record.order_qty = found->order_qty;
    record.cum_qty = found->cum_qty;
    record.leaves_qty = found->leaves_qty;
    record.ord_status = std::string{model::to_string(model::wire_status(*found))};
  }
}

void ScenarioRun::observe(ExpectRecord &record, const HeldRequest &request, const RequestRecord &logged) {
  record.request_index = request.record;
  record.observed_request = std::string{model::to_string(request.facts.kind)};
  record.observed_ms = logged.received_ms;
  record.refers_to = std::string{to_string(request.routing.refers_to)};
  record.route = std::string{to_string(request.routing.route)};
  if (request.facts.kind == model::RequestKind::replace) {
    record.observed_qty = request.routing.qty ? std::to_string(*request.routing.qty)
                                              : text_.put("client_expectations.observed.qty",
                                                          request.facts.order_qty.value_or(""));
    record.observed_px = request.routing.price ? request.routing.price->to_string()
                                               : text_.put("client_expectations.observed.limit_px",
                                                           request.facts.price.value_or(""));
  }
}

void ScenarioRun::fail_expectation(std::size_t i, ExpectRecord &record, ExpectResult result, std::string detail) {
  auto &script = scripts_[i];
  record.result = result;
  record.detail = std::move(detail);
  snapshot_order(i, record);
  if (script.active && &script.expects[*script.active] == &record) {
    queue_.cancel(script.expect_timer);
    script.active.reset();
  }
  // The script stops here: the order stays as it is, nothing implicit is
  // done to it, and the run has its answer for this order (O1).
  script.state = ScriptState::expectation_failed;
  script.detail = std::format("client expectation at step {} {}: {}", record.step, to_string(result), record.detail);
  record.event_id = note("expectation_failed", {{"script", scenario_.orders[i].id},
                                                {"step", record.step},
                                                {"request", model::to_string(record.request)},
                                                {"result", to_string(result)},
                                                {"mismatch", record.mismatch},
                                                {"detail", record.detail}});
  say(std::format("Script '{}': client expectation failed ({}) at step {}", scenario_.orders[i].id, to_string(result),
                  record.step));
  maybe_finish();
}

HandOff ScenarioRun::send_cancel_reject(fixtures::BrokerEngine &engine, std::optional<std::size_t> script,
                                            const RequestFacts &facts, int reason, const std::string &text,
                                            RequestRecord &logged, std::optional<std::size_t> step, bool retain,
                                            const std::string *orig_cl_ord_id) {
  last_cancel_reject_receipt_.reset();
  fixtures::CancelReject reject;
  reject.cl_ord_id = facts.cl_ord_id.value_or("");
  reject.orig_cl_ord_id = orig_cl_ord_id != nullptr ? *orig_cl_ord_id : facts.orig_cl_ord_id.value_or("");
  reject.response_to = facts.kind == model::RequestKind::cancel ? '1' : '2';
  reject.reason = reason;
  reject.text = text;
  reject.order_id = "NONE";
  reject.ord_status = '8';
  if (script) {
    const auto book = ledger_.book();
    const auto found = std::ranges::find_if(
        book.orders, [&](const model::BookOrder &o) { return o.order_id == scripts_[*script].order_id; });
    if (found != book.orders.end()) {
      reject.order_id = found->order_id;
      reject.ord_status = fix_status(model::wire_status(*found));
    }
  }
  logged.answer = "order_cancel_reject";
  logged.cxl_rej_reason = reason;
  logged.text = text;
  const auto violations = cancel_reject_violations(CancelRejectFacts{.order_id = reject.order_id,
                                                                     .cl_ord_id = reject.cl_ord_id,
                                                                     .orig_cl_ord_id = reject.orig_cl_ord_id,
                                                                     .ord_status = reject.ord_status,
                                                                     .response_to = reject.response_to,
                                                                     .reason = reject.reason,
                                                                     .text = reject.text});
  json event{{"msg_type", std::string(1, facts.kind == model::RequestKind::cancel ? 'F' : 'G')},
             {"cl_ord_id", logged.cl_ord_id},
             {"orig_cl_ord_id", logged.orig_cl_ord_id},
             {"sent_orig_cl_ord_id", nullptr}, // nothing sent yet
             {"order_id", reject.order_id},
             {"cxl_rej_reason", reason},
             {"ord_status", std::string(1, reject.ord_status)},
             {"text", text}};
  if (!violations.empty()) {
    logged.hand_off = "not_attempted";
    event["violations"] = violations;
    event["hand_off"] = "not_attempted";
    const auto id = note("cancel_reject_not_sent", event);
    pre_send_failures_.push_back(std::format("OrderCancelReject for request {}: {}", logged.index, violations.front()));
    pre_send_events_.push_back(id);
    return HandOff::not_attempted;
  }
  const bool before = engine.logged_on();
  if (script) {
    scripts_[*script].handoff = ScriptRun::HandOffMark{.started = Clock::now(), .step = step};
  }
  const auto sent = engine.send_cancel_reject_observed(reject, retain);
  const auto hand_off = classify_hand_off(sent.has_value(), before, fixtures::logged_on_at_hand_off(sent));
  last_cancel_reject_ = reject;
  if (sent) {
    last_cancel_reject_receipt_ = *sent;
    logged.sent_orig_cl_ord_id = text_.put("requests.sent_orig_cl_ord_id", reject.orig_cl_ord_id);
    event["sent_orig_cl_ord_id"] = *logged.sent_orig_cl_ord_id;
  }
  logged.hand_off = std::string{to_string(hand_off)};
  event["hand_off"] = logged.hand_off;
  event["detail"] = sent ? std::string{} : sent.error();
  const auto id = note("cancel_reject_sent", event);
  remember_transmission(last_cancel_reject_receipt_, id, "original", script, step);
  if (script) {
    scripts_[*script].cancel_rejects.push_back(json{{"cl_ord_id", logged.cl_ord_id},
                                                    {"orig_cl_ord_id", logged.orig_cl_ord_id},
                                                    {"sent_orig_cl_ord_id", event["sent_orig_cl_ord_id"]},
                                                    {"cxl_rej_reason", reason},
                                                    {"ord_status", std::string(1, reject.ord_status)},
                                                    {"text", text},
                                                    {"hand_off", logged.hand_off},
                                                    {"event_id", id}});
  }
  if (hand_off != HandOff::handed_to_session) {
    unconfirmed_hand_offs_.push_back(std::format("OrderCancelReject for request {}: {}", logged.index, logged.hand_off));
    hand_off_events_.push_back(id);
  }
  return hand_off;
}

void ScenarioRun::on_request(fixtures::BrokerEngine &engine, std::size_t index, Clock::time_point at) {
  if (!has_expect_) {
    answer_unhandled_request(engine, index);
    return;
  }
  const auto requests = engine.inbound_requests();
  if (index >= requests.size()) {
    return;
  }
  const auto &in = requests[index];
  HeldRequest request;
  request.request = index;
  request.at = at;
  request.facts = RequestFacts{.kind = in.msg_type == 'F' ? model::RequestKind::cancel : model::RequestKind::replace,
                               .cl_ord_id = in.cl_ord_id,
                               .orig_cl_ord_id = in.orig_cl_ord_id,
                               .order_id = in.order_id,
                               .side = in.side,
                               .symbol = in.symbol,
                               .order_qty = in.order_qty,
                               .price = in.price,
                               .ord_type = in.ord_type,
                               .body = in.body};
  const auto views = order_views();
  const auto cl_ord_id = in.cl_ord_id.value_or("");
  request.routing = route(request.facts, views, earlier_requests_, cl_ord_ids_.contains(cl_ord_id));
  const auto &routing = request.routing;
  const std::optional<std::size_t> script = routing.order;
  const bool cancel = request.facts.kind == model::RequestKind::cancel;

  RequestRecord logged;
  logged.index = index;
  logged.received_ms = ms_since_start(at);
  logged.seq_num = in.seq_num;
  logged.msg_type = in.msg_type;
  logged.cl_ord_id = text_.put("requests.cl_ord_id", in.cl_ord_id.value_or(""));
  logged.orig_cl_ord_id = text_.put("requests.orig_cl_ord_id", in.orig_cl_ord_id.value_or(""));
  logged.poss_dup = in.poss_dup;
  logged.poss_resend = in.poss_resend;
  logged.script = script;
  logged.order_id = script ? scripts_[*script].order_id : std::string{};
  logged.refers_to = std::string{to_string(routing.refers_to)};
  logged.route = std::string{to_string(routing.route)};
  logged.cl_ord_id_used = routing.cl_ord_id_used;
  logged.cl_ord_id_used_by = used_by_json(cl_ord_id);
  logged.answer = "none";
  logged.event_id = note("request_received", {{"index", index},
                                              {"msg_type", std::string(1, in.msg_type)},
                                              {"seq_num", in.seq_num},
                                              {"poss_dup", in.poss_dup},
                                              {"poss_resend", in.poss_resend},
                                              {"cl_ord_id", logged.cl_ord_id},
                                              {"orig_cl_ord_id", logged.orig_cl_ord_id},
                                              {"cl_ord_id_used_by", logged.cl_ord_id_used_by},
                                              {"script", script ? json(scenario_.orders[*script].id) : json(nullptr)},
                                              {"refers_to", logged.refers_to},
                                              {"route", logged.route}});
  // Its ClOrdID is spent, unless the request named no order at all (FaultHex
  // policy: a client that corrects a mistyped OrigClOrdID may keep ClOrdID).
  if (routing.is_new() && routing.route != Route::unknown_order) {
    spend(cl_ord_id, ClOrdIdUse{.msg_type = in.msg_type, .event_id = logged.event_id});
    earlier_requests_.push_back(EarlierRequest{.kind = request.facts.kind,
                                               .cl_ord_id = cl_ord_id,
                                               .body = in.body,
                                               .order = script,
                                               .refers_to = routing.refers_to});
  }
  requests_.push_back(std::move(logged));
  auto &record = requests_.back();
  request.record = requests_.size() - 1;
  const auto refused = [&](std::size_t s) {
    if (!an_orders(cl_ord_id)) {
      scripts_[s].refused_cl_ord_ids.push_back(cl_ord_id);
    }
  };

  // Identity first: a repeat changes nothing and decides nothing.
  if (routing.route == Route::duplicate_delivery) {
    record.decision = "duplicate_delivery";
    classify_input("conformant", record.event_id, "repeated delivery of a request already received");
    return;
  }
  if (routing.route == Route::unanswerable) {
    record.decision = "unanswered";
    classify_input("fix_violation", record.event_id, "a request without ClOrdID or OrigClOrdID");
    return;
  }

  ScriptRun *owner = script ? &scripts_[*script] : nullptr;
  ExpectRecord *active = owner && owner->active ? &owner->expects[*owner->active] : nullptr;
  // The expect this request would decide: the open one, else the next one.
  ExpectRecord *expected = active;
  if (owner != nullptr && expected == nullptr) {
    if (const auto upcoming = next_expect(*script)) {
      expected = &owner->expects[*upcoming];
    }
  }
  // The order's script can still be waiting for the client only while it runs.
  const bool awaiting = owner != nullptr && owner->state == ScriptState::running && expected != nullptr;

  if (routing.route == Route::missing_price) {
    // A limit replace without a price lacks a conditionally required field:
    // a BusinessMessageReject, reason 5 (FIX 4.4 Vol 1).
    fixtures::OrderRefusal bmr;
    bmr.form = fixtures::OrderRefusal::Form::business_reject;
    bmr.ref_seq_num = in.seq_num;
    bmr.ref_msg_type = "G";
    bmr.business_reject_reason = 5;
    bmr.business_reject_ref_id = in.cl_ord_id.value_or("");
    bmr.text = routing.text;
    const bool before = engine.logged_on();
    const auto sent = engine.refuse(bmr);
    record.answer = "business_message_reject";
    record.text = routing.text;
    record.hand_off =
        std::string{to_string(classify_hand_off(sent.has_value(), before, fixtures::logged_on_at_hand_off(sent)))};
    classify_input("fix_violation", record.event_id, "a limit replace without Price (44)");
    note("business_message_reject_sent", {{"ref_msg_type", "G"}, {"reason", 5}, {"text", routing.text},
                                          {"hand_off", record.hand_off}});
    if (owner) {
      refused(*script);
    }
    if (awaiting) {
      auto &target = *expected;
      observe(target, request, record);
      target.mismatch = {"limit_px"};
      target.answer = "BusinessMessageReject, reason 5";
      record.decision = "expectation_failed";
      fail_expectation(*script, target, ExpectResult::mismatch, "the replace carries no Price (44) for a limit order");
    } else {
      record.decision = "refused";
    }
    return;
  }

  if (routing.route != Route::valid) {
    // Refused by routing: OrderCancelReject with the routing's reason.
    const bool overtaken = owner != nullptr && routing.route == Route::stale_version
                           && routing.refers_to == RefersTo::refused
                           && std::ranges::find(owner->overtaken_cl_ord_ids, in.orig_cl_ord_id.value_or(""))
                                  != owner->overtaken_cl_ord_ids.end();
    const auto hand_off = send_cancel_reject(engine, script, request.facts, routing.cxl_rej_reason, routing.text, record,
                                             std::nullopt, false, &routing.reject_orig_cl_ord_id);
    const bool about_order = owner != nullptr;
    if (about_order) {
      refused(*script); // a reused ClOrdID too: refused for two orders, it names neither
    }
    if (about_order && (routing.route == Route::already_pending || overtaken)) {
      owner->overtaken_cl_ord_ids.push_back(in.cl_ord_id.value_or(""));
    }
    const bool conformant = routing.route == Route::already_pending || routing.route == Route::too_late || overtaken;
    classify_input(conformant ? "conformant" : routing.route == Route::unknown_order ? "unsupported_by_scenario" : "fix_violation",
                   record.event_id, routing.text);
    // A new, unambiguously wrong request about an order whose client
    // expectation is open (or next) decides it (O5). A competing request
    // while one is open (whatever the reason of its refusal), a late link of
    // its chain and a request after the end (102=0) do not.
    const bool request_open = about_order && views[*script].request_open;
    const bool decides = awaiting && !conformant && !request_open;
    if (decides) {
      auto &target = *expected;
      observe(target, request, record);
      target.mismatch = {std::string{to_string(routing.route)}};
      target.answer = std::format("OrderCancelReject, CxlRejReason {} ({})", routing.cxl_rej_reason, routing.text);
      record.decision = "expectation_failed";
      fail_expectation(*script, target, ExpectResult::mismatch,
                       std::format("the {} was refused: {}", message_name(request.facts.kind), routing.text));
    } else {
      record.decision = "refused";
      if (!about_order || !awaiting || !conformant) {
        ++unexpected_count_;
        refused_while_pending_ += routing.route == Route::already_pending ? 1U : 0U;
        if (unexpected_.size() < kMaxListed) {
          unexpected_.push_back(json{{"event_id", record.event_id},
                                     {"kind", cancel ? "order_cancel_request" : "order_cancel_replace_request"}});
        }
      }
    }
    (void)hand_off;
    return;
  }

  // A valid request about a known order.
  if (active != nullptr) {
    decide_expectation(engine, *script, request, false);
    return;
  }
  if (awaiting) {
    auto &target = *expected;
    // F-M48: held only when the script stands right before this expect --
    // every earlier step done -- and the request was registered after the
    // hand-off of the report before it began. Otherwise the client cannot
    // have acted on what the scenario puts before the expectation.
    // Repeats change nothing the client acts on: a script whose only steps
    // left before the expect are repeat_report stands at its point (D-M13-05).
    bool at_point = owner->next <= target.step;
    for (std::size_t k = owner->next; at_point && k < target.step; ++k) {
      at_point = scenario_.orders[*script].steps[k].action == Action::repeat_report;
    }
    const bool after_report = owner->handoff && at >= owner->handoff->started;
    if (at_point && after_report) {
      record.decision = "held";
      owner->held = request;
      json held{{"script", scenario_.orders[*script].id}, {"step", target.step},
                {"request_event_id", record.event_id}};
      if (has_repeats_) {
        // M1.3: the step whose hand-off the request came after; a repeat is never it.
        held["after_step"] = owner->handoff->step ? json(*owner->handoff->step) : json(nullptr);
      }
      note("request_held", held);
      classify_input("conformant", record.event_id, "held for the next expect");
      return;
    }
    observe(target, request, record);
    target.mismatch = {"timing"};
    const auto &before_step = scenario_.orders[*script].steps[at_point ? target.step - 1 : owner->next];
    const auto answered = send_cancel_reject(engine, script, request.facts, 2, "scenario_request_before_expected_point",
                                             record);
    target.answer =
        std::format("OrderCancelReject, CxlRejReason 2 (scenario_request_before_expected_point), {}", to_string(answered));
    refused(*script);
    record.decision = "expectation_failed";
    classify_input("conformant", record.event_id, "a request before the scenario's expected point");
    fail_expectation(*script, target, ExpectResult::premature,
                     std::format("the {} arrived before the report of step {} ({}) was handed to the FIX engine",
                                 message_name(request.facts.kind), at_point ? target.step - 1 : owner->next,
                                 to_string(before_step.action)));
    return;
  }
  // No expectation of this order is left: answered as M1.1 answers it.
  record.decision = "not_handled";
  send_cancel_reject(engine, script, request.facts, 99,
                     cancel ? "cancel_requests_not_supported" : "replace_requests_not_supported", record);
  refused(*script);
  classify_input("unsupported_by_scenario", record.event_id,
                 cancel ? "order_cancel_request" : "order_cancel_replace_request");
  ++unexpected_count_;
  if (unexpected_.size() < kMaxListed) {
    unexpected_.push_back(json{{"event_id", record.event_id},
                               {"kind", cancel ? "order_cancel_request" : "order_cancel_replace_request"}});
  }
  if (scenario_.on_unexpected == UnexpectedPolicy::end_run) {
    end_by_policy(engine, cancel ? "an OrderCancelRequest arrived" : "an OrderCancelReplaceRequest arrived");
  }
}

void ScenarioRun::activate_expect(fixtures::BrokerEngine &engine, std::size_t i) {
  auto &script = scripts_[i];
  auto &record = script.steps.back();
  auto *e = expect_at_step(i, script.next);
  if (e == nullptr) {
    script.state = ScriptState::failed;
    script.detail = "internal: an expect step without its record";
    return;
  }
  const auto now = Clock::now();
  e->result = ExpectResult::waiting;
  e->activated_ms = ms_since_start(now);
  e->deadline_ms = e->activated_ms + e->within_ms;
  e->reacts_from_ms = e->activated_ms;
  for (const auto &done : script.steps) { // in order: the last one that reported counts
    const auto action = scenario_.orders[i].steps[done.index].action;
    if (action != Action::expect && action != Action::repeat_report) {
      e->reacts_from_ms = done.actual_ms;
    }
  }
  script.active = static_cast<std::size_t>(e - script.expects.data());
  script.expect_timer = queue_.schedule(now + std::chrono::milliseconds{e->within_ms}, tag(TimerKind::expect_deadline, i));
  record.event_id = note("expectation_activated", {{"script", scenario_.orders[i].id},
                                                   {"step", e->step},
                                                   {"request", model::to_string(e->request)},
                                                   {"within_ms", e->within_ms},
                                                   {"held_request", script.held.has_value()}});
  say(std::format("Script '{}': expecting a {} request within {} ms", scenario_.orders[i].id,
                  model::to_string(e->request), e->within_ms));
  if (script.held) {
    const auto held = *script.held;
    script.held.reset();
    decide_expectation(engine, i, held, true);
  }
}

void ScenarioRun::on_expect_deadline(fixtures::BrokerEngine &engine, std::size_t i) {
  auto &script = scripts_[i];
  if (!script.active || script.state != ScriptState::running) {
    return; // decided or interrupted meanwhile
  }
  auto &e = script.expects[*script.active];
  if (!engine.logged_on()) {
    // The window was not observed to its end with the session up.
    script.active.reset();
    e.result = ExpectResult::not_evaluated;
    e.detail = "the session was not logged on at the end of the window";
    script.state = ScriptState::interrupted;
    script.detail = e.detail;
    e.event_id = note("expectation_not_evaluated", {{"script", scenario_.orders[i].id}, {"step", e.step},
                                                    {"reason", e.detail}});
    maybe_finish();
    return;
  }
  script.active.reset();
  const bool some = std::ranges::any_of(
      requests_, [&](const RequestRecord &r) { return r.script == i && r.received_ms >= e.reacts_from_ms; });
  fail_expectation(i, e, ExpectResult::not_received,
                   std::format("no {}{} for this order within {} ms", some ? "new, acceptable " : "",
                               message_name(e.request), e.within_ms));
}

void ScenarioRun::decide_expectation(fixtures::BrokerEngine &engine, std::size_t i, const HeldRequest &request,
                                     bool early) {
  auto &script = scripts_[i];
  auto &e = script.expects[*script.active];
  auto &logged = requests_[request.record];
  observe(e, request, logged);
  e.early = early;
  std::vector<std::string> mismatch;
  if (request.facts.kind != e.request) {
    mismatch.emplace_back("request");
  } else if (e.request == model::RequestKind::replace) {
    if (e.qty && request.routing.qty != e.qty) {
      mismatch.emplace_back("qty");
    }
    if (e.limit_px && request.routing.price != e.limit_px) {
      mismatch.emplace_back("limit_px");
    }
  }
  if (!mismatch.empty()) {
    e.mismatch = mismatch;
    const auto hand_off =
        send_cancel_reject(engine, i, request.facts, 2, "scenario_expectation_mismatch", logged);
    e.answer = std::format("OrderCancelReject, CxlRejReason 2 (scenario_expectation_mismatch), {}", to_string(hand_off));
    script.refused_cl_ord_ids.push_back(request.facts.cl_ord_id.value_or(""));
    logged.decision = "expectation_failed";
    classify_input("conformant", logged.event_id, "a request other than the one the scenario expects");
    std::string what;
    for (const auto &m : mismatch) {
      what += (what.empty() ? "" : ", ") + m;
    }
    fail_expectation(i, e, ExpectResult::mismatch,
                     std::format("expected an {}, received an {} ({} differs)", message_name(e.request),
                                 message_name(request.facts.kind), what));
    return;
  }
  // Met: the broker takes the request; the next steps answer it.
  model::OpenRequest open{.kind = request.facts.kind,
                          .cl_ord_id = request.facts.cl_ord_id.value_or(""),
                          .order_qty = request.routing.qty.value_or(0),
                          .price = request.routing.price,
                          .acknowledged = false};
  if (const auto taken = ledger_.open_request(script.order_id, std::move(open)); !taken) {
    script.active.reset();
    queue_.cancel(script.expect_timer);
    script.state = ScriptState::failed;
    script.detail = std::format("{}: {}", model::to_string(taken.error().kind), taken.error().detail);
    ledger_errors_.push_back(std::format("script '{}' step {}: {}", scenario_.orders[i].id, e.step, script.detail));
    ledger_error_events_.push_back(note("ledger_refused", {{"script", scenario_.orders[i].id}, {"step", e.step},
                                                           {"detail", script.detail}}));
    maybe_finish();
    return;
  }
  queue_.cancel(script.expect_timer);
  script.active.reset();
  e.result = ExpectResult::met;
  snapshot_order(i, e);
  logged.decision = "consumed";
  if (!early) {
    classify_input("conformant", logged.event_id, "the request the scenario expects");
  }
  e.event_id = note("expectation_met", {{"script", scenario_.orders[i].id},
                                        {"step", e.step},
                                        {"request_event_id", logged.event_id},
                                        {"early", early},
                                        {"observed_ms", e.observed_ms}});
  say(std::format("Script '{}': the expected {} request arrived", scenario_.orders[i].id, model::to_string(e.request)));
  auto &step_record = script.steps.back();
  step_record.event_id = e.event_id;
  script.last_done = Clock::now();
  script.next += 1;
  if (script.next < scenario_.orders[i].steps.size()) {
    schedule_step(i, script.last_done);
  } else {
    script.state = ScriptState::completed;
    maybe_finish();
  }
}

void ScenarioRun::answer_request_step(fixtures::BrokerEngine &engine, std::size_t i, const Step &step,
                                      StepRecord &record) {
  auto &script = scripts_[i];
  const auto &plan = scenario_.orders[i];
  const auto refusal = ledger_.refuse_request(script.order_id);
  if (!refusal) {
    record.transition = "refused";
    script.state = ScriptState::failed;
    script.detail = std::format("{}: {}", model::to_string(refusal.error().kind), refusal.error().detail);
    record.detail = script.detail;
    ledger_errors_.push_back(std::format("script '{}' step {}: {}", plan.id, script.next, script.detail));
    record.event_id = note("ledger_refused", {{"script", plan.id}, {"step", script.next}, {"detail", script.detail},
                                              {"stages", stages_json(record)}});
    ledger_error_events_.push_back(record.event_id);
    maybe_finish();
    return;
  }
  record.transition = "committed";
  const bool done = refusal->ord_status == model::OrdStatus::Filled || model::is_terminal(refusal->ord_status);
  const int reason = step.cxl_rej_reason.value_or(done ? 0 : 2);
  const std::string text = !step.text.empty() ? step.text : reason == 0 ? "too_late" : reason == 2 ? "broker_option" : "other";
  RequestFacts facts{.kind = refusal->kind,
                     .cl_ord_id = refusal->cl_ord_id,
                     .orig_cl_ord_id = refusal->orig_cl_ord_id,
                     .order_id = std::nullopt,
                     .side = std::nullopt,
                     .symbol = std::nullopt,
                     .order_qty = std::nullopt,
                     .price = std::nullopt,
                     .ord_type = std::nullopt,
                     .body = {}};
  RequestRecord logged;
  logged.index = requests_.size();
  logged.cl_ord_id = text_.put("requests.cl_ord_id", refusal->cl_ord_id);
  logged.orig_cl_ord_id = text_.put("requests.orig_cl_ord_id", refusal->orig_cl_ord_id);
  const auto hand_off = send_cancel_reject(engine, i, facts, reason, text, logged, script.next,
                                          script.referenced.at(script.next));
  record.receipt = last_cancel_reject_receipt_;
  if (script.referenced.at(script.next)) {
    record.cancel_reject = last_cancel_reject_; // only a repeat's source keeps it
  }
  script.refused_cl_ord_ids.push_back(refusal->cl_ord_id);
  record.report = json{{"msg_type", "9"},
                       {"cl_ord_id", logged.cl_ord_id},
                       {"orig_cl_ord_id", logged.orig_cl_ord_id},
                       {"cxl_rej_reason", reason},
                       {"ord_status", std::string(1, fix_status(refusal->ord_status))},
                       {"text", text}};
  record.hand_off = hand_off;
  record.event_id = script.cancel_rejects.empty() ? 0 : script.cancel_rejects.back().value("event_id", std::uint64_t{0});
  if (hand_off == HandOff::not_attempted) {
    script.state = ScriptState::failed;
    script.detail = "the OrderCancelReject failed its pre-send check";
    record.detail = script.detail;
    record.event_id = pre_send_events_.empty() ? 0 : pre_send_events_.back();
    maybe_finish();
    return;
  }
  if (record.hand_off != HandOff::handed_to_session) {
    script.state = ScriptState::interrupted;
    script.detail = std::format("the OrderCancelReject was not confirmed handed to the session ({})", to_string(hand_off));
    record.detail = script.detail;
    maybe_finish();
    return;
  }
  script.last_done = Clock::now();
  script.next += 1;
  if (script.next < plan.steps.size()) {
    schedule_step(i, script.last_done);
    return;
  }
  script.state = ScriptState::completed;
  maybe_finish();
}

// ---------------------------------------------------------------------------
// M1.3 Application Replay
// ---------------------------------------------------------------------------

void ScenarioRun::remember_transmission(const std::optional<fixtures::SendReceipt> &receipt, std::uint64_t event_id,
                                        std::string_view kind, std::optional<std::size_t> script,
                                        std::optional<std::size_t> step) {
  if (!receipt || !receipt->observed || receipt->msg_seq_num == 0) {
    return;
  }
  transmissions_.try_emplace(std::pair{receipt->session_ordinal, receipt->msg_seq_num},
                             Transmission{.event_id = event_id,
                                          .kind = std::string{kind},
                                          .msg_type = receipt->msg_type,
                                          .script = script,
                                          .step = step});
}

/// A repeat_report step sends the report its source step sent, again, as a
/// new application message. The ledger is read, never changed: no
/// transition, no ExecID, no hand-off boundary for F-M48. Four checks stand
/// between the source and the wire: the ledger still holds the report first
/// sent (R-1); the retained copy is the message that report maps to (R-2);
/// toApp finds the outgoing message to be the retained copy under a new
/// header (R-3); toApp saw it go out under a number of its own, after the
/// source's, in the source's session (R-4).
void ScenarioRun::repeat_step(fixtures::BrokerEngine &engine, std::size_t i, const Step &step, StepRecord &record) {
  auto &script = scripts_[i];
  const auto &plan = scenario_.orders[i];
  const auto index = script.next;
  const auto &source_plan = plan.steps.at(step.repeat_source);
  const auto source =
      std::ranges::find_if(script.steps, [&](const StepRecord &r) { return r.index == step.repeat_source; });
  json context{{"script", plan.id},
               {"step", index},
               {"label", step.label},
               {"source_step", step.repeat_source},
               {"source_label", source_plan.label},
               {"source_action", to_string(source_plan.action)},
               {"poss_resend", step.poss_resend},
               {"planned_ms", record.planned_ms},
               {"actual_ms", record.actual_ms},
               {"late_by_ms", record.late_by_ms}};
  const auto stop = [&](RepeatState state, std::string detail, std::string_view event) {
    record.repeat = state;
    record.detail = detail;
    script.state = ScriptState::interrupted;
    script.detail = std::format("the repeat of step {} was {}: {}", step.repeat_source, to_string(state), detail);
    context["state"] = to_string(state);
    context["hand_off"] = to_string(record.hand_off);
    context["detail"] = detail;
    record.event_id = note(event, context);
    repeat_failures_.push_back(std::format("script '{}' step {}: {}", plan.id, index, script.detail));
    repeat_failure_events_.push_back(record.event_id);
    if (record.hand_off == HandOff::submission_unconfirmed) {
      unconfirmed_hand_offs_.push_back(std::format("script '{}' step {}: {}", plan.id, index, script.detail));
      hand_off_events_.push_back(record.event_id);
    }
    maybe_finish();
  };
  // Validation and the script's own order make this unreachable: a script
  // goes no further than a step whose report was not handed to the session.
  if (source == script.steps.end() || source->hand_off != HandOff::handed_to_session || !source->receipt
      || !source->receipt->observed || !source->receipt->retained) {
    stop(RepeatState::not_sent, "the source step's first transmission is not on record", "repeat_not_sent");
    return;
  }
  const auto &first = *source->receipt;
  record.source_event_id = source->event_id;
  context["source_event_id"] = source->event_id;
  context["source_msg_seq_num"] = first.msg_seq_num;
  context["msg_type"] = first.msg_type;
  context["exec_id"] = source->exec_id.empty() ? json(nullptr) : json(source->exec_id);

  std::string mismatch;
  std::string_view ledger_check = "not_applicable"; // an OrderCancelReject is no execution of the ledger
  if (source->cancel_reject) {
    mismatch = engine.retained_mismatch(*first.retained, *source->cancel_reject);
  } else if (!source->sent_report) {
    mismatch = "the report first sent is not on record";
  } else {
    const auto reissued = ledger_.reissue(source->exec_id);
    if (!reissued) {
      mismatch = std::format("the ledger has no report {}: {}", source->exec_id, reissued.error().detail);
    } else if (*reissued != *source->sent_report) {
      mismatch = "the ledger's report differs from the one first sent";
    } else {
      ledger_check = "matched";
      mismatch = engine.retained_mismatch(*first.retained, *reissued);
    }
  }
  if (!mismatch.empty()) {
    stop(RepeatState::not_sent, std::format("the source no longer matches what was first sent: {}", mismatch),
         "repeat_not_sent");
    return;
  }

  const bool before = engine.logged_on();
  const auto sent = engine.replay(*first.retained, fixtures::ReplayOptions{.poss_resend = step.poss_resend});
  const bool after = fixtures::logged_on_at_hand_off(sent);
  RepeatObservation seen{.engine_accepted = sent.has_value(),
                         .logged_on_before = before,
                         .logged_on_after = after,
                         .observed = false,
                         .session_ordinal = 0,
                         .msg_seq_num = 0,
                         .msg_type = {},
                         .source_session_ordinal = first.session_ordinal,
                         .source_msg_seq_num = first.msg_seq_num,
                         .source_msg_type = first.msg_type,
                         .msg_seq_num_taken = false};
  if (sent) {
    seen.observed = sent->observed;
    seen.session_ordinal = sent->session_ordinal;
    seen.msg_seq_num = sent->msg_seq_num;
    seen.msg_type = sent->msg_type;
    seen.msg_seq_num_taken = transmissions_.contains(std::pair{sent->session_ordinal, sent->msg_seq_num});
    record.receipt = *sent;
    context["msg_seq_num"] = sent->msg_seq_num;
  }
  const auto outcome = repeat_outcome(seen);
  record.hand_off = outcome.hand_off;
  if (outcome.state != RepeatState::sent) {
    stop(outcome.state, sent ? outcome.detail : sent.error(),
         outcome.state == RepeatState::not_sent ? "repeat_not_sent" : "repeat_unconfirmed");
    return;
  }
  record.repeat = RepeatState::sent;
  context["state"] = to_string(RepeatState::sent);
  context["hand_off"] = to_string(record.hand_off);
  context["stages"] = json{{"business_transition", "none"},
                           {"report_constructed", "reused"},
                           {"pre_send", "identity_checked"},
                           {"submission", to_string(record.hand_off)},
                           {"delivery", "not_observed"}};
  context["identity"] = json{{"ledger", ledger_check}, {"retained_body", "matched"}, {"outgoing_message", "matched"}};
  context["report"] = source->report;
  record.event_id = note("report_repeated", context);
  remember_transmission(record.receipt, record.event_id, "application_replay", i, index);

  script.last_done = Clock::now();
  script.next += 1;
  if (script.next < plan.steps.size()) {
    schedule_step(i, script.last_done);
    return;
  }
  script.state = ScriptState::completed;
  maybe_finish();
}

detail::SessionEvidence::Transmission ScenarioRun::transmission_of() const {
  if (!has_repeats_) {
    return {};
  }
  return [this](const fixtures::SessionMessageRecord &r) -> json {
    if (!r.ref_seq_num) {
      return nullptr;
    }
    const auto found = transmissions_.find(std::pair{r.session_ordinal, *r.ref_seq_num});
    if (found == transmissions_.end()) {
      return nullptr;
    }
    // The MsgType must agree, whoever matched the number.
    const auto &t = found->second;
    if (r.ref_msg_type && t.msg_type != *r.ref_msg_type) {
      return nullptr;
    }
    return json{{"event_id", t.event_id},
                {"kind", t.kind},
                {"script", t.script ? json(scenario_.orders[*t.script].id) : json(nullptr)},
                {"step", t.step ? json(*t.step) : json(nullptr)}};
  };
}

/// Whether the script got to `step`: it attempted it, went past it, or
/// completed. A repeat it got to and did not send is a gap in the evidence.
bool ScenarioRun::repeat_due(std::size_t i, std::size_t step) const {
  const auto &s = scripts_[i];
  if (s.state == ScriptState::completed) {
    return true;
  }
  return std::ranges::any_of(s.steps, [&](const StepRecord &r) {
    return r.index > step || (r.index == step && r.event_id != 0);
  });
}

json ScenarioRun::repeat_json(std::size_t i, const StepRecord *record, std::size_t step) const {
  const auto &plan = scenario_.orders[i].steps.at(step);
  const auto &source = scenario_.orders[i].steps.at(plan.repeat_source);
  const auto &s = scripts_[i];
  const auto first = std::ranges::find_if(s.steps, [&](const StepRecord &r) { return r.index == plan.repeat_source; });
  const bool known = first != s.steps.end() && first->receipt && first->receipt->observed;
  const bool sent = record != nullptr && record->repeat == RepeatState::sent;
  return json{{"step", step},
              {"label", plan.label},
              {"source_step", plan.repeat_source},
              {"source_label", source.label},
              {"source_action", to_string(source.action)},
              {"msg_type", known ? json(first->receipt->msg_type) : json(nullptr)},
              {"exec_id", known && !first->exec_id.empty() ? json(first->exec_id) : json(nullptr)},
              {"poss_resend", plan.poss_resend},
              {"state", to_string(record != nullptr ? record->repeat : RepeatState::not_reached)},
              {"msg_seq_num", sent && record->receipt ? json(record->receipt->msg_seq_num) : json(nullptr)},
              {"source_msg_seq_num", known ? json(first->receipt->msg_seq_num) : json(nullptr)},
              {"event_id", record != nullptr && record->event_id != 0 ? json(record->event_id) : json(nullptr)},
              {"source_event_id", known ? json(first->event_id) : json(nullptr)}};
}

void ScenarioRun::after_replace(std::size_t i) {
  auto &script = scripts_[i];
  const auto book = ledger_.book();
  const auto found = std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == script.order_id; });
  if (found == book.orders.end()) {
    return;
  }
  // The client's terms are known now: walk what is left over them (§6.5).
  const auto rest = walk_steps(scenario_.orders[i], script.next,
                               WalkState{.side = found->side,
                                         .ord_type = found->ord_type,
                                         .limit = found->price,
                                         .order_qty = found->order_qty,
                                         .cum = found->cum_qty,
                                         .cost = found->executed_cost},
                               tif_of(script.order).value_or(Tif::day));
  if (rest.kind == Applicability::Kind::applicable) {
    return;
  }
  script.state = ScriptState::failed;
  script.detail = std::format("not_applicable_after_replace: {} ({}); pin qty and limit_px in the expect to have the "
                              "scenario checked before the run",
                              rest.detail, rest.code);
  note("step_not_applicable_after_replace", {{"script", scenario_.orders[i].id}, {"code", rest.code},
                                             {"detail", rest.detail}});
}

void ScenarioRun::on_unsupported(std::size_t index) {
  ++unexpected_count_;
  const auto id = note("unsupported_message", {{"count", index}, {"answer", "business_message_reject (by the FIX engine)"}});
  classify_input("unsupported_by_scenario", id, "unsupported_application_message");
  if (unexpected_.size() < kMaxListed) {
    unexpected_.push_back(json{{"event_id", id}, {"kind", "unsupported_application_message"}});
  }
}

// ---------------------------------------------------------------------------
// Verdict and artifacts
// ---------------------------------------------------------------------------

std::vector<std::string> ScenarioRun::ledger_inconsistencies(const model::BookSnapshot &book) const {
  std::vector<std::string> out;
  for (const auto &o : book.orders) {
    const auto bad = [&](std::string what) { out.push_back(std::format("{}: {}", o.order_id, what)); };
    if (o.cum_qty < 0 || o.cum_qty > o.order_qty) {
      bad(std::format("CumQty {} outside 0..{}", o.cum_qty, o.order_qty));
    }
    const bool closed_early = o.status == model::OrdStatus::Rejected || o.status == model::OrdStatus::Canceled
                           || o.status == model::OrdStatus::Expired;
    if (closed_early ? o.leaves_qty != 0 : o.cum_qty + o.leaves_qty != o.order_qty) {
      bad(std::format("LeavesQty {} does not follow from CumQty {} and status {}", o.leaves_qty, o.cum_qty,
                      model::to_string(o.status)));
    }
    if (o.status == model::OrdStatus::Filled && o.cum_qty != o.order_qty) {
      bad("Filled with quantity left");
    }
    if (o.status == model::OrdStatus::Rejected && o.cum_qty != 0) {
      bad("Rejected with an execution");
    }
    const auto avg = o.cum_qty == 0 ? std::optional<model::PriceE6>{model::PriceE6{}}
                                    : model::average_price_6(o.executed_cost, o.cum_qty);
    if (!avg || *avg != o.avg_px6) {
      bad("AvgPx does not follow from the executed notional");
    }
  }
  for (const auto &e : ledger_errors_) {
    out.push_back(e);
  }
  return out;
}

const ExpectRecord *ScenarioRun::first_failed_expectation(std::size_t *script) const {
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    for (const auto &e : scripts_[i].expects) {
      if (decided_against(e.result)) {
        if (script != nullptr) {
          *script = i;
        }
        return &e;
      }
    }
  }
  return nullptr;
}

json ScenarioRun::client_expectations_json() const {
  if (!has_expect_) {
    return json{{"status", "none"}, {"counts", json::object()}, {"listed", json::array()}};
  }
  std::map<std::string, std::size_t> counts;
  bool failed = false;
  bool all_met = true;
  json listed = json::array();
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    for (const auto &e : scripts_[i].expects) {
      counts[std::string{to_string(e.result)}] += 1;
      failed = failed || decided_against(e.result);
      all_met = all_met && e.result == ExpectResult::met;
      json expected{{"request", model::to_string(e.request)}, {"within_ms", e.within_ms}};
      if (e.qty) {
        expected["qty"] = std::to_string(*e.qty);
      }
      if (e.limit_px) {
        expected["limit_px"] = e.limit_px->to_string();
      }
      json observed = nullptr;
      if (e.request_index) {
        observed = json{{"request", e.observed_request},
                        {"received_ms", e.observed_ms},
                        {"refers_to", e.refers_to},
                        {"route", e.route},
                        {"request_index", *e.request_index}};
        if (!e.observed_qty.empty()) {
          observed["qty"] = e.observed_qty;
        }
        if (!e.observed_px.empty()) {
          observed["limit_px"] = e.observed_px;
        }
      }
      const bool decided = e.result != ExpectResult::not_reached && e.result != ExpectResult::waiting;
      listed.push_back(json{{"script", scenario_.orders[i].id},
                            {"step", e.step},
                            {"result", to_string(e.result)},
                            {"expected", expected},
                            {"activated_ms", e.activated_ms < 0 ? json(nullptr) : json(e.activated_ms)},
                            {"deadline_ms", e.deadline_ms < 0 ? json(nullptr) : json(e.deadline_ms)},
                            {"held_before_activation", e.early},
                            {"observed", observed},
                            {"mismatch", e.mismatch},
                            {"detail", e.detail},
                            {"order_qty", decided && !e.ord_status.empty() ? json(e.order_qty) : json(nullptr)},
                            {"cum_qty", decided && !e.ord_status.empty() ? json(e.cum_qty) : json(nullptr)},
                            {"leaves_qty", decided && !e.ord_status.empty() ? json(e.leaves_qty) : json(nullptr)},
                            {"ord_status", e.ord_status.empty() ? json(nullptr) : json(e.ord_status)},
                            {"broker_answer", e.answer.empty() ? json(nullptr) : json(e.answer)},
                            {"event_id", e.event_id == 0 ? json(nullptr) : json(e.event_id)}});
    }
  }
  const std::string_view status = failed ? "fail" : all_met ? "pass" : "not_evaluated";
  return json{{"status", status},
              {"counts", counts},
              {"listed", listed},
              {"meaning", "what the scenario's expect steps required of the external application and what it did. "
                          "met: the request came in time and as written; mismatch: a different request about the "
                          "order came; premature: a request came before the report the scenario puts before the "
                          "expectation was handed to the FIX engine; not_received: the window passed whole with the "
                          "session up; not_evaluated / not_reached: no verdict about the client"}};
}

json ScenarioRun::requests_json() const {
  json listed = json::array();
  for (std::size_t k = 0; k < requests_.size() && k < kMaxListed; ++k) {
    const auto &r = requests_[k];
    listed.push_back(json{{"index", r.index},
                          {"msg_type", std::string(1, r.msg_type)},
                          {"seq_num", r.seq_num},
                          {"received_ms", r.received_ms},
                          {"cl_ord_id", r.cl_ord_id},
                          {"orig_cl_ord_id", r.orig_cl_ord_id},
                          {"sent_orig_cl_ord_id", r.sent_orig_cl_ord_id ? json(*r.sent_orig_cl_ord_id) : json(nullptr)},
                          {"poss_dup", r.poss_dup},
                          {"poss_resend", r.poss_resend},
                          {"script", r.script ? json(scenario_.orders[*r.script].id) : json(nullptr)},
                          {"order_id", r.order_id.empty() ? json(nullptr) : json(r.order_id)},
                          {"refers_to", r.refers_to},
                          {"route", r.route},
                          {"cl_ord_id_used_by", r.cl_ord_id_used_by},
                          {"decision", r.decision},
                          {"answer", r.answer},
                          {"cxl_rej_reason", r.cxl_rej_reason < 0 ? json(nullptr) : json(r.cxl_rej_reason)},
                          {"text", r.text.empty() ? json(nullptr) : json(r.text)},
                          {"hand_off", r.hand_off.empty() ? json(nullptr) : json(r.hand_off)},
                          {"event_id", r.event_id}});
  }
  return json{{"count", requests_.size()}, {"listed", listed}};
}

/// The lines behind a verdict that is not PASS, from what the run already
/// decided: nothing is matched or judged again here.
std::vector<std::string> ScenarioRun::diagnosis(Status status) const {
  std::vector<std::string> out;
  std::size_t i = 0;
  if (const auto *e = first_failed_expectation(&i); e != nullptr) {
    explain_expectation(out, *e, i);
    return out;
  }
  if (status != Status::error || !listening_) {
    return out; // a run that never listened: its summary is the whole story
  }
  if (logon_id_ == 0) {
    out = explain_no_session(termination_, options_.config.session, endpoint_, arrivals_, logon_decision_, text_);
    if (!out.empty()) {
      return out;
    }
  }
  explain_unmatched(out);
  explain_open_scripts(out);
  return out;
}

/// Each refused order against every script it could have taken. With several,
/// none is presented as the intended one.
void ScenarioRun::explain_unmatched(std::vector<std::string> &out) const {
  constexpr std::size_t kMost = 5;
  for (std::size_t n = 0; n < unmatched_.size(); ++n) {
    if (n == kMost) {
      out.push_back(std::format("... and {} more (summary.json: unmatched_orders)", unmatched_count_ - n));
      return;
    }
    const auto &order = unmatched_[n];
    const auto code = order.at("code").get<std::string>();
    const auto &candidates = order.at("candidates");
    if (order.contains("unreadable")) {
      out.push_back(std::format("An order could not be taken: {}",
                                order.at("unreadable").at("detail").get<std::string>()));
      continue;
    }
    if (code != std::string{"no_matching_script"}) {
      out.push_back(std::format("An order could not be taken: {}", code));
      continue;
    }
    if (candidates.empty()) {
      out.push_back(std::format("An order arrived that no script was left for: the scenario has {} order(s), and each "
                                "script takes one",
                                scenario_.orders.size()));
      continue;
    }
    out.push_back(candidates.size() == 1
                      ? std::string{"An order did not match the scenario:"}
                      : std::format("An order matched none of the {} free scripts:", candidates.size()));
    for (std::size_t k = 0; k < candidates.size(); ++k) {
      if (k == kMost) {
        out.push_back(std::format("  ... and {} more scripts (summary.json: unmatched_orders)", candidates.size() - k));
        break;
      }
      const auto &c = candidates.at(k);
      const auto script = c.at("script").get<std::string>();
      if (!c.contains("mismatches")) {
        out.push_back(std::format("  script {}: {}", script, c.value("detail", c.at("result").get<std::string>())));
        continue;
      }
      for (const auto &m : c.at("mismatches")) {
        out.push_back(std::format("  script {}: {} expected {}, observed {}", script, field_name(m.at("tag").get<int>()),
                                  m.at("expected").get<std::string>(), m.at("observed").get<std::string>()));
      }
    }
  }
}

/// What the scenario was still waiting for when the run ended. The window was
/// not observed whole, so this never says what the client would have done.
void ScenarioRun::explain_open_scripts(std::vector<std::string> &out) const {
  for (const auto &refusal : session_evidence_.engine_refusals()) {
    out.push_back(std::format("{}; the scenario never saw it", refusal));
  }
  if (conflicting_orders_ > 0
      && std::ranges::any_of(scripts_, [](const ScriptRun &s) { return s.state == ScriptState::unbound; })) {
    out.push_back(std::format("{} order(s) were refused for a ClOrdID already used in the run; a new order, a corrected "
                              "one too, needs a new ClOrdID",
                              conflicting_orders_));
  }
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    const auto &id = scenario_.orders[i].id;
    if (scripts_[i].state == ScriptState::unbound && unmatched_count_ == 0) {
      out.push_back(std::format("Script '{}' never got its order; the run ended by {}", id, to_string(termination_)));
    }
    for (const auto &e : scripts_[i].expects) {
      if (e.result == ExpectResult::not_evaluated) {
        out.push_back(std::format("Script '{}', step {}: {} was expected within {} ms, but the wait was cut short: {}",
                                  id, e.step, message_name(e.request), e.within_ms, e.detail));
      }
    }
  }
}

/// A request that did not come: what came instead. A repeat and a refused
/// request are what the client may have taken for it, also when they came
/// before the window opened, after the request the script took last.
void ScenarioRun::explain_not_received(std::vector<std::string> &out, const ExpectRecord &e,
                                       std::size_t script) const {
  constexpr std::size_t kMost = 5;
  std::size_t from = 0;
  for (const auto &earlier : scripts_[script].expects) {
    if (earlier.step < e.step && earlier.result == ExpectResult::met && earlier.request_index) {
      from = std::max(from, *earlier.request_index + 1);
    }
  }
  std::vector<std::string> about;
  bool some = false; // a request since the report before the step: the client cannot see the window open
  std::size_t unnamed = 0;
  std::size_t unnamed_reused = 0;
  std::size_t ambiguous = 0;
  for (std::size_t k = from; k < requests_.size(); ++k) {
    const auto &r = requests_[k];
    if (r.received_ms > e.deadline_ms) {
      break;
    }
    if (!r.script) {
      if (r.received_ms >= e.reacts_from_ms && r.decision != "duplicate_delivery") {
        const bool several = r.refers_to == to_string(RefersTo::ambiguous);
        ambiguous += several ? 1U : 0U;
        unnamed += several ? 0U : 1U;
        unnamed_reused += !several && r.cl_ord_id_used ? 1U : 0U;
      }
      continue;
    }
    if (*r.script != script) {
      continue;
    }
    some = some || r.received_ms >= e.reacts_from_ms;
    const auto what = r.msg_type == 'F' ? message_name(model::RequestKind::cancel) : message_name(model::RequestKind::replace);
    if (r.decision == "duplicate_delivery") {
      about.push_back(std::format("  at {} ms, {} ClOrdID {}: repeats a request already received (same ClOrdID, same "
                                  "content), so it was ignored; a new request needs a new ClOrdID",
                                  r.received_ms, what, r.cl_ord_id));
    } else {
      about.push_back(std::format("  at {} ms, {} ClOrdID {}: refused, CxlRejReason {} ({})", r.received_ms, what,
                                  r.cl_ord_id, r.cxl_rej_reason, r.text));
    }
  }
  out.push_back(std::format("Observed: no {}request about this order in the window ({} ms to {} ms)",
                            some ? "usable " : "", e.activated_ms, e.deadline_ms));
  if (!about.empty()) {
    out.emplace_back("Requests about this order that did not count:");
    for (std::size_t k = 0; k < about.size() && k < kMost; ++k) {
      out.push_back(about[k]);
    }
    if (about.size() > kMost) {
      out.push_back(std::format("  ... and {} more (summary.json: requests)", about.size() - kMost));
    }
  }
  if (unnamed > 0) {
    out.push_back(std::format("Also observed: {} request(s) naming no order of this run (summary.json: requests)",
                              unnamed));
  }
  if (unnamed_reused > 0) {
    out.push_back(std::format("  {} of them with a ClOrdID already used; a new request needs a new ClOrdID",
                              unnamed_reused));
  }
  if (ambiguous > 0) {
    out.push_back(std::format("Also observed: {} request(s) whose OrigClOrdID more than one order uses; no order was "
                              "touched (summary.json: requests)",
                              ambiguous));
  }
}

void ScenarioRun::explain_expectation(std::vector<std::string> &out, const ExpectRecord &failed,
                                      std::size_t script) const {
  const auto *e = &failed;
  const auto &id = scenario_.orders[script].id;
  out.push_back(std::format("Script '{}', step {}: expected {}{} within {} ms", id, e->step,
                            message_name(e->request),
                            e->qty ? std::format(" (qty {}{})", *e->qty,
                                                 e->limit_px ? std::format(", limit_px {}", e->limit_px->to_string())
                                                             : std::string{})
                                   : std::string{},
                            e->within_ms));
  switch (e->result) {
  case ExpectResult::not_received:
    explain_not_received(out, *e, script);
    break;
  case ExpectResult::premature:
    out.push_back(std::format("Observed: a {} request at {} ms, before the scenario's expected point",
                              e->observed_request, e->observed_ms));
    break;
  default:
    out.push_back(std::format("Observed: a {} request at {} ms{}{}", e->observed_request, e->observed_ms,
                              e->observed_qty.empty() ? std::string{} : std::format(", qty {}", e->observed_qty),
                              e->observed_px.empty() ? std::string{} : std::format(", limit_px {}", e->observed_px)));
    break;
  }
  if (e->route == to_string(Route::duplicate_cl_ord_id) && e->request_index && *e->request_index < requests_.size()) {
    out.push_back(std::format("ClOrdID {} was already used in this session, with other content; a new request needs a "
                              "new ClOrdID",
                              requests_[*e->request_index].cl_ord_id));
  }
  out.push_back(std::format("Why: {}", e->detail));
  if (!e->ord_status.empty()) {
    out.push_back(std::format("Order then: status {}, cum {}, leaves {}", e->ord_status, e->cum_qty, e->leaves_qty));
  }
  if (!e->answer.empty()) {
    out.push_back(std::format("Broker answered: {}", e->answer));
  }
  out.emplace_back("Details: summary.json client_expectations, events.jsonl");
}

std::vector<Check> ScenarioRun::checks(const fixtures::EngineCounters &counters, const model::BookSnapshot &book,
                                       bool journal_ok, const std::string &journal_detail) const {
  std::vector<Check> out;
  const auto add = [&](CheckKind kind, std::string id, std::string statement, bool satisfied, std::string observed,
                       std::vector<std::uint64_t> evidence) {
    std::erase(evidence, 0U);
    out.push_back(Check{.id = std::move(id),
                        .kind = kind,
                        .statement = std::move(statement),
                        .satisfied = satisfied,
                        .observed = std::move(observed),
                        .evidence = std::move(evidence)});
  };
  add(CheckKind::evidence, "serve.listening", endpoint_.statement(), listening_,
      listening_ ? "bound" : listen_error_, {listening_id_});
  if (listening_) {
    add(CheckKind::evidence, "serve.session_established", "the configured initiator logged on",
        counters.logons > 0,
        counters.logons > 0 ? "logged on" : std::format("no session; the run ended by {}", to_string(termination_)),
        {logon_id_ != 0 ? logon_id_ : logon_decision_id_});
  }
  if (counters.logons > 0) {
    // F-M08: every script is an obligation.
    std::size_t done = 0;
    std::string first_open;
    std::vector<std::uint64_t> evidence;
    for (std::size_t i = 0; i < scripts_.size(); ++i) {
      const auto &s = scripts_[i];
      // A script stopped by a failed client expectation has its answer: the
      // expectation check below carries the verdict (O1).
      if (s.state == ScriptState::completed || (has_expect_ && s.state == ScriptState::expectation_failed)) {
        ++done;
        if (!s.steps.empty()) {
          evidence.push_back(s.steps.back().event_id);
        }
      } else if (first_open.empty()) {
        first_open = std::format("script '{}' is {}{}", scenario_.orders[i].id, to_string(s.state),
                                 s.detail.empty() ? std::string{} : std::format(" ({})", s.detail));
      }
    }
    std::string observed = done == scripts_.size()
                               ? std::format("{} of {} completed", done, scripts_.size())
                               : std::format("{} of {} completed; {}; the run ended by {}", done, scripts_.size(),
                                             first_open, to_string(termination_));
    if (done < scripts_.size()) {
      // F-M15: an order the FIX engine refused never reached the scenario.
      if (const auto refusals = session_evidence_.engine_refusals(); !refusals.empty()) {
        observed += std::format("; {}{} (summary.json: session.session_rejects)", refusals.front(),
                                refusals.size() > 1 ? std::format(", and {} more", refusals.size() - 1) : std::string{});
        for (const auto id : session_evidence_.engine_refusal_events()) {
          evidence.push_back(id);
        }
      }
    }
    add(CheckKind::evidence, "scenario.all_scripts_completed",
        has_expect_ ? "every script of the scenario was bound to an order and completed, or stopped at a failed client "
                      "expectation"
                    : "every script of the scenario was bound to an order and completed",
        done == scripts_.size(), observed, evidence);
    if (has_expect_) {
      std::size_t at = 0;
      const auto *failed = first_failed_expectation(&at);
      std::vector<std::uint64_t> ids;
      std::size_t met = 0;
      std::size_t total = 0;
      for (const auto &s : scripts_) {
        for (const auto &e : s.expects) {
          ++total;
          met += e.result == ExpectResult::met ? 1U : 0U;
        }
      }
      if (failed != nullptr) {
        ids.push_back(failed->event_id);
      }
      add(CheckKind::expectation, "client.expectations_met",
          "every expect step the scenario reached was met by the external application", failed == nullptr,
          failed == nullptr ? std::format("{} of {} met", met, total)
                            : std::format("script '{}' step {}: {} -- {}", scenario_.orders[at].id, failed->step,
                                          to_string(failed->result), failed->detail),
          ids);
    }
    add(CheckKind::evidence, "scenario.reports_handed_off",
        "every report the scenario's steps produced was handed to a logged-on session",
        unconfirmed_hand_offs_.empty(),
        unconfirmed_hand_offs_.empty() ? "all handed to the session" : unconfirmed_hand_offs_.front(), hand_off_events_);
    add(CheckKind::evidence, "scenario.pre_send_checks_passed",
        "every report passed its pre-send check before it could be sent", pre_send_failures_.empty(),
        pre_send_failures_.empty() ? "all passed" : pre_send_failures_.front(), pre_send_events_);
    if (has_repeats_) {
      // M1.3 (F-M113): every repeat the run got to went out as a new message
      // of its own -- a MsgSeqNum and an event no other step claims. A repeat
      // after a failed client expectation is simply not reached.
      std::string first_gap = repeat_failures_.empty() ? std::string{} : repeat_failures_.front();
      std::vector<std::uint64_t> ids = repeat_failure_events_;
      std::set<std::pair<std::size_t, std::uint64_t>> numbers;
      std::set<std::uint64_t> events;
      std::size_t sent = 0;
      std::size_t planned = 0;
      for (std::size_t i = 0; i < scripts_.size(); ++i) {
        const auto &steps = scenario_.orders[i].steps;
        for (std::size_t k = 0; k < steps.size(); ++k) {
          if (steps[k].action != Action::repeat_report) {
            continue;
          }
          ++planned;
          const auto r = std::ranges::find_if(scripts_[i].steps, [&](const StepRecord &x) { return x.index == k; });
          const bool is_sent = r != scripts_[i].steps.end() && r->repeat == RepeatState::sent;
          std::string gap;
          if (is_sent) {
            const bool numbered = r->receipt && r->receipt->observed && r->receipt->msg_seq_num != 0;
            if (!numbered || !numbers.emplace(r->receipt->session_ordinal, r->receipt->msg_seq_num).second
                || r->event_id == 0 || !events.insert(r->event_id).second) {
              gap = "its transmission is not its own";
            } else {
              ++sent;
              continue;
            }
          } else if (repeat_due(i, k) && (r == scripts_[i].steps.end() || r->repeat == RepeatState::not_reached)) {
            gap = "the script went past it, and it was not sent";
          } else {
            continue; // not reached, or already counted among the failures
          }
          if (first_gap.empty()) {
            first_gap = std::format("script '{}' step {}: {}", scenario_.orders[i].id, k, gap);
          }
          if (r != scripts_[i].steps.end()) {
            ids.push_back(r->event_id);
          }
        }
      }
      add(CheckKind::evidence, "scenario.repeats_sent",
          "every repeat_report the run reached was handed to a logged-on session as a new message of its own, after "
          "its source, in the same session",
          first_gap.empty(),
          !first_gap.empty() ? first_gap
          : sent == planned  ? std::format("{} of {} sent", sent, planned)
                             : std::format("{} of {} sent; the rest not reached", sent, planned),
          ids);
    }
  }
  add(CheckKind::evidence, "scenario.queue_within_capacity",
      std::format("no inbound event was lost: at most {} were waiting at once", queue_.capacity()),
      !queue_.overflowed(), queue_.overflowed() ? "the event queue overflowed" : "within capacity", {});
  const auto inconsistent = ledger_inconsistencies(book);
  add(CheckKind::invariant, "broker.ledger_consistent",
      "the broker's book is consistent: quantities, statuses and AvgPx follow from the recorded executions, and the "
      "broker never broke its own rules",
      inconsistent.empty(), inconsistent.empty() ? std::format("{} order(s) consistent", book.orders.size())
                                                 : inconsistent.front(),
      ledger_error_events_);
  add(CheckKind::invariant, "serve.lifecycle_consistent", "the run moved only through allowed lifecycle states",
      illegal_transition_.empty(), illegal_transition_.empty() ? "consistent" : illegal_transition_, {});
  add(CheckKind::evidence, "scenario.broker_state_recorded", "broker_state.json was written", broker_state_written_,
      broker_state_written_ ? "written" : broker_state_error_, {});
  add(CheckKind::evidence, "journal.complete", "every event of the run was written to events.jsonl", journal_ok,
      journal_detail, {end_id_});
  return out;
}

json ScenarioRun::scripts_json() const {
  json out = json::array();
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    const auto &s = scripts_[i];
    // Every planned step: executed (its report handed to the session, or
    // the hold begun), failed (attempted, and the attempt went wrong or was
    // not due), or not_reached.
    json steps = json::array();
    const auto &planned = scenario_.orders[i].steps;
    for (std::size_t k = 0; k < planned.size(); ++k) {
      const auto &plan = planned[k];
      const auto r = std::ranges::find_if(s.steps, [&](const StepRecord &x) { return x.index == k && x.event_id != 0; });
      if (r == s.steps.end()) {
        steps.push_back(json{{"index", k}, {"action", to_string(plan.action)}, {"label", plan.label},
                             {"after_ms", plan.after_ms}, {"state", "not_reached"}});
        if (plan.action == Action::repeat_report) {
          steps.back()["repeat"] = repeat_json(i, nullptr, k);
        }
        continue;
      }
      if (plan.action == Action::repeat_report) {
        // M1.3: the report is the source's; this step adds a transmission.
        steps.push_back(json{{"index", r->index},
                             {"action", to_string(plan.action)},
                             {"label", plan.label},
                             {"after_ms", plan.after_ms},
                             {"state", r->repeat == RepeatState::sent ? "executed" : "failed"},
                             {"planned_ms", r->planned_ms},
                             {"actual_ms", r->actual_ms},
                             {"late_by_ms", r->late_by_ms},
                             {"exec_id", nullptr},
                             {"hand_off", to_string(r->hand_off)},
                             {"stages", nullptr},
                             {"detail", r->detail},
                             {"event_id", r->event_id},
                             {"repeat", repeat_json(i, &*r, k)}});
        continue;
      }
      // An expect sends nothing: it is executed when its expectation was met,
      // and failed when it was reached and not met, whatever the reason
      // (client_expectations says which).
      const auto met = [&] {
        const auto e = std::ranges::find_if(s.expects, [&](const ExpectRecord &x) { return x.step == k; });
        return e != s.expects.end() && e->result == ExpectResult::met;
      };
      const bool executed = plan.action == Action::hold     ? r->detail.empty()
                            : plan.action == Action::expect ? met()
                                                            : r->hand_off == HandOff::handed_to_session;
      steps.push_back(json{{"index", r->index},
                           {"action", to_string(plan.action)},
                           {"label", plan.label},
                           {"after_ms", plan.after_ms},
                           {"state", executed ? "executed" : "failed"},
                           {"planned_ms", r->planned_ms},
                           {"actual_ms", r->actual_ms},
                           {"late_by_ms", r->late_by_ms},
                           {"exec_id", r->exec_id.empty() ? json(nullptr) : json(r->exec_id)},
                           {"hand_off", plan.action == Action::hold ? json(nullptr) : json(to_string(r->hand_off))},
                           {"stages", plan.action == Action::hold ? json(nullptr) : stages_json(*r)},
                           {"detail", r->detail},
                           {"event_id", r->event_id}});
    }
    out.push_back(json{{"id", scenario_.orders[i].id},
                       {"state", to_string(s.state)},
                       {"detail", s.detail},
                       {"order_id", s.order_id.empty() ? json(nullptr) : json(s.order_id)},
                       {"cl_ord_id", s.inbound ? json(text_.put("scripts.cl_ord_id", s.order.cl_ord_id)) : json(nullptr)},
                       {"bound_event_id", s.bound_event != 0 ? json(s.bound_event) : json(nullptr)},
                       {"steps_planned", scenario_.orders[i].steps.size()},
                       {"steps", steps}});
  }
  return out;
}

json ScenarioRun::broker_state(const model::BookSnapshot &book) const {
  json orders = json::array();
  for (const auto &o : book.orders) {
    const auto script = std::ranges::find_if(scripts_, [&](const ScriptRun &s) { return s.order_id == o.order_id; });
    orders.push_back(json{
        {"order_id", o.order_id},
        {"cl_ord_id", text_.put("broker_state.cl_ord_id", o.cl_ord_id)},
        {"script", script == scripts_.end() ? json(nullptr)
                                            : json(scenario_.orders[static_cast<std::size_t>(script - scripts_.begin())].id)},
        {"symbol", text_.put("broker_state.symbol", o.symbol)},
        {"side", model::to_string(o.side)},
        {"ord_type", model::to_string(o.ord_type)},
        {"price", o.price ? json(o.price->to_string()) : json(nullptr)},
        {"order_qty", o.order_qty},
        {"cum_qty", o.cum_qty},
        {"leaves_qty", o.leaves_qty},
        {"avg_px", o.avg_px6.to_string()},
        {"executed_notional", o.executed_cost},
        {"status", model::to_string(o.status)},
        {"executions", o.executions},
        {"exec_ids", o.exec_ids}});
    auto &entry = orders.back();
    json trades = json::array();
    json reports = json::array();
    if (script != scripts_.end()) {
      const auto tif = tif_of(script->order);
      entry["time_in_force"] = tif ? json(to_string(*tif)) : json(nullptr);
      const auto &planned = scenario_.orders[static_cast<std::size_t>(script - scripts_.begin())].steps;
      for (const auto &r : script->steps) {
        if (r.exec_id.empty()) {
          continue;
        }
        const auto action = planned[r.index].action;
        reports.push_back(json{{"exec_id", r.exec_id},
                               {"exec_type", r.report.value("exec_type", "")},
                               {"step", r.index},
                               {"hand_off", to_string(r.hand_off)},
                               {"stages", stages_json(r)},
                               {"event_id", r.event_id}});
        if (action == Action::trade) {
          // The version it executed under, as its own report named it: the
          // report's ClOrdID, already escaped, its truncation already noted.
          trades.push_back(json{{"exec_id", r.exec_id},
                                {"cl_ord_id", r.report.value("cl_ord_id", json(nullptr))},
                                {"qty", r.report.value("last_qty", json(nullptr))},
                                {"px", r.report.value("last_px", json(nullptr))},
                                {"event_id", r.event_id}});
        }
      }
      entry["bound_event_id"] = script->bound_event;
      entry["cancel_rejects"] = script->cancel_rejects;
      if (has_repeats_) {
        // M1.3: transmissions, not business: trades, reports and the book
        // above are what they would be without them.
        const auto si = static_cast<std::size_t>(script - scripts_.begin());
        json repeats = json::array();
        for (std::size_t k = 0; k < planned.size(); ++k) {
          if (planned[k].action != Action::repeat_report) {
            continue;
          }
          const auto r = std::ranges::find_if(script->steps, [&](const StepRecord &x) { return x.index == k; });
          repeats.push_back(repeat_json(si, r == script->steps.end() ? nullptr : &*r, k));
        }
        entry["repeats"] = repeats;
      }
    }
    json versions = json::array();
    for (const auto &v : o.versions) {
      versions.push_back(json{{"cl_ord_id", text_.put("broker_state.cl_ord_id", v.cl_ord_id)},
                              {"order_qty", v.order_qty},
                              {"price", v.price ? json(v.price->to_string()) : json(nullptr)},
                              {"exec_id", v.exec_id.empty() ? json(nullptr) : json(v.exec_id)}});
    }
    entry["versions"] = versions;
    entry["request"] = o.request ? json{{"kind", model::to_string(o.request->kind)},
                                        {"cl_ord_id", text_.put("broker_state.cl_ord_id", o.request->cl_ord_id)},
                                        {"acknowledged", o.request->acknowledged}}
                                 : json(nullptr);
    entry["trades"] = trades;
    entry["reports"] = reports;
  }
  return json{{"schema", "faulthex.broker_state/1"},
              {"scenario", {{"name", scenario_.name}, {"sha256", scenario_.sha256}}},
              {"orders", orders},
              {"meaning", "the simulated broker's own book at the end of the run: what it executed and reported. "
                          "Prices in currency units; AvgPx at six decimals, half up, from the exact executed "
                          "notional (in hundredths). A report's stages say whether the broker's transition was committed, whether "
                          "the report passed its pre-send check and how its submission to the FIX engine ended; "
                          "handed_to_session is a submission, not a delivery. Nothing here describes the external "
                          "application's state"}};
}

json ScenarioRun::manifest() const {
  const auto &build = build_info();
  const auto &config = options_.config;
  return json{{"tool", "faulthex"},
              {"version", build.faulthex_version},
              {"mode", "serve"},
              {"profile", config.profile.name},
              {"config_file", options_.config_file.filename().string()},
              {"scenario_file", options_.scenario_file.filename().string()},
              {"scenario", {{"schema", kScenarioSchema}, {"name", scenario_.name}, {"sha256", scenario_.sha256}}},
              {"artifacts", options_.out.string()},
              {"listen", endpoint_.manifest()},
              {"pins",
               {{"quickfix", build.quickfix_commit},
                {"quickfix_patch_stack", build.quickfix_patch_stack},
                {"quickfix_patch_range", build.quickfix_patch_range},
                {"quickfix_patch_count", build.quickfix_patch_count},
                {"asio", build.asio_commit},
                {"json", build.json_commit}}},
              {"build", {{"compiler", build.compiler}, {"type", build.build_type}}},
              {"dictionary", std::filesystem::path{build.fix44_dictionary}.filename().string()}};
}

std::vector<std::string> ScenarioRun::warnings(Status status, const fixtures::EngineCounters &counters) const {
  std::vector<std::string> out;
  if (unmatched_count_ > 0) {
    out.push_back(std::format("{} order(s) matched no free script and were rejected (summary.json: unmatched_orders)",
                              unmatched_count_));
  }
  if (const auto unhandled = unexpected_count_ - refused_while_pending_; unhandled > 0) {
    out.push_back(
        std::format("{} message(s) the scenario does not handle arrived (summary.json: unexpected)", unhandled));
  }
  if (refused_while_pending_ > 0) {
    out.push_back(std::format("{} request(s) refused because an earlier cancel or replace of the same order was still "
                              "unresolved (CxlRejReason 3; summary.json: unexpected)",
                              refused_while_pending_));
  }
  if (repeated_deliveries_ > 0) {
    out.push_back(std::format("an order already received was delivered again {} time(s); it was not executed again",
                              repeated_deliveries_));
  }
  if (conflicting_orders_ > 0) {
    out.push_back(std::format("{} order(s) reused a ClOrdID an earlier order, cancel or replace of the run had used; "
                              "rejected with OrdRejReason 6 without using a script",
                              conflicting_orders_));
  }
  if (!outside_orders_.empty()) {
    out.push_back(std::format("{} order(s) arrived after the run's session had ended; not executed",
                              outside_orders_.size()));
  }
  for (const auto &line : session_evidence_.engine_refusals()) {
    out.push_back(std::format("{}; the scenario never saw it (summary.json: session.session_rejects)", line));
  }
  if (auto line = session_evidence_.client_business_rejects(counters)) {
    out.push_back(std::move(*line));
  }
  if (termination_ == Termination::connection_lost && status == Status::pass) {
    out.emplace_back("the session ended without a Logout after the scenario completed");
  }
  if (text_.any()) {
    out.emplace_back("some text from the wire was escaped or cut in the artifacts (summary.json: text_encoding)");
  }
  return out;
}

json ScenarioRun::summary(const ServeOutcome &outcome, const fixtures::EngineCounters &counters,
                          const model::BookSnapshot &book) const {
  json logon = nullptr;
  if (logon_) {
    logon = json{{"heartbeat_seconds", logon_->heartbeat_seconds},
                 {"reset_seq_num", logon_->reset_seq_num},
                 {"seq_num", logon_->seq_num}};
  }
  json checks = json::array();
  for (const auto &check : outcome.checks) {
    checks.push_back(to_json(check));
  }
  std::size_t completed = 0;
  std::size_t expectation_failed = 0;
  for (const auto &s : scripts_) {
    completed += s.state == ScriptState::completed ? 1U : 0U;
    expectation_failed += s.state == ScriptState::expectation_failed ? 1U : 0U;
  }
  const auto session_ended_by = [&]() -> std::string_view {
    if (counters.logons == 0) {
      return "never_established";
    }
    if (broker_asked_logout_ && counters.logouts_sent > 0) {
      return counters.logouts_received > 0 ? "broker_logout_answered" : "broker_logout_unanswered";
    }
    return counters.logouts_received > 0 ? "initiator_logout" : "connection_lost";
  }();
  json bindings = json::array();
  for (std::size_t i = 0; i < scripts_.size(); ++i) {
    if (scripts_[i].inbound) {
      bindings.push_back(json{{"script", scenario_.orders[i].id},
                              {"order_id", scripts_[i].order_id},
                              {"cl_ord_id", text_.put("bindings.cl_ord_id", scripts_[i].order.cl_ord_id)},
                              {"event_id", scripts_[i].bound_event}});
    }
  }
  json out{
      {"mode", "serve"},
      {"status", experiment::to_string(outcome.status)},
      {"summary", outcome.summary},
      {"profile", options_.config.profile.name},
      {"simulator", {{"status", experiment::to_string(outcome.simulator)}}},
      {"external_business",
       {{"status", to_string(outcome.external_business)},
        {"reason", "serve observes only the simulated broker; the external application's handling of the reports "
                   "is not observed in this mode"}}},
      {"termination", {{"reason", to_string(outcome.termination)},
                       {"initiator_logout", outcome.termination == Termination::initiator_logout},
                       {"session_ended_by", session_ended_by}}},
      {"lifecycle", lifecycle_},
      {"evidence", {{"completeness", completeness_}, {"detail", completeness_detail_}}},
      {"warnings", outcome.warnings},
      {"scenario", {{"schema", kScenarioSchema},
                    {"name", scenario_.name},
                    {"sha256", scenario_.sha256},
                    {"file", options_.scenario_file.filename().string()},
                    {"outcome", termination_ == Termination::ended_by_policy ? "ended_by_policy"
                                : completed == scripts_.size()                ? "completed"
                                : expectation_failed > 0 && completed + expectation_failed == scripts_.size()
                                    ? "completed_with_failed_expectations"
                                    : "not_completed"},
                    {"scripts_required", scripts_.size()},
                    {"scripts_completed", completed},
                    {"unmatched_orders", scenario_.unmatched_orders == UnmatchedPolicy::reject ? "reject" : "end_run"},
                    {"on_unexpected", scenario_.on_unexpected == UnexpectedPolicy::reject ? "reject" : "end_run"}}},
      {"scripts", scripts_json()},
      {"bindings", bindings},
      {"client_expectations", client_expectations_json()},
      {"requests", requests_json()},
      {"client_input", {{"counts", client_input_counts_},
                        {"listed", client_input_},
                        {"meaning", "how each application message from the initiator was classified: conformant, "
                                    "fix_violation, unsupported_by_scenario, unexpected_in_scenario, "
                                    "outside_run_session. A classification is about the input, not a verdict"}}},
      {"unmatched_orders", {{"count", unmatched_count_}, {"listed", unmatched_}}},
      {"unexpected", {{"count", unexpected_count_}, {"listed", unexpected_}}},
      {"orders_outside_run_session", outside_orders_},
      {"session",
       {{"listen_address", kListenAddress},
        {"listen_port", endpoint_.port()},
        {"requested_listen_port", endpoint_.requested},
        {"effective_listen_port", endpoint_.effective_json()},
        {"sender_comp_id", options_.config.session.sender_comp_id},
        {"target_comp_id", options_.config.session.target_comp_id},
        {"logon", logon},
        {"sequence", sequence_json(sequence_, counters, logon_decision_id_, termination_ == Termination::logon_timeout, text_)},
        {"arrivals", arrivals_json(arrivals_)},
        {"counters", to_json(counters)},
        {"session_rejects", session_evidence_.rejects_json(counters, transmission_of())},
        {"business_message_rejects", session_evidence_.business_rejects_json(counters, transmission_of())},
        {"session_messages", session_evidence_.messages_json()}}},
      {"broker_state", "broker_state.json"},
      {"orders_in_book", book.orders.size()},
      {"hand_off_meaning",
       "handed_to_session: the FIX engine accepted the report while the session was logged on before and after the "
       "hand-off. Not evidence that the initiator received, accepted or applied it."},
      {"text_encoding", text_.to_json()},
      {"events_recorded", journal_.events_recorded()},
      {"checks", checks}};
  if (has_repeats_) {
    // M1.3: planned = sent + not_sent + unconfirmed + not_reached.
    std::map<RepeatState, std::size_t> by_state;
    std::size_t planned = 0;
    for (std::size_t i = 0; i < scripts_.size(); ++i) {
      const auto &steps = scenario_.orders[i].steps;
      for (std::size_t k = 0; k < steps.size(); ++k) {
        if (steps[k].action != Action::repeat_report) {
          continue;
        }
        ++planned;
        const auto r = std::ranges::find_if(scripts_[i].steps, [&](const StepRecord &x) { return x.index == k; });
        by_state[r == scripts_[i].steps.end() ? RepeatState::not_reached : r->repeat] += 1;
      }
    }
    out["repeats"] = json{{"planned", planned},
                          {"sent", by_state[RepeatState::sent]},
                          {"not_sent", by_state[RepeatState::not_sent]},
                          {"unconfirmed", by_state[RepeatState::unconfirmed]},
                          {"not_reached", by_state[RepeatState::not_reached]},
                          {"meaning", "repeat_report steps: sent is a hand-off of the source's message to the session "
                                      "as a new application message, not a delivery; the business arrays of "
                                      "broker_state.json do not count repeats"}};
  }
  if (outcome.status == Status::fail) {
    std::size_t at = 0;
    if (const auto *e = first_failed_expectation(&at);
        e != nullptr && outcome.simulator != Status::fail) {
      out["failure"] = json{{"kind", "client_expectation"},
                            {"script", scenario_.orders[at].id},
                            {"step", e->step},
                            {"result", to_string(e->result)},
                            {"detail", e->detail}};
    } else {
      out["failure"] = json{{"kind", "broker_invariant"}};
    }
  }
  if (!outcome.diagnosis.empty()) {
    out["diagnosis"] = outcome.diagnosis;
  }
  return out;
}

std::string summarise(Status status, const std::vector<Check> &checks, Termination termination) {
  switch (status) {
  case Status::pass:
    return std::format("serve: the scenario completed (ended by {})", to_string(termination));
  case Status::fail: {
    auto violated =
        std::ranges::find_if(checks, [](const Check &c) { return c.kind == CheckKind::invariant && !c.satisfied; });
    if (violated == checks.end()) {
      violated = std::ranges::find_if(checks,
                                      [](const Check &c) { return c.kind == CheckKind::expectation && !c.satisfied; });
      if (violated != checks.end()) {
        return std::format("serve: client expectation failed -- {}", violated->observed);
      }
    }
    return violated == checks.end()
               ? std::string{"serve: the broker broke an invariant"}
               : std::format("serve: {} does not hold -- expected that {}; observed {}", violated->id,
                             violated->statement, violated->observed);
  }
  case Status::error: {
    const auto missing =
        std::ranges::find_if(checks, [](const Check &c) { return c.kind == CheckKind::evidence && !c.satisfied; });
    return missing == checks.end()
               ? std::format("serve: the run could not be completed ({})", to_string(termination))
               : std::format("serve: no verdict -- could not establish that {}; observed {}", missing->statement,
                             missing->observed);
  }
  }
  return "unknown status";
}

ServeOutcome ScenarioRun::execute() {
  const auto &config = options_.config;
  const auto initializing = note("serve_initializing", {{"profile", config.profile.name},
                                                        {"scenario", scenario_.name},
                                                        {"scenario_sha256", scenario_.sha256},
                                                        {"listen_port", config.session.listen_port}});
  lifecycle_.push_back(json{{"state", to_string(State::initializing)}, {"event_id", initializing}});
  auto written = journal_.write_json("config.json", json::parse(normalized_json(config)));
  if (written) {
    written = journal_.write_json("scenario.json", json::parse(normalized_json(scenario_)));
  }

  fixtures::EngineCounters counters;
  model::BookSnapshot book;
  {
    const auto make = [this](std::string settings) {
      auto made = std::make_unique<fixtures::BrokerEngine>(
          std::move(settings),
          // The engine's own single-order ledger is not used by this profile.
          model::OrderIdentity{.order_id = "UNUSED", .ack_exec_id = "UNUSED"},
          [](const model::NewOrder &) -> std::expected<void, model::LedgerError> {
            return std::unexpected(model::LedgerError{.kind = model::LedgerErrorKind::unsupported_order,
                                                      .detail = "the scenario profile books orders itself"});
          });
      made->enforce_run_session_policy();
      made->record_cancel_requests();
      made->set_event_sink([this](Inbound event) { (void)queue_.push(event); });
      return made;
    };
    endpoint_.requested = config.session.listen_port;
    if (!written) {
      termination_ = Termination::internal_error;
      internal_error_ = std::format("the run's configuration could not be recorded: {}", written.error());
    } else {
      auto opened = open_endpoint(config.session, options_.out, journal_, options_.stop_requested,
                                  [this](std::string_view type, const json &context) { return note(type, context); },
                                  make);
      endpoint_ = opened.endpoint;
      session(opened);
      auto &engine = *opened.engine;
      engine.stop();
      counters = engine.counters();
      retained_messages_ = engine.retained_messages();
      sequence_ = engine.sequence();
      arrivals_ = engine.arrivals();
      drain_session(engine);
    }
  }
  book = ledger_.book();
  if (const auto state = journal_.write_json("broker_state.json", broker_state(book)); state) {
    broker_state_written_ = true;
  } else {
    broker_state_error_ = state.error();
  }
  enter(State::done);
  end_id_ = note("serve_complete", {{"termination", to_string(termination_)}, {"counters", to_json(counters)}});

  const auto finished = journal_.finish();
  if (finished) {
    completeness_ = evidence_completeness(true, false);
    completeness_detail_ = std::format("{} events written", journal_.events_recorded());
  } else {
    completeness_ = evidence_completeness(false, journal_.writer_abandoned());
    completeness_detail_ = text_.put("evidence.detail", finished.error(), kMaxDetailText);
  }
  ServeOutcome outcome;
  outcome.retained_messages = retained_messages_;
  outcome.artifacts = options_.out;
  outcome.termination = termination_;
  outcome.checks = checks(counters, book, finished.has_value(),
                          finished ? std::format("{} events recorded", journal_.events_recorded()) : finished.error());
  // The broker's own verdict leaves the client's expectations out; the
  // overall verdict takes both, ERROR before FAIL (O1).
  std::vector<Check> broker_checks;
  std::ranges::copy_if(outcome.checks, std::back_inserter(broker_checks),
                       [](const Check &c) { return c.kind != CheckKind::expectation; });
  outcome.simulator = experiment::classify(broker_checks);
  outcome.status = experiment::classify(outcome.checks);
  outcome.summary = summarise(outcome.status, outcome.checks, termination_);
  if (!internal_error_.empty() && outcome.status == Status::error) {
    outcome.summary = std::format("serve: {}", internal_error_);
  }
  outcome.diagnosis = diagnosis(outcome.status);
  if (outcome.status == Status::error && termination_ == Termination::ended_by_policy && unmatched_count_ > 0
      && !outcome.diagnosis.empty()) {
    // The order that ended the run is the whole story; say it in the headline.
    // With several scripts free, no single one is named as the intended.
    std::string headline = outcome.diagnosis.front();
    if (headline.ends_with(':')) {
      const auto &candidates = unmatched_.front().at("candidates");
      if (candidates.size() == 1 && outcome.diagnosis.size() > 1) {
        headline += outcome.diagnosis.at(1).substr(1);
      } else {
        headline.pop_back();
      }
    }
    outcome.summary = std::format("serve: no verdict -- {}", headline);
  }
  outcome.warnings = warnings(outcome.status, counters);

  std::error_code ec;
  for (const char *name : {"wire.c2b.fix", "wire.b2c.fix"}) {
    const auto path = options_.out / name;
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) == 0) {
      std::filesystem::remove(path, ec);
    }
  }
  for (const auto &[name, document] :
       {std::pair{"manifest.json", manifest()}, std::pair{"summary.json", summary(outcome, counters, book)}}) {
    if (const auto result = journal_.write_json(name, document); !result) {
      outcome.checks.push_back(Check{.id = "result.recorded",
                                     .kind = CheckKind::evidence,
                                     .statement = "the run's verdict and manifest were written to its artifacts",
                                     .satisfied = false,
                                     .observed = result.error(),
                                     .evidence = {}});
      outcome.simulator = Status::error;
      outcome.status = Status::error;
      outcome.summary = std::format("serve: the result could not be recorded: {}", result.error());
      return outcome;
    }
  }
  return outcome;
}

} // namespace

ServeOutcome run_scenario(const ServeOptions &options, const ProgressSink &progress) {
  ScenarioRun run(options, progress);
  return run.execute();
}

} // namespace faulthex::serve
