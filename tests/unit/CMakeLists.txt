include(Catch)

add_executable(fixlab_unit_tests test_smoke.cpp)
fixlab_add_target_defaults(fixlab_unit_tests)
target_link_libraries(fixlab_unit_tests PRIVATE
  fixlab::build_info
  fixlab::quickfix
  Catch2::Catch2WithMain
)

catch_discover_tests(fixlab_unit_tests
  TEST_PREFIX "unit."
  PROPERTIES TIMEOUT 60
)
