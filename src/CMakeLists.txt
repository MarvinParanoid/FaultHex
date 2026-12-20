# Build provenance. QuickFIX publishes no version macro, so the pinned commit
# recorded by the dependency manifest is the authoritative identifier.
add_library(fixlab_build_info STATIC build_info.cpp)
add_library(fixlab::build_info ALIAS fixlab_build_info)
fixlab_add_target_defaults(fixlab_build_info)

target_include_directories(fixlab_build_info PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(fixlab_build_info PUBLIC fixlab::asio nlohmann_json::nlohmann_json)
target_compile_definitions(fixlab_build_info PRIVATE
  FIXLAB_VERSION="${PROJECT_VERSION}"
  FIXLAB_QUICKFIX_COMMIT="${FIXLAB_QUICKFIX_COMMIT}"
  FIXLAB_ASIO_COMMIT="${FIXLAB_ASIO_COMMIT}"
  FIXLAB_JSON_COMMIT="${FIXLAB_JSON_COMMIT}"
  FIXLAB_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
  FIXLAB_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  FIXLAB_FIX44_DICTIONARY="${FIXLAB_FIX44_XML}"
)

add_executable(fixlab cli/main.cpp)
fixlab_add_target_defaults(fixlab)
target_link_libraries(fixlab PRIVATE fixlab::build_info)
