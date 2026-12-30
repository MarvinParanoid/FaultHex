// Package faulthex runs a FaultHex scenario as the broker of a Go test.
//
//	broker := faulthex.Start(t, "partial-fill.json")
//	// connect your FIX client to broker.Address(), act, check your own state
//	broker.Wait(t).RequirePass(t)
//
// Copy this file into your project; it needs only the standard library and
// knows nothing about FIX engines.
//
// A test never passes over a broken scenario by accident. PASS is expected
// unless the test names another outcome with RequireFail or RequireError. A
// test that never calls Wait, or ignores its result, is checked when it ends.
//
// A PASS is about the simulated broker. It says nothing about what your
// application did with the reports: check that in your application, against
// numbers of your own or against the broker's book:
//
//	order := broker.Wait(t).Order(t, "o1")
//	if app.CumQty.Cmp(big.NewRat(order.CumQty, 1)) != 0 { t.Errorf(...) }
package faulthex

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
	"unicode/utf8"
)

// Options changes the defaults. The zero value of every field is usable.
type Options struct {
	Binary       string // default: $FAULTHEX_BIN, then faulthex on PATH
	Port         int    // default: any free port. A given port is never replaced by another
	Initiator    string // your client's SenderCompID; default SIM_INITIATOR
	BrokerCompID string // your client's TargetCompID; default SIM_BROKER
	Dir          string // where run directories are kept; default: $FAULTHEX_RUNS, else temporary

	ReadyTimeout    time.Duration // until the broker listens; default 15 s
	LogonTimeout    time.Duration // the broker's wait for a Logon; default 20 s
	ScenarioTimeout time.Duration // the broker's limit for the scenario; default 60 s
	LogoutTimeout   time.Duration // the broker's wait for a Logout; default 10 s
}

// Broker is one running simulated broker. It takes one FIX session.
type Broker struct {
	Host         string
	Port         int
	Initiator    string // your client's SenderCompID
	BrokerCompID string // your client's TargetCompID
	Dir          string // the run's evidence: summary.json, events.jsonl, quickfix/log, ...

	cmd      *exec.Cmd
	log      string
	exited   chan struct{}
	limit    time.Duration
	stopped  string // why the helper itself ended the process
	result   *Result
	problem  error // why there is no trustworthy result
	judged   bool  // the test has named the outcome it expects, and got it
	reported bool  // the reason for a failure has been printed
}

// Result is FaultHex's own account of the scenario.
type Result struct {
	Verdict string // PASS, FAIL or ERROR
	// Reason is termination.reason for PASS and ERROR ("initiator_logout",
	// "logon_timeout", ...) and the kind of violation for FAIL
	// ("broker_invariant", "client_expectation").
	Reason   string
	Summary  string
	Details  []string // what happened, for an outcome other than PASS: FaultHex's own diagnosis
	Warnings []string
	Rejects  []Reject // every Session Reject and BusinessMessageReject FaultHex observed
	Dir      string

	broker  *Broker
	unsound []string
	summary *summary
}

// Order is one order in the broker's book at the end of the run: what the
// broker executed, not what your application received. Prices are decimal
// strings, so that nothing is lost and any decimal type can take them: Price
// and Px have two decimals, AvgPx six, rounded half up. Compare by value, or
// format yours with the same number of decimals; compare quantities exactly.
type Order struct {
	Script        string // the order's id in the scenario
	OrderID       string
	ClOrdID       string // the original's, the last accepted replace's, or that of the cancel that ended the order
	Symbol        string
	Side          string
	OrdType       string
	OrderQty      int64
	Price         string // empty: a market order without one
	Status        string // New, PartiallyFilled, Filled, Canceled, Rejected, Expired
	OrdStatus     string // the same as the value of OrdStatus (39)
	CumQty        int64
	LeavesQty     int64
	AvgPx         string
	Versions      []Version // the last one's terms are in force
	Trades        []Trade
	CancelRejects []CancelReject
}

// Version is terms the broker accepted: the original order's, or a replace's.
type Version struct {
	ClOrdID  string
	OrderQty int64
	Price    string
}

// Trade is one execution. However often it was reported, it is here once.
type Trade struct {
	ExecID  string
	Qty     int64
	Px      string
	ClOrdID string // of the version it executed under, not the order's latest
}

// CancelReject is a cancel or replace the broker refused (35=9). The order
// went on as it was.
type CancelReject struct {
	ClOrdID     string // the refused request's: never the order's
	OrigClOrdID string // as the request named it; the broker's answer may carry another
	Reason      int64  // CxlRejReason
}

// String is short: a failed test prints it.
func (o Order) String() string {
	id := strconv.Quote(o.ClOrdID) // it may hold any byte
	return fmt.Sprintf("order %s %s: %s, %d of %d at %s, trades: %d",
		o.Script, id[1:len(id)-1], o.Status, o.CumQty, o.OrderQty, o.AvgPx, len(o.Trades))
}

// Reject is one message refused at the session or the business level.
type Reject struct {
	Type       string // "Session Reject" or "BusinessMessageReject"
	FromClient bool   // true: your client refused a message of the broker
	About      string // the refused message's type
	Reason     string
}

func (r Reject) String() string {
	sender := "the broker"
	if r.FromClient {
		sender = "the client"
	}
	return fmt.Sprintf("%s sent by %s about %s: %s", r.Type, sender, r.About, r.Reason)
}

// Start runs the scenario and returns once the broker listens. The process
// ends, and its result is checked, no later than the test.
func Start(t testing.TB, scenario string, options ...Options) *Broker {
	t.Helper()
	var o Options
	if len(options) > 1 {
		t.Fatal("faulthex.Start takes at most one Options")
	} else if len(options) == 1 {
		o = options[0]
	}
	setDefault(&o.Initiator, "SIM_INITIATOR")
	setDefault(&o.BrokerCompID, "SIM_BROKER")
	setDefault(&o.Dir, os.Getenv("FAULTHEX_RUNS"))
	setDefault(&o.ReadyTimeout, 15*time.Second)
	setDefault(&o.LogonTimeout, 20*time.Second)
	setDefault(&o.ScenarioTimeout, time.Minute)
	setDefault(&o.LogoutTimeout, 10*time.Second)
	binary, err := findBinary(o.Binary)
	if err != nil {
		t.Fatal(err)
	}
	root := newRunRoot(t, o.Dir)
	b, err := launch(binary, scenario, root, o)
	if err != nil {
		t.Fatalf("%v\nevidence: %s", err, root)
	}
	t.Cleanup(func() { b.cleanup(t) })
	return b
}

// Address is host:port for your FIX client.
func (b *Broker) Address() string { return net.JoinHostPort(b.Host, strconv.Itoa(b.Port)) }

// Wait returns the result once the broker has ended by itself. Let your client
// log out first if the scenario waits for that ("logout": "await_initiator").
// Reading the result does not accept it: an outcome other than PASS fails the
// test unless RequireFail or RequireError names it. If there is no trustworthy
// result (a crash, missing or damaged evidence, a time limit), Wait fails the
// test, whatever outcome it expects.
func (b *Broker) Wait(t testing.TB) *Result {
	t.Helper()
	b.finish(b.waitLimit(t), "it did not end within its time limit")
	if b.problem != nil {
		b.reported = true
		t.Fatal(b.describe())
	}
	return b.result
}

// RequirePass fails the test unless the broker completed the scenario.
func (r *Result) RequirePass(t testing.TB) { t.Helper(); r.require(t, "PASS", "") }

// RequireFail is for a test that expects the scenario to be violated in a
// known way: reason is Result.Reason, such as "client_expectation".
func (r *Result) RequireFail(t testing.TB, reason string) { t.Helper(); r.require(t, "FAIL", reason) }

// RequireError is for a test that expects the scenario not to finish for a
// known reason: Result.Reason, such as "logon_timeout" or "ended_by_policy".
// An error of FaultHex itself, or a run with incomplete evidence, is never
// accepted.
func (r *Result) RequireError(t testing.TB, reason string) { t.Helper(); r.require(t, "ERROR", reason) }

// RequireNoWarnings fails the test if FaultHex recorded a warning, a Session
// Reject or a BusinessMessageReject, in either direction. It covers what
// arrived while the scenario still observed the session, nothing later.
func (r *Result) RequireNoWarnings(t testing.TB) {
	t.Helper()
	if len(r.Warnings)+len(r.Rejects) > 0 {
		r.broker.reported = true
		t.Fatalf("FaultHex recorded warnings or rejects\n%s", r)
	}
}

func (r *Result) require(t testing.TB, verdict, reason string) {
	t.Helper()
	if why := r.mismatch(verdict, reason); why != "" {
		r.broker.reported = true
		t.Fatalf("FaultHex scenario: %s\n%s", why, r)
	}
	r.broker.judged = true
}

// mismatch says why the result is not the expected one, or nothing.
func (r *Result) mismatch(verdict, reason string) string {
	switch {
	case verdict != "PASS" && reason == "":
		return "an expected " + verdict + " needs its reason"
	case r.Verdict != verdict && verdict == "PASS":
		return r.Verdict
	case r.Verdict != verdict:
		return fmt.Sprintf("%s, want %s (%s)", r.Verdict, verdict, reason)
	case verdict != "PASS" && r.Reason != reason:
		return fmt.Sprintf("%s for another reason: %s, want %s", r.Verdict, r.Reason, reason)
	case verdict != "PASS" && len(r.unsound) > 0:
		return r.Verdict + ", but this run cannot confirm it: " + strings.Join(r.unsound, "; ")
	}
	return ""
}

// Orders returns the orders the broker took, in the order they came. One it
// refused because no script was left for it is not among them.
//
// Like Order, it requires a PASS, unless the test has accepted another outcome
// with RequireFail or RequireError. After those the book shows what the broker
// executed until then; your application may rightly know less, if a report did
// not reach it.
func (r *Result) Orders(t testing.TB) []Order {
	t.Helper()
	if !r.broker.judged {
		r.RequirePass(t)
	}
	orders, err := readBook(r.Dir, r.summary)
	if err != nil {
		t.Fatalf("the broker's book cannot be used: %v\n  evidence: %s", err, r.Dir)
	}
	return orders
}

// Order returns the order the scenario calls script, such as "o1".
func (r *Result) Order(t testing.TB, script string) Order {
	t.Helper()
	for _, o := range r.Orders(t) {
		if o.Script == script {
			return o
		}
	}
	var known []string
	for _, s := range r.summary.Scripts {
		if s.ID == script {
			t.Fatalf("no order for %q reached the broker", script)
		}
		known = append(known, strconv.Quote(s.ID))
	}
	t.Fatalf("the scenario has no order %q; it has %s", script, strings.Join(known, ", "))
	return Order{}
}

// String explains the result; it is what a failed test prints.
func (r *Result) String() string {
	lines := []string{r.Summary}
	lines = append(lines, r.Details...)
	lines = append(lines, "reason: "+r.Reason)
	for _, w := range r.Warnings {
		lines = append(lines, "warning: "+w)
	}
	for _, reject := range r.Rejects {
		if reject.FromClient && reject.Type == "Session Reject" { // the others are among the warnings
			lines = append(lines, "reject: "+reject.String())
		}
	}
	return "  " + strings.Join(append(lines, "evidence: "+r.Dir), "\n  ")
}

// ---- the end of a run ----

// cleanup is Wait and RequirePass for whatever the test did not check itself.
func (b *Broker) cleanup(t testing.TB) {
	switch {
	case t.Skipped():
		b.stop("the test was skipped")
		return
	case failed(t):
		b.finish(500*time.Millisecond, "the test had already failed")
	default:
		b.finish(b.waitLimit(t), "it did not end within its time limit")
	}
	switch {
	case b.reported:
	case failed(t):
		t.Logf("%s", b.describe())
	case b.problem != nil || !b.judged && b.result.Verdict != "PASS":
		t.Errorf("%s", b.describe())
	case len(b.result.Warnings)+len(b.result.Rejects) > 0:
		t.Logf("%s", b.describe())
	}
}

func (b *Broker) describe() string {
	if b.problem != nil {
		text := fmt.Sprintf("FaultHex gave no result: %v", b.problem)
		if !strings.Contains(text, "evidence: "+b.Dir) {
			text += "\n  evidence: " + b.Dir
		}
		return text
	}
	return fmt.Sprintf("FaultHex scenario: %s\n%s", b.result.Verdict, b.result)
}

// finish waits for the process, stops it after the limit, and reads the result once.
func (b *Broker) finish(limit time.Duration, why string) {
	if b.result != nil || b.problem != nil {
		return
	}
	select {
	case <-b.exited:
	case <-time.After(limit):
		b.stop(why)
	}
	if b.stopped != "" {
		b.problem = fmt.Errorf("stopped by the helper: %s", b.stopped)
		if r, err := b.readResult(); err == nil {
			b.problem = fmt.Errorf("%w\n%s", b.problem, r)
		}
		return
	}
	b.result, b.problem = b.readResult()
}

// waitLimit is above FaultHex's own time limits, which normally end the run,
// and leaves room for a report before `go test -timeout` kills the process.
func (b *Broker) waitLimit(t testing.TB) time.Duration {
	limit := b.limit
	if d, ok := t.(interface{ Deadline() (time.Time, bool) }); ok {
		if deadline, set := d.Deadline(); set {
			limit = min(limit, time.Until(deadline)-shutdownTimeout-2*time.Second)
		}
	}
	return max(limit, 0)
}

const shutdownTimeout = 15 * time.Second

// stop ends this broker's own process and nothing else: first by asking, so
// that the evidence is written, then by force. Windows has no such request in
// the standard library, so there the process is killed at once.
func (b *Broker) stop(why string) {
	select {
	case <-b.exited:
		return
	default:
	}
	b.stopped = why
	if runtime.GOOS != "windows" && b.cmd.Process.Signal(syscall.SIGTERM) == nil {
		select {
		case <-b.exited:
			return
		case <-time.After(shutdownTimeout):
		}
	}
	b.stopped += "; it had to be killed"
	_ = b.cmd.Process.Kill()
	<-b.exited
}

// ---- the result: summary.json and the exit code ----

type summary struct {
	Status      string
	Summary     string
	Termination struct{ Reason string }
	Warnings    []string
	Diagnosis   []string
	Failure     struct{ Kind string }
	Evidence    struct{ Completeness string }
	Checks      []struct {
		ID, Observed string
		Satisfied    bool
	}
	Session *struct {
		Session  rejects `json:"session_rejects"`
		Business rejects `json:"business_message_rejects"`
	}
	// For the book only; an older FaultHex may lack them.
	Scripts []struct {
		ID      string
		OrderID string `json:"order_id"`
	}
	Text struct {
		Cut *[]string `json:"truncated_fields"`
	} `json:"text_encoding"`
}

type rejects struct {
	Inbound, Outbound int
	Events            []struct {
		Direction string
		About     string `json:"ref_msg_type_name"`
		Reason    string `json:"reason_description"`
	}
}

func (b *Broker) readResult() (*Result, error) {
	code := b.cmd.ProcessState.ExitCode()
	exit := b.cmd.ProcessState.String()
	text, err := readPublished(filepath.Join(b.Dir, "summary.json"), time.Now().Add(heldTimeout), nil)
	if errors.Is(err, os.ErrNotExist) {
		return nil, fmt.Errorf("it ended (%s) without summary.json", exit)
	} else if err != nil {
		return nil, fmt.Errorf("it ended (%s), but summary.json could not be read: %w", exit, err)
	}
	var s summary
	if err := json.Unmarshal(text, &s); err != nil {
		return nil, fmt.Errorf("summary.json is damaged (%v); %s", err, exit)
	}
	if s.Status == "" || s.Termination.Reason == "" || s.Evidence.Completeness == "" || s.Checks == nil || s.Session == nil {
		return nil, errors.New("summary.json lacks fields this helper needs; the FaultHex binary and the helper do not fit together")
	}
	verdict := map[int]string{0: "PASS", 1: "FAIL", 2: "ERROR"}[code]
	if verdict == "" || verdict != strings.ToUpper(s.Status) {
		return nil, fmt.Errorf("%s contradicts the status %q in summary.json", exit, s.Status)
	}
	r := &Result{Verdict: verdict, Reason: s.Termination.Reason, Summary: s.Summary, Details: s.Diagnosis, Warnings: s.Warnings, Dir: b.Dir, broker: b, summary: &s}
	if verdict == "FAIL" {
		setDefault(&s.Failure.Kind, "broker_invariant")
		r.Reason = s.Failure.Kind
	}
	r.Rejects = append(s.Session.Session.list("Session Reject"), s.Session.Business.list("BusinessMessageReject")...)
	r.unsound = s.unsound()
	if verdict == "PASS" && len(r.unsound) > 0 {
		return nil, fmt.Errorf("PASS with unreliable evidence: %s", strings.Join(r.unsound, "; "))
	}
	return r, nil
}

// unsound lists what makes a run useless as proof of an expected outcome: its
// own failure, or evidence it could not record.
func (s *summary) unsound() (why []string) {
	if s.Evidence.Completeness != "complete" {
		why = append(why, "evidence is "+s.Evidence.Completeness)
	}
	if reason := s.Termination.Reason; reason == "internal_error" || reason == "interrupted" {
		why = append(why, "FaultHex ended by "+reason)
	}
	for _, c := range s.Checks {
		switch c.ID {
		case "serve.session_established", "scenario.all_scripts_completed", "scenario.reports_handed_off",
			"client.expectations_met", "broker.ledger_consistent", "serve.lifecycle_consistent":
			// about the scenario itself: what an expected outcome may consist of
		default:
			if !c.Satisfied {
				why = append(why, c.ID+": "+c.Observed)
			}
		}
	}
	return why
}

func (r rejects) list(kind string) (out []Reject) {
	counted := map[bool]int{true: r.Inbound, false: r.Outbound}
	for _, e := range r.Events {
		inbound := e.Direction == "inbound"
		setDefault(&e.About, "a message")
		setDefault(&e.Reason, "no reason given")
		out = append(out, Reject{Type: kind, FromClient: inbound, About: e.About, Reason: e.Reason})
		counted[inbound]--
	}
	for inbound, n := range counted { // counted by FaultHex, but not listed one by one
		for ; n > 0; n-- {
			out = append(out, Reject{Type: kind, FromClient: inbound, About: "a message", Reason: "details not recorded"})
		}
	}
	return out
}

// ---- the broker's book: broker_state.json ----

var ordStatus = map[string]string{"New": "0", "PartiallyFilled": "1", "Filled": "2", "Canceled": "4", "Rejected": "8", "Expired": "C"}

// readBook returns the orders of broker_state.json. FaultHex has checked its
// own book; this refuses what it could read only by guessing.
func readBook(dir string, s *summary) (orders []Order, err error) {
	if s.Text.Cut == nil || s.Scripts == nil {
		return nil, errors.New("summary.json does not say which ClOrdIDs were cut, or which orders came; " +
			"the FaultHex binary and the helper do not fit together")
	}
	for _, field := range *s.Text.Cut {
		if strings.HasSuffix(field, "cl_ord_id") {
			return nil, fmt.Errorf("a ClOrdID of this run is longer than 128 bytes, and FaultHex cut it in its evidence "+
				"(%s). Two cut ones could look the same, so no order of the run can be compared. "+
				"The scenario's result stands. Use ClOrdIDs of at most 128 bytes in this test", field)
		}
	}
	text, err := readPublished(filepath.Join(dir, "broker_state.json"), time.Now().Add(heldTimeout), nil)
	if err != nil {
		return nil, err
	}
	book := entry{name: "broker_state.json", err: &err}
	if err := json.Unmarshal(text, &book.fields); err != nil {
		return nil, fmt.Errorf("broker_state.json is damaged: %w", err)
	}
	if schema := book.text("schema"); err == nil && schema != "faulthex.broker_state/1" {
		return nil, fmt.Errorf("broker_state.json has the unknown schema %q", schema)
	}
	for _, o := range book.entries("orders", "order", "script") {
		orders = append(orders, o.order())
	}
	if err != nil {
		return nil, err
	}
	var booked, taken []string
	for _, o := range orders {
		booked = append(booked, o.Script+" "+o.OrderID)
	}
	for _, x := range s.Scripts {
		if x.OrderID != "" {
			taken = append(taken, x.ID+" "+x.OrderID)
		}
	}
	slices.Sort(booked)
	slices.Sort(taken)
	if !slices.Equal(booked, taken) {
		return nil, fmt.Errorf("broker_state.json and summary.json disagree about the orders: %q, %q", booked, taken)
	}
	return orders, nil
}

// entry is one object of the file. encoding/json leaves a zero where a field
// is missing, and a zero is a quantity; so every field is asked for by name,
// and the first one missing or of another type is the error. Unknown fields are
// ignored.
type entry struct {
	name   string
	fields map[string]json.RawMessage
	err    *error // shared by the whole file
}

func (e entry) fail(format string, a ...any) {
	if *e.err == nil {
		*e.err = fmt.Errorf("%s: %s", e.name, fmt.Sprintf(format, a...))
	}
}

func get[T any](e entry, field string) (v T) {
	raw, ok := e.fields[field]
	if !ok {
		e.fail("%s is missing", field)
	} else if string(raw) == "null" || json.Unmarshal(raw, &v) != nil {
		e.fail("%s is %s", field, raw)
	}
	return v
}

func (e entry) text(field string) string {
	v := get[string](e, field)
	if v == "" {
		e.fail("%s is empty", field)
	}
	return v
}

var escaped = regexp.MustCompile(`\\x[0-9A-F]{2}`)

// wire returns a text from the wire as it was there. FaultHex writes a
// backslash, a control character and a byte that is not UTF-8 as \xHH, and
// nothing else so. Undone once, and written again to prove that nothing was
// guessed.
func (e entry) wire(written string) string {
	value := escaped.ReplaceAllStringFunc(written, func(x string) string {
		b, _ := strconv.ParseUint(x[2:], 16, 8)
		return string([]byte{byte(b)})
	})
	again := ""
	for rest := value; rest != ""; {
		r, n := utf8.DecodeRuneInString(rest)
		if r < 0x20 || r == 0x7F || r == '\\' || r == utf8.RuneError && n == 1 {
			again += fmt.Sprintf(`\x%02X`, rest[0])
		} else {
			again += rest[:n]
		}
		rest = rest[n:]
	}
	if again != written {
		e.fail("%q is not a text as FaultHex writes it", written)
	}
	return value
}

func (e entry) quantity(field string) int64 {
	v := get[int64](e, field)
	if v < 0 {
		e.fail("%s is %d", field, v)
	}
	return v
}

var decimal = regexp.MustCompile(`^[0-9]+(\.[0-9]+)?$`)

func (e entry) price(field string) string {
	v := get[string](e, field)
	if !decimal.MatchString(v) {
		e.fail("%s is %q, not a price", field, v)
	}
	return v
}

// limit is a price that a market order does not have: null.
func (e entry) limit(field string) string {
	if string(e.fields[field]) == "null" {
		return ""
	}
	return e.price(field)
}

// entries are named by their own key: order "o1".
func (e entry) entries(field, kind, key string) (out []entry) {
	for _, fields := range get[[]map[string]json.RawMessage](e, field) {
		name := fmt.Sprintf("%s %s", kind, fields[key])
		if e.name != "broker_state.json" {
			name += " of " + e.name
		}
		out = append(out, entry{name, fields, e.err})
	}
	return out
}

func (e entry) order() Order {
	o := Order{Script: e.text("script"), OrderID: e.text("order_id"), ClOrdID: e.wire(e.text("cl_ord_id")),
		Symbol: e.wire(e.text("symbol")), Side: e.text("side"), OrdType: e.text("ord_type"),
		OrderQty: e.quantity("order_qty"), Price: e.limit("price"), Status: e.text("status"),
		CumQty: e.quantity("cum_qty"), LeavesQty: e.quantity("leaves_qty"), AvgPx: e.price("avg_px")}
	if o.OrdStatus = ordStatus[o.Status]; o.OrdStatus == "" {
		e.fail("status is %q", o.Status)
	}
	if _, ok := e.fields["versions"]; !ok {
		e.fail("versions is missing: this FaultHex is older than this helper")
	}
	for _, v := range e.entries("versions", "version", "cl_ord_id") {
		o.Versions = append(o.Versions, Version{v.wire(v.text("cl_ord_id")), v.quantity("order_qty"), v.limit("price")})
	}
	if len(o.Versions) == 0 {
		e.fail("versions is empty")
	}
	for _, x := range e.entries("trades", "trade", "exec_id") {
		if _, ok := x.fields["cl_ord_id"]; !ok {
			x.fail("cl_ord_id is missing: this FaultHex is older than this helper")
		}
		trade := Trade{x.text("exec_id"), x.quantity("qty"), x.price("px"), x.wire(x.text("cl_ord_id"))}
		if !slices.ContainsFunc(o.Versions, func(v Version) bool { return v.ClOrdID == trade.ClOrdID }) {
			x.fail("cl_ord_id is %q, which is no version of the order", trade.ClOrdID)
		}
		o.Trades = append(o.Trades, trade)
	}
	for _, r := range e.entries("cancel_rejects", "cancel reject", "cl_ord_id") {
		o.CancelRejects = append(o.CancelRejects,
			CancelReject{r.wire(get[string](r, "cl_ord_id")), r.wire(get[string](r, "orig_cl_ord_id")), r.quantity("cxl_rej_reason")})
	}
	return o
}

// ---- the beginning of a run ----

var listeningLine = regexp.MustCompile(`(?m)^Listening: (\S+):(\d+)\r?\n`)

func launch(binary, scenario, dir string, o Options) (*Broker, error) {
	b := &Broker{Host: "127.0.0.1", Port: o.Port, Initiator: o.Initiator, BrokerCompID: o.BrokerCompID,
		Dir: filepath.Join(dir, "run"), log: filepath.Join(dir, "faulthex.txt"), exited: make(chan struct{}),
		limit: o.LogonTimeout + o.ScenarioTimeout + o.LogoutTimeout + 30*time.Second}
	config, err := json.MarshalIndent(map[string]any{
		"session": map[string]any{"begin_string": "FIX.4.4", "sender_comp_id": o.BrokerCompID, "target_comp_id": o.Initiator,
			"listen_port":               o.Port, // 0: FaultHex takes any free port and names it
			"allow_user_defined_fields": true, "check_latency": true},
		"profile": map[string]any{"name": "scenario"},
		"timeouts_seconds": map[string]any{"logon": seconds(o.LogonTimeout), "scenario": seconds(o.ScenarioTimeout),
			"logout": seconds(o.LogoutTimeout)},
	}, "", "  ")
	if err != nil {
		return nil, err
	}
	file := filepath.Join(dir, "serve.json")
	if err := errors.Join(os.MkdirAll(dir, 0o755), os.WriteFile(file, config, 0o644)); err != nil {
		return nil, err
	}
	output, err := os.Create(b.log) // a file, not a pipe: nobody has to drain it
	if err != nil {
		return nil, err
	}
	defer output.Close()
	b.cmd = exec.Command(binary, "serve", "--config", file, "--scenario", scenario, "--out", b.Dir)
	b.cmd.Stdout, b.cmd.Stderr = output, output
	if err := b.cmd.Start(); err != nil {
		return nil, fmt.Errorf("FaultHex cannot be started: %w", err)
	}
	go func() { _ = b.cmd.Wait(); close(b.exited) }()
	if err := b.waitReady(o.ReadyTimeout); err != nil {
		b.stop("it was not ready")
		return nil, err
	}
	return b, nil
}

// waitReady waits for the line this very process prints after it has bound its
// port. Neither a TCP connection nor a file's existence would prove the same:
// the port may belong to somebody else.
func (b *Broker) waitReady(timeout time.Duration) error {
	deadline := time.Now().Add(timeout)
	for {
		ended := false
		select {
		case <-b.exited:
			ended = true
		default:
		}
		if m := listeningLine.FindStringSubmatch(b.output(0)); m != nil {
			return b.takeEndpoint(m[1], m[2], deadline)
		}
		if ended {
			output := b.output(-4096)
			if b.Port == 0 && b.cmd.ProcessState.ExitCode() == 64 && strings.Contains(output, "session.listen_port") {
				return fmt.Errorf("this FaultHex is older than this helper and cannot choose a free port: "+
					"use a newer FaultHex, or give it a port with Options.Port:\n%s", output)
			}
			return fmt.Errorf("FaultHex ended before it listened (%s):\n%s", b.cmd.ProcessState, output)
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("FaultHex did not listen within %s:\n%s", timeout, b.output(-4096))
		}
		time.Sleep(5 * time.Millisecond)
	}
}

// takeEndpoint takes the port from the line, provided that ready.json names the
// same run. An older FaultHex, which needs a given port, does not write it.
func (b *Broker) takeEndpoint(host, port string, deadline time.Time) error {
	type endpoint struct {
		Schema, Address string
		Port            int
		Broker          string `json:"broker_comp_id"`
		Initiator       string `json:"initiator_comp_id"`
	}
	asked := b.Port
	b.Port, _ = strconv.Atoi(port)
	if host != b.Host || b.Port == 0 || asked != 0 && asked != b.Port {
		return fmt.Errorf("FaultHex listens on %s:%s, not on %s:%d", host, port, b.Host, asked)
	}
	text, err := readPublished(filepath.Join(b.Dir, "ready.json"), deadline, b.exited)
	if asked != 0 && errors.Is(err, os.ErrNotExist) {
		return nil
	} else if err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("FaultHex listens, but its ready.json could not be read: %w", err)
	}
	var ready endpoint
	if err == nil {
		err = json.Unmarshal(text, &ready)
	}
	if err != nil {
		return fmt.Errorf("FaultHex listens, but its ready.json is missing or damaged: %w", err)
	}
	if want := (endpoint{"faulthex.ready/1", b.Host, b.Port, b.BrokerCompID, b.Initiator}); ready != want {
		return fmt.Errorf("ready.json does not describe this run: %+v, want %+v", ready, want)
	}
	return nil
}

// output returns the first 64 KiB of what FaultHex printed, or its last -from bytes.
func (b *Broker) output(from int64) string {
	f, err := os.Open(b.log)
	if err != nil {
		return ""
	}
	defer f.Close()
	if from < 0 {
		if _, err := f.Seek(from, io.SeekEnd); err != nil {
			_, _ = f.Seek(0, io.SeekStart) // shorter than that
		}
	}
	text, _ := io.ReadAll(io.LimitReader(f, 64<<10))
	return string(text)
}

// ---- small things ----

const heldTimeout = 2 * time.Second

// readPublished reads a file FaultHex has published whole. On Windows another
// program, such as a virus scanner, can hold a new file for some milliseconds.
// So an error other than a missing file is tried again, until the deadline or
// until the process has exited.
func readPublished(path string, deadline time.Time, exited <-chan struct{}) ([]byte, error) {
	for {
		last := time.Now().After(deadline)
		select {
		case <-exited: // never, if nil
			last = true
		default:
		}
		text, err := os.ReadFile(path)
		if err == nil || last || errors.Is(err, os.ErrNotExist) {
			return text, err
		}
		time.Sleep(5 * time.Millisecond)
	}
}

func findBinary(explicit string) (string, error) {
	name, source := explicit, "Options.Binary"
	if name == "" {
		name, source = os.Getenv("FAULTHEX_BIN"), "FAULTHEX_BIN"
	}
	if name == "" {
		path, err := exec.LookPath("faulthex")
		if err != nil {
			return "", errors.New("FaultHex not found: set FAULTHEX_BIN to its binary, or add its directory to PATH")
		}
		return path, nil
	}
	path, err := exec.LookPath(name)
	if err != nil {
		return "", fmt.Errorf("FaultHex not found: %s is %q: %w", source, name, err)
	}
	return path, nil
}

// newRunRoot makes a directory of this helper's own. A temporary one is
// removed when the test has passed; one under a directory the user named stays.
func newRunRoot(t testing.TB, base string) string {
	t.Helper()
	if base != "" {
		if err := os.MkdirAll(base, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	name := regexp.MustCompile(`[^A-Za-z0-9_.-]+`).ReplaceAllString(t.Name(), "_")
	root, err := os.MkdirTemp(base, "faulthex-"+name[:min(len(name), 60)]+"-")
	if err != nil {
		t.Fatal(err)
	}
	if root, err = filepath.Abs(root); err != nil {
		t.Fatal(err)
	}
	if base == "" {
		t.Cleanup(func() {
			if !failed(t) {
				_ = os.RemoveAll(root)
			}
		})
	}
	return root
}

// failed is t.Failed that also knows of a panic: the testing package runs the
// cleanup of a panicking test before it marks the test as failed.
func failed(t testing.TB) bool {
	stack := make([]uintptr, 64)
	frames := runtime.CallersFrames(stack[:runtime.Callers(1, stack)])
	for more := !t.Failed(); more; {
		var f runtime.Frame
		if f, more = frames.Next(); f.Function == "runtime.gopanic" {
			return true
		}
	}
	return t.Failed()
}

func seconds(d time.Duration) int { return int((d + time.Second - 1) / time.Second) }

func setDefault[T comparable](v *T, value T) {
	var zero T
	if *v == zero {
		*v = value
	}
}
