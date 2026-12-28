package trader

// The application's orders against the broker's own book. The numbers of
// trader_test.go are worked out by hand; here FaultHex tells what it executed,
// so a new scenario needs no new numbers. A comparison finds what the
// application lost, invented or booked wrongly, not what a scenario fails to
// do: keep some tests with numbers of your own.

import (
	"fmt"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/quickfixgo/enum"
)

// sameOrder compares the application's order with the broker's. It is not part
// of the helper: a project writes this once, for the order model it has.
func sameOrder(t *testing.T, order Order, book faulthex.Order) {
	t.Helper()
	var booked, executed []string
	for _, x := range order.Trades {
		booked = append(booked, fmt.Sprintf("%s %s at %s", x.ClOrdID, x.Qty, x.Price))
	}
	for _, x := range book.Trades {
		executed = append(executed, fmt.Sprintf("%s %d at %s", x.ClOrdID, x.Qty, dec(x.Px)))
	}
	got := fmt.Sprintf("status %s as %s, %s at %s %q", order.Status, order.ClOrdID, order.Filled, order.AvgPx(), booked)
	want := fmt.Sprintf("status %s as %s, %d at %s %q", book.OrdStatus, book.ClOrdID, book.CumQty, dec(book.AvgPx), executed)
	if got != want {
		t.Errorf("the application booked\n  %s\nthe broker\n  %s", got, want)
	}
}

func TestOneOrderAgainstTheBook(t *testing.T) {
	for _, scenario := range []string{"filled", "partial-then-filled", "partial-then-canceled", "rejected"} {
		t.Run(scenario, func(t *testing.T) {
			broker := faulthex.Start(t, "../scenarios/"+scenario+".json")
			trader := connect(t, broker)
			defer trader.Close()
			if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
				t.Fatal(err)
			}
			order := trader.WaitDone("A1", 5*time.Second)
			trader.Close()
			sameOrder(t, order, broker.Wait(t).Order(t, "o1")) // Order requires the PASS
		})
	}
}

// A trade belongs to the version it executed under: the first stays A1's after
// A2 has replaced it.
func TestReplaceAgainstTheBook(t *testing.T) {
	broker := faulthex.Start(t, "../scenarios/partial-then-replace-expected.json")
	order := replaceAfterAFill(t, connect(t, broker))
	book := broker.Wait(t).Order(t, "o1")
	sameOrder(t, order, book)
	if len(book.Trades) != 2 || book.Trades[0].ClOrdID != "A1" || book.Trades[1].ClOrdID != "A2" {
		t.Errorf("trades %+v, want one of A1 and one of A2", book.Trades)
	}
}

func replaceAfterAFill(t *testing.T, trader *Trader) Order {
	t.Helper()
	defer trader.Close()
	if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
		t.Fatal(err)
	}
	trader.WaitStatus("A1", enum.OrdStatus_PARTIALLY_FILLED, 5*time.Second)
	if err := trader.Replace("A1", "A2", "SYNX", dec("150")); err != nil {
		t.Fatal(err)
	}
	return trader.WaitDone("A1", 5*time.Second)
}

// Each order is found by its id in the scenario, whichever came or ended first.
func TestTwoOrdersAgainstTheBook(t *testing.T) {
	broker := faulthex.Start(t, "../scenarios/two-orders.json")
	trader := connect(t, broker)
	defer trader.Close()
	for id, quantity := range map[string]string{"L": "100", "S": "50"} {
		if err := trader.Buy(id, "SYNX", dec(quantity)); err != nil {
			t.Fatal(err)
		}
	}
	large, small := trader.WaitDone("L", 5*time.Second), trader.WaitDone("S", 5*time.Second)
	trader.Close()
	result := broker.Wait(t)
	sameOrder(t, large, result.Order(t, "large"))
	sameOrder(t, small, result.Order(t, "small"))
}

// The book opens once the test has named the outcome. It shows what the broker
// did until then.
func TestBookAfterAnExpectedFail(t *testing.T) {
	broker := faulthex.Start(t, cancelExpected)
	result := session(t, broker, broker, nothing)
	result.RequireFail(t, "client_expectation")
	if book := result.Order(t, "o1"); book.Status != "New" || book.CumQty != 0 || len(book.Trades) != 0 {
		t.Errorf("the broker's book: %v", book)
	}
}

func TestBookAfterAnExpectedError(t *testing.T) {
	broker := faulthex.Start(t, cancelExpected)
	cutter, via := newCutter(t, broker)
	result := session(t, broker, via, func(*Trader) { cutter.cut() })
	result.RequireError(t, "connection_lost")
	if book := result.Order(t, "o1"); book.Status != "New" || book.CumQty != 0 || len(book.Trades) != 0 {
		t.Errorf("the broker's book: %v", book)
	}
}
