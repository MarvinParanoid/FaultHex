// P1.1 -- the serve configuration file: strict, exact, and checked before
// anything listens. Every refusal names the parameter it is about.

#include "faulthex/serve/config.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

using faulthex::serve::ConfigError;
using faulthex::serve::load_config;
using faulthex::serve::normalized_json;
using faulthex::serve::parse_config;
using nlohmann::json;

namespace {

json example() {
  return json::parse(R"({
    "session": {
      "begin_string": "FIX.4.4",
      "sender_comp_id": "SIM_BROKER",
      "target_comp_id": "SIM_INITIATOR",
      "listen_port": 19876,
      "allow_user_defined_fields": true,
      "check_latency": true
    },
    "profile": {
      "name": "new-then-fill",
      "accept": {"sides": ["buy"], "ord_types": ["market", "limit"], "max_qty": "1000"},
      "fill_price": "100.00"
    },
    "timeouts_seconds": {"logon": 600, "order": 600, "logout": 60}
  })");
}

/// Parses a variant of the example and returns the error it must produce.
ConfigError refusal(const json &document) {
  const auto parsed = parse_config(document.dump());
  REQUIRE_FALSE(parsed.has_value());
  return parsed.error();
}

} // namespace

TEST_CASE("the example configuration is accepted as written", "[serve][config][p1.1]") {
  const auto config = parse_config(example().dump());
  REQUIRE(config.has_value());
  CHECK(config->session.begin_string == "FIX.4.4");
  CHECK(config->session.sender_comp_id == "SIM_BROKER");
  CHECK(config->session.target_comp_id == "SIM_INITIATOR");
  CHECK(config->session.listen_port == 19876);
  CHECK(config->session.allow_user_defined_fields);
  CHECK(config->session.check_latency);
  CHECK(config->profile.name == "new-then-fill");
  CHECK(config->profile.accept.max_qty == 1000);
  CHECK(config->profile.accept.ord_types.size() == 2);
  CHECK(config->profile.fill_price.to_string() == "100.00");
  CHECK(config->timeouts.logon.count() == 600);
  CHECK(config->timeouts.order.count() == 600);
  CHECK(config->timeouts.logout.count() == 60);
}

TEST_CASE("the shipped example file is the agreed example", "[serve][config][p1.1]") {
  const std::filesystem::path file =
      std::filesystem::path{FAULTHEX_SOURCE_DIR} / "examples" / "serve" / "new-then-fill.json";
  const auto config = load_config(file);
  REQUIRE(config.has_value());
  CHECK(json::parse(normalized_json(*config)) == example());
}

TEST_CASE("the normalized configuration is canonical and round-trips", "[serve][config][p1.1]") {
  auto document = example();
  document["profile"]["fill_price"] = "100.5"; // one decimal place
  const auto config = parse_config(document.dump());
  REQUIRE(config.has_value());
  const auto normalized = json::parse(normalized_json(*config));
  CHECK(normalized["profile"]["fill_price"] == "100.50");
  CHECK(normalized["profile"]["accept"]["max_qty"] == "1000");
  // What was recorded parses back to the same thing.
  const auto again = parse_config(normalized.dump());
  REQUIRE(again.has_value());
  CHECK(normalized_json(*again) == normalized_json(*config));
}

TEST_CASE("unknown, missing and repeated parameters are refused by name",
          "[serve][config][p1.1]") {
  SECTION("an unknown key at any level") {
    auto top = example();
    top["acknowledge"] = true;
    CHECK(refusal(top).parameter == "acknowledge");

    auto nested = example();
    nested["session"]["listen_address"] = "0.0.0.0";
    CHECK(refusal(nested).parameter == "session.listen_address");

    auto deep = example();
    deep["profile"]["accept"]["sell_short"] = true;
    CHECK(refusal(deep).parameter == "profile.accept.sell_short");
  }

  SECTION("a missing required key") {
    const auto key = GENERATE(as<std::string>{}, "session/listen_port", "session/sender_comp_id",
                              "profile/fill_price", "profile/accept/max_qty",
                              "timeouts_seconds/logout");
    CAPTURE(key);
    auto document = example();
    const json::json_pointer pointer{"/" + key};
    document[pointer.parent_pointer()].erase(pointer.back());
    std::string dotted = key;
    std::ranges::replace(dotted, '/', '.');
    const auto error = refusal(document);
    CHECK(error.parameter == dotted);
    CHECK(error.message == "is required");
  }

  SECTION("a missing section") {
    auto document = example();
    document.erase("timeouts_seconds");
    CHECK(refusal(document).parameter == "timeouts_seconds");
  }

  SECTION("a key that appears twice in one object") {
    const std::string text = R"({"session": {"begin_string": "FIX.4.4", "begin_string": "FIX.4.2"}})";
    const auto parsed = parse_config(text);
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().parameter == "begin_string");
  }
}

TEST_CASE("malformed documents are refused", "[serve][config][p1.1]") {
  const auto text = GENERATE(as<std::string>{}, "", "{", "[]", "null", "42", "{\"session\": }",
                             "{} trailing", "// comment\n{}");
  CAPTURE(text);
  CHECK_FALSE(parse_config(text).has_value());
}

TEST_CASE("every value has exactly one type", "[serve][config][p1.1]") {
  struct Case {
    const char *pointer;
    json value;
  };
  const auto c = GENERATE(
      Case{"/session/listen_port", "19876"},     // a numeric string
      Case{"/session/listen_port", 19876.0},     // a float, even a whole one
      Case{"/session/listen_port", 0.0},
      Case{"/session/listen_port", "0"},
      Case{"/session/listen_port", true},
      Case{"/session/listen_port", false},
      Case{"/session/listen_port", nullptr},
      Case{"/session/allow_user_defined_fields", "true"},
      Case{"/session/allow_user_defined_fields", 1},
      Case{"/session/check_latency", nullptr},
      Case{"/session/sender_comp_id", 42},
      Case{"/profile/fill_price", 100.00},       // decimals are strings
      Case{"/profile/accept/max_qty", 1000},     // so are quantities
      Case{"/profile/accept/sides", "buy"},      // a list, not a string
      Case{"/profile/accept", json::array()},
      Case{"/timeouts_seconds/logon", "600"},
      Case{"/timeouts_seconds/order", 1.5});
  CAPTURE(c.pointer, c.value.dump());
  auto document = example();
  document[json::json_pointer{c.pointer}] = c.value;
  const auto error = refusal(document);
  std::string dotted = std::string{c.pointer}.substr(1);
  std::ranges::replace(dotted, '/', '.');
  CHECK(error.parameter == dotted);
}

TEST_CASE("values out of range are refused, not clamped", "[serve][config][p1.1]") {
  struct Case {
    const char *pointer;
    json value;
  };
  const auto c = GENERATE(
      Case{"/session/begin_string", "FIX.4.2"},
      Case{"/session/begin_string", "FIXT.1.1"},
      Case{"/session/listen_port", 65536},
      Case{"/session/listen_port", -1},
      Case{"/session/listen_port", 18446744073709551615ULL},
      Case{"/session/sender_comp_id", ""},
      Case{"/session/sender_comp_id", "SIM BROKER"},
      Case{"/session/sender_comp_id", "SIM\x01" "BROKER"},
      Case{"/session/sender_comp_id", "A_NAME_LONGER_THAN_THIRTY_TWO_CHARS"},
      Case{"/session/target_comp_id", "SIM_BROKER"}, // same as the sender
      Case{"/profile/name", "fill-then-new"},
      Case{"/profile/accept/sides", json::array()},
      Case{"/profile/accept/sides", json::array({"sell"})},
      Case{"/profile/accept/sides", json::array({"buy", "buy"})},
      Case{"/profile/accept/ord_types", json::array({"stop"})},
      Case{"/profile/accept/ord_types", json::array({"market", "market"})},
      Case{"/profile/accept/max_qty", "0"},
      Case{"/profile/accept/max_qty", "-5"},
      Case{"/profile/accept/max_qty", "+5"},
      Case{"/profile/accept/max_qty", "1000.0"}, // no decimal quantities
      Case{"/profile/accept/max_qty", "1e3"},
      Case{"/profile/accept/max_qty", "0100"},
      Case{"/profile/accept/max_qty", " 100"},
      Case{"/profile/accept/max_qty", "99999999999999999999999"},
      Case{"/profile/accept/max_qty", "1000000000001"},
      Case{"/profile/fill_price", "0"},
      Case{"/profile/fill_price", "0.00"},
      Case{"/profile/fill_price", "-1.00"},
      Case{"/profile/fill_price", "100.001"}, // never rounded away silently
      Case{"/profile/fill_price", "100,00"},  // no locale
      Case{"/profile/fill_price", "1e2"},
      Case{"/profile/fill_price", ""},
      Case{"/timeouts_seconds/logon", 0},
      Case{"/timeouts_seconds/order", -1},
      Case{"/timeouts_seconds/logout", 86401});
  CAPTURE(c.pointer, c.value.dump());
  auto document = example();
  document[json::json_pointer{c.pointer}] = c.value;
  const auto error = refusal(document);
  std::string dotted = std::string{c.pointer}.substr(1);
  std::ranges::replace(dotted, '/', '.');
  if (std::string{c.pointer} == "/session/target_comp_id") {
    CHECK(error.parameter == "session.target_comp_id");
  } else {
    // An element of a list is named with its index: "profile.accept.sides[0]".
    CHECK(error.parameter.starts_with(dotted));
  }
  CHECK_FALSE(error.message.empty());
}

TEST_CASE("the boundaries themselves are accepted", "[serve][config][p1.1]") {
  auto document = example();
  document["session"]["listen_port"] = 65535;
  document["profile"]["accept"]["max_qty"] = "1000000000000";
  document["profile"]["fill_price"] = "0.01";
  document["profile"]["accept"]["ord_types"] = json::array({"limit"});
  document["timeouts_seconds"]["logon"] = 1;
  document["timeouts_seconds"]["logout"] = 86400;
  document["session"]["sender_comp_id"] = std::string(32, 'S');
  const auto config = parse_config(document.dump());
  REQUIRE(config.has_value());
  CHECK(config->session.listen_port == 65535);
  CHECK(config->profile.accept.max_qty == 1'000'000'000'000);
  CHECK(config->profile.accept.ord_types.size() == 1);
}

TEST_CASE("listen_port 0 asks for any free port, in every profile", "[serve][config][m1.2]") {
  auto document = example();
  document["session"]["listen_port"] = 0;
  SECTION("new-then-fill") {}
  SECTION("session-only") {
    document["profile"] = {{"name", "session-only"}, {"hold_seconds", 1}};
    document["timeouts_seconds"].erase("order");
  }
  SECTION("scenario") {
    document["profile"] = {{"name", "scenario"}};
    document["timeouts_seconds"].erase("order");
    document["timeouts_seconds"]["scenario"] = 5;
  }
  const auto config = parse_config(document.dump());
  REQUIRE(config.has_value());
  CHECK(config->session.listen_port == 0);
}

TEST_CASE("a max_qty whose cost the ledger cannot hold is refused", "[serve][config][p1.1]") {
  auto document = example();
  document["profile"]["accept"]["max_qty"] = "1000000000000";
  document["profile"]["fill_price"] = "999999999.99";
  const auto error = refusal(document);
  CHECK(error.parameter == "profile.accept.max_qty");
}

TEST_CASE("a file that cannot be read is a configuration error", "[serve][config][p1.1]") {
  const auto missing = load_config("/nonexistent/faulthex/serve.json");
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().parameter.empty());

  const auto directory = load_config(std::filesystem::temp_directory_path());
  REQUIRE_FALSE(directory.has_value());
}

// ---------------------------------------------------------------------------
// P1.1.1: the session-only profile
// ---------------------------------------------------------------------------

namespace {

json session_only() {
  auto document = example();
  document["profile"] = json{{"name", "session-only"}, {"hold_seconds", 30}};
  document["timeouts_seconds"] = json{{"logon", 600}, {"logout", 10}};
  return document;
}

} // namespace

TEST_CASE("session-only: the profile needs no order parameters", "[serve][config][p1.1.1]") {
  const auto config = parse_config(session_only().dump());
  REQUIRE(config.has_value());
  CHECK(config->profile.name == "session-only");
  CHECK(config->profile.kind == faulthex::serve::ProfileKind::session_only);
  CHECK(config->profile.hold.count() == 30);
  CHECK(config->timeouts.logon.count() == 600);
  CHECK(config->timeouts.logout.count() == 10);
  CHECK(config->timeouts.order.count() == 0);
  // Recorded in its own shape, and it parses back to the same thing.
  const auto normalized = json::parse(normalized_json(*config));
  CHECK(normalized == session_only());
  const auto again = parse_config(normalized.dump());
  REQUIRE(again.has_value());
  CHECK(normalized_json(*again) == normalized_json(*config));
}

TEST_CASE("session-only: the shipped example is accepted", "[serve][config][p1.1.1]") {
  const std::filesystem::path file =
      std::filesystem::path{FAULTHEX_SOURCE_DIR} / "examples" / "serve" / "session-only.json";
  const auto config = load_config(file);
  REQUIRE(config.has_value());
  CHECK(config->profile.kind == faulthex::serve::ProfileKind::session_only);
}

TEST_CASE("session-only: parameters of the other profile are unknown here, and none is missing",
          "[serve][config][p1.1.1]") {
  struct Case {
    const char *name;
    json document;
    const char *parameter;
    const char *message;
  };
  auto with_order = session_only();
  with_order["timeouts_seconds"]["order"] = 600;
  auto with_accept = session_only();
  with_accept["profile"]["accept"] = example()["profile"]["accept"];
  auto with_price = session_only();
  with_price["profile"]["fill_price"] = "100.00";
  auto no_hold = session_only();
  no_hold["profile"].erase("hold_seconds");
  auto no_logout = session_only();
  no_logout["timeouts_seconds"].erase("logout");
  auto hold_in_other = example();
  hold_in_other["profile"]["hold_seconds"] = 30;
  for (const auto &c : {Case{"order timeout", with_order, "timeouts_seconds.order", "is not a known parameter"},
                        Case{"accept rules", with_accept, "profile.accept", "is not a known parameter"},
                        Case{"fill price", with_price, "profile.fill_price", "is not a known parameter"},
                        Case{"no hold", no_hold, "profile.hold_seconds", "is required"},
                        Case{"no logout", no_logout, "timeouts_seconds.logout", "is required"},
                        Case{"hold in new-then-fill", hold_in_other, "profile.hold_seconds",
                             "is not a known parameter"}}) {
    CAPTURE(c.name);
    const auto error = refusal(c.document);
    CHECK(error.parameter == c.parameter);
    CHECK(error.message == c.message);
  }
}

TEST_CASE("session-only: hold_seconds is a bounded integer", "[serve][config][p1.1.1]") {
  for (const auto &value : {json(0), json(-1), json(86'401), json(9'223'372'036'854'775'807LL),
                            json(18'446'744'073'709'551'615ULL)}) {
    CAPTURE(value);
    auto document = session_only();
    document["profile"]["hold_seconds"] = value;
    const auto error = refusal(document);
    CHECK(error.parameter == "profile.hold_seconds");
    CHECK(error.message == "must be between 1 and 86400");
  }
  for (const auto &value : {json(30.0), json("30"), json(true), json(nullptr)}) {
    CAPTURE(value);
    auto document = session_only();
    document["profile"]["hold_seconds"] = value;
    const auto error = refusal(document);
    CHECK(error.parameter == "profile.hold_seconds");
    CHECK(error.message == "must be an integer");
  }
  for (const auto value : {1, 86'400}) {
    auto document = session_only();
    document["profile"]["hold_seconds"] = value;
    document["timeouts_seconds"]["logout"] = value;
    const auto config = parse_config(document.dump());
    REQUIRE(config.has_value());
    CHECK(config->profile.hold.count() == value);
  }
}

TEST_CASE("an unknown profile names both profiles", "[serve][config][p1.1.1]") {
  auto document = example();
  document["profile"]["name"] = "partial-fill";
  const auto error = refusal(document);
  CHECK(error.parameter == "profile.name");
  CHECK(error.message.find("'new-then-fill'") != std::string::npos);
  CHECK(error.message.find("'session-only'") != std::string::npos);
}
