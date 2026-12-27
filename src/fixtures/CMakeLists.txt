# Module boundary (spec section 4.1): `fixtures` owns the QuickFIX endpoints
# and the translation between FIX messages and the domain. It depends on
# `model` and on QuickFIX, and deliberately not on `wire`: these fixtures must
# not be able to reach the relay except by sending bytes through it.
add_library(faulthex_fixtures STATIC
  run_directory.cpp
  ephemeral_port.cpp
  listen.cpp
  session_config.cpp
  fix44_mapping.cpp
  engine.cpp
  sequence_policy.cpp
  event_queue.cpp
)
add_library(faulthex::fixtures ALIAS faulthex_fixtures)
faulthex_add_target_defaults(faulthex_fixtures)

target_link_libraries(faulthex_fixtures PUBLIC
  faulthex::public_headers
  faulthex::model
  faulthex::quickfix
)
target_link_libraries(faulthex_fixtures PRIVATE faulthex::asio)
