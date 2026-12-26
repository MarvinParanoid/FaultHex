# The scenario profile in a distribution kit, checked from the archive itself
# (M1.1, F-M24). A green build and a staged install do not prove that a kit
# carries what docs/scenarios.md promises: an example missing from the
# package allow-list only shows up in the archive. So this script takes the
# archive kit.package made, copies it out of the build tree, extracts it in a
# fresh directory, and from there, with neither the build tree nor the
# sources on the way:
#   0. checks the list itself: every file in examples/scenarios/ of the
#      sources is listed, and every listed file exists there, so an example
#      added to the sources and not to the list cannot slip past;
#   1. checks every example of FaultHexScenarioExamples.cmake is in the kit,
#      byte for byte the sources' (the sources only as the reference);
#   2. runs the extracted `faulthex scenario validate` on each of them,
#      against the kit's own example configuration;
#   3. runs one scenario end to end: the extracted `faulthex serve` with the
#      extracted scenario and dictionary, driven by the test initiator (an
#      external client, as a user's would be), and checks the verdict;
#   3b. runs the interactive example (M1.2) the same way: the test initiator
#      cancels the order on the partial fill, and the run must PASS with the
#      client expectation met;
#   4. negative control: the same check as 1 on a copy of the kit without
#      one required example must fail, naming the example.
#
# Usage:
#   cmake -DPACKAGE_DIR=<kit.package's OUTPUT_DIR> -DSOURCE_DIR=<sources>
#         -DDRIVER=<faulthex_serve_driver> -DWORK=<dir outside the build tree>
#         -P FaultHexKitScenarios.cmake
# Internal: -DMODE=check_examples -DKIT_DOC=<kit>/share/doc/faulthex runs
# check 1 alone (how the negative control calls it).

cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexScenarioExamples.cmake")

function(check_list)
  file(GLOB present RELATIVE "${SOURCE_DIR}/examples/scenarios" "${SOURCE_DIR}/examples/scenarios/*")
  set(listed ${FAULTHEX_SCENARIO_CONFIG_EXAMPLE} ${FAULTHEX_SCENARIO_EXAMPLES})
  set(unlisted ${present})
  list(REMOVE_ITEM unlisted ${listed})
  set(absent ${listed})
  list(REMOVE_ITEM absent ${present})
  if(unlisted OR absent)
    string(REPLACE ";" ", " unlisted "${unlisted}")
    string(REPLACE ";" ", " absent "${absent}")
    message(FATAL_ERROR "examples/scenarios/ and cmake/FaultHexScenarioExamples.cmake disagree: "
                        "not listed: [${unlisted}]; listed but not in the sources: [${absent}]")
  endif()
endfunction()

function(check_examples kit_doc)
  set(problems "")
  foreach(example ${FAULTHEX_SCENARIO_CONFIG_EXAMPLE} ${FAULTHEX_SCENARIO_EXAMPLES})
    set(shipped "${kit_doc}/examples/scenarios/${example}")
    if(NOT EXISTS "${shipped}")
      string(APPEND problems "\n  missing: examples/scenarios/${example}")
      continue()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${SOURCE_DIR}/examples/scenarios/${example}"
                            "${shipped}" RESULT_VARIABLE same)
    if(NOT same STREQUAL "0")
      string(APPEND problems "\n  differs from the source: examples/scenarios/${example}")
    endif()
  endforeach()
  if(NOT EXISTS "${kit_doc}/${FAULTHEX_SCENARIO_DOC}")
    string(APPEND problems "\n  missing: ${FAULTHEX_SCENARIO_DOC}")
  endif()
  if(problems)
    message(FATAL_ERROR "the kit's scenario examples are incomplete:${problems}")
  endif()
endfunction()

if(MODE STREQUAL "check_examples")
  check_examples("${KIT_DOC}")
  return()
endif()
if(MODE STREQUAL "check_list")
  check_list()
  return()
endif()

foreach(var PACKAGE_DIR SOURCE_DIR DRIVER WORK)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

file(GLOB archives "${PACKAGE_DIR}/faulthex-*.tar.gz" "${PACKAGE_DIR}/faulthex-*.zip")
list(LENGTH archives count)
if(NOT count EQUAL 1)
  message(FATAL_ERROR "expected one kit archive in ${PACKAGE_DIR} (run kit.package first), found ${count}")
endif()

# A copy outside the build tree, extracted in a fresh directory.
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/archive" "${WORK}/extracted" "${WORK}/cwd")
file(COPY ${archives} DESTINATION "${WORK}/archive")
get_filename_component(archive_name "${archives}" NAME)
set(archive "${WORK}/archive/${archive_name}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${archive}"
  WORKING_DIRECTORY "${WORK}/extracted" RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "cannot extract ${archive_name}: ${err}")
endif()
file(GLOB top LIST_DIRECTORIES true "${WORK}/extracted/*")
list(LENGTH top top_count)
if(NOT top_count EQUAL 1)
  message(FATAL_ERROR "the archive does not have one top-level directory")
endif()
set(kit "${top}")
set(doc "${kit}/share/doc/faulthex")
set(examples "${doc}/examples/scenarios")
if(EXISTS "${kit}/bin/faulthex.exe")
  set(faulthex "${kit}/bin/faulthex.exe")
else()
  set(faulthex "${kit}/bin/faulthex")
endif()
set(dictionary "${kit}/share/faulthex/FIX44.xml")

# 0. The list against the sources; 1. every listed example, in the archive.
check_list()
check_examples("${doc}")
list(LENGTH FAULTHEX_SCENARIO_EXAMPLES example_count)
message(STATUS "archive ${archive_name}: ${example_count} scenario examples, the configuration and "
               "${FAULTHEX_SCENARIO_DOC} present and identical to the sources")

# 2. Each one valid, by the kit's own binary, against the kit's configuration.
foreach(example IN LISTS FAULTHEX_SCENARIO_EXAMPLES)
  execute_process(
    COMMAND "${faulthex}" scenario validate "${examples}/${example}"
            --config "${examples}/${FAULTHEX_SCENARIO_CONFIG_EXAMPLE}"
    WORKING_DIRECTORY "${WORK}/cwd" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc STREQUAL "0" OR NOT out MATCHES "valid \\(")
    message(FATAL_ERROR "the extracted kit's `faulthex scenario validate ${example}` exited with ${rc}:\n${out}${err}")
  endif()
endforeach()
message(STATUS "extracted faulthex scenario validate: ${example_count} examples valid")

# 3. One scenario end to end, from the archive. The configuration is the
# driver's (a free loopback port); the scenario, binary and dictionary are
# the kit's.
set(config "${WORK}/cwd/serve scenario.json")
execute_process(COMMAND "${DRIVER}" config "${config}" --profile scenario RESULT_VARIABLE rc)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "the driver could not write a configuration (${rc})")
endif()
set(run "${WORK}/cwd/scenario run")
execute_process(
  COMMAND "${faulthex}" serve --config "${config}" --scenario "${examples}/${FAULTHEX_SCENARIO_E2E_EXAMPLE}"
          --out "${run}"
  COMMAND "${DRIVER}" drive --scenario scenario-partial-fill --run "${run}" --work "${WORK}/cwd/initiator"
          --dictionary "${dictionary}"
  RESULTS_VARIABLE exit_codes OUTPUT_VARIABLE out ERROR_VARIABLE err
  WORKING_DIRECTORY "${WORK}/cwd" TIMEOUT 180)
if(NOT exit_codes STREQUAL "0;0" OR NOT out MATCHES "(^|\n)DRIVER PASS\r?(\n|$)")
  message(STATUS "driver output:\n${out}")
  message(STATUS "stderr:\n${err}")
  message(FATAL_ERROR "the extracted kit's scenario run: expected exit codes 0;0 and DRIVER PASS, got ${exit_codes}")
endif()
file(READ "${run}/summary.json" summary)
string(JSON status GET "${summary}" "status")
string(JSON scenario_sha GET "${summary}" "scenario" "sha256")
file(SHA256 "${examples}/${FAULTHEX_SCENARIO_E2E_EXAMPLE}" file_sha)
if(NOT status STREQUAL "pass" OR NOT scenario_sha STREQUAL file_sha)
  message(FATAL_ERROR "summary.json: status '${status}', scenario sha256 '${scenario_sha}' (the file's: ${file_sha})")
endif()
message(STATUS "extracted kit: ${FAULTHEX_SCENARIO_E2E_EXAMPLE} ran end to end: PASS, exit codes 0;0")

# 3b. The interactive lifecycle (M1.2), from the archive: the initiator
# reacts to the partial fill with a cancel request.
set(run "${WORK}/cwd/interactive run")
execute_process(
  COMMAND "${faulthex}" serve --config "${config}" --scenario "${examples}/${FAULTHEX_SCENARIO_INTERACTIVE_E2E_EXAMPLE}"
          --out "${run}"
  COMMAND "${DRIVER}" drive --scenario scenario-client-cancel --run "${run}" --work "${WORK}/cwd/interactive initiator"
          --dictionary "${dictionary}"
  RESULTS_VARIABLE exit_codes OUTPUT_VARIABLE out ERROR_VARIABLE err
  WORKING_DIRECTORY "${WORK}/cwd" TIMEOUT 180)
if(NOT exit_codes STREQUAL "0;0" OR NOT out MATCHES "(^|\n)DRIVER PASS\r?(\n|$)")
  message(STATUS "driver output:\n${out}")
  message(STATUS "stderr:\n${err}")
  message(FATAL_ERROR "the extracted kit's interactive run: expected exit codes 0;0 and DRIVER PASS, got ${exit_codes}")
endif()
message(STATUS "extracted kit: ${FAULTHEX_SCENARIO_INTERACTIVE_E2E_EXAMPLE} ran end to end: PASS, exit codes 0;0")

# 4. Negative control: without one required example the check must fail.
set(broken "${WORK}/without one example")
file(COPY "${kit}/" DESTINATION "${broken}")
file(REMOVE "${broken}/share/doc/faulthex/examples/scenarios/${FAULTHEX_SCENARIO_E2E_EXAMPLE}")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -DMODE=check_examples "-DKIT_DOC=${broken}/share/doc/faulthex"
          "-DSOURCE_DIR=${SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_FILE}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(rc STREQUAL "0" OR NOT err MATCHES "missing: examples/scenarios/${FAULTHEX_SCENARIO_E2E_EXAMPLE}")
  message(FATAL_ERROR "negative control: a kit without ${FAULTHEX_SCENARIO_E2E_EXAMPLE} was not refused "
                      "(${rc}):\n${out}${err}")
endif()
message(STATUS "negative control: a kit without ${FAULTHEX_SCENARIO_E2E_EXAMPLE} is refused")
