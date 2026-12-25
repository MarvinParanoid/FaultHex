# Pinned third-party dependencies for FaultHex M0.
#
# Pinning strategy
# ----------------
# Each dependency is fetched from a GitHub source archive addressed by its full
# commit SHA, and the download is additionally verified against a recorded
# SHA-256. That gives two independent pins: the URL names an immutable commit,
# and URL_HASH rejects any byte-level change. No branch names, no floating tags.
#
# Archives rather than git clones: a depth-1 clone of these four repositories
# still transfers ~360 MB (nlohmann/json alone fetches ~175 MB of tag objects),
# versus ~22 MB of archives. Archive content was verified byte-identical to the
# corresponding git checkout for the pinned QuickFIX commit. If GitHub ever
# changes archive generation the SHA-256 check fails loudly -- it cannot degrade
# silently -- and the equivalent GIT_REPOSITORY/GIT_TAG form is recorded in
# docs/adr/0001-m0-dependencies.md as the fallback.
#
# Local developers may point any dependency at an already-populated source tree
# with -DFETCHCONTENT_SOURCE_DIR_<NAME>=<path> to skip the download. Such paths
# are machine-local and must never be committed; the M0 release gate builds from
# a clean checkout with no overrides.

include(FetchContent)

set(FAULTHEX_QUICKFIX_COMMIT "2ce8a60667d95a55cdc57a210f165e19cb757126" CACHE STRING "QuickFIX/C++ pinned commit (tag v1.16.0)")
set(FAULTHEX_ASIO_COMMIT     "190a8d8daf1cc62909b4e0c72ff491ba264ca98e" CACHE STRING "Asio pinned commit (tag asio-1-39-0)")
set(FAULTHEX_CATCH2_COMMIT   "08092139210881f01a34e60c5f2fd6afa0ea4024" CACHE STRING "Catch2 pinned commit (tag v3.16.1)")
set(FAULTHEX_JSON_COMMIT     "55f93686c01528224f448c19128836e7df245f72" CACHE STRING "nlohmann/json pinned commit (tag v3.12.0)")

set(FAULTHEX_QUICKFIX_SHA256 "b912d0d387920049144c58916c3e0ab7ca51290fd1bf96e20ed0b707005a5777")
set(FAULTHEX_ASIO_SHA256     "4360b3334e8aace1f07b0bec09704ccd44f854a09caaebcadc3ecc8dfb674447")
set(FAULTHEX_CATCH2_SHA256   "c66daf9f31712f673ebdffb074c90b5d7e61ea50adc6a1d2db95e798af027940")
set(FAULTHEX_JSON_SHA256     "67f4cdd9ca930c9c1e130af4a437c7fc98fab77a2846fc2d2a14b4943831f8ef")

# The upstream release each pin is, for BUILD-INFO.txt of a distribution kit.
set(FAULTHEX_QUICKFIX_VERSION "1.16.0")
set(FAULTHEX_ASIO_VERSION     "1.39.0")
set(FAULTHEX_JSON_VERSION     "3.12.0")

mark_as_advanced(FAULTHEX_QUICKFIX_COMMIT FAULTHEX_ASIO_COMMIT FAULTHEX_CATCH2_COMMIT FAULTHEX_JSON_COMMIT)

# ---------------------------------------------------------------------------
# QuickFIX/C++
# ---------------------------------------------------------------------------
# Three upstream quirks are neutralised here; see ADR 0001 for the analysis.
#  1. Upstream writes build outputs to ${CMAKE_SOURCE_DIR}/lib -- i.e. OUR source
#     tree -- unless QUICKFIX_LIB_OUTPUT_DIR is pre-seeded in the cache.
#  2. Upstream exposes a non-SYSTEM INTERFACE include dir, which would leak
#     third-party warnings into our -Werror build. Re-exported as SYSTEM below.
#  3. Upstream installs no package config and no pkg-config file, so
#     find_package(QuickFIX) is not an option at any version.
set(QUICKFIX_LIB_OUTPUT_DIR "${CMAKE_BINARY_DIR}/_quickfix_out" CACHE PATH "" FORCE)
set(QUICKFIX_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(QUICKFIX_EXAMPLES    OFF CACHE BOOL "" FORCE)
set(QUICKFIX_TESTS       OFF CACHE BOOL "" FORCE)
set(HAVE_SSL             OFF CACHE BOOL "" FORCE)
set(HAVE_MYSQL           OFF CACHE BOOL "" FORCE)
set(HAVE_POSTGRESQL      OFF CACHE BOOL "" FORCE)
set(HAVE_ODBC            OFF CACHE BOOL "" FORCE)
set(HAVE_PYTHON3         OFF CACHE BOOL "" FORCE)

# The pinned tree is patched as it is extracted: cmake/patches/quickfix/README.md.
# The stack identifier is part of the command, so a different stack makes
# FetchContent extract and patch a fresh tree instead of reusing the old one.
include(FaultHexQuickfixPatches)
find_package(Git REQUIRED)
set(FAULTHEX_QUICKFIX_PATCH_DIR "${PROJECT_SOURCE_DIR}/cmake/patches/quickfix")
faulthex_quickfix_check_patch_stack("${FAULTHEX_QUICKFIX_PATCH_DIR}" FAULTHEX_QUICKFIX_PATCHES)
list(LENGTH FAULTHEX_QUICKFIX_PATCHES FAULTHEX_QUICKFIX_PATCH_COUNT)
list(GET FAULTHEX_QUICKFIX_PATCHES 0 _fh_qf_first)
list(GET FAULTHEX_QUICKFIX_PATCHES -1 _fh_qf_last)
get_filename_component(_fh_qf_first "${_fh_qf_first}" NAME)
get_filename_component(_fh_qf_last "${_fh_qf_last}" NAME)
string(REGEX MATCH "^[0-9]+" _fh_qf_first "${_fh_qf_first}")
string(REGEX MATCH "^[0-9]+" _fh_qf_last "${_fh_qf_last}")
set(FAULTHEX_QUICKFIX_PATCH_RANGE "${_fh_qf_first}-${_fh_qf_last}")

FetchContent_Declare(quickfix
  URL      "https://codeload.github.com/quickfix/quickfix/tar.gz/${FAULTHEX_QUICKFIX_COMMIT}"
  URL_HASH "SHA256=${FAULTHEX_QUICKFIX_SHA256}"
  PATCH_COMMAND "${CMAKE_COMMAND}"
    "-DSOURCE_DIR=<SOURCE_DIR>"
    "-DPATCH_DIR=${FAULTHEX_QUICKFIX_PATCH_DIR}"
    "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
    "-DSTACK_ID=${FAULTHEX_QUICKFIX_PATCH_STACK_SHA256}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexQuickfixPatches.cmake"
)

# Asio ships no CMake build system at all, so it is only extracted; the
# interface target is declared by us below.
FetchContent_Declare(asio
  URL      "https://codeload.github.com/chriskohlhoff/asio/tar.gz/${FAULTHEX_ASIO_COMMIT}"
  URL_HASH "SHA256=${FAULTHEX_ASIO_SHA256}"
)

FetchContent_Declare(catch2
  URL      "https://codeload.github.com/catchorg/Catch2/tar.gz/${FAULTHEX_CATCH2_COMMIT}"
  URL_HASH "SHA256=${FAULTHEX_CATCH2_SHA256}"
)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install    OFF CACHE BOOL "" FORCE)
FetchContent_Declare(nlohmann_json
  URL      "https://codeload.github.com/nlohmann/json/tar.gz/${FAULTHEX_JSON_COMMIT}"
  URL_HASH "SHA256=${FAULTHEX_JSON_SHA256}"
)

# FetchContent_MakeAvailable() only calls add_subdirectory() when the populated
# tree has a top-level CMakeLists.txt. Asio has none, so it is merely extracted.
FetchContent_MakeAvailable(quickfix nlohmann_json asio)

# Checked on every configure, not only when the tree is extracted: a
# FETCHCONTENT_SOURCE_DIR_QUICKFIX override is never patched by FetchContent,
# and an extracted tree can be edited afterwards.
faulthex_quickfix_verify_patched_tree("${quickfix_SOURCE_DIR}")
if(FAULTHEX_BUILD_TESTING)
  FetchContent_MakeAvailable(catch2)
  # Catch.cmake (catch_discover_tests) lives in Catch2's extras/, which is not
  # placed on the module path automatically when Catch2 arrives via FetchContent.
  # This file is include()d, so it shares the top-level directory scope.
  list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

# ---------------------------------------------------------------------------
# Normalised targets consumed by the rest of the project
# ---------------------------------------------------------------------------

# QuickFIX and Asio are consumed through wrapper targets below, which mark their
# include directories SYSTEM. nlohmann/json and Catch2 are linked directly, and
# neither marks its own interface includes SYSTEM -- so without this their
# headers would be compiled under FaultHex's -Werror warning set, and any future
# version bump could break our build with a third-party diagnostic. The SYSTEM
# target property (CMake >= 3.25) propagates to consumers.
foreach(_fh_system_target nlohmann_json Catch2 Catch2WithMain)
  if(TARGET ${_fh_system_target})
    set_target_properties(${_fh_system_target} PROPERTIES SYSTEM TRUE)
  endif()
endforeach()
# Upstream publishes its public headers by copying src/C++/*.h into
# <src>/include/quickfix from a standalone `add_custom_target(... ALL)` named
# QUICKFIX_HEADERS_COPY, which nothing depends on. Under a parallel build a
# consumer can therefore compile against a half-populated include tree and fail
# intermittently (observed: Exceptions.h found, Utility.h not yet copied).
# Every FaultHex target is made to wait for the copy; see faulthex_add_target_defaults().
set(FAULTHEX_QUICKFIX_HEADER_TARGETS "")
foreach(_qf_target QUICKFIX_HEADERS_COPY QUICKFIX_ALLOCATOR_HEADERS_COPY)
  if(TARGET ${_qf_target})
    list(APPEND FAULTHEX_QUICKFIX_HEADER_TARGETS ${_qf_target})
  endif()
endforeach()
if(NOT FAULTHEX_QUICKFIX_HEADER_TARGETS)
  message(FATAL_ERROR
    "Pinned QuickFIX no longer defines QUICKFIX_HEADERS_COPY. The header-publication "
    "race this guards against must be re-assessed before changing the pin.")
endif()
add_dependencies(quickfix ${FAULTHEX_QUICKFIX_HEADER_TARGETS})

add_library(faulthex_quickfix INTERFACE)
add_library(faulthex::quickfix ALIAS faulthex_quickfix)
target_link_libraries(faulthex_quickfix INTERFACE quickfix)
target_include_directories(faulthex_quickfix SYSTEM INTERFACE "${quickfix_SOURCE_DIR}/include")

add_library(faulthex_asio INTERFACE)
add_library(faulthex::asio ALIAS faulthex_asio)
target_include_directories(faulthex_asio SYSTEM INTERFACE "${asio_SOURCE_DIR}/asio/include")
target_compile_definitions(faulthex_asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED
  $<$<PLATFORM_ID:Windows>:_WIN32_WINNT=0x0A00>)
find_package(Threads REQUIRED)
target_link_libraries(faulthex_asio INTERFACE Threads::Threads)

# The FIX 4.4 dictionary is required at runtime. It is NOT vendored into this
# repository; it is staged from the pinned upstream tree into the build tree.
set(FAULTHEX_FIX44_SOURCE "${quickfix_SOURCE_DIR}/spec/FIX44.xml")
if(NOT EXISTS "${FAULTHEX_FIX44_SOURCE}")
  message(FATAL_ERROR "FIX44.xml not found in pinned QuickFIX tree: ${FAULTHEX_FIX44_SOURCE}")
endif()
set(FAULTHEX_FIX44_XML "${CMAKE_BINARY_DIR}/share/faulthex/FIX44.xml")
configure_file("${FAULTHEX_FIX44_SOURCE}" "${FAULTHEX_FIX44_XML}" COPYONLY)

message(STATUS "FaultHex deps: quickfix=${FAULTHEX_QUICKFIX_COMMIT} + ${FAULTHEX_QUICKFIX_PATCH_COUNT} patches (stack ${FAULTHEX_QUICKFIX_PATCH_STACK_SHA256})")
message(STATUS "FaultHex deps: asio=${FAULTHEX_ASIO_COMMIT}")
message(STATUS "FaultHex deps: json=${FAULTHEX_JSON_COMMIT}")
message(STATUS "FaultHex deps: catch2=${FAULTHEX_CATCH2_COMMIT} (tests=${FAULTHEX_BUILD_TESTING})")
message(STATUS "FaultHex deps: FIX44 dictionary staged at ${FAULTHEX_FIX44_XML}")
