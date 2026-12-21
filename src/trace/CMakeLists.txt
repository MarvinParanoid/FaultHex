# Module boundary (spec section 4.1): `trace` is output only. It records what
# happened; it decides nothing and drives nothing. The dependency runs
# trace -> wire (for Direction and the observer adapter) and never the other
# way, so the relay works with no journal attached at all.
#
# The writer thread exists so that the relay's io thread is never blocked by a
# disk. Threads::Threads is linked directly rather than inherited from
# faulthex::asio, because this module does not use Asio.
add_library(faulthex_trace STATIC
  journal.cpp
  journal_observer.cpp
)
add_library(faulthex::trace ALIAS faulthex_trace)
faulthex_add_target_defaults(faulthex_trace)

target_link_libraries(faulthex_trace PUBLIC
  faulthex::public_headers
  faulthex::wire
  nlohmann_json::nlohmann_json
)
target_link_libraries(faulthex_trace PRIVATE Threads::Threads)
