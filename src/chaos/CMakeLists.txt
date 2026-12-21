# `chaos` owns the fault predicate. It reads frame metadata and a direction and
# returns a decision; it never touches FIX payloads, sockets or any ledger.
# Depends on `wire` for the shared types and the predicate seam, never the other
# way round.
add_library(faulthex_chaos STATIC one_shot_fault.cpp)
add_library(faulthex::chaos ALIAS faulthex_chaos)
faulthex_add_target_defaults(faulthex_chaos)

target_link_libraries(faulthex_chaos PUBLIC faulthex::public_headers faulthex::wire)
