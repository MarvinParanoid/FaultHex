#!/usr/bin/env python3
"""Runs the serve stability matrix (serve_matrix.json) and records every run.

Developer tooling, not part of FaultHex: it needs Python 3.9+ and CMake, and
only the standard library. It drives a faulthex binary -- a build's or an
installed kit's -- against the separate-process synthetic initiator
(faulthex_serve_driver, built with the tests and never installed), through
cmake/FaultHexServeE2E.cmake, exactly as the CLI end-to-end tests do.
Series of kind `catch2` instead run one case of the integration test binary
(--integration) per process: serve on a thread of that process, with the
same synthetic initiator and the deterministic barriers of the test.

Every run is classified against its series' expected outcome. There are no
retries: each attempt is recorded, whatever it gave. Usage:

  run_stability.py --faulthex PATH --driver PATH --dictionary PATH
                   --build-kind release|asan --out DIR
                   [--sanitizer none|asan-ubsan|msvc-asan] [--series NAME ...]
                   [--matrix FILE] [--timeout SECONDS] [--integration PATH]

Exit 0 when every run was as expected, 1 otherwise, 64 on a usage error.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import socket
import statistics
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
E2E_SCRIPT = REPO / "cmake" / "FaultHexServeE2E.cmake"
EXAMPLE = REPO / "examples" / "serve" / "new-then-fill.json"
SCENARIO_EXAMPLES = REPO / "examples" / "scenarios"
SANITIZER_TEXT = re.compile(r"AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:")


def sanitizer_env(kind: str) -> dict[str, str]:
    """The same options the CMake test presets set."""
    if kind == "asan-ubsan":
        return {
            "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=0:strict_string_checks=1:detect_stack_use_after_return=1",
            "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1",
            "LSAN_OPTIONS": f"suppressions={REPO / 'tests' / 'data' / 'lsan.supp'}:print_suppressions=0",
        }
    if kind == "msvc-asan":
        return {"ASAN_OPTIONS": "abort_on_error=0:strict_string_checks=1"}
    return {}


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def port_is_free(port: int) -> bool:
    """True if nothing listens on 127.0.0.1:port any more."""
    with socket.socket() as s:
        if os.name != "nt":
            # Ignore connections in TIME_WAIT; a listener still makes bind fail.
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def read_json(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception as e:  # noqa: BLE001 - recorded, not raised
        return {"_unreadable": str(e)}


def faulthex_processes() -> list[str]:
    """faulthex processes running now, by the platform's own tool."""
    try:
        if os.name == "nt":
            out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq faulthex.exe", "/FO", "CSV", "/NH"],
                                 capture_output=True, text=True, timeout=30).stdout
            return [line for line in out.splitlines() if line.lower().startswith('"faulthex.exe"')]
        out = subprocess.run(["ps", "-eo", "pid=,comm="], capture_output=True, text=True, timeout=30).stdout
        return [line.strip() for line in out.splitlines() if line.split()[-1:] == ["faulthex"]]
    except Exception as e:  # noqa: BLE001
        return [f"process scan failed: {e}"]


class Runner:
    def __init__(self, args: argparse.Namespace, env: dict[str, str]):
        self.args = args
        self.env = env
        self.out: Path = args.out
        self.start_stop_port = free_port()
        self.start_stop_config = self.out / "start-stop config.json"
        config = json.loads(EXAMPLE.read_text(encoding="utf-8"))
        config["session"]["listen_port"] = self.start_stop_port
        config["timeouts_seconds"]["logon"] = 1
        self.start_stop_config.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    def execute(self, cmd: list[str]) -> tuple[int | None, list[int] | None, str, float, bool]:
        """(the command's own exit code, the exit codes it reports, output, seconds, timed out).

        Through the E2E script the reported codes are serve's and the
        driver's, read from its output; run directly, they are the command's.
        """
        started = time.monotonic()
        try:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=self.args.timeout, env=self.env)
            text = p.stdout + p.stderr
            codes = [p.returncode]
            found = re.search(r"exit codes \(serve;driver\): ([-0-9]+);([-0-9]+)", text)
            if found:
                codes = [int(found.group(1)), int(found.group(2))]
            return p.returncode, codes, text, time.monotonic() - started, False
        except subprocess.TimeoutExpired as e:
            text = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
            return None, None, text, time.monotonic() - started, True

    def one(self, series: dict, index: int) -> dict:
        run_root = self.out / "runs" / series["name"] / f"{index:03d}"
        problems: list[str] = []
        expect = series["expect"]
        if series["kind"] == "e2e":
            cmd = ["cmake", f"-DFAULTHEX={self.args.faulthex}", f"-DDRIVER={self.args.driver}",
                   f"-DDICTIONARY={self.args.dictionary}", f"-DSCENARIO={series['scenario']}",
                   f"-DOUT_MODE={series.get('out_mode', 'absolute')}", f"-DRUN_ROOT={run_root}"]
            if "scenario_file" in series:
                cmd.append(f"-DSCENARIO_FILE={SCENARIO_EXAMPLES / series['scenario_file']}")
            cmd += ["-P", str(E2E_SCRIPT)]
            script_rc, codes, text, seconds, timed_out = self.execute(cmd)
            summary = read_json(run_root / "serve run" / "summary.json")
            config = read_json(run_root / "serve config.json")
            port = config.get("session", {}).get("listen_port")
            if "DRIVER PASS" not in text:
                problems.append("the driver did not report DRIVER PASS")
            if script_rc not in (0, None):
                problems.append(f"the E2E script failed ({script_rc})")
        elif series["kind"] == "catch2":  # one integration case, in a process of its own
            run_root.mkdir(parents=True, exist_ok=True)
            cmd = [str(self.args.integration), series["test"]]
            _, codes, text, seconds, timed_out = self.execute(cmd)
            summary, port = None, None
            found = re.search(r"All tests passed \(\d+ assertions? in (\d+) test cases?\)", text)
            if not found or int(found.group(1)) != series["test_cases"]:
                problems.append(f"expected 'All tests passed' for {series['test_cases']} test case(s)")
        else:  # start-stop: listen, nobody logs on, end; the same port every time
            run_root.mkdir(parents=True, exist_ok=True)
            cmd = [str(self.args.faulthex), "serve", "--config", str(self.start_stop_config), "--out",
                   str(run_root / "serve run")]
            _, codes, text, seconds, timed_out = self.execute(cmd)
            summary = read_json(run_root / "serve run" / "summary.json")
            port = self.start_stop_port
            if f"Listening: 127.0.0.1:{port}" not in text:
                problems.append("did not listen on the series' port")
            (run_root / "console.txt").write_text(text, encoding="utf-8")
        if codes != expect["exit"]:
            problems.append(f"exit codes {codes}, expected {expect['exit']}")
        if summary is not None:  # a catch2 case asserts its own artifacts
            if summary.get("status") != expect["status"]:
                problems.append(f"summary status {summary.get('status')!r}")
            if summary.get("termination", {}).get("reason") != expect["termination"]:
                problems.append(f"termination {summary.get('termination', {}).get('reason')!r}")
            if summary.get("external_business", {}).get("status") != "not_evaluated":
                problems.append("external_business is not not_evaluated")
        listener_left = port is not None and not port_is_free(int(port))
        if listener_left:
            problems.append(f"127.0.0.1:{port} still has a listener after the run")
        sanitizer = bool(SANITIZER_TEXT.search(text))
        if sanitizer:
            problems.append("sanitizer diagnostic")
        crashed = codes is not None and any(c < 0 for c in codes)
        kind = "TIMEOUT" if timed_out else "CRASH" if crashed else "expected" if not problems else "UNEXPECTED"
        if kind != "expected" or series["kind"] != "start-stop":
            run_root.mkdir(parents=True, exist_ok=True)
            (run_root / "console.txt").write_text(text, encoding="utf-8")
        return {"series": series["name"], "index": index, "exit": codes, "seconds": round(seconds, 3), "kind": kind,
                "problems": problems, "sanitizer": sanitizer, "listener_left": listener_left}


def percentile(values: list[float], p: float) -> float:
    ordered = sorted(values)
    k = max(0, min(len(ordered) - 1, int(round(p / 100 * len(ordered) + 0.5)) - 1))
    return ordered[k]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--faulthex", type=Path, required=True)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--dictionary", type=Path, required=True)
    parser.add_argument("--build-kind", choices=["release", "asan"], required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sanitizer", choices=["none", "asan-ubsan", "msvc-asan"], default="none")
    parser.add_argument("--series", nargs="*", default=None)
    parser.add_argument("--matrix", type=Path, default=HERE / "serve_matrix.json")
    parser.add_argument("--timeout", type=float, default=400.0)
    parser.add_argument("--integration", type=Path, default=None,
                        help="faulthex_integration_tests, for series of kind catch2")
    try:
        args = parser.parse_args()
    except SystemExit as e:
        return 64 if e.code else 0
    for name in ("faulthex", "driver", "dictionary", "matrix"):
        path = getattr(args, name)
        if not path.is_file():
            print(f"run_stability: --{name} {path} is not a file", file=sys.stderr)
            return 64
        setattr(args, name, path.resolve())
    if args.out.exists() and any(args.out.iterdir()):
        print(f"run_stability: {args.out} exists and is not empty; refusing to mix series", file=sys.stderr)
        return 64
    args.out.mkdir(parents=True, exist_ok=True)
    args.out = args.out.resolve()

    matrix = json.loads(args.matrix.read_text(encoding="utf-8"))
    plan = [s for s in matrix["series"] if args.series is None or s["name"] in args.series]
    if args.series and len(plan) != len(set(args.series)):
        print(f"run_stability: unknown series in {args.series}", file=sys.stderr)
        return 64
    if any(s["kind"] == "catch2" for s in plan):
        if args.integration is None or not args.integration.is_file():
            print("run_stability: series of kind catch2 need --integration FILE", file=sys.stderr)
            return 64
        args.integration = args.integration.resolve()
    env = dict(os.environ)
    env.update(sanitizer_env(args.sanitizer))

    before = faulthex_processes()
    environment = {"platform": platform.platform(), "python": platform.python_version(),
                   "faulthex": str(args.faulthex), "build_kind": args.build_kind, "sanitizer": args.sanitizer,
                   "matrix": matrix.get("schema"), "started_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                   "faulthex_processes_before": before}
    version = subprocess.run([str(args.faulthex), "--version"], capture_output=True, text=True, env=env)
    environment["faulthex_version"] = version.stdout.strip()
    (args.out / "environment.json").write_text(json.dumps(environment, indent=2) + "\n", encoding="utf-8")

    runner = Runner(args, env)
    results: list[dict] = []
    with open(args.out / "runs.jsonl", "a", encoding="utf-8") as log:
        for series in plan:
            count = series["runs"][args.build_kind]
            for index in range(1, count + 1):
                result = runner.one(series, index)
                results.append(result)
                log.write(json.dumps(result) + "\n")
                log.flush()
                print(f"{series['name']} {index}/{count} {result['kind']} exit={result['exit']} "
                      f"{result['seconds']}s {result['problems'] or ''}", flush=True)
    after = faulthex_processes()

    rows = []
    for series in plan:
        runs = [r for r in results if r["series"] == series["name"]]
        seconds = [r["seconds"] for r in runs]
        counts = {k: sum(r["kind"] == k for r in runs) for k in ("expected", "UNEXPECTED", "TIMEOUT", "CRASH")}
        rows.append({"series": series["name"], "runs": len(runs), **counts,
                     "sanitizer": sum(r["sanitizer"] for r in runs),
                     "listener_left": sum(r["listener_left"] for r in runs),
                     "median_s": round(statistics.median(seconds), 2) if seconds else None,
                     "p95_s": round(percentile(seconds, 95), 2) if seconds else None,
                     "max_s": round(max(seconds), 2) if seconds else None})
    expected = sum(r["kind"] == "expected" for r in results)
    leftover = [p for p in after if p not in before]
    summary = {"total": len(results), "expected": expected, "series": rows,
               "faulthex_processes_after": after, "leftover_processes": leftover,
               "finished_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    lines = [f"{r['series']:20} runs={r['runs']:3} expected={r['expected']:3} unexpected={r['UNEXPECTED']} "
             f"timeout={r['TIMEOUT']} crash={r['CRASH']} sanitizer={r['sanitizer']} listener_left={r['listener_left']} "
             f"median={r['median_s']}s p95={r['p95_s']}s max={r['max_s']}s" for r in rows]
    lines.append(f"TOTAL {expected}/{len(results)} expected; leftover faulthex processes: {len(leftover)}")
    (args.out / "summary.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    return 0 if expected == len(results) and not leftover else 1


if __name__ == "__main__":
    sys.exit(main())
