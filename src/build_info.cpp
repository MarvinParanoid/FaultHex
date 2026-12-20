#include "fixlab/build_info.hpp"

#include <asio/version.hpp>
#include <nlohmann/json.hpp>

#include <format>

#ifndef FIXLAB_VERSION
#error "FIXLAB_VERSION must be supplied by the build system"
#endif
#ifndef FIXLAB_QUICKFIX_COMMIT
#error "FIXLAB_QUICKFIX_COMMIT must be supplied by the build system"
#endif
#ifndef FIXLAB_ASIO_COMMIT
#error "FIXLAB_ASIO_COMMIT must be supplied by the build system"
#endif
#ifndef FIXLAB_JSON_COMMIT
#error "FIXLAB_JSON_COMMIT must be supplied by the build system"
#endif
#ifndef FIXLAB_COMPILER
#error "FIXLAB_COMPILER must be supplied by the build system"
#endif
#ifndef FIXLAB_BUILD_TYPE
#error "FIXLAB_BUILD_TYPE must be supplied by the build system"
#endif
#ifndef FIXLAB_FIX44_DICTIONARY
#error "FIXLAB_FIX44_DICTIONARY must be supplied by the build system"
#endif

namespace fixlab {
namespace {

// Asio exposes a packed integer (e.g. 103900 for 1.39.0) rather than a string.
constexpr std::string_view kAsioVersion = "1.39.0";
static_assert(ASIO_VERSION == 103900, "Pinned Asio revision no longer reports 1.39.0");

constexpr std::string_view kJsonVersion = "3.12.0";
static_assert(NLOHMANN_JSON_VERSION_MAJOR == 3 && NLOHMANN_JSON_VERSION_MINOR == 12
                  && NLOHMANN_JSON_VERSION_PATCH == 0,
              "Pinned nlohmann/json revision no longer reports 3.12.0");

constexpr BuildInfo kBuildInfo{
    .fixlab_version = FIXLAB_VERSION,
    .quickfix_commit = FIXLAB_QUICKFIX_COMMIT,
    .asio_commit = FIXLAB_ASIO_COMMIT,
    .asio_version = kAsioVersion,
    .json_commit = FIXLAB_JSON_COMMIT,
    .json_version = kJsonVersion,
    .compiler = FIXLAB_COMPILER,
    .build_type = FIXLAB_BUILD_TYPE,
    .fix44_dictionary = FIXLAB_FIX44_DICTIONARY,
};

} // namespace

const BuildInfo &build_info() noexcept { return kBuildInfo; }

std::string build_info_text() {
  const BuildInfo &info = kBuildInfo;
  return std::format(
      "fixlab {}\n"
      "  build          {} ({})\n"
      "  quickfix       {}\n"
      "  asio           {} ({})\n"
      "  nlohmann/json  {} ({})\n"
      "  FIX44 dict     {}\n",
      info.fixlab_version,
      info.build_type,
      info.compiler,
      info.quickfix_commit,
      info.asio_version,
      info.asio_commit,
      info.json_version,
      info.json_commit,
      info.fix44_dictionary);
}

} // namespace fixlab
