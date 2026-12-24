// P1.1-C -- the serve run, end to end in-process: the lifecycle, the
// termination reasons, the verdicts and the artifacts.
//
// serve() runs on its own thread exactly as the CLI calls it; the other side
// is either the synthetic initiator (an independent QuickFIX initiator that
// shares no mapping code with the broker) or, where a test needs to break the
// connection without a Logout, a raw TCP client that writes FIX by hand.
// Each test asserts the outcome, the termination reason AND what the
// artifacts say, because the terminal and the artifacts disagreeing would be
// a defect of its own.

#include "independent_client.hpp"
#include "synthetic_initiator.hpp"

#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/serve/config.hpp"
#include "faulthex/serve/runner.hpp"

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/write.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <nlohmann/json.hpp>

#include <quickfix/fix44/OrderCancelRequest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using namespace faulthex;
using experiment::Status;
using nlohmann::json;
using serve::Termination;
using test::SyntheticInitiator;

namespace {

constexpr auto kTimeout = 20s;

struct Timeouts {
  int logon = 20;
  int order = 20;
  int logout = 20;
  /// Non-zero: a session-only run holding the session this long (seconds);
  /// `order` is then not part of the configuration.
  int hold = 0;
};

/// The example configuration's shape, on a given port, with given timeouts.
std::string config_text(std::uint16_t port, Timeouts t, bool allow_user_defined_fields = true) {
  json document{
      {"session",
       {{"begin_string", "FIX.4.4"},
        {"sender_comp_id", test::kSimBroker},
        {"target_comp_id", test::kSimInitiator},
        {"listen_port", port},
        {"allow_user_defined_fields", allow_user_defined_fields},
        {"check_latency", true}}},
      {"profile",
       {{"name", "new-then-fill"},
        {"accept", {{"sides", {"buy"}}, {"ord_types", {"market", "limit"}}, {"max_qty", "1000"}}},
        {"fill_price", "100.00"}}},
      {"timeouts_seconds", {{"logon", t.logon}, {"order", t.order}, {"logout", t.logout}}}};
  if (t.hold > 0) {
    document["profile"] = {{"name", "session-only"}, {"hold_seconds", t.hold}};
    document["timeouts_seconds"] = {{"logon", t.logon}, {"logout", t.logout}};
  }
  return document.dump(2);
}

json read_json(const std::filesystem::path &path) {
  std::ifstream in(path);
  REQUIRE(in.good());
  return json::parse(in);
}

std::vector<json> read_events(const std::filesystem::path &path) {
  std::ifstream in(path);
  REQUIRE(in.good());
  std::vector<json> out;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty()) {
      out.push_back(json::parse(line));
    }
  }
  return out;
}

const experiment::Check *find_check(const serve::ServeOutcome &outcome, std::string_view id) {
  for (const auto &check : outcome.checks) {
    if (check.id == id) {
      return &check;
    }
  }
  return nullptr;
}

/// One serve run on a background thread, listening on a fresh loopback port.
class ServeRun {
public:
  /// `hold_at`: a progress line at which the run's own thread stops until
  /// release() (or the test's timeout). The run prints "Waiting for ..."
  /// just before each wait, so holding there lets a test make things happen
  /// before the run looks, whatever the scheduler would have done.
  explicit ServeRun(Timeouts timeouts, std::optional<std::uint16_t> fixed_port = std::nullopt,
                    std::string hold_at = {})
      : dir_(std::filesystem::temp_directory_path(), "faulthex-serve-runner",
             fixtures::RunDirectory::OnDestroy::remove),
        hold_at_(std::move(hold_at)) {
    // A probed port can be taken again between the probe and the bind; that
    // shows up as a listen failure, and only then is another port tried.
    for (int attempt = 0; attempt < 8; ++attempt) {
      std::uint16_t port = 0;
      if (fixed_port) {
        port = *fixed_port;
      } else {
        const auto probed = fixtures::reserve_ephemeral_port();
        REQUIRE(probed.has_value());
        port = *probed;
      }
      auto parsed = serve::parse_config(config_text(port, timeouts));
      REQUIRE(parsed.has_value());
      config_ = *parsed;
      out_ = dir_.root() / std::format("run-{}", attempt);
      launch();
      if (fixed_port || wait_listening()) {
        return;
      }
      join();
    }
    FAIL("serve never listened on a probed port");
  }

  ~ServeRun() {
    stop_.store(true);
    release();
    join();
  }

  ServeRun(const ServeRun &) = delete;
  ServeRun &operator=(const ServeRun &) = delete;

  [[nodiscard]] std::uint16_t port() const { return config_.session.listen_port; }
  [[nodiscard]] const std::filesystem::path &out() const { return out_; }
  [[nodiscard]] const fixtures::RunDirectory &dir() const { return dir_; }
  void request_stop() { stop_.store(true); }

  /// Lets a run held at `hold_at` go on.
  void release() {
    const std::lock_guard lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }

  /// Waits for the run to end and returns its outcome.
  const serve::ServeOutcome &finish() {
    join();
    REQUIRE(outcome_.has_value());
    return *outcome_;
  }

  [[nodiscard]] bool printed(std::string_view text) const {
    const std::lock_guard lock(mutex_);
    for (const auto &line : lines_) {
      if (line.find(text) != std::string::npos) {
        return true;
      }
    }
    return false;
  }

  /// Waits until the run has printed a line containing `text`.
  [[nodiscard]] bool wait_printed(std::string_view text) const {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kTimeout, [&] {
      for (const auto &line : lines_) {
        if (line.find(text) != std::string::npos) {
          return true;
        }
      }
      return false;
    });
  }

  [[nodiscard]] std::unique_ptr<SyntheticInitiator> initiator(bool reset_on_logon = false) const {
    auto made = std::make_unique<SyntheticInitiator>(test::InitiatorOptions{
        .store = dir_.client_store(),
        .log = dir_.client_log(),
        .dictionary = FAULTHEX_FIX44_DICTIONARY,
        .port = port(),
        .reset_on_logon = reset_on_logon});
    made->start();
    REQUIRE(made->wait_logon(kTimeout));
    return made;
  }

private:
  void launch() {
    done_ = false;
    lines_.clear();
    outcome_.reset();
    thread_ = std::thread([this] {
      const serve::ServeOptions options{.config = config_,
                                        .config_file = "serve-test.json",
                                        .out = out_,
                                        .stop_requested = &stop_};
      auto result = serve::serve(options, [this](std::string_view line) {
        std::unique_lock lock(mutex_);
        lines_.emplace_back(line);
        changed_.notify_all();
        if (!hold_at_.empty() && line == hold_at_) {
          (void)changed_.wait_for(lock, kTimeout, [&] { return released_; });
        }
      });
      const std::lock_guard lock(mutex_);
      outcome_ = std::move(result);
      done_ = true;
      changed_.notify_all();
    });
  }

  /// True once "Listening" was printed; false if the run ended first.
  bool wait_listening() {
    std::unique_lock lock(mutex_);
    const auto listening = [&] {
      for (const auto &line : lines_) {
        if (line.starts_with("Listening:")) {
          return true;
        }
      }
      return false;
    };
    REQUIRE(changed_.wait_for(lock, kTimeout, [&] { return done_ || listening(); }));
    return listening();
  }

  void join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  fixtures::RunDirectory dir_;
  std::string hold_at_;
  serve::ServeConfig config_;
  std::filesystem::path out_;
  std::atomic<bool> stop_{false};
  std::thread thread_;

  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  std::vector<std::string> lines_;
  bool released_{};
  bool done_{};
  std::optional<serve::ServeOutcome> outcome_;
};

/// A FIX peer with no session layer at all: it writes the messages it is
/// given and can drop the connection without a Logout, which a QuickFIX
/// initiator never does.
class RawInitiator {
public:
  explicit RawInitiator(std::uint16_t port)
      : socket_(io_) {
    socket_.connect(asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), port});
  }

  void send(FIX::Message message, std::string_view msg_type) {
    auto &header = message.getHeader();
    header.setField(FIX::FIELD::BeginString, "FIX.4.4");
    header.setField(FIX::FIELD::MsgType, std::string{msg_type});
    header.setField(FIX::FIELD::SenderCompID, test::kSimInitiator);
    header.setField(FIX::FIELD::TargetCompID, test::kSimBroker);
    header.setField(FIX::FIELD::MsgSeqNum, std::to_string(next_seq_++));
    header.setField(FIX::FIELD::SendingTime,
                    FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
    const auto bytes = message.toString();
    asio::write(socket_, asio::buffer(bytes.data(), bytes.size()));
  }

  void logon(bool reset_seq_num = false) {
    FIX::Message logon;
    logon.setField(FIX::FIELD::EncryptMethod, "0");
    logon.setField(FIX::FIELD::HeartBtInt, "7");
    if (reset_seq_num) {
      logon.setField(FIX::FIELD::ResetSeqNumFlag, "Y");
    }
    send(logon, "A");
  }

  /// Reads until `count` complete messages have arrived in total; returns
  /// everything read so far. Bounded by the test's own timeout.
  std::string read_messages(std::size_t count) {
    std::array<char, 4096> buf{};
    while (complete_messages() < count) {
      std::error_code ec;
      const auto n = socket_.read_some(asio::buffer(buf), ec);
      received_.append(buf.data(), n);
      if (ec) {
        break;
      }
    }
    return received_;
  }

  /// Closes the TCP connection: no Logout, no warning.
  void drop() {
    std::error_code ignored;
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    socket_.close(ignored);
  }

private:
  [[nodiscard]] std::size_t complete_messages() const {
    std::size_t n = 0;
    for (auto at = received_.find("\x01" "10="); at != std::string::npos;
         at = received_.find("\x01" "10=", at + 1)) {
      if (received_.find('\x01', at + 1) != std::string::npos) {
        n += 1;
      }
    }
    return n;
  }

  asio::io_context io_;
  asio::ip::tcp::socket socket_;
  int next_seq_ = 1;
  std::string received_;
};

/// A second connection whose Logon the session itself answered. The broker's
/// acceptor serves its sockets on one thread, and it finishes tearing down an
/// earlier connection of the session (onLogout included) before it lets
/// another one reach the session; until then it drops the newcomer unread.
/// So an answer here proves that the earlier connection's end has been
/// handled by the engine, without waiting on time. `reset_seq_num`: log on
/// with ResetSeqNumFlag=Y (accepted); without it the session refuses the
/// Logon's MsgSeqNum 1 as too low and answers with a Logout.
std::pair<std::unique_ptr<RawInitiator>, std::string> answered_reconnect(std::uint16_t port,
                                                                         bool reset_seq_num) {
  for (int attempt = 0; attempt < 500; ++attempt) {
    auto raw = std::make_unique<RawInitiator>(port);
    raw->logon(reset_seq_num);
    auto answer = raw->read_messages(1);
    if (answer.find("\x01" "10=") != std::string::npos) {
      return {std::move(raw), std::move(answer)};
    }
  }
  FAIL("the session never answered a second connection");
  return {};
}

/// Proves that the engine has finished handling the Logon `raw` was just
/// answered for: QuickFIX answers a Logon before it tells the application,
/// and it handles a connection's next message only after that.
void confirm_logon_handled(RawInitiator &raw) {
  FIX::Message test_request;
  test_request.setField(FIX::FIELD::TestReqID, "SYN-TEST-1");
  raw.send(test_request, "1");
  const auto answers = raw.read_messages(2);
  REQUIRE(answers.find("\x01" "35=0\x01") != std::string::npos);
  REQUIRE(answers.find("\x01" "112=SYN-TEST-1\x01") != std::string::npos);
}

/// The checks every finished run must have in its artifacts, whatever its
/// verdict: the verdict in summary.json is the one the caller was given.
void check_artifacts_agree(const serve::ServeOutcome &outcome, const std::filesystem::path &out) {
  for (const char *name : {"config.json", "manifest.json", "summary.json", "events.jsonl"}) {
    INFO(name);
    CHECK(std::filesystem::is_regular_file(out / name));
  }
  CHECK(std::filesystem::is_directory(out / "quickfix" / "store"));
  CHECK(std::filesystem::is_directory(out / "quickfix" / "log"));
  // No relay ran in serve; empty wire files would suggest a capture.
  CHECK_FALSE(std::filesystem::exists(out / "wire.c2b.fix"));
  CHECK_FALSE(std::filesystem::exists(out / "wire.b2c.fix"));

  const auto summary = read_json(out / "summary.json");
  CHECK(summary.at("mode") == "serve");
  CHECK(summary.at("status") == std::string{experiment::to_string(outcome.simulator)});
  CHECK(summary.at("simulator").at("status") == summary.at("status"));
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  CHECK(summary.at("termination").at("reason") == std::string{serve::to_string(outcome.termination)});
  CHECK(summary.at("summary") == outcome.summary);
  CHECK(summary.at("checks").size() == outcome.checks.size());

  const auto manifest = read_json(out / "manifest.json");
  CHECK(manifest.at("mode") == "serve");
  CHECK(manifest.at("config_file") == "serve-test.json");
  CHECK(manifest.at("pins").contains("quickfix_patch_stack"));

  const auto events = read_events(out / "events.jsonl");
  REQUIRE_FALSE(events.empty());
  CHECK(events.front().at("type") == "serve_initializing");
  CHECK(events.back().at("type") == "serve_complete");
}

std::vector<std::string> event_types(const std::filesystem::path &out) {
  std::vector<std::string> types;
  for (const auto &event : read_events(out / "events.jsonl")) {
    types.push_back(event.at("type").get<std::string>());
  }
  return types;
}

} // namespace

// ---------------------------------------------------------------------------
// The successful run
// ---------------------------------------------------------------------------

TEST_CASE("serve: New then Filled, and the initiator logs out -- PASS",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-RUN-1", "SYNX", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));

  // What arrived on the wire, read as raw tags by the independent initiator.
  const auto received = initiator->received();
  REQUIRE(received.size() == 2);
  const auto &ack = received[0];
  const auto &fill = received[1];
  CHECK(test::tag_text(ack, FIX::FIELD::MsgType) == "8");
  CHECK(test::tag_text(ack, FIX::FIELD::ExecType) == "0");
  CHECK(test::tag_text(ack, FIX::FIELD::OrdStatus) == "0");
  CHECK(test::tag_text(ack, FIX::FIELD::ClOrdID) == "SYN-ORD-RUN-1");
  CHECK(test::tag_text(ack, FIX::FIELD::CumQty) == "0");
  CHECK(test::tag_text(ack, FIX::FIELD::LeavesQty) == "100");
  CHECK(test::tag_text(fill, FIX::FIELD::ExecType) == "F");
  CHECK(test::tag_text(fill, FIX::FIELD::OrdStatus) == "2");
  CHECK(test::tag_text(fill, FIX::FIELD::LastQty) == "100");
  CHECK(test::tag_text(fill, FIX::FIELD::LastPx) == "100.00");
  CHECK(test::tag_text(fill, FIX::FIELD::AvgPx) == "100.00");
  CHECK(test::tag_text(fill, FIX::FIELD::CumQty) == "100");
  CHECK(test::tag_text(fill, FIX::FIELD::LeavesQty) == "0");
  CHECK(test::tag_text(ack, FIX::FIELD::OrderID) == test::tag_text(fill, FIX::FIELD::OrderID));
  CHECK(test::tag_text(ack, FIX::FIELD::ExecID) != test::tag_text(fill, FIX::FIELD::ExecID));

  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  CHECK_FALSE(outcome.refused_output);
  for (const auto &check : outcome.checks) {
    INFO(check.id << ": " << check.observed);
    CHECK(check.satisfied);
  }
  check_artifacts_agree(outcome, run.out());

  // The lifecycle, step by step, in the journal. P1.1.1 (C3) adds a
  // state_changed event at every transition; the step events and their order
  // are unchanged.
  const std::vector<std::string> expected{
      "serve_initializing", "listening",          "session_established", "order_received",
      "order_accepted",     "report_sent",        "execution_recorded",  "report_sent",
      "serve_complete"};
  auto steps = event_types(run.out());
  std::erase(steps, "state_changed");
  CHECK(steps == expected);
  // And the transitions themselves, in the journal and in summary.json (G2).
  const std::vector<std::string> states{"initializing", "listening", "waiting_logon",
                                        "session_established", "waiting_order", "order_accepted",
                                        "acknowledged", "filled", "waiting_logout", "done"};
  std::vector<std::string> journal_states{"initializing"};
  for (const auto &event : read_events(run.out() / "events.jsonl")) {
    if (event.at("type") == "state_changed") {
      CHECK(event.at("context").at("allowed") == true);
      journal_states.push_back(event.at("context").at("to").get<std::string>());
    }
  }
  CHECK(journal_states == states);
  std::vector<std::string> summary_states;
  // A named document: a range-for over a member of a temporary dangles
  // before C++23's lifetime extension (P2718), which GCC 14 lacks.
  const auto summary_doc = read_json(run.out() / "summary.json");
  for (const auto &entry : summary_doc.at("lifecycle")) {
    summary_states.push_back(entry.at("state").get<std::string>());
  }
  CHECK(summary_states == states);

  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("order").at("fields").at("cl_ord_id") == "SYN-ORD-RUN-1");
  CHECK(summary.at("order").at("fields").at("ord_type") == "Market");
  CHECK(summary.at("order").at("violation").is_null());
  CHECK(summary.at("reports").size() == 2);
  CHECK(summary.at("broker_ledger").at("order_status") == "Filled");
  CHECK(summary.at("broker_ledger").at("avg_px") == "100.00");
  CHECK(summary.at("session").at("logon").at("heartbeat_seconds") == 7);
  CHECK(summary.at("session").at("counters").at("logouts_received") == 1);
  CHECK(summary.at("session").at("counters").at("logouts_sent") == 1); // the reply
  CHECK(summary.at("termination").at("initiator_logout") == true);
  CHECK(summary.at("warnings").empty());
  // serve observes no client and no wire: it claims neither.
  CHECK_FALSE(summary.contains("client_ledger"));
  for (const auto &check : outcome.checks) {
    INFO(check.id);
    CHECK_FALSE(check.id.starts_with("wire."));
    CHECK_FALSE(check.id.starts_with("client."));
    CHECK_FALSE(check.id.starts_with("ledgers."));
  }

  // Everything needed to reconstruct the execution is in summary.json, and
  // agrees with what the initiator read off the wire.
  const auto &order = summary.at("order");
  CHECK(order.at("order_id") == test::tag_text(ack, FIX::FIELD::OrderID));
  CHECK(order.at("fields").at("symbol") == "SYNX");
  CHECK(order.at("fields").at("side") == "Buy");
  CHECK(order.at("fields").at("order_qty") == 100);
  CHECK(order.at("fields").at("time_in_force") == "4");
  CHECK(order.at("fields").at("exec_inst") == "G");
  const auto &mandatory = summary.at("mandatory_reports");
  REQUIRE(mandatory.size() == 2);
  CHECK(mandatory[0].at("report") == "New");
  CHECK(mandatory[0].at("exec_id") == test::tag_text(ack, FIX::FIELD::ExecID));
  CHECK(mandatory[0].at("hand_off") == "handed_to_session");
  CHECK(mandatory[1].at("report") == "Filled");
  CHECK(mandatory[1].at("exec_id") == test::tag_text(fill, FIX::FIELD::ExecID));
  CHECK(mandatory[1].at("hand_off") == "handed_to_session");
  const auto &filled = summary.at("reports").at(1);
  CHECK(filled.at("order_id") == test::tag_text(fill, FIX::FIELD::OrderID));
  CHECK(filled.at("cl_ord_id") == "SYN-ORD-RUN-1");
  CHECK(filled.at("exec_id") == test::tag_text(fill, FIX::FIELD::ExecID));
  CHECK(filled.at("ord_status") == "Filled");
  CHECK(filled.at("last_qty") == 100);
  CHECK(filled.at("last_px") == "100.00");
  CHECK(filled.at("cum_qty") == 100);
  CHECK(filled.at("leaves_qty") == 0);
  CHECK(filled.at("avg_px") == "100.00");

  // The configuration as understood is what was recorded.
  auto recorded = read_json(run.out() / "config.json");
  CHECK(recorded.at("session").at("listen_port") == run.port());
  CHECK(recorded.at("profile").at("fill_price") == "100.00");

  CHECK(run.printed("Session established"));
  CHECK(run.printed("Order accepted"));
  CHECK(run.printed("Acknowledgement issued"));
  CHECK(run.printed("Execution issued"));
  CHECK(run.printed("Waiting for Logout"));
}

TEST_CASE("serve E2E: an independent client applies both reports and agrees with the broker",
          "[serve][runner][e2e][p1.1]") {
  // P1.1 section 33. The client half reads the reports with its own parsing
  // (independent_client.hpp) -- never the broker's mapping -- and applies them
  // to a ClientLedger; the broker's saved ledger must then agree with it. The
  // second and third variants prove the broker takes the order's parameters
  // from the wire, not from the first fixture.
  struct Variant {
    const char *name;
    const char *cl_ord_id;
    const char *symbol;
    model::Quantity qty;
    const char *limit; ///< nullptr: Market
  };
  const auto v = GENERATE(Variant{"section 32 market", "SYN-ORD-0001", "SYNX", 100, nullptr},
                          Variant{"other identifiers", "SYN-ORD-0777", "SYNQ", 250, nullptr},
                          Variant{"limit at the fill price, max_qty", "SYN-ORD-0003", "SYNZ", 1000,
                                  "100.00"});
  INFO(v.name);

  ServeRun run({});
  auto initiator = run.initiator();
  auto order = test::synthetic_order(v.cl_ord_id, v.symbol, std::to_string(v.qty));
  if (v.limit != nullptr) {
    order.setField(FIX::FIELD::OrdType, "2");
    order.setField(FIX::FIELD::Price, v.limit);
  }
  test::add_parties(order);
  order.setField(test::kSyntheticUserTag, "SYN-USER-VALUE");
  REQUIRE(initiator->send(order));
  REQUIRE(initiator->wait_app(2, kTimeout));

  test::IndependentClient client(model::NewOrder{
      .cl_ord_id = v.cl_ord_id, .symbol = v.symbol, .side = model::Side::Buy, .order_qty = v.qty});
  const auto received = initiator->received();
  REQUIRE(received.size() == 2);
  for (const auto &message : received) {
    const auto applied = client.apply(message);
    INFO((applied ? std::string{"applied"} : applied.error()));
    CHECK(applied.has_value());
  }
  // Nothing of the order's own attributes is echoed back.
  for (const auto &report : received) {
    for (const int tag : {FIX::FIELD::Account, FIX::FIELD::NoPartyIDs, test::kSyntheticUserTag}) {
      CAPTURE(tag);
      CHECK(test::tag_text(report, tag) == "<absent>");
    }
  }
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  check_artifacts_agree(outcome, run.out());

  const auto mine = client.snapshot();
  CHECK(mine.order_status == model::OrdStatus::Filled);
  CHECK(mine.executed_qty == v.qty);
  CHECK(mine.leaves_qty == 0);
  CHECK(mine.applied_execution_count == 1);

  const auto broker = read_json(run.out() / "summary.json").at("broker_ledger");
  CHECK(broker.at("cl_ord_id") == mine.cl_ord_id);
  CHECK(broker.at("order_id") == mine.order_id);
  CHECK(broker.at("symbol") == v.symbol);
  CHECK(broker.at("order_status") == "Filled");
  CHECK(broker.at("executed_qty") == mine.executed_qty);
  CHECK(broker.at("leaves_qty") == mine.leaves_qty);
  CHECK(broker.at("executed_cost") == mine.executed_cost);
  CHECK(broker.at("applied_execution_count") == mine.applied_execution_count);
  CHECK(broker.at("unique_exec_ids") == json(mine.unique_exec_ids));
  CHECK(broker.at("unique_exec_ids") == json::array({test::tag_text(received[1], FIX::FIELD::ExecID)}));
  CHECK(broker.at("avg_px") == "100.00");
}

TEST_CASE("serve: consecutive runs on one port, also after a failed start",
          "[serve][runner][p1.1]") {
  // A run releases its listener whatever way it ended, and a failed start
  // leaves nothing behind that blocks the next run.
  asio::io_context io;
  std::uint16_t port = 0;
  {
    asio::ip::tcp::acceptor holder(io, asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0});
    port = holder.local_endpoint().port();
    ServeRun blocked({}, port);
    CHECK(blocked.finish().termination == Termination::internal_error);
  } // the other listener goes away

  for (int round = 0; round < 2; ++round) {
    CAPTURE(round);
    ServeRun run({}, port);
    REQUIRE(run.wait_printed("Waiting for FIX Logon"));
    auto initiator = run.initiator();
    REQUIRE(initiator->send(test::synthetic_order(std::format("SYN-ORD-R{}", round))));
    REQUIRE(initiator->wait_app(2, kTimeout));
    REQUIRE(initiator->logout(kTimeout));
    initiator->stop();
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
  }
}

TEST_CASE("serve: a repeated delivery of the accepted order is not a second order",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  const auto order = test::synthetic_order("SYN-ORD-REPEAT", "SYNX", "100");
  REQUIRE(initiator->send(order));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(order)); // same ClOrdID, same content
  // Nothing is answered to it; wait until the run has recorded it.
  REQUIRE(run.wait_printed("Repeated delivery"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::initiator_logout);
  CHECK(initiator->received().size() == 2);
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 1);
  CHECK(summary.at("later_orders")[0].at("classification") == "repeated_delivery");
  // One execution, CumQty not counted twice, and the reports already issued
  // keep their identities.
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("executed_qty") == 100);
  CHECK(summary.at("broker_ledger").at("leaves_qty") == 0);
  const auto received = initiator->received();
  REQUIRE(summary.at("reports").size() == 2);
  for (std::size_t i = 0; i < 2; ++i) {
    CHECK(summary.at("reports")[i].at("exec_id") == test::tag_text(received[i], FIX::FIELD::ExecID));
    CHECK(summary.at("reports")[i].at("order_id") == test::tag_text(received[i], FIX::FIELD::OrderID));
  }
  CHECK(summary.at("reports")[1].at("cum_qty") == 100);
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("delivered again 1 time") != std::string::npos);
}

TEST_CASE("serve: the same ClOrdID with a changed quantity is a second order, not a repeat",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-SAME", "SYNX", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-SAME", "SYNX", "200")));
  REQUIRE(run.wait_printed("Second order refused"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  CHECK(initiator->received().size() == 2);
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 1);
  CHECK(summary.at("later_orders")[0].at("classification") == "second_order");
  CHECK(summary.at("later_orders")[0].at("order").at("order_qty") == 200);
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("executed_qty") == 100);
}

TEST_CASE("serve: no Logout after Filled ends the observation window, the broker logs out",
          "[serve][runner][p1.1]") {
  ServeRun run({.logout = 1});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(test::synthetic_order()));
  REQUIRE(initiator->wait_app(2, kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  // The simulator did all it promised; the window elapsing is recorded as
  // what it is, and is not evidence that the initiator processed anything.
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::observation_window_elapsed);
  check_artifacts_agree(outcome, run.out());
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("session").at("counters").at("logouts_sent") == 1);
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  CHECK(summary.at("termination").at("initiator_logout") == false);
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("did not log out") != std::string::npos);
  CHECK(summary.at("warnings") == json(outcome.warnings));
  const auto types = event_types(run.out());
  CHECK(std::ranges::find(types, "observation_window_elapsed") != types.end());
  CHECK(std::ranges::find(types, "broker_logout_requested") != types.end());
}

// ---------------------------------------------------------------------------
// FAIL: the initiator violated the profile or the protocol
// ---------------------------------------------------------------------------

TEST_CASE("serve: an order the profile refuses is a FAIL and is never executed",
          "[serve][runner][p1.1]") {
  struct Variant {
    const char *name;
    const char *code;
    const char *side;
    int ord_rej_reason;
  };
  // A Sell is correct FIX the model does not represent: the profile's
  // unsupported_side, not an unreadable message.
  const auto variant = GENERATE(Variant{"sell", "unsupported_side", "2", 11},
                                Variant{"above max_qty", "quantity_above_max", "1", 3},
                                Variant{"limit below the fill price", "limit_not_marketable", "1", 99},
                                // OrderQty is optional in FIX 4.4, so the order
                                // reaches the broker and is unreadable to it.
                                Variant{"no OrderQty", "missing_required_field", "1", 99});
  INFO(variant.name);

  ServeRun run({});
  auto initiator = run.initiator();
  const auto sent_at = std::chrono::steady_clock::now();
  auto order = test::synthetic_order("SYN-ORD-BAD", "SYNX", "100");
  if (std::string_view{variant.code} == "unsupported_side") {
    order.setField(FIX::FIELD::Side, "2");
  } else if (std::string_view{variant.code} == "quantity_above_max") {
    order.setField(FIX::FIELD::OrderQty, "1001");
  } else if (std::string_view{variant.code} == "missing_required_field") {
    order.removeField(FIX::FIELD::OrderQty);
  } else {
    order.setField(FIX::FIELD::OrdType, "2");
    order.setField(FIX::FIELD::Price, "99.99");
  }
  REQUIRE(initiator->send(order));

  const auto &outcome = run.finish(); // the broker logs out on a violation
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  CHECK(outcome.termination == Termination::profile_violation);
  const auto *compatible = find_check(outcome, "profile.order_compatible");
  REQUIRE(compatible != nullptr);
  CHECK_FALSE(compatible->satisfied);
  CHECK(compatible->observed.starts_with(variant.code));
  // Steps that never applied are not claimed either way.
  CHECK(find_check(outcome, "serve.order_accepted") == nullptr);
  // Bounded: the refusal and the Logout take no longer than the broker's
  // logout grace (10 s), with room for a loaded machine.
  CHECK(std::chrono::steady_clock::now() - sent_at < 15s);

  // C2 (D-1 R1): the initiator's own reading confirms the terminal refusal,
  // correlated by its ClOrdID, with nothing executed. Before P1.1.1 the
  // broker sent nothing and only logged out.
  const auto received = initiator->received();
  REQUIRE(received.size() == 1);
  const auto reject = test::read_reject(received.front());
  INFO((reject ? std::string{"read"} : reject.error()));
  REQUIRE(reject.has_value());
  CHECK(reject->cl_ord_id == "SYN-ORD-BAD");
  CHECK(reject->symbol == "SYNX");
  CHECK(reject->side == variant.side);
  CHECK(reject->order_id == "NONE");
  CHECK(reject->cum_qty == 0);
  CHECK(reject->leaves_qty == 0);
  CHECK(reject->ord_rej_reason == variant.ord_rej_reason);
  CHECK(reject->text == variant.code);
  // Only what the message needs is echoed.
  for (const int tag : {FIX::FIELD::OrderQty, FIX::FIELD::Price, FIX::FIELD::OrdType, FIX::FIELD::Account}) {
    CAPTURE(tag);
    CHECK(test::tag_text(received.front(), tag) == "<absent>");
  }
  const auto *refusal_sent = find_check(outcome, "serve.refusal_sent");
  REQUIRE(refusal_sent != nullptr);
  CHECK(refusal_sent->satisfied);

  check_artifacts_agree(outcome, run.out());
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("refusal").at("form") == "execution_report_rejected");
  CHECK(summary.at("refusal").at("exec_id") == reject->exec_id);
  CHECK(summary.at("refusal").at("hand_off") == "handed_to_session");
  CHECK(summary.at("refusal").at("ord_rej_reason") == variant.ord_rej_reason);
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  // The refusal was recorded before the broker asked to log out.
  const auto events = read_events(run.out() / "events.jsonl");
  const auto at = [&](std::string_view type) {
    return std::ranges::find_if(events, [&](const json &e) { return e.at("type") == json(type); }) - events.begin();
  };
  CHECK(at("refusal_sent") < at("broker_logout_requested"));
  CHECK(summary.at("order").at("violation").at("code") == variant.code);
  CHECK(summary.at("order").at("order_id").is_null());
  for (const auto &report : summary.at("mandatory_reports")) {
    CHECK(report.at("hand_off") == "not_attempted");
  }
  CHECK(summary.at("reports").empty());
  CHECK(summary.at("broker_ledger").at("order_accepted") == false);
  CHECK(summary.at("session").at("counters").at("logouts_sent") == 1);
}

TEST_CASE("serve: a second, different order is refused and the run is a FAIL",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-FIRST", "SYNX", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-SECOND", "SYNX", "100")));
  REQUIRE(run.wait_printed("Second order refused"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  const auto *single = find_check(outcome, "profile.single_order");
  REQUIRE(single != nullptr);
  CHECK_FALSE(single->satisfied);
  CHECK(initiator->received().size() == 2); // the second was not executed
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 1);
  CHECK(summary.at("later_orders")[0].at("classification") == "second_order");
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: an unsupported message is rejected and the run is a FAIL",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(test::synthetic_order()));
  REQUIRE(initiator->wait_app(2, kTimeout));

  FIX44::OrderCancelRequest cancel;
  cancel.setField(FIX::FIELD::OrigClOrdID, "SYN-ORD-0001");
  cancel.setField(FIX::FIELD::ClOrdID, "SYN-ORD-0002");
  cancel.setField(FIX::FIELD::Side, "1");
  cancel.setField(FIX::FIELD::Symbol, "SYNX");
  cancel.setField(FIX::FIELD::OrderQty, "100");
  cancel.setField(FIX::FIELD::TransactTime,
                  FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  REQUIRE(initiator->send(cancel));
  REQUIRE(initiator->wait_app(3, kTimeout)); // the BusinessMessageReject
  CHECK(test::tag_text(initiator->received()[2], FIX::FIELD::MsgType) == "j");
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  const auto *rejected = find_check(outcome, "protocol.nothing_was_rejected");
  REQUIRE(rejected != nullptr);
  CHECK_FALSE(rejected->satisfied);
  check_artifacts_agree(outcome, run.out());
}

// ---------------------------------------------------------------------------
// ERROR: no verdict
// ---------------------------------------------------------------------------

TEST_CASE("serve: no Logon before the logon timeout is an ERROR", "[serve][runner][p1.1]") {
  ServeRun run({.logon = 1});
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::logon_timeout);
  const auto *logon = find_check(outcome, "serve.session_established");
  REQUIRE(logon != nullptr);
  CHECK_FALSE(logon->satisfied);
  check_artifacts_agree(outcome, run.out());
  CHECK(read_json(run.out() / "summary.json").at("order").is_null());
}

TEST_CASE("serve: no order before the order timeout is an ERROR, the broker logs out",
          "[serve][runner][p1.1]") {
  ServeRun run({.order = 1});
  auto initiator = run.initiator();
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::order_timeout);
  const auto *order = find_check(outcome, "serve.order_received");
  REQUIRE(order != nullptr);
  CHECK_FALSE(order->satisfied);
  check_artifacts_agree(outcome, run.out());
  CHECK(read_json(run.out() / "summary.json").at("session").at("counters").at("logouts_sent") == 1);
}

TEST_CASE("serve: a connection dropped before any order is an ERROR, not a logout",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  raw.logon();
  const auto answer = raw.read_messages(1);
  REQUIRE(answer.find("\x01" "35=A\x01") != std::string::npos);
  raw.drop();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("session").at("counters").at("logouts_received") == 0);
  for (const auto &report : summary.at("mandatory_reports")) {
    CHECK(report.at("hand_off") == "not_attempted");
  }
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("without a Logout") != std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a Logon followed at once by a disconnect is seen, however late the run looks",
          "[serve][runner][p1.1][w-2]") {
  // The run is held just before it starts waiting for the Logon. By the time
  // it looks, the initiator has logged on and gone, and a second connection
  // has been answered, so the engine has handled both the Logon and the
  // disconnect: "logged on now" is false again, but a Logon did happen.
  ServeRun run({.logon = 3}, std::nullopt, "Waiting for FIX Logon");
  REQUIRE(run.wait_printed("Waiting for FIX Logon"));
  {
    RawInitiator raw(run.port());
    raw.logon();
    REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
    raw.drop();
  }
  auto [second, answer] = answered_reconnect(run.port(), false);
  CHECK(answer.find("\x01" "35=5\x01") != std::string::npos); // refused: MsgSeqNum too low
  CHECK(answer.find("\x01" "35=A\x01") == std::string::npos);
  run.release();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  CHECK_FALSE(run.printed("No Logon before the logon timeout"));
  CHECK(run.printed("Session established"));
  const auto events = read_events(run.out() / "events.jsonl");
  const auto has = [&](std::string_view type) {
    return std::ranges::any_of(events, [&](const json &e) { return e.at("type") == json(type); });
  };
  CHECK(has("session_established"));
  CHECK(has("session_ended_before_order"));
  CHECK_FALSE(has("logon_timeout"));
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("session").at("counters").at("logons") == 1);
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("without a Logout") != std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a connection dropped after Filled is recorded as connection_lost",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  RawInitiator raw(run.port());
  raw.logon();
  REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
  raw.send(test::synthetic_order("SYN-ORD-DROP", "SYNX", "100"), "D");
  const auto all = raw.read_messages(3); // Logon, New, Filled
  REQUIRE(all.find("\x01" "39=2\x01") != std::string::npos);
  raw.drop();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  // Both reports were handed to the session, so the simulator's contract is
  // met; how the session ended is not hidden: it was not a Logout.
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::connection_lost);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("session").at("counters").at("logouts_received") == 0);
  CHECK(summary.at("termination").at("initiator_logout") == false);
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  for (const auto &report : summary.at("mandatory_reports")) {
    CHECK(report.at("hand_off") == "handed_to_session");
  }
  // The abnormal end is stated, and delivery is not claimed.
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("without a Logout") != std::string::npos);
  CHECK(outcome.warnings[0].find("not established") != std::string::npos);
  CHECK(summary.at("warnings") == json(outcome.warnings));
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a session that ended before the order stays ended when the initiator logs on again",
          "[serve][runner][p1.1][w-2]") {
  // Held before the order wait: the run's session ends, and a new Logon is
  // accepted, before the run looks. "Logged on now" is true again, but the
  // session the run established is over.
  ServeRun run({.order = 3}, std::nullopt, "Waiting for order");
  RawInitiator raw(run.port());
  raw.logon();
  REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
  REQUIRE(run.wait_printed("Waiting for order"));
  raw.drop();
  auto [second, answer] = answered_reconnect(run.port(), true);
  REQUIRE(answer.find("\x01" "35=A\x01") != std::string::npos);
  confirm_logon_handled(*second);
  run.release();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  CHECK_FALSE(run.printed("No order before the order timeout"));
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("session").at("counters").at("logons") == 2);
  for (const auto &report : summary.at("mandatory_reports")) {
    CHECK(report.at("hand_off") == "not_attempted");
  }
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("without a Logout") != std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a session that ended after Filled stays ended when the initiator logs on again",
          "[serve][runner][p1.1][w-2]") {
  // Held before the wait for the Logout, once both reports were handed to
  // the session: the connection drops and a new Logon is accepted before the
  // run looks. The run's session ended without a Logout; it must not wait
  // out the observation window on the new one.
  ServeRun run({.logout = 3}, std::nullopt, "Waiting for Logout");
  RawInitiator raw(run.port());
  raw.logon();
  REQUIRE(raw.read_messages(1).find("\x01" "35=A\x01") != std::string::npos);
  raw.send(test::synthetic_order("SYN-ORD-BACK", "SYNX", "100"), "D");
  REQUIRE(raw.read_messages(3).find("\x01" "39=2\x01") != std::string::npos);
  REQUIRE(run.wait_printed("Waiting for Logout"));
  raw.drop();
  auto [second, answer] = answered_reconnect(run.port(), true);
  REQUIRE(answer.find("\x01" "35=A\x01") != std::string::npos);
  confirm_logon_handled(*second);
  run.release();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::connection_lost);
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("termination").at("initiator_logout") == false);
  CHECK(summary.at("external_business").at("status") == "not_evaluated");
  for (const auto &report : summary.at("mandatory_reports")) {
    CHECK(report.at("hand_off") == "handed_to_session");
  }
  REQUIRE(outcome.warnings.size() == 1);
  CHECK(outcome.warnings[0].find("without a Logout") != std::string::npos);
  CHECK(outcome.warnings[0].find("not established") != std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a stop request ends the run as interrupted, an ERROR with artifacts",
          "[serve][runner][p1.1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  run.request_stop();
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::interrupted);
  const auto *completed = find_check(outcome, "serve.run_completed");
  REQUIRE(completed != nullptr);
  CHECK_FALSE(completed->satisfied);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: a port already in use is an ERROR before any session", "[serve][runner][p1.1]") {
  asio::io_context io;
  asio::ip::tcp::acceptor holder(io, asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0});
  const auto taken = holder.local_endpoint().port();

  ServeRun run({}, taken);
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::internal_error);
  const auto *listening = find_check(outcome, "serve.listening");
  REQUIRE(listening != nullptr);
  CHECK_FALSE(listening->satisfied);
  CHECK(find_check(outcome, "serve.session_established") == nullptr);
  check_artifacts_agree(outcome, run.out());
}

// ---------------------------------------------------------------------------
// The output directory
// ---------------------------------------------------------------------------

TEST_CASE("serve: an output directory that cannot be owned is refused before listening",
          "[serve][runner][p1.1]") {
  const fixtures::RunDirectory dir(std::filesystem::temp_directory_path(), "faulthex-serve-out",
                                   fixtures::RunDirectory::OnDestroy::remove);
  auto parsed = serve::parse_config(config_text(1, {}));
  REQUIRE(parsed.has_value());

  const auto refused = [&](const std::filesystem::path &out) {
    return serve::serve(serve::ServeOptions{.config = *parsed, .config_file = "c.json", .out = out},
                        {});
  };

  SECTION("not empty: a previous run is never overwritten") {
    const auto out = dir.root() / "previous";
    std::filesystem::create_directories(out);
    // Binary, so that the file holds exactly these three bytes on every
    // platform (a text stream on Windows would write "\r\n").
    std::ofstream(out / "summary.json", std::ios::binary) << "{}\n";
    const auto written = std::filesystem::last_write_time(out / "summary.json");
    const auto outcome = refused(out);
    CHECK(outcome.refused_output);
    CHECK(outcome.simulator == Status::error);
    CHECK(outcome.summary.find("not empty") != std::string::npos);
    CHECK(std::filesystem::file_size(out / "summary.json") == 3);
    std::ifstream kept(out / "summary.json", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == "{}\n");
    CHECK(std::filesystem::last_write_time(out / "summary.json") == written);
    CHECK(std::distance(std::filesystem::directory_iterator(out),
                        std::filesystem::directory_iterator{})
          == 1);
  }
  SECTION("a regular file") {
    const auto out = dir.root() / "a-file";
    std::ofstream(out) << "x";
    const auto outcome = refused(out);
    CHECK(outcome.refused_output);
    CHECK(outcome.summary.find("not a directory") != std::string::npos);
  }
  SECTION("below a regular file") {
    const auto blocker = dir.root() / "blocker";
    std::ofstream(blocker) << "x";
    const auto outcome = refused(blocker / "run");
    CHECK(outcome.refused_output);
  }
}

TEST_CASE("serve: two runs given the same output directory never share a session store",
          "[serve][runner][p1.1]") {
  ServeRun first({});
  // The first run owns its directory and is listening; a second run given
  // the same path is refused without touching it.
  auto parsed = serve::parse_config(config_text(first.port(), {}));
  REQUIRE(parsed.has_value());
  const auto second =
      serve::serve(serve::ServeOptions{.config = *parsed, .config_file = "c.json", .out = first.out()}, {});
  CHECK(second.refused_output);
  first.request_stop();
  const auto &outcome = first.finish();
  CHECK(outcome.termination == Termination::interrupted);
  check_artifacts_agree(outcome, first.out());
}

// ---------------------------------------------------------------------------
// P1.1.1: text from the wire in the structured artifacts (P111-F1)
// ---------------------------------------------------------------------------

TEST_CASE("serve: a ClOrdID that is not valid UTF-8 keeps the run's evidence and its identity",
          "[serve][runner][p1.1.1][p111-f1]") {
  // FIX carries these values as bytes; JSON needs UTF-8. A byte such as 0xE9
  // must neither cost the run its summary nor be confused with another value.
  ServeRun run({});
  auto initiator = run.initiator();
  const std::string cl_ord_id = "SYN-\xE9-1";
  REQUIRE(initiator->send(test::synthetic_order(cl_ord_id, "SYNX", "100")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  // The broker echoes the identifier exactly as it was received.
  CHECK(test::tag_text(initiator->received()[0], FIX::FIELD::ClOrdID) == cl_ord_id);
  CHECK(test::tag_text(initiator->received()[1], FIX::FIELD::ClOrdID) == cl_ord_id);
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  REQUIRE(std::filesystem::is_regular_file(run.out() / "summary.json"));
  check_artifacts_agree(outcome, run.out());
  const auto *journal = find_check(outcome, "journal.complete");
  REQUIRE(journal != nullptr);
  CHECK(journal->satisfied);

  // Shown escaped, and said so: the artifact names the field whose text was
  // transformed, and the transformation cannot merge two different values.
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("order").at("fields").at("cl_ord_id") == "SYN-\\xE9-1");
  CHECK(summary.at("broker_ledger").at("cl_ord_id") == "SYN-\\xE9-1");
  const auto &text = summary.at("text_encoding");
  CHECK(std::ranges::find(text.at("escaped_fields"), json("order.cl_ord_id")) != text.at("escaped_fields").end());
  bool warned = false;
  for (const auto &warning : outcome.warnings) {
    warned = warned || warning.find("escaped") != std::string::npos;
  }
  CHECK(warned);
}

// ---------------------------------------------------------------------------
// P1.1.1: later orders are compared on their content, not their identifier (G1)
// ---------------------------------------------------------------------------

namespace {

/// Every structured artifact of a run, as text, for checks that a value
/// never reached any of them.
std::string structured_artifacts(const std::filesystem::path &out) {
  std::string all;
  for (const char *name : {"config.json", "manifest.json", "summary.json", "events.jsonl"}) {
    std::ifstream in(out / name, std::ios::binary);
    all.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  return all;
}

} // namespace

TEST_CASE("serve: the same ClOrdID with a different Account is a second order (C1)",
          "[serve][runner][p1.1.1][g1]") {
  // Intentional change C1: P1.1 compared the modelled fields only and called
  // this a repeated delivery. The same identifier is not the same content.
  ServeRun run({});
  auto initiator = run.initiator();
  auto first = test::synthetic_order("SYN-ORD-ACCT", "SYNX", "100");
  first.setField(FIX::FIELD::Account, "SYN-ACCT-1");
  REQUIRE(initiator->send(first));
  REQUIRE(initiator->wait_app(2, kTimeout));
  auto other = test::synthetic_order("SYN-ORD-ACCT", "SYNX", "100");
  other.setField(FIX::FIELD::Account, "SYN-ACCT-2");
  REQUIRE(initiator->send(other));
  REQUIRE(run.wait_printed("Second order refused"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  const auto *single = find_check(outcome, "profile.single_order");
  REQUIRE(single != nullptr);
  CHECK_FALSE(single->satisfied);
  CHECK(initiator->received().size() == 2);
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 1);
  const auto &later = summary.at("later_orders")[0];
  CHECK(later.at("classification") == "second_order");
  CHECK(later.at("correspondence") == "content_differs");
  CHECK(std::ranges::find(later.at("differing_fields"), json("1")) != later.at("differing_fields").end());
  // The accepted execution is untouched.
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("executed_qty") == 100);
  // Which field differed is evidence; what it said is not.
  const auto artifacts = structured_artifacts(run.out());
  CHECK(artifacts.find("SYN-ACCT-1") == std::string::npos);
  CHECK(artifacts.find("SYN-ACCT-2") == std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: an application resend with a new TransactTime is the same order (D-3)",
          "[serve][runner][p1.1.1][g1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  auto first = test::synthetic_order("SYN-ORD-RESEND", "SYNX", "100");
  first.setField(FIX::FIELD::TransactTime, "20261223-10:00:00.000");
  REQUIRE(initiator->send(first));
  REQUIRE(initiator->wait_app(2, kTimeout));
  auto resent = test::synthetic_order("SYN-ORD-RESEND", "SYNX", "100");
  resent.setField(FIX::FIELD::TransactTime, "20261223-10:00:07.000");
  resent.getHeader().setField(FIX::FIELD::PossResend, "Y");
  REQUIRE(initiator->send(resent));
  REQUIRE(run.wait_printed("Repeated delivery"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(initiator->received().size() == 2); // nothing new was sent for it
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 1);
  const auto &later = summary.at("later_orders")[0];
  CHECK(later.at("classification") == "repeated_delivery");
  CHECK(later.at("correspondence") == "same_intent");
  CHECK(later.at("transact_time_differs") == true);
  CHECK(later.at("differing_fields") == json::array({"60"}));
  CHECK(later.at("poss_resend") == true);
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("executed_qty") == 100);
  check_artifacts_agree(outcome, run.out());
}

TEST_CASE("serve: an identical repeat is classified identical and executes nothing",
          "[serve][runner][p1.1.1][g1]") {
  ServeRun run({});
  auto initiator = run.initiator();
  const auto order = test::synthetic_order("SYN-ORD-SAME-2", "SYNX", "100");
  REQUIRE(initiator->send(order));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->send(order));
  REQUIRE(initiator->send(order));
  REQUIRE(run.wait_printed("Repeated delivery"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  const auto summary = read_json(run.out() / "summary.json");
  REQUIRE(summary.at("later_orders").size() == 2);
  for (const auto &later : summary.at("later_orders")) {
    CHECK(later.at("classification") == "repeated_delivery");
    CHECK(later.at("correspondence") == "identical");
    CHECK(later.at("differing_fields").empty());
  }
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("unique_exec_ids").size() == 1);
  CHECK(initiator->received().size() == 2);
}

TEST_CASE("serve: the order's structure is recorded without the values of unmodelled fields (G10)",
          "[serve][runner][p1.1.1][g10][privacy]") {
  ServeRun run({});
  auto initiator = run.initiator();
  auto order = test::synthetic_order("SYN-ORD-STRUCT", "SYNX", "100");
  order.setField(FIX::FIELD::Account, "SYN-ACCT-PRIVATE");
  test::add_parties(order);
  order.setField(test::kSyntheticUserTag, "SYN-USER-PRIVATE");
  REQUIRE(initiator->send(order));
  REQUIRE(initiator->wait_app(2, kTimeout));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  const auto structure = read_json(run.out() / "summary.json").at("order").at("structure");
  CHECK(structure.at("captured") == true);
  const auto has = [](const json &list, int tag) { return std::ranges::find(list, json(tag)) != list.end(); };
  CHECK(has(structure.at("tags"), 1));
  CHECK(has(structure.at("tags"), 453));
  CHECK(has(structure.at("tags"), test::kSyntheticUserTag));
  CHECK(has(structure.at("unmodelled_tags"), 1));
  CHECK_FALSE(has(structure.at("unmodelled_tags"), 11));
  CHECK(structure.at("group_entries").at("453") == 1);
  CHECK(std::ranges::find(structure.at("group_fields"), json("453.448")) != structure.at("group_fields").end());
  const auto artifacts = structured_artifacts(run.out());
  for (const char *value : {"SYN-ACCT-PRIVATE", "SYN-USER-PRIVATE", "SYN-TRADER-1"}) {
    CAPTURE(value);
    CHECK(artifacts.find(value) == std::string::npos);
  }
}

// ---------------------------------------------------------------------------
// P1.1.1: the lifecycle and the evidence of every run (G2, G6)
// ---------------------------------------------------------------------------

namespace {

std::vector<std::string> lifecycle_of(const std::filesystem::path &out) {
  std::vector<std::string> states;
  const auto summary = read_json(out / "summary.json"); // named: see the PASS test
  for (const auto &entry : summary.at("lifecycle")) {
    states.push_back(entry.at("state").get<std::string>());
  }
  return states;
}

/// The journal and the summary tell one story: every lifecycle entry names
/// the state_changed event that recorded it, ids rise, and the event count
/// matches the file.
void check_journal_agrees(const std::filesystem::path &out) {
  const auto events = read_events(out / "events.jsonl");
  const auto summary = read_json(out / "summary.json");
  CHECK(summary.at("events_recorded") == events.size());
  CHECK(summary.at("evidence").at("completeness") == "complete");
  std::uint64_t previous = 0;
  for (const auto &event : events) {
    const auto id = event.at("event_id").get<std::uint64_t>();
    CHECK(id == previous + 1);
    previous = id;
    CHECK(event.at("utc").get<std::string>().size() == 21); // YYYYMMDD-HH:MM:SS.sss
  }
  const auto &lifecycle = summary.at("lifecycle");
  REQUIRE_FALSE(lifecycle.empty());
  CHECK(lifecycle.front().at("state") == "initializing");
  CHECK(lifecycle.back().at("state") == "done");
  for (std::size_t i = 1; i < lifecycle.size(); ++i) {
    const auto id = lifecycle[i].at("event_id").get<std::uint64_t>();
    REQUIRE(id >= 1);
    REQUIRE(id <= events.size());
    const auto &event = events[id - 1];
    CHECK(event.at("type") == "state_changed");
    CHECK(event.at("context").at("to") == lifecycle[i].at("state"));
    CHECK(event.at("context").at("from") == lifecycle[i - 1].at("state"));
  }
  // Both ways (C3): every recorded state_changed event is a lifecycle step,
  // each referenced once, so no transition is lost and none is unexplained.
  std::set<std::uint64_t> referenced;
  for (std::size_t i = 1; i < lifecycle.size(); ++i) {
    CHECK(referenced.insert(lifecycle[i].at("event_id").get<std::uint64_t>()).second);
  }
  std::size_t state_events = 0;
  for (const auto &event : events) {
    if (event.at("type") == "state_changed") {
      state_events += 1;
      CHECK(referenced.contains(event.at("event_id").get<std::uint64_t>()));
      CHECK(event.at("context").at("allowed") == true);
    }
  }
  CHECK(state_events == lifecycle.size() - 1);
  const auto *check = static_cast<const json *>(nullptr);
  for (const auto &c : summary.at("checks")) {
    if (c.at("id") == "serve.lifecycle_consistent") {
      check = &c;
    }
  }
  REQUIRE(check != nullptr);
  CHECK(check->at("satisfied") == true);
}

} // namespace

TEST_CASE("serve: every termination has its lifecycle and says who ended the session",
          "[serve][runner][p1.1.1][g2][g6]") {
  using States = std::vector<std::string>;
  const States head{"initializing", "listening", "waiting_logon"};
  const auto with = [&](States tail) {
    States out = head;
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
  };

  SECTION("logon timeout") {
    ServeRun run({.logon = 1});
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::logon_timeout);
    CHECK(lifecycle_of(run.out()) == with({"done"}));
    CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "never_established");
    check_journal_agrees(run.out());
  }
  SECTION("order timeout: the broker ends the session and the initiator answers") {
    ServeRun run({.order = 1});
    auto initiator = run.initiator();
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::order_timeout);
    CHECK(lifecycle_of(run.out()) == with({"session_established", "waiting_order", "closing", "done"}));
    CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "broker_logout_answered");
    check_journal_agrees(run.out());
  }
  SECTION("refused order") {
    ServeRun run({});
    auto initiator = run.initiator();
    auto order = test::synthetic_order("SYN-ORD-LC-REF", "SYNX", "1001");
    REQUIRE(initiator->send(order));
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::profile_violation);
    CHECK(lifecycle_of(run.out()) == with({"session_established", "waiting_order", "refused", "closing", "done"}));
    check_journal_agrees(run.out());
  }
  SECTION("observation window elapsed after Filled") {
    ServeRun run({.logout = 1});
    auto initiator = run.initiator();
    REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-LC-WIN")));
    REQUIRE(initiator->wait_app(2, kTimeout));
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::observation_window_elapsed);
    CHECK(lifecycle_of(run.out()) == with({"session_established", "waiting_order", "order_accepted", "acknowledged",
                                           "filled", "waiting_logout", "closing", "done"}));
    CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "broker_logout_answered");
    check_journal_agrees(run.out());
  }
  SECTION("initiator logout after Filled") {
    ServeRun run({});
    auto initiator = run.initiator();
    REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-LC-OUT")));
    REQUIRE(initiator->wait_app(2, kTimeout));
    REQUIRE(initiator->logout(kTimeout));
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::initiator_logout);
    CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "initiator_logout");
    check_journal_agrees(run.out());
  }
  SECTION("connection dropped before any order") {
    ServeRun run({}, std::nullopt, "Waiting for order");
    RawInitiator raw(run.port());
    raw.logon();
    (void)raw.read_messages(1);
    REQUIRE(run.wait_printed("Waiting for order"));
    raw.drop();
    run.release();
    const auto &outcome = run.finish();
    CHECK(outcome.termination == Termination::connection_lost);
    CHECK(lifecycle_of(run.out()) == with({"session_established", "waiting_order", "done"}));
    CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "connection_lost");
    check_journal_agrees(run.out());
  }
}

TEST_CASE("serve: session-level traffic is counted by type and direction",
          "[serve][runner][p1.1.1][g6]") {
  ServeRun run({.order = 2});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  confirm_logon_handled(raw); // a TestRequest in, a Heartbeat out
  const auto &outcome = run.finish();
  CHECK(outcome.termination == Termination::order_timeout);
  const auto counters = read_json(run.out() / "summary.json").at("session").at("counters");
  CHECK(counters.at("test_requests_in") == 1);
  CHECK(counters.at("heartbeats_out").get<int>() >= 1);
  CHECK(counters.at("admin_messages_in").get<int>() >= 2); // the Logon and the TestRequest
  for (const char *key : {"heartbeats_in", "test_requests_out", "resend_requests_in", "resend_requests_out",
                          "sequence_resets_in", "sequence_resets_out"}) {
    CAPTURE(key);
    CHECK(counters.contains(key));
  }
}

// ---------------------------------------------------------------------------
// P1.1.1 G4: a standard FIX 4.4 order with more than the profile models
// ---------------------------------------------------------------------------

namespace {

/// The tags G4 adds to the synthetic order, besides its two repeating groups.
constexpr std::array kExtendedTags{FIX::FIELD::Account,        FIX::FIELD::Currency,      FIX::FIELD::SecurityID,
                                   FIX::FIELD::SecurityIDSource, FIX::FIELD::ExDestination, FIX::FIELD::OrderCapacity,
                                   FIX::FIELD::Text,           FIX::FIELD::HandlInst,     FIX::FIELD::SettlType};

/// The synthetic order with standard fields the model does not represent,
/// two Parties entries -- the first with a nested PartySubIDs group -- and a
/// TradingSessions group. `sub_id` is the nested value a test may vary.
FIX44::NewOrderSingle extended_order(const std::string &cl_ord_id, const std::string &sub_id = "SYN-SUB-VALUE-1") {
  auto order = test::synthetic_order(cl_ord_id, "SYNX", "100");
  order.setField(FIX::FIELD::Currency, "USD");
  order.setField(FIX::FIELD::SecurityID, "SYN-SECID-0001");
  order.setField(FIX::FIELD::SecurityIDSource, "8"); // exchange symbol
  order.setField(FIX::FIELD::ExDestination, "SYNV");
  order.setField(FIX::FIELD::OrderCapacity, "A");
  order.setField(FIX::FIELD::Text, "SYN-FREE-TEXT");
  order.setField(FIX::FIELD::HandlInst, "1");
  order.setField(FIX::FIELD::SettlType, "0");

  FIX44::NewOrderSingle::NoPartyIDs trader;
  trader.setField(FIX::FIELD::PartyID, "SYN-TRADER-1");
  trader.setField(FIX::FIELD::PartyIDSource, "D");
  trader.setField(FIX::FIELD::PartyRole, "11");
  FIX44::NewOrderSingle::NoPartyIDs::NoPartySubIDs sub;
  sub.setField(FIX::FIELD::PartySubID, sub_id);
  sub.setField(FIX::FIELD::PartySubIDType, "4000"); // user-defined range
  trader.addGroup(sub);
  order.addGroup(trader);
  FIX44::NewOrderSingle::NoPartyIDs firm;
  firm.setField(FIX::FIELD::PartyID, "SYN-FIRM-1");
  firm.setField(FIX::FIELD::PartyIDSource, "D");
  firm.setField(FIX::FIELD::PartyRole, "1");
  order.addGroup(firm);

  FIX44::NewOrderSingle::NoTradingSessions session;
  session.setField(FIX::FIELD::TradingSessionID, "SYN-SESSION-1");
  order.addGroup(session);
  return order;
}

} // namespace

TEST_CASE("serve: a FIX 4.4 order with standard extra fields and nested groups is executed as modelled (G4)",
          "[serve][runner][p1.1.1][g4][privacy]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(extended_order("SYN-ORD-G4")));
  REQUIRE(initiator->wait_app(2, kTimeout));

  // The initiator's own reading: one acknowledgement, one fill, of exactly
  // the modelled order; the extra fields changed nothing about it.
  test::IndependentClient client(model::NewOrder{
      .cl_ord_id = "SYN-ORD-G4", .symbol = "SYNX", .side = model::Side::Buy, .order_qty = 100});
  const auto received = initiator->received();
  REQUIRE(received.size() == 2);
  for (const auto &message : received) {
    const auto applied = client.apply(message);
    INFO((applied ? std::string{"applied"} : applied.error()));
    CHECK(applied.has_value());
    // No echo of anything the order carried beyond the modelled fields.
    for (const int tag : kExtendedTags) {
      CAPTURE(tag);
      CHECK(test::tag_text(message, tag) == "<absent>");
    }
    for (const int tag : {FIX::FIELD::NoPartyIDs, FIX::FIELD::NoTradingSessions, FIX::FIELD::NoPartySubIDs}) {
      CAPTURE(tag);
      CHECK(test::tag_text(message, tag) == "<absent>");
    }
  }
  const auto mine = client.snapshot();
  CHECK(mine.order_status == model::OrdStatus::Filled);
  CHECK(mine.executed_qty == 100);
  CHECK(mine.applied_execution_count == 1);
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  check_artifacts_agree(outcome, run.out());

  // Business identifiers kept; the structure recorded; no unmodelled value.
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("broker_ledger").at("cl_ord_id") == "SYN-ORD-G4");
  CHECK(summary.at("broker_ledger").at("order_id") == mine.order_id);
  const auto &structure = summary.at("order").at("structure");
  CHECK(structure.at("captured") == true);
  for (const int tag : kExtendedTags) {
    CAPTURE(tag);
    CHECK(std::ranges::find(structure.at("unmodelled_tags"), json(tag)) != structure.at("unmodelled_tags").end());
  }
  CHECK(structure.at("group_entries").at("453") == 2);
  CHECK(structure.at("group_entries").at("453.802") == 1);
  CHECK(structure.at("group_entries").at("386") == 1);
  const auto &group_fields = structure.at("group_fields");
  for (const char *path : {"453.448", "453.447", "453.452", "453.802.523", "453.802.803", "386.336"}) {
    CAPTURE(path);
    CHECK(std::ranges::find(group_fields, json(path)) != group_fields.end());
  }
  const auto artifacts = structured_artifacts(run.out());
  for (const char *value : {"SYN-SECID-0001", "SYNV", "SYN-FREE-TEXT", "SYN-TRADER-1", "SYN-FIRM-1",
                            "SYN-SUB-VALUE-1", "SYN-SESSION-1", "SYN-ACC-1"}) {
    CAPTURE(value);
    CHECK(artifacts.find(value) == std::string::npos);
  }
}

TEST_CASE("serve: a later order differing only inside a nested group is a second order (C1)",
          "[serve][runner][p1.1.1][g1][g4]") {
  ServeRun run({});
  auto initiator = run.initiator();
  REQUIRE(initiator->send(extended_order("SYN-ORD-NEST", "SYN-SUB-A")));
  REQUIRE(initiator->wait_app(2, kTimeout));
  // The same order again, and then one whose only difference is the
  // PartySubID inside the first Parties entry.
  REQUIRE(initiator->send(extended_order("SYN-ORD-NEST", "SYN-SUB-A")));
  REQUIRE(run.wait_printed("Repeated delivery of the order already received ignored"));
  REQUIRE(initiator->send(extended_order("SYN-ORD-NEST", "SYN-SUB-B")));
  REQUIRE(run.wait_printed("Second order refused"));
  REQUIRE(initiator->logout(kTimeout));

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  CHECK(initiator->received().size() == 2); // neither later order was executed
  const auto summary = read_json(run.out() / "summary.json");
  const auto &later = summary.at("later_orders");
  REQUIRE(later.size() == 2);
  // TransactTime is stamped anew by each send; only that differs, so the
  // first is the same intent (D-3), and it is ignored.
  CHECK(later[0].at("classification") == "repeated_delivery");
  CHECK(later[0].at("differing_fields") == json::array({"60"}));
  CHECK(later[1].at("classification") == "second_order");
  CHECK(later[1].at("correspondence") == "content_differs");
  CHECK(std::ranges::find(later[1].at("differing_fields"), json("453[0].802[0].523"))
        != later[1].at("differing_fields").end());
  // Filled stays terminal: one execution, unchanged by either later order.
  CHECK(summary.at("broker_ledger").at("order_status") == "Filled");
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 1);
  CHECK(summary.at("broker_ledger").at("executed_qty") == 100);
  const auto artifacts = structured_artifacts(run.out());
  CHECK(artifacts.find("SYN-SUB-A") == std::string::npos);
  CHECK(artifacts.find("SYN-SUB-B") == std::string::npos);
  check_artifacts_agree(outcome, run.out());
}

// ---------------------------------------------------------------------------
// P1.1.1 G7: the session-only profile
// ---------------------------------------------------------------------------

namespace {

const experiment::Check &required_check(const serve::ServeOutcome &outcome, std::string_view id) {
  const auto *check = find_check(outcome, id);
  INFO(id);
  REQUIRE(check != nullptr);
  return *check;
}

std::vector<std::string> session_only_head(std::vector<std::string> tail) {
  std::vector<std::string> out{"initializing", "listening", "waiting_logon", "session_established", "holding"};
  out.insert(out.end(), tail.begin(), tail.end());
  return out;
}

} // namespace

TEST_CASE("serve session-only: held for the planned period, then closed by the broker -- PASS",
          "[serve][runner][p1.1.1][g7]") {
  ServeRun run({.hold = 2});
  const auto started = std::chrono::steady_clock::now();
  auto initiator = run.initiator();
  const auto &outcome = run.finish(); // the broker logs out once the hold is over
  const auto took = std::chrono::steady_clock::now() - started;
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::pass);
  CHECK(outcome.termination == Termination::hold_completed);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  CHECK(took >= 2s);
  CHECK(took < 15s); // bounded: the hold, then at most the logout grace
  for (const char *id : {"serve.session_established", "session.hold_completed", "session.closed_orderly",
                         "session.no_application_messages", "protocol.nothing_was_rejected", "serve.run_completed",
                         "serve.lifecycle_consistent", "journal.complete"}) {
    CAPTURE(id);
    CHECK(required_check(outcome, id).satisfied);
  }
  // Nothing of new-then-fill is claimed either way.
  for (const char *id : {"serve.order_received", "profile.order_compatible", "serve.order_accepted",
                         "broker.execution_consistent", "profile.single_order"}) {
    CAPTURE(id);
    CHECK(find_check(outcome, id) == nullptr);
  }
  CHECK(initiator->received().empty());
  CHECK(std::ranges::any_of(outcome.warnings, [](const std::string &w) { return w.starts_with("session-only"); }));

  check_artifacts_agree(outcome, run.out());
  check_journal_agrees(run.out());
  CHECK(lifecycle_of(run.out()) == session_only_head({"hold_completed", "closing", "done"}));
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("profile") == "session-only");
  CHECK(summary.at("hold").at("planned_seconds") == 2);
  CHECK(summary.at("hold").at("completed") == true);
  CHECK(summary.at("hold").at("held_ms").get<std::int64_t>() >= 2000);
  CHECK(summary.at("termination").at("session_ended_by") == "broker_logout_answered");
  CHECK(summary.at("order").is_null());
  CHECK(summary.at("mandatory_reports").empty());
  CHECK(summary.at("reports").empty());
  CHECK(summary.at("broker_ledger").at("order_accepted") == false);
  CHECK(summary.at("session").at("counters").at("app_messages_in") == 0);
  CHECK(summary.at("session").at("counters").at("app_messages_out") == 0);
  // Hold start and end are both in the journal, in that order.
  const auto events = read_events(run.out() / "events.jsonl");
  const auto at = [&](std::string_view type) {
    return std::ranges::find_if(events, [&](const json &e) { return e.at("type") == json(type); }) - events.begin();
  };
  CHECK(at("hold_started") < at("hold_completed"));
  CHECK(at("hold_completed") < at("broker_logout_requested"));
  CHECK(at("broker_logout_requested") < at("session_closed"));
}

TEST_CASE("serve session-only: an orderly Logout before the hold is over is ERROR (D-4)",
          "[serve][runner][p1.1.1][g7]") {
  ServeRun run({.hold = 30});
  auto initiator = run.initiator();
  REQUIRE(run.wait_printed("Holding the session"));
  REQUIRE(initiator->logout(kTimeout));
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::initiator_logout);
  // Three separate results: established, not held, ended in order.
  CHECK(required_check(outcome, "serve.session_established").satisfied);
  CHECK_FALSE(required_check(outcome, "session.hold_completed").satisfied);
  CHECK(required_check(outcome, "session.closed_orderly").satisfied);
  check_artifacts_agree(outcome, run.out());
  check_journal_agrees(run.out());
  CHECK(lifecycle_of(run.out()) == session_only_head({"done"}));
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("hold").at("completed") == false);
  CHECK(summary.at("hold").at("held_ms").get<std::int64_t>() < 30000);
  CHECK(summary.at("termination").at("session_ended_by") == "initiator_logout");
}

TEST_CASE("serve session-only: a connection lost during the hold is ERROR",
          "[serve][runner][p1.1.1][g7]") {
  ServeRun run({.hold = 30});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  REQUIRE(run.wait_printed("Holding the session"));
  raw.drop();
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  CHECK_FALSE(required_check(outcome, "session.hold_completed").satisfied);
  CHECK_FALSE(required_check(outcome, "session.closed_orderly").satisfied);
  check_journal_agrees(run.out());
  CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "connection_lost");
}

TEST_CASE("serve session-only: a Logout left unanswered after the hold keeps the hold in the evidence (D-5)",
          "[serve][runner][p1.1.1][g7]") {
  // The raw peer logs on and then says nothing: it does not answer the
  // broker's Logout, so QuickFIX ends the connection on its own.
  ServeRun run({.logout = 20, .hold = 1});
  RawInitiator raw(run.port());
  raw.logon();
  (void)raw.read_messages(1);
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::broker_initiated_logout);
  CHECK(required_check(outcome, "session.hold_completed").satisfied);
  CHECK_FALSE(required_check(outcome, "session.closed_orderly").satisfied);
  check_journal_agrees(run.out());
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("hold").at("completed") == true);
  CHECK(summary.at("termination").at("session_ended_by") == "broker_logout_unanswered");
  CHECK(lifecycle_of(run.out()) == session_only_head({"hold_completed", "closing", "done"}));
}

TEST_CASE("serve session-only: no Logon before the timeout is ERROR", "[serve][runner][p1.1.1][g7]") {
  ServeRun run({.logon = 1, .hold = 5});
  const auto &outcome = run.finish();
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::logon_timeout);
  CHECK(find_check(outcome, "session.hold_completed") == nullptr);
  check_journal_agrees(run.out());
  CHECK(lifecycle_of(run.out()) == std::vector<std::string>{"initializing", "listening", "waiting_logon", "done"});
  CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "never_established");
}

TEST_CASE("serve session-only: an order is turned away and executes nothing -- FAIL",
          "[serve][runner][p1.1.1][g7]") {
  ServeRun run({.hold = 2});
  auto initiator = run.initiator();
  REQUIRE(run.wait_printed("Holding the session"));
  REQUIRE(initiator->send(test::synthetic_order("SYN-ORD-SO")));
  REQUIRE(initiator->wait_app(1, kTimeout));
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::fail);
  CHECK(outcome.termination == Termination::hold_completed);
  CHECK_FALSE(required_check(outcome, "session.no_application_messages").satisfied);
  CHECK_FALSE(required_check(outcome, "protocol.nothing_was_rejected").satisfied);
  CHECK(required_check(outcome, "session.hold_completed").satisfied);
  // The answer is QuickFIX's standard one for an unsupported message type,
  // never an ExecutionReport.
  const auto received = initiator->received();
  REQUIRE(received.size() == 1);
  CHECK(test::tag_text(received[0], FIX::FIELD::MsgType) == "j");
  CHECK(test::tag_text(received[0], FIX::FIELD::BusinessRejectReason) == "3");
  check_artifacts_agree(outcome, run.out());
  const auto summary = read_json(run.out() / "summary.json");
  CHECK(summary.at("broker_ledger").at("order_accepted") == false);
  CHECK(summary.at("broker_ledger").at("applied_execution_count") == 0);
  CHECK(summary.at("order").is_null());
}

TEST_CASE("serve session-only: a stop request during the hold ends it in order as interrupted",
          "[serve][runner][p1.1.1][g7][g13]") {
  ServeRun run({.hold = 60});
  auto initiator = run.initiator();
  REQUIRE(run.wait_printed("Holding the session"));
  run.request_stop();
  const auto &outcome = run.finish();
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::interrupted);
  CHECK_FALSE(required_check(outcome, "session.hold_completed").satisfied);
  check_journal_agrees(run.out());
  CHECK(lifecycle_of(run.out()) == session_only_head({"closing", "done"}));
  CHECK(read_json(run.out() / "summary.json").at("termination").at("session_ended_by") == "broker_logout_answered");
}

// ---------------------------------------------------------------------------
// P11-B02: submission_unconfirmed end to end
// ---------------------------------------------------------------------------

TEST_CASE("serve: a Filled handed to a session that has ended is submission_unconfirmed -- ERROR",
          "[serve][runner][p1.1.1][b02]") {
  // The run is held right after the acknowledgement; the connection is
  // dropped; only once the broker has certainly processed that is the run
  // let go to issue the Filled.
  ServeRun run({}, std::nullopt, "Acknowledgement issued");
  {
    RawInitiator raw(run.port());
    raw.logon();
    (void)raw.read_messages(1);
    raw.send(test::synthetic_order("SYN-ORD-B02"), "D");
    const auto seen = raw.read_messages(2); // the Logon answer and the ExecutionReport New
    REQUIRE(seen.find("\x01" "150=0\x01") != std::string::npos);
    REQUIRE(run.wait_printed("Acknowledgement issued"));
    raw.drop();
  }
  // Barrier, on what the broker answers rather than on time: a new
  // connection's Logon with a MsgSeqNum it has already used is refused with
  // a Logout, without a second logon -- and the acceptor answers it only once
  // the dropped session is over. Until then the new connection is closed
  // unanswered, and the attempt is made again.
  bool refused_stale_logon = false;
  const auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (!refused_stale_logon && std::chrono::steady_clock::now() < deadline) {
    RawInitiator again(run.port());
    again.logon();
    refused_stale_logon = again.read_messages(1).find("\x01" "35=5\x01") != std::string::npos;
  }
  REQUIRE(refused_stale_logon);
  run.release();

  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::connection_lost);
  CHECK(required_check(outcome, "serve.acknowledgement_sent").satisfied);
  const auto &sent = required_check(outcome, "serve.execution_sent");
  CHECK_FALSE(sent.satisfied);
  CHECK(sent.observed.find("submission_unconfirmed") != std::string::npos);
  CHECK(outcome.external_business == serve::ExternalBusiness::not_evaluated);
  check_artifacts_agree(outcome, run.out());

  const auto summary = read_json(run.out() / "summary.json");
  const auto &reports = summary.at("mandatory_reports");
  REQUIRE(reports.size() == 2);
  CHECK(reports[0].at("hand_off") == "handed_to_session");
  CHECK(reports[1].at("hand_off") == "submission_unconfirmed");
  // The ledger recorded the execution; whether it reached anyone is not
  // claimed. Nothing says the Filled was delivered.
  CHECK(summary.at("broker_ledger").at("order_status") == "Filled");
  CHECK(summary.at("session").at("counters").at("logons") == 1);
  const auto events = read_events(run.out() / "events.jsonl");
  CHECK(std::ranges::any_of(events, [](const json &e) { return e.at("type") == "report_not_sent"; }));
  CHECK(std::ranges::count_if(events, [](const json &e) { return e.at("type") == "report_sent"; }) == 1);
}
