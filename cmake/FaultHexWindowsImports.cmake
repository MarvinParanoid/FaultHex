# The DLLs faulthex.exe asks Windows for: only ones that are part of Windows.
#
#   cmake -D PROGRAM=<exe> -D LISTING=<file> [-D DUMPBIN=<dumpbin>] -P cmake/FaultHexWindowsImports.cmake
#
# Runs `dumpbin /nologo /dependents`, keeps its output in LISTING and reads it.
# Without PROGRAM, LISTING is a file that is there already. Needs a developer
# prompt, or DUMPBIN.
#
# The kit promises to run on a Windows without anything installed. A program
# built with /MD, a debug runtime or a DLL of a library breaks that, and the
# build machine, which has them all, does not notice.
#
# These are the program's own imports and delayed imports. What those DLLs load
# in turn is Windows' business. The listing is read by its layout, not by its
# words, which are translated: each name stands alone on a line, indented by
# four spaces, and the sizes of the sections follow. Anything else in between,
# and a listing without its end, is an error.

cmake_minimum_required(VERSION 3.25)

function(fail)
  string(JOIN "" text ${ARGN})
  message(FATAL_ERROR "imports: ${text}")
endfunction()

if(NOT LISTING)
  fail("usage: cmake -D PROGRAM=<exe> -D LISTING=<file> -P cmake/FaultHexWindowsImports.cmake")
endif()
if(PROGRAM)
  if(NOT EXISTS "${PROGRAM}")
    fail("no such program: ${PROGRAM}")
  endif()
  if(NOT DUMPBIN)
    set(DUMPBIN dumpbin)
  endif()
  file(REMOVE "${LISTING}")
  execute_process(COMMAND "${DUMPBIN}" /nologo /dependents "${PROGRAM}"
    OUTPUT_FILE "${LISTING}" ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc STREQUAL "0")
    fail("${DUMPBIN} failed (${rc}): ${err}")
  endif()
endif()
if(NOT EXISTS "${LISTING}")
  fail("no such listing: ${LISTING}")
endif()

# Part of every supported Windows. Add a name here if the program comes to need
# another one, after looking up that it is.
set(windows_dlls
  advapi32 bcrypt bcryptprimitives crypt32 dbghelp dnsapi gdi32 iphlpapi kernel32 kernelbase mswsock ntdll
  ole32 oleaut32 psapi rpcrt4 secur32 shell32 shlwapi user32 userenv version winmm ws2_32 wsock32)
# Without these the listing is not one of this program.
set(needed kernel32 ws2_32)

file(READ "${LISTING}" text)
# Characters that mean something in a CMake list.
string(REPLACE ";" "?" text "${text}")
string(REPLACE "[" "(" text "${text}")
string(REPLACE "]" ")" text "${text}")
string(REGEX REPLACE "\r?\n" ";" lines "${text}")

set(names "")
set(complete FALSE)
foreach(line IN LISTS lines)
  if(line MATCHES "^ +[0-9A-Fa-f]+ \\.text$")
    set(complete TRUE)
  elseif(line MATCHES "^ +[0-9A-Fa-f]+ [^ ]+$")
    continue() # another section
  elseif(line MATCHES "^    ([^ ]+)$")
    list(APPEND names "${CMAKE_MATCH_1}")
  elseif(line MATCHES "^   " OR line MATCHES "LNK[0-9]+")
    fail("cannot read this line of ${LISTING}: '${line}'")
  endif()
endforeach()
if(NOT complete)
  fail("${LISTING} is empty or ends too early")
endif()

set(refused "")
set(found "")
foreach(name IN LISTS names)
  string(TOLOWER "${name}" lower)
  string(REGEX REPLACE "\\.dll$" "" base "${lower}")
  list(APPEND found "${base}")
  if(base MATCHES "^(vcruntime|msvcp|msvcr|ucrtbase|concrt|vccorlib|vcomp|api-ms-win-crt-)")
    list(APPEND refused "${name} (Microsoft's C or C++ runtime; the kit is built with /MT)")
  elseif(NOT base IN_LIST windows_dlls AND NOT base MATCHES "^(api|ext)-ms-win-")
    list(APPEND refused "${name} (not known as a part of Windows)")
  endif()
endforeach()
foreach(name IN LISTS needed)
  if(NOT name IN_LIST found)
    list(APPEND refused "${name}.dll is not there, but the program cannot do without it")
  endif()
endforeach()
if(refused)
  string(REPLACE ";" "\n  " refused "${refused}")
  fail("${LISTING}\n  ${refused}")
endif()
string(REPLACE ";" ", " names "${names}")
message(STATUS "imports: ${names}")
