#pragma once

#include "platform.h"

#include <quickfix/Application.h>
#include <quickfix/FileLog.h>
#include <quickfix/FileStore.h>
#include <quickfix/Log.h>
#include <quickfix/Session.h>
#include <quickfix/SessionSettings.h>
#include <quickfix/SocketAcceptor.h>
#include <quickfix/SocketInitiator.h>
#include <quickfix/ThreadedSocketAcceptor.h>
#include <quickfix/ThreadedSocketInitiator.h>
#include <quickfix/fix44/ExecutionReport.h>
#include <quickfix/fix44/NewOrderSingle.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <print>
#include <sstream>
#include <string>
#include <thread>

inline constexpr const char* kAcceptorCompId = "SYNTH_ACC";
inline constexpr const char* kInitiatorCompId = "SYNTH_INI";

inline int check_failures = 0;

inline void Check(std::string_view name, bool ok, const std::string& detail = {}) {
  std::println("{} {}{}{}", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : " : ", detail);
  std::fflush(stdout);
  if (!ok) {
    ++check_failures;
  }
}

inline std::string Utf8(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

inline bool WaitFor(const std::function<bool()>& predicate, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

inline uint16_t PickLoopbackPort() {
  if (!PlatformInitSockets()) {
    return 0;
  }
  const RawSocket probe = RawTcpSocket();
  if (probe == kInvalidRawSocket) {
    return 0;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address));
  socklen_t size = sizeof(address);
  ::getsockname(probe, reinterpret_cast<sockaddr*>(&address), &size);
  CloseRawSocket(probe);
  return ntohs(address.sin_port);
}

class SynthApp final : public FIX::Application {
 public:
  explicit SynthApp(bool broker) : broker_(broker) {}

  std::atomic<int> logons{0};
  std::atomic<int> logouts{0};
  std::atomic<int> new_orders{0};
  std::atomic<int> exec_reports{0};
  std::atomic<int> possdup_exec_reports{0};
  std::atomic<int> rejects{0};

  void onCreate(const FIX::SessionID&) override {}
  void onLogon(const FIX::SessionID&) override { ++logons; }
  void onLogout(const FIX::SessionID&) override { ++logouts; }
  void toAdmin(FIX::Message&, const FIX::SessionID&) override {}
  void toApp(FIX::Message&, const FIX::SessionID&) EXCEPT(FIX::DoNotSend) override {}
  void fromAdmin(const FIX::Message& message, const FIX::SessionID&)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon) override {
    FIX::MsgType type;
    message.getHeader().getField(type);
    if (type == FIX::MsgType_Reject) {
      ++rejects;
      std::println("INFO reject received: {}", message.toString());
    }
  }
  void fromApp(const FIX::Message& message, const FIX::SessionID& session_id)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::UnsupportedMessageType) override {
    FIX::MsgType type;
    message.getHeader().getField(type);
    if (broker_ && type == FIX::MsgType_NewOrderSingle) {
      ++new_orders;
      FIX::ClOrdID cl_ord_id;
      message.getField(cl_ord_id);
      SendExecutionReport(session_id, cl_ord_id.getString(), FIX::ExecType_NEW, FIX::OrdStatus_NEW, 0);
      SendExecutionReport(session_id, cl_ord_id.getString(), FIX::ExecType_TRADE, FIX::OrdStatus_FILLED, 100);
      return;
    }
    if (!broker_ && type == FIX::MsgType_ExecutionReport) {
      ++exec_reports;
      FIX::PossDupFlag poss_dup(false);
      if (message.getHeader().getFieldIfSet(poss_dup) && poss_dup.getValue()) {
        ++possdup_exec_reports;
      }
    }
  }

  static void SendExecutionReport(const FIX::SessionID& session_id, const std::string& cl_ord_id, char exec_type,
                                  char ord_status, double cum_qty) {
    static std::atomic<int> exec_counter{0};
    const int exec_number = ++exec_counter;
    FIX44::ExecutionReport report(FIX::OrderID("SYN-" + cl_ord_id), FIX::ExecID(std::format("EX{}", exec_number)),
                                  FIX::ExecType(exec_type), FIX::OrdStatus(ord_status), FIX::Side(FIX::Side_BUY),
                                  FIX::LeavesQty(100 - cum_qty), FIX::CumQty(cum_qty), FIX::AvgPx(cum_qty > 0 ? 10.5 : 0));
    report.set(FIX::ClOrdID(cl_ord_id));
    report.set(FIX::Symbol("SYNTH"));
    report.set(FIX::OrderQty(100));
    if (cum_qty > 0) {
      report.set(FIX::LastQty(cum_qty));
      report.set(FIX::LastPx(10.5));
    }
    FIX::Session::sendToTarget(report, session_id);
  }

 private:
  bool broker_;
};

struct SessionPaths {
  std::filesystem::path dictionary;
  std::filesystem::path store;
  std::filesystem::path log;
};

inline std::string SettingsText(bool acceptor, uint16_t port, const SessionPaths& paths, bool reset_on_logon) {
  std::ostringstream text;
  text << "[DEFAULT]\n"
       << "ConnectionType=" << (acceptor ? "acceptor" : "initiator") << "\n"
       << "BeginString=FIX.4.4\n"
       << "StartTime=00:00:00\nEndTime=00:00:00\n"
       << "HeartBtInt=2\nReconnectInterval=1\nLogonTimeout=5\nLogoutTimeout=2\n"
       << "UseDataDictionary=Y\nDataDictionary=" << Utf8(paths.dictionary) << "\n"
       << "FileStorePath=" << Utf8(paths.store) << "\n"
       << "FileLogPath=" << Utf8(paths.log) << "\n"
       << "ResetOnLogon=" << (reset_on_logon ? "Y" : "N") << "\n";
  if (acceptor) {
    text << "SocketAcceptPort=" << port << "\nSocketReuseAddress=N\n";
  } else {
    text << "SocketConnectHost=127.0.0.1\nSocketConnectPort=" << port << "\n";
  }
  text << "[SESSION]\n"
       << "SenderCompID=" << (acceptor ? kAcceptorCompId : kInitiatorCompId) << "\n"
       << "TargetCompID=" << (acceptor ? kInitiatorCompId : kAcceptorCompId) << "\n";
  return text.str();
}

inline FIX::SessionSettings MakeSettings(bool acceptor, uint16_t port, const SessionPaths& paths, bool reset_on_logon) {
  std::istringstream stream(SettingsText(acceptor, port, paths, reset_on_logon));
  return FIX::SessionSettings(stream);
}

inline FIX::SessionID AcceptorSessionId() { return FIX::SessionID("FIX.4.4", kAcceptorCompId, kInitiatorCompId); }
inline FIX::SessionID InitiatorSessionId() { return FIX::SessionID("FIX.4.4", kInitiatorCompId, kAcceptorCompId); }

inline FIX44::NewOrderSingle MakeOrder(const std::string& cl_ord_id) {
  FIX44::NewOrderSingle order{FIX::ClOrdID(cl_ord_id), FIX::Side(FIX::Side_BUY), FIX::TransactTime{},
                              FIX::OrdType(FIX::OrdType_MARKET)};
  order.set(FIX::Symbol("SYNTH"));
  order.set(FIX::OrderQty(100));
  return order;
}

inline long long MillisSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}
