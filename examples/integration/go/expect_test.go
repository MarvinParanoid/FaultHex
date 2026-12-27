package trader

// A scenario that waits for the application to cancel its order (an expect
// step). FaultHex decides whether the request came, came in time and was the
// right one; the test names the outcome it expects, with the reason.

import (
	"io"
	"net"
	"sync"
	"testing"
	"time"

	faulthex "github.com/MarvinParanoid/FaultHex/helpers/go"
	"github.com/quickfixgo/enum"
)

const cancelExpected = "../scenarios/cancel-expected.json"

// session buys, waits for the acknowledgement, runs act and waits for FaultHex
// while the application is still logged on: the broker logs out by itself.
// broker is where the application connects; result is FaultHex's.
func session(t *testing.T, broker, at *faulthex.Broker, act func(*Trader)) *faulthex.Result {
	t.Helper()
	trader := connect(t, at)
	defer trader.Close()
	if err := trader.Buy("A1", "SYNX", dec("100")); err != nil {
		t.Fatal(err)
	}
	if order := trader.WaitStatus("A1", enum.OrdStatus_NEW, 5*time.Second); order.Status != enum.OrdStatus_NEW {
		t.Fatalf("no acknowledgement: %+v", order)
	}
	act(trader)
	return broker.Wait(t)
}

func nothing(*Trader) {}

func replaceInstead(trader *Trader) { _ = trader.Replace("A1", "A2", "SYNX", dec("50")) }

// cutter stands between the application and FaultHex and can cut the
// connection, as a network failure would; QuickFIX/Go has no way to drop its
// connection without a Logout.
type cutter struct {
	listener net.Listener
	mu       sync.Mutex
	conns    []net.Conn
}

func newCutter(t *testing.T, broker *faulthex.Broker) (*cutter, *faulthex.Broker) {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	c := &cutter{listener: listener}
	t.Cleanup(c.cut)
	go func() {
		for {
			client, err := listener.Accept()
			if err != nil {
				return
			}
			upstream, err := net.Dial("tcp", broker.Address())
			if err != nil {
				client.Close()
				return
			}
			c.mu.Lock()
			c.conns = append(c.conns, client, upstream)
			c.mu.Unlock()
			go func() { _, _ = io.Copy(upstream, client) }()
			go func() { _, _ = io.Copy(client, upstream) }()
		}
	}()
	via := *broker
	via.Host, via.Port = "127.0.0.1", listener.Addr().(*net.TCPAddr).Port
	return c, &via
}

func (c *cutter) cut() {
	c.listener.Close()
	c.mu.Lock()
	defer c.mu.Unlock()
	for _, conn := range c.conns {
		conn.Close()
	}
	c.conns = nil
}

func TestMissingCancelIsTheExpectedFail(t *testing.T) {
	broker := faulthex.Start(t, cancelExpected)
	session(t, broker, broker, nothing).RequireFail(t, "client_expectation")
}

func TestLostConnectionIsAnErrorNotAFail(t *testing.T) {
	broker := faulthex.Start(t, cancelExpected)
	cutter, via := newCutter(t, broker)
	session(t, broker, via, func(*Trader) { cutter.cut() }).RequireError(t, "connection_lost")
}

// F-I15 with M1.2: what a test of the client's cancel or replace prints when it
// must fail.

func TestRedWrongReplaceWherePassIsExpected(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, cancelExpected)
		session(t, broker, broker, replaceInstead).RequirePass(t)
	}, "FaultHex scenario: FAIL", "expected OrderCancelRequest", "received an OrderCancelReplaceRequest",
		"reason: client_expectation")
}

func TestRedLostConnectionIsNoFail(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, cancelExpected)
		cutter, via := newCutter(t, broker)
		session(t, broker, via, func(*Trader) { cutter.cut() }).RequireFail(t, "client_expectation")
	}, "FaultHex scenario: ERROR, want FAIL (client_expectation)", "reason: connection_lost")
}

func TestRedFailForAnotherReason(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, cancelExpected)
		session(t, broker, broker, nothing).RequireFail(t, "broker_invariant")
	}, "FAIL for another reason: client_expectation, want broker_invariant")
}

func TestRedErrorForAnotherReason(t *testing.T) {
	red(t, func(t *testing.T) {
		broker := faulthex.Start(t, cancelExpected)
		cutter, via := newCutter(t, broker)
		session(t, broker, via, func(*Trader) { cutter.cut() }).RequireError(t, "initiator_logout")
	}, "ERROR for another reason: connection_lost, want initiator_logout")
}
