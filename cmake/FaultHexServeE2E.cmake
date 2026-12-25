# Runs `faulthex serve` as its own process, with the synthetic initiator in a
# second process reading serve's output through a pipe, and asserts both exit
# codes and the verdict in summary.json.
#
# Portable: execute_process runs the two COMMANDs concurrently with the first
# one's stdout piped into the second's stdin, on Windows as on Linux. No shell,
# no fork.
#
# Usage:
#   cmake -DFAULTHEX=<faulthex> -DDRIVER=<faulthex_serve_driver>
#         -DDICTIONARY=<FIX44.xml>
#         -DSCENARIO=<market|limit|second|refused|session-only|sequence-mismatch|
#                    session-only-mismatch|resend-first|scenario-partial-fill>
#         -DRUN_ROOT=<dir> -P FaultHexServeE2E.cmake
#
# Optional: -DOUT_MODE=relative runs serve from a working directory of its
# own (with a space in its name) and gives --config and --out relative to it.
# scenario-partial-fill needs -DSCENARIO_FILE=<new-partial-filled.json>: serve
# then runs the scenario profile with `--scenario` (M1.1).
#
# serve's expected exit code and verdict follow from the scenario: refused is
# FAIL (exit 1); sequence-mismatch, session-only-mismatch and resend-first
# are ERROR (exit 2); every other scenario PASS (exit 0). The driver must
# exit 0.

foreach(var FAULTHEX DRIVER DICTIONARY SCENARIO RUN_ROOT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

# The run directory has a space in its name on purpose: paths with spaces
# are part of the contract.
file(REMOVE_RECURSE "${RUN_ROOT}")
file(MAKE_DIRECTORY "${RUN_ROOT}")
set(config "${RUN_ROOT}/serve config.json")
set(run "${RUN_ROOT}/serve run")
set(work "${RUN_ROOT}/initiator")

set(config_args)
set(expected_codes "0;0")
set(expected_status "pass")
if(SCENARIO STREQUAL "session-only")
  set(config_args --session-only 2)
elseif(SCENARIO STREQUAL "refused")
  set(expected_codes "1;0")
  set(expected_status "fail")
elseif(SCENARIO STREQUAL "session-only-mismatch")
  set(config_args --session-only 2)
  set(expected_codes "2;0")
  set(expected_status "error")
elseif(SCENARIO STREQUAL "sequence-mismatch" OR SCENARIO STREQUAL "resend-first")
  set(expected_codes "2;0")
  set(expected_status "error")
endif()
set(scenario_args)
if(SCENARIO STREQUAL "scenario-partial-fill")
  if(NOT DEFINED SCENARIO_FILE)
    message(FATAL_ERROR "SCENARIO_FILE is required for scenario-partial-fill")
  endif()
  set(config_args --profile scenario)
  set(scenario_args --scenario "${SCENARIO_FILE}")
endif()

execute_process(COMMAND "${DRIVER}" config "${config}" ${config_args} RESULT_VARIABLE config_rc)
if(NOT config_rc STREQUAL "0")
  message(FATAL_ERROR "the driver could not write a configuration (${config_rc})")
endif()

set(serve_config "${config}")
set(serve_out "${run}")
set(serve_cwd "${RUN_ROOT}")
if(OUT_MODE STREQUAL "relative")
  set(serve_cwd "${RUN_ROOT}/serve cwd")
  file(MAKE_DIRECTORY "${serve_cwd}")
  set(serve_config "../serve config.json")
  set(serve_out "../serve run")
elseif(DEFINED OUT_MODE AND NOT OUT_MODE STREQUAL "absolute")
  message(FATAL_ERROR "OUT_MODE must be absolute or relative")
endif()

execute_process(
  COMMAND "${FAULTHEX}" serve --config "${serve_config}" ${scenario_args} --out "${serve_out}"
  COMMAND "${DRIVER}" drive --scenario "${SCENARIO}" --run "${run}" --work "${work}"
          --dictionary "${DICTIONARY}"
  RESULTS_VARIABLE exit_codes
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  WORKING_DIRECTORY "${serve_cwd}"
  TIMEOUT 180
)

message(STATUS "exit codes (serve;driver): ${exit_codes}")
if(NOT exit_codes STREQUAL expected_codes)
  message(STATUS "driver output:\n${out}")
  message(STATUS "stderr:\n${err}")
  message(FATAL_ERROR "expected exit codes ${expected_codes} (serve ${expected_status}; driver checks held), got ${exit_codes}")
endif()

# The driver's own verdict, besides its exit code: it prints every check
# that failed, and DRIVER PASS only when none did.
if(NOT out MATCHES "(^|\n)DRIVER PASS\r?(\n|$)")
  message(STATUS "driver output:\n${out}")
  message(FATAL_ERROR "the driver did not report DRIVER PASS")
endif()
string(REGEX MATCHALL "serve\\| [^\n]*" transcript "${out}")
list(LENGTH transcript transcript_lines)
message(STATUS "driver: DRIVER PASS; serve printed ${transcript_lines} lines")

file(READ "${run}/summary.json" summary_text)
string(JSON status GET "${summary_text}" "status")
string(JSON external GET "${summary_text}" "external_business" "status")
if(NOT status STREQUAL expected_status OR NOT external STREQUAL "not_evaluated")
  message(FATAL_ERROR "summary.json says status '${status}', external_business '${external}'")
endif()

# Every documented artifact is where --out said, whichever way it was given.
foreach(artifact config.json manifest.json events.jsonl summary.json quickfix)
  if(NOT EXISTS "${run}/${artifact}")
    message(FATAL_ERROR "no ${artifact} in ${run}")
  endif()
endforeach()
