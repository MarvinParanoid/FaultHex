// M0.2 -- StreamFramer.
//
// Test discipline (lesson D1 from M0.1R): every negative case is paired with a
// positive control built from the same helper, so a test can only fail for the
// reason it names. Where a failure mode has a specific identity -- an error
// kind, a byte offset, a tag number -- the test asserts that identity rather
// than merely "something went wrong".

#include "faulthex/wire/framer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <quickfix/fix44/ExecutionReport.h>
#include <quickfix/fix44/Logon.h>
#include <quickfix/fix44/ResendRequest.h>
#include <quickfix/fix44/SequenceReset.h>

#include <algorithm>
#include <fstream>
#include <numeric>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "faulthex/build_info.hpp"

using faulthex::wire::Frame;
using faulthex::wire::FrameError;
using faulthex::wire::FrameErrorKind;
using faulthex::wire::kSoh;
using faulthex::wire::Limits;
using faulthex::wire::StreamFramer;

namespace {

/// Builds a well-formed FIX 4.4 frame with a correct BodyLength and CheckSum,
/// so tests can perturb exactly one property at a time.
std::string make_frame(const std::string &body_with_soh, std::string begin_string = "FIX.4.4") {
  const std::string head = "8=" + begin_string + std::string(1, kSoh) + "9="
                           + std::to_string(body_with_soh.size()) + std::string(1, kSoh);
  const std::string without_trailer = head + body_with_soh;
  unsigned sum = 0;
  for (const char c : without_trailer) {
    sum += static_cast<unsigned char>(c);
  }
  char trailer[8];
  std::snprintf(trailer, sizeof trailer, "10=%03u%c", sum % 256U, kSoh);
  return without_trailer + trailer;
}

std::string soh_join(const std::vector<std::string> &fields) {
  std::string out;
  for (const auto &f : fields) {
    out += f;
    out += kSoh;
  }
  return out;
}

/// A representative ExecutionReport body: the M0 partial fill.
std::string trade_body() {
  return soh_join({"35=8", "34=3", "49=BROKER", "52=20260101-00:00:00", "56=CLIENT", "6=10", "14=40", "17=TRADE-001",
                   "31=10", "32=40", "37=BROKER-001", "38=100", "39=1", "54=1", "150=F", "151=60"});
}

std::string trade_frame() { return make_frame(trade_body()); }

/// Drains every frame the framer can produce right now.
std::vector<Frame> drain(StreamFramer &framer) {
  std::vector<Frame> out;
  while (true) {
    auto next = framer.next();
    REQUIRE(next.has_value());
    if (!next->has_value()) {
      return out;
    }
    out.push_back(std::move(**next));
  }
}

/// Feeds `input` in chunks of `chunk` bytes and returns everything decoded.
std::vector<Frame> feed_in_chunks(std::string_view input, std::size_t chunk) {
  StreamFramer framer;
  std::vector<Frame> frames;
  for (std::size_t i = 0; i < input.size(); i += chunk) {
    REQUIRE(framer.append(input.substr(i, std::min(chunk, input.size() - i))).has_value());
    auto batch = drain(framer);
    frames.insert(frames.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
  }
  REQUIRE(framer.finish().has_value());
  return frames;
}

/// Feeds the whole input and expects a specific decode failure.
FrameError expect_error(std::string_view input, FrameErrorKind kind) {
  StreamFramer framer;
  auto appended = framer.append(input);
  if (!appended) {
    CHECK(appended.error().kind == kind);
    return appended.error();
  }
  auto next = framer.next();
  REQUIRE_FALSE(next.has_value());
  CHECK(next.error().kind == kind);
  return next.error();
}

std::string with_soh(std::string text) {
  std::ranges::replace(text, '|', kSoh);
  return text;
}

} // namespace

// ---------------------------------------------------------------------------
// Positive controls. If any of these break, every negative test below becomes
// meaningless, so they come first.
// ---------------------------------------------------------------------------

TEST_CASE("a complete frame decodes and is reproduced byte for byte", "[wire][framer]") {
  const std::string input = trade_frame();

  StreamFramer framer;
  REQUIRE(framer.append(input).has_value());
  const std::vector<Frame> frames = drain(framer);

  REQUIRE(frames.size() == 1);
  CHECK(frames[0].bytes == input);
  CHECK(framer.buffered() == 0);
  CHECK(framer.finish().has_value());

  const auto &meta = frames[0].meta;
  CHECK(meta.msg_type == "8");
  CHECK(meta.seq_num == 3);
  CHECK(meta.exec_id == "TRADE-001");
  CHECK(meta.exec_type == "F");
  CHECK(meta.cum_qty == 40);
  CHECK_FALSE(meta.poss_dup);
  CHECK(meta.sending_time == "20260101-00:00:00");
  CHECK_FALSE(meta.orig_sending_time.has_value());
}

TEST_CASE("real QuickFIX output is accepted unchanged", "[wire][framer][quickfix]") {
  // The framer must agree with the engine it will sit between. These frames are
  // produced by the pinned QuickFIX, not hand-written, so an assumption about
  // field order or numeric rendering cannot quietly diverge from reality.
  const auto stamp = [](FIX::Message &m, const char *sender, const char *target, FIX::SEQNUM seq) {
    FIX::Header &h = m.getHeader();
    h.setField(FIX::SenderCompID(sender));
    h.setField(FIX::TargetCompID(target));
    h.setField(FIX::MsgSeqNum(seq));
    h.setField(FIX::SendingTime(FIX::UtcTimeStamp(0, 0, 0, 1, 1, 2026)));
  };

  FIX44::ExecutionReport report(
      FIX::OrderID("BROKER-001"),
      FIX::ExecID("TRADE-001"),
      FIX::ExecType(FIX::ExecType_TRADE),
      FIX::OrdStatus(FIX::OrdStatus_PARTIALLY_FILLED),
      FIX::Side(FIX::Side_BUY),
      FIX::LeavesQty(60),
      FIX::CumQty(40),
      FIX::AvgPx(10.00));
  report.set(FIX::LastQty(40));
  report.set(FIX::LastPx(10.00));
  report.set(FIX::Text("plain ascii text, no SOH here"));
  stamp(report, "BROKER", "CLIENT", 3);

  FIX44::Logon logon(FIX::EncryptMethod(0), FIX::HeartBtInt(5));
  stamp(logon, "CLIENT", "BROKER", 1);

  FIX44::ResendRequest resend(FIX::BeginSeqNo(3), FIX::EndSeqNo(0));
  stamp(resend, "CLIENT", "BROKER", 2);

  FIX44::SequenceReset reset(FIX::NewSeqNo(5));
  reset.set(FIX::GapFillFlag(true));
  reset.getHeader().setField(FIX::PossDupFlag(true));
  reset.getHeader().setField(FIX::OrigSendingTime(FIX::UtcTimeStamp(0, 0, 0, 1, 1, 2026)));
  stamp(reset, "BROKER", "CLIENT", 4);

  struct Case {
    const char *name;
    std::string wire;
  };
  const std::vector<Case> cases{
      {"ExecutionReport", report.toString()},
      {"Logon", logon.toString()},
      {"ResendRequest", resend.toString()},
      {"SequenceReset", reset.toString()},
  };

  for (const auto &[name, wire] : cases) {
    INFO("message: " << name);
    StreamFramer framer;
    REQUIRE(framer.append(wire).has_value());
    const std::vector<Frame> frames = drain(framer);
    REQUIRE(frames.size() == 1);
    CHECK(frames[0].bytes == wire);
    CHECK_FALSE(frames[0].meta.msg_type.empty());
    CHECK(frames[0].meta.seq_num != 0);
  }

  // Field-level expectations that later milestones depend on.
  StreamFramer framer;
  REQUIRE(framer.append(cases[0].wire).has_value());
  const auto trade = drain(framer);
  REQUIRE(trade.size() == 1);
  CHECK(trade[0].meta.msg_type == "8");
  CHECK(trade[0].meta.exec_id == "TRADE-001");
  CHECK(trade[0].meta.exec_type == "F");
  CHECK(trade[0].meta.cum_qty == 40);
  CHECK_FALSE(trade[0].meta.poss_dup);

  StreamFramer replay_framer;
  REQUIRE(replay_framer.append(cases[3].wire).has_value());
  const auto replay = drain(replay_framer);
  REQUIRE(replay.size() == 1);
  CHECK(replay[0].meta.poss_dup);
  CHECK(replay[0].meta.orig_sending_time.has_value());

  StreamFramer resend_framer;
  REQUIRE(resend_framer.append(cases[2].wire).has_value());
  const auto rr = drain(resend_framer);
  REQUIRE(rr.size() == 1);
  CHECK(rr[0].meta.begin_seq_no == 3);
  CHECK(rr[0].meta.end_seq_no == 0);
}

TEST_CASE("plain ASCII Text is passed through untouched", "[wire][framer]") {
  const std::string text = "Order rejected: price 10.00 > limit; see note (a|b) #4";
  std::string body = trade_body();
  body += "58=" + text + std::string(1, kSoh);
  const std::string input = make_frame(body);

  StreamFramer framer;
  REQUIRE(framer.append(input).has_value());
  const std::vector<Frame> frames = drain(framer);
  REQUIRE(frames.size() == 1);
  CHECK(frames[0].bytes == input);
  CHECK(frames[0].bytes.find(text) != std::string::npos);
}

// ---------------------------------------------------------------------------
// Fragmentation: the framer must not depend on recv() boundaries.
// ---------------------------------------------------------------------------

TEST_CASE("fragmentation never changes the decoded result", "[wire][framer]") {
  const std::string a = trade_frame();
  const std::string b = make_frame(soh_join({"35=0", "34=4", "49=CLIENT", "56=BROKER"}));
  const std::string input = a + b;

  SECTION("one byte at a time") {
    const std::vector<Frame> frames = feed_in_chunks(input, 1);
    REQUIRE(frames.size() == 2);
    CHECK(frames[0].bytes == a);
    CHECK(frames[1].bytes == b);
  }

  SECTION("every chunk size from 1 to the whole stream") {
    for (std::size_t chunk = 1; chunk <= input.size(); ++chunk) {
      INFO("chunk size " << chunk);
      const std::vector<Frame> frames = feed_in_chunks(input, chunk);
      REQUIRE(frames.size() == 2);
      REQUIRE(frames[0].bytes == a);
      REQUIRE(frames[1].bytes == b);
    }
  }

  SECTION("every single split position, both halves in order") {
    for (std::size_t split = 0; split <= input.size(); ++split) {
      INFO("split at " << split);
      StreamFramer framer;
      REQUIRE(framer.append(std::string_view{input}.substr(0, split)).has_value());
      std::vector<Frame> frames = drain(framer);
      REQUIRE(framer.append(std::string_view{input}.substr(split)).has_value());
      auto rest = drain(framer);
      frames.insert(frames.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));

      REQUIRE(framer.finish().has_value());
      REQUIRE(frames.size() == 2);
      REQUIRE(frames[0].bytes + frames[1].bytes == input);
    }
  }
}

TEST_CASE("coalesced frames are all drained from one append", "[wire][framer]") {
  std::string input;
  std::vector<std::string> expected;
  for (int i = 1; i <= 5; ++i) {
    expected.push_back(make_frame(soh_join({"35=0", "34=" + std::to_string(i), "49=CLIENT", "56=BROKER"})));
    input += expected.back();
  }

  StreamFramer framer;
  REQUIRE(framer.append(input).has_value());
  const std::vector<Frame> frames = drain(framer);

  REQUIRE(frames.size() == expected.size());
  for (std::size_t i = 0; i < frames.size(); ++i) {
    CHECK(frames[i].bytes == expected[i]);
    CHECK(frames[i].meta.seq_num == i + 1);
  }
  const std::string rebuilt =
      std::accumulate(frames.begin(), frames.end(), std::string{}, [](std::string acc, const Frame &f) {
        return acc + f.bytes;
      });
  CHECK(rebuilt == input);
}

TEST_CASE("a trailing partial frame is retained, not guessed at", "[wire][framer]") {
  const std::string whole = trade_frame();
  const std::string tail = whole.substr(0, whole.size() / 2);

  StreamFramer framer;
  REQUIRE(framer.append(whole + tail).has_value());
  const std::vector<Frame> frames = drain(framer);

  REQUIRE(frames.size() == 1);
  CHECK(frames[0].bytes == whole);
  CHECK(framer.buffered() == tail.size());

  // EOF here must be reported, not silently accepted.
  const auto finished = framer.finish();
  REQUIRE_FALSE(finished.has_value());
  CHECK(finished.error().kind == FrameErrorKind::incomplete_at_eof);
}

TEST_CASE("an empty feed cannot spin", "[wire][framer]") {
  StreamFramer framer;
  for (int i = 0; i < 100; ++i) {
    REQUIRE(framer.append("").has_value());
    auto next = framer.next();
    REQUIRE(next.has_value());
    CHECK_FALSE(next->has_value());
  }
  CHECK(framer.buffered() == 0);
  CHECK(framer.finish().has_value());
}

// ---------------------------------------------------------------------------
// Malformed input. Each case starts from a frame that is known to decode.
// ---------------------------------------------------------------------------

TEST_CASE("header defects are rejected with the right identity", "[wire][framer]") {
  REQUIRE(StreamFramer{}.append(trade_frame()).has_value()); // control: the base frame is valid

  SECTION("stream does not start with 8=") {
    expect_error(with_soh("35=8|34=1|"), FrameErrorKind::malformed_begin_string);
    expect_error(with_soh("X=FIX.4.4|9=5|"), FrameErrorKind::malformed_begin_string);
  }

  SECTION("unsupported BeginString") {
    const auto err = expect_error(make_frame(trade_body(), "FIX.4.2"), FrameErrorKind::unsupported_begin_string);
    CHECK(err.detail.find("FIX.4.2") != std::string::npos);
    expect_error(make_frame(trade_body(), "FIXT.1.1"), FrameErrorKind::unsupported_begin_string);
  }

  SECTION("tag 9 does not directly follow tag 8") {
    expect_error(with_soh("8=FIX.4.4|35=8|34=1|"), FrameErrorKind::malformed_body_length);
  }

  SECTION("BodyLength is not a bare unsigned decimal") {
    for (const char *bad : {"+12", "-12", " 12", "12 ", "0012", "1.2", "abc", "0x10"}) {
      INFO("BodyLength value: " << bad);
      expect_error(with_soh(std::string{"8=FIX.4.4|9="} + bad + "|35=8|34=1|10=000|"),
                   FrameErrorKind::malformed_body_length);
    }
  }

  SECTION("empty BodyLength") {
    expect_error(with_soh("8=FIX.4.4|9=|35=8|34=1|10=000|"), FrameErrorKind::malformed_body_length);
  }

  SECTION("BodyLength zero or oversized") {
    expect_error(with_soh("8=FIX.4.4|9=0|10=000|"), FrameErrorKind::body_length_too_large);
    expect_error(with_soh("8=FIX.4.4|9=65537|35=8|34=1|"), FrameErrorKind::body_length_too_large);
    expect_error(with_soh("8=FIX.4.4|9=9999999999999|35=8|34=1|"), FrameErrorKind::malformed_body_length);
  }

  SECTION("header never terminates") {
    StreamFramer framer;
    REQUIRE(framer.append("8=" + std::string(512, 'A')).has_value());
    const auto next = framer.next();
    REQUIRE_FALSE(next.has_value());
    CHECK(next.error().kind == FrameErrorKind::header_too_large);
  }
}

TEST_CASE("trailer and checksum defects are rejected", "[wire][framer]") {
  const std::string good = trade_frame();

  SECTION("checksum mismatch") {
    std::string bad = good;
    bad[bad.size() - 2] = bad[bad.size() - 2] == '0' ? '1' : '0';
    REQUIRE(bad != good);
    const auto err = expect_error(bad, FrameErrorKind::checksum_mismatch);
    CHECK(err.offset == good.size() - faulthex::wire::kTrailerBytes);
  }

  SECTION("BodyLength disagrees with where the trailer actually is") {
    const std::string body = trade_body();
    const auto head_for = [](std::size_t declared) {
      return "8=FIX.4.4" + std::string(1, kSoh) + "9=" + std::to_string(declared) + std::string(1, kSoh);
    };
    const std::string real_trailer = "10=000" + std::string(1, kSoh);

    // One too small: the claimed trailer position is already available and
    // holds the wrong bytes, so this is rejected immediately.
    expect_error(head_for(body.size() - 1) + body + real_trailer, FrameErrorKind::malformed_trailer);

    // One too large: the framer must NOT reject yet -- it legitimately has one
    // byte too few to inspect the claimed trailer position. Declaring a stream
    // malformed before the evidence has arrived would be a false positive.
    {
      StreamFramer framer;
      REQUIRE(framer.append(head_for(body.size() + 1) + body + real_trailer).has_value());
      const auto pending = framer.next();
      REQUIRE(pending.has_value());
      CHECK_FALSE(pending->has_value());

      // Once the missing byte arrives, the mismatch is detected.
      REQUIRE(framer.append("X").has_value());
      const auto decided = framer.next();
      REQUIRE_FALSE(decided.has_value());
      CHECK(decided.error().kind == FrameErrorKind::malformed_trailer);
    }
  }

  SECTION("trailer is not 10=") {
    const std::string body = trade_body();
    const std::string head = "8=FIX.4.4" + std::string(1, kSoh) + "9=" + std::to_string(body.size())
                             + std::string(1, kSoh);
    expect_error(head + body + "99=123" + std::string(1, kSoh), FrameErrorKind::malformed_trailer);
  }

  SECTION("checksum is not three digits terminated by SOH") {
    const std::string body = trade_body();
    const std::string head = "8=FIX.4.4" + std::string(1, kSoh) + "9=" + std::to_string(body.size())
                             + std::string(1, kSoh);
    expect_error(head + body + "10=12X" + std::string(1, kSoh), FrameErrorKind::malformed_trailer);
    expect_error(head + body + "10=123X", FrameErrorKind::malformed_trailer);
  }

  SECTION("a payload containing \"10=\" does not desynchronise framing") {
    const std::string body = trade_body() + "58=literal 10=999 inside text" + std::string(1, kSoh);
    const std::string input = make_frame(body);

    StreamFramer framer;
    REQUIRE(framer.append(input).has_value());
    const std::vector<Frame> frames = drain(framer);
    REQUIRE(frames.size() == 1);
    CHECK(frames[0].bytes == input);
  }
}

TEST_CASE("body field defects are rejected", "[wire][framer]") {
  SECTION("field without '='") {
    expect_error(make_frame(soh_join({"35=8", "34=1", "nonsense"})), FrameErrorKind::malformed_field);
  }

  SECTION("value not SOH-terminated inside the body") {
    const std::string body = "35=8" + std::string(1, kSoh) + "34=1";
    expect_error(make_frame(body), FrameErrorKind::malformed_field);
  }

  SECTION("empty value") {
    expect_error(make_frame(soh_join({"35=8", "34=1", "17="})), FrameErrorKind::malformed_field);
  }

  SECTION("non-numeric or padded tag") {
    for (const char *bad : {"abc=1", "0=1", "01=1", "-1=1", "+1=1"}) {
      INFO("field: " << bad);
      expect_error(make_frame(soh_join({"35=8", "34=1", bad})), FrameErrorKind::malformed_field);
    }
  }

  SECTION("MsgType must be the first body field") {
    expect_error(make_frame(soh_join({"34=1", "35=8"})), FrameErrorKind::malformed_field);
  }

  SECTION("MsgSeqNum must be numeric") {
    expect_error(make_frame(soh_join({"35=8", "34=abc"})), FrameErrorKind::malformed_field);
  }
}

TEST_CASE("required metadata must be present", "[wire][framer]") {
  // Control: both present decodes.
  {
    StreamFramer framer;
    REQUIRE(framer.append(make_frame(soh_join({"35=0", "34=7"}))).has_value());
    CHECK(drain(framer).size() == 1);
  }
  expect_error(make_frame(soh_join({"35=0", "49=CLIENT"})), FrameErrorKind::missing_required_metadata);
}

TEST_CASE("repeated critical tags are rejected rather than resolved", "[wire][framer]") {
  // Control: each critical tag once is fine.
  {
    StreamFramer framer;
    REQUIRE(framer.append(trade_frame()).has_value());
    CHECK(drain(framer).size() == 1);
  }

  for (const int repeated : faulthex::wire::critical_tags()) {
    INFO("repeated tag " << repeated);
    std::vector<std::string> fields{"35=8", "34=1"};
    fields.push_back(std::to_string(repeated) + "=1");
    fields.push_back(std::to_string(repeated) + "=2");
    const auto err = expect_error(make_frame(soh_join(fields)), FrameErrorKind::duplicate_critical_tag);
    CHECK(err.detail.find(std::to_string(repeated)) != std::string::npos);
  }
}

TEST_CASE("length-prefixed DATA fields are reported as unsupported, not mis-framed", "[wire][framer]") {
  // A RawData field whose value contains SOH. Framing still finds the exact
  // frame boundary from BodyLength; only the metadata scan refuses it.
  const std::string body =
      soh_join({"35=8", "34=1"}) + "95=5" + std::string(1, kSoh) + "96=a" + std::string(1, kSoh) + "b" + std::string(1, kSoh);
  const std::string input = make_frame(body);

  const auto err = expect_error(input, FrameErrorKind::unsupported_data_field);
  CHECK(err.detail.find("95") != std::string::npos);

  for (const int data_tag : faulthex::wire::data_field_tags()) {
    INFO("data field tag " << data_tag);
    expect_error(make_frame(soh_join({"35=8", "34=1", std::to_string(data_tag) + "=1"})),
                 FrameErrorKind::unsupported_data_field);
  }
}

TEST_CASE("the unsupported-tag list matches the pinned FIX44 dictionary", "[wire][framer][quickfix]") {
  // Guards the hardcoded list against a dependency-pin change: if upstream's
  // dictionary ever gains or loses a length/data pair, this fails rather than
  // letting the framer silently accept something it cannot scan.
  std::ifstream xml{std::string{faulthex::build_info().fix44_dictionary}};
  REQUIRE(xml.is_open());
  const std::string text{std::istreambuf_iterator<char>{xml}, std::istreambuf_iterator<char>{}};
  REQUIRE_FALSE(text.empty());

  const std::regex field_re{R"(<field number='(\d+)' name='(\w+)' type='(\w+)')"};
  std::set<int> from_dictionary;
  for (auto it = std::sregex_iterator{text.begin(), text.end(), field_re}; it != std::sregex_iterator{}; ++it) {
    const int number = std::stoi((*it)[1].str());
    const std::string name = (*it)[2].str();
    const std::string type = (*it)[3].str();
    if (type == "DATA") {
      from_dictionary.insert(number);
    } else if (type == "LENGTH" && name != "BodyLength" && name != "MaxMessageSize") {
      from_dictionary.insert(number);
    }
  }
  REQUIRE(from_dictionary.size() == 32); // 16 DATA fields plus 16 LENGTH partners

  const auto declared = faulthex::wire::data_field_tags();
  const std::set<int> from_code{declared.begin(), declared.end()};
  CHECK(from_code == from_dictionary);

  // BodyLength and MaxMessageSize are typed LENGTH but must stay accepted:
  // tag 9 is the header, and tag 383 is an ordinary Logon field.
  CHECK(from_code.find(9) == from_code.end());
  CHECK(from_code.find(383) == from_code.end());
  StreamFramer framer;
  REQUIRE(framer.append(make_frame(soh_join({"35=A", "34=1", "98=0", "108=5", "383=8192"}))).has_value());
  CHECK(drain(framer).size() == 1);
}

// ---------------------------------------------------------------------------
// Resource bounds and poisoning.
// ---------------------------------------------------------------------------

TEST_CASE("buffered bytes are bounded", "[wire][framer]") {
  const Limits limits{.max_header_bytes = 256, .max_body_length = 64 * 1024, .max_buffered_bytes = 1024};
  StreamFramer framer{limits};

  // Control: staying under the limit is accepted.
  REQUIRE(framer.append(std::string(1000, 'x').insert(0, "8=FIX.4.4")).has_value());

  const auto overflowed = framer.append(std::string(512, 'y'));
  REQUIRE_FALSE(overflowed.has_value());
  CHECK(overflowed.error().kind == FrameErrorKind::buffer_overflow);
}

TEST_CASE("a long run of bytes cannot grow the buffer without bound", "[wire][framer]") {
  StreamFramer framer; // default 256 KiB
  const std::string junk(16 * 1024, 'A');
  bool stopped = false;
  for (int i = 0; i < 64 && !stopped; ++i) {
    if (!framer.append("8=FIX.4.4" + std::string(1, kSoh) + "9=60000" + std::string(1, kSoh) + junk)) {
      stopped = true;
    }
  }
  CHECK(stopped);
  CHECK(framer.buffered() <= framer.limits().max_buffered_bytes);
}

TEST_CASE("the framer is poisoned after an error and never resynchronises", "[wire][framer]") {
  StreamFramer framer;
  REQUIRE(framer.append(with_soh("8=FIX.4.2|9=5|35=0|34=1|")).has_value());

  const auto first = framer.next();
  REQUIRE_FALSE(first.has_value());
  const FrameErrorKind kind = first.error().kind;
  CHECK(kind == FrameErrorKind::unsupported_begin_string);
  CHECK(framer.failed());

  // Feeding a perfectly valid frame afterwards must not recover the stream.
  const auto appended = framer.append(trade_frame());
  REQUIRE_FALSE(appended.has_value());
  CHECK(appended.error().kind == kind);

  const auto again = framer.next();
  REQUIRE_FALSE(again.has_value());
  CHECK(again.error().kind == kind);

  const auto finished = framer.finish();
  REQUIRE_FALSE(finished.has_value());
  CHECK(finished.error().kind == kind);
}

TEST_CASE("error kinds have distinct names", "[wire][framer]") {
  const std::vector<FrameErrorKind> all{
      FrameErrorKind::malformed_begin_string,    FrameErrorKind::unsupported_begin_string,
      FrameErrorKind::malformed_body_length,     FrameErrorKind::body_length_too_large,
      FrameErrorKind::header_too_large,          FrameErrorKind::malformed_trailer,
      FrameErrorKind::checksum_mismatch,         FrameErrorKind::malformed_field,
      FrameErrorKind::duplicate_critical_tag,    FrameErrorKind::unsupported_data_field,
      FrameErrorKind::missing_required_metadata, FrameErrorKind::buffer_overflow,
      FrameErrorKind::incomplete_at_eof,
  };
  std::set<std::string_view> names;
  for (const auto kind : all) {
    const std::string_view name = faulthex::wire::to_string(kind);
    INFO("kind " << static_cast<int>(kind));
    CHECK(name != "unknown");
    names.insert(name);
  }
  CHECK(names.size() == all.size());
}
