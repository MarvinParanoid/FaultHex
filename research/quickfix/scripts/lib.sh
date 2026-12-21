#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

PKG_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${QFP_WORK:-$PKG_ROOT/work}"

die() {
  echo "ERROR: $*" >&2
  exit 1
}

note() {
  echo "[qfp] $*"
}

manifest() {
  local key="$1" value
  value="$(grep -E "^${key//./\\.}=" "$PKG_ROOT/MANIFEST.txt" | head -n1 | cut -d= -f2-)" || true
  [[ -n "$value" ]] || die "MANIFEST.txt has no key $key"
  printf '%s' "$value"
}

sha256_of() {
  sha256sum "$1" | cut -d' ' -f1
}

# src/python3 holds only symlinks in upstream git. tar keeps them as symlinks on Linux and as copies on Windows,
# so the subtree is left out to give the same checksum on both; nothing there is patched or built.
tree_sha256() {
  (cd "$1" && find . \( -path ./.git -o -path ./src/python3 \) -prune -o -type f ! -name '.qfp-*' -print0 | sort -z \
    | xargs -0 sha256sum | sed 's/ \*/  /' | sha256sum | cut -d' ' -f1)
}

patches_for_variant() {
  case "$1" in
    A) ;;
    B) head -n1 "$PKG_ROOT/patches/series" ;;
    C) cat "$PKG_ROOT/patches/series" ;;
    *) die "unknown variant '$1' (expected A, B or C)" ;;
  esac
}
