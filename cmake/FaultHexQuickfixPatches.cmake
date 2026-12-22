# The QuickFIX patch stack: verification and application.
#
# Included by FaultHexDependencies.cmake, and run with `cmake -P` as the
# FetchContent PATCH_COMMAND. See cmake/patches/quickfix/README.md for what
# each patch fixes and how the stack is maintained.
#
# The stack identifier is the SHA-256 of "<sha256>  <file>\n" over the patches
# in series order, which is also the exact content of SHA256SUMS. Any change
# to a patch, to the order or to the set of patches changes it.

set(FAULTHEX_QUICKFIX_PATCH_STACK_SHA256 "700b81415d42f56fb138cde0246c23eace9a13ee3d5e4ff2a969840cb45e8cd8")

# Tree checksum of the patched source, the "C" tree of the QF-Preflight
# verification: SHA-256 over "<sha256>  ./<path>\n" for every file, sorted,
# without .git/ and src/python3/ (symbolic links upstream, materialised
# differently by each platform's tar).
set(FAULTHEX_QUICKFIX_PATCHED_TREE_SHA256 "e27b01489a4623b262d668e1d760b818ff7eb8d9e0e2f6f23ab46210350706cc")

# The same tree without the files QuickFIX's own configure writes into its
# source directory (include/, src/C++/config.h). This is the one that can be
# checked on every configure, after QuickFIX has been added.
set(FAULTHEX_QUICKFIX_PATCHED_SOURCES_SHA256 "668654028de25d7fb9219653aad04b03bb6e3616f10c97064ca8ac59f01a4069")

# <path> <sha256 upstream> <sha256 patched> for every file the stack touches.
set(_fh_qf_touched_files
  "src/C++/Acceptor.cpp c2297657244f8ac636d3bc8286de5a5e622974e9dde28cd8db70845e740cf77a 45de74af15eda4d478341684a16ab4ec81fb8eb59c51873687d5508655dec58d"
  "src/C++/Acceptor.h 99cb5640b12509b3acbe5d8680079e247e89119f1e7e6ac4ac7359619987e4c4 8562f0d9c5f59342367f0a2cec656d2eb659c3bd92b44f04d7a3cf01631fc8c7"
  "src/C++/SSLSocketAcceptor.cpp c261b013e53e3669b63221f0bd0aba57306cd8537ef148d97562441190e2bf49 7d63232d0419d962437a632246501a13f16e5026697b159acb450cb4195d03ee"
  "src/C++/SessionSettings.h 3c1f1bdfafff8e5aa8aa5bd6397b195d476252a5917407c0b28a8f4d06993d87 b090a29bbb64ba33fe4e7ee7bb749a6bafb2e79545685f5e77d5aefb51efd8a9"
  "src/C++/SocketAcceptor.cpp e21052b48c8bd1fae0e7c9396d091db4048fdf1dfaf0b58eafbc0548837c3dea ddc8d020fed0ea608ae090c8f0d13b63fa93dc1e5a6d709c1a6fabca90a542fb"
  "src/C++/SocketAcceptor.h 3d4215fe2f152d56c44b99f222e1cd991524616344b274251940edda8efc6436 572380e1907478b13d8cd845dc94877e17861412578129a4410c6c2bf701fddd"
  "src/C++/SocketServer.cpp a51bd52f3ad80e88641a073df119a8bbf2563dae7f06ffa04199ab9374858fcc 8514a99696243fe6ff2964e1b9a2e48f1b84193508d3d68c6d4429dc8b7255ba"
  "src/C++/SocketServer.h 70acbcb52aff893dedba596d6c5765b9c38e2abf107f91d8a225ddbacb053e3e 27f0fcc9aff7bd2bd02349103f8639338d4a4178aa6829778dd89a56a52ebd23"
  "src/C++/ThreadedSSLSocketAcceptor.cpp 0f38ef80ef8e0271421b1b1c271463f79e9ac7eb156dada52fb8d57eb4ee17a9 94d0708b8c60fda18084e966c760f5cb6ecf2817f9b180a8ebdf799fe6d2272b"
  "src/C++/ThreadedSocketAcceptor.cpp eb2253524da41d8563a44d4204f183431436ab2dc2545ea0213307e089f1c30a 9cafa2f6bb3fc7f173b3292790e19ba615f01b1c1d8222c94e8983928d4a79b2"
  "src/C++/ThreadedSocketAcceptor.h cb2599e5821e7ee3d41ffdac4e75f33c02352e1a07ac727842e7cdf2217947b0 08855a0d3836d2b41fdcd5156512cf27499a95f87af8ffcb6d50d5785001506e"
  "src/C++/Utility.cpp 85273b5798cbf5e737c1f71d78818c3920007a9904e54b1bf4b7d379861ca8be 21f3690edae6db2391f7c9c06bc2fc0e9128e7c7f9336ff51342f3a542770189"
  "src/C++/Utility.h 1ecf7ac1da7471860d6626e84f344b13ce1358cb1e7f0150bcc12e61ff2cce06 ca600471c05ef78fd51ba1a80cdc39f8956ba759f7646466fb94e97c8f017705"
)

# Checks series, SHA256SUMS and the patch files against the pinned stack
# identifier. Sets <out_patches> to the absolute patch paths in series order.
function(faulthex_quickfix_check_patch_stack patch_dir out_patches)
  foreach(required series SHA256SUMS)
    if(NOT EXISTS "${patch_dir}/${required}")
      message(FATAL_ERROR "QuickFIX patch stack: ${patch_dir}/${required} is missing")
    endif()
  endforeach()

  file(STRINGS "${patch_dir}/series" series_entries)
  list(FILTER series_entries EXCLUDE REGEX "^[ \t]*$")
  file(STRINGS "${patch_dir}/SHA256SUMS" sums)

  file(GLOB present RELATIVE "${patch_dir}" "${patch_dir}/*.patch")
  set(listed ${series_entries})
  list(SORT present)
  list(SORT listed)
  if(NOT present STREQUAL listed)
    message(FATAL_ERROR
      "QuickFIX patch stack: the .patch files in ${patch_dir} do not match its series file.\n"
      "  series: ${series_entries}\n"
      "  files:  ${present}")
  endif()

  set(stack_text "")
  set(paths "")
  foreach(entry IN LISTS series_entries)
    set(path "${patch_dir}/${entry}")
    file(SHA256 "${path}" actual)
    set(expected "")
    foreach(line IN LISTS sums)
      if(line MATCHES "^([0-9a-f]+)  (.+)$" AND CMAKE_MATCH_2 STREQUAL entry)
        set(expected "${CMAKE_MATCH_1}")
      endif()
    endforeach()
    if(NOT expected)
      message(FATAL_ERROR "QuickFIX patch stack: ${entry} is in series but not in SHA256SUMS")
    endif()
    if(NOT actual STREQUAL expected)
      message(FATAL_ERROR
        "QuickFIX patch stack: checksum mismatch for ${entry}\n"
        "  SHA256SUMS: ${expected}\n"
        "  file:       ${actual}\n"
        "A patch checked out with CRLF line endings is the usual cause; see .gitattributes.")
    endif()
    string(APPEND stack_text "${actual}  ${entry}\n")
    list(APPEND paths "${path}")
  endforeach()

  string(SHA256 stack_id "${stack_text}")
  if(NOT stack_id STREQUAL FAULTHEX_QUICKFIX_PATCH_STACK_SHA256)
    message(FATAL_ERROR
      "QuickFIX patch stack: the stack in ${patch_dir} is not the verified one.\n"
      "  expected stack id: ${FAULTHEX_QUICKFIX_PATCH_STACK_SHA256}\n"
      "  actual stack id:   ${stack_id}\n"
      "A changed, added, removed or reordered patch must be verified again before the "
      "identifier in cmake/FaultHexQuickfixPatches.cmake is updated.")
  endif()
  set(${out_patches} "${paths}" PARENT_SCOPE)
endfunction()

# Classifies the touched files of <source_dir>: "upstream" when all are as
# published, "patched" when all are as the verified stack leaves them, and
# "mixed" otherwise. <out_detail> lists the files that disagree with the
# majority verdict.
function(faulthex_quickfix_tree_state source_dir out_state out_detail)
  set(upstream_count 0)
  set(patched_count 0)
  set(detail "")
  foreach(entry IN LISTS _fh_qf_touched_files)
    string(REPLACE " " ";" fields "${entry}")
    list(GET fields 0 path)
    list(GET fields 1 upstream)
    list(GET fields 2 patched)
    if(NOT EXISTS "${source_dir}/${path}")
      string(APPEND detail "\n  ${path}: missing")
      continue()
    endif()
    file(SHA256 "${source_dir}/${path}" actual)
    if(actual STREQUAL patched)
      math(EXPR patched_count "${patched_count} + 1")
      string(APPEND detail "\n  ${path}: patched")
    elseif(actual STREQUAL upstream)
      math(EXPR upstream_count "${upstream_count} + 1")
      string(APPEND detail "\n  ${path}: upstream")
    else()
      string(APPEND detail "\n  ${path}: neither upstream nor patched (${actual})")
    endif()
  endforeach()
  list(LENGTH _fh_qf_touched_files total)
  if(patched_count EQUAL total)
    set(${out_state} patched PARENT_SCOPE)
  elseif(upstream_count EQUAL total)
    set(${out_state} upstream PARENT_SCOPE)
  else()
    set(${out_state} mixed PARENT_SCOPE)
  endif()
  set(${out_detail} "${detail}" PARENT_SCOPE)
endfunction()

function(faulthex_quickfix_tree_sha256 source_dir out_sha)
  file(GLOB_RECURSE files LIST_DIRECTORIES false RELATIVE "${source_dir}" "${source_dir}/*")
  list(FILTER files EXCLUDE REGEX "^(\\.git|src/python3)/")
  if(ARGN STREQUAL "SOURCES_ONLY")
    list(FILTER files EXCLUDE REGEX "^include/")
    list(FILTER files EXCLUDE REGEX "^src/C\\+\\+/config\\.h$")
    # Off Windows, QuickFIX's configure writes src/C++/Allocator.h as an empty stub when it
    # is absent. A file with any other content is somebody's and stays in the hash.
    set(allocator "${source_dir}/src/C++/Allocator.h")
    if(EXISTS "${allocator}")
      file(READ "${allocator}" content)
      if(content STREQUAL "/* Empty file generated by cmake, can be replaced by a custom file */\n")
        list(REMOVE_ITEM files "src/C++/Allocator.h")
      endif()
    endif()
  endif()
  list(SORT files)
  set(text "")
  foreach(path IN LISTS files)
    file(SHA256 "${source_dir}/${path}" sha)
    string(APPEND text "${sha}  ./${path}\n")
  endforeach()
  string(SHA256 tree "${text}")
  set(${out_sha} "${tree}" PARENT_SCOPE)
endfunction()

# Stops unless source_dir is the patched tree: the touched files by their
# hashes, every other file by the sources-only tree hash.
function(faulthex_quickfix_verify_patched_tree source_dir)
  faulthex_quickfix_tree_state("${source_dir}" state detail)
  if(NOT state STREQUAL "patched")
    message(FATAL_ERROR
      "QuickFIX patch stack: ${source_dir} is not patched with the verified stack (state: ${state}). "
      "A FETCHCONTENT_SOURCE_DIR_QUICKFIX override has to point at a tree prepared with the stack "
      "in cmake/patches/quickfix; otherwise delete the build directory and configure again.${detail}")
  endif()
  faulthex_quickfix_tree_sha256("${source_dir}" tree SOURCES_ONLY)
  if(NOT tree STREQUAL FAULTHEX_QUICKFIX_PATCHED_SOURCES_SHA256)
    message(FATAL_ERROR
      "QuickFIX patch stack: ${source_dir} carries the patched files, but the rest of the tree is not "
      "the pinned revision.\n"
      "  expected: ${FAULTHEX_QUICKFIX_PATCHED_SOURCES_SHA256}\n"
      "  actual:   ${tree}")
  endif()
endfunction()

# Applies the stack to a freshly extracted upstream tree. The patches go one
# by one, in series order, onto copies of the files they touch in a staging
# directory; the source tree only receives the result once every patch has
# applied and every file has its verified checksum, so a failure cannot leave
# a partially patched tree behind.
function(faulthex_quickfix_apply_patches source_dir patch_dir git)
  faulthex_quickfix_check_patch_stack("${patch_dir}" patches)
  faulthex_quickfix_tree_state("${source_dir}" state detail)
  if(state STREQUAL "patched")
    faulthex_quickfix_verify_patched_tree("${source_dir}")
    message(STATUS "QuickFIX patch stack: ${source_dir} is already patched")
    return()
  endif()
  if(NOT state STREQUAL "upstream")
    message(FATAL_ERROR
      "QuickFIX patch stack: ${source_dir} is neither the pinned upstream tree nor the "
      "patched one. Delete it and configure again.${detail}")
  endif()

  get_filename_component(parent "${source_dir}" DIRECTORY)
  set(staging "${parent}/quickfix-patch-staging")
  file(REMOVE_RECURSE "${staging}")
  set(paths "")
  foreach(entry IN LISTS _fh_qf_touched_files)
    string(REPLACE " " ";" fields "${entry}")
    list(GET fields 0 path)
    list(APPEND paths "${path}")
    get_filename_component(dir "${staging}/${path}" DIRECTORY)
    file(MAKE_DIRECTORY "${dir}")
    file(COPY_FILE "${source_dir}/${path}" "${staging}/${path}")
  endforeach()

  # Without a ceiling, git apply run inside a build tree that sits in a git
  # checkout resolves paths against that checkout and skips every file,
  # reporting success.
  set(ENV{GIT_CEILING_DIRECTORIES} "${parent}")
  # User and system configuration would otherwise reach git apply: with
  # core.autocrlf=true, the Git for Windows default, it writes CRLF files.
  set(ENV{GIT_CONFIG_NOSYSTEM} 1)
  set(ENV{GIT_CONFIG_GLOBAL} "${staging}/.gitconfig-none")
  file(WRITE "${staging}/.gitconfig-none" "")
  foreach(patch IN LISTS patches)
    get_filename_component(name "${patch}" NAME)
    foreach(mode check apply)
      set(args -c core.autocrlf=false -c core.eol=lf apply --whitespace=nowarn)
      if(mode STREQUAL "check")
        list(APPEND args --check)
      endif()
      execute_process(
        COMMAND "${git}" ${args} "${patch}"
        WORKING_DIRECTORY "${staging}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
      if(NOT result EQUAL 0)
        file(REMOVE_RECURSE "${staging}")
        message(FATAL_ERROR "QuickFIX patch stack: ${name} does not apply (git apply ${mode})\n${out}${err}")
      endif()
    endforeach()
  endforeach()

  faulthex_quickfix_tree_state("${staging}" state detail)
  if(NOT state STREQUAL "patched")
    file(REMOVE_RECURSE "${staging}")
    message(FATAL_ERROR "QuickFIX patch stack: the patches applied but the result is not the verified one.${detail}")
  endif()
  foreach(path IN LISTS paths)
    file(COPY_FILE "${staging}/${path}" "${source_dir}/${path}")
  endforeach()
  file(REMOVE_RECURSE "${staging}")

  faulthex_quickfix_tree_state("${source_dir}" state detail)
  if(NOT state STREQUAL "patched")
    message(FATAL_ERROR "QuickFIX patch stack: copying the patched files into ${source_dir} failed.${detail}")
  endif()
  faulthex_quickfix_tree_sha256("${source_dir}" tree)
  if(NOT tree STREQUAL FAULTHEX_QUICKFIX_PATCHED_TREE_SHA256)
    message(FATAL_ERROR
      "QuickFIX patch stack: the patched tree differs from the verified one.\n"
      "  expected: ${FAULTHEX_QUICKFIX_PATCHED_TREE_SHA256}\n"
      "  actual:   ${tree}")
  endif()
  list(LENGTH patches count)
  message(STATUS "QuickFIX patch stack: applied ${count} patches, tree ${tree}")
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  foreach(required SOURCE_DIR PATCH_DIR GIT_EXECUTABLE)
    if(NOT DEFINED ${required})
      message(FATAL_ERROR "${required} is required")
    endif()
  endforeach()
  faulthex_quickfix_apply_patches("${SOURCE_DIR}" "${PATCH_DIR}" "${GIT_EXECUTABLE}")
endif()
