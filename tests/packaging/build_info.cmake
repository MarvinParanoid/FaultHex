# cmake/FaultHexBuildInfoCheck.cmake refuses an incomplete or damaged
# BUILD-INFO.txt, and cmake/FaultHexToolchainInfo.cmake never guesses.
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/expect.cmake")
set(cmake_dir "${CMAKE_CURRENT_LIST_DIR}/../../cmake")
include("${cmake_dir}/FaultHexTextFile.cmake")
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(info "${WORK}/BUILD-INFO.txt")
set(dictionary "${WORK}/FIX44.xml")
faulthex_write_lf("${dictionary}" "<fix/>\n")
file(SHA256 "${dictionary}" sum)
set(check "${CMAKE_COMMAND}" "-DBUILD_INFO=${info}" "-DDICTIONARY=${dictionary}"
  -P "${cmake_dir}/FaultHexBuildInfoCheck.cmake")

set(common "product: faulthex
product_version: 9.8.7
source_revision: unknown
source_date_epoch: 0
executable: bin/faulthex.exe (sha256 00)
build_type: Release
target_os: windows
target_arch: x86_64
compiler: MSVC
compiler_version: 19.44.35222.0
msvc_toolset_version: 14.44.35207
visual_studio: 2022 Community 17.14.22
windows_sdk_version: unknown
crt_linkage: static (/MT)
cpp_standard: C++23
cmake_version: 4.2.1
cmake_generator: Ninja
quickfix_version: 1.16.0
quickfix_commit: 2ce8a60667d95a55cdc57a210f165e19cb757126
quickfix_patch_stack: 0001-0007 (7 patches, sha256 00)
fix44_dictionary: share/faulthex/FIX44.xml (sha256 ${sum})
")
faulthex_write_lf("${info}" "${common}")
expect_ok("a complete file" ${check})

foreach(key product_version source_revision executable compiler compiler_version build_type target_os target_arch
        cmake_version quickfix_version quickfix_patch_stack fix44_dictionary
        msvc_toolset_version visual_studio windows_sdk_version crt_linkage)
  string(REGEX REPLACE "(^|\n)${key}: [^\n]*" "" text "${common}")
  faulthex_write_lf("${info}" "${text}")
  expect_refused("no ${key}" "has no ${key}" ${check})
endforeach()

macro(refuse what said from to)
  string(REPLACE "${from}" "${to}" text "${common}")
  if(text STREQUAL common)
    message(FATAL_ERROR "${what}: the test changed nothing")
  endif()
  faulthex_write_lf("${info}" "${text}")
  expect_refused("${what}" "${said}" ${check})
endmacro()
refuse("an empty value" "not 'key: value'" "compiler: MSVC" "compiler: ")
refuse("key=value" "not 'key: value'" "compiler: MSVC" "compiler=MSVC")
refuse("a field left unsubstituted" "unsubstituted" "4.2.1" "@CMAKE_VERSION@")
refuse("a key twice" "twice" "product_version: 9.8.7" "product_version: 9.8.7\nproduct_version: 9.8.8")
refuse("an unknown compiler version" "may not be unknown" "19.44.35222.0" "unknown")
refuse("another dictionary's sum" "does not describe the dictionary" "${sum}" "00")
file(REMOVE "${info}")
expect_refused("no file" "is missing" ${check})

# --- the Microsoft toolchain -------------------------------------------------
include("${cmake_dir}/FaultHexToolchainInfo.cmake")
function(expect_msvc what toolset vs sdk compiler vs_dir vs_version sdk_version)
  faulthex_describe_msvc(got "${compiler}" "${vs_dir}" "${vs_version}" "${sdk_version}")
  if(NOT "${got_TOOLSET}|${got_VS}|${got_SDK}" STREQUAL "${toolset}|${vs}|${sdk}")
    message(FATAL_ERROR "${what}: got '${got_TOOLSET}|${got_VS}|${got_SDK}'")
  endif()
  message(STATUS "described: ${what}")
endfunction()
set(vs "C:/Program Files/Microsoft Visual Studio/2022/Community")
set(cl "${vs}/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/cl.exe")
expect_msvc("a developer prompt" 14.44.35207 "2022 Community 17.14.22" 10.0.26100.0
  "${cl}" "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\" "17.14.22" "10.0.26100.0\\")
expect_msvc("another installation's prompt" 14.44.35207 "2022 Community" 10.0.26100.0
  "${cl}" "C:\\Program Files\\Microsoft Visual Studio\\2022\\Enterprise\\" "17.13.1" "10.0.26100.0\\")
# From 2026 on the installation directory has the major version, not the year.
set(vs18 "C:/Program Files/Microsoft Visual Studio/18/Enterprise")
expect_msvc("Visual Studio 2026" 14.52.37025 "18 Enterprise 18.13.0" 10.0.26100.0
  "${vs18}/VC/Tools/MSVC/14.52.37025/bin/Hostx64/x64/cl.exe"
  "C:\\Program Files\\Microsoft Visual Studio\\18\\Enterprise\\" "18.13.0" "10.0.26100.0\\")
expect_msvc("a prompt that does not know its version" 14.44.35207 "2022 Community" 10.0.26100.0
  "${cl}" "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\" "17.0" "10.0.26100.0\\")
expect_msvc("no prompt" 14.44.35207 "2022 Community" unknown "${cl}" "" "" "")
expect_msvc("a compiler somewhere else" unknown unknown unknown "D:/tools/cl.exe" "" "17.14.22" "x")
