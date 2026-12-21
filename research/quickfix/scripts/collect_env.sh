#!/usr/bin/env bash
# usage: scripts/collect_env.sh  -> $WORK/results/env.txt
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

out="$WORK/results/env.txt"
mkdir -p "$(dirname "$out")"

section() {
  echo
  echo "== $1"
  shift
  "$@" 2>&1 || echo "(command failed: $*)"
}

{
  echo "collected $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  section "uname" uname -srvmo
  section "os-release" cat /etc/os-release
  section "nproc" nproc
  section "gcc" gcc --version
  section "g++" g++ --version
  section "clang" clang --version
  section "clang++" clang++ --version
  section "clang resource dir" clang++ -print-resource-dir
  section "cmake" cmake --version
  section "ninja" ninja --version
  section "git" git --version
  section "glibc" ldd --version
  section "libstdc++" sh -c 'g++ -print-file-name=libstdc++.so.6 | xargs readlink -f'
  section "openssl" openssl version
  section "python" python3 --version
  section "timeout" timeout --version
  section "unshare" unshare --version
  section "vm.mmap_rnd_bits" cat /proc/sys/vm/mmap_rnd_bits
  section "kernel.randomize_va_space" cat /proc/sys/kernel/randomize_va_space
  section "kernel.yama.ptrace_scope" cat /proc/sys/kernel/yama/ptrace_scope
  section "ip_local_port_range" cat /proc/sys/net/ipv4/ip_local_port_range
  section "ulimit -n" sh -c 'ulimit -n'
  if command -v pacman >/dev/null; then
    section "pacman" pacman -Q gcc gcc-libs clang llvm-libs compiler-rt cmake ninja glibc openssl git python util-linux \
      iproute2
  fi
  if command -v dpkg-query >/dev/null; then
    section "dpkg" dpkg-query -W 'gcc-*' 'clang-*' 'libclang-rt-*' cmake ninja-build libc6 libstdc++6
  fi
  section "package MANIFEST.txt" cat "$PKG_ROOT/MANIFEST.txt"
  section "patches SHA256SUMS" cat "$PKG_ROOT/patches/SHA256SUMS"
} >"$out"
note "environment written to $out"
