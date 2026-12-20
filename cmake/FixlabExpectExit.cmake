# Runs a command and asserts an EXACT exit code.
#
# CTest's WILL_FAIL accepts any nonzero status, which cannot distinguish a
# deliberate business FAIL (1) from a crash, a timeout, or an ERROR (2). Every
# FIXLab test that expects a nonzero status goes through this script instead.
#
# Usage:
#   cmake -DFIXLAB_EXPECT_EXIT=<n> -DFIXLAB_COMMAND=<cmd;arg;...> -P FixlabExpectExit.cmake

if(NOT DEFINED FIXLAB_EXPECT_EXIT)
  message(FATAL_ERROR "FIXLAB_EXPECT_EXIT is required")
endif()
if(NOT DEFINED FIXLAB_COMMAND)
  message(FATAL_ERROR "FIXLAB_COMMAND is required")
endif()

execute_process(
  COMMAND ${FIXLAB_COMMAND}
  RESULT_VARIABLE actual
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
)

if(NOT actual STREQUAL FIXLAB_EXPECT_EXIT)
  message(STATUS "stdout:\n${out}")
  message(STATUS "stderr:\n${err}")
  message(FATAL_ERROR "expected exit ${FIXLAB_EXPECT_EXIT}, got ${actual} from: ${FIXLAB_COMMAND}")
endif()
