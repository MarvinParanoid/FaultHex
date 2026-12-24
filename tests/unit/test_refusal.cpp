// P1.1.1 (G5, D-1 R1): the broker's answer to a refused order.

#include "faulthex/serve/refusal.hpp"

#include <catch2/catch_test_macros.hpp>

using faulthex::fixtures::BodyField;
using faulthex::fixtures::OrderBody;
using faulthex::fixtures::OrderRefusal;
using faulthex::serve::ProfileViolation;
using faulthex::serve::refusal_answer;

namespace {

OrderBody body(std::vector<BodyField> fields) {
  OrderBody b{.captured = true, .cl_ord_id = std::nullopt, .fields = std::move(fields)};
  for (const auto &f : b.fields) {
    if (f.path == "11") {
      b.cl_ord_id = f.value;
    }
  }
  return b;
}

const ProfileViolation kAboveMax{.code = "quantity_above_max", .detail = "OrderQty 1001 exceeds max_qty 1000"};

} // namespace

TEST_CASE("refusal: an order with ClOrdID, Symbol and Side gets an ExecutionReport Rejected",
          "[p1.1.1][refusal]") {
  const auto answer = refusal_answer(
      body({{"11", "SYN-1"}, {"55", "SYNX"}, {"54", "1"}, {"38", "1001"}, {"1", "SYN-ACCT"}}), 7, kAboveMax,
      "SIM-EXEC-T-R");
  CHECK(answer == OrderRefusal{.form = OrderRefusal::Form::execution_report,
                               .exec_id = "SIM-EXEC-T-R",
                               .cl_ord_id = "SYN-1",
                               .symbol = "SYNX",
                               .side = "1",
                               .ord_rej_reason = 3,
                               .ref_seq_num = 0,
                               .business_reject_reason = 0,
                               .text = "quantity_above_max"});
}

TEST_CASE("refusal: the correlating values are the bytes as received", "[p1.1.1][refusal]") {
  // Not valid UTF-8, and a lookalike of an escape: both go back unchanged.
  const std::string raw_id = "SYN-\xE9-\\xE9";
  const auto answer = refusal_answer(body({{"11", raw_id}, {"55", "SYN\x01Z"}, {"54", "2"}}), 3,
                                     {.code = "unsupported_side", .detail = "Side 2"}, "X");
  REQUIRE(answer.form == OrderRefusal::Form::execution_report);
  CHECK(answer.cl_ord_id == raw_id);
  CHECK(answer.symbol == "SYN\x01Z");
  CHECK(answer.side == "2");
  CHECK(answer.ord_rej_reason == 11);
}

TEST_CASE("refusal: the text is the violation code, never the detail or wire text", "[p1.1.1][refusal]") {
  const ProfileViolation violation{.code = "limit_not_marketable", .detail = "Price SYN-SECRET-99 below 100.00"};
  const auto answer = refusal_answer(body({{"11", "A"}, {"55", "B"}, {"54", "1"}}), 1, violation, "X");
  CHECK(answer.text == "limit_not_marketable");
  CHECK(answer.text.find("SECRET") == std::string::npos);
}

TEST_CASE("refusal: without what an ExecutionReport needs, a BusinessMessageReject", "[p1.1.1][refusal]") {
  const ProfileViolation missing{.code = "missing_required_field", .detail = "tag 55"};
  SECTION("no Symbol") {
    const auto answer = refusal_answer(body({{"11", "A"}, {"54", "1"}}), 9, missing, "X");
    CHECK(answer.form == OrderRefusal::Form::business_reject);
    CHECK(answer.ref_seq_num == 9);
    CHECK(answer.business_reject_reason == 5);
    CHECK(answer.cl_ord_id.empty()); // nothing echoed
  }
  SECTION("empty ClOrdID") {
    const auto answer = refusal_answer(body({{"11", ""}, {"55", "B"}, {"54", "1"}}), 9,
                                       {.code = "empty_cl_ord_id", .detail = ""}, "X");
    CHECK(answer.form == OrderRefusal::Form::business_reject);
    CHECK(answer.business_reject_reason == 0);
  }
  SECTION("a Side that FIX 4.4 does not define") {
    for (const char *side : {"0", "H", "12", "", "a"}) {
      CAPTURE(side);
      const auto answer = refusal_answer(body({{"11", "A"}, {"55", "B"}, {"54", side}}), 9,
                                         {.code = "malformed_value", .detail = ""}, "X");
      CHECK(answer.form == OrderRefusal::Form::business_reject);
    }
  }
  SECTION("a ClOrdID only inside a repeating group is not the order's") {
    const auto answer = refusal_answer(body({{"453[0].11", "A"}, {"55", "B"}, {"54", "1"}}), 9, kAboveMax, "X");
    CHECK(answer.form == OrderRefusal::Form::business_reject);
  }
  SECTION("a body that was not captured") {
    const auto answer = refusal_answer(OrderBody{}, 4, kAboveMax, "X");
    CHECK(answer.form == OrderRefusal::Form::business_reject);
    CHECK(answer.ref_seq_num == 4);
  }
}

TEST_CASE("refusal: OrdRejReason by violation code", "[p1.1.1][refusal]") {
  using faulthex::serve::ord_rej_reason;
  for (const char *code : {"unsupported_side", "unsupported_ord_type", "unsupported_time_in_force",
                           "unsupported_price", "unsupported_value"}) {
    CAPTURE(code);
    CHECK(ord_rej_reason(code) == 11);
  }
  CHECK(ord_rej_reason("quantity_above_max") == 3);
  CHECK(ord_rej_reason("quantity_not_positive") == 13);
  CHECK(ord_rej_reason("unsupported_quantity") == 13);
  for (const char *code : {"limit_not_marketable", "missing_limit_price", "empty_symbol", "malformed_value", ""}) {
    CAPTURE(code);
    CHECK(ord_rej_reason(code) == 99);
  }
  CHECK(faulthex::serve::fix44_side("1"));
  CHECK(faulthex::serve::fix44_side("G"));
  CHECK_FALSE(faulthex::serve::fix44_side("H"));
}
