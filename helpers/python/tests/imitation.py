"""Stands in for FaultHex in the helper's tests, to produce the crashes and
damage a sound binary does not. The scenario file holds the mode."""
import json
import os
import signal
import sys
import time
from pathlib import Path


def main():
    arg = dict(zip(sys.argv[2::2], sys.argv[3::2]))
    out = Path(arg["--out"])
    out.mkdir(parents=True)
    mode, _, extra = Path(arg["--scenario"]).read_text().partition(" ")
    session = json.loads(Path(arg["--config"]).read_text())["session"]
    port = session["listen_port"]
    if mode == "old" and not port:  # as before listen_port 0 and ready.json
        print("faulthex serve: config.json: session.listen_port must be between 1 and 65535")
        return 64
    port = port or 40000  # nobody connects to it
    ready = f"Listening: 127.0.0.1:{port}\n"

    def say(text):
        sys.stdout.write(text)
        sys.stdout.flush()

    def publish(**change):
        (out / "ready.json").write_text(json.dumps({
            "schema": "faulthex.ready/1", "address": "127.0.0.1", "port": port,
            "broker_comp_id": session["sender_comp_id"], "initiator_comp_id": session["target_comp_id"], **change}))

    recorded = {}  # what summary.json says about the book, if the mode has one
    if mode == "book":  # "book {file} {verdict and its extra}": a book the test wrote
        file, _, rest = extra.partition(" ")
        book = json.loads(Path(file).read_text())
        recorded = book["summary"]
        if book["state"] is not None:
            (out / "broker_state.json").write_text(book["state"])
        mode, _, extra = rest.partition(" ")

    def finish(code, reason="initiator_logout", **change):
        s = {"status": ("pass", "fail", "error")[code], "summary": "imitated", "warnings": [],
             "termination": {"reason": reason}, "evidence": {"completeness": "complete"}, "checks": [],
             "session": {"session_rejects": {}, "business_message_rejects": {}}, **recorded, **change}
        (out / "summary.json").write_text(json.dumps({k: v for k, v in s.items() if v is not None}))
        return code

    # before readiness
    if mode == "exit-early":
        say("error: something is wrong\n")
        return 2
    if mode == "never-ready":
        say("not Listening: 127.0.0.1:1\nListening: 127.0.0.1:1")  # no complete line
        time.sleep(60)
    if mode == "wrong-endpoint":
        say("Listening: 127.0.0.1:1\n")
        time.sleep(60)
    if mode == "broken-file":
        (out / "ready.json").write_text('{"schema":"faulthex.re')
    elif mode == "stale-file":
        publish(port=40001)
    elif mode == "foreign-file":
        publish(initiator_comp_id="SOMEBODY_ELSE")
    elif mode == "unreadable-file":  # for good: a directory
        (out / "ready.json").mkdir()
    elif mode not in ("old", "no-file"):
        publish()
    if mode in ("held", "held-exit"):  # as a virus scanner on Windows would, but for longer
        (out / "ready.json").chmod(0)
    if mode == "file-only":  # left by another run; this process says nothing
        time.sleep(60)
    if mode == "crlf":
        ready = "FaultHex\r\nlog: Listening: 1.2.3.4:5\r\n" + ready.strip() + "\r\n"
    if mode == "split":
        say(ready[:20])
        time.sleep(0.05)
        ready = ready[20:]
    if mode == "late":
        time.sleep(0.7)
    if mode == "hang":
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
    if mode == "until-asked":
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(finish(2, "interrupted")))
    say(ready)

    # after it
    if mode == "held":
        time.sleep(0.3)
        (out / "ready.json").chmod(0o644)
        finish(0)
        (out / "summary.json").chmod(0)
        if os.fork() == 0:  # the summary stays held for a while after this process has ended
            time.sleep(0.3)
            (out / "summary.json").chmod(0o644)
        return 0
    if mode == "held-exit":
        time.sleep(0.1)
        return finish(0)
    if mode == "no-summary":
        return 0
    if mode == "damaged":
        (out / "summary.json").write_text('{"status":"pa')
        return 0
    if mode == "contradiction":
        finish(0)
        return 2
    if mode == "foreign-format":
        return finish(0, evidence=None)
    if mode == "crash":
        finish(0)
        os.abort()
    if mode == "crash-in-error":
        finish(2, "logon_timeout")
        return 134
    if mode in ("hang", "until-asked"):
        time.sleep(60)
    if mode == "large-output":
        say(("x" * 1023 + "\n") * 8192)
    if mode == "slow":
        time.sleep(0.3)
    if mode == "fail":
        return finish(1)
    if mode == "client-expectation":
        return finish(1, failure={"kind": "client_expectation"})
    if mode == "error":
        return finish(2, extra)
    if mode == "error-incomplete":
        return finish(2, "logon_timeout", evidence={"completeness": "incomplete"})
    if mode == "error-journal":
        return finish(2, "logon_timeout", checks=[{"id": "journal.complete", "satisfied": False, "observed": "disk full"}])
    if mode == "pass-incomplete":
        return finish(0, evidence={"completeness": "incomplete"})
    if mode == "rejects":
        return finish(0, session={
            "session_rejects": {"inbound": 1, "events": [{"direction": "inbound", "ref_msg_type_name": "ExecutionReport",
                                                          "reason_description": "Value is incorrect"}]},
            "business_message_rejects": {"outbound": 1}})
    return finish(0)


sys.exit(main())
