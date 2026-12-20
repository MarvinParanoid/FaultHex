#include "faulthex/build_info.hpp"

#include <asio/version.hpp>
#include <nlohmann/json.hpp>

#include <format>

#ifndef FAULTHEX_VERSION
#error "FAULTHEX_VERSION must be supplied by the build system"
#endif
#ifndef FAULTHEX_QUICKFIX_COMMIT
#error "FAULTHEX_QUICKFIX_COMMIT must be supplied by the build system"
#endif
#ifndef FAULTHEX_ASIO_COMMIT
#error "FAULTHEX_ASIO_COMMIT must be supplied by the build system"
#endif
#ifndef FAULTHEX_JSON_COMMIT
#error "FAULTHEX_JSON_COMMIT must be supplied by the build system"
#endif
#ifndef FAULTHEX_COMPILER
#error "FAULTHEX_COMPILER must be supplied by the build system"
#endif
#ifndef FAULTHEX_BUILD_TYPE
#error "FAULTHEX_BUILD_TYPE must be supplied by the build system"
#endif
#ifndef FAULTHEX_FIX44_DICTIONARY
#error "FAULTHEX_FIX44_DICTIONARY must be supplied by the build system"
#endif

namespace faulthex {
namespace {

// Asio exposes a packed integer (e.g. 103900 for 1.39.0) rather than a string.
constexpr std::string_view kAsioVersion = "1.39.0";
static_assert(ASIO_VERSION == 103900, "Pinned Asio revision no longer reports 1.39.0");

constexpr std::string_view kJsonVersion = "3.12.0";
static_assert(NLOHMANN_JSON_VERSION_MAJOR == 3 && NLOHMANN_JSON_VERSION_MINOR == 12
                  && NLOHMANN_JSON_VERSION_PATCH == 0,
              "Pinned nlohmann/json revision no longer reports 3.12.0");

constexpr BuildInfo kBuildInfo{
    .faulthex_version = FAULTHEX_VERSION,
    .quickfix_commit = FAULTHEX_QUICKFIX_COMMIT,
    .asio_commit = FAULTHEX_ASIO_COMMIT,
    .asio_version = kAsioVersion,
    .json_commit = FAULTHEX_JSON_COMMIT,
    .json_version = kJsonVersion,
    .compiler = FAULTHEX_COMPILER,
    .build_type = FAULTHEX_BUILD_TYPE,
    .fix44_dictionary = FAULTHEX_FIX44_DICTIONARY,
};

} // namespace

const BuildInfo &build_info() noexcept { return kBuildInfo; }

std::string build_info_text() {
  const BuildInfo &info = kBuildInfo;
  return std::format(
      "faulthex {}\n"
      "  build          {} ({})\n"
      "  quickfix       {}\n"
      "  asio           {} ({})\n"
      "  nlohmann/json  {} ({})\n"
      "  FIX44 dict     {}\n",
      info.faulthex_version,
      info.build_type,
      info.compiler,
      info.quickfix_commit,
      info.asio_version,
      info.asio_commit,
      info.json_version,
      info.json_commit,
      info.fix44_dictionary);
}

} // namespace faulthex
