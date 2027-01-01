include(Catch)

add_executable(faulthex_unit_tests
  test_smoke.cpp
  test_framer.cpp
  test_fault.cpp
  test_model.cpp
  test_journal.cpp
  test_oracle.cpp
  test_checks.cpp
  test_properties.cpp
  test_filled.cpp
  test_fix44_mapping.cpp
  test_serve_config.cpp
  test_serve_profile.cpp
  test_order_read.cpp
  test_evidence_text.cpp
  test_identity.cpp
  test_lifecycle.cpp
  test_refusal.cpp
  test_sequence_policy.cpp
  test_event_queue.cpp
  test_book.cpp
  test_report_check.cpp
  test_scenario.cpp
  test_scenario_replay.cpp
  test_scenario_tif.cpp
  test_request_routing.cpp
  test_book_requests.cpp
  test_session_evidence.cpp
)
faulthex_add_target_defaults(faulthex_unit_tests)

# test_oracle.cpp reaches into src/ on purpose: the rejection oracle is an
# internal of the experiment module, and testing it through the CLI is exactly
# what deviation C12 says cannot be done.
target_include_directories(faulthex_unit_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
# The serve tests read the shipped example configuration from the source tree.
target_compile_definitions(faulthex_unit_tests PRIVATE FAULTHEX_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
# The dictionary the build staged, for the tests that load it directly, and
# the product version to compare the embedded one with. Test-only: the
# product binary carries neither path.
target_compile_definitions(faulthex_unit_tests PRIVATE
  FAULTHEX_FIX44_DICTIONARY="${FAULTHEX_FIX44_XML}"
  FAULTHEX_EXPECTED_VERSION="${FAULTHEX_VERSION}"
)
target_link_libraries(faulthex_unit_tests PRIVATE
  faulthex::build_info
  faulthex::wire
  faulthex::chaos
  faulthex::model
  faulthex::trace
  faulthex::experiment
  faulthex::fixtures
  faulthex::serve
  faulthex::quickfix
  Catch2::Catch2WithMain
)

catch_discover_tests(faulthex_unit_tests
  TEST_PREFIX "unit."
  PROPERTIES TIMEOUT 60
)
