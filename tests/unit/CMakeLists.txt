include(Catch)

add_executable(faulthex_unit_tests
  test_smoke.cpp
  test_framer.cpp
  test_fault.cpp
  test_model.cpp
  test_journal.cpp
)
faulthex_add_target_defaults(faulthex_unit_tests)
target_link_libraries(faulthex_unit_tests PRIVATE
  faulthex::build_info
  faulthex::wire
  faulthex::chaos
  faulthex::model
  faulthex::trace
  faulthex::quickfix
  Catch2::Catch2WithMain
)

catch_discover_tests(faulthex_unit_tests
  TEST_PREFIX "unit."
  PROPERTIES TIMEOUT 60
)
