#!/usr/bin/env bash
# usage: scripts/apply_patches.sh <A|B|C> <quickfix source dir>
# The tree becomes its own git repository (so git apply cannot resolve paths against an enclosing repository and
# ignore them), and every patch of the variant is applied in the order of patches/series with a commit per patch.
# A checksum mismatch, a patch that does not apply exactly, or a patch that changes nothing stops the run.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

variant="${1:?variant}"
tree="${2:?source dir}"
[[ -d "$tree/src/C++" ]] || die "$tree does not look like a QuickFIX source tree"
[[ ! -e "$tree/.git" ]] || die "$tree already has .git; prepare a fresh tree"

[[ "$(sha256_of "$PKG_ROOT/patches/series")" == "$(manifest patches.series.sha256)" ]] || die "patches/series differs from MANIFEST.txt"
(cd "$PKG_ROOT/patches" && sha256sum --check --strict --quiet SHA256SUMS) || die "patch checksum mismatch"
listed="$(sort "$PKG_ROOT/patches/series")"
present="$(cd "$PKG_ROOT/patches" && ls -1 -- *.patch | sort)"
[[ "$listed" == "$present" ]] || die "patches/ and patches/series disagree"

g() {
  git -C "$tree" -c core.autocrlf=false -c core.safecrlf=false -c user.name=qfp -c user.email=qfp@localhost \
    -c commit.gpgsign=false "$@"
}

g init -q
g config core.autocrlf false
g add -A -f
g commit -q -m "pinned $(manifest quickfix.commit)"

while IFS= read -r patch; do
  [[ -n "$patch" ]] || continue
  file="$PKG_ROOT/patches/$patch"
  g apply --check --index -p1 "$file" || die "patch $patch does not apply to $tree"
  g apply --index -p1 "$file" || die "patch $patch failed to apply"
  if g diff --cached --quiet; then
    die "patch $patch changed nothing"
  fi
  g commit -q -m "$patch"
  note "applied $patch ($(g diff --shortstat HEAD~1 HEAD))"
done < <(patches_for_variant "$variant")
