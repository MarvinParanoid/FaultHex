#include "run_support.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <map>
#include <system_error>

#include "faulthex/fixtures/sequence_policy.hpp"

namespace faulthex::serve::detail {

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
          "{} already exists and is not empty; refusing to overwrite a previous run. Give --out a new directory", out.string()));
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
  // Scenario profile only; absent from legacy reports, so their JSON is unchanged.
  if (r.avg_px6) {
    out["avg_px"] = r.avg_px6->to_string();
  }
  if (r.price) {
    out["price"] = r.price->to_string();
  }
  if (r.ord_rej_reason) {
    out["ord_rej_reason"] = *r.ord_rej_reason;
  }
  if (!r.text.empty()) {
    out["text"] = r.text;
  }
  // M1.2: only on a report that answers a client's request.
  if (r.orig_cl_ord_id) {
    out["orig_cl_ord_id"] = text.put("reports.orig_cl_ord_id", *r.orig_cl_ord_id);
  }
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

json to_json(const experiment::Check &check) {
  return json{{"id", check.id},
              {"kind", experiment::to_string(check.kind)},
              {"statement", check.statement},
              {"satisfied", check.satisfied},
              {"observed", check.observed},
              {"evidence", check.evidence}};
}

// ---------------------------------------------------------------------------
// The sequence policy's record (SC-4), shared by both runs
// ---------------------------------------------------------------------------

json decision_json(const fixtures::LogonDecision &d, TextNotes &text_) {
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

json sequence_json(const fixtures::SequenceObservation &sequence_, const fixtures::EngineCounters &c,
                   std::uint64_t decision_event_id, bool logon_timed_out, TextNotes &text_) {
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
    out["detail"] = logon_timed_out ? kNoSessionBeforeTimeout
                                    : "The run ended before a Logon was decided on.";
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
  out["decision_event_id"] = decision_event_id != 0 ? json(decision_event_id) : json(nullptr);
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
      "refused or dropped it before the broker saw it, or when none arrived); decision and reason are derived "
      "by the policy, or taken from the FIX engine's Logout; observed counts the session's "
      "retransmission traffic over the whole run";
  return out;
}

// ---------------------------------------------------------------------------
// Session-level evidence
// ---------------------------------------------------------------------------

std::optional<std::string_view> session_reject_reason_text(std::uint64_t code) noexcept {
  // FIX 4.4, SessionRejectReason (373).
  switch (code) {
  case 0:  return "Invalid tag number";
  case 1:  return "Required tag missing";
  case 2:  return "Tag not defined for this message type";
  case 3:  return "Undefined Tag";
  case 4:  return "Tag specified without a value";
  case 5:  return "Value is incorrect (out of range) for this tag";
  case 6:  return "Incorrect data format for value";
  case 7:  return "Decryption problem";
  case 8:  return "Signature problem";
  case 9:  return "CompID problem";
  case 10: return "SendingTime accuracy problem";
  case 11: return "Invalid MsgType";
  case 12: return "XML Validation error";
  case 13: return "Tag appears more than once";
  case 14: return "Tag specified out of required order";
  case 15: return "Repeating group fields out of order";
  case 16: return "Incorrect NumInGroup count for repeating group";
  case 17: return "Non data value includes field delimiter";
  case 99: return "Other";
  default: return std::nullopt;
  }
}

std::optional<std::string_view> business_reject_reason_text(std::uint64_t code) noexcept {
  // FIX 4.4, BusinessRejectReason (380).
  switch (code) {
  case 0:  return "Other";
  case 1:  return "Unknown ID";
  case 2:  return "Unknown Security";
  case 3:  return "Unsupported Message Type";
  case 4:  return "Application not available";
  case 5:  return "Conditionally required field missing";
  case 6:  return "Not authorized";
  case 7:  return "DeliverTo firm not available at this time";
  case 18: return "Invalid price increment";
  default: return std::nullopt;
  }
}

std::optional<std::string_view> msg_type_name(std::string_view type) noexcept {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 16> kNames{{
      {"0", "Heartbeat"},          {"1", "TestRequest"},     {"2", "ResendRequest"},
      {"3", "Reject"},             {"4", "SequenceReset"},   {"5", "Logout"},
      {"8", "ExecutionReport"},    {"9", "OrderCancelReject"}, {"A", "Logon"},
      {"D", "NewOrderSingle"},     {"F", "OrderCancelRequest"}, {"G", "OrderCancelReplaceRequest"},
      {"H", "OrderStatusRequest"}, {"j", "BusinessMessageReject"}, {"V", "MarketDataRequest"},
      {"x", "SecurityListRequest"},
  }};
  const auto found = std::ranges::find_if(kNames, [&](const auto &e) { return e.first == type; });
  return found == kNames.end() ? std::nullopt : std::optional<std::string_view>{found->second};
}

namespace {

std::string_view to_string(fixtures::SessionMessageRecord::Reference reference) noexcept {
  using Reference = fixtures::SessionMessageRecord::Reference;
  switch (reference) {
  case Reference::not_applicable: return "not_applicable";
  case Reference::confirmed:      return "confirmed";
  case Reference::unknown:        return "unknown";
  case Reference::conflicting:    return "conflicting";
  }
  return "unknown";
}

} // namespace

json to_json(const fixtures::SessionMessageRecord &r) {
  const bool outbound = r.direction == fixtures::SessionMessageRecord::Direction::outbound;
  json out{{"ordinal", r.ordinal},
           {"direction", outbound ? "outbound" : "inbound"},
           {"msg_type", r.msg_type},
           {"t_ms", r.t_ms}};
  if (const auto name = msg_type_name(r.msg_type)) {
    out["msg_type_name"] = *name;
  }
  if (outbound) {
    out["observed_as"] = "handed_to_session";
  }
  if (r.msg_seq_num) {
    out["msg_seq_num"] = *r.msg_seq_num;
  }
  const bool reject = r.msg_type == "3";
  const bool bmr = r.msg_type == "j";
  if (reject || bmr) {
    if (r.ref_seq_num) {
      out["ref_seq_num"] = *r.ref_seq_num;
    }
    if (r.ref_msg_type) {
      out["ref_msg_type"] = *r.ref_msg_type;
      if (const auto name = msg_type_name(*r.ref_msg_type)) {
        out["ref_msg_type_name"] = *name;
      }
    }
    if (reject && r.ref_tag_id) {
      out["ref_tag_id"] = *r.ref_tag_id;
    }
    if (r.reason) {
      out[reject ? "session_reject_reason" : "business_reject_reason"] = *r.reason;
      const auto text = reject ? session_reject_reason_text(*r.reason) : business_reject_reason_text(*r.reason);
      out["reason_description"] = text ? json(*text) : json("unknown code");
    }
    if (bmr) {
      out["business_reject_ref_id_present"] = r.ref_id_present;
    }
    if (bmr && r.direction == fixtures::SessionMessageRecord::Direction::inbound
        && r.reference != fixtures::SessionMessageRecord::Reference::not_applicable) {
      out["reference"] = to_string(r.reference);
      out["reference_detail"] = r.reference_detail;
      if (r.reference == fixtures::SessionMessageRecord::Reference::confirmed) {
        json referenced{{"msg_type", *r.ref_msg_type}, {"msg_seq_num", *r.ref_seq_num}};
        if (r.referenced_exec_id) {
          referenced["exec_id"] = *r.referenced_exec_id;
        }
        if (r.referenced_order_id) {
          referenced["order_id"] = *r.referenced_order_id;
        }
        out["referenced"] = referenced;
      }
    }
    out["correlation"] = r.ref_seq_num && r.ref_msg_type ? "ref_seq_num" : "none";
  }
  out["text_present"] = r.text_present;
  if (r.heart_bt_int) {
    out["heart_bt_int"] = *r.heart_bt_int;
  }
  if (r.reset_seq_num_flag) {
    out["reset_seq_num_flag"] = *r.reset_seq_num_flag;
  }
  if (r.msg_type == "0" || r.msg_type == "1") {
    out["test_req_id_present"] = r.test_req_id_present;
  }
  if (r.answers_test_request) {
    out["answers_test_request"] = *r.answers_test_request;
  }
  if (r.begin_seq_no) {
    out["begin_seq_no"] = *r.begin_seq_no;
  }
  if (r.end_seq_no) {
    out["end_seq_no"] = *r.end_seq_no;
  }
  if (r.new_seq_no) {
    out["new_seq_no"] = *r.new_seq_no;
  }
  if (r.gap_fill) {
    out["gap_fill"] = *r.gap_fill;
  }
  if (!r.unreadable_fields.empty()) {
    out["unreadable_fields"] = r.unreadable_fields;
  }
  return out;
}

void SessionEvidence::take(const fixtures::SessionMessageLog &log, const Note &note) {
  dropped_ = log.dropped;
  for (; taken_ < log.records.size(); ++taken_) {
    const auto &record = log.records[taken_];
    const bool reject = record.msg_type == "3" || record.msg_type == "j";
    const auto id = note(record.msg_type == "3" ? "session_reject"
                         : record.msg_type == "j" ? "business_message_reject"
                                                  : "session_message",
                         to_json(record));
    ++written_;
    if (reject) {
      rejects_.push_back(Kept{.record = record, .event_id = id});
    }
  }
}

json SessionEvidence::rejects_json(const fixtures::EngineCounters &counters, const Transmission &transmission) const {
  using Direction = fixtures::SessionMessageRecord::Direction;
  json events = json::array();
  std::size_t recorded_out = 0;
  std::size_t recorded_in = 0;
  for (const auto &kept : rejects_) {
    if (kept.record.msg_type != "3") {
      continue;
    }
    (kept.record.direction == Direction::outbound ? recorded_out : recorded_in) += 1;
    auto entry = to_json(kept.record);
    entry["event_id"] = kept.event_id;
    // A Session Reject has no confirmed reference of its own: a transmission
    // only when RefSeqNum and RefMsgType both name it (the hook checks).
    if (transmission && kept.record.direction == Direction::inbound && kept.record.ref_seq_num
        && kept.record.ref_msg_type) {
      if (auto found = transmission(kept.record); !found.is_null()) {
        entry["transmission"] = std::move(found);
      }
    }
    events.push_back(std::move(entry));
  }
  return json{{"outbound", counters.session_rejects_sent},
              {"inbound", counters.session_rejects_received},
              {"recorded_outbound", recorded_out},
              {"recorded_inbound", recorded_in},
              {"records_dropped", dropped_},
              {"events", events},
              {"meaning", "Session-level Reject (35=3) only; BusinessMessageReject and ExecutionReport "
                          "Rejected are reported elsewhere. outbound: QuickFIX refused a message the "
                          "initiator sent, before the application saw it, and handed a Reject to the "
                          "session -- not proof of delivery. Fields are present only when the Reject "
                          "carried them; Text (58) is never copied"}};
}

json SessionEvidence::messages_json() const {
  return json{{"recorded", written_},
              {"dropped", dropped_},
              {"capacity", fixtures::SessionMessageLog::kCapacity},
              {"meaning", "session-level messages (Logon, Logout, Heartbeat, TestRequest, ResendRequest, "
                          "SequenceReset, Reject) and BusinessMessageReject in both directions, one "
                          "event each in events.jsonl; counters stay exact when records are dropped"}};
}

json SessionEvidence::business_rejects_json(const fixtures::EngineCounters &counters,
                                            const Transmission &transmission) const {
  using Direction = fixtures::SessionMessageRecord::Direction;
  using Reference = fixtures::SessionMessageRecord::Reference;
  json events = json::array();
  std::size_t recorded_out = 0;
  std::size_t recorded_in = 0;
  std::map<std::string, std::size_t> references{{"confirmed", 0}, {"unknown", 0}, {"conflicting", 0}};
  for (const auto &kept : rejects_) {
    if (kept.record.msg_type != "j") {
      continue;
    }
    const bool inbound = kept.record.direction == Direction::inbound;
    (inbound ? recorded_in : recorded_out) += 1;
    if (inbound && kept.record.reference != Reference::not_applicable) {
      references[std::string{to_string(kept.record.reference)}] += 1;
    }
    auto entry = to_json(kept.record);
    entry["event_id"] = kept.event_id != 0 ? json(kept.event_id) : json(nullptr);
    if (transmission && inbound && kept.record.reference == Reference::confirmed) {
      if (auto found = transmission(kept.record); !found.is_null()) {
        entry["transmission"] = std::move(found);
      }
    }
    events.push_back(std::move(entry));
  }
  return json{{"inbound", counters.business_rejects_received},
              {"outbound", counters.business_rejects_sent},
              {"recorded_inbound", recorded_in},
              {"recorded_outbound", recorded_out},
              {"records_dropped", dropped_},
              {"inbound_references", references},
              {"events", events},
              {"meaning", "BusinessMessageReject (35=j) only. inbound: the initiator refused a message at the "
                          "business level; reference says whether its RefSeqNum (45) and RefMsgType (372) name "
                          "exactly one application message this broker handed to the same session (confirmed), "
                          "name one that does not agree (conflicting), or cannot be matched (unknown). A "
                          "BusinessMessageReject is the initiator's statement, not proof that the referenced "
                          "message was wrong, and it does not change the broker's result. outbound: refusals this "
                          "broker sent. Text (58) and BusinessRejectRefID (379) are never copied"}};
}

std::optional<std::string> SessionEvidence::client_business_rejects(const fixtures::EngineCounters &counters) const {
  using Direction = fixtures::SessionMessageRecord::Direction;
  using Reference = fixtures::SessionMessageRecord::Reference;
  if (counters.business_rejects_received == 0) {
    return std::nullopt;
  }
  std::string line = std::format("the initiator sent {} BusinessMessageReject(s) (35=j)",
                                 counters.business_rejects_received);
  const auto first = std::ranges::find_if(rejects_, [](const Kept &k) {
    return k.record.msg_type == "j" && k.record.direction == Direction::inbound;
  });
  if (first == rejects_.end()) {
    line += "; none of them was kept in the session record (summary.json: session.session_messages)";
  } else {
    const auto &r = first->record;
    std::string reason;
    if (r.reason) {
      const auto text = business_reject_reason_text(*r.reason);
      reason = std::format(", reason {} ({})", *r.reason, text ? *text : std::string_view{"unknown code"});
    }
    switch (r.reference) {
    case Reference::confirmed: {
      const auto name = msg_type_name(*r.ref_msg_type);
      line += std::format("; the first refers to the {} this broker sent with MsgSeqNum {}{}{}",
                          name ? std::string{*name} : std::format("MsgType {} message", *r.ref_msg_type),
                          *r.ref_seq_num,
                          r.referenced_exec_id ? std::format(" (ExecID {})", *r.referenced_exec_id) : std::string{},
                          reason);
      break;
    }
    case Reference::conflicting:
      line += std::format("; the first names MsgSeqNum {}, which does not agree with what this broker sent there "
                          "({}){}",
                          r.ref_seq_num ? std::to_string(*r.ref_seq_num) : std::string{"?"}, r.reference_detail,
                          reason);
      break;
    case Reference::unknown:
    case Reference::not_applicable:
      line += std::format("; the message the first refers to could not be determined ({}){}", r.reference_detail,
                          reason);
      break;
    }
  }
  line += ". The broker's result covers what the broker did; that the initiator's application accepted its "
          "reports is not established (summary.json: session.business_message_rejects)";
  return line;
}

std::string describe_session_reject(const fixtures::SessionMessageRecord &r) {
  std::string what = "message";
  if (r.ref_msg_type) {
    const auto name = msg_type_name(*r.ref_msg_type);
    what = name ? std::format("{} ({})", *name, *r.ref_msg_type) : std::format("MsgType {}", *r.ref_msg_type);
  }
  std::string line = std::format("incoming FIX {} rejected by the session engine", what);
  if (r.ref_seq_num) {
    line += std::format(", MsgSeqNum {}", *r.ref_seq_num);
  }
  if (r.ref_tag_id) {
    line += std::format(", tag {}", *r.ref_tag_id);
  }
  if (r.reason) {
    const auto text = session_reject_reason_text(*r.reason);
    line += std::format(", reason {} ({})", *r.reason, text ? *text : std::string_view{"unknown code"});
  }
  return line;
}

namespace {

bool engine_refused_application(const fixtures::SessionMessageRecord &r) {
  constexpr std::array<std::string_view, 4> kOrderTypes{"D", "F", "G", "H"};
  return r.msg_type == "3" && r.direction == fixtures::SessionMessageRecord::Direction::outbound
      && r.ref_msg_type && std::ranges::find(kOrderTypes, *r.ref_msg_type) != kOrderTypes.end();
}

} // namespace

std::vector<std::string> SessionEvidence::engine_refusals() const {
  std::vector<std::string> out;
  for (const auto &kept : rejects_) {
    if (engine_refused_application(kept.record)) {
      out.push_back(describe_session_reject(kept.record));
    }
  }
  return out;
}

std::vector<std::uint64_t> SessionEvidence::engine_refusal_events() const {
  std::vector<std::uint64_t> out;
  for (const auto &kept : rejects_) {
    if (engine_refused_application(kept.record)) {
      out.push_back(kept.event_id);
    }
  }
  return out;
}

} // namespace faulthex::serve::detail
