# Public headers for every FaultHex-owned target. Declared once so module
# libraries do not each re-state the include path.
add_library(faulthex_public_headers INTERFACE)
add_library(faulthex::public_headers ALIAS faulthex_public_headers)
target_include_directories(faulthex_public_headers INTERFACE "${PROJECT_SOURCE_DIR}/include")

add_subdirectory(wire)
add_subdirectory(chaos)
add_subdirectory(model)
add_subdirectory(trace)
add_subdirectory(fixtures)

# Build provenance. QuickFIX publishes no version macro, so the pinned commit
# recorded by the dependency manifest is the authoritative identifier.
add_library(faulthex_build_info STATIC build_info.cpp)
add_library(faulthex::build_info ALIAS faulthex_build_info)
faulthex_add_target_defaults(faulthex_build_info)

target_link_libraries(faulthex_build_info PUBLIC
  faulthex::public_headers
  faulthex::asio
  nlohmann_json::nlohmann_json
)
target_compile_definitions(faulthex_build_info PRIVATE
  FAULTHEX_VERSION="${FAULTHEX_VERSION}"
  FAULTHEX_QUICKFIX_COMMIT="${FAULTHEX_QUICKFIX_COMMIT}"
  FAULTHEX_QUICKFIX_PATCH_RANGE="${FAULTHEX_QUICKFIX_PATCH_RANGE}"
  FAULTHEX_QUICKFIX_PATCH_COUNT=${FAULTHEX_QUICKFIX_PATCH_COUNT}
  FAULTHEX_QUICKFIX_PATCH_STACK="${FAULTHEX_QUICKFIX_PATCH_STACK_SHA256}"
  FAULTHEX_ASIO_COMMIT="${FAULTHEX_ASIO_COMMIT}"
  FAULTHEX_JSON_COMMIT="${FAULTHEX_JSON_COMMIT}"
  FAULTHEX_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
  FAULTHEX_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  FAULTHEX_PLATFORM="${FAULTHEX_TARGET_OS}-${FAULTHEX_TARGET_ARCH}"
)
# Runs in every build. Only a changed revision changes the header.
set(_faulthex_revision_dir "${PROJECT_BINARY_DIR}/generated")
add_custom_target(faulthex_source_revision
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DHEADER=${_faulthex_revision_dir}/faulthex_source_revision.hpp"
    "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
    "-DGIVEN=${FAULTHEX_SOURCE_REVISION}"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexSourceRevision.cmake"
  BYPRODUCTS "${_faulthex_revision_dir}/faulthex_source_revision.hpp"
  COMMENT "Reading the source revision"
  VERBATIM
)
target_include_directories(faulthex_build_info PRIVATE "${_faulthex_revision_dir}")

# After faulthex::build_info: the experiment stamps every manifest with the
# same provenance `--version` reports.
add_subdirectory(experiment)
add_subdirectory(serve)

add_executable(faulthex cli/main.cpp)
# Every narrow path and argument on Windows goes through the process code page:
# argv, std::filesystem::path::string(), QuickFIX's file store and log. UTF-8
# there keeps a path outside the system's legacy code page intact instead of
# turning it into '?' or an exception (Windows 10 1903 and later honour it).
if(WIN32)
  target_sources(faulthex PRIVATE cli/faulthex.manifest)
endif()
faulthex_add_target_defaults(faulthex)
target_link_libraries(faulthex PRIVATE faulthex::build_info faulthex::experiment faulthex::serve)
add_custom_command(TARGET faulthex POST_BUILD
  COMMAND "${CMAKE_COMMAND}" "-DBINARY=$<TARGET_FILE:faulthex>"
    "-DRECORD=${PROJECT_BINARY_DIR}/faulthex-executable.sha256"
    -P "${PROJECT_SOURCE_DIR}/cmake/FaultHexBuildRecord.cmake"
  VERBATIM
)
