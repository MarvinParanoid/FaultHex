package faulthex

// The broker's book: Result.Order and Result.Orders. The books are written
// here, as FaultHex writes them, and then damaged. Books of the real FaultHex:
// examples/integration/go.

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

type object = map[string]any

const cutID = "\u2026[+1 bytes]"

// anOrder is filled in two versions, one trade in each; one request was refused.
func anOrder(script, first, last string) object {
	return object{
		"script": script, "order_id": "SIM-" + script, "cl_ord_id": last, "symbol": "SYNX", "side": "Buy",
		"ord_type": "Limit", "order_qty": 100, "price": "101.00", "status": "Filled", "cum_qty": 100, "leaves_qty": 0,
		"avg_px": "100.600000",
		"versions": []object{{"cl_ord_id": first, "order_qty": 100, "price": "100.00", "exec_id": nil},
			{"cl_ord_id": last, "order_qty": 100, "price": "101.00", "exec_id": "E3"}},
		"trades": []object{{"exec_id": "E2", "cl_ord_id": first, "qty": 40, "px": "100.00", "event_id": 7},
			{"exec_id": "E4", "cl_ord_id": last, "qty": 60, "px": "101.00", "event_id": 9}},
		"cancel_rejects": []object{{"cl_ord_id": "R", "orig_cl_ord_id": first, "sent_orig_cl_ord_id": "not shown", "cxl_rej_reason": 2, "text": "not shown"}},
		"exec_ids":       []string{"E1", "E2", "E3", "E4"}, "request": nil, "reports": []any{},
	}
}

func bookOf(orders ...object) object {
	return object{"schema": "faulthex.broker_state/1", "orders": append([]object{}, orders...)}
}

// summaryOf is what summary.json says about them; free scripts took no order.
func summaryOf(free []string, cut []string, orders ...object) object {
	scripts := []object{}
	for _, o := range orders {
		scripts = append(scripts, object{"id": o["script"], "order_id": o["order_id"]})
	}
	for _, f := range free {
		scripts = append(scripts, object{"id": f, "order_id": nil})
	}
	return object{"scripts": scripts, "text_encoding": object{"escaped_fields": []string{}, "truncated_fields": append([]string{}, cut...)}}
}

func text(v any) string {
	b, err := json.Marshal(v)
	if err != nil {
		panic(err)
	}
	return string(b)
}

// read reads a book without a process.
func read(t *testing.T, state string, sum object) ([]Order, error) {
	t.Helper()
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "broker_state.json"), []byte(state), 0o644); err != nil {
		t.Fatal(err)
	}
	var s summary
	if err := json.Unmarshal([]byte(text(sum)), &s); err != nil {
		t.Fatal(err)
	}
	return readBook(dir, &s)
}

func wantError(t *testing.T, err error, want ...string) {
	t.Helper()
	for _, w := range want {
		if err == nil || !strings.Contains(err.Error(), w) {
			t.Errorf("error %v, want one with %q", err, w)
		}
	}
}

func startBook(t *testing.T, mode string, state any, sum object) *Broker {
	t.Helper()
	file := filepath.Join(t.TempDir(), "book.json")
	if state != nil {
		state = text(state)
	}
	if err := os.WriteFile(file, []byte(text(object{"summary": sum, "state": state})), 0o644); err != nil {
		t.Fatal(err)
	}
	return startFake(t, "book "+file+" "+mode)
}

// startOne is a run that left one sound order, o1.
func startOne(t *testing.T, mode string) *Broker {
	t.Helper()
	o := anOrder("o1", "A", "B")
	return startBook(t, mode, bookOf(o), summaryOf(nil, nil, o))
}

func TestBook(t *testing.T) {
	result := startOne(t, "pass").Wait(t)
	order := result.Order(t, "o1")
	want := Order{Script: "o1", OrderID: "SIM-o1", ClOrdID: "B", Symbol: "SYNX", Side: "Buy", OrdType: "Limit", OrderQty: 100,
		Price: "101.00", Status: "Filled", OrdStatus: "2", CumQty: 100, LeavesQty: 0, AvgPx: "100.600000",
		Versions:      []Version{{"A", 100, "100.00"}, {"B", 100, "101.00"}},
		Trades:        []Trade{{"E2", 40, "100.00", "A"}, {"E4", 60, "101.00", "B"}},
		CancelRejects: []CancelReject{{"R", "A", 2}}}
	if !reflect.DeepEqual(order, want) {
		t.Errorf("got  %+v\nwant %+v", order, want)
	}
	if s := fmt.Sprint(order); s != "order o1 B: Filled, 100 of 100 at 100.600000, trades: 2" {
		t.Error(s)
	}
	// A caller's change stays the caller's.
	order.CumQty, order.Trades[0].Qty, order.Versions[0].ClOrdID = 7, 7, "changed"
	if again := result.Order(t, "o1"); !reflect.DeepEqual(again, want) {
		t.Errorf("the next call sees the change: %+v", again)
	}
}

func TestOrdersAreFoundByTheScenariosIDOnly(t *testing.T) {
	one, two := anOrder("o1", "X", "X"), anOrder("o2", "Y", "Y") // alike but for their ids
	start := func(t *testing.T) *Result {
		return startBook(t, "pass", bookOf(two, one), summaryOf([]string{"o3"}, nil, one, two)).Wait(t)
	}
	t.Run("found", func(t *testing.T) {
		r := start(t)
		if o := r.Orders(t); len(o) != 2 || o[0].Script != "o2" { // as they came
			t.Errorf("%v", o)
		}
		if a, b := r.Order(t, "o1"), r.Order(t, "o2"); a.ClOrdID != "X" || b.ClOrdID != "Y" {
			t.Errorf("%v, %v", a, b)
		}
	})
	red(t, "by symbol", func(t *testing.T) { start(t).Order(t, "SYNX") }, `the scenario has no order "SYNX"; it has "o1", "o2", "o3"`)
	red(t, "by ClOrdID", func(t *testing.T) { start(t).Order(t, "X") }, `the scenario has no order "X"`)
	red(t, "not taken", func(t *testing.T) { start(t).Order(t, "o3") }, `no order for "o3" reached the broker`)
}

// The outcome comes first (F-I43).
func TestNoBookOfAnUnexpectedOutcome(t *testing.T) {
	red(t, "FAIL", func(t *testing.T) { startOne(t, "client-expectation").Wait(t).Order(t, "o1") },
		"FaultHex scenario: FAIL", "reason: client_expectation")
	red(t, "ERROR", func(t *testing.T) { startOne(t, "error connection_lost").Wait(t).Order(t, "o1") },
		"FaultHex scenario: ERROR", "reason: connection_lost")
	red(t, "Orders", func(t *testing.T) { startOne(t, "error connection_lost").Wait(t).Orders(t) }, "FaultHex scenario: ERROR")
	red(t, "another FAIL", func(t *testing.T) {
		r := startOne(t, "fail").Wait(t)
		r.RequireFail(t, "client_expectation")
		r.Order(t, "o1")
	}, "FAIL for another reason")
	red(t, "another ERROR", func(t *testing.T) {
		r := startOne(t, "error order_timeout").Wait(t)
		r.RequireError(t, "connection_lost")
		r.Order(t, "o1")
	}, "ERROR for another reason")
	red(t, "incomplete evidence", func(t *testing.T) {
		r := startOne(t, "error-incomplete").Wait(t)
		r.RequireError(t, "logon_timeout")
		r.Order(t, "o1")
	}, "cannot confirm it: evidence is incomplete")
	for _, mode := range []string{"contradiction", "no-summary", "crash"} {
		mode := mode // before Go 1.22 the parallel tests would share it
		red(t, mode, func(t *testing.T) { startOne(t, mode).Wait(t).Order(t, "o1") }, "FaultHex gave no result")
	}
	red(t, "asked first in a goroutine, accepted later", func(t *testing.T) {
		r := startOne(t, "error connection_lost").Wait(t)
		done := make(chan bool)
		go func() { defer close(done); r.Order(t, "o1") }() // ends the goroutine, not the test
		<-done
		r.RequireError(t, "connection_lost")
	}, "FaultHex scenario: ERROR")
}

func TestTheBookOfAnExpectedOutcome(t *testing.T) {
	r := startOne(t, "client-expectation").Wait(t)
	r.RequireFail(t, "client_expectation")
	if o := r.Order(t, "o1"); o.CumQty != 100 {
		t.Error(o)
	}
	r = startOne(t, "error connection_lost").Wait(t)
	r.RequireError(t, "connection_lost")
	if o := r.Order(t, "o1"); o.CumQty != 100 {
		t.Error(o)
	}
	r = startBook(t, "error logon_timeout", bookOf(), summaryOf([]string{"o1"}, nil)).Wait(t)
	r.RequireError(t, "logon_timeout")
	if o := r.Orders(t); len(o) != 0 {
		t.Error(o)
	}
}

// Then the evidence (F-I44): accepting an outcome does not accept it.
func TestDamagedEvidenceAfterAnAcceptedOutcome(t *testing.T) {
	o := anOrder("o1", "A", "B")
	red(t, "no file", func(t *testing.T) {
		r := startBook(t, "error connection_lost", nil, summaryOf(nil, nil, o)).Wait(t)
		r.RequireError(t, "connection_lost")
		r.Order(t, "o1")
	}, "the broker's book cannot be used", "broker_state.json", "evidence: ")
	red(t, "no file after a PASS", func(t *testing.T) {
		startBook(t, "pass", nil, summaryOf(nil, nil, o)).Wait(t).Orders(t)
	}, "the broker's book cannot be used")
}

func TestDamagedFieldIsNamed(t *testing.T) {
	const top = ""
	missing := struct{}{}
	type change struct {
		in, field string
		value     any
	}
	var changes []change
	for _, f := range []string{"script", "order_id", "cl_ord_id", "symbol", "side", "ord_type", "order_qty", "price", "status",
		"cum_qty", "leaves_qty", "avg_px", "versions", "trades", "cancel_rejects"} {
		changes = append(changes, change{top, f, missing})
	}
	for _, f := range []string{"script", "cl_ord_id", "status", "cum_qty", "avg_px", "versions", "trades"} {
		changes = append(changes, change{top, f, nil})
	}
	for _, v := range []any{"100", 150.4, -1, true, json.Number("9223372036854775808"), json.Number("100.0")} {
		changes = append(changes, change{top, "cum_qty", v})
	}
	for _, v := range []any{100.6, 100, "", "1e2", "NaN", "Infinity", "-1.00", "100,6", " 100.6", "\u0661", "100.6\n"} {
		changes = append(changes, change{top, "avg_px", v})
	}
	changes = append(changes, change{top, "price", 101.5}, change{top, "status", "Replaced"}, change{top, "cl_ord_id", ""},
		change{top, "versions", []any{}}, change{top, "trades", object{}},
		change{"trades", "qty", missing}, change{"trades", "qty", nil}, change{"trades", "qty", "40"},
		change{"trades", "px", missing}, change{"trades", "px", 100.5}, change{"trades", "exec_id", missing},
		change{"trades", "cl_ord_id", missing}, change{"trades", "cl_ord_id", nil}, change{"trades", "cl_ord_id", "R"},
		change{"versions", "cl_ord_id", missing}, change{"versions", "order_qty", nil}, change{"versions", "price", missing},
		change{"cancel_rejects", "cl_ord_id", missing}, change{"cancel_rejects", "cxl_rej_reason", "2"})
	sound := summaryOf(nil, nil, anOrder("o1", "A", "B"))
	for _, c := range changes {
		o := anOrder("o1", "A", "B")
		target := o
		if c.in != top {
			target = o[c.in].([]object)[0]
		}
		if target[c.field] = c.value; c.value == missing {
			delete(target, c.field)
		}
		t.Run(fmt.Sprintf("%s %s=%v", c.in, c.field, c.value), func(t *testing.T) {
			orders, err := read(t, text(bookOf(o)), sound)
			wantError(t, err, c.field)
			if c.field != "script" {
				wantError(t, err, `order "o1"`)
			}
			if orders != nil {
				t.Errorf("orders beside an error: %v", orders)
			}
		})
	}
}

func TestDamagedFile(t *testing.T) {
	sound := summaryOf(nil, nil, anOrder("o1", "A", "B"))
	for state, want := range map[string]string{
		``: "damaged", `{"schema":"faul`: "damaged", `[]`: "damaged", `null`: "schema is missing",
		`{"schema":"faulthex.broker_state/2","orders":[]}`: `unknown schema "faulthex.broker_state/2"`,
		`{"orders":[]}`:                                      "schema is missing",
		`{"schema":"faulthex.broker_state/1"}`:               "orders is missing",
		`{"schema":"faulthex.broker_state/1","orders":[7]}`:  "orders is [7]",
		`{"schema":"faulthex.broker_state/1","orders":[]}`:   "disagree about the orders",
		`{"schema":"faulthex.broker_state/1","orders":[]}{}`: "damaged",
	} {
		_, err := read(t, state, sound)
		wantError(t, err, want)
	}
	o := anOrder("o1", "A", "B")
	other := anOrder("o1", "A", "B")
	other["order_id"] = "SIM-another-run"
	for _, orders := range [][]object{{other}, {o, o}, {o, anOrder("o2", "A", "B")}, {anOrder("o2", "A", "B")}} {
		_, err := read(t, text(bookOf(orders...)), sound)
		wantError(t, err, "disagree about the orders")
	}
}

func TestAnOlderFaultHex(t *testing.T) {
	o := anOrder("o1", "A", "B")
	for _, trade := range o["trades"].([]object) {
		delete(trade, "cl_ord_id")
	}
	_, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o))
	wantError(t, err, `trade "E2" of order "o1": cl_ord_id is missing: this FaultHex is older than this helper`)
	startBook(t, "pass", bookOf(o), summaryOf(nil, nil, o)).Wait(t).RequirePass(t) // what does not ask for the book works as before
	o["trades"] = []object{}
	if orders, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o)); err != nil || len(orders) != 1 {
		t.Errorf("nothing in it is unknown: %v", err)
	}
	delete(o, "versions") // older still
	_, err = read(t, text(bookOf(o)), summaryOf(nil, nil, o))
	wantError(t, err, `order "o1": versions is missing: this FaultHex is older than this helper`)
}

func TestUnknownFieldsAreIgnored(t *testing.T) {
	o := anOrder("o1", "A", "B")
	o["repeats"] = []object{{"exec_id": "E2", "state": "sent"}}
	orders, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o))
	if err != nil || len(orders[0].Trades) != 2 || len(orders[0].Versions) != 2 || orders[0].CumQty != 100 {
		t.Errorf("%v, %v", orders, err)
	}
}

func TestMarketOrderHasNoPrice(t *testing.T) {
	o := anOrder("o1", "A", "B")
	o["price"] = nil
	o["versions"].([]object)[0]["price"] = nil
	orders, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o))
	if err != nil || orders[0].Price != "" || orders[0].Versions[0].Price != "" || orders[0].Versions[1].Price != "101.00" {
		t.Errorf("%+v, %v", orders, err)
	}
}

// A ClOrdID cut in the evidence closes the book (F-I41); so does a summary
// that does not say (F-I52).
func TestCutClOrdID(t *testing.T) {
	cut := strings.Repeat("X", 128) + cutID
	for _, field := range []string{"broker_state.cl_ord_id", "reports.cl_ord_id", "reports.orig_cl_ord_id",
		"requests.cl_ord_id", "requests.orig_cl_ord_id", "some_new.cl_ord_id"} {
		long, other := anOrder("o1", cut, cut), anOrder("o2", "Y", "Y")
		_, err := read(t, text(bookOf(long, other)), summaryOf(nil, []string{"orders.text", field}, long, other))
		wantError(t, err, "longer than 128 bytes", field, "Use ClOrdIDs of at most 128 bytes")
	}
	for _, whole := range []string{strings.Repeat("P", 127), strings.Repeat("P", 128), cut} {
		o := anOrder("o1", whole, whole)
		orders, err := read(t, text(bookOf(o)), summaryOf(nil, []string{"broker_state.symbol", "session.sequence.detail"}, o))
		if err != nil || orders[0].Trades[1].ClOrdID != whole {
			t.Errorf("%q is whole: %v, %v", whole, orders, err)
		}
	}
	for _, encoding := range []any{nil, object{}, object{"truncated_fields": nil}, object{"escaped_fields": []any{}}} {
		o := anOrder("o1", "A", "B")
		s := summaryOf(nil, nil, o)
		s["text_encoding"] = encoding
		_, err := read(t, text(bookOf(o)), s)
		wantError(t, err, "does not say which ClOrdIDs were cut")
	}
}

// What FaultHex writes, and what was sent. Every pair looks like another one.
func TestTextFromTheWire(t *testing.T) {
	for written, sent := range map[string]string{
		`A\x5C1`: `A\1`, `A\x5Cx5C1`: `A\x5C1`, `A\x5C\x5C1`: `A\\1`, `A\x5Cx5Cx5C1`: `A\x5Cx5C1`, `\x5C`: `\`, `\x5Cx`: `\x`,
		`\x5Cx41`: `\x41`, `\x5Cx5c`: `\x5c`, `\x5Cu0041`: `\u0041`, `A\x021`: "A\x021", `A\x5Cx021`: `A\x021`, `\x7F`: "\x7f",
		`\xE9`: "\xe9", `\x5CxE9`: `\xE9`, `\xE2\x82`: "\xe2\x82", "\u00e9": "\u00e9", "\ufffd\u20ac\U0001F600": "\ufffd\u20ac\U0001F600",
		strings.Repeat(`\x5C`, 128): strings.Repeat(`\`, 128), "x5C": "x5C"} {
		o := anOrder("o1", written, written)
		o["symbol"] = written
		refused := o["cancel_rejects"].([]object)[0]
		refused["cl_ord_id"], refused["orig_cl_ord_id"] = written, written
		orders, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o))
		if err != nil {
			t.Errorf("%q: %v", written, err)
			continue
		}
		got := orders[0]
		for _, value := range []string{got.ClOrdID, got.Symbol, got.Versions[1].ClOrdID, got.Trades[0].ClOrdID,
			got.CancelRejects[0].ClOrdID, got.CancelRejects[0].OrigClOrdID} {
			if value != sent {
				t.Errorf("%q was sent as %q, not as %q", written, sent, value)
			}
		}
	}
	for _, damaged := range []string{`A\1`, `\`, `\x`, `\x5`, `\x5c`, `\x41`, `\xC3\xA9`, `\x5C\`, "A\x02", "A\x7f"} {
		o := anOrder("o1", damaged, damaged)
		_, err := read(t, text(bookOf(o)), summaryOf(nil, nil, o))
		wantError(t, err, "is not a text as FaultHex writes it")
	}
	if got := (Order{ClOrdID: "A\n\xff\""}).String(); !strings.Contains(got, `A\n\xff\":`) {
		t.Error(got)
	}
}

func TestARedAssertionAboutTheBookKeepsTheEvidence(t *testing.T) {
	red(t, "own", func(t *testing.T) {
		if o := startOne(t, "pass").Wait(t).Order(t, "o1"); o.CumQty != 60 {
			t.Errorf("filled: client 60, broker %d", o.CumQty)
		}
	}, "filled: client 60, broker 100", "FaultHex scenario: PASS", "evidence:")
}
