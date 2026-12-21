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

faulthex_add_cli_test(cli.version 0 --version)
faulthex_add_cli_test(cli.help    0 --help)
faulthex_add_cli_test(cli.usage.unknown_option 64 --nonsense)
faulthex_add_cli_test(cli.usage.unimplemented_subcommand 64 demo baseline)
faulthex_add_cli_test(cli.usage.no_arguments 64)

# Output content, separate from the exit code.
add_test(NAME cli.version_reports_pins COMMAND faulthex --version)
set_tests_properties(cli.version_reports_pins PROPERTIES
  PASS_REGULAR_EXPRESSION "quickfix       2ce8a60667d95a55cdc57a210f165e19cb757126"
  TIMEOUT 30
)
