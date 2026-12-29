# Module boundary: `serve` is the broker-only mode for an external initiator.
# It reuses the domain (`model`), the QuickFIX endpoint (`fixtures`), the
# journal (`trace`) and build provenance; it owns no ledger of its own and
# never creates a client, a client ledger or a relay.
add_library(faulthex_serve STATIC
  evidence_text.cpp
  identity.cpp
  lifecycle.cpp
  refusal.cpp
  profile.cpp
  config.cpp
  run_support.cpp
  endpoint.cpp
  runner.cpp
  scenario.cpp
  request_routing.cpp
  scenario_run.cpp
  replay.cpp
  report_check.cpp
  sha256.cpp
)
add_library(faulthex::serve ALIAS faulthex_serve)
faulthex_add_target_defaults(faulthex_serve)

# trace is public: ServeOptions carries the journal's limits.
target_link_libraries(faulthex_serve PUBLIC
  faulthex::public_headers
  faulthex::model
  faulthex::trace
)
target_link_libraries(faulthex_serve PRIVATE
  faulthex::fixtures
  faulthex::experiment
  faulthex::build_info
  nlohmann_json::nlohmann_json
)
# The verdict classification (experiment::classify) is the experiment
# module's own, and is reused rather than restated: ERROR outranks FAIL here
# exactly as it does in the demo.
target_include_directories(faulthex_serve PRIVATE "${PROJECT_SOURCE_DIR}/src")
