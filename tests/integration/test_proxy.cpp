// M0.3 -- bidirectional TCP relay and one-shot fault, over real loopback TCP.

#include "proxy_harness.hpp"

#include "faulthex/chaos/one_shot_fault.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <numeric>
#include <set>
#include <stdexcept>
#include <thread>

using namespace faulthex::test;
using faulthex::chaos::FaultSpec;
using faulthex::chaos::OneShotFault;
using faulthex::wire::CloseReason;
using faulthex::wire::Decision;
using faulthex::wire::Direction;
using faulthex::wire::Proxy;
using faulthex::wire::ProxyConfig;

namespace {

/// A started proxy with a real upstream server behind it, torn down in reverse
/// order on scope exit.
struct Fixture {
  explicit Fixture(ProxyConfig config = {}, faulthex::wire::FaultPredicate predicate = {})
      : upstream(io),
        proxy(std::move(config), upstream.port(), std::move(predicate), observer) {
    port = proxy.start();
    REQUIRE(port != 0);
  }

  ~Fixture() {
    proxy.stop();
    upstream.close();
  }

  Fixture(const Fixture &) = delete;
  Fixture &operator=(const Fixture &) = delete;

  /// Connects a client and returns both ends once the relay has linked them.
  std::pair<std::unique_ptr<BlockingPeer>, std::unique_ptr<BlockingPeer>> link() {
    auto client = std::make_unique<BlockingPeer>(io);
    client->connect(port);
    auto broker = upstream.accept();
    return {std::move(client), std::move(broker)};
  }

  asio::io_context io;
  UpstreamServer upstream;
  RecordingObserver observer;
  Proxy proxy;
  std::uint16_t port{};
};

FaultSpec trade_spec() {
  return FaultSpec{
      .id = "drop-first-partial-fill",
      .direction = Direction::BrokerToClient,
      .msg_type = "8",
      .exec_type = "F",
      .exec_id = "TRADE-001",
      .cum_qty = 40,
      .require_not_poss_dup = true,
      .max_hits = 1,
  };
}

} // namespace

// ---------------------------------------------------------------------------
// Wire integrity
// ---------------------------------------------------------------------------

TEST_CASE("frames relay byte for byte in both directions", "[proxy][integration]") {
  Fixture fx;
  auto [client, broker] = fx.link();

  const std::string c2b = heartbeat_frame(1);
  client->write(c2b);
  CHECK(broker->read_exactly(c2b.size()) == c2b);

  const std::string b2c = trade_frame();
  broker->write(b2c);
  CHECK(client->read_exactly(b2c.size()) == b2c);

  REQUIRE(fx.observer.wait_forwarded(2));
  const auto counters = fx.proxy.counters();
  CHECK(counters.frames_observed == 2);
  CHECK(counters.frames_forwarded == 2);
  CHECK(counters.faults_injected == 0);

  fx.observer.with_lock([&] {
    REQUIRE(fx.observer.forwarded.size() == 2);
    CHECK(fx.observer.forwarded[0].direction == Direction::ClientToBroker);
    CHECK(fx.observer.forwarded[1].direction == Direction::BrokerToClient);
    return 0;
  });
}

TEST_CASE("fragmented reads and coalesced frames both relay intact", "[proxy][integration]") {
  Fixture fx;
  auto [client, broker] = fx.link();

  SECTION("a single frame split across many writes") {
    const std::string frame = trade_frame();
    for (const char c : frame) {
      broker->write(std::string_view{&c, 1});
    }
    CHECK(client->read_exactly(frame.size()) == frame);
  }

  SECTION("several frames coalesced into one write") {
    std::string batch;
    for (std::uint64_t i = 1; i <= 8; ++i) {
      batch += heartbeat_frame(i, "BROKER", "CLIENT");
    }
    broker->write(batch);
    CHECK(client->read_exactly(batch.size()) == batch);

    REQUIRE(fx.observer.wait_forwarded(8));
    fx.observer.with_lock([&] {
      REQUIRE(fx.observer.forwarded.size() == 8);
      for (std::size_t i = 0; i < 8; ++i) {
        CHECK(fx.observer.forwarded[i].seq_num == i + 1);
      }
      return 0;
    });
  }

  SECTION("a large burst survives partial writes in both directions") {
    std::string up_batch;
    std::string down_batch;
    for (std::uint64_t i = 1; i <= 200; ++i) {
      up_batch += heartbeat_frame(i, "CLIENT", "BROKER");
      down_batch += trade_frame(i);
    }
    std::thread writer([&] { broker->write(down_batch); });
    client->write(up_batch);
    const std::string got_down = client->read_exactly(down_batch.size());
    const std::string got_up = broker->read_exactly(up_batch.size());
    writer.join();
    CHECK(got_down == down_batch);
    CHECK(got_up == up_batch);
  }
}

TEST_CASE("valid frames before a corrupt frame in one read are still delivered", "[proxy][integration]") {
  // Defined behaviour: frames decoded before the error are complete, valid and
  // already committed, so they are flushed; the pair then closes reporting the
  // decode failure. The alternative -- retroactively discarding good data --
  // would make the relay lie about what crossed it.
  Fixture fx;
  auto [client, broker] = fx.link();

  const std::string good_a = heartbeat_frame(1, "BROKER", "CLIENT");
  const std::string good_b = heartbeat_frame(2, "BROKER", "CLIENT");
  std::string corrupt = trade_frame(3);
  corrupt[corrupt.size() - 2] = corrupt[corrupt.size() - 2] == '0' ? '1' : '0'; // break the checksum

  broker->write(good_a + good_b + corrupt);

  const std::string delivered = client->read_until_eof();
  CHECK(delivered == good_a + good_b);

  REQUIRE(fx.observer.wait_closed(1));
  fx.observer.with_lock([&] {
    REQUIRE(fx.observer.closed.size() == 1);
    CHECK(fx.observer.closed[0].reason == CloseReason::framing_error);
    CHECK(fx.observer.closed[0].detail.find("checksum_mismatch") != std::string::npos);
    CHECK(fx.observer.forwarded.size() == 2);
    return 0;
  });
}

TEST_CASE("an incomplete frame is never forwarded", "[proxy][integration]") {
  Fixture fx;
  auto [client, broker] = fx.link();

  const std::string frame = trade_frame();
  const std::string partial = frame.substr(0, frame.size() - 3);
  broker->write(partial);

  // Wait for the relay to have actually read those bytes. Reading a frame back
  // on the OTHER direction does not order this one: the two sockets are
  // independent, and asserting on the gauge without this wait races the io
  // thread. (It did: the whole-binary run failed here 22 times in 25.)
  REQUIRE(fx.observer.wait_for([&] {
    return fx.proxy.stats(Direction::BrokerToClient).buffered_bytes == partial.size();
  }));

  // Positive control: a complete frame on the same pair does cross promptly,
  // so the absence below is about the partial frame, not a dead relay.
  const std::string probe = heartbeat_frame(9, "CLIENT", "BROKER");
  client->write(probe);
  CHECK(broker->read_exactly(probe.size()) == probe);
  REQUIRE(fx.observer.wait_forwarded(1));

  // Nothing of the partial frame reached the client.
  CHECK(fx.proxy.stats(Direction::BrokerToClient).buffered_bytes == partial.size());
  CHECK(fx.proxy.counters().frames_forwarded == 1);
  CHECK(fx.proxy.counters().frames_observed == 1);

  broker->close();
  REQUIRE(fx.observer.wait_closed(1));
  REQUIRE(fx.observer.wait_for([&] { return !fx.observer.errors.empty(); }));
  fx.observer.with_lock([&] {
    CHECK(fx.observer.errors[0].find("do not form a complete frame") != std::string::npos);
    return 0;
  });
}

// ---------------------------------------------------------------------------
// Fault semantics
// ---------------------------------------------------------------------------

TEST_CASE("the suppressed frame never reaches the downstream socket", "[proxy][integration][fault]") {
  OneShotFault fault{trade_spec()};
  fault.arm();
  Fixture fx{ProxyConfig{}, fault.as_predicate()};
  auto [client, broker] = fx.link();

  // Positive control: the ACK crosses normally, so a later absence cannot be
  // blamed on a relay that was never working.
  const std::string ack = ack_frame(2);
  broker->write(ack);
  CHECK(client->read_exactly(ack.size()) == ack);

  const std::string trade = trade_frame(3, "TRADE-001");
  broker->write(trade);

  REQUIRE(fx.observer.wait_injected(1));

  // Independent evidence: drain the client socket to EOF and inspect every byte
  // that ever arrived. Not a prefix of the suppressed frame may appear.
  const std::string everything = ack + client->read_until_eof();
  CHECK(everything == ack);
  CHECK(everything.find("TRADE-001") == std::string::npos);
  CHECK(everything.find(trade) == std::string::npos);
  CHECK(everything.find(trade.substr(0, 16)) == std::string::npos);

  REQUIRE(fx.observer.wait_closed(1));
  fx.observer.with_lock([&] {
    REQUIRE(fx.observer.injected.size() == 1);
    CHECK(fx.observer.injected[0].exec_id == "TRADE-001");
    CHECK(fx.observer.injected[0].bytes == trade); // retained as evidence
    CHECK(fx.observer.closed[0].reason == CloseReason::fault_injected);

    // The suppressed frame was observed and decided, but never forwarded.
    const auto forwarded_trade = std::ranges::count_if(
        fx.observer.forwarded, [](const auto &f) { return f.seq_num == 3; });
    CHECK(forwarded_trade == 0);
    const auto observed_trade = std::ranges::count_if(
        fx.observer.observed, [](const auto &o) { return o.seq_num == 3; });
    CHECK(observed_trade == 1);
    return 0;
  });

  CHECK(fx.proxy.counters().faults_injected == 1);
  CHECK(fault.hits() == 1);
}

TEST_CASE("observation, decision and forwarding are distinct events", "[proxy][integration][fault]") {
  // A predicate match is not proof the suppression held, and a completed write
  // is not proof of application receipt. The relay must report all three
  // separately so an experiment can tell them apart.
  OneShotFault fault{trade_spec()};
  fault.arm();
  Fixture fx{ProxyConfig{}, fault.as_predicate()};
  auto [client, broker] = fx.link();

  broker->write(ack_frame(2));
  REQUIRE(fx.observer.wait_forwarded(1));
  broker->write(trade_frame(3));
  REQUIRE(fx.observer.wait_injected(1));
  REQUIRE(fx.observer.wait_closed(1));

  fx.observer.with_lock([&] {
    CHECK(fx.observer.observed.size() == 2);  // both frames seen
    CHECK(fx.observer.decided.size() == 2);   // both decided
    CHECK(fx.observer.forwarded.size() == 1); // only the ACK written out
    CHECK(fx.observer.injected.size() == 1);
    CHECK(fx.observer.decided[0].decision == Decision::Forward);
    CHECK(fx.observer.decided[1].decision == Decision::DropAndDisconnect);
    return 0;
  });
}

TEST_CASE("the fault event marks exclusion, not a finished disconnect", "[proxy][integration][fault]") {
  // on_fault_injected has to mean one specific thing: the frame is already out
  // of the transmission path for good. It must not mean "the predicate
  // matched, and a write chain may yet lose the race", and it must not be read
  // as proof that the disconnect has completed -- that is what
  // on_connection_close reports, strictly later.
  struct ProbingObserver final : RecordingObserver {
    Proxy *proxy = nullptr;
    std::size_t pending_at_injection = 999;
    std::uint64_t forwarded_at_injection = 999;
    bool already_closed_at_injection = true;

    void on_fault_injected(
        faulthex::wire::ConnectionId id, Direction d, const faulthex::wire::FrameMeta &m,
        std::string_view bytes) override {
      // Sampled on the io thread, synchronously with the event itself.
      pending_at_injection = proxy->stats(d).pending_bytes;
      forwarded_at_injection = proxy->counters().frames_forwarded;
      already_closed_at_injection = !closed.empty();
      RecordingObserver::on_fault_injected(id, d, m, bytes);
    }
  };

  OneShotFault fault{trade_spec()};
  fault.arm();
  asio::io_context io;
  UpstreamServer upstream{io};
  ProbingObserver observer;
  Proxy proxy{ProxyConfig{}, upstream.port(), fault.as_predicate(), observer};
  observer.proxy = &proxy;
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  auto broker = upstream.accept();

  // Drain a normal frame first, so the queue is provably empty for a reason
  // other than nothing ever having been sent.
  const std::string ack = ack_frame(2);
  broker->write(ack);
  CHECK(client.read_exactly(ack.size()) == ack);
  REQUIRE(observer.wait_forwarded(1));

  broker->write(trade_frame(3, "TRADE-001"));
  REQUIRE(observer.wait_injected(1));

  // At the instant the fault was reported: nothing of the suppressed frame was
  // queued for the downstream socket, and the forwarded count had not moved.
  CHECK(observer.pending_at_injection == 0);
  CHECK(observer.forwarded_at_injection == 1);

  // And the pair was still open: the fault event is not disconnect evidence.
  CHECK_FALSE(observer.already_closed_at_injection);

  REQUIRE(observer.wait_closed(1));
  CHECK(observer.closed.front().reason == CloseReason::fault_injected);
  CHECK(proxy.counters().frames_forwarded == 1);

  proxy.stop();
  client.close();
  upstream.close();
}

TEST_CASE("non-matching frames pass through untouched", "[proxy][integration][fault]") {
  OneShotFault fault{trade_spec()};
  fault.arm();
  Fixture fx{ProxyConfig{}, fault.as_predicate()};
  auto [client, broker] = fx.link();

  // Right direction and MsgType, wrong ExecID -- and the same frame travelling
  // the other way, which the direction clause must reject.
  const std::string other = trade_frame(3, "TRADE-999");
  broker->write(other);
  CHECK(client->read_exactly(other.size()) == other);

  const std::string upstream_copy = trade_frame(4, "TRADE-001");
  client->write(upstream_copy);
  CHECK(broker->read_exactly(upstream_copy.size()) == upstream_copy);

  // The peer can read the bytes before our write-completion handler runs, so
  // wait on the forwarding events rather than inferring them from the read.
  REQUIRE(fx.observer.wait_forwarded(2));
  CHECK_FALSE(fault.fired());
  CHECK(fx.proxy.counters().faults_injected == 0);
  CHECK(fx.proxy.counters().frames_forwarded == 2);
}

TEST_CASE("fired state survives reconnection and is not re-armed", "[proxy][integration][fault]") {
  OneShotFault fault{trade_spec()};
  fault.arm();
  Fixture fx{ProxyConfig{}, fault.as_predicate()};

  {
    auto [client, broker] = fx.link();
    broker->write(trade_frame(3));
    REQUIRE(fx.observer.wait_injected(1));
    REQUIRE(fx.observer.wait_closed(1));
    CHECK(client->read_until_eof().empty());
  }

  // Reconnect: a brand-new pair, same experiment, same fault object.
  auto [client2, broker2] = fx.link();
  REQUIRE(fx.observer.wait_for([&] { return fx.observer.opened.size() >= 2; }));

  const std::string replay = trade_frame(3);
  broker2->write(replay);
  CHECK(client2->read_exactly(replay.size()) == replay);

  CHECK(fault.hits() == 1);
  CHECK(fx.proxy.counters().faults_injected == 1);
  CHECK(fx.proxy.counters().connections_opened == 2);
}

TEST_CASE("a new connection does not inherit incomplete bytes", "[proxy][integration][fault]") {
  Fixture fx;
  const std::string frame = trade_frame(3);

  {
    auto [client, broker] = fx.link();
    broker->write(frame.substr(0, 20)); // half a frame, then drop the connection
    REQUIRE(fx.observer.wait_for([&] {
      return fx.proxy.stats(Direction::BrokerToClient).buffered_bytes == 20;
    }));
    broker->close();
    client->close();
    REQUIRE(fx.observer.wait_closed(1));
  }

  auto [client2, broker2] = fx.link();
  REQUIRE(fx.observer.wait_for([&] { return fx.observer.opened.size() >= 2; }));
  CHECK(fx.proxy.stats(Direction::BrokerToClient).buffered_bytes == 0);

  // If the stale 20 bytes had carried over, this frame would decode as garbage.
  broker2->write(frame);
  CHECK(client2->read_exactly(frame.size()) == frame);
  fx.observer.with_lock([&] {
    CHECK(fx.observer.closed.size() == 1);
    return 0;
  });
}

// ---------------------------------------------------------------------------
// Backpressure
// ---------------------------------------------------------------------------

TEST_CASE("a stalled reader bounds memory instead of growing the queue", "[proxy][integration][backpressure]") {
  ProxyConfig config;
  config.pause_read_above_bytes = 16 * 1024;
  config.resume_read_below_bytes = 4 * 1024;
  config.max_pending_bytes = 256 * 1024;
  Fixture fx{config};
  auto [client, broker] = fx.link();

  // The client never reads. The relay must stop pulling from the broker once
  // the client-bound queue passes the pause mark.
  const std::string frame = trade_frame(1);
  std::string burst;
  while (burst.size() < 4 * 1024 * 1024) {
    burst += frame;
  }

  // The writer never blocks. Once the relay pauses, the broker's send buffer
  // fills, and a blocking write would wait for ever if the pause mark was
  // reached while it was already inside the call. Which side of that race a
  // run lands on depends on the platform's socket buffers.
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  std::atomic<bool> writer_done{false};
  std::atomic<bool> backpressure_engaged{false};
  std::jthread writer([&] {
    std::error_code ec;
    broker->socket().non_blocking(true, ec);
    std::size_t offset = 0;
    while (offset < burst.size() && !ec && std::chrono::steady_clock::now() < deadline) {
      if (fx.proxy.stats(Direction::BrokerToClient).pending_bytes >= config.pause_read_above_bytes) {
        backpressure_engaged = true;
        break;
      }
      const std::size_t n = broker->socket().write_some(
          asio::buffer(burst.data() + offset, std::min<std::size_t>(64 * 1024, burst.size() - offset)), ec);
      offset += n;
      if (ec == asio::error::would_block) {
        ec.clear();
        std::this_thread::sleep_for(1ms);
      }
    }
    std::error_code ignored;
    broker->socket().non_blocking(false, ignored);
    writer_done = true;
  });

  // Memory stays bounded for the whole run.
  std::size_t worst_pending = 0;
  std::size_t worst_buffered = 0;
  while (std::chrono::steady_clock::now() < deadline && !writer_done) {
    const auto stats = fx.proxy.stats(Direction::BrokerToClient);
    worst_pending = std::max(worst_pending, stats.pending_bytes);
    worst_buffered = std::max(worst_buffered, stats.buffered_bytes);
    REQUIRE(stats.pending_bytes <= config.max_pending_bytes);
    REQUIRE(stats.buffered_bytes <= config.framer_limits.max_buffered_bytes);
  }
  writer.join();

  INFO("worst pending " << worst_pending << ", worst buffered " << worst_buffered);
  // The queue reached the pause mark at some point, seen by either thread;
  // otherwise this run never exercised backpressure at all.
  CHECK((backpressure_engaged.load() || worst_pending >= config.pause_read_above_bytes));
  CHECK(worst_pending <= config.max_pending_bytes);

  // No resource-limit close: backpressure, not failure.
  fx.observer.with_lock([&] {
    for (const auto &c : fx.observer.closed) {
      CHECK(c.reason != CloseReason::resource_limit);
    }
    return 0;
  });

  // And the relay recovers: once the client drains, traffic flows again.
  const std::string drained = client->read_exactly(frame.size() * 4);
  CHECK(drained.starts_with(frame));
}

TEST_CASE("exceeding the hard pending ceiling is a diagnosable close", "[proxy][integration][backpressure]") {
  // Backstop behaviour: with the pause mark above the hard ceiling, a stalled
  // reader must produce an explicit resource_limit close rather than growth.
  ProxyConfig config;
  config.pause_read_above_bytes = 8 * 1024 * 1024; // deliberately never engages
  config.resume_read_below_bytes = 1024;
  config.max_pending_bytes = 64 * 1024;
  Fixture fx{config};
  auto [client, broker] = fx.link();

  const std::string frame = trade_frame(1);
  std::string burst;
  while (burst.size() < 2 * 1024 * 1024) {
    burst += frame;
  }
  std::thread writer([&] {
    std::error_code ignored;
    static_cast<void>(asio::write(broker->socket(), asio::buffer(burst), ignored));
  });

  REQUIRE(fx.observer.wait_closed(1));
  fx.observer.with_lock([&] {
    REQUIRE_FALSE(fx.observer.closed.empty());
    CHECK(fx.observer.closed[0].reason == CloseReason::resource_limit);
    CHECK(fx.observer.closed[0].detail.find("exceeds") != std::string::npos);
    return 0;
  });
  client->close();
  writer.join();
}

TEST_CASE("teardown is bounded even when the peer stops reading", "[proxy][integration][lifecycle]") {
  // Before the flush deadline existed, EOF with a non-empty queue left the
  // pair open for as long as the peer refused to read: a probe held it open
  // past ten seconds, and teardown was bounded only by someone calling stop().
  ProxyConfig config;
  config.pause_read_above_bytes = 8 * 1024 * 1024; // let a real queue build
  config.max_pending_bytes = 16 * 1024 * 1024;
  config.flush_timeout = 300ms;
  Fixture fx{config};

  auto [client, broker] = fx.link();
  client->socket().set_option(asio::socket_base::receive_buffer_size(4096));

  // The batch stays below the pause mark, so the relay keeps reading and the
  // whole of it is written before EOF is sent. On Windows, shutting down the
  // send side while another thread is inside a blocking send can abort the
  // connection with a reset, which the relay rightly reports as io_error.
  std::string batch;
  for (std::uint64_t i = 1; i <= 10000; ++i) {
    batch += make_frame({"35=0", "34=" + std::to_string(i), "49=BROKER", "56=CLIENT",
                         "58=" + std::string(400, 'x')});
  }
  REQUIRE(batch.size() < config.pause_read_above_bytes);

  const auto deadline = std::chrono::steady_clock::now() + 5s;
  std::size_t fed = 0;
  std::error_code feed_ec;
  broker->socket().non_blocking(true, feed_ec);
  while (fed < batch.size() && !feed_ec && std::chrono::steady_clock::now() < deadline) {
    fed += broker->socket().write_some(
        asio::buffer(batch.data() + fed, std::min<std::size_t>(64 * 1024, batch.size() - fed)), feed_ec);
    if (feed_ec == asio::error::would_block) {
      feed_ec.clear();
      std::this_thread::sleep_for(1ms);
    }
  }
  broker->socket().non_blocking(false, feed_ec);
  REQUIRE(fed == batch.size());

  // Wait until a substantial queue has actually formed toward the stalled client.
  REQUIRE(fx.observer.wait_for([&] {
    return fx.proxy.stats(Direction::BrokerToClient).pending_bytes > 256 * 1024;
  }));

  const auto before = std::chrono::steady_clock::now();
  broker->shutdown_send(); // EOF with the queue non-empty and the client not reading

  REQUIRE(fx.observer.wait_closed(1, 5s));
  const auto elapsed = std::chrono::steady_clock::now() - before;
  INFO("closed after " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms");
  CHECK(elapsed < 5s);

  fx.observer.with_lock([&] {
    INFO("close: " << faulthex::wire::to_string(fx.observer.closed[0].reason) << ": "
                   << fx.observer.closed[0].detail);
    // The original cause is preserved; the truncation is how teardown finished.
    CHECK(fx.observer.closed[0].reason == CloseReason::peer_eof);
    CHECK(fx.observer.closed[0].detail.find("flush truncated") != std::string::npos);
    CHECK(std::ranges::any_of(fx.observer.errors, [](const std::string &e) {
      return e.find("bytes undelivered") != std::string::npos;
    }));

    // Frames that were queued but never written must not be counted as
    // forwarded: decoded and enqueued is not delivered.
    CHECK(fx.observer.forwarded.size() < fx.observer.observed.size());
    return 0;
  });
  CHECK(fx.proxy.counters().frames_forwarded < fx.proxy.counters().frames_observed);

  client->close();
}

TEST_CASE("stop() during a stalled flush returns promptly", "[proxy][integration][lifecycle]") {
  ProxyConfig config;
  config.pause_read_above_bytes = 8 * 1024 * 1024;
  config.max_pending_bytes = 16 * 1024 * 1024;
  config.flush_timeout = 60s; // deliberately long: stop() must not wait for it
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;
  Proxy proxy{config, upstream.port(), {}, observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  client.socket().set_option(asio::socket_base::receive_buffer_size(4096));
  auto broker = upstream.accept();

  std::string batch;
  for (std::uint64_t i = 1; i <= 40000; ++i) {
    batch += make_frame({"35=0", "34=" + std::to_string(i), "49=BROKER", "56=CLIENT",
                         "58=" + std::string(400, 'x')});
  }
  std::thread feeder([&] {
    std::error_code ignored;
    asio::write(broker->socket(), asio::buffer(batch), ignored);
  });
  REQUIRE(observer.wait_for([&] {
    return proxy.stats(Direction::BrokerToClient).pending_bytes > 256 * 1024;
  }));
  broker->shutdown_send();

  const auto before = std::chrono::steady_clock::now();
  proxy.stop();
  const auto elapsed = std::chrono::steady_clock::now() - before;
  INFO("stop() took " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms");
  CHECK(elapsed < 5s); // not the 60s flush deadline
  CHECK_FALSE(proxy.running());

  client.close();
  feeder.join();
  upstream.close();
}

// ---------------------------------------------------------------------------
// Evidence: a frame's three possible endings
// ---------------------------------------------------------------------------

TEST_CASE("a successful write is reported as enqueued then forwarded", "[proxy][integration][evidence]") {
  Fixture fx;
  auto [client, broker] = fx.link();
  const std::string frame = ack_frame(1);
  broker->write(frame);
  REQUIRE(client->read_exactly(frame.size()) == frame);
  REQUIRE(fx.observer.wait_forwarded(1));

  fx.observer.with_lock([&] {
    REQUIRE(fx.observer.enqueued.size() == 1);
    CHECK(fx.observer.enqueued[0].seq_num == 1);
    CHECK(fx.observer.enqueued[0].bytes == frame.size());
    REQUIRE(fx.observer.forwarded.size() == 1);
    CHECK(fx.observer.forwarded[0].seq_num == 1);
    CHECK(fx.observer.forwarded[0].bytes == frame.size());
    // The three endings are exclusive. This one ended in a completed write.
    CHECK(fx.observer.write_failures.empty());
    CHECK(fx.observer.abandoned.empty());
    return 0;
  });
}

TEST_CASE("a suppressed frame is never enqueued and never written", "[proxy][integration][evidence]") {
  // The discriminating case for C21. Suppression must be distinguishable from
  // a write that failed: here not one byte was handed to the socket, and the
  // journal must be able to say so rather than infer it from an absence.
  auto fault = std::make_unique<OneShotFault>(trade_spec());
  fault->arm();
  Fixture fx{ProxyConfig{}, fault->as_predicate()};
  auto [client, broker] = fx.link();

  const std::string ack = ack_frame(2);
  broker->write(ack);
  REQUIRE(client->read_exactly(ack.size()) == ack);
  REQUIRE(fx.observer.wait_forwarded(1));

  const std::string trade = trade_frame(3, "TRADE-001");
  broker->write(trade);
  REQUIRE(fx.observer.wait_injected(1));
  REQUIRE(fx.observer.wait_closed(1));

  fx.observer.with_lock([&] {
    // The ack was enqueued and forwarded. The trade was neither.
    CHECK(std::ranges::count_if(fx.observer.enqueued, [](const auto &e) { return e.seq_num == 3; }) == 0);
    CHECK(std::ranges::count_if(fx.observer.forwarded, [](const auto &f) { return f.seq_num == 3; }) == 0);
    CHECK(std::ranges::count_if(fx.observer.write_failures, [](const auto &w) { return w.seq_num == 3; }) == 0);
    CHECK(std::ranges::count_if(fx.observer.abandoned, [](const auto &a) { return a.seq_num == 3; }) == 0);
    // And it was reported as suppressed, with the bytes retained.
    REQUIRE(fx.observer.injected.size() == 1);
    CHECK(fx.observer.injected[0].seq_num == 3);
    return 0;
  });
}

TEST_CASE("a failed write reports how far it got", "[proxy][integration][evidence]") {
  // The other half of C21: a frame that put real bytes on the peer's socket
  // before the write failed. "Not forwarded" is true of this and of a
  // suppressed frame, and they are opposite claims about what the peer saw.
  //
  // A write must be in flight, and stuck, when the client resets. Large
  // frames alone do not ensure that: Linux autotunes the relay's send buffer
  // to several 512 KiB frames, so a relay that has handed everything read so
  // far to the kernel has nothing in flight, the read side sees the reset
  // first, and every frame ends as forwarded or abandoned with no write left
  // to fail. What ensures it is a batch larger than the kernel can take
  // (8 MiB against a send buffer that autotunes to at most a few MiB), read
  // whole by the relay before the reset, to a client that never reads.
  constexpr std::size_t kFrames = 16;
  ProxyConfig config;
  config.pause_read_above_bytes = 32 * 1024 * 1024;
  config.max_pending_bytes = 64 * 1024 * 1024;
  config.framer_limits.max_body_length = 2 * 1024 * 1024;
  config.framer_limits.max_buffered_bytes = 4 * 1024 * 1024;
  Fixture fx{config};
  auto [client, broker] = fx.link();
  client->socket().set_option(asio::socket_base::receive_buffer_size(4096));

  // Queue far more than the client's window and the relay's send buffer can
  // hold (Linux autotunes the latter up to a few MiB), then make the client
  // vanish with a reset so the in-flight write fails rather than blocking.
  std::string batch;
  for (std::uint64_t i = 1; i <= kFrames; ++i) {
    batch += make_frame({"35=0", "34=" + std::to_string(i), "49=BROKER", "56=CLIENT",
                         "58=" + std::string(512 * 1024, 'y')});
  }
  // A jthread, so that a failed REQUIRE below joins it instead of
  // terminating the process with a blocked write still outstanding.
  std::jthread feeder([&] {
    std::error_code ignored;
    asio::write(broker->socket(), asio::buffer(batch), ignored);
  });

  // Reset only once the relay has read the whole batch: the client never
  // reads, so from then on the queue cannot drain and a write is blocked.
  // Resetting earlier lets the relay hand everything it has read so far to
  // the kernel first, and then no write is in flight when the reset lands.
  REQUIRE(fx.observer.wait_for([&] {
    return std::ranges::count_if(fx.observer.enqueued, [](const auto &e) {
             return e.direction == Direction::BrokerToClient;
           }) == static_cast<std::ptrdiff_t>(kFrames);
  }));
  REQUIRE(fx.proxy.stats(Direction::BrokerToClient).pending_bytes > 0);
  client->socket().set_option(asio::socket_base::linger(true, 0)); // reset, not FIN
  client->close();

  REQUIRE(fx.observer.wait_for([&] { return !fx.observer.write_failures.empty(); }));
  REQUIRE(fx.observer.wait_closed(1));

  fx.observer.with_lock([&] {
    REQUIRE(fx.observer.write_failures.size() == 1); // one frame was in flight
    const auto &failure = fx.observer.write_failures.front();
    CHECK(failure.direction == Direction::BrokerToClient);
    CHECK(failure.expected > 0);
    CHECK(failure.written <= failure.expected);
    CHECK_FALSE(failure.reason.empty());
    INFO("write failed after " << failure.written << " of " << failure.expected
                               << " bytes: " << failure.reason);

    // The frame that failed is not reported as forwarded, and not reported as
    // abandoned either -- it has its own ending.
    CHECK(std::ranges::none_of(fx.observer.forwarded, [&](const auto &f) {
      return f.direction == failure.direction && f.seq_num == failure.seq_num;
    }));
    CHECK(std::ranges::none_of(fx.observer.abandoned, [&](const auto &a) {
      return a.direction == failure.direction && a.seq_num == failure.seq_num;
    }));
    return 0;
  });

  // Every frame the relay committed to the queue has exactly one ending.
  const auto accounted = fx.observer.with_lock([&] {
    return fx.observer.forwarded.size() + fx.observer.abandoned.size()
         + fx.observer.write_failures.size();
  });
  const auto enqueued = fx.observer.with_lock([&] { return fx.observer.enqueued.size(); });
  CHECK(accounted == enqueued);
}

TEST_CASE("an idle relay does not spin", "[proxy][integration][backpressure]") {
  Fixture fx;
  auto [client, broker] = fx.link();
  REQUIRE(fx.observer.wait_for([&] { return !fx.observer.opened.empty(); }));

  // Nothing is sent. If the read loop busy-looped, these counters would move.
  const auto before = fx.proxy.counters();
  CHECK_FALSE(fx.observer.wait_for([&] { return !fx.observer.observed.empty(); }, 300ms));
  const auto after = fx.proxy.counters();
  CHECK(before.frames_observed == after.frames_observed);
  CHECK(after.frames_observed == 0);
}

// ---------------------------------------------------------------------------
// Lifecycle and shutdown
// ---------------------------------------------------------------------------

TEST_CASE("upstream connect failure is reported and the listener survives", "[proxy][integration][lifecycle]") {
  asio::io_context io;
  RecordingObserver observer;
  std::uint16_t dead_port = 0;
  {
    // Bind and immediately release a port so nothing is listening on it.
    asio::ip::tcp::acceptor probe(io, asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0});
    dead_port = probe.local_endpoint().port();
  }

  Proxy proxy{ProxyConfig{}, dead_port, {}, observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);

  REQUIRE(observer.wait_closed(1));
  observer.with_lock([&] {
    CHECK(observer.closed[0].reason == CloseReason::upstream_connect_failed);
    return 0;
  });

  // Still accepting afterwards.
  BlockingPeer again{io};
  REQUIRE_NOTHROW(again.connect(port));
  REQUIRE(observer.wait_for([&] { return observer.opened.size() >= 2; }));
  proxy.stop();
}

TEST_CASE("EOF ends the pair after flushing, in either direction", "[proxy][integration][lifecycle]") {
  // Documented policy: a FIX session is bidirectional, so EOF from either peer
  // ends the pair. TCP cannot tell shutdown(SHUT_WR) from a full close, so
  // waiting for a second EOF would hang whenever the first peer closed fully.
  // Nothing already decoded is dropped, and the surviving peer sees a clean
  // FIN rather than a reset.
  Fixture fx;

  SECTION("client EOF closes the pair and the broker sees a clean EOF") {
    auto [client, broker] = fx.link();
    const std::string frame = heartbeat_frame(1);
    client->write(frame);
    CHECK(broker->read_exactly(frame.size()) == frame);

    client->close();
    REQUIRE(fx.observer.wait_closed(1));
    CHECK(broker->read_until_eof().empty()); // EOF, not a reset
    fx.observer.with_lock([&] {
      CHECK(fx.observer.closed[0].reason == CloseReason::peer_eof);
      return 0;
    });
  }

  SECTION("broker EOF closes the pair") {
    auto [client, broker] = fx.link();
    broker->shutdown_send();
    REQUIRE(fx.observer.wait_closed(1));
    fx.observer.with_lock([&] {
      CHECK(fx.observer.closed[0].reason == CloseReason::peer_eof);
      return 0;
    });
  }

  SECTION("data written immediately before EOF is still delivered") {
    auto [client, broker] = fx.link();
    // One frame and the close, back to back: the frame must survive the race.
    const std::string frame = trade_frame(5);
    broker->write(frame);
    broker->shutdown_send();

    CHECK(client->read_until_eof() == frame);
    REQUIRE(fx.observer.wait_closed(1));
    fx.observer.with_lock([&] {
      CHECK(fx.observer.forwarded.size() == 1);
      CHECK(fx.observer.closed[0].reason == CloseReason::peer_eof);
      return 0;
    });
  }

  SECTION("several queued frames are all flushed before the close") {
    auto [client, broker] = fx.link();
    std::string batch;
    for (std::uint64_t i = 1; i <= 50; ++i) {
      batch += trade_frame(i);
    }
    broker->write(batch);
    broker->shutdown_send();

    CHECK(client->read_until_eof() == batch);
    REQUIRE(fx.observer.wait_closed(1));
    CHECK(fx.proxy.counters().frames_forwarded == 50);
  }
}

TEST_CASE("an abrupt peer disconnect closes the pair once", "[proxy][integration][lifecycle]") {
  Fixture fx;
  auto [client, broker] = fx.link();

  const std::string frame = heartbeat_frame(1);
  client->write(frame);
  CHECK(broker->read_exactly(frame.size()) == frame);

  broker->socket().set_option(asio::socket_base::linger(true, 0)); // force RST
  broker->close();

  REQUIRE(fx.observer.wait_closed(1));
  CHECK_FALSE(fx.observer.wait_closed(2, 300ms)); // exactly once
  CHECK(fx.proxy.counters().connections_closed == 1);
}

TEST_CASE("a pair closes exactly once however many causes pile up", "[proxy][integration][lifecycle]") {
  // The relay guards "close both sides exactly once" in two places, which
  // makes the invariant invisible to any single-mutation experiment: remove
  // either guard and the other still holds. So assert it directly, by driving
  // three independent close causes at the same connection.
  OneShotFault fault{trade_spec()};
  fault.arm();
  Fixture fx{ProxyConfig{}, fault.as_predicate()};
  auto [client, broker] = fx.link();

  // Cause 1: the fault.
  broker->write(trade_frame(3));
  REQUIRE(fx.observer.wait_injected(1));
  REQUIRE(fx.observer.wait_closed(1));

  // Cause 2: both peers drop their sockets.
  broker->socket().set_option(asio::socket_base::linger(true, 0));
  broker->close();
  client->close();

  // Cause 3: the proxy shuts down.
  fx.proxy.stop();

  const auto id = fx.observer.with_lock([&] { return fx.observer.closed.at(0).id; });
  const auto closes_for_pair = fx.observer.with_lock([&] {
    return std::ranges::count_if(fx.observer.closed, [&](const auto &c) { return c.id == id; });
  });
  CHECK(closes_for_pair == 1);
  CHECK(fx.observer.with_lock([&] { return fx.observer.closed.size(); }) == 1);
  CHECK(fx.proxy.counters().connections_closed == 1);
  CHECK(fx.proxy.counters().connections_opened == 1);

  // And the reason reported is the first real cause, not a later teardown.
  fx.observer.with_lock([&] {
    CHECK(fx.observer.closed[0].reason == CloseReason::fault_injected);
    return 0;
  });
}

TEST_CASE("concurrent stop() from several external threads is serialised", "[proxy][integration][lifecycle]") {
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;
  Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  auto broker = upstream.accept();
  REQUIRE(observer.wait_for([&] { return !observer.opened.empty(); }));

  // Every caller must return only once teardown has actually completed, not
  // while it is still in flight.
  std::atomic<int> returned{0};
  std::atomic<int> still_running_on_return{0};
  std::vector<std::thread> stoppers;
  stoppers.reserve(8);
  for (int i = 0; i < 8; ++i) {
    stoppers.emplace_back([&] {
      proxy.stop();
      // Counted, not asserted here. Catch2's assertion macros write
      // unsynchronised globals, so a CHECK on a worker thread is itself a
      // data race and masks real ones under ThreadSanitizer.
      if (proxy.running()) {
        still_running_on_return.fetch_add(1);
      }
      ++returned;
    });
  }
  for (auto &t : stoppers) {
    t.join();
  }
  CHECK(still_running_on_return.load() == 0);
  CHECK(returned == 8);
  CHECK_FALSE(proxy.running());
  CHECK(proxy.counters().connections_closed == 1);
  upstream.close();
}

TEST_CASE("stop() from inside a callback is reported, not a deadlock", "[proxy][integration][lifecycle]") {
  // Unsupported context. Before this was handled it hung forever: the io
  // thread waited for a handler only it could run, then tried to join itself.
  struct SelfStopping final : RecordingObserver {
    Proxy *proxy = nullptr;
    void on_connection_open(faulthex::wire::ConnectionId id) override {
      RecordingObserver::on_connection_open(id);
      proxy->stop(); // from the io thread
    }
  };

  asio::io_context io;
  UpstreamServer upstream{io};
  SelfStopping observer;
  Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
  observer.proxy = &proxy;
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);

  // The misuse is reported and the sockets are closed.
  REQUIRE(observer.wait_for([&] {
    return std::ranges::any_of(observer.errors, [](const std::string &e) {
      return e.find("called from the io thread") != std::string::npos;
    });
  }));

  // And a stop() from a supported thread still completes the join.
  proxy.stop();
  CHECK_FALSE(proxy.running());
  upstream.close();
}

TEST_CASE("a throwing observer closes the pair instead of the io thread", "[proxy][integration][lifecycle]") {
  // Before this was handled the exception unwound out of io_context::run():
  // the io thread died, the listener and both sockets stayed open, running()
  // went false and stop() then waited out its full acknowledgement deadline.
  struct ThrowingObserver final : RecordingObserver {
    void on_frame_observed(
        faulthex::wire::ConnectionId id, Direction d, const faulthex::wire::Frame &f) override {
      RecordingObserver::on_frame_observed(id, d, f);
      throw std::runtime_error("observer blew up");
    }
  };

  asio::io_context io;
  UpstreamServer upstream{io};
  ThrowingObserver observer;
  Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  auto broker = upstream.accept();
  client.write(ack_frame(1));

  REQUIRE(observer.wait_closed(1));
  CHECK(observer.closed.front().reason == CloseReason::callback_error);
  CHECK(observer.closed.front().detail.find("observer blew up") != std::string::npos);
  CHECK(std::ranges::any_of(observer.errors, [](const std::string &e) {
    return e.find("callback threw") != std::string::npos;
  }));

  // Fail closed: the frame the throwing callback saw is not delivered.
  CHECK(observer.forwarded.empty());
  CHECK(proxy.counters().frames_forwarded == 0);
  CHECK(broker->read_until_eof().empty());

  // The io loop and the listener both survived: a second client is accepted.
  CHECK(proxy.running());
  BlockingPeer again{io};
  again.connect(port);
  auto broker2 = upstream.accept();
  REQUIRE(observer.wait_for([&] { return observer.opened.size() == 2; }));

  const auto before = std::chrono::steady_clock::now();
  proxy.stop();
  const auto elapsed = std::chrono::steady_clock::now() - before;
  INFO("stop() took " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms");
  CHECK(elapsed < 2s); // not the 5s deadline a dead io thread produced
  CHECK_FALSE(proxy.running());

  client.close();
  again.close();
  upstream.close();
}

TEST_CASE("a throwing predicate fails closed and forwards nothing", "[proxy][integration][fault]") {
  // A predicate that throws has not decided anything. Forwarding the frame
  // anyway would record a delivery no fault engine sanctioned, so the frame is
  // dropped and the pair closes with a diagnosable reason.
  Fixture fx{ProxyConfig{}, [](Direction, const faulthex::wire::FrameMeta &) -> Decision {
               throw std::runtime_error("predicate blew up");
             }};
  auto [client, broker] = fx.link();
  client->write(ack_frame(1));

  REQUIRE(fx.observer.wait_closed(1));
  CHECK(fx.observer.closed.front().reason == CloseReason::callback_error);
  CHECK(fx.observer.closed.front().detail.find("predicate blew up") != std::string::npos);

  CHECK(fx.observer.observed.size() == 1); // it was seen
  CHECK(fx.observer.decided.empty());      // but never judged
  CHECK(fx.observer.forwarded.empty());
  CHECK(fx.observer.injected.empty());     // and not claimed as an injected fault
  CHECK(fx.proxy.counters().frames_forwarded == 0);
  CHECK(broker->read_until_eof().empty());
  CHECK(fx.proxy.running());
}

TEST_CASE("stop is idempotent and leaves no listener behind", "[proxy][integration][lifecycle]") {
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;
  std::uint16_t port = 0;
  {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    port = proxy.start();
    CHECK(proxy.running());

    BlockingPeer client{io};
    client.connect(port);
    auto broker = upstream.accept();
    const std::string frame = heartbeat_frame(1);
    client.write(frame);
    CHECK(broker->read_exactly(frame.size()) == frame);

    proxy.stop();
    proxy.stop(); // idempotent
    proxy.stop();
    CHECK_FALSE(proxy.running());
  } // destructor stops again

  // The port is free: a fresh acceptor can take it.
  asio::ip::tcp::acceptor rebind(io);
  rebind.open(asio::ip::tcp::v4());
  rebind.set_option(asio::ip::tcp::acceptor::reuse_address(true));
  std::error_code ec;
  rebind.bind(asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), port}, ec);
  CHECK_FALSE(ec);
  upstream.close();
}

TEST_CASE("stop during an in-flight transfer tears down cleanly", "[proxy][integration][lifecycle]") {
  ProxyConfig config;
  config.pause_read_above_bytes = 32 * 1024;
  config.resume_read_below_bytes = 8 * 1024;
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;

  Proxy proxy{config, upstream.port(), {}, observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  auto broker = upstream.accept();

  // Flood a client that never reads, so reads, writes and backpressure are all
  // live when stop() arrives.
  std::atomic<bool> stop_writer{false};
  std::thread writer([&] {
    const std::string frame = trade_frame(1);
    std::error_code ec;
    while (!stop_writer && !ec) {
      static_cast<void>(broker->socket().write_some(asio::buffer(frame), ec));
    }
  });

  REQUIRE(observer.wait_observed(1));
  proxy.stop();
  CHECK_FALSE(proxy.running());

  stop_writer = true;
  client.close();
  writer.join();

  observer.with_lock([&] {
    REQUIRE_FALSE(observer.closed.empty());
    CHECK(observer.closed.back().reason == CloseReason::shutdown);
    return 0;
  });
  upstream.close();
}

TEST_CASE("stop before any connection, and after a failed start, are safe", "[proxy][integration][lifecycle]") {
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;

  SECTION("started but never connected") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    CHECK(proxy.start() != 0);
    proxy.stop();
    CHECK(proxy.counters().connections_opened == 0);
  }

  SECTION("never started at all") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    CHECK(proxy.bound_port() == 0);
    REQUIRE_NOTHROW(proxy.stop());
    REQUIRE_NOTHROW(proxy.stop());
  }
  upstream.close();
}

TEST_CASE("a second connection supersedes the first and is reported", "[proxy][integration][lifecycle]") {
  Fixture fx;
  auto [client1, broker1] = fx.link();
  REQUIRE(fx.observer.wait_for([&] { return fx.observer.opened.size() == 1; }));

  auto [client2, broker2] = fx.link();
  REQUIRE(fx.observer.wait_for([&] { return fx.observer.opened.size() == 2; }));
  REQUIRE(fx.observer.wait_closed(1));

  fx.observer.with_lock([&] {
    CHECK(fx.observer.closed[0].reason == CloseReason::replaced);
    return 0;
  });

  const std::string frame = trade_frame(7);
  broker2->write(frame);
  CHECK(client2->read_exactly(frame.size()) == frame);
}

TEST_CASE("close reasons have distinct names", "[proxy][unit]") {
  const std::vector<CloseReason> all{
      CloseReason::peer_eof,      CloseReason::fault_injected, CloseReason::framing_error,
      CloseReason::resource_limit, CloseReason::io_error,      CloseReason::upstream_connect_failed,
      CloseReason::replaced,      CloseReason::shutdown,
  };
  std::set<std::string_view> names;
  for (const auto reason : all) {
    const std::string_view name = faulthex::wire::to_string(reason);
    CHECK(name != "unknown");
    names.insert(name);
  }
  CHECK(names.size() == all.size());
}

// A proxy runs once, and says so.
//
// The regression behind this: stop() latched a "joined" flag on every path,
// including the one where start() had never run -- which the header documents
// as safe. A start() after that bound a socket, returned a real port and set
// running() true, but its io_context had already been stopped, so the loop
// exited at once: the proxy accepted nothing and reported no error. The next
// stop() returned early without joining, and ~Proxy then destroyed a joinable
// std::thread, aborting the process.
TEST_CASE("a proxy runs once, and refuses the starts that would be lies",
          "[proxy][integration][lifecycle]") {
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;

  SECTION("stop before start leaves the proxy working, not merely startable") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    REQUIRE_NOTHROW(proxy.stop());

    const auto port = proxy.start();
    REQUIRE(port != 0);

    // The point of the test. A returned port proves nothing: the broken
    // version got this far and then sat deaf. The proxy has to actually
    // accept a connection, link it upstream and carry a frame.
    BlockingPeer client{io};
    client.connect(port);
    // Waited for before accepting upstream, so a proxy that never accepts
    // fails this test in bounded time instead of hanging in accept().
    REQUIRE(observer.wait_for([&] { return observer.opened.size() == 1; }));
    const auto broker = upstream.accept();

    const auto frame = heartbeat_frame(1);
    client.write(frame);
    CHECK(broker->read_exactly(frame.size()) == frame);
    REQUIRE(observer.wait_forwarded(1));

    client.close();
    proxy.stop();
    CHECK(proxy.counters().connections_opened == 1);
    CHECK(proxy.counters().frames_forwarded == 1);
  }

  SECTION("starting twice is refused rather than overwriting the io thread") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    const auto port = proxy.start();
    REQUIRE(port != 0);
    REQUIRE_THROWS_AS(proxy.start(), std::logic_error);
    // The first start is untouched by the refusal.
    CHECK(proxy.bound_port() == port);
    CHECK(proxy.running());
    proxy.stop();
  }

  SECTION("a stopped proxy refuses to start again") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    REQUIRE(proxy.start() != 0);
    proxy.stop();
    REQUIRE_THROWS_AS(proxy.start(), std::logic_error);
    // And stop() after the refusal is still safe, as is the destructor that
    // follows it -- this is where the broken version aborted.
    REQUIRE_NOTHROW(proxy.stop());
  }

  SECTION("any number of stops before a start spend nothing") {
    Proxy proxy{ProxyConfig{}, upstream.port(), {}, observer};
    REQUIRE_NOTHROW(proxy.stop());
    REQUIRE_NOTHROW(proxy.stop());
    REQUIRE(proxy.start() != 0);
    proxy.stop();
  }

  upstream.close();
}

// A close keeps the reason it was given first.
//
// close_after_flush decides why a pair is ending -- EOF, a decode error, an
// injected fault -- and then leaves it flushing for up to flush_timeout.
// Anything arriving in that window used to rewrite the reason: a stop(), or a
// read error on the still-open read. The journal would then record a pair that
// ended because a fault was injected as having ended in `shutdown`, which is
// the relay misreporting its own experiment. The flush-timeout handler already
// kept the original reason and said so; this pins the same rule on the other
// ways into a connection that is already closing.
TEST_CASE("a close already under way keeps the reason it was given first",
          "[proxy][integration][evidence]") {
  ProxyConfig config;
  config.pause_read_above_bytes = 8 * 1024 * 1024;
  config.max_pending_bytes = 16 * 1024 * 1024;
  config.flush_timeout = 60s; // long, so the pair is still flushing at stop()
  asio::io_context io;
  UpstreamServer upstream{io};
  RecordingObserver observer;
  OneShotFault fault{trade_spec()};
  fault.arm();
  Proxy proxy{config, upstream.port(), fault.as_predicate(), observer};
  const std::uint16_t port = proxy.start();

  BlockingPeer client{io};
  client.connect(port);
  // A client that never reads, with a small window: the queue toward it grows
  // and a write stays in flight, which is what holds the flush window open.
  client.socket().set_option(asio::socket_base::receive_buffer_size(4096));
  auto broker = upstream.accept();

  // Heartbeats first, to build a queue toward the stalled client and keep a
  // write in flight; then the frame the fault is armed for. One thread, one
  // stream, so the order on the wire is the order written.
  std::string batch;
  for (std::uint64_t i = 1; i <= 4000; ++i) {
    batch += make_frame({"35=0", "34=" + std::to_string(i), "49=BROKER", "56=CLIENT",
                         "58=" + std::string(400, 'x')});
  }
  batch += trade_frame(4001);
  std::thread feeder([&] {
    std::error_code ignored;
    asio::write(broker->socket(), asio::buffer(batch), ignored);
  });

  // The fault is what ends this pair, and it is what the record has to say
  // ended it.
  REQUIRE(observer.wait_injected(1));
  REQUIRE(proxy.stats(Direction::BrokerToClient).pending_bytes > 0);

  // Now tear the proxy down while that flush is still in flight.
  proxy.stop();

  observer.with_lock([&] {
    REQUIRE(observer.closed.size() == 1);
    INFO("detail: " << observer.closed.back().detail);
    CHECK(observer.closed.back().reason == CloseReason::fault_injected);
    // The shutdown is recorded too -- as what finished the teardown, not as
    // what caused it.
    CHECK(observer.closed.back().detail.find("shutdown") != std::string::npos);
    return 0;
  });

  client.close();
  feeder.join();
  upstream.close();
}
