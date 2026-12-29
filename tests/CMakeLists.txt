add_subdirectory(unit)
add_subdirectory(integration)

# Test binaries live in tests/unit and tests/integration, and find the
# dictionary as the product does: share/faulthex/FIX44.xml under the
# directory above their own. The build stages it there, as it does beside
# src/ for the faulthex binary.
configure_file("${FAULTHEX_FIX44_XML}" "${CMAKE_CURRENT_BINARY_DIR}/share/faulthex/FIX44.xml" COPYONLY)

# CLI contract checks run against the real binary, not a library call, so the
# exit-code mapping is verified end to end. Exact codes are asserted -- never
# WILL_FAIL, which would accept a crash as a pass.
function(faulthex_add_cli_test name expected_exit)
  add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
    -DFAULTHEX_EXPECT_EXIT=${expected_exit}
    "-DFAULTHEX_COMMAND=$<TARGET_FILE:faulthex>;${ARGN}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
  )
  set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

# A real experiment run: the binary, a real relay, two real QuickFIX engines.
# The exit code AND the status in summary.json are both asserted, because the
# terminal and the artifact disagreeing is itself a defect.
set(FAULTHEX_CLI_RUNS "${CMAKE_CURRENT_BINARY_DIR}/cli-runs")
function(faulthex_add_demo_test name expected_exit expected_status)
  set(run_dir "${FAULTHEX_CLI_RUNS}/${name}")
  add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
    -DFAULTHEX_EXPECT_EXIT=${expected_exit}
    -DFAULTHEX_EXPECT_STATUS=${expected_status}
    -DFAULTHEX_CLEAN_DIR=${run_dir}
    "-DFAULTHEX_COMMAND=$<TARGET_FILE:faulthex>;demo;${ARGN};--out;${run_dir}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
  )
  math(EXPR _faulthex_demo_timeout "120 * ${FAULTHEX_TIMEOUT_SCALE}")
  set_tests_properties(${name} PROPERTIES TIMEOUT ${_faulthex_demo_timeout} RUN_SERIAL TRUE)
endfunction()

faulthex_add_cli_test(cli.version 0 --version)
faulthex_add_cli_test(cli.help    0 --help)
faulthex_add_cli_test(cli.usage.unknown_option 64 --nonsense)
faulthex_add_cli_test(cli.usage.no_arguments 64)

# --out is mandatory: a run that writes nowhere leaves nothing to audit.
faulthex_add_cli_test(cli.usage.missing_out 64 demo baseline)
faulthex_add_cli_test(cli.usage.unknown_scenario 64 demo nonsense --out ${CMAKE_CURRENT_BINARY_DIR}/unused)
faulthex_add_cli_test(cli.usage.unknown_client 64 demo duplicate --client sideways --out ${CMAKE_CURRENT_BINARY_DIR}/unused)
faulthex_add_cli_test(cli.usage.bad_timeout 64 demo baseline --timeout soon --out ${CMAKE_CURRENT_BINARY_DIR}/unused)
faulthex_add_cli_test(cli.usage.missing_value 64 demo baseline --out)
# The buggy client differs only in business deduplication, which only the
# duplicate scenario exercises. Offering it elsewhere would be a knob that
# silently changes nothing.
faulthex_add_cli_test(cli.usage.buggy_outside_duplicate 64 demo recovery --client buggy --out ${CMAKE_CURRENT_BINARY_DIR}/unused)
# Refusing a directory that already holds something: overwriting a previous
# run would destroy the evidence this tool exists to produce.
faulthex_add_cli_test(cli.usage.non_empty_out 64 demo baseline --out ${PROJECT_SOURCE_DIR})

# Real runs of the three scenarios, end to end.
faulthex_add_demo_test(cli.demo.baseline 0 pass baseline)
faulthex_add_demo_test(cli.demo.duplicate.healthy 0 pass duplicate --client healthy)
# The negative control. A business-invariant violation is exit 1, never 2:
# "the client is wrong" and "we could not tell" are different answers.
faulthex_add_demo_test(cli.demo.duplicate.buggy 1 fail duplicate --client buggy)
faulthex_add_demo_test(cli.demo.recovery 0 pass recovery)

# Artifacts that cannot be written are an ERROR. There is a regular file where
# the run directory's parent would have to be, so creating it fails for any
# user -- no disk is filled and no permission trick is involved.
add_test(NAME cli.error.unwritable_artifacts COMMAND ${CMAKE_COMMAND}
  -DFAULTHEX_EXPECT_EXIT=2
  "-DFAULTHEX_COMMAND=$<TARGET_FILE:faulthex>;demo;baseline;--out;${CMAKE_CURRENT_BINARY_DIR}/cli-blocker/run"
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
)
set_tests_properties(cli.error.unwritable_artifacts PROPERTIES TIMEOUT 60)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cli-blocker" "not a directory\n")

# A deadline too short to recover in is an ERROR, not a PASS and not a FAIL.
# Missing evidence never becomes a verdict.
add_test(NAME cli.error.deadline_is_not_a_verdict COMMAND ${CMAKE_COMMAND}
  -DFAULTHEX_EXPECT_EXIT=2
  -DFAULTHEX_EXPECT_STATUS=error
  -DFAULTHEX_CLEAN_DIR=${FAULTHEX_CLI_RUNS}/deadline
  "-DFAULTHEX_COMMAND=$<TARGET_FILE:faulthex>;demo;recovery;--timeout;1;--out;${FAULTHEX_CLI_RUNS}/deadline"
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
)
set_tests_properties(cli.error.deadline_is_not_a_verdict PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

# `faulthex serve`: the command-line and configuration contract. Every refusal
# here is 64 and happens before anything listens; the message names what was
# wrong, so each test also asserts the message. A run that would listen is
# not started from here: the serve runs are in the integration tests, on
# ephemeral ports.
function(faulthex_add_serve_usage_test name expected_output)
  add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
    -DFAULTHEX_EXPECT_EXIT=64
    "-DFAULTHEX_EXPECT_OUTPUT=${expected_output}"
    "-DFAULTHEX_COMMAND=$<TARGET_FILE:faulthex>;serve;${ARGN}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
  )
  set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

set(FAULTHEX_SERVE_EXAMPLE "${PROJECT_SOURCE_DIR}/examples/serve/new-then-fill.json")
set(FAULTHEX_SERVE_BAD "${CMAKE_CURRENT_SOURCE_DIR}/data/serve")
set(FAULTHEX_SERVE_UNUSED "${CMAKE_CURRENT_BINARY_DIR}/serve-unused")

faulthex_add_cli_test(cli.serve.help 0 serve --help)
faulthex_add_serve_usage_test(cli.serve.usage.no_arguments "--config FILE is required")
faulthex_add_serve_usage_test(cli.serve.usage.missing_out "--out DIR is required"
  --config ${FAULTHEX_SERVE_EXAMPLE})
faulthex_add_serve_usage_test(cli.serve.usage.missing_value "--out needs a value"
  --config ${FAULTHEX_SERVE_EXAMPLE} --out)
faulthex_add_serve_usage_test(cli.serve.usage.duplicate_option "--config given twice"
  --config ${FAULTHEX_SERVE_EXAMPLE} --config ${FAULTHEX_SERVE_EXAMPLE} --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.usage.unknown_option "unrecognised option '--port'"
  --config ${FAULTHEX_SERVE_EXAMPLE} --out ${FAULTHEX_SERVE_UNUSED} --port 1)
faulthex_add_serve_usage_test(cli.serve.config.missing_file "not a readable file"
  --config ${FAULTHEX_SERVE_BAD}/does-not-exist.json --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.config.malformed "not valid JSON \\(syntax error at byte"
  --config ${FAULTHEX_SERVE_BAD}/malformed.json --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.config.invalid_port "session.listen_port must be between 0 and 65535"
  --config ${FAULTHEX_SERVE_BAD}/invalid-port.json --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.config.unknown_key "session.password is not a known parameter"
  --config ${FAULTHEX_SERVE_BAD}/unknown-key.json --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.config.unknown_profile "profile.name"
  --config ${FAULTHEX_SERVE_BAD}/unknown-profile.json --out ${FAULTHEX_SERVE_UNUSED})
faulthex_add_serve_usage_test(cli.serve.config.number_for_decimal "profile.fill_price must be a string"
  --config ${FAULTHEX_SERVE_BAD}/number-price.json --out ${FAULTHEX_SERVE_UNUSED})
# A previous run's directory is never reused, and a path that cannot be a
# directory is refused -- both before anything listens.
faulthex_add_serve_usage_test(cli.serve.out.non_empty "already exists and is not empty"
  --config ${FAULTHEX_SERVE_EXAMPLE} --out ${PROJECT_SOURCE_DIR})
faulthex_add_serve_usage_test(cli.serve.out.below_a_file "cannot create"
  --config ${FAULTHEX_SERVE_EXAMPLE} --out ${CMAKE_CURRENT_BINARY_DIR}/cli-blocker/serve)

# The real CLI binary as its own process, against a synthetic initiator in a
# second process that reads serve's terminal output through a pipe, applies
# the reports to its own ClientLedger and checks the artifacts against it.
# Paths with spaces on purpose. These close B-12.
foreach(scenario market limit second persistent-reset refused session-only sequence-mismatch session-only-mismatch resend-first)
  add_test(NAME cli.serve.e2e.${scenario} COMMAND ${CMAKE_COMMAND}
    -DFAULTHEX=$<TARGET_FILE:faulthex>
    -DDRIVER=$<TARGET_FILE:faulthex_serve_driver>
    -DDICTIONARY=${FAULTHEX_FIX44_XML}
    -DSCENARIO=${scenario}
    "-DRUN_ROOT=${FAULTHEX_CLI_RUNS}/serve e2e ${scenario}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexServeE2E.cmake"
  )
  math(EXPR _faulthex_serve_e2e_timeout "200 * ${FAULTHEX_TIMEOUT_SCALE}")
  set_tests_properties(cli.serve.e2e.${scenario} PROPERTIES
    TIMEOUT ${_faulthex_serve_e2e_timeout} RUN_SERIAL TRUE)
endforeach()

# The same, with --config and --out relative to another working directory.
add_test(NAME cli.serve.e2e.relative-out COMMAND ${CMAKE_COMMAND}
  -DFAULTHEX=$<TARGET_FILE:faulthex>
  -DDRIVER=$<TARGET_FILE:faulthex_serve_driver>
  -DDICTIONARY=${FAULTHEX_FIX44_XML}
  -DSCENARIO=market
  -DOUT_MODE=relative
  "-DRUN_ROOT=${FAULTHEX_CLI_RUNS}/serve e2e relative-out"
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexServeE2E.cmake"
)
set_tests_properties(cli.serve.e2e.relative-out PROPERTIES
  TIMEOUT ${_faulthex_serve_e2e_timeout} RUN_SERIAL TRUE)

# The installed kit (P1.1.1 Stage F): staged with `cmake --install` into a
# prefix outside the source tree, then driven as its own process with the
# kit's dictionary, from another working directory. The driver is the same
# independent initiator; only faulthex comes from the kit.
set(FAULTHEX_KIT "${FAULTHEX_CLI_RUNS}/installed kit")
add_test(NAME cli.serve.kit.stage COMMAND ${CMAKE_COMMAND}
  -DBUILD_DIR=${PROJECT_BINARY_DIR}
  "-DPREFIX=${FAULTHEX_KIT}"
  -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
  -DBINDIR=${CMAKE_INSTALL_BINDIR}
  -DDATADIR=${CMAKE_INSTALL_DATADIR}
  -DDOCDIR=${CMAKE_INSTALL_DOCDIR}
  -DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexStageKit.cmake"
)
set_tests_properties(cli.serve.kit.stage PROPERTIES TIMEOUT 120 FIXTURES_SETUP faulthex_kit RUN_SERIAL TRUE)
set(_faulthex_kit_bin "${FAULTHEX_KIT}/${CMAKE_INSTALL_BINDIR}/faulthex${CMAKE_EXECUTABLE_SUFFIX}")
set(_faulthex_kit_dictionary "${FAULTHEX_KIT}/${CMAKE_INSTALL_DATADIR}/faulthex/FIX44.xml")
foreach(case "market;absolute" "refused;relative" "session-only;relative" "sequence-mismatch;relative")
  list(GET case 0 scenario)
  list(GET case 1 mode)
  add_test(NAME cli.serve.kit.e2e.${scenario} COMMAND ${CMAKE_COMMAND}
    "-DFAULTHEX=${_faulthex_kit_bin}"
    -DDRIVER=$<TARGET_FILE:faulthex_serve_driver>
    "-DDICTIONARY=${_faulthex_kit_dictionary}"
    -DSCENARIO=${scenario}
    -DOUT_MODE=${mode}
    "-DRUN_ROOT=${FAULTHEX_CLI_RUNS}/kit e2e ${scenario}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexServeE2E.cmake"
  )
  set_tests_properties(cli.serve.kit.e2e.${scenario} PROPERTIES
    TIMEOUT ${_faulthex_serve_e2e_timeout} RUN_SERIAL TRUE FIXTURES_REQUIRED faulthex_kit)
endforeach()
add_test(NAME cli.serve.kit.config.invalid COMMAND ${CMAKE_COMMAND}
  -DFAULTHEX_EXPECT_EXIT=64
  "-DFAULTHEX_EXPECT_OUTPUT=session-only"
  "-DFAULTHEX_COMMAND=${_faulthex_kit_bin};serve;--config;${FAULTHEX_SERVE_BAD}/unknown-profile.json;--out;${FAULTHEX_SERVE_UNUSED}"
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexExpectExit.cmake"
)
set_tests_properties(cli.serve.kit.config.invalid PROPERTIES TIMEOUT 30 FIXTURES_REQUIRED faulthex_kit)

# The staged kit moved elsewhere, run from an unrelated directory with a
# decoy dictionary in it; and a copy without its dictionary (F-W-07).
if(MSVC AND CMAKE_CXX_FLAGS MATCHES "fsanitize")
  set(_faulthex_minimal_path OFF) # the ASan runtime DLL is found through PATH
else()
  set(_faulthex_minimal_path ON)
endif()
add_test(NAME cli.serve.kit.relocated COMMAND ${CMAKE_COMMAND}
  "-DKIT=${FAULTHEX_KIT}"
  "-DWORK=${FAULTHEX_CLI_RUNS}/kit relocated"
  -DBINDIR=${CMAKE_INSTALL_BINDIR}
  -DDATADIR=${CMAKE_INSTALL_DATADIR}
  -DDOCDIR=${CMAKE_INSTALL_DOCDIR}
  -DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}
  -DBUILD_DIR=${PROJECT_BINARY_DIR}
  -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
  -DMINIMAL_PATH=${_faulthex_minimal_path}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexKitRelocation.cmake"
)
set_tests_properties(cli.serve.kit.relocated PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE FIXTURES_REQUIRED faulthex_kit)

# The staged kit and its runs under Unicode paths no single legacy Windows
# code page can hold (REL-W-01).
add_test(NAME cli.unicode_paths COMMAND ${CMAKE_COMMAND}
  "-DKIT=${FAULTHEX_KIT}"
  "-DWORK=${FAULTHEX_CLI_RUNS}/unicode paths"
  -DBINDIR=${CMAKE_INSTALL_BINDIR}
  -DDATADIR=${CMAKE_INSTALL_DATADIR}
  -DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexUnicodePaths.cmake"
)
set_tests_properties(cli.unicode_paths PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE FIXTURES_REQUIRED faulthex_kit)
add_test(NAME cli.serve.e2e.unicode COMMAND ${CMAKE_COMMAND}
  -DFAULTHEX=$<TARGET_FILE:faulthex>
  -DDRIVER=$<TARGET_FILE:faulthex_serve_driver>
  -DDICTIONARY=${FAULTHEX_FIX44_XML}
  -DSCENARIO=market
  "-DRUN_ROOT=${FAULTHEX_CLI_RUNS}/serve e2e Müller Тест 東京 😀"
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexServeE2E.cmake"
)
set_tests_properties(cli.serve.e2e.unicode PROPERTIES
  TIMEOUT ${_faulthex_serve_e2e_timeout} RUN_SERIAL TRUE)

# The distribution kit, made as a user makes it (docs/building.md), from a
# Release build only: install, content and path checks, archive, checksums,
# then the extracted kit's --version and baseline demo. Revision and time
# are fixed here so that the test needs no git checkout.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  add_test(NAME kit.package COMMAND ${CMAKE_COMMAND}
    -DBUILD_DIR=${PROJECT_BINARY_DIR}
    "-DOUTPUT_DIR=${FAULTHEX_CLI_RUNS}/kit package"
    -DSOURCE_REVISION=ctest
    -DSOURCE_DATE_EPOCH=0
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexPackage.cmake"
  )
  set_tests_properties(kit.package PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
  # The ZIP form too, which only Windows ships: it depends on the CMake version.
  if(NOT WIN32)
    add_test(NAME kit.package.zip COMMAND ${CMAKE_COMMAND}
      -DBUILD_DIR=${PROJECT_BINARY_DIR}
      "-DOUTPUT_DIR=${FAULTHEX_CLI_RUNS}/kit package zip"
      -DFORMAT=zip
      -DSOURCE_REVISION=ctest
      -DSOURCE_DATE_EPOCH=0
      -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexPackage.cmake"
    )
    set_tests_properties(kit.package.zip PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
  endif()
  # Packaging refuses a wrong, changed or incomplete build, and a failed run
  # does not touch an archive made earlier.
  add_test(NAME kit.check.provenance COMMAND ${CMAKE_COMMAND}
    -DBUILD_DIR=${PROJECT_BINARY_DIR}
    "-DWORK=${FAULTHEX_CLI_RUNS}/kit check provenance"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/packaging/provenance.cmake"
  )
  set_tests_properties(kit.check.provenance PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
endif()

# The checks behind the kits, in every configuration: each one accepts a good
# input and refuses every damaged one.
foreach(check release_checksums kit_docs build_info source_revision windows_imports)
  add_test(NAME kit.check.${check} COMMAND ${CMAKE_COMMAND}
    "-DWORK=${FAULTHEX_CLI_RUNS}/kit check ${check}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/packaging/${check}.cmake"
  )
  set_tests_properties(kit.check.${check} PROPERTIES TIMEOUT 120)
endforeach()
# What this configuration would write into a kit's BUILD-INFO.txt.
add_test(NAME kit.build_info COMMAND ${CMAKE_COMMAND}
  "-DTEMPLATE=${PROJECT_BINARY_DIR}/BUILD-INFO.txt.in"
  -DDICTIONARY=${FAULTHEX_FIX44_XML}
  "-DWORK=${FAULTHEX_CLI_RUNS}/kit build info"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/packaging/configured_build_info.cmake"
)
set_tests_properties(kit.build_info PROPERTIES TIMEOUT 30)

# No build-tree or source-tree path to the dictionary inside the binary.
add_test(NAME cli.binary_has_no_build_tree_dictionary COMMAND ${CMAKE_COMMAND}
  -DBINARY=$<TARGET_FILE:faulthex>
  -DBUILD_DIR=${PROJECT_BINARY_DIR}
  -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexNoBuildPaths.cmake"
)
set_tests_properties(cli.binary_has_no_build_tree_dictionary PROPERTIES TIMEOUT 60)

# Output content, separate from the exit code.
string(REPLACE "." "\\." _faulthex_version_regex "${FAULTHEX_VERSION}")
add_test(NAME cli.version_reports_version COMMAND faulthex --version)
set_tests_properties(cli.version_reports_version PROPERTIES
  PASS_REGULAR_EXPRESSION "^faulthex ${_faulthex_version_regex}\n"
  TIMEOUT 30
)

add_test(NAME cli.version_reports_revision COMMAND faulthex --version)
set_tests_properties(cli.version_reports_revision PROPERTIES
  PASS_REGULAR_EXPRESSION "\n  revision       ([0-9a-f]+(-modified)?|unknown)\n  platform       ${FAULTHEX_TARGET_OS}-${FAULTHEX_TARGET_ARCH}\n"
  TIMEOUT 30
)

add_test(NAME docs.version_consistent COMMAND ${CMAKE_COMMAND}
  -DVERSION=${FAULTHEX_VERSION}
  -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
  -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexVersionConsistency.cmake"
)
set_tests_properties(docs.version_consistent PROPERTIES TIMEOUT 30)

add_test(NAME cli.version_reports_pins COMMAND faulthex --version)
set_tests_properties(cli.version_reports_pins PROPERTIES
  PASS_REGULAR_EXPRESSION "quickfix       2ce8a60667d95a55cdc57a210f165e19cb757126"
  TIMEOUT 30
)

add_test(NAME cli.version_reports_patch_stack COMMAND faulthex --version)
set_tests_properties(cli.version_reports_patch_stack PROPERTIES
  PASS_REGULAR_EXPRESSION "quickfix patch ${FAULTHEX_QUICKFIX_PATCH_RANGE} \\(${FAULTHEX_QUICKFIX_PATCH_COUNT} patches, stack ${FAULTHEX_QUICKFIX_PATCH_STACK_SHA256}\\)"
  TIMEOUT 30
)

# F-M24 (M1.1): the scenario examples, checked from the archive.
include("${CMAKE_CURRENT_SOURCE_DIR}/KitScenarios.cmake")
