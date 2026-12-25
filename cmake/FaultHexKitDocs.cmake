# Checks the text files of an installed tree or an extracted kit:
#
#   * every text file has LF line endings, whatever the checkout did;
#   * every relative link in a Markdown file leads to something inside the
#     tree, and every #anchor to a heading of the file it names.
#
# Usage:
#   cmake -DROOT=<dir> -P cmake/FaultHexKitDocs.cmake
# or include() it and call faulthex_check_kit_docs(<dir>).
#
# External links (scheme:...) are not followed. Links are found as
# [text](target) and as reference definitions, [name]: target.

cmake_policy(VERSION 3.25) # run on its own, a script has no policy version

# The anchors GitHub gives the headings of a Markdown text: lower case,
# spaces to hyphens, other punctuation dropped.
function(_faulthex_anchors text out)
  string(REGEX MATCHALL "\n#+ [^\n]*" headings "\n${text}")
  set(anchors "")
  foreach(heading IN LISTS headings)
    string(REGEX REPLACE "^\n#+ +" "" heading "${heading}")
    string(TOLOWER "${heading}" heading)
    string(REGEX REPLACE "[^a-z0-9_ -]" "" heading "${heading}")
    string(REPLACE " " "-" heading "${heading}")
    list(APPEND anchors "${heading}")
  endforeach()
  set(${out} "${anchors}" PARENT_SCOPE)
endfunction()

# Markdown as CMake can safely search it: no list separators, and each link
# target introduced by a control character.
function(_faulthex_read_markdown path out)
  string(ASCII 1 mark)
  file(READ "${path}" text)
  string(REPLACE ";" "," text "${text}")
  string(REPLACE "](" "${mark}" text "${text}")
  string(REGEX REPLACE "(^|\n)\\[[^]\n]+\\]: +" "\\1${mark}" text "${text}")
  string(REPLACE "[" "" text "${text}")
  string(REPLACE "]" "" text "${text}")
  set(${out} "${text}" PARENT_SCOPE)
endfunction()

function(faulthex_check_kit_docs root)
  get_filename_component(root "${root}" ABSOLUTE)
  set(problems "")

  file(GLOB_RECURSE files LIST_DIRECTORIES false "${root}/*")
  foreach(file IN LISTS files)
    file(RELATIVE_PATH name "${root}" "${file}")
    if(name MATCHES "(^|/)bin/")
      continue()
    endif()
    file(READ "${file}" hex HEX)
    string(REGEX REPLACE "(..)" "\\1 " bytes "${hex}")
    if(bytes MATCHES "0d ")
      string(APPEND problems "\n  ${name}: has CR line endings (a checkout made before .gitattributes"
        " covered the file? delete it and run `git checkout -- <file>`)")
    endif()
  endforeach()

  string(ASCII 1 mark)
  set(pages ${files})
  list(FILTER pages INCLUDE REGEX "\\.md$")
  set(count 0)
  foreach(page IN LISTS pages)
    file(RELATIVE_PATH name "${root}" "${page}")
    get_filename_component(dir "${page}" DIRECTORY)
    _faulthex_read_markdown("${page}" text)
    string(REGEX MATCHALL "${mark}[^) \n]*" links "${text}")
    foreach(link IN LISTS links)
      string(REPLACE "${mark}" "" link "${link}")
      if(link MATCHES "^[A-Za-z][A-Za-z0-9+.-]*:")
        continue()
      endif()
      math(EXPR count "${count} + 1")
      string(REGEX REPLACE "#.*$" "" path "${link}")
      set(target "${page}")
      if(NOT path STREQUAL "")
        get_filename_component(target "${path}" ABSOLUTE BASE_DIR "${dir}")
        string(FIND "${target}/" "${root}/" at)
        if(NOT at EQUAL 0)
          string(APPEND problems "\n  ${name}: link leaves the kit: ${link}")
          continue()
        endif()
        if(NOT EXISTS "${target}")
          string(APPEND problems "\n  ${name}: broken link: ${link}")
          continue()
        endif()
      endif()
      if(link MATCHES "#(.+)$")
        set(anchor "${CMAKE_MATCH_1}")
        _faulthex_read_markdown("${target}" target_text)
        _faulthex_anchors("${target_text}" anchors)
        if(NOT anchor IN_LIST anchors)
          string(APPEND problems "\n  ${name}: no such heading: ${link}")
        endif()
      endif()
    endforeach()
  endforeach()

  if(NOT problems STREQUAL "")
    message(FATAL_ERROR "kit documentation in ${root}:${problems}")
  endif()
  list(LENGTH pages page_count)
  message(STATUS "kit documentation: ${count} local links in ${page_count} pages resolve")
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  if(NOT ROOT OR NOT IS_DIRECTORY "${ROOT}")
    message(FATAL_ERROR "usage: cmake -DROOT=<installed tree or extracted kit> -P FaultHexKitDocs.cmake")
  endif()
  faulthex_check_kit_docs("${ROOT}")
endif()
