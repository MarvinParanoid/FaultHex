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
