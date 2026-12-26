// P1.1.1 (G1, F-07, F-08, D-3): is a later order the one already received?
//
// An identifier alone is not identity. These tests pin the four degrees of
// correspondence, that insufficient information is never a repeat, and that
// classifying and deciding are separate steps.

#include "faulthex/serve/identity.hpp"

#include <catch2/catch_test_macros.hpp>

#include <random>
#include <set>
#include <string>
#include <vector>

using faulthex::fixtures::BodyField;
using faulthex::fixtures::OrderBody;
using faulthex::serve::compare;
using faulthex::serve::Correspondence;
using faulthex::serve::decide;
using faulthex::serve::LaterDecision;

namespace {

OrderBody body(std::vector<BodyField> fields) {
  OrderBody out;
  out.captured = true;
  for (const auto &f : fields) {
    if (f.path == "11") {
      out.cl_ord_id = f.value;
    }
  }
  out.fields = std::move(fields);
  return out;
}

OrderBody order(const std::string &cl_ord_id = "SYN-ORD-1", const std::string &transact_time = "20261223-10:00:00.000",
                const std::string &account = "SYN-ACCT-1") {
  return body({{"1", account},
               {"11", cl_ord_id},
               {"38", "100"},
               {"40", "1"},
               {"54", "1"},
               {"55", "SYNX"},
               {"60", transact_time},
               {"453", "1"},
               {"453[0].448", "SYN-TRADER-1"},
               {"453[0].447", "D"},
               {"453[0].452", "11"}});
}

} // namespace

TEST_CASE("identity: the four degrees of correspondence", "[p1.1.1][identity]") {
  SECTION("every field agrees") {
    const auto c = compare(order(), order());
    CHECK(c.kind == Correspondence::identical);
    CHECK(c.differing_fields.empty());
    CHECK_FALSE(c.transact_time_differs);
  }
  SECTION("only TransactTime differs") {
    const auto c = compare(order(), order("SYN-ORD-1", "20261223-10:00:05.000"));
    CHECK(c.kind == Correspondence::same_intent);
    CHECK(c.differing_fields == std::vector<std::string>{"60"});
    CHECK(c.transact_time_differs);
  }
  SECTION("a field the model does not represent differs") {
    const auto c = compare(order(), order("SYN-ORD-1", "20261223-10:00:00.000", "SYN-ACCT-2"));
    CHECK(c.kind == Correspondence::content_differs);
    CHECK(c.differing_fields == std::vector<std::string>{"1"});
  }
  SECTION("TransactTime and another field differ: not the same intent") {
    const auto c = compare(order(), order("SYN-ORD-1", "20261223-10:00:05.000", "SYN-ACCT-2"));
    CHECK(c.kind == Correspondence::content_differs);
    CHECK(c.transact_time_differs);
  }
  SECTION("a field inside a repeating group differs") {
    auto later = order();
    later.fields[8].value = "SYN-TRADER-2";
    const auto c = compare(order(), later);
    CHECK(c.kind == Correspondence::content_differs);
    CHECK(c.differing_fields == std::vector<std::string>{"453[0].448"});
  }
  SECTION("a field present on one side only") {
    auto later = order();
    later.fields.push_back({"58", "SYN-TEXT"});
    const auto c = compare(order(), later);
    CHECK(c.kind == Correspondence::content_differs);
    CHECK(c.differing_fields == std::vector<std::string>{"58"});
  }
  SECTION("another ClOrdID") {
    CHECK(compare(order(), order("SYN-ORD-2")).kind == Correspondence::different_order);
  }
}

TEST_CASE("identity: insufficient information is never a repeat", "[p1.1.1][identity]") {
  OrderBody unread; // captured == false
  CHECK(compare(unread, order()).kind == Correspondence::unclassifiable);
  CHECK(compare(order(), unread).kind == Correspondence::unclassifiable);
  CHECK(compare(unread, unread).kind == Correspondence::unclassifiable);

  // No ClOrdID on either side: the same content does not make them one order.
  auto no_id = order();
  no_id.cl_ord_id.reset();
  CHECK(compare(no_id, no_id).kind == Correspondence::different_order);

  for (const auto kind : {Correspondence::unclassifiable, Correspondence::different_order,
                          Correspondence::content_differs}) {
    CHECK(decide(kind, true) == LaterDecision::refuse_as_second_order);
  }
}

TEST_CASE("identity: classification and decision are separate", "[p1.1.1][identity]") {
  CHECK(decide(Correspondence::identical, true) == LaterDecision::ignore_as_repeat);
  CHECK(decide(Correspondence::same_intent, true) == LaterDecision::ignore_as_repeat);
  // The body agreeing is not enough if the model reads the two differently.
  CHECK(decide(Correspondence::identical, false) == LaterDecision::refuse_as_second_order);
  CHECK(decide(Correspondence::same_intent, false) == LaterDecision::refuse_as_second_order);
}

TEST_CASE("identity: a repeat iff everything but TransactTime agrees (seeded property)",
          "[p1.1.1][identity][property]") {
  // Reproducible: the seed is fixed and printed on failure.
  constexpr std::uint32_t kSeed = 20261223;
  std::mt19937 rng(kSeed);
  CAPTURE(kSeed);
  const std::vector<std::string> paths{"1", "38", "40", "44", "54", "55", "58", "59", "60", "453[0].448"};
  for (int round = 0; round < 2000; ++round) {
    CAPTURE(round);
    auto a = order();
    auto b = order();
    std::set<std::string> changed;
    const int changes = static_cast<int>(rng() % 3);
    for (int i = 0; i < changes; ++i) {
      const auto &path = paths[rng() % paths.size()];
      bool found = false;
      for (auto &f : b.fields) {
        if (f.path == path) {
          f.value += "X";
          found = true;
        }
      }
      if (!found) {
        b.fields.push_back({path, "SYN-ADDED"});
      }
      changed.insert(path);
    }
    const auto c = compare(a, b);
    const bool only_time = changed.size() == 1 && changed.contains("60");
    const bool repeat = decide(c.kind, true) == LaterDecision::ignore_as_repeat;
    CHECK(repeat == (changed.empty() || only_time));
    CHECK(c.differing_fields.size() == changed.size());
  }
}

TEST_CASE("identity: compared on the bytes as received, whatever the artifacts show (C4)",
          "[p1.1.1][identity][evidence-text]") {
  // Values the artifacts show escaped or cut. Identity never reads that text:
  // each pair below is two different orders, although for the long pair the
  // artifact text is the same (and marked truncated).
  const std::string long_a = std::string(200, 'A') + "1";
  const std::string long_b = std::string(200, 'A') + "2";
  struct Pair {
    const char *name;
    std::string first;
    std::string later;
  };
  for (const auto &p : {Pair{"two different invalid bytes", "SYN-\xE9", "SYN-\xE8"},
                        Pair{"U+FFFD against an invalid byte", "SYN-\xEF\xBF\xBD", "SYN-\xE9"},
                        Pair{"an escape lookalike against the byte", "SYN-\\xE9", "SYN-\xE9"},
                        Pair{"long values alike in their first 128 bytes and their length", long_a, long_b}}) {
    CAPTURE(p.name);
    CHECK(compare(order(p.first), order(p.later)).kind == Correspondence::different_order);
    CHECK(compare(order(p.first), order(p.first)).kind == Correspondence::identical);
  }
  // The same holds for a value inside the body, under one ClOrdID.
  const auto with_account = [](const std::string &account) { return order("SYN-ORD-1", "20261223-10:00:00.000", account); };
  CHECK(compare(with_account(long_a), with_account(long_b)).kind == Correspondence::content_differs);
  CHECK(compare(with_account("SYN-\xEF\xBF\xBD"), with_account("SYN-\xE9")).kind == Correspondence::content_differs);
}

// F-M32: the price reader accepts "100.0000" as 100.00, but whether a later
// order repeats an earlier one is still decided on the text as received. The
// same ClOrdID with the price written another way is a different message, so
// it is not a repeat: numeric equality does not change the fingerprint.
TEST_CASE("identity: a price written with more zeros is not a repeat", "[p1.1.1][identity][f-m32]") {
  auto earlier = order();
  auto later = order();
  earlier.fields.push_back({"44", "100.00"});
  later.fields.push_back({"44", "100.0000"});
  const auto c = compare(earlier, later);
  CHECK(c.kind == Correspondence::content_differs);
  CHECK(c.differing_fields == std::vector<std::string>{"44"});
  CHECK(decide(c.kind, true) == LaterDecision::refuse_as_second_order);
}
