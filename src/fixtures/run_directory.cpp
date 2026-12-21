#include "faulthex/fixtures/run_directory.hpp"

#include <atomic>
#include <chrono>
#include <format>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace faulthex::fixtures {
namespace {

/// Unique within the process; the pid separates processes, and CTest gives
/// each test its own.
std::uint64_t next_sequence() {
  static std::atomic<std::uint64_t> counter{0};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

std::filesystem::path RunDirectory::temporary_parent() {
  return std::filesystem::temp_directory_path() / "faulthex-tests";
}

RunDirectory::RunDirectory(
    const std::filesystem::path &parent, std::string run_name, OnDestroy on_destroy)
    : root_(parent / std::format("{}-{}-{}", run_name, ::getpid(), next_sequence())),
      on_destroy_(on_destroy) {
  std::error_code ec;
  std::filesystem::create_directories(parent, ec);
  if (ec) {
    throw std::runtime_error(std::format("cannot create {}: {}", parent.string(), ec.message()));
  }

  // Refuse to reuse a non-empty directory. Deleting whatever happened to be
  // there is not this fixture's call to make.
  if (std::filesystem::exists(root_) && !std::filesystem::is_empty(root_)) {
    throw std::runtime_error(std::format("{} exists and is not empty", root_.string()));
  }

  for (const auto &dir : {client_store(), client_log(), broker_store(), broker_log()}) {
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      throw std::runtime_error(std::format("cannot create {}: {}", dir.string(), ec.message()));
    }
  }
}

RunDirectory::~RunDirectory() {
  if (on_destroy_ == OnDestroy::remove) {
    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }
}

} // namespace faulthex::fixtures
