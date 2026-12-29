# cmake/FaultHexPackage.cmake refuses an executable or a tree that is not what
# the build produced.
#
# Each case is a small stand-in for the build directory: its cmake_install.cmake
# runs the real one and then damages the installed copy. The real build
# directory and the sources are only read.
cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/expect.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/FaultHexTextFile.cmake")
set(package_script "${CMAKE_CURRENT_LIST_DIR}/../../cmake/FaultHexPackage.cmake")
file(REMOVE_RECURSE "${WORK}")
set(zeros "0000000000000000000000000000000000000000")
set(suffix "")
if(CMAKE_HOST_WIN32)
  set(suffix ".exe")
endif()
set(exe "bin/faulthex${suffix}")

file(STRINGS "${BUILD_DIR}/BUILD-INFO.txt.in" version REGEX "^product_version: ")
string(REPLACE "product_version: " "" version "${version}")

set(count 0)
# stand_in(<out command prefix> <code run after the install>)
function(stand_in out damage)
  math(EXPR count "${count} + 1")
  set(count ${count} PARENT_SCOPE)
  set(dir "${WORK}/build ${count}")
  file(MAKE_DIRECTORY "${dir}/kit/top")
  foreach(name CMakeCache.txt BUILD-INFO.txt.in faulthex-executable.sha256 kit/top/README.md)
    file(COPY_FILE "${BUILD_DIR}/${name}" "${dir}/${name}")
  endforeach()
  file(WRITE "${dir}/cmake_install.cmake"
    "include(\"${BUILD_DIR}/cmake_install.cmake\")\nset(kit \"\${CMAKE_INSTALL_PREFIX}\")\n${damage}\n")
  set(stand_in_dir "${dir}" PARENT_SCOPE)
  set(${out} "${CMAKE_COMMAND}" "-DBUILD_DIR=${dir}" "-DOUTPUT_DIR=${WORK}/out" -DSOURCE_DATE_EPOCH=0 PARENT_SCOPE)
endfunction()

function(hash_output out)
  file(GLOB files "${WORK}/out/faulthex-*" "${WORK}/out/SHA256SUMS")
  set(sums "")
  foreach(file IN LISTS files)
    file(SHA256 "${file}" sum)
    list(APPEND sums "${file}=${sum}")
  endforeach()
  set(${out} "${sums}" PARENT_SCOPE)
endfunction()

# A good kit, twice: the same bytes on Linux. (A ZIP's metadata differ.)
stand_in(package "")
expect_ok("an undamaged build" ${package} -DSOURCE_REVISION=ctest -P "${package_script}")
hash_output(good)
list(LENGTH good files)
if(NOT files EQUAL 3)
  message(FATAL_ERROR "expected an archive and two checksum files: ${good}")
endif()
if(NOT CMAKE_HOST_WIN32)
  expect_ok("the same build again" ${package} -DSOURCE_REVISION=ctest -P "${package_script}")
  hash_output(again)
  if(NOT again STREQUAL good)
    message(FATAL_ERROR "packaging one build twice gave different archives:\n${good}\n${again}")
  endif()
endif()

# From here on nothing may change the three files.
macro(refuse_kit what said)
  expect_refused("${what}" "${said}" ${package} ${ARGN} -P "${package_script}")
  hash_output(now)
  if(NOT now STREQUAL good)
    message(FATAL_ERROR "${what}: the failed run changed the earlier archive")
  endif()
endmacro()

refuse_kit("an executable of another revision" "the executable was built from" -DSOURCE_REVISION=${zeros})
refuse_kit("a release without a revision" "a release needs -D SOURCE_REVISION" -DRELEASE=ON)
refuse_kit("a release of the test suite's kit" "a release needs -D SOURCE_REVISION" -DRELEASE=ON -DSOURCE_REVISION=ctest)
refuse_kit("a release of another commit" "cannot be made from" -DRELEASE=ON -DSOURCE_REVISION=${zeros})

stand_in(package "")
file(WRITE "${stand_in_dir}/faulthex-local-changes.txt" " M src/cli/main.cpp\n")
refuse_kit("a release from a build of changed sources" "was used while the sources had local changes"
  -DRELEASE=ON -DSOURCE_REVISION=${zeros})
expect_ok("a developer's kit from there" ${package} -DSOURCE_REVISION=ctest -P "${package_script}")
# That run succeeded, so it replaced the archive. A new ZIP has other metadata.
if(CMAKE_HOST_WIN32)
  hash_output(good)
endif()

stand_in(package "file(APPEND \"\${kit}/${exe}\" \"x\")")
refuse_kit("an executable changed after the build" "is not the executable this build linked" -DSOURCE_REVISION=ctest)
stand_in(package "file(REMOVE \"\${kit}/${exe}\")")
refuse_kit("no executable" "has no ${exe}" -DSOURCE_REVISION=ctest)
stand_in(package "file(REMOVE \"\${kit}/share/doc/faulthex/examples/scenarios/new-partial-filled.json\")")
refuse_kit("a missing example" "new-partial-filled.json" -DSOURCE_REVISION=ctest)
stand_in(package "file(REMOVE \"\${kit}/share/doc/faulthex/licenses/quickfix-LICENSE\")")
refuse_kit("a missing licence" "quickfix-LICENSE" -DSOURCE_REVISION=ctest)
stand_in(package "file(WRITE \"\${kit}/share/doc/faulthex/left-over.txt\" \"x\")")
refuse_kit("a file nobody listed" "left-over.txt" -DSOURCE_REVISION=ctest)

# A file that changes between the checks and the archive. The stand-in for GNU
# tar damages the staged copy first; the program still runs after that.
if(NOT CMAKE_HOST_WIN32)
  find_program(real_tar NAMES gtar tar REQUIRED)
  foreach(case "${exe}|is not the executable this build linked" "NOTICE|differ from the ones that were checked")
    string(REGEX MATCH "^(.*)\\|(.*)$" _ "${case}")
    set(name "${CMAKE_MATCH_1}")
    set(said "${CMAKE_MATCH_2}")
    stand_in(package "")
    file(WRITE "${stand_in_dir}/bin/gtar" "#!/bin/sh
if [ \"$1\" = --create ]; then
  for last; do :; done
  printf x >> \"$5/$last/${name}\"
fi
exec '${real_tar}' \"$@\"
")
    file(CHMOD "${stand_in_dir}/bin/gtar" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    list(PREPEND package "${CMAKE_COMMAND}" -E env "PATH=${stand_in_dir}/bin:$ENV{PATH}")
    refuse_kit("${name} changed while the archive was made" "${said}" -DSOURCE_REVISION=ctest)
  endforeach()
endif()

stand_in(package "")
file(REMOVE "${stand_in_dir}/faulthex-executable.sha256")
refuse_kit("a build that did not finish" "was not linked by this build" -DSOURCE_REVISION=ctest)

macro(edit_template from to)
  stand_in(package "")
  file(READ "${stand_in_dir}/BUILD-INFO.txt.in" text)
  string(REPLACE "${from}" "${to}" edited "${text}")
  if(edited STREQUAL text)
    message(FATAL_ERROR "the test changed nothing: ${from}")
  endif()
  faulthex_write_lf("${stand_in_dir}/BUILD-INFO.txt.in" "${edited}")
endmacro()
edit_template("source_revision: @FAULTHEX_PACKAGE_SOURCE_REVISION@" "source_revision: ${zeros}")
refuse_kit("a BUILD-INFO.txt with a revision written in" "does not describe this kit" -DSOURCE_REVISION=ctest)
edit_template("product_version: ${version}" "product_version: 9.8.7")
refuse_kit("another product version" "does not report 9.8.7" -DSOURCE_REVISION=ctest)
