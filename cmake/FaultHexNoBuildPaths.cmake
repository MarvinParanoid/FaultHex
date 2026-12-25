# The product binary must not name the build tree or the source tree in any
# string that refers to the FIX dictionary: such a path would be a fallback
# to the machine that built it (F-W-07). Debug information, where a build
# type carries it, names source files and is not what this looks at.
#
# Usage:
#   cmake -DBINARY=<faulthex executable> -DBUILD_DIR=<build tree>
#         -DSOURCE_DIR=<source tree> -P FaultHexNoBuildPaths.cmake

foreach(var BINARY BUILD_DIR SOURCE_DIR)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "${var} is required")
  endif()
endforeach()

# Not "FIX44.xml": at -O3 GCC may move the last bytes of a string literal into
# an instruction, which leaves "<path>/FIX44." in the file.
file(STRINGS "${BINARY}" mentions REGEX "FIX44")
list(LENGTH mentions count)
foreach(tree BUILD_DIR SOURCE_DIR)
  file(TO_CMAKE_PATH "${${tree}}" forward)
  file(TO_NATIVE_PATH "${${tree}}" native)
  foreach(mention IN LISTS mentions)
    foreach(path "${forward}" "${native}")
      string(FIND "${mention}" "${path}" at)
      if(NOT at EQUAL -1)
        message(FATAL_ERROR "${BINARY} embeds a ${tree} path next to FIX44.xml: ${mention}")
      endif()
    endforeach()
  endforeach()
endforeach()
message(STATUS "${count} FIX44 mention(s), none under the build or source tree")
