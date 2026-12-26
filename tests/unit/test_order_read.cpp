// P1.1-C -- an inbound NewOrderSingle that cannot become a model order is
// one of four different things, and each is reported as itself:
//
//   missing_field      a required tag is absent
//   malformed_value    not a valid representation of its FIX type
//   unsupported_value  correct FIX the model does not represent
//   internal           the conversion failed (no violation: the run's error)
//
// and what a run can say about the hand-off of a report to the FIX engine.

#include "fixtures/fix44_mapping.hpp"

#include "faulthex/serve/profile.hpp"
#include "faulthex/serve/refusal.hpp"
#include "faulthex/serve/runner.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <quickfix/FixFields.h>
#include <quickfix/fix44/NewOrderSingle.h>

#include <string>
#include <utility>

using faulthex::fixtures::from_fix_order;
using faulthex::fixtures::OrderReadError;
using Kind = OrderReadError::Kind;

namespace {

/// A complete synthetic order, before a variant changes one tag.
FIX44::NewOrderSingle order() {
  FIX44::NewOrderSingle message;
  message.setField(FIX::FIELD::ClOrdID, "SYN-ORD-1");
  message.setField(FIX::FIELD::Symbol, "SYNX");
  message.setField(FIX::FIELD::Side, "1");
  message.setField(FIX::FIELD::OrderQty, "100");
  message.setField(FIX::FIELD::OrdType, "1");
  return message;
}

} // namespace

TEST_CASE("a complete Buy order is read", "[serve][mapping][p1.1]") {
  const auto read = from_fix_order(order());
  REQUIRE(read.has_value());
  CHECK(read->side == faulthex::model::Side::Buy);
  CHECK(read->order_qty == 100);
}

// M1.1 stage B: a Sell order is read as Sell (the scenario profile takes
// it). The legacy new-then-fill profile still refuses it, under the same code
// unsupported_side, now from the profile check rather than the reader (D-03).
TEST_CASE("a Sell order is read, and the legacy profile refuses it as before", "[serve][mapping][m1.1]") {
  auto message = order();
  message.setField(FIX::FIELD::Side, "2");
  const auto read = from_fix_order(message);
  REQUIRE(read.has_value());
  CHECK(read->side == faulthex::model::Side::Sell);

  faulthex::serve::Profile legacy;
  legacy.accept.sides = {faulthex::model::Side::Buy};
  legacy.accept.ord_types = {read->ord_type};
  legacy.accept.max_qty = 1000;
  const auto violation = faulthex::serve::check(legacy, *read);
  REQUIRE(violation.has_value());
  CHECK(violation->code == "unsupported_side");
  CHECK(faulthex::serve::ord_rej_reason(violation->code) == 11);
}

TEST_CASE("each way an order cannot be read is its own kind", "[serve][mapping][p1.1]") {
  struct Variant {
    int tag;
    const char *value; ///< nullptr: remove the tag
    Kind kind;
    const char *code;  ///< what the profile calls it
  };
  const auto v = GENERATE(
      // missing
      Variant{FIX::FIELD::ClOrdID, nullptr, Kind::missing_field, "missing_required_field"},
      Variant{FIX::FIELD::Symbol, nullptr, Kind::missing_field, "missing_required_field"},
      Variant{FIX::FIELD::Side, nullptr, Kind::missing_field, "missing_required_field"},
      Variant{FIX::FIELD::OrdType, nullptr, Kind::missing_field, "missing_required_field"},
      Variant{FIX::FIELD::OrderQty, nullptr, Kind::missing_field, "missing_required_field"},
      // malformed: not a value of the FIX type at all
      Variant{FIX::FIELD::Side, "Z", Kind::malformed_value, "malformed_value"},
      Variant{FIX::FIELD::Side, "12", Kind::malformed_value, "malformed_value"},
      Variant{FIX::FIELD::OrdType, "5", Kind::malformed_value, "malformed_value"}, // not in FIX 4.4
      Variant{FIX::FIELD::OrderQty, "abc", Kind::malformed_value, "malformed_value"},
      Variant{FIX::FIELD::OrderQty, "1e3", Kind::malformed_value, "malformed_value"},
      Variant{FIX::FIELD::Price, "ten", Kind::malformed_value, "malformed_value"},
      // unsupported: correct FIX the model does not represent
      Variant{FIX::FIELD::Side, "5", Kind::unsupported_value, "unsupported_side"},        // Sell short
      Variant{FIX::FIELD::OrdType, "3", Kind::unsupported_value, "unsupported_ord_type"}, // Stop
      Variant{FIX::FIELD::OrdType, "P", Kind::unsupported_value, "unsupported_ord_type"}, // Pegged
      Variant{FIX::FIELD::OrderQty, "100.5", Kind::unsupported_value, "unsupported_quantity"});
  CAPTURE(v.tag, v.value ? v.value : "<absent>");

  auto message = order();
  if (v.value == nullptr) {
    message.removeField(v.tag);
  } else {
    message.setField(v.tag, v.value);
  }
  const auto read = from_fix_order(message);
  REQUIRE_FALSE(read.has_value());
  CHECK(read.error().kind == v.kind);
  CHECK(read.error().tag == v.tag);
  CHECK(read.error().value == std::string{v.value ? v.value : ""});
  CHECK_FALSE(read.error().detail.empty());

  const auto violation = faulthex::serve::check_unreadable(read.error());
  REQUIRE(violation.has_value());
  CHECK(violation->code == v.code);
}

TEST_CASE("a zero or negative quantity is read, for the profile to refuse",
          "[serve][mapping][p1.1]") {
  const auto sample = GENERATE(std::pair<const char *, long long>{"0", 0},
                               std::pair<const char *, long long>{"-5", -5},
                               std::pair<const char *, long long>{"-5.00", -5});
  CAPTURE(sample.first);
  auto message = order();
  message.setField(FIX::FIELD::OrderQty, sample.first);
  const auto read = from_fix_order(message);
  REQUIRE(read.has_value());
  CHECK(read->order_qty == sample.second);
}

// F-M32: a price written with more decimals than the model's two is the same
// price when the extra digits are zeros, and is accepted as exactly that
// value; a non-zero digit beyond the second is refused, never rounded.
TEST_CASE("a price with trailing zeros beyond two decimals is the same price", "[serve][mapping][f-m32]") {
  struct Sample {
    const char *text;
    long long scaled; ///< -1: refused as unsupported_price
  };
  const auto s = GENERATE(Sample{"100", 10000}, Sample{"100.0", 10000}, Sample{"100.00", 10000},
                          Sample{"100.0000", 10000}, Sample{"100.1200", 10012}, Sample{"100.010000", 10001},
                          Sample{"100.1250", -1}, Sample{"100.001", -1}, Sample{"100.0000000000000001", -1});
  CAPTURE(s.text);
  auto message = order();
  message.setField(FIX::FIELD::OrdType, "2");
  message.setField(FIX::FIELD::Price, s.text);
  const auto read = from_fix_order(message);
  if (s.scaled < 0) {
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().kind == Kind::unsupported_value);
    CHECK(read.error().tag == FIX::FIELD::Price);
    const auto violation = faulthex::serve::check_unreadable(read.error());
    REQUIRE(violation.has_value());
    CHECK(violation->code == "unsupported_price");
  } else {
    REQUIRE(read.has_value());
    REQUIRE(read->price.has_value());
    CHECK(read->price->scaled() == s.scaled);
  }
}

TEST_CASE("an internal conversion failure is not a profile violation", "[serve][mapping][p1.1]") {
  const OrderReadError internal{.kind = Kind::internal, .tag = 0, .value = {}, .detail = "failed"};
  CHECK_FALSE(faulthex::serve::check_unreadable(internal).has_value());
}

TEST_CASE("only a send around which the session stayed logged on counts as handed over",
          "[serve][handoff][p1.1]") {
  using faulthex::serve::classify_hand_off;
  using faulthex::serve::HandOff;
  // (engine accepted, logged on before, logged on after)
  CHECK(classify_hand_off(true, true, true) == HandOff::handed_to_session);
  // Not logged on throughout: neither sending nor not sending is provable.
  CHECK(classify_hand_off(true, true, false) == HandOff::submission_unconfirmed);
  CHECK(classify_hand_off(true, false, true) == HandOff::submission_unconfirmed);
  CHECK(classify_hand_off(true, false, false) == HandOff::submission_unconfirmed);
  CHECK(classify_hand_off(false, true, true) == HandOff::refused);
  CHECK(classify_hand_off(false, false, false) == HandOff::refused);
}

TEST_CASE("evidence completeness: an abandoned writer is unknown, a reported failure incomplete",
          "[serve][journal][p1.1.1]") {
  using faulthex::serve::evidence_completeness;
  // (journal finished, writer abandoned)
  CHECK(evidence_completeness(true, false) == "complete");
  CHECK(evidence_completeness(false, false) == "incomplete");
  CHECK(evidence_completeness(false, true) == "unknown");
  // finish() only abandons a writer when it does not finish, but a clean
  // finish wins whatever the flag says.
  CHECK(evidence_completeness(true, true) == "complete");
}
