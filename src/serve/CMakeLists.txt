# Module boundary: `serve` is the broker-only mode for an external initiator.
# It reuses the domain (`model`), the QuickFIX endpoint (`fixtures`), the
# journal (`trace`) and build provenance; it owns no ledger of its own and
# never creates a client, a client ledger or a relay.
add_library(faulthex_serve STATIC
  profile.cpp
  config.cpp
)
add_library(faulthex::serve ALIAS faulthex_serve)
faulthex_add_target_defaults(faulthex_serve)

target_link_libraries(faulthex_serve PUBLIC
  faulthex::public_headers
  faulthex::model
)
target_link_libraries(faulthex_serve PRIVATE
  nlohmann_json::nlohmann_json
)
