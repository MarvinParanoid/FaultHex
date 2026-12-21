#!/usr/bin/env bash
# usage: scripts/prepare_sources.sh <A|B|C> [--force]
# Extracts the verified pinned archive into $WORK/src/<variant>, applies the variant's patches and checks the
# resulting tree against the checksum recorded in MANIFEST.txt.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

variant="${1:?variant A|B|C}"
patches_for_variant "$variant" >/dev/null
dest="$WORK/src/$variant/quickfix-src"

if [[ -d "$dest" && "${2:-}" != "--force" ]]; then
  [[ "$(cat "$dest/.qfp-variant" 2>/dev/null)" == "$variant" ]] || die "$dest exists but is not a prepared tree"
  [[ "$(cat "$dest/.qfp-tree-sha256")" == "$(manifest "tree.$variant.sha256")" ]] || die "$dest was modified; use --force"
  note "variant $variant already prepared at $dest"
  exit 0
fi

"$PKG_ROOT/scripts/verify_pin.sh"
archive="$WORK/downloads/quickfix-$(manifest quickfix.commit).tar.gz"

rm -rf "$dest" "$dest.tmp"
mkdir -p "$dest.tmp" "$(dirname "$dest")"
tar --force-local -xzf "$archive" -C "$dest.tmp"
top="$(find "$dest.tmp" -mindepth 1 -maxdepth 1 -type d)"
[[ "$(echo "$top" | wc -l)" == 1 ]] || die "unexpected archive layout"
mv "$top" "$dest"
rmdir "$dest.tmp"

"$PKG_ROOT/scripts/apply_patches.sh" "$variant" "$dest"

actual="$(tree_sha256 "$dest")"
expected="$(manifest "tree.$variant.sha256")"
[[ "$actual" == "$expected" ]] || die "variant $variant tree checksum $actual differs from MANIFEST.txt $expected"
echo "$variant" >"$dest/.qfp-variant"
echo "$actual" >"$dest/.qfp-tree-sha256"
note "variant $variant ready at $dest (tree sha256 $actual)"
