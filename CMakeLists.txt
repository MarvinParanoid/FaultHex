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

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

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

message(STATUS "FaultHex ${PROJECT_VERSION} | ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | ${CMAKE_BUILD_TYPE} | werror=${FAULTHEX_WERROR}")
