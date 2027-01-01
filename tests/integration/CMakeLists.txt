# Integration tests drive real loopback TCP sockets. There is deliberately no
# in-memory transport substitute: partial writes, coalesced reads, backpressure
# against a stalled reader, EOF and half-close only exist on a real socket.
include(Catch)

add_executable(faulthex_integration_tests
  test_proxy.cpp
  test_baseline.cpp
  test_recovery.cpp
  test_duplicate.cpp
  test_journal_observer.cpp
  test_artifacts.cpp
  test_listeners.cpp
  test_resources.cpp
  test_serve_session.cpp
  test_serve_runner.cpp
  test_serve_sequence.cpp
  test_serve_journal.cpp
  test_serve_scenario.cpp
  test_serve_interactive.cpp
  test_serve_request_identity.cpp
  test_serve_time_in_force.cpp
  test_serve_replay.cpp
  test_replay_engine.cpp
  test_serve_endpoint.cpp
  test_wakeup.cpp
)
faulthex_add_target_defaults(faulthex_integration_tests)
target_include_directories(faulthex_integration_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
# test_serve_endpoint.cpp reaches into src/: how a run becomes ready is
# internal to the serve module, and its failures cannot be provoked from
# outside at a chosen moment.
target_include_directories(faulthex_integration_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")

# The experiments run against the stock FIX 4.4 dictionary the build stages.
# Validation is never switched off to make a test pass.
target_compile_definitions(faulthex_integration_tests PRIVATE
  FAULTHEX_FIX44_DICTIONARY="${FAULTHEX_FIX44_XML}"
  # The scenario examples are run as shipped.
  FAULTHEX_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
target_link_libraries(faulthex_integration_tests PRIVATE
  faulthex::wire
  faulthex::fixtures
  faulthex::chaos
  faulthex::trace
  faulthex::experiment
  faulthex::serve
  faulthex::asio
  Catch2::Catch2WithMain
)

# The other end of `faulthex serve` as a separate process, for the CLI
# end-to-end tests in tests/CMakeLists.txt. Test-only; never installed.
add_executable(faulthex_serve_driver serve_driver.cpp)
# The driver takes the run's paths from its narrow argv as faulthex does, so it
# runs in the same UTF-8 code page: on a host whose legacy code page cannot hold
# a Unicode run directory (cli.serve.e2e.unicode) it would otherwise turn the
# path into '?' and fail before faulthex is tested at all.
if(WIN32)
  target_sources(faulthex_serve_driver PRIVATE "${PROJECT_SOURCE_DIR}/src/cli/faulthex.manifest")
endif()
faulthex_add_target_defaults(faulthex_serve_driver)
target_include_directories(faulthex_serve_driver PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(faulthex_serve_driver PRIVATE
  faulthex::fixtures
  faulthex::model
  nlohmann_json::nlohmann_json
)

# Timeouts scale with FAULTHEX_TIMEOUT_SCALE so sanitizer runs do not go flaky.
math(EXPR _faulthex_integration_timeout "60 * ${FAULTHEX_TIMEOUT_SCALE}")
catch_discover_tests(faulthex_integration_tests
  TEST_PREFIX "integration."
  PROPERTIES TIMEOUT ${_faulthex_integration_timeout} RUN_SERIAL TRUE
)
