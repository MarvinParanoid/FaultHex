# Installs the faulthex component into a staging prefix, as a user would,
# and checks that the kit has what docs/serve.md says it has: the binary,
# the dictionary it uses, the documentation and both example configurations
# (byte for byte the ones in the sources). Its text files have LF line
# endings and no broken local link.
#
# Usage:
#   cmake -DBUILD_DIR=<build> -DPREFIX=<dir> -DSOURCE_DIR=<sources>
#         -DBINDIR=<bin> -DDATADIR=<share> -DDOCDIR=<share/doc/faulthex>
#         -DEXE_SUFFIX=<.exe or empty> -P FaultHexStageKit.cmake

include("${CMAKE_CURRENT_LIST_DIR}/FaultHexKitDocs.cmake")

foreach(var BUILD_DIR PREFIX SOURCE_DIR BINDIR DATADIR DOCDIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

file(REMOVE_RECURSE "${PREFIX}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --component faulthex --prefix "${PREFIX}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "install failed (${rc}):\n${out}\n${err}")
endif()

# The scenario profile's reference and every listed example (M1.1, F-M24),
# byte for byte the sources'.
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexScenarioExamples.cmake")
foreach(example ${FAULTHEX_SCENARIO_CONFIG_EXAMPLE} ${FAULTHEX_SCENARIO_EXAMPLES})
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${SOURCE_DIR}/examples/scenarios/${example}"
                          "${PREFIX}/${DOCDIR}/examples/scenarios/${example}" RESULT_VARIABLE same)
  if(NOT same STREQUAL "0")
    message(FATAL_ERROR "the kit has no examples/scenarios/${example}, or it differs from the source")
  endif()
endforeach()
if(NOT EXISTS "${PREFIX}/${DOCDIR}/${FAULTHEX_SCENARIO_DOC}")
  message(FATAL_ERROR "the kit has no ${DOCDIR}/${FAULTHEX_SCENARIO_DOC}")
endif()

foreach(path "${BINDIR}/faulthex${EXE_SUFFIX}" "${DATADIR}/faulthex/FIX44.xml" "${DOCDIR}/serve.md"
             "${DOCDIR}/examples/serve/new-then-fill.json" "${DOCDIR}/examples/serve/session-only.json")
  if(NOT EXISTS "${PREFIX}/${path}")
    message(FATAL_ERROR "the kit has no ${path}")
  endif()
endforeach()
foreach(example new-then-fill session-only)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${SOURCE_DIR}/examples/serve/${example}.json"
                          "${PREFIX}/${DOCDIR}/examples/serve/${example}.json" RESULT_VARIABLE same)
  if(NOT same STREQUAL "0")
    message(FATAL_ERROR "the installed ${example}.json differs from the source")
  endif()
endforeach()

faulthex_check_kit_docs("${PREFIX}")

# The installed binary uses the kit's own dictionary -- the exact file under
# the prefix -- and not the build's or the sources' copy.
execute_process(COMMAND "${PREFIX}/${BINDIR}/faulthex${EXE_SUFFIX}" --version
                RESULT_VARIABLE rc OUTPUT_VARIABLE version)
file(TO_CMAKE_PATH "${version}" version)
file(TO_CMAKE_PATH "${PREFIX}/${DATADIR}/faulthex/FIX44.xml" kit_dictionary)
string(REGEX MATCH "FIX44 dict +([^\n]*)" _ "${version}")
string(STRIP "${CMAKE_MATCH_1}" used_dictionary)
if(NOT rc STREQUAL "0" OR NOT used_dictionary STREQUAL kit_dictionary)
  message(FATAL_ERROR "faulthex --version (${rc}) uses '${used_dictionary}', not the kit's ${kit_dictionary}")
endif()
message(STATUS "kit staged in ${PREFIX}")
