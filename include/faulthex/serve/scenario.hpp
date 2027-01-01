#pragma once

// A declarative broker scenario: the `scenario` profile of `faulthex serve`
// (M1.1). The scenario is a separate JSON file, schema "faulthex.scenario/1":
// one linear script per order the broker expects, each a list of broker
// actions -- acknowledge, execute, reject, cancel, expire, hold -- with
// delays. The broker computes every FIX field itself (identities, CumQty,
// LeavesQty, AvgPx, statuses); a scenario never writes FIX fields.
//
// This header is the scenario as data, its loading and static validation,
// and the decision whether a received order can be bound to a script. The
// execution is the runner's (scenario_run.cpp); the bookkeeping is
// BrokerLedger's.
//
// Rules of the form are FaultHex's own where they go beyond FIX: "ack before
// trade", for instance, is how schema/1 models an order, not a FIX rule.

#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace faulthex::serve {

inline constexpr std::string_view kScenarioProfile = "scenario";
inline constexpr std::string_view kScenarioSchema = "faulthex.scenario/1";

/// Bounds of schema/1, stated once so documentation, validation and tests agree.
inline constexpr std::size_t kMaxScenarioBytes = 256 * 1024;
inline constexpr std::size_t kMaxScripts = 64;
inline constexpr std::size_t kMaxSteps = 32;
inline constexpr std::int64_t kMaxAfterMs = 600'000;
inline constexpr std::int64_t kMaxScenarioQty = 1'000'000'000'000LL; ///< 10^12
inline constexpr std::size_t kMaxNameLength = 64;
inline constexpr std::size_t kMaxIdLength = 32;
inline constexpr std::size_t kMaxSymbolLength = 64;
inline constexpr std::size_t kMaxTextLength = 128;
inline constexpr std::size_t kMaxLabelLength = 64;
inline constexpr std::size_t kMaxDescriptionLength = 1024;
inline constexpr std::int64_t kDefaultAfterLastStepMs = 1000;

enum class Action : std::uint8_t {
  ack,
  trade,
  reject,
  cancel,
  expire,
  hold,
  // M1.2: the interactive lifecycle. `expect` waits for the client's request;
  // the others answer it.
  expect,
  pending_cancel,
  pending_replace,
  accept_cancel,
  accept_replace,
  reject_cancel,
  reject_replace,
  // M1.3: Application Replay. Sends the report of an earlier step of the same
  // script again, as a new application message with the same business
  // identity. Never a business transition.
  repeat_report,
};
[[nodiscard]] std::string_view to_string(Action action) noexcept;
/// Steps that answer the request an `expect` took.
[[nodiscard]] bool answers_request(Action action) noexcept;
/// Steps whose own report a `repeat_report` may send again (M1.3): every
/// step that sends an ExecutionReport or an OrderCancelReject.
[[nodiscard]] bool sends_report(Action action) noexcept;

/// Bounds of `expect.within_ms` (M1.2).
inline constexpr std::int64_t kMinWithinMs = 1;
inline constexpr std::int64_t kMaxWithinMs = 600'000;

/// TimeInForce as schema/1 supports it. An order without tag 59 is Day.
enum class Tif : std::uint8_t { day, gtc, ioc, fok };
[[nodiscard]] std::string_view to_string(Tif tif) noexcept;
/// The supported TIF of an order, or nothing if its 59 is outside the subset.
[[nodiscard]] std::optional<Tif> tif_of(const model::NewOrder &order) noexcept;

struct Step {
  Action action{Action::ack};
  /// trade: a quantity, or the rest of the order.
  bool rest{};
  model::Quantity qty{};
  /// trade: a price, or the order's limit price.
  bool at_limit{};
  model::Price px;
  /// reject: OrdRejReason (103) and the name it was given by.
  int ord_rej_reason{99};
  std::string reason{"other"};
  /// reject, cancel, reject_cancel, reject_replace: Text (58), from the
  /// scenario; never from the wire.
  std::string text;
  /// expect (M1.2): the request awaited, the window, and what the request
  /// must say. A pinned qty or limit_px is checked, never substituted: the
  /// new terms of a replace always come from the client's message.
  model::RequestKind request{model::RequestKind::cancel};
  std::int64_t within_ms{};
  std::optional<model::Quantity> expect_qty;
  std::optional<model::Price> expect_limit_px;
  /// reject_cancel, reject_replace (M1.2): CxlRejReason (102), by name;
  /// absent means broker_option (2), or too_late (0) once the order is done.
  std::optional<int> cxl_rej_reason;
  std::string cxl_reason;
  /// repeat_report (M1.3): the label of the earlier step whose report is
  /// sent again, its index (resolved by validation), and PossResend(97)=Y.
  std::string repeat_of;
  std::size_t repeat_source{};
  bool poss_resend{};
  std::int64_t after_ms{};
  std::string label;
  friend bool operator==(const Step &, const Step &) = default;
};

/// Which orders a script takes. An absent criterion takes any value.
struct Match {
  std::optional<model::Side> side;
  std::optional<model::OrdType> ord_type;
  std::optional<std::string> symbol;
  std::optional<model::Quantity> qty;
  std::optional<model::Price> limit_px;
  std::optional<Tif> tif;
  friend bool operator==(const Match &, const Match &) = default;
};

struct OrderScript {
  std::string id;
  Match match;
  std::vector<Step> steps;
  friend bool operator==(const OrderScript &, const OrderScript &) = default;
};

enum class UnmatchedPolicy : std::uint8_t { reject, end_run };
enum class UnexpectedPolicy : std::uint8_t { reject, end_run };
enum class EndLogout : std::uint8_t { broker, await_initiator };

struct Scenario {
  std::string name;
  std::string description;
  std::vector<OrderScript> orders;
  UnmatchedPolicy unmatched_orders{UnmatchedPolicy::reject};
  UnexpectedPolicy on_unexpected{UnexpectedPolicy::reject};
  std::int64_t after_last_step_ms{kDefaultAfterLastStepMs};
  EndLogout logout{EndLogout::broker};
  /// SHA-256 of the file's bytes, lowercase hex. Empty when parsed from text.
  std::string sha256;
  friend bool operator==(const Scenario &, const Scenario &) = default;
};

struct Diagnostic {
  enum class Severity : std::uint8_t { error, warning, note };
  Severity severity{Severity::error};
  /// JSON path, "$" for the document, "$.orders[0].steps[1].trade.qty".
  std::string path;
  std::string message;
  /// The offending value, escaped and cut; empty when it is not shown (an
  /// unknown key's value is never shown: it could be anything).
  std::string value;
  std::string hint;
  friend bool operator==(const Diagnostic &, const Diagnostic &) = default;
};
[[nodiscard]] std::string_view to_string(Diagnostic::Severity severity) noexcept;

/// What validation may know about the session configuration.
struct ScenarioLimits {
  /// timeouts_seconds.scenario, if a configuration was given.
  std::optional<std::int64_t> scenario_timeout_seconds;
};

struct LoadResult {
  std::optional<Scenario> scenario; ///< set only when there is no error
  std::vector<Diagnostic> diagnostics;
  [[nodiscard]] bool ok() const noexcept { return scenario.has_value(); }
  [[nodiscard]] std::size_t errors() const noexcept;
  [[nodiscard]] std::size_t warnings() const noexcept;
};

/// Parses and validates a scenario from text. Never throws.
[[nodiscard]] LoadResult parse_scenario(std::string_view text, const ScenarioLimits &limits = {});
/// Reads a file (at most kMaxScenarioBytes) and parses it; records its SHA-256.
/// A file that cannot be read gives one diagnostic at "$" and io_error set.
struct FileLoad {
  LoadResult result;
  bool io_error{};
};
[[nodiscard]] FileLoad load_scenario(const std::filesystem::path &path, const ScenarioLimits &limits = {});

/// "file: $.path: error: message (value: v)" and, if any, "    hint: ..." on
/// a second line.
[[nodiscard]] std::string format_diagnostic(std::string_view file, const Diagnostic &diagnostic);

/// The scenario as understood, in the file's shape, defaults made explicit.
[[nodiscard]] std::string normalized_json(const Scenario &scenario);

/// SHA-256 of bytes, lowercase hex.
[[nodiscard]] std::string sha256_hex(std::string_view bytes);

// ---------------------------------------------------------------------------
// Binding an order to a script
// ---------------------------------------------------------------------------

/// One match criterion the order does not meet. `observed` carries the
/// order's value only for the fields the model represents (F-10).
struct FieldMismatch {
  int tag{};
  std::string name;
  std::string expected;
  std::string observed;
  friend bool operator==(const FieldMismatch &, const FieldMismatch &) = default;
};

struct Applicability {
  enum class Kind : std::uint8_t {
    applicable,     ///< matches and can be executed as written
    field_mismatch, ///< a match criterion is not met
    not_applicable, ///< matches, but the script cannot be executed on this order
  };
  Kind kind{Kind::applicable};
  std::vector<FieldMismatch> mismatches;
  /// not_applicable: a stable code and a sentence.
  std::string code;
  std::string detail;
};
[[nodiscard]] std::string_view to_string(Applicability::Kind kind) noexcept;

/// Whether `script` takes `order` and can be executed on it as written:
/// match criteria first, then the runtime rules (quantities against the
/// order, prices against its limit, TimeInForce, arithmetic ranges).
[[nodiscard]] Applicability evaluate(const OrderScript &script, const model::NewOrder &order);

/// The quantity a trade step executes on an order with `leaves` remaining.
[[nodiscard]] model::Quantity step_qty(const Step &step, model::Quantity leaves) noexcept;
/// The price a trade step executes at on `order`; nothing if it has no
/// limit and the step asks for one.
[[nodiscard]] std::optional<model::Price> step_px(const Step &step, const model::NewOrder &order) noexcept;
/// The same against a limit in force (M1.2: after a replace, the new one).
[[nodiscard]] std::optional<model::Price> step_px(const Step &step, std::optional<model::Price> limit) noexcept;

/// An order's terms and progress as a script is walked over it (M1.2).
struct WalkState {
  model::Side side{model::Side::Buy};
  model::OrdType ord_type{model::OrdType::Limit};
  std::optional<model::Price> limit;
  model::Quantity order_qty{};
  model::Quantity cum{};
  model::Notional cost{};
};
/// Whether steps [from, end) of `script` can be executed from `state`, with
/// the same rules as evaluate(), except those for IOC and FOK orders: an
/// expect is evaluate()'s to refuse, hold and the FOK trades are looked at
/// only from step 0. After a replace whose new terms the expect did not pin,
/// the walk stops there; the runner walks the rest again once the client's
/// terms are accepted.
[[nodiscard]] Applicability walk_steps(const OrderScript &script, std::size_t from, WalkState state, Tif tif);

} // namespace faulthex::serve
