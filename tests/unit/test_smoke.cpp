// M0.1 smoke test.
//
// Purpose: prove the pinned toolchain actually links and exercises every
// third-party component FaultHex depends on. Each check is written so that it
// fails if the dependency is absent OR silently degraded -- in particular the
// FIX data dictionary checks assert both that a valid message is accepted and
// that an invalid one is rejected, so a disabled validator cannot pass.

#include "faulthex/build_info.hpp"
#include "faulthex/exit_code.hpp"

#include <catch2/catch_test_macros.hpp>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <nlohmann/json.hpp>

#include <quickfix/DataDictionary.h>
#include <quickfix/Message.h>
#include <quickfix/Session.h>
#include <quickfix/fix44/ExecutionReport.h>

#include <filesystem>
#include <regex>
#include <string>

namespace {

constexpr char kSoh = '\x01';

/// Builds a FIX 4.4 ExecutionReport using QuickFIX's generated classes and the
/// stock dictionary. Session-level fields are set explicitly because no Session
/// exists here; QuickFIX still computes BodyLength(9) and CheckSum(10) itself.
FIX44::ExecutionReport make_execution_report() {
  FIX44::ExecutionReport report(
      FIX::OrderID("BROKER-001"),
      FIX::ExecID("ACK-001"),
      FIX::ExecType(FIX::ExecType_NEW),
      FIX::OrdStatus(FIX::OrdStatus_NEW),
      FIX::Side(FIX::Side_BUY),
      FIX::LeavesQty(100),
      FIX::CumQty(0),
      FIX::AvgPx(0));
  report.set(FIX::ClOrdID("CLIENT-ORDER-001"));
  report.set(FIX::Symbol("TEST"));
  report.set(FIX::OrderQty(100));

  FIX::Header &header = report.getHeader();
  header.setField(FIX::SenderCompID("BROKER"));
  header.setField(FIX::TargetCompID("CLIENT"));
  header.setField(FIX::MsgSeqNum(2));
  header.setField(FIX::SendingTime(FIX::UtcTimeStamp(0, 0, 0, 1, 1, 2026)));
  return report;
}

} // namespace

TEST_CASE("build provenance is embedded", "[smoke][build]") {
  const faulthex::BuildInfo &info = faulthex::build_info();

  // The product version comes from one place, FAULTHEX_VERSION in the top
  // CMakeLists.txt; the build passes the same value here to compare with.
  CHECK(info.faulthex_version == FAULTHEX_EXPECTED_VERSION);
  CHECK(info.quickfix_commit == "2ce8a60667d95a55cdc57a210f165e19cb757126");
  CHECK(info.asio_commit == "190a8d8daf1cc62909b4e0c72ff491ba264ca98e");
  CHECK(info.json_commit == "55f93686c01528224f448c19128836e7df245f72");
  CHECK_FALSE(info.compiler.empty());
  CHECK(faulthex::build_info_text().find(std::string{"faulthex "} + FAULTHEX_EXPECTED_VERSION + "\n") == 0);
}

TEST_CASE("the product version is MAJOR.MINOR.PATCH with an optional prerelease", "[smoke][build][version]") {
  const std::string version{faulthex::build_info().faulthex_version};
  CHECK(std::regex_match(version, std::regex{R"(^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.]+)?$)"}));
}

TEST_CASE("the build provenance carries no path of the machine that built it", "[smoke][build][dictionary]") {
  // F-W-07: the dictionary is located relative to the running executable,
  // never at a path recorded at build time.
  const std::filesystem::path recorded{faulthex::build_info().fix44_dictionary};
  CHECK(recorded == std::filesystem::path{"share/faulthex/FIX44.xml"});
  CHECK_FALSE(recorded.is_absolute());
  CHECK(faulthex::build_info_text().find(FAULTHEX_FIX44_DICTIONARY) == std::string::npos);
}

TEST_CASE("the dictionary is found beside the running executable", "[smoke][build][dictionary]") {
  // This binary lives in <build>/tests/unit; the build stages the dictionary
  // at <build>/tests/share/faulthex/FIX44.xml for exactly this lookup.
  const auto path = faulthex::fix44_dictionary_path();
  REQUIRE_FALSE(path.empty());
  CHECK(path.filename() == "FIX44.xml");
  CHECK(path.parent_path().filename() == "faulthex");
  CHECK(path.parent_path().parent_path().filename() == "share");
  auto preferred = path;
  preferred.make_preferred();
  CHECK(path.native() == preferred.native()); // one kind of separator, the platform's
  CHECK(faulthex::fix44_dictionary_available());
  CHECK(faulthex::build_info_text().find(path.string()) != std::string::npos);
  CHECK(faulthex::build_info_text().find("(missing)") == std::string::npos);
}

TEST_CASE("the QuickFIX patch stack is part of the build provenance", "[smoke][build]") {
  const faulthex::BuildInfo &info = faulthex::build_info();

  CHECK(info.quickfix_patch_range == "0001-0006");
  CHECK(info.quickfix_patch_count == 6);
  CHECK(info.quickfix_patch_stack == "700b81415d42f56fb138cde0246c23eace9a13ee3d5e4ff2a969840cb45e8cd8");
  CHECK(faulthex::build_info_text().find(
            "  quickfix patch 0001-0006 (6 patches, stack "
            "700b81415d42f56fb138cde0246c23eace9a13ee3d5e4ff2a969840cb45e8cd8)\n") != std::string::npos);
}

TEST_CASE("exit code contract", "[smoke][cli]") {
  STATIC_CHECK(faulthex::to_int(faulthex::ExitCode::pass) == 0);
  STATIC_CHECK(faulthex::to_int(faulthex::ExitCode::fail) == 1);
  STATIC_CHECK(faulthex::to_int(faulthex::ExitCode::error) == 2);
  STATIC_CHECK(faulthex::to_int(faulthex::ExitCode::usage) == 64);
}

TEST_CASE("pinned FIX44 dictionary is present and loadable", "[smoke][quickfix]") {
  const std::filesystem::path path{FAULTHEX_FIX44_DICTIONARY};
  REQUIRE(std::filesystem::exists(path));

  const FIX::DataDictionary dictionary(path.string());
  CHECK(dictionary.getVersion() == "FIX.4.4");
  CHECK(dictionary.isMsgType("8"));   // ExecutionReport
  CHECK(dictionary.isMsgType("D"));   // NewOrderSingle
  CHECK_FALSE(dictionary.isMsgType("ZZ"));
}

TEST_CASE("QuickFIX generated messages round-trip through the wire format", "[smoke][quickfix]") {
  const FIX44::ExecutionReport report = make_execution_report();
  const std::string wire = report.toString();

  // Real SOH framing, not a pipe-delimited human rendering.
  CHECK(wire.find(kSoh) != std::string::npos);
  CHECK(wire.rfind("8=FIX.4.4", 0) == 0);
  CHECK(wire.size() >= 7);
  CHECK(wire.substr(wire.size() - 7, 3) == "10=");
  CHECK(wire.back() == kSoh);

  const FIX::DataDictionary dictionary(std::string{FAULTHEX_FIX44_DICTIONARY});
  FIX::Message parsed;
  REQUIRE_NOTHROW(parsed.setString(wire, true, &dictionary));
  REQUIRE_NOTHROW(dictionary.validate(parsed));

  CHECK(parsed.getHeader().getField(FIX::FIELD::MsgType) == "8");
  CHECK(parsed.getHeader().getField(FIX::FIELD::MsgSeqNum) == "2");
  CHECK(parsed.getField(FIX::FIELD::ExecID) == "ACK-001");
  CHECK(parsed.getField(FIX::FIELD::CumQty) == "0");
  CHECK(parsed.toString() == wire);
}

TEST_CASE("stock dictionary validation actually rejects bad messages", "[smoke][quickfix]") {
  // Guards against a silently disabled validator: if this ever stops throwing,
  // every later experiment's "QuickFIX validated it" claim becomes worthless.
  const FIX::DataDictionary dictionary(std::string{FAULTHEX_FIX44_DICTIONARY});
  const std::string wire = make_execution_report().toString();

  // Positive control. Without it the negative cases below could pass for an
  // unrelated reason, which is exactly what happened in an earlier revision of
  // this test: it validated an *unserialised* FIX44::ExecutionReport, which
  // throws RequiredTagMissing for BodyLength(9) whether or not the field under
  // test is present. Validation must run on a parsed message.
  FIX::Message valid;
  REQUIRE_NOTHROW(valid.setString(wire, true, &dictionary));
  REQUIRE_NOTHROW(dictionary.validate(valid));

  SECTION("a missing required field is rejected, naming that field") {
    FIX::Message without_exec_id;
    without_exec_id.setString(wire, true, &dictionary);
    without_exec_id.removeField(FIX::FIELD::ExecID); // required field (17)

    // Assert on the offending tag, not merely on the exception type: type alone
    // does not distinguish "ExecID is missing" from any other missing field.
    try {
      dictionary.validate(without_exec_id);
      FAIL("validate() accepted an ExecutionReport with no ExecID(17)");
    } catch (const FIX::RequiredTagMissing &e) {
      CHECK(e.field == FIX::FIELD::ExecID);
    }
  }

  SECTION("a BodyLength that disagrees with the payload is rejected at parse time") {
    FIX::Message truncated;
    CHECK_THROWS_AS(truncated.setString("8=FIX.4.4\x01" "9=5\x01" "35=8\x01", true, &dictionary),
                    FIX::InvalidMessage);
  }
}

TEST_CASE("QuickFIX session registry starts empty in a fresh process", "[smoke][quickfix]") {
  // The registry is process-global; this is why M0 runs one experiment per
  // process and serialises integration tests.
  CHECK(FIX::Session::getSessions().empty());
  CHECK_FALSE(FIX::Session::doesSessionExist(FIX::SessionID("FIX.4.4", "CLIENT", "BROKER")));
}

TEST_CASE("Asio binds an OS-assigned loopback port", "[smoke][asio]") {
  asio::io_context io;
  asio::ip::tcp::acceptor acceptor(io, asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));

  const asio::ip::tcp::endpoint bound = acceptor.local_endpoint();
  CHECK(bound.address().to_string() == "127.0.0.1");
  CHECK(bound.port() != 0);
}

TEST_CASE("nlohmann/json round-trips the journal field types we rely on", "[smoke][json]") {
  const nlohmann::json event = {
      {"event_id", 1},
      {"type", "wire.frame_observed"},
      {"seq_num", std::uint64_t{3}},
      {"cum_qty", std::int64_t{40}},
      {"poss_dup", false},
      {"exec_id", "TRADE-001"},
  };

  const nlohmann::json parsed = nlohmann::json::parse(event.dump());
  CHECK(parsed == event);
  CHECK(parsed.at("seq_num").get<std::uint64_t>() == 3U);
  CHECK(parsed.at("cum_qty").get<std::int64_t>() == 40);
  CHECK(parsed.at("exec_id").get<std::string>() == "TRADE-001");
}
