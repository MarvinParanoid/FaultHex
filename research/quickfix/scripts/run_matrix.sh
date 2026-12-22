#!/usr/bin/env bash
# usage: scripts/run_matrix.sh [--builds "A-gcc-release C-clang-tsan ..."] [--only <glob>] [--repeat N]
# Runs tests/plan.txt against every built harness under $WORK/build. Each step is a separate process under
# timeout(1). Environment: QFP_NETNS=1 runs every step in a private network namespace (unshare -rn, loopback only);
# QFP_NO_ASLR=1 wraps steps in setarch -R (fallback for TSan on kernels with high vm.mmap_rnd_bits);
# QFP_TIMEOUT_SEC overrides the base timeout (600 s; x2 for ASan/UBSan, x4 for TSan).
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

builds=""
only="*"
repeat=1
while [[ $# -gt 0 ]]; do
  case "$1" in
    --builds) builds="$2"; shift 2 ;;
    --only) only="$2"; shift 2 ;;
    --repeat) repeat="$2"; shift 2 ;;
    *) die "unknown argument $1" ;;
  esac
done
if [[ -z "$builds" ]]; then
  builds="$(cd "$WORK/build" && for d in *; do if [[ -x "$d/qf_preflight" ]]; then echo "$d"; fi; done | tr '\n' ' ')"
fi
[[ -n "$builds" ]] || die "no built harness under $WORK/build; run scripts/build_matrix.sh first"

base_timeout="${QFP_TIMEOUT_SEC:-600}"

sanitizer_env() {
  case "$1" in
    *asan-ubsan)
      echo "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0:strict_string_checks=1:detect_stack_use_after_return=1"
      echo "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
      ;;
    *ubsan-collect)
      echo "ASAN_OPTIONS=detect_leaks=1:abort_on_error=0:strict_string_checks=1:detect_stack_use_after_return=1"
      echo "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=0:report_error_type=1"
      ;;
    *tsan)
      echo "TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:history_size=7"
      ;;
  esac
}

timeout_for() {
  case "$1" in
    *tsan) echo $((base_timeout * 4)) ;;
    *asan* | *ubsan*) echo $((base_timeout * 2)) ;;
    *) echo "$base_timeout" ;;
  esac
}

wrap=()
if [[ "${QFP_NETNS:-0}" == 1 ]]; then
  wrap+=(unshare -rn sh -c 'ip link set lo up && exec "$@"' qfp-netns)
fi
if [[ "${QFP_NO_ASLR:-0}" == 1 ]]; then
  wrap+=(setarch "$(uname -m)" -R)
fi

overall=0
for build in $builds; do
  dir="$WORK/build/$build"
  exe="$dir/qf_preflight"
  [[ -x "$exe" ]] || die "$exe missing"
  spec="$(cat "$dir/qfp_spec.txt")"
  for round in $(seq 1 "$repeat"); do
    tag="$build"
    [[ "$repeat" == 1 ]] || tag="$build-r$round"
    logs="$WORK/results/runs/$tag"
    runtime="$WORK/runtime/$tag"
    rm -rf "$logs" "$runtime"
    mkdir -p "$logs" "$runtime"
    summary="$logs/summary.tsv"
    printf 'step\tstatus\texit\tpass\tfail\tna\tsanitizer\tseconds\n' >"$summary"
    mapfile -t env_lines < <(sanitizer_env "$build")
    limit="$(timeout_for "$build")"
    fd_before="$(ls /proc/$$/fd | wc -l)"
    while read -r -a step; do
      [[ ${#step[@]} -gt 0 ]] || continue
      name="$(IFS=_; echo "${step[*]}")"
      # shellcheck disable=SC2053
      [[ "$name" == $only ]] || continue
      log="$logs/$name.log"
      started=$(date +%s)
      set +e
      (cd "$dir" && env "${env_lines[@]}" timeout --kill-after=10 "$limit" "${wrap[@]}" "$exe" "$spec" "$runtime" \
        "${step[@]}") >"$log" 2>&1
      code=$?
      set -e
      seconds=$(($(date +%s) - started))
      pass=$(grep -c '^PASS ' "$log" || true)
      fail=$(grep -c '^FAIL ' "$log" || true)
      na=$(grep -c '^N/A ' "$log" || true)
      sanitizer=""
      grep -q 'ERROR: AddressSanitizer' "$log" && sanitizer+="asan,"
      grep -q 'ERROR: LeakSanitizer' "$log" && sanitizer+="lsan,"
      grep -q 'runtime error:' "$log" && sanitizer+="ubsan,"
      grep -q 'WARNING: ThreadSanitizer' "$log" && sanitizer+="tsan,"
      sanitizer="${sanitizer%,}"
      if [[ $code == 124 || $code == 137 ]]; then
        result=TIMEOUT
      elif [[ $code -gt 128 ]]; then
        result=CRASH
      elif [[ -n "$sanitizer" ]]; then
        result=SANITIZER
      elif [[ $code == 0 && $fail == 0 ]]; then
        result=PASS
      else
        result=FAIL
      fi
      [[ "$result" == PASS ]] || overall=1
      printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$result" "$code" "$pass" "$fail" "$na" "${sanitizer:--}" \
        "$seconds" >>"$summary"
      printf '%-12s %-40s %-9s exit=%-4s pass=%-3s fail=%-2s na=%-2s san=%-10s %ss\n' "$tag" "$name" "$result" "$code" \
        "$pass" "$fail" "$na" "${sanitizer:--}" "$seconds"
    done <"$PKG_ROOT/tests/plan.txt"
    fd_after="$(ls /proc/$$/fd | wc -l)"
    echo "runner fds before=$fd_before after=$fd_after" >"$logs/runner.txt"
    if pgrep -f "$exe" >/dev/null; then
      echo "LEFTOVER PROCESS of $exe" >>"$logs/runner.txt"
      overall=1
    fi
  done
done
note "per-step results in $WORK/results/runs/*/summary.tsv"
exit $overall
