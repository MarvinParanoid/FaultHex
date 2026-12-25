#include "faulthex/serve/config.hpp"

#include <nlohmann/json.hpp>

#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

namespace faulthex::serve {
namespace {

using nlohmann::json;

std::unexpected<ConfigError> bad(std::string parameter, std::string message) {
  return std::unexpected(ConfigError{.parameter = std::move(parameter), .message = std::move(message)});
}

std::string join(std::string_view parent, std::string_view key) {
  return parent.empty() ? std::string{key} : std::format("{}.{}", parent, key);
}

/// An object with exactly these keys: none missing, none unknown.
std::expected<void, ConfigError> exact_keys(const json &object, std::string_view path,
                                            std::initializer_list<std::string_view> keys) {
  if (!object.is_object()) {
    return bad(std::string{path}, "must be an object");
  }
  for (const auto key : keys) {
    if (!object.contains(key)) {
      return bad(join(path, key), "is required");
    }
  }
  for (const auto &[key, value] : object.items()) {
    bool known = false;
    for (const auto k : keys) {
      known = known || k == key;
    }
    if (!known) {
      return bad(join(path, key), "is not a known parameter");
    }
  }
  return {};
}

std::expected<std::string, ConfigError> string_at(const json &value, const std::string &path) {
  if (!value.is_string()) {
    return bad(path, "must be a string");
  }
  return value.get<std::string>();
}

std::expected<bool, ConfigError> bool_at(const json &value, const std::string &path) {
  if (!value.is_boolean()) {
    return bad(path, "must be true or false");
  }
  return value.get<bool>();
}

/// A JSON integer in [lo, hi]. A float -- even 5.0 -- or a numeric string is
/// a type error, not something to convert.
std::expected<std::int64_t, ConfigError> integer_at(const json &value, const std::string &path,
                                                   std::int64_t lo, std::int64_t hi) {
  if (!value.is_number_integer()) {
    return bad(path, "must be an integer");
  }
  if (value.is_number_unsigned()) {
    const auto u = value.get<std::uint64_t>();
    if (u > static_cast<std::uint64_t>(hi)) {
      return bad(path, std::format("must be between {} and {}", lo, hi));
    }
    const auto v = static_cast<std::int64_t>(u);
    if (v < lo) {
      return bad(path, std::format("must be between {} and {}", lo, hi));
    }
    return v;
  }
  const auto v = value.get<std::int64_t>();
  if (v < lo || v > hi) {
    return bad(path, std::format("must be between {} and {}", lo, hi));
  }
  return v;
}

/// A CompID: 1..32 of letters, digits, '_', '-', '.'. Nothing that could
/// break the settings file it is written into, and nothing long enough to be
/// mistaken for anything but a short synthetic name.
std::expected<std::string, ConfigError> comp_id_at(const json &value, const std::string &path) {
  auto text = string_at(value, path);
  if (!text) {
    return text;
  }
  if (text->empty() || text->size() > kMaxCompIdLength) {
    return bad(path, std::format("must be 1 to {} characters", kMaxCompIdLength));
  }
  for (const char c : *text) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                 || c == '_' || c == '-' || c == '.';
    if (!ok) {
      return bad(path, "may contain only letters, digits, '_', '-' and '.'");
    }
  }
  return text;
}

/// A whole quantity written as a decimal string: digits only, no sign, no
/// leading zero, no fraction, no exponent. "1000.0" is refused rather than
/// read as 1000 -- the file says what it means or it is wrong.
std::expected<model::Quantity, ConfigError> quantity_at(const json &value, const std::string &path) {
  auto text = string_at(value, path);
  if (!text) {
    return std::unexpected(text.error());
  }
  if (text->empty()) {
    return bad(path, "must not be empty");
  }
  if (text->size() > 1 && text->front() == '0') {
    return bad(path, std::format("'{}' has a leading zero", *text));
  }
  model::Quantity result = 0;
  for (const char c : *text) {
    if (c < '0' || c > '9') {
      return bad(path, std::format("'{}' is not a whole number written in digits", *text));
    }
    if (result > (kMaxOrderQty - (c - '0')) / 10) {
      return bad(path, std::format("'{}' is above the largest supported {}", *text, kMaxOrderQty));
    }
    result = result * 10 + (c - '0');
  }
  if (result <= 0) {
    return bad(path, "must be positive");
  }
  return result;
}

std::expected<model::Price, ConfigError> price_at(const json &value, const std::string &path) {
  auto text = string_at(value, path);
  if (!text) {
    return std::unexpected(text.error());
  }
  // Price::parse is strict already: digits, an optional point and at most
  // two decimals, nothing else -- no sign, no exponent, no locale. Three
  // decimals is an error, not a rounding.
  const auto parsed = model::Price::parse(*text);
  if (!parsed) {
    return bad(path, parsed.error());
  }
  if (parsed->scaled() <= 0) {
    return bad(path, "must be positive");
  }
  return *parsed;
}

/// A non-empty array of distinct strings, each one of `allowed`.
std::expected<std::vector<std::string>, ConfigError>
choices_at(const json &value, const std::string &path, std::initializer_list<std::string_view> allowed) {
  if (!value.is_array() || value.empty()) {
    return bad(path, "must be a non-empty array");
  }
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (std::size_t i = 0; i < value.size(); ++i) {
    const auto at = std::format("{}[{}]", path, i);
    auto item = string_at(value[i], at);
    if (!item) {
      return std::unexpected(item.error());
    }
    bool known = false;
    for (const auto a : allowed) {
      known = known || a == *item;
    }
    if (!known) {
      std::string list;
      for (const auto a : allowed) {
        list += std::format("{}'{}'", list.empty() ? "" : ", ", a);
      }
      return bad(at, std::format("'{}' is not supported; expected {}", *item, list));
    }
    if (!seen.insert(*item).second) {
      return bad(at, std::format("'{}' is listed twice", *item));
    }
    out.push_back(*item);
  }
  return out;
}

/// Parses with a callback that refuses a key repeated in one object.
/// nlohmann keeps the last value silently, which would let a file say two
/// things and mean one.
std::expected<json, ConfigError> parse_strict(std::string_view text) {
  std::vector<std::set<std::string>> scopes;
  std::string duplicate;
  json::parser_callback_t cb = [&](int, json::parse_event_t event, json &parsed) {
    switch (event) {
    case json::parse_event_t::object_start:
      scopes.emplace_back();
      break;
    case json::parse_event_t::object_end:
      if (!scopes.empty()) {
        scopes.pop_back();
      }
      break;
    case json::parse_event_t::key:
      if (!scopes.empty() && !scopes.back().insert(parsed.get<std::string>()).second
          && duplicate.empty()) {
        duplicate = parsed.get<std::string>();
      }
      break;
    default:
      break;
    }
    return true;
  };
  json document;
  try {
    document = json::parse(text.begin(), text.end(), cb, /*allow_exceptions=*/true,
                           /*ignore_comments=*/false);
  } catch (const json::parse_error &e) {
    return bad("", std::format("not valid JSON (syntax error at byte {})", e.byte));
  }
  if (!duplicate.empty()) {
    return bad(duplicate, "appears more than once in the same object");
  }
  return document;
}


/// The profile block of new-then-fill: accept rules and the fill price.
std::expected<void, ConfigError> parse_new_then_fill(const json &profile, ServeConfig &config) {
  if (auto ok = exact_keys(profile, "profile", {"name", "accept", "fill_price"}); !ok) {
    return std::unexpected(ok.error());
  }
  config.profile.name = std::string{kNewThenFill};
  config.profile.kind = ProfileKind::new_then_fill;
  const json &accept = profile["accept"];
  if (auto ok = exact_keys(accept, "profile.accept", {"sides", "ord_types", "max_qty"}); !ok) {
    return std::unexpected(ok.error());
  }
  const auto sides = choices_at(accept["sides"], "profile.accept.sides", {"buy"});
  if (!sides) {
    return std::unexpected(sides.error());
  }
  config.profile.accept.sides = {model::Side::Buy};
  const auto types =
      choices_at(accept["ord_types"], "profile.accept.ord_types", {"market", "limit"});
  if (!types) {
    return std::unexpected(types.error());
  }
  config.profile.accept.ord_types.clear();
  for (const auto &t : *types) {
    config.profile.accept.ord_types.insert(t == "market" ? model::OrdType::Market
                                                         : model::OrdType::Limit);
  }
  const auto max_qty = quantity_at(accept["max_qty"], "profile.accept.max_qty");
  if (!max_qty) {
    return std::unexpected(max_qty.error());
  }
  config.profile.accept.max_qty = *max_qty;
  const auto fill_price = price_at(profile["fill_price"], "profile.fill_price");
  if (!fill_price) {
    return std::unexpected(fill_price.error());
  }
  config.profile.fill_price = *fill_price;
  // The largest order the profile accepts must have a cost the ledger can
  // hold, or the run would accept an order it then cannot execute.
  if (!model::notional(*max_qty, *fill_price)) {
    return bad("profile.accept.max_qty",
               std::format("max_qty {} at fill_price {} is beyond the supported cost range",
                           *max_qty, fill_price->to_string()));
  }
  return {};
}

/// The profile block of session-only: the planned period, nothing else.
std::expected<void, ConfigError> parse_session_only(const json &profile, ServeConfig &config) {
  if (auto ok = exact_keys(profile, "profile", {"name", "hold_seconds"}); !ok) {
    return std::unexpected(ok.error());
  }
  config.profile.name = std::string{kSessionOnly};
  config.profile.kind = ProfileKind::session_only;
  config.profile.accept = {};
  config.profile.fill_price = {};
  const auto hold = integer_at(profile["hold_seconds"], "profile.hold_seconds", 1, kMaxTimeoutSeconds);
  if (!hold) {
    return std::unexpected(hold.error());
  }
  config.profile.hold = std::chrono::seconds{*hold};
  return {};
}

} // namespace

std::expected<ServeConfig, ConfigError> parse_config(std::string_view text) {
  const auto parsed = parse_strict(text);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  const json &root = *parsed;
  if (auto ok = exact_keys(root, "", {"session", "profile", "timeouts_seconds"}); !ok) {
    return std::unexpected(ok.error());
  }

  ServeConfig config;

  // --- session -----------------------------------------------------------
  const json &session = root["session"];
  if (auto ok = exact_keys(session, "session",
                           {"begin_string", "sender_comp_id", "target_comp_id", "listen_port",
                            "allow_user_defined_fields", "check_latency"});
      !ok) {
    return std::unexpected(ok.error());
  }
  const auto begin = string_at(session["begin_string"], "session.begin_string");
  if (!begin) {
    return std::unexpected(begin.error());
  }
  if (*begin != "FIX.4.4") {
    return bad("session.begin_string", std::format("'{}' is not supported; only FIX.4.4 is", *begin));
  }
  config.session.begin_string = *begin;
  const auto sender = comp_id_at(session["sender_comp_id"], "session.sender_comp_id");
  if (!sender) {
    return std::unexpected(sender.error());
  }
  const auto target = comp_id_at(session["target_comp_id"], "session.target_comp_id");
  if (!target) {
    return std::unexpected(target.error());
  }
  if (*sender == *target) {
    return bad("session.target_comp_id", "must differ from session.sender_comp_id");
  }
  config.session.sender_comp_id = *sender;
  config.session.target_comp_id = *target;
  const auto port = integer_at(session["listen_port"], "session.listen_port", 1, 65'535);
  if (!port) {
    return std::unexpected(port.error());
  }
  config.session.listen_port = static_cast<std::uint16_t>(*port);
  const auto udf = bool_at(session["allow_user_defined_fields"], "session.allow_user_defined_fields");
  if (!udf) {
    return std::unexpected(udf.error());
  }
  config.session.allow_user_defined_fields = *udf;
  const auto latency = bool_at(session["check_latency"], "session.check_latency");
  if (!latency) {
    return std::unexpected(latency.error());
  }
  config.session.check_latency = *latency;

  // --- profile -----------------------------------------------------------
  // The profile's name decides which keys the rest of the file must have:
  // nothing a profile does not use may be required of it, and nothing it
  // does not use is accepted either.
  const json &profile = root["profile"];
  if (!profile.is_object()) {
    return bad("profile", "must be an object");
  }
  if (!profile.contains("name")) {
    return bad("profile.name", "is required");
  }
  const auto name = string_at(profile["name"], "profile.name");
  if (!name) {
    return std::unexpected(name.error());
  }
  if (*name == kNewThenFill) {
    if (auto ok = parse_new_then_fill(profile, config); !ok) {
      return std::unexpected(ok.error());
    }
  } else if (*name == kSessionOnly) {
    if (auto ok = parse_session_only(profile, config); !ok) {
      return std::unexpected(ok.error());
    }
  } else if (*name == kScenario) {
    // Everything the broker does is in the scenario file; here only the name.
    if (auto ok = exact_keys(profile, "profile", {"name"}); !ok) {
      return std::unexpected(ok.error());
    }
    config.profile.name = std::string{kScenario};
    config.profile.kind = ProfileKind::scenario;
    config.profile.accept = {};
    config.profile.fill_price = {};
  } else {
    return bad("profile.name", std::format("'{}' is not a known profile; known profiles are '{}', '{}' and '{}'",
                                           *name, kNewThenFill, kSessionOnly, kScenario));
  }

  // --- timeouts ----------------------------------------------------------
  const bool takes_orders = config.profile.kind == ProfileKind::new_then_fill;
  const bool scenario = config.profile.kind == ProfileKind::scenario;
  const json &timeouts = root["timeouts_seconds"];
  const auto keys_ok = takes_orders ? exact_keys(timeouts, "timeouts_seconds", {"logon", "order", "logout"})
                       : scenario   ? exact_keys(timeouts, "timeouts_seconds", {"logon", "scenario", "logout"})
                                    : exact_keys(timeouts, "timeouts_seconds", {"logon", "logout"});
  if (!keys_ok) {
    return std::unexpected(keys_ok.error());
  }
  std::vector<std::pair<const char *, std::chrono::seconds *>> wanted{
      {"logon", &config.timeouts.logon}, {"logout", &config.timeouts.logout}};
  if (takes_orders) {
    wanted.insert(wanted.begin() + 1, {"order", &config.timeouts.order});
  }
  if (scenario) {
    wanted.insert(wanted.begin() + 1, {"scenario", &config.timeouts.scenario});
  }
  for (const auto &[key, target_field] : wanted) {
    const auto seconds =
        integer_at(timeouts[key], join("timeouts_seconds", key), 1, kMaxTimeoutSeconds);
    if (!seconds) {
      return std::unexpected(seconds.error());
    }
    *target_field = std::chrono::seconds{*seconds};
  }
  return config;
}

std::expected<ServeConfig, ConfigError> load_config(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return bad("", "not a readable file");
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return bad("", "cannot be opened");
  }
  // Bounded: a configuration is a few hundred bytes, and a multi-megabyte
  // file is a mistake, not a configuration.
  constexpr std::size_t kMaxBytes = 64 * 1024;
  std::string text;
  text.resize(kMaxBytes + 1);
  in.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<std::size_t>(in.gcount()));
  if (text.size() > kMaxBytes) {
    return bad("", std::format("larger than {} bytes; not a configuration", kMaxBytes));
  }
  return parse_config(text);
}

std::string normalized_json(const ServeConfig &config) {
  json session{{"begin_string", config.session.begin_string},
               {"sender_comp_id", config.session.sender_comp_id},
               {"target_comp_id", config.session.target_comp_id},
               {"listen_port", config.session.listen_port},
               {"allow_user_defined_fields", config.session.allow_user_defined_fields},
               {"check_latency", config.session.check_latency}};
  if (config.profile.kind == ProfileKind::scenario) {
    const json out{{"session", session},
                   {"profile", {{"name", config.profile.name}}},
                   {"timeouts_seconds",
                    {{"logon", config.timeouts.logon.count()},
                     {"scenario", config.timeouts.scenario.count()},
                     {"logout", config.timeouts.logout.count()}}}};
    return out.dump(2);
  }
  if (config.profile.kind == ProfileKind::session_only) {
    const json out{
        {"session", session},
        {"profile", {{"name", config.profile.name}, {"hold_seconds", config.profile.hold.count()}}},
        {"timeouts_seconds",
         {{"logon", config.timeouts.logon.count()}, {"logout", config.timeouts.logout.count()}}}};
    return out.dump(2);
  }
  json sides = json::array();
  for (const auto side : config.profile.accept.sides) {
    if (side == model::Side::Buy) {
      sides.push_back("buy");
    }
  }
  json types = json::array();
  for (const auto type : config.profile.accept.ord_types) {
    types.push_back(type == model::OrdType::Market ? "market" : "limit");
  }
  const json out{
      {"session", session},
      {"profile",
       {{"name", config.profile.name},
        {"accept",
         {{"sides", sides},
          {"ord_types", types},
          {"max_qty", std::to_string(config.profile.accept.max_qty)}}},
        {"fill_price", config.profile.fill_price.to_string()}}},
      {"timeouts_seconds",
       {{"logon", config.timeouts.logon.count()},
        {"order", config.timeouts.order.count()},
        {"logout", config.timeouts.logout.count()}}}};
  return out.dump(2);
}

} // namespace faulthex::serve
