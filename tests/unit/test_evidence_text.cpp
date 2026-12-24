// P1.1.1 (P111-F1, F-10): text from the wire in the structured artifacts.
//
// The artifact level on its own, without QuickFIX: whatever bytes an order
// carries, what is written is valid UTF-8 JSON, the transformation is visible,
// and it never makes two different values look the same.

#include "faulthex/serve/evidence_text.hpp"
#include "faulthex/trace/journal.hpp"
#include "faulthex/fixtures/run_directory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <set>
#include <string>

using faulthex::serve::evidence_text;
using faulthex::serve::kMaxWireText;
using faulthex::serve::well_formed_utf8;

TEST_CASE("evidence text: well-formed UTF-8 is kept as it is", "[p1.1.1][evidence-text]") {
  for (const std::string value : {"SYN-ORD-0001", "SYNX", "", "caf\xC3\xA9", "\xE2\x82\xAC 1",
                                  "\xF0\x9F\x98\x80"}) {
    CAPTURE(value);
    const auto out = evidence_text(value);
    CHECK(out.text == value);
    CHECK_FALSE(out.escaped);
    CHECK_FALSE(out.truncated);
  }
}

TEST_CASE("evidence text: invalid bytes, controls and the backslash are escaped",
          "[p1.1.1][evidence-text]") {
  struct Case {
    std::string raw;
    std::string shown;
  };
  for (const auto &c : {Case{"SYN-\xE9-1", "SYN-\\xE9-1"},
                        Case{"\xC0\xAF", "\\xC0\\xAF"},          // overlong '/'
                        Case{"\xED\xA0\x80", "\\xED\\xA0\\x80"}, // a surrogate
                        Case{"\xF4\x90\x80\x80", "\\xF4\\x90\\x80\\x80"}, // above U+10FFFF
                        Case{"\xE2\x82", "\\xE2\\x82"},          // cut short
                        Case{std::string("A\x01" "B", 3), "A\\x01B"},
                        Case{"A\x7F", "A\\x7F"},
                        Case{"a\\b", "a\\x5Cb"}}) {
    CAPTURE(c.raw);
    const auto out = evidence_text(c.raw);
    CHECK(out.text == c.shown);
    CHECK(out.escaped);
    CHECK(well_formed_utf8(out.text));
    // The JSON library accepts it without a replacement handler.
    CHECK_NOTHROW(nlohmann::json(out.text).dump());
  }
}

TEST_CASE("evidence text: two different values are never shown the same",
          "[p1.1.1][evidence-text]") {
  // The values a replacement character would merge, and the value that would
  // spell the escape literally if the backslash were not escaped itself.
  const std::string values[] = {"SYN-\xE9", "SYN-\xE8", "SYN-\xEF\xBF\xBD", "SYN-\\xE9",
                                "SYN-\\\\xE9", "SYN-?"};
  std::set<std::string> shown;
  for (const auto &v : values) {
    shown.insert(evidence_text(v).text);
  }
  CHECK(shown.size() == std::size(values));
}

TEST_CASE("evidence text: a long value is cut at a character and says so",
          "[p1.1.1][evidence-text]") {
  const std::string longer(kMaxWireText + 10, 'A');
  const auto out = evidence_text(longer);
  CHECK(out.truncated);
  CHECK(out.text.starts_with(std::string(kMaxWireText, 'A')));
  CHECK(out.text.ends_with("[+10 bytes]"));

  // A two-byte character across the bound is left out whole, not split.
  std::string straddling(kMaxWireText - 1, 'B');
  straddling += "\xC3\xA9";
  const auto cut = evidence_text(straddling);
  CHECK(cut.truncated);
  CHECK(well_formed_utf8(cut.text));
  CHECK(cut.text.ends_with("[+2 bytes]"));
  CHECK_FALSE(evidence_text(std::string(kMaxWireText, 'C')).truncated);
}

TEST_CASE("journal: an event with invalid UTF-8 is a failed journal, never a silent loss",
          "[p1.1.1][evidence-text][journal]") {
  // The safety net under evidence_text(): text that bypassed it cannot be
  // written as JSON, and the journal says so instead of dropping the event.
  faulthex::fixtures::RunDirectory dir(std::filesystem::temp_directory_path(), "faulthex-p111-utf8",
                                       faulthex::fixtures::RunDirectory::OnDestroy::remove);
  faulthex::trace::Journal journal(dir.root());
  (void)journal.record("order_received", nlohmann::json{{"cl_ord_id", std::string("SYN-\xE9")}});
  const auto finished = journal.finish();
  CHECK_FALSE(finished.has_value());
  CHECK(journal.failed());
  CHECK(journal.failure().find("order_received") != std::string::npos);
}

TEST_CASE("evidence text: the C4 cases one by one", "[p1.1.1][evidence-text]") {
  using faulthex::serve::evidence_text;
  // 1. Different invalid sequences stay different.
  CHECK(evidence_text("SYN-\xE9").text != evidence_text("SYN-\xE8").text);
  CHECK(evidence_text("\xC0\xAF").text != evidence_text("\xC0\xAE").text);
  // 2. Ordinary text that spells an escape keeps its own identity: its
  // backslash is escaped, so it cannot read as the byte.
  CHECK(evidence_text("SYN-\xE9").text == "SYN-\\xE9");
  CHECK(evidence_text("SYN-\\xE9").text == "SYN-\\x5CxE9");
  // 3. A well-formed U+FFFD is kept as it is, and is not the invalid byte.
  const auto replacement = evidence_text("SYN-\xEF\xBF\xBD");
  CHECK(replacement.text == "SYN-\xEF\xBF\xBD");
  CHECK_FALSE(replacement.escaped);
  CHECK(replacement.text != evidence_text("SYN-\xE9").text);
  // 5. Cutting is never silent: two long values alike in their first bytes
  // and their length are shown alike, and both are marked truncated, so the
  // text is not offered as their identity (which is compared on the bytes;
  // see test_identity).
  const auto a = evidence_text(std::string(200, 'A') + "1");
  const auto b = evidence_text(std::string(200, 'A') + "2");
  CHECK(a.text == b.text);
  CHECK(a.truncated);
  CHECK(b.truncated);
  // A value short enough to be shown whole never looks like a cut one: the
  // cut text is longer than the bound, so the same text would itself be cut.
  CHECK_FALSE(evidence_text(a.text).text == a.text);
  // 8. Well-formed UTF-8 within the bound is unchanged (compatibility).
  for (const std::string value : {"SYN-ORD-0001", "caf\xC3\xA9", "\xE2\x82\xAC"}) {
    CAPTURE(value);
    CHECK(evidence_text(value).text == value);
  }
}
