# The installed kit owes nothing to the machine that built it. A copy of the
# staged kit is moved somewhere else and run from an unrelated working
# directory whose path has spaces and which holds a decoy FIX44.xml:
#
#   * --version names the moved kit's own dictionary, and no path of the
#     build or source tree;
#   * a baseline demo passes, with a relative --out;
#   * the decoy in the working directory is never used;
#   * with the dictionary removed from a second copy, a run is refused with
#     exit 2 and a sentence naming the missing file, nothing is written, and
#     --version says "(missing)".
#
# Usage:
#   cmake -DKIT=<staged prefix> -DWORK=<scratch dir> -DBINDIR=<bin>
#         -DDATADIR=<share> -DDOCDIR=<share/doc/faulthex> -DEXE_SUFFIX=<.exe or empty>
#         -DBUILD_DIR=<build tree> -DSOURCE_DIR=<source tree>
#         -DMINIMAL_PATH=<ON|OFF> -P FaultHexKitRelocation.cmake
#
# MINIMAL_PATH runs the kit with nothing of the user's PATH: empty on Linux,
# and on Windows the system directory alone. Windows needs a value there:
# `cmake -E env PATH= <exe>` fails to start any process with CMake 4.2.1
# (R02-F-01), and faulthex.exe imports only DLLs of the system directory. It
# is OFF only where the build itself needs a runtime from PATH (MSVC
# AddressSanitizer).

foreach(var KIT WORK BINDIR DATADIR DOCDIR BUILD_DIR SOURCE_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
set(moved "${WORK}/moved kit/faulthex kit")
set(broken "${WORK}/broken kit/faulthex kit")
set(cwd "${WORK}/some other dir")
file(MAKE_DIRECTORY "${moved}" "${broken}" "${cwd}")
file(COPY "${KIT}/" DESTINATION "${moved}")
file(COPY "${KIT}/" DESTINATION "${broken}")
file(REMOVE "${broken}/${DATADIR}/faulthex/FIX44.xml")
# A decoy where a careless lookup would find it first.
file(WRITE "${cwd}/FIX44.xml" "this is not a FIX dictionary\n")
file(MAKE_DIRECTORY "${cwd}/share/faulthex")
file(WRITE "${cwd}/share/faulthex/FIX44.xml" "this is not a FIX dictionary either\n")

set(env "${CMAKE_COMMAND}" -E env)
if(MINIMAL_PATH)
  set(minimal_path "")
  if(CMAKE_HOST_WIN32)
    if("$ENV{SystemRoot}" STREQUAL "")
      message(FATAL_ERROR "SystemRoot is not set: cannot name the Windows system directory")
    endif()
    file(TO_NATIVE_PATH "$ENV{SystemRoot}/System32" minimal_path)
  endif()
  list(APPEND env "PATH=${minimal_path}")
endif()

function(kit_run kit out_rc out_stdout out_stderr)
  execute_process(COMMAND ${env} "${kit}/${BINDIR}/faulthex${EXE_SUFFIX}" ${ARGN}
                  WORKING_DIRECTORY "${cwd}"
                  RESULT_VARIABLE rc OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  set(${out_rc} "${rc}" PARENT_SCOPE)
  set(${out_stdout} "${stdout}" PARENT_SCOPE)
  set(${out_stderr} "${stderr}" PARENT_SCOPE)
endfunction()


# --- the moved kit -----------------------------------------------------------
kit_run("${moved}" rc version err --version)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "moved kit: --version exited ${rc}: ${err}")
endif()
file(TO_CMAKE_PATH "${version}" version_cmake)
file(TO_CMAKE_PATH "${moved}/${DATADIR}/faulthex/FIX44.xml" expected)
string(REGEX MATCH "FIX44 dict +([^\n]*)" _ "${version_cmake}")
string(STRIP "${CMAKE_MATCH_1}" used)
if(NOT used STREQUAL expected)
  message(FATAL_ERROR "moved kit uses '${used}', not its own ${expected}")
endif()
# WORK may itself lie in the build tree: take the moved kit's own path out
# before looking for any other path of this machine.
file(TO_CMAKE_PATH "${moved}" moved_path)
string(REPLACE "${moved_path}" "<moved kit>" version_elsewhere "${version_cmake}")
foreach(tree KIT BUILD_DIR SOURCE_DIR)
  file(TO_CMAKE_PATH "${${tree}}" tree_path)
  string(FIND "${version_elsewhere}" "${tree_path}" at)
  if(NOT at EQUAL -1)
    message(FATAL_ERROR "moved kit --version names the ${tree} ${tree_path}")
  endif()
endforeach()

kit_run("${moved}" rc stdout err demo baseline --out "relative run")
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "moved kit: demo baseline exited ${rc}\n${stdout}\n${err}")
endif()
if(NOT EXISTS "${cwd}/relative run/summary.json")
  message(FATAL_ERROR "moved kit: no summary.json under the working directory")
endif()
file(READ "${cwd}/relative run/summary.json" summary)
string(JSON status GET "${summary}" status)
if(NOT status STREQUAL "pass")
  message(FATAL_ERROR "moved kit: summary.json status is ${status}")
endif()

# --- the kit without its dictionary ------------------------------------------
kit_run("${broken}" rc stdout err demo baseline --out "never written")
if(NOT rc STREQUAL "2")
  message(FATAL_ERROR "kit without a dictionary: demo exited ${rc}, expected 2\n${stdout}\n${err}")
endif()
string(FIND "${err}" "FIX 4.4 dictionary is missing" said)
if(said EQUAL -1)
  message(FATAL_ERROR "kit without a dictionary: demo did not say why\n${err}")
endif()
if(EXISTS "${cwd}/never written")
  message(FATAL_ERROR "kit without a dictionary: demo created its output directory")
endif()

kit_run("${broken}" rc stdout err serve --config "${broken}/${DOCDIR}/examples/serve/new-then-fill.json"
        --out "never written either")
if(NOT rc STREQUAL "2")
  message(FATAL_ERROR "kit without a dictionary: serve exited ${rc}, expected 2\n${stdout}\n${err}")
endif()
string(FIND "${err}" "FIX 4.4 dictionary is missing" said)
if(said EQUAL -1)
  message(FATAL_ERROR "kit without a dictionary: serve did not say why\n${err}")
endif()
if(EXISTS "${cwd}/never written either")
  message(FATAL_ERROR "kit without a dictionary: serve created its output directory")
endif()

kit_run("${broken}" rc version err --version)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "kit without a dictionary: --version exited ${rc}")
endif()
string(FIND "${version}" "(missing)" said)
if(said EQUAL -1)
  message(FATAL_ERROR "kit without a dictionary: --version does not say the dictionary is missing\n${version}")
endif()

message(STATUS "relocated kit verified in ${WORK}")
