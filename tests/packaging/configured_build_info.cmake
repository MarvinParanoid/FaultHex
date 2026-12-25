# The BUILD-INFO.txt a kit of this configuration would get, checked.
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/FaultHexBuildInfoCheck.cmake")
set(FAULTHEX_PACKAGE_SOURCE_REVISION ctest)
set(FAULTHEX_PACKAGE_SOURCE_DATE_EPOCH 0)
configure_file("${TEMPLATE}" "${WORK}/BUILD-INFO.txt" @ONLY NEWLINE_STYLE LF)
faulthex_check_build_info("${WORK}/BUILD-INFO.txt" "${DICTIONARY}")
file(READ "${WORK}/BUILD-INFO.txt" text)
message(STATUS "BUILD-INFO.txt:\n${text}")
