package trader

import (
	"os"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/quickfixgo/enum"
)

// The broker fills 40 @ 100.00, sends that report again (same ExecID, new
// MsgSeqNum), then fills 60 @ 101.00. It executes 100 at
// (40 × 100.00 + 60 × 101.00) / 100 = 100.6, in two executions. An application
// that books the repeat has 140 at 14060.00 / 140 = 100.428571, in three.
//
// Run with DOUBLE_COUNT=1 to see that application: the broker's run still
// passes, and only this test's own check of the books fails.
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
	result.RequirePass(t)
	t.Logf("broker verdict: %s", result.Verdict)

	if order.Status != enum.OrdStatus_FILLED || !order.Filled.Equal(dec("100")) ||
		!order.AvgPx().Equal(dec("100.6")) || order.Executions != 2 {
		t.Errorf("the application's books differ from what the broker executed:\n"+
			"               broker      application\n"+
			"  OrdStatus    %-11s %s\n"+
			"  CumQty       %-11s %s\n"+
			"  AvgPx        %-11s %s\n"+
			"  executions   %-11d %d\n"+
			"evidence: %s",
			enum.OrdStatus_FILLED, order.Status, "100", order.Filled,
			"100.600000", order.AvgPx().StringFixed(6), 2, order.Executions, broker.Dir)
	}
}
