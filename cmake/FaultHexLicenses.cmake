# Licence texts of the third-party code that ends up inside the faulthex
# binary, installed with it (share/doc/faulthex/licenses).
#
# Every text is taken from the pinned upstream sources at configure time,
# unchanged: three are licence files of their own, and two are notices that
# upstream keeps only inside source files of the QuickFIX tree, which
# compiles them into its library:
#
#   pugixml          src/C++/pugixml.hpp, the notice at the end of the file
#                    (QuickFIX compiles pugixml.cpp)
#   double-conversion src/C++/double-conversion/bignum.cc, the leading comment
#                    (QuickFIX's FieldConvertors.cpp #includes the .cc files)
#
# Those two are copied as the lines appear in the file, comment markers
# included. THIRD_PARTY_NOTICES.md lists every component and where its text
# is. Catch2 is test-only, never part of the binary, and is not installed.

include(FaultHexTextFile)

# The notice starts at the line matching first_line_regex and ends with the
# first occurrence of last_text after it (both included). The file is read
# whole: file(STRINGS) would merge lines at unbalanced brackets.
function(faulthex_extract_notice source first_line_regex last_text destination)
  if(NOT EXISTS "${source}")
    message(FATAL_ERROR "licence notice source not found: ${source}")
  endif()
  file(READ "${source}" content)
  string(PREPEND content "\n") # so that a notice on the first line matches too
  string(REGEX MATCH "\n(${first_line_regex})\n" first_line "${content}")
  if(first_line STREQUAL "")
    message(FATAL_ERROR "no licence notice matching '${first_line_regex}' in ${source}")
  endif()
  string(FIND "${content}" "${first_line}" begin)
  math(EXPR begin "${begin} + 1")
  string(SUBSTRING "${content}" ${begin} -1 rest)
  string(FIND "${rest}" "${last_text}" length)
  if(length EQUAL -1)
    message(FATAL_ERROR "licence notice in ${source} does not end with '${last_text}'")
  endif()
  string(LENGTH "${last_text}" last_length)
  math(EXPR length "${length} + ${last_length}")
  string(SUBSTRING "${rest}" 0 ${length} notice)
  faulthex_write_lf("${destination}" "${notice}")
endfunction()

set(FAULTHEX_LICENSE_DIR "${CMAKE_BINARY_DIR}/licenses")
file(MAKE_DIRECTORY "${FAULTHEX_LICENSE_DIR}")
faulthex_extract_notice("${quickfix_SOURCE_DIR}/src/C++/pugixml.hpp"
  " \\* Copyright \\(c\\) [0-9-]+ Arseny Kapoulkine" "\n */\n"
  "${FAULTHEX_LICENSE_DIR}/pugixml-LICENSE.txt")
faulthex_extract_notice("${quickfix_SOURCE_DIR}/src/C++/double-conversion/bignum.cc"
  "// Copyright [0-9]+ the V8 project authors[^\n]*" "SUCH DAMAGE.\n"
  "${FAULTHEX_LICENSE_DIR}/double-conversion-LICENSE.txt")

set(_fh_licenses_dest "${CMAKE_INSTALL_DOCDIR}/licenses")
install(FILES "${quickfix_SOURCE_DIR}/LICENSE"
  DESTINATION "${_fh_licenses_dest}" RENAME quickfix-LICENSE COMPONENT faulthex)
install(FILES "${asio_SOURCE_DIR}/LICENSE_1_0.txt"
  DESTINATION "${_fh_licenses_dest}" RENAME asio-LICENSE_1_0.txt COMPONENT faulthex)
install(FILES "${asio_SOURCE_DIR}/COPYING"
  DESTINATION "${_fh_licenses_dest}" RENAME asio-COPYING COMPONENT faulthex)
install(FILES "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT"
  DESTINATION "${_fh_licenses_dest}" RENAME nlohmann_json-LICENSE.MIT COMPONENT faulthex)
install(FILES "${FAULTHEX_LICENSE_DIR}/pugixml-LICENSE.txt" "${FAULTHEX_LICENSE_DIR}/double-conversion-LICENSE.txt"
  DESTINATION "${_fh_licenses_dest}" COMPONENT faulthex)
