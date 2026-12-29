#pragma once

// Comparing a JSON value with a string in a test: as a std::string, never as
// json == string_view, which MSVC finds ambiguous (C2666, F-21). A value that
// is not a string fails the comparison instead of throwing, and shows as its
// JSON text in the failure message.

#include <nlohmann/json.hpp>

#include <string>

namespace faulthex::test {

/// The string a JSON value holds; a non-string becomes "<not a string: ...>".
[[nodiscard]] inline std::string text_of(const nlohmann::json &value) {
  if (!value.is_string()) {
    return "<not a string: " + value.dump() + ">";
  }
  return value.get<std::string>();
}

} // namespace faulthex::test
