// M1.2: client requests in the broker's book (BrokerLedger). The order's
// terms change only on Replaced; a pending request shows only in the status
// put on the wire; a refused request leaves the order as it was.

#include "faulthex/model/ledger.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using faulthex::model::BookOrder;
using faulthex::model::BrokerLedger;
using faulthex::model::ExecType;
using faulthex::model::LedgerErrorKind;
using faulthex::model::NewOrder;
using faulthex::model::OpenRequest;
using faulthex::model::OrdStatus;
using faulthex::model::OrdType;
using faulthex::model::Price;
using faulthex::model::RequestKind;
using faulthex::model::Side;
using faulthex::model::wire_status;

namespace {

Price px(std::string_view text) {
  const auto parsed = Price::parse(text);
  REQUIRE(parsed.has_value());
  return *parsed;
}

/// A book holding one acknowledged limit buy 100 @ 100.00 under "A1".
struct Book {
  BrokerLedger ledger{BrokerLedger::Book{}};
  int next_exec = 1;
  std::string exec() { return "E" + std::to_string(next_exec++); }

  Book() {
    REQUIRE(ledger
                .open(NewOrder{.cl_ord_id = "A1",
                               .symbol = "SYNX",
                               .side = Side::Buy,
                               .order_qty = 100,
                               .price = px("100.00"),
                               .ord_type = OrdType::Limit,
                               .time_in_force = std::nullopt,
                               .exec_inst = std::nullopt},
                      "O1")
                .has_value());
    REQUIRE(ledger.acknowledge("O1", exec()).has_value());
  }
  [[nodiscard]] BookOrder order() const { return ledger.book().orders.at(0); }
  void open(RequestKind kind, std::string cl, faulthex::model::Quantity qty = 0,
            std::optional<Price> price = std::nullopt) {
    REQUIRE(ledger
                .open_request("O1", OpenRequest{.kind = kind,
                                                .cl_ord_id = std::move(cl),
                                                .order_qty = qty,
                                                .price = price,
                                                .acknowledged = false})
                .has_value());
  }
};

} // namespace

TEST_CASE("book: the order's first version is the order as received", "[model][book][m1.2]") {
  Book b;
  const auto o = b.order();
  REQUIRE(o.versions.size() == 1);
  CHECK(o.versions[0].cl_ord_id == "A1");
  CHECK(o.versions[0].order_qty == 100);
  CHECK_FALSE(o.request);
}

TEST_CASE("book: cancel -- pending, then canceled under the request's ClOrdID", "[model][book][m1.2]") {
  Book b;
  b.open(RequestKind::cancel, "B1");
  CHECK(wire_status(b.order()) == OrdStatus::New); // not acknowledged yet: nothing on the wire
  const auto pending = b.ledger.acknowledge_request("O1", b.exec());
  REQUIRE(pending);
  CHECK(pending->exec_type == ExecType::PendingCancel);
  CHECK(pending->ord_status == OrdStatus::PendingCancel);
  CHECK(pending->cl_ord_id == "B1");
  CHECK(pending->orig_cl_ord_id == "A1");
  CHECK(b.order().status == OrdStatus::New); // the book status is unchanged; the wire shows 6
  CHECK(wire_status(b.order()) == OrdStatus::PendingCancel);

  const auto done = b.ledger.accept_cancel("O1", b.exec());
  REQUIRE(done);
  CHECK(done->exec_type == ExecType::Canceled);
  CHECK(done->ord_status == OrdStatus::Canceled);
  CHECK(done->cl_ord_id == "B1");
  CHECK(done->orig_cl_ord_id == "A1");
  CHECK(done->leaves_qty == 0);
  CHECK(b.order().cl_ord_id == "B1");
  CHECK_FALSE(b.order().request);
}

TEST_CASE("book: a trade during Pending Cancel is reported with status 6", "[model][book][m1.2]") {
  Book b;
  b.open(RequestKind::cancel, "B1");
  REQUIRE(b.ledger.acknowledge_request("O1", b.exec()));
  const auto trade = b.ledger.execute("O1", b.exec(), 30, px("100.00"));
  REQUIRE(trade);
  CHECK(trade->exec_type == ExecType::Trade);
  CHECK(trade->ord_status == OrdStatus::PendingCancel);
  CHECK(trade->cl_ord_id == "A1"); // the order's current ClOrdID: the request is not accepted
  CHECK(trade->cum_qty == 30);
  CHECK(trade->leaves_qty == 70);
  const auto done = b.ledger.accept_cancel("O1", b.exec());
  REQUIRE(done);
  CHECK(done->cum_qty == 30);
  CHECK(done->leaves_qty == 0);
}

TEST_CASE("book: filled during Pending Cancel, the request can only be refused", "[model][book][m1.2]") {
  Book b;
  b.open(RequestKind::cancel, "B1");
  REQUIRE(b.ledger.acknowledge_request("O1", b.exec()));
  const auto fill = b.ledger.execute("O1", b.exec(), 100, px("100.00"));
  REQUIRE(fill);
  CHECK(fill->ord_status == OrdStatus::PendingCancel);
  const auto accept = b.ledger.accept_cancel("O1", b.exec());
  REQUIRE_FALSE(accept);
  CHECK(accept.error().kind == LedgerErrorKind::order_closed);
  const auto refusal = b.ledger.refuse_request("O1");
  REQUIRE(refusal);
  CHECK(refusal->cl_ord_id == "B1");
  CHECK(refusal->orig_cl_ord_id == "A1");
  CHECK(refusal->ord_status == OrdStatus::Filled);
  CHECK(wire_status(b.order()) == OrdStatus::Filled);
}

TEST_CASE("book: replace -- old terms until Replaced, new ones after", "[model][book][m1.2]") {
  Book b;
  REQUIRE(b.ledger.execute("O1", b.exec(), 40, px("100.00")));
  b.open(RequestKind::replace, "B1", 80, px("101.00"));
  const auto pending = b.ledger.acknowledge_request("O1", b.exec());
  REQUIRE(pending);
  CHECK(pending->exec_type == ExecType::PendingReplace);
  CHECK(pending->ord_status == OrdStatus::PendingReplace);
  CHECK(pending->order_qty == 100); // still the old terms
  const auto trade = b.ledger.execute("O1", b.exec(), 20, px("100.00"));
  REQUIRE(trade);
  CHECK(trade->ord_status == OrdStatus::PendingReplace);
  CHECK(trade->leaves_qty == 40);
  const auto replaced = b.ledger.accept_replace("O1", b.exec());
  REQUIRE(replaced);
  CHECK(replaced->exec_type == ExecType::Replaced);
  CHECK(replaced->ord_status == OrdStatus::PartiallyFilled);
  CHECK(replaced->order_qty == 80);
  CHECK(replaced->cum_qty == 60);
  CHECK(replaced->leaves_qty == 20);
  CHECK(replaced->cl_ord_id == "B1");
  CHECK(replaced->orig_cl_ord_id == "A1");
  const auto o = b.order();
  CHECK(o.price == px("101.00"));
  REQUIRE(o.versions.size() == 2);
  CHECK(o.versions[1].cl_ord_id == "B1");
  CHECK(o.versions[1].order_qty == 80);
}

TEST_CASE("book: a replace below what is executed fills the order", "[model][book][m1.2]") {
  Book b;
  REQUIRE(b.ledger.execute("O1", b.exec(), 60, px("100.00")));
  b.open(RequestKind::replace, "B1", 50, px("100.00"));
  const auto replaced = b.ledger.accept_replace("O1", b.exec());
  REQUIRE(replaced);
  CHECK(replaced->order_qty == 60);
  CHECK(replaced->leaves_qty == 0);
  CHECK(replaced->ord_status == OrdStatus::Filled);
}

TEST_CASE("book: a refused replace keeps the order as it was", "[model][book][m1.2]") {
  Book b;
  b.open(RequestKind::replace, "B1", 80, px("101.00"));
  REQUIRE(b.ledger.acknowledge_request("O1", b.exec()));
  const auto before = b.order();
  const auto refusal = b.ledger.refuse_request("O1");
  REQUIRE(refusal);
  CHECK(refusal->kind == RequestKind::replace);
  CHECK(refusal->ord_status == OrdStatus::New);
  const auto after = b.order();
  CHECK(after.cl_ord_id == "A1");
  CHECK(after.order_qty == 100);
  CHECK(after.price == px("100.00"));
  CHECK(after.versions == before.versions);
  CHECK_FALSE(after.request);
}

TEST_CASE("book: one open request per order, and none on a done order", "[model][book][m1.2]") {
  Book b;
  b.open(RequestKind::cancel, "B1");
  const auto second =
      b.ledger.open_request("O1", OpenRequest{.kind = RequestKind::replace,
                                              .cl_ord_id = "C1",
                                              .order_qty = 50,
                                              .price = px("100.00"),
                                              .acknowledged = false});
  REQUIRE_FALSE(second);
  CHECK(second.error().kind == LedgerErrorKind::invalid_transition);
  CHECK(b.order().request->cl_ord_id == "B1"); // the open request is not touched

  Book done;
  REQUIRE(done.ledger.execute("O1", done.exec(), 100, px("100.00")));
  const auto late = done.ledger.open_request(
      "O1", OpenRequest{.kind = RequestKind::cancel, .cl_ord_id = "B1", .order_qty = 0, .price = std::nullopt,
                        .acknowledged = false});
  CHECK_FALSE(late);
}

TEST_CASE("book: answers without a request are refused", "[model][book][m1.2]") {
  Book b;
  CHECK_FALSE(b.ledger.acknowledge_request("O1", b.exec()));
  CHECK_FALSE(b.ledger.accept_cancel("O1", b.exec()));
  CHECK_FALSE(b.ledger.accept_replace("O1", b.exec()));
  CHECK_FALSE(b.ledger.refuse_request("O1"));
  b.open(RequestKind::cancel, "B1");
  CHECK_FALSE(b.ledger.accept_replace("O1", b.exec())); // the wrong kind
  REQUIRE(b.ledger.acknowledge_request("O1", b.exec()));
  CHECK_FALSE(b.ledger.acknowledge_request("O1", b.exec())); // pending once
}

// FIX17-06: a ClOrdID the book knows names one order. The run refuses a reuse
// before it gets here; the book does not rely on that.
TEST_CASE("book: no two orders go by one ClOrdID", "[model][book][fix17-06]") {
  Book book;
  const auto new_order = [](std::string cl) {
    return NewOrder{.cl_ord_id = std::move(cl),
                    .symbol = "SYNX",
                    .side = Side::Buy,
                    .order_qty = 50,
                    .price = px("99.00"),
                    .ord_type = OrdType::Limit,
                    .time_in_force = std::nullopt,
                    .exec_inst = std::nullopt};
  };
  const auto refused = [&](const std::string &cl) {
    INFO("ClOrdID " << cl);
    const auto before = book.ledger.book();
    const auto opened = book.ledger.open(new_order(cl), "O9");
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().kind == LedgerErrorKind::duplicate_order);
    CHECK(book.ledger.book() == before);
  };
  refused("A1"); // current
  book.open(RequestKind::replace, "B1", 80, px("101.00"));
  refused("B1"); // of the open request
  REQUIRE(book.ledger.accept_replace("O1", book.exec()).has_value());
  refused("A1"); // replaced since
  refused("B1"); // current by the replace
  book.open(RequestKind::cancel, "C1");
  REQUIRE(book.ledger.refuse_request("O1").has_value());

  // The book forgets a refused request's ClOrdID; the run does not.
  REQUIRE(book.ledger.open(new_order("D1"), "O2").has_value());
  REQUIRE(book.ledger.acknowledge("O2", book.exec()).has_value());
  for (const char *cl : {"A1", "B1", "D1"}) { // a request cannot take one either
    INFO("ClOrdID " << cl);
    const auto before = book.ledger.book();
    const auto opened = book.ledger.open_request("O2", OpenRequest{.kind = RequestKind::cancel,
                                                                   .cl_ord_id = cl,
                                                                   .order_qty = 0,
                                                                   .price = std::nullopt,
                                                                   .acknowledged = false});
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().kind == LedgerErrorKind::duplicate_order);
    CHECK(book.ledger.book() == before);
  }
}
