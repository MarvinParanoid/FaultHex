// M0.6 -- what the relay reports, as the artifact actually records it.
//
// The proxy-level evidence tests assert that the three endings of a frame are
// reported distinctly. These assert that they survive the trip to disk: a
// distinction that exists only in a callback signature is of no use to anyone
// reading a run afterwards.
//
// Everything here is read back out of events.jsonl, never from the observer.

#include "proxy_harness.hpp"

#include "faulthex/chaos/one_shot_fault.hpp"
#include "faulthex/trace/journal.hpp"
#include "faulthex/trace/journal_observer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace faulthex::test;
using faulthex::chaos::FaultSpec;
using faulthex::chaos::OneShotFault;
using faulthex::wire::Direction;
using faulthex::wire::Proxy;
using faulthex::wire::ProxyConfig;

namespace {

/// Counts journalled events so a test can wait on one instead of sleeping.
class Waiter final : public faulthex::trace::JournalListener {
public:
  void on_journal_event(std::uint64_t, std::string_view type, const nlohmann::json &) override {
    {
      const std::lock_guard lock(mutex_);
      types_.emplace_back(type);
    }
    condition_.notify_all();
  }

  [[nodiscard]] bool wait_for(std::string_view type, std::size_t count) const {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, kWait, [&] {
      return static_cast<std::size_t>(std::ranges::count(types_, type)) >= count;
    });
  }

private:
  mutable std::mutex mutex_;
  mutable std::condition_variable condition_;
  std::vector<std::string> types_;
};

class Scratch {
public:
  Scratch() {
    std::random_device device;
    std::ostringstream name;
    name << "faulthex-observer-" << std::hex << device() << device();
    path_ = std::filesystem::temp_directory_path() / name.str();
  }
  ~Scratch() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  Scratch(const Scratch &) = delete;
  Scratch &operator=(const Scratch &) = delete;

  [[nodiscard]] const std::filesystem::path &path() const noexcept { return path_; }

private:
  std::filesystem::path path_;
};

/// A relay whose only observer is the journal.
struct Journalled {
  explicit Journalled(ProxyConfig config = {}, faulthex::wire::FaultPredicate predicate = {})
      : upstream(io),
        journal(scratch.path()),
        observer(journal, &waiter),
        proxy(std::move(config), upstream.port(), std::move(predicate), observer) {
    REQUIRE_FALSE(journal.failed());
    port = proxy.start();
    REQUIRE(port != 0);
  }

  ~Journalled() {
    proxy.stop();
    upstream.close();
  }

  Journalled(const Journalled &) = delete;
  Journalled &operator=(const Journalled &) = delete;

  std::pair<std::unique_ptr<BlockingPeer>, std::unique_ptr<BlockingPeer>> link() {
    auto client = std::make_unique<BlockingPeer>(io);
    client->connect(port);
    auto broker = upstream.accept();
    return {std::move(client), std::move(broker)};
  }

  /// Stops the relay, closes the journal and reads back what was written.
  /// Nothing before this point is trusted; the file is the evidence.
  [[nodiscard]] std::vector<nlohmann::json> settle() {
    proxy.stop();
    REQUIRE(journal.finish().has_value());

    std::vector<nlohmann::json> events;
    std::ifstream file(scratch.path() / "events.jsonl");
    std::string line;
    while (std::getline(file, line)) {
      if (!line.empty()) {
        events.push_back(nlohmann::json::parse(line));
      }
    }
    return events;
  }

  [[nodiscard]] std::string wire_b2c() const {
    std::ifstream file(scratch.path() / "wire.b2c.fix", std::ios::binary);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
  }

  asio::io_context io;
  UpstreamServer upstream;
  Scratch scratch;
  Waiter waiter;
  faulthex::trace::Journal journal;
  faulthex::trace::JournalObserver observer;
  Proxy proxy;
  std::uint16_t port{};
};

/// Events of one type naming one sequence number in one direction.
std::vector<nlohmann::json> about(
    const std::vector<nlohmann::json> &events, std::string_view type, std::uint64_t seq) {
  std::vector<nlohmann::json> out;
  for (const auto &event : events) {
    if (event.at("type") != nlohmann::json(type)) {
      continue;
    }
    const auto &context = event.at("context");
    const auto frame = context.find("frame");
    if (frame != context.end() && frame->at("seq_num").get<std::uint64_t>() == seq) {
      out.push_back(event);
    }
  }
  return out;
}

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

TEST_CASE("the journal records a completed write as enqueued then forwarded",
          "[journal][integration][evidence]") {
  Journalled fx;
  auto [client, broker] = fx.link();
  const std::string frame = ack_frame(2);
  broker->write(frame);
  REQUIRE(client->read_exactly(frame.size()) == frame);
  REQUIRE(fx.waiter.wait_for("frame_forwarded", 1));

  const auto events = fx.settle();

  REQUIRE(about(events, "frame_observed", 2).size() == 1);
  REQUIRE(about(events, "frame_enqueued", 2).size() == 1);
  REQUIRE(about(events, "frame_forwarded", 2).size() == 1);
  CHECK(about(events, "fault_injected", 2).empty());
  CHECK(about(events, "frame_write_failed", 2).empty());
  CHECK(about(events, "frame_abandoned", 2).empty());

  const auto forwarded = about(events, "frame_forwarded", 2).front();
  CHECK(forwarded.at("context").at("written").get<std::size_t>() == frame.size());
  CHECK(forwarded.at("context").at("direction") == "b2c");
  CHECK(forwarded.at("context").at("frame").at("exec_id") == "ACK-001");

  // The stages are ordered, and the ids say so: observed before enqueued
  // before forwarded. An artifact that could not order them would not be able
  // to tell a delivery from a decision.
  const auto id_of = [&](std::string_view type) {
    return about(events, type, 2).front().at("event_id").get<std::uint64_t>();
  };
  CHECK(id_of("frame_observed") < id_of("frame_enqueued"));
  CHECK(id_of("frame_enqueued") < id_of("frame_forwarded"));

  // And the span points at the real bytes.
  const auto observed = about(events, "frame_observed", 2).front();
  const auto &wire = observed.at("context").at("wire");
  const auto raw = fx.wire_b2c();
  CHECK(raw.substr(wire.at("offset").get<std::size_t>(), wire.at("length").get<std::size_t>())
        == frame);
}

TEST_CASE("the journal records a suppressed frame with no write of any size",
          "[journal][integration][evidence]") {
  auto fault = std::make_unique<OneShotFault>(trade_spec());
  fault->arm();
  Journalled fx{ProxyConfig{}, fault->as_predicate()};
  auto [client, broker] = fx.link();

  const std::string ack = ack_frame(2);
  broker->write(ack);
  REQUIRE(client->read_exactly(ack.size()) == ack);
  REQUIRE(fx.waiter.wait_for("frame_forwarded", 1));

  const std::string trade = trade_frame(3, "TRADE-001");
  broker->write(trade);
  REQUIRE(fx.waiter.wait_for("fault_injected", 1));
  REQUIRE(fx.waiter.wait_for("connection_close", 1));

  const auto events = fx.settle();

  // Suppression is recorded positively, with how many bytes were withheld.
  const auto injected = about(events, "fault_injected", 3);
  REQUIRE(injected.size() == 1);
  CHECK(injected.front().at("context").at("suppressed_bytes").get<std::size_t>() == trade.size());
  CHECK(injected.front().at("context").at("frame").at("exec_id") == "TRADE-001");

  // And nothing claims any part of it went out. This is the distinction C21
  // exists for: no enqueue, no write, no partial write, no abandonment.
  CHECK(about(events, "frame_enqueued", 3).empty());
  CHECK(about(events, "frame_forwarded", 3).empty());
  CHECK(about(events, "frame_write_failed", 3).empty());
  CHECK(about(events, "frame_abandoned", 3).empty());

  // Positive control: the frame before it has the full set.
  CHECK(about(events, "frame_enqueued", 2).size() == 1);
  CHECK(about(events, "frame_forwarded", 2).size() == 1);
}

TEST_CASE("the journal records a partial write with the byte counts",
          "[journal][integration][evidence]") {
  // The client resets only once the relay has read the whole batch, and the
  // batch is larger than the send buffer a kernel keeps for the relay's
  // socket (Linux autotunes it up to a few MiB). The client never reads, so
  // the queue cannot drain and a write is blocked when the reset arrives.
  // Resetting earlier races the write in flight: its successful completion
  // can be handled after the read side has already closed the pair, and then
  // every frame ends as forwarded or abandoned with no write left to fail.
  // About 7 MiB, inside the journal's 10 MiB budget, which counts the wire
  // bytes too.
  constexpr std::size_t kFrames = 112;
  ProxyConfig config;
  config.pause_read_above_bytes = 64 * 1024 * 1024;
  config.max_pending_bytes = 128 * 1024 * 1024;
  config.framer_limits.max_body_length = 2 * 1024 * 1024;
  config.framer_limits.max_buffered_bytes = 4 * 1024 * 1024;
  Journalled fx{config};
  auto [client, broker] = fx.link();
  client->socket().set_option(asio::socket_base::receive_buffer_size(4096));

  std::string batch;
  for (std::uint64_t i = 1; i <= kFrames; ++i) {
    batch += make_frame({"35=0", "34=" + std::to_string(i), "49=BROKER", "56=CLIENT",
                         "58=" + std::string(64 * 1024, 'y')});
  }
  // A jthread, so that a failed REQUIRE below joins it instead of
  // terminating the process with the feeder still running.
  std::jthread feeder([&] {
    std::error_code ignored;
    asio::write(broker->socket(), asio::buffer(batch), ignored);
  });

  REQUIRE(fx.waiter.wait_for("frame_enqueued", kFrames));
  REQUIRE(fx.proxy.stats(Direction::BrokerToClient).pending_bytes > 0);
  client->socket().set_option(asio::socket_base::linger(true, 0));
  client->close();

  REQUIRE(fx.waiter.wait_for("frame_write_failed", 1));
  REQUIRE(fx.waiter.wait_for("connection_close", 1));
  feeder.join();

  const auto events = fx.settle();

  std::vector<nlohmann::json> failures;
  std::ranges::copy_if(events, std::back_inserter(failures), [](const nlohmann::json &event) {
    return event.at("type") == "frame_write_failed";
  });
  REQUIRE(failures.size() == 1); // exactly one frame was in flight
  const auto &context = failures.front().at("context");
  const auto written = context.at("written").get<std::size_t>();
  const auto expected = context.at("expected").get<std::size_t>();
  INFO("wrote " << written << " of " << expected << ": "
                << context.at("reason").get<std::string>());
  CHECK(expected > 0);
  CHECK(written <= expected);
  CHECK_FALSE(context.at("reason").get<std::string>().empty());
  // Recorded as its own ending, distinguishable from both a delivery and a
  // suppression, and flagged when bytes really did reach the peer.
  CHECK(context.at("partial").get<bool>() == (written > 0 && written < expected));

  const auto failed_seq = context.at("frame").at("seq_num").get<std::uint64_t>();
  CHECK(about(events, "frame_forwarded", failed_seq).empty());
  CHECK(about(events, "frame_abandoned", failed_seq).empty());
  CHECK(about(events, "fault_injected", failed_seq).empty());

  // Every frame the relay committed to the queue has exactly one ending.
  const auto count = [&](std::string_view type) {
    return std::ranges::count_if(
        events, [&](const nlohmann::json &e) { return e.at("type") == nlohmann::json(type); });
  };
  CHECK(count("frame_forwarded") + count("frame_abandoned") + count("frame_write_failed")
        == count("frame_enqueued"));
}

TEST_CASE("a rejection is recorded by MsgType so an experiment can notice it",
          "[journal][integration][evidence]") {
  // The anti-vacuity guard (deviation C12) refuses to call a run meaningful if
  // a Reject(35=3) or BusinessMessageReject(35=j) crossed the wire: a scenario
  // whose messages were all refused can still look tidy from the ledgers'
  // side, because nothing was applied twice when nothing arrived at all.
  //
  // No M0 scenario can produce a rejection, so this pins the input that guard
  // reads rather than the guard firing end to end.
  Journalled fx;
  auto [client, broker] = fx.link();

  std::vector<std::string> fields;
  for (const char *field : {"35=3", "34=5", "49=BROKER", "52=20260101-00:00:00", "56=CLIENT",
                            "45=4", "58=rejected"}) {
    fields.emplace_back(field);
  }
  const std::string reject = make_frame(fields);
  broker->write(reject);
  REQUIRE(client->read_exactly(reject.size()) == reject);
  REQUIRE(fx.waiter.wait_for("frame_forwarded", 1));

  const auto events = fx.settle();
  const auto observed = about(events, "frame_observed", 5);
  REQUIRE(observed.size() == 1);
  CHECK(observed.front().at("context").at("frame").at("msg_type") == "3");

  // Negative control: an ordinary ExecutionReport is not mistaken for one.
  CHECK(std::ranges::none_of(events, [](const nlohmann::json &event) {
    if (event.at("type") != "frame_observed") {
      return false;
    }
    const auto type = event.at("context").at("frame").at("msg_type").get<std::string>();
    return type != "3";
  }));
}
