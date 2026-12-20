cmake_minimum_required(VERSION 3.25)

project(fixlab
  VERSION 0.0.1
  DESCRIPTION "Protocol-aware chaos engineering laboratory for FIX integrations (M0 technical spike)"
  LANGUAGES CXX
)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "FIXLab M0 targets Linux x86_64 only; got ${CMAKE_SYSTEM_NAME}")
endif()

option(FIXLAB_BUILD_TESTING "Build FIXLab tests" ON)
option(FIXLAB_WERROR        "Treat warnings in FIXLab's own code as errors" ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FixlabStrictFlags)
include(FixlabDependencies)

add_subdirectory(src)

if(FIXLAB_BUILD_TESTING)
  enable_testing()
  add_subdirectory(tests)
endif()

message(STATUS "FIXLab ${PROJECT_VERSION} | ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | ${CMAKE_BUILD_TYPE} | werror=${FIXLAB_WERROR}")
