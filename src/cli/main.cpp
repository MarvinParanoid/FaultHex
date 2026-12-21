// The command line.
//
// Its only real job is to make sure that what the terminal says, what the
// artifacts say and what the exit code says are the same thing. The verdict
// is computed once, by the experiment runner, and everything here is a
// rendering of it.

#include "faulthex/build_info.hpp"
#include "faulthex/exit_code.hpp"
#include "faulthex/experiment/scenario.hpp"

#include <cctype>
#include <charconv>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

using faulthex::ExitCode;
namespace experiment = faulthex::experiment;

constexpr std::string_view kUsage =
    "faulthex - protocol-aware chaos engineering laboratory for FIX integrations\n"
    "\n"
    "Usage:\n"
    "  faulthex demo <scenario> --out DIR [--client MODE] [--timeout SECONDS]\n"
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
    "Exit codes:\n"
    "  0   PASS   required evidence collected, invariants hold\n"
    "  1   FAIL   required evidence collected, business invariant violated\n"
    "  2   ERROR  I/O, timeout, missing evidence, inconclusive run\n"
    "  64  USAGE  invalid command line or configuration\n";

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

  const auto options = parse(args);
  if (!options) {
    std::println(stderr, "faulthex: {}", options.error().message);
    std::print(stderr, "{}", kUsage);
    return faulthex::to_int(ExitCode::usage);
  }

  std::println(
      "faulthex {} | scenario {} | client {} | timeout {}s", faulthex::build_info().faulthex_version,
      to_string(options->scenario), faulthex::model::to_string(options->client_mode),
      std::chrono::duration_cast<std::chrono::seconds>(options->timeout).count());

  const auto outcome = experiment::run(*options);
  report(outcome);
  return faulthex::to_int(to_exit_code(outcome.status));
}
