#include "faulthex/fixtures/run_directory.hpp"

#include <atomic>
#include <initializer_list>
#include <utility>
#include <chrono>
#include <format>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace faulthex::fixtures {
namespace {

/// Unique within the process; the pid separates processes, and CTest gives
/// each test its own.
std::uint64_t next_sequence() {
  static std::atomic<std::uint64_t> counter{0};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

std::uint64_t current_process_id() noexcept {
#ifdef _WIN32
  return static_cast<std::uint64_t>(::_getpid());
#else
  return static_cast<std::uint64_t>(::getpid());
#endif
}

std::filesystem::path RunDirectory::temporary_parent() {
  return std::filesystem::temp_directory_path() / "faulthex-tests";
}

namespace {

/// Creates the store/log tree, refusing to reuse a non-empty directory.
/// Deleting whatever happened to be there is not this fixture's call to make.
void populate(
    const std::filesystem::path &root, const std::initializer_list<std::filesystem::path> &dirs) {
  if (std::filesystem::exists(root) && !std::filesystem::is_empty(root)) {
    throw std::runtime_error(std::format("{} exists and is not empty", root.string()));
  }
  std::error_code ec;
  for (const auto &dir : dirs) {
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      throw std::runtime_error(std::format("cannot create {}: {}", dir.string(), ec.message()));
    }
  }
}

} // namespace

RunDirectory::RunDirectory(
    const std::filesystem::path &parent, std::string run_name, OnDestroy on_destroy)
    : root_(parent / std::format("{}-{}-{}", run_name, current_process_id(), next_sequence())),
      on_destroy_(on_destroy) {
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  if (ec) {
    throw std::runtime_error(std::format("cannot create {}: {}", parent.string(), ec.message()));
  }
  populate(root_, {client_store(), client_log(), broker_store(), broker_log()});
}

RunDirectory::RunDirectory(ExactPath, std::filesystem::path root, OnDestroy on_destroy)
    : root_(std::move(root)), on_destroy_(on_destroy) {
  populate(root_, {client_store(), client_log(), broker_store(), broker_log()});
}

RunDirectory::~RunDirectory() {
  if (on_destroy_ == OnDestroy::remove) {
    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }
}

} // namespace faulthex::fixtures
