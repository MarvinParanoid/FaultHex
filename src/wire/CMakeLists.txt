# Module boundary (spec section 4.1): `wire` owns FIX framing and the TCP
# relay. It must not depend on `model`, on `chaos`, or on QuickFIX.
#
# The framer is deliberately independent of the session engine it proxies for,
# so a decoding bug cannot be masked by the engine agreeing with itself. The
# relay reaches the chaos engine only through the wire::FaultPredicate seam, so
# the dependency points from chaos into wire and never back.
add_library(faulthex_wire STATIC
  framer.cpp
  proxy.cpp
)
add_library(faulthex::wire ALIAS faulthex_wire)
faulthex_add_target_defaults(faulthex_wire)

target_link_libraries(faulthex_wire PUBLIC faulthex::public_headers)
target_link_libraries(faulthex_wire PRIVATE faulthex::asio)
