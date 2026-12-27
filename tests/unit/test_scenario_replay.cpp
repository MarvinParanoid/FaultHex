// M1.3: repeat_report in faulthex.scenario/1, checked before the run, and the
// decision of what became of one repeat (repeat_outcome), branch by branch.

#include "faulthex/serve/replay.hpp"
#include "faulthex/serve/scenario.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <vector>

using faulthex::serve::Action;
using faulthex::serve::Diagnostic;
using faulthex::serve::LoadResult;
using faulthex::serve::normalized_json;
using faulthex::serve::parse_scenario;
using faulthex::serve::ScenarioLimits;

namespace {

std::string doc(std::string_view steps, std::string_view match = R"({"qty":"100"})") {
  return std::format(R"({{"schema":"faulthex.scenario/1","name":"n","orders":[{{"id":"o1","match":{},"steps":[{}]}}]}})",
                     match, steps);
}

std::string dump(const LoadResult &r) {
  std::string out;
  for (const auto &d : r.diagnostics) {
    out += faulthex::serve::format_diagnostic("x", d) + "\n";
  }
  return out;
}

const Diagnostic *error_at(const LoadResult &r, std::string_view path) {
  const auto found = std::ranges::find_if(r.diagnostics, [&](const Diagnostic &d) {
    return d.severity == Diagnostic::Severity::error && d.path == path;
  });
  return found == r.diagnostics.end() ? nullptr : &*found;
}

} // namespace

TEST_CASE("repeat_report: what the validator accepts", "[m1.3][scenario]") {
  struct Case {
    const char *name;
    std::string text;
  };
  const std::vector<Case> cases{
      {"a partial fill repeated", doc(R"({"ack":{}},{"trade":{"qty":"40","px":"1.00"},"label":"f"},
          {"repeat_report":{"step":"f"},"after_ms":100},{"trade":{"qty":"rest","px":"1.00"}})")},
      {"poss_resend true and false", doc(R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n","poss_resend":true}},
          {"repeat_report":{"step":"n","poss_resend":false}},{"trade":{"qty":"rest","px":"1.00"}})")},
      {"one source repeated several times", doc(R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n"}},
          {"repeat_report":{"step":"n"}},{"repeat_report":{"step":"n"}},{"trade":{"qty":"rest","px":"1.00"}})")},
      {"after the order is filled", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"},"label":"f"},
          {"repeat_report":{"step":"f"}})")},
      {"after it is canceled", doc(R"({"ack":{},"label":"n"},{"cancel":{}},{"repeat_report":{"step":"n"}})")},
      {"after it is rejected", doc(R"({"reject":{"reason":"other"},"label":"r"},{"repeat_report":{"step":"r"}})")},
      {"after it expired", doc(R"({"ack":{},"label":"n"},{"expire":{},"label":"x"},{"repeat_report":{"step":"x"}})")},
      {"during Pending Cancel", doc(R"({"ack":{},"label":"n"},{"expect":{"request":"cancel","within_ms":1000}},
          {"pending_cancel":{},"label":"p"},{"repeat_report":{"step":"p"}},{"repeat_report":{"step":"n"}},
          {"accept_cancel":{}})")},
      {"an OrderCancelReject, during Pending Replace",
       doc(R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000}},{"reject_cancel":{},"label":"r1"},
          {"expect":{"request":"replace","within_ms":1000}},{"pending_replace":{}},{"repeat_report":{"step":"r1"}},
          {"accept_replace":{}},{"hold":{}})",
           R"({"ord_type":"limit","qty":"100"})")},
      {"before a hold", doc(R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n"}},{"hold":{}})")},
      {"the same label in two orders, each repeating its own", R"({"schema":"faulthex.scenario/1","name":"n","orders":[
          {"id":"a","match":{"side":"buy"},"steps":[{"ack":{},"label":"n"},{"repeat_report":{"step":"n"}},{"hold":{}}]},
          {"id":"b","match":{"side":"sell"},"steps":[{"ack":{},"label":"n"},{"repeat_report":{"step":"n"}},{"hold":{}}]}]})"},
      {"a duplicate label nothing repeats", doc(R"({"ack":{},"label":"x"},{"trade":{"qty":"40","px":"1.00"},"label":"x"},
          {"trade":{"qty":"rest","px":"1.00"},"label":"f"},{"repeat_report":{"step":"f"}})")},
      {"FOK: one trade, then its repeat", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"},"label":"f"},
          {"repeat_report":{"step":"f"}})", R"({"qty":"100","tif":"fok"})")},
  };
  for (const auto &c : cases) {
    const auto r = parse_scenario(c.text);
    INFO(c.name << "\n" << dump(r));
    CHECK(r.ok());
    if (r.ok()) {
      // Normalized and reloaded, it is the same scenario, references included.
      const auto again = parse_scenario(normalized_json(*r.scenario));
      INFO(dump(again));
      REQUIRE(again.ok());
      CHECK(*again.scenario == *r.scenario);
    }
  }
}

TEST_CASE("repeat_report: the reference resolves to the step named", "[m1.3][scenario]") {
  const auto r = parse_scenario(doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"40","px":"1.00"},"label":"f"},
      {"repeat_report":{"step":"f","poss_resend":true}},{"repeat_report":{"step":"n"}},
      {"trade":{"qty":"rest","px":"1.00"}})"));
  INFO(dump(r));
  REQUIRE(r.ok());
  const auto &steps = r.scenario->orders.at(0).steps;
  CHECK(steps.at(2).action == Action::repeat_report);
  CHECK(steps.at(2).repeat_of == "f");
  CHECK(steps.at(2).repeat_source == 1);
  CHECK(steps.at(2).poss_resend);
  CHECK(steps.at(3).repeat_source == 0);
  CHECK_FALSE(steps.at(3).poss_resend);
  CHECK(faulthex::serve::sends_report(Action::trade));
  CHECK(faulthex::serve::sends_report(Action::reject_cancel));
  CHECK_FALSE(faulthex::serve::sends_report(Action::expect));
  CHECK_FALSE(faulthex::serve::sends_report(Action::hold));
  CHECK_FALSE(faulthex::serve::sends_report(Action::repeat_report));
}

TEST_CASE("repeat_report: what the validator refuses, and where", "[m1.3][scenario]") {
  struct Case {
    const char *name;
    std::string text;
    const char *path;
    const char *says;
  };
  const char *ref = "$.orders[0].steps[2].repeat_report.step";
  const std::vector<Case> cases{
      {"unknown label", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":{"step":"nope"}})"), ref,
       "names no step"},
      {"empty label", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":{"step":""}})"), ref, ""},
      {"no label", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":{}})"), ref,
       "is required"},
      {"a later step", doc(R"({"ack":{}},{"trade":{"qty":"40","px":"1.00"}},{"repeat_report":{"step":"f"}},
          {"trade":{"qty":"rest","px":"1.00"},"label":"f"})"),
       ref, "later step"},
      {"itself", doc(R"({"ack":{}},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":{"step":"me"},"label":"me"})"), ref,
       "itself"},
      {"a repeat", doc(R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n"},"label":"r"},{"repeat_report":{"step":"r"}},
          {"trade":{"qty":"rest","px":"1.00"}})"),
       ref, "sends no report"},
      {"an expect", doc(R"({"ack":{}},{"expect":{"request":"cancel","within_ms":1000},"label":"e"},
          {"repeat_report":{"step":"e"}},{"accept_cancel":{}})"),
       ref, "sends no report"},
      {"a hold", doc(R"({"ack":{}},{"hold":{},"label":"h"},{"repeat_report":{"step":"h"}})"),
       "$.orders[0].steps[2]", "after hold"},
      {"an ambiguous label", doc(R"({"ack":{},"label":"x"},{"trade":{"qty":"40","px":"1.00"},"label":"x"},
          {"repeat_report":{"step":"x"}},{"trade":{"qty":"rest","px":"1.00"}})"),
       ref, "2 steps"},
      {"unknown field", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},
          {"repeat_report":{"step":"n","exec_id":"E1"}})"),
       "$.orders[0].steps[2].repeat_report.exec_id", ""},
      {"poss_resend as a string", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},
          {"repeat_report":{"step":"n","poss_resend":"Y"}})"),
       "$.orders[0].steps[2].repeat_report.poss_resend", "true or false"},
      {"poss_resend null", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},
          {"repeat_report":{"step":"n","poss_resend":null}})"),
       "$.orders[0].steps[2].repeat_report.poss_resend", "true or false"},
      {"repeat_report null", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":null})"),
       "$.orders[0].steps[2].repeat_report", ""},
      {"step as a number", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},{"repeat_report":{"step":0}})"),
       ref, ""},
      {"a business step after the order ended, a repeat between",
       doc(R"({"ack":{},"label":"n"},{"cancel":{}},{"repeat_report":{"step":"n"}},{"trade":{"qty":"rest","px":"1.00"}})"),
       "$.orders[0].steps[3]", "already ended"},
      {"repeat as the first step", doc(R"({"repeat_report":{"step":"n"}},{"ack":{},"label":"n"},{"hold":{}})"),
       "$.orders[0].steps[0].repeat_report.step", "later step"},
      {"a repeat with another action", doc(R"({"ack":{},"label":"n"},{"trade":{"qty":"rest","px":"1.00"}},
          {"repeat_report":{"step":"n"},"cancel":{}})"),
       "$.orders[0].steps[2]", ""},
  };
  for (const auto &c : cases) {
    const auto r = parse_scenario(c.text);
    INFO(c.name << "\n" << dump(r));
    CHECK_FALSE(r.ok());
    const auto *d = error_at(r, c.path);
    CHECK(d != nullptr);
    if (d != nullptr && std::string_view{c.says}.size() > 0) {
      CHECK(faulthex::serve::format_diagnostic("x", *d).find(c.says) != std::string::npos);
    }
  }
}

TEST_CASE("repeat_report: a label of another order is named as such", "[m1.3][scenario]") {
  const auto r = parse_scenario(R"({"schema":"faulthex.scenario/1","name":"n","orders":[
      {"id":"a","match":{"side":"buy"},"steps":[{"ack":{},"label":"na"},{"hold":{}}]},
      {"id":"b","match":{"side":"sell"},"steps":[{"ack":{}},{"repeat_report":{"step":"na"}},{"hold":{}}]}]})");
  INFO(dump(r));
  REQUIRE_FALSE(r.ok());
  const auto *d = error_at(r, "$.orders[1].steps[1].repeat_report.step");
  REQUIRE(d != nullptr);
  CHECK(faulthex::serve::format_diagnostic("x", *d).find("order 'a'") != std::string::npos);
}

TEST_CASE("repeat_report: the step limit and the timeout contract count repeats", "[m1.3][scenario]") {
  std::string steps = R"({"ack":{},"label":"n"})";
  for (int k = 0; k < 30; ++k) {
    steps += R"(,{"repeat_report":{"step":"n"}})";
  }
  const auto fits = parse_scenario(doc(steps + R"(,{"hold":{}})"));
  INFO(dump(fits));
  CHECK(fits.ok()); // 32 steps
  const auto over = parse_scenario(doc(steps + R"(,{"repeat_report":{"step":"n"}},{"hold":{}})"));
  CHECK_FALSE(over.ok()); // 33
  const auto slow = parse_scenario(doc(R"({"ack":{},"label":"n"},{"repeat_report":{"step":"n"},"after_ms":40000},{"hold":{}})"),
                                   ScenarioLimits{.scenario_timeout_seconds = 30});
  INFO(dump(slow));
  CHECK_FALSE(slow.ok());
}

TEST_CASE("repeat_outcome: sent only with every observation in place", "[m1.3][replay]") {
  using faulthex::serve::HandOff;
  using faulthex::serve::RepeatObservation;
  using faulthex::serve::RepeatState;
  const RepeatObservation good{.engine_accepted = true,
                               .logged_on_before = true,
                               .logged_on_after = true,
                               .observed = true,
                               .session_ordinal = 1,
                               .msg_seq_num = 7,
                               .msg_type = "8",
                               .source_session_ordinal = 1,
                               .source_msg_seq_num = 4,
                               .source_msg_type = "8",
                               .msg_seq_num_taken = false};
  const auto outcome = faulthex::serve::repeat_outcome(good);
  CHECK(outcome.state == RepeatState::sent);
  CHECK(outcome.hand_off == HandOff::handed_to_session);
  CHECK(outcome.detail.empty());

  struct Case {
    const char *name;
    RepeatObservation seen;
    RepeatState state;
  };
  auto refused = good;
  refused.engine_accepted = false;
  auto dropped_before = good;
  dropped_before.logged_on_before = false;
  auto dropped_after = good;
  dropped_after.logged_on_after = false;
  auto unseen = good;
  unseen.observed = false;
  auto no_number = good;
  no_number.msg_seq_num = 0;
  auto other_session = good;
  other_session.session_ordinal = 2;
  auto same_number = good;
  same_number.msg_seq_num = 4;
  auto earlier = good;
  earlier.msg_seq_num = 3;
  auto other_type = good;
  other_type.msg_type = "9";
  auto taken = good;
  taken.msg_seq_num_taken = true;
  const std::vector<Case> cases{
      {"engine refused", refused, RepeatState::not_sent},
      {"not logged on before", dropped_before, RepeatState::unconfirmed},
      {"not logged on after", dropped_after, RepeatState::unconfirmed},
      {"toApp did not see it", unseen, RepeatState::unconfirmed},
      {"no MsgSeqNum", no_number, RepeatState::unconfirmed},
      {"another session", other_session, RepeatState::unconfirmed},
      {"the source's own number", same_number, RepeatState::unconfirmed},
      {"a number before the source", earlier, RepeatState::unconfirmed},
      {"another MsgType", other_type, RepeatState::unconfirmed},
      {"a number already claimed", taken, RepeatState::unconfirmed},
  };
  for (const auto &c : cases) {
    INFO(c.name);
    const auto o = faulthex::serve::repeat_outcome(c.seen);
    CHECK(o.state == c.state);
    CHECK_FALSE(o.detail.empty());
    CHECK(o.state != RepeatState::sent);
  }
  CHECK(faulthex::serve::to_string(RepeatState::not_reached) == "not_reached");
  CHECK(faulthex::serve::to_string(RepeatState::unconfirmed) == "unconfirmed");
}
