// A serve run whose journal cannot record its evidence never reports a
// verdict.
//
// The chain under test is the runner's own:
//
//   Journal::finish() fails
//     -> summary.json evidence.completeness is not "complete"
//     -> the evidence check journal.complete is not satisfied
//     -> experiment::classify gives ERROR, ahead of any FAIL
//     -> the terminal, summary.json and the exit status say ERROR.
//
// The journal is made to fail the way a real one can: it runs out of its
// byte budget (ServeOptions::journal_limits), which is portable and
// deterministic, with no FIFO and no timing. Each scenario is otherwise one
// that passes or fails on its own, so a runner that stopped consulting the
// journal would report that PASS or FAIL instead of ERROR, and these tests
// would see it.

#include "serve_harness.hpp"
#include "synthetic_initiator.hpp"

#include "faulthex/experiment/scenario.hpp"
#include "faulthex/serve/runner.hpp"
#include "faulthex/trace/journal.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using faulthex::experiment::CheckKind;
using faulthex::test::find_check;
using faulthex::test::json;
using faulthex::test::kTimeout;
using faulthex::test::read_json;
using faulthex::test::ServeRun;
using faulthex::test::Status;
using faulthex::test::Termination;
using faulthex::trace::JournalLimits;

/// A budget the run exceeds at its first event, and one it exceeds part way
/// through: a complete new-then-fill run writes about 6 KB in 18 events, the
/// first three of them about 500 bytes.
struct Budget {
  const char *name;
  std::uint64_t max_bytes;
};

constexpr Budget kAtFirstEvent{"at the first event", 1};
constexpr Budget kPartWay{"part way through", 1024};

JournalLimits limited(const Budget &budget) {
  return JournalLimits{.max_bytes = budget.max_bytes};
}

/// The ids of every evidence check that is not satisfied.
std::vector<std::string> unsatisfied_evidence(const faulthex::serve::ServeOutcome &outcome) {
  std::vector<std::string> ids;
  for (const auto &check : outcome.checks) {
    if (check.kind == CheckKind::evidence && !check.satisfied) {
      ids.push_back(check.id);
    }
  }
  return ids;
}

/// What every artifact and the outcome must say about a run whose journal
/// failed (FW02-05): one verdict, ERROR, and a completeness that is not
/// "complete", stated consistently in the outcome and in summary.json.
void check_failed_journal_reported(const faulthex::serve::ServeOutcome &outcome,
                                   const std::filesystem::path &out) {
  CHECK(outcome.simulator == Status::error);
  const auto *journal = find_check(outcome, "journal.complete");
  REQUIRE(journal != nullptr);
  CHECK(journal->kind == CheckKind::evidence);
  CHECK_FALSE(journal->satisfied);
  CHECK(journal->observed.find("budget") != std::string::npos);

  const auto summary = read_json(out / "summary.json");
  CHECK(summary.at("status") == "error");
  CHECK(summary.at("simulator").at("status") == "error");
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  CHECK(summary.at("evidence").at("completeness") == "incomplete");
  CHECK(summary.at("evidence").at("completeness") != "complete");
  CHECK(summary.at("summary") == outcome.summary);
  bool recorded = false;
  for (const auto &check : summary.at("checks")) {
    if (check.at("id") == "journal.complete") {
      recorded = true;
      CHECK(check.at("satisfied") == false);
      CHECK(check.at("kind") == "evidence");
    }
  }
  CHECK(recorded);
}

} // namespace

TEST_CASE("serve: a run with a complete journal can pass (FW02-01)", "[serve][runner][journal][fw02]") {
  // The default limits, stated: the run's journal is complete, so nothing
  // stands between a correct run and PASS.
  ServeRun run({}, std::nullopt, {}, JournalLimits{});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(faulthex::test::synthetic_order("SYN-ORD-FW02-01")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(unsatisfied_evidence(outcome).empty());
  const auto *journal = find_check(outcome, "journal.complete");
  REQUIRE(journal != nullptr);
  CHECK(journal->satisfied);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("status") == "pass");
  CHECK(summary.at("evidence").at("completeness") == "complete");
  faulthex::test::check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a correct run whose journal failed is an ERROR, not a PASS (FW02-02, FW02-05, FW02-06)",
          "[serve][runner][journal][fw02]") {
  const auto budget = GENERATE(kAtFirstEvent, kPartWay);
  CAPTURE(budget.name, budget.max_bytes);

  // Everything else about this run is the FW02-01 run, which passes.
  ServeRun run({}, std::nullopt, {}, limited(budget));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(faulthex::test::synthetic_order("SYN-ORD-FW02-02")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  // The session itself went as it should: the order was executed once and
  // the initiator logged out. Only the evidence of it is incomplete.
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(initiator->received().size() == 2);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);

  check_failed_journal_reported(outcome, run.out());
  // FW02-06: journal.complete is the only evidence check that fails, so the
  // ERROR is due to it alone. A runner that ignored it would report PASS.
  CHECK(unsatisfied_evidence(outcome) == std::vector<std::string>{"journal.complete"});
  for (const auto &check : outcome.checks) {
    if (check.kind == CheckKind::invariant) {
      CAPTURE(check.id);
      CHECK(check.satisfied);
    }
  }

  // A budget exceeded part way leaves some events on disk, never all of them.
  if (budget.max_bytes > 1) {
    const auto events = faulthex::test::read_events(run.out() / "events.jsonl");
    CHECK_FALSE(events.empty());
    CHECK(events.back().at("type") != "serve_complete");
  }
}

TEST_CASE("serve: a failed journal outranks the initiator's FAIL (FW02-04)", "[serve][runner][journal][fw02]") {
  // A second order is a FAIL on its own (test_serve_runner.cpp). With the
  // journal failed, nothing about the run can be evidenced, so it is ERROR:
  // missing evidence outranks a business result, as experiment::classify
  // states.
  ServeRun run({}, std::nullopt, {}, limited(kPartWay));
  auto initiator = run.initiator();
  REQUIRE(initiator->send(faulthex::test::synthetic_order("SYN-ORD-FW02-04", "SYNX", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(faulthex::test::synthetic_order("SYN-ORD-FW02-04", "SYNX", "200")));
  REQUIRE(run.wait_printed("Second order refused"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  check_failed_journal_reported(outcome, run.out());
  CHECK(unsatisfied_evidence(outcome) == std::vector<std::string>{"journal.complete"});
  // The business result is still there, behind the ERROR: the profile
  // violation is recorded as the failed invariant it is.
  bool violated = false;
  for (const auto &check : outcome.checks) {
    violated = violated || (check.kind == CheckKind::invariant && !check.satisfied);
  }
  CHECK(violated);
}

TEST_CASE("serve: a session-only run whose journal failed is an ERROR (FW02-02)",
          "[serve][runner][journal][fw02]") {
  // The other profile, through the same runner path: a session held and
  // closed correctly is PASS with a complete journal (test_serve_runner.cpp).
  ServeRun run({.hold = 1}, std::nullopt, {}, limited(kPartWay));
  auto initiator = run.initiator();
  const auto &outcome = run.finish(); // the broker logs out once the hold is over
  INFO(outcome.summary);
  CHECK(outcome.termination == Termination::hold_completed);
  check_failed_journal_reported(outcome, run.out());
  CHECK(unsatisfied_evidence(outcome) == std::vector<std::string>{"journal.complete"});
}
