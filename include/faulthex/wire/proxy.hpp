#pragma once

#include "faulthex/wire/decision.hpp"
#include "faulthex/wire/frame.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace asio {
class io_context;
}

namespace faulthex::wire {

/// Why a connection pair ended. Reported exactly once per pair.
enum class CloseReason : std::uint8_t {
  peer_eof,                ///< One side closed cleanly; pending writes were flushed.
  fault_injected,          ///< A frame matched the predicate and was suppressed.
  framing_error,           ///< The decoder rejected the stream; see detail.
  resource_limit,          ///< A bound in ProxyConfig would have been exceeded.
  io_error,                ///< Socket read or write failed.
  upstream_connect_failed, ///< The relay could not reach the upstream endpoint.
  replaced,                ///< A newer connection superseded this pair.
  callback_error,          ///< An observer or predicate callback threw; see detail.
  shutdown,                ///< Proxy::stop() closed it.
};

[[nodiscard]] std::string_view to_string(CloseReason reason) noexcept;

struct ProxyConfig {
  Limits framer_limits{};
  std::size_t read_chunk_bytes = kDefaultReadChunkBytes;

  /// Backpressure. Reading from a source socket stops once the *peer's* output
  /// queue reaches the pause mark and resumes when it falls to the resume mark,
  /// so a slow reader stalls the TCP flow instead of growing our heap.
  std::size_t pause_read_above_bytes = 64 * 1024;
  std::size_t resume_read_below_bytes = 16 * 1024;

  /// Hard ceiling on one direction's queued-but-unwritten bytes. With
  /// backpressure working this is a backstop; reaching it is a resource_limit
  /// close with a diagnosable message, never silent growth.
  std::size_t max_pending_bytes = 256 * 1024;

  /// Upper bound on the flush that precedes a close. A peer that has stopped
  /// reading must not be able to hold a connection open indefinitely: without
  /// this, EOF with a non-empty queue left the pair open for as long as the
  /// peer refused to read, and teardown was bounded only by Proxy::stop().
  /// On expiry the remaining bytes are abandoned and the close is reported
  /// with its original reason plus how much went undelivered.
  std::chrono::milliseconds flush_timeout{5000};
};

/// Observation seam.
///
/// Not the journal itself -- that lives in `trace` and is built on top of
/// this. What this interface guarantees is that the stages a frame passes
/// through stay distinguishable, because conflating any two of them produces
/// a confident claim nobody checked:
///
///   on_frame_observed     a complete valid frame arrived at the proxy
///   on_fault_decision     the predicate returned a decision for that frame
///   on_fault_injected     the frame was suppressed; it was never enqueued
///   on_frame_enqueued     the frame was committed to the peer's write queue
///   on_frame_forwarded    the write of that frame to the peer socket COMPLETED
///   on_frame_write_failed the write failed, with how many bytes did go out
///   on_connection_close   the pair ended, with a reason
///
/// The last two exist because "not forwarded" used to mean both "suppressed,
/// not one byte written" and "written in part, then the socket failed". Those
/// are opposite claims about what the peer saw -- see docs/M0-deviations.md
/// C21.
///
/// A completed local socket write is not evidence that the peer application
/// received, parsed or acted on the message. Nothing in this interface should
/// be read as such, and on_fault_decision returning DropAndDisconnect is a
/// decision, not proof the suppression held -- that is what on_fault_injected
/// plus an independent read of the downstream socket establishes.
///
/// Every callback runs on the proxy's single io thread. Implementations must
/// not block, must not throw, and must not call Proxy::stop().
///
/// A callback that throws is caught at the call site: the connection is closed
/// with CloseReason::callback_error and the io loop survives. The experiment
/// then has an explicit error rather than a silent result.
///
/// A callback that calls Proxy::stop() is reported through on_error and the
/// listener and connections are closed, but the io thread cannot join itself,
/// so stop() must still be called from another thread.
class ProxyObserver {
public:
  ProxyObserver() = default;
  ProxyObserver(const ProxyObserver &) = delete;
  ProxyObserver &operator=(const ProxyObserver &) = delete;
  ProxyObserver(ProxyObserver &&) = delete;
  ProxyObserver &operator=(ProxyObserver &&) = delete;
  virtual ~ProxyObserver() = default;

  virtual void on_connection_open(ConnectionId) {}
  virtual void on_frame_observed(ConnectionId, Direction, const Frame &) {}
  virtual void on_fault_decision(ConnectionId, Direction, const FrameMeta &, Decision) {}

  /// Emitted synchronously with the decision and before either socket is
  /// closed. `bytes` is the suppressed frame, retained as evidence; not one of
  /// them was written downstream.
  virtual void on_fault_injected(ConnectionId, Direction, const FrameMeta &, std::string_view) {}

  /// The frame was committed to the peer's write queue. It has not been
  /// written yet, and a frame that gets this far can still be abandoned -- by
  /// a close, or by the flush deadline. Enqueued is not delivered.
  virtual void on_frame_enqueued(ConnectionId, Direction, const FrameMeta &, std::size_t) {}

  /// The async_write of this frame to the peer socket has completed.
  virtual void on_frame_forwarded(ConnectionId, Direction, const FrameMeta &, std::size_t) {}

  /// The write failed. `written` is how many bytes the local write operation
  /// did transfer out of `expected`; both are reported because a truncated
  /// frame and a suppressed frame are not the same event, and the peer's
  /// socket holds the difference.
  virtual void on_frame_write_failed(
      ConnectionId,
      Direction,
      const FrameMeta &,
      std::size_t /*written*/,
      std::size_t /*expected*/,
      std::string_view /*reason*/) {}

  /// Frames abandoned without ever being written: the queue was discarded by
  /// a close or by the flush deadline. Reported once per frame so a journal
  /// can account for every frame it saw enqueued.
  virtual void on_frame_abandoned(ConnectionId, Direction, const FrameMeta &, std::size_t) {}

  virtual void on_connection_close(ConnectionId, CloseReason, std::string_view) {}
  virtual void on_error(ConnectionId, std::string_view) {}
};

/// Bidirectional TCP relay on loopback.
///
/// Not a FIX endpoint: it answers no heartbeat, keeps no sequence numbers,
/// rewrites nothing and never originates a message. It decodes frames only so
/// the fault predicate has something to match on, and forwards each frame's
/// original bytes unchanged.
///
/// Threading. One io_context served by one thread, created in start() and
/// joined in stop(). All connection state lives on that thread; no strand is
/// needed and none is used. start()/stop()/counters() are callable from other
/// threads. An executor work guard keeps the loop alive for the proxy's whole
/// lifetime, so a handler posted by stop() is guaranteed to run -- the loop is
/// never stopped out from under a pending post.
///
/// Shutdown order is load-bearing: stop() posts a handler that closes the
/// acceptor and every connection, waits for it to finish, only then releases
/// the work guard, and only then joins. io_context::stop() is called last, when
/// the loop has already returned.
///
/// What that ordering is and is not: every wait the relay can reach by its own
/// doing is bounded -- a flush that stalls is cut off by `flush_timeout`, every
/// outstanding operation completes with `operation_aborted` when the sockets
/// close, and `io_context::run()` therefore returns. The final join is not
/// bounded. An observer or predicate that never returns wedges the io thread,
/// and stop() will wait on it for ever after reporting that it has. The
/// callback contract below forbids that; this says what happens if it is
/// broken, rather than claiming a bound that does not exist.
class Proxy {
public:
  /// `upstream_port` is reached on 127.0.0.1. No arbitrary host is accepted:
  /// M0 has no external-SUT mode.
  Proxy(ProxyConfig config, std::uint16_t upstream_port, FaultPredicate predicate, ProxyObserver &observer);
  Proxy(const Proxy &) = delete;
  Proxy &operator=(const Proxy &) = delete;
  Proxy(Proxy &&) = delete;
  Proxy &operator=(Proxy &&) = delete;
  ~Proxy();

  /// Binds 127.0.0.1:0, starts accepting, launches the io thread and returns
  /// the OS-assigned port. Throws on bind or listen failure.
  ///
  /// A proxy runs once. Starting one that is already started, or one that has
  /// been stopped, throws std::logic_error rather than returning a port for a
  /// proxy that would accept nothing. A start() that threw is not retryable
  /// either: stop() it and construct a new proxy. (It binds port 0, so the
  /// bind collision that would make a retry worth having cannot arise.)
  [[nodiscard]] std::uint16_t start();

  /// Idempotent. Safe to call from any thread EXCEPT the proxy's own io
  /// thread, and safe before or after a failed start(). Concurrent external
  /// callers are serialised, so every one of them returns only once teardown
  /// has actually completed.
  ///
  /// Before start() it is a no-op and leaves the proxy startable; after
  /// start() it is final.
  ///
  /// Calling it from the io thread -- i.e. from an observer or predicate
  /// callback -- is unsupported. It is detected rather than deadlocking: the
  /// listener and connections are closed inline and the misuse is reported
  /// through ProxyObserver::on_error, but the join is left to a later call
  /// from another thread.
  void stop() noexcept;

  struct Counters {
    std::uint64_t connections_opened{};
    std::uint64_t connections_closed{};
    std::uint64_t frames_observed{};
    std::uint64_t frames_forwarded{};
    std::uint64_t faults_injected{};
  };
  [[nodiscard]] Counters counters() const noexcept;

  /// Live memory held for one direction, for backpressure assertions.
  struct DirectionStats {
    std::size_t buffered_bytes{}; ///< Partial frame bytes inside the decoder.
    std::size_t pending_bytes{};  ///< Decoded frames queued for writing.
  };
  [[nodiscard]] DirectionStats stats(Direction direction) const noexcept;

  [[nodiscard]] std::uint16_t bound_port() const noexcept;
  [[nodiscard]] bool running() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace faulthex::wire
