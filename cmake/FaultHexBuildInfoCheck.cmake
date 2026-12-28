# Checks a BUILD-INFO.txt: `key: value` lines, LF, each key once, every
# required key present with a value, nothing left unsubstituted.
#
# Usage:
#   cmake -DBUILD_INFO=<file> [-DDICTIONARY=<FIX44.xml>] -P cmake/FaultHexBuildInfoCheck.cmake
# or include() it and call faulthex_check_build_info(<file> <dictionary or "">).
# The caller receives every value as build_info_<key>.
#
# source_revision and the three Microsoft fields may be `unknown`
# (docs/building.md); no other field may.

cmake_policy(VERSION 3.25) # run on its own, a script has no policy version

function(faulthex_check_build_info file dictionary)
  if(NOT EXISTS "${file}")
    message(FATAL_ERROR "build info: ${file} is missing")
  endif()
  set(required product product_version source_revision source_date_epoch executable build_type target_os target_arch
    compiler compiler_version cpp_standard cmake_version cmake_generator quickfix_version quickfix_commit
    quickfix_patch_stack fix44_dictionary)
  set(may_be_unknown source_revision msvc_toolset_version visual_studio windows_sdk_version)

  file(READ "${file}" hex HEX)
  string(REGEX REPLACE "(..)" "\\1 " bytes "${hex}")
  if(bytes MATCHES "0d ")
    message(FATAL_ERROR "build info: ${file} has CR line endings")
  endif()
  file(READ "${file}" text)
  if(text MATCHES "[][;@]")
    message(FATAL_ERROR "build info: ${file} has a character no value uses, or an unsubstituted @NAME@")
  endif()
  string(REGEX REPLACE "\n$" "" text "${text}")
  string(REPLACE "\n" ";" lines "${text}")
  set(keys "")
  foreach(line IN LISTS lines)
    if(NOT line MATCHES "^([a-z0-9_]+): ([^ ].*)$")
      message(FATAL_ERROR "build info: ${file}: not 'key: value': '${line}'")
    endif()
    set(key "${CMAKE_MATCH_1}")
    set(value "${CMAKE_MATCH_2}")
    if(key IN_LIST keys)
      message(FATAL_ERROR "build info: ${file} has ${key} twice")
    endif()
    if(value STREQUAL "unknown" AND NOT key IN_LIST may_be_unknown)
      message(FATAL_ERROR "build info: ${file}: ${key} may not be unknown")
    endif()
    list(APPEND keys "${key}")
    set(build_info_${key} "${value}")
    set(build_info_${key} "${value}" PARENT_SCOPE)
  endforeach()
  if(build_info_compiler STREQUAL "MSVC")
    list(APPEND required msvc_toolset_version visual_studio windows_sdk_version crt_linkage)
  endif()
  foreach(key IN LISTS required)
    if(NOT key IN_LIST keys)
      message(FATAL_ERROR "build info: ${file} has no ${key}")
    endif()
  endforeach()

  if(NOT dictionary STREQUAL "")
    file(SHA256 "${dictionary}" sum)
    if(NOT build_info_fix44_dictionary STREQUAL "share/faulthex/FIX44.xml (sha256 ${sum})")
      message(FATAL_ERROR "build info: ${file} does not describe the dictionary ${dictionary} (sha256 ${sum}): "
        "${build_info_fix44_dictionary}")
    endif()
  endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  if(NOT BUILD_INFO)
    message(FATAL_ERROR "usage: cmake -DBUILD_INFO=<file> [-DDICTIONARY=<FIX44.xml>] -P FaultHexBuildInfoCheck.cmake")
  endif()
  faulthex_check_build_info("${BUILD_INFO}" "${DICTIONARY}")
  message(STATUS "${BUILD_INFO} is complete")
endif()
