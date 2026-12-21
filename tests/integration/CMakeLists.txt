# Integration tests drive real loopback TCP sockets. There is deliberately no
# in-memory transport substitute: partial writes, coalesced reads, backpressure
# against a stalled reader, EOF and half-close only exist on a real socket.
include(Catch)

add_executable(faulthex_integration_tests test_proxy.cpp)
faulthex_add_target_defaults(faulthex_integration_tests)
target_include_directories(faulthex_integration_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(faulthex_integration_tests PRIVATE
  faulthex::wire
  faulthex::chaos
  faulthex::asio
  Catch2::Catch2WithMain
)

# Timeouts scale with FAULTHEX_TIMEOUT_SCALE so sanitizer runs do not go flaky.
math(EXPR _faulthex_integration_timeout "60 * ${FAULTHEX_TIMEOUT_SCALE}")
catch_discover_tests(faulthex_integration_tests
  TEST_PREFIX "integration."
  PROPERTIES TIMEOUT ${_faulthex_integration_timeout} RUN_SERIAL TRUE
)
