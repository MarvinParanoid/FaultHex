#pragma once

// Internal to the serve module: what the legacy run (runner.cpp) and the
// scenario run (scenario_run.cpp) share -- the output directory, the text
// rule for values from the wire (F-10), the JSON forms of the domain, and the
// session-level evidence of M1.1 (F-M15, F-M16, F-M17).

#include "experiment/checks.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/model/ledger.hpp"
#include "faulthex/serve/evidence_text.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::serve::detail {

using nlohmann::json;

inline constexpr const char *kListenAddress = "127.0.0.1";

/// F-M46A: what is established when the Logon timeout passes. Not that no
/// Logon came: the FIX engine can drop one without telling the application.
inline constexpr const char *kNoSessionBeforeTimeout =
    "No FIX session was established before the Logon timeout. Check the FIX engine logs for additional diagnostics.";

/// Takes the run's directory for this process alone (see runner.cpp history).
[[nodiscard]] std::expected<void, std::string> claim(const std::filesystem::path &out);
/// A millisecond time stamp naming this run's broker-side ids.
[[nodiscard]] std::string run_tag();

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

[[nodiscard]] json to_json(const model::ExecutionReport &r, TextNotes &text);
[[nodiscard]] json to_json(const model::NewOrder &o, TextNotes &text, const std::string &prefix);
[[nodiscard]] json to_json(const fixtures::OrderReadError &e, TextNotes &text, const std::string &prefix);
[[nodiscard]] json to_json(const model::BrokerSnapshot &s, TextNotes &text);
[[nodiscard]] json structure_json(const fixtures::OrderBody &body);
[[nodiscard]] json to_json(const fixtures::EngineCounters &c);
[[nodiscard]] json to_json(const experiment::Check &check);

/// One Logon decision, and summary.session.sequence (SC-4).
[[nodiscard]] json decision_json(const fixtures::LogonDecision &d, TextNotes &text);
[[nodiscard]] json sequence_json(const fixtures::SequenceObservation &sequence, const fixtures::EngineCounters &c,
                                 std::uint64_t decision_event_id, bool logon_timed_out, TextNotes &text);

// ---------------------------------------------------------------------------
// Session-level evidence (F-M15, F-M16, F-M17)
// ---------------------------------------------------------------------------

/// FIX 4.4 SessionRejectReason (373), from a local table; nothing for an
/// unknown code.
[[nodiscard]] std::optional<std::string_view> session_reject_reason_text(std::uint64_t code) noexcept;
/// FIX 4.4 BusinessRejectReason (380), likewise.
[[nodiscard]] std::optional<std::string_view> business_reject_reason_text(std::uint64_t code) noexcept;
/// "NewOrderSingle" for "D", and so on for the message types serve meets.
[[nodiscard]] std::optional<std::string_view> msg_type_name(std::string_view type) noexcept;

/// One record as written to events.jsonl and summary.json.
[[nodiscard]] json to_json(const fixtures::SessionMessageRecord &r);

/// Turns the engine's session log into journal events, incrementally, and
/// keeps what the summary and the diagnostics need. Each record is written
/// once, in the engine's order.
class SessionEvidence {
public:
  using Note = std::function<std::uint64_t(std::string_view type, const json &context)>;

  /// Writes the records not yet written. `log` is the engine's whole log.
  void take(const fixtures::SessionMessageLog &log, const Note &note);

  /// M1.3: for an inbound reject whose reference names exactly one
  /// transmission of the run, that transmission; null otherwise.
  using Transmission = std::function<json(const fixtures::SessionMessageRecord &)>;
  /// summary.json -> session.session_rejects
  [[nodiscard]] json rejects_json(const fixtures::EngineCounters &counters,
                                  const Transmission &transmission = {}) const;
  /// summary.json -> session.session_messages
  [[nodiscard]] json messages_json() const;
  /// One line per Session Reject the broker's engine sent for an incoming
  /// application message (D, F, G, H): what was refused, where, and why.
  /// Empty when there was none.
  [[nodiscard]] std::vector<std::string> engine_refusals() const;
  /// Journal ids of the events behind engine_refusals().
  [[nodiscard]] std::vector<std::uint64_t> engine_refusal_events() const;
  /// summary.json -> session.business_message_rejects (F-M43)
  [[nodiscard]] json business_rejects_json(const fixtures::EngineCounters &counters,
                                           const Transmission &transmission = {}) const;
  /// The warning about BusinessMessageRejects the initiator sent, if it sent
  /// any: how many, what the first refers to, and that the broker's result
  /// does not cover the client's acceptance. Empty when there was none.
  [[nodiscard]] std::optional<std::string> client_business_rejects(const fixtures::EngineCounters &counters) const;

private:
  struct Kept {
    fixtures::SessionMessageRecord record;
    std::uint64_t event_id{};
  };
  std::size_t taken_{};
  std::size_t dropped_{};
  std::size_t written_{};
  std::vector<Kept> rejects_;   ///< Session Reject and BMR, both directions
};

/// A human sentence for one Session Reject record, built from numbers and the
/// local tables only.
[[nodiscard]] std::string describe_session_reject(const fixtures::SessionMessageRecord &r);

} // namespace faulthex::serve::detail
