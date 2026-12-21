# Module boundary (spec section 4.1): `model` is the pure domain. It links
# nothing but the project's own headers -- no QuickFIX, no Asio, no `wire`.
# Broker truth and client truth are modelled separately and share no state,
# because the experiment exists to detect them disagreeing.
add_library(faulthex_model STATIC
  order.cpp
  ledger.cpp
)
add_library(faulthex::model ALIAS faulthex_model)
faulthex_add_target_defaults(faulthex_model)

target_link_libraries(faulthex_model PUBLIC faulthex::public_headers)
