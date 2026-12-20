# Build provenance. QuickFIX publishes no version macro, so the pinned commit
# recorded by the dependency manifest is the authoritative identifier.
add_library(faulthex_build_info STATIC build_info.cpp)
add_library(faulthex::build_info ALIAS faulthex_build_info)
faulthex_add_target_defaults(faulthex_build_info)

target_include_directories(faulthex_build_info PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(faulthex_build_info PUBLIC faulthex::asio nlohmann_json::nlohmann_json)
target_compile_definitions(faulthex_build_info PRIVATE
  FAULTHEX_VERSION="${PROJECT_VERSION}"
  FAULTHEX_QUICKFIX_COMMIT="${FAULTHEX_QUICKFIX_COMMIT}"
  FAULTHEX_ASIO_COMMIT="${FAULTHEX_ASIO_COMMIT}"
  FAULTHEX_JSON_COMMIT="${FAULTHEX_JSON_COMMIT}"
  FAULTHEX_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
  FAULTHEX_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  FAULTHEX_FIX44_DICTIONARY="${FAULTHEX_FIX44_XML}"
)

add_executable(faulthex cli/main.cpp)
faulthex_add_target_defaults(faulthex)
target_link_libraries(faulthex PRIVATE faulthex::build_info)
