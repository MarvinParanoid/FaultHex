add_subdirectory(unit)
add_subdirectory(integration)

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

# Output content, separate from the exit code.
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
