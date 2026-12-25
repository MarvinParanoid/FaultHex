// F-M16: one Session Reject or BusinessMessageReject record as it is written
// to events.jsonl and summary.json (SR-09, SR-11, SR-12, SR-13).

#include "serve/run_support.hpp"

#include <catch2/catch_test_macros.hpp>

using faulthex::fixtures::SessionMessageRecord;
using faulthex::serve::detail::to_json;

namespace {

SessionMessageRecord reject_record(std::string msg_type) {
  SessionMessageRecord r;
  r.ordinal = 3;
  r.direction = SessionMessageRecord::Direction::outbound;
  r.msg_type = std::move(msg_type);
  r.msg_seq_num = 3;
  return r;
}

} // namespace

TEST_CASE("session evidence: a Reject keeps its references and a known reason", "[m1.1][session_reject]") {
  auto r = reject_record("3");
  r.ref_seq_num = 2;
  r.ref_tag_id = 660;
  r.ref_msg_type = "D";
  r.reason = 5;
  r.text_present = true;
  const auto j = to_json(r);
  CHECK(j.at("direction") == "outbound");
  CHECK(j.at("observed_as") == "handed_to_session");
  CHECK(j.at("ref_seq_num") == 2);
  CHECK(j.at("ref_tag_id") == 660);
  CHECK(j.at("ref_msg_type") == "D");
  CHECK(j.at("ref_msg_type_name") == "NewOrderSingle");
  CHECK(j.at("session_reject_reason") == 5);
  CHECK(j.at("reason_description") == "Value is incorrect (out of range) for this tag");
  CHECK(j.at("correlation") == "ref_seq_num");
  CHECK(j.at("text_present") == true);
  CHECK_FALSE(j.contains("text")); // SR-12: Text(58) itself is never part of a record
  CHECK_FALSE(j.contains("business_reject_reason"));
}

TEST_CASE("session evidence: a Reject without its optional fields has no keys for them", "[m1.1][session_reject]") {
  // SR-11: only RefSeqNum is required on a Reject; nothing else is invented.
  auto r = reject_record("3");
  r.direction = SessionMessageRecord::Direction::inbound;
  const auto j = to_json(r);
  CHECK(j.at("direction") == "inbound");
  CHECK_FALSE(j.contains("observed_as"));
  for (const char *key : {"ref_seq_num", "ref_tag_id", "ref_msg_type", "session_reject_reason", "reason_description"}) {
    CAPTURE(key);
    CHECK_FALSE(j.contains(key));
  }
  // SR-07: without RefSeqNum and RefMsgType nothing ties it to a message.
  CHECK(j.at("correlation") == "none");
  CHECK(j.at("text_present") == false);
}

TEST_CASE("session evidence: an unknown reason code is kept and called unknown", "[m1.1][session_reject]") {
  // SR-13
  auto r = reject_record("3");
  r.ref_seq_num = 2;
  r.reason = 42;
  const auto j = to_json(r);
  CHECK(j.at("session_reject_reason") == 42);
  CHECK(j.at("reason_description") == "unknown code");
}

TEST_CASE("session evidence: a BusinessMessageReject is not a Session Reject", "[m1.1][session_reject]") {
  // SR-09
  auto r = reject_record("j");
  r.ref_seq_num = 2;
  r.ref_msg_type = "F";
  r.reason = 3;
  r.ref_id_present = true;
  const auto j = to_json(r);
  CHECK(j.at("msg_type") == "j");
  CHECK(j.at("business_reject_reason") == 3);
  CHECK(j.at("business_reject_ref_id_present") == true);
  CHECK_FALSE(j.contains("session_reject_reason"));
  CHECK_FALSE(j.contains("ref_tag_id"));
}
