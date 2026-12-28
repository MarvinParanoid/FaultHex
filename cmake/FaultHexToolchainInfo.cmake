# What BUILD-INFO.txt says about a Microsoft toolchain. (For every compiler it
# records CMake's compiler id and version.)
#
# The values are taken when the build directory is configured, because that is
# when CMake fixes the compiler; the packaging step only copies them. So they
# describe the toolchain of the build, not whatever is on PATH when a kit is
# made. What cannot be established is `unknown`, never a guess.

# faulthex_describe_msvc(<out> <cl.exe> <VSINSTALLDIR> <VSCMD_VER> <WindowsSDKVersion>)
#
# The toolset and the Visual Studio edition are read from the path of the
# compiler in use. VSCMD_VER, the product version, counts only if it belongs
# to the same installation and has at least three numbers: a prompt that could
# not find out its version says "17.0". Sets <out>_TOOLSET, <out>_VS and <out>_SDK.
function(faulthex_describe_msvc out compiler vs_dir vs_version sdk_version)
  file(TO_CMAKE_PATH "${compiler}" compiler)
  file(TO_CMAKE_PATH "${vs_dir}" vs_dir)
  string(REGEX REPLACE "/+$" "" vs_dir "${vs_dir}")
  string(REGEX REPLACE "[/\\]+$" "" sdk_version "${sdk_version}")

  set(toolset unknown)
  if(compiler MATCHES "/VC/Tools/MSVC/([0-9.]+)/bin/")
    set(toolset "${CMAKE_MATCH_1}")
  endif()

  set(vs unknown)
  if(compiler MATCHES "/Microsoft Visual Studio/([0-9]+)/([A-Za-z]+)/VC/Tools/MSVC/")
    set(vs "${CMAKE_MATCH_1} ${CMAKE_MATCH_2}")
    string(TOLOWER "${compiler}" compiler_lower)
    string(TOLOWER "${vs_dir}/" vs_dir_lower)
    string(FIND "${compiler_lower}" "${vs_dir_lower}" at)
    if(NOT vs_dir STREQUAL "" AND at EQUAL 0 AND vs_version MATCHES "^[0-9]+\\.[0-9]+(\\.[0-9]+)+$")
      string(APPEND vs " ${vs_version}")
    endif()
  endif()

  if(NOT sdk_version MATCHES "^[0-9]+(\\.[0-9]+)+$")
    set(sdk_version unknown)
  endif()

  set(${out}_TOOLSET "${toolset}" PARENT_SCOPE)
  set(${out}_VS "${vs}" PARENT_SCOPE)
  set(${out}_SDK "${sdk_version}" PARENT_SCOPE)
endfunction()

# The environment of the first configure counts. If a later one, in the same
# build directory, names something else, objects of both may be in the
# binary: the value becomes unknown and stays so. An environment that says
# nothing (a configure outside the developer prompt) changes nothing.
function(_faulthex_remember name value)
  if(NOT DEFINED CACHE{${name}})
    set(${name} "${value}" CACHE INTERNAL "")
  elseif(NOT value STREQUAL "unknown" AND NOT value STREQUAL "$CACHE{${name}}"
         AND NOT "$CACHE{${name}}" STREQUAL "unknown")
    message(WARNING "This build directory was configured with ${name} '$CACHE{${name}}' and now sees "
      "'${value}'. BUILD-INFO.txt will say 'unknown'; use a new build directory for a kit.")
    set(${name} unknown CACHE INTERNAL "")
  endif()
endfunction()

# Lines for BUILD-INFO.txt, each starting with a newline; empty elsewhere.
set(FAULTHEX_BUILD_INFO_TOOLCHAIN "")
if(MSVC)
  faulthex_describe_msvc(_fh_msvc "${CMAKE_CXX_COMPILER}" "$ENV{VSINSTALLDIR}" "$ENV{VSCMD_VER}"
    "$ENV{WindowsSDKVersion}")
  _faulthex_remember(FAULTHEX_BUILT_WITH_VS "${_fh_msvc_VS}")
  _faulthex_remember(FAULTHEX_BUILT_WITH_WINDOWS_SDK "${_fh_msvc_SDK}")
  if(CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL")
    set(_fh_crt "dynamic (/MD")
  else()
    set(_fh_crt "static (/MT")
  endif()
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    string(APPEND _fh_crt "d")
  endif()
  string(CONCAT FAULTHEX_BUILD_INFO_TOOLCHAIN
    "\nmsvc_toolset_version: ${_fh_msvc_TOOLSET}"
    "\nvisual_studio: $CACHE{FAULTHEX_BUILT_WITH_VS}"
    "\nwindows_sdk_version: $CACHE{FAULTHEX_BUILT_WITH_WINDOWS_SDK}"
    "\ncrt_linkage: ${_fh_crt})")
endif()
