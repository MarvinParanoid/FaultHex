// The journal is evidence infrastructure, so these tests are about the two
// ways evidence goes wrong: it is silently incomplete, or it is silently
// lost. Every test here either pins an exact byte/id relationship or forces a
// failure and insists the journal admits to it.

#include "faulthex/trace/journal.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <fcntl.h>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

/// These tests use FIFOs as sinks that stall or fail, and a journal writer
/// abandoned by `finish` can still be inside a write when the test that
/// created it has returned. EPIPE has to come back as an error for the whole
/// process, not just for the scope that set it up, or one test's leftover
/// thread kills the next test's process.
#ifndef _WIN32
const int ignore_sigpipe = [] {
  ::signal(SIGPIPE, SIG_IGN);
  return 0;
}();
#else
// Windows has no FIFO that can stand at a file path: a named pipe lives in
// its own namespace, so the journal cannot be made to open one as
// events.jsonl. The four FIFO tests keep their names there and report SKIP.
constexpr const char *kNoFifoOnWindows =
    "needs a FIFO at the journal's file path; Windows named pipes cannot be opened as one";
#endif

using faulthex::trace::Journal;
using faulthex::trace::JournalLimits;
using faulthex::trace::Span;
using faulthex::trace::Stream;

/// A directory that exists for one test and then does not.
class Scratch {
public:
  Scratch() {
    std::random_device device;
    std::ostringstream name;
    name << "faulthex-journal-" << std::hex << device() << device();
    path_ = std::filesystem::temp_directory_path() / name.str();
    std::filesystem::create_directories(path_);
  }
  ~Scratch() {
    std::error_code ec;
    std::filesystem::permissions(path_,
                                 std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::add,
                                 ec);
    std::filesystem::remove_all(path_, ec);
  }
  Scratch(const Scratch &) = delete;
  Scratch &operator=(const Scratch &) = delete;
  Scratch(Scratch &&) = delete;
  Scratch &operator=(Scratch &&) = delete;

  [[nodiscard]] const std::filesystem::path &path() const noexcept { return path_; }

private:
  std::filesystem::path path_;
};

std::string read_file(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << file.rdbuf();
  return buffer.str();
}

std::vector<nlohmann::json> read_events(const std::filesystem::path &directory) {
  std::vector<nlohmann::json> events;
  std::ifstream file(directory / "events.jsonl");
  std::string line;
  while (std::getline(file, line)) {
    if (!line.empty()) {
      events.push_back(nlohmann::json::parse(line));
    }
  }
  return events;
}

} // namespace

TEST_CASE("every recorded event reaches the file as one line", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";

  std::vector<std::uint64_t> ids;
  {
    Journal journal(directory);
    REQUIRE_FALSE(journal.failed());
    for (int i = 0; i < 100; ++i) {
      nlohmann::json context;
      context["index"] = i;
      ids.push_back(journal.record("sample", context));
    }
    REQUIRE(journal.events_recorded() == 100);
    const auto finished = journal.finish();
    REQUIRE(finished.has_value());
  }

  const auto events = read_events(directory);
  REQUIRE(events.size() == 100);
  for (std::size_t i = 0; i < events.size(); ++i) {
    // Ids are the correlation handle the experiment cites, so the id the
    // caller was handed must be the id on disk -- not merely some id.
    REQUIRE(events[i].at("event_id").get<std::uint64_t>() == ids[i]);
    REQUIRE(events[i].at("type").get<std::string>() == "sample");
    REQUIRE(events[i].at("context").at("index").get<int>() == static_cast<int>(i));
    REQUIRE(events[i].contains("elapsed_ms"));
    // FIX-shaped UTC with milliseconds, so a journal line and a FIX log line
    // can be lined up by eye: 20261221-08:15:30.123
    const auto utc = events[i].at("utc").get<std::string>();
    REQUIRE(utc.size() == 21);
    REQUIRE(utc[8] == '-');
    REQUIRE(utc[17] == '.');
  }
  REQUIRE(ids.front() == 1);
  REQUIRE(ids.back() == 100);
}

TEST_CASE("a wire span names the exact bytes it was given", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";

  const std::vector<std::string> to_broker{"8=FIX.4.4|A", "8=FIX.4.4|BB", "8=FIX.4.4|CCC"};
  const std::vector<std::string> to_client{"8=FIX.4.4|zzzz", "8=FIX.4.4|y"};
  std::vector<Span> broker_spans;
  std::vector<Span> client_spans;
  {
    Journal journal(directory);
    for (const auto &bytes : to_broker) {
      broker_spans.push_back(journal.append_wire(Stream::client_to_broker, bytes));
    }
    for (const auto &bytes : to_client) {
      client_spans.push_back(journal.append_wire(Stream::broker_to_client, bytes));
    }
    REQUIRE(journal.finish().has_value());
  }

  const auto c2b = read_file(directory / "wire.c2b.fix");
  const auto b2c = read_file(directory / "wire.b2c.fix");

  // The point of a span is that a reader can cut the original frame back out
  // of the stream. Anything less exact is a pointer to roughly where the
  // evidence might be.
  for (std::size_t i = 0; i < to_broker.size(); ++i) {
    REQUIRE(broker_spans[i].length == to_broker[i].size());
    REQUIRE(c2b.substr(broker_spans[i].offset, broker_spans[i].length) == to_broker[i]);
  }
  for (std::size_t i = 0; i < to_client.size(); ++i) {
    REQUIRE(client_spans[i].length == to_client[i].size());
    REQUIRE(b2c.substr(client_spans[i].offset, client_spans[i].length) == to_client[i]);
  }

  // The two directions are separate files with separate offsets; one must not
  // advance the other.
  REQUIRE(broker_spans.front().offset == 0);
  REQUIRE(client_spans.front().offset == 0);
  REQUIRE(c2b.size() == 11 + 12 + 13);
  REQUIRE(b2c.size() == 14 + 11);
}

TEST_CASE("concurrent writers lose nothing and share no id", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";

  constexpr int kThreads = 8;
  constexpr int kPerThread = 500;
  std::vector<std::vector<std::uint64_t>> handed_out(kThreads);
  std::vector<std::vector<std::uint64_t>> span_lengths(kThreads);
  {
    Journal journal(directory);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&journal, &handed_out, &span_lengths, t] {
        for (int i = 0; i < kPerThread; ++i) {
          nlohmann::json context;
          context["thread"] = t;
          context["index"] = i;
          handed_out[static_cast<std::size_t>(t)].push_back(journal.record("sample", context));
          // A frame's bytes and its event are recorded from the same thread in
          // real use; exercise both paths against the same lock.
          const Span span = journal.append_wire(
              t % 2 == 0 ? Stream::client_to_broker : Stream::broker_to_client, "xy");
          // Collected, not asserted here: Catch2's assertion macros write
          // unsynchronised globals, so a REQUIRE on a worker thread is itself
          // a data race, and under ThreadSanitizer it drowns out anything the
          // code under test might be doing wrong.
          span_lengths[static_cast<std::size_t>(t)].push_back(span.length);
        }
      });
    }
    for (auto &thread : threads) {
      thread.join();
    }
    REQUIRE(journal.finish().has_value());
    REQUIRE_FALSE(journal.failed());
  }

  for (const auto &per_thread : span_lengths) {
    REQUIRE(per_thread.size() == kPerThread);
    REQUIRE(std::ranges::all_of(per_thread, [](std::uint64_t n) { return n == 2; }));
  }

  std::set<std::uint64_t> unique;
  for (const auto &per_thread : handed_out) {
    REQUIRE(per_thread.size() == kPerThread);
    for (const auto id : per_thread) {
      REQUIRE(unique.insert(id).second);
    }
  }
  REQUIRE(unique.size() == kThreads * kPerThread);
  REQUIRE(*unique.begin() == 1);
  REQUIRE(*unique.rbegin() == kThreads * kPerThread);

  const auto events = read_events(directory);
  REQUIRE(events.size() == kThreads * kPerThread);
  std::set<std::uint64_t> on_disk;
  for (const auto &event : events) {
    on_disk.insert(event.at("event_id").get<std::uint64_t>());
  }
  REQUIRE(on_disk == unique);

  // Half the threads wrote to each stream, two bytes a time.
  REQUIRE(read_file(directory / "wire.c2b.fix").size() == (kThreads / 2) * kPerThread * 2);
  REQUIRE(read_file(directory / "wire.b2c.fix").size() == (kThreads / 2) * kPerThread * 2);
}

TEST_CASE("the byte budget is an error, not a truncation", "[journal]") {
  const Scratch scratch;

  SECTION("a run inside the budget is clean") {
    const auto directory = scratch.path() / "under";
    Journal journal(directory, JournalLimits{.max_bytes = 64 * 1024, .max_queued_items = 65536});
    for (int i = 0; i < 20; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}});
    }
    REQUIRE_FALSE(journal.failed());
    REQUIRE(journal.finish().has_value());
  }

  SECTION("a run past the budget says so") {
    const auto directory = scratch.path() / "over";
    Journal journal(directory, JournalLimits{.max_bytes = 512, .max_queued_items = 65536});
    for (int i = 0; i < 1000; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}});
    }
    REQUIRE(journal.failed());
    const auto finished = journal.finish();
    REQUIRE_FALSE(finished.has_value());
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("budget"));
    // Silence is the failure mode that matters: a truncated artifact that
    // still reports success would let an experiment pass on evidence it
    // never wrote.
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("512"));
  }
}

TEST_CASE("a directory that cannot be created is a failure, not an empty run", "[journal]") {
  const Scratch scratch;
  // A regular file where a directory would have to go. No disk needs filling
  // and no permission trick is involved, so this behaves the same for any
  // user, root included.
  const auto blocker = scratch.path() / "blocker";
  { std::ofstream file(blocker); file << "not a directory\n"; }

  Journal journal(blocker / "run");
  REQUIRE(journal.failed());
  const auto finished = journal.finish();
  REQUIRE_FALSE(finished.has_value());
  REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("cannot create"));

  // Recording into a journal that never opened must stay safe and must not
  // retroactively look successful.
  journal.record("sample", nlohmann::json::object());
  REQUIRE(journal.failed());
}

TEST_CASE("write_json reports a failure instead of leaving a partial file", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  Journal journal(directory);
  REQUIRE_FALSE(journal.failed());

  SECTION("a good write lands complete") {
    nlohmann::json document;
    document["status"] = "pass";
    document["events"] = 3;
    REQUIRE(journal.write_json("summary.json", document).has_value());

    const auto parsed = nlohmann::json::parse(read_file(directory / "summary.json"));
    REQUIRE(parsed.at("status").get<std::string>() == "pass");
    REQUIRE(parsed.at("events").get<int>() == 3);
    // Temp-and-rename: nothing half-written is left lying around to be read
    // as a result.
    REQUIRE_FALSE(std::filesystem::exists(directory / "summary.json.partial"));
  }

  SECTION("an unwritable destination is reported") {
    nlohmann::json document;
    document["status"] = "pass";
    const auto result = journal.write_json("missing-subdir/summary.json", document);
    REQUIRE_FALSE(result.has_value());
    REQUIRE_THAT(result.error(), Catch::Matchers::ContainsSubstring("summary.json"));
    REQUIRE_FALSE(std::filesystem::exists(directory / "missing-subdir/summary.json"));
  }

  REQUIRE(journal.finish().has_value());
}

TEST_CASE("publish_json never replaces a file and never shows a partial one", "[journal][m1.2]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  Journal journal(directory);
  REQUIRE_FALSE(journal.failed());
  const nlohmann::json document{{"port", 1234}};

  SECTION("a new file lands complete, with nothing left beside it") {
    REQUIRE(journal.publish_json("ready.json", document).has_value());
    CHECK(nlohmann::json::parse(read_file(directory / "ready.json")) == document);
    CHECK_FALSE(std::filesystem::exists(directory / "ready.json.partial"));
  }
  SECTION("a file already there is kept, and the call fails") {
    std::ofstream(directory / "ready.json") << "somebody else's";
    const auto result = journal.publish_json("ready.json", document);
    REQUIRE_FALSE(result.has_value());
    REQUIRE_THAT(result.error(), Catch::Matchers::ContainsSubstring("ready.json"));
    CHECK(read_file(directory / "ready.json") == "somebody else's");
    CHECK_FALSE(std::filesystem::exists(directory / "ready.json.partial"));
  }
  SECTION("a second publication is refused too") {
    REQUIRE(journal.publish_json("ready.json", document).has_value());
    REQUIRE_FALSE(journal.publish_json("ready.json", nlohmann::json{{"port", 1}}).has_value());
    CHECK(nlohmann::json::parse(read_file(directory / "ready.json")) == document);
  }
  SECTION("a place that cannot be written is reported") {
    REQUIRE_FALSE(journal.publish_json("missing/ready.json", document).has_value());
  }
  REQUIRE(journal.finish().has_value());
}

TEST_CASE("finish is idempotent and keeps its verdict", "[journal]") {
  const Scratch scratch;

  SECTION("a healthy journal stays healthy") {
    Journal journal(scratch.path() / "ok");
    journal.record("sample", nlohmann::json::object());
    REQUIRE(journal.finish().has_value());
    REQUIRE(journal.finish().has_value());
    REQUIRE_FALSE(journal.failed());
  }

  SECTION("a failed journal keeps failing") {
    Journal journal(scratch.path() / "bad", JournalLimits{.max_bytes = 8, .max_queued_items = 4});
    journal.record("sample", nlohmann::json{{"padding", std::string(64, 'x')}});
    const auto first = journal.finish();
    REQUIRE_FALSE(first.has_value());
    const auto second = journal.finish();
    REQUIRE_FALSE(second.has_value());
    REQUIRE(first.error() == second.error());
  }
}

TEST_CASE("a stalled writer blocks nobody and loses nothing quietly", "[journal]") {
#ifdef _WIN32
  SKIP(kNoFifoOnWindows);
#else
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  std::filesystem::create_directories(directory);

  // A FIFO standing in for a disk that has stopped accepting writes. Nothing
  // drains it, so once the pipe buffer fills the writer thread is stuck in
  // write() -- a stalled sink, reproduced exactly and without touching the
  // real filesystem's free space.
  const auto fifo = directory / "events.jsonl";
  REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
  const int reader = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
  REQUIRE(reader >= 0);

  {
    // The byte budget is set far out of reach so that the queue bound, not
    // the budget, is what this test observes.
    Journal journal(directory, JournalLimits{.max_bytes = 64 * 1024 * 1024,
                                             .max_queued_items = 32});
    REQUIRE_FALSE(journal.failed());

    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < 20000; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}, {"padding", std::string(64, 'x')}});
    }
    const auto elapsed = std::chrono::steady_clock::now() - started;

    // The whole reason for the writer thread: a caller on the relay's io
    // thread hands over an event and returns. If this ever becomes a wait on
    // the sink, the relay stalls whenever the disk does.
    REQUIRE(elapsed < std::chrono::seconds(10));
    REQUIRE(journal.events_recorded() == 20000);

    // With the sink stuck, 20000 events cannot have been written, and the
    // journal must say so rather than report a short file as a complete one.
    REQUIRE(journal.failed());
    REQUIRE_THAT(journal.failure(), Catch::Matchers::ContainsSubstring("queue"));
    REQUIRE_THAT(journal.failure(), Catch::Matchers::ContainsSubstring("32"));

    // Let the writer finish so finish() can join it; the point was the stall,
    // not a permanent hang.
    std::atomic<bool> draining{true};
    std::thread drain([&draining, reader] {
      std::array<char, 4096> buffer{};
      while (draining.load()) {
        const auto read_bytes = ::read(reader, buffer.data(), buffer.size());
        if (read_bytes < 0) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    });

    const auto finished = journal.finish();
    draining = false;
    drain.join();

    REQUIRE_FALSE(finished.has_value());
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("queue"));
  }

  ::close(reader);
#endif
}

TEST_CASE("a sink that fails mid-run is reported, not absorbed", "[journal]") {
#ifdef _WIN32
  SKIP(kNoFifoOnWindows);
#else
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  std::filesystem::create_directories(directory);

  // Same FIFO trick as the stalled writer, used the other way round: the
  // reader goes away, so every subsequent write fails with EPIPE. A sink that
  // starts refusing data part way through a run is the realistic disk failure
  // -- and it must never be absorbed into a successful-looking artifact.
  const auto fifo = directory / "events.jsonl";
  REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
  const int reader = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
  REQUIRE(reader >= 0);

  static_cast<void>(ignore_sigpipe); // EPIPE is an error here, not a signal

  {
    Journal journal(directory, JournalLimits{.max_bytes = 64 * 1024 * 1024,
                                             .max_queued_items = 65536});
    REQUIRE_FALSE(journal.failed());
    ::close(reader);

    // Comfortably more than a pipe buffer, so the stream cannot hold it all
    // and a real write must be attempted.
    for (int i = 0; i < 4000; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}, {"padding", std::string(64, 'x')}});
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!journal.failed() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(journal.failed());
    REQUIRE_THAT(journal.failure(), Catch::Matchers::ContainsSubstring("writing"));

    const auto finished = journal.finish();
    REQUIRE_FALSE(finished.has_value());
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("writing"));
    // A failure the writer reported itself is known: serve classifies the
    // evidence as incomplete, not unknown (P1.1.1 G6).
    CHECK_FALSE(journal.writer_abandoned());
  }
#endif
}

TEST_CASE("finish gives up on a writer that cannot finish", "[journal]") {
#ifdef _WIN32
  SKIP(kNoFifoOnWindows);
#else
  // Regression, M0.7 control review. `finish` used to join unconditionally.
  // A sink that stops accepting data blocks the writer inside write(), and a
  // join with no deadline turned that into a process nobody could kill --
  // the one outcome worse than an ERROR for a tool whose whole contract is
  // that it always classifies.
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  std::filesystem::create_directories(directory);

  const auto fifo = directory / "events.jsonl";
  REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
  const int reader = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
  REQUIRE(reader >= 0);

  std::chrono::steady_clock::duration elapsed{};
  {
    // Bounds generous enough that neither the queue nor the budget can latch
    // first: the stall itself has to be what gets reported.
    Journal journal(directory, JournalLimits{.max_bytes = 64 * 1024 * 1024,
                                             .max_queued_items = 1'000'000,
                                             .finish_timeout = std::chrono::milliseconds(300)});
    REQUIRE_FALSE(journal.failed());

    // Comfortably more than a pipe buffer, so the writer is certainly stuck
    // inside a write by the time finish is called.
    for (int i = 0; i < 4000; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}, {"padding", std::string(64, 'x')}});
    }

    const auto started = std::chrono::steady_clock::now();
    const auto finished = journal.finish();
    elapsed = std::chrono::steady_clock::now() - started;

    REQUIRE_FALSE(finished.has_value());
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("did not finish"));
    REQUIRE_THAT(finished.error(), Catch::Matchers::ContainsSubstring("300"));
    // The stall is latched as abandonment: what reached the file is not
    // known, which serve reports as evidence completeness unknown (P1.1.1 G6).
    CHECK(journal.writer_abandoned());
    // A second call repeats the verdict instead of waiting again.
    const auto again = journal.finish();
    REQUIRE_FALSE(again.has_value());
    REQUIRE(again.error() == finished.error());
  }
  // Destroying the journal while its writer is still blocked must not hang
  // either: reaching this line at all is the assertion.
  CHECK(elapsed < std::chrono::seconds(5));
  CHECK(elapsed >= std::chrono::milliseconds(250));

  // Let the abandoned writer out of its write so it can finish and exit. The
  // read end is deliberately not closed: closing it would turn the next write
  // that thread makes into EPIPE, and the thread is no longer anybody's to
  // wait for. One leaked descriptor for the rest of the test binary is the
  // cheaper trade.
  std::array<char, 65536> buffer{};
  auto quiet_since = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - quiet_since < std::chrono::milliseconds(200)) {
    if (::read(reader, buffer.data(), buffer.size()) > 0) {
      quiet_since = std::chrono::steady_clock::now();
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
#endif
}

TEST_CASE("bytes_written counts only bytes the sink accepted", "[journal]") {
#ifdef _WIN32
  SKIP(kNoFifoOnWindows);
#else
  // Regression, M0.7 control review. The counter used to advance on every
  // attempt, so a journal whose sink was refusing data still reported it as
  // written -- the journal misreporting itself.
  const Scratch scratch;
  const auto directory = scratch.path() / "run";
  std::filesystem::create_directories(directory);

  const auto fifo = directory / "events.jsonl";
  REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
  const int reader = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
  REQUIRE(reader >= 0);
  static_cast<void>(ignore_sigpipe);

  {
    Journal journal(directory, JournalLimits{.max_bytes = 64 * 1024 * 1024,
                                             .max_queued_items = 1'000'000});
    ::close(reader); // every write from here on fails with EPIPE

    for (int i = 0; i < 4000; ++i) {
      journal.record("sample", nlohmann::json{{"index", i}, {"padding", std::string(64, 'x')}});
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!journal.failed() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(journal.failed());

    const auto finished = journal.finish();
    REQUIRE_FALSE(finished.has_value());

    // Positive control on the other side of the same counter: the file really
    // is shorter than what was recorded, and the counter agrees with the file
    // rather than with the attempt.
    REQUIRE(journal.events_recorded() == 4000);
    CHECK(journal.bytes_written() < 4000 * 64);
  }
#endif
}

TEST_CASE("an externally raised failure is latched like any other", "[journal]") {
  const Scratch scratch;
  Journal journal(scratch.path() / "run");
  REQUIRE_FALSE(journal.failed());

  journal.fail("the evidence outgrew its bound");
  CHECK(journal.failed());
  CHECK(journal.failure() == "the evidence outgrew its bound");

  // First failure wins: the thing that went wrong first is the one worth
  // reporting, and a later one must not paper over it.
  journal.fail("something else");
  CHECK(journal.failure() == "the evidence outgrew its bound");

  const auto finished = journal.finish();
  REQUIRE_FALSE(finished.has_value());
  CHECK(finished.error() == "the evidence outgrew its bound");
}

// The order on disk is the order the ids were handed out.
//
// The regression behind this: `record` allocated the id under the mutex,
// released it to serialise the JSON, and took it again to queue the line. A
// thread preempted between those two acquisitions wrote an older id after a
// newer one. Ids stayed unique and nothing was lost, so no verdict was wrong,
// but the artifact contradicted its own documentation -- and an auditor who
// reads events.jsonl top to bottom is reading the record of what happened.
TEST_CASE("events reach the file in the order their ids were handed out", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";

  constexpr int kThreads = 8;
  constexpr int kPerThread = 400;
  {
    Journal journal(directory);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&journal, t] {
        for (int i = 0; i < kPerThread; ++i) {
          nlohmann::json context;
          context["thread"] = t;
          context["index"] = i;
          // Padding makes serialisation take long enough that a split between
          // allocating the id and queueing the line is actually hit.
          context["padding"] = std::string(256, 'x');
          journal.record("sample", context);
        }
      });
    }
    for (auto &thread : threads) {
      thread.join();
    }
    REQUIRE(journal.finish().has_value());
    REQUIRE_FALSE(journal.failed());
  }

  const auto events = read_events(directory);
  REQUIRE(events.size() == kThreads * kPerThread);
  std::uint64_t expected = 1;
  for (std::size_t line = 0; line < events.size(); ++line) {
    const auto id = events[line].at("event_id").get<std::uint64_t>();
    INFO("line " << line + 1 << " carries event_id " << id << ", expected " << expected);
    REQUIRE(id == expected);
    ++expected;
  }
}

// A reserved wire offset names the bytes that were reserved with it.
//
// Same regression, and the dangerous half: `append_wire` reserved the offset
// under the mutex and queued the payload under a later one. Two threads could
// reserve 0 and N and then queue in the opposite order, so the writer put the
// second frame's bytes at offset 0 and the first frame's at offset N. Every
// span in events.jsonl would then point at the wrong bytes -- silently, with
// failed() still false. That is evidence that lies, which is the one failure
// this project cannot tolerate.
TEST_CASE("a wire span names the bytes it was reserved for, under contention", "[journal]") {
  const Scratch scratch;
  const auto directory = scratch.path() / "run";

  constexpr int kThreads = 8;
  constexpr int kPerThread = 200;
  // Every payload is distinct, so a span pointing at the wrong bytes cannot
  // be mistaken for a correct one. The earlier concurrency test writes the
  // same two bytes from every thread, which is why it never caught this.
  std::vector<std::vector<std::pair<Span, std::string>>> written(kThreads);
  {
    Journal journal(directory);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&journal, &written, t] {
        for (int i = 0; i < kPerThread; ++i) {
          // Varying lengths too: equal-sized payloads would let a swap of two
          // spans still land on a plausible boundary.
          const std::string payload =
              std::format("<t{}:{}:{}>", t, i, std::string(static_cast<std::size_t>(i % 17), 'z'));
          const Span span = journal.append_wire(Stream::client_to_broker, payload);
          written[static_cast<std::size_t>(t)].emplace_back(span, payload);
        }
      });
    }
    for (auto &thread : threads) {
      thread.join();
    }
    REQUIRE(journal.finish().has_value());
    REQUIRE_FALSE(journal.failed());
  }

  const auto bytes = read_file(directory / "wire.c2b.fix");
  std::size_t total = 0;
  for (const auto &per_thread : written) {
    REQUIRE(per_thread.size() == kPerThread);
    for (const auto &[span, payload] : per_thread) {
      REQUIRE(span.length == payload.size());
      REQUIRE(span.offset + span.length <= bytes.size());
      INFO("span at " << span.offset << " length " << span.length);
      REQUIRE(bytes.substr(span.offset, span.length) == payload);
      total += payload.size();
    }
  }
  // And the spans account for the file exactly: nothing unclaimed, nothing
  // claimed twice.
  REQUIRE(total == bytes.size());
}
