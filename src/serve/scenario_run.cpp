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
#include "faulthex/serve/report_check.hpp"
#include "faulthex/serve/scenario.hpp"

#include "experiment/checks.hpp"
#include "run_support.hpp"

#include "faulthex/build_info.hpp"
#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/event_queue.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/trace/journal.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <optional>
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
enum class TimerKind : std::uint64_t { step = 1, deadline = 2, end_window = 3, logout_wait = 4 };
std::uint64_t tag(TimerKind kind, std::size_t script = 0) {
  return static_cast<std::uint64_t>(kind) * kTagStride + script;
}
TimerKind kind_of(std::uint64_t t) { return static_cast<TimerKind>(t / kTagStride); }
std::size_t script_of(std::uint64_t t) { return t % kTagStride; }

enum class ScriptState : std::uint8_t { unbound, running, holding, completed, interrupted, failed };
std::string_view to_string(ScriptState s) noexcept {
  switch (s) {
  case ScriptState::unbound:     return "unbound";
  case ScriptState::running:     return "running";
  case ScriptState::holding:     return "holding";
  case ScriptState::completed:   return "completed";
  case ScriptState::interrupted: return "interrupted";
  case ScriptState::failed:      return "failed";
  }
  return "unknown";
}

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
};

class ScenarioRun {
public:
  ScenarioRun(const ServeOptions &options, const ProgressSink &progress)
      : options_(options), scenario_(*options.scenario), progress_(progress),
        journal_(options.out, options.journal_limits), queue_(clock_), scripts_(scenario_.orders.size()) {}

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

  void session(fixtures::BrokerEngine &engine);
  void run_scripts(fixtures::BrokerEngine &engine);
  void on_order(fixtures::BrokerEngine &engine, std::size_t index);
  void on_request(fixtures::BrokerEngine &engine, std::size_t index);
  void on_unsupported(std::size_t index);
  void on_step(fixtures::BrokerEngine &engine, std::size_t script);
  void schedule_step(std::size_t script, Clock::time_point from);
  void refuse_unbound(fixtures::BrokerEngine &engine, const fixtures::InboundOrder &inbound, const std::string &code,
                      int reason, std::string_view why);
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

  std::string tag_{run_tag()};
  std::size_t next_order_{1};
  std::size_t next_exec_{1};
  [[nodiscard]] std::string new_order_id() { return std::format("SIM-ORD-{}-{}", tag_, next_order_++); }
  [[nodiscard]] std::string new_exec_id() { return std::format("SIM-EXEC-{}-{}", tag_, next_exec_++); }
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

void ScenarioRun::session(fixtures::BrokerEngine &engine) {
  const auto &config = options_.config;
  try {
    const auto bound = engine.start();
    if (bound != config.session.listen_port) {
      listen_error_ = std::format("the acceptor bound {} instead of {}", bound, config.session.listen_port);
    } else {
      listening_ = true;
    }
  } catch (const std::exception &e) {
    listen_error_ = std::format("cannot listen on {}:{}: {}", kListenAddress, config.session.listen_port, e.what());
  }
  if (!listening_) {
    note("listen_failed", {{"detail", listen_error_}});
    termination_ = Termination::internal_error;
    internal_error_ = listen_error_;
    return;
  }
  listening_id_ = note("listening", {{"address", kListenAddress}, {"port", config.session.listen_port}});
  enter(State::listening);
  say(std::format("Listening: {}:{}", kListenAddress, config.session.listen_port));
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
      note("logon_timeout", {{"logon_timeout_s", config.timeouts.logon.count()}});
      termination_ = Termination::logon_timeout;
      say("No Logon before the logon timeout");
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
        || s.state == ScriptState::interrupted;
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
  for (auto &script : scripts_) {
    if (script.state == ScriptState::running || script.state == ScriptState::holding) {
      script.state = ScriptState::interrupted;
      script.detail = std::string{why};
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
      case InboundKind::replace_request: on_request(engine, event.inbound.index); break;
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

void ScenarioRun::refuse_unbound(fixtures::BrokerEngine &engine, const fixtures::InboundOrder &inbound,
                                 const std::string &code, int reason, std::string_view why) {
  auto answer = refusal_answer(inbound.body, inbound.seq_num, ProfileViolation{code, std::string{why}}, new_exec_id());
  if (answer.form == fixtures::OrderRefusal::Form::execution_report) {
    answer.ord_rej_reason = reason;
  }
  const bool before = engine.logged_on();
  const auto sent = engine.refuse(answer);
  const auto hand_off = classify_hand_off(sent.has_value(), before, engine.logged_on());
  note("order_refused", {{"code", code},
                         {"form", answer.form == fixtures::OrderRefusal::Form::execution_report
                                      ? "execution_report_rejected"
                                      : "business_message_reject"},
                         {"ord_rej_reason", answer.form == fixtures::OrderRefusal::Form::execution_report
                                                ? json(answer.ord_rej_reason)
                                                : json(nullptr)},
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

  // SC-2: an order of a later session is not the run's.
  if (origin == fixtures::OrderOrigin::outside_run_session) {
    if (outside_orders_.size() < kMaxListed) {
      outside_orders_.push_back(json{{"event_id", received_id}, {"seq_num", inbound.seq_num}});
    }
    note("order_outside_run_session", {{"event_id", received_id}});
    classify_input("outside_run_session", received_id, "an order of a later session");
    return;
  }

  // SC-1: a ClOrdID the run already holds. The same order again is a
  // repeated delivery; anything else under that ClOrdID is refused without
  // consuming a script.
  if (inbound.order) {
    const auto &cl = inbound.order->cl_ord_id;
    const auto held = std::ranges::find_if(scripts_, [&](const ScriptRun &s) { return s.inbound && s.order.cl_ord_id == cl; });
    if (held != scripts_.end()) {
      const auto comparison = compare(inbound_orders[*held->inbound].body, inbound.body);
      const auto decision = decide(comparison.kind, *inbound.order == held->order);
      if (decision == LaterDecision::ignore_as_repeat) {
        ++repeated_deliveries_;
        note("order_repeated", {{"event_id", received_id}, {"correspondence", to_string(comparison.kind)}});
        classify_input("conformant", received_id, "repeated delivery of an order already held");
        return;
      }
      ++conflicting_orders_;
      note("order_conflicts_with_held_clordid",
           {{"event_id", received_id}, {"correspondence", to_string(comparison.kind)},
            {"differing_fields", comparison.differing_fields}});
      classify_input("fix_violation", received_id, "a different order under a ClOrdID already held");
      refuse_unbound(engine, inbound, "duplicate_cl_ord_id", 6, "a different order under a ClOrdID already held");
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

  const auto unmatched = [&](const std::string &code, int reason, std::string_view why, json candidates,
                             std::string_view classification = "unsupported_by_scenario") {
    classify_input(classification, received_id, code);
    ++unmatched_count_;
    if (unmatched_.size() < kMaxListed) {
      unmatched_.push_back(json{{"event_id", received_id}, {"code", code}, {"candidates", std::move(candidates)}});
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
              modelled_gap ? "unsupported_by_scenario" : "fix_violation");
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
    record.event_id = note("step_not_executed", {{"script", plan.id}, {"step", script.next}, {"detail", script.detail},
                                                 {"stages", stages_json(record)}});
    maybe_finish();
    return;
  }

  const auto exec_id = new_exec_id();
  std::expected<model::ExecutionReport, model::LedgerError> report = std::unexpected(model::LedgerError{});
  const auto leaves = [&] {
    const auto book = ledger_.book();
    const auto found = std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == script.order_id; });
    return found == book.orders.end() ? model::Quantity{0} : found->leaves_qty;
  };
  switch (step.action) {
  case Action::ack:    report = ledger_.acknowledge(script.order_id, exec_id); break;
  case Action::reject: report = ledger_.reject(script.order_id, exec_id, step.ord_rej_reason, step.text.empty() ? step.reason : step.text); break;
  case Action::cancel: report = ledger_.cancel(script.order_id, exec_id, step.text); break;
  case Action::expire: report = ledger_.expire(script.order_id, exec_id); break;
  case Action::trade: {
    const auto px = step_px(step, script.order);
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
  const auto sent = engine.send_report(*report);
  record.hand_off = classify_hand_off(sent.has_value(), before, engine.logged_on());
  record.detail = sent ? std::string{} : sent.error();
  record.event_id = note(sent ? "report_sent" : "report_send_failed",
                         {{"script", plan.id}, {"step", script.next}, {"label", step.label},
                          {"action", to_string(step.action)}, {"exec_id", exec_id},
                          {"planned_ms", record.planned_ms}, {"actual_ms", record.actual_ms},
                          {"late_by_ms", record.late_by_ms}, {"hand_off", to_string(record.hand_off)},
                          {"stages", stages_json(record)}, {"report", record.report}});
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
  if (script.next < plan.steps.size()) {
    schedule_step(i, script.last_done);
    return;
  }
  script.state = ScriptState::completed;
  maybe_finish();
}

void ScenarioRun::on_request(fixtures::BrokerEngine &engine, std::size_t index) {
  const auto requests = engine.inbound_requests();
  if (index >= requests.size()) {
    return;
  }
  const auto &request = requests[index];
  const bool cancel = request.msg_type == 'F';
  ++unexpected_count_;
  // The order it is about, if the run holds one under OrigClOrdID.
  const ScriptRun *held = nullptr;
  if (request.orig_cl_ord_id) {
    for (const auto &script : scripts_) {
      if (script.inbound && script.order.cl_ord_id == *request.orig_cl_ord_id) {
        held = &script;
      }
    }
  }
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
    reject.order_id = held->order_id;
    const auto book = ledger_.book();
    const auto found = std::ranges::find_if(book.orders, [&](const model::BookOrder &o) { return o.order_id == held->order_id; });
    const auto st = found == book.orders.end() ? model::OrdStatus::PendingNew : found->status;
    switch (st) {
    case model::OrdStatus::PendingNew:      status = 'A'; break;
    case model::OrdStatus::New:             status = '0'; break;
    case model::OrdStatus::PartiallyFilled: status = '1'; break;
    case model::OrdStatus::Filled:          status = '2'; break;
    case model::OrdStatus::Rejected:        status = '8'; break;
    case model::OrdStatus::Canceled:        status = '4'; break;
    case model::OrdStatus::Expired:         status = 'C'; break;
    }
    reject.reason = model::is_terminal(st) ? 0 : 99; // too late / other
  }
  reject.ord_status = status;
  json event{{"msg_type", std::string(1, request.msg_type)},
             {"seq_num", request.seq_num},
             {"order_known", held != nullptr},
             {"cxl_rej_reason", reject.reason},
             {"answer", "order_cancel_reject"}};
  std::string error;
  if (reject.cl_ord_id.empty() || reject.orig_cl_ord_id.empty()) {
    error = "the request lacks ClOrdID or OrigClOrdID; no OrderCancelReject can name it";
  } else {
    const bool before = engine.logged_on();
    const auto sent = engine.send_cancel_reject(reject);
    event["hand_off"] = to_string(classify_hand_off(sent.has_value(), before, engine.logged_on()));
    if (!sent) {
      error = sent.error();
    }
  }
  event["detail"] = error;
  const auto id = note(cancel ? "cancel_request_refused" : "replace_request_refused", event);
  classify_input("unsupported_by_scenario", id, cancel ? "order_cancel_request" : "order_cancel_replace_request");
  if (unexpected_.size() < kMaxListed) {
    unexpected_.push_back(json{{"event_id", id}, {"kind", cancel ? "order_cancel_request" : "order_cancel_replace_request"}});
  }
  if (scenario_.on_unexpected == UnexpectedPolicy::end_run) {
    end_by_policy(engine, cancel ? "an OrderCancelRequest arrived" : "an OrderCancelReplaceRequest arrived");
  }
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
  const auto &config = options_.config;
  add(CheckKind::evidence, "serve.listening",
      std::format("the acceptor was listening on {}:{}", kListenAddress, config.session.listen_port), listening_,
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
      if (s.state == ScriptState::completed) {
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
        "every script of the scenario was bound to an order and completed", done == scripts_.size(), observed,
        evidence);
    add(CheckKind::evidence, "scenario.reports_handed_off",
        "every report the scenario's steps produced was handed to a logged-on session",
        unconfirmed_hand_offs_.empty(),
        unconfirmed_hand_offs_.empty() ? "all handed to the session" : unconfirmed_hand_offs_.front(), hand_off_events_);
    add(CheckKind::evidence, "scenario.pre_send_checks_passed",
        "every report passed its pre-send check before it could be sent", pre_send_failures_.empty(),
        pre_send_failures_.empty() ? "all passed" : pre_send_failures_.front(), pre_send_events_);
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
        continue;
      }
      const bool executed = plan.action == Action::hold ? r->detail.empty()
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
          trades.push_back(json{{"exec_id", r.exec_id},
                                {"qty", r.report.value("last_qty", json(nullptr))},
                                {"px", r.report.value("last_px", json(nullptr))},
                                {"event_id", r.event_id}});
        }
      }
      entry["bound_event_id"] = script->bound_event;
    }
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
              {"listen", {{"address", kListenAddress}, {"port", config.session.listen_port}}},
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
  if (unexpected_count_ > 0) {
    out.push_back(std::format("{} message(s) the scenario does not handle arrived (summary.json: unexpected)",
                              unexpected_count_));
  }
  if (repeated_deliveries_ > 0) {
    out.push_back(std::format("an order already held was delivered again {} time(s); it was not executed again",
                              repeated_deliveries_));
  }
  if (conflicting_orders_ > 0) {
    out.push_back(std::format("{} order(s) reused a ClOrdID already held with different content; rejected with "
                              "OrdRejReason 6 without using a script",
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
  for (const auto &s : scripts_) {
    completed += s.state == ScriptState::completed ? 1U : 0U;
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
  return json{
      {"mode", "serve"},
      {"status", experiment::to_string(outcome.simulator)},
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
                                                                              : "not_completed"},
                    {"scripts_required", scripts_.size()},
                    {"scripts_completed", completed},
                    {"unmatched_orders", scenario_.unmatched_orders == UnmatchedPolicy::reject ? "reject" : "end_run"},
                    {"on_unexpected", scenario_.on_unexpected == UnexpectedPolicy::reject ? "reject" : "end_run"}}},
      {"scripts", scripts_json()},
      {"bindings", bindings},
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
        {"listen_port", options_.config.session.listen_port},
        {"sender_comp_id", options_.config.session.sender_comp_id},
        {"target_comp_id", options_.config.session.target_comp_id},
        {"logon", logon},
        {"sequence", sequence_json(sequence_, counters, logon_decision_id_, text_)},
        {"counters", to_json(counters)},
        {"session_rejects", session_evidence_.rejects_json(counters)},
        {"business_message_rejects", session_evidence_.business_rejects_json(counters)},
        {"session_messages", session_evidence_.messages_json()}}},
      {"broker_state", "broker_state.json"},
      {"orders_in_book", book.orders.size()},
      {"hand_off_meaning",
       "handed_to_session: the FIX engine accepted the report while the session was logged on before and after the "
       "hand-off. Not evidence that the initiator received, accepted or applied it."},
      {"text_encoding", text_.to_json()},
      {"events_recorded", journal_.events_recorded()},
      {"checks", checks}};
}

std::string summarise(Status status, const std::vector<Check> &checks, Termination termination) {
  switch (status) {
  case Status::pass:
    return std::format("serve: the scenario completed (ended by {})", to_string(termination));
  case Status::fail: {
    const auto violated =
        std::ranges::find_if(checks, [](const Check &c) { return c.kind == CheckKind::invariant && !c.satisfied; });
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
    fixtures::BrokerEngine engine(
        fixtures::serve_acceptor_settings(
            options_.out / "quickfix" / "store", options_.out / "quickfix" / "log", fix44_dictionary_path(),
            fixtures::AcceptorSession{.sender_comp_id = config.session.sender_comp_id,
                                      .target_comp_id = config.session.target_comp_id,
                                      .listen_port = config.session.listen_port,
                                      .allow_user_defined_fields = config.session.allow_user_defined_fields,
                                      .check_latency = config.session.check_latency}),
        // The engine's own single-order ledger is not used by this profile.
        model::OrderIdentity{.order_id = "UNUSED", .ack_exec_id = "UNUSED"},
        [](const model::NewOrder &) -> std::expected<void, model::LedgerError> {
          return std::unexpected(model::LedgerError{.kind = model::LedgerErrorKind::unsupported_order,
                                                    .detail = "the scenario profile books orders itself"});
        });
    engine.enforce_run_session_policy();
    engine.record_cancel_requests();
    engine.set_event_sink([this](Inbound event) { (void)queue_.push(event); });
    if (!written) {
      termination_ = Termination::internal_error;
      internal_error_ = std::format("the run's configuration could not be recorded: {}", written.error());
    } else {
      session(engine);
    }
    engine.stop();
    counters = engine.counters();
    sequence_ = engine.sequence();
    drain_session(engine);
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
  outcome.artifacts = options_.out;
  outcome.termination = termination_;
  outcome.checks = checks(counters, book, finished.has_value(),
                          finished ? std::format("{} events recorded", journal_.events_recorded()) : finished.error());
  outcome.simulator = experiment::classify(outcome.checks);
  outcome.summary = summarise(outcome.simulator, outcome.checks, termination_);
  if (!internal_error_.empty() && outcome.simulator == Status::error) {
    outcome.summary = std::format("serve: {}", internal_error_);
  }
  outcome.warnings = warnings(outcome.simulator, counters);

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
