# The SHA256SUMS of a whole release: one file for the Linux and the Windows
# archive together. (cmake/FaultHexPackage.cmake writes checksums for the one
# archive it has just made.)
#
# Collect and write:
#   cmake -D INPUT_DIR=<dir> -D OUTPUT_DIR=<new dir> -P cmake/FaultHexReleaseChecksums.cmake
#
#   INPUT_DIR holds, itself or in subdirectories, both archives of this
#   version with their .sha256 files, and no other file. Each archive is
#   hashed again and compared with its .sha256. OUTPUT_DIR, which must not
#   exist yet or be empty, receives the four files and SHA256SUMS.
#
# Check a finished set, for example before it is published:
#   cmake -D VERIFY_DIR=<dir> -P cmake/FaultHexReleaseChecksums.cmake
#
# Optional:
#   -D VERSION=<version>     default: FAULTHEX_VERSION in CMakeLists.txt
#   -D REVISION=<commit>     the revision of the release. Without it the
#                            archives still have to be of one and the same
#   -D PLATFORMS=<list>      default: "linux;windows". One platform alone, if
#                            the other is not released
#
# Anything missing, extra, ambiguous or different is fatal. A matching sum
# says the archive is the one the sum was made from; it is not a signature.

cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexChecksums.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexSourceRevision.cmake")

function(fail)
  string(JOIN "" text ${ARGN})
  message(FATAL_ERROR "release checksums: ${text}")
endfunction()

if(NOT DEFINED VERSION)
  file(READ "${CMAKE_CURRENT_LIST_DIR}/../CMakeLists.txt" project)
  if(NOT project MATCHES "\nset\\(FAULTHEX_VERSION \"([^\"]+)\"\\)")
    fail("no FAULTHEX_VERSION in CMakeLists.txt; pass -D VERSION=<version>")
  endif()
  set(VERSION "${CMAKE_MATCH_1}")
endif()
if(NOT VERSION MATCHES "^[0-9A-Za-z.-]+$")
  fail("'${VERSION}' is not a version")
endif()

if(NOT DEFINED PLATFORMS)
  set(PLATFORMS linux windows)
endif()
# In the order SHA256SUMS lists them.
set(archives "")
foreach(platform linux windows)
  if(platform IN_LIST PLATFORMS)
    set(extension "tar.gz")
    if(platform STREQUAL "windows")
      set(extension "zip")
    endif()
    list(APPEND archives "faulthex-${VERSION}-${platform}-x86_64.${extension}")
    list(REMOVE_ITEM PLATFORMS ${platform})
  endif()
endforeach()
if(PLATFORMS OR NOT archives)
  fail("PLATFORMS may name linux and windows, not '${PLATFORMS}'")
endif()

# Fatal unless the archive's BUILD-INFO.txt names REVISION, which is the first
# archive's if it was not given.
function(check_revision dir archive work)
  set(info "faulthex-${VERSION}/BUILD-INFO.txt")
  file(REMOVE_RECURSE "${work}")
  file(MAKE_DIRECTORY "${work}")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${dir}/${archive}" -- "${info}"
    WORKING_DIRECTORY "${work}" OUTPUT_VARIABLE out ERROR_VARIABLE out RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0 OR NOT EXISTS "${work}/${info}")
    fail("cannot read ${info} in ${archive}: ${out}")
  endif()
  file(STRINGS "${work}/${info}" line REGEX "^source_revision: ")
  file(REMOVE_RECURSE "${work}")
  string(REPLACE "source_revision: " "" revision "${line}")
  faulthex_is_commit(is_commit "${revision}")
  if(NOT is_commit)
    fail("${archive} is not of a commit: '${revision}'")
  endif()
  if(NOT DEFINED REVISION)
    set(REVISION "${revision}" PARENT_SCOPE)
  elseif(NOT revision STREQUAL REVISION)
    fail("${archive} is not of ${REVISION}: ${line}")
  endif()
endfunction()

if(VERIFY_DIR)
  get_filename_component(VERIFY_DIR "${VERIFY_DIR}" ABSOLUTE)
  faulthex_check_checksums("${VERIFY_DIR}/SHA256SUMS" "${VERIFY_DIR}" ${archives})
  foreach(archive IN LISTS archives)
    check_revision("${VERIFY_DIR}" "${archive}" "${VERIFY_DIR}/.revision")
  endforeach()
  message(STATUS "${VERIFY_DIR}/SHA256SUMS matches: ${archives}, all of ${REVISION}")
  return()
endif()

if(NOT INPUT_DIR OR NOT OUTPUT_DIR)
  fail("usage: cmake -D INPUT_DIR=<dir> -D OUTPUT_DIR=<new dir> -P cmake/FaultHexReleaseChecksums.cmake")
endif()
get_filename_component(INPUT_DIR "${INPUT_DIR}" ABSOLUTE)
get_filename_component(OUTPUT_DIR "${OUTPUT_DIR}" ABSOLUTE)
if(NOT IS_DIRECTORY "${INPUT_DIR}")
  fail("${INPUT_DIR} is not a directory")
endif()
file(GLOB already "${OUTPUT_DIR}/*")
if(already)
  fail("${OUTPUT_DIR} is not empty")
endif()

set(expected ${archives})
foreach(archive IN LISTS archives)
  list(APPEND expected "${archive}.sha256")
endforeach()

file(GLOB_RECURSE found LIST_DIRECTORIES false "${INPUT_DIR}/*")
foreach(path IN LISTS found)
  get_filename_component(name "${path}" NAME)
  if(NOT name IN_LIST expected)
    fail("unexpected file: ${path}")
  endif()
  if(DEFINED "path_of_${name}")
    fail("${name} is there twice: ${path_of_${name}} and ${path}")
  endif()
  set("path_of_${name}" "${path}")
endforeach()
foreach(name IN LISTS expected)
  if(NOT DEFINED "path_of_${name}")
    fail("${name} is missing from ${INPUT_DIR}")
  endif()
endforeach()

foreach(archive IN LISTS archives)
  get_filename_component(dir "${path_of_${archive}}" DIRECTORY)
  faulthex_check_checksums("${path_of_${archive}.sha256}" "${dir}" "${archive}")
  check_revision("${dir}" "${archive}" "${OUTPUT_DIR}.revision")
endforeach()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
foreach(name IN LISTS expected)
  file(COPY_FILE "${path_of_${name}}" "${OUTPUT_DIR}/${name}")
endforeach()
faulthex_write_checksums("${OUTPUT_DIR}/SHA256SUMS" "${OUTPUT_DIR}" ${archives})
faulthex_check_checksums("${OUTPUT_DIR}/SHA256SUMS" "${OUTPUT_DIR}" ${archives})
file(READ "${OUTPUT_DIR}/SHA256SUMS" sums)
message(STATUS "${OUTPUT_DIR}/SHA256SUMS, of ${REVISION}:\n${sums}")
