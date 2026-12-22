#!/usr/bin/env bash
# usage: scripts/qf06_mutation.sh [--config gcc-release|clang-release]
# Linux only. Shows that the QF-06 checks (r7.rejection_reports_address_in_use, pi.failure_reports_address_in_use)
# detect a lost bind() error. Builds the harness twice with the same configuration: against variant C as prepared,
# and against a copy of C in which socket_createAcceptor calls plain socket_close() instead of
# socket_close_keep_error() on its two error paths (0003 without the error-preserving part). The patches and the
# prepared tree are not changed; the mutant is a separate copy under $WORK/src/C-qf06-mutant.
# Expected: every QF-06 check PASS against C, FAIL against the mutant. Exit 0 only in that case.
# QFP_NETNS=1 runs the steps in a private network namespace, as run_matrix.sh does.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

config="gcc-release"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --config) config="$2"; shift 2 ;;
    *) die "unknown argument $1" ;;
  esac
done
case "$config" in
  gcc-release) cc=gcc cxx=g++ ;;
  clang-release) cc=clang cxx=clang++ ;;
  *) die "unsupported config $config (gcc-release or clang-release)" ;;
esac
[[ "$(uname -s)" == Linux ]] || die "Linux only: on Windows the error path is different (see docs/linux_verification.md)"

"$PKG_ROOT/scripts/prepare_sources.sh" C
reference="$WORK/src/C/quickfix-src"
mutant="$WORK/src/C-qf06-mutant/quickfix-src"
rm -rf "$WORK/src/C-qf06-mutant"
mkdir -p "$WORK/src/C-qf06-mutant"
cp -a "$reference" "$mutant"

utility="$mutant/src/C++/Utility.cpp"
call='    socket_close_keep_error(socket);'
[[ "$(grep -cxF "$call" "$utility")" == 2 ]] || die "expected exactly 2 calls of socket_close_keep_error in $utility"
sed -i "s/^    socket_close_keep_error(socket);\$/    socket_close(socket);/" "$utility"
[[ "$(grep -cxF "$call" "$utility")" == 0 ]] || die "mutation was not applied"
diff -u "$reference/src/C++/Utility.cpp" "$utility" | sed "s#$WORK#\$WORK#g" >"$WORK/src/C-qf06-mutant/mutation.diff" || true

results="$WORK/results/qf06-mutation"
rm -rf "$results"
mkdir -p "$results"
cp "$WORK/src/C-qf06-mutant/mutation.diff" "$results/"

wrap=()
if [[ "${QFP_NETNS:-0}" == 1 ]]; then
  wrap+=(unshare -rn sh -c 'ip link set lo up && exec "$@"' qfp-netns)
fi

ok=1
for target in reference mutant; do
  src="$reference"
  [[ "$target" == mutant ]] && src="$mutant"
  dir="$WORK/build/qf06-$target-$config"
  rm -rf "$dir"
  note "build qf06-$target-$config"
  cmake -S "$PKG_ROOT/tests" -B "$dir" -G Ninja -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" \
    -DCMAKE_BUILD_TYPE=Release -DQFP_VARIANT=C -DQFP_SANITIZER=none -DQFP_QUICKFIX_SOURCE_DIR="$src" \
    >"$results/$target.build.log" 2>&1 || die "configure failed, see $results/$target.build.log"
  cmake --build "$dir" --target qf_preflight >>"$results/$target.build.log" 2>&1 \
    || die "build failed, see $results/$target.build.log"
  spec="$(cat "$dir/qfp_spec.txt")"
  for kind in socket threaded; do
    for command in r7_second_bind partial_init; do
      log="$results/$target-$kind-$command.log"
      runtime="$WORK/runtime/qf06-$target-$kind-$command"
      rm -rf "$runtime"
      mkdir -p "$runtime"
      set +e
      (cd "$dir" && timeout --kill-after=10 300 "${wrap[@]}" "$dir/qf_preflight" "$spec" "$runtime" "$kind" "$command") \
        >"$log" 2>&1
      set -e
      line="$(grep -E '^(PASS|FAIL) (r7\.rejection|pi\.failure)_reports_address_in_use ' "$log" || true)"
      [[ -n "$line" ]] || { echo "$target $kind $command: QF-06 check missing, see $log"; ok=0; continue; }
      status="${line%% *}"
      expected=PASS
      [[ "$target" == mutant ]] && expected=FAIL
      [[ "$status" == "$expected" ]] || ok=0
      printf '%-9s %-8s %-15s expected=%s got=%s  %s\n' "$target" "$kind" "$command" "$expected" "$status" \
        "$(grep -oE '(errno|wsaerror)\[[0-9]+\]:[^)]*' <<<"${line#* : }" | tail -n1)" | tee -a "$results/summary.txt"
    done
  done
done

if [[ "$ok" == 1 ]]; then
  echo "QF-06 mutation: DETECTED (reference PASS, mutant FAIL)" | tee -a "$results/summary.txt"
  exit 0
fi
echo "QF-06 mutation: NOT DETECTED or reference failed, see $results" | tee -a "$results/summary.txt"
exit 1
