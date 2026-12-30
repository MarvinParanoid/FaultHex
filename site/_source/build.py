#!/usr/bin/env python3
"""Builds site/index.html from _source/index.html and _source/release.json. Python 3 standard library only.

    python3 site/_source/build.py            write site/index.html
    python3 site/_source/build.py --check    fail if site/index.html is not what the sources give
    python3 site/_source/build.py --out DIR [--set published=true] [--set windows.available=false]
                                             a complete copy of the site in DIR, with other settings

published           false: a preview strip, and documentation links to the revision
                    true:  the public page, and documentation links to the tag
windows.available   false: the Linux-only page, with no Windows download in it
"""
import argparse, json, pathlib, re, shutil, sys

HERE = pathlib.Path(__file__).resolve().parent
SITE = HERE.parent


def settings(changes):
    r = json.loads((HERE / "release.json").read_text(encoding="utf-8"))
    for change in changes:
        path, _, value = change.partition("=")
        *parents, key = path.split(".")
        node = r
        for p in parents:
            node = node[p]
        if key not in node or type(node[key]) is not bool or value not in ("true", "false"):
            sys.exit(f"--set {change}: only the true/false settings of release.json can be changed")
        node[key] = value == "true"
    assert r["tag"] == "v" + r["version"], "tag and version differ"
    assert r["directory"] == "faulthex-" + r["version"], "directory and version differ"
    assert re.fullmatch(r"[0-9a-f]{40}", r["revision"]), "revision is not a full commit id"
    for name, suffix in (("linux", "linux-x86_64.tar.gz"), ("windows", "windows-x86_64.zip")):
        a = r[name]
        assert a["archive"] == f"faulthex-{r['version']}-{suffix}", f"{name}: unexpected archive name"
        assert re.fullmatch(r"[0-9a-f]{64}", a["sha256"]), f"{name}: sha256 is malformed"
    return r


def render(r):
    ref = r["tag"] if r["published"] else r["revision"]
    values = {
        "version": r["version"], "tag": r["tag"], "repo": r["repository"], "dir": r["directory"], "go": r["go"],
        "docs": f"{r['repository']}/blob/{ref}", "tree": f"{r['repository']}/tree/{ref}",
        "release": f"{r['repository']}/releases/download/{r['tag']}", "checksums": r["checksums"],
    }
    for name in ("linux", "windows"):
        values |= {f"{name}.{k}": r[name][k] for k in ("archive", "sha256", "tested")}
        values[f"{name}.size"] = f"{r[name]['bytes'] / 1e6:.1f} MB"
    flags = {"windows": r["windows"]["available"], "preview": not r["published"]}

    page = (HERE / "index.html").read_text(encoding="utf-8")
    block = re.compile(r"<!--#if (\w+)-->((?:(?!<!--#if ).)*?)(?:<!--#else-->((?:(?!<!--#if ).)*?))?<!--#endif-->\n?", re.S)
    while block.search(page):
        page = block.sub(lambda m: m[2] if flags[m[1]] else (m[3] or ""), page)
    page = re.sub(r"\{\{([\w.]+)\}\}", lambda m: values[m[1]], page)
    assert "<!--#" not in page and "{{" not in page, "unresolved template mark"
    return page.replace("<!doctype html>\n", "<!doctype html>\n<!-- Built from _source/ by _source/build.py. Do not edit. -->\n", 1)


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--check", action="store_true")
    a.add_argument("--out", type=pathlib.Path)
    a.add_argument("--set", action="append", default=[], metavar="KEY=BOOL")
    a = a.parse_args()
    if a.set and not a.out:
        a.error("--set needs --out; to change site/index.html, edit release.json")
    page = render(settings(a.set))
    if a.check:
        sys.exit(0 if (SITE / "index.html").read_text(encoding="utf-8") == page else "site/index.html is out of date: run build.py")
    if a.out:
        shutil.copytree(SITE, a.out, ignore=shutil.ignore_patterns("_source", "index.html"))
    (a.out or SITE).joinpath("index.html").write_text(page, encoding="utf-8")


main()
