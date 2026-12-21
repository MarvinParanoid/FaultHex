#pragma once

// Test support for the M0.3 relay integration tests.
//
// Everything here drives REAL loopback TCP sockets. There is no in-memory
// substitute for the relay's transport: the properties under test -- partial
// writes, coalesced reads, backpressure against a stalled reader, EOF and
// half-close -- only exist on a real socket.
//
// Synchronisation is event-driven throughout. Tests wait on observer callbacks
// or on bytes actually arriving, never on a sleep, so a slow machine makes a
// test slower rather than flaky.

#include "faulthex/wire/proxy.hpp"

#include <asio/connect.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/read.hpp>
#include <asio/write.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace faulthex::test {

using namespace std::chrono_literals;

/// Generous enough that a loaded or sanitised machine does not go red, short
/// enough that a genuine hang is reported as a failure rather than hanging CTest.
inline constexpr auto kWait = 10s;

/// Records every proxy event and lets tests block until a predicate over the
/// recorded history becomes true.
class RecordingObserver : public wire::ProxyObserver {
public:
  struct Observed {
    wire::ConnectionId id{};
    wire::Direction direction{};
    std::string msg_type;
    std::uint64_t seq_num{};
    std::optional<std::string> exec_id;
    std::string bytes;
  };
  struct Forwarded {
    wire::ConnectionId id{};
    wire::Direction direction{};
    std::string msg_type;
    std::uint64_t seq_num{};
    std::size_t bytes{};
  };
  struct Decided {
    wire::Direction direction{};
    std::string msg_type;
    std::uint64_t seq_num{};
    wire::Decision decision{};
  };
  struct Closed {
    wire::ConnectionId id{};
    wire::CloseReason reason{};
    std::string detail;
  };

  void on_connection_open(wire::ConnectionId id) override {
    const std::lock_guard lock(mutex_);
    opened.push_back(id);
    cv_.notify_all();
  }

  void on_frame_observed(wire::ConnectionId id, wire::Direction d, const wire::Frame &f) override {
    const std::lock_guard lock(mutex_);
    observed.push_back(Observed{
        .id = id, .direction = d, .msg_type = f.meta.msg_type,
        .seq_num = f.meta.seq_num, .exec_id = f.meta.exec_id, .bytes = f.bytes});
    cv_.notify_all();
  }

  void on_fault_decision(
      wire::ConnectionId, wire::Direction d, const wire::FrameMeta &m, wire::Decision decision) override {
    const std::lock_guard lock(mutex_);
    decided.push_back(Decided{
        .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num, .decision = decision});
    cv_.notify_all();
  }

  void on_fault_injected(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m, std::string_view bytes) override {
    const std::lock_guard lock(mutex_);
    injected.push_back(Observed{
        .id = id, .direction = d, .msg_type = m.msg_type,
        .seq_num = m.seq_num, .exec_id = m.exec_id, .bytes = std::string{bytes}});
    cv_.notify_all();
  }

  struct WriteFailure {
    wire::Direction direction{};
    std::string msg_type;
    std::uint64_t seq_num{};
    std::size_t written{};
    std::size_t expected{};
    std::string reason;
  };

  void on_frame_enqueued(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m, std::size_t n) override {
    const std::lock_guard lock(mutex_);
    enqueued.push_back(Forwarded{
        .id = id, .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num, .bytes = n});
    cv_.notify_all();
  }

  void on_frame_write_failed(
      wire::ConnectionId, wire::Direction d, const wire::FrameMeta &m, std::size_t written,
      std::size_t expected, std::string_view reason) override {
    const std::lock_guard lock(mutex_);
    write_failures.push_back(WriteFailure{
        .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num, .written = written,
        .expected = expected, .reason = std::string{reason}});
    cv_.notify_all();
  }

  void on_frame_abandoned(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m, std::size_t n) override {
    const std::lock_guard lock(mutex_);
    abandoned.push_back(Forwarded{
        .id = id, .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num, .bytes = n});
    cv_.notify_all();
  }

  void on_frame_forwarded(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m, std::size_t n) override {
    const std::lock_guard lock(mutex_);
    forwarded.push_back(Forwarded{
        .id = id, .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num, .bytes = n});
    cv_.notify_all();
  }

  void on_connection_close(wire::ConnectionId id, wire::CloseReason reason, std::string_view detail) override {
    const std::lock_guard lock(mutex_);
    closed.push_back(Closed{.id = id, .reason = reason, .detail = std::string{detail}});
    cv_.notify_all();
  }

  void on_error(wire::ConnectionId, std::string_view message) override {
    const std::lock_guard lock(mutex_);
    errors.emplace_back(message);
    cv_.notify_all();
  }

  /// Blocks until `pred` holds over the recorded history, or the wait expires.
  template <typename Pred>
  [[nodiscard]] bool wait_for(Pred pred, std::chrono::milliseconds timeout = kWait) {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] { return pred(); });
  }

  [[nodiscard]] bool wait_forwarded(std::size_t count, std::chrono::milliseconds timeout = kWait) {
    return wait_for([&] { return forwarded.size() >= count; }, timeout);
  }
  [[nodiscard]] bool wait_observed(std::size_t count, std::chrono::milliseconds timeout = kWait) {
    return wait_for([&] { return observed.size() >= count; }, timeout);
  }
  [[nodiscard]] bool wait_closed(std::size_t count, std::chrono::milliseconds timeout = kWait) {
    return wait_for([&] { return closed.size() >= count; }, timeout);
  }
  [[nodiscard]] bool wait_injected(std::size_t count, std::chrono::milliseconds timeout = kWait) {
    return wait_for([&] { return injected.size() >= count; }, timeout);
  }

  /// Snapshot under the same lock the callbacks use.
  template <typename Fn>
  auto with_lock(Fn fn) {
    const std::lock_guard lock(mutex_);
    return fn();
  }

  std::vector<wire::ConnectionId> opened;
  std::vector<Observed> observed;
  std::vector<Decided> decided;
  std::vector<Observed> injected;
  std::vector<Forwarded> forwarded;
  std::vector<Forwarded> enqueued;
  std::vector<Forwarded> abandoned;
  std::vector<WriteFailure> write_failures;
  std::vector<Closed> closed;
  std::vector<std::string> errors;

private:
  std::mutex mutex_;
  std::condition_variable cv_;
};

/// A blocking TCP endpoint used as the far side of the relay. Deliberately
/// synchronous: a test needs to read exactly N bytes, or stop reading entirely,
/// at a moment of its choosing.
class BlockingPeer {
public:
  explicit BlockingPeer(asio::io_context &io)
      : socket_(io) {}

  [[nodiscard]] asio::ip::tcp::socket &socket() noexcept { return socket_; }

  void connect(std::uint16_t port) {
    socket_.connect(asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), port});
  }

  void write(std::string_view bytes) {
    asio::write(socket_, asio::buffer(bytes.data(), bytes.size()));
  }

  /// Reads exactly `n` bytes or throws when the peer closes first.
  [[nodiscard]] std::string read_exactly(std::size_t n) {
    std::string out(n, '\0');
    asio::read(socket_, asio::buffer(out.data(), n));
    return out;
  }

  /// Reads until the peer closes. This is how a test proves a frame was never
  /// delivered: everything that ever arrived is in the returned string.
  [[nodiscard]] std::string read_until_eof() {
    std::string out;
    std::array<char, 4096> buf{};
    while (true) {
      std::error_code ec;
      const std::size_t n = socket_.read_some(asio::buffer(buf), ec);
      out.append(buf.data(), n);
      if (ec) {
        return out;
      }
    }
  }

  void close() {
    std::error_code ignored;
    socket_.close(ignored);
  }

  void shutdown_send() {
    std::error_code ignored;
    socket_.shutdown(asio::ip::tcp::socket::shutdown_send, ignored);
  }

private:
  asio::ip::tcp::socket socket_;
};

/// Stands in for the broker acceptor: binds 127.0.0.1:0 and accepts one
/// connection at a time on a background thread.
class UpstreamServer {
public:
  explicit UpstreamServer(asio::io_context &io)
      : io_(io),
        acceptor_(io, asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0}) {}

  [[nodiscard]] std::uint16_t port() const { return acceptor_.local_endpoint().port(); }

  /// Blocks until the relay connects, returning the accepted socket.
  [[nodiscard]] std::unique_ptr<BlockingPeer> accept() {
    auto peer = std::make_unique<BlockingPeer>(io_);
    acceptor_.accept(peer->socket());
    return peer;
  }

  void close() {
    std::error_code ignored;
    acceptor_.close(ignored);
  }

private:
  asio::io_context &io_;
  asio::ip::tcp::acceptor acceptor_;
};

/// Builds a well-formed FIX 4.4 frame with a correct BodyLength and CheckSum.
inline std::string make_frame(const std::vector<std::string> &fields) {
  std::string body;
  for (const auto &f : fields) {
    body += f;
    body += wire::kSoh;
  }
  const std::string head =
      "8=FIX.4.4" + std::string(1, wire::kSoh) + "9=" + std::to_string(body.size()) + std::string(1, wire::kSoh);
  const std::string without_trailer = head + body;
  unsigned sum = 0;
  for (const char c : without_trailer) {
    sum += static_cast<unsigned char>(c);
  }
  char trailer[8];
  std::snprintf(trailer, sizeof trailer, "10=%03u%c", sum % 256U, wire::kSoh);
  return without_trailer + trailer;
}

/// The M0 partial-fill ExecutionReport the fault targets.
inline std::string trade_frame(std::uint64_t seq = 3, const std::string &exec_id = "TRADE-001") {
  return make_frame({"35=8", "34=" + std::to_string(seq), "49=BROKER", "52=20260101-00:00:00", "56=CLIENT",
                     "6=10", "14=40", "17=" + exec_id, "31=10", "32=40", "37=BROKER-001", "38=100", "39=1",
                     "54=1", "150=F", "151=60"});
}

inline std::string ack_frame(std::uint64_t seq = 2) {
  return make_frame({"35=8", "34=" + std::to_string(seq), "49=BROKER", "52=20260101-00:00:00", "56=CLIENT",
                     "6=0", "14=0", "17=ACK-001", "37=BROKER-001", "38=100", "39=0", "54=1", "150=0", "151=100"});
}

inline std::string heartbeat_frame(std::uint64_t seq, const char *sender = "CLIENT", const char *target = "BROKER") {
  return make_frame({"35=0", "34=" + std::to_string(seq), std::string("49=") + sender,
                     "52=20260101-00:00:00", std::string("56=") + target});
}

} // namespace faulthex::test
