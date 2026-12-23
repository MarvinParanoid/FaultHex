#pragma once

// Text from the wire, made fit for the structured artifacts.
//
// FIX carries string values as bytes. The structured artifacts (events.jsonl,
// summary.json, the terminal) are UTF-8 JSON and human-readable lines. A value
// is therefore written through evidence_text(), which keeps well-formed UTF-8
// as it is and writes everything else as a visible escape:
//
//   * a byte that is not part of well-formed UTF-8 -> \xHH
//   * a C0 control character or DEL                -> \xHH
//   * the backslash itself                         -> \x5C
//
// Escaping the backslash makes the transformation injective: two different
// original values never produce the same text, so nothing that reads the
// artifacts can mistake one identifier for another. Nothing compares business
// identities on this text; the model keeps the original bytes.
//
// Length is bounded. A value longer than the bound is cut at a character
// boundary and marked with the number of bytes left out; that loses identity,
// and the result says so.

#include <cstddef>
#include <string>
#include <string_view>

namespace faulthex::serve {

/// Bounds for one value, in bytes of the original. Identifiers and other wire
/// values, and diagnostic detail, respectively.
inline constexpr std::size_t kMaxWireText = 128;
inline constexpr std::size_t kMaxDetailText = 512;

struct EvidenceText {
  std::string text;       ///< always well-formed UTF-8
  bool escaped{};         ///< at least one byte was written as \xHH
  bool truncated{};       ///< the original was longer than the bound
};

/// Strict UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF.
[[nodiscard]] bool well_formed_utf8(std::string_view bytes) noexcept;

[[nodiscard]] EvidenceText evidence_text(std::string_view raw, std::size_t max_bytes = kMaxWireText);

} // namespace faulthex::serve
