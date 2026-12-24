#pragma once

// A synthetic external FIX 4.4 initiator, standing in for an independent
// application connecting to `faulthex serve`.
//
// Independent on purpose. It builds its NewOrderSingle tag by tag and reads
// the ExecutionReports it receives as raw tag text; it never calls the
// project's fix44_mapping. If the broker and this initiator shared that code,
// a mapping that was wrong in both directions would make them agree, and the
// test would prove nothing. Its settings are its own too -- a different
// heartbeat interval from the demo fixtures, millisecond timestamps -- and
// every value it uses is synthetic.
//
// It lives in the test suite only. `faulthex serve` never starts one.

#include <quickfix/Application.h>
#include <quickfix/FileLog.h>
#include <quickfix/FileStore.h>
#include <quickfix/FixFields.h>
#include <quickfix/FixValues.h>
#include <quickfix/Message.h>
#include <quickfix/Session.h>
#include <quickfix/SessionSettings.h>
#include <quickfix/SocketInitiator.h>
#include <quickfix/fix44/NewOrderSingle.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace faulthex::test {

/// The synthetic identities of P1.1 section 32.
inline constexpr const char *kSimBroker = "SIM_BROKER";
inline constexpr const char *kSimInitiator = "SIM_INITIATOR";
/// A user-defined tag (>= 5000) that no dictionary defines.
inline constexpr int kSyntheticUserTag = 20001;

struct InitiatorOptions {
  std::filesystem::path store;
  std::filesystem::path log;
  std::filesystem::path dictionary;
  std::uint16_t port{};
  std::string sender_comp_id{kSimInitiator};
  std::string target_comp_id{kSimBroker};
  int heartbeat_seconds = 7; ///< deliberately not the demo fixtures' 5
  bool reset_on_logon = false;
};

/// The settings text, written out rather than borrowed from the fixtures.
[[nodiscard]] inline std::string initiator_settings(const InitiatorOptions &o) {
  return std::format(
      "[DEFAULT]\n"
      "ConnectionType=initiator\n"
      "StartTime=00:00:00\n"
      "EndTime=00:00:00\n"
      "UseLocalTime=N\n"
      "HeartBtInt={}\n"
      "ReconnectInterval=1\n"
      "UseDataDictionary=Y\n"
      "DataDictionary={}\n"
      "PersistMessages=Y\n"
      "ResetOnLogon={}\n"
      "ResetOnLogout=N\n"
      "ResetOnDisconnect=N\n"
      "TimestampPrecision=3\n"
      "FileStorePath={}\n"
      "FileLogPath={}\n"
      "\n[SESSION]\n"
      "BeginString=FIX.4.4\n"
      "SenderCompID={}\n"
      "TargetCompID={}\n"
      "SocketConnectHost=127.0.0.1\n"
      "SocketConnectPort={}\n",
      o.heartbeat_seconds, o.dictionary.string(), o.reset_on_logon ? "Y" : "N",
      o.store.string(), o.log.string(), o.sender_comp_id, o.target_comp_id, o.port);
}

/// The order of section 32, tag by tag: Market Buy 100 SYNX, FOK, AON, a
/// synthetic account. Callers add or remove tags to make variants.
[[nodiscard]] inline FIX44::NewOrderSingle synthetic_order(const std::string &cl_ord_id = "SYN-ORD-0001",
                                                           const std::string &symbol = "SYNX",
                                                           const std::string &qty = "100") {
  FIX44::NewOrderSingle order;
  order.setField(FIX::FIELD::ClOrdID, cl_ord_id);
  order.setField(FIX::FIELD::Account, "SYN-ACC-1");
  order.setField(FIX::FIELD::Symbol, symbol);
  order.setField(FIX::FIELD::Side, "1");
  order.setField(FIX::FIELD::TransactTime, FIX::UtcTimeStampConvertor::convert(FIX::UtcTimeStamp::now(), 3));
  order.setField(FIX::FIELD::OrderQty, qty);
  order.setField(FIX::FIELD::OrdType, "1"); // Market
  order.setField(FIX::FIELD::TimeInForce, "4"); // FOK
  order.setField(FIX::FIELD::ExecInst, "G");    // AON
  return order;
}

/// Adds a standard Parties group with one synthetic party.
inline void add_parties(FIX::Message &order) {
  FIX44::NewOrderSingle::NoPartyIDs party;
  party.setField(FIX::FIELD::PartyID, "SYN-TRADER-1");
  party.setField(FIX::FIELD::PartyIDSource, "D"); // proprietary
  party.setField(FIX::FIELD::PartyRole, "11");    // order origination trader
  order.addGroup(party);
}

class SyntheticInitiator : public FIX::Application {
public:
  explicit SyntheticInitiator(InitiatorOptions options)
      : options_(std::move(options)),
        stream_(initiator_settings(options_)),
        settings_(stream_) {}

  ~SyntheticInitiator() override { stop(); }

  SyntheticInitiator(const SyntheticInitiator &) = delete;
  SyntheticInitiator &operator=(const SyntheticInitiator &) = delete;

  /// `next_outgoing`: make the store's next outgoing MsgSeqNum this before
  /// connecting -- the state a store kept from earlier runs would carry.
  /// QuickFIX creates the session with the initiator and connects only on
  /// start(), so the number is set through the session's public interface
  /// in between.
  void start(std::optional<std::uint64_t> next_outgoing = std::nullopt) {
    store_ = std::make_unique<FIX::FileStoreFactory>(settings_);
    log_ = std::make_unique<FIX::FileLogFactory>(settings_);
    initiator_ = std::make_unique<FIX::SocketInitiator>(*this, *store_, settings_, *log_);
    if (next_outgoing) {
      for (const auto &id : settings_.getSessions()) {
        if (FIX::Session *s = FIX::Session::lookupSession(id); s != nullptr) {
          s->setNextSenderMsgSeqNum(*next_outgoing);
        }
      }
    }
    initiator_->start();
  }

  void stop() {
    if (initiator_) {
      initiator_->stop();
      initiator_.reset();
    }
    log_.reset();
    store_.reset();
  }

  /// Asks for a clean Logout and waits until the session says it is over.
  bool logout(std::chrono::milliseconds timeout) {
    const auto id = session();
    if (!id) {
      return false;
    }
    if (auto *s = FIX::Session::lookupSession(*id)) {
      s->logout("synthetic initiator done");
    }
    return wait([&] { return logouts_ > 0; }, timeout);
  }

  bool send(FIX::Message message) {
    const auto id = session();
    return id && FIX::Session::sendToTarget(message, *id);
  }

  /// `pred` runs under this object's lock: it may read the members, and
  /// must not call the locking accessors below.
  template <typename Pred>
  bool wait(Pred pred, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [&] { return pred(); });
  }

  bool wait_logon(std::chrono::milliseconds timeout) {
    return wait([&] { return logons_ > 0; }, timeout);
  }
  bool wait_app(std::size_t count, std::chrono::milliseconds timeout) {
    return wait([&] { return app_in_.size() >= count; }, timeout);
  }
  bool wait_rejects(std::size_t count, std::chrono::milliseconds timeout) {
    return wait([&] { return rejects_in_ >= count; }, timeout);
  }

  [[nodiscard]] std::vector<FIX::Message> received() const {
    const std::lock_guard lock(mutex_);
    return app_in_;
  }
  [[nodiscard]] std::size_t rejects_received() const {
    const std::lock_guard lock(mutex_);
    return rejects_in_;
  }
  [[nodiscard]] std::size_t logons() const {
    const std::lock_guard lock(mutex_);
    return logons_;
  }
  [[nodiscard]] std::optional<FIX::SessionID> session() const {
    const std::lock_guard lock(mutex_);
    return session_;
  }
  [[nodiscard]] std::size_t logouts() const {
    const std::lock_guard lock(mutex_);
    return logouts_;
  }
  /// The Text (58) of the last Logout the broker sent, if any reached this
  /// initiator's session layer.
  [[nodiscard]] std::string last_logout_text() const {
    const std::lock_guard lock(mutex_);
    return last_logout_text_;
  }
  /// The MsgSeqNum this initiator's own store will use next. With a store
  /// directory kept between runs, this is the state it carries into the next.
  [[nodiscard]] std::optional<std::uint64_t> next_outgoing_seq_num() const {
    const auto id = session();
    if (!id) {
      return std::nullopt;
    }
    FIX::Session *s = FIX::Session::lookupSession(*id);
    if (s == nullptr) {
      return std::nullopt;
    }
    const std::uint64_t next = s->getExpectedSenderNum();
    return next;
  }

  // FIX::Application
  void onCreate(const FIX::SessionID &id) override {
    const std::lock_guard lock(mutex_);
    session_ = id;
  }
  void onLogon(const FIX::SessionID &) override { note([&] { logons_ += 1; }); }
  void onLogout(const FIX::SessionID &) override { note([&] { logouts_ += 1; }); }
  void toAdmin(FIX::Message &, const FIX::SessionID &) override {}
  void toApp(FIX::Message &, const FIX::SessionID &) EXCEPT(FIX::DoNotSend) override {}
  void fromAdmin(const FIX::Message &message, const FIX::SessionID &)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon)
          override {
    const auto type = message.getHeader().getField(FIX::FIELD::MsgType);
    if (type == FIX::MsgType_Reject) {
      note([&] { rejects_in_ += 1; });
    } else if (type == FIX::MsgType_Logout) {
      const auto text = message.isSetField(FIX::FIELD::Text) ? message.getField(FIX::FIELD::Text) : std::string{};
      note([&] { last_logout_text_ = text; });
    }
  }
  void fromApp(const FIX::Message &message, const FIX::SessionID &)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue,
             FIX::UnsupportedMessageType) override {
    note([&] { app_in_.push_back(message); });
  }

private:
  template <typename Fn>
  void note(Fn fn) {
    const std::lock_guard lock(mutex_);
    fn();
    changed_.notify_all();
  }

  InitiatorOptions options_;
  std::istringstream stream_;
  FIX::SessionSettings settings_;
  std::unique_ptr<FIX::FileStoreFactory> store_;
  std::unique_ptr<FIX::FileLogFactory> log_;
  std::unique_ptr<FIX::SocketInitiator> initiator_;

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::optional<FIX::SessionID> session_;
  std::size_t logons_{};
  std::size_t logouts_{};
  std::size_t rejects_in_{};
  std::string last_logout_text_;
  std::vector<FIX::Message> app_in_;
};

/// Reads a tag of a received message as the text that was on the wire.
[[nodiscard]] inline std::string tag_text(const FIX::Message &message, int tag) {
  if (message.isSetField(tag)) {
    return message.getField(tag);
  }
  if (message.getHeader().isSetField(tag)) {
    return message.getHeader().getField(tag);
  }
  return "<absent>";
}

} // namespace faulthex::test
