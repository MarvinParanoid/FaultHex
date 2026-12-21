#pragma once

// Assembles the real M0 topology: a QuickFIX acceptor, the relay, and a
// QuickFIX initiator pointed at the relay's port.
//
// There is no shortcut here. The client never reaches the broker except
// through two real TCP connections and the relay between them, because an
// experiment about what a session engine does when a message is lost on the
// wire has to involve the wire.

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "faulthex/wire/proxy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <algorithm>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>
#include <string>

namespace faulthex::test {

using namespace std::chrono_literals;

/// Generous enough that a sanitised build on a loaded machine is not flaky,
/// short enough that a genuine hang is reported as a failure rather than
/// hanging CTest. Every wait in these tests is bounded by one of these: a
/// missing event becomes a timeout, which is never a pass.
inline constexpr auto kLogonTimeout = 20s;
inline constexpr auto kEventTimeout = 20s;

/// The stock FIX 4.4 dictionary staged by the build. Validation stays on.
[[nodiscard]] inline std::filesystem::path dictionary_path() {
  return std::filesystem::path{FAULTHEX_FIX44_DICTIONARY};
}

[[nodiscard]] inline model::NewOrder fixture_order() {
  const model::FixtureOrder fixture;
  return model::NewOrder{
      .cl_ord_id = fixture.cl_ord_id,
      .symbol = fixture.symbol,
      .side = fixture.side,
      .order_qty = fixture.order_qty,
      .price = fixture.price,
  };
}

/// Everything the relay saw, kept as evidence.
///
/// Deliberately not the M0.6 journal: no files, no schema, no event ids. It
/// exists so a test can state what crossed the wire and in what order, and
/// tell apart the four things the specification insists must not be
/// conflated -- a frame observed, a decision taken, a frame suppressed, and a
/// local write completed. A completed write is still not evidence that the
/// peer application received anything; only the client's ledger is.
class RelayObserver : public wire::ProxyObserver {
public:
  struct Seen {
    wire::ConnectionId connection{};
    wire::Direction direction{};
    wire::FrameMeta meta;
    std::string bytes; ///< exactly what arrived, byte for byte
  };
  struct Written {
    wire::ConnectionId connection{};
    wire::Direction direction{};
    std::string msg_type;
    std::uint64_t seq_num{};
  };
  struct Closed {
    wire::ConnectionId connection{};
    wire::CloseReason reason{};
    std::string detail;
  };

  void on_connection_open(wire::ConnectionId id) override {
    const std::lock_guard lock(mutex_);
    opened_.push_back(id);
    timeline_.push_back("open");
    condition_.notify_all();
  }

  void on_frame_observed(wire::ConnectionId id, wire::Direction d, const wire::Frame &f) override {
    const std::lock_guard lock(mutex_);
    observed_.push_back(Seen{.connection = id, .direction = d, .meta = f.meta, .bytes = f.bytes});
    timeline_.push_back("observed");
    condition_.notify_all();
  }

  void on_fault_decision(
      wire::ConnectionId, wire::Direction, const wire::FrameMeta &, wire::Decision decision) override {
    const std::lock_guard lock(mutex_);
    decisions_ += 1;
    if (decision == wire::Decision::DropAndDisconnect) {
      timeline_.push_back("decided:drop");
    }
    condition_.notify_all();
  }

  void on_fault_injected(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m,
      std::string_view bytes) override {
    const std::lock_guard lock(mutex_);
    injected_.push_back(Seen{.connection = id, .direction = d, .meta = m, .bytes = std::string{bytes}});
    timeline_.push_back("injected");
    condition_.notify_all();
  }

  void on_frame_forwarded(
      wire::ConnectionId id, wire::Direction d, const wire::FrameMeta &m, std::size_t) override {
    const std::lock_guard lock(mutex_);
    forwarded_.push_back(
        Written{.connection = id, .direction = d, .msg_type = m.msg_type, .seq_num = m.seq_num});
    condition_.notify_all();
  }

  void on_connection_close(
      wire::ConnectionId id, wire::CloseReason reason, std::string_view detail) override {
    const std::lock_guard lock(mutex_);
    closed_.push_back(Closed{.connection = id, .reason = reason, .detail = std::string{detail}});
    timeline_.push_back("close");
    condition_.notify_all();
  }

  void on_error(wire::ConnectionId, std::string_view message) override {
    const std::lock_guard lock(mutex_);
    errors_.emplace_back(message);
    condition_.notify_all();
  }

  /// What a waiting predicate is allowed to look at.
  ///
  /// The predicate runs with the trace's lock already held, so it is handed
  /// the recorded state directly instead of calling the public accessors --
  /// every one of those takes the same non-recursive lock, and a predicate
  /// that called one would deadlock. That is not hypothetical: it is what
  /// this type did until it was fixed, and because the deadlocked thread was
  /// holding the lock the relay's io thread blocked in its next callback and
  /// the whole session appeared to break. Passing the state in makes the
  /// mistake impossible to write.
  struct View {
    const std::vector<wire::ConnectionId> &opened;
    const std::vector<Seen> &observed;
    const std::vector<Seen> &injected;
    const std::vector<Written> &forwarded;
    const std::vector<Closed> &closed;

    [[nodiscard]] std::size_t count(wire::Direction d, std::string_view msg_type) const {
      return static_cast<std::size_t>(std::ranges::count_if(observed, [&](const Seen &s) {
        return s.direction == d && s.meta.msg_type == msg_type;
      }));
    }
  };

  template <typename Pred>
  [[nodiscard]] bool wait_for(Pred pred, std::chrono::milliseconds timeout) const {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, timeout, [&] {
      return pred(View{
          .opened = opened_,
          .observed = observed_,
          .injected = injected_,
          .forwarded = forwarded_,
          .closed = closed_});
    });
  }

  template <typename Fn>
  auto with_lock(Fn fn) const {
    const std::lock_guard lock(mutex_);
    return fn();
  }

  [[nodiscard]] bool wait_injected(std::size_t n, std::chrono::milliseconds t) const {
    return wait_for([&](const View &v) { return v.injected.size() >= n; }, t);
  }
  [[nodiscard]] bool wait_connections(std::size_t n, std::chrono::milliseconds t) const {
    return wait_for([&](const View &v) { return v.opened.size() >= n; }, t);
  }
  [[nodiscard]] bool wait_closed(std::size_t n, std::chrono::milliseconds t) const {
    return wait_for([&](const View &v) { return v.closed.size() >= n; }, t);
  }

  [[nodiscard]] std::size_t opened() const { return with_lock([&] { return opened_.size(); }); }
  [[nodiscard]] std::size_t closed() const { return with_lock([&] { return closed_.size(); }); }
  [[nodiscard]] std::vector<Seen> observed() const { return with_lock([&] { return observed_; }); }
  [[nodiscard]] std::vector<Seen> injected() const { return with_lock([&] { return injected_; }); }
  [[nodiscard]] std::vector<Written> forwarded() const { return with_lock([&] { return forwarded_; }); }
  [[nodiscard]] std::vector<Closed> closes() const { return with_lock([&] { return closed_; }); }
  [[nodiscard]] std::vector<std::string> timeline() const { return with_lock([&] { return timeline_; }); }
  [[nodiscard]] std::vector<std::string> errors() const { return with_lock([&] { return errors_; }); }

  [[nodiscard]] std::size_t count(wire::Direction d, std::string_view msg_type) const {
    return with_lock([&] {
      return static_cast<std::size_t>(std::ranges::count_if(observed_, [&](const Seen &s) {
        return s.direction == d && s.meta.msg_type == msg_type;
      }));
    });
  }

  /// Observed frames of one type in one direction, in arrival order.
  [[nodiscard]] std::vector<Seen> frames(wire::Direction d, std::string_view msg_type) const {
    return with_lock([&] {
      std::vector<Seen> out;
      for (const Seen &s : observed_) {
        if (s.direction == d && s.meta.msg_type == msg_type) {
          out.push_back(s);
        }
      }
      return out;
    });
  }

  [[nodiscard]] std::size_t observed_c2b() const { return count_direction(wire::Direction::ClientToBroker); }
  [[nodiscard]] std::size_t observed_b2c() const { return count_direction(wire::Direction::BrokerToClient); }
  [[nodiscard]] std::size_t forwarded_c2b() const { return count_written(wire::Direction::ClientToBroker); }
  [[nodiscard]] std::size_t forwarded_b2c() const { return count_written(wire::Direction::BrokerToClient); }

private:
  [[nodiscard]] std::size_t count_direction(wire::Direction d) const {
    return with_lock([&] {
      return static_cast<std::size_t>(
          std::ranges::count_if(observed_, [&](const Seen &s) { return s.direction == d; }));
    });
  }
  [[nodiscard]] std::size_t count_written(wire::Direction d) const {
    return with_lock([&] {
      return static_cast<std::size_t>(
          std::ranges::count_if(forwarded_, [&](const Written &w) { return w.direction == d; }));
    });
  }

  mutable std::mutex mutex_;
  mutable std::condition_variable condition_;
  std::vector<wire::ConnectionId> opened_;
  std::vector<Seen> observed_;
  std::vector<Seen> injected_;
  std::vector<Written> forwarded_;
  std::vector<Closed> closed_;
  std::vector<std::string> timeline_;
  std::vector<std::string> errors_;
  std::size_t decisions_{};
};

/// Renders a raw FIX frame for a failure message. SOH is unreadable in a test
/// report; the bytes themselves are never altered, only this view of them.
[[nodiscard]] inline std::string readable(std::string_view frame) {
  std::string out{frame};
  std::ranges::replace(out, '\x01', '|');
  return out;
}

/// Broker, relay and client, started in dependency order and torn down in
/// reverse: producers stop before the things they call into.
class Experiment {
public:
  explicit Experiment(
      std::string run_name,
      model::ClientMode client_mode = model::ClientMode::Healthy,
      wire::FaultPredicate predicate = {})
      : run_(fixtures::RunDirectory::temporary_parent(), std::move(run_name),
             fixtures::RunDirectory::OnDestroy::remove) {
    auto started = fixtures::start_broker(
        run_.broker_store(), run_.broker_log(), dictionary_path());
    REQUIRE(started.has_value());
    broker_ = std::move(started->engine);
    broker_port_ = started->port;

    proxy_ = std::make_unique<wire::Proxy>(
        wire::ProxyConfig{}, broker_port_, std::move(predicate), observer_);
    proxy_port_ = proxy_->start();
    REQUIRE(proxy_port_ != 0);

    client_ = std::make_unique<fixtures::ClientEngine>(
        fixtures::client_settings(
            run_.client_store(), run_.client_log(), dictionary_path(), proxy_port_),
        client_mode);
    client_->start();
  }

  ~Experiment() {
    // Stop the message producers first, then the transport they produce
    // through, so no callback can fire into a half-destroyed relay.
    if (client_) {
      client_->stop();
    }
    if (broker_) {
      broker_->stop();
    }
    if (proxy_) {
      proxy_->stop();
    }
  }

  Experiment(const Experiment &) = delete;
  Experiment &operator=(const Experiment &) = delete;

  /// Waits for both ends to log on. Logon alone proves a session, not a
  /// recovery -- later tests check application state as well.
  [[nodiscard]] bool wait_logon() {
    return client_->wait_logon(kLogonTimeout) && broker_->wait_logon(kLogonTimeout);
  }

  [[nodiscard]] fixtures::BrokerEngine &broker() noexcept { return *broker_; }
  [[nodiscard]] fixtures::ClientEngine &client() noexcept { return *client_; }
  [[nodiscard]] wire::Proxy &proxy() noexcept { return *proxy_; }
  [[nodiscard]] RelayObserver &observer() noexcept { return observer_; }
  [[nodiscard]] std::uint16_t broker_port() const noexcept { return broker_port_; }
  [[nodiscard]] std::uint16_t proxy_port() const noexcept { return proxy_port_; }

private:
  fixtures::RunDirectory run_;
  RelayObserver observer_;
  std::unique_ptr<fixtures::BrokerEngine> broker_;
  std::unique_ptr<wire::Proxy> proxy_;
  std::unique_ptr<fixtures::ClientEngine> client_;
  std::uint16_t broker_port_{};
  std::uint16_t proxy_port_{};
};

} // namespace faulthex::test
