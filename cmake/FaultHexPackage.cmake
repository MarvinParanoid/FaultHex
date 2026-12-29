# Builds a FaultHex distribution kit from a configured and built Release tree.
#
#   cmake -D BUILD_DIR=build/gcc-release -P cmake/FaultHexPackage.cmake
#
# Optional:
#   -D OUTPUT_DIR=<dir>         where the archive goes (default: <BUILD_DIR>/dist)
#   -D FORMAT=tar.gz|zip        default: zip on Windows, tar.gz elsewhere
#   -D SOURCE_REVISION=<commit> the revision this kit has to have. Packaging
#                               stops if the executable has another one
#   -D RELEASE=ON               an archive for publication. Needs SOURCE_REVISION
#                               as a full commit id, a checkout of exactly that
#                               commit without local changes, and a build
#                               directory that was never used with any
#   -D SOURCE_DATE_EPOCH=<n>    timestamp of every archive entry; default: the
#                               SOURCE_DATE_EPOCH environment variable, else the
#                               commit time. A release always has the commit time
#
# The revision in BUILD-INFO.txt is the one the executable itself reports. It
# is compared with the source tree, so an executable built before the last
# commit or checkout is refused. SOURCE_REVISION=ctest makes the kit of the
# test suite, which skips that comparison and says `ctest` in BUILD-INFO.txt.
#
# Steps, each one fatal on failure:
#   1. install the faulthex component into a fresh staging directory, and check
#      that its executable is the one this build linked, from this revision
#   2. add README.md, LICENSE, NOTICE, THIRD_PARTY_NOTICES.md and BUILD-INFO.txt
#      at the top of the kit
#   3. check the kit holds exactly the expected files, that its text files have
#      LF line endings and no broken local link, that BUILD-INFO.txt is
#      complete, that no file names the source, build or staging directory, and
#      that the staged executable reports the product version and the compiler
#      of BUILD-INFO.txt, and finds its dictionary
#   4. archive the kit with sorted entries, a fixed timestamp and no owner names
#   5. write <archive>.sha256, and SHA256SUMS with the same line, for this
#      archive alone. The SHA256SUMS of a release, for both platforms, is made
#      by cmake/FaultHexReleaseChecksums.cmake
#   6. extract the archive into a fresh directory, check that it has the same files
#      with the same contents, the executable being the one of step 1, and run
#      `faulthex --version` and `faulthex demo baseline` from there
#   7. move the archive and its checksums to OUTPUT_DIR. A run that failed
#      earlier leaves OUTPUT_DIR as it was, apart from its work directory
#
# The tar.gz form needs GNU tar and gzip (stable order, numeric owner 0, no
# gzip timestamp). The zip form uses `cmake -E tar`, whose zip entries carry
# no owner names.

cmake_minimum_required(VERSION 3.28)
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexBuildInfoCheck.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexChecksums.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexKitDocs.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexSourceRevision.cmake")

if(NOT BUILD_DIR)
  message(FATAL_ERROR "usage: cmake -D BUILD_DIR=<configured Release build> -P cmake/FaultHexPackage.cmake")
endif()
get_filename_component(BUILD_DIR "${BUILD_DIR}" ABSOLUTE)
get_filename_component(SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT EXISTS "${BUILD_DIR}/CMakeCache.txt")
  message(FATAL_ERROR "${BUILD_DIR} is not a configured build directory")
endif()
if(NOT OUTPUT_DIR)
  set(OUTPUT_DIR "${BUILD_DIR}/dist")
endif()
get_filename_component(OUTPUT_DIR "${OUTPUT_DIR}" ABSOLUTE)
if(NOT FORMAT)
  if(CMAKE_HOST_WIN32)
    set(FORMAT zip)
  else()
    set(FORMAT tar.gz)
  endif()
endif()
if(NOT FORMAT MATCHES "^(tar\\.gz|zip)$")
  message(FATAL_ERROR "FORMAT must be tar.gz or zip, not '${FORMAT}'")
endif()

function(fail)
  string(JOIN "" text ${ARGN})
  message(FATAL_ERROR "packaging: ${text}")
endfunction()

# The build must be the product configuration, not a test or debug one.
load_cache("${BUILD_DIR}" READ_WITH_PREFIX cache_ CMAKE_BUILD_TYPE CMAKE_HOME_DIRECTORY)
if(NOT cache_CMAKE_BUILD_TYPE STREQUAL "Release")
  fail("${BUILD_DIR} is a '${cache_CMAKE_BUILD_TYPE}' build; a kit is made from a Release build")
endif()
file(TO_CMAKE_PATH "${cache_CMAKE_HOME_DIRECTORY}" configured_source)
set(source_as_given "${SOURCE_DIR}")
if(CMAKE_HOST_WIN32) # drive letters and paths compare without case there
  string(TOLOWER "${configured_source}" configured_source)
  string(TOLOWER "${source_as_given}" source_as_given)
endif()
if(NOT configured_source STREQUAL source_as_given)
  fail("${BUILD_DIR} was configured from ${configured_source}, not from ${SOURCE_DIR}")
endif()
set(build_info_template "${BUILD_DIR}/BUILD-INFO.txt.in")
if(NOT EXISTS "${build_info_template}")
  fail("${build_info_template} is missing; configure the build again")
endif()
file(STRINGS "${build_info_template}" template_lines)
foreach(key product_version target_os target_arch)
  set(line ${template_lines})
  list(FILTER line INCLUDE REGEX "^${key}: ")
  string(REGEX REPLACE "^${key}: " "" ${key} "${line}")
  if(NOT ${key} MATCHES "^[A-Za-z0-9._-]+$")
    fail("${build_info_template} has no usable ${key}: '${${key}}'")
  endif()
endforeach()

# The revision of the source tree now. The executable's own is read below.
faulthex_source_revision(tree_revision "${SOURCE_DIR}")
if(tree_revision STREQUAL "unknown")
  set(have_git FALSE)
else()
  set(have_git TRUE)
  find_program(GIT_EXECUTABLE git REQUIRED)
endif()
if(RELEASE)
  faulthex_is_commit(is_commit "${SOURCE_REVISION}")
  if(NOT is_commit)
    fail("a release needs -D SOURCE_REVISION=<full commit id>, not '${SOURCE_REVISION}'")
  endif()
  if(EXISTS "${BUILD_DIR}/${FAULTHEX_LOCAL_CHANGES_NOTE}")
    file(READ "${BUILD_DIR}/${FAULTHEX_LOCAL_CHANGES_NOTE}" changes)
    fail("${BUILD_DIR} was used while the sources had local changes; make the release in a new build directory\n${changes}")
  endif()
  if(NOT tree_revision STREQUAL SOURCE_REVISION)
    fail("a release of ${SOURCE_REVISION} cannot be made from ${tree_revision}")
  endif()
  faulthex_local_changes(changes "${SOURCE_DIR}")
  if(NOT changes STREQUAL "")
    fail("a release cannot be made with files that are not in the commit\n${changes}")
  endif()
endif()

# The timestamp: from the arguments, else the commit's.
if(RELEASE)
  unset(SOURCE_DATE_EPOCH)
  unset(SOURCE_DATE_EPOCH CACHE)
elseif(NOT DEFINED SOURCE_DATE_EPOCH AND DEFINED ENV{SOURCE_DATE_EPOCH})
  set(SOURCE_DATE_EPOCH "$ENV{SOURCE_DATE_EPOCH}")
endif()
if(NOT DEFINED SOURCE_DATE_EPOCH)
  if(NOT have_git)
    fail("no git checkout to take the timestamp from; pass -D SOURCE_DATE_EPOCH=<seconds>")
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" log -1 --format=%ct
    OUTPUT_VARIABLE SOURCE_DATE_EPOCH OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    fail("git log failed in ${SOURCE_DIR}")
  endif()
endif()
if(NOT SOURCE_DATE_EPOCH MATCHES "^[0-9]+$")
  fail("SOURCE_DATE_EPOCH must be a number of seconds, not '${SOURCE_DATE_EPOCH}'")
endif()

set(kit_name "faulthex-${product_version}")
set(archive_name "${kit_name}-${target_os}-${target_arch}.${FORMAT}")
set(work "${OUTPUT_DIR}/work/${target_os}-${target_arch}")
set(stage "${work}/stage")
set(kit "${stage}/${kit_name}")
# The archive stays in the work directory until every check has passed. A
# failed run leaves what is in OUTPUT_DIR as it was.
set(made "${work}/made")
set(archive "${made}/${archive_name}")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${stage}" "${made}")

# 1. Install.
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config Release
    --component faulthex --prefix "${kit}"
  OUTPUT_VARIABLE install_out ERROR_VARIABLE install_out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  fail("cmake --install failed:\n${install_out}")
endif()

# The executable: the one linked last in this build directory, built from the
# revision the source tree has now.
if(target_os STREQUAL "windows")
  set(exe "bin/faulthex.exe")
else()
  set(exe "bin/faulthex")
endif()
if(NOT EXISTS "${kit}/${exe}")
  fail("the installed tree has no ${exe}")
endif()
set(record "${BUILD_DIR}/faulthex-executable.sha256")
if(NOT EXISTS "${record}")
  fail("${record} is missing: the executable was not linked by this build; build again")
endif()
file(STRINGS "${record}" linked_sha256)
file(SHA256 "${kit}/${exe}" exe_sha256)
if(NOT exe_sha256 STREQUAL linked_sha256)
  fail("${exe} is not the executable this build linked\n  linked:   ${linked_sha256}\n  packaged: ${exe_sha256}")
endif()
execute_process(COMMAND "${kit}/${exe}" --version OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0 OR NOT out MATCHES "\n  revision +([^ \n]+)\n")
  fail("faulthex --version (${rc}) names no revision: ${out}${err}")
endif()
set(exe_revision "${CMAKE_MATCH_1}")
if(SOURCE_REVISION STREQUAL "ctest")
  set(revision ctest)
else()
  if(have_git AND NOT exe_revision STREQUAL tree_revision)
    fail("the executable was built from ${exe_revision}, but the source tree is ${tree_revision}; build again")
  endif()
  if(DEFINED SOURCE_REVISION AND NOT exe_revision STREQUAL SOURCE_REVISION)
    fail("the executable was built from ${exe_revision}, not from ${SOURCE_REVISION}")
  endif()
  set(revision "${exe_revision}")
endif()

# 2. Top-level files.
set(doc "${kit}/share/doc/faulthex")
file(COPY_FILE "${BUILD_DIR}/kit/top/README.md" "${kit}/README.md")
foreach(name LICENSE NOTICE THIRD_PARTY_NOTICES.md)
  file(COPY_FILE "${doc}/${name}" "${kit}/${name}")
endforeach()
# Links to pages that are only in the repository lead to this revision, not to
# a branch that moves on.
faulthex_is_commit(is_commit "${revision}")
if(is_commit)
  file(GLOB pages "${kit}/*.md" "${doc}/*.md")
  foreach(page IN LISTS pages)
    file(READ "${page}" text)
    string(REGEX REPLACE "(github\\.com/MarvinParanoid/FaultHex/(blob|tree))/main/" "\\1/${revision}/" pinned "${text}")
    if(NOT pinned STREQUAL text)
      faulthex_write_lf("${page}" "${pinned}")
    endif()
  endforeach()
endif()
set(FAULTHEX_PACKAGE_SOURCE_REVISION "${revision}")
set(FAULTHEX_PACKAGE_EXECUTABLE "${exe} (sha256 ${exe_sha256})")
set(FAULTHEX_PACKAGE_SOURCE_DATE_EPOCH "${SOURCE_DATE_EPOCH}")
configure_file("${build_info_template}" "${kit}/BUILD-INFO.txt" @ONLY NEWLINE_STYLE LF)

# 3. Contents.
set(expected
  "${exe}"
  BUILD-INFO.txt LICENSE NOTICE README.md THIRD_PARTY_NOTICES.md
  share/faulthex/FIX44.xml
  share/doc/faulthex/LICENSE
  share/doc/faulthex/NOTICE
  share/doc/faulthex/README.md
  share/doc/faulthex/THIRD_PARTY_NOTICES.md
  share/doc/faulthex/order-model.md
  share/doc/faulthex/quickstart.md
  share/doc/faulthex/serve.md
  share/doc/faulthex/examples/serve/new-then-fill.json
  share/doc/faulthex/examples/serve/session-only.json
  share/doc/faulthex/licenses/asio-COPYING
  share/doc/faulthex/licenses/asio-LICENSE_1_0.txt
  share/doc/faulthex/licenses/double-conversion-LICENSE.txt
  share/doc/faulthex/licenses/nlohmann_json-LICENSE.MIT
  share/doc/faulthex/licenses/pugixml-LICENSE.txt
  share/doc/faulthex/licenses/quickfix-LICENSE
  share/doc/faulthex/quickfix-patches/README.md
  share/doc/faulthex/quickfix-patches/SHA256SUMS
  share/doc/faulthex/quickfix-patches/series)
file(GLOB patches RELATIVE "${SOURCE_DIR}/cmake/patches/quickfix" "${SOURCE_DIR}/cmake/patches/quickfix/*.patch")
foreach(patch IN LISTS patches)
  list(APPEND expected "share/doc/faulthex/quickfix-patches/${patch}")
endforeach()
# The scenario profile's reference and examples (M1.1, F-M24), from one list.
include("${CMAKE_CURRENT_LIST_DIR}/FaultHexScenarioExamples.cmake")
list(APPEND expected "share/doc/faulthex/${FAULTHEX_SCENARIO_DOC}"
  "share/doc/faulthex/examples/scenarios/${FAULTHEX_SCENARIO_CONFIG_EXAMPLE}")
foreach(example IN LISTS FAULTHEX_SCENARIO_EXAMPLES)
  list(APPEND expected "share/doc/faulthex/examples/scenarios/${example}")
endforeach()
list(SORT expected)

file(GLOB_RECURSE staged LIST_DIRECTORIES false RELATIVE "${kit}" "${kit}/*")
list(SORT staged)
if(NOT staged STREQUAL expected)
  set(extra ${staged})
  list(REMOVE_ITEM extra ${expected})
  set(missing ${expected})
  list(REMOVE_ITEM missing ${staged})
  string(REPLACE ";" "\n  " extra "${extra}")
  string(REPLACE ";" "\n  " missing "${missing}")
  fail("the kit does not hold the expected files\nunexpected:\n  ${extra}\nmissing:\n  ${missing}")
endif()
file(GLOB_RECURSE links LIST_DIRECTORIES true "${kit}/*")
foreach(entry IN LISTS links)
  if(IS_SYMLINK "${entry}")
    fail("the kit holds a symbolic link: ${entry}")
  endif()
endforeach()

faulthex_check_kit_docs("${kit}")
faulthex_check_build_info("${kit}/BUILD-INFO.txt" "${kit}/share/faulthex/FIX44.xml")
# The template lies in the build directory, where it can be edited.
if(NOT build_info_source_revision STREQUAL revision OR NOT build_info_product_version STREQUAL product_version
   OR NOT build_info_executable STREQUAL "${exe} (sha256 ${exe_sha256})")
  fail("BUILD-INFO.txt does not describe this kit; configure the build again")
endif()

# No file may name a directory of this machine.
set(local_dirs "${SOURCE_DIR}" "${BUILD_DIR}" "${OUTPUT_DIR}")
if(DEFINED ENV{HOME} AND NOT "$ENV{HOME}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{HOME}" home)
  list(APPEND local_dirs "${home}")
endif()
if(DEFINED ENV{USERPROFILE} AND NOT "$ENV{USERPROFILE}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{USERPROFILE}" profile)
  list(APPEND local_dirs "${profile}")
endif()
foreach(file IN LISTS staged)
  file(READ "${kit}/${file}" content HEX)
  foreach(dir IN LISTS local_dirs)
    file(TO_NATIVE_PATH "${dir}" native)
    foreach(form IN ITEMS "${dir}" "${native}")
      string(HEX "${form}" form_hex)
      string(FIND "${content}" "${form_hex}" at)
      # A hex offset must be even to be a byte boundary; an odd hit is a
      # coincidence of nibbles, so look again past it.
      while(NOT at EQUAL -1)
        math(EXPR odd "${at} % 2")
        if(odd EQUAL 0)
          fail("${file} names a directory of the build machine: ${form}")
        endif()
        math(EXPR next "${at} + 1")
        string(SUBSTRING "${content}" ${next} -1 rest)
        string(FIND "${rest}" "${form_hex}" at_rest)
        if(at_rest EQUAL -1)
          set(at -1)
        else()
          math(EXPR at "${next} + ${at_rest}")
        endif()
      endwhile()
    endforeach()
  endforeach()
endforeach()

function(check_version kit_dir where)
  execute_process(COMMAND "${kit_dir}/${exe}" --version
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    fail("${where}: faulthex --version exited with ${rc}: ${err}")
  endif()
  if(NOT out MATCHES "^faulthex ${product_version_regex}\n")
    fail("${where}: faulthex --version does not report ${product_version}:\n${out}")
  endif()
  # BUILD-INFO.txt comes from the last configure, the executable from the last
  # build: a kit whose two halves name different compilers is refused.
  string(REGEX MATCH "\n  build +([^\n]+)" _ "${out}")
  if(NOT CMAKE_MATCH_1 STREQUAL "${build_info_build_type} (${build_info_compiler} ${build_info_compiler_version})")
    fail("${where}: faulthex was built as '${CMAKE_MATCH_1}', BUILD-INFO.txt says "
      "'${build_info_build_type} (${build_info_compiler} ${build_info_compiler_version})'; build again")
  endif()
  if(out MATCHES "\\(missing\\)")
    fail("${where}: faulthex does not find its dictionary:\n${out}")
  endif()
  string(REGEX MATCH "FIX44 dict +([^\n]+)" _ "${out}")
  file(TO_CMAKE_PATH "${CMAKE_MATCH_1}" dict)
  if(NOT dict STREQUAL "${kit_dir}/share/faulthex/FIX44.xml")
    fail("${where}: faulthex reads the dictionary from ${dict}, not from the kit")
  endif()
endfunction()
string(REPLACE "." "\\." product_version_regex "${product_version}")
check_version("${kit}" "staged kit")

# Every file as it has just been checked, for the comparison in step 6.
function(hash_files out dir)
  set(sums "")
  foreach(file IN LISTS ARGN)
    file(SHA256 "${dir}/${file}" sum)
    list(APPEND sums "${sum}  ${file}")
  endforeach()
  set(${out} "${sums}" PARENT_SCOPE)
endfunction()
hash_files(staged_sums "${kit}" ${staged})

# 4. Archive.
if(FORMAT STREQUAL "tar.gz")
  find_program(TAR_EXECUTABLE NAMES gtar tar)
  find_program(GZIP_EXECUTABLE gzip)
  if(NOT TAR_EXECUTABLE OR NOT GZIP_EXECUTABLE)
    fail("the tar.gz form needs GNU tar and gzip")
  endif()
  execute_process(COMMAND "${TAR_EXECUTABLE}" --version OUTPUT_VARIABLE tar_version)
  if(NOT tar_version MATCHES "GNU tar")
    fail("${TAR_EXECUTABLE} is not GNU tar")
  endif()
  string(REGEX REPLACE "\\.gz$" "" tar_file "${archive}")
  execute_process(
    COMMAND "${TAR_EXECUTABLE}" --create --file "${tar_file}" --directory "${stage}"
      --sort=name --format=pax
      --pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime
      --mtime=@${SOURCE_DATE_EPOCH} --owner=0 --group=0 --numeric-owner
      --mode=u+rwX,go+rX,go-w
      "${kit_name}"
    RESULT_VARIABLE rc ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    fail("tar failed: ${err}")
  endif()
  execute_process(COMMAND "${GZIP_EXECUTABLE}" -9 -n -f "${tar_file}" RESULT_VARIABLE rc ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    fail("gzip failed: ${err}")
  endif()
else()
  # As a date: `cmake -E tar` takes @<seconds> only from CMake 4 on.
  set(ENV{SOURCE_DATE_EPOCH} "${SOURCE_DATE_EPOCH}")
  string(TIMESTAMP date "%Y-%m-%d %H:%M:%S UTC" UTC)
  set(entries ${staged})
  list(TRANSFORM entries PREPEND "${kit_name}/")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar cf "${archive}" --format=zip "--mtime=${date}" -- ${entries}
    WORKING_DIRECTORY "${stage}" RESULT_VARIABLE rc ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    fail("zip failed: ${err}")
  endif()
endif()

# 5. Checksums.
file(SHA256 "${archive}" archive_sha256)
foreach(checksum_file "${archive}.sha256" "${made}/SHA256SUMS")
  faulthex_write_checksums("${checksum_file}" "${made}" "${archive_name}")
  faulthex_check_checksums("${checksum_file}" "${made}" "${archive_name}")
endforeach()

# 6. Extract and check again.
set(verify "${work}/extracted")
file(MAKE_DIRECTORY "${verify}")
file(SHA256 "${archive}" again)
if(NOT again STREQUAL archive_sha256)
  fail("the archive changed after its checksum was written")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xf "${archive}"
  WORKING_DIRECTORY "${verify}" RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  fail("cannot extract ${archive}: ${err}")
endif()
file(GLOB top RELATIVE "${verify}" "${verify}/*")
if(NOT top STREQUAL kit_name)
  fail("the archive's top level is '${top}', not '${kit_name}'")
endif()
file(GLOB_RECURSE extracted LIST_DIRECTORIES false RELATIVE "${verify}/${kit_name}" "${verify}/${kit_name}/*")
list(SORT extracted)
if(NOT extracted STREQUAL staged)
  fail("the extracted kit does not have the files of the staged one")
endif()
hash_files(extracted_sums "${verify}/${kit_name}" ${extracted})
if(NOT "${linked_sha256}  ${exe}" IN_LIST extracted_sums)
  fail("${exe} in the archive is not the executable this build linked")
endif()
if(NOT extracted_sums STREQUAL staged_sums)
  list(REMOVE_ITEM extracted_sums ${staged_sums})
  string(REPLACE ";" "\n  " changed "${extracted_sums}")
  fail("files in the archive differ from the ones that were checked\n  ${changed}")
endif()
check_version("${verify}/${kit_name}" "extracted kit")
execute_process(COMMAND "${verify}/${kit_name}/${exe}" demo baseline --out demo-run
  WORKING_DIRECTORY "${work}" OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  fail("the extracted kit's `faulthex demo baseline` exited with ${rc}:\n${out}${err}")
endif()

# 7. Everything passed.
foreach(name "${archive_name}" "${archive_name}.sha256" SHA256SUMS)
  file(RENAME "${made}/${name}" "${OUTPUT_DIR}/${name}")
endforeach()
set(archive "${OUTPUT_DIR}/${archive_name}")

message(STATUS "source:  ${revision}")
message(STATUS "kit:     ${archive}")
message(STATUS "sha256:  ${archive_sha256}")
message(STATUS "sums:    ${archive}.sha256, ${OUTPUT_DIR}/SHA256SUMS")
