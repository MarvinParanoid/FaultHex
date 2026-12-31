#pragma once

// The harness shared by the serve integration tests: one serve run on its own
// thread, as the CLI calls it, and a raw FIX peer with no session layer.
// Test-only; `faulthex serve` never uses it.

#include "synthetic_initiator.hpp"

#include "faulthex/experiment/scenario.hpp"
#include "faulthex/fixtures/engine.hpp"
#include "faulthex/fixtures/run_directory.hpp"
#include "faulthex/serve/config.hpp"
#include "faulthex/serve/runner.hpp"
#include "faulthex/serve/scenario.hpp"
#include "faulthex/trace/journal.hpp"

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/write.hpp>

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace faulthex::test {

using namespace std::chrono_literals;
using experiment::Status;
using nlohmann::json;
using serve::Termination;


inline constexpr auto kTimeout = 20s;

struct Timeouts {
  int logon = 20;
  int order = 20;
  int logout = 20;
  /// Non-zero: a session-only run holding the session this long (seconds);
  /// `order` is then not part of the configuration.
  int hold = 0;
  /// The scenario profile (M1.1): timeouts_seconds.scenario. Used only when
  /// the run is given a scenario.
  int scenario = 20;
};

/// The example configuration's shape, on a given port, with given timeouts.
inline std::string config_text(std::uint16_t port, Timeouts t, bool allow_user_defined_fields = true,
                               bool scenario_profile = false) {
  json document{
      {"session",
       {{"begin_string", "FIX.4.4"},
        {"sender_comp_id", kSimBroker},
        {"target_comp_id", kSimInitiator},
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
  if (scenario_profile) {
    document["profile"] = {{"name", "scenario"}};
    document["timeouts_seconds"] = {{"logon", t.logon}, {"scenario", t.scenario}, {"logout", t.logout}};
  }
  return document.dump(2);
}

inline json read_json(const std::filesystem::path &path) {
  std::ifstream in(path);
  REQUIRE(in.good());
  return json::parse(in);
}

inline std::vector<json> read_events(const std::filesystem::path &path) {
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

inline const experiment::Check *find_check(const serve::ServeOutcome &outcome, std::string_view id) {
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
  /// `journal_limits`: the run's journal bounds (ServeOptions), for tests
  /// that make the journal fail.
  /// `scenario_text`: a faulthex.scenario/1 document; the run then uses the
  /// scenario profile. It must be valid against the timeouts given.
  explicit ServeRun(Timeouts timeouts, std::optional<std::uint16_t> fixed_port = std::nullopt,
                    std::string hold_at = {}, trace::JournalLimits journal_limits = {},
                    std::optional<std::string> scenario_text = std::nullopt)
      : dir_(std::filesystem::temp_directory_path(), "faulthex-serve-runner",
             fixtures::RunDirectory::OnDestroy::remove),
        hold_at_(std::move(hold_at)), journal_limits_(journal_limits) {
    if (scenario_text) {
      auto loaded = serve::parse_scenario(*scenario_text, serve::ScenarioLimits{.scenario_timeout_seconds = timeouts.scenario});
      std::string diagnostics;
      for (const auto &d : loaded.diagnostics) {
        diagnostics += serve::format_diagnostic("scenario", d) + "\n";
      }
      INFO(diagnostics);
      REQUIRE(loaded.ok());
      scenario_ = std::move(loaded.scenario);
      scenario_->sha256 = serve::sha256_hex(*scenario_text); // as load_scenario records it for a file
    }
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
      auto parsed = serve::parse_config(config_text(port, timeouts, true, scenario_.has_value()));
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

  /// The port the run listens on; for a run given port 0, once it says so.
  [[nodiscard]] std::uint16_t port() const {
    if (config_.session.listen_port != 0) {
      return config_.session.listen_port;
    }
    REQUIRE(wait_printed("Listening:"));
    return read_json(out_ / "ready.json").at("port").get<std::uint16_t>();
  }
  /// Every line printed so far that contains `text`.
  [[nodiscard]] std::vector<std::string> printed_lines(std::string_view text) const {
    const std::lock_guard lock(mutex_);
    std::vector<std::string> found;
    std::ranges::copy_if(lines_, std::back_inserter(found),
                         [&](const std::string &line) { return line.find(text) != std::string::npos; });
    return found;
  }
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

  /// Waits until the run has printed `count` lines containing `text`.
  [[nodiscard]] bool wait_printed(std::string_view text, std::ptrdiff_t count = 1) const {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kTimeout, [&] {
      return std::ranges::count_if(lines_, [&](const std::string &line) { return line.find(text) != std::string::npos; })
             >= count;
    });
  }

  [[nodiscard]] std::unique_ptr<SyntheticInitiator> initiator(bool reset_on_logon = false) const {
    auto made = std::make_unique<SyntheticInitiator>(InitiatorOptions{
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
                                        .stop_requested = &stop_,
                                        .journal_limits = journal_limits_,
                                        .scenario = scenario_,
                                        .scenario_file = scenario_ ? "scenario-test.json" : ""};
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
  trace::JournalLimits journal_limits_;
  std::optional<serve::Scenario> scenario_;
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

/// A header field a test sets on one message, beyond the standard ones:
/// PossDupFlag (43), PossResend (97), OrigSendingTime (122).
using HeaderField = std::pair<int, std::string>;

/// A FIX peer with no session layer at all: it writes the messages it is
/// given, with whatever MsgSeqNum and header flags the test chooses, and can
/// drop the connection without a Logout, which a QuickFIX initiator never
/// does. That makes it the one peer that can log on with a sequence number,
/// or a ResetSeqNumFlag, that no session layer of its own would produce.
class RawInitiator {
public:
  /// `first_seq`: the MsgSeqNum of the first message, the Logon as a rule.
  explicit RawInitiator(std::uint16_t port, int first_seq = 1)
      : socket_(io_),
        next_seq_(first_seq) {
    socket_.connect(asio::ip::tcp::endpoint{asio::ip::make_address("127.0.0.1"), port});
  }

  /// Sends `message` with the next MsgSeqNum, or with `seq` if given (which
  /// then does not advance the next one).
  void send(FIX::Message message, std::string_view msg_type, const std::vector<HeaderField> &extra = {},
            std::optional<int> seq = std::nullopt) {
    auto &header = message.getHeader();
    header.setField(FIX::FIELD::BeginString, "FIX.4.4");
    header.setField(FIX::FIELD::MsgType, std::string{msg_type});
    header.setField(FIX::FIELD::SenderCompID, kSimInitiator);
    header.setField(FIX::FIELD::TargetCompID, kSimBroker);
    header.setField(FIX::FIELD::MsgSeqNum, std::to_string(seq ? *seq : next_seq_++));
    header.setField(FIX::FIELD::SendingTime,
                    FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
    for (const auto &[tag, value] : extra) {
      header.setField(tag, value);
    }
    const auto bytes = message.toString();
    std::error_code ec;
    asio::write(socket_, asio::buffer(bytes.data(), bytes.size()), ec);
  }

  /// `next_expected`: NextExpectedMsgSeqNum (789), if the Logon is to carry it.
  void logon(bool reset_seq_num = false, std::optional<int> next_expected = std::nullopt) {
    FIX::Message logon;
    logon.setField(FIX::FIELD::EncryptMethod, "0");
    logon.setField(FIX::FIELD::HeartBtInt, "7");
    if (reset_seq_num) {
      logon.setField(FIX::FIELD::ResetSeqNumFlag, "Y");
    }
    if (next_expected) {
      logon.setField(FIX::FIELD::NextExpectedMsgSeqNum, std::to_string(*next_expected));
    }
    send(logon, "A");
  }

  void logout() {
    FIX::Message logout;
    send(logout, "5");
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
        closed_ = true;
        break;
      }
    }
    return received_;
  }

  /// Reads until the broker closes the connection or `period` passes, and
  /// answers as a minimal session layer would: a Heartbeat to each
  /// TestRequest and, if `answer_logout`, one Logout to the broker's.
  /// Returns everything read so far.
  std::string read_for(std::chrono::milliseconds period, bool answer_logout = true) {
    const auto deadline = std::chrono::steady_clock::now() + period;
    socket_.non_blocking(true);
    std::array<char, 4096> buf{};
    while (!closed_ && std::chrono::steady_clock::now() < deadline) {
      std::error_code ec;
      const auto n = socket_.read_some(asio::buffer(buf), ec);
      if (ec == asio::error::would_block || ec == asio::error::try_again) {
        std::this_thread::sleep_for(10ms);
        continue;
      }
      if (ec) {
        closed_ = true;
        break;
      }
      received_.append(buf.data(), n);
      const auto all = messages();
      for (; answered_ < all.size(); ++answered_) {
        const auto type = field(all[answered_], 35);
        if (type == "1") {
          FIX::Message heartbeat;
          heartbeat.setField(FIX::FIELD::TestReqID, field(all[answered_], 112));
          send(heartbeat, "0");
        } else if (type == "5" && answer_logout && !logout_answered_) {
          logout_answered_ = true;
          logout();
        }
      }
    }
    socket_.non_blocking(false);
    return received_;
  }

  /// Every complete message received so far, each with its SOH separators.
  [[nodiscard]] std::vector<std::string> messages() const {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (auto at = received_.find("\x01" "10="); at != std::string::npos;
         at = received_.find("\x01" "10=", at + 1)) {
      const auto end = received_.find('\x01', at + 1);
      if (end == std::string::npos) {
        break;
      }
      out.push_back(received_.substr(start, end + 1 - start));
      start = end + 1;
    }
    return out;
  }

  /// The MsgType (35) of every complete message received so far, in order.
  [[nodiscard]] std::vector<std::string> types() const {
    std::vector<std::string> out;
    for (const auto &message : messages()) {
      out.push_back(field(message, 35));
    }
    return out;
  }

  /// The value of `tag` in one raw message, or empty if it is absent.
  [[nodiscard]] static std::string field(const std::string &message, int tag) {
    const auto key = std::format("\x01{}=", tag);
    auto at = message.find(key);
    if (at == std::string::npos) {
      return {};
    }
    at += key.size();
    return message.substr(at, message.find('\x01', at) - at);
  }

  /// True once the broker closed the connection.
  [[nodiscard]] bool closed() const { return closed_; }
  [[nodiscard]] int next_seq() const { return next_seq_; }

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
  std::size_t answered_{};
  bool closed_{};
  bool logout_answered_{};
};

/// A second connection whose Logon the session itself answered. The broker's
/// acceptor serves its sockets on one thread, and it finishes tearing down an
/// earlier connection of the session (onLogout included) before it lets
/// another one reach the session; until then it drops the newcomer unread.
/// So an answer here proves that the earlier connection's end has been
/// handled by the engine, without waiting on time. `reset_seq_num`: log on
/// with ResetSeqNumFlag=Y (accepted); without it the session refuses the
/// Logon's MsgSeqNum 1 as too low and answers with a Logout.
inline std::pair<std::unique_ptr<RawInitiator>, std::string> answered_reconnect(std::uint16_t port,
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
inline void confirm_logon_handled(RawInitiator &raw) {
  FIX::Message test_request;
  test_request.setField(FIX::FIELD::TestReqID, "SYN-TEST-1");
  raw.send(test_request, "1");
  const auto answers = raw.read_messages(2);
  REQUIRE(answers.find("\x01" "35=0\x01") != std::string::npos);
  REQUIRE(answers.find("\x01" "112=SYN-TEST-1\x01") != std::string::npos);
}

/// The checks every finished run must have in its artifacts, whatever its
/// verdict: the verdict in summary.json is the one the caller was given.
inline void check_artifacts_agree(const serve::ServeOutcome &outcome, const std::filesystem::path &out) {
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

inline std::vector<std::string> event_types(const std::filesystem::path &out) {
  std::vector<std::string> types;
  for (const auto &event : read_events(out / "events.jsonl")) {
    types.push_back(event.at("type").get<std::string>());
  }
  return types;
}


} // namespace faulthex::test
