#include "faulthex/serve/evidence_text.hpp"

#include <cstdint>
#include <format>

namespace faulthex::serve {
namespace {

/// Length of the well-formed UTF-8 sequence starting at `at`, or 0 if the
/// bytes there are not one. Table 3-7 of the Unicode standard.
std::size_t sequence_length(std::string_view s, std::size_t at) noexcept {
  const auto byte = [&](std::size_t i) { return static_cast<std::uint8_t>(s[i]); };
  const auto in = [&](std::size_t i, std::uint8_t lo, std::uint8_t hi) {
    return i < s.size() && byte(i) >= lo && byte(i) <= hi;
  };
  const std::uint8_t b0 = byte(at);
  if (b0 <= 0x7F) {
    return 1;
  }
  if (b0 >= 0xC2 && b0 <= 0xDF) {
    return in(at + 1, 0x80, 0xBF) ? 2 : 0;
  }
  if (b0 == 0xE0) {
    return in(at + 1, 0xA0, 0xBF) && in(at + 2, 0x80, 0xBF) ? 3 : 0;
  }
  if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
    return in(at + 1, 0x80, 0xBF) && in(at + 2, 0x80, 0xBF) ? 3 : 0;
  }
  if (b0 == 0xED) { // no surrogates
    return in(at + 1, 0x80, 0x9F) && in(at + 2, 0x80, 0xBF) ? 3 : 0;
  }
  if (b0 == 0xF0) {
    return in(at + 1, 0x90, 0xBF) && in(at + 2, 0x80, 0xBF) && in(at + 3, 0x80, 0xBF) ? 4 : 0;
  }
  if (b0 >= 0xF1 && b0 <= 0xF3) {
    return in(at + 1, 0x80, 0xBF) && in(at + 2, 0x80, 0xBF) && in(at + 3, 0x80, 0xBF) ? 4 : 0;
  }
  if (b0 == 0xF4) { // nothing above U+10FFFF
    return in(at + 1, 0x80, 0x8F) && in(at + 2, 0x80, 0xBF) && in(at + 3, 0x80, 0xBF) ? 4 : 0;
  }
  return 0;
}

} // namespace

bool well_formed_utf8(std::string_view bytes) noexcept {
  for (std::size_t at = 0; at < bytes.size();) {
    const auto n = sequence_length(bytes, at);
    if (n == 0) {
      return false;
    }
    at += n;
  }
  return true;
}

EvidenceText evidence_text(std::string_view raw, std::size_t max_bytes) {
  EvidenceText out;
  out.text.reserve(raw.size() < max_bytes ? raw.size() : max_bytes);
  std::size_t at = 0;
  while (at < raw.size()) {
    const auto n = sequence_length(raw, at);
    const std::size_t step = n == 0 ? 1 : n;
    if (at + step > max_bytes) {
      break; // never cut a character in two
    }
    const auto b0 = static_cast<std::uint8_t>(raw[at]);
    if (n == 0 || b0 < 0x20 || b0 == 0x7F || b0 == '\\') {
      out.text += std::format("\\x{:02X}", b0);
      out.escaped = true;
    } else {
      out.text.append(raw.substr(at, n));
    }
    at += step;
  }
  if (at < raw.size()) {
    out.truncated = true;
    out.text += std::format("\u2026[+{} bytes]", raw.size() - at);
  }
  return out;
}

} // namespace faulthex::serve
