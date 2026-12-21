#!/usr/bin/env bash
# usage: scripts/faulthex_compat.sh [--variants "A C"] [--presets "gcc clang clang-asan-ubsan"] [--no-extra]
#                                   [--ref <tag|branch|commit>]
# Default ref: the release commit from MANIFEST.txt (faulthex.tag, verified against faulthex.commit). With --ref the
# named ref is resolved in the clone (for example --ref origin/main) and recorded in status.txt.
# Clones FaultHex into $WORK/faulthex/repo (or reuses $QFP_FAULTHEX_REPO read-only), creates one detached worktree
# per variant at the pinned release commit, and builds and tests it against the prepared QuickFIX tree through
# FETCHCONTENT_SOURCE_DIR_QUICKFIX. Nothing is committed, pushed or written outside $WORK.
# Extra runs per variant (skipped with --no-extra):
#   clang-asan-ubsan-noignore  the clang-asan-ubsan sanitizers without the vptr ignorelist, to see whether
#                              QuickFIX still needs it. Built with recovery allowed: ctest runs with
#                              halt_on_error=1 (the first report fails the test, as the gate does), the whole
#                              binaries run with halt_on_error=0 so every distinct report is collected;
#   clang-tsan                 the integration binary under ThreadSanitizer, reports kept for classification.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

variants="A C"
presets="gcc clang clang-asan-ubsan"
extra=1
ref=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --variants) variants="$2"; shift 2 ;;
    --presets) presets="$2"; shift 2 ;;
    --no-extra) extra=0; shift ;;
    --ref) ref="$2"; shift 2 ;;
    *) die "unknown argument $1" ;;
  esac
done

commit="$(manifest faulthex.commit)"
tag="$(manifest faulthex.tag)"
base="$WORK/faulthex"
repo="${QFP_FAULTHEX_REPO:-$base/repo}"
mkdir -p "$base"

if [[ ! -d "$repo/.git" && ! -f "$repo/HEAD" ]]; then
  git clone -q --no-checkout "$(manifest faulthex.git)" "$repo"
fi
git -C "$repo" fetch -q --tags origin
if [[ -n "$ref" ]]; then
  commit="$(git -C "$repo" rev-parse --verify "$ref^{commit}")" || die "cannot resolve $ref"
  tag="$ref"
else
  resolved="$(git -C "$repo" rev-parse "refs/tags/$tag^{commit}" 2>/dev/null || true)"
  [[ "$resolved" == "$commit" ]] || die "tag $tag resolves to '$resolved', expected $commit"
fi
results="$WORK/results/faulthex/${commit:0:12}"
mkdir -p "$results"

asan_env=(
  "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0:strict_string_checks=1:detect_stack_use_after_return=1"
  "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
)

run_binaries() {
  local dir="$1" out="$2"
  shift 2
  local kind rc
  for kind in unit integration; do
    set +e
    env "$@" timeout --kill-after=10 3600 "$dir/tests/$kind/faulthex_${kind}_tests" >"$out.$kind.log" 2>&1
    rc=$?
    set -e
    echo "$kind-binary exit=$rc" >>"$out.status"
  done
}

record() {
  echo "$1" | tee -a "$results/status.txt"
}

echo "# faulthex_compat $(date -u +%Y-%m-%dT%H:%M:%SZ) ref=$tag commit=$commit variants=[$variants]" >>"$results/status.txt"
for variant in $variants; do
  "$PKG_ROOT/scripts/prepare_sources.sh" "$variant"
  source_dir="$WORK/src/$variant/quickfix-src"
  wt="$base/wt-$variant-${commit:0:12}"
  if [[ ! -d "$wt" ]]; then
    git -C "$repo" worktree add -q --detach "$wt" "$commit"
  fi
  [[ "$(git -C "$wt" rev-parse HEAD)" == "$commit" ]] || die "$wt is not at $commit"
  git -C "$wt" diff --quiet || die "$wt has local changes"
  git -C "$wt" diff --quiet --cached || die "$wt has staged changes"

  for preset in $presets; do
    name="$variant-$preset"
    out="$results/$name"
    rm -f "$out".*
    if ! (cd "$wt" && cmake --preset "$preset" -DFETCHCONTENT_SOURCE_DIR_QUICKFIX="$source_dir") \
        >"$out.configure.log" 2>&1; then
      record "$name CONFIGURE-FAILED"
      continue
    fi
    cp "$wt/build/$preset/CMakeCache.txt" "$out.CMakeCache.txt"
    if ! (cd "$wt" && cmake --build --preset "$preset") >"$out.build.log" 2>&1; then
      record "$name BUILD-FAILED"
      continue
    fi
    set +e
    (cd "$wt" && ctest --preset "$preset" --output-junit "$out.junit.xml" --timeout 1800) >"$out.ctest.log" 2>&1
    rc=$?
    set -e
    echo "ctest exit=$rc" >"$out.status"
    if [[ "$preset" == clang-asan-ubsan ]]; then
      run_binaries "$wt/build/$preset" "$out" "${asan_env[@]}" \
        "LSAN_OPTIONS=suppressions=$wt/tests/data/lsan.supp:print_suppressions=0"
    else
      run_binaries "$wt/build/$preset" "$out"
    fi
    record "$name $(tr '\n' ' ' <"$out.status")"
  done

  [[ "$extra" == 1 ]] || continue

  name="$variant-clang-asan-ubsan-noignore"
  out="$results/$name"
  dir="$wt/build/clang-asan-ubsan-noignore"
  rm -f "$out".*
  flags="-fsanitize=address,undefined,vptr -fno-omit-frame-pointer"
  if (cd "$wt" && cmake --preset clang-asan-ubsan -B "$dir" -DFETCHCONTENT_SOURCE_DIR_QUICKFIX="$source_dir" \
        -DCMAKE_CXX_FLAGS="$flags") >"$out.configure.log" 2>&1 \
      && grep -q "^CMAKE_CXX_FLAGS:STRING=$flags\$" "$dir/CMakeCache.txt" \
      && cmake --build "$dir" >"$out.build.log" 2>&1; then
    cp "$dir/CMakeCache.txt" "$out.CMakeCache.txt"
    set +e
    (cd "$dir" && env "${asan_env[@]}" "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1" \
      ctest --output-junit "$out.junit.xml" --timeout 1800) >"$out.ctest.log" 2>&1
    echo "ctest exit=$?" >"$out.status"
    set -e
    run_binaries "$dir" "$out" "${asan_env[@]}" "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=0:report_error_type=1"
    record "$name $(tr '\n' ' ' <"$out.status")"
  else
    record "$name CONFIGURE-OR-BUILD-FAILED (or CMAKE_CXX_FLAGS override not applied)"
  fi

  name="$variant-clang-tsan"
  out="$results/$name"
  dir="$wt/build/clang-tsan"
  rm -f "$out".*
  if (cd "$wt" && cmake --preset clang -B "$dir" -DFETCHCONTENT_SOURCE_DIR_QUICKFIX="$source_dir" \
        -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" -DCMAKE_C_FLAGS="-fsanitize=thread" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" -DFAULTHEX_TIMEOUT_SCALE=4) >"$out.configure.log" 2>&1 \
      && cmake --build "$dir" >"$out.build.log" 2>&1; then
    cp "$dir/CMakeCache.txt" "$out.CMakeCache.txt"
    : >"$out.status"
    run_binaries "$dir" "$out" "TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:history_size=7"
    races="$(grep -c '^WARNING: ThreadSanitizer' "$out.integration.log" || true)"
    echo "integration TSan reports=$races" >>"$out.status"
    record "$name $(tr '\n' ' ' <"$out.status")"
  else
    record "$name CONFIGURE-OR-BUILD-FAILED"
  fi
done

python3 "$PKG_ROOT/scripts/junit_summary.py" "$results" >"$results/tests.md" || true
note "FaultHex results in $results (status.txt, tests.md, *.log)"
