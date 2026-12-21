// What happens when the run succeeds but its result cannot be recorded.
//
// The owner's rule for M0.7 is exact: if summary.json cannot be written, the
// file's absence is acceptable and a falsely successful summary is not. That
// is the one case where every check holds and the verdict is still ERROR --
// a run whose evidence did not reach the disk is a run nobody can audit, and
// an unauditable run is not a pass.
//
// The failure is produced without filling a disk and without a fake
// filesystem: the run directory is made read-only partway through, after the
// journal and the FIX stores already hold open descriptors (which keep
// working) but before the result files, which do not yet exist, are created.

#include "faulthex/experiment/scenario.hpp"

#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

/// A scratch directory that cleans up after itself even if an assert throws.
class Scratch {
public:
  Scratch() {
    root_ = fs::temp_directory_path()
            / ("faulthex-artifacts-" + std::to_string(::getpid()) + "-"
               + std::to_string(counter_.fetch_add(1)));
    fs::remove_all(root_);
    fs::create_directories(root_);
  }
  ~Scratch() {
    std::error_code ignored;
    // Anything left read-only has to be opened back up or the removal fails
    // and the next run inherits the mess.
    for (fs::recursive_directory_iterator it{root_, ignored}, end; it != end; it.increment(ignored)) {
      if (it->is_directory(ignored)) {
        fs::permissions(it->path(), fs::perms::owner_all, ignored);
      }
    }
    fs::remove_all(root_, ignored);
  }
  Scratch(const Scratch &) = delete;
  Scratch &operator=(const Scratch &) = delete;
  Scratch(Scratch &&) = delete;
  Scratch &operator=(Scratch &&) = delete;

  [[nodiscard]] const fs::path &root() const noexcept { return root_; }

private:
  static std::atomic<unsigned> counter_;
  fs::path root_;
};

std::atomic<unsigned> Scratch::counter_{0};

std::size_t lines_in(const fs::path &file) {
  std::ifstream input(file);
  if (!input) {
    return 0;
  }
  std::size_t count = 0;
  for (std::string line; std::getline(input, line);) {
    ++count;
  }
  return count;
}

} // namespace

TEST_CASE("a result that cannot be written is an error, not a quiet pass", "[artifacts][m0.7]") {
  if (::geteuid() == 0) {
    // root writes into a read-only directory regardless, so the fault this
    // test depends on cannot be produced. Skipping is honest; passing would
    // not be.
    SKIP("running as root: a read-only directory does not stop a write");
  }

  const Scratch scratch;
  const fs::path out = scratch.root() / "run";

  std::atomic<bool> sealed{false};
  std::atomic<bool> give_up{false};
  std::thread sealer([&] {
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    while (std::chrono::steady_clock::now() < deadline) {
      // Ten events in, the sessions are logged on and their stores exist, so
      // the only writes still to come are the result files.
      if (lines_in(out / "events.jsonl") >= 10) {
        if (::chmod(out.c_str(), S_IRUSR | S_IXUSR) == 0) {
          sealed = true;
        }
        return;
      }
      std::this_thread::sleep_for(5ms);
    }
    give_up = true;
  });

  faulthex::experiment::Options options;
  options.scenario = faulthex::experiment::Scenario::baseline;
  options.out = out;
  options.timeout = 60s;
  const auto outcome = faulthex::experiment::run(options);

  sealer.join();
  std::error_code ignored;
  fs::permissions(out, fs::perms::owner_all, ignored);

  REQUIRE_FALSE(give_up.load());
  REQUIRE(sealed.load());

  // The scenario itself has to have gone perfectly, apart from the one thing
  // this test breaks. Otherwise it would be a test of some unrelated failure
  // dressed up as the one being claimed.
  REQUIRE_FALSE(outcome.checks.empty());
  bool recorded_check_present = false;
  for (const auto &check : outcome.checks) {
    INFO("check " << check.id << ": " << check.observed);
    if (check.id == "result.recorded") {
      recorded_check_present = true;
      CHECK(check.kind == faulthex::experiment::CheckKind::evidence);
      CHECK_FALSE(check.satisfied);
      continue;
    }
    CHECK(check.satisfied);
  }
  // The checklist and the verdict must say the same thing. A reader scanning
  // a sheet of [ok] lines under an ERROR has been told two different stories.
  CHECK(recorded_check_present);

  // Every check about the run itself held, and the verdict is still ERROR.
  CHECK(outcome.status == faulthex::experiment::Status::error);
  CHECK(outcome.summary.find("could not be recorded") != std::string::npos);

  // No summary at all is the acceptable outcome. A summary claiming success
  // is not, so its mere absence is asserted rather than its content.
  CHECK_FALSE(fs::exists(out / "summary.json"));
  CHECK_FALSE(fs::exists(out / "manifest.json"));

  // And nothing half-written was left where a reader could mistake it for a
  // finished artifact.
  for (const auto &entry : fs::directory_iterator(out)) {
    INFO("left behind: " << entry.path().string());
    CHECK(entry.path().extension() != ".partial");
  }

  // The evidence that *did* make it is still whole and still readable: the
  // run is unauditable for its verdict, not destroyed.
  CHECK(fs::exists(out / "events.jsonl"));
  CHECK(lines_in(out / "events.jsonl") >= 10);
}

// A manifest is written to be handed to someone else.
//
// It carried the absolute path of the FIX dictionary in the build tree, which
// is provenance for nobody and the author's home directory for everybody.
// Which dictionary was used is already pinned by the QuickFIX commit the
// manifest records beside it.
TEST_CASE("the manifest names the dictionary without naming the build tree",
          "[artifacts][m0.7]") {
  const Scratch scratch;
  const fs::path out = scratch.root() / "run";

  faulthex::experiment::Options options;
  options.scenario = faulthex::experiment::Scenario::baseline;
  options.out = out;
  options.timeout = 60s;
  const auto outcome = faulthex::experiment::run(options);
  REQUIRE(outcome.status == faulthex::experiment::Status::pass);

  std::ifstream file(out / "manifest.json");
  REQUIRE(file);
  const auto manifest = nlohmann::json::parse(file);

  const auto dictionary = manifest.at("dictionary").get<std::string>();
  INFO("dictionary: " << dictionary);
  CHECK(dictionary == "FIX44.xml");
  CHECK(dictionary.find('/') == std::string::npos);

  // The provenance that matters is still there.
  CHECK(manifest.at("pins").at("quickfix").get<std::string>().size() == 40);

  // --out is the one path that belongs here: the caller chose it and already
  // knows it. Everything else in the manifest is free of absolute paths.
  for (const auto &[key, value] : manifest.items()) {
    if (key == "artifacts" || !value.is_string()) {
      continue;
    }
    INFO("field " << key << " = " << value.get<std::string>());
    CHECK(value.get<std::string>().find("/home/") == std::string::npos);
    CHECK_FALSE(value.get<std::string>().starts_with("/"));
  }
}
