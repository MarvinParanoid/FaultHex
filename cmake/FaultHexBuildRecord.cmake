# Runs after every link of the faulthex executable and writes down its
# SHA-256. Packaging refuses an executable that is not the one linked last
# (cmake/FaultHexPackage.cmake).
#
# Usage: cmake -DBINARY=<faulthex> -DRECORD=<file> -P FaultHexBuildRecord.cmake

file(SHA256 "${BINARY}" sum)
file(WRITE "${RECORD}" "${sum}\n")
