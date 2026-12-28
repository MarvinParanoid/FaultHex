#!/bin/bash
# Builds, tests and packages the Linux kit in AlmaLinux 8.
#
# The oldest glibc a program can run on is decided by the system it is built
# on. AlmaLinux 8 has glibc 2.28, and its gcc-toolset-14 links the parts of
# libstdc++ that the system's own library lacks into the program.
#
# From a checkout, with Docker:
#
#   docker run --rm -v "$PWD:/faulthex-checkout" -w /faulthex-checkout \
#     "$(cat tools/release/linux-image.txt)" tools/release/build-linux-kit.sh
#
# Packaging refuses a kit that names the checkout's directory, so mount it under
# a name that no file of the kit has by chance; /src is not one.
#
# The archive and its checksum go to dist/, the logs to dist/logs/. Any
# container tool that can run the image will do. In the container the script
# runs as root and installs packages; do not run it on your own system.
#
# Environment:
#   RELEASE_REVISION  make an archive for publication, of this full commit id
#   JOBS              parallel compile jobs (default: all processors)
#   PRESET_ARGS       further arguments of the CMake configure step
set -euo pipefail

cmake_version=3.31.6
cmake_sha256=5a1133ff103c71eb5120e2cc3de922733e7d8a26a98ae716397e8676adb367bf

if ! grep -q '^PLATFORM_ID="platform:el8"' /etc/os-release; then
  echo "build-linux-kit.sh: run this in the AlmaLinux 8 container, see the first lines of the script" >&2
  exit 64
fi

if [ ! -e /opt/rh/gcc-toolset-14/enable ] || ! command -v ninja >/dev/null || ! command -v git >/dev/null; then
  dnf -y -q install --enablerepo=powertools gcc-toolset-14-gcc-c++ gcc-toolset-14-binutils git-core ninja-build \
    tar gzip findutils diffutils procps-ng
fi
# AlmaLinux 8 has CMake 3.26; packaging needs 3.28.
if [ ! -x "/opt/cmake-$cmake_version-linux-x86_64/bin/cmake" ]; then
  archive="cmake-$cmake_version-linux-x86_64.tar.gz"
  curl -fsSL --retry 3 -o "/tmp/$archive" \
    "https://github.com/Kitware/CMake/releases/download/v$cmake_version/$archive"
  echo "$cmake_sha256  /tmp/$archive" | sha256sum --check --strict
  tar -xzf "/tmp/$archive" -C /opt
fi
export PATH="/opt/cmake-$cmake_version-linux-x86_64/bin:$PATH"
set +u
source /opt/rh/gcc-toolset-14/enable
set -u

# The checkout belongs to the user outside the container. Git refuses it
# without this, and the setting lives only in this process.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0="$PWD"

build=build/gcc-release
logs="$PWD/dist/logs"
mkdir -p "$logs"
{
  grep -E '^(NAME|VERSION)=' /etc/os-release
  rpm -q glibc libstdc++ gcc-toolset-14-gcc-c++ gcc-toolset-14-libstdc++-devel \
    gcc-toolset-14-binutils ninja-build git-core tar gzip
  g++ --version | head -n 1
  cmake --version | head -n 1
  echo "ninja $(ninja --version)"
} | tee "$logs/environment.txt"

# shellcheck disable=SC2086 # PRESET_ARGS is a list
cmake --preset gcc-release -DFAULTHEX_WERROR=ON ${PRESET_ARGS:-} 2>&1 | tee "$logs/configure.log"
cmake --build --preset gcc-release ${JOBS:+-j "$JOBS"} 2>&1 | tee "$logs/build.log"

# Every case in its own process, then each suite as one process.
ctest --preset gcc-release --output-on-failure 2>&1 | tee "$logs/ctest.log"
"./$build/tests/unit/faulthex_unit_tests" 2>&1 | tee "$logs/unit.log"
"./$build/tests/integration/faulthex_integration_tests" 2>&1 | tee "$logs/integration.log"

release=()
if [ -n "${RELEASE_REVISION:-}" ]; then
  release=(-D RELEASE=ON -D "SOURCE_REVISION=$RELEASE_REVISION")
fi
cmake -D "BUILD_DIR=$build" -D OUTPUT_DIR=dist "${release[@]}" -P cmake/FaultHexPackage.cmake \
  2>&1 | tee "$logs/package.log"

# What the program asks of the system it runs on.
program="$build/src/faulthex"
{
  readelf -d "$program" | grep -E 'NEEDED|RPATH|RUNPATH'
  objdump -T "$program" | grep -oE '(GLIBC|GLIBCXX|CXXABI|GCC)_[0-9.]+' | sort -Vu
} | tee "$logs/requirements.txt"
newest_glibc=$(grep '^GLIBC_' "$logs/requirements.txt" | tail -n 1)
if [ "$(printf '%s\nGLIBC_2.28\n' "$newest_glibc" | sort -V | tail -n 1)" != GLIBC_2.28 ]; then
  echo "build-linux-kit.sh: the program needs $newest_glibc; the documented requirement is GLIBC_2.28" >&2
  exit 1
fi
if grep -qE 'RPATH|RUNPATH' "$logs/requirements.txt"; then
  echo "build-linux-kit.sh: the program has a library search path of its own" >&2
  exit 1
fi
