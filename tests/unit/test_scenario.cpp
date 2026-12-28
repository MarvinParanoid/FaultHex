// M1.1 -- loading and statically validating faulthex.scenario/1.
//
// Golden files in tests/data/scenarios: every valid one loads with no
// error; every invalid one fails at the JSON path the contract names, and a
// diagnostic never repeats a value it was not given to show.

#include "faulthex/serve/scenario.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

using faulthex::serve::Action;
using faulthex::serve::Diagnostic;
using faulthex::serve::load_scenario;
using faulthex::serve::LoadResult;
using faulthex::serve::normalized_json;
using faulthex::serve::parse_scenario;
using faulthex::serve::ScenarioLimits;
using faulthex::serve::sha256_hex;

namespace {

std::filesystem::path data(std::string_view name) {
  return std::filesystem::path{FAULTHEX_SOURCE_DIR} / "tests" / "data" / "scenarios" / name;
}

bool has(const LoadResult &r, Diagnostic::Severity severity, std::string_view path) {
  return std::ranges::any_of(r.diagnostics,
                             [&](const Diagnostic &d) { return d.severity == severity && d.path == path; });
}

std::string dump(const LoadResult &r) {
  std::string out;
  for (const auto &d : r.diagnostics) {
    out += faulthex::serve::format_diagnostic("x", d) + "\n";
  }
  return out;
}

constexpr auto kError = Diagnostic::Severity::error;
constexpr auto kWarning = Diagnostic::Severity::warning;

} // namespace

TEST_CASE("sha256 matches the FIPS 180-4 examples", "[m1.1][scenario]") {
  CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
        == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  CHECK(sha256_hex(std::string(1'000'000, 'a'))
        == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("every golden valid scenario loads without error", "[m1.1][scenario]") {
  for (const auto &entry : std::filesystem::directory_iterator(data("valid"))) {
    const auto loaded = load_scenario(entry.path());
    INFO(entry.path().filename().string() << "\n" << dump(loaded.result));
    CHECK_FALSE(loaded.io_error);
    CHECK(loaded.result.ok());
    CHECK(loaded.result.errors() == 0);
    REQUIRE(loaded.result.scenario.has_value());
    CHECK(loaded.result.scenario->sha256.size() == 64);
    // The normalized form reloads to the same scenario.
    const auto again = parse_scenario(normalized_json(*loaded.result.scenario));
    INFO(dump(again));
    REQUIRE(again.ok());
    auto expected = *loaded.result.scenario;
    expected.sha256.clear();
    CHECK(*again.scenario == expected);
  }
}

TEST_CASE("S03 is understood as written", "[m1.1][scenario]") {
  const auto loaded = load_scenario(data("valid/S03-new-partial-filled.json"));
  REQUIRE(loaded.result.ok());
  const auto &s = *loaded.result.scenario;
  REQUIRE(s.orders.size() == 1);
  const auto &steps = s.orders[0].steps;
  REQUIRE(steps.size() == 3);
  CHECK(steps[0].action == Action::ack);
  CHECK(steps[1].action == Action::trade);
  CHECK(steps[1].qty == 40);
  CHECK(steps[1].px.to_string() == "100.00");
  CHECK(steps[1].after_ms == 500);
  CHECK(steps[2].rest);
  CHECK(steps[2].px.to_string() == "101.00");
}

TEST_CASE("each golden invalid scenario fails where the contract says", "[m1.1][scenario]") {
  struct Case {
    const char *file;
    Diagnostic::Severity severity;
    const char *path;
  };
  const std::vector<Case> cases{
      {"X01-unknown-key.json", kError, "$.orders[0].steps[1].trade.price"},
      {"X02-overfill.json", kError, "$.orders[0].steps[2].trade.qty"},
      {"X03-trade-after-cancel.json", kError, "$.orders[0].steps[2]"},
      {"X04-numbers-as-json-numbers.json", kError, "$.orders[0].match.qty"},
      {"X05-unbounded-expect.json", kError, "$.orders[0].steps[1].expect.within_ms"}, // M1.2: expect exists; unbounded is the error
      {"X06-ambiguous-binding-warning.json", kWarning, "$.orders[1]"},
      {"X07-trade-before-ack.json", kError, "$.orders[0].steps[0]"},
      {"X08-duplicate-key.json", kError, "$.name"},
  };
  for (const auto &c : cases) {
    const auto file = data("invalid") / c.file;
    const auto loaded = load_scenario(file);
    INFO(file.string() << "\n" << dump(loaded.result));
    CHECK(has(loaded.result, c.severity, c.path));
    if (c.severity == kWarning) {
      CHECK(loaded.result.ok()); // a warning alone does not refuse the scenario
    } else {
      CHECK_FALSE(loaded.result.ok());
    }
  }
}

TEST_CASE("a future action is not supported, and no version is promised", "[m1.1][scenario]") {
  const auto loaded = load_scenario(data("invalid/X05-unbounded-expect.json"));
  const auto text = dump(loaded.result);
  INFO(text);
  CHECK(text.find("not supported") != std::string::npos);
  CHECK(text.find("M1.") == std::string::npos);
}

TEST_CASE("an unknown key's value is never shown", "[m1.1][scenario]") {
  const auto r = parse_scenario(R"({"schema":"faulthex.scenario/1","name":"n","orders":[
    {"id":"o1","steps":[{"ack":{}}],"secret_key":"PRIVATE-MARKER-42"}]})");
  INFO(dump(r));
  CHECK_FALSE(r.ok());
  CHECK(dump(r).find("PRIVATE-MARKER-42") == std::string::npos);
}

TEST_CASE("syntax errors give a position", "[m1.1][scenario]") {
  const auto r = parse_scenario("{\"schema\": \"faulthex.scenario/1\",\n \"name\": }");
  INFO(dump(r));
  REQUIRE_FALSE(r.ok());
  CHECK(dump(r).find("line") != std::string::npos);
}

TEST_CASE("a scenario timeout too short for one script is an error, not for independent scripts", "[m1.1][scenario]") {
  const std::string text = R"({"schema":"faulthex.scenario/1","name":"t","orders":[
    {"id":"a","match":{"side":"buy"},"steps":[{"ack":{}},{"trade":{"qty":"rest","px":"1.00"},"after_ms":40000}]},
    {"id":"b","match":{"side":"sell"},"steps":[{"ack":{}},{"trade":{"qty":"rest","px":"1.00"},"after_ms":40000}]}]})";
  // Per script 40 s plus the end window; the two scripts run independently.
  const auto fits = parse_scenario(text, ScenarioLimits{.scenario_timeout_seconds = 60});
  INFO(dump(fits));
  CHECK(fits.ok());
  const auto too_short = parse_scenario(text, ScenarioLimits{.scenario_timeout_seconds = 30});
  INFO(dump(too_short));
  CHECK_FALSE(too_short.ok());
}

TEST_CASE("the size bound is enforced before parsing", "[m1.1][scenario]") {
  const std::string big(faulthex::serve::kMaxScenarioBytes + 1, ' ');
  const auto r = parse_scenario(big);
  CHECK_FALSE(r.ok());
  CHECK(has(r, kError, "$"));
}

// M1.2: the interactive steps are checked before the run (O2). Each case is
// one rule; the path says where the scenario is wrong.
TEST_CASE("interactive steps: what the validator refuses", "[m1.2][scenario]") {
  struct Case {
    const char *name;
    const char *steps;
    Diagnostic::Severity severity;
    const char *path;
  };
  const auto doc = [](std::string_view steps, std::string_view match = R"({"qty":"100"})") {
    return std::format(R"({{"schema":"faulthex.scenario/1","name":"n","orders":[{{"id":"o1","match":{},"steps":[{}]}}]}})",
                       match, steps);
  };
  const std::vector<Case> cases{
      {"X09 expect without request", R"({"ack":{}},{"expect":{"within_ms":1000}},{"accept_cancel":{}})", kError,
       "$.orders[0].steps[1].expect.request"},
      {"X10 within_ms zero", R"({"ack":{}},{"expect":{"request":"cancel","within_ms":0}},{"accept_cancel":{}})", kError,
       "$.orders[0].steps[1].expect.within_ms"},
      {"X11 within_ms too long",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":600001}},{"accept_cancel":{}})", kError,
       "$.orders[0].steps[1].expect.within_ms"},
      {"X12 qty on a cancel expect",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000,"qty":"50"}},{"accept_cancel":{}})", kError,
       "$.orders[0].steps[1].expect.qty"},
      {"X13 answer without expect", R"({"ack":{}},{"pending_cancel":{}},{"accept_cancel":{}})", kError,
       "$.orders[0].steps[1]"},
      {"X14 answer of the other kind",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_replace":{}})", kError,
       "$.orders[0].steps[2]"},
      {"X15 expect never answered", R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}})", kError,
       "$.orders[0].steps"},
      {"X16 two open expects",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})",
       kError, "$.orders[0].steps[2]"},
      {"X17 pending twice",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"pending_cancel":{}},{"pending_cancel":{}},{"accept_cancel":{}})",
       kError, "$.orders[0].steps[3]"},
      {"X18 venue cancel over an open request",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"cancel":{}})", kError,
       "$.orders[0].steps[2]"},
      {"X19 trade after accept_cancel",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}},{"trade":{"qty":"rest","px":"limit"}})",
       kError, "$.orders[0].steps[3]"},
      {"X20 refusal after a fill that is not too_late",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"pending_cancel":{}},{"trade":{"qty":"rest","px":"limit"}},{"reject_cancel":{"reason":"broker_option"}})",
       kError, "$.orders[0].steps[4].reject_cancel.reason"},
      {"X21 accept after the order filled",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"pending_cancel":{}},{"trade":{"qty":"rest","px":"limit"}},{"accept_cancel":{}})",
       kError, "$.orders[0].steps[4]"},
      {"X22 unknown refusal reason",
       R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"reject_cancel":{"reason":"unknown_order"}},{"hold":{}})",
       kError, "$.orders[0].steps[2].reject_cancel.reason"},
      {"X23 numeric trade after an unpinned replace",
       R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000}},{"accept_replace":{}},{"trade":{"qty":"10","px":"limit"}},{"hold":{}})",
       kWarning, "$.orders[0].steps[3].trade.qty"},
      {"X24 trades above a pinned replace",
       R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000,"qty":"50"}},{"accept_replace":{}},{"trade":{"qty":"60","px":"limit"}},{"hold":{}})",
       kError, "$.orders[0].steps[3].trade.qty"},
  };
  for (const auto &c : cases) {
    const auto r = parse_scenario(doc(c.steps));
    INFO(c.name << "\n" << dump(r));
    CHECK(has(r, c.severity, c.path));
    if (c.severity == kError) {
      CHECK_FALSE(r.ok());
    } else {
      CHECK(r.ok());
    }
  }
  // An expect on an IOC script, and a limit price on a market one.
  const auto ioc = parse_scenario(doc(R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})",
                                      R"({"qty":"100","tif":"ioc"})"));
  INFO(dump(ioc));
  CHECK(has(ioc, kError, "$.orders[0].steps[1]"));
  const auto market = parse_scenario(
      doc(R"({"ack":{}},{"expect":{"request":"replace","within_ms":1000,"qty":"80","limit_px":"10.00"}},{"accept_replace":{}},{"trade":{"qty":"rest","px":"10.00"}})",
          R"({"qty":"100","ord_type":"market"})"));
  INFO(dump(market));
  CHECK(has(market, kError, "$.orders[0].steps[1].expect.limit_px"));
}

TEST_CASE("interactive steps: a pinned replace is walked before the run", "[m1.2][scenario]") {
  // Pinned: the trade after the replace is checked against the new qty.
  const auto pinned = parse_scenario(R"({"schema":"faulthex.scenario/1","name":"n","orders":[{"id":"o1",
    "match":{"qty":"100","ord_type":"limit","limit_px":"100.00"},"steps":[{"ack":{}},
    {"expect":{"request":"replace","within_ms":1000,"qty":"80","limit_px":"101.00"}},{"pending_replace":{}},
    {"accept_replace":{}},{"trade":{"qty":"rest","px":"limit"}}]}]})");
  INFO(dump(pinned));
  CHECK(pinned.ok());
}

// ---------------------------------------------------------------------------
// REL-B.1 W02 -- an empty observation window with the broker's Logout
// ---------------------------------------------------------------------------

namespace {

/// The W02 warnings of a load: there is one, on `$.end`, or none.
std::size_t empty_window_warnings(const LoadResult &r) {
  return static_cast<std::size_t>(std::ranges::count_if(r.diagnostics, [](const Diagnostic &d) {
    return d.severity == kWarning && d.path == "$.end"
        && d.message.starts_with("after_last_step_ms is 0 and logout is broker");
  }));
}

std::string with_end(std::string_view end, std::string_view steps = R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}})",
                     std::string_view more_scripts = "") {
  return std::format(R"({{"schema":"faulthex.scenario/1","name":"w02","orders":[
    {{"id":"o1","match":{{"side":"buy"}},"steps":[{}]}}{}]{}}})",
                     steps, more_scripts, end.empty() ? "" : std::format(R"(,"end":{})", end));
}

} // namespace

TEST_CASE("W02: an explicit 0 with the broker's Logout is warned about, once", "[relb1][w02][scenario]") {
  for (const auto *end : {R"({"after_last_step_ms":0,"logout":"broker"})", R"({"after_last_step_ms":0})"}) {
    CAPTURE(end);
    const auto r = parse_scenario(with_end(end));
    INFO(dump(r));
    CHECK(r.ok()); // valid: a warning alone refuses nothing
    CHECK(r.errors() == 0);
    CHECK(empty_window_warnings(r) == 1);
    CHECK(r.warnings() == 1);
    const auto &d = *std::ranges::find_if(r.diagnostics, [](const Diagnostic &x) { return x.path == "$.end"; });
    CHECK(d.message.find("may not be observed") != std::string::npos);
    CHECK(d.hint.find("await_initiator") != std::string::npos);
  }
}

TEST_CASE("W02: no warning without both an explicit 0 and the broker's Logout", "[relb1][w02][scenario]") {
  for (const auto *end : {R"({"after_last_step_ms":0,"logout":"await_initiator"})", // V02, fast-ci's choice
                          R"({"after_last_step_ms":1,"logout":"broker"})",          // V03
                          R"({"after_last_step_ms":200})",                          // V03, default Logout
                          R"({"after_last_step_ms":1,"logout":"await_initiator"})", // V04
                          R"({"logout":"broker"})",                                 // V05: the default window
                          R"({})", ""}) {
    CAPTURE(end);
    const auto r = parse_scenario(with_end(end));
    INFO(dump(r));
    CHECK(r.ok());
    CHECK(r.warnings() == 0);
  }
}

TEST_CASE("W02: an invalid end is an error, not also the warning", "[relb1][w02][scenario]") {
  for (const auto *end : {R"({"after_last_step_ms":-1,"logout":"broker"})", // V11
                          R"({"after_last_step_ms":0,"logout":"later"})",
                          R"({"after_last_step_ms":"0","logout":"broker"})"}) {
    CAPTURE(end);
    const auto r = parse_scenario(with_end(end));
    INFO(dump(r));
    CHECK_FALSE(r.ok());
    CHECK(empty_window_warnings(r) == 0);
  }
}

TEST_CASE("W02: one warning per scenario, whatever its steps and scripts", "[relb1][w02][scenario]") {
  const auto *end = R"({"after_last_step_ms":0,"logout":"broker"})";
  const std::vector<std::string> texts{
      with_end(end, R"({"ack":{}},{"hold":{}})"),                                                            // V08
      with_end(end, R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"accept_cancel":{}})"),  // V09
      with_end(end, R"({"ack":{}},{"trade":{"qty":"40","px":"1.00"},"label":"f"},{"repeat_report":{"step":"f"}},{"trade":{"qty":"rest","px":"1.00"}})"), // V10
      with_end(end, R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}})",
               R"(,{"id":"o2","match":{"side":"sell"},"steps":[{"ack":{}},{"trade":{"qty":"rest","px":"1.00"}}]})"), // V12
  };
  for (const auto &text : texts) {
    CAPTURE(text);
    const auto r = parse_scenario(text);
    INFO(dump(r));
    CHECK(r.ok());
    CHECK(empty_window_warnings(r) == 1);
    // V13: loading it again says the same, once.
    CHECK(empty_window_warnings(parse_scenario(text)) == 1);
  }
}

TEST_CASE("W02: no shipped scenario is warned about", "[relb1][w02][scenario]") {
  const auto dir = std::filesystem::path{FAULTHEX_SOURCE_DIR} / "examples" / "scenarios";
  std::size_t n = 0;
  for (const auto &entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().filename() == "serve-scenario.json") {
      continue; // the configuration, not a scenario
    }
    ++n;
    const auto loaded = load_scenario(entry.path());
    INFO(entry.path().filename().string() << "\n" << dump(loaded.result));
    CHECK(loaded.result.ok());
    CHECK(empty_window_warnings(loaded.result) == 0);
  }
  CHECK(n == 22);
}
