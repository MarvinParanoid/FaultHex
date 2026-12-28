#include "faulthex/build_info.hpp"

#include "faulthex_source_revision.hpp"

#include <asio/version.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <format>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

#ifndef FAULTHEX_VERSION
#error "FAULTHEX_VERSION must be supplied by the build system"
#endif
#ifndef FAULTHEX_QUICKFIX_COMMIT
#error "FAULTHEX_QUICKFIX_COMMIT must be supplied by the build system"
#endif
#ifndef FAULTHEX_QUICKFIX_PATCH_RANGE
#error "FAULTHEX_QUICKFIX_PATCH_RANGE must be supplied by the build system"
#endif
#ifndef FAULTHEX_QUICKFIX_PATCH_COUNT
#error "FAULTHEX_QUICKFIX_PATCH_COUNT must be supplied by the build system"
#endif
#ifndef FAULTHEX_QUICKFIX_PATCH_STACK
#error "FAULTHEX_QUICKFIX_PATCH_STACK must be supplied by the build system"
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
#ifndef FAULTHEX_PLATFORM
#error "FAULTHEX_PLATFORM must be supplied by the build system"
#endif
#ifndef FAULTHEX_SOURCE_REVISION
#error "FAULTHEX_SOURCE_REVISION must be supplied by the build system"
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
    .source_revision = FAULTHEX_SOURCE_REVISION,
    .platform = FAULTHEX_PLATFORM,
    .quickfix_commit = FAULTHEX_QUICKFIX_COMMIT,
    .quickfix_patch_range = FAULTHEX_QUICKFIX_PATCH_RANGE,
    .quickfix_patch_count = FAULTHEX_QUICKFIX_PATCH_COUNT,
    .quickfix_patch_stack = FAULTHEX_QUICKFIX_PATCH_STACK,
    .asio_commit = FAULTHEX_ASIO_COMMIT,
    .asio_version = kAsioVersion,
    .json_commit = FAULTHEX_JSON_COMMIT,
    .json_version = kJsonVersion,
    .compiler = FAULTHEX_COMPILER,
    .build_type = FAULTHEX_BUILD_TYPE,
    .fix44_dictionary = "share/faulthex/FIX44.xml",
};

std::filesystem::path executable_path() {
#ifdef _WIN32
  std::array<wchar_t, 32768> buffer{};
  const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) {
    return {};
  }
  return std::filesystem::path{std::wstring{buffer.data(), length}};
#else
  std::error_code ec;
  auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::filesystem::path{} : path;
#endif
}

} // namespace

const BuildInfo &build_info() noexcept { return kBuildInfo; }

std::filesystem::path fix44_dictionary_path() {
  // Only ever relative to the executable that is running. No path from the
  // machine that built it, and no search of the working directory: a
  // FIX44.xml that happens to lie there must not replace the kit's own.
  const auto executable = executable_path();
  if (executable.empty()) {
    return {};
  }
  // make_preferred: on Windows the relative part is written with '/', and the
  // path the user sees should have one kind of separator.
  auto path = executable.parent_path().parent_path() / std::filesystem::path{kBuildInfo.fix44_dictionary};
  return path.make_preferred();
}

bool fix44_dictionary_available() {
  const auto path = fix44_dictionary_path();
  std::error_code ec;
  return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

std::string build_info_text() {
  const BuildInfo &info = kBuildInfo;
  return std::format(
      "faulthex {}\n"
      "  revision       {}\n"
      "  platform       {}\n"
      "  build          {} ({})\n"
      "  quickfix       {}\n"
      "  quickfix patch {} ({} patches, stack {})\n"
      "  asio           {} ({})\n"
      "  nlohmann/json  {} ({})\n"
      "  FIX44 dict     {}{}\n",
      info.faulthex_version,
      info.source_revision,
      info.platform,
      info.build_type,
      info.compiler,
      info.quickfix_commit,
      info.quickfix_patch_range,
      info.quickfix_patch_count,
      info.quickfix_patch_stack,
      info.asio_version,
      info.asio_commit,
      info.json_version,
      info.json_commit,
      fix44_dictionary_path().string(),
      fix44_dictionary_available() ? "" : " (missing)");
}

} // namespace faulthex
