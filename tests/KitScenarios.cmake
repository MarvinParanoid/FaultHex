# F-M24: the scenario profile checked from the distribution archive, after
# kit.package made it (Release builds only, as kit.package). Kept in its own
# file, included at the end of tests/CMakeLists.txt.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  set_property(TEST kit.package APPEND PROPERTY FIXTURES_SETUP faulthex_package)
  # Extracted outside the build tree and the sources.
  if(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{TEMP}" _faulthex_temp)
  elseif(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{TMPDIR}" _faulthex_temp)
  else()
    set(_faulthex_temp "/tmp")
  endif()
  string(SHA256 _faulthex_build_id "${PROJECT_BINARY_DIR}")
  string(SUBSTRING "${_faulthex_build_id}" 0 12 _faulthex_build_id)
  add_test(NAME kit.package.scenarios COMMAND ${CMAKE_COMMAND}
    "-DPACKAGE_DIR=${FAULTHEX_CLI_RUNS}/kit package"
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DDRIVER=$<TARGET_FILE:faulthex_serve_driver>
    "-DWORK=${_faulthex_temp}/faulthex kit scenarios ${_faulthex_build_id}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexKitScenarios.cmake"
  )
  set_tests_properties(kit.package.scenarios PROPERTIES
    TIMEOUT 300 RUN_SERIAL TRUE FIXTURES_REQUIRED faulthex_package)
endif()

# The list against the sources, in every configuration: a scenario example
# added to examples/scenarios/ and not to cmake/FaultHexScenarioExamples.cmake
# (and so not to the kit) fails here, without a Release build.
add_test(NAME kit.scenario_examples_listed COMMAND ${CMAKE_COMMAND}
  -DMODE=check_list -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexKitScenarios.cmake"
)
set_tests_properties(kit.scenario_examples_listed PROPERTIES TIMEOUT 30)
