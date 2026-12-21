// The rejection oracle behind `protocol.nothing_was_rejected` (deviation C12).
//
// No M0 scenario can provoke a Reject(35=3) or a BusinessMessageReject(35=j):
// every message the fixtures send is well formed and dictionary-valid, and
// the one check that would be a true end-to-end positive control would need a
// scenario M0 does not have. Rather than add one -- which would be scope the
// owner declined -- the oracle is tested here on its own, against records
// that do contain a rejection.
//
// That leaves exactly one gap, stated plainly: this proves the oracle reacts
// to a rejection *in the record*, and the relay's integration test proves a
// real Reject on the wire *reaches* the record as msg_type "3". Nothing
// proves the two halves meet inside a running scenario, because no scenario
// can make them meet. C12 stays an accepted limitation.

#include "experiment/evidence.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using faulthex::experiment::Evidence;

Evidence::Record observed(std::uint64_t id, const std::string &msg_type) {
  return {.id = id,
          .type = "frame_observed",
          .context = nlohmann::json{
              {"connection", 1},
              {"direction", "b2c"},
              {"frame", {{"msg_type", msg_type}, {"seq_num", id}, {"poss_dup", false}}}}};
}

/// A healthy run: logon, order, acknowledgement, fill, heartbeat. Exactly the
/// message types the baseline scenario actually produces.
std::vector<Evidence::Record> healthy_run() {
  return {observed(1, "A"), observed(2, "A"), observed(3, "D"),
          observed(4, "8"), observed(5, "8"), observed(6, "0")};
}

} // namespace

TEST_CASE("a run with no rejection in it produces no rejections", "[oracle][c12]") {
  const auto records = healthy_run();
  CHECK(faulthex::experiment::rejections(records).empty());
}

TEST_CASE("a session-level Reject is found, and named by its event", "[oracle][c12]") {
  auto records = healthy_run();
  records.push_back(observed(7, "3"));

  const auto found = faulthex::experiment::rejections(records);
  REQUIRE(found.size() == 1);
  // Not merely "something was found": the oracle must point at the event that
  // carries the rejection, because that id is what the check cites as its
  // evidence. A check citing the wrong event is a check nobody can audit.
  CHECK(found.front()->id == 7);
  CHECK(found.front() == &records.back());
}

TEST_CASE("a BusinessMessageReject is found too", "[oracle][c12]") {
  auto records = healthy_run();
  records.push_back(observed(8, "j"));

  const auto found = faulthex::experiment::rejections(records);
  REQUIRE(found.size() == 1);
  CHECK(found.front()->id == 8);
}

TEST_CASE("every rejection is reported, not just the first", "[oracle][c12]") {
  auto records = healthy_run();
  records.push_back(observed(7, "3"));
  records.push_back(observed(8, "j"));
  records.push_back(observed(9, "3"));

  const auto found = faulthex::experiment::rejections(records);
  REQUIRE(found.size() == 3);
  CHECK(found[0]->id == 7);
  CHECK(found[1]->id == 8);
  CHECK(found[2]->id == 9);
}

TEST_CASE("the oracle reads the message type, not the text around it", "[oracle][c12]") {
  // Negative controls for the ways a careless implementation could fire. None
  // of these is a rejection on the wire.
  SECTION("a message type that merely contains the digit") {
    auto records = healthy_run();
    records.push_back(observed(7, "35"));
    CHECK(faulthex::experiment::rejections(records).empty());
  }
  SECTION("the uppercase J is Email, a different message entirely") {
    auto records = healthy_run();
    records.push_back(observed(7, "J"));
    CHECK(faulthex::experiment::rejections(records).empty());
  }
  SECTION("a rejection named somewhere other than an observed frame") {
    auto records = healthy_run();
    auto enqueued = observed(7, "3");
    enqueued.type = "frame_enqueued";
    records.push_back(enqueued);
    // Still empty: only an observed frame is a frame that crossed the relay.
    // (The same frame observed *would* count -- that is the case above.)
    CHECK(faulthex::experiment::rejections(records).empty());
  }
  SECTION("a reason string that happens to mention a reject") {
    auto records = healthy_run();
    records.push_back({.id = 7,
                       .type = "connection_close",
                       .context = nlohmann::json{{"connection", 1}, {"reason", "3"}}});
    CHECK(faulthex::experiment::rejections(records).empty());
  }
}

TEST_CASE("a malformed record is not read as a rejection", "[oracle][c12]") {
  // A journal that lost its shape must not be able to invent evidence, in
  // either direction: no crash, and no rejection conjured from a missing or
  // mistyped field.
  std::vector<Evidence::Record> records{
      {.id = 1, .type = "frame_observed", .context = nlohmann::json::object()},
      {.id = 2, .type = "frame_observed", .context = nlohmann::json{{"frame", "3"}}},
      {.id = 3, .type = "frame_observed", .context = nlohmann::json{{"frame", {{"msg_type", 3}}}}},
      {.id = 4, .type = "frame_observed", .context = nlohmann::json{{"frame", nullptr}}},
  };
  CHECK(faulthex::experiment::rejections(records).empty());

  // And the oracle still works on a good record sitting among the bad ones.
  records.push_back(observed(5, "3"));
  REQUIRE(faulthex::experiment::rejections(records).size() == 1);
  CHECK(faulthex::experiment::rejections(records).front()->id == 5);
}

// Where the scenario ends, and why it is not where the vector says.
//
// The runner marks the end of the scenario with an event, then evaluates the
// scenario's checks over everything before it: a connection closed by the
// runner's own teardown must not be read as a disconnection the scenario
// suffered. That cut used to be made by position in the in-memory vector.
//
// The vector is not ordered. `Evidence` learns of an event in two steps --
// the journal hands out the id under its lock, then the record is stored --
// and a thread preempted between them appends out of order. So a relay event
// that really happened during the scenario could land after the marker and
// fall out of the window. The checks that read that window are the ones that
// notice a failed write, an abandoned frame, a proxy error or a rejection, so
// a dropped event is a dropped failure, and a dropped failure is a PASS.

TEST_CASE("the scenario window is cut by event id, not by arrival order", "[oracle][m0.7]") {
  // Ids 1..5 happened in that order. Id 4 -- a failed write -- was stored
  // late, after the marker (id 5). This is exactly the interleaving the race
  // produces, written down.
  const std::vector<Evidence::Record> records{
      observed(1, "A"),
      observed(2, "D"),
      observed(3, "8"),
      {.id = 5, .type = "scenario_complete", .context = nlohmann::json{{"scenario", "baseline"}}},
      {.id = 4,
       .type = "frame_write_failed",
       .context = nlohmann::json{{"connection", 1}, {"written", 10}, {"expected", 88}}},
  };

  const auto during = faulthex::experiment::before(records, 5);

  // Four events happened before the marker, and all four are in the window --
  // including the one that arrived after it.
  REQUIRE(during.size() == 4);
  std::vector<std::uint64_t> ids;
  for (const auto &record : during) {
    ids.push_back(record.id);
  }
  CHECK(ids == std::vector<std::uint64_t>{1, 2, 3, 4});

  const bool saw_failure = std::ranges::any_of(
      during, [](const auto &record) { return record.type == "frame_write_failed"; });
  CHECK(saw_failure);
}

TEST_CASE("the scenario window excludes the marker and everything after it", "[oracle][m0.7]") {
  const std::vector<Evidence::Record> records{
      observed(1, "A"),
      {.id = 2, .type = "scenario_complete", .context = nlohmann::json::object()},
      // Teardown: the runner closing its own relay. Counting this would make
      // every healthy run look like a disconnection.
      {.id = 3, .type = "connection_close", .context = nlohmann::json{{"reason", "shutdown"}}},
  };

  const auto during = faulthex::experiment::before(records, 2);
  REQUIRE(during.size() == 1);
  CHECK(during.front().id == 1);
}

TEST_CASE("a window with no marker id in it keeps nothing it should not", "[oracle][m0.7]") {
  const std::vector<Evidence::Record> records{observed(1, "A"), observed(2, "D")};
  CHECK(faulthex::experiment::before(records, 1).empty());
  CHECK(faulthex::experiment::before(records, 3).size() == 2);
  // A marker of 0 can only mean the note was never recorded. Everything is
  // excluded, which costs the run its evidence checks -- an ERROR, never a
  // pass on an empty window.
  CHECK(faulthex::experiment::before(records, 0).empty());
}

// Absent is not zero.
//
// The recovery oracle checks that the client's ResendRequest covers the lost
// sequence number: BeginSeqNo <= lost, and EndSeqNo either covers it or is 0,
// which FIX uses for an open-ended range. It read both with `number`, which
// returns 0 for a field that is not there -- so a ResendRequest carrying
// neither tag read as "from the beginning, open ended" and the check passed
// without having seen a range at all.
TEST_CASE("an integer field tells absent apart from zero", "[oracle][m0.7]") {
  const nlohmann::json frame{
      {"begin_seq_no", 3}, {"end_seq_no", 0}, {"text", "7"}, {"negative", -4}, {"nothing", nullptr}};

  CHECK(faulthex::experiment::integer_at(frame, "begin_seq_no") == std::optional<std::uint64_t>{3});
  // Present and zero: FIX's open-ended EndSeqNo, which the oracle must honour.
  CHECK(faulthex::experiment::integer_at(frame, "end_seq_no") == std::optional<std::uint64_t>{0});
  // Absent, which the oracle must refuse.
  CHECK_FALSE(faulthex::experiment::integer_at(frame, "missing").has_value());
  // Neither a string nor null nor a negative number is a sequence number.
  CHECK_FALSE(faulthex::experiment::integer_at(frame, "text").has_value());
  CHECK_FALSE(faulthex::experiment::integer_at(frame, "nothing").has_value());
  CHECK_FALSE(faulthex::experiment::integer_at(frame, "negative").has_value());

  // And the difference from `number`, which is the bug: it collapses the last
  // four cases onto the same value the first one legitimately has.
  CHECK(faulthex::experiment::number(frame, "end_seq_no") == 0);
  CHECK(faulthex::experiment::number(frame, "missing") == 0);
  CHECK(faulthex::experiment::number(frame, "negative") == 0);
}
