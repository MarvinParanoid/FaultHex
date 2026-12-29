#!/bin/sh
# Runs an extracted Linux kit without a FIX client and without developer tools:
# only a POSIX shell and what the system's base image has.
#
#   check-linux-kit.sh <kit directory> <work directory>
#
# The kit may be read-only. The work directory is created and has to be new.
set -eu
kit=$1
work=$2
bin="$kit/bin/faulthex"
examples="$kit/share/doc/faulthex/examples/scenarios"
mkdir "$work"

# check <name> <expected exit code> <command>...
check() {
  name=$1 want=$2
  shift 2
  got=0
  "$@" > "$work/$name.txt" 2>&1 || got=$?
  if [ "$got" -ne "$want" ]; then
    echo "FAILED  $name: exit code $got, expected $want"
    cat "$work/$name.txt"
    exit 1
  fi
  echo "ok      $name (exit code $got)"
}

. /etc/os-release
echo "system  $PRETTY_NAME"
check version 0 "$bin" --version
# The program and its commit are the ones BUILD-INFO.txt names.
sum=$(sha256sum "$bin")
revision=$(sed -n 's/^  revision *//p' "$work/version.txt")
if ! grep -q "^executable: bin/faulthex (sha256 ${sum%% *})\$" "$kit/BUILD-INFO.txt" ||
   ! grep -q "^source_revision: $revision\$" "$kit/BUILD-INFO.txt"; then
  echo "FAILED  BUILD-INFO.txt is not about this program"
  exit 1
fi
echo "ok      BUILD-INFO.txt names this program and $revision"
check help 0 "$bin" --help
check baseline 0 "$bin" demo baseline --out "$work/run-baseline"
check recovery 0 "$bin" demo recovery --out "$work/run-recovery"
check duplicate-healthy 0 "$bin" demo duplicate --out "$work/run-healthy"
check duplicate-buggy 1 "$bin" demo duplicate --client buggy --out "$work/run-buggy"
grep -q '^FAIL: duplicate: invariant client.counts_execution_once' "$work/duplicate-buggy.txt"

count=0
for scenario in "$examples"/*.json; do
  case $scenario in */serve-scenario.json) continue ;; esac
  count=$((count + 1))
  check "validate-$(basename "$scenario" .json)" 0 \
    "$bin" scenario validate "$scenario" --config "$examples/serve-scenario.json"
done
[ "$count" -gt 0 ]
echo "ok      $count scenarios"

# The broker listens, says so in ready.json, and ends cleanly when stopped.
"$bin" serve --config "$examples/serve-scenario.json" --scenario "$examples/new-partial-filled.json" \
  --out "$work/run-serve" > "$work/serve.txt" 2>&1 &
broker=$!
tries=0
until [ -s "$work/run-serve/ready.json" ]; do
  tries=$((tries + 1))
  if [ "$tries" -gt 100 ] || ! kill -0 "$broker" 2>/dev/null; then
    echo "FAILED  serve: no ready.json"
    cat "$work/serve.txt"
    exit 1
  fi
  sleep 0.1
done
kill -TERM "$broker"
got=0
wait "$broker" || got=$?
if [ "$got" -ne 2 ] || [ ! -s "$work/run-serve/summary.json" ]; then
  echo "FAILED  serve: exit code $got after it was stopped, expected 2 and a summary.json"
  cat "$work/serve.txt"
  exit 1
fi
echo "ok      serve listened, was stopped (exit code 2) and wrote its results"
