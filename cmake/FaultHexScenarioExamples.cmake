# The M1.1 scenario examples a kit must carry, in one place (F-M24). The
# install rule (CMakeLists.txt), the kit's allow-list (FaultHexPackage.cmake),
# the staged-kit check (FaultHexStageKit.cmake) and the archive check
# (FaultHexKitScenarios.cmake) all read this list, so an example added here
# and not shipped, or shipped and not listed, fails the packaging tests.
#
# Paths are relative to examples/scenarios/ in the sources and to
# <docdir>/examples/scenarios/ in a kit.

set(FAULTHEX_SCENARIO_CONFIG_EXAMPLE serve-scenario.json)
set(FAULTHEX_SCENARIO_EXAMPLES
  market-buy-fill.json
  limit-sell-fill.json
  new-partial-filled.json
  partials-different-prices.json
  explicit-reject.json
  new-hold.json
  delayed-execution.json
  two-sequential-orders.json
  partial-then-venue-cancel.json
  cross-sequence.json
  fast-ci.json)
# The example the end-to-end check of an extracted kit runs.
set(FAULTHEX_SCENARIO_E2E_EXAMPLE new-partial-filled.json)
# The scenario reference, installed beside serve.md.
set(FAULTHEX_SCENARIO_DOC scenarios.md)
