#include "endpoint.hpp"

#include "faulthex/build_info.hpp"
#include "faulthex/fixtures/listen.hpp"
#include "faulthex/fixtures/session_config.hpp"

#include <format>
#include <string_view>
#include <utility>

namespace faulthex::serve::detail {

json Endpoint::manifest() const {
  return json{{"address", kListenAddress},
              {"port", port()},
              {"requested_port", requested},
              {"effective_port", effective_json()},
              {"attempts", attempts}};
}

std::string Endpoint::statement() const {
  return port() != 0 ? std::format("the acceptor was listening on {}:{}", kListenAddress, port())
                     : std::format("the acceptor was listening on a free port of {}", kListenAddress);
}

Opened open_endpoint(const SessionConfig &session, const std::filesystem::path &out, trace::Journal &journal,
                     const std::atomic<bool> *stop, const SessionEvidence::Note &note,
                     const std::function<std::unique_ptr<fixtures::BrokerEngine>(std::string settings)> &make) {
  auto got = fixtures::listen(fixtures::ListenRequest{
      .port = session.listen_port,
      .make =
          [&](std::uint16_t port) {
            return make(fixtures::serve_acceptor_settings(
                out / "quickfix" / "store", out / "quickfix" / "log", fix44_dictionary_path(),
                fixtures::AcceptorSession{.sender_comp_id = session.sender_comp_id,
                                          .target_comp_id = session.target_comp_id,
                                          .listen_port = port,
                                          .allow_user_defined_fields = session.allow_user_defined_fields,
                                          .check_latency = session.check_latency}));
          },
      .stop = stop,
      .on_taken =
          [&](std::uint16_t port, int attempt, std::string_view detail) {
            note("port_taken", {{"port", port}, {"attempt", attempt}, {"detail", detail}});
          }});
  Opened opened;
  opened.engine = std::move(got.engine);
  opened.endpoint = Endpoint{.requested = session.listen_port, .effective = got.port, .attempts = got.attempts};
  opened.stopped = got.stopped;
  if (got.port == 0) {
    if (got.stopped) {
      return opened;
    }
    opened.error = std::move(got.error);
    if (got.port_in_use) {
      opened.error += session.listen_port != 0
                          ? ". Another process has this port: stop it, choose another session.listen_port, or use 0 "
                            "for any free port"
                          : std::format(". Every one of the {} free ports the system named was taken before it could "
                                        "be bound",
                                        got.attempts);
    }
    note("listen_failed", {{"detail", opened.error}, {"attempts", got.attempts}});
    return opened;
  }
  opened.listening_id = note("listening", {{"address", kListenAddress},
                                           {"port", got.port},
                                           {"requested_port", session.listen_port},
                                           {"attempts", got.attempts}});
  // Only now, with the port bound and the session registered, is there
  // anything to announce. Without the file the run is not ready for whoever
  // waits for it, so it does not say that it is.
  if (const auto published = journal.publish_json("ready.json", json{{"schema", "faulthex.ready/1"},
                                                                     {"address", kListenAddress},
                                                                     {"port", got.port},
                                                                     {"broker_comp_id", session.sender_comp_id},
                                                                     {"initiator_comp_id", session.target_comp_id}});
      !published) {
    opened.error = std::format("ready.json could not be written, so the run did not start: {}", published.error());
    note("ready_failed", {{"detail", opened.error}});
    return opened;
  }
  opened.ready = true;
  return opened;
}

std::string field_name(int tag) {
  const auto name = [&]() -> std::string_view {
    switch (tag) {
    case 11: return "ClOrdID";
    case 18: return "ExecInst";
    case 38: return "OrderQty";
    case 40: return "OrdType";
    case 44: return "Price";
    case 54: return "Side";
    case 55: return "Symbol";
    case 59: return "TimeInForce";
    default: return {};
    }
  }();
  return name.empty() ? std::format("tag {}", tag) : std::format("{} ({})", name, tag);
}

json arrivals_json(const fixtures::ArrivalObservation &a) {
  json differ = json::array();
  if (a.begin_string_differs) {
    differ.push_back("BeginString");
  }
  if (a.sender_comp_id_differs) {
    differ.push_back("SenderCompID");
  }
  if (a.target_comp_id_differs) {
    differ.push_back("TargetCompID");
  }
  return json{{"for_this_session", a.for_session},
              {"for_no_session", a.for_no_session},
              {"first_for_no_session_differs_in", differ},
              {"meaning", "complete FIX messages as the FIX engine logged them on arrival, whatever it did with them "
                          "afterwards. for_no_session: they named no session the engine could give them to; of the "
                          "first, the identifiers that are not the configured ones are listed, without their "
                          "values. A connection that sent no complete message, or did not begin with a Logon, is "
                          "not counted"}};
}

std::vector<std::string> explain_no_session(Termination termination, const SessionConfig &session,
                                            const Endpoint &endpoint, const fixtures::ArrivalObservation &arrivals,
                                            const std::optional<fixtures::LogonDecision> &decision, TextNotes &text) {
  if (termination != Termination::logon_timeout && termination != Termination::logon_rejected
      && termination != Termination::interrupted) {
    return {};
  }
  std::vector<std::string> out;
  const auto expected =
      std::format("Expected from the client: {}, SenderCompID {}, TargetCompID {}, on {}:{}", session.begin_string,
                  session.target_comp_id, session.sender_comp_id, kListenAddress, endpoint.port());
  if (termination == Termination::logon_rejected && decision) {
    out.emplace_back("No FIX session was established: the first Logon was refused.");
    out.push_back(std::format("{}: {}",
                              decision->by == fixtures::LogonDecision::By::sequence_policy
                                  ? "The broker's sequence policy"
                                  : "The FIX engine, before the broker saw the Logon",
                              text.put("session.sequence.detail", decision->detail, kMaxDetailText)));
    return out;
  }
  out.emplace_back(termination == Termination::logon_timeout
                       ? kNoSessionBeforeTimeout
                       : "No FIX session was established before the run was interrupted.");
  out.push_back(expected);
  if (arrivals.for_no_session > 0) {
    std::string differ;
    for (const auto &[differs, name] : {std::pair{arrivals.begin_string_differs, "BeginString (8)"},
                                        std::pair{arrivals.sender_comp_id_differs, "SenderCompID (49)"},
                                        std::pair{arrivals.target_comp_id_differs, "TargetCompID (56)"}}) {
      if (differs) {
        differ += (differ.empty() ? "" : ", ") + std::string{name};
      }
    }
    out.push_back(differ.empty()
                      ? std::string{"A FIX message arrived that the FIX engine could give to no session"}
                      : std::format("A FIX message arrived for another session: not the expected {}", differ));
  } else if (arrivals.for_session > 0) {
    out.emplace_back("A FIX message for this session arrived, but the FIX engine did not accept it as a Logon");
  } else {
    out.emplace_back("Check that the client connects to this address and uses this FIX version and these identifiers");
  }
  return out;
}

} // namespace faulthex::serve::detail
