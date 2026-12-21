#!/usr/bin/env bash
# usage: scripts/scan_package.sh
# Fails if the package holds an absolute Windows path, a home directory path, a non-loopback IPv4 address, an
# e-mail address other than the placeholder patch author, or something shaped like a key or token.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

cd "$PKG_ROOT"
files="$(find . -path ./work -prune -o -type f -print | sort)"
status=0

scan() {
  local label="$1" pattern="$2" hits
  hits="$(echo "$files" | xargs grep -nIE "$pattern" -- 2>/dev/null | grep -v '^./scripts/scan_package.sh:' || true)"
  if [[ -n "$hits" ]]; then
    echo "== $label"
    echo "$hits"
    status=1
  fi
}

scan "absolute Windows path" '[A-Za-z]:[\\/][A-Za-z]'
scan "home directory" '(/home/[a-z]|/Users/[A-Za-z]|/root/)'
scan "e-mail address" '[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'
scan "private key" 'BEGIN [A-Z ]*PRIVATE KEY'
scan "token-like secret" '(gh[pousr]_[A-Za-z0-9]{20,}|glpat-[A-Za-z0-9_-]{16,}|AKIA[0-9A-Z]{16}|xox[baprs]-)'
scan "password assignment" '(password|passwd|secret|token)[[:space:]]*[:=][[:space:]]*[^[:space:]$<{]'
ips="$(echo "$files" | xargs grep -nIoE '\b([0-9]{1,3}\.){3}[0-9]{1,3}\b' -- 2>/dev/null \
  | grep -vE ':(127\.[0-9.]+|0\.0\.0\.0|255\.[0-9.]+|256\.0\.0\.1|0177\.0\.0\.1)$' || true)"
if [[ -n "$ips" ]]; then
  echo "== IPv4 address outside loopback"
  echo "$ips"
  status=1
fi

if [[ $status == 0 ]]; then
  note "scan clean: $(echo "$files" | wc -l) files"
fi
exit $status
