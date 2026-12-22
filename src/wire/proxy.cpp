#include "faulthex/wire/proxy.hpp"

#include "faulthex/wire/framer.hpp"

#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/read.hpp>
#include <asio/write.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <deque>
#include <optional>
#include <exception>
#include <format>
#include <future>
#include <memory>
#include <stdexcept>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace faulthex::wire {
namespace {

using tcp = asio::ip::tcp;

/// Shared, lock-free view of relay progress. Written only from the io thread,
/// read from any thread.
struct Telemetry {
  std::atomic<std::uint64_t> connections_opened{0};
  std::atomic<std::uint64_t> connections_closed{0};
  std::atomic<std::uint64_t> frames_observed{0};
  std::atomic<std::uint64_t> frames_forwarded{0};
  std::atomic<std::uint64_t> faults_injected{0};
  std::atomic<std::size_t> buffered_c2b{0};
  std::atomic<std::size_t> pending_c2b{0};
  std::atomic<std::size_t> buffered_b2c{0};
  std::atomic<std::size_t> pending_b2c{0};
};

} // namespace

std::string_view to_string(CloseReason reason) noexcept {
  switch (reason) {
  case CloseReason::peer_eof:                return "peer_eof";
  case CloseReason::fault_injected:          return "fault_injected";
  case CloseReason::framing_error:           return "framing_error";
  case CloseReason::resource_limit:          return "resource_limit";
  case CloseReason::io_error:                return "io_error";
  case CloseReason::upstream_connect_failed: return "upstream_connect_failed";
  case CloseReason::replaced:                return "replaced";
  case CloseReason::callback_error:          return "callback_error";
  case CloseReason::shutdown:                return "shutdown";
  }
  return "unknown";
}

namespace {

/// One proxied pair: the accepted downstream socket and the upstream socket
/// connected to the real acceptor.
///
/// Lifetime. Every asynchronous operation captures a shared_ptr to this object,
/// so it outlives its own handlers. `closed_` makes handlers that arrive after
/// the pair ended into no-ops -- the generation token the spec asks for is the
/// identity of this object plus that flag, since a superseded pair is closed
/// before a new one is created.
class Connection : public std::enable_shared_from_this<Connection> {
public:
  Connection(
      tcp::socket downstream,
      ConnectionId id,
      const ProxyConfig &config,
      const FaultPredicate &predicate,
      ProxyObserver &observer,
      Telemetry &telemetry)
      : id_(id),
        config_(config),
        predicate_(predicate),
        observer_(observer),
        telemetry_(telemetry),
        down_(std::move(downstream), config),
        up_(tcp::socket{down_.socket.get_executor()}, config),
        flush_timer_(down_.socket.get_executor()) {}

  void start(std::uint16_t upstream_port) {
    // Hold ourselves alive across this whole function. on_connection_open runs
    // below, and an observer is allowed to end the pair from inside it -- a
    // stop() drops Impl::active, which is the only owning reference at this
    // point, while this frame is still running. Without this guard that was a
    // use-after-free on the very next line.
    const auto self = shared_from_this();

    // Reset the shared gauges: they describe the live pair, and a new pair
    // starts with empty decoders and empty queues. Without this a reader would
    // see the previous connection's residue and could conclude that incomplete
    // bytes had carried over.
    publish_stats();
    telemetry_.connections_opened.fetch_add(1, std::memory_order_acq_rel);
    if (!notify([&] { observer_.on_connection_open(id_); })) {
      return; // no upstream connect is started for a pair that is already dead
    }
    if (closed_) {
      return; // the callback stopped the proxy or otherwise ended the pair
    }

    const tcp::endpoint upstream{asio::ip::make_address("127.0.0.1"), upstream_port};
    up_.socket.async_connect(upstream, [self = shared_from_this()](const std::error_code &ec) {
      if (self->closed_) {
        return;
      }
      if (ec) {
        self->close_now(CloseReason::upstream_connect_failed, ec.message());
        return;
      }
      self->start_read(Direction::ClientToBroker);
      self->start_read(Direction::BrokerToClient);
    });
  }

  /// Runs a terminal callback -- one emitted when there is nothing left to
  /// close. A throw from here cannot be reported anywhere, so it is swallowed.
  template <class Fn>
  static void quietly(Fn &&fn) noexcept {
    try {
      fn();
    } catch (...) { // NOLINT(bugprone-empty-catch)
      // on_error and on_connection_close are the last word; there is no
      // further channel to complain through.
    }
  }

  /// Runs an observer or predicate callback. Returns false if it threw, in
  /// which case the pair has been closed with CloseReason::callback_error and
  /// the caller must stop touching it.
  ///
  /// Callbacks run inside Asio handlers. An exception escaping one unwound out
  /// of io_context::run(): the io thread died, the listener and both sockets
  /// stayed open, and stop() then waited out its full acknowledgement deadline
  /// before giving up. That is an undiagnosable result in an experiment, so a
  /// throwing callback now fails the connection closed and says why.
  template <class Fn>
  [[nodiscard]] bool notify(Fn &&fn) noexcept {
    try {
      fn();
      return true;
    } catch (const std::exception &e) {
      fail_callback(e.what());
    } catch (...) {
      fail_callback("unknown exception");
    }
    return false;
  }

  void fail_callback(std::string_view what) noexcept {
    const std::string detail = std::format("callback threw: {}", what);
    quietly([&] { observer_.on_error(id_, detail); });
    quietly([&] { close_now(CloseReason::callback_error, detail); });
  }

  /// Closes immediately, discarding anything still queued. Used by stop() and
  /// for a superseded pair.
  void abort(CloseReason reason) {
    close_now(reason, std::string{to_string(reason)});
  }

  [[nodiscard]] bool closed() const noexcept { return closed_; }
  [[nodiscard]] ConnectionId id() const noexcept { return id_; }

private:
  struct Queued {
    std::string bytes;
    FrameMeta meta;
  };

  /// One endpoint of the pair. `framer` decodes what is read FROM this socket;
  /// `out` holds frames waiting to be written TO it.
  struct Side {
    Side(tcp::socket s, const ProxyConfig &config)
        : socket(std::move(s)),
          framer(config.framer_limits),
          read_buffer(config.read_chunk_bytes) {}

    tcp::socket socket;
    StreamFramer framer;
    std::vector<char> read_buffer;
    /// Frames committed for writing but not yet started.
    std::deque<Queued> out;
    /// The frame async_write currently owns. Held apart from `out` so that a
    /// close cannot discard it: whatever happens to it, its own completion
    /// handler reports the outcome, including how many bytes went out. A
    /// frame that reaches the queue ends in exactly one of forwarded,
    /// write_failed or abandoned -- never in nothing at all.
    std::optional<Queued> in_flight;
    std::size_t pending_bytes{0};
    bool reading{false};
    bool writing{false};
    bool read_paused{false};
    bool saw_eof{false};
  };

  [[nodiscard]] Side &source_of(Direction d) noexcept {
    return d == Direction::ClientToBroker ? down_ : up_;
  }
  [[nodiscard]] Side &sink_of(Direction d) noexcept {
    return d == Direction::ClientToBroker ? up_ : down_;
  }

  void publish_stats() noexcept {
    telemetry_.buffered_c2b.store(down_.framer.buffered(), std::memory_order_release);
    telemetry_.buffered_b2c.store(up_.framer.buffered(), std::memory_order_release);
    telemetry_.pending_c2b.store(up_.pending_bytes, std::memory_order_release);
    telemetry_.pending_b2c.store(down_.pending_bytes, std::memory_order_release);
  }

  // -- reading --------------------------------------------------------------

  void start_read(Direction direction) {
    if (closed_ || closing_) {
      return;
    }
    Side &src = source_of(direction);
    Side &dst = sink_of(direction);
    if (src.reading || src.saw_eof || !src.socket.is_open()) {
      return;
    }
    // Backpressure: do not pull more from this socket while the peer's queue is
    // above the pause mark. The read is restarted from on_write once the queue
    // drains, so this cannot deadlock and never spins.
    if (dst.pending_bytes >= config_.pause_read_above_bytes) {
      src.read_paused = true;
      return;
    }
    src.read_paused = false;
    src.reading = true;
    src.socket.async_read_some(
        asio::buffer(src.read_buffer),
        [self = shared_from_this(), direction](const std::error_code &ec, std::size_t n) {
          self->on_read(direction, ec, n);
        });
  }

  void on_read(Direction direction, const std::error_code &ec, std::size_t bytes) {
    if (closed_) {
      return; // late callback from a pair that has already ended
    }
    Side &src = source_of(direction);
    src.reading = false;

    if (ec == asio::error::operation_aborted) {
      return;
    }
    if (ec == asio::error::eof) {
      on_eof(direction);
      return;
    }
    if (ec) {
      close_now(CloseReason::io_error, std::format("read {}: {}", to_string(direction), ec.message()));
      return;
    }
    if (closing_) {
      return;
    }

    if (const auto appended = src.framer.append(std::string_view{src.read_buffer.data(), bytes}); !appended) {
      const FrameError &err = appended.error();
      publish_stats();
      close_now(
          err.kind == FrameErrorKind::buffer_overflow ? CloseReason::resource_limit : CloseReason::framing_error,
          std::format("{}: {}", to_string(err.kind), err.detail));
      return;
    }

    // Drain every complete frame this read produced. A frame decoded before a
    // later decode error in the same read is genuine and has already been
    // committed for forwarding; the error closes the pair after those writes
    // flush, rather than retroactively discarding valid data.
    while (true) {
      auto next = src.framer.next();
      if (!next) {
        const FrameError &err = next.error();
        publish_stats();
        close_after_flush(CloseReason::framing_error, std::format("{}: {}", to_string(err.kind), err.detail));
        return;
      }
      if (!next->has_value()) {
        break;
      }
      if (!handle_frame(direction, std::move(**next))) {
        return; // the pair is closing; stop decoding this read
      }
    }

    publish_stats();
    start_read(direction);
  }

  /// Returns false when the pair has begun closing and decoding must stop.
  bool handle_frame(Direction direction, Frame frame) {
    telemetry_.frames_observed.fetch_add(1, std::memory_order_acq_rel);
    if (!notify([&] { observer_.on_frame_observed(id_, direction, frame); })) {
      return false;
    }

    // Fail closed. A predicate that throws has not decided anything, and a
    // frame that was never judged is not forwarded: the alternative is to
    // deliver it and record a PASS that no fault engine actually sanctioned.
    Decision decision = Decision::Forward;
    if (predicate_ && !notify([&] { decision = predicate_(direction, frame.meta); })) {
      return false;
    }
    if (!notify([&] { observer_.on_fault_decision(id_, direction, frame.meta, decision); })) {
      return false;
    }

    if (decision == Decision::DropAndDisconnect) {
      // Emitted synchronously with the decision and before any socket is
      // touched. The frame is never enqueued, so suppression does not depend on
      // winning a race with the write chain.
      telemetry_.faults_injected.fetch_add(1, std::memory_order_acq_rel);
      if (!notify([&] { observer_.on_fault_injected(id_, direction, frame.meta, frame.bytes); })) {
        return false;
      }
      publish_stats();
      close_after_flush(
          CloseReason::fault_injected,
          std::format("suppressed {} seq {}", frame.meta.msg_type, frame.meta.seq_num));
      return false;
    }

    Side &dst = sink_of(direction);
    if (dst.pending_bytes + frame.bytes.size() > config_.max_pending_bytes) {
      publish_stats();
      close_now(
          CloseReason::resource_limit,
          std::format(
              "{} queue {} + frame {} exceeds {}",
              to_string(direction),
              dst.pending_bytes,
              frame.bytes.size(),
              config_.max_pending_bytes));
      return false;
    }

    const std::size_t bytes = frame.bytes.size();
    dst.pending_bytes += bytes;
    dst.out.push_back(Queued{.bytes = std::move(frame.bytes), .meta = frame.meta});
    if (!notify([&] { observer_.on_frame_enqueued(id_, direction, frame.meta, bytes); })) {
      return false;
    }
    if (!dst.writing) {
      start_write(direction);
    }
    return true;
  }

  void on_eof(Direction direction) {
    Side &src = source_of(direction);
    src.saw_eof = true;

    // An incomplete frame left in the decoder is reported, but the clean half
    // of the exchange is still flushed rather than discarded.
    if (const auto finished = src.framer.finish(); !finished) {
      if (!notify([&] {
            observer_.on_error(
                id_, std::format("{}: {}", to_string(direction), finished.error().detail));
          })) {
        return;
      }
    }
    publish_stats();

    // EOF policy. A FIX session is bidirectional: once either peer stops
    // sending, the session connection is over, and the relay has nothing
    // useful left to do for it. TCP cannot distinguish shutdown(SHUT_WR) from
    // a full close -- both deliver EOF -- so trying to keep the pair half-open
    // would mean waiting for a second EOF that a fully closed peer can never
    // send, and the experiment would hang instead of failing.
    //
    // So EOF from either side ends the pair, but only after everything already
    // decoded has been written out, and via shutdown() so the peer sees a
    // clean FIN rather than a reset. No committed data is lost.
    close_after_flush(CloseReason::peer_eof, std::format("{} reached EOF", to_string(direction)));
  }

  // -- writing --------------------------------------------------------------

  void start_write(Direction direction) {
    Side &dst = sink_of(direction);
    if (dst.out.empty()) {
      dst.writing = false;
      if (closing_) {
        maybe_finish_close();
      }
      return;
    }
    if (!dst.socket.is_open()) {
      dst.writing = false;
      return;
    }
    dst.in_flight = std::move(dst.out.front());
    dst.out.pop_front();
    dst.writing = true;
    // asio::async_write loops internally until every byte is written, so a
    // partial write is handled without us ever issuing a second concurrent
    // write on the same socket.
    asio::async_write(
        dst.socket,
        asio::buffer(dst.in_flight->bytes),
        [self = shared_from_this(), direction](const std::error_code &ec, std::size_t n) {
          self->on_write(direction, ec, n);
        });
  }

  void on_write(Direction direction, const std::error_code &ec, std::size_t written) {
    Side &dst = sink_of(direction);
    dst.writing = false;

    // The frame is taken out of flight first, whatever happened to it. This
    // runs even for a pair that has already closed, because the outcome of
    // this particular write is evidence that exists nowhere else -- only the
    // completion handler knows how many bytes actually left.
    std::optional<Queued> done = std::move(dst.in_flight);
    dst.in_flight.reset();
    if (!done) {
      return; // nothing was in flight; a duplicate or stale completion
    }
    const std::size_t expected = done->bytes.size();
    dst.pending_bytes -= std::min(dst.pending_bytes, expected);

    if (ec) {
      const bool aborted = ec == asio::error::operation_aborted;
      const std::string reason =
          aborted ? std::format("aborted by close: {}", ec.message()) : ec.message();
      const FrameMeta meta = done->meta;
      quietly([&] {
        observer_.on_frame_write_failed(id_, direction, meta, written, expected, reason);
      });
      if (closed_ || aborted) {
        return; // the pair is already ending; the close was reported there
      }
      close_now(
          CloseReason::io_error,
          std::format(
              "write {}: {} after {} of {} bytes",
              to_string(direction),
              ec.message(),
              written,
              expected));
      return;
    }

    // The local write completed. This says nothing about whether the peer
    // application received or processed the message.
    telemetry_.frames_forwarded.fetch_add(1, std::memory_order_acq_rel);

    if (closed_) {
      // A success can still arrive after the pair has closed: on Windows a
      // completion queued before the close may be delivered after it. The
      // bytes did leave, and the frame needs its one ending like any other.
      const FrameMeta meta = done->meta;
      quietly([&] { observer_.on_frame_forwarded(id_, direction, meta, written); });
      publish_stats();
      return;
    }

    if (!notify([&] { observer_.on_frame_forwarded(id_, direction, done->meta, written); })) {
      return;
    }
    publish_stats();

    if (!dst.out.empty()) {
      start_write(direction);
      return;
    }

    if (closing_) {
      maybe_finish_close();
      return;
    }
    // Queue drained below the resume mark: pull from the source again.
    if (dst.pending_bytes <= config_.resume_read_below_bytes) {
      start_read(direction);
    }
  }

  // -- closing --------------------------------------------------------------

  /// Stops reading, lets already-queued writes complete, then closes. Used when
  /// the bytes already committed are legitimate: EOF, a decode error after
  /// valid frames, and fault injection (the suppressed frame was never queued,
  /// so flushing cannot leak it).
  void close_after_flush(CloseReason reason, std::string detail) {
    if (closing_ || closed_) {
      return;
    }
    closing_ = true;
    reason_ = reason;
    detail_ = std::move(detail);

    // Deliberately no socket cancel() here. cancel() aborts in-flight WRITES
    // as well as reads -- asio has no read-only cancel -- which would either
    // truncate data we have committed to deliver or require restarting a write
    // chain whose aborted handler is still queued. Setting closing_ is enough
    // to stop new reads being issued; the outstanding read is torn down by the
    // socket close in finish_close(), and its late handler is a no-op.
    if (!down_.out.empty() && !down_.writing) {
      start_write(Direction::BrokerToClient);
    }
    if (!up_.out.empty() && !up_.writing) {
      start_write(Direction::ClientToBroker);
    }

    if (down_.writing || up_.writing) {
      // A peer that stops reading must not keep the pair alive for ever.
      // Teardown is bounded by construction, not by someone calling stop().
      flush_timer_.expires_after(config_.flush_timeout);
      flush_timer_.async_wait([self = shared_from_this()](const std::error_code &ec) {
        if (ec || self->closed_) {
          return;
        }
        const std::size_t undelivered = self->down_.pending_bytes + self->up_.pending_bytes;
        quietly([&] {
          self->observer_.on_error(
              self->id_,
              std::format(
                  "flush truncated after {} ms with {} bytes undelivered",
                  self->config_.flush_timeout.count(),
                  undelivered));
        });
        self->detail_ += std::format(" (flush truncated, {} bytes undelivered)", undelivered);
        // Keep the original reason: the EOF, fault or decode error is still
        // why this pair ended; the truncation is how teardown finished.
        self->discard_and_close();
      });
      return;
    }
    maybe_finish_close();
  }

  /// Closes at once, discarding queued bytes.
  void close_now(CloseReason reason, std::string detail) {
    if (closed_) {
      return;
    }
    if (closing_) {
      // Already ending, for a reason that was decided first. A fault, an EOF
      // or a decode error can sit in the flush window for up to flush_timeout,
      // and anything that arrives in that window -- a read error, a stop() --
      // would otherwise relabel the close. The journal would then say a pair
      // ended in `shutdown` when it ended because a fault was injected. The
      // flush-timeout handler already follows this rule; this is the same
      // rule, applied where the reason could be overwritten.
      detail_ += std::format(" (then {}: {})", to_string(reason), detail);
      discard_and_close();
      return;
    }
    closing_ = true;
    reason_ = reason;
    detail_ = std::move(detail);
    discard_and_close();
  }

  /// Abandons anything still queued and ends the pair. Queued frames that were
  /// never written are NOT reported as forwarded -- on_frame_forwarded is only
  /// ever emitted from a completed write.
  void discard_and_close() {
    // Report every frame that is being dropped. A frame the journal saw
    // enqueued must end in exactly one of forwarded, write_failed or
    // abandoned; silently clearing the queue would leave it unaccounted for,
    // which is the same hole C21 described at the other end.
    for (const Direction direction : {Direction::ClientToBroker, Direction::BrokerToClient}) {
      Side &dst = sink_of(direction);
      for (const Queued &queued : dst.out) {
        const std::size_t bytes = queued.bytes.size();
        const FrameMeta meta = queued.meta;
        quietly([&] { observer_.on_frame_abandoned(id_, direction, meta, bytes); });
      }
      dst.out.clear();
      // in_flight is deliberately untouched. Closing the socket aborts its
      // write, and that handler reports what really went out.
      dst.pending_bytes = dst.in_flight ? dst.in_flight->bytes.size() : 0;
    }
    finish_close();
  }

  /// Ends the pair once nothing is left to write. Called from the write
  /// completion chain while closing_ is set.
  void maybe_finish_close() {
    if (down_.writing || up_.writing) {
      return; // a flush is still in progress
    }
    if (!down_.out.empty() || !up_.out.empty()) {
      return;
    }
    finish_close();
  }

  void finish_close() {
    if (closed_) {
      return; // exactly once
    }
    closed_ = true;
    flush_timer_.cancel();

    std::error_code ignored;
    for (Side *side : {&down_, &up_}) {
      if (side->socket.is_open()) {
        // Closing is not enough to end an in-flight write on Windows: a send
        // the peer's window has stalled stays pending in the kernel for tens
        // of seconds after closesocket, and its frame has no ending until
        // then. cancel() completes it with operation_aborted at once; on
        // Linux close() already does.
        side->socket.cancel(ignored);
        side->socket.shutdown(tcp::socket::shutdown_both, ignored);
        side->socket.close(ignored);
      }
    }
    publish_stats();
    telemetry_.connections_closed.fetch_add(1, std::memory_order_acq_rel);
    quietly([&] { observer_.on_connection_close(id_, reason_, detail_); });
  }

  ConnectionId id_;
  const ProxyConfig &config_;
  const FaultPredicate &predicate_;
  ProxyObserver &observer_;
  Telemetry &telemetry_;

  Side down_;
  Side up_;
  asio::steady_timer flush_timer_;

  bool closing_{false};
  bool closed_{false};
  CloseReason reason_{CloseReason::shutdown};
  std::string detail_;
};

} // namespace

struct Proxy::Impl {
  Impl(ProxyConfig cfg, std::uint16_t upstream, FaultPredicate pred, ProxyObserver &obs)
      : config(std::move(cfg)),
        upstream_port(upstream),
        predicate(std::move(pred)),
        observer(obs),
        work_guard(asio::make_work_guard(io)),
        acceptor(io) {}

  ProxyConfig config;
  std::uint16_t upstream_port;
  FaultPredicate predicate;
  ProxyObserver &observer;

  asio::io_context io;
  asio::executor_work_guard<asio::io_context::executor_type> work_guard;
  tcp::acceptor acceptor;
  std::thread thread;
  Telemetry telemetry;

  std::atomic<std::uint16_t> bound_port{0};
  std::atomic<bool> running{false};
  std::uint64_t next_connection_id{1};
  std::shared_ptr<Connection> active;

  std::mutex stop_mutex;
  /// Guarded by stop_mutex. `started` says start() has begun its work, so
  /// stop() knows whether there is anything to tear down; `joined` says a
  /// stop() has completed, so start() knows the proxy is spent.
  bool started{false};
  bool joined{false};
  std::atomic<bool> io_shutdown_done{false};

  /// Reports through the observer without ever letting an exception escape:
  /// this runs on teardown paths where throwing would abort the process.
  void notify_error(std::string_view message) noexcept {
    try {
      observer.on_error(ConnectionId{0}, message);
    } catch (...) { // NOLINT(bugprone-empty-catch)
      // A throwing observer cannot be reported to that same observer.
    }
  }

  void do_accept() {
    if (!acceptor.is_open()) {
      return; // shutdown closed the listener; no further pairs are accepted
    }
    acceptor.async_accept([this](const std::error_code &ec, tcp::socket socket) {
      if (ec == asio::error::operation_aborted) {
        return;
      }
      if (ec) {
        notify_error(std::format("accept: {}", ec.message()));
        return;
      }
      // M0 runs a single pair. A pair that is still open when a new connection
      // arrives is superseded and reported, rather than silently coexisting.
      if (active && !active->closed()) {
        active->abort(CloseReason::replaced);
      }
      const auto id = ConnectionId{next_connection_id++};
      active = std::make_shared<Connection>(std::move(socket), id, config, predicate, observer, telemetry);
      active->start(upstream_port);
      do_accept();
    });
  }

  /// Runs on the io thread. Closes the listener first, then every connection,
  /// so no new work can be created while existing work is torn down.
  void shutdown_on_io_thread() {
    std::error_code ignored;
    if (acceptor.is_open()) {
      acceptor.cancel(ignored);
      acceptor.close(ignored);
    }
    if (active && !active->closed()) {
      active->abort(CloseReason::shutdown);
    }
    active.reset();
  }
};

Proxy::Proxy(ProxyConfig config, std::uint16_t upstream_port, FaultPredicate predicate, ProxyObserver &observer)
    : impl_(std::make_unique<Impl>(std::move(config), upstream_port, std::move(predicate), observer)) {}

Proxy::~Proxy() { stop(); }

std::uint16_t Proxy::start() {
  Impl &impl = *impl_;
  {
    // A proxy runs once. Starting a second time would overwrite a joinable
    // std::thread (which terminates the process), and starting after a stop
    // would hand back a port for an io_context that has already stopped --
    // a proxy that binds, reports a port, accepts nothing and reports no
    // error. Both are refused here, where the caller can see why.
    const std::lock_guard<std::mutex> lock(impl.stop_mutex);
    if (impl.joined) {
      throw std::logic_error(
          "Proxy::start(): this proxy has already been stopped. A stopped proxy cannot be "
          "restarted -- construct a new one.");
    }
    if (impl.started) {
      throw std::logic_error("Proxy::start(): this proxy is already started.");
    }
    impl.started = true;
  }

  const tcp::endpoint listen_endpoint{asio::ip::make_address("127.0.0.1"), 0};
  impl.acceptor.open(listen_endpoint.protocol());
#ifdef _WIN32
  // SO_REUSEADDR on Windows lets another socket bind the same port and take
  // over its connections; exclusive use is what Linux gives a listener anyway.
  impl.acceptor.set_option(asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>(true));
#else
  impl.acceptor.set_option(tcp::acceptor::reuse_address(true));
#endif
  impl.acceptor.bind(listen_endpoint);
  impl.acceptor.listen();

  const std::uint16_t port = impl.acceptor.local_endpoint().port();
  impl.bound_port.store(port, std::memory_order_release);
  impl.do_accept();

  impl.running.store(true, std::memory_order_release);
  impl.thread = std::thread([&impl] {
    // Callbacks are guarded at their call sites, so nothing should reach here.
    // If something does, the loop is resumed rather than abandoned: a dead io
    // thread leaves the listener and the live pair open and makes stop() wait
    // out its acknowledgement deadline, which is exactly the undiagnosable
    // state the control review asked about.
    for (;;) {
      try {
        impl.io.run();
        break;
      } catch (const std::exception &e) {
        impl.notify_error(std::format("io thread: {}", e.what()));
      } catch (...) {
        impl.notify_error("io thread: unknown exception");
      }
    }
    impl.running.store(false, std::memory_order_release);
  });
  return port;
}

void Proxy::stop() noexcept {
  Impl &impl = *impl_;

  // Calling stop() from the io thread -- that is, from inside an observer or
  // predicate callback -- is not supported: this thread cannot wait for a
  // handler only it can run, and cannot join itself. Before this check it
  // deadlocked outright. Now the part that is safe here is done inline and the
  // misuse is reported, leaving the join to a call from another thread (the
  // destructor's, if nothing else).
  if (impl.io.get_executor().running_in_this_thread()) {
    if (!impl.io_shutdown_done.exchange(true)) {
      impl.shutdown_on_io_thread();
      impl.work_guard.reset();
    }
    impl.notify_error(
        "Proxy::stop() called from the io thread (an observer or predicate callback). "
        "The listener and connections were closed inline; the io thread cannot join "
        "itself, so stop() must still be called from another thread.");
    return;
  }

  // Serialised, so concurrent external callers all observe a completed stop
  // rather than returning while teardown is still in flight.
  const std::lock_guard<std::mutex> lock(impl.stop_mutex);
  if (impl.joined) {
    return;
  }
  if (!impl.started) {
    // Nothing was ever bound, posted or spawned, so there is nothing to tear
    // down -- and nothing to spend. Stopping before starting is documented as
    // safe, which has to mean the proxy is still startable afterwards; if this
    // released the work guard and stopped the io_context, a later start() would
    // return a port for a loop that exits immediately.
    return;
  }

  if (impl.thread.joinable()) {
    if (!impl.io_shutdown_done.load(std::memory_order_acquire)) {
      // The work guard keeps the loop alive, so this post is guaranteed to run.
      //
      // The five seconds buy a diagnosis, not a bound. If the io thread is
      // genuinely wedged -- which the header forbids, because an observer
      // must not block -- this reports the fact and then joins that same
      // thread below, with no deadline. stop() is bounded in every state the
      // relay can reach by itself; it is not bounded against a callback that
      // never returns. Making it so needs shared ownership of Impl, as the
      // journal's finish() needed, so an abandoned thread cannot outlive the
      // state it is still writing to. Recorded as C24, not claimed here.
      std::promise<void> done;
      std::future<void> ready = done.get_future();
      asio::post(impl.io, [&impl, &done] {
        if (!impl.io_shutdown_done.exchange(true)) {
          impl.shutdown_on_io_thread();
        }
        done.set_value();
      });
      if (ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
        impl.notify_error("Proxy::stop(): the io thread did not acknowledge shutdown within 5s");
      }
    }
  } else if (!impl.io_shutdown_done.exchange(true)) {
    // start() never ran, or threw: tear down inline.
    impl.shutdown_on_io_thread();
  }

  // Listener and connections are closed by here. Only now is the loop allowed
  // to finish, and io_context::stop() comes last of all.
  impl.work_guard.reset();
  if (impl.thread.joinable()) {
    impl.thread.join();
  }
  impl.io.stop();
  impl.running.store(false, std::memory_order_release);
  impl.joined = true;
}

Proxy::Counters Proxy::counters() const noexcept {
  const Telemetry &t = impl_->telemetry;
  return Counters{
      .connections_opened = t.connections_opened.load(std::memory_order_acquire),
      .connections_closed = t.connections_closed.load(std::memory_order_acquire),
      .frames_observed = t.frames_observed.load(std::memory_order_acquire),
      .frames_forwarded = t.frames_forwarded.load(std::memory_order_acquire),
      .faults_injected = t.faults_injected.load(std::memory_order_acquire),
  };
}

Proxy::DirectionStats Proxy::stats(Direction direction) const noexcept {
  const Telemetry &t = impl_->telemetry;
  if (direction == Direction::ClientToBroker) {
    return DirectionStats{
        .buffered_bytes = t.buffered_c2b.load(std::memory_order_acquire),
        .pending_bytes = t.pending_c2b.load(std::memory_order_acquire),
    };
  }
  return DirectionStats{
      .buffered_bytes = t.buffered_b2c.load(std::memory_order_acquire),
      .pending_bytes = t.pending_b2c.load(std::memory_order_acquire),
  };
}

std::uint16_t Proxy::bound_port() const noexcept {
  return impl_->bound_port.load(std::memory_order_acquire);
}

bool Proxy::running() const noexcept { return impl_->running.load(std::memory_order_acquire); }

} // namespace faulthex::wire
