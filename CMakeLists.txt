cmake_minimum_required(VERSION 3.25)

project(faulthex
  VERSION 0.0.1
  DESCRIPTION "Protocol-aware chaos engineering laboratory for FIX integrations (M0 technical spike)"
  LANGUAGES CXX
)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "FaultHex M0 targets Linux x86_64 only; got ${CMAKE_SYSTEM_NAME}")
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
# from the first missing header. <print> is the binding constraint: libstdc++
# gained it in GCC 14, and the CLI uses it throughout.
set(FAULTHEX_MIN_GCC 14)
set(FAULTHEX_MIN_CLANG 18)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${FAULTHEX_MIN_GCC})
  message(FATAL_ERROR
    "FaultHex needs GCC ${FAULTHEX_MIN_GCC} or newer for its C++23 library usage; found "
    "${CMAKE_CXX_COMPILER_VERSION}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang"
       AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS ${FAULTHEX_MIN_CLANG})
  message(FATAL_ERROR
    "FaultHex needs Clang ${FAULTHEX_MIN_CLANG} or newer for its C++23 library usage; found "
    "${CMAKE_CXX_COMPILER_VERSION}")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FaultHexStrictFlags)
include(FaultHexDependencies)

add_subdirectory(src)

if(FAULTHEX_BUILD_TESTING)
  enable_testing()
  add_subdirectory(tests)
endif()

message(STATUS "FaultHex ${PROJECT_VERSION} | ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | ${CMAKE_BUILD_TYPE} | werror=${FAULTHEX_WERROR} | timeout_scale=${FAULTHEX_TIMEOUT_SCALE}")
