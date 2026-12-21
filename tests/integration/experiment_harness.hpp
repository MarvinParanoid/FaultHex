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
#include <memory>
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

/// Counts what the relay saw, so a test can distinguish observed from
/// forwarded without reimplementing the distinction.
class RelayObserver : public wire::ProxyObserver {
public:
  void on_connection_open(wire::ConnectionId) override { opened_ += 1; }
  void on_frame_observed(wire::ConnectionId, wire::Direction d, const wire::Frame &) override {
    (d == wire::Direction::ClientToBroker ? observed_c2b_ : observed_b2c_) += 1;
  }
  void on_frame_forwarded(
      wire::ConnectionId, wire::Direction d, const wire::FrameMeta &, std::size_t) override {
    (d == wire::Direction::ClientToBroker ? forwarded_c2b_ : forwarded_b2c_) += 1;
  }
  void on_connection_close(wire::ConnectionId, wire::CloseReason reason, std::string_view detail) override {
    closed_ += 1;
    last_close_reason_ = reason;
    last_close_detail_ = std::string{detail};
  }
  void on_error(wire::ConnectionId, std::string_view message) override {
    const std::lock_guard lock(mutex_);
    errors_.emplace_back(message);
  }

  [[nodiscard]] std::size_t opened() const noexcept { return opened_.load(); }
  [[nodiscard]] std::size_t closed() const noexcept { return closed_.load(); }
  [[nodiscard]] std::size_t observed_c2b() const noexcept { return observed_c2b_.load(); }
  [[nodiscard]] std::size_t observed_b2c() const noexcept { return observed_b2c_.load(); }
  [[nodiscard]] std::size_t forwarded_c2b() const noexcept { return forwarded_c2b_.load(); }
  [[nodiscard]] std::size_t forwarded_b2c() const noexcept { return forwarded_b2c_.load(); }
  [[nodiscard]] std::vector<std::string> errors() const {
    const std::lock_guard lock(mutex_);
    return errors_;
  }

private:
  std::atomic<std::size_t> opened_{0};
  std::atomic<std::size_t> closed_{0};
  std::atomic<std::size_t> observed_c2b_{0};
  std::atomic<std::size_t> observed_b2c_{0};
  std::atomic<std::size_t> forwarded_c2b_{0};
  std::atomic<std::size_t> forwarded_b2c_{0};
  std::atomic<wire::CloseReason> last_close_reason_{wire::CloseReason::shutdown};
  std::string last_close_detail_;
  mutable std::mutex mutex_;
  std::vector<std::string> errors_;
};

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
