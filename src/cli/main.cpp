#include "faulthex/build_info.hpp"
#include "faulthex/exit_code.hpp"

#include <print>
#include <span>
#include <string_view>
#include <vector>

namespace {

constexpr std::string_view kUsage =
    "faulthex - protocol-aware chaos engineering laboratory for FIX integrations\n"
    "\n"
    "Usage:\n"
    "  faulthex --version\n"
    "  faulthex --help\n"
    "\n"
    "Exit codes:\n"
    "  0   PASS   required evidence collected, invariants hold\n"
    "  1   FAIL   required evidence collected, business invariant violated\n"
    "  2   ERROR  I/O, timeout, missing evidence, inconclusive run\n"
    "  64  USAGE  invalid command line or configuration\n"
    "\n"
    "This is the M0.1 bootstrap build. Experiment subcommands (demo baseline |\n"
    "recovery | duplicate) are introduced in later M0 steps and are deliberately\n"
    "absent here rather than stubbed out.\n";

} // namespace

int main(int argc, char **argv) {
  const std::span<char *> raw(argv, static_cast<std::size_t>(argc));
  const std::vector<std::string_view> args(raw.begin() + (argc > 0 ? 1 : 0), raw.end());

  if (args.size() == 1) {
    if (args[0] == "--version") {
      std::print("{}", faulthex::build_info_text());
      return faulthex::to_int(faulthex::ExitCode::pass);
    }
    if (args[0] == "--help" || args[0] == "-h") {
      std::print("{}", kUsage);
      return faulthex::to_int(faulthex::ExitCode::pass);
    }
  }

  if (args.empty()) {
    std::println(stderr, "faulthex: no command given");
  } else {
    std::println(stderr, "faulthex: unrecognised arguments");
  }
  std::print(stderr, "{}", kUsage);
  return faulthex::to_int(faulthex::ExitCode::usage);
}
