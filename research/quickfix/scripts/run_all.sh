#!/usr/bin/env bash
# usage: scripts/run_all.sh [--skip-faulthex] [--with-ssl]
# Full sequence: environment, pin check against git, variants A/B/C, build matrix, run matrix, sanitizer
# classification, FaultHex compatibility, results archive. Steps keep going after a failing step so that every
# result is collected; the final exit code is non-zero if any step failed.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

faulthex=1
ssl=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-faulthex) faulthex=0; shift ;;
    --with-ssl) ssl=1; shift ;;
    *) die "unknown argument $1" ;;
  esac
done

if [[ -d "$WORK/results" ]]; then
  mv "$WORK/results" "$WORK/results.$(date -u +%Y%m%dT%H%M%SZ)"
fi
mkdir -p "$WORK/results"
steps="$WORK/results/steps.txt"
failed=0

step() {
  local label="$1"
  shift
  note "step: $label"
  set +e
  "$@" 2>&1 | tee "$WORK/results/step-$label.log"
  local rc=${PIPESTATUS[0]}
  set -e
  echo "$label exit=$rc" >>"$steps"
  [[ $rc == 0 ]] || failed=1
}

step env "$PKG_ROOT/scripts/collect_env.sh"
step scan "$PKG_ROOT/scripts/scan_package.sh"
step pin "$PKG_ROOT/scripts/verify_pin.sh" --git
for variant in A B C; do
  step "prepare-$variant" "$PKG_ROOT/scripts/prepare_sources.sh" "$variant" --force
done
step build "$PKG_ROOT/scripts/build_matrix.sh"
if [[ $ssl == 1 ]]; then
  step build-ssl "$PKG_ROOT/scripts/build_matrix.sh" --variants C --configs gcc-ssl-compile
fi
step run "$PKG_ROOT/scripts/run_matrix.sh"
step classify-harness sh -c "python3 '$PKG_ROOT/scripts/classify.py' '$WORK/results/runs' >'$WORK/results/sanitizers-harness.md'"
if [[ $faulthex == 1 ]]; then
  step faulthex "$PKG_ROOT/scripts/faulthex_compat.sh"
  step faulthex-main "$PKG_ROOT/scripts/faulthex_compat.sh" --ref origin/main --variants C
  step classify-faulthex sh -c \
    "python3 '$PKG_ROOT/scripts/classify.py' '$WORK/results/faulthex' >'$WORK/results/sanitizers-faulthex.md'"
fi

(cd "$WORK" && tar -czf "qfp-results-$(date -u +%Y%m%dT%H%M%SZ).tar.gz" results)
note "steps: $(tr '\n' ' ' <"$steps")"
note "results archive in $WORK; fill report/REPORT_TEMPLATE.md from it"
exit $failed
