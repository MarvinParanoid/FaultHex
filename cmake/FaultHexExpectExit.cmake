# Runs a command and asserts an EXACT exit code.
#
# CTest's WILL_FAIL accepts any nonzero status, which cannot distinguish a
# deliberate business FAIL (1) from a crash, a timeout, or an ERROR (2). Every
# FaultHex test that expects a nonzero status goes through this script instead.
#
# Usage:
#   cmake -DFAULTHEX_EXPECT_EXIT=<n> -DFAULTHEX_COMMAND=<cmd;arg;...> -P FaultHexExpectExit.cmake

if(NOT DEFINED FAULTHEX_EXPECT_EXIT)
  message(FATAL_ERROR "FAULTHEX_EXPECT_EXIT is required")
endif()
if(NOT DEFINED FAULTHEX_COMMAND)
  message(FATAL_ERROR "FAULTHEX_COMMAND is required")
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
