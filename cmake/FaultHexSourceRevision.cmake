# The revision of the source tree, for the executable and for packaging.
#
# faulthex_source_revision(<out> <source dir>) sets <out> to
#   <commit>            a git checkout without local changes to tracked files
#   <commit>-modified   a git checkout with such changes
#   unknown             not a git checkout, as in an exported source archive
# and stops if there is a checkout but git cannot read it: an unreadable
# checkout must not pass for an export. An untracked file does not count.
#
# faulthex_note_local_changes(<source dir> <build dir>) leaves a note in the
# build directory if the checkout differs from its commit. The note stays when
# the change is undone, because what was compiled or staged in the meantime can
# stay too: Ninja does not compile a file again that was put back with its old
# time. A release is refused from such a build directory
# (cmake/FaultHexPackage.cmake). Every configure and every build looks.
#
# As a script, which every build runs before it compiles FaultHex's own code:
#   cmake -DSOURCE_DIR=<dir> -DHEADER=<file> [-DBUILD_DIR=<dir>] [-DGIVEN=<commit>] -P FaultHexSourceRevision.cmake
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

# What differs from the commit and can reach the program or the kit, as lines of
# `git status`: tracked files, and untracked ones where the build and packaging
# look for files. Ignored files and notes beside the sources do not count.
function(faulthex_local_changes out source_dir)
  set(${out} "" PARENT_SCOPE)
  if(NOT EXISTS "${source_dir}/.git")
    return()
  endif()
  find_program(FAULTHEX_GIT_EXECUTABLE git NO_CACHE REQUIRED)
  set(status "${FAULTHEX_GIT_EXECUTABLE}" --no-optional-locks -C "${source_dir}" status --porcelain)
  set(changes "")
  foreach(arguments "--untracked-files=no" "--untracked-files=all;--;cmake;docs;examples;include;src")
    execute_process(COMMAND ${status} ${arguments}
      OUTPUT_VARIABLE found ERROR_VARIABLE err RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
      message(FATAL_ERROR "source revision: git status failed in ${source_dir}: ${err}")
    endif()
    string(APPEND changes "${found}")
  endforeach()
  set(${out} "${changes}" PARENT_SCOPE)
endfunction()

set(FAULTHEX_LOCAL_CHANGES_NOTE "faulthex-local-changes.txt")
function(faulthex_note_local_changes source_dir build_dir)
  set(note "${build_dir}/${FAULTHEX_LOCAL_CHANGES_NOTE}")
  if(EXISTS "${note}")
    return()
  endif()
  faulthex_local_changes(changes "${source_dir}")
  if(NOT changes STREQUAL "")
    file(WRITE "${note}" "${changes}")
  endif()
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
  if(BUILD_DIR)
    faulthex_note_local_changes("${SOURCE_DIR}" "${BUILD_DIR}")
  endif()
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
