# Module boundary (spec section 4.1): `experiment` is the only module that
# knows about all the others. It composes the fixtures, the relay, the chaos
# engine and the journal into one scenario and decides what the result means.
# Nothing depends on it except the CLI.
add_library(faulthex_experiment STATIC
  runner.cpp
  checks.cpp
  evidence.cpp
)
add_library(faulthex::experiment ALIAS faulthex_experiment)
faulthex_add_target_defaults(faulthex_experiment)

target_link_libraries(faulthex_experiment PUBLIC
  faulthex::public_headers
  faulthex::model
)
target_link_libraries(faulthex_experiment PRIVATE
  faulthex::wire
  faulthex::chaos
  faulthex::trace
  faulthex::fixtures
  faulthex::build_info
  nlohmann_json::nlohmann_json
)
