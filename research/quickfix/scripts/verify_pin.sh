#!/usr/bin/env bash
# usage: scripts/verify_pin.sh [--git]
# Puts the pinned QuickFIX archive at $WORK/downloads/quickfix-<commit>.tar.gz (download, or copy from
# $QFP_QUICKFIX_ARCHIVE) and fails unless its SHA-256 equals the pin. With --git it also clones the upstream
# repository at the pinned commit and checks that the archive content is byte-identical to that checkout.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

commit="$(manifest quickfix.commit)"
expected="$(manifest quickfix.sha256)"
url="$(manifest quickfix.url)"
archive="$WORK/downloads/quickfix-$commit.tar.gz"
mkdir -p "$WORK/downloads"

if [[ ! -f "$archive" ]]; then
  if [[ -n "${QFP_QUICKFIX_ARCHIVE:-}" ]]; then
    cp "$QFP_QUICKFIX_ARCHIVE" "$archive.part"
  else
    note "downloading $url"
    curl --fail --location --silent --show-error --output "$archive.part" "$url"
  fi
  mv "$archive.part" "$archive"
fi

actual="$(sha256_of "$archive")"
if [[ "$actual" != "$expected" ]]; then
  die "pinned archive SHA-256 mismatch: expected $expected, got $actual ($archive)"
fi
note "pin OK: quickfix $commit sha256 $actual"

if [[ "${1:-}" == "--git" ]]; then
  check="$WORK/pin-git-check"
  rm -rf "$check"
  mkdir -p "$check/archive"
  git -c core.autocrlf=false init -q "$check/repo"
  git -C "$check/repo" -c core.autocrlf=false fetch -q --depth 1 "$(manifest quickfix.git)" "$commit"
  git -C "$check/repo" -c core.autocrlf=false checkout -q FETCH_HEAD
  [[ "$(git -C "$check/repo" rev-parse HEAD)" == "$commit" ]] || die "fetched commit differs from the pin"
  tar --force-local -xzf "$archive" -C "$check/archive"
  extracted="$(find "$check/archive" -mindepth 1 -maxdepth 1 -type d)"
  rm -rf "$check/repo/.git"
  if ! diff -r --no-dereference "$extracted" "$check/repo" >"$check/diff.txt"; then
    die "archive differs from the git checkout of $commit, see $check/diff.txt"
  fi
  note "archive content is identical to git checkout of $commit"
fi
