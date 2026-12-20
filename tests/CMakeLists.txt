add_subdirectory(unit)

# CLI contract checks run against the real binary, not a library call, so the
# exit-code mapping is verified end to end. Exact codes are asserted -- never
# WILL_FAIL, which would accept a crash as a pass.
function(fixlab_add_cli_test name expected_exit)
  add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
    -DFIXLAB_EXPECT_EXIT=${expected_exit}
    "-DFIXLAB_COMMAND=$<TARGET_FILE:fixlab>;${ARGN}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FixlabExpectExit.cmake"
  )
  set_tests_properties(${name} PROPERTIES TIMEOUT 30)
endfunction()

fixlab_add_cli_test(cli.version 0 --version)
fixlab_add_cli_test(cli.help    0 --help)
fixlab_add_cli_test(cli.usage.unknown_option 64 --nonsense)
fixlab_add_cli_test(cli.usage.unimplemented_subcommand 64 demo baseline)
fixlab_add_cli_test(cli.usage.no_arguments 64)

# Output content, separate from the exit code.
add_test(NAME cli.version_reports_pins COMMAND fixlab --version)
set_tests_properties(cli.version_reports_pins PROPERTIES
  PASS_REGULAR_EXPRESSION "quickfix       2ce8a60667d95a55cdc57a210f165e19cb757126"
  TIMEOUT 30
)
