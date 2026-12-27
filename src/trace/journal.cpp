#include "faulthex/trace/journal.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <initializer_list>
#include <format>
#include <fstream>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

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
  /// `finish` gave up on the writer: what reached the files is not known.
  bool abandoned{false};
  /// Set by the writer thread as the last thing it does. `finish` waits on
  /// this rather than on join(), because join() has no deadline and a sink
  /// that stopped accepting data has no deadline either.
  bool drained{false};
  std::condition_variable drained_signal;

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
  ///
  /// `mutex` must already be held. Callers that reserve something first -- an
  /// event id, a wire offset -- queue through this, under the same acquisition
  /// that reserved it, so the order on disk is the order the reservations were
  /// handed out. Reserving and queueing under separate acquisitions let a
  /// preempted thread write an older id, or an earlier offset's bytes, after a
  /// newer one.
  bool enqueue_locked(Item item) {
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
  }

  void drain() {
    std::unique_lock lock(mutex);
    while (!queue.empty() || !stopping) {
      work.wait(lock, [this] { return !queue.empty() || stopping; });
      if (queue.empty()) {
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
      // The only unbounded wait in the journal, and the reason `finish` has
      // a deadline: a sink that stops accepting data blocks here.
      sink->write(item.payload.data(), static_cast<std::streamsize>(item.payload.size()));
      const bool landed = sink->good();

      lock.lock();
      if (landed) {
        // Counted only when the write succeeded. A byte count that includes
        // bytes the sink refused would be the journal lying about itself.
        written_bytes += item.payload.size();
      } else {
        fail(std::format("writing {} bytes to the journal failed", item.payload.size()));
      }
    }
    drained = true;
    lock.unlock();
    drained_signal.notify_all();
  }
};

Journal::Journal(std::filesystem::path directory, JournalLimits limits)
    : impl_(std::make_shared<Impl>(std::move(directory), limits)) {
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

  // The thread holds its own reference. If `finish` ever has to abandon it,
  // the state it is writing into stays alive for as long as it does.
  impl_->writer = std::thread([impl = impl_] { impl->drain(); });
}

Journal::~Journal() {
  const auto ignored = finish();
  (void)ignored;
}

std::uint64_t Journal::record(std::string_view type, const nlohmann::json &context) noexcept {
  std::uint64_t id = 0;
  try {
    // Read the clock before the lock: it touches nothing shared, and holding
    // the mutex for it would serialise threads on a syscall.
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - impl_->started);
    auto stamp = utc_now();

    // One acquisition for the id and the line both. Serialising under the
    // mutex costs microseconds on a few hundred bytes; doing it between two
    // acquisitions cost the file its order.
    const std::lock_guard lock(impl_->mutex);
    id = impl_->next_event_id++;
    impl_->events += 1;

    nlohmann::json event;
    event["event_id"] = id;
    event["elapsed_ms"] = elapsed.count();
    event["utc"] = std::move(stamp);
    event["type"] = type;
    event["context"] = context;
    std::string line = event.dump();
    line.push_back('\n');
    impl_->enqueue_locked(Item{.kind = Item::Kind::event, .payload = std::move(line)});
  } catch (const std::exception &e) {
    // The lock_guard above has already unwound, so latching is safe here.
    impl_->fail_locked(std::format("journal could not record {}: {}", type, e.what()));
  } catch (...) {
    impl_->fail_locked(std::format("journal could not record {}", type));
  }
  return id;
}

Span Journal::append_wire(Stream stream, std::string_view bytes) noexcept {
  const bool c2b = stream == Stream::client_to_broker;
  Span span{};
  try {
    // Copied before the lock. This function is noexcept, so an allocation
    // failure here has to become a latched journal failure rather than a
    // terminate -- and copying outside the mutex keeps the hold short.
    std::string payload{bytes};

    // The offset is reserved and the bytes are queued under one acquisition.
    // Split across two, two threads could reserve 0 and N and queue in the
    // opposite order, and then every span in events.jsonl would name the
    // wrong bytes -- quietly, with failed() still false.
    const std::lock_guard lock(impl_->mutex);
    std::uint64_t &offset = c2b ? impl_->offset_c2b : impl_->offset_b2c;
    span.offset = offset;
    span.length = bytes.size();
    offset += bytes.size();
    impl_->enqueue_locked(Item{
        .kind = c2b ? Item::Kind::wire_c2b : Item::Kind::wire_b2c,
        .payload = std::move(payload)});
  } catch (const std::exception &e) {
    impl_->fail_locked(std::format("journal could not record {} wire bytes: {}", bytes.size(), e.what()));
  } catch (...) {
    impl_->fail_locked("journal could not record wire bytes");
  }
  return span;
}

namespace {

/// Gives `from` the name `to` unless something already has that name. One step
/// for any reader: the whole file under its final name, or nothing.
std::error_code rename_if_absent(const std::filesystem::path &from, const std::filesystem::path &to) {
#ifdef _WIN32
  // Without MOVEFILE_REPLACE_EXISTING an existing target is an error.
  if (::MoveFileExW(from.c_str(), to.c_str(), 0) == 0) {
    return {static_cast<int>(::GetLastError()), std::system_category()};
  }
  return {};
#else
  // rename() would replace the target; link() refuses to.
  std::error_code ec;
  std::filesystem::create_hard_link(from, to, ec);
  if (!ec) {
    std::error_code ignored; // a leftover second name does no harm
    std::filesystem::remove(from, ignored);
    return {};
  }
  if (ec != std::errc::operation_not_permitted && ec != std::errc::operation_not_supported
      && ec != std::errc::function_not_supported) {
    return ec;
  }
  // A file system without hard links. The run owns its directory, so nothing
  // of the run can take the name between the check and the rename.
  std::error_code status;
  if (std::filesystem::exists(std::filesystem::symlink_status(to, status))) {
    return std::make_error_code(std::errc::file_exists);
  }
  std::filesystem::rename(from, to, ec);
  return ec;
#endif
}

std::error_code replace(const std::filesystem::path &from, const std::filesystem::path &to) {
  std::error_code ec;
  std::filesystem::rename(from, to, ec);
  return ec;
}

/// Temp-and-rename: a reader never sees a half-written file, and a run that
/// dies mid-write leaves no file that looks complete.
std::expected<void, std::string>
write_whole(const std::filesystem::path &final_path, const nlohmann::json &document,
            std::error_code (*give_name)(const std::filesystem::path &, const std::filesystem::path &)) {
  auto temporary = final_path;
  temporary += ".partial";
  const auto failed = [&](std::string why) -> std::expected<void, std::string> {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return std::unexpected(std::move(why));
  };
  try {
    {
      std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
      if (!file) {
        return std::unexpected(std::format("cannot open {}", temporary.string()));
      }
      file << document.dump(2) << '\n';
      file.close();
      if (!file.good()) {
        return failed(std::format("writing {} failed", temporary.string()));
      }
    }
    if (const auto ec = give_name(temporary, final_path); ec) {
      return failed(std::format("cannot rename {} to {}: {}", temporary.string(), final_path.string(), ec.message()));
    }
  } catch (const std::exception &e) {
    return failed(std::format("writing {} failed: {}", final_path.string(), e.what()));
  }
  return {};
}

} // namespace

std::expected<void, std::string>
Journal::write_json(std::string_view filename, const nlohmann::json &document) {
  return write_whole(impl_->directory / filename, document, replace);
}

std::expected<void, std::string>
Journal::publish_json(std::string_view filename, const nlohmann::json &document) {
  return write_whole(impl_->directory / filename, document, rename_if_absent);
}

void Journal::fail(std::string reason) noexcept {
  try {
    impl_->fail_locked(std::move(reason));
  } catch (...) {
    // Nothing useful is left to say if even latching the reason fails.
  }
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

bool Journal::writer_abandoned() const noexcept {
  const std::lock_guard lock(impl_->mutex);
  return impl_->abandoned;
}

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

  bool drained = true;
  if (impl_->writer.joinable()) {
    {
      std::unique_lock lock(impl_->mutex);
      drained = impl_->drained_signal.wait_for(
          lock, impl_->limits.finish_timeout, [this] { return impl_->drained; });
      if (!drained) {
        impl_->abandoned = true;
        impl_->fail(std::format(
            "the journal writer did not finish within {} ms; the sink has stopped accepting data",
            impl_->limits.finish_timeout.count()));
      }
    }
    if (drained) {
      impl_->writer.join();
    } else {
      // Abandoned, not joined. The thread may still be inside write(), and a
      // join with no deadline is how a diagnosable error becomes a hang. It
      // keeps its own reference to the state it is using.
      impl_->writer.detach();
    }
  }

  // Only when the writer is known to be done. Touching a stream it may still
  // be writing into would be a data race, and flushing one is pointless when
  // the thing underneath it has stopped reading.
  //
  // The condition is a statement rather than part of the range. Selecting
  // between two std::initializer_list prvalues in the range expression
  // extends the lifetime of the list object but not of the backing array it
  // points into: the array dies at the end of the full-expression, and the
  // loop body then reads through pointers into it. GCC 14 reports that as
  // -Wdangling-pointer; GCC 16 and Clang do not, which is how it survived.
  if (drained) {
    std::ofstream *const files[] = {
        &impl_->events_file, &impl_->wire_c2b, &impl_->wire_b2c};
    for (std::ofstream *file : files) {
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
  }

  const std::lock_guard lock(impl_->mutex);
  if (!impl_->failure.empty()) {
    return std::unexpected(impl_->failure);
  }
  return {};
}

} // namespace faulthex::trace
