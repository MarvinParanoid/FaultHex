#!/usr/bin/env python3
"""usage: scripts/junit_summary.py <faulthex results dir>  -> markdown table of ctest results per run."""
import pathlib
import sys
import xml.etree.ElementTree as ElementTree


def main():
    root = pathlib.Path(sys.argv[1])
    runs = {}
    names = set()
    for junit in sorted(root.glob("*.junit.xml")):
        run = junit.name[: -len(".junit.xml")]
        results = {}
        for case in ElementTree.parse(junit).getroot().iter("testcase"):
            name = case.get("name")
            if case.find("failure") is not None or case.find("error") is not None:
                status = "FAIL"
            elif case.find("skipped") is not None or case.get("status") in ("notrun", "disabled"):
                status = "NOT RUN"
            else:
                status = "PASS"
            results[name] = status
            names.add(name)
        runs[run] = results
    if not runs:
        print("no junit files found")
        return
    columns = sorted(runs)
    print("| test | " + " | ".join(columns) + " |")
    print("|---|" + "---|" * len(columns))
    for name in sorted(names):
        print(f"| {name} | " + " | ".join(runs[c].get(name, "-") for c in columns) + " |")
    print()
    for column in columns:
        values = list(runs[column].values())
        print(f"- {column}: {values.count('PASS')} pass, {values.count('FAIL')} fail, "
              f"{values.count('NOT RUN')} not run, {len(values)} total")


if __name__ == "__main__":
    main()
