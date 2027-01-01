// How a serve run gets its port and says that it is ready, and what a run
// that did not pass says about why (docs/serve.md, "Readiness"; M1.2).
// Loopback and synthetic identifiers only.

#include "serve_harness.hpp"

#include "faulthex/fixtures/listen.hpp"
#include "faulthex/fixtures/session_config.hpp"
#include "serve/endpoint.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace faulthex::test {
namespace {

using asio::ip::tcp;

constexpr const char *kAckFill = R"({
  "schema": "faulthex.scenario/1", "name": "ack-fill", "unmatched_orders": "end_run",
  "orders": [ { "id": "o1", "match": { "qty": "100" },
                "steps": [ { "ack": {} }, { "trade": { "qty": "rest", "px": "100.00" } } ] } ]
})";

constexpr const char *kExpectCancel = R"({
  "schema": "faulthex.scenario/1", "name": "expect-cancel",
  "orders": [ { "id": "o1", "match": { "qty": "100" },
                "steps": [ { "ack": {} }, { "expect": { "request": "cancel", "within_ms": 400 } },
                           { "accept_cancel": {} } ] } ]
})";

/// A loopback port held by "another process" for as long as this lives.
struct Holder {
  asio::io_context io;
  tcp::acceptor acceptor{io, tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0}, false};
  [[nodiscard]] std::uint16_t port() const { return acceptor.local_endpoint().port(); }
};

bool can_connect(std::uint16_t port) {
  asio::io_context io;
  tcp::socket socket{io};
  asio::error_code ec;
  socket.connect(tcp::endpoint{asio::ip::make_address("127.0.0.1"), port}, ec);
  return !ec;
}

std::size_t count_events(const std::filesystem::path &out, std::string_view type) {
  const auto events = read_events(out / "events.jsonl");
  return static_cast<std::size_t>(
      std::ranges::count_if(events, [&](const json &e) { return e.at("type").get<std::string>() == type; }));
}

/// The diagnosis as one text; the summary's and the outcome's are the same.
std::string diagnosis_of(const serve::ServeOutcome &outcome, const std::filesystem::path &out) {
  const auto summary = read_json(out / "summary.json");
  std::vector<std::string> written;
  if (summary.contains("diagnosis")) {
    written = summary.at("diagnosis").get<std::vector<std::string>>();
  }
  CHECK(written == outcome.diagnosis);
  std::string all;
  for (const auto &line : outcome.diagnosis) {
    all += line + "\n";
  }
  return all;
}

bool has(const std::string &text, std::string_view part) { return text.find(part) != std::string::npos; }

/// Every artifact FaultHex itself writes, as text: not the FIX engine's logs,
/// which hold the raw messages by design.
std::string own_artifacts(const std::filesystem::path &out) {
  std::string all;
  for (const auto *name : {"summary.json", "events.jsonl", "manifest.json", "broker_state.json", "ready.json"}) {
    std::ifstream in(out / name);
    all.append(std::istreambuf_iterator<char>(in), {});
  }
  return all;
}

std::unique_ptr<fixtures::BrokerEngine> broker(const fixtures::RunDirectory &dir, std::uint16_t port) {
  return std::make_unique<fixtures::BrokerEngine>(
      fixtures::serve_acceptor_settings(dir.root() / "store", dir.root() / "log", FAULTHEX_FIX44_DICTIONARY,
                                        fixtures::AcceptorSession{.sender_comp_id = kSimBroker,
                                                                  .target_comp_id = kSimInitiator,
                                                                  .listen_port = port,
                                                                  .allow_user_defined_fields = true,
                                                                  .check_latency = true}),
      model::OrderIdentity{.order_id = "UNUSED", .ack_exec_id = "UNUSED"},
      [](const model::NewOrder &) -> std::expected<void, model::LedgerError> {
        return std::unexpected(model::LedgerError{.kind = model::LedgerErrorKind::unsupported_order, .detail = ""});
      });
}

struct Scratch {
  fixtures::RunDirectory dir{std::filesystem::temp_directory_path(), "faulthex-listen",
                             fixtures::RunDirectory::OnDestroy::remove};
};

} // namespace

// ---------------------------------------------------------------------------
// Port 0
// ---------------------------------------------------------------------------

TEST_CASE("listen_port 0: a run gets a port, names it everywhere, and takes a Logon on it",
          "[serve][endpoint][m1.2]") {
  const auto profile = GENERATE(as<std::string>{}, "scenario", "new-then-fill", "session-only");
  CAPTURE(profile);
  Timeouts timeouts;
  if (profile == "session-only") {
    timeouts.hold = 1;
  }
  ServeRun run(timeouts, std::uint16_t{0}, {}, {},
               profile == "scenario" ? std::optional<std::string>{kAckFill} : std::nullopt);
  const auto port = run.port();
  REQUIRE(port != 0);
  {
    auto initiator = run.initiator();
    if (profile != "session-only") {
      REQUIRE(initiator->send(synthetic_order("SYN-P0", "SYNX", "100")));
      REQUIRE(initiator->wait_app(2, kTimeout));
    }
    const auto &outcome = run.finish();
    INFO(outcome.summary);
    CHECK(outcome.simulator == Status::pass);
    CHECK(outcome.diagnosis.empty());
    initiator->stop();
  }
  CHECK(run.printed_lines("Listening") == std::vector<std::string>{std::format("Listening: 127.0.0.1:{}", port)});

  CHECK(read_json(run.out() / "ready.json") == json{{"schema", "faulthex.ready/1"},
                                                    {"address", "127.0.0.1"},
                                                    {"port", port},
                                                    {"broker_comp_id", kSimBroker},
                                                    {"initiator_comp_id", kSimInitiator}});
  CHECK(read_json(run.out() / "config.json").at("session").at("listen_port") == 0);
  const auto listen = read_json(run.out() / "manifest.json").at("listen");
  CHECK(listen.at("port") == port);
  CHECK(listen.at("requested_port") == 0);
  CHECK(listen.at("effective_port") == port);
  const auto summary = read_json(run.out() / "summary.json");
  const auto &session = summary.at("session");
  CHECK(session.at("listen_port") == port);
  CHECK(session.at("requested_listen_port") == 0);
  CHECK(session.at("effective_listen_port") == port);
  CHECK_FALSE(can_connect(port)); // let go of with the run
}

TEST_CASE("Listening is printed once, and only when ready.json is there and the port answers",
          "[serve][endpoint][m1.2]") {
  const Scratch scratch;
  const auto out = scratch.dir.root() / "run with spaces";
  const auto config = serve::parse_config(config_text(0, Timeouts{.logon = 1}));
  REQUIRE(config.has_value());
  int announced = 0;
  bool ready_before = false;
  bool answers = false;
  const auto outcome = serve::serve(serve::ServeOptions{.config = *config, .config_file = "t.json", .out = out},
                                    [&](std::string_view line) {
                                      if (line.starts_with("Listening: 127.0.0.1:")) {
                                        ++announced;
                                        ready_before = std::filesystem::exists(out / "ready.json");
                                        answers = ready_before
                                                  && can_connect(read_json(out / "ready.json").at("port").get<std::uint16_t>());
                                      }
                                    });
  CHECK(announced == 1);
  CHECK(ready_before);
  CHECK(answers);
  CHECK(outcome.termination == Termination::logon_timeout);
}

TEST_CASE("a fixed port that is taken fails at once, says what to do and announces nothing",
          "[serve][endpoint][m1.2]") {
  const Holder holder;
  const bool scenario = GENERATE(false, true);
  ServeRun run(Timeouts{}, holder.port(), {}, {}, scenario ? std::optional<std::string>{kAckFill} : std::nullopt);
  const auto &outcome = run.finish();
  INFO(outcome.summary);
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::internal_error);
  CHECK(has(outcome.summary, std::format("cannot listen on 127.0.0.1:{}", holder.port())));
  CHECK(has(outcome.summary, "Another process has this port"));
  CHECK(outcome.diagnosis.empty());
  CHECK_FALSE(run.printed("Listening"));
  CHECK_FALSE(std::filesystem::exists(run.out() / "ready.json"));
  CHECK(count_events(run.out(), "port_taken") == 0);
  const auto listen = read_json(run.out() / "manifest.json").at("listen");
  CHECK(listen.at("requested_port") == holder.port());
  CHECK(listen.at("effective_port").is_null());
  CHECK(listen.at("attempts") == 1);
  CHECK(can_connect(holder.port())); // the other process is not disturbed
}

TEST_CASE("a ready.json that cannot be put in place means the run is not ready", "[serve][endpoint][m1.2]") {
  const Scratch scratch;
  const auto out = scratch.dir.root() / "run";
  trace::Journal journal(out);
  REQUIRE_FALSE(journal.failed());
  std::ofstream(out / "ready.json") << "not this run's";
  const auto config = serve::parse_config(config_text(0, Timeouts{}));
  REQUIRE(config.has_value());
  std::vector<std::string> events;
  auto opened = serve::detail::open_endpoint(
      config->session, out, journal, nullptr,
      [&](std::string_view type, const json &) {
        events.emplace_back(type);
        return std::uint64_t{events.size()};
      },
      [&](const std::string &settings) {
        return std::make_unique<fixtures::BrokerEngine>(
            settings, model::OrderIdentity{.order_id = "UNUSED", .ack_exec_id = "UNUSED"},
            [](const model::NewOrder &) -> std::expected<void, model::LedgerError> { return {}; });
      });
  CHECK_FALSE(opened.ready);
  CHECK(has(opened.error, "ready.json could not be written"));
  CHECK(events == std::vector<std::string>{"listening", "ready_failed"});
  std::ifstream in(out / "ready.json");
  CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "not this run's");
  opened.engine->stop();
  CHECK(journal.finish().has_value());
}

// ---------------------------------------------------------------------------
// The bounded retry
// ---------------------------------------------------------------------------

TEST_CASE("listen: a suggested port taken before the bind is replaced by another", "[endpoint][listen][m1.2]") {
  const Scratch scratch;
  const Holder first, second;
  std::vector<std::uint16_t> suggestions{first.port(), second.port()};
  std::vector<std::uint16_t> taken;
  auto got = fixtures::listen(fixtures::ListenRequest{
      .port = 0,
      .make = [&](std::uint16_t port) { return broker(scratch.dir, port); },
      .on_taken = [&](std::uint16_t port, int, std::string_view) { taken.push_back(port); },
      .suggest = [&]() -> std::expected<std::uint16_t, std::string> {
        if (suggestions.empty()) {
          return fixtures::reserve_ephemeral_port();
        }
        const auto next = suggestions.front();
        suggestions.erase(suggestions.begin());
        return next;
      }});
  INFO(got.error);
  REQUIRE(got.port != 0);
  CHECK(got.attempts == 3);
  CHECK(taken == std::vector<std::uint16_t>{first.port(), second.port()});
  CHECK(got.error.empty());
  CHECK(can_connect(got.port));
  got.engine->stop();
}

TEST_CASE("listen: the retry is bounded, for conflicts only, and never for a fixed port",
          "[endpoint][listen][m1.2]") {
  const Scratch scratch;
  const Holder holder;
  int made = 0;
  fixtures::ListenRequest request{.port = 0,
                                  .make =
                                      [&](std::uint16_t port) {
                                        ++made;
                                        return broker(scratch.dir, port);
                                      },
                                  .suggest = [&] { return std::expected<std::uint16_t, std::string>{holder.port()}; }};
  SECTION("every suggestion taken") {
    const auto got = fixtures::listen(request);
    CHECK(got.port == 0);
    CHECK(got.port_in_use);
    CHECK(got.attempts == fixtures::kPortAttempts);
    CHECK(made == fixtures::kPortAttempts);
  }
  SECTION("a fixed port") {
    request.port = holder.port();
    const auto got = fixtures::listen(request);
    CHECK(got.port == 0);
    CHECK(got.port_in_use);
    CHECK(got.attempts == 1);
  }
  SECTION("a failure that is not a conflict") {
    std::ofstream(scratch.dir.root() / "blocker") << "a file";
    request.suggest = fixtures::reserve_ephemeral_port;
    request.make = [&](std::uint16_t port) {
      ++made;
      // A log directory that cannot be made: the engine cannot start at all.
      return std::make_unique<fixtures::BrokerEngine>(
          fixtures::serve_acceptor_settings(scratch.dir.root() / "store", scratch.dir.root() / "blocker" / "log",
                                            FAULTHEX_FIX44_DICTIONARY,
                                            fixtures::AcceptorSession{.sender_comp_id = kSimBroker,
                                                                      .target_comp_id = kSimInitiator,
                                                                      .listen_port = port,
                                                                      .allow_user_defined_fields = true,
                                                                      .check_latency = true}),
          model::OrderIdentity{.order_id = "UNUSED", .ack_exec_id = "UNUSED"},
          [](const model::NewOrder &) -> std::expected<void, model::LedgerError> { return {}; });
    };
    const auto got = fixtures::listen(request);
    CHECK(got.port == 0);
    CHECK_FALSE(got.port_in_use);
    CHECK(got.attempts == 1);
    CHECK(made == 1);
    CHECK_FALSE(got.error.empty());
  }
  SECTION("no port to suggest") {
    request.suggest = []() -> std::expected<std::uint16_t, std::string> { return std::unexpected("none left"); };
    const auto got = fixtures::listen(request);
    CHECK(got.port == 0);
    CHECK_FALSE(got.port_in_use);
    CHECK(got.attempts == 0);
    CHECK(has(got.error, "none left"));
    CHECK(got.engine != nullptr);
  }
  SECTION("asked to stop between two attempts") {
    std::atomic<bool> stop{false};
    request.stop = &stop;
    request.on_taken = [&](std::uint16_t, int attempt, std::string_view) { stop = attempt == 2; };
    const auto got = fixtures::listen(request);
    CHECK(got.stopped);
    CHECK(got.port == 0);
    CHECK(got.attempts == 2);
  }
}

TEST_CASE("port_was_taken reads the listener's own error code, for that port only", "[endpoint][listen][m1.2]") {
#ifdef _WIN32
  const std::string in_use = "wsaerror[10048]", other = "wsaerror[10049]";
#else
  const std::string in_use = std::format("errno[{}]", EADDRINUSE), other = std::format("errno[{}]", EADDRNOTAVAIL);
#endif
  const auto message = [](int port, const std::string &code) {
    return std::format("Socket Error: Unable to create, bind, or listen to port {} (a text in any language {})", port,
                       code);
  };
  CHECK(fixtures::port_was_taken(message(4000, in_use), 4000));
  CHECK_FALSE(fixtures::port_was_taken(message(4000, in_use), 400));
  CHECK_FALSE(fixtures::port_was_taken(message(4000, other), 4000));
  CHECK_FALSE(fixtures::port_was_taken("Configuration failed: " + in_use, 4000));
  CHECK_FALSE(fixtures::port_was_taken("", 4000));
}

// ---------------------------------------------------------------------------
// Why there was no session
// ---------------------------------------------------------------------------

TEST_CASE("a Logon timeout says what was expected and what arrived, never the values that arrived",
          "[serve][endpoint][diagnosis][m1.2]") {
  const bool scenario = GENERATE(false, true);
  ServeRun run(Timeouts{.logon = 2}, std::uint16_t{0}, {}, {},
               scenario ? std::optional<std::string>{kAckFill} : std::nullopt);
  const auto port = run.port();
  RawInitiator raw(port);
  FIX::Message logon;
  logon.setField(FIX::FIELD::EncryptMethod, "0");
  logon.setField(FIX::FIELD::HeartBtInt, "7");
  std::string expected;
  std::size_t for_session = 0, for_none = 0;
  SECTION("nobody sent anything") { expected = "Check that the client connects to this address"; }
  SECTION("another SenderCompID") {
    logon.setField(FIX::FIELD::Username, "secret-user");
    logon.setField(FIX::FIELD::Password, "secret-word");
    raw.send(logon, "A", {{FIX::FIELD::SenderCompID, "secret-sender"}});
    expected = "for another session: not the expected SenderCompID (49)\n";
    for_none = 1;
  }
  SECTION("another TargetCompID") {
    raw.send(logon, "A", {{FIX::FIELD::TargetCompID, "secret-target"}});
    expected = "for another session: not the expected TargetCompID (56)\n";
    for_none = 1;
  }
  SECTION("a Logon the FIX engine drops") {
    raw.send(logon, "A", {{FIX::FIELD::SendingTime, "20200101-00:00:00.000"}});
    expected = "did not accept it as a Logon";
    for_session = 1;
  }
  const auto &outcome = run.finish();
  CHECK(outcome.simulator == Status::error);
  CHECK(outcome.termination == Termination::logon_timeout);
  const auto text = diagnosis_of(outcome, run.out());
  INFO(text);
  CHECK(has(text, "No FIX session was established before the Logon timeout. Check the FIX engine logs for additional "
                  "diagnostics."));
  CHECK(has(text, std::format("SenderCompID SIM_INITIATOR, TargetCompID SIM_BROKER, on 127.0.0.1:{}", port)));
  CHECK(has(text, expected));
  const auto summary = read_json(run.out() / "summary.json");
  const auto &arrivals = summary.at("session").at("arrivals");
  CHECK(arrivals.at("for_this_session") == for_session);
  CHECK(arrivals.at("for_no_session") == for_none);
  CHECK_FALSE(has(own_artifacts(run.out()) + text, "secret"));
}

TEST_CASE("a run interrupted before its session explains itself like a timeout", "[serve][endpoint][diagnosis][m1.2]") {
  // What a test harness sees whose client gave up first.
  const bool scenario = GENERATE(false, true);
  ServeRun run(Timeouts{}, std::uint16_t{0}, {}, {}, scenario ? std::optional<std::string>{kAckFill} : std::nullopt);
  {
    RawInitiator raw(run.port());
    FIX::Message logon;
    logon.setField(FIX::FIELD::EncryptMethod, "0");
    logon.setField(FIX::FIELD::HeartBtInt, "7");
    raw.send(logon, "A", {{FIX::FIELD::SenderCompID, "SOMEBODY"}});
    (void)raw.read_for(5s); // the engine refuses it by closing the connection
  }
  run.request_stop();
  const auto &outcome = run.finish();
  CHECK(outcome.termination == Termination::interrupted);
  const auto text = diagnosis_of(outcome, run.out());
  INFO(text);
  CHECK(has(text, "No FIX session was established before the run was interrupted."));
  CHECK(has(text, "not the expected SenderCompID (49)"));
}

// ---------------------------------------------------------------------------
// Orders and requests
// ---------------------------------------------------------------------------

TEST_CASE("an order that fits no script is explained field by field, without its other fields",
          "[serve][scenario][diagnosis][m1.2]") {
  const auto two = std::string{R"({
    "schema": "faulthex.scenario/1", "name": "two", "unmatched_orders": "end_run",
    "orders": [ { "id": "o1", "match": { "qty": "100" }, "steps": [ { "ack": {} }, { "hold": {} } ] },
                { "id": "o2", "match": { "symbol": "SYNZ" }, "steps": [ { "ack": {} }, { "hold": {} } ] } ]
  })"};
  const bool several = GENERATE(false, true);
  ServeRun run(Timeouts{}, std::uint16_t{0}, {}, {}, several ? two : std::string{kAckFill});
  auto initiator = run.initiator();
  auto order = synthetic_order("SYN-MM", "SYNX", "7");
  order.setField(FIX::FIELD::Account, "secret-account");
  order.setField(FIX::FIELD::Text, "secret-text");
  REQUIRE(initiator->send(order));
  const auto &outcome = run.finish();
  initiator->stop();
  CHECK(outcome.termination == Termination::ended_by_policy);
  CHECK(outcome.status == Status::error);
  const auto text = diagnosis_of(outcome, run.out());
  INFO(text << outcome.summary);
  CHECK(has(text, "script o1: OrderQty (38) expected 100, observed 7"));
  if (several) {
    CHECK(has(text, "An order matched none of the 2 free scripts:"));
    CHECK(has(text, "script o2: Symbol (55) expected SYNZ, observed SYNX"));
    CHECK_FALSE(has(outcome.summary, "script o1")); // no script is presented as the intended one
  } else {
    CHECK(outcome.summary
          == "serve: no verdict -- An order did not match the scenario: script o1: OrderQty (38) expected 100, "
             "observed 7");
  }
  CHECK_FALSE(has(own_artifacts(run.out()) + text, "secret"));
}

TEST_CASE("a request that never came is a FAIL; a wait cut short is not", "[serve][scenario][diagnosis][m1.2]") {
  auto order = synthetic_order("SYN-NC", "SYNX", "100");
  order.removeField(FIX::FIELD::TimeInForce); // a Day order: it may wait for the cancel
  SECTION("the window passed") {
    ServeRun run(Timeouts{}, std::uint16_t{0}, {}, {}, std::string{kExpectCancel});
    auto initiator = run.initiator();
    REQUIRE(initiator->send(order));
    const auto &outcome = run.finish();
    initiator->stop();
    CHECK(outcome.simulator == Status::pass);
    CHECK(outcome.status == Status::fail);
    const auto text = diagnosis_of(outcome, run.out());
    INFO(text);
    CHECK(has(text, "expected OrderCancelRequest within 400 ms"));
    CHECK(has(text, "no request about this order in the window"));
  }
  SECTION("the client left inside it") {
    auto text_of_scenario = std::string{kExpectCancel};
    text_of_scenario.replace(text_of_scenario.find("400"), 3, "15000");
    ServeRun run(Timeouts{}, std::uint16_t{0}, {}, {}, text_of_scenario);
    RawInitiator raw(run.port());
    raw.logon();
    REQUIRE(has(raw.read_messages(1), "\x01" "35=A\x01"));
    raw.send(order, "D");
    REQUIRE(has(raw.read_messages(2), "\x01" "35=8\x01"));
    (void)raw.read_for(500ms); // the window opens just after the report
    raw.drop();
    const auto &outcome = run.finish();
    CHECK(outcome.status == Status::error);
    CHECK(outcome.termination == Termination::connection_lost);
    const auto text = diagnosis_of(outcome, run.out());
    INFO(text);
    CHECK(has(text, "but the wait was cut short"));
  }
}

} // namespace faulthex::test
