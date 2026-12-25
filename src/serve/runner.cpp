#include "faulthex/serve/runner.hpp"

#include "faulthex/serve/evidence_text.hpp"
#include "faulthex/serve/identity.hpp"
#include "faulthex/serve/lifecycle.hpp"
#include "faulthex/serve/refusal.hpp"

#include "experiment/checks.hpp"

#include "faulthex/build_info.hpp"
#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/trace/journal.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace faulthex::serve {
namespace {

using Clock = std::chrono::steady_clock;
using experiment::Check;
using experiment::CheckKind;
using experiment::Status;
using nlohmann::json;
using namespace std::chrono_literals;

constexpr const char *kListenAddress = "127.0.0.1";

/// How long the broker waits for its own Logout to be answered before it
/// stops the acceptor anyway. Bounded, so teardown is bounded.
constexpr auto kLogoutGrace = 10s;

// ---------------------------------------------------------------------------
// The output directory
// ---------------------------------------------------------------------------

/// Takes the run's directory for this process alone.
///
/// The directory may not exist yet, or may exist empty. Ownership is then
/// claimed by creating `quickfix/` inside it, which the file system does
/// atomically: of two processes given the same --out, exactly one creates it
/// and the other is refused, so no two runs ever share a session store.
std::expected<void, std::string> claim(const std::filesystem::path &out) {
  std::error_code ec;
  if (std::filesystem::exists(out, ec)) {
    if (!std::filesystem::is_directory(out, ec)) {
      return std::unexpected(std::format("{} exists and is not a directory", out.string()));
    }
    if (!std::filesystem::is_empty(out, ec)) {
      return std::unexpected(std::format(
          "{} already exists and is not empty; refusing to overwrite a previous run", out.string()));
    }
  }
  std::filesystem::create_directories(out, ec);
  if (ec) {
    return std::unexpected(std::format("cannot create {}: {}", out.string(), ec.message()));
  }
  if (!std::filesystem::create_directory(out / "quickfix", ec) || ec) {
    return std::unexpected(std::format(
        "{} is being used by another run; refusing to share its session store",
        out.string()));
  }
  for (const char *sub : {"quickfix/store", "quickfix/log"}) {
    std::filesystem::create_directories(out / sub, ec);
    if (ec) {
      return std::unexpected(std::format("cannot create {}: {}", (out / sub).string(), ec.message()));
    }
  }
  return {};
}

/// An identity for this run's broker-side ids. Time-based, to the
/// millisecond, so that ids from two runs do not collide in an initiator
/// that remembers ExecIDs across runs.
std::string run_tag() {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
  std::string tag = std::format("{:%Y%m%d%H%M%S}", now);
  std::erase(tag, '.');
  return tag;
}

// ---------------------------------------------------------------------------
// Serialisation
// ---------------------------------------------------------------------------

/// Every value that came off the wire passes through here on its way into
/// an artifact or onto the terminal (F-10, P111-F1). The fields whose text had
/// to be escaped or cut are remembered and reported, so the transformation is
/// never silent; the model keeps the original bytes and compares those.
class TextNotes {
public:
  std::string put(const std::string &field, std::string_view raw, std::size_t max = kMaxWireText) {
    auto shown = evidence_text(raw, max);
    if (shown.escaped) {
      escaped_.insert(field);
    }
    if (shown.truncated) {
      truncated_.insert(field);
    }
    return std::move(shown.text);
  }
  [[nodiscard]] bool any() const { return !escaped_.empty() || !truncated_.empty(); }
  [[nodiscard]] json to_json() const {
    return json{{"rule", "values from the wire that are not well-formed UTF-8, control characters and "
                         "the backslash are written as \\xHH; longer than 128 bytes (512 for "
                         "diagnostic text) is cut and marked. Identities are compared on the "
                         "original bytes, never on this text"},
                {"escaped_fields", escaped_},
                {"truncated_fields", truncated_}};
  }

private:
  std::set<std::string> escaped_;
  std::set<std::string> truncated_;
};

json to_json(const model::ExecutionReport &r, TextNotes &text) {
  json out{{"order_id", r.order_id},
           {"cl_ord_id", text.put("reports.cl_ord_id", r.cl_ord_id)},
           {"exec_id", r.exec_id},
           {"exec_type", model::to_string(r.exec_type)},
           {"ord_status", model::to_string(r.ord_status)},
           {"side", model::to_string(r.side)},
           {"symbol", text.put("reports.symbol", r.symbol)},
           {"order_qty", r.order_qty},
           {"cum_qty", r.cum_qty},
           {"leaves_qty", r.leaves_qty},
           {"avg_px", r.avg_px.to_string()}};
  out["last_qty"] = r.last_qty ? json(*r.last_qty) : json(nullptr);
  out["last_px"] = r.last_px ? json(r.last_px->to_string()) : json(nullptr);
  return out;
}

/// `prefix` names where the order sits in the artifacts: "order" for the
/// first one, "later_orders.order" for any after it.
json to_json(const model::NewOrder &o, TextNotes &text, const std::string &prefix) {
  json out{{"cl_ord_id", text.put(prefix + ".cl_ord_id", o.cl_ord_id)},
           {"symbol", text.put(prefix + ".symbol", o.symbol)},
           {"side", model::to_string(o.side)},
           {"ord_type", model::to_string(o.ord_type)},
           {"order_qty", o.order_qty}};
  out["price"] = o.price ? json(o.price->to_string()) : json(nullptr);
  out["time_in_force"] = o.time_in_force ? json(text.put(prefix + ".time_in_force", *o.time_in_force)) : json(nullptr);
  out["exec_inst"] = o.exec_inst ? json(text.put(prefix + ".exec_inst", *o.exec_inst)) : json(nullptr);
  return out;
}

json to_json(const fixtures::OrderReadError &e, TextNotes &text, const std::string &prefix) {
  return json{{"kind", fixtures::to_string(e.kind)},
              {"tag", e.tag},
              {"value", text.put(prefix + ".unreadable.value", e.value)},
              {"detail", text.put(prefix + ".unreadable.detail", e.detail, kMaxDetailText)}};
}

json to_json(const model::BrokerSnapshot &s, TextNotes &text) {
  json out{{"order_accepted", s.order_accepted},
           {"cl_ord_id", text.put("broker_ledger.cl_ord_id", s.cl_ord_id)},
           {"order_id", s.order_id},
           {"symbol", text.put("broker_ledger.symbol", s.symbol)},
           {"order_status", model::to_string(s.order_status)},
           {"original_qty", s.original_qty},
           {"executed_qty", s.executed_qty},
           {"leaves_qty", s.leaves_qty},
           {"applied_execution_count", s.applied_execution_count},
           {"unique_exec_ids", s.unique_exec_ids},
           {"executed_cost", s.executed_cost}};
  const auto avg = model::average_price(s.executed_cost, s.executed_qty);
  out["avg_px"] = avg ? json(avg->to_string()) : json(nullptr);
  return out;
}

/// The tags whose values the structured artifacts may carry (F-10): the
/// fields the model represents. Every other field is described by its tag
/// number alone.
constexpr std::array<int, 8> kModelledTags{11, 55, 54, 40, 38, 44, 59, 18};

/// What an order consisted of, without the values of anything the model does
/// not represent (G10): its tags, its repeating groups and how many entries
/// each had. "453.802" names a group nested in another.
json structure_json(const fixtures::OrderBody &body) {
  if (!body.captured) {
    return json{{"captured", false}};
  }
  std::set<int> tags;
  std::set<int> unmodelled;
  std::set<std::string> group_paths;
  std::map<std::string, std::set<std::string>> entries; // group -> distinct entry prefixes
  for (const auto &field : body.fields) {
    std::string collapsed;
    std::string group;
    std::string entry;
    std::size_t start = 0;
    for (;;) {
      const auto open = field.path.find('[', start);
      if (open == std::string::npos) {
        break;
      }
      const auto close = field.path.find(']', open);
      group += (group.empty() ? "" : ".") + field.path.substr(start, open - start);
      entry = field.path.substr(0, close + 1);
      entries[group].insert(entry);
      start = close + 2; // past "]."
    }
    const auto leaf = field.path.substr(start);
    const int tag = std::stoi(leaf);
    if (group.empty()) {
      tags.insert(tag);
      if (std::ranges::find(kModelledTags, tag) == kModelledTags.end()) {
        unmodelled.insert(tag);
      }
    } else {
      group_paths.insert(group + "." + leaf);
    }
  }
  json groups = json::object();
  for (const auto &[group, distinct] : entries) {
    groups[group] = distinct.size();
  }
  return json{{"captured", true},
              {"field_count", body.fields.size()},
              {"tags", tags},
              {"unmodelled_tags", unmodelled},
              {"group_entries", groups},
              {"group_fields", group_paths},
              {"values_recorded_for", kModelledTags}};
}

json to_json(const fixtures::EngineCounters &c) {
  return json{{"logons", c.logons},
              {"logouts", c.logouts},
              {"logouts_received", c.logouts_received},
              {"logouts_sent", c.logouts_sent},
              {"app_messages_in", c.app_messages_in},
              {"app_messages_out", c.app_messages_out},
              {"app_messages_requested", c.app_messages_requested},
              {"app_messages_resent", c.app_messages_resent},
              {"session_rejects_sent", c.session_rejects_sent},
              {"session_rejects_received", c.session_rejects_received},
              {"business_rejects_sent", c.business_rejects_sent},
              {"business_rejects_received", c.business_rejects_received},
              {"unsupported_messages_in", c.unsupported_messages_in},
              {"admin_messages_in", c.admin_messages_in},
              {"heartbeats_in", c.heartbeats_in},
              {"heartbeats_out", c.heartbeats_out},
              {"test_requests_in", c.test_requests_in},
              {"test_requests_out", c.test_requests_out},
              {"resend_requests_in", c.resend_requests_in},
              {"resend_requests_out", c.resend_requests_out},
              {"sequence_resets_in", c.sequence_resets_in},
              {"sequence_resets_out", c.sequence_resets_out},
              {"gap_fills_in", c.gap_fills_in},
              {"gap_fills_out", c.gap_fills_out}};
}

json to_json(const Check &check) {
  return json{{"id", check.id},
              {"kind", experiment::to_string(check.kind)},
              {"statement", check.statement},
              {"satisfied", check.satisfied},
              {"observed", check.observed},
              {"evidence", check.evidence}};
}

// ---------------------------------------------------------------------------
// The run
// ---------------------------------------------------------------------------

/// Everything the run learned, filled in as it goes. The checks at the end
/// read only this; nothing is re-derived from live objects afterwards.
struct Observed {
  bool listening{};
  std::string listen_error;
  std::optional<fixtures::LogonDetails> logon;
  std::optional<fixtures::InboundOrder> first;
  std::optional<ProfileViolation> violation;
  bool order_accepted{};
  std::string accept_error;
  bool ack_sent{};
  HandOff ack_hand_off{HandOff::not_attempted};
  std::string ack_error;
  bool fill_recorded{};
  bool fill_sent{};
  HandOff fill_hand_off{HandOff::not_attempted};
  std::string fill_error;
  /// The answer to a refused order (D-1 R1), and what became of it.
  std::optional<fixtures::OrderRefusal> refusal;
  HandOff refusal_hand_off{HandOff::not_attempted};
  std::string refusal_error;
  /// session-only (F-09): the three results, recorded separately.
  bool hold_completed{};
  std::int64_t held_ms{};
  std::size_t repeated_deliveries{};
  std::size_t second_orders{};
  std::vector<json> later_orders;
  /// The run's first Logon decision (sequence policy or FIX engine).
  std::optional<fixtures::LogonDecision> logon_decision;
  /// The origin of the run's first order (SC-1, SC-2).
  fixtures::OrderOrigin origin{fixtures::OrderOrigin::confirmed};
  std::string origin_detail;
  /// Orders that arrived in a later session than the run's first: never
  /// executed, never compared with the run's order.
  std::vector<json> outside_orders;
  Termination termination{Termination::internal_error};
  std::string internal_error;

  // Journal ids backing each claim.
  std::uint64_t listening_id{}, logon_id{}, order_id{}, accepted_id{}, ack_id{}, recorded_id{},
      fill_id{}, end_id{}, refusal_id{}, hold_started_id{}, hold_completed_id{}, close_id{},
      logon_decision_id{}, origin_id{};
};

enum class Woke : std::uint8_t { condition, timeout, stopped };

/// Waits for `pred` against the engine, until `deadline`. The engine's
/// generation counter makes this an event wait, not a poll: the predicate is
/// re-read only when a callback has changed something. The wait is cut into
/// slices of at most 200 ms solely so a stop request is noticed promptly.
template <typename Pred>
Woke await(const fixtures::BrokerEngine &engine, Pred pred, Clock::time_point deadline,
           const std::atomic<bool> *stop) {
  for (;;) {
    const auto seen = engine.generation();
    if (pred()) {
      return Woke::condition;
    }
    if (stop != nullptr && stop->load()) {
      return Woke::stopped;
    }
    const auto now = Clock::now();
    if (now >= deadline) {
      return Woke::timeout;
    }
    const auto slice = std::min<Clock::duration>(deadline - now, 200ms);
    (void)engine.wait_change(seen, std::chrono::duration_cast<std::chrono::milliseconds>(slice) + 1ms);
  }
}

/// How the session ended, from what was exchanged rather than from who
/// asked: a Logout received before one was sent was the initiator's; one sent
/// first was the broker's; none at all was a lost connection.
Termination ended_by(const fixtures::EngineCounters &c, bool broker_asked) {
  if (broker_asked && c.logouts_sent > 0) {
    return Termination::broker_initiated_logout;
  }
  if (c.logouts_received > 0) {
    return Termination::initiator_logout;
  }
  return Termination::connection_lost;
}

/// Who ended the session, from the Logout counters: kept apart from the
/// termination reason, which says why the run ended (D-5).
std::string_view session_ended_by(const fixtures::EngineCounters &c, bool broker_asked) {
  if (c.logons == 0) {
    return "never_established";
  }
  if (broker_asked && c.logouts_sent > 0) {
    return c.logouts_received > 0 ? "broker_logout_answered" : "broker_logout_unanswered";
  }
  if (c.logouts_received > 0) {
    return "initiator_logout";
  }
  return "connection_lost";
}

/// An event is bounded: a context larger than this is replaced by a note of
/// its size rather than written (G6). Nothing a run records comes near it.
constexpr std::size_t kMaxEventContextBytes = 16 * 1024;

/// Whether the session the run established (its first Logon) is over: logged
/// off now, or followed by a later Logon, which QuickFIX accepts only once
/// the earlier session has ended. Unlike "logged on now", this stays true
/// once it is true, however late the run looks: a disconnect followed by a
/// new Logon must not read as the same session still going.
bool first_session_over(const fixtures::BrokerEngine &engine) {
  return !engine.logged_on() || engine.counters().logons > 1;
}

/// Whether an order of the run's own session (its first accepted one) has
/// arrived. Orders of a later session are not the run's, however early the
/// run looks at them (SC-2).
bool run_order_arrived(const fixtures::BrokerEngine &engine) {
  const auto inbound = engine.inbound_orders();
  return !inbound.empty() && inbound.front().session_ordinal == 1;
}

/// Whether the run's first Logon decision was a refusal.
bool first_logon_refused(const fixtures::BrokerEngine &engine) {
  const auto first = engine.first_logon_decision();
  return first && !first->accepted;
}

class Run {
public:
  Run(const ServeOptions &options, const ProgressSink &progress)
      : options_(options), progress_(progress), journal_(options.out, options.journal_limits) {}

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
  /// Moves the lifecycle on and records the transition (G2). A transition
  /// the table does not allow is still recorded, and makes the run's own
  /// consistency check fail: the simulator never hides a step it got wrong.
  void enter(State next) {
    if (state_ == next) {
      return;
    }
    const bool ok = allowed(options_.config.profile.kind, state_, next);
    const auto id = note("state_changed", {{"from", to_string(state_)}, {"to", to_string(next)}, {"allowed", ok}});
    if (!ok && illegal_transition_.empty()) {
      illegal_transition_ = std::format("{} -> {}", to_string(state_), to_string(next));
    }
    lifecycle_.push_back(json{{"state", to_string(next)}, {"event_id", id}});
    state_ = next;
  }
  [[nodiscard]] Clock::time_point after(std::chrono::seconds s) const { return Clock::now() + s; }

  void session(fixtures::BrokerEngine &engine);
  void handle_order(fixtures::BrokerEngine &engine);
  void wait_logout(fixtures::BrokerEngine &engine);
  /// session-only: holds the session for the planned period, then ends it.
  void hold(fixtures::BrokerEngine &engine);
  void take_later_orders(const fixtures::BrokerEngine &engine);
  void record_outside_order(const fixtures::InboundOrder &order);
  /// The run's first Logon was refused: record why, and end the run.
  void logon_rejected(const fixtures::LogonDecision &decision);
  [[nodiscard]] json decision_json(const fixtures::LogonDecision &decision) const;
  /// summary.session.sequence (SC-4).
  [[nodiscard]] json sequence_json(const fixtures::EngineCounters &counters) const;
  void broker_logout(fixtures::BrokerEngine &engine, const std::string &reason);
  /// Sends the answer to the refused first order and records its hand-off.
  void refuse_order(fixtures::BrokerEngine &engine);
  /// Records what became of one mandatory report; true only if it was
  /// handed to a logged-on session.
  bool hand_off(const fixtures::BrokerEngine &engine, HandOff result,
                const std::expected<void, std::string> &sent, const std::string &exec_id,
                std::string_view what, std::uint64_t &event_id, std::string &error);
  [[nodiscard]] std::vector<std::string> warnings(Status status) const;

  std::vector<Check> checks(const fixtures::EngineCounters &counters,
                            const model::BrokerSnapshot &ledger, bool journal_ok,
                            const std::string &journal_detail);
  void step_checks(std::vector<Check> &out, const fixtures::EngineCounters &counters,
                   const model::BrokerSnapshot &ledger) const;
  json summary(const ServeOutcome &outcome, const fixtures::EngineCounters &counters,
               const model::BrokerSnapshot &ledger, const std::vector<json> &reports) const;
  json manifest() const;
  [[nodiscard]] json refusal_json() const;
  [[nodiscard]] json hold_json() const;

  const ServeOptions &options_;
  const ProgressSink &progress_;
  trace::Journal journal_;
  Observed seen_;
  /// Mutable: the summary is built in a const member and still notes what
  /// it had to escape.
  mutable TextNotes text_;
  std::size_t inbound_taken_{};
  bool broker_asked_logout_{};
  State state_{State::initializing};
  std::vector<json> lifecycle_;
  std::string illegal_transition_;
  /// complete / incomplete / unknown, with why; set once the journal is closed.
  std::string completeness_{"unknown"};
  std::string completeness_detail_;
  /// The engine's sequence observations, read once its threads are done.
  fixtures::SequenceObservation sequence_;
  std::string tag_{run_tag()};
  std::string order_id_{std::format("SIM-ORD-{}", tag_)};
  std::string ack_exec_id_{std::format("SIM-EXEC-{}-1", tag_)};
  std::string fill_exec_id_{std::format("SIM-EXEC-{}-2", tag_)};
  std::string refusal_exec_id_{std::format("SIM-EXEC-{}-R", tag_)};
};

void Run::broker_logout(fixtures::BrokerEngine &engine, const std::string &reason) {
  enter(State::closing);
  broker_asked_logout_ = true;
  if (const auto asked = engine.logout(reason); !asked) {
    note("broker_logout_failed", {{"detail", asked.error()}});
    return;
  }
  note("broker_logout_requested", {{"reason", reason}});
  (void)await(engine, [&] { return !engine.logged_on(); }, after(kLogoutGrace), nullptr);
}

void Run::take_later_orders(const fixtures::BrokerEngine &engine) {
  const auto inbound = engine.inbound_orders();
  for (; inbound_taken_ < inbound.size(); ++inbound_taken_) {
    const auto &later = inbound[inbound_taken_];
    if (later.session_ordinal != 1 || !seen_.first) {
      record_outside_order(later);
      continue;
    }
    json event{{"seq_num", later.seq_num},
               {"poss_dup", later.poss_dup},
               {"poss_resend", later.poss_resend},
               {"structure", structure_json(later.body)}};
    if (later.order) {
      event["order"] = to_json(*later.order, text_, "later_orders.order");
    } else {
      event["unreadable"] = to_json(later.order.error(), text_, "later_orders");
    }
    // Two separate steps (D-3): what the content says, then what the broker
    // does. The model's view must agree too: both read and equal, or both
    // unreadable for the same reason.
    const auto &first = *seen_.first;
    const auto comparison = compare(first.body, later.body);
    const bool modelled_equal =
        (first.order && later.order && classify_later(*first.order, *later.order) == LaterOrder::repeated_delivery)
        || (!first.order && !later.order && first.order.error() == later.order.error());
    const auto decision = decide(comparison.kind, modelled_equal);
    event["correspondence"] = to_string(comparison.kind);
    event["differing_fields"] = comparison.differing_fields;
    event["transact_time_differs"] = comparison.transact_time_differs;
    const bool repeat = decision == LaterDecision::ignore_as_repeat;
    event["classification"] = repeat ? "repeated_delivery" : "second_order";
    if (repeat) {
      seen_.repeated_deliveries += 1;
      say("Repeated delivery of the order already received ignored");
    } else {
      seen_.second_orders += 1;
      say("Second order refused: one order per run; it is not executed");
    }
    note("later_order", event);
    seen_.later_orders.push_back(std::move(event));
  }
}

void Run::record_outside_order(const fixtures::InboundOrder &order) {
  json event{{"seq_num", order.seq_num},
             {"poss_dup", order.poss_dup},
             {"poss_resend", order.poss_resend},
             {"session_ordinal", order.session_ordinal},
             {"origin", fixtures::to_string(fixtures::OrderOrigin::outside_run_session)},
             {"structure", structure_json(order.body)}};
  if (order.order) {
    event["order"] = to_json(*order.order, text_, "orders_outside_run_session.order");
  } else {
    event["unreadable"] = to_json(order.order.error(), text_, "orders_outside_run_session");
  }
  note("order_outside_run_session", event);
  say("An order arrived after the run's session had ended; it is not the run's and is not executed");
  seen_.outside_orders.push_back(std::move(event));
}

json Run::decision_json(const fixtures::LogonDecision &d) const {
  const auto optional_number = [](const std::optional<std::uint64_t> &v) { return v ? json(*v) : json(nullptr); };
  return json{{"policy", fixtures::kSequencePolicyName},
              {"decided_by", d.by == fixtures::LogonDecision::By::sequence_policy ? "sequence_policy" : "fix_engine"},
              {"decision", d.accepted ? "accepted" : "rejected"},
              {"reason", d.reason},
              {"detail", text_.put("session.sequence.detail", d.detail, kMaxDetailText)},
              {"msg_seq_num", optional_number(d.msg_seq_num)},
              {"reset_seq_num_flag", d.reset_seq_num_flag ? json(*d.reset_seq_num_flag) : json(nullptr)},
              {"next_expected_msg_seq_num", optional_number(d.next_expected_msg_seq_num)},
              {"expected_incoming", optional_number(d.expected_incoming)},
              {"next_outgoing", optional_number(d.next_outgoing)}};
}

json Run::sequence_json(const fixtures::EngineCounters &c) const {
  const auto number = [](const std::optional<std::uint64_t> &v) { return v ? json(*v) : json(nullptr); };
  const bool have_initial = sequence_.initial_expected_incoming && sequence_.initial_next_outgoing;
  json out{{"policy", fixtures::kSequencePolicyName},
           {"store", "new_per_run"},
           {"initial",
            {{"expected_incoming", number(sequence_.initial_expected_incoming)},
             {"next_outgoing", number(sequence_.initial_next_outgoing)},
             {"source", have_initial ? "observed" : "unavailable"}}}};
  if (sequence_.decisions.empty()) {
    out["logon"] = json{{"status", "not_observed"},
                        {"msg_seq_num", nullptr},
                        {"reset_seq_num_flag", nullptr},
                        {"next_expected_msg_seq_num", nullptr},
                        {"source", "unavailable"}};
    out["decision"] = "none";
    out["decided_by"] = nullptr;
    out["reason"] = "no_logon_observed";
    out["detail"] = "no Logon reached the broker, and the FIX engine refused none on its own";
  } else {
    const auto &d = sequence_.decisions.front();
    const bool by_policy = d.by == fixtures::LogonDecision::By::sequence_policy;
    out["logon"] = json{{"status", d.accepted ? "accepted" : by_policy ? "rejected_by_policy" : "rejected_by_fix_engine"},
                        {"msg_seq_num", number(d.msg_seq_num)},
                        {"reset_seq_num_flag", d.reset_seq_num_flag ? json(*d.reset_seq_num_flag) : json(nullptr)},
                        {"next_expected_msg_seq_num", number(d.next_expected_msg_seq_num)},
                        {"source", by_policy ? "observed" : "unavailable"}};
    out["decision"] = d.accepted ? "accepted" : "rejected";
    out["decided_by"] = by_policy ? "sequence_policy" : "fix_engine";
    out["reason"] = d.reason;
    out["detail"] = text_.put("session.sequence.detail", d.detail, kMaxDetailText);
    out["at_decision"] = json{{"expected_incoming", number(d.expected_incoming)},
                              {"next_outgoing", number(d.next_outgoing)},
                              {"source", by_policy ? "observed" : "unavailable"}};
  }
  const bool accepted = !sequence_.decisions.empty() && sequence_.decisions.front().accepted;
  out["session_accepted"] = accepted && c.logons > 0;
  out["decision_event_id"] = seen_.logon_decision_id != 0 ? json(seen_.logon_decision_id) : json(nullptr);
  std::size_t later_accepted = 0;
  std::size_t later_rejected = 0;
  for (std::size_t i = 1; i < sequence_.decisions.size(); ++i) {
    (sequence_.decisions[i].accepted ? later_accepted : later_rejected) += 1;
  }
  out["later_logons"] = json{{"accepted", later_accepted}, {"rejected", later_rejected}};
  out["observed"] = json{{"resend_requests_out", c.resend_requests_out},
                         {"resend_requests_in", c.resend_requests_in},
                         {"sequence_resets_out", c.sequence_resets_out},
                         {"sequence_resets_in", c.sequence_resets_in},
                         {"gap_fills_out", c.gap_fills_out},
                         {"gap_fills_in", c.gap_fills_in}};
  out["meaning"] =
      "policy and store are configured; initial is the broker's store as observed before it took a "
      "connection; logon holds the run's first Logon as observed (unavailable when the FIX engine "
      "refused it before the broker saw it, or when none arrived); decision and reason are derived "
      "by the policy, or taken from the FIX engine's Logout; observed counts the session's "
      "retransmission traffic over the whole run";
  return out;
}

void Run::logon_rejected(const fixtures::LogonDecision &decision) {
  seen_.logon_decision = decision;
  seen_.logon_decision_id = note("logon_rejected", decision_json(decision));
  seen_.termination = Termination::logon_rejected;
  say(std::format("Logon rejected: {}", text_.put("session.sequence.detail", decision.detail, kMaxDetailText)));
}

void Run::handle_order(fixtures::BrokerEngine &engine) {
  const auto inbound = engine.inbound_orders();
  seen_.first = inbound.front();
  inbound_taken_ = 1;
  const auto &first = *seen_.first;

  seen_.origin = fixtures::order_origin(first.poss_dup, first.poss_resend, first.session_ordinal);
  const bool origin_confirmed = seen_.origin == fixtures::OrderOrigin::confirmed;
  json event{{"seq_num", first.seq_num},
             {"poss_dup", first.poss_dup},
             {"poss_resend", first.poss_resend},
             {"origin", fixtures::to_string(seen_.origin)},
             {"structure", structure_json(first.body)}};
  if (first.order) {
    event["order"] = to_json(*first.order, text_, "order");
  } else {
    event["unreadable"] = to_json(first.order.error(), text_, "order");
  }
  // A possible duplicate of an order this run never saw is neither checked
  // against the profile nor refused: an answer about it would claim a state
  // of the original that the run does not know (SC-1).
  if (origin_confirmed) {
    seen_.violation = first.order ? check(options_.config.profile, *first.order)
                                  : check_unreadable(first.order.error());
  }
  if (seen_.violation) {
    // The detail can quote a value from the wire.
    seen_.violation->detail = text_.put("order.violation.detail", seen_.violation->detail, kMaxDetailText);
  }
  seen_.order_id = note("order_received", event);

  if (!origin_confirmed) {
    const auto flag = seen_.origin == fixtures::OrderOrigin::poss_dup ? "PossDupFlag=Y" : "PossResend=Y";
    const auto detail = std::format("the run's first order carried {}: a possible duplicate of an order this "
                                    "run never saw. It is not executed and not refused",
                                    flag);
    seen_.origin_detail = detail;
    seen_.origin_id = note("order_origin_unconfirmed", {{"origin", fixtures::to_string(seen_.origin)},
                                                        {"detail", detail}});
    say(std::format("Order not executed: {}", detail));
    seen_.termination = Termination::unconfirmed_order_origin;
    broker_logout(engine, std::format("order of unconfirmed origin ({} on the first order); nothing was executed", flag));
    take_later_orders(engine);
    return;
  }

  if (!first.order && !seen_.violation) {
    // The broker could not read an order for reasons of its own.
    seen_.termination = Termination::internal_error;
    seen_.internal_error = text_.put(
        "internal_error", std::format("the order could not be read: {}", first.order.error().detail),
        kMaxDetailText);
    say(std::format("Internal error: {}", seen_.internal_error));
    broker_logout(engine, "internal error");
    return;
  }

  if (seen_.violation) {
    note("profile_violation", {{"code", seen_.violation->code}, {"detail", seen_.violation->detail}});
    say(std::format("Order refused: {} ({})", seen_.violation->code, seen_.violation->detail));
    enter(State::refused);
    seen_.termination = Termination::profile_violation;
    // R1 (D-1): the order's terminal answer first, then the broker's Logout.
    // QuickFIX sends both on the one session, in that order.
    refuse_order(engine);
    broker_logout(engine, std::format("profile violation: {}", seen_.violation->code));
    // Anything that arrived before the session ended is classified too: a
    // repeat of the refused order is not refused a second time (F-08, E
    // before B), and nothing after it is executed.
    take_later_orders(engine);
    return;
  }

  // ORDER ACCEPTED, then ACKNOWLEDGED: the ledger's acceptance and the send
  // are separate facts with separate evidence. acknowledge() does both; which
  // one failed is read back from the ledger.
  const bool before_ack = engine.logged_on();
  const auto acked = engine.acknowledge();
  const bool after_ack = engine.logged_on();
  const auto after_accept = engine.snapshot();
  seen_.order_accepted = after_accept.order_accepted;
  if (!seen_.order_accepted) {
    // The profile took the order and the ledger did not: the simulator
    // disagrees with itself, which is its own error, not the initiator's.
    seen_.accept_error = acked ? "the ledger did not record the order" : acked.error();
    note("order_not_accepted", {{"detail", text_.put("order_not_accepted.detail", seen_.accept_error, kMaxDetailText)}});
    seen_.termination = Termination::internal_error;
    seen_.internal_error = text_.put(
        "internal_error", std::format("the ledger did not accept a compatible order: {}", seen_.accept_error),
        kMaxDetailText);
    broker_logout(engine, "internal error");
    return;
  }
  seen_.accepted_id = note("order_accepted", {{"order_id", order_id_}, {"broker_ledger", to_json(after_accept, text_)}});
  enter(State::order_accepted);
  say("Order accepted");
  say(std::format("  ClOrdID: {}", text_.put("order.cl_ord_id", first.order->cl_ord_id)));
  say(std::format("  Symbol: {}", text_.put("order.symbol", first.order->symbol)));
  say(std::format("  Quantity: {}", first.order->order_qty));

  seen_.ack_hand_off = classify_hand_off(acked.has_value(), before_ack, after_ack);
  if (!hand_off(engine, seen_.ack_hand_off, acked, ack_exec_id_, "New", seen_.ack_id, seen_.ack_error)) {
    return;
  }
  seen_.ack_sent = true;
  enter(State::acknowledged);
  say("Acknowledgement issued");

  // FILLED, then REPORT SENT.
  const auto plan = planned_fill(options_.config.profile, *first.order);
  const bool before_fill = engine.logged_on();
  const auto filled = engine.fill(fill_exec_id_, plan.qty, plan.price);
  const bool after_fill_on = engine.logged_on();
  const auto after_fill = engine.snapshot();
  seen_.fill_recorded = after_fill.order_status == model::OrdStatus::Filled;
  if (seen_.fill_recorded) {
    seen_.recorded_id = note("execution_recorded", {{"broker_ledger", to_json(after_fill, text_)}});
  }
  seen_.fill_hand_off = seen_.fill_recorded
                            ? classify_hand_off(filled.has_value(), before_fill, after_fill_on)
                            : HandOff::not_attempted;
  if (seen_.fill_recorded
      && hand_off(engine, seen_.fill_hand_off, filled, fill_exec_id_, "Filled", seen_.fill_id,
                  seen_.fill_error)) {
    seen_.fill_sent = true;
    enter(State::filled);
    say("Execution issued");
    if (const auto report = engine.issued_report(fill_exec_id_)) {
      say(std::format("  LastQty: {}", report->last_qty.value_or(0)));
      say(std::format("  LastPx: {}", report->last_px ? report->last_px->to_string() : "-"));
      say(std::format("  AvgPx: {}", report->avg_px.to_string()));
      say(std::format("  CumQty: {}", report->cum_qty));
      say(std::format("  LeavesQty: {}", report->leaves_qty));
    }
  } else if (!seen_.fill_recorded && seen_.fill_error.empty()) {
    seen_.fill_error = filled ? "the ledger did not record the execution" : filled.error();
    note("execution_not_recorded", {{"detail", seen_.fill_error}});
    seen_.termination = Termination::internal_error;
    seen_.internal_error = text_.put(
        "internal_error", std::format("the execution was not recorded: {}", seen_.fill_error), kMaxDetailText);
  }
}

void Run::refuse_order(fixtures::BrokerEngine &engine) {
  const auto &first = *seen_.first;
  const auto answer = refusal_answer(first.body, first.seq_num, *seen_.violation, refusal_exec_id_);
  seen_.refusal = answer;
  const bool er = answer.form == fixtures::OrderRefusal::Form::execution_report;
  const bool before = engine.logged_on();
  const auto sent = engine.refuse(answer);
  const bool after_send = engine.logged_on();
  seen_.refusal_hand_off = classify_hand_off(sent.has_value(), before, after_send);

  json event{{"form", er ? "execution_report_rejected" : "business_message_reject"},
             {"hand_off", to_string(seen_.refusal_hand_off)},
             {"text", answer.text}};
  if (er) {
    event["exec_id"] = answer.exec_id;
    event["ord_rej_reason"] = answer.ord_rej_reason;
  } else {
    event["ref_seq_num"] = answer.ref_seq_num;
    event["business_reject_reason"] = answer.business_reject_reason;
  }
  switch (seen_.refusal_hand_off) {
  case HandOff::handed_to_session:
    seen_.refusal_id = note("refusal_sent", event);
    say(er ? std::format("Rejection issued: ExecutionReport Rejected (OrdRejReason={})", answer.ord_rej_reason)
           : std::string{"Rejection issued: BusinessMessageReject"});
    return;
  case HandOff::submission_unconfirmed:
    // As for any report: the session was not logged on throughout, so
    // whether the answer went out cannot be established.
    seen_.refusal_error = "the session was not logged on throughout the hand-off; whether the "
                          "refusal was transmitted cannot be established";
    event["detail"] = seen_.refusal_error;
    note("refusal_not_sent", event);
    say("Rejection submission unconfirmed: the session ended around it");
    return;
  case HandOff::refused:
  case HandOff::not_attempted:
    // The engine would not take the message: the simulator's failure, not a
    // business refusal: an internal failure is never reported as one.
    seen_.refusal_error = sent ? std::string{"not attempted"} : sent.error();
    event["detail"] = seen_.refusal_error;
    note("refusal_send_failed", event);
    seen_.termination = Termination::internal_error;
    seen_.internal_error = std::format("the refusal was not sent: {}", seen_.refusal_error);
    say(std::format("Internal error: {}", seen_.internal_error));
    return;
  }
}

bool Run::hand_off(const fixtures::BrokerEngine &engine, HandOff result,
                   const std::expected<void, std::string> &sent, const std::string &exec_id,
                   std::string_view what, std::uint64_t &event_id, std::string &error) {
  switch (result) {
  case HandOff::handed_to_session:
    event_id = note("report_sent", {{"exec_id", exec_id},
                                    {"report", what},
                                    {"hand_off", to_string(result)},
                                    {"counters", to_json(engine.counters())}});
    return true;
  case HandOff::submission_unconfirmed:
    // The session was not logged on throughout the hand-off. QuickFIX may
    // have transmitted the report or only stored it for a resend; the run
    // cannot tell which, so it claims neither, and gives no verdict.
    error = "the session was not logged on throughout the hand-off; whether the report was "
            "transmitted cannot be established";
    note("report_not_sent", {{"exec_id", exec_id}, {"report", what},
                             {"hand_off", to_string(result)}, {"detail", error}});
    seen_.termination = ended_by(engine.counters(), broker_asked_logout_);
    say(std::format("{} submission unconfirmed: the session ended around it", what));
    return false;
  case HandOff::refused:
  case HandOff::not_attempted:
    error = sent ? std::string{"not attempted"} : sent.error();
    note("report_send_failed", {{"exec_id", exec_id}, {"report", what},
                                {"hand_off", to_string(result)}, {"detail", error}});
    seen_.termination = Termination::internal_error;
    seen_.internal_error = std::format("the {} report was not sent: {}", what, error);
    return false;
  }
  return false;
}

void Run::wait_logout(fixtures::BrokerEngine &engine) {
  enter(State::waiting_logout);
  say("Waiting for Logout");
  const auto deadline = after(options_.config.timeouts.logout);
  for (;;) {
    const auto taken = inbound_taken_;
    const auto woke = await(
        engine,
        [&] { return first_session_over(engine) || engine.inbound_orders().size() > taken; },
        deadline, options_.stop_requested);
    take_later_orders(engine);
    if (woke == Woke::condition && !first_session_over(engine)) {
      continue; // a later order arrived; keep waiting for the logout
    }
    if (woke == Woke::condition) {
      seen_.termination = ended_by(engine.counters(), broker_asked_logout_);
    } else if (woke == Woke::timeout) {
      seen_.termination = Termination::observation_window_elapsed;
      note("observation_window_elapsed", {{"logout_timeout_s", options_.config.timeouts.logout.count()}});
      broker_logout(engine, "observation window elapsed");
    } else {
      seen_.termination = Termination::interrupted;
      broker_logout(engine, "interrupted");
    }
    return;
  }
}

void Run::hold(fixtures::BrokerEngine &engine) {
  const auto &config = options_.config;
  const auto planned = config.profile.hold;
  enter(State::holding);
  const auto started = Clock::now();
  seen_.hold_started_id = note("hold_started", {{"hold_seconds", planned.count()}});
  say(std::format("Holding the session for {} s", planned.count()));
  const auto woke = await(engine, [&] { return first_session_over(engine); }, started + planned,
                          options_.stop_requested);
  seen_.held_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();

  if (woke == Woke::condition) {
    // D-4: the session ended before the planned period was over. However
    // orderly its Logout, the hold did not take place.
    seen_.termination = ended_by(engine.counters(), broker_asked_logout_);
    note("hold_cut_short", {{"held_ms", seen_.held_ms},
                            {"hold_seconds", planned.count()},
                            {"termination", to_string(seen_.termination)}});
    say(std::format("The session ended before the hold completed ({} after {} ms)", to_string(seen_.termination),
                    seen_.held_ms));
    return;
  }
  if (woke == Woke::stopped) {
    seen_.termination = Termination::interrupted;
    note("hold_interrupted", {{"held_ms", seen_.held_ms}, {"hold_seconds", planned.count()}});
    broker_logout(engine, "interrupted");
    return;
  }

  seen_.hold_completed = true;
  seen_.hold_completed_id = note("hold_completed", {{"held_ms", seen_.held_ms}, {"hold_seconds", planned.count()}});
  enter(State::hold_completed);
  say("Hold completed");

  // The broker ends the session and waits, at most the logout timeout, for
  // the initiator's answer. QuickFIX may end an unanswered Logout sooner.
  enter(State::closing);
  broker_asked_logout_ = true;
  if (const auto asked = engine.logout("hold completed"); !asked) {
    note("broker_logout_failed", {{"detail", asked.error()}});
    seen_.termination = Termination::internal_error;
    seen_.internal_error = std::format("the broker could not end the session: {}", asked.error());
    return;
  }
  note("broker_logout_requested", {{"reason", "hold completed"}});
  (void)await(engine, [&] { return !engine.logged_on(); }, after(config.timeouts.logout), nullptr);
  const auto counters = engine.counters();
  const bool orderly = counters.logouts_received > 0 && !engine.logged_on();
  // D-5: hold_completed only when the session also ended in order; a
  // technical end after the hold is reported as itself.
  seen_.termination = orderly ? Termination::hold_completed : ended_by(counters, broker_asked_logout_);
  if (!orderly && engine.logged_on()) {
    note("logout_unanswered", {{"logout_timeout_s", config.timeouts.logout.count()}});
    say("The initiator did not answer the Logout in time");
    return;
  }
  seen_.close_id = note("session_closed", {{"session_ended_by", session_ended_by(counters, broker_asked_logout_)}});
  say(orderly ? "Session closed: the initiator answered the Logout" : "Session closed without a Logout answer");
}

void Run::session(fixtures::BrokerEngine &engine) {
  const auto &config = options_.config;

  // LISTENING: the acceptor really bound the configured port.
  try {
    const auto bound = engine.start();
    if (bound != config.session.listen_port) {
      seen_.listen_error =
          std::format("the acceptor bound {} instead of {}", bound, config.session.listen_port);
    } else {
      seen_.listening = true;
    }
  } catch (const std::exception &e) {
    seen_.listen_error = std::format("cannot listen on {}:{}: {}", kListenAddress,
                                     config.session.listen_port, e.what());
  }
  if (!seen_.listening) {
    note("listen_failed", {{"detail", seen_.listen_error}});
    seen_.termination = Termination::internal_error;
    seen_.internal_error = seen_.listen_error;
    return;
  }
  seen_.listening_id = note("listening", {{"address", kListenAddress},
                                          {"port", config.session.listen_port}});
  enter(State::listening);
  say(std::format("Listening: {}:{}", kListenAddress, config.session.listen_port));
  enter(State::waiting_logon);
  say("Waiting for FIX Logon");

  // SESSION READY: QuickFIX completed a Logon with the configured identity
  // (it refuses any other CompIDs before the application hears of them).
  // Wait for the event, not the state: a Logon and the disconnect after it
  // can both be handled before this thread looks, and then "logged on now"
  // is false although a session was established. The logon counter keeps it.
  // A refused first Logon ends the waiting too: the policy refuses every
  // later Logon of the run, so nothing can be established after it.
  switch (await(engine, [&] { return engine.counters().logons > 0 || first_logon_refused(engine); },
                after(config.timeouts.logon), options_.stop_requested)) {
  case Woke::condition: break;
  case Woke::timeout:
    note("logon_timeout", {{"logon_timeout_s", config.timeouts.logon.count()}});
    seen_.termination = Termination::logon_timeout;
    say("No Logon before the logon timeout");
    return;
  case Woke::stopped:
    seen_.termination = Termination::interrupted;
    return;
  }
  if (engine.counters().logons == 0) {
    logon_rejected(*engine.first_logon_decision());
    return;
  }
  seen_.logon_decision = engine.first_logon_decision();
  seen_.logon = engine.logon_details();
  json logon{{"sender_comp_id", config.session.sender_comp_id},
             {"target_comp_id", config.session.target_comp_id}};
  if (seen_.logon) {
    logon["heartbeat_seconds"] = seen_.logon->heartbeat_seconds;
    logon["reset_seq_num"] = seen_.logon->reset_seq_num;
    logon["seq_num"] = seen_.logon->seq_num;
  }
  if (seen_.logon_decision) {
    logon["sequence"] = decision_json(*seen_.logon_decision);
  }
  seen_.logon_id = note("session_established", logon);
  seen_.logon_decision_id = seen_.logon_id;
  enter(State::session_established);
  say("Session established");
  if (config.profile.kind == ProfileKind::session_only) {
    hold(engine);
    return;
  }
  enter(State::waiting_order);
  say("Waiting for order");

  // An order, or the session ending without one.
  switch (await(engine,
                [&] { return run_order_arrived(engine) || first_session_over(engine); },
                after(config.timeouts.order), options_.stop_requested)) {
  case Woke::condition: break;
  case Woke::timeout:
    note("order_timeout", {{"order_timeout_s", config.timeouts.order.count()}});
    say("No order before the order timeout");
    broker_logout(engine, "no order before the order timeout");
    seen_.termination = Termination::order_timeout;
    return;
  case Woke::stopped:
    seen_.termination = Termination::interrupted;
    broker_logout(engine, "interrupted");
    return;
  }
  if (!run_order_arrived(engine)) {
    seen_.termination = ended_by(engine.counters(), broker_asked_logout_);
    note("session_ended_before_order", {{"termination", to_string(seen_.termination)}});
    say("The session ended before any order arrived");
    take_later_orders(engine); // any order of a later session: recorded, not executed
    return;
  }

  handle_order(engine);
  if (seen_.violation || !seen_.fill_sent) {
    return;
  }
  wait_logout(engine);
}

std::vector<Check> Run::checks(const fixtures::EngineCounters &counters,
                               const model::BrokerSnapshot &ledger, bool journal_ok,
                               const std::string &journal_detail) {
  std::vector<Check> out;
  step_checks(out, counters, ledger);
  // Whatever step the run reached, how it ended and whether its evidence was
  // written are always stated.
  const auto end = seen_.end_id;
  out.push_back(Check{.id = "serve.run_completed",
                      .kind = CheckKind::evidence,
                      .statement = "the run reached its end rather than being cut short",
                      .satisfied = seen_.termination != Termination::interrupted
                                && seen_.termination != Termination::internal_error,
                      .observed = std::string{to_string(seen_.termination)},
                      .evidence = end != 0 ? std::vector<std::uint64_t>{end} : std::vector<std::uint64_t>{}});
  out.push_back(Check{.id = "serve.lifecycle_consistent",
                      .kind = CheckKind::evidence,
                      .statement = "every lifecycle transition the run took is one its profile allows",
                      .satisfied = illegal_transition_.empty(),
                      .observed = illegal_transition_.empty()
                                      ? std::format("{} transitions", lifecycle_.size() - 1)
                                      : std::format("not allowed: {}", illegal_transition_),
                      .evidence = {}});
  out.push_back(Check{.id = "journal.complete",
                      .kind = CheckKind::evidence,
                      .statement = "every evidence event was written to the run's artifacts",
                      .satisfied = journal_ok,
                      .observed = journal_detail,
                      .evidence = {}});
  return out;
}

void Run::step_checks(std::vector<Check> &out, const fixtures::EngineCounters &counters,
                      const model::BrokerSnapshot &ledger) const {
  const auto add = [&](CheckKind kind, std::string id, std::string statement, bool satisfied,
                       std::string observed, std::vector<std::uint64_t> evidence) {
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
      std::format("the acceptor was listening on {}:{}", kListenAddress, config.session.listen_port),
      seen_.listening, seen_.listening ? "bound" : seen_.listen_error, {seen_.listening_id});
  if (!seen_.listening) {
    return;
  }
  if (seen_.logon_decision) {
    // SC-3: the session state was agreed before anything of the session was
    // accepted. Present whenever a Logon was decided on; a run that saw none
    // is the logon timeout's.
    const auto &d = *seen_.logon_decision;
    add(CheckKind::evidence, "session.sequence_policy",
        std::format("the run's first Logon agreed with the broker's new session state ({} policy)",
                    fixtures::kSequencePolicyName),
        d.accepted,
        std::format("{}{}: {}", d.by == fixtures::LogonDecision::By::fix_engine ? "FIX engine " : "", d.reason,
                    text_.put("session.sequence.detail", d.detail, kMaxDetailText)),
        {seen_.logon_decision_id});
    if (!d.accepted) {
      return;
    }
  }
  add(CheckKind::evidence, "serve.session_established",
      std::format("{} logged on as {}", config.session.target_comp_id,
                  config.session.sender_comp_id) + "'s counterparty",
      seen_.logon_id != 0,
      seen_.logon ? std::format("HeartBtInt={} ResetSeqNumFlag={}", seen_.logon->heartbeat_seconds,
                                seen_.logon->reset_seq_num ? "Y" : "N")
                  : std::string{"no Logon"},
      {seen_.logon_id});
  if (seen_.logon_id == 0) {
    return;
  }
  const auto nothing_rejected = [&] {
    const auto rejects = counters.session_rejects_sent + counters.session_rejects_received
                       + counters.business_rejects_sent + counters.business_rejects_received;
    add(CheckKind::invariant, "protocol.nothing_was_rejected",
        "neither side rejected a message, and no unsupported message was sent",
        rejects == 0 && counters.unsupported_messages_in == 0,
        std::format("session rejects sent={} received={} business rejects sent={} received={} "
                    "unsupported={}",
                    counters.session_rejects_sent, counters.session_rejects_received,
                    counters.business_rejects_sent, counters.business_rejects_received,
                    counters.unsupported_messages_in),
        {});
  };
  if (config.profile.kind == ProfileKind::session_only) {
    // F-09: established (above), held, and closed in order are three
    // separate results. Evidence first: any of them missing is ERROR.
    const auto planned = config.profile.hold.count();
    add(CheckKind::evidence, "session.hold_completed",
        std::format("the session stayed established for the planned {} s", planned), seen_.hold_completed,
        seen_.hold_completed ? std::format("held {} ms", seen_.held_ms)
                             : std::format("the session ended after {} ms ({})", seen_.held_ms,
                                           to_string(seen_.termination)),
        {seen_.hold_started_id, seen_.hold_completed_id});
    add(CheckKind::evidence, "session.closed_orderly",
        "the session ended with the initiator's Logout, not a lost connection",
        counters.logouts_received > 0,
        std::string{session_ended_by(counters, broker_asked_logout_)}, {seen_.close_id});
    add(CheckKind::invariant, "session.no_application_messages",
        "the initiator sent no application message: session-only executes nothing",
        counters.app_messages_in == 0,
        std::format("application messages received={}", counters.app_messages_in), {});
    nothing_rejected();
    return;
  }
  add(CheckKind::evidence, "serve.order_received", "a NewOrderSingle reached the broker",
      seen_.first.has_value(),
      seen_.first ? "received" : std::format("none; the run ended by {}", to_string(seen_.termination)),
      {seen_.order_id});
  if (!seen_.first) {
    return;
  }
  // SC-1, SC-2: the order is the run's own before anything is said about it.
  add(CheckKind::evidence, "serve.order_origin_confirmed",
      "the run's first order came from the run's own session, without PossDupFlag or PossResend",
      seen_.origin == fixtures::OrderOrigin::confirmed, std::string{fixtures::to_string(seen_.origin)},
      {seen_.origin == fixtures::OrderOrigin::confirmed ? seen_.order_id : seen_.origin_id});
  if (seen_.origin != fixtures::OrderOrigin::confirmed) {
    return;
  }
  add(CheckKind::invariant, "profile.order_compatible",
      std::format("the order satisfies the {} profile", config.profile.name), !seen_.violation,
      seen_.violation ? std::format("{}: {}", seen_.violation->code, seen_.violation->detail)
                      : std::string{"compatible"},
      {seen_.order_id});
  if (seen_.violation && seen_.refusal) {
    const bool er = seen_.refusal->form == fixtures::OrderRefusal::Form::execution_report;
    add(CheckKind::evidence, "serve.refusal_sent",
        std::format("the FIX engine accepted the {} for the logged-on session (submission, not delivery)",
                    er ? "ExecutionReport Rejected" : "BusinessMessageReject"),
        seen_.refusal_hand_off == HandOff::handed_to_session,
        std::format("{}{}{}", er ? refusal_exec_id_ + " " : std::string{}, to_string(seen_.refusal_hand_off),
                    seen_.refusal_error.empty() ? "" : ": " + seen_.refusal_error),
        {seen_.refusal_id});
  }
  if (!seen_.violation) {
    add(CheckKind::evidence, "serve.order_accepted", "the broker ledger accepted the order",
        seen_.order_accepted, seen_.order_accepted ? "accepted" : seen_.accept_error,
        {seen_.accepted_id});
    add(CheckKind::evidence, "serve.acknowledgement_sent",
        "the FIX engine accepted the ExecutionReport New for the logged-on session (submission, not delivery)", seen_.ack_sent,
        std::format("{} {}{}", ack_exec_id_, to_string(seen_.ack_hand_off),
                    seen_.ack_error.empty() ? "" : ": " + seen_.ack_error),
        {seen_.ack_id});
    add(CheckKind::evidence, "serve.execution_recorded",
        "the broker ledger recorded the full execution", seen_.fill_recorded,
        std::format("status={} executed={} leaves={}", model::to_string(ledger.order_status),
                    ledger.executed_qty, ledger.leaves_qty),
        {seen_.recorded_id});
    add(CheckKind::evidence, "serve.execution_sent",
        "the FIX engine accepted the ExecutionReport Filled for the logged-on session (submission, not delivery)", seen_.fill_sent,
        std::format("{} {}{}", fill_exec_id_, to_string(seen_.fill_hand_off),
                    seen_.fill_error.empty() ? "" : ": " + seen_.fill_error),
        {seen_.fill_id});

    const auto plan_price = config.profile.fill_price;
    const auto avg = model::average_price(ledger.executed_cost, ledger.executed_qty);
    const bool consistent = ledger.order_status == model::OrdStatus::Filled
                         && ledger.executed_qty == ledger.original_qty && ledger.leaves_qty == 0
                         && ledger.applied_execution_count == 1 && avg && *avg == plan_price;
    add(CheckKind::invariant, "broker.execution_consistent",
        "the order was executed once, in full, at the profile's price", consistent,
        std::format("executions={} executed={}/{} leaves={} avg_px={}", ledger.applied_execution_count,
                    ledger.executed_qty, ledger.original_qty, ledger.leaves_qty,
                    avg ? avg->to_string() : "-"),
        {seen_.recorded_id});
  }
  add(CheckKind::invariant, "profile.single_order",
      "no second, different order was sent in the same run", seen_.second_orders == 0,
      std::format("second orders={} repeated deliveries={}", seen_.second_orders,
                  seen_.repeated_deliveries),
      {});
  nothing_rejected();
}

json Run::hold_json() const {
  if (options_.config.profile.kind != ProfileKind::session_only) {
    return nullptr;
  }
  return json{{"planned_seconds", options_.config.profile.hold.count()},
              {"held_ms", seen_.held_ms},
              {"completed", seen_.hold_completed},
              {"meaning", "completed: the session stayed established for the whole planned period. "
                          "It says nothing of the external application's business logic"}};
}

json Run::refusal_json() const {
  if (!seen_.refusal) {
    return nullptr;
  }
  const auto &r = *seen_.refusal;
  const bool er = r.form == fixtures::OrderRefusal::Form::execution_report;
  json out{{"form", er ? "execution_report_rejected" : "business_message_reject"},
           {"text", r.text},
           {"hand_off", to_string(seen_.refusal_hand_off)},
           {"detail", seen_.refusal_error},
           {"meaning", "the broker's terminal answer to the refused order, sent before its Logout. "
                       "hand_off has the same meaning as for the mandatory reports: it is not "
                       "evidence that the initiator received or applied the answer"}};
  if (er) {
    out["exec_id"] = r.exec_id;
    out["order_id"] = "NONE";
    out["ord_rej_reason"] = r.ord_rej_reason;
  } else {
    out["ref_seq_num"] = r.ref_seq_num;
    out["business_reject_reason"] = r.business_reject_reason;
  }
  return out;
}

json Run::manifest() const {
  const auto &build = build_info();
  const auto &config = options_.config;
  return json{
      {"tool", "faulthex"},
      {"version", build.faulthex_version},
      {"mode", "serve"},
      {"profile", config.profile.name},
      {"config_file", options_.config_file.filename().string()},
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

json Run::summary(const ServeOutcome &outcome, const fixtures::EngineCounters &counters,
                  const model::BrokerSnapshot &ledger, const std::vector<json> &reports) const {
  json order = nullptr;
  if (seen_.first) {
    order = json{{"seq_num", seen_.first->seq_num},
                 {"poss_dup", seen_.first->poss_dup},
                 {"poss_resend", seen_.first->poss_resend},
                 {"origin", fixtures::to_string(seen_.origin)},
                 {"origin_detail", seen_.origin_detail.empty() ? json(nullptr) : json(seen_.origin_detail)},
                 {"origin_event_id", seen_.origin_id != 0 ? json(seen_.origin_id) : json(nullptr)},
                 {"structure", structure_json(seen_.first->body)}};
    if (seen_.first->order) {
      order["fields"] = to_json(*seen_.first->order, text_, "order");
    } else {
      order["unreadable"] = to_json(seen_.first->order.error(), text_, "order");
    }
    order["order_id"] = seen_.order_accepted ? json(order_id_) : json(nullptr);
    order["violation"] = seen_.violation
                             ? json{{"code", seen_.violation->code}, {"detail", seen_.violation->detail}}
                             : json(nullptr);
  }
  json logon = nullptr;
  if (seen_.logon) {
    logon = json{{"heartbeat_seconds", seen_.logon->heartbeat_seconds},
                 {"reset_seq_num", seen_.logon->reset_seq_num},
                 {"seq_num", seen_.logon->seq_num}};
  }
  json checks = json::array();
  for (const auto &check : outcome.checks) {
    checks.push_back(to_json(check));
  }
  return json{
      {"mode", "serve"},
      {"status", experiment::to_string(outcome.simulator)},
      {"summary", outcome.summary},
      {"profile", options_.config.profile.name},
      {"simulator", {{"status", experiment::to_string(outcome.simulator)}}},
      {"external_business",
       {{"status", to_string(outcome.external_business)},
        {"reason", "serve observes only the simulated broker; the external application's "
                   "handling of the reports is not observed in this mode"}}},
      // initiator_logout: the initiator ended the session with its own
      // Logout. A Logout that only answered the broker's does not count.
      {"termination", {{"reason", to_string(outcome.termination)},
                       {"initiator_logout", outcome.termination == Termination::initiator_logout},
                       {"session_ended_by", session_ended_by(counters, broker_asked_logout_)}}},
      {"lifecycle", lifecycle_},
      {"evidence", {{"completeness", completeness_},
                    {"detail", completeness_detail_},
                    {"meaning", "complete: every event was written and the journal closed. "
                                "incomplete: an event or the journal itself failed. unknown: "
                                "the journal writer did not finish in time, so what reached "
                                "the files is not known. A process that was killed leaves no "
                                "summary at all"}}},
      {"warnings", outcome.warnings},
      {"session",
       {{"listen_address", kListenAddress},
        {"listen_port", options_.config.session.listen_port},
        {"sender_comp_id", options_.config.session.sender_comp_id},
        {"target_comp_id", options_.config.session.target_comp_id},
        {"logon", logon},
        {"sequence", sequence_json(counters)},
        {"counters", to_json(counters)}}},
      {"order", order},
      {"later_orders", seen_.later_orders},
      {"orders_outside_run_session", seen_.outside_orders},
      {"refusal", refusal_json()},
      {"hold", hold_json()},
      {"mandatory_reports",
       options_.config.profile.kind == ProfileKind::session_only ? json::array() :
       json::array({json{{"report", "New"},
                         {"exec_id", ack_exec_id_},
                         {"hand_off", to_string(seen_.ack_hand_off)},
                         {"detail", seen_.ack_error}},
                    json{{"report", "Filled"},
                         {"exec_id", fill_exec_id_},
                         {"hand_off", to_string(seen_.fill_hand_off)},
                         {"detail", seen_.fill_error}}})},
      {"hand_off_meaning",
       "handed_to_session: the FIX engine accepted the report while the session was logged on "
       "before and after the hand-off. submission_unconfirmed: the engine accepted it, but the "
       "session was not logged on throughout, so transmission cannot be established. Neither is "
       "evidence that the initiator received, accepted or applied the report."},
      {"reports", reports},
      {"broker_ledger", to_json(ledger, text_)},
      {"text_encoding", text_.to_json()},
      {"events_recorded", journal_.events_recorded()},
      {"checks", checks}};
}

std::vector<std::string> Run::warnings(Status status) const {
  std::vector<std::string> out;
  if (seen_.termination == Termination::connection_lost && status == Status::pass) {
    out.emplace_back(
        "the session ended without a Logout: the connection was lost after both reports were "
        "handed to the session; that the initiator received them is not established");
  } else if (seen_.termination == Termination::connection_lost) {
    out.emplace_back("the session ended without a Logout: the connection was lost");
  }
  if (seen_.termination == Termination::observation_window_elapsed) {
    out.push_back(std::format(
        "the initiator did not log out within {} s of the Filled report; the broker ended the "
        "session. The time elapsing is not evidence that the reports were processed",
        options_.config.timeouts.logout.count()));
  }
  if (options_.config.profile.kind == ProfileKind::session_only && status == Status::pass) {
    out.emplace_back("session-only shows that a FIX session was established, held and closed; it "
                     "says nothing of the external application's business logic");
  }
  if (text_.any()) {
    out.emplace_back("some text from the wire was not well-formed UTF-8, contained control "
                     "characters or was too long; it is shown escaped or cut in the artifacts "
                     "(summary.json: text_encoding). Identities were compared on the original bytes");
  }
  if (!seen_.outside_orders.empty()) {
    out.push_back(std::format("{} order(s) arrived after the run's session had ended; they are not the run's "
                              "and were not executed",
                              seen_.outside_orders.size()));
  }
  if (seen_.repeated_deliveries > 0) {
    out.push_back(std::format("the accepted order was delivered again {} time(s); it was not "
                              "executed again",
                              seen_.repeated_deliveries));
  }
  return out;
}

std::string summarise(Status status, const std::vector<Check> &checks, Termination termination,
                      std::string_view profile) {
  switch (status) {
  case Status::pass:
    return std::format("serve: the simulator completed {} (ended by {})", profile, to_string(termination));
  case Status::fail: {
    const auto violated = std::ranges::find_if(
        checks, [](const Check &c) { return c.kind == CheckKind::invariant && !c.satisfied; });
    if (violated == checks.end()) {
      return "serve: the scenario or profile was violated";
    }
    return std::format("serve: {} does not hold -- expected that {}; observed {}", violated->id,
                       violated->statement, violated->observed);
  }
  case Status::error: {
    const auto missing = std::ranges::find_if(
        checks, [](const Check &c) { return c.kind == CheckKind::evidence && !c.satisfied; });
    if (missing == checks.end()) {
      return std::format("serve: the run could not be completed ({})", to_string(termination));
    }
    return std::format("serve: no verdict -- could not establish that {}; observed {}",
                       missing->statement, missing->observed);
  }
  }
  return "unknown status";
}

ServeOutcome Run::execute() {
  const auto &config = options_.config;
  const auto initializing = note("serve_initializing", {{"profile", config.profile.name},
                              {"listen_port", config.session.listen_port},
                              {"sender_comp_id", config.session.sender_comp_id},
                              {"target_comp_id", config.session.target_comp_id}});
  lifecycle_.push_back(json{{"state", to_string(State::initializing)}, {"event_id", initializing}});
  const auto config_written = journal_.write_json("config.json", json::parse(normalized_json(config)));

  fixtures::EngineCounters counters;
  model::BrokerSnapshot ledger;
  std::vector<json> reports;
  {
    fixtures::BrokerEngine engine(
        fixtures::serve_acceptor_settings(
            options_.out / "quickfix" / "store", options_.out / "quickfix" / "log",
            fix44_dictionary_path(),
            fixtures::AcceptorSession{.sender_comp_id = config.session.sender_comp_id,
                                      .target_comp_id = config.session.target_comp_id,
                                      .listen_port = config.session.listen_port,
                                      .allow_user_defined_fields = config.session.allow_user_defined_fields,
                                      .check_latency = config.session.check_latency}),
        model::OrderIdentity{.order_id = order_id_, .ack_exec_id = ack_exec_id_},
        admission(config.profile));

    engine.enforce_run_session_policy();
    if (config.profile.kind == ProfileKind::session_only) {
      engine.take_no_application_messages();
    }
    if (!config_written) {
      seen_.termination = Termination::internal_error;
      seen_.internal_error = std::format("config.json could not be written: {}", config_written.error());
    } else {
      session(engine);
    }

    // Stop the acceptor before reading the final state: stop() returns once
    // QuickFIX's threads are done, so no callback can still be in flight
    // when the counters are read or when the engine is destroyed.
    engine.stop();
    counters = engine.counters();
    sequence_ = engine.sequence();
    ledger = engine.snapshot();
    for (const auto &id : {ack_exec_id_, fill_exec_id_}) {
      if (const auto report = engine.issued_report(id)) {
        reports.push_back(to_json(*report, text_));
      }
    }
  }
  enter(State::done);
  seen_.end_id = note("serve_complete", {{"termination", to_string(seen_.termination)},
                                         {"counters", to_json(counters)},
                                         {"broker_ledger", to_json(ledger, text_)}});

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
  outcome.termination = seen_.termination;
  outcome.checks = checks(counters, ledger, finished.has_value(),
                          finished ? std::format("{} events recorded", journal_.events_recorded())
                                   : finished.error());
  outcome.simulator = experiment::classify(outcome.checks);
  outcome.summary = summarise(outcome.simulator, outcome.checks, seen_.termination, config.profile.name);
  if (!seen_.internal_error.empty() && outcome.simulator == Status::error) {
    outcome.summary = std::format("serve: {}", seen_.internal_error);
  }
  outcome.warnings = warnings(outcome.simulator);

  // No relay ran, so nothing was written to the wire streams: removing the
  // two empty files keeps the artifacts from suggesting a wire capture.
  std::error_code ec;
  for (const char *name : {"wire.c2b.fix", "wire.b2c.fix"}) {
    const auto path = options_.out / name;
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) == 0) {
      std::filesystem::remove(path, ec);
    }
  }

  for (const auto &[name, document] :
       {std::pair{"manifest.json", manifest()},
        std::pair{"summary.json", summary(outcome, counters, ledger, reports)}}) {
    if (const auto written = journal_.write_json(name, document); !written) {
      outcome.checks.push_back(Check{
          .id = "result.recorded",
          .kind = CheckKind::evidence,
          .statement = "the run's verdict and manifest were written to its artifacts",
          .satisfied = false,
          .observed = written.error(),
          .evidence = {}});
      outcome.simulator = Status::error;
      outcome.summary = std::format("serve: the result could not be recorded: {}", written.error());
      return outcome;
    }
  }
  return outcome;
}

} // namespace

std::string_view to_string(Termination termination) noexcept {
  switch (termination) {
  case Termination::initiator_logout:           return "initiator_logout";
  case Termination::broker_initiated_logout:    return "broker_initiated_logout";
  case Termination::observation_window_elapsed: return "observation_window_elapsed";
  case Termination::logon_timeout:              return "logon_timeout";
  case Termination::order_timeout:              return "order_timeout";
  case Termination::connection_lost:            return "connection_lost";
  case Termination::profile_violation:          return "profile_violation";
  case Termination::internal_error:             return "internal_error";
  case Termination::interrupted:                return "interrupted";
  case Termination::hold_completed:             return "hold_completed";
  case Termination::logon_rejected:             return "logon_rejected";
  case Termination::unconfirmed_order_origin:   return "unconfirmed_order_origin";
  }
  return "unknown";
}

std::string_view to_string(HandOff hand_off) noexcept {
  switch (hand_off) {
  case HandOff::not_attempted:     return "not_attempted";
  case HandOff::handed_to_session: return "handed_to_session";
  case HandOff::submission_unconfirmed: return "submission_unconfirmed";
  case HandOff::refused:           return "refused";
  }
  return "unknown";
}

std::string_view evidence_completeness(bool journal_finished, bool writer_abandoned) noexcept {
  if (journal_finished) {
    return "complete";
  }
  return writer_abandoned ? "unknown" : "incomplete";
}

HandOff classify_hand_off(bool engine_accepted, bool logged_on_before, bool logged_on_after) noexcept {
  if (!engine_accepted) {
    return HandOff::refused;
  }
  return logged_on_before && logged_on_after ? HandOff::handed_to_session
                                               : HandOff::submission_unconfirmed;
}

std::string_view to_string(ExternalBusiness verdict) noexcept {
  switch (verdict) {
  case ExternalBusiness::not_evaluated: return "not_evaluated";
  }
  return "unknown";
}

ServeOutcome serve(const ServeOptions &options, const ProgressSink &progress) noexcept try {
  if (const auto claimed = claim(options.out); !claimed) {
    ServeOutcome refused;
    refused.refused_output = true;
    refused.simulator = Status::error;
    refused.summary = claimed.error();
    refused.artifacts = options.out;
    return refused;
  }
  Run run(options, progress);
  return run.execute();
} catch (const std::exception &e) {
  ServeOutcome failed;
  failed.summary = std::format("serve: the run could not be set up: {}", e.what());
  failed.artifacts = options.out;
  return failed;
} catch (...) {
  ServeOutcome failed;
  failed.summary = "serve: the run could not be set up";
  failed.artifacts = options.out;
  return failed;
}

} // namespace faulthex::serve
