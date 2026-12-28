package trader

// Not an example to copy: these check what a user sees when a test must fail.
// Each runs itself again in a child process and reads the child's output.

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/quickfixgo/quickfix"
)

func red(t *testing.T, body func(t *testing.T), want ...string) {
	t.Helper()
	if os.Getenv("TRADER_TEST_CHILD") == t.Name() {
		body(t)
		return
	}
	tmp := t.TempDir()
	cmd := exec.Command(os.Args[0], "-test.v", "-test.timeout=60s", "-test.run=^"+t.Name()+"$")
	cmd.Env = append(os.Environ(), "TRADER_TEST_CHILD="+t.Name(), "TMPDIR="+tmp, "TEMP="+tmp, "TMP="+tmp, "FAULTHEX_RUNS=")
	out, err := cmd.CombinedOutput()
	if err == nil || !strings.Contains(string(out), "--- FAIL: "+t.Name()) {
		t.Fatalf("the test must fail: %v\n%s", err, out)
	}
	for _, w := range want {
		if !strings.Contains(string(out), w) {
			t.Errorf("the output lacks %q:\n%s", w, out)
		}
	}
	if kept, _ := filepath.Glob(filepath.Join(tmp, "faulthex-*", "run", "summary.json")); len(kept) != 1 {
		t.Errorf("kept %v, want the evidence of one run", kept)
	}
	t.Logf("the child failed as it must:\n%s", out)
}

func TestRedOwnAssertionAfterBrokerPass(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, "../scenarios/filled.json")
		trader := connect(t, broker)
		_ = trader.Buy("A1", "SYNX", dec("100"))
		order := trader.WaitDone("A1", 5*time.Second)
		trader.Close()
		broker.Wait(t).RequirePass(t)
		t.Fatalf("filled %s, want 50", order.Filled)
	}, "filled 100, want 50", "FaultHex scenario: PASS", "evidence: ")
}

func TestRedForgottenWait(t *testing.T) {
	red(t, func(t *testing.T) {
		trader := connect(t, faulthex.Start(t, "../scenarios/filled.json"))
		t.Cleanup(trader.Close)
		_ = trader.Buy("A1", "SYNX", dec("7"))
	}, "FaultHex scenario: ERROR", "script o1: OrderQty (38) expected 100, observed 7", "reason: ended_by_policy")
}

func TestRedWrongSenderCompID(t *testing.T) {
	red(t, func(t *testing.T) { connectAs(t, "SOMEBODY", "SIM_BROKER") },
		"no Logon", "before the run was interrupted", "not the expected SenderCompID (49)", "SenderCompID SIM_INITIATOR")
}

func TestRedWrongTargetCompID(t *testing.T) {
	red(t, func(t *testing.T) { connectAs(t, "SIM_INITIATOR", "SOMEBODY") },
		"no Logon", "not the expected TargetCompID (56)", "TargetCompID SIM_BROKER")
}

// connectAs gives up before the broker does, as an impatient client would.
func connectAs(t *testing.T, sender, target string) {
	wrong := *faulthex.Start(t, "../scenarios/filled.json")
	wrong.Initiator, wrong.BrokerCompID = sender, target
	if _, err := Connect(strings.NewReader(settingsFor(&wrong)), 2*time.Second); err != nil {
		t.Fatal(err)
	}
}

func TestRedNoClient(t *testing.T) {
	red(t, func(t *testing.T) {
		faulthex.Start(t, "../scenarios/filled.json", faulthex.Options{LogonTimeout: time.Second}).Wait(t).RequirePass(t)
	}, "No FIX session was established before the Logon timeout.", "Check that the client connects to")
}

// misreader is the application with a defect of its own: it takes a report for
// another. FaultHex cannot see that; its PASS stands.
type misreader struct {
	*Trader
	misread func(*quickfix.Body)
}

func (m misreader) FromApp(report *quickfix.Message, id quickfix.SessionID) quickfix.MessageRejectError {
	m.misread(&report.Body)
	return m.Trader.FromApp(report, id)
}

func connectMisreader(t *testing.T, broker *faulthex.Broker, misread func(*quickfix.Body)) *Trader {
	t.Helper()
	own := newTrader()
	trader, err := own.connect(misreader{own, misread}, strings.NewReader(settingsFor(broker)), 10*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	return trader
}

// is says whether the report has the value in the field.
func is(b *quickfix.Body, tag quickfix.Tag, value string) bool {
	got, err := b.GetString(tag)
	return err == nil && got == value
}

func TestRedLostExecution(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, "../scenarios/partial-then-replace-expected.json")
		order := replaceAfterAFill(t, connectMisreader(t, broker, func(b *quickfix.Body) {
			if is(b, 150, "F") && is(b, 39, "2") { // takes the last fill for a mere change of status
				b.SetString(150, "0")
			}
		}))
		sameOrder(t, order, broker.Wait(t).Order(t, "o1"))
	}, `status 2 as A2, 40 at 100 ["A1 40 at 100"]`,
		`status 2 as A2, 150 at 100.733333 ["A1 40 at 100" "A2 110 at 101"]`, "FaultHex scenario: PASS", "evidence: ")
}

func TestRedInventedExecution(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, "../scenarios/rejected.json")
		trader := connectMisreader(t, broker, func(b *quickfix.Body) {
			if is(b, 150, "8") { // books every report that ends an order as an execution
				b.SetString(150, "F")
				b.SetString(32, "100")
				b.SetString(31, "0")
			}
		})
		defer trader.Close()
		_ = trader.Buy("A1", "SYNX", dec("100"))
		order := trader.WaitDone("A1", 5*time.Second)
		trader.Close()
		sameOrder(t, order, broker.Wait(t).Order(t, "o1"))
	}, `status 8 as A1, 100 at 0 ["A1 100 at 0"]`, `status 8 as A1, 0 at 0 []`, "FaultHex scenario: PASS", "evidence: ")
}

// The status, the quantities and the money are right; only the identity is not.
func TestRedStaleClOrdID(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, "../scenarios/partial-then-replace-expected.json")
		order := replaceAfterAFill(t, connectMisreader(t, broker, func(b *quickfix.Body) {
			b.SetString(11, "A1") // never notices that A2 has replaced it
		}))
		sameOrder(t, order, broker.Wait(t).Order(t, "o1"))
	}, `status 2 as A1, 150 at 100.733333 ["A1 40 at 100" "A1 110 at 101"]`,
		`status 2 as A2, 150 at 100.733333 ["A1 40 at 100" "A2 110 at 101"]`, "FaultHex scenario: PASS", "evidence: ")
}
