#include "faulthex/trace/journal.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace faulthex::trace {
namespace {

using Clock = std::chrono::steady_clock;

/// UTC, millisecond precision, matching the FIX timestamp shape so a journal
/// line and a wire log line can be read side by side.
std::string utc_now() {
  const auto now = std::chrono::system_clock::now();
  return std::format("{:%Y%m%d-%H:%M:%S}", std::chrono::floor<std::chrono::milliseconds>(now));
}

struct Item {
  enum class Kind : std::uint8_t { event, wire_c2b, wire_b2c };
  Kind kind{};
  std::string payload;
};

} // namespace

std::string_view to_string(Stream stream) noexcept {
  switch (stream) {
  case Stream::client_to_broker: return "c2b";
  case Stream::broker_to_client: return "b2c";
  }
  return "unknown";
}

struct Journal::Impl {
  Impl(std::filesystem::path dir, JournalLimits lim)
      : directory(std::move(dir)),
        limits(lim),
        started(Clock::now()) {}

  std::filesystem::path directory;
  JournalLimits limits;
  Clock::time_point started;

  mutable std::mutex mutex;
  std::condition_variable work;
  std::deque<Item> queue;
  std::uint64_t next_event_id{1};
  std::uint64_t offset_c2b{0};
  std::uint64_t offset_b2c{0};
  /// Every byte the journal has agreed to write, drained or not: this is the
  /// artifact budget, so it never goes back down.
  std::uint64_t accepted_bytes{0};
  std::uint64_t written_bytes{0};
  std::uint64_t events{0};
  std::string failure;
  bool stopping{false};
  bool finished{false};

  std::ofstream events_file;
  std::ofstream wire_c2b;
  std::ofstream wire_b2c;
  std::thread writer;

  /// Latches the first failure. Later ones do not overwrite it: the first
  /// thing that went wrong is the one worth reporting.
  void fail(std::string reason) {
    if (failure.empty()) {
      failure = std::move(reason);
    }
  }

  void fail_locked(std::string reason) {
    const std::lock_guard lock(mutex);
    fail(std::move(reason));
  }

  /// Appends to the queue if there is room. Returns false when the journal has
  /// given up, which is latched as a failure rather than dropped.
  bool enqueue(Item item) noexcept {
    try {
      const std::lock_guard lock(mutex);
      if (queue.size() >= limits.max_queued_items) {
        fail(std::format(
            "journal queue reached {} items; the writer cannot keep up and evidence would be lost",
            limits.max_queued_items));
        return false;
      }
      const std::uint64_t size = item.payload.size();
      if (accepted_bytes + size > limits.max_bytes) {
        fail(std::format(
            "artifact budget of {} bytes exceeded; refusing to truncate silently",
            limits.max_bytes));
        return false;
      }
      accepted_bytes += size;
      queue.push_back(std::move(item));
      work.notify_one();
      return true;
    } catch (const std::exception &e) {
      fail_locked(std::format("journal enqueue failed: {}", e.what()));
      return false;
    } catch (...) {
      fail_locked("journal enqueue failed");
      return false;
    }
  }

  void drain() {
    std::unique_lock lock(mutex);
    while (true) {
      work.wait(lock, [this] { return !queue.empty() || stopping; });
      if (queue.empty()) {
        if (stopping) {
          return;
        }
        continue;
      }
      Item item = std::move(queue.front());
      queue.pop_front();
      lock.unlock();

      std::ofstream *sink = nullptr;
      switch (item.kind) {
      case Item::Kind::event:    sink = &events_file; break;
      case Item::Kind::wire_c2b: sink = &wire_c2b; break;
      case Item::Kind::wire_b2c: sink = &wire_b2c; break;
      }
      sink->write(item.payload.data(), static_cast<std::streamsize>(item.payload.size()));

      lock.lock();
      written_bytes += item.payload.size();
      if (!sink->good()) {
        fail(std::format("writing {} bytes to the journal failed", item.payload.size()));
      }
    }
  }
};

Journal::Journal(std::filesystem::path directory, JournalLimits limits)
    : impl_(std::make_unique<Impl>(std::move(directory), limits)) {
  std::error_code ec;
  std::filesystem::create_directories(impl_->directory, ec);
  if (ec) {
    impl_->fail(std::format("cannot create {}: {}", impl_->directory.string(), ec.message()));
    return;
  }

  const auto open = [&](std::ofstream &file, const char *name) {
    file.open(impl_->directory / name, std::ios::binary | std::ios::trunc);
    if (!file) {
      impl_->fail(std::format("cannot open {}", (impl_->directory / name).string()));
    }
  };
  open(impl_->events_file, "events.jsonl");
  open(impl_->wire_c2b, "wire.c2b.fix");
  open(impl_->wire_b2c, "wire.b2c.fix");
  if (!impl_->failure.empty()) {
    return;
  }

  impl_->writer = std::thread([impl = impl_.get()] { impl->drain(); });
}

Journal::~Journal() {
  const auto ignored = finish();
  (void)ignored;
}

std::uint64_t Journal::record(std::string_view type, const nlohmann::json &context) noexcept {
  std::uint64_t id = 0;
  std::string line;
  try {
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - impl_->started);
    {
      const std::lock_guard lock(impl_->mutex);
      id = impl_->next_event_id++;
      impl_->events += 1;
    }
    nlohmann::json event;
    event["event_id"] = id;
    event["elapsed_ms"] = elapsed.count();
    event["utc"] = utc_now();
    event["type"] = type;
    event["context"] = context;
    line = event.dump();
    line.push_back('\n');
  } catch (const std::exception &e) {
    impl_->fail_locked(std::format("journal could not serialise {}: {}", type, e.what()));
    return id;
  } catch (...) {
    impl_->fail_locked(std::format("journal could not serialise {}", type));
    return id;
  }
  impl_->enqueue(Item{.kind = Item::Kind::event, .payload = std::move(line)});
  return id;
}

Span Journal::append_wire(Stream stream, std::string_view bytes) noexcept {
  const bool c2b = stream == Stream::client_to_broker;
  Span span{};
  {
    const std::lock_guard lock(impl_->mutex);
    std::uint64_t &offset = c2b ? impl_->offset_c2b : impl_->offset_b2c;
    span.offset = offset;
    span.length = bytes.size();
    offset += bytes.size();
  }
  impl_->enqueue(Item{
      .kind = c2b ? Item::Kind::wire_c2b : Item::Kind::wire_b2c,
      .payload = std::string{bytes}});
  return span;
}

std::expected<void, std::string>
Journal::write_json(std::string_view filename, const nlohmann::json &document) noexcept {
  const auto final_path = impl_->directory / filename;
  const auto temporary = impl_->directory / std::format("{}.partial", filename);
  try {
    {
      std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
      if (!file) {
        return std::unexpected(std::format("cannot open {}", temporary.string()));
      }
      file << document.dump(2) << '\n';
      file.flush();
      if (!file.good()) {
        return std::unexpected(std::format("writing {} failed", temporary.string()));
      }
    }
    // Temp-and-rename: a reader never sees a half-written summary, and a run
    // that dies mid-write leaves no file that looks complete.
    std::error_code ec;
    std::filesystem::rename(temporary, final_path, ec);
    if (ec) {
      return std::unexpected(
          std::format("cannot rename {} to {}: {}", temporary.string(), final_path.string(),
                      ec.message()));
    }
  } catch (const std::exception &e) {
    return std::unexpected(std::format("writing {} failed: {}", final_path.string(), e.what()));
  }
  return {};
}

bool Journal::failed() const noexcept {
  const std::lock_guard lock(impl_->mutex);
  return !impl_->failure.empty();
}

std::string Journal::failure() const {
  const std::lock_guard lock(impl_->mutex);
  return impl_->failure;
}

std::uint64_t Journal::events_recorded() const noexcept {
  const std::lock_guard lock(impl_->mutex);
  return impl_->events;
}

std::uint64_t Journal::bytes_written() const noexcept {
  const std::lock_guard lock(impl_->mutex);
  return impl_->written_bytes;
}

const std::filesystem::path &Journal::directory() const noexcept { return impl_->directory; }

std::expected<void, std::string> Journal::finish() noexcept {
  {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->finished) {
      return impl_->failure.empty() ? std::expected<void, std::string>{}
                                    : std::unexpected(impl_->failure);
    }
    impl_->finished = true;
    impl_->stopping = true;
  }
  impl_->work.notify_all();
  if (impl_->writer.joinable()) {
    impl_->writer.join();
  }

  for (std::ofstream *file : {&impl_->events_file, &impl_->wire_c2b, &impl_->wire_b2c}) {
    if (file->is_open()) {
      file->flush();
      if (!file->good()) {
        impl_->fail_locked("flushing the journal failed");
      }
      file->close();
      if (file->fail()) {
        impl_->fail_locked("closing the journal failed");
      }
    }
  }

  const std::lock_guard lock(impl_->mutex);
  if (!impl_->failure.empty()) {
    return std::unexpected(impl_->failure);
  }
  return {};
}

} // namespace faulthex::trace
