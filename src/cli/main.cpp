// The command line.
//
// Its only real job is to make sure that what the terminal says, what the
// artifacts say and what the exit code says are the same thing. The verdict
// is computed once, by the experiment runner, and everything here is a
// rendering of it.

#include "faulthex/build_info.hpp"
#include "faulthex/exit_code.hpp"
#include "faulthex/experiment/scenario.hpp"
#include "faulthex/serve/config.hpp"
#include "faulthex/serve/runner.hpp"
#include "faulthex/serve/scenario.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

using faulthex::ExitCode;
namespace experiment = faulthex::experiment;

constexpr std::string_view kUsage =
    "faulthex - protocol-aware chaos engineering laboratory for FIX integrations\n"
    "\n"
    "Usage:\n"
    "  faulthex demo <scenario> --out DIR [--client MODE] [--timeout SECONDS]\n"
    "  faulthex serve --config FILE --out DIR\n"
    "  faulthex serve --config FILE --scenario FILE --out DIR\n"
    "  faulthex serve --help\n"
    "  faulthex scenario validate FILE [--config FILE]\n"
    "  faulthex --version\n"
    "  faulthex --help\n"
    "\n"
    "Scenarios:\n"
    "  baseline   an order, acknowledged and filled once; nothing injected\n"
    "  recovery   the fill is suppressed on the wire and recovered by native\n"
    "             FIX resend; the execution must still be counted exactly once\n"
    "  duplicate  the same execution is reported twice as two application\n"
    "             messages; a correct client counts it once\n"
    "\n"
    "Options:\n"
    "  --out DIR          where the run's artifacts go. Required. Refused if the\n"
    "                     directory already exists and is not empty.\n"
    "  --client MODE      healthy (default) or buggy. Only the duplicate scenario\n"
    "                     accepts buggy: it is the negative control, and it is\n"
    "                     expected to FAIL.\n"
    "  --timeout SECONDS  upper bound on the scenario (default 60). A scenario\n"
    "                     that cannot finish in time is an ERROR, not a verdict.\n"
    "                     Teardown is outside it: the FIX engines wait up to ten\n"
    "                     seconds for a clean logout, so the process can outlast\n"
    "                     the deadline by about that much.\n"
    "\n"
    "Artifacts written to --out:\n"
    "  events.jsonl   every evidence event, in order, with ids\n"
    "  wire.c2b.fix   raw bytes client -> broker\n"
    "  wire.b2c.fix   raw bytes broker -> client\n"
    "  manifest.json  what was run, and against which pinned dependencies\n"
    "  summary.json   the verdict and every check behind it\n"
    "  quickfix/      the two engines' own stores and logs\n"
    "\n"
    "Serve:\n"
    "  A local FIX 4.4 acceptor on 127.0.0.1 for your own synthetic initiator.\n"
    "  See 'faulthex serve --help'.\n"
    "\n"
    "Exit codes:\n"
    "  0   PASS   required evidence collected, invariants hold\n"
    "  1   FAIL   required evidence collected, business invariant violated\n"
    "  2   ERROR  I/O, timeout, missing evidence, inconclusive run, or a kit\n"
    "             without its FIX 4.4 dictionary\n"
    "  64  USAGE  invalid command line or configuration\n";

constexpr std::string_view kServeUsage =
    "faulthex serve - a broker-only FIX 4.4 acceptor for one external initiator\n"
    "\n"
    "Usage:\n"
    "  faulthex serve --config FILE --out DIR\n"
    "  faulthex serve --config FILE --scenario FILE --out DIR\n"
    "\n"
    "Listens on 127.0.0.1 at the configured port, or, if session.listen_port is\n"
    "0, on any free one, and waits for the configured initiator to log on.\n"
    "Three profiles:\n"
    "  new-then-fill  the first NewOrderSingle the profile accepts is answered\n"
    "                 with an ExecutionReport New and an ExecutionReport Filled\n"
    "                 at the profile's price, and the run waits for the\n"
    "                 initiator's Logout. An order the profile refuses is\n"
    "                 answered with an ExecutionReport Rejected, then a Logout.\n"
    "  session-only   the session is held for the planned period, then the\n"
    "                 broker logs out. No order is taken or executed.\n"
    "  scenario       the broker follows a scenario file (--scenario,\n"
    "                 faulthex.scenario/1): per-order scripts of acknowledgements,\n"
    "                 trades, rejects, holds and venue cancels, with delays.\n"
    "                 Check a file first with 'faulthex scenario validate'.\n"
    "\n"
    "Only synthetic sessions on the local machine are in scope. All FIX traffic\n"
    "is stored in the run directory (QuickFIX store and logs): never use real\n"
    "credentials, accounts or identifiers.\n"
    "\n"
    "Options:\n"
    "  --config FILE  the serve configuration (JSON). Checked before anything\n"
    "                 listens. Examples: examples/serve/new-then-fill.json and\n"
    "                 examples/serve/session-only.json in\n"
    "                 the sources, share/doc/faulthex/examples/serve/ when\n"
    "                 installed; reference: docs/serve.md.\n"
    "  --scenario FILE  the scenario (JSON), for the scenario profile only, and\n"
    "                 required by it. Checked before anything listens.\n"
    "                 Reference: docs/scenarios.md.\n"
    "  --out DIR      the run's directory. Required. Refused if it exists and\n"
    "                 is not empty, or is in use by another run.\n"
    "\n"
    "Artifacts written to --out:\n"
    "  ready.json     written once the broker listens: the address, the port and\n"
    "                 the CompIDs. It stays after the run; it does not say that\n"
    "                 the process still lives.\n"
    "  config.json    the configuration as understood (normalized)\n"
    "  manifest.json  what was run, against which pinned dependencies\n"
    "  events.jsonl   every evidence event, in order, with ids\n"
    "  summary.json   the simulator verdict, the session, the order, the\n"
    "                 reports issued, the broker ledger, every check\n"
    "  scenario.json  scenario profile: the scenario as understood (normalized)\n"
    "  broker_state.json  scenario profile: every order's final state\n"
    "  quickfix/      the acceptor's own store and logs\n"
    "\n"
    "Readiness: the line 'Listening: 127.0.0.1:PORT' is printed once, after\n"
    "ready.json. From then on the initiator can connect; no Logon has happened\n"
    "yet.\n"
    "\n"
    "Verdicts:\n"
    "  Simulator result          PASS / FAIL / ERROR, about the simulator\n"
    "  External business verdict always NOT EVALUATED: serve does not observe\n"
    "                            how your application handled the reports\n"
    "\n"
    "Exit codes:\n"
    "  0   PASS   the simulator completed its profile\n"
    "  1   FAIL   the initiator violated the profile or the protocol\n"
    "              (incompatible order, second order, a reject)\n"
    "  2   ERROR  no verdict: listen failure, timeout, lost connection,\n"
    "              internal or artifact failure, a kit without its FIX 4.4\n"
    "              dictionary\n"
    "  64  USAGE  invalid command line, configuration or output directory\n";

/// Set by SIGINT / SIGTERM; the serve run notices it and ends as
/// `interrupted`, writing its artifacts first.
std::atomic<bool> g_stop_requested{false};

extern "C" void request_stop(int) { g_stop_requested.store(true); }

/// Set once the serve run has returned and written its artifacts.
std::atomic<bool> g_run_finished{false};

#ifdef _WIN32
/// G13: a console window's Ctrl+C, Ctrl+Break and close button all end the
/// run in order, as SIGINT does on Linux. Ctrl+C and Ctrl+Break return at
/// once and the run ends as `interrupted`. Closing the window ends the
/// process as soon as this handler returns, so the handler waits -- at most
/// 4.5 s, inside the time Windows allows -- for the run to write its
/// artifacts. If the run needs longer, they may be incomplete.
BOOL WINAPI console_stop(DWORD type) {
  switch (type) {
  case CTRL_C_EVENT:
  case CTRL_BREAK_EVENT:
    g_stop_requested.store(true);
    return TRUE;
  case CTRL_CLOSE_EVENT:
    g_stop_requested.store(true);
    for (int waited = 0; waited < 45 && !g_run_finished.load(); ++waited) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return TRUE;
  default:
    return FALSE;
  }
}
#endif

/// A usage error carries the message the user needs; nothing else is printed.
struct Usage {
  std::string message;
};

std::expected<experiment::Options, Usage> parse(const std::vector<std::string_view> &args) {
  if (args.size() < 2 || args[0] != "demo") {
    return std::unexpected(Usage{"expected: faulthex demo <scenario> --out DIR"});
  }
  const auto scenario = experiment::parse_scenario(args[1]);
  if (!scenario) {
    return std::unexpected(Usage{std::format("unknown scenario '{}'", args[1])});
  }

  experiment::Options options;
  options.scenario = *scenario;
  bool out_given = false;

  for (std::size_t i = 2; i < args.size(); ++i) {
    const auto flag = args[i];
    const auto value = [&]() -> std::expected<std::string_view, Usage> {
      if (i + 1 >= args.size()) {
        return std::unexpected(Usage{std::format("{} needs a value", flag)});
      }
      return args[++i];
    };

    if (flag == "--out") {
      const auto given = value();
      if (!given) {
        return std::unexpected(given.error());
      }
      options.out = std::filesystem::path{*given};
      out_given = true;
    } else if (flag == "--client") {
      const auto given = value();
      if (!given) {
        return std::unexpected(given.error());
      }
      if (*given == "healthy") {
        options.client_mode = faulthex::model::ClientMode::Healthy;
      } else if (*given == "buggy") {
        options.client_mode = faulthex::model::ClientMode::Buggy;
      } else {
        return std::unexpected(Usage{std::format("unknown client mode '{}'", *given)});
      }
    } else if (flag == "--timeout") {
      const auto given = value();
      if (!given) {
        return std::unexpected(given.error());
      }
      int seconds = 0;
      const auto *end = given->data() + given->size();
      const auto parsed = std::from_chars(given->data(), end, seconds);
      if (parsed.ec != std::errc{} || parsed.ptr != end || seconds <= 0) {
        return std::unexpected(Usage{std::format("--timeout wants a positive number of seconds, got '{}'", *given)});
      }
      options.timeout = std::chrono::seconds{seconds};
    } else {
      return std::unexpected(Usage{std::format("unrecognised option '{}'", flag)});
    }
  }

  if (!out_given) {
    // An experiment that writes nowhere leaves nothing to audit, so there is
    // no default and no temporary directory to fall back on.
    return std::unexpected(Usage{"--out DIR is required"});
  }
  if (options.client_mode == faulthex::model::ClientMode::Buggy
      && options.scenario != experiment::Scenario::duplicate) {
    // The buggy client differs from the healthy one only in business
    // deduplication, which only the duplicate scenario exercises. Allowing it
    // elsewhere would offer a knob that changes nothing and invite a
    // misreading of the result.
    return std::unexpected(
        Usage{std::format("--client buggy applies only to the duplicate scenario, not {}",
                          to_string(options.scenario))});
  }

  std::error_code ec;
  if (std::filesystem::exists(options.out, ec) && !std::filesystem::is_empty(options.out, ec)) {
    return std::unexpected(Usage{
        std::format("{} already exists and is not empty; refusing to overwrite a previous run",
                    options.out.string())});
  }
  return options;
}

ExitCode to_exit_code(experiment::Status status) {
  switch (status) {
  case experiment::Status::pass:  return ExitCode::pass;
  case experiment::Status::fail:  return ExitCode::fail;
  case experiment::Status::error: return ExitCode::error;
  }
  return ExitCode::error;
}

/// PASS / FAIL / ERROR, as the specification names them.
std::string upper_name(experiment::Status status) {
  std::string name{to_string(status)};
  for (char &c : name) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return name;
}

void report(const experiment::Outcome &outcome) {
  for (const auto &check : outcome.checks) {
    std::println(
        "  [{}] {:<9} {:<40} {}", check.satisfied ? "ok" : "XX", to_string(check.kind), check.id,
        check.observed);
  }
  std::println("");
  // One line, matching summary.json exactly, so the terminal and the artifact
  // can never be read as two different results.
  std::println("{}: {}", upper_name(outcome.status), outcome.summary);
  if (!outcome.artifacts.empty()) {
    std::println("artifacts: {}", outcome.artifacts.string());
  }
}

std::string upper(std::string_view text) {
  std::string out{text};
  for (char &c : out) {
    c = c == '_' ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

struct ServeArgs {
  std::filesystem::path config;
  std::filesystem::path out;
  std::optional<std::filesystem::path> scenario;
};

std::expected<ServeArgs, Usage> parse_serve(const std::vector<std::string_view> &args) {
  ServeArgs parsed;
  bool config_given = false;
  bool out_given = false;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const auto flag = args[i];
    if (i + 1 >= args.size() && (flag == "--config" || flag == "--out" || flag == "--scenario")) {
      return std::unexpected(Usage{std::format("{} needs a value", flag)});
    }
    if (flag == "--config" && !config_given) {
      parsed.config = std::filesystem::path{args[++i]};
      config_given = true;
    } else if (flag == "--out" && !out_given) {
      parsed.out = std::filesystem::path{args[++i]};
      out_given = true;
    } else if (flag == "--scenario" && !parsed.scenario) {
      parsed.scenario = std::filesystem::path{args[++i]};
    } else if (flag == "--config" || flag == "--out" || flag == "--scenario") {
      return std::unexpected(Usage{std::format("{} given twice", flag)});
    } else {
      return std::unexpected(Usage{std::format("unrecognised option '{}'", flag)});
    }
  }
  if (!config_given) {
    return std::unexpected(Usage{"--config FILE is required"});
  }
  if (!out_given) {
    return std::unexpected(Usage{"--out DIR is required"});
  }
  return parsed;
}

/// Prints and flushes, so that a process reading this one's stdout through
/// a pipe sees "Listening" when it happens, not when the buffer fills.
void line(std::string_view text) {
  std::println("{}", text);
  std::fflush(stdout);
}

/// A run needs the FIX 4.4 dictionary of the kit it comes from. Without it
/// nothing is started: the run could only end without evidence. ERROR, the
/// exit code for "no verdict", and a sentence a user can act on.
bool dictionary_present(std::string_view who) {
  if (faulthex::fix44_dictionary_available()) {
    return true;
  }
  const auto path = faulthex::fix44_dictionary_path();
  std::println(stderr, "{}: the FIX 4.4 dictionary is missing: {}", who,
               path.empty() ? std::string{"the executable's own location cannot be determined"} : path.string());
  std::println(stderr, "  It belongs to the kit, at share/faulthex/FIX44.xml under the directory that\n"
                       "  contains bin/. Extract or install the complete kit again. Nothing was run.");
  return false;
}

/// Loads and validates a scenario, printing every diagnostic to stderr.
/// The value on failure is the exit code: 64 for an invalid scenario, 2 for
/// a file that cannot be read.
std::expected<faulthex::serve::Scenario, int> load_scenario_file(const std::filesystem::path &path,
                                                                 const faulthex::serve::ServeConfig *config,
                                                                 std::string_view who) {
  faulthex::serve::ScenarioLimits limits;
  if (config != nullptr && config->profile.kind == faulthex::serve::ProfileKind::scenario) {
    limits.scenario_timeout_seconds = config->timeouts.scenario.count();
  }
  auto loaded = faulthex::serve::load_scenario(path, limits);
  const auto file = path.string();
  for (const auto &diagnostic : loaded.result.diagnostics) {
    std::println(stderr, "{}", faulthex::serve::format_diagnostic(file, diagnostic));
  }
  if (loaded.io_error) {
    std::println(stderr, "{}: the scenario file cannot be read", who);
    return std::unexpected(faulthex::to_int(ExitCode::error));
  }
  if (!loaded.result.ok()) {
    std::println(stderr, "{}: scenario {}: {} error(s), {} warning(s); nothing was run", who, file,
                 loaded.result.errors(), loaded.result.warnings());
    return std::unexpected(faulthex::to_int(ExitCode::usage));
  }
  return std::move(*loaded.result.scenario);
}

constexpr std::string_view kScenarioUsage =
    "faulthex scenario validate - check a scenario file without running it\n"
    "\n"
    "Usage:\n"
    "  faulthex scenario validate FILE [--config FILE]\n"
    "\n"
    "Checks the file against faulthex.scenario/1: its shape, every value, and\n"
    "the rules between steps (quantities, prices, delays). With --config, also\n"
    "against that configuration (the scenario profile's timeouts). Every\n"
    "problem is listed with its JSON path. Nothing listens, nothing is written.\n"
    "\n"
    "Exit codes:\n"
    "  0   the scenario is valid (warnings may be printed)\n"
    "  2   a file cannot be read\n"
    "  64  invalid scenario, configuration or command line\n";

int run_scenario_command(const std::vector<std::string_view> &args) {
  if (args.size() == 2 && (args[1] == "--help" || args[1] == "-h")) {
    std::print("{}", kScenarioUsage);
    return faulthex::to_int(ExitCode::pass);
  }
  const auto usage = [](std::string_view message) {
    std::println(stderr, "faulthex scenario: {}", message);
    std::println(stderr, "Usage: faulthex scenario validate FILE [--config FILE]");
    return faulthex::to_int(ExitCode::usage);
  };
  if (args.size() < 2 || args[1] != "validate") {
    return usage(args.size() < 2 ? "a subcommand is required: validate"
                                 : std::format("unknown subcommand '{}'", args[1]));
  }
  std::optional<std::filesystem::path> file;
  std::optional<std::filesystem::path> config_file;
  for (std::size_t i = 2; i < args.size(); ++i) {
    const auto arg = args[i];
    if (arg == "--config") {
      if (i + 1 >= args.size()) {
        return usage("--config needs a value");
      }
      if (config_file) {
        return usage("--config given twice");
      }
      config_file = std::filesystem::path{args[++i]};
    } else if (arg.starts_with("-")) {
      return usage(std::format("unrecognised option '{}'", arg));
    } else if (!file) {
      file = std::filesystem::path{arg};
    } else {
      return usage("only one scenario file is checked at a time");
    }
  }
  if (!file) {
    return usage("a scenario FILE is required");
  }
  std::optional<faulthex::serve::ServeConfig> config;
  if (config_file) {
    auto loaded = faulthex::serve::load_config(*config_file);
    if (!loaded) {
      const auto &error = loaded.error();
      std::println(stderr, "faulthex scenario: configuration {}: {}{}{}", config_file->string(), error.parameter,
                   error.parameter.empty() ? "" : " ", error.message);
      return faulthex::to_int(ExitCode::usage);
    }
    if (loaded->profile.kind != faulthex::serve::ProfileKind::scenario) {
      std::println(stderr, "faulthex scenario: configuration {}: its profile is {}, not scenario",
                   config_file->string(), loaded->profile.name);
      return faulthex::to_int(ExitCode::usage);
    }
    config = std::move(*loaded);
  }
  const auto scenario = load_scenario_file(*file, config ? &*config : nullptr, "faulthex scenario");
  if (!scenario) {
    return scenario.error();
  }
  std::size_t steps = 0;
  for (const auto &order : scenario->orders) {
    steps += order.steps.size();
  }
  line(std::format("{}: valid ({} script(s), {} step(s), sha256 {})", file->string(), scenario->orders.size(), steps,
                   scenario->sha256));
  return faulthex::to_int(ExitCode::pass);
}

int run_serve(const std::vector<std::string_view> &args) {
  if (args.size() == 2 && (args[1] == "--help" || args[1] == "-h")) {
    std::print("{}", kServeUsage);
    return faulthex::to_int(ExitCode::pass);
  }
  const auto parsed = parse_serve(args);
  if (!parsed) {
    std::println(stderr, "faulthex serve: {}", parsed.error().message);
    std::println(stderr, "See 'faulthex serve --help'.");
    return faulthex::to_int(ExitCode::usage);
  }
  const auto config = faulthex::serve::load_config(parsed->config);
  if (!config) {
    const auto &error = config.error();
    std::println(stderr, "faulthex serve: configuration {}: {}{}{}", parsed->config.string(),
                 error.parameter, error.parameter.empty() ? "" : " ", error.message);
    return faulthex::to_int(ExitCode::usage);
  }
  const bool scenario_profile = config->profile.kind == faulthex::serve::ProfileKind::scenario;
  if (scenario_profile != parsed->scenario.has_value()) {
    std::println(stderr, "faulthex serve: {}",
                 scenario_profile ? "the scenario profile needs --scenario FILE"
                                  : std::format("--scenario is for the scenario profile only; this "
                                                "configuration's profile is {}",
                                                config->profile.name));
    return faulthex::to_int(ExitCode::usage);
  }
  std::optional<faulthex::serve::Scenario> scenario;
  if (scenario_profile) {
    auto loaded = load_scenario_file(*parsed->scenario, &*config, "faulthex serve");
    if (!loaded) {
      return loaded.error();
    }
    scenario = std::move(*loaded);
  }
  if (!dictionary_present("faulthex serve")) {
    return faulthex::to_int(ExitCode::error);
  }

  g_stop_requested.store(false);
  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
#ifdef _WIN32
  SetConsoleCtrlHandler(console_stop, TRUE);
#endif

  // The banner is printed with the run's first line, so that a refused
  // output directory -- a usage error, before any run -- prints none.
  bool started = false;
  const auto banner = [&] {
    if (!std::exchange(started, true)) {
      line("FaultHex");
      line("Mode: serve");
      line(std::format("Profile: {}", config->profile.name));
      line("");
    }
  };

  const faulthex::serve::ServeOptions options{.config = *config,
                                              .config_file = parsed->config,
                                              .out = parsed->out,
                                              .stop_requested = &g_stop_requested,
                                              .scenario = std::move(scenario),
                                              .scenario_file = parsed->scenario.value_or(std::filesystem::path{})};
  const auto outcome = faulthex::serve::serve(options, [&](std::string_view text) {
    banner();
    line(text);
  });
  g_run_finished.store(true);
  if (outcome.refused_output) {
    std::println(stderr, "faulthex serve: {}", outcome.summary);
    return faulthex::to_int(ExitCode::usage);
  }
  banner();

  line("");
  for (const auto &check : outcome.checks) {
    if (!check.satisfied) {
      line(std::format("  [XX] {:<9} {:<32} {}", to_string(check.kind), check.id, check.observed));
    }
  }
  line(std::format("Termination: {}", to_string(outcome.termination)));
  for (const auto &warning : outcome.warnings) {
    line(std::format("Warning: {}", warning));
  }
  // M1.2: only a scenario with expect steps has client expectations. A failed
  // one is explained under its own heading; anything else here.
  const auto expectations = std::ranges::find_if(
      outcome.checks, [](const faulthex::experiment::Check &c) { return c.id == "client.expectations_met"; });
  const auto diagnose = [&] {
    for (const auto &text : outcome.diagnosis) {
      line(std::format("  {}", text));
    }
  };
  if (!outcome.diagnosis.empty() && (expectations == outcome.checks.end() || expectations->satisfied)) {
    line("What happened:");
    diagnose();
  }
  line(std::format("Simulator result: {}", upper_name(outcome.simulator)));
  if (expectations != outcome.checks.end()) {
    line(std::format("Client expectations: {}", expectations->satisfied
                                                    ? (outcome.status == faulthex::experiment::Status::pass
                                                           ? "PASS"
                                                           : "NOT EVALUATED")
                                                    : "FAIL"));
    if (!expectations->satisfied) {
      diagnose();
    }
    line(std::format("Result: {}", upper_name(outcome.status)));
  }
  line(std::format("External business verdict: {}", upper(to_string(outcome.external_business))));
  line(outcome.summary);
  line("");
  line(std::format("Artifacts: {}", outcome.artifacts.string()));
  return faulthex::to_int(to_exit_code(outcome.status));
}

} // namespace

int main(int argc, char **argv) {
  const std::span<char *> raw(argv, static_cast<std::size_t>(argc));
  const std::vector<std::string_view> args(raw.begin() + (argc > 0 ? 1 : 0), raw.end());

  if (args.size() == 1) {
    if (args[0] == "--version") {
      std::print("{}", faulthex::build_info_text());
      return faulthex::to_int(ExitCode::pass);
    }
    if (args[0] == "--help" || args[0] == "-h") {
      std::print("{}", kUsage);
      return faulthex::to_int(ExitCode::pass);
    }
  }

  if (!args.empty() && args[0] == "serve") {
    return run_serve(args);
  }
  if (!args.empty() && args[0] == "scenario") {
    return run_scenario_command(args);
  }

  const auto options = parse(args);
  if (!options) {
    std::println(stderr, "faulthex: {}", options.error().message);
    std::print(stderr, "{}", kUsage);
    return faulthex::to_int(ExitCode::usage);
  }
  if (!dictionary_present("faulthex")) {
    return faulthex::to_int(ExitCode::error);
  }

  std::println(
      "faulthex {} | scenario {} | client {} | timeout {}s", faulthex::build_info().faulthex_version,
      to_string(options->scenario), faulthex::model::to_string(options->client_mode),
      std::chrono::duration_cast<std::chrono::seconds>(options->timeout).count());

  const auto outcome = experiment::run(*options);
  report(outcome);
  return faulthex::to_int(to_exit_code(outcome.status));
}
