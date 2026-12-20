# Module boundary (spec section 4.1): `wire` owns FIX framing and, from M0.3,
# the TCP relay. It must not depend on `model` or on QuickFIX -- the framer is
# deliberately independent of the session engine it proxies for, so a decoding
# bug cannot be masked by the engine agreeing with itself.
add_library(faulthex_wire STATIC framer.cpp)
add_library(faulthex::wire ALIAS faulthex_wire)
faulthex_add_target_defaults(faulthex_wire)

target_link_libraries(faulthex_wire PUBLIC faulthex::public_headers)
