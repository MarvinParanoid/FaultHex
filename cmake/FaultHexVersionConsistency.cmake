# The user documentation names the version the build produces.
#
#   cmake -DVERSION=<FAULTHEX_VERSION> -DSOURCE_DIR=<source tree> -P FaultHexVersionConsistency.cmake
#
# CHANGELOG.md has a section for it, and README.md and docs/quickstart.md,
# whose examples show `faulthex --version` and the kit's name, mention it.

foreach(var VERSION SOURCE_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

file(READ "${SOURCE_DIR}/CHANGELOG.md" changelog)
string(FIND "${changelog}" "\n## [${VERSION}]" at)
if(at EQUAL -1)
  message(FATAL_ERROR "CHANGELOG.md has no section '## [${VERSION}]'")
endif()

foreach(doc README.md docs/quickstart.md)
  file(READ "${SOURCE_DIR}/${doc}" text)
  string(FIND "${text}" "faulthex ${VERSION}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "${doc} does not show 'faulthex ${VERSION}'")
  endif()
  string(FIND "${text}" "faulthex-${VERSION}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "${doc} does not name the kit 'faulthex-${VERSION}'")
  endif()
endforeach()

message(STATUS "documentation names ${VERSION}")
