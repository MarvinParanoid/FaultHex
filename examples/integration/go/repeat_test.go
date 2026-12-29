package trader

import (
	"fmt"
	"os"
	"strings"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/shopspring/decimal"
)

// The broker fills 40 @ 100.00, sends that report again (same ExecID, new
// MsgSeqNum), then fills 60 @ 101.00. The application must book the repeat
// once, by its ExecID.
//
// Run with DOUBLE_COUNT=1 to see an application that books it twice: the
// broker's run still passes, and only the comparison with the broker's book
// fails. The defect is in this example application, nowhere else.
func TestRepeatedFillIsBookedOnce(t *testing.T) {
	broker := faulthex.Start(t, "../scenarios/duplicate-partial-fill.json")
	trader := connect(t, broker)
	defer trader.Close()
	if os.Getenv("DOUBLE_COUNT") == "1" {
		trader.BookRepeatedReports()
	}
	if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
		t.Fatal(err)
	}
	order := trader.WaitDone("A1", 5*time.Second)
	trader.Close()

	result := broker.Wait(t)
	book := result.Order(t, "o1") // the broker's own book; it requires the PASS
	t.Logf("FaultHex scenario: %s", result.Verdict)
	scenarioArithmetic(t, book)
	booksAgree(t, order, book, broker.Dir)
}

// scenarioArithmetic checks the broker's book against the scenario's numbers,
// worked out by hand: 40 @ 100.00, then the rest of 100, 60 @ 101.00, is 100
// at (4000.00 + 6060.00) / 100 = 100.600000 in two executions. Without it, a
// comparison with the book proves nothing about the scenario itself.
func scenarioArithmetic(t *testing.T, book faulthex.Order) {
	t.Helper()
	cum, notional := dec("40").Add(dec("60")), dec("40").Mul(dec("100.00")).Add(dec("60").Mul(dec("101.00")))
	if book.Status != "Filled" || book.CumQty != cum.IntPart() || book.LeavesQty != 0 ||
		!dec(book.AvgPx).Equal(notional.DivRound(cum, 6)) || len(book.Trades) != 2 ||
		!executed(book).Equal(notional) {
		t.Errorf("the broker's book is not the scenario's: %s %d (leaves %d) at %s in %d trades, notional %s; want Filled %s at %s in 2, notional %s",
			book.Status, book.CumQty, book.LeavesQty, book.AvgPx, len(book.Trades), executed(book).StringFixed(2),
			cum, notional.DivRound(cum, 6).StringFixed(6), notional.StringFixed(2))
	}
}

// booksAgree compares the application's order with the broker's book, field by
// field, and prints both side by side when they differ. Like sameOrder in
// book_test.go, it belongs to this example project, not to the helper.
func booksAgree(t *testing.T, order Order, book faulthex.Order, evidence string) {
	t.Helper()
	var booked, executedTrades []string
	for _, x := range order.Trades {
		booked = append(booked, fmt.Sprintf("%s %s@%s", x.ClOrdID, x.Qty, x.Price.StringFixed(2)))
	}
	for _, x := range book.Trades {
		executedTrades = append(executedTrades, fmt.Sprintf("%s %d@%s", x.ClOrdID, x.Qty, dec(x.Px).StringFixed(2)))
	}
	rows := [][3]string{
		{"OrdStatus", book.OrdStatus, string(order.Status)},
		{"ClOrdID", book.ClOrdID, order.ClOrdID},
		{"CumQty", fmt.Sprint(book.CumQty), order.Filled.String()},
		{"AvgPx", dec(book.AvgPx).StringFixed(6), order.AvgPx().StringFixed(6)},
		{"executions", fmt.Sprint(len(book.Trades)), fmt.Sprint(len(order.Trades))},
		{"notional", executed(book).StringFixed(2), order.Cost.StringFixed(2)},
		{"trades", strings.Join(executedTrades, " "), strings.Join(booked, " ")},
	}
	var table strings.Builder
	differ := false
	fmt.Fprintf(&table, "  %-11s %-26s %s\n", "", "broker", "application")
	for _, r := range rows {
		mark := " "
		if r[1] != r[2] {
			mark, differ = "*", true
		}
		fmt.Fprintf(&table, "%s %-11s %-26s %s\n", mark, r[0], r[1], r[2])
	}
	if differ {
		t.Errorf("Application assertion: FAIL, its books differ from the broker's (*):\n%sevidence: %s", table.String(), evidence)
		return
	}
	t.Logf("Application assertion: PASS, its books are the broker's:\n%s", table.String())
}

// executed is the sum of quantity times price of the book's trades.
func executed(book faulthex.Order) decimal.Decimal {
	sum := decimal.Zero
	for _, x := range book.Trades {
		sum = sum.Add(decimal.NewFromInt(x.Qty).Mul(dec(x.Px)))
	}
	return sum
}
