// M1.3 T16: Application Replay on the broker engine itself. The replay keeps
// its own copy of the message and the number it first went out under; neither
// lives in the bounded record of outbound messages (F-M115), which this test
// overflows deterministically. Loopback only, synthetic identifiers.

#include "experiment_harness.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <set>
#include <string>
#include <vector>

namespace faulthex::test {

// T16: the replay keeps its own copy and its own number; neither lives in the
// bounded record of outbound messages (F-M115). Driven on the engine itself,
// so that the record overflows deterministically.
TEST_CASE("M1.3 T16: a replay after the outbound record has dropped its source", "[serve][replay][m1.3]") {
  Experiment fx("m13-replay-eviction");
  REQUIRE(fx.wait_logon());
  REQUIRE(fx.client().send_order(fixture_order()).has_value());
  REQUIRE(fx.broker().wait_order(kEventTimeout));
  REQUIRE(fx.broker().acknowledge().has_value());
  REQUIRE(fx.broker().fill("TRADE-M13", 40, model::Price::from_scaled(1000)).has_value());
  const auto issued = fx.broker().issued_report("TRADE-M13");
  REQUIRE(issued.has_value());
  const auto source = fx.broker().send_report_observed(*issued, true);
  REQUIRE(source.has_value());
  REQUIRE(source->observed);
  REQUIRE(source->retained.has_value());
  CHECK(fx.broker().retained_messages() == 1); // the plain sends before it kept nothing
  constexpr std::size_t kMore = fixtures::SessionMessageLog::kCapacity + 8;
  for (std::size_t k = 0; k < kMore; ++k) {
    REQUIRE(fx.broker().repeat("TRADE-M13").has_value());
  }
  const auto replay = fx.broker().replay(*source->retained, fixtures::ReplayOptions{.poss_resend = false});
  REQUIRE(replay.has_value());
  CHECK(replay->observed);
  CHECK(replay->session_ordinal == source->session_ordinal);
  CHECK(replay->msg_seq_num == source->msg_seq_num + kMore + 1);
  CHECK(fx.broker().retained_mismatch(*source->retained, *issued) == "");
  // R-2 refuses what is not the report first sent: another ExecID or
  // quantity, or a handle under which nothing is retained.
  auto other = *issued;
  other.exec_id = "TRADE-M13-OTHER";
  CHECK_FALSE(fx.broker().retained_mismatch(*source->retained, other).empty());
  other = *issued;
  other.last_qty = model::Quantity{41};
  CHECK_FALSE(fx.broker().retained_mismatch(*source->retained, other).empty());
  CHECK(fx.broker().retained_mismatch(*source->retained + 1, *issued) == "no message is retained under that handle");
  CHECK(fx.broker().retained_messages() == 1); // repeats and the replay keep nothing new
  // Trade reports only: the fill, the observed send, kMore repeats, the replay.
  REQUIRE(fx.client().wait_reports(kMore + 3, kEventTimeout));
  const auto frames = fx.observer().frames(wire::Direction::BrokerToClient, "8");
  const auto body = [](const std::string &bytes) {
    std::vector<std::string> out;
    for (std::size_t at = 0; at < bytes.size();) {
      const auto end = bytes.find('\x01', at);
      const auto field = bytes.substr(at, end - at);
      const auto t = std::stoi(field.substr(0, field.find('=')));
      const std::set<int> header{8, 9, 10, 34, 35, 49, 52, 56, 43, 97, 122};
      if (!header.contains(t)) {
        out.push_back(field);
      }
      at = end == std::string::npos ? bytes.size() : end + 1;
    }
    return out;
  };
  const auto with_seq = [&](std::uint64_t seq) {
    const auto found = std::ranges::find_if(frames, [&](const RelayObserver::Seen &s) {
      return s.bytes.find(std::format("\x01" "34={}\x01", seq)) != std::string::npos;
    });
    REQUIRE(found != frames.end());
    return found->bytes;
  };
  const auto first = with_seq(source->msg_seq_num);
  const auto again = with_seq(replay->msg_seq_num);
  CHECK(body(first) == body(again));
  CHECK(again.find("\x01" "43=") == std::string::npos);
  CHECK(again.find("\x01" "97=") == std::string::npos);
}

} // namespace faulthex::test
