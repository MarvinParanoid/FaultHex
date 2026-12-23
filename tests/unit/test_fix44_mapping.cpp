// P1.1 -- the FIX 4.4 status mapping, checked on the wire tags themselves.
//
// The status pairs are read back as raw tag text, not through from_fix_report:
// a mapping that is wrong the same way in both directions round-trips
// perfectly and still sends a filled order out as 39=0.

#include "fixtures/fix44_mapping.hpp"

#include "faulthex/model/order.hpp"

#include <catch2/catch_test_macros.hpp>

#include <quickfix/FixFields.h>

#include <string>

using namespace faulthex::model;
using faulthex::fixtures::from_fix_report;
using faulthex::fixtures::to_fix;

namespace {

ExecutionReport report(ExecType type, OrdStatus status, Quantity cum, Quantity leaves) {
  const bool trade = type == ExecType::Trade;
  return ExecutionReport{
      .order_id = "BROKER-001",
      .cl_ord_id = "CLIENT-ORDER-001",
      .exec_id = trade ? "TRADE-001" : "ACK-001",
      .exec_type = type,
      .ord_status = status,
      .order_qty = cum + leaves,
      .last_qty = trade ? std::optional<Quantity>{cum} : std::nullopt,
      .last_px = trade ? std::optional<Price>{Price::from_scaled(10'100)} : std::nullopt,
      .cum_qty = cum,
      .leaves_qty = leaves,
      .avg_px = trade ? Price::from_scaled(10'060) : Price{},
      .symbol = "TEST",
      .side = Side::Buy,
      .poss_dup = false,
  };
}

std::string tag(const FIX::Message &message, int number) {
  REQUIRE(message.isSetField(number));
  return message.getField(number);
}

} // namespace

TEST_CASE("New maps to 150=0 39=0 and back", "[fix44][mapping][p1.1]") {
  const auto original = report(ExecType::New, OrdStatus::New, 0, 100);
  const auto message = to_fix(original);
  REQUIRE(message.has_value());
  CHECK(tag(*message, FIX::FIELD::ExecType) == "0");
  CHECK(tag(*message, FIX::FIELD::OrdStatus) == "0");
  CHECK(tag(*message, FIX::FIELD::CumQty) == "0");
  CHECK(tag(*message, FIX::FIELD::LeavesQty) == "100");
  CHECK_FALSE(message->isSetField(FIX::FIELD::LastQty));
  CHECK_FALSE(message->isSetField(FIX::FIELD::LastPx));

  const auto back = from_fix_report(*message);
  REQUIRE(back.has_value());
  CHECK(*back == original);
}

TEST_CASE("PartiallyFilled maps to 150=F 39=1 and back", "[fix44][mapping][p1.1]") {
  const auto original = report(ExecType::Trade, OrdStatus::PartiallyFilled, 40, 60);
  const auto message = to_fix(original);
  REQUIRE(message.has_value());
  CHECK(tag(*message, FIX::FIELD::ExecType) == "F");
  CHECK(tag(*message, FIX::FIELD::OrdStatus) == "1");
  CHECK(tag(*message, FIX::FIELD::LeavesQty) == "60");

  const auto back = from_fix_report(*message);
  REQUIRE(back.has_value());
  CHECK(*back == original);
}

TEST_CASE("Filled maps to 150=F 39=2 with every quantity and price on the wire",
          "[fix44][mapping][p1.1]") {
  const auto original = report(ExecType::Trade, OrdStatus::Filled, 100, 0);
  const auto message = to_fix(original);
  REQUIRE(message.has_value());
  CHECK(tag(*message, FIX::FIELD::ExecType) == "F");
  CHECK(tag(*message, FIX::FIELD::OrdStatus) == "2");
  CHECK(tag(*message, FIX::FIELD::LastQty) == "100");
  CHECK(tag(*message, FIX::FIELD::CumQty) == "100");
  CHECK(tag(*message, FIX::FIELD::LeavesQty) == "0");
  CHECK(tag(*message, FIX::FIELD::LastPx) == "101.00");
  CHECK(tag(*message, FIX::FIELD::AvgPx) == "100.60");
  CHECK(tag(*message, FIX::FIELD::OrderQty) == "100");

  const auto back = from_fix_report(*message);
  REQUIRE(back.has_value());
  CHECK(*back == original);
  CHECK(back->ord_status == OrdStatus::Filled);
}

TEST_CASE("a status pair outside the table is refused on the way out",
          "[fix44][mapping][p1.1]") {
  // PendingNew is the client's own; it was never the broker's to send.
  CHECK_FALSE(to_fix(report(ExecType::New, OrdStatus::PendingNew, 0, 100)).has_value());
  CHECK_FALSE(to_fix(report(ExecType::Trade, OrdStatus::PendingNew, 40, 60)).has_value());
  // The old fallback sent each of these as 39=0.
  CHECK_FALSE(to_fix(report(ExecType::New, OrdStatus::Filled, 100, 0)).has_value());
  CHECK_FALSE(to_fix(report(ExecType::New, OrdStatus::PartiallyFilled, 40, 60)).has_value());
  CHECK_FALSE(to_fix(report(ExecType::Trade, OrdStatus::New, 40, 60)).has_value());
}

TEST_CASE("an unsupported or contradictory status is refused on the way in",
          "[fix44][mapping][p1.1]") {
  auto filled = to_fix(report(ExecType::Trade, OrdStatus::Filled, 100, 0));
  REQUIRE(filled.has_value());

  SECTION("an OrdStatus this fixture does not model") {
    for (const char *status : {"4", "8", "A", "C", "E"}) { // canceled, rejected, ...
      CAPTURE(status);
      auto message = *filled;
      message.setField(FIX::FIELD::OrdStatus, status);
      CHECK_FALSE(from_fix_report(message).has_value());
    }
  }

  SECTION("an ExecType and OrdStatus that contradict each other") {
    auto message = *filled;
    message.setField(FIX::FIELD::ExecType, "0"); // New, claiming Filled
    CHECK_FALSE(from_fix_report(message).has_value());

    auto trade_new = *filled;
    trade_new.setField(FIX::FIELD::OrdStatus, "0"); // Trade, claiming New
    CHECK_FALSE(from_fix_report(trade_new).has_value());
  }

  SECTION("Filled with quantity still left") {
    auto message = *filled;
    message.setField(FIX::FIELD::LeavesQty, "5");
    CHECK_FALSE(from_fix_report(message).has_value());
  }

  SECTION("PartiallyFilled with nothing left") {
    auto message = *filled;
    message.setField(FIX::FIELD::OrdStatus, "1");
    CHECK_FALSE(from_fix_report(message).has_value());
  }

  SECTION("the unmodified message is accepted, so the refusals above are about the edit") {
    CHECK(from_fix_report(*filled).has_value());
  }
}
