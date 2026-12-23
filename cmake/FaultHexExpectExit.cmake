# Runs a command and asserts an EXACT exit code.
#
# CTest's WILL_FAIL accepts any nonzero status, which cannot distinguish a
# deliberate business FAIL (1) from a crash, a timeout, or an ERROR (2). Every
# FaultHex test that expects a nonzero status goes through this script instead.
#
# Usage:
#   cmake -DFAULTHEX_EXPECT_EXIT=<n> -DFAULTHEX_COMMAND=<cmd;arg;...> -P FaultHexExpectExit.cmake
#
# Optional, checked in addition to the exit code, never instead of it:
#   FAULTHEX_EXPECT_STATUS  the status summary.json in FAULTHEX_CLEAN_DIR must state
#   FAULTHEX_EXPECT_OUTPUT  a regular expression stdout or stderr must match

if(NOT DEFINED FAULTHEX_EXPECT_EXIT)
  message(FATAL_ERROR "FAULTHEX_EXPECT_EXIT is required")
endif()
if(NOT DEFINED FAULTHEX_COMMAND)
  message(FATAL_ERROR "FAULTHEX_COMMAND is required")
endif()

# A demo run refuses to reuse a non-empty directory, which is right for a real
# run and wrong for a test that reruns. Removing it here, before the command,
# keeps that refusal intact in the product.
if(DEFINED FAULTHEX_CLEAN_DIR)
  file(REMOVE_RECURSE "${FAULTHEX_CLEAN_DIR}")
endif()

execute_process(
  COMMAND ${FAULTHEX_COMMAND}
  RESULT_VARIABLE actual
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
)

if(NOT actual STREQUAL FAULTHEX_EXPECT_EXIT)
  message(STATUS "stdout:\n${out}")
  message(STATUS "stderr:\n${err}")
  message(FATAL_ERROR "expected exit ${FAULTHEX_EXPECT_EXIT}, got ${actual} from: ${FAULTHEX_COMMAND}")
endif()

# The exit code and the artifact must be the same verdict. Checking only the
# code would let a run report PASS in the terminal and something else on disk.
if(DEFINED FAULTHEX_EXPECT_STATUS)
  set(summary "${FAULTHEX_CLEAN_DIR}/summary.json")
  if(NOT EXISTS "${summary}")
    message(STATUS "stdout:\n${out}")
    message(FATAL_ERROR "no summary.json was written to ${FAULTHEX_CLEAN_DIR}")
  endif()
  file(READ "${summary}" summary_text)
  string(JSON status GET "${summary_text}" "status")
  if(NOT status STREQUAL FAULTHEX_EXPECT_STATUS)
    message(FATAL_ERROR "summary.json says '${status}', expected '${FAULTHEX_EXPECT_STATUS}'")
  endif()
endif()

# What the user was told, where the exit code alone cannot say which refusal
# it was (every usage and configuration error is 64).
if(DEFINED FAULTHEX_EXPECT_OUTPUT)
  if(NOT "${out}${err}" MATCHES "${FAULTHEX_EXPECT_OUTPUT}")
    message(STATUS "stdout:\n${out}")
    message(STATUS "stderr:\n${err}")
    message(FATAL_ERROR "the output does not match '${FAULTHEX_EXPECT_OUTPUT}'")
  endif()
endif()
