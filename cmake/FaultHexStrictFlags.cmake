# Strict warning configuration for FaultHex's own targets.
#
# Deliberately applied PER TARGET via an INTERFACE library, never through
# add_compile_options() / CMAKE_CXX_FLAGS. Third-party code (QuickFIX, Asio,
# Catch2, nlohmann/json) must not be compiled under these flags, and their
# headers are consumed as SYSTEM includes so their diagnostics cannot break
# our -Werror build.

add_library(faulthex_strict_flags INTERFACE)
add_library(faulthex::strict_flags ALIAS faulthex_strict_flags)

if(MSVC)
  set(_faulthex_warnings /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /Zc:inline)
  set(_faulthex_werror /WX)
else()
  set(_faulthex_werror -Werror)
set(_faulthex_warnings
  -Wall
  -Wextra
  -Wpedantic
  -Wconversion
  -Wsign-conversion
  -Wshadow
  -Wnon-virtual-dtor
  -Woverloaded-virtual      # kept on: we deliberately avoid FIX::MessageCracker
  -Wold-style-cast
  -Wcast-align
  -Wcast-qual
  -Wunused
  -Wdouble-promotion
  -Wformat=2
  -Wimplicit-fallthrough
  -Wextra-semi
)

# Deliberately NOT enabled:
#
#   -Wnull-dereference  GCC emits it from the middle end after inlining, so the
#                       -isystem suppression that protects us from third-party
#                       header diagnostics does not apply. With -O2 it fires
#                       inside asio/detail/impl/scheduler.ipp and it does not
#                       fire at -O0, which would make the gate depend on build
#                       type. A warning we cannot scope to our own code is not a
#                       usable -Werror gate.

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  list(APPEND _faulthex_warnings -Wduplicated-cond -Wduplicated-branches -Wlogical-op -Wuseless-cast)
endif()
endif()

target_compile_options(faulthex_strict_flags INTERFACE
  ${_faulthex_warnings}
  $<$<BOOL:${FAULTHEX_WERROR}>:${_faulthex_werror}>
)

target_compile_features(faulthex_strict_flags INTERFACE cxx_std_23)
# <windows.h>, reached through Asio and QuickFIX, otherwise defines min and
# max as macros.
target_compile_definitions(faulthex_strict_flags INTERFACE $<$<PLATFORM_ID:Windows>:NOMINMAX>)

# Helper: every FaultHex-owned target goes through this.
#
# FAULTHEX_QUICKFIX_HEADER_TARGETS is populated later, by FaultHexDependencies.cmake;
# the function body is evaluated at call time, so the ordering is fine. The
# dependency is what keeps our object compilations from racing QuickFIX's
# build-time header copy.
function(faulthex_add_target_defaults target)
  target_link_libraries(${target} PRIVATE faulthex::strict_flags)
  if(FAULTHEX_QUICKFIX_HEADER_TARGETS)
    add_dependencies(${target} ${FAULTHEX_QUICKFIX_HEADER_TARGETS})
  endif()
  # Before anything of FaultHex's own is compiled (src/CMakeLists.txt).
  add_dependencies(${target} faulthex_source_revision)
  set_target_properties(${target} PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
  )
endfunction()
