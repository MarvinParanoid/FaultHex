package trader

import (
	"fmt"
	"os"
	"strings"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/quickfixgo/enum"
	"github.com/shopspring/decimal"
)

// connect points the application at the broker. A project writes this once.
func connect(t *testing.T, broker *faulthex.Broker) *Trader {
	t.Helper()
	trader, err := Connect(strings.NewReader(settingsFor(broker)), 10*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	return trader
}

func settingsFor(broker *faulthex.Broker) string {
	return fmt.Sprintf(`[DEFAULT]
ConnectionType=initiator
SocketConnectHost=%s
SocketConnectPort=%d
HeartBtInt=30
[SESSION]
BeginString=FIX.4.4
SenderCompID=%s
TargetCompID=%s
`, broker.Host, broker.Port, broker.Initiator, broker.BrokerCompID)
}

// dec compares by value: dec("100.6") equals dec("100.600000"), which the
// strings do not.
func dec(s string) decimal.Decimal { return decimal.RequireFromString(s) }

// The columns after the scenario are what the application must have booked. They
// are worked out by hand from the scenario, not read from FaultHex, whose PASS
// says nothing about them. A new scenario is a new JSON file and a line here.
func TestOrderState(t *testing.T) {
	for _, c := range []struct {
		scenario      string
		status        enum.OrdStatus
		filled, avgPx string
		executions    int
	}{
		{"filled", enum.OrdStatus_FILLED, "100", "100", 1},
		{"partial-then-filled", enum.OrdStatus_FILLED, "100", "100.6", 2}, // (40*100 + 60*101) / 100
		{"partial-then-canceled", enum.OrdStatus_CANCELED, "40", "100.1", 1},
		{"rejected", enum.OrdStatus_REJECTED, "0", "0", 0}, // the broker did its part: still a PASS
	} {
		t.Run(c.scenario, func(t *testing.T) {
			broker := faulthex.Start(t, "../scenarios/"+c.scenario+".json")
			trader := connect(t, broker)
			defer trader.Close()
			if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
				t.Fatal(err)
			}
			order := trader.WaitDone("A1", 5*time.Second)
			if order.Status != c.status || !order.Filled.Equal(dec(c.filled)) ||
				!order.AvgPx().Equal(dec(c.avgPx)) || len(order.Trades) != c.executions {
				t.Errorf("booked status %s, %s at %s in %d executions; want %s, %s at %s in %d",
					order.Status, order.Filled, order.AvgPx(), len(order.Trades),
					c.status, c.filled, c.avgPx, c.executions)
			}
			trader.Close()
			result := broker.Wait(t)
			result.RequirePass(t)
			result.RequireNoWarnings(t)
		})
	}
}

// The scenario wants 100. This test is about sending something else, so it
// names the outcome it expects, with the reason.
func TestWrongQuantityIsRefused(t *testing.T) {
	broker := faulthex.Start(t, "../scenarios/filled.json")
	trader := connect(t, broker)
	defer trader.Close()
	if err := trader.Buy("A1", "SYNX", dec("7")); err != nil {
		t.Fatal(err)
	}
	broker.Wait(t).RequireError(t, "ended_by_policy")
}

// The application's own configuration file, unchanged: the broker takes the
// port and the CompIDs the file names. Such tests cannot run in parallel.
func TestExistingConfiguration(t *testing.T) {
	broker := faulthex.Start(t, "../scenarios/filled.json",
		faulthex.Options{Port: 15044, Initiator: "DESK1", BrokerCompID: "VENUE"})
	settings, err := os.Open("testdata/desk1.cfg")
	if err != nil {
		t.Fatal(err)
	}
	defer settings.Close()
	trader, err := Connect(settings, 10*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer trader.Close()
	if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
		t.Fatal(err)
	}
	if order := trader.WaitDone("A1", 5*time.Second); order.Status != enum.OrdStatus_FILLED ||
		!order.Filled.Equal(dec("100")) || !order.AvgPx().Equal(dec("100")) {
		t.Errorf("order %+v", order)
	}
	trader.Close()
	broker.Wait(t).RequirePass(t)
}

// QuickFIX/Go registers sessions per process: parallel tests need their own CompIDs.
func TestParallel(t *testing.T) {
	for i := range 8 {
		t.Run(fmt.Sprint(i), func(t *testing.T) {
			t.Parallel()
			broker := faulthex.Start(t, "../scenarios/partial-then-filled.json",
				faulthex.Options{Initiator: fmt.Sprintf("TRADER%d", i)})
			trader := connect(t, broker)
			defer trader.Close()
			if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
				t.Fatal(err)
			}
			if order := trader.WaitDone("A1", 5*time.Second); order.Status != enum.OrdStatus_FILLED ||
				!order.Filled.Equal(dec("100")) || !order.AvgPx().Equal(dec("100.6")) {
				t.Errorf("order %+v", order)
			}
			trader.Close()
			broker.Wait(t).RequirePass(t)
		})
	}
}
