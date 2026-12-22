// What a run takes from the process, and that it gives it back.
//
// Comparing separate processes says nothing here: the OS reclaims everything
// at exit. Repeated runs inside one process do show a handle, socket or thread
// that a run forgets, because the count then grows with every run.

#include "faulthex/experiment/scenario.hpp"
#include "faulthex/fixtures/run_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

#ifdef _WIN32
std::size_t open_handles() {
  DWORD count = 0;
  ::GetProcessHandleCount(::GetCurrentProcess(), &count);
  return count;
}

std::size_t live_threads() {
  const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return 0;
  }
  std::size_t count = 0;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = ::Thread32First(snapshot, &entry); more != 0; more = ::Thread32Next(snapshot, &entry)) {
    if (entry.th32OwnerProcessID == ::GetCurrentProcessId()) {
      ++count;
    }
  }
  ::CloseHandle(snapshot);
  return count;
}
#else
std::size_t entries_in(const fs::path &directory) {
  std::error_code ec;
  std::size_t count = 0;
  for (fs::directory_iterator it{directory, ec}, end; !ec && it != end; it.increment(ec)) {
    ++count;
  }
  return count;
}

std::size_t open_handles() { return entries_in("/proc/self/fd"); }

std::size_t live_threads() { return entries_in("/proc/self/task"); }
#endif

} // namespace

TEST_CASE("repeated runs in one process give back their handles and threads", "[resources][m0.9]") {
  const fs::path parent = faulthex::fixtures::RunDirectory::temporary_parent()
                          / ("faulthex-resources-" + std::to_string(faulthex::fixtures::current_process_id()));
  std::error_code ignored;
  fs::remove_all(parent, ignored);

  int iteration = 0;
  const auto run_once = [&] {
    faulthex::experiment::Options options;
    options.scenario = faulthex::experiment::Scenario::baseline;
    options.out = parent / ("run-" + std::to_string(iteration++));
    options.timeout = 60s;
    const auto outcome = faulthex::experiment::run(options);
    INFO("run " << iteration << ": " << outcome.summary);
    REQUIRE(outcome.status == faulthex::experiment::Status::pass);
    fs::remove_all(options.out, ignored);
  };

  // The first runs load what a process loads once: Winsock providers, the
  // CRT's locale tables, thread pools. They are not counted.
  constexpr int kWarmUp = 2;
  constexpr int kMeasured = 5;
  for (int i = 0; i < kWarmUp; ++i) {
    run_once();
  }
  const std::size_t handles_before = open_handles();
  const std::size_t threads_before = live_threads();
  for (int i = 0; i < kMeasured; ++i) {
    run_once();
  }
  const std::size_t handles_after = open_handles();
  const std::size_t threads_after = live_threads();
  fs::remove_all(parent, ignored);

  INFO("handles " << handles_before << " -> " << handles_after << ", threads " << threads_before << " -> "
                  << threads_after << " over " << kMeasured << " runs");
  // One handle or thread lost per run would add kMeasured. The slack is below
  // that and absorbs the system's own pools, which grow and shrink on their
  // own schedule.
  CHECK(handles_after < handles_before + kMeasured);
  CHECK(threads_after < threads_before + kMeasured);
}
