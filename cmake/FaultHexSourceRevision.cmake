# The revision of the source tree, for the executable and for packaging.
#
# faulthex_source_revision(<out> <source dir>) sets <out> to
#   <commit>            a git checkout without local changes to tracked files
#   <commit>-modified   a git checkout with such changes
#   unknown             not a git checkout, as in an exported source archive
# and stops if there is a checkout but git cannot read it: an unreadable
# checkout must not pass for an export. An untracked file does not count.
#
# As a script, which every build runs before it compiles build_info.cpp:
#   cmake -DSOURCE_DIR=<dir> -DHEADER=<file> [-DGIVEN=<commit>] -P FaultHexSourceRevision.cmake
# GIVEN (FAULTHEX_SOURCE_REVISION) names the commit of an export. The header
# is written only if its content changes, so an unchanged revision rebuilds
# nothing and a new one always reaches the executable.

cmake_policy(VERSION 3.25)

function(faulthex_source_revision out source_dir)
  if(NOT EXISTS "${source_dir}/.git")
    set(${out} unknown PARENT_SCOPE)
    return()
  endif()
  find_program(FAULTHEX_GIT_EXECUTABLE git NO_CACHE REQUIRED)
  execute_process(COMMAND "${FAULTHEX_GIT_EXECUTABLE}" -C "${source_dir}" rev-parse --verify HEAD
    OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "source revision: git cannot read the checkout ${source_dir}: ${err}")
  endif()
  execute_process(COMMAND "${FAULTHEX_GIT_EXECUTABLE}" --no-optional-locks -C "${source_dir}"
      status --porcelain --untracked-files=no
    OUTPUT_VARIABLE changes ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "source revision: git status failed in ${source_dir}: ${err}")
  endif()
  if(NOT changes STREQUAL "")
    string(APPEND revision "-modified")
  endif()
  set(${out} "${revision}" PARENT_SCOPE)
endfunction()

# Whether <text> is a full commit id and nothing else.
function(faulthex_is_commit out text)
  string(LENGTH "${text}" length)
  if(length EQUAL 40 AND text MATCHES "^[0-9a-f]+$")
    set(${out} TRUE PARENT_SCOPE)
  else()
    set(${out} FALSE PARENT_SCOPE)
  endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  if(NOT SOURCE_DIR OR NOT HEADER)
    message(FATAL_ERROR "usage: cmake -DSOURCE_DIR=<dir> -DHEADER=<file> [-DGIVEN=<commit>] -P FaultHexSourceRevision.cmake")
  endif()
  faulthex_source_revision(revision "${SOURCE_DIR}")
  if(NOT "${GIVEN}" STREQUAL "")
    faulthex_is_commit(valid "${GIVEN}")
    if(NOT valid)
      message(FATAL_ERROR "FAULTHEX_SOURCE_REVISION must be a full commit id, not '${GIVEN}'")
    endif()
    if(NOT revision STREQUAL "unknown")
      message(FATAL_ERROR "FAULTHEX_SOURCE_REVISION is for sources without .git; ${SOURCE_DIR} is a checkout of ${revision}")
    endif()
    set(revision "${GIVEN}")
  endif()
  set(text "#define FAULTHEX_SOURCE_REVISION \"${revision}\"\n")
  set(before "")
  if(EXISTS "${HEADER}")
    file(READ "${HEADER}" before)
  endif()
  if(NOT before STREQUAL text)
    file(WRITE "${HEADER}" "${text}")
  endif()
endif()
