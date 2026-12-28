cmake_minimum_required(VERSION 3.25)

# The product version, and the only place it is written. MAJOR.MINOR.PATCH,
# then an optional prerelease identifier after '-' (empty for a final
# release). project() takes the numeric part; `faulthex --version`, the run
# manifests, the archive name and BUILD-INFO.txt all show the full string.
set(FAULTHEX_VERSION "0.2.0-alpha.1")
if(NOT FAULTHEX_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-([0-9A-Za-z.]+))?$")
  message(FATAL_ERROR "FAULTHEX_VERSION '${FAULTHEX_VERSION}' is not MAJOR.MINOR.PATCH[-PRERELEASE]")
endif()
set(FAULTHEX_VERSION_NUMBER "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
set(FAULTHEX_VERSION_PRERELEASE "${CMAKE_MATCH_5}")

project(faulthex
  VERSION ${FAULTHEX_VERSION_NUMBER}
  DESCRIPTION "A local laboratory for reproducible testing of FIX 4.4 integrations"
  LANGUAGES CXX
)

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$")
  message(FATAL_ERROR "FaultHex targets Linux and Windows x86_64; got ${CMAKE_SYSTEM_NAME}")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND NOT MSVC)
  message(FATAL_ERROR "On Windows FaultHex is built with MSVC (cl.exe); got ${CMAKE_CXX_COMPILER_ID}")
endif()

option(FAULTHEX_BUILD_TESTING "Build FaultHex tests" ON)
option(FAULTHEX_WERROR        "Treat warnings in FaultHex's own code as errors" ON)

# Multiplier applied to every experiment deadline and CTest timeout. Sanitizer
# builds run several times slower than release builds while QuickFIX's reconnect
# interval and poll granularity stay fixed; fixed budgets there produce flaky
# reds, and flaky reds create pressure to weaken the oracle. Declared here so
# the clang-asan-ubsan preset that sets it is not an unused-variable warning.
# Nothing consumes it yet -- the first timed experiment arrives in M0.4.
set(FAULTHEX_TIMEOUT_SCALE "1" CACHE STRING "Multiplier for experiment deadlines and test timeouts")
if(NOT FAULTHEX_TIMEOUT_SCALE MATCHES "^[1-9][0-9]*$")
  message(FATAL_ERROR "FAULTHEX_TIMEOUT_SCALE must be a positive integer, got '${FAULTHEX_TIMEOUT_SCALE}'")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# A floor, stated so that too old a toolchain fails here with a sentence
# someone can act on, rather than four hundred lines of template diagnostics
# from the first missing header.
#
# For GCC the binding constraint is <print>, which libstdc++ gained in 14 and
# the CLI uses throughout.
#
# For Clang the constraint is not Clang's own library but the interaction with
# libstdc++, which is the standard library Clang uses on Linux unless told
# otherwise. libstdc++ guards <expected> with
#
#     (__cplusplus >= 202100L) && (__cpp_concepts >= 202002L)
#
# and Clang reported __cpp_concepts as 201907L until 19, so under Clang 18 the
# header is present, is included, and declares nothing. The symptom is
# "no template named 'expected' in namespace 'std'" from our own headers. See
# llvm-project PR #87998, whose commit message names this very guard.
set(FAULTHEX_MIN_GCC 14)
set(FAULTHEX_MIN_CLANG 19)
set(FAULTHEX_MIN_MSVC 19.44)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${FAULTHEX_MIN_GCC})
  message(FATAL_ERROR
    "FaultHex needs GCC ${FAULTHEX_MIN_GCC} or newer for its C++23 library usage; found "
    "${CMAKE_CXX_COMPILER_VERSION}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang"
       AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${FAULTHEX_MIN_CLANG})
  message(FATAL_ERROR
    "FaultHex needs Clang ${FAULTHEX_MIN_CLANG} or newer for its C++23 library usage; found "
    "${CMAKE_CXX_COMPILER_VERSION}. Clang 18 and older report __cpp_concepts as "
    "201907L, which switches libstdc++'s <expected> off entirely.")
elseif(MSVC AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${FAULTHEX_MIN_MSVC})
  message(FATAL_ERROR
    "FaultHex needs MSVC ${FAULTHEX_MIN_MSVC} (Visual Studio 2022 17.14) or newer; found "
    "${CMAKE_CXX_COMPILER_VERSION}")
endif()

# One C runtime for every target, QuickFIX included. QuickFIX's own
# cmake_minimum_required predates policy CMP0091, so without the default
# below it would ignore CMAKE_MSVC_RUNTIME_LIBRARY. The static runtime keeps
# faulthex.exe free of the Visual C++ Redistributable.
if(MSVC)
  set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# A version number is a proxy. What the build actually needs is that these
# declarations exist, and a version test cannot see a compiler paired with a
# standard library older than itself -- which is exactly how Clang 18 failed:
# the version was within its stated floor and <expected> was still empty.
# Compiling the thing is the only honest test, so configuration does that.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_QUIET ON)
check_cxx_source_compiles("
#include <expected>
#include <format>
#include <print>
#include <string>
#include <optional>
#include <span>
std::expected<int, std::string> ok() { return 1; }
std::expected<int, std::string> bad() { return std::unexpected(std::string{\"no\"}); }
int main() {
  std::print(\"{}\", std::format(\"{}\", ok().value_or(0)));
  return bad().has_value() ? 1 : 0;
}
" FAULTHEX_CXX23_LIBRARY_USABLE)
unset(CMAKE_REQUIRED_QUIET)

if(NOT FAULTHEX_CXX23_LIBRARY_USABLE)
  message(FATAL_ERROR
    "This toolchain cannot compile the C++23 library features FaultHex requires "
    "(std::expected, std::format, std::print).\n"
    "  compiler:  ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\n"
    "  path:      ${CMAKE_CXX_COMPILER}\n"
    "  standard:  C++${CMAKE_CXX_STANDARD}\n"
    "The usual cause is a standard library older than the compiler. Clang on "
    "Linux compiles against libstdc++, so Clang ${FAULTHEX_MIN_CLANG}+ paired "
    "with a libstdc++ from GCC ${FAULTHEX_MIN_GCC}+ is the combination this "
    "project is tested on; installing a newer clang alone is not enough if the "
    "GCC it finds is older. See CMakeFiles/CMakeConfigureLog.yaml for what the "
    "test program actually reported.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FaultHexStrictFlags)
include(FaultHexDependencies)

# What `faulthex --version`, BUILD-INFO.txt and the archive name call the target.
string(TOLOWER "${CMAKE_SYSTEM_NAME}" FAULTHEX_TARGET_OS)
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" FAULTHEX_TARGET_ARCH)
if(FAULTHEX_TARGET_ARCH MATCHES "^(x86_64|amd64|x64)$")
  set(FAULTHEX_TARGET_ARCH x86_64)
endif()

# The executable carries the revision it was built from. Every build reads it
# from git (cmake/FaultHexSourceRevision.cmake). Sources without .git have to
# be told, or the revision is `unknown`.
set(FAULTHEX_SOURCE_REVISION "" CACHE STRING "Full commit id of sources without .git")
include(FaultHexSourceRevision)
faulthex_note_local_changes("${PROJECT_SOURCE_DIR}" "${PROJECT_BINARY_DIR}")

add_subdirectory(src)

# QuickFIX and Catch2 come in through add_subdirectory() and bring install
# rules of their own (headers, static libraries). The FaultHex package is the
# faulthex component alone: cmake --install <build> --component faulthex.
include(GNUInstallDirs)
install(TARGETS faulthex RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT faulthex)
install(FILES "${FAULTHEX_FIX44_XML}" DESTINATION "${CMAKE_INSTALL_DATADIR}/faulthex" COMPONENT faulthex)
# The README of an installed tree or a kit is not the repository's: that one
# links to pages which are only in the repository. One template serves both
# places it is installed to, beside the documentation and at the top of a kit.
set(FAULTHEX_KIT_DOC "")
configure_file(cmake/kit/README.md.in "${PROJECT_BINARY_DIR}/kit/README.md" @ONLY NEWLINE_STYLE LF)
set(FAULTHEX_KIT_DOC "share/doc/faulthex/")
configure_file(cmake/kit/README.md.in "${PROJECT_BINARY_DIR}/kit/top/README.md" @ONLY NEWLINE_STYLE LF)
unset(FAULTHEX_KIT_DOC)
install(FILES LICENSE NOTICE THIRD_PARTY_NOTICES.md "${PROJECT_BINARY_DIR}/kit/README.md" DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT faulthex)
include(FaultHexLicenses)
install(DIRECTORY cmake/patches/quickfix/
  DESTINATION "${CMAKE_INSTALL_DOCDIR}/quickfix-patches" COMPONENT faulthex)
# What a developer with only the installed kit needs to start `faulthex serve`.
install(FILES docs/quickstart.md docs/serve.md docs/order-model.md DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT faulthex)
install(FILES examples/serve/new-then-fill.json examples/serve/session-only.json
  DESTINATION "${CMAKE_INSTALL_DOCDIR}/examples/serve" COMPONENT faulthex)
# The scenario profile (M1.1): its reference and examples, from one list.
include(FaultHexScenarioExamples)
install(FILES "docs/${FAULTHEX_SCENARIO_DOC}" DESTINATION "${CMAKE_INSTALL_DOCDIR}" COMPONENT faulthex)
list(TRANSFORM FAULTHEX_SCENARIO_EXAMPLES PREPEND "examples/scenarios/" OUTPUT_VARIABLE _faulthex_scenario_files)
install(FILES "examples/scenarios/${FAULTHEX_SCENARIO_CONFIG_EXAMPLE}" ${_faulthex_scenario_files}
  DESTINATION "${CMAKE_INSTALL_DOCDIR}/examples/scenarios" COMPONENT faulthex)

# BUILD-INFO.txt of a distribution kit (cmake/FaultHexPackage.cmake): what
# this configuration knows. The packaging step fills in the source revision,
# the archive timestamp and the executable's SHA-256. No path, host or user
# name goes into it.
include(FaultHexToolchainInfo)
file(SHA256 "${FAULTHEX_FIX44_XML}" FAULTHEX_FIX44_SHA256)
set(FAULTHEX_PACKAGE_SOURCE_REVISION "@FAULTHEX_PACKAGE_SOURCE_REVISION@")
set(FAULTHEX_PACKAGE_SOURCE_DATE_EPOCH "@FAULTHEX_PACKAGE_SOURCE_DATE_EPOCH@")
set(FAULTHEX_PACKAGE_EXECUTABLE "@FAULTHEX_PACKAGE_EXECUTABLE@")
configure_file(cmake/BUILD-INFO.txt.in "${PROJECT_BINARY_DIR}/BUILD-INFO.txt.in" @ONLY NEWLINE_STYLE LF)

if(FAULTHEX_BUILD_TESTING)
  enable_testing()
  add_subdirectory(tests)
endif()

message(STATUS "FaultHex ${FAULTHEX_VERSION} | ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | ${CMAKE_BUILD_TYPE} | werror=${FAULTHEX_WERROR} | timeout_scale=${FAULTHEX_TIMEOUT_SCALE}")
