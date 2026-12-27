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
