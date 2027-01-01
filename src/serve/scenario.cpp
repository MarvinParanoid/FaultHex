#include "faulthex/serve/scenario.hpp"

#include "faulthex/serve/evidence_text.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace faulthex::serve {
namespace {

using nlohmann::json;
using Severity = Diagnostic::Severity;

/// What diagnostics may quote of a value: escaped and short.
constexpr std::size_t kMaxShownValue = 64;

std::string shown(const json &value) {
  std::string text = value.is_string() ? value.get<std::string>()
                                       : value.dump(-1, ' ', false, json::error_handler_t::replace);
  return evidence_text(text, kMaxShownValue).text;
}

std::string key_path(std::string_view parent, std::string_view key) { return std::format("{}.{}", parent, key); }
std::string index_path(std::string_view parent, std::size_t index) { return std::format("{}[{}]", parent, index); }

/// Words a user is likely to write for a known key, and what they meant.
const std::map<std::string, std::string, std::less<>> &aliases() {
  static const std::map<std::string, std::string, std::less<>> table{
      {"price", "px"},          {"limit_price", "limit_px"}, {"quantity", "qty"},
      {"order_qty", "qty"},     {"delay_ms", "after_ms"},    {"delay", "after_ms"},
      {"after", "after_ms"},    {"wait_ms", "after_ms"},     {"fill", "trade"},
      {"execute", "trade"},     {"partial", "trade"},        {"execution", "trade"},
      {"new", "ack"},           {"acknowledge", "ack"},      {"accept", "ack"},
      {"cancel_order", "cancel"}, {"time_in_force", "tif"},  {"ordtype", "ord_type"},
      {"type", "ord_type"},     {"script", "orders"},        {"scripts", "orders"},
      {"timeout", "end"},       {"reason_code", "reason"},   {"replace", "expect"},
      {"wait_for", "expect"},   {"timeout_ms", "within_ms"}, {"window_ms", "within_ms"},
      {"price_px", "limit_px"}, {"type_of_request", "request"},
  };
  return table;
}

/// Keys and actions of later milestones: named, so the message can say they
/// are not supported rather than unknown. No version is promised.
bool future_feature(std::string_view key) {
  constexpr std::array names{std::string_view{"duplicate_trade"},
                             std::string_view{"disconnect"},      std::string_view{"suppress_report"},
                             std::string_view{"delay_report_ms"}, std::string_view{"deviation"},
                             std::string_view{"on_cancel"},       std::string_view{"on_replace"},
                             std::string_view{"on_status"},       std::string_view{"restate"},
                             std::string_view{"required"}};
  return std::ranges::find(names, key) != names.end();
}

std::size_t edit_distance(std::string_view a, std::string_view b) {
  std::vector<std::size_t> row(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) {
    row[j] = j;
  }
  for (std::size_t i = 1; i <= a.size(); ++i) {
    std::size_t diagonal = row[0];
    row[0] = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t above = row[j];
      row[j] = std::min({row[j] + 1, row[j - 1] + 1, diagonal + (a[i - 1] == b[j - 1] ? 0U : 1U)});
      diagonal = above;
    }
  }
  return row[b.size()];
}

/// Collects diagnostics while walking the document.
class Checker {
public:
  void error(std::string path, std::string message, std::string value = {}, std::string hint = {}) {
    add(Severity::error, std::move(path), std::move(message), std::move(value), std::move(hint));
  }
  void warning(std::string path, std::string message, std::string hint = {}) {
    add(Severity::warning, std::move(path), std::move(message), {}, std::move(hint));
  }
  void note(std::string path, std::string message) { add(Severity::note, std::move(path), std::move(message), {}, {}); }
  [[nodiscard]] std::size_t errors() const {
    return static_cast<std::size_t>(std::ranges::count_if(out_, [](const Diagnostic &d) { return d.severity == Severity::error; }));
  }
  std::vector<Diagnostic> take() { return std::move(out_); }

  /// An object whose keys are all known; missing required keys and unknown
  /// keys are reported. False if `value` is not an object at all.
  bool object(const json &value, const std::string &path, std::initializer_list<std::string_view> required,
              std::initializer_list<std::string_view> optional) {
    if (!value.is_object()) {
      error(path, "must be an object", shown(value));
      return false;
    }
    for (const auto key : required) {
      if (!value.contains(key)) {
        error(key_path(path, key), "is required");
      }
    }
    std::vector<std::string_view> known{required};
    known.insert(known.end(), optional.begin(), optional.end());
    for (const auto &[key, item] : value.items()) {
      if (std::ranges::find(known, std::string_view{key}) != known.end()) {
        continue;
      }
      unknown_key(path, key, required, optional);
    }
    return true;
  }

  void unknown_key(const std::string &path, const std::string &key, std::initializer_list<std::string_view> required,
                   std::initializer_list<std::string_view> optional) {
    // The key itself is escaped; its value is never shown.
    const auto name = evidence_text(key, kMaxShownValue).text;
    if (future_feature(key)) {
      error(key_path(path, name), std::format("'{}' is not supported by this version of FaultHex", name), {},
            "see docs/scenarios.md for what this version supports");
      return;
    }
    std::vector<std::string_view> all{required};
    all.insert(all.end(), optional.begin(), optional.end());
    std::string hint;
    if (const auto alias = aliases().find(key); alias != aliases().end()
        && std::ranges::find(all, std::string_view{alias->second}) != all.end()) {
      hint = std::format("did you mean '{}'?", alias->second);
    } else {
      std::string best;
      std::size_t best_distance = 3;
      for (const auto candidate : all) {
        const auto d = edit_distance(key, candidate);
        if (d < best_distance) {
          best_distance = d;
          best = std::string{candidate};
        }
      }
      if (!best.empty()) {
        hint = std::format("did you mean '{}'?", best);
      } else {
        std::string list;
        for (const auto candidate : all) {
          list += std::format("{}'{}'", list.empty() ? "" : ", ", candidate);
        }
        hint = std::format("known here: {}", list);
      }
    }
    error(key_path(path, name), std::format("'{}' is not a known parameter", name), {}, hint);
  }

private:
  void add(Severity severity, std::string path, std::string message, std::string value, std::string hint) {
    out_.push_back(Diagnostic{.severity = severity,
                              .path = std::move(path),
                              .message = std::move(message),
                              .value = std::move(value),
                              .hint = std::move(hint)});
  }
  std::vector<Diagnostic> out_;
};

/// A string of 1..max characters, each in `allowed` (or any printable ASCII
/// when `allowed` is empty).
std::optional<std::string> bounded_string(Checker &c, const json &value, const std::string &path, std::size_t max,
                                          std::string_view what, bool identifier) {
  if (!value.is_string()) {
    c.error(path, "must be a string", shown(value));
    return std::nullopt;
  }
  const auto text = value.get<std::string>();
  if (text.empty() || text.size() > max) {
    c.error(path, std::format("must be 1 to {} characters", max), shown(value));
    return std::nullopt;
  }
  for (const char ch : text) {
    const auto u = static_cast<unsigned char>(ch);
    const bool ok = identifier ? ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')
                                  || u == '_' || u == '-' || u == '.')
                               : (u >= 0x20 && u < 0x7F);
    if (!ok) {
      c.error(path,
              identifier ? std::format("{} may contain only letters, digits, '_', '-' and '.'", what)
                         : std::format("{} may contain only printable ASCII characters", what),
              shown(value));
      return std::nullopt;
    }
  }
  return text;
}

/// A whole quantity as a decimal string: digits, no sign, no leading zero,
/// 1..kMaxScenarioQty.
std::optional<model::Quantity> quantity(Checker &c, const json &value, const std::string &path) {
  if (value.is_number()) {
    c.error(path, "must be a decimal string, not a JSON number", shown(value),
            std::format("write \"{}\": numbers stay exact as strings", shown(value)));
    return std::nullopt;
  }
  if (!value.is_string()) {
    c.error(path, "must be a decimal string", shown(value));
    return std::nullopt;
  }
  const auto text = value.get<std::string>();
  if (text.empty() || (text.size() > 1 && text.front() == '0')
      || text.find_first_not_of("0123456789") != std::string::npos) {
    c.error(path, "must be a positive whole number written in digits, without sign or leading zero", shown(value),
            "for example \"100\"");
    return std::nullopt;
  }
  if (text.size() > 13) {
    c.error(path, std::format("is above the largest supported quantity {}", kMaxScenarioQty), shown(value));
    return std::nullopt;
  }
  model::Quantity q = 0;
  for (const char ch : text) {
    q = q * 10 + (ch - '0'); // at most 13 digits: no overflow
  }
  if (q <= 0 || q > kMaxScenarioQty) {
    c.error(path, std::format("must be between 1 and {}", kMaxScenarioQty), shown(value));
    return std::nullopt;
  }
  return q;
}

std::optional<model::Price> price(Checker &c, const json &value, const std::string &path) {
  if (value.is_number()) {
    c.error(path, "must be a JSON string, not a number", shown(value), "write \"100.00\": prices stay exact as strings");
    return std::nullopt;
  }
  if (!value.is_string()) {
    c.error(path, "must be a decimal string", shown(value));
    return std::nullopt;
  }
  const auto parsed = model::Price::parse(value.get<std::string>());
  if (!parsed) {
    c.error(path, "must be a positive decimal with at most two decimal places", shown(value),
            "for example \"100.00\" or \"99.5\"");
    return std::nullopt;
  }
  if (parsed->scaled() <= 0) {
    c.error(path, "must be positive", shown(value));
    return std::nullopt;
  }
  return *parsed;
}

std::optional<std::int64_t> milliseconds(Checker &c, const json &value, const std::string &path) {
  if (!value.is_number_integer()) {
    c.error(path, "must be a whole number of milliseconds", shown(value));
    return std::nullopt;
  }
  if (value.is_number_unsigned() ? value.get<std::uint64_t>() > static_cast<std::uint64_t>(kMaxAfterMs)
                                 : (value.get<std::int64_t>() < 0 || value.get<std::int64_t>() > kMaxAfterMs)) {
    c.error(path, std::format("must be between 0 and {}", kMaxAfterMs), shown(value));
    return std::nullopt;
  }
  return value.get<std::int64_t>();
}

template <typename T>
std::optional<T> choice(Checker &c, const json &value, const std::string &path,
                        std::initializer_list<std::pair<std::string_view, T>> options) {
  std::string list;
  for (const auto &[name, v] : options) {
    list += std::format("{}'{}'", list.empty() ? "" : ", ", name);
  }
  if (!value.is_string()) {
    c.error(path, std::format("must be one of {}", list), shown(value));
    return std::nullopt;
  }
  const auto text = value.get<std::string>();
  for (const auto &[name, v] : options) {
    if (text == name) {
      return v;
    }
  }
  c.error(path, std::format("must be one of {}", list), shown(value));
  return std::nullopt;
}

struct RejectReason {
  std::string_view name;
  int code;
};
constexpr std::array kRejectReasons{
    RejectReason{"broker_option", 0},        RejectReason{"unknown_symbol", 1},
    RejectReason{"exchange_closed", 2},      RejectReason{"order_exceeds_limit", 3},
    RejectReason{"too_late_to_enter", 4},    RejectReason{"duplicate_order", 6},
    RejectReason{"unsupported_order_characteristic", 11}, RejectReason{"incorrect_quantity", 13},
    RejectReason{"other", 99},
};

constexpr std::initializer_list<std::string_view> kActions{
    "ack",          "trade",          "reject",         "cancel",        "expire",        "hold",
    "expect",       "pending_cancel", "pending_replace", "accept_cancel", "accept_replace", "reject_cancel",
    "reject_replace", "repeat_report"};

struct CxlReason {
  std::string_view name;
  int code;
};
/// CxlRejReason (102) values a scenario may give a refusal (FIX 4.4).
constexpr std::array kCxlReasons{CxlReason{"too_late", 0}, CxlReason{"broker_option", 2}, CxlReason{"other", 99}};
constexpr std::initializer_list<std::string_view> kStepModifiers{"after_ms", "label"};

/// One step: exactly one action, its arguments, its modifiers.
std::optional<Step> parse_step(Checker &c, const json &value, const std::string &path) {
  if (!value.is_object()) {
    c.error(path, "a step must be an object with one action", shown(value), "for example {\"ack\": {}}");
    return std::nullopt;
  }
  Step step;
  std::vector<std::string> actions;
  bool broken = false;
  for (const auto &[key, item] : value.items()) {
    if (std::ranges::find(kActions, std::string_view{key}) != kActions.end()) {
      actions.push_back(key);
    } else if (std::ranges::find(kStepModifiers, std::string_view{key}) == kStepModifiers.end()) {
      std::initializer_list<std::string_view> known{
          "ack",           "trade",          "reject",        "cancel",        "expire",
          "hold",          "expect",         "pending_cancel", "pending_replace", "accept_cancel",
          "accept_replace", "reject_cancel", "reject_replace", "repeat_report", "after_ms",
          "label"};
      c.unknown_key(path, key, {}, known);
      broken = true;
    }
  }
  if (actions.size() != 1) {
    if (actions.empty()) {
      if (!broken) {
        c.error(path, "a step needs exactly one action", {},
                "one of 'ack', 'trade', 'reject', 'cancel', 'expire', 'hold', 'expect', 'pending_cancel', "
                "'pending_replace', 'accept_cancel', 'accept_replace', 'reject_cancel', 'reject_replace', "
                "'repeat_report'");
      }
    } else {
      c.error(path, std::format("a step has exactly one action; this one has {}", actions.size()), {},
              "split it into one step per action");
    }
    return std::nullopt;
  }
  const std::string &name = actions.front();
  const std::string apath = key_path(path, name);
  const json &args = value[name];
  bool ok = !broken;
  if (name == "ack" || name == "expire" || name == "hold") {
    step.action = name == "ack" ? Action::ack : name == "expire" ? Action::expire : Action::hold;
    ok = c.object(args, apath, {}, {}) && ok;
  } else if (name == "pending_cancel" || name == "pending_replace" || name == "accept_cancel"
             || name == "accept_replace") {
    step.action = name == "pending_cancel"    ? Action::pending_cancel
                  : name == "pending_replace" ? Action::pending_replace
                  : name == "accept_cancel"   ? Action::accept_cancel
                                              : Action::accept_replace;
    ok = c.object(args, apath, {}, {}) && ok;
  } else if (name == "expect") {
    step.action = Action::expect;
    if (c.object(args, apath, {"request", "within_ms"}, {"qty", "limit_px"})) {
      if (args.contains("request")) {
        if (const auto kind = choice<model::RequestKind>(c, args["request"], key_path(apath, "request"),
                                                         {{"cancel", model::RequestKind::cancel},
                                                          {"replace", model::RequestKind::replace}})) {
          step.request = *kind;
        } else {
          ok = false;
        }
      } else {
        ok = false;
      }
      if (args.contains("within_ms")) {
        const json &w = args["within_ms"];
        const auto wpath = key_path(apath, "within_ms");
        if (!w.is_number_integer() || (w.is_number_unsigned() ? w.get<std::uint64_t>() > static_cast<std::uint64_t>(kMaxWithinMs)
                                                              : (w.get<std::int64_t>() < kMinWithinMs
                                                                 || w.get<std::int64_t>() > kMaxWithinMs))
            || w.get<std::int64_t>() < kMinWithinMs) {
          c.error(wpath, std::format("must be a whole number of milliseconds between {} and {}", kMinWithinMs, kMaxWithinMs),
                  shown(w), "how long the client has to send the request, for example 10000");
          ok = false;
        } else {
          step.within_ms = w.get<std::int64_t>();
        }
      } else {
        ok = false;
      }
      const bool cancel = step.request == model::RequestKind::cancel;
      if (args.contains("qty")) {
        if (cancel && args.contains("request") && args["request"] == "cancel") {
          c.error(key_path(apath, "qty"), "a cancel request is not checked for a quantity", {},
                  "qty and limit_px belong to an expected replace");
          ok = false;
        } else if (const auto q = quantity(c, args["qty"], key_path(apath, "qty"))) {
          step.expect_qty = *q;
        } else {
          ok = false;
        }
      }
      if (args.contains("limit_px")) {
        if (cancel && args.contains("request") && args["request"] == "cancel") {
          c.error(key_path(apath, "limit_px"), "a cancel request is not checked for a price", {},
                  "qty and limit_px belong to an expected replace");
          ok = false;
        } else if (const auto px = price(c, args["limit_px"], key_path(apath, "limit_px"))) {
          step.expect_limit_px = *px;
        } else {
          ok = false;
        }
      }
    } else {
      ok = false;
    }
  } else if (name == "repeat_report") {
    // M1.3: which earlier step's report to send again. The reference itself
    // is resolved once every script is read (check_repeats).
    step.action = Action::repeat_report;
    if (c.object(args, apath, {"step"}, {"poss_resend"})) {
      if (args.contains("step")) {
        if (const auto ref = bounded_string(c, args["step"], key_path(apath, "step"), kMaxLabelLength, "step", false)) {
          step.repeat_of = *ref;
        } else {
          ok = false;
        }
      } else {
        ok = false;
      }
      if (args.contains("poss_resend")) {
        const json &p = args["poss_resend"];
        if (!p.is_boolean()) {
          c.error(key_path(apath, "poss_resend"), "must be true or false", shown(p),
                  "true sends the repeat with PossResend(97)=Y; leave it out for none");
          ok = false;
        } else {
          step.poss_resend = p.get<bool>();
        }
      }
    } else {
      ok = false;
    }
  } else if (name == "reject_cancel" || name == "reject_replace") {
    step.action = name == "reject_cancel" ? Action::reject_cancel : Action::reject_replace;
    if (c.object(args, apath, {}, {"reason", "text"})) {
      if (args.contains("reason")) {
        const json &r = args["reason"];
        const auto found = r.is_string() ? std::ranges::find_if(kCxlReasons, [&](const CxlReason &x) {
          return x.name == r.get<std::string>();
        })
                                         : kCxlReasons.end();
        if (found == kCxlReasons.end()) {
          c.error(key_path(apath, "reason"), "must be one of 'too_late', 'broker_option', 'other'", shown(r),
                  "the CxlRejReason (102) of the OrderCancelReject: 0, 2 or 99");
          ok = false;
        } else {
          step.cxl_reason = std::string{found->name};
          step.cxl_rej_reason = found->code;
        }
      }
      if (args.contains("text")) {
        if (const auto text = bounded_string(c, args["text"], key_path(apath, "text"), kMaxTextLength, "text", false)) {
          step.text = *text;
        } else {
          ok = false;
        }
      }
    } else {
      ok = false;
    }
  } else if (name == "trade") {
    step.action = Action::trade;
    if (c.object(args, apath, {"qty", "px"}, {})) {
      if (args.contains("qty")) {
        const json &q = args["qty"];
        if (q.is_string() && q.get<std::string>() == "rest") {
          step.rest = true;
        } else if (const auto qty = quantity(c, q, key_path(apath, "qty"))) {
          step.qty = *qty;
        } else {
          ok = false;
        }
      } else {
        ok = false;
      }
      if (args.contains("px")) {
        const json &p = args["px"];
        if (p.is_string() && p.get<std::string>() == "limit") {
          step.at_limit = true;
        } else if (const auto px = price(c, p, key_path(apath, "px"))) {
          step.px = *px;
        } else {
          ok = false;
        }
      } else {
        ok = false;
      }
    } else {
      ok = false;
    }
  } else if (name == "reject" || name == "cancel") {
    step.action = name == "reject" ? Action::reject : Action::cancel;
    const bool is_reject = step.action == Action::reject;
    const bool shaped = is_reject ? c.object(args, apath, {}, {"reason", "text"}) : c.object(args, apath, {}, {"text"});
    if (shaped) {
      if (is_reject && args.contains("reason")) {
        const json &r = args["reason"];
        const auto found = r.is_string() ? std::ranges::find_if(kRejectReasons, [&](const RejectReason &x) {
          return x.name == r.get<std::string>();
        })
                                         : kRejectReasons.end();
        if (found == kRejectReasons.end()) {
          std::string list;
          for (const auto &x : kRejectReasons) {
            list += std::format("{}'{}'", list.empty() ? "" : ", ", x.name);
          }
          c.error(key_path(apath, "reason"), std::format("must be one of {}", list), shown(r));
          ok = false;
        } else {
          step.reason = std::string{found->name};
          step.ord_rej_reason = found->code;
        }
      }
      if (args.contains("text")) {
        if (const auto text = bounded_string(c, args["text"], key_path(apath, "text"), kMaxTextLength, "text", false)) {
          step.text = *text;
        } else {
          ok = false;
        }
      }
    } else {
      ok = false;
    }
  }
  if (value.contains("after_ms")) {
    if (const auto ms = milliseconds(c, value["after_ms"], key_path(path, "after_ms"))) {
      step.after_ms = *ms;
    } else {
      ok = false;
    }
  }
  if (value.contains("label")) {
    if (const auto label = bounded_string(c, value["label"], key_path(path, "label"), kMaxLabelLength, "label", false)) {
      step.label = *label;
    } else {
      ok = false;
    }
  }
  return ok ? std::optional<Step>{step} : std::nullopt;
}

std::optional<Match> parse_match(Checker &c, const json &value, const std::string &path) {
  if (!c.object(value, path, {}, {"side", "ord_type", "symbol", "qty", "limit_px", "tif"})) {
    return std::nullopt;
  }
  Match m;
  bool ok = true;
  const auto take = [&](const char *key, auto &&parse) {
    if (value.contains(key)) {
      if (!parse(value[key], key_path(path, key))) {
        ok = false;
      }
    }
  };
  take("side", [&](const json &v, const std::string &p) {
    m.side = choice<model::Side>(c, v, p, {{"buy", model::Side::Buy}, {"sell", model::Side::Sell}});
    return m.side.has_value();
  });
  take("ord_type", [&](const json &v, const std::string &p) {
    m.ord_type = choice<model::OrdType>(c, v, p, {{"market", model::OrdType::Market}, {"limit", model::OrdType::Limit}});
    return m.ord_type.has_value();
  });
  take("symbol", [&](const json &v, const std::string &p) {
    m.symbol = bounded_string(c, v, p, kMaxSymbolLength, "symbol", false);
    return m.symbol.has_value();
  });
  take("qty", [&](const json &v, const std::string &p) {
    m.qty = quantity(c, v, p);
    return m.qty.has_value();
  });
  take("limit_px", [&](const json &v, const std::string &p) {
    m.limit_px = price(c, v, p);
    return m.limit_px.has_value();
  });
  take("tif", [&](const json &v, const std::string &p) {
    m.tif = choice<Tif>(c, v, p, {{"day", Tif::day}, {"gtc", Tif::gtc}, {"ioc", Tif::ioc}, {"fok", Tif::fok}});
    return m.tif.has_value();
  });
  if (m.limit_px && m.ord_type == model::OrdType::Market) {
    c.error(key_path(path, "limit_px"), "a market order carries no limit price", {},
            "remove limit_px or match ord_type 'limit'");
    ok = false;
  }
  return ok ? std::optional<Match>{m} : std::nullopt;
}

bool terminal(Action a) noexcept {
  return a == Action::reject || a == Action::cancel || a == Action::expire || a == Action::accept_cancel;
}

model::RequestKind kind_of_answer(Action a) noexcept {
  return a == Action::pending_cancel || a == Action::accept_cancel || a == Action::reject_cancel
             ? model::RequestKind::cancel
             : model::RequestKind::replace;
}

/// The order-flow rules of schema/1 for one script (V3), the TimeInForce
/// rules when the script names its TIF, and the request rules of M1.2:
///
///   * an answer (pending_*, accept_*, reject_*) follows an expect of its
///     kind and comes before the next expect; at most one pending_* per
///     request, before its accept or reject;
///   * every expect is answered by exactly one accept_* or reject_*;
///   * no expect while a request is still unanswered (one per order);
///   * no cancel, expire or hold while a request is unanswered;
///   * nothing is accepted once the trades have taken the whole quantity:
///     the request can only be refused, as too late;
///   * no expect on an order already ended.
void check_sequence(Checker &c, const OrderScript &script, const std::string &path) {
  const auto &steps = script.steps;
  const auto spath = [&](std::size_t i) { return index_path(key_path(path, "steps"), i); };
  model::Quantity fixed_sum = 0;
  bool all_fixed = true;       // every trade so far had a numeric quantity
  std::optional<model::Quantity> known_qty = script.match.qty;
  bool exhausted = false;      // a trade has (statically) taken the whole quantity
  bool ended = false;          // a terminal step or hold has been seen
  std::optional<model::RequestKind> open;  // an expect not yet answered
  bool reported = false;       // its pending_* was given
  bool replaced_unpinned = false;
  bool held = false;           // a hold has been seen
  std::size_t business = 0;    // steps seen so far that are not repeat_report
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const auto &s = steps[i];
    const auto name = to_string(s.action);
    // M1.3: a repeat is no business step. It may follow a terminal step or a
    // full fill, and sit inside an unanswered request; its reference is
    // checked by check_repeats. Only a hold must stay last.
    if (s.action == Action::repeat_report) {
      if (held) {
        c.error(spath(i), "'repeat_report' after hold", {},
                "a hold keeps the order until the end of the run and must be last; put the repeat before it");
        return;
      }
      continue;
    }
    const bool closing_refusal = exhausted && !ended && open
                              && (s.action == Action::reject_cancel || s.action == Action::reject_replace);
    if ((ended || exhausted) && !closing_refusal) {
      if (s.action == Action::expect) {
        c.error(spath(i), "'expect' after the order already ended at an earlier step", {},
                "a client can no longer cancel or replace an order that is filled, canceled or expired");
      } else if (open && (s.action == Action::accept_cancel || s.action == Action::accept_replace)) {
        c.error(spath(i), std::format("'{}' after the trades already filled the order", name), {},
                std::format("nothing is left to {}; answer with {{\"reject_{}\": {{\"reason\": \"too_late\"}}}}",
                            open == model::RequestKind::cancel ? "cancel" : "replace",
                            open == model::RequestKind::cancel ? "cancel" : "replace"));
      } else {
        c.error(spath(i), std::format("'{}' after the order already ended at an earlier step", name), {},
                "a terminal step or hold must be last");
      }
      return;
    }
    if (business == 0 && s.action != Action::ack && s.action != Action::reject) {
      c.error(spath(i), std::format("'{}' before ack", name), {},
              "start with {\"ack\": {}} (or a single reject); schema/1 reports New before anything else");
      return;
    }
    if (business > 0 && s.action == Action::ack) {
      c.error(spath(i), "ack appears more than once", {}, "an order is acknowledged once, by the first step");
      return;
    }
    if (s.action == Action::reject && business > 0) {
      c.error(spath(i), "reject after ack", {},
              "schema/1 rejects an order only instead of acknowledging it; to end an acknowledged order use "
              "cancel or expire");
      return;
    }
    if ((s.action == Action::cancel || s.action == Action::expire || s.action == Action::hold) && open) {
      c.error(spath(i), std::format("'{}' while the client's {} request is unanswered", name, model::to_string(*open)),
              {}, std::format("answer it first with accept_{} or reject_{}", model::to_string(*open),
                              model::to_string(*open)));
      return;
    }
    switch (s.action) {
    case Action::expect:
      if (open) {
        c.error(spath(i), std::format("'expect' while the {} request of an earlier expect is unanswered",
                                      model::to_string(*open)),
                {}, "FaultHex keeps one unresolved request per order; answer it with accept_* or reject_* first");
        return;
      }
      if (s.expect_limit_px && script.match.ord_type == model::OrdType::Market) {
        c.error(key_path(spath(i), "expect.limit_px"), "a limit price on a script that matches market orders", {},
                "a market order is replaced without a price");
        return;
      }
      if (script.match.tif == Tif::ioc || script.match.tif == Tif::fok) {
        c.error(spath(i), std::format("'expect' on a script for {} orders", to_string(*script.match.tif)), {},
                "an IOC or FOK order does not stay working long enough for a client's request");
        return;
      }
      open = s.request;
      reported = false;
      break;
    case Action::pending_cancel:
    case Action::pending_replace:
    case Action::accept_cancel:
    case Action::accept_replace:
    case Action::reject_cancel:
    case Action::reject_replace: {
      const auto kind = kind_of_answer(s.action);
      if (!open) {
        c.error(spath(i), std::format("'{}' with no expected request to answer", name), {},
                std::format("put {{\"expect\": {{\"request\": \"{}\", \"within_ms\": ...}}}} before it",
                            model::to_string(kind)));
        return;
      }
      if (*open != kind) {
        c.error(spath(i), std::format("'{}' answers a {} request; the expected request is a {}", name,
                                      model::to_string(kind), model::to_string(*open)),
                {}, std::format("use the {} answers: pending_{}, accept_{} or reject_{}", model::to_string(*open),
                                model::to_string(*open), model::to_string(*open), model::to_string(*open)));
        return;
      }
      const bool pending = s.action == Action::pending_cancel || s.action == Action::pending_replace;
      if (pending) {
        if (reported) {
          c.error(spath(i), std::format("'{}' given twice for one request", name), {},
                  "the request is reported as pending once");
          return;
        }
        reported = true;
        break;
      }
      if (exhausted) {
        // closing_refusal: the only way to answer once the order is filled.
        if (s.cxl_rej_reason && *s.cxl_rej_reason != 0) {
          c.error(key_path(spath(i), std::format("{}.reason", name)),
                  "the order is filled by now; the refusal is too_late", {}, "remove reason or write \"too_late\"");
          return;
        }
        ended = true;
      }
      open.reset();
      reported = false;
      if (s.action == Action::accept_replace) {
        // The expect that took this request: the last one before it.
        const Step *taken = nullptr;
        for (std::size_t k = i; k-- > 0;) {
          if (steps[k].action == Action::expect) {
            taken = &steps[k];
            break;
          }
        }
        if (taken != nullptr && taken->expect_qty && all_fixed) {
          known_qty = std::max(*taken->expect_qty, fixed_sum);
          exhausted = *known_qty == fixed_sum;
        } else {
          known_qty.reset();
          replaced_unpinned = true;
        }
      }
      break;
    }
    case Action::trade:
      if (s.rest) {
        exhausted = true;
        all_fixed = false;
      } else {
        fixed_sum += s.qty; // each <= 10^12, at most 32 steps: no overflow
        if (replaced_unpinned) {
          c.warning(key_path(spath(i), "trade.qty"),
                    "a numeric quantity after a replace whose quantity the expect does not pin; whether it fits the "
                    "new terms is known only when the client's request arrives",
                    "pin the quantity in the expect (\"qty\") or trade \"rest\"");
        }
        if (known_qty && all_fixed && fixed_sum > *known_qty) {
          c.error(key_path(spath(i), "trade.qty"),
                  std::format("trades add up to {}, above the order qty {}", fixed_sum, *known_qty), {},
                  "lower the quantities or use \"rest\" for the last trade");
          return;
        }
        if (known_qty && all_fixed && fixed_sum == *known_qty) {
          exhausted = true;
        }
      }
      if (s.at_limit && script.match.ord_type == model::OrdType::Market) {
        c.error(key_path(spath(i), "trade.px"), "\"limit\" on a script that matches market orders", {},
                "a market order has no limit price; give a price");
        return;
      }
      break;
    case Action::ack:
    case Action::reject:
    case Action::cancel:
    case Action::expire:
    case Action::hold:
    case Action::repeat_report:
      break;
    }
    if (terminal(s.action) || s.action == Action::hold) {
      ended = true;
    }
    held = held || s.action == Action::hold;
    ++business;
  }
  if (open) {
    c.error(key_path(path, "steps"),
            std::format("the expected {} request is never answered", model::to_string(*open)), {},
            std::format("end it with accept_{} or reject_{}", model::to_string(*open), model::to_string(*open)));
    return;
  }
  if (!ended && !exhausted) {
    c.error(key_path(path, "steps"),
            "the script can leave the order working with nothing left to do",
            {}, "end it with hold, cancel, expire or accept_cancel, or make the last trade \"rest\"");
    return;
  }
  if (const auto &tif = script.match.tif; tif == Tif::ioc || tif == Tif::fok) {
    const bool has_hold = std::ranges::any_of(steps, [](const Step &s) { return s.action == Action::hold; });
    if (has_hold) {
      c.error(key_path(path, "steps"), std::format("hold on a script for {} orders", to_string(*tif)), {},
              "an IOC or FOK order cannot stay working; end it with a trade, cancel or expire");
      return;
    }
    if (*tif == Tif::fok) {
      const auto trades = std::ranges::count_if(steps, [](const Step &s) { return s.action == Action::trade; });
      const bool full = trades == 0 || (trades == 1 && business == 2 && exhausted);
      if (!full) {
        c.error(key_path(path, "steps"), "a FOK order is filled completely in one trade or not at all", {},
                "use [ack, trade \"rest\"], [ack, cancel] or [reject]");
      }
    }
  }
}

/// M1.3: every repeat_report names one earlier step of its own script that
/// sends a report, by a label no other step of that script carries. Resolves
/// the reference (Step::repeat_source). Labels of other scripts are only
/// looked at to say why a reference fails.
void check_repeats(Checker &c, std::vector<OrderScript> &scripts) {
  for (std::size_t k = 0; k < scripts.size(); ++k) {
    auto &steps = scripts[k].steps;
    const auto spath = [&](std::size_t i) { return index_path(key_path(index_path("$.orders", k), "steps"), i); };
    for (std::size_t i = 0; i < steps.size(); ++i) {
      auto &s = steps[i];
      if (s.action != Action::repeat_report) {
        continue;
      }
      const auto path = key_path(spath(i), "repeat_report.step");
      const auto value = shown(json(s.repeat_of));
      std::vector<std::size_t> same;
      for (std::size_t j = 0; j < steps.size(); ++j) {
        if (steps[j].label == s.repeat_of) {
          same.push_back(j);
        }
      }
      if (same.empty()) {
        const auto other = std::ranges::find_if(scripts, [&](const OrderScript &o) {
          return &o != &scripts[k]
              && std::ranges::any_of(o.steps, [&](const Step &x) { return x.label == s.repeat_of; });
        });
        if (other != scripts.end()) {
          c.error(path, std::format("labels a step of order '{}'; a report is repeated within its own order", other->id),
                  value, "repeat a step of this order, or move the repeat to that order's steps");
        } else {
          c.error(path, "names no step of this order", value,
                  "put \"label\" on the ack, trade, cancel or reject step whose report is to be sent again, and "
                  "name that label here");
        }
        continue;
      }
      if (same.size() > 1) {
        c.error(path,
                std::format("is the label of {} steps of this order; the step a repeat names must be the only one "
                            "with its label",
                            same.size()),
                value, "give the step to repeat its own label");
        continue;
      }
      const auto j = same.front();
      if (j >= i) {
        c.error(path, j == i ? "names the repeat itself" : std::format("names a later step ({})", j), value,
                "a repeat sends a report that was already sent: name an earlier step");
        continue;
      }
      if (!sends_report(steps[j].action)) {
        c.error(path,
                std::format("names step {}, '{}', which sends no report of its own to repeat", j,
                            to_string(steps[j].action)),
                value,
                steps[j].action == Action::repeat_report ? "name the step the earlier repeat names"
                                                         : "name a step that sends an ExecutionReport or an "
                                                           "OrderCancelReject");
        continue;
      }
      s.repeat_source = j;
    }
  }
}

/// Whether every order `a` takes is also taken by `b`: a is no narrower.
bool covers(const Match &a, const Match &b) {
  const auto covers_one = [](const auto &x, const auto &y) { return !x || (y && *x == *y); };
  return covers_one(a.side, b.side) && covers_one(a.ord_type, b.ord_type) && covers_one(a.symbol, b.symbol)
      && covers_one(a.qty, b.qty) && covers_one(a.limit_px, b.limit_px) && covers_one(a.tif, b.tif);
}

void check_timeouts(Checker &c, const Scenario &s, const ScenarioLimits &limits) {
  if (!limits.scenario_timeout_seconds) {
    c.note("$", "timeouts not checked: no --config was given");
    return;
  }
  const std::int64_t budget_ms = *limits.scenario_timeout_seconds * 1000;
  for (std::size_t i = 0; i < s.orders.size(); ++i) {
    std::int64_t need = s.after_last_step_ms;
    for (const auto &step : s.orders[i].steps) {
      need += step.after_ms + step.within_ms; // <= 33 * 1200000: no overflow
    }
    const auto path = index_path("$.orders", i);
    if (need > budget_ms) {
      c.error(path,
              std::format("needs at least {} ms after its order arrives (steps, expect windows and "
                          "end.after_last_step_ms), more than timeouts_seconds.scenario = {} s",
                          need, *limits.scenario_timeout_seconds),
              {}, "raise timeouts_seconds.scenario or shorten the delays");
    } else if (budget_ms - need < std::max<std::int64_t>(1000, budget_ms / 10)) {
      c.warning(path,
                std::format("needs {} ms of the {} s scenario timeout after its order arrives; little time is left "
                            "for the order itself to arrive",
                            need, *limits.scenario_timeout_seconds),
                "raise timeouts_seconds.scenario if the initiator is slow to send");
    }
  }
}

/// Parses with a callback that tracks the JSON path, refuses a repeated key
/// and records where it was.
struct Strict {
  json document;
  std::string duplicate_path;
  std::string syntax_error;
};

Strict parse_strict(std::string_view text) {
  struct Frame {
    bool array{};
    std::string key;
    std::ptrdiff_t index{-1};
    std::set<std::string> keys;
  };
  std::vector<Frame> frames;
  Strict out;
  const auto path_of = [&](std::size_t upto) {
    std::string p = "$";
    // Each frame contributes the key or index under which the next frame
    // (or the current value) sits.
    for (std::size_t i = 0; i < upto && i < frames.size(); ++i) {
      const auto &f = frames[i];
      if (f.array) {
        if (f.index >= 0) {
          p += std::format("[{}]", f.index);
        }
      } else if (!f.key.empty()) {
        p += "." + evidence_text(f.key, kMaxShownValue).text;
      }
    }
    return p;
  };
  json::parser_callback_t cb = [&](int, json::parse_event_t event, json &parsed) {
    const auto element = [&] {
      if (!frames.empty() && frames.back().array) {
        frames.back().index += 1;
      }
    };
    switch (event) {
    case json::parse_event_t::object_start:
      element();
      frames.push_back(Frame{});
      break;
    case json::parse_event_t::array_start:
      element();
      frames.push_back(Frame{.array = true, .key = {}, .index = -1, .keys = {}});
      break;
    case json::parse_event_t::object_end:
    case json::parse_event_t::array_end:
      if (!frames.empty()) {
        frames.pop_back();
      }
      break;
    case json::parse_event_t::key: {
      if (!frames.empty()) {
        auto key = parsed.get<std::string>();
        auto &f = frames.back();
        if (!f.keys.insert(key).second && out.duplicate_path.empty()) {
          f.key = key;
          out.duplicate_path = path_of(frames.size());
        }
        f.key = std::move(key);
      }
      break;
    }
    case json::parse_event_t::value:
      element();
      break;
    }
    return true;
  };
  try {
    out.document = json::parse(text.begin(), text.end(), cb, /*allow_exceptions=*/true, /*ignore_comments=*/false);
  } catch (const json::parse_error &e) {
    // Line and column of the byte the parser stopped at.
    std::size_t line = 1;
    std::size_t column = 1;
    const std::size_t stop = std::min<std::size_t>(e.byte > 0 ? e.byte - 1 : 0, text.size());
    for (std::size_t i = 0; i < stop; ++i) {
      if (text[i] == '\n') {
        ++line;
        column = 1;
      } else {
        ++column;
      }
    }
    out.syntax_error = std::format("not valid JSON: syntax error at line {}, column {} (byte {})", line, column, e.byte);
  }
  return out;
}

} // namespace

std::string_view to_string(Action action) noexcept {
  switch (action) {
  case Action::ack:    return "ack";
  case Action::trade:  return "trade";
  case Action::reject: return "reject";
  case Action::cancel: return "cancel";
  case Action::expire: return "expire";
  case Action::hold:   return "hold";
  case Action::expect: return "expect";
  case Action::pending_cancel:  return "pending_cancel";
  case Action::pending_replace: return "pending_replace";
  case Action::accept_cancel:   return "accept_cancel";
  case Action::accept_replace:  return "accept_replace";
  case Action::reject_cancel:   return "reject_cancel";
  case Action::reject_replace:  return "reject_replace";
  case Action::repeat_report:   return "repeat_report";
  }
  return "unknown";
}

bool sends_report(Action action) noexcept {
  return action != Action::expect && action != Action::hold && action != Action::repeat_report;
}

bool answers_request(Action action) noexcept {
  return action == Action::pending_cancel || action == Action::pending_replace || action == Action::accept_cancel
      || action == Action::accept_replace || action == Action::reject_cancel || action == Action::reject_replace;
}

std::string_view to_string(Tif tif) noexcept {
  switch (tif) {
  case Tif::day: return "day";
  case Tif::gtc: return "gtc";
  case Tif::ioc: return "ioc";
  case Tif::fok: return "fok";
  }
  return "unknown";
}

std::optional<Tif> tif_of(const model::NewOrder &order) noexcept {
  if (!order.time_in_force) {
    return Tif::day; // FIX 4.4: absence of 59 is Day
  }
  const auto &v = *order.time_in_force;
  if (v == "0") return Tif::day;
  if (v == "1") return Tif::gtc;
  if (v == "3") return Tif::ioc;
  if (v == "4") return Tif::fok;
  return std::nullopt;
}

std::string_view to_string(Diagnostic::Severity severity) noexcept {
  switch (severity) {
  case Severity::error:   return "error";
  case Severity::warning: return "warning";
  case Severity::note:    return "note";
  }
  return "unknown";
}

std::string_view to_string(Applicability::Kind kind) noexcept {
  switch (kind) {
  case Applicability::Kind::applicable:     return "applicable";
  case Applicability::Kind::field_mismatch: return "field_mismatch";
  case Applicability::Kind::not_applicable: return "not_applicable";
  }
  return "unknown";
}

std::size_t LoadResult::errors() const noexcept {
  return static_cast<std::size_t>(
      std::ranges::count_if(diagnostics, [](const Diagnostic &d) { return d.severity == Severity::error; }));
}

std::size_t LoadResult::warnings() const noexcept {
  return static_cast<std::size_t>(
      std::ranges::count_if(diagnostics, [](const Diagnostic &d) { return d.severity == Severity::warning; }));
}

LoadResult parse_scenario(std::string_view text, const ScenarioLimits &limits) {
  LoadResult result;
  Checker c;
  if (text.size() > kMaxScenarioBytes) {
    c.error("$", std::format("larger than {} bytes; not a scenario", kMaxScenarioBytes));
    result.diagnostics = c.take();
    return result;
  }
  const auto strict = parse_strict(text);
  if (!strict.syntax_error.empty()) {
    c.error("$", strict.syntax_error, {}, "check for a missing comma, quote or bracket near that position");
    result.diagnostics = c.take();
    return result;
  }
  if (!strict.duplicate_path.empty()) {
    c.error(strict.duplicate_path, "appears more than once in the same object", {},
            "a key may appear once; remove one of them");
    result.diagnostics = c.take();
    return result;
  }
  const json &root = strict.document;
  if (!c.object(root, "$", {"schema", "name", "orders"},
                {"description", "unmatched_orders", "on_unexpected", "end"})) {
    result.diagnostics = c.take();
    return result;
  }
  Scenario s;
  if (root.contains("schema")) {
    const json &schema = root["schema"];
    if (!schema.is_string() || schema.get<std::string>() != kScenarioSchema) {
      c.error("$.schema", std::format("must be \"{}\"", kScenarioSchema), shown(schema),
              "this version of FaultHex reads schema/1 only");
      result.diagnostics = c.take();
      return result; // nothing else can be trusted under an unknown schema
    }
  }
  if (root.contains("name")) {
    if (const auto name = bounded_string(c, root["name"], "$.name", kMaxNameLength, "name", true)) {
      s.name = *name;
    }
  }
  if (root.contains("description")) {
    const json &d = root["description"];
    if (!d.is_string() || d.get<std::string>().size() > kMaxDescriptionLength) {
      c.error("$.description", std::format("must be a string of at most {} bytes", kMaxDescriptionLength));
    } else {
      const auto shown_text = evidence_text(d.get<std::string>(), kMaxDescriptionLength);
      if (shown_text.escaped) {
        c.error("$.description", "must be UTF-8 text without control characters or backslashes");
      } else {
        s.description = d.get<std::string>();
      }
    }
  }
  if (root.contains("unmatched_orders")) {
    if (const auto p = choice<UnmatchedPolicy>(c, root["unmatched_orders"], "$.unmatched_orders",
                                               {{"reject", UnmatchedPolicy::reject}, {"end_run", UnmatchedPolicy::end_run}})) {
      s.unmatched_orders = *p;
    }
  }
  if (root.contains("on_unexpected")) {
    const json &v = root["on_unexpected"];
    if (v.is_string() && v.get<std::string>() == "record") {
      c.error("$.on_unexpected", "'record' is not supported by this version of FaultHex", shown(v),
              "use 'reject' (answer and continue) or 'end_run'");
    } else if (const auto p = choice<UnexpectedPolicy>(c, v, "$.on_unexpected",
                                                       {{"reject", UnexpectedPolicy::reject},
                                                        {"end_run", UnexpectedPolicy::end_run}})) {
      s.on_unexpected = *p;
    }
  }
  if (root.contains("end")) {
    const json &end = root["end"];
    if (c.object(end, "$.end", {}, {"after_last_step_ms", "logout"})) {
      if (end.contains("after_last_step_ms")) {
        if (const auto ms = milliseconds(c, end["after_last_step_ms"], "$.end.after_last_step_ms")) {
          s.after_last_step_ms = *ms;
        }
      }
      bool logout_read = true;
      if (end.contains("logout")) {
        if (const auto l = choice<EndLogout>(c, end["logout"], "$.end.logout",
                                             {{"broker", EndLogout::broker}, {"await_initiator", EndLogout::await_initiator}})) {
          s.logout = *l;
        } else {
          logout_read = false;
        }
      }
      // W02: a valid choice, and the right one for a client that does not
      // wait for anything after the last step. Said once, for a 0 written in
      // the file: the default window is one second.
      if (end.contains("after_last_step_ms") && s.after_last_step_ms == 0 && logout_read &&
          s.logout == EndLogout::broker) {
        c.warning("$.end",
                  "after_last_step_ms is 0 and logout is broker: the broker may begin its Logout as soon as "
                  "the last step is done, so a request your client sends after that may not be observed",
                  "if your test depends on something the client does later, set after_last_step_ms long "
                  "enough to cover it, or use \"logout\": \"await_initiator\"");
      }
    }
  }
  if (root.contains("orders")) {
    const json &orders = root["orders"];
    if (!orders.is_array() || orders.empty() || orders.size() > kMaxScripts) {
      c.error("$.orders", std::format("must be an array of 1 to {} order scripts", kMaxScripts));
    } else {
      std::set<std::string> ids;
      for (std::size_t i = 0; i < orders.size(); ++i) {
        const auto path = index_path("$.orders", i);
        const json &o = orders[i];
        if (!c.object(o, path, {"id", "steps"}, {"match"})) {
          continue;
        }
        OrderScript script;
        bool ok = true;
        if (o.contains("id")) {
          if (const auto id = bounded_string(c, o["id"], key_path(path, "id"), kMaxIdLength, "id", true)) {
            script.id = *id;
            if (!ids.insert(*id).second) {
              c.error(key_path(path, "id"), std::format("'{}' is used by an earlier script", *id), {},
                      "every script needs its own id");
              ok = false;
            }
          } else {
            ok = false;
          }
        } else {
          ok = false;
        }
        if (o.contains("match")) {
          if (const auto m = parse_match(c, o["match"], key_path(path, "match"))) {
            script.match = *m;
          } else {
            ok = false;
          }
        }
        if (o.contains("steps")) {
          const json &steps = o["steps"];
          const auto spath = key_path(path, "steps");
          if (!steps.is_array() || steps.empty() || steps.size() > kMaxSteps) {
            c.error(spath, std::format("must be an array of 1 to {} steps", kMaxSteps));
            ok = false;
          } else {
            for (std::size_t k = 0; k < steps.size(); ++k) {
              if (auto step = parse_step(c, steps[k], index_path(spath, k))) {
                script.steps.push_back(std::move(*step));
              } else {
                ok = false;
              }
            }
          }
        } else {
          ok = false;
        }
        if (ok) {
          check_sequence(c, script, path);
          s.orders.push_back(std::move(script));
        }
      }
      if (s.orders.size() == orders.size()) {
        check_repeats(c, s.orders);
      }
      // Ambiguous binding: an earlier, no narrower script takes every order
      // a later one would. Identical criteria are not ambiguous: they bind
      // in order of arrival, by design.
      if (s.orders.size() == orders.size()) {
        for (std::size_t j = 0; j < s.orders.size(); ++j) {
          for (std::size_t i = 0; i < j; ++i) {
            const auto &a = s.orders[i].match;
            const auto &b = s.orders[j].match;
            if (a != b && covers(a, b)) {
              c.warning(index_path("$.orders", j),
                        std::format("script '{}' takes every order script '{}' takes and comes first: '{}' gets an "
                                    "order only after '{}' is bound",
                                    s.orders[i].id, s.orders[j].id, s.orders[j].id, s.orders[i].id),
                        "put scripts with narrower match first");
              break;
            }
          }
        }
      }
    }
  }
  if (c.errors() == 0) {
    check_timeouts(c, s, limits);
  }
  result.diagnostics = c.take();
  if (result.errors() == 0) {
    result.scenario = std::move(s);
  }
  return result;
}

FileLoad load_scenario(const std::filesystem::path &path, const ScenarioLimits &limits) {
  FileLoad out;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    out.io_error = true;
    out.result.diagnostics.push_back(Diagnostic{.severity = Severity::error, .path = "$", .message = "not a readable file", .value = {}, .hint = {}});
    return out;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    out.io_error = true;
    out.result.diagnostics.push_back(Diagnostic{.severity = Severity::error, .path = "$", .message = "cannot be opened", .value = {}, .hint = {}});
    return out;
  }
  std::string text;
  text.resize(kMaxScenarioBytes + 1);
  in.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<std::size_t>(in.gcount()));
  out.result = parse_scenario(text, limits);
  if (out.result.scenario) {
    out.result.scenario->sha256 = sha256_hex(text);
  }
  return out;
}

std::string format_diagnostic(std::string_view file, const Diagnostic &d) {
  std::string line = std::format("{}: {}: {}: {}", file, d.path, to_string(d.severity), d.message);
  if (!d.value.empty()) {
    line += std::format(" (value: {})", d.value);
  }
  if (!d.hint.empty()) {
    line += std::format("\n    hint: {}", d.hint);
  }
  return line;
}

std::string normalized_json(const Scenario &s) {
  json orders = json::array();
  for (const auto &o : s.orders) {
    json match = json::object();
    if (o.match.side) match["side"] = *o.match.side == model::Side::Buy ? "buy" : "sell";
    if (o.match.ord_type) match["ord_type"] = *o.match.ord_type == model::OrdType::Market ? "market" : "limit";
    if (o.match.symbol) match["symbol"] = *o.match.symbol;
    if (o.match.qty) match["qty"] = std::to_string(*o.match.qty);
    if (o.match.limit_px) match["limit_px"] = o.match.limit_px->to_string();
    if (o.match.tif) match["tif"] = to_string(*o.match.tif);
    json steps = json::array();
    for (const auto &st : o.steps) {
      json args = json::object();
      switch (st.action) {
      case Action::trade:
        args["qty"] = st.rest ? std::string{"rest"} : std::to_string(st.qty);
        args["px"] = st.at_limit ? std::string{"limit"} : st.px.to_string();
        break;
      case Action::reject:
        args["reason"] = st.reason;
        if (!st.text.empty()) args["text"] = st.text;
        break;
      case Action::cancel:
        if (!st.text.empty()) args["text"] = st.text;
        break;
      case Action::expect:
        args["request"] = model::to_string(st.request);
        args["within_ms"] = st.within_ms;
        if (st.expect_qty) args["qty"] = std::to_string(*st.expect_qty);
        if (st.expect_limit_px) args["limit_px"] = st.expect_limit_px->to_string();
        break;
      case Action::reject_cancel:
      case Action::reject_replace:
        if (st.cxl_rej_reason) args["reason"] = st.cxl_reason;
        if (!st.text.empty()) args["text"] = st.text;
        break;
      case Action::repeat_report:
        args["step"] = st.repeat_of;
        args["poss_resend"] = st.poss_resend;
        break;
      case Action::ack:
      case Action::expire:
      case Action::hold:
      case Action::pending_cancel:
      case Action::pending_replace:
      case Action::accept_cancel:
      case Action::accept_replace:
        break;
      }
      json step{{std::string{to_string(st.action)}, args}, {"after_ms", st.after_ms}};
      if (!st.label.empty()) step["label"] = st.label;
      steps.push_back(std::move(step));
    }
    orders.push_back(json{{"id", o.id}, {"match", match}, {"steps", steps}});
  }
  json out{{"schema", kScenarioSchema},
           {"name", s.name},
           {"orders", orders},
           {"unmatched_orders", s.unmatched_orders == UnmatchedPolicy::reject ? "reject" : "end_run"},
           {"on_unexpected", s.on_unexpected == UnexpectedPolicy::reject ? "reject" : "end_run"},
           {"end", {{"after_last_step_ms", s.after_last_step_ms},
                    {"logout", s.logout == EndLogout::broker ? "broker" : "await_initiator"}}}};
  if (!s.description.empty()) {
    out["description"] = s.description;
  }
  return out.dump(2);
}

// ---------------------------------------------------------------------------
// Binding
// ---------------------------------------------------------------------------

model::Quantity step_qty(const Step &step, model::Quantity leaves) noexcept { return step.rest ? leaves : step.qty; }

std::optional<model::Price> step_px(const Step &step, const model::NewOrder &order) noexcept {
  return step_px(step, order.ord_type == model::OrdType::Limit ? order.price : std::nullopt);
}

std::optional<model::Price> step_px(const Step &step, std::optional<model::Price> limit) noexcept {
  if (!step.at_limit) {
    return step.px;
  }
  return limit;
}

Applicability evaluate(const OrderScript &script, const model::NewOrder &order) {
  Applicability out;
  const auto &m = script.match;
  const auto side_name = [](model::Side s) { return s == model::Side::Buy ? std::string{"buy"} : std::string{"sell"}; };
  const auto type_name = [](model::OrdType t) {
    return t == model::OrdType::Market ? std::string{"market"} : std::string{"limit"};
  };
  if (m.side && *m.side != order.side) {
    out.mismatches.push_back({54, "Side", side_name(*m.side), side_name(order.side)});
  }
  if (m.ord_type && *m.ord_type != order.ord_type) {
    out.mismatches.push_back({40, "OrdType", type_name(*m.ord_type), type_name(order.ord_type)});
  }
  if (m.symbol && *m.symbol != order.symbol) {
    out.mismatches.push_back({55, "Symbol", *m.symbol, order.symbol});
  }
  if (m.qty && *m.qty != order.order_qty) {
    out.mismatches.push_back({38, "OrderQty", std::to_string(*m.qty), std::to_string(order.order_qty)});
  }
  if (m.limit_px && (order.ord_type != model::OrdType::Limit || !order.price || *order.price != *m.limit_px)) {
    out.mismatches.push_back(
        {44, "Price", m.limit_px->to_string(), order.price ? order.price->to_string() : std::string{"(absent)"}});
  }
  const auto tif = tif_of(order);
  if (m.tif && tif != m.tif) {
    out.mismatches.push_back({59, "TimeInForce", std::string{to_string(*m.tif)},
                              order.time_in_force ? *order.time_in_force : std::string{"(absent: day)"}});
  }
  if (!out.mismatches.empty()) {
    out.kind = Applicability::Kind::field_mismatch;
    return out;
  }
  const auto not_applicable = [&](std::string code, std::string detail) {
    out.kind = Applicability::Kind::not_applicable;
    out.code = std::move(code);
    out.detail = std::move(detail);
    return out;
  };
  if (!tif) {
    return not_applicable("unsupported_time_in_force",
                          std::format("TimeInForce '{}' is not supported by schema/1 (day, gtc, ioc, fok)",
                                      evidence_text(*order.time_in_force, kMaxShownValue).text));
  }
  if (order.order_qty <= 0 || order.order_qty > kMaxScenarioQty) {
    return not_applicable("quantity_out_of_range",
                          std::format("OrderQty {} is outside 1..{}", order.order_qty, kMaxScenarioQty));
  }
  // An expect waits for the client with the order working, which an IOC or
  // FOK order never is. check_sequence refuses it when `match` names the
  // TimeInForce; otherwise only the order tells. It has to be asked before
  // the walk, which ends early at an accepted request.
  if (*tif == Tif::ioc || *tif == Tif::fok) {
    const auto waits = std::ranges::find_if(script.steps, [](const Step &s) { return s.action == Action::expect; });
    if (waits != script.steps.end()) {
      const bool ioc = *tif == Tif::ioc;
      return not_applicable("time_in_force_conflict",
                            std::format("step {} (expect) waits for a request from the client, and {} order "
                                        "(TimeInForce {}) does not stay working; send a Day or GTC order, or use a "
                                        "script that ends the order by itself",
                                        std::distance(script.steps.begin(), waits), ioc ? "an IOC" : "a FOK",
                                        ioc ? 3 : 4));
    }
  }
  return walk_steps(script, 0,
                    WalkState{.side = order.side,
                              .ord_type = order.ord_type,
                              .limit = order.ord_type == model::OrdType::Limit ? order.price : std::nullopt,
                              .order_qty = order.order_qty,
                              .cum = 0,
                              .cost = 0},
                    *tif);
}

Applicability walk_steps(const OrderScript &script, std::size_t from, WalkState state, Tif tif) {
  Applicability out;
  const auto not_applicable = [&](std::string code, std::string detail) {
    out.kind = Applicability::Kind::not_applicable;
    out.code = std::move(code);
    out.detail = std::move(detail);
    return out;
  };
  const auto side_name = [](model::Side s) { return s == model::Side::Buy ? std::string{"buy"} : std::string{"sell"}; };
  // Walk the script over this order with the ledger's own arithmetic, so a
  // step that could not be executed is found before the first one is.
  model::Quantity leaves = state.order_qty - state.cum;
  std::size_t trades = 0;
  const auto &steps = script.steps;
  for (std::size_t i = from; i < steps.size(); ++i) {
    const auto &s = steps[i];
    if (s.action == Action::repeat_report) {
      continue; // sends a report again: changes nothing the walk counts
    }
    const bool refusal = s.action == Action::reject_cancel || s.action == Action::reject_replace;
    if (leaves == 0 && s.action != Action::ack && s.action != Action::reject && !refusal) {
      return not_applicable("order_filled_before_step",
                            std::format("step {} ({}) comes after the trades already filled all {}", i,
                                        to_string(s.action), state.order_qty));
    }
    if (refusal && leaves == 0 && s.cxl_rej_reason && *s.cxl_rej_reason != 0) {
      return not_applicable("refusal_reason_after_fill",
                            std::format("step {} refuses with '{}', but the order is filled by then: the refusal "
                                        "is too_late",
                                        i, s.cxl_reason));
    }
    if (s.action == Action::accept_cancel) {
      return out; // the order ends here, with something left to cancel
    }
    if (s.action == Action::accept_replace) {
      // The new terms are the client's. Pinned by the expect, the walk goes
      // on with them; otherwise the rest is checked when they are known.
      const Step *taken = nullptr;
      for (std::size_t k = i; k-- > 0;) {
        if (steps[k].action == Action::expect) {
          taken = &steps[k];
          break;
        }
      }
      const bool limit = state.ord_type == model::OrdType::Limit;
      if (taken == nullptr || !taken->expect_qty || (limit && !taken->expect_limit_px)) {
        return out;
      }
      state.order_qty = std::max(*taken->expect_qty, state.cum);
      leaves = state.order_qty - state.cum;
      if (limit) {
        state.limit = taken->expect_limit_px;
      }
      continue;
    }
    if (s.action != Action::trade) {
      continue;
    }
    const auto q = step_qty(s, leaves);
    if (q <= 0) {
      return not_applicable("nothing_left_to_trade", std::format("step {} trades the rest, which is 0", i));
    }
    if (q > leaves) {
      return not_applicable("quantity_exceeds_order",
                            std::format("step {} trades {} with {} of {} left", i, q, leaves, state.order_qty));
    }
    const auto px = step_px(s, state.limit);
    if (!px) {
      return not_applicable("no_limit_price", std::format("step {} trades at the limit, and the order has none", i));
    }
    if (state.ord_type == model::OrdType::Limit && state.limit) {
      const bool violates = state.side == model::Side::Buy ? px->scaled() > state.limit->scaled()
                                                           : px->scaled() < state.limit->scaled();
      if (violates) {
        return not_applicable(
            "price_violates_limit",
            std::format("step {} trades at {}, {} the {} limit {}", i, px->to_string(),
                        state.side == model::Side::Buy ? "above" : "below", side_name(state.side),
                        state.limit->to_string()));
      }
    }
    const auto step_cost = model::notional(q, *px);
    if (!step_cost || *step_cost > std::numeric_limits<model::Notional>::max() - state.cost) {
      return not_applicable("notional_out_of_range", std::format("step {}: the order's cost would leave the supported range", i));
    }
    state.cost += *step_cost;
    state.cum += q;
    leaves -= q;
    trades += 1;
    if (!model::average_price_6(state.cost, state.cum)) {
      return not_applicable("average_price_out_of_range",
                            std::format("step {}: the average price would leave the supported range", i));
    }
  }
  // Repeats change nothing: the last step that does decides, and only steps
  // that do count for FOK.
  const auto business = std::ranges::count_if(steps, [](const Step &x) { return x.action != Action::repeat_report; });
  const auto last_business = std::ranges::find_if(steps.rbegin(), steps.rend(),
                                                  [](const Step &x) { return x.action != Action::repeat_report; });
  const Action last = last_business == steps.rend() ? Action::repeat_report : last_business->action;
  if (leaves > 0 && last == Action::trade) {
    return not_applicable("order_left_working",
                          std::format("the trades leave {} of {} working with nothing left to do", leaves,
                                      state.order_qty));
  }
  if (from == 0 && (tif == Tif::ioc || tif == Tif::fok)) {
    if (last == Action::hold) {
      return not_applicable("time_in_force_conflict",
                            std::format("hold on an {} order, which cannot stay working", to_string(tif)));
    }
    if (tif == Tif::fok && trades > 0 && !(trades == 1 && leaves == 0 && business == 2)) {
      return not_applicable("time_in_force_conflict",
                            "a FOK order is filled completely in one trade or not at all");
    }
  }
  return out;
}

} // namespace faulthex::serve
