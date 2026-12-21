#!/usr/bin/env bash
# usage: scripts/build_matrix.sh [--variants "A B C"] [--configs "gcc-release clang-release ..."]
# Builds the harness for every variant x configuration into $WORK/build/<variant>-<config> and records the CMake
# cache, the compile command of one QuickFIX translation unit and the resolved compiler for each build.
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

variants="A B C"
configs="gcc-release clang-release clang-asan-ubsan clang-ubsan-collect clang-tsan"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --variants) variants="$2"; shift 2 ;;
    --configs) configs="$2"; shift 2 ;;
    *) die "unknown argument $1" ;;
  esac
done

config_args() {
  case "$1" in
    gcc-release) echo "gcc g++ Release none GNU" ;;
    clang-release) echo "clang clang++ Release none Clang" ;;
    clang-asan-ubsan) echo "clang clang++ Debug asan-ubsan Clang" ;;
    clang-ubsan-collect) echo "clang clang++ Debug ubsan-collect Clang" ;;
    clang-tsan) echo "clang clang++ RelWithDebInfo tsan Clang" ;;
    gcc-ssl-compile) echo "gcc g++ Release none GNU" ;;
    *) die "unknown config $1" ;;
  esac
}

results="$WORK/results/builds"
mkdir -p "$results"
echo "# build_matrix $(date -u +%Y-%m-%dT%H:%M:%SZ) variants=[$variants] configs=[$configs]" >>"$results/status.txt"
status=0
for variant in $variants; do
  "$PKG_ROOT/scripts/prepare_sources.sh" "$variant"
  for config in $configs; do
    read -r cc cxx build_type sanitizer compiler_id <<<"$(config_args "$config")"
    name="$variant-$config"
    dir="$WORK/build/$name"
    log="$results/$name.log"
    extra=()
    target=(--target qf_preflight)
    if [[ "$config" == "gcc-ssl-compile" ]]; then
      extra=(-DQFP_SSL=ON)
      target=(--target quickfix)
    fi
    note "configure $name"
    rm -rf "$dir"
    if ! cmake -S "$PKG_ROOT/tests" -B "$dir" -G Ninja -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx" \
        -DCMAKE_BUILD_TYPE="$build_type" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DQFP_VARIANT="$variant" \
        -DQFP_SANITIZER="$sanitizer" -DQFP_QUICKFIX_SOURCE_DIR="$WORK/src/$variant/quickfix-src" "${extra[@]}" >"$log" 2>&1; then
      echo "$name CONFIGURE-FAILED" >>"$results/status.txt"
      status=1
      continue
    fi
    actual_id="$(sed -n 's/^cxx_id=//p' "$dir/qfp_build.txt")"
    if [[ "$actual_id" != "$compiler_id" ]]; then
      echo "$name WRONG-COMPILER($actual_id)" >>"$results/status.txt"
      status=1
      continue
    fi
    note "build $name"
    if ! cmake --build "$dir" "${target[@]}" >>"$log" 2>&1; then
      echo "$name BUILD-FAILED" >>"$results/status.txt"
      status=1
      continue
    fi
    cp "$dir/CMakeCache.txt" "$results/$name.CMakeCache.txt"
    cp "$dir/qfp_build.txt" "$results/$name.build.txt"
    python3 - "$dir/compile_commands.json" >"$results/$name.flags.txt" <<'EOF'
import json, sys
for entry in json.load(open(sys.argv[1])):
    name = entry["file"].replace("\\", "/")
    if name.endswith(("src/C++/Acceptor.cpp", "src/C++/Session.cpp", "tests/src/qf_preflight.cpp")):
        print(entry["file"])
        print("  " + entry.get("command", " ".join(entry.get("arguments", []))))
EOF
    echo "$name BUILT" >>"$results/status.txt"
  done
done
note "build status in $results/status.txt"
exit $status
