#!/usr/bin/env python3
"""Groups sanitizer reports from run and FaultHex logs by defect ID.

usage: scripts/classify.py <dir with *.log> [...] > classification.md

The mapping is a first pass for a human reviewer, not a verdict: every report keeps its log file and its top
frames so the assignment can be checked. Reports that match no rule are listed as UNCLASSIFIED.
"""
import collections
import pathlib
import re
import sys

RULES = [
    ("QF-04", "lsan", [r"SocketAcceptor\.cpp", r"ThreadedSocketAcceptor\.cpp", r"SocketServer\.cpp", r"Utility\.cpp"],
     [r"onInitialize|socket_createAcceptor|SocketServer::SocketServer|SocketServer::add"]),
    ("QF-02b", "ubsan", [r"fix4\d/Message\.h", r"fix5\d\w*/Message\.h", r"fixt11/Message\.h"], [r"Header"]),
    ("QF-02a", "ubsan", [r"FieldMap\.h", r"Session\.cpp"], [r"UInt64Field|getField|FieldBase|IntField|StringField"]),
    ("QF-01a", "any", [r"SocketAcceptor\.cpp"], [r"onStart|onStop|m_pServer|SocketServer|SocketMonitor"]),
    ("QF-07", "any", [r"ThreadedSocketAcceptor\.cpp"], [r"m_threads|addThread|removeThread|socketAcceptorThread|onStop"]),
    ("QF-10", "any", [r"ThreadedSocketConnection\.cpp"], [r"disconnect|m_disconnect|socket_close"]),
    ("QF-01b", "tsan", [r"Mutex\.h"], [r"Mutex::lock|Mutex::unlock|m_count|m_threadID"]),
    ("QF-01c", "tsan", [r"SessionState\.h", r"FieldTypes\.h"], [r"UtcTimeStamp|DateTime|lastSentTime|lastReceivedTime|withinHeartBeat|needHeartbeat|needTestRequest|timedOut|logonTimedOut"]),
    ("QF-01d", "tsan", [r"SessionState\.h"], [r"enabled|receivedLogon|sentLogon|sentLogout|receivedReset|sentReset|initiate"]),
    ("QF-05", "any", [r"SocketMonitor\.cpp", r"SocketServer\.cpp"], [r"close|drop|~SocketMonitor"]),
]

REPORT_START = re.compile(
    r"(==\d+==ERROR: (AddressSanitizer|LeakSanitizer): [\w-]+|WARNING: ThreadSanitizer: [\w ()-]+|"
    r"^\S+:\d+:\d+: runtime error: .*)", re.M)
SUMMARY = re.compile(r"SUMMARY: (\w+): (.*)")
FRAME = re.compile(r"#(\d+) 0x[0-9a-f]+ in (.+?) (\S+:\d+(?::\d+)?)")


def kind_of(header):
    if "ThreadSanitizer" in header:
        return "tsan"
    if "runtime error" in header:
        return "ubsan"
    if "LeakSanitizer" in header:
        return "lsan"
    return "asan"


def split_reports(text):
    starts = [m.start() for m in REPORT_START.finditer(text)]
    for index, start in enumerate(starts):
        end = starts[index + 1] if index + 1 < len(starts) else len(text)
        yield text[start:end]


def classify(kind, block):
    head = block[:6000]
    for defect, rule_kind, file_patterns, symbol_patterns in RULES:
        if rule_kind not in ("any", kind):
            continue
        if any(re.search(p, head) for p in file_patterns) and any(re.search(p, head) for p in symbol_patterns):
            return defect
    frames = FRAME.findall(head)
    locations = " ".join(location for _, _, location in frames)
    if frames and "quickfix" not in locations and "/src/C++/" not in locations:
        return "TEST-INFRA"
    if kind == "lsan" and "qf_preflight" in locations:
        return "TEST-INFRA"
    return "UNCLASSIFIED"


def first_quickfix_frame(block):
    for _, function, location in FRAME.findall(block):
        if "/src/C++/" in location or "quickfix" in location:
            return f"{function} {location.split('/src/')[-1]}"
    frames = FRAME.findall(block)
    if frames:
        return f"{frames[0][1]} {frames[0][2].split('/')[-1]}"
    return "-"


def main():
    groups = collections.defaultdict(list)
    for root in sys.argv[1:]:
        for log in sorted(pathlib.Path(root).rglob("*.log")):
            text = log.read_text(errors="replace")
            for block in split_reports(text):
                header = block.splitlines()[0].strip()
                kind = kind_of(header)
                summary = SUMMARY.search(block)
                key_line = summary.group(2) if summary else header
                defect = classify(kind, block)
                groups[(defect, kind, re.sub(r"0x[0-9a-f]+", "0x?", key_line))].append(
                    (log, first_quickfix_frame(block)))
    print("| defect | kind | reports | distinct site | first quickfix frame | example log |")
    print("|---|---|---|---|---|---|")
    for (defect, kind, site), hits in sorted(groups.items(), key=lambda item: (item[0][0], -len(item[1]))):
        log, frame = hits[0]
        print(f"| {defect} | {kind} | {len(hits)} | `{site[:140]}` | `{frame[:100]}` | {log} |")
    if not groups:
        print("| none | - | 0 | - | - | - |")


if __name__ == "__main__":
    main()
