package faulthex

// Three kinds of tests live here, and only the last says anything about FaultHex:
//
//	pure functions          TestRejects...
//	an imitated process     everything that uses fake(): the test binary runs
//	                        itself in place of FaultHex, to produce the crashes
//	                        and damage a sound binary does not
//	the real FaultHex       TestReal...: needs FAULTHEX_BIN. Without it these
//	                        are skipped, or fail if FAULTHEX_REQUIRED is set
//
// None of them speaks FIX. See examples/integration/go for that.

import (
	"encoding/json"
	"fmt"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestMain(m *testing.M) {
	if len(os.Args) > 1 && os.Args[1] == "serve" {
		os.Exit(imitate())
	}
	os.Exit(m.Run())
}

// ---- the imitated process ----

func fake(t testing.TB, mode string) (string, Options) {
	t.Helper()
	scenario := filepath.Join(t.TempDir(), "mode")
	if err := os.WriteFile(scenario, []byte(mode), 0o644); err != nil {
		t.Fatal(err)
	}
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	return scenario, Options{Binary: self, ReadyTimeout: 5 * time.Second}
}

func imitate() int {
	arg := map[string]string{}
	for i := 2; i+1 < len(os.Args); i += 2 {
		arg[os.Args[i]] = os.Args[i+1]
	}
	out := arg["--out"]
	text, _ := os.ReadFile(arg["--scenario"])
	mode, extra, _ := strings.Cut(string(text), " ")
	var config struct {
		Session struct {
			Port      int    `json:"listen_port"`
			Broker    string `json:"sender_comp_id"`
			Initiator string `json:"target_comp_id"`
		}
	}
	text, _ = os.ReadFile(arg["--config"])
	if json.Unmarshal(text, &config) != nil || os.MkdirAll(out, 0o755) != nil {
		return 64
	}
	if config.Session.Port == 0 && mode != "old" {
		config.Session.Port = 40000 // nobody connects to it
	}
	ready := fmt.Sprintf("Listening: 127.0.0.1:%d\n", config.Session.Port)
	publish := func(change func(r map[string]any)) {
		r := map[string]any{"schema": "faulthex.ready/1", "address": "127.0.0.1", "port": config.Session.Port,
			"broker_comp_id": config.Session.Broker, "initiator_comp_id": config.Session.Initiator}
		if change != nil {
			change(r)
		}
		text, _ := json.Marshal(r)
		_ = os.WriteFile(filepath.Join(out, "ready.json"), text, 0o644)
	}
	var book struct { // "book {file} {mode}": what the run leaves of a book the test wrote
		Summary map[string]any
		State   *string
	}
	if mode == "book" {
		file, rest, _ := strings.Cut(extra, " ")
		text, _ := os.ReadFile(file)
		if json.Unmarshal(text, &book) != nil {
			return 64
		}
		if book.State != nil {
			_ = os.WriteFile(filepath.Join(out, "broker_state.json"), []byte(*book.State), 0o644)
		}
		mode, extra, _ = strings.Cut(rest, " ")
	}
	finish := func(code int, change func(s map[string]any)) int {
		s := map[string]any{
			"status": []string{"pass", "fail", "error"}[code], "summary": "imitated", "warnings": []string{},
			"termination": map[string]any{"reason": "initiator_logout"},
			"evidence":    map[string]any{"completeness": "complete"},
			"checks":      []any{},
			"session":     map[string]any{"session_rejects": map[string]any{}, "business_message_rejects": map[string]any{}},
		}
		for k, v := range book.Summary {
			s[k] = v
		}
		if change != nil {
			change(s)
		}
		text, _ := json.Marshal(s)
		_ = os.WriteFile(filepath.Join(out, "summary.json"), text, 0o644)
		return code
	}
	reason := func(r string) func(map[string]any) {
		return func(s map[string]any) { s["termination"] = map[string]any{"reason": r} }
	}

	switch mode { // before readiness
	case "exit-early":
		fmt.Println("error: something is wrong")
		return 2
	case "never-ready":
		fmt.Print("FaultHex\nnot Listening: 127.0.0.1:1\nListening: 127.0.0.1:1") // no complete line
		time.Sleep(time.Minute)
	case "wrong-endpoint":
		fmt.Println("Listening: 127.0.0.1:1")
		time.Sleep(time.Minute)
	case "old": // as before listen_port 0 and ready.json
		if config.Session.Port == 0 {
			fmt.Println("faulthex serve: config.json: session.listen_port must be between 1 and 65535")
			return 64
		}
	case "listens-without-file":
	case "broken-file":
		_ = os.WriteFile(filepath.Join(out, "ready.json"), []byte(`{"schema":"faulthex.re`), 0o644)
	case "stale-file":
		publish(func(r map[string]any) { r["port"] = 40001 })
	case "foreign-file":
		publish(func(r map[string]any) { r["initiator_comp_id"] = "SOMEBODY_ELSE" })
	case "unreadable-file": // for good: a directory
		_ = os.Mkdir(filepath.Join(out, "ready.json"), 0o755)
	case "held", "held-exit": // as a virus scanner on Windows would, but for longer
		publish(nil)
		_ = os.Chmod(filepath.Join(out, "ready.json"), 0)
	case "file-only": // left by another run; this process says nothing
		publish(nil)
		time.Sleep(time.Minute)
	default:
		publish(nil)
	}

	switch mode {
	case "crlf":
		ready = "FaultHex\r\nlog: Listening: 1.2.3.4:5\r\n" + strings.TrimSpace(ready) + "\r\n"
	case "split":
		fmt.Print(ready[:20])
		time.Sleep(50 * time.Millisecond)
		ready = ready[20:]
	case "late":
		time.Sleep(700 * time.Millisecond)
	}
	fmt.Print(ready)

	switch mode { // after it
	case "held":
		time.Sleep(300 * time.Millisecond)
		_ = os.Chmod(filepath.Join(out, "ready.json"), 0o644)
	case "held-exit":
		time.Sleep(100 * time.Millisecond)
	case "no-summary":
		return 0
	case "damaged":
		_ = os.WriteFile(filepath.Join(out, "summary.json"), []byte(`{"status":"pa`), 0o644)
		return 0
	case "contradiction":
		finish(0, nil)
		return 2
	case "foreign-format":
		return finish(0, func(s map[string]any) { delete(s, "evidence") })
	case "crash":
		finish(0, nil)
		panic("imitated crash")
	case "crash-in-error":
		finish(2, reason("logon_timeout"))
		return 134
	case "hang":
		signal.Ignore(syscall.SIGTERM)
		time.Sleep(time.Minute)
	case "until-asked":
		c := make(chan os.Signal, 1)
		signal.Notify(c, syscall.SIGTERM)
		<-c
		return finish(2, reason("interrupted"))
	case "large-output":
		line := strings.Repeat("x", 1023) + "\n"
		for i := 0; i < 8<<10; i++ {
			fmt.Print(line)
		}
	case "slow":
		time.Sleep(300 * time.Millisecond)
	case "fail":
		return finish(1, nil)
	case "client-expectation":
		return finish(1, func(s map[string]any) { s["failure"] = map[string]any{"kind": "client_expectation"} })
	case "error":
		return finish(2, reason(extra))
	case "error-incomplete":
		return finish(2, func(s map[string]any) {
			reason("logon_timeout")(s)
			s["evidence"] = map[string]any{"completeness": "incomplete"}
		})
	case "error-journal":
		return finish(2, func(s map[string]any) {
			reason("logon_timeout")(s)
			s["checks"] = []any{map[string]any{"id": "journal.complete", "satisfied": false, "observed": "disk full"}}
		})
	case "pass-incomplete":
		return finish(0, func(s map[string]any) { s["evidence"] = map[string]any{"completeness": "incomplete"} })
	case "rejects":
		return finish(0, func(s map[string]any) {
			s["session"] = map[string]any{
				"session_rejects": map[string]any{"inbound": 1, "events": []any{map[string]any{
					"direction": "inbound", "ref_msg_type_name": "ExecutionReport", "reason_description": "Value is incorrect"}}},
				"business_message_rejects": map[string]any{"outbound": 1},
			}
		})
	}
	return finish(0, nil)
}

// ---- tests that must fail ----

const child = "FAULTHEX_TEST_CHILD"

// red runs body as a test in a process of its own and requires that it fails,
// says every one of want, and leaves its evidence behind.
func red(t *testing.T, name string, body func(t *testing.T), want ...string) {
	t.Run(name, func(t *testing.T) {
		t.Parallel()
		if os.Getenv(child) == t.Name() {
			body(t)
			return
		}
		out, dirs, err := again(t)
		if err == nil {
			t.Fatalf("the test passed, but must fail:\n%s", out)
		}
		for _, w := range want {
			if !strings.Contains(out, w) {
				t.Errorf("the output lacks %q:\n%s", w, out)
			}
		}
		if len(dirs) != 1 {
			t.Errorf("kept run directories: %v, want one\n%s", dirs, out)
		}
	})
}

// again runs the current test in a child and returns what it left in TMPDIR.
func again(t *testing.T) (string, []string, error) {
	t.Helper()
	tmp := t.TempDir()
	cmd := exec.Command(os.Args[0], "-test.v", "-test.timeout=60s", "-test.run=^"+strings.ReplaceAll(t.Name(), "/", "$/^")+"$")
	cmd.Env = append(os.Environ(), child+"="+t.Name(), "TMPDIR="+tmp, "TEMP="+tmp, "TMP="+tmp, "FAULTHEX_RUNS=")
	out, err := cmd.CombinedOutput()
	if !strings.Contains(string(out), "=== RUN   "+t.Name()) {
		t.Fatalf("the child did not run the test: %v\n%s", err, out)
	}
	dirs, _ := filepath.Glob(filepath.Join(tmp, "faulthex-*"))
	return string(out), dirs, err
}

func startFake(t *testing.T, mode string) *Broker {
	t.Helper()
	scenario, o := fake(t, mode)
	return Start(t, scenario, o)
}

func TestInfrastructureProblemsAlwaysFail(t *testing.T) {
	expectError := func(mode string) func(*testing.T) {
		return func(t *testing.T) { startFake(t, mode).Wait(t).RequireError(t, "logon_timeout") }
	}
	expectPass := func(mode string) func(*testing.T) {
		return func(t *testing.T) { startFake(t, mode).Wait(t).RequirePass(t) }
	}
	short := func(mode string) func(*testing.T) {
		return func(t *testing.T) {
			scenario, o := fake(t, mode)
			o.ReadyTimeout = 300 * time.Millisecond
			Start(t, scenario, o)
		}
	}
	red(t, "exit before readiness", expectError("exit-early"), "ended before it listened", "something is wrong")
	red(t, "never ready", short("never-ready"), "did not listen within")
	red(t, "wrong endpoint", func(t *testing.T) {
		scenario, o := fake(t, "wrong-endpoint")
		o.Port = 40000
		Start(t, scenario, o)
	}, "listens on 127.0.0.1:1, not on 127.0.0.1:40000")
	red(t, "a ready file without the line", short("file-only"), "did not listen within")
	red(t, "the line without a ready file", short("listens-without-file"), "ready.json is missing or damaged")
	red(t, "broken ready file", short("broken-file"), "ready.json is missing or damaged")
	red(t, "ready file that stays unreadable", short("unreadable-file"), "ready.json could not be read", "is a directory")
	red(t, "ready file held until FaultHex ends", func(t *testing.T) { startFake(t, "held-exit") },
		"ready.json could not be read", "permission denied")
	red(t, "ready file with another port", short("stale-file"), "ready.json does not describe this run")
	red(t, "ready file of another session", short("foreign-file"), "ready.json does not describe this run")
	red(t, "a FaultHex without listen_port 0", short("old"), "older than this helper", "Options.Port")
	red(t, "no summary", expectError("no-summary"), "without summary.json")
	red(t, "damaged summary", expectError("damaged"), "summary.json is damaged")
	red(t, "exit code and summary disagree", expectPass("contradiction"), `contradicts the status "pass"`)
	red(t, "unknown summary format", expectPass("foreign-format"), "do not fit together")
	red(t, "crash after a PASS", expectPass("crash"), `contradicts the status "pass"`)
	red(t, "crash after the expected ERROR", expectError("crash-in-error"), `contradicts the status "error"`)
	red(t, "PASS without complete evidence", expectPass("pass-incomplete"), "PASS with unreliable evidence")
	red(t, "expected ERROR without complete evidence", expectError("error-incomplete"), "cannot confirm it: evidence is incomplete")
	red(t, "expected ERROR without a journal", expectError("error-journal"), "cannot confirm it: journal.complete: disk full")
	red(t, "helper's time limit", func(t *testing.T) {
		b := startFake(t, "until-asked")
		b.limit = 100 * time.Millisecond
		b.Wait(t).RequireError(t, "interrupted")
	}, "stopped by the helper: it did not end within its time limit")
}

func TestBrokenScenarioIsNeverForgotten(t *testing.T) {
	const verdict = "FaultHex scenario: ERROR"
	red(t, "no Wait", func(t *testing.T) { startFake(t, "error order_timeout") }, verdict, "reason: order_timeout")
	red(t, "result ignored", func(t *testing.T) { startFake(t, "error order_timeout").Wait(t) }, verdict)
	red(t, "result assigned to nothing", func(t *testing.T) { _ = startFake(t, "error order_timeout").Wait(t) }, verdict)
	red(t, "verdict read but not checked", func(t *testing.T) {
		t.Log("verdict", startFake(t, "error order_timeout").Wait(t).Verdict)
	}, verdict)
	red(t, "return before Wait", func(t *testing.T) {
		b := startFake(t, "error order_timeout")
		if b.Port > 0 {
			return
		}
		b.Wait(t).RequirePass(t)
	}, verdict)
	red(t, "no Wait and a crash", func(t *testing.T) { startFake(t, "crash") }, "FaultHex gave no result")
	red(t, "test ends first", func(t *testing.T) { startFake(t, "slow"); t.Error("own") }, "own", "evidence:")
	red(t, "FAIL", func(t *testing.T) { startFake(t, "fail").Wait(t).RequirePass(t) }, "FaultHex scenario: FAIL")
	red(t, "warnings", func(t *testing.T) { startFake(t, "rejects").Wait(t).RequireNoWarnings(t) },
		"Session Reject sent by the client about ExecutionReport: Value is incorrect")
}

func TestExpectedOutcomeNeedsItsReason(t *testing.T) {
	red(t, "another ERROR", func(t *testing.T) {
		startFake(t, "error order_timeout").Wait(t).RequireError(t, "logon_timeout")
	}, "ERROR for another reason: order_timeout, want logon_timeout")
	red(t, "no reason", func(t *testing.T) {
		startFake(t, "error order_timeout").Wait(t).RequireError(t, "")
	}, "an expected ERROR needs its reason")
	red(t, "FaultHex's own error", func(t *testing.T) {
		startFake(t, "error internal_error").Wait(t).RequireError(t, "internal_error")
	}, "cannot confirm it: FaultHex ended by internal_error")
	red(t, "PASS instead of ERROR", func(t *testing.T) {
		startFake(t, "pass").Wait(t).RequireError(t, "logon_timeout")
	}, "PASS, want ERROR (logon_timeout)")
	red(t, "another FAIL", func(t *testing.T) {
		startFake(t, "fail").Wait(t).RequireFail(t, "client_expectation")
	}, "FAIL for another reason: broker_invariant, want client_expectation")
}

func TestUsersOwnFailure(t *testing.T) {
	red(t, "after a broker PASS", func(t *testing.T) {
		startFake(t, "pass").Wait(t).RequirePass(t)
		t.Fatal("filled 60, want 100")
	}, "filled 60, want 100", "FaultHex scenario: PASS", "evidence:")
	red(t, "before Wait", func(t *testing.T) {
		b := startFake(t, "error order_timeout")
		t.Fatal("filled 60, want 100")
		b.Wait(t)
	}, "filled 60, want 100", "reason: order_timeout")
	red(t, "while the broker still waits", func(t *testing.T) {
		startFake(t, "until-asked")
		t.Fatal("filled 60, want 100")
	}, "filled 60, want 100", "stopped by the helper: the test had already failed")
	red(t, "panic", func(t *testing.T) {
		startFake(t, "until-asked")
		panic("user's own")
	}, "user's own", "stopped by the helper: the test had already failed")
	red(t, "panic after a broker PASS", func(t *testing.T) {
		startFake(t, "pass").Wait(t).RequirePass(t)
		panic("user's own")
	}, "user's own")
}

func TestForcedEndIsNotAPass(t *testing.T) {
	if testing.Short() {
		t.Skip("takes the whole shutdown time")
	}
	red(t, "hang", func(t *testing.T) {
		b := startFake(t, "hang")
		b.limit = 100 * time.Millisecond
		b.Wait(t)
	}, "stopped by the helper", "it had to be killed")
}

// ---- tests that pass ----

func TestReadiness(t *testing.T) {
	for _, mode := range []string{"pass", "crlf", "split", "late", "large-output"} {
		t.Run(mode, func(t *testing.T) { startFake(t, mode).Wait(t).RequirePass(t) })
	}
}

// WIN-02: a file that another program holds for a moment is read when it is
// free. Stands in for a sharing violation on Windows; it does not prove one.
func TestHeldFiles(t *testing.T) {
	begin := time.Now()
	b := startFake(t, "held")
	if held := time.Since(begin); held < 300*time.Millisecond || b.Port != 40000 {
		t.Errorf("ready after %v at port %d, though ready.json was held", held, b.Port)
	}
	b.Wait(t).RequirePass(t)

	file := filepath.Join(t.TempDir(), "summary.json")
	if err := os.WriteFile(file, []byte("whole"), 0); err != nil {
		t.Fatal(err)
	}
	time.AfterFunc(100*time.Millisecond, func() { _ = os.Chmod(file, 0o644) })
	if text, err := readPublished(file, time.Now().Add(heldTimeout), nil); err != nil || string(text) != "whole" {
		t.Errorf("%q, %v", text, err)
	}
	if _, err := readPublished(t.TempDir(), time.Now().Add(20*time.Millisecond), nil); err == nil {
		t.Error("a file that stays unreadable must be an error")
	}
}

func TestExpectedOutcomes(t *testing.T) {
	startFake(t, "client-expectation").Wait(t).RequireFail(t, "client_expectation")
	startFake(t, "fail").Wait(t).RequireFail(t, "broker_invariant")
	startFake(t, "error logon_timeout").Wait(t).RequireError(t, "logon_timeout")
}

func TestEndpoint(t *testing.T) {
	scenario, o := fake(t, "pass")
	if b := Start(t, scenario, o); b.Address() != "127.0.0.1:40000" {
		t.Errorf("address %s, want the one FaultHex names", b.Address())
	}
	for _, mode := range []string{"pass", "old"} { // an older FaultHex works with a given port
		scenario, o := fake(t, mode)
		o.Port = 40002
		if b := Start(t, scenario, o); b.Address() != "127.0.0.1:40002" {
			t.Errorf("%s: address %s, want the given one", mode, b.Address())
		}
	}
}

func TestTemporaryEvidenceIsRemovedAfterSuccess(t *testing.T) {
	if os.Getenv(child) == t.Name() {
		b := startFake(t, "pass")
		b.Wait(t).RequirePass(t)
		if _, err := os.Stat(b.Dir); err != nil {
			t.Error("the evidence must stay until the test ends")
		}
		return
	}
	if out, dirs, err := again(t); err != nil || len(dirs) != 0 {
		t.Errorf("%v, kept %v\n%s", err, dirs, out)
	}
}

func TestNamedDirectoriesAreKept(t *testing.T) {
	for _, how := range []string{"Options.Dir", "FAULTHEX_RUNS"} {
		dir := filepath.Join(t.TempDir(), "path with spaces")
		t.Run(how, func(t *testing.T) {
			scenario, o := fake(t, "pass")
			if how == "FAULTHEX_RUNS" {
				t.Setenv(how, dir)
			} else {
				o.Dir = dir
			}
			Start(t, scenario, o).Wait(t).RequirePass(t)
		})
		if found, _ := filepath.Glob(filepath.Join(dir, "*", "run", "summary.json")); len(found) != 1 {
			t.Errorf("%s: kept %v, want one run", how, found)
		}
	}
}

func TestSkippedTestStopsItsBroker(t *testing.T) {
	var b *Broker
	t.Run("skipped", func(t *testing.T) {
		b = startFake(t, "until-asked")
		t.Skip("on purpose: this is what is tested")
	})
	select {
	case <-b.exited:
	default:
		t.Error("the process still runs")
	}
}

func TestExplicitBinaryMustExist(t *testing.T) {
	t.Setenv("FAULTHEX_BIN", os.Args[0])
	if _, err := findBinary(filepath.Join(t.TempDir(), "absent")); err == nil || !strings.Contains(err.Error(), "Options.Binary") {
		t.Errorf("a wrong explicit path must not fall back to another binary: %v", err)
	}
	t.Setenv("FAULTHEX_BIN", "")
	t.Setenv("PATH", t.TempDir())
	if _, err := findBinary(""); err == nil || !strings.Contains(err.Error(), "FAULTHEX_BIN") {
		t.Errorf("no advice in %v", err)
	}
}

// ---- pure functions ----

func TestRejectsBeyondTheListAreCounted(t *testing.T) {
	got := rejects{Inbound: 2, Outbound: 1}.list("BusinessMessageReject")
	if len(got) != 3 {
		t.Errorf("%d rejects, want 3: %v", len(got), got)
	}
}

// ---- the real FaultHex, without a FIX client ----

const realScenario = `{"schema":"faulthex.scenario/1","name":"one-order","orders":[
 {"id":"buy","match":{"qty":"100"},"steps":[{"ack":{}},{"trade":{"qty":"100","px":"100.00"}}]}]}`

func real(t testing.TB, text string) (string, Options) {
	t.Helper()
	if os.Getenv("FAULTHEX_BIN") == "" {
		if os.Getenv("FAULTHEX_REQUIRED") != "" {
			t.Fatal("FAULTHEX_REQUIRED is set, but FAULTHEX_BIN is not")
		}
		t.Skip("FAULTHEX_BIN is not set")
	}
	dir := filepath.Join(t.TempDir(), "path with spaces")
	file := filepath.Join(dir, "scenario.json")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(file, []byte(text), 0o644); err != nil {
		t.Fatal(err)
	}
	return file, Options{LogonTimeout: time.Second}
}

func TestRealNoClient(t *testing.T) {
	scenario, o := real(t, realScenario)
	r := Start(t, scenario, o).Wait(t)
	r.RequireError(t, "logon_timeout")
	if !strings.Contains(r.String(), "No FIX session was established") {
		t.Errorf("no explanation in\n%s", r)
	}
}

func TestRealParallel(t *testing.T) {
	for i := 0; i < 8; i++ {
		t.Run(strconv.Itoa(i), func(t *testing.T) {
			t.Parallel()
			scenario, o := real(t, realScenario)
			Start(t, scenario, o).Wait(t).RequireError(t, "logon_timeout")
		})
	}
}

func TestRealProblems(t *testing.T) {
	if os.Getenv(child) == "" {
		real(t, realScenario) // skip once, not in every subtest
	}
	red(t, "bad scenario", func(t *testing.T) {
		scenario, o := real(t, `{"schema":"faulthex.scenario/1","nonsense":1}`)
		Start(t, scenario, o)
	}, "ended before it listened", "nonsense")
	red(t, "busy fixed port", func(t *testing.T) {
		l, err := net.Listen("tcp", "127.0.0.1:0")
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { l.Close() })
		scenario, o := real(t, realScenario)
		o.Port = l.Addr().(*net.TCPAddr).Port
		Start(t, scenario, o)
	}, "ended before it listened", "Another process has this port")
	red(t, "forgotten Wait", func(t *testing.T) {
		scenario, o := real(t, realScenario)
		Start(t, scenario, o)
	}, "FaultHex scenario: ERROR", "reason: logon_timeout")
}
