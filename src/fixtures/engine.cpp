#include "faulthex/fixtures/engine.hpp"

#include "faulthex/fixtures/session_config.hpp"

#include "fix44_mapping.hpp"

#include <quickfix/FileLog.h>
#include <quickfix/FileStore.h>
#include <quickfix/Session.h>
#include <quickfix/SessionSettings.h>
#include <quickfix/SocketAcceptor.h>
#include <quickfix/SocketInitiator.h>
#include <quickfix/fix44/BusinessMessageReject.h>
#include <quickfix/fix44/ExecutionReport.h>
#include <quickfix/fix44/OrderCancelReject.h>

#include <algorithm>
#include <format>
#include <functional>
#include <sstream>
#include <thread>
#include <utility>

namespace faulthex::fixtures {
namespace {

/// Everything QuickFIX needs, in construction order and destroyed in reverse.
/// The acceptor or initiator must not outlive the factories it borrows.
template <typename Connector>
struct EngineParts {
  explicit EngineParts(const std::string &text)
      : stream(text),
        settings(stream) {}

  std::istringstream stream;
  FIX::SessionSettings settings;
  std::unique_ptr<FIX::FileStoreFactory> store;
  std::unique_ptr<FIX::FileLogFactory> log;
  std::unique_ptr<Connector> connector;
};

} // namespace

namespace {

/// A LogFactory that also tells the broker of every message QuickFIX logs as
/// incoming. Which log it writes to is the engine's own statement: a
/// session's log if the message named that session, the general log if it
/// named none. The logs themselves are written by `inner`, unchanged.
class WatchedLogFactory : public FIX::LogFactory {
public:
  using Sink = std::function<void(bool for_session, const std::string &message)>;
  WatchedLogFactory(FIX::LogFactory &inner, Sink sink)
      : inner_(inner),
        sink_(std::move(sink)) {}

  FIX::Log *create() override { return new Watched(inner_.create(), sink_, false); }
  FIX::Log *create(const FIX::SessionID &id) override { return new Watched(inner_.create(id), sink_, true); }
  void destroy(FIX::Log *log) override {
    if (auto *watched = dynamic_cast<Watched *>(log); watched != nullptr) {
      inner_.destroy(watched->inner);
      delete watched;
    }
  }

private:
  struct Watched : FIX::Log {
    Watched(FIX::Log *log, const Sink &to, bool session)
        : inner(log),
          sink(to),
          for_session(session) {}
    void clear() override { inner->clear(); }
    void backup() override { inner->backup(); }
    void onIncoming(const std::string &message) override {
      inner->onIncoming(message);
      sink(for_session, message);
    }
    void onOutgoing(const std::string &message) override { inner->onOutgoing(message); }
    void onEvent(const std::string &text) override { inner->onEvent(text); }
    FIX::Log *inner;
    const Sink &sink;
    bool for_session;
  };

  FIX::LogFactory &inner_;
  Sink sink_;
};

} // namespace

struct BrokerEngine::Impl : EngineParts<FIX::SocketAcceptor> {
  using EngineParts::EngineParts;
  std::unique_ptr<WatchedLogFactory> watched_log;

  // M1.3, all under the engine's mutex.
  /// A message kept for replay, as toApp saw it when it was first handed over.
  struct Retained {
    FIX::Message message;
    std::vector<BodyField> body;
  };
  /// One send the caller is watching for: toApp, on the caller's thread,
  /// fills in the receipt (and, for a replay, checks the message first).
  struct Capture {
    std::thread::id thread;
    bool retain{};
    std::optional<std::size_t> replay; ///< the retained message being sent again
    bool poss_resend{};
    SendReceipt receipt;
    std::string violation;             ///< why toApp refused a replay
  };
  std::vector<Retained> retained;
  std::optional<Capture> capture;
};

struct ClientEngine::Impl : EngineParts<FIX::SocketInitiator> {
  using EngineParts::EngineParts;
};

// ---------------------------------------------------------------------------
// BrokerEngine
// ---------------------------------------------------------------------------

BrokerEngine::BrokerEngine(std::string settings, model::FixtureOrder fixture)
    : ledger_(std::move(fixture)),
      impl_(std::make_unique<Impl>(settings)) {}

BrokerEngine::BrokerEngine(std::string settings, model::OrderIdentity identity,
                           model::OrderAdmission admission)
    : ledger_(std::move(identity), std::move(admission)),
      impl_(std::make_unique<Impl>(settings)) {}

void BrokerEngine::bump() {
  generation_ += 1;
  condition_.notify_all();
}

std::uint64_t BrokerEngine::generation() const {
  return with_lock([this] { return generation_; });
}

bool BrokerEngine::wait_change(std::uint64_t seen, std::chrono::milliseconds timeout) const {
  return wait_for([&] { return generation_ != seen; }, timeout);
}

std::vector<InboundOrder> BrokerEngine::inbound_orders() const {
  return with_lock([this] { return inbound_; });
}

std::optional<LogonDetails> BrokerEngine::logon_details() const {
  return with_lock([this] { return logon_; });
}

SequenceObservation BrokerEngine::sequence() const {
  return with_lock([this] { return sequence_; });
}

std::optional<LogonDecision> BrokerEngine::first_logon_decision() const {
  return with_lock([this] {
    return sequence_.decisions.empty() ? std::optional<LogonDecision>{} : sequence_.decisions.front();
  });
}

bool BrokerEngine::logged_on() const {
  return with_lock([this] { return logged_on_; });
}

std::expected<void, std::string> BrokerEngine::logout(const std::string &reason) {
  const auto id = with_lock([this] { return session_; });
  if (!id) {
    return std::unexpected("no session has been created");
  }
  FIX::Session *session = FIX::Session::lookupSession(*id);
  if (session == nullptr) {
    return std::unexpected("the session is no longer registered");
  }
  with_lock([this] { return logout_requested_ = true; });
  session->logout(reason);
  // logout() only records the request; the acceptor's thread sends the Logout
  // when it next looks at its sessions. No lock of this class is held here. The
  // connector exists: its sessions are registered only while it does.
  impl_->connector->wakeup();
  return {};
}

BrokerEngine::~BrokerEngine() { stop(); }

std::expected<StartedBroker, std::string> start_broker(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    model::FixtureOrder fixture,
    int attempts) {
  std::string last_error = "no attempt was made";
  for (int attempt = 0; attempt < attempts; ++attempt) {
    const auto port = reserve_ephemeral_port();
    if (!port) {
      last_error = port.error();
      continue;
    }
    auto engine = std::make_unique<BrokerEngine>(
        broker_settings(store, log, dictionary, *port), fixture);
    try {
      const std::uint16_t bound = engine->start();
      if (bound != *port) {
        // The acceptor is listening somewhere other than where the client
        // will be told to connect. Better to say so than to let the test
        // time out on a logon that could never arrive.
        last_error = std::format("acceptor bound {} but {} was configured", bound, *port);
        continue;
      }
      return StartedBroker{.engine = std::move(engine), .port = bound};
    } catch (const std::exception &e) {
      // Almost always the probed port being taken in the gap between the
      // probe closing and the acceptor binding. Retry; do not assume.
      last_error = e.what();
    }
  }
  return std::unexpected(
      std::format("could not start the broker in {} attempts: {}", attempts, last_error));
}

std::uint16_t BrokerEngine::start() {
  impl_->store = std::make_unique<FIX::FileStoreFactory>(impl_->settings);
  impl_->log = std::make_unique<FIX::FileLogFactory>(impl_->settings);
  FIX::LogFactory *log = impl_->log.get();
  if (run_session_policy_) {
    impl_->watched_log = std::make_unique<WatchedLogFactory>(
        *impl_->log, [this](bool for_session, const std::string &message) { note_arrival(for_session, message); });
    log = impl_->watched_log.get();
  }
  impl_->connector = std::make_unique<FIX::SocketAcceptor>(*this, *impl_->store, impl_->settings, *log);
  if (run_session_policy_) {
    // The session exists once the acceptor is constructed and takes no
    // connection until start(): its store's numbers here are the run's
    // initial state, read rather than assumed.
    const auto id = with_lock([this] { return session_; });
    if (FIX::Session *session = id ? FIX::Session::lookupSession(*id) : nullptr; session != nullptr) {
      const std::uint64_t incoming = session->getExpectedTargetNum();
      const std::uint64_t outgoing = session->getExpectedSenderNum();
      with_lock([&] {
        sequence_.initial_expected_incoming = incoming;
        sequence_.initial_next_outgoing = outgoing;
        return 0;
      });
    }
  }
  impl_->connector->start();

  // The configured port may be 0. The bound port is read back from the
  // acceptor, which records the result of getsockname() rather than the
  // configured value -- see docs/M0-deviations.md C1.
  const auto &ports = impl_->connector->sessionToPort();
  if (ports.empty()) {
    throw std::runtime_error("acceptor bound no session to a port");
  }
  return ports.begin()->second;
}

void BrokerEngine::stop() {
  if (impl_->connector) {
    impl_->connector->stop();
    impl_->connector.reset();
  }
  impl_->watched_log.reset();
  impl_->log.reset();
  impl_->store.reset();
}

/// Called on QuickFIX's thread from inside its logging: it must not throw, and
/// must not call back into the engine.
void BrokerEngine::note_arrival(bool for_session, const std::string &message) {
  if (for_session) {
    const std::lock_guard lock(mutex_);
    arrivals_.for_session += 1;
    return;
  }
  bool begin = false;
  bool sender = false;
  bool target = false;
  if (const auto id = with_lock([this] { return session_; }); id) {
    try {
      FIX::Message read;
      if (read.setStringHeader(message)) {
        const auto differs = [&](int tag, const std::string &expected) {
          return read.getHeader().isSetField(tag) && read.getHeader().getField(tag) != expected;
        };
        begin = differs(FIX::FIELD::BeginString, id->getBeginString().getValue());
        sender = differs(FIX::FIELD::SenderCompID, id->getTargetCompID().getValue());
        target = differs(FIX::FIELD::TargetCompID, id->getSenderCompID().getValue());
      }
    } catch (const std::exception &) {
      begin = sender = target = false; // unreadable: it arrived, and no more is said of it
    }
  }
  const std::lock_guard lock(mutex_);
  if (arrivals_.for_no_session++ == 0) {
    arrivals_.begin_string_differs = begin;
    arrivals_.sender_comp_id_differs = sender;
    arrivals_.target_comp_id_differs = target;
  }
}

ArrivalObservation BrokerEngine::arrivals() const {
  return with_lock([this] { return arrivals_; });
}

std::expected<SendReceipt, std::string> BrokerEngine::acknowledge() {
  const auto order = received_order();
  if (!order) {
    return std::unexpected("no order has been received");
  }
  if (run_session_policy_) {
    // The engine's own guard, whatever the caller decided: only the run's
    // first order, from its first session, with no resend flag, can reach
    // the ledger.
    const auto first = with_lock([this] {
      return inbound_.empty() ? std::optional<InboundOrder>{} : inbound_.front();
    });
    if (!first || !first->order || first->order->cl_ord_id != order->cl_ord_id) {
      return std::unexpected("the order to accept is not the run's first order");
    }
    if (const auto origin = order_origin(first->poss_dup, first->poss_resend, first->session_ordinal);
        origin != OrderOrigin::confirmed) {
      return std::unexpected(
          std::format("the order's origin in this run is not confirmed ({}); it is not executed", to_string(origin)));
    }
  }
  const auto ack = ledger_.accept(*order);
  if (!ack) {
    return std::unexpected(std::format("{}: {}", to_string(ack.error().kind), ack.error().detail));
  }
  return send(*ack);
}

std::expected<SendReceipt, std::string>
BrokerEngine::fill(std::string exec_id, model::Quantity last_qty, model::Price last_px) {
  const auto trade = ledger_.record_trade(std::move(exec_id), last_qty, last_px);
  if (!trade) {
    return std::unexpected(
        std::format("{}: {}", to_string(trade.error().kind), trade.error().detail));
  }
  return send(*trade);
}

std::expected<void, std::string> BrokerEngine::repeat(const std::string &exec_id) {
  const auto report = ledger_.reissue(exec_id);
  if (!report) {
    return std::unexpected(
        std::format("{}: {}", to_string(report.error().kind), report.error().detail));
  }
  if (const auto sent = send(*report); !sent) {
    return std::unexpected(sent.error());
  }
  return {};
}

std::expected<SendReceipt, std::string> BrokerEngine::refuse(const OrderRefusal &refusal) {
  const auto session = with_lock([&] { return session_; });
  if (!session) {
    return std::unexpected("no session has been created");
  }
  FIX::Message message;
  if (refusal.form == OrderRefusal::Form::execution_report) {
    if (refusal.cl_ord_id.empty() || refusal.symbol.empty() || refusal.side.size() != 1) {
      return std::unexpected("an ExecutionReport Rejected needs ClOrdID, Symbol and a Side");
    }
    const auto &about = refusal.about;
    FIX44::ExecutionReport report(FIX::OrderID(about ? about->order_id : "NONE"), FIX::ExecID(refusal.exec_id),
                                  FIX::ExecType(FIX::ExecType_REJECTED),
                                  FIX::OrdStatus(about ? about->ord_status : FIX::OrdStatus_REJECTED),
                                  FIX::Side(refusal.side.front()), FIX::LeavesQty(0), FIX::CumQty(0), FIX::AvgPx(0));
    report.setField(FIX::FIELD::LeavesQty, about ? about->leaves_qty : "0");
    report.setField(FIX::FIELD::CumQty, about ? about->cum_qty : "0");
    report.setField(FIX::FIELD::AvgPx, about ? about->avg_px : "0");
    report.setField(FIX::FIELD::ClOrdID, refusal.cl_ord_id);
    report.setField(FIX::FIELD::Symbol, refusal.symbol);
    if (!refusal.order_qty.empty()) {
      report.setField(FIX::FIELD::OrderQty, refusal.order_qty);
    }
    report.setField(FIX::FIELD::OrdRejReason, std::to_string(refusal.ord_rej_reason));
    report.setField(FIX::FIELD::Text, refusal.text);
    report.set(FIX::TransactTime(FIX::UtcTimeStamp::now()));
    message = report;
  } else {
    FIX44::BusinessMessageReject reject(FIX::RefMsgType(refusal.ref_msg_type.empty() ? std::string{FIX::MsgType_NewOrderSingle}
                                                                                     : refusal.ref_msg_type),
                                        FIX::BusinessRejectReason(refusal.business_reject_reason));
    reject.setField(FIX::FIELD::RefSeqNum, std::to_string(refusal.ref_seq_num));
    if (!refusal.business_reject_ref_id.empty()) {
      reject.setField(FIX::FIELD::BusinessRejectRefID, refusal.business_reject_ref_id);
    }
    reject.setField(FIX::FIELD::Text, refusal.text);
    message = reject;
  }
  return send_watched(message, false, std::nullopt, false, "the refusal");
}

namespace {

void collect(const FIX::FieldMap &map, const std::string &prefix, std::vector<BodyField> &out);

/// The first difference between two bodies, by field path; values are not
/// shown. For a path in `value_free`, only presence is compared.
std::string body_mismatch(const std::vector<BodyField> &have, const std::vector<BodyField> &want,
                          std::initializer_list<std::string_view> value_free) {
  const auto n = std::min(have.size(), want.size());
  for (std::size_t k = 0; k < n; ++k) {
    if (have[k].path != want[k].path) {
      return std::format("field {} where {} was expected", have[k].path, want[k].path);
    }
    const bool free = std::ranges::find(value_free, std::string_view{have[k].path}) != value_free.end();
    if (!free && have[k].value != want[k].value) {
      return std::format("field {} differs", have[k].path);
    }
  }
  if (have.size() != want.size()) {
    return have.size() > want.size() ? std::format("field {} is extra", have[n].path)
                                     : std::format("field {} is missing", want[n].path);
  }
  return {};
}

/// The one place an OrderCancelReject is built, for sending and for checking
/// a retained copy against.
std::expected<FIX::Message, std::string> cancel_reject_message(const CancelReject &reject) {
  if (reject.order_id.empty() || reject.cl_ord_id.empty() || reject.orig_cl_ord_id.empty()) {
    return std::unexpected("an OrderCancelReject needs OrderID, ClOrdID and OrigClOrdID");
  }
  FIX44::OrderCancelReject message(FIX::OrderID(reject.order_id), FIX::ClOrdID(reject.cl_ord_id),
                                   FIX::OrigClOrdID(reject.orig_cl_ord_id), FIX::OrdStatus(reject.ord_status),
                                   FIX::CxlRejResponseTo(reject.response_to));
  message.setField(FIX::FIELD::CxlRejReason, std::to_string(reject.reason));
  if (!reject.text.empty()) {
    message.setField(FIX::FIELD::Text, reject.text);
  }
  return FIX::Message{message};
}

} // namespace

std::expected<void, std::string> BrokerEngine::send_cancel_reject(const CancelReject &reject) {
  const auto sent = send_cancel_reject_observed(reject, false);
  if (!sent) {
    return std::unexpected(sent.error());
  }
  return {};
}

std::expected<SendReceipt, std::string> BrokerEngine::send_cancel_reject_observed(const CancelReject &reject,
                                                                                  bool retain) {
  auto message = cancel_reject_message(reject);
  if (!message) {
    return std::unexpected(message.error());
  }
  return send_watched(*message, retain, std::nullopt, false, "the OrderCancelReject");
}

std::expected<SendReceipt, std::string> BrokerEngine::send_report_observed(const model::ExecutionReport &report,
                                                                           bool retain) {
  auto mapped = to_fix(report);
  if (!mapped) {
    return std::unexpected(std::format("ExecID {}: {}", report.exec_id, mapped.error()));
  }
  return send_watched(*mapped, retain, std::nullopt, false, std::format("ExecID {}", report.exec_id));
}

std::expected<SendReceipt, std::string> BrokerEngine::replay(std::size_t retained, ReplayOptions options) {
  auto copy = with_lock([&]() -> std::optional<FIX::Message> {
    if (retained >= impl_->retained.size()) {
      return std::nullopt;
    }
    return impl_->retained[retained].message;
  });
  if (!copy) {
    return std::unexpected("no message is retained under that handle");
  }
  // The header is the session's to fill again: a new 34 and 52. The engine
  // also drops 43 and 122 from an application message it sends; toApp checks
  // that neither is there and that 97 is exactly as asked.
  auto &header = copy->getHeader();
  for (const int tag : {FIX::FIELD::MsgSeqNum, FIX::FIELD::SendingTime, FIX::FIELD::PossDupFlag,
                        FIX::FIELD::OrigSendingTime, FIX::FIELD::PossResend}) {
    header.removeField(tag);
  }
  if (options.poss_resend) {
    header.setField(FIX::FIELD::PossResend, "Y");
  }
  // F-M119: the message as prepared, before the FIX engine gets it. The
  // engine would drop 43 and 122 itself; a prepared message that carries
  // either, or 97 other than asked, is a defect here and is not sent.
  const bool resend_flag =
      header.isSetField(FIX::FIELD::PossResend) && header.getField(FIX::FIELD::PossResend) == "Y";
  if (header.isSetField(FIX::FIELD::PossDupFlag) || header.isSetField(FIX::FIELD::OrigSendingTime)
      || resend_flag != options.poss_resend || (!options.poss_resend && header.isSetField(FIX::FIELD::PossResend))) {
    return std::unexpected("the replayed message was prepared with PossDupFlag(43), OrigSendingTime(122) or a "
                           "PossResend(97) other than asked");
  }
  return send_watched(*copy, false, retained, options.poss_resend, "the replayed message");
}

std::size_t BrokerEngine::retained_messages() const {
  return with_lock([&] { return impl_->retained.size(); });
}

std::expected<SendReceipt, std::string> BrokerEngine::send_watched(FIX::Message &message, bool retain,
                                                                   std::optional<std::size_t> replay,
                                                                   bool poss_resend, const std::string &what) {
  const auto session = with_lock([&] { return session_; });
  if (!session) {
    return std::unexpected("no session has been created");
  }
  const bool free = with_lock([&] {
    if (impl_->capture) {
      return false;
    }
    impl_->capture = Impl::Capture{.thread = std::this_thread::get_id(),
                                   .retain = retain,
                                   .replay = replay,
                                   .poss_resend = poss_resend,
                                   .receipt = {},
                                   .violation = {}};
    counters_.app_messages_requested += 1;
    return true;
  });
  if (!free) {
    return std::unexpected("another observed send is in progress");
  }
  bool handed = false;
  try {
    // A false return means the message was not handed to the session at all.
    handed = FIX::Session::sendToTarget(message, *session);
  } catch (...) {
    with_lock([&] { impl_->capture.reset(); });
    throw;
  }
  auto capture = with_lock([&] {
    auto taken = std::move(*impl_->capture);
    impl_->capture.reset();
    return taken;
  });
  if (!handed) {
    if (!capture.violation.empty()) {
      return std::unexpected(std::format("{} was stopped before it left: {}", what, capture.violation));
    }
    return std::unexpected(std::format("sendToTarget refused {}", what));
  }
  return capture.receipt;
}

std::string BrokerEngine::retained_mismatch(std::size_t retained, const model::ExecutionReport &report) const {
  const auto mapped = to_fix(report);
  if (!mapped) {
    return std::format("the report has no FIX form: {}", mapped.error());
  }
  std::vector<BodyField> expected;
  collect(*mapped, "", expected);
  return with_lock([&]() -> std::string {
    if (retained >= impl_->retained.size()) {
      return "no message is retained under that handle";
    }
    // TransactTime(60) is stamped when a report is mapped: its presence must
    // match, its value is the one first sent.
    return body_mismatch(impl_->retained[retained].body, expected, {"60"});
  });
}

std::string BrokerEngine::retained_mismatch(std::size_t retained, const CancelReject &reject) const {
  const auto message = cancel_reject_message(reject);
  if (!message) {
    return message.error();
  }
  std::vector<BodyField> expected;
  collect(*message, "", expected);
  return with_lock([&]() -> std::string {
    if (retained >= impl_->retained.size()) {
      return "no message is retained under that handle";
    }
    return body_mismatch(impl_->retained[retained].body, expected, {});
  });
}

std::expected<SendReceipt, std::string> BrokerEngine::send(const model::ExecutionReport &report) {
  const auto session = with_lock([&] { return session_; });
  if (!session) {
    return std::unexpected("no session has been created");
  }
  // Mapped before it is counted: a report with no FIX form was never a
  // request to send anything.
  auto mapped = to_fix(report);
  if (!mapped) {
    return std::unexpected(std::format("ExecID {}: {}", report.exec_id, mapped.error()));
  }
  // A false return means the message was not handed to the session at all.
  // The specification is explicit that this is an ERROR, not a fault that
  // happens to look like the one under test. send_watched counts the request
  // and returns what toApp saw of this very message.
  return send_watched(*mapped, false, std::nullopt, false, std::format("ExecID {}", report.exec_id));
}

bool logged_on_at_hand_off(const std::expected<SendReceipt, std::string> &sent) noexcept {
  return sent.has_value() && sent->observed && sent->logged_on;
}

bool BrokerEngine::wait_logon(std::chrono::milliseconds timeout) const {
  return wait_for([this] { return counters_.logons > 0; }, timeout);
}

bool BrokerEngine::wait_order(std::chrono::milliseconds timeout) const {
  return wait_for([this] { return order_.has_value(); }, timeout);
}

EngineCounters BrokerEngine::counters() const {
  return with_lock([this] { return counters_; });
}

std::vector<std::string> BrokerEngine::errors() const {
  return with_lock([this] { return errors_; });
}

std::optional<model::NewOrder> BrokerEngine::received_order() const {
  return with_lock([this] { return order_; });
}

void BrokerEngine::onCreate(const FIX::SessionID &id) {
  const std::lock_guard lock(mutex_);
  session_ = id;
  bump();
}

void BrokerEngine::onLogon(const FIX::SessionID &id) {
  std::size_t ordinal = 0;
  {
    const std::lock_guard lock(mutex_);
    session_ = id;
    counters_.logons += 1;
    ordinal = counters_.logons;
    logged_on_ = true;
    bump();
  }
  emit(InboundKind::logon, ordinal);
}

void BrokerEngine::onLogout(const FIX::SessionID &) {
  std::size_t ordinal = 0;
  {
    const std::lock_guard lock(mutex_);
    counters_.logouts += 1;
    ordinal = counters_.logouts;
    logged_on_ = false;
    logout_requested_ = false;
    bump();
  }
  emit(InboundKind::session_ended, ordinal);
}

void BrokerEngine::emit(InboundKind kind, std::size_t index) const {
  if (sink_) {
    sink_(Inbound{.kind = kind, .index = index});
  }
}

void BrokerEngine::keep(SessionMessageRecord record) {
  record.ordinal = session_log_.records.size() + session_log_.dropped + 1;
  record.session_ordinal = counters_.logons;
  record.t_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - created_)
                    .count();
  if (session_log_.records.size() < SessionMessageLog::kCapacity) {
    session_log_.records.push_back(std::move(record));
  } else {
    session_log_.dropped += 1;
  }
}

SessionMessageLog BrokerEngine::session_messages() const {
  return with_lock([this] { return session_log_; });
}

std::vector<InboundRequest> BrokerEngine::inbound_requests() const {
  return with_lock([this] { return requests_; });
}

namespace {

std::string msg_type_of(const FIX::Message &message) {
  const auto &header = message.getHeader();
  return header.isSetField(FIX::FIELD::MsgType) ? header.getField(FIX::FIELD::MsgType)
                                                : std::string{};
}

bool flag_set(const FIX::FieldMap &fields, int tag) {
  return fields.isSetField(tag) && fields.getField(tag) == "Y";
}

/// A MsgType as FIX 4.4 writes them: one or two letters or digits. Anything
/// else is not repeated into evidence.
bool readable_msg_type(std::string_view value) {
  return !value.empty() && value.size() <= 2
      && std::ranges::all_of(value, [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
         });
}

/// A non-negative integer field, if present and readable; an unreadable one
/// is listed and left absent -- never reported as 0.
std::optional<std::uint64_t> number(const FIX::FieldMap &fields, int tag, std::vector<int> &unreadable) {
  if (!fields.isSetField(tag)) {
    return std::nullopt;
  }
  const auto &value = fields.getField(tag);
  if (value.empty() || value.size() > 18 || value.find_first_not_of("0123456789") != std::string::npos) {
    unreadable.push_back(tag);
    return std::nullopt;
  }
  return std::stoull(value);
}

std::optional<bool> yes_no(const FIX::FieldMap &fields, int tag, std::vector<int> &unreadable) {
  if (!fields.isSetField(tag)) {
    return std::nullopt;
  }
  const auto &value = fields.getField(tag);
  if (value == "Y" || value == "N") {
    return value == "Y";
  }
  unreadable.push_back(tag);
  return std::nullopt;
}

/// The record of one session-level message, without ordinal and time.
SessionMessageRecord read_session_message(const FIX::Message &message, SessionMessageRecord::Direction direction,
                                          const std::string &type) {
  SessionMessageRecord r;
  r.direction = direction;
  r.msg_type = readable_msg_type(type) ? type : std::string{"?"};
  const auto &header = message.getHeader();
  r.msg_seq_num = number(header, FIX::FIELD::MsgSeqNum, r.unreadable_fields);
  r.text_present = message.isSetField(FIX::FIELD::Text);
  if (type == FIX::MsgType_Reject || type == FIX::MsgType_BusinessMessageReject) {
    r.ref_seq_num = number(message, FIX::FIELD::RefSeqNum, r.unreadable_fields);
    if (message.isSetField(FIX::FIELD::RefMsgType)) {
      const auto &ref = message.getField(FIX::FIELD::RefMsgType);
      if (readable_msg_type(ref)) {
        r.ref_msg_type = ref;
      } else {
        r.unreadable_fields.push_back(FIX::FIELD::RefMsgType);
      }
    }
    if (type == FIX::MsgType_Reject) {
      r.ref_tag_id = number(message, FIX::FIELD::RefTagID, r.unreadable_fields);
      r.reason = number(message, FIX::FIELD::SessionRejectReason, r.unreadable_fields);
    } else {
      r.reason = number(message, FIX::FIELD::BusinessRejectReason, r.unreadable_fields);
      r.ref_id_present = message.isSetField(FIX::FIELD::BusinessRejectRefID);
    }
  } else if (type == FIX::MsgType_Logon) {
    r.heart_bt_int = number(message, FIX::FIELD::HeartBtInt, r.unreadable_fields);
    r.reset_seq_num_flag = yes_no(message, FIX::FIELD::ResetSeqNumFlag, r.unreadable_fields);
  } else if (type == FIX::MsgType_Heartbeat || type == FIX::MsgType_TestRequest) {
    r.test_req_id_present = message.isSetField(FIX::FIELD::TestReqID);
  } else if (type == FIX::MsgType_ResendRequest) {
    r.begin_seq_no = number(message, FIX::FIELD::BeginSeqNo, r.unreadable_fields);
    r.end_seq_no = number(message, FIX::FIELD::EndSeqNo, r.unreadable_fields);
  } else if (type == FIX::MsgType_SequenceReset) {
    r.new_seq_no = number(message, FIX::FIELD::NewSeqNo, r.unreadable_fields);
    r.gap_fill = yes_no(message, FIX::FIELD::GapFillFlag, r.unreadable_fields);
  }
  return r;
}

std::optional<std::string> field_if_set(const FIX::FieldMap &fields, int tag) {
  return fields.isSetField(tag) ? std::optional<std::string>{fields.getField(tag)} : std::nullopt;
}

/// Answers a pending TestRequest of the other side, if `id` is one of them,
/// and forgets it. Comparison only; the values are never written out.
bool answer(std::deque<std::string> &pending, const std::optional<std::string> &id) {
  if (!id) {
    return false;
  }
  const auto found = std::ranges::find(pending, *id);
  if (found == pending.end()) {
    return false;
  }
  pending.erase(found);
  return true;
}

void remember(std::deque<std::string> &pending, const std::optional<std::string> &id) {
  constexpr std::size_t kPending = 8;
  if (!id) {
    return;
  }
  if (pending.size() == kPending) {
    pending.pop_front();
  }
  pending.push_back(*id);
}

/// Every field of `map` and of its repeating groups, depth first, each with
/// its path ("453[0].448"). The engine already holds the body in a fixed
/// order, so the same content always yields the same list.
void collect(const FIX::FieldMap &map, const std::string &prefix, std::vector<BodyField> &out) {
  for (auto field = map.begin(); field != map.end(); ++field) {
    out.push_back(BodyField{.path = prefix + std::to_string(field->getTag()), .value = field->getString()});
  }
  for (auto group = map.g_begin(); group != map.g_end(); ++group) {
    std::size_t index = 0;
    for (const FIX::FieldMap *entry : group->second) {
      collect(*entry, std::format("{}{}[{}].", prefix, group->first, index++), out);
    }
  }
}

OrderBody body_of(const FIX::Message &message) {
  OrderBody body;
  try {
    collect(message, "", body.fields);
    if (message.isSetField(FIX::FIELD::ClOrdID)) {
      body.cl_ord_id = message.getField(FIX::FIELD::ClOrdID);
    }
    body.captured = true;
  } catch (const std::exception &) {
    // Without the body nothing can be said about a later delivery; the
    // classification then refuses to call it a repeat.
    body = OrderBody{};
  }
  return body;
}

std::uint64_t seq_num_of(const FIX::Message &message) {
  const auto &header = message.getHeader();
  if (header.isSetField(FIX::FIELD::MsgSeqNum)) {
    if (const auto parsed = parse_quantity(header.getField(FIX::FIELD::MsgSeqNum)); parsed) {
      return static_cast<std::uint64_t>(*parsed);
    }
  }
  return 0;
}

} // namespace

void BrokerEngine::toAdmin(FIX::Message &message, const FIX::SessionID &) {
  // Read-only: what the session engine is about to send on its own account.
  const auto type = msg_type_of(message);
  const auto text = message.isSetField(FIX::FIELD::Text) ? message.getField(FIX::FIELD::Text) : std::string{};
  const bool gap_fill = flag_set(message, FIX::FIELD::GapFillFlag);
  auto record = read_session_message(message, SessionMessageRecord::Direction::outbound, type);
  const auto test_req_id = field_if_set(message, FIX::FIELD::TestReqID);
  bool reject = false;
  // A Logon refusal is announced here, on the Logout that carries it, rather
  // than where it is decided: the decision is recorded by then, and a run that
  // ends on the announcement stops an engine whose last act was this Logout.
  std::optional<std::size_t> refused;
  {
  const std::lock_guard lock(mutex_);
  if (type == FIX::MsgType_Logout) {
    counters_.logouts_sent += 1;
    if (run_session_policy_) {
      if (policy_logout_pending_) {
        policy_logout_pending_ = false; // the policy's own refusal, already recorded
        refused = sequence_.decisions.size();
      } else if (!logged_on_ && !logout_requested_) {
        // A Logout before any session is logged on, that nobody here asked
        // for: the FIX engine refused a Logon before the application saw it.
        sequence_.decisions.push_back(LogonDecision{.by = LogonDecision::By::fix_engine,
                                                    .accepted = false,
                                                    .reason = "rejected_by_fix_engine",
                                                    .detail = text,
                                                    .msg_seq_num = std::nullopt,
                                                    .reset_seq_num_flag = std::nullopt,
                                                    .next_expected_msg_seq_num = std::nullopt,
                                                    .expected_incoming = std::nullopt,
                                                    .next_outgoing = std::nullopt});
        refused = sequence_.decisions.size();
      }
    }
  } else if (type == FIX::MsgType_Reject) {
    counters_.session_rejects_sent += 1;
    reject = true;
  } else if (type == FIX::MsgType_Heartbeat) {
    counters_.heartbeats_out += 1;
    if (test_req_id) {
      record.answers_test_request = answer(test_requests_from_peer_, test_req_id);
    }
  } else if (type == FIX::MsgType_TestRequest) {
    counters_.test_requests_out += 1;
    remember(test_requests_from_us_, test_req_id);
  } else if (type == FIX::MsgType_ResendRequest) {
    counters_.resend_requests_out += 1;
  } else if (type == FIX::MsgType_SequenceReset) {
    counters_.sequence_resets_out += 1;
    if (gap_fill) {
      counters_.gap_fills_out += 1;
    }
  }
  keep(std::move(record));
  bump();
  }
  if (reject) {
    emit(InboundKind::session_message, 0);
  }
  if (refused) {
    emit(InboundKind::logon_refused, *refused);
  }
}

void BrokerEngine::toApp(FIX::Message &message, const FIX::SessionID &) EXCEPT(FIX::DoNotSend) {
  // QuickFIX routes retransmissions through toApp as well as original sends,
  // and sets PossDupFlag(true) and OrigSendingTime on the way past
  // (Session::resend). This fixture never sets either, so a message arriving
  // here with 43=Y was retransmitted by the engine from its own store. That
  // is evidence of a native resend taken inside the engine, owing nothing to
  // what the relay saw on the wire.
  const auto &header = message.getHeader();
  const bool poss_dup =
      header.isSetField(FIX::FIELD::PossDupFlag) && header.getField(FIX::FIELD::PossDupFlag) == "Y";

  ResentMessage record;
  if (poss_dup) {
    record.msg_type = header.getField(FIX::FIELD::MsgType);
    record.seq_num = 0;
    if (header.isSetField(FIX::FIELD::MsgSeqNum)) {
      if (const auto parsed = parse_quantity(header.getField(FIX::FIELD::MsgSeqNum)); parsed) {
        record.seq_num = static_cast<std::uint64_t>(*parsed);
      }
    }
    if (header.isSetField(FIX::FIELD::OrigSendingTime)) {
      record.orig_sending_time = header.getField(FIX::FIELD::OrigSendingTime);
    }
    if (header.isSetField(FIX::FIELD::SendingTime)) {
      record.sending_time = header.getField(FIX::FIELD::SendingTime);
    }
    if (message.isSetField(FIX::FIELD::ExecID)) {
      record.exec_id = message.getField(FIX::FIELD::ExecID);
    }
  }

  // QuickFIX has filled in the MsgSeqNum by now (Session::sendRaw), so the
  // record says exactly which number this message went out under.
  OutboundAppMessage sent{.session_ordinal = 0,
                          .msg_seq_num = seq_num_of(message),
                          .msg_type = msg_type_of(message),
                          .exec_id = field_if_set(message, FIX::FIELD::ExecID).value_or(""),
                          .order_id = field_if_set(message, FIX::FIELD::OrderID).value_or(""),
                          .cl_ord_id = field_if_set(message, FIX::FIELD::ClOrdID).value_or("")};

  const bool business_reject = msg_type_of(message) == FIX::MsgType_BusinessMessageReject;
  std::optional<std::uint64_t> ref_seq;
  if (business_reject && message.isSetField(FIX::FIELD::RefSeqNum)) {
    if (const auto parsed = parse_quantity(message.getField(FIX::FIELD::RefSeqNum)); parsed) {
      ref_seq = static_cast<std::uint64_t>(*parsed);
    }
  }

  const std::lock_guard lock(mutex_);
  // M1.3: a send the caller is watching, on its own thread. A message
  // QuickFIX sends from its own thread, a resend included, is never taken
  // for it.
  if (impl_->capture && !poss_dup && impl_->capture->thread == std::this_thread::get_id()) {
    auto &capture = *impl_->capture;
    std::vector<BodyField> body;
    collect(message, "", body);
    if (capture.replay) {
      // The last check before a replay leaves: what the session is about to
      // send is the retained message, under a new header.
      const auto &kept = impl_->retained.at(*capture.replay);
      std::string violation = body_mismatch(body, kept.body, {});
      if (violation.empty() && msg_type_of(message) != msg_type_of(kept.message)) {
        violation = "MsgType differs";
      }
      if (violation.empty() && header.isSetField(FIX::FIELD::PossDupFlag)) {
        violation = "PossDupFlag(43) is set";
      }
      if (violation.empty() && header.isSetField(FIX::FIELD::OrigSendingTime)) {
        violation = "OrigSendingTime(122) is set";
      }
      const bool poss_resend =
          header.isSetField(FIX::FIELD::PossResend) && header.getField(FIX::FIELD::PossResend) == "Y";
      if (violation.empty() && (poss_resend != capture.poss_resend
                                || (!capture.poss_resend && header.isSetField(FIX::FIELD::PossResend)))) {
        violation = capture.poss_resend ? "PossResend(97)=Y is missing" : "PossResend(97) is set";
      }
      if (!violation.empty()) {
        capture.violation = std::move(violation);
        throw FIX::DoNotSend();
      }
    }
    capture.receipt = SendReceipt{.observed = true,
                                  .session_ordinal = counters_.logons,
                                  .msg_seq_num = seq_num_of(message),
                                  .msg_type = msg_type_of(message),
                                  .logged_on = logged_on_,
                                  .retained = std::nullopt};
    if (capture.retain) {
      capture.receipt.retained = impl_->retained.size();
      impl_->retained.push_back(Impl::Retained{.message = message, .body = std::move(body)});
    }
  }
  counters_.app_messages_out += 1;
  if (!poss_dup) {
    // A retransmission goes out under the number it was first sent with,
    // which is already recorded.
    sent.session_ordinal = counters_.logons;
    if (outbound_app_.size() == SessionMessageLog::kCapacity) {
      outbound_app_.pop_front();
      outbound_app_dropped_ += 1;
    }
    outbound_app_.push_back(std::move(sent));
  }
  if (business_reject) {
    counters_.business_rejects_sent += 1;
    // A BusinessMessageReject QuickFIX built for a message it refused on our
    // behalf (UnsupportedMessageType) carries no 379. FIX 4.4 requires it
    // whenever the refused message had an ID field: add the ClOrdID the
    // refused message carried. Never on a retransmission: that is resent as
    // it was first sent.
    if (!poss_dup && ref_seq && !message.isSetField(FIX::FIELD::BusinessRejectRefID)) {
      const auto found = std::ranges::find_if(refused_ref_ids_, [&](const auto &entry) { return entry.first == *ref_seq; });
      if (found != refused_ref_ids_.end()) {
        message.setField(FIX::FIELD::BusinessRejectRefID, found->second);
        refused_ref_ids_.erase(found);
      }
    }
    if (!poss_dup) {
      keep(read_session_message(message, SessionMessageRecord::Direction::outbound,
                                FIX::MsgType_BusinessMessageReject));
    }
  }
  if (poss_dup) {
    counters_.app_messages_resent += 1;
    resent_.push_back(std::move(record));
  }
  bump();
}

void BrokerEngine::match_reference(SessionMessageRecord &record, const std::optional<std::string> &ref_id) const {
  using Reference = SessionMessageRecord::Reference;
  const auto set = [&](Reference reference, std::string_view detail) {
    record.reference = reference;
    record.reference_detail = detail;
  };
  if (!record.ref_seq_num) {
    set(Reference::unknown, "no_ref_seq_num");
    return;
  }
  // Numbers start again in every session: only this session's messages.
  const auto session = counters_.logons;
  const auto found = std::ranges::find_if(outbound_app_, [&](const OutboundAppMessage &m) {
    return m.session_ordinal == session && m.msg_seq_num == *record.ref_seq_num;
  });
  if (found == outbound_app_.end()) {
    set(Reference::unknown, outbound_app_dropped_ > 0 ? "outbound_records_dropped"
                                                      : "no_outbound_application_message_with_that_msg_seq_num");
    return;
  }
  if (!record.ref_msg_type) {
    set(Reference::unknown, "no_ref_msg_type");
    return;
  }
  if (*record.ref_msg_type != found->msg_type) {
    set(Reference::conflicting, "ref_msg_type_differs");
    return;
  }
  const auto names = [&](const std::string &id) { return !id.empty() && id == *ref_id; };
  if (ref_id && !names(found->exec_id) && !names(found->order_id) && !names(found->cl_ord_id)) {
    set(Reference::conflicting, "business_reject_ref_id_differs");
    return;
  }
  set(Reference::confirmed, ref_id ? "ref_seq_num_ref_msg_type_and_business_reject_ref_id"
                                   : "ref_seq_num_and_ref_msg_type");
  if (!found->exec_id.empty()) {
    record.referenced_exec_id = found->exec_id;
  }
  if (!found->order_id.empty()) {
    record.referenced_order_id = found->order_id;
  }
}

std::vector<ResentMessage> BrokerEngine::resent() const {
  return with_lock([this] { return resent_; });
}

bool BrokerEngine::wait_resent(std::size_t count, std::chrono::milliseconds timeout) const {
  return wait_for([&] { return resent_.size() >= count; }, timeout);
}

bool BrokerEngine::wait_logons(std::size_t count, std::chrono::milliseconds timeout) const {
  return wait_for([&] { return counters_.logons >= count; }, timeout);
}

void BrokerEngine::fromAdmin(const FIX::Message &message, const FIX::SessionID &id)
    EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon) {
  const auto type = msg_type_of(message);
  const bool gap_fill = flag_set(message, FIX::FIELD::GapFillFlag);
  std::optional<LogonDetails> logon;
  std::optional<LogonFacts> facts;
  if (type == FIX::MsgType_Logon) {
    LogonDetails details;
    if (message.isSetField(FIX::FIELD::HeartBtInt)) {
      if (const auto parsed = parse_quantity(message.getField(FIX::FIELD::HeartBtInt)); parsed) {
        details.heartbeat_seconds = static_cast<int>(*parsed);
      }
    }
    details.reset_seq_num = flag_set(message, FIX::FIELD::ResetSeqNumFlag);
    details.seq_num = seq_num_of(message);
    logon = details;
    if (run_session_policy_) {
      // Read before anything is answered: QuickFIX calls this before it sends
      // its Logon or a ResendRequest (Session::nextLogon), so a refusal here
      // accepts nothing of the session.
      LogonFacts read{.msg_seq_num = std::nullopt,
                      .reset_seq_num_flag = details.reset_seq_num,
                      .next_expected_msg_seq_num = std::nullopt,
                      .expected_incoming = std::nullopt,
                      .next_outgoing = std::nullopt,
                      .run_already_refused = false};
      if (message.getHeader().isSetField(FIX::FIELD::MsgSeqNum)) {
        if (const auto parsed = parse_quantity(message.getHeader().getField(FIX::FIELD::MsgSeqNum)); parsed) {
          read.msg_seq_num = static_cast<std::uint64_t>(*parsed);
        }
      }
      if (message.isSetField(FIX::FIELD::NextExpectedMsgSeqNum)) {
        if (const auto parsed = parse_quantity(message.getField(FIX::FIELD::NextExpectedMsgSeqNum)); parsed) {
          read.next_expected_msg_seq_num = static_cast<std::uint64_t>(*parsed);
        }
      }
      if (FIX::Session *session = FIX::Session::lookupSession(id); session != nullptr) {
        const std::uint64_t incoming = session->getExpectedTargetNum();
        const std::uint64_t outgoing = session->getExpectedSenderNum();
        read.expected_incoming = incoming;
        read.next_outgoing = outgoing;
      }
      facts = read;
    }
  }

  auto record = read_session_message(message, SessionMessageRecord::Direction::inbound, type);
  const auto test_req_id = field_if_set(message, FIX::FIELD::TestReqID);
  std::optional<LogonPolicyDecision> refusal;
  {
  const std::lock_guard lock(mutex_);
  counters_.admin_messages_in += 1;
  if (type == FIX::MsgType_Heartbeat && test_req_id) {
    record.answers_test_request = answer(test_requests_from_us_, test_req_id);
  } else if (type == FIX::MsgType_TestRequest) {
    remember(test_requests_from_peer_, test_req_id);
  }
  keep(std::move(record));
  if (facts) {
    facts->run_already_refused = !sequence_.decisions.empty() && !sequence_.decisions.front().accepted;
    auto decision = decide_logon(*facts);
    sequence_.decisions.push_back(LogonDecision{.by = LogonDecision::By::sequence_policy,
                                                .accepted = decision.accepted,
                                                .reason = std::string{to_string(decision.reason)},
                                                .detail = decision.text,
                                                .msg_seq_num = facts->msg_seq_num,
                                                .reset_seq_num_flag = facts->reset_seq_num_flag,
                                                .next_expected_msg_seq_num = facts->next_expected_msg_seq_num,
                                                .expected_incoming = facts->expected_incoming,
                                                .next_outgoing = facts->next_outgoing});
    if (!decision.accepted) {
      policy_logout_pending_ = true;
      refusal = std::move(decision);
    }
  }
  if (logon) {
    logon_ = logon;
  } else if (type == FIX::MsgType_Logout) {
    counters_.logouts_received += 1;
  } else if (type == FIX::MsgType_Reject) {
    counters_.session_rejects_received += 1;
  } else if (type == FIX::MsgType_Heartbeat) {
    counters_.heartbeats_in += 1;
  } else if (type == FIX::MsgType_TestRequest) {
    counters_.test_requests_in += 1;
  } else if (type == FIX::MsgType_ResendRequest) {
    counters_.resend_requests_in += 1;
  } else if (type == FIX::MsgType_SequenceReset) {
    counters_.sequence_resets_in += 1;
    if (gap_fill) {
      counters_.gap_fills_in += 1;
    }
  }
  bump();
  }
  if (refusal) {
    // QuickFIX answers this with a Logout carrying the text, and disconnects
    // (Session::next, catch RejectLogon). Thrown outside the lock.
    throw FIX::RejectLogon(refusal->text);
  }
}

void BrokerEngine::fromApp(const FIX::Message &message, const FIX::SessionID &id)
    EXCEPT(
        FIX::FieldNotFound,
        FIX::IncorrectDataFormat,
        FIX::IncorrectTagValue,
        FIX::UnsupportedMessageType) {
  // Copy, record, notify. Nothing is sent from here: the reply is the
  // caller's decision, issued from its own thread.
  const auto msg_type = message.getHeader().getField(FIX::FIELD::MsgType);
  const bool cancel_request =
      msg_type == FIX::MsgType_OrderCancelRequest || msg_type == FIX::MsgType_OrderCancelReplaceRequest;
  if (cancel_request && cancel_requests_recorded_ && orders_supported_) {
    // The scenario broker answers these itself, with an OrderCancelReject.
    InboundRequest request{.msg_type = msg_type.front(),
                           .cl_ord_id = field_if_set(message, FIX::FIELD::ClOrdID),
                           .orig_cl_ord_id = field_if_set(message, FIX::FIELD::OrigClOrdID),
                           .order_id = field_if_set(message, FIX::FIELD::OrderID),
                           .seq_num = seq_num_of(message),
                           .poss_dup = flag_set(message.getHeader(), FIX::FIELD::PossDupFlag),
                           .session_ordinal = 0,
                           .poss_resend = flag_set(message.getHeader(), FIX::FIELD::PossResend),
                           .side = field_if_set(message, FIX::FIELD::Side),
                           .symbol = field_if_set(message, FIX::FIELD::Symbol),
                           .order_qty = field_if_set(message, FIX::FIELD::OrderQty),
                           .price = field_if_set(message, FIX::FIELD::Price),
                           .ord_type = field_if_set(message, FIX::FIELD::OrdType),
                           .body = body_of(message)};
    std::size_t index = 0;
    {
      const std::lock_guard lock(mutex_);
      counters_.app_messages_in += 1;
      session_ = id;
      request.session_ordinal = counters_.logons;
      index = requests_.size();
      requests_.push_back(std::move(request));
      bump();
    }
    emit(msg_type == FIX::MsgType_OrderCancelRequest ? InboundKind::cancel_request : InboundKind::replace_request,
         index);
    return;
  }
  if (msg_type != FIX::MsgType_NewOrderSingle || !orders_supported_) {
    const bool business_reject = msg_type == FIX::MsgType_BusinessMessageReject;
    std::size_t unsupported_index = 0;
    {
      std::optional<SessionMessageRecord> record;
      std::optional<std::string> ref_id;
      if (business_reject) {
        record = read_session_message(message, SessionMessageRecord::Direction::inbound, msg_type);
        ref_id = field_if_set(message, FIX::FIELD::BusinessRejectRefID);
      }
      const std::lock_guard lock(mutex_);
      counters_.app_messages_in += 1;
      session_ = id;
      if (business_reject) {
        counters_.business_rejects_received += 1;
        match_reference(*record, ref_id);
        keep(std::move(*record));
      } else {
        counters_.unsupported_messages_in += 1;
        unsupported_index = counters_.unsupported_messages_in;
        errors_.push_back(std::format("MsgType {} is not modelled by this fixture", msg_type));
        // For the 379 of the BusinessMessageReject QuickFIX is about to send.
        if (message.isSetField(FIX::FIELD::ClOrdID)) {
          constexpr std::size_t kRemembered = 16;
          if (refused_ref_ids_.size() == kRemembered) {
            refused_ref_ids_.pop_front();
          }
          refused_ref_ids_.emplace_back(seq_num_of(message), message.getField(FIX::FIELD::ClOrdID));
        }
      }
      bump();
    }
    if (!business_reject) {
      emit(InboundKind::unsupported_message, unsupported_index);
    }
    if (!business_reject) {
      // QuickFIX answers this with a BusinessMessageReject (380=3), which is
      // the standard answer to a message type the application does not
      // support. Thrown outside the lock.
      throw FIX::UnsupportedMessageType(msg_type);
    }
    return;
  }

  // A conversion that throws is the fixture's own failure, not the
  // initiator's, and is recorded as such rather than as a bad order.
  const auto read = [&]() -> std::expected<model::NewOrder, OrderReadError> {
    try {
      return from_fix_order(message);
    } catch (const std::exception &e) {
      return std::unexpected(OrderReadError{.kind = OrderReadError::Kind::internal,
                                            .tag = 0,
                                            .value = {},
                                            .detail = std::format("reading the order failed: {}", e.what())});
    }
  };
  InboundOrder inbound{.order = read(),
                       .poss_dup = flag_set(message.getHeader(), FIX::FIELD::PossDupFlag),
                       .poss_resend = flag_set(message.getHeader(), FIX::FIELD::PossResend),
                       .seq_num = seq_num_of(message),
                       .body = body_of(message)};

  std::size_t index = 0;
  {
  const std::lock_guard lock(mutex_);
  counters_.app_messages_in += 1;
  session_ = id;
  // QuickFIX hands an application message over only once its session's
  // Logon was accepted (Session::validLogonState), so the current count of
  // accepted Logons names the session it arrived in.
  inbound.session_ordinal = counters_.logons;
  if (!inbound.order) {
    errors_.push_back(inbound.order.error().detail);
  } else if (order_) {
    errors_.push_back(std::format("a second order arrived: {}", inbound.order->cl_ord_id));
  } else {
    order_ = *inbound.order;
  }
  index = inbound_.size();
  inbound_.push_back(std::move(inbound));
  bump();
  }
  emit(InboundKind::order, index);
}

// ---------------------------------------------------------------------------
// ClientEngine
// ---------------------------------------------------------------------------

ClientEngine::ClientEngine(std::string settings, model::ClientMode mode)
    : ledger_(mode),
      impl_(std::make_unique<Impl>(settings)) {}

ClientEngine::~ClientEngine() { stop(); }

void ClientEngine::start() {
  impl_->store = std::make_unique<FIX::FileStoreFactory>(impl_->settings);
  impl_->log = std::make_unique<FIX::FileLogFactory>(impl_->settings);
  impl_->connector =
      std::make_unique<FIX::SocketInitiator>(*this, *impl_->store, impl_->settings, *impl_->log);
  impl_->connector->start();
}

void ClientEngine::stop() {
  if (impl_->connector) {
    impl_->connector->stop();
    impl_->connector.reset();
  }
  impl_->log.reset();
  impl_->store.reset();
}

std::expected<void, std::string> ClientEngine::send_order(const model::NewOrder &order) {
  const auto session = with_lock([&] { return session_; });
  if (!session) {
    return std::unexpected("no session has been created");
  }
  // The ledger records the intent before the wire does. A report for an order
  // the application never sent is an error, and that check needs this to have
  // happened first.
  ledger_.record_sent_order(order);
  // Counted here, where the fixture asks, not in toApp, where the engine
  // delivers. The gap between the two is what the engine did on its own.
  with_lock([this] { return counters_.app_messages_requested += 1; });
  auto message = to_fix(order);
  if (!FIX::Session::sendToTarget(message, *session)) {
    return std::unexpected(std::format("sendToTarget refused order {}", order.cl_ord_id));
  }
  return {};
}

bool ClientEngine::wait_logon(std::chrono::milliseconds timeout) const {
  return wait_for([this] { return counters_.logons > 0; }, timeout);
}

bool ClientEngine::wait_logons(std::size_t count, std::chrono::milliseconds timeout) const {
  return wait_for([&] { return counters_.logons >= count; }, timeout);
}

bool ClientEngine::wait_applied(std::size_t count, std::chrono::milliseconds timeout) const {
  // Reads the ledger, not a callback counter: "the engine delivered it" and
  // "the application recorded it" are different claims.
  return wait_for(
      [&] { return ledger_.snapshot().applied_execution_count >= count; }, timeout);
}

bool ClientEngine::wait_reports(std::size_t count, std::chrono::milliseconds timeout) const {
  return wait_for(
      [&] { return ledger_.snapshot().received_trade_report_count >= count; }, timeout);
}

EngineCounters ClientEngine::counters() const {
  return with_lock([this] { return counters_; });
}

std::vector<std::string> ClientEngine::errors() const {
  return with_lock([this] { return errors_; });
}

std::vector<model::ApplyOutcome> ClientEngine::outcomes() const {
  return with_lock([this] { return outcomes_; });
}

void ClientEngine::onCreate(const FIX::SessionID &id) {
  const std::lock_guard lock(mutex_);
  session_ = id;
  condition_.notify_all();
}

void ClientEngine::onLogon(const FIX::SessionID &id) {
  const std::lock_guard lock(mutex_);
  session_ = id;
  counters_.logons += 1;
  condition_.notify_all();
}

void ClientEngine::onLogout(const FIX::SessionID &) {
  const std::lock_guard lock(mutex_);
  counters_.logouts += 1;
  condition_.notify_all();
}

void ClientEngine::toAdmin(FIX::Message &, const FIX::SessionID &) {}

void ClientEngine::toApp(FIX::Message &message, const FIX::SessionID &) EXCEPT(FIX::DoNotSend) {
  // Same reasoning as BrokerEngine::toApp: this fixture never sets
  // PossDupFlag, so a message arriving here with 43=Y was retransmitted by
  // QuickFIX from its own store.
  //
  // This counted every message as both sent and requested, which made
  // `app_messages_requested == app_messages_out` an identity rather than an
  // observation, and left `app_messages_resent` permanently zero. A future
  // check of the shape "the client engine did not retransmit" would have
  // passed on a client that retransmitted every message it had.
  const auto &header = message.getHeader();
  const bool poss_dup =
      header.isSetField(FIX::FIELD::PossDupFlag) && header.getField(FIX::FIELD::PossDupFlag) == "Y";

  const std::lock_guard lock(mutex_);
  counters_.app_messages_out += 1;
  if (poss_dup) {
    counters_.app_messages_resent += 1;
  }
  condition_.notify_all();
}

void ClientEngine::fromAdmin(const FIX::Message &, const FIX::SessionID &)
    EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon) {
  const std::lock_guard lock(mutex_);
  counters_.admin_messages_in += 1;
  condition_.notify_all();
}

void ClientEngine::fromApp(const FIX::Message &message, const FIX::SessionID &id)
    EXCEPT(
        FIX::FieldNotFound,
        FIX::IncorrectDataFormat,
        FIX::IncorrectTagValue,
        FIX::UnsupportedMessageType) {
  const auto msg_type = message.getHeader().getField(FIX::FIELD::MsgType);
  if (msg_type != "8") {
    const std::lock_guard lock(mutex_);
    counters_.app_messages_in += 1;
    errors_.push_back(std::format("MsgType {} is not modelled by this fixture", msg_type));
    condition_.notify_all();
    return;
  }

  const auto parsed = from_fix_report(message);
  // The ledger has its own lock. Taking it outside this fixture's lock keeps
  // the two orders apart: fixture lock never nests inside the ledger's.
  std::optional<model::ApplyOutcome> outcome;
  std::optional<std::string> failure;
  if (!parsed) {
    failure = parsed.error();
  } else if (const auto applied = ledger_.apply(*parsed); applied) {
    outcome = *applied;
  } else {
    failure = std::format("{}: {}", to_string(applied.error().kind), applied.error().detail);
  }

  const std::lock_guard lock(mutex_);
  counters_.app_messages_in += 1;
  session_ = id;
  if (failure) {
    errors_.push_back(std::move(*failure));
  } else {
    outcomes_.push_back(*outcome);
  }
  condition_.notify_all();
}

} // namespace faulthex::fixtures
