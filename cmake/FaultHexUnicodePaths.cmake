# The installed kit with Unicode in every path a user chooses: the kit's own
# directory, the working directory, --out given absolute and relative. The
# names mix Latin, Cyrillic and CJK, and one has a character outside the BMP,
# so no single legacy Windows code page holds them all.
#
#   * --version exits 0 and names the kit's own dictionary, spelled exactly;
#   * a baseline demo passes with an absolute and with a relative --out, and
#     its evidence is where it was asked to be, under the very same name;
#   * "Müller" and "Muller" stay two directories with a run each: a lossy
#     conversion would make them one, and the second run would be refused;
#   * a kit without its dictionary is refused with exit 2, and the sentence
#     names the missing file as it is on disk;
#   * on Windows the executable carries activeCodePage UTF-8. A Windows host
#     already on UTF-8 runs every check above with or without it, so the
#     resource is what keeps the test meaningful there.
#
# Usage:
#   cmake -DKIT=<staged prefix> -DWORK=<scratch dir> -DBINDIR=<bin>
#         -DDATADIR=<share> -DEXE_SUFFIX=<.exe or empty> -P FaultHexUnicodePaths.cmake

foreach(var KIT WORK BINDIR DATADIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
set(kit "${WORK}/Müller Тест 東京 😀/faulthex kit")
set(broken "${WORK}/Łódź 取引テスト/faulthex kit")
set(cwd "${WORK}/Тестирование FIX")
set(runs "${WORK}/runs Straße 東京")
file(MAKE_DIRECTORY "${kit}" "${broken}" "${cwd}" "${runs}")
file(COPY "${KIT}/" DESTINATION "${kit}")
file(COPY "${KIT}/" DESTINATION "${broken}")
file(REMOVE "${broken}/${DATADIR}/faulthex/FIX44.xml")

function(kit_run exe out_rc out_stdout out_stderr)
  execute_process(COMMAND "${exe}" ${ARGN}
                  WORKING_DIRECTORY "${cwd}"
                  RESULT_VARIABLE rc OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
                  ENCODING UTF-8)
  set(${out_rc} "${rc}" PARENT_SCOPE)
  set(${out_stdout} "${stdout}" PARENT_SCOPE)
  set(${out_stderr} "${stderr}" PARENT_SCOPE)
endfunction()

function(expect_entries dir)
  file(GLOB entries RELATIVE "${dir}" "${dir}/*")
  list(SORT entries)
  set(expected ${ARGN})
  list(SORT expected)
  if(NOT entries STREQUAL expected)
    message(FATAL_ERROR "${dir} holds [${entries}], expected [${expected}]")
  endif()
endfunction()

set(exe "${kit}/${BINDIR}/faulthex${EXE_SUFFIX}")

if(EXE_SUFFIX STREQUAL ".exe")
  file(STRINGS "${exe}" code_page REGEX "<activeCodePage[^>]*>UTF-8</activeCodePage>")
  if(code_page STREQUAL "")
    message(FATAL_ERROR "${exe} carries no activeCodePage UTF-8 manifest")
  endif()
endif()

kit_run("${exe}" rc version err --version)
if(NOT rc STREQUAL "0")
  message(FATAL_ERROR "--version from ${kit} exited ${rc}\n${version}\n${err}")
endif()
file(TO_CMAKE_PATH "${version}" version_cmake)
string(REGEX MATCH "FIX44 dict +([^\n]*)" _ "${version_cmake}")
string(STRIP "${CMAKE_MATCH_1}" used)
if(NOT used STREQUAL "${kit}/${DATADIR}/faulthex/FIX44.xml")
  message(FATAL_ERROR "--version names '${used}', not ${kit}/${DATADIR}/faulthex/FIX44.xml")
endif()

function(expect_demo_pass out where)
  kit_run("${exe}" rc stdout err demo baseline --out "${out}")
  if(NOT rc STREQUAL "0")
    message(FATAL_ERROR "demo baseline --out ${out} exited ${rc}\n${stdout}\n${err}")
  endif()
  if(NOT EXISTS "${where}/summary.json" OR NOT EXISTS "${where}/manifest.json")
    message(FATAL_ERROR "demo baseline --out ${out}: no summary.json and manifest.json in ${where}")
  endif()
  file(READ "${where}/summary.json" summary)
  string(JSON status GET "${summary}" status)
  if(NOT status STREQUAL "pass")
    message(FATAL_ERROR "demo baseline --out ${out}: summary.json status is ${status}")
  endif()
  file(READ "${where}/manifest.json" manifest)
  string(JSON artifacts GET "${manifest}" artifacts)
  file(TO_CMAKE_PATH "${artifacts}" artifacts)
  if(NOT artifacts STREQUAL out)
    message(FATAL_ERROR "manifest.json names the run directory '${artifacts}', not '${out}'")
  endif()
endfunction()

expect_demo_pass("${runs}/Müller" "${runs}/Müller")
expect_demo_pass("${runs}/Muller" "${runs}/Muller")
expect_entries("${runs}" "Muller" "Müller")
expect_demo_pass("Ελληνικά 😀" "${cwd}/Ελληνικά 😀")
expect_entries("${cwd}" "Ελληνικά 😀")

set(missing "${broken}/${DATADIR}/faulthex/FIX44.xml")
kit_run("${broken}/${BINDIR}/faulthex${EXE_SUFFIX}" rc stdout err demo baseline --out "${runs}/never written")
if(NOT rc STREQUAL "2")
  message(FATAL_ERROR "kit without a dictionary: demo exited ${rc}, expected 2\n${stdout}\n${err}")
endif()
file(TO_CMAKE_PATH "${err}" err_cmake)
string(FIND "${err_cmake}" "${missing}" named)
if(named EQUAL -1)
  message(FATAL_ERROR "kit without a dictionary: the refusal does not name ${missing}\n${err}")
endif()
expect_entries("${runs}" "Muller" "Müller")

message(STATUS "Unicode paths verified in ${WORK}")
