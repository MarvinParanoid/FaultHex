# faulthex_write_lf(<path> <text>)
#
# Writes text with LF line endings on every platform. file(WRITE) opens the
# file in text mode, so on Windows it turns every LF into CRLF -- which
# `sha256sum -c` then takes for a part of the file name.
#
# The file always ends with a line feed. The text is substituted as the value
# of one variable, so an @NAME@ inside it is not expanded.
function(faulthex_write_lf path faulthex_text)
  # file(CONFIGURE) with NEWLINE_STYLE ends the last line itself.
  string(REGEX REPLACE "\n$" "" faulthex_text "${faulthex_text}")
  file(CONFIGURE OUTPUT "${path}" CONTENT "@faulthex_text@" @ONLY NEWLINE_STYLE LF)
endfunction()
