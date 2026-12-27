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
// application did with the reports: check that in your application.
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
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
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
	Details  []string // which order did not match and why, or what is known about a missing Logon
	Warnings []string
	Rejects  []Reject // every Session Reject and BusinessMessageReject FaultHex observed
	Dir      string

	broker  *Broker
	unsound []string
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
	attempts := 1
	if o.Port == 0 {
		attempts = 5
	}
	for n := 1; ; n++ {
		b, err := launch(binary, scenario, filepath.Join(root, strconv.Itoa(n)), o)
		if err == nil {
			t.Cleanup(func() { b.cleanup(t) })
			return b
		}
		if n >= attempts || !errors.Is(err, errPortTaken) {
			t.Fatalf("%v\nevidence: %s", err, root)
		}
	}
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
	Unmatched struct{ Listed []unmatchedOrder } `json:"unmatched_orders"`
	Session   *struct {
		Session  rejects `json:"session_rejects"`
		Business rejects `json:"business_message_rejects"`
	}
}

type unmatchedOrder struct {
	Candidates []struct {
		Script     string
		Result     string
		Mismatches []struct {
			Name               string
			Expected, Observed any
		}
	}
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
	text, err := os.ReadFile(filepath.Join(b.Dir, "summary.json"))
	if err != nil {
		return nil, fmt.Errorf("it ended (%s) without summary.json", exit)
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
	r := &Result{Verdict: verdict, Reason: s.Termination.Reason, Summary: s.Summary, Warnings: s.Warnings, Dir: b.Dir, broker: b}
	if verdict == "FAIL" {
		setDefault(&s.Failure.Kind, "broker_invariant")
		r.Reason = s.Failure.Kind
	}
	r.Rejects = append(s.Session.Session.list("Session Reject"), s.Session.Business.list("BusinessMessageReject")...)
	r.Details = append(explainUnmatched(s.Unmatched.Listed), s.Diagnosis...)
	for _, c := range s.Checks {
		if c.ID == "serve.session_established" && !c.Satisfied {
			r.Details = append(r.Details, b.explainNoLogon(r.Reason)...)
		}
	}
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

// explainUnmatched compares each refused order with every script it could have
// matched. With several scripts, none is presented as the intended one.
func explainUnmatched(orders []unmatchedOrder) (lines []string) {
	for i, order := range orders {
		if i == 5 {
			return append(lines, fmt.Sprintf("... and %d more unmatched orders in summary.json", len(orders)-i))
		}
		if len(order.Candidates) == 1 {
			lines = append(lines, "An order did not match the scenario:")
		} else {
			lines = append(lines, fmt.Sprintf("An order matched none of the %d scripts:", len(order.Candidates)))
		}
		for _, c := range order.Candidates {
			if len(c.Mismatches) == 0 {
				lines = append(lines, fmt.Sprintf("  script %s: %s", c.Script, strings.ReplaceAll(c.Result, "_", " ")))
			}
			for _, m := range c.Mismatches {
				lines = append(lines, fmt.Sprintf("  script %s: %s expected %v, observed %v", c.Script, m.Name, m.Expected, m.Observed))
			}
		}
	}
	return lines
}

// ---- the current command line: replaced when FaultHex offers listen_port 0 and ready.json ----

var (
	errPortTaken  = errors.New("the port is in use")
	listeningLine = regexp.MustCompile(`(?m)^Listening: (\S+):(\d+)\r?\n`)
	addressInUse  = regexp.MustCompile(`errno\[(98|48|10048|10013)\]`) // Linux, macOS, Windows (two codes)
)

func launch(binary, scenario, dir string, o Options) (*Broker, error) {
	port := o.Port
	if port == 0 {
		// Another process may take this port before FaultHex binds it. Then
		// FaultHex says so, and Start tries another one.
		l, err := net.Listen("tcp", "127.0.0.1:0")
		if err != nil {
			return nil, err
		}
		port = l.Addr().(*net.TCPAddr).Port
		l.Close()
	}
	b := &Broker{Host: "127.0.0.1", Port: port, Initiator: o.Initiator, BrokerCompID: o.BrokerCompID,
		Dir: filepath.Join(dir, "run"), log: filepath.Join(dir, "faulthex.txt"), exited: make(chan struct{}),
		limit: o.LogonTimeout + o.ScenarioTimeout + o.LogoutTimeout + 30*time.Second}
	config, err := json.MarshalIndent(map[string]any{
		"session": map[string]any{"begin_string": "FIX.4.4", "sender_comp_id": o.BrokerCompID, "target_comp_id": o.Initiator,
			"listen_port": port, "allow_user_defined_fields": true, "check_latency": true},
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

// waitReady waits for the line FaultHex prints after it has bound its port.
// Neither a TCP connection nor a file's existence would prove the same: the
// port may belong to somebody else.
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
			if m[1] != b.Host || m[2] != strconv.Itoa(b.Port) {
				return fmt.Errorf("FaultHex listens on %s:%s, not on %s", m[1], m[2], b.Address())
			}
			return nil
		}
		if ended {
			events, _ := os.ReadFile(filepath.Join(b.Dir, "events.jsonl"))
			for _, event := range strings.Split(string(events), "\n") {
				if strings.Contains(event, `"type":"listen_failed"`) && addressInUse.MatchString(event) {
					return fmt.Errorf("%w: %s\n%s", errPortTaken, b.Address(), b.output(-4096))
				}
			}
			return fmt.Errorf("FaultHex ended before it listened (%s):\n%s", b.cmd.ProcessState, b.output(-4096))
		}
		if time.Now().After(deadline) {
			return fmt.Errorf("FaultHex did not listen within %s:\n%s", timeout, b.output(-4096))
		}
		time.Sleep(5 * time.Millisecond)
	}
}

// explainNoLogon adds what little is known. That no session was established
// is FaultHex's finding, and so is a refused Logon; the rest is a hint from the
// FIX engine's log text, never an outcome.
func (b *Broker) explainNoLogon(reason string) []string {
	before := "the Logon timeout"
	if reason != "logon_timeout" {
		before = "the run ended"
	}
	lines := []string{"No FIX session was established before " + before + ".",
		fmt.Sprintf("  expected from your client: FIX.4.4, SenderCompID %s, TargetCompID %s", b.Initiator, b.BrokerCompID)}
	if reason == "logon_rejected" {
		return append(lines, "  the broker refused the Logon: it does not begin a new session (MsgSeqNum 1, or ResetSeqNumFlag=Y);",
			"  events.jsonl, logon_rejected, has the numbers")
	}
	log, _ := os.ReadFile(filepath.Join(b.Dir, "quickfix", "log", "GLOBAL.event.current.log"))
	switch {
	case strings.Contains(string(log), "Session not found"):
		return append(lines, "  possible session identifier mismatch: a client connected, and its Logon named no known session")
	case strings.Contains(string(log), "Accepted connection"):
		return append(lines, "  a client connected, but no Logon was accepted; check the FIX engines' logs")
	}
	return append(lines, "  check that your client connects to "+b.Address()+", and its log")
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
