#pragma once

// The two QuickFIX endpoints of the M0 experiment.
//
// Both are test fixtures, not adapters anyone should deploy. They exist to
// produce and consume real FIX 4.4 traffic through a real session engine, so
// that the experiment measures a session engine's recovery rather than a
// simulation of one.
//
// Threading. QuickFIX calls back on its own threads. Every callback here does
// two things only: copy what it was given, and notify. It never sends, never
// blocks and never calls into the other engine -- a reentrant cross-engine
// call from inside a callback is how these harnesses deadlock. Commands
// (`acknowledge`, `fill`, `send_order`) are issued from the test thread.

#include "faulthex/fixtures/event_queue.hpp"
#include "faulthex/fixtures/order_read.hpp"
#include "faulthex/fixtures/refusal.hpp"
#include "faulthex/fixtures/sequence_policy.hpp"
#include "faulthex/model/ledger.hpp"

#include <quickfix/Application.h>
#include <quickfix/SessionID.h>

#include <chrono>
#include <filesystem>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace faulthex::fixtures {

/// Events a test can wait for, counted. Counts, not flags: "logged on twice"
/// and "logged on once" are different observations, and a reconnect
/// experiment turns on telling them apart.
struct EngineCounters {
  std::size_t logons{};
  std::size_t logouts{};
  std::size_t app_messages_in{};
  /// Every application message the engine handed to the transport, including
  /// ones it retransmitted from its own store.
  std::size_t app_messages_out{};
  /// Application messages this fixture asked the engine to send. The gap
  /// between this and app_messages_out is what the engine did on its own.
  std::size_t app_messages_requested{};
  /// Outbound application messages carrying PossDupFlag=Y. The fixture never
  /// sets that flag, so every one of these came from QuickFIX's own resend
  /// path -- engine-side evidence of a native retransmission, independent of
  /// anything the relay observed.
  std::size_t app_messages_resent{};
  std::size_t admin_messages_in{};
  /// Logout messages, by direction. Which came first says who ended the
  /// session; a session that ended with neither was lost, not logged out.
  std::size_t logouts_received{};
  std::size_t logouts_sent{};
  /// Session-level Reject (35=3) and BusinessMessageReject (35=j), by
  /// direction. A reject this engine sent was QuickFIX refusing something
  /// the counterparty sent; one it received is the counterparty refusing
  /// something of ours.
  std::size_t session_rejects_sent{};
  std::size_t session_rejects_received{};
  std::size_t business_rejects_sent{};
  std::size_t business_rejects_received{};
  /// Application messages of a type the broker does not handle. Each one is
  /// answered by QuickFIX with a BusinessMessageReject.
  std::size_t unsupported_messages_in{};
  /// Session-level traffic by type and direction: Heartbeat (0), TestRequest
  /// (1), ResendRequest (2) and SequenceReset (4). Observation only; no
  /// check of the demo reads them.
  std::size_t heartbeats_in{};
  std::size_t heartbeats_out{};
  std::size_t test_requests_in{};
  std::size_t test_requests_out{};
  std::size_t resend_requests_in{};
  std::size_t resend_requests_out{};
  std::size_t sequence_resets_in{};
  std::size_t sequence_resets_out{};
  /// The SequenceResets above that were GapFills (123=Y), by direction.
  std::size_t gap_fills_in{};
  std::size_t gap_fills_out{};
};

/// One NewOrderSingle as it reached the application: the order, or why it
/// could not be read as one, and the delivery flags it carried.
struct InboundOrder {
  std::expected<model::NewOrder, OrderReadError> order;
  bool poss_dup{};    ///< 43=Y in the header
  bool poss_resend{}; ///< 97=Y in the header
  std::uint64_t seq_num{};
  /// The whole body as received, for telling a repeated delivery from a
  /// different order under the same ClOrdID. In memory only.
  OrderBody body;
  /// The accepted session it arrived in: 1 for the first Logon the engine
  /// accepted, 2 for the next, and so on.
  std::size_t session_ordinal{};
};

/// One session-level message as the broker's engine saw it (M1.1, F-M16,
/// F-M17): Logon, Logout, Heartbeat, TestRequest, ResendRequest,
/// SequenceReset and Reject in both directions, and BusinessMessageReject.
///
/// Only numbers and flags. A field is present only if the message carried it
/// and it reads as what FIX says it is; otherwise it is absent, and a tag
/// that was there but unreadable is listed in `unreadable_fields`. No text
/// from the wire is kept: Text (58), TestReqID (112) and the like are
/// reduced to "present" or to a comparison made in memory.
///
/// Outbound means QuickFIX passed the message to toAdmin/toApp on its way
/// out: handed to the session, not proven delivered.
struct SessionMessageRecord {
  enum class Direction : std::uint8_t { inbound, outbound };
  std::uint64_t ordinal{};  ///< 1, 2, ... in the order the engine saw them
  Direction direction{Direction::inbound};
  /// M1.3: the accepted session it was seen in (the logon count then). In
  /// memory only: a MsgSeqNum means something only within its session.
  std::size_t session_ordinal{};
  std::string msg_type;     ///< 35, one or two letters or digits
  std::optional<std::uint64_t> msg_seq_num; ///< 34
  std::int64_t t_ms{};      ///< steady milliseconds since the engine was created
  // Reject (35=3), BusinessMessageReject (35=j)
  std::optional<std::uint64_t> ref_seq_num;  ///< 45
  std::optional<std::uint64_t> ref_tag_id;   ///< 371 (Reject)
  std::optional<std::string> ref_msg_type;   ///< 372
  std::optional<std::uint64_t> reason;       ///< 373 (Reject) or 380 (BMR)
  bool ref_id_present{};                     ///< 379 (BMR)
  bool text_present{};                       ///< 58, never copied
  // Logon (35=A)
  std::optional<std::uint64_t> heart_bt_int; ///< 108
  std::optional<bool> reset_seq_num_flag;    ///< 141
  // Heartbeat (35=0): does its 112 answer a TestRequest the other side sent?
  std::optional<bool> answers_test_request;
  bool test_req_id_present{};                ///< 112 (Heartbeat, TestRequest)
  // ResendRequest (35=2) and SequenceReset (35=4)
  std::optional<std::uint64_t> begin_seq_no; ///< 7
  std::optional<std::uint64_t> end_seq_no;   ///< 16
  std::optional<std::uint64_t> new_seq_no;   ///< 36
  std::optional<bool> gap_fill;              ///< 123
  std::vector<int> unreadable_fields;
  // Inbound BusinessMessageReject (F-M43): the outbound application message
  // its 45 and 372 name, matched in memory against what this engine handed
  // to the same FIX session. Confirmed only when the MsgSeqNum names exactly
  // one such message, the MsgType agrees, and a 379, if present, equals one
  // of that message's identifiers. Anything less is unknown; a mismatch is
  // conflicting. Never a guess.
  enum class Reference : std::uint8_t { not_applicable, confirmed, unknown, conflicting };
  Reference reference{Reference::not_applicable};
  std::string reference_detail;                   ///< a fixed machine reason
  std::optional<std::string> referenced_exec_id;  ///< confirmed only; issued by this broker
  std::optional<std::string> referenced_order_id; ///< confirmed only; issued by this broker

  friend bool operator==(const SessionMessageRecord &, const SessionMessageRecord &) = default;
};

/// An application message the broker's engine handed to its session, kept in
/// memory only, so that an inbound BusinessMessageReject can be matched to it
/// (F-M43). Identifiers as sent; never written anywhere. Bounded like the
/// session message log.
struct OutboundAppMessage {
  std::size_t session_ordinal{}; ///< the accepted session it was sent in
  std::uint64_t msg_seq_num{};
  std::string msg_type;
  std::string exec_id;   ///< 17, if the message carried it
  std::string order_id;  ///< 37
  std::string cl_ord_id; ///< 11, compared only, never written
};

/// The records kept, and how many did not fit. Counters stay exact either
/// way; only the records are bounded.
struct SessionMessageLog {
  static constexpr std::size_t kCapacity = 512;
  std::vector<SessionMessageRecord> records;
  std::size_t dropped{};
};

/// An OrderCancelRequest (35=F) or OrderCancelReplaceRequest (35=G) the
/// scenario broker received. Identifiers as received, in memory only.
struct InboundRequest {
  char msg_type{'F'};
  std::optional<std::string> cl_ord_id;      ///< 11
  std::optional<std::string> orig_cl_ord_id; ///< 41
  std::optional<std::string> order_id;       ///< 37
  std::uint64_t seq_num{};
  bool poss_dup{};
  std::size_t session_ordinal{};
  // M1.2: what routing reads, as received. In memory only.
  bool poss_resend{};                   ///< 97=Y in the header
  std::optional<std::string> side;      ///< 54
  std::optional<std::string> symbol;    ///< 55
  std::optional<std::string> order_qty; ///< 38
  std::optional<std::string> price;     ///< 44
  std::optional<std::string> ord_type;  ///< 40
  /// The whole body, for telling a repeated delivery from a reused ClOrdID.
  OrderBody body;
};

/// An OrderCancelReject (35=9) to send.
struct CancelReject {
  std::string order_id;       ///< 37: the broker's OrderID, or "NONE"
  std::string cl_ord_id;      ///< 11 of the request
  std::string orig_cl_ord_id; ///< 41 of the request
  char ord_status{'0'};       ///< 39: the order's current status (FIX value)
  char response_to{'1'};      ///< 434: 1 cancel, 2 cancel/replace
  int reason{99};             ///< 102
  std::string text;           ///< 58: the broker's stable code
};

/// M1.3: what toApp saw of one message the caller handed to the session,
/// on the caller's own thread -- the number it went out under. In memory
/// only; nothing here is a claim of delivery.
struct SendReceipt {
  bool observed{};               ///< toApp saw it on the sending thread
  std::size_t session_ordinal{}; ///< the accepted session it was sent in
  std::uint64_t msg_seq_num{};   ///< 34, as QuickFIX assigned it
  std::string msg_type;          ///< 35
  /// M1.3-B.1: whether the engine was logged on when toApp saw this message.
  /// QuickFIX calls toApp inside Session::sendRaw, under the session mutex it
  /// keeps until it has written the message (or only stored it, when it is
  /// not logged on); the engine's logon state changes only in onLogout, which
  /// QuickFIX calls under that same mutex. So this is the state the message
  /// was handed over in, and a Logout processed once the call has returned
  /// does not change it. Still not a claim of delivery.
  bool logged_on{};
  /// A copy of the message as it was handed over, kept for replay; set only
  /// when the send asked for it.
  std::optional<std::size_t> retained;
};

/// M1.3-B.1: "logged on after" for the hand-off classification of one send:
/// true only when the send succeeded and toApp saw this very message, on the
/// sending thread, while the engine was logged on. A logon state read once
/// the send call has returned can already reflect a Logout the initiator sent
/// in answer to this message, and is not used.
[[nodiscard]] bool logged_on_at_hand_off(const std::expected<SendReceipt, std::string> &sent) noexcept;

/// M1.3: how a retained message is sent again (Application Replay). It
/// always goes out as a new application message -- a new MsgSeqNum and
/// SendingTime, no PossDupFlag(43), no OrigSendingTime(122), the body as it
/// was -- with PossResend(97)=Y only when asked.
struct ReplayOptions {
  bool poss_resend{};
};

/// What the counterparty's Logon proposed.
struct LogonDetails {
  int heartbeat_seconds{};  ///< 108
  bool reset_seq_num{};     ///< 141=Y
  std::uint64_t seq_num{};  ///< 34 of the Logon
};

/// One decision about a Logon, in the order they were taken. Recorded only by
/// a broker that enforces the run session policy (serve).
struct LogonDecision {
  /// Who decided: the broker's sequence policy, which saw the Logon, or the
  /// FIX engine itself, which refused it before the application saw it (a
  /// MsgSeqNum below the expected one, a SendingTime or CompID problem). For
  /// the latter only the Logout it sent is known.
  enum class By : std::uint8_t { sequence_policy, fix_engine };
  By by{};
  bool accepted{};
  /// A LogonReason name, or "rejected_by_fix_engine".
  std::string reason;
  /// The policy's words, or the Text of the Logout the FIX engine sent.
  std::string detail;
  /// The Logon's fields as received; absent when the Logon was not seen.
  std::optional<std::uint64_t> msg_seq_num;
  std::optional<bool> reset_seq_num_flag;
  std::optional<std::uint64_t> next_expected_msg_seq_num;
  /// The session's numbers when the policy decided.
  std::optional<std::uint64_t> expected_incoming;
  std::optional<std::uint64_t> next_outgoing;
};

/// The session's sequence state as the broker observed it.
struct SequenceObservation {
  /// The numbers in the session's store when the acceptor was created, before
  /// it took any connection.
  std::optional<std::uint64_t> initial_expected_incoming;
  std::optional<std::uint64_t> initial_next_outgoing;
  std::vector<LogonDecision> decisions;
};

/// Complete FIX messages as the FIX engine logged them on arrival, before it
/// judged them. Counts and comparisons only; no value from the wire is kept.
/// This separates "a message reached the engine" from "a Logon reached the
/// application" (SequenceObservation::decisions) and "a session exists"
/// (EngineCounters::logons). A connection that sent no complete message, or
/// whose first message was not a Logon, is not seen here.
struct ArrivalObservation {
  std::size_t for_session{};    ///< named this broker's session
  std::size_t for_no_session{}; ///< named no session the engine could give it to
  /// The first of `for_no_session`: which of its identifiers are not the
  /// configured ones. All false: they are, or it could not be read.
  bool begin_string_differs{};
  bool sender_comp_id_differs{}; ///< its 49 is not the configured initiator
  bool target_comp_id_differs{}; ///< its 56 is not this broker
};

/// An outbound application message the engine retransmitted by itself.
struct ResentMessage {
  std::uint64_t seq_num{};
  std::string msg_type;
  std::optional<std::string> exec_id;
  std::optional<std::string> orig_sending_time; ///< 122
  std::optional<std::string> sending_time;      ///< 52
};

/// Blocks until a predicate over fixture state holds, or the deadline passes.
/// There is no sleep-and-hope anywhere in these fixtures: a missing event
/// becomes a timeout, which is an ERROR, never a pass.
class Waitable {
public:
  template <typename Pred>
  [[nodiscard]] bool wait_for(Pred pred, std::chrono::milliseconds timeout) const {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, timeout, [&] { return pred(); });
  }

  /// Reads fixture state under the same lock the callbacks write it with.
  template <typename Fn>
  auto with_lock(Fn fn) const {
    const std::lock_guard lock(mutex_);
    return fn();
  }

protected:
  mutable std::mutex mutex_;
  mutable std::condition_variable condition_;
};

/// Asks the OS for a free loopback port and gives it straight back.
///
/// QuickFIX cannot be told to listen on port 0 -- see docs/M0-deviations.md
/// C1 -- so the port has to be chosen before the acceptor is configured. The
/// probe socket is closed immediately, which is exactly what leaves a window
/// for somebody else to take the port. That window is real and is handled by
/// retrying, not by pretending the reservation holds.
[[nodiscard]] std::expected<std::uint16_t, std::string> reserve_ephemeral_port();

/// Broker side: a QuickFIX acceptor over the authoritative BrokerLedger.
///
/// It accepts one order and executes it once, on command from the test. It
/// never retransmits anything itself -- a replay in this experiment must come
/// from the session engine's own store, or it proves nothing.
class BrokerEngine : public FIX::Application, public Waitable {
public:
  BrokerEngine(std::string settings, model::FixtureOrder fixture = {});
  /// A broker whose ledger takes orders by `admission` rather than by
  /// matching a fixture -- the serve broker.
  BrokerEngine(std::string settings, model::OrderIdentity identity,
               model::OrderAdmission admission);
  ~BrokerEngine() override;

  BrokerEngine(const BrokerEngine &) = delete;
  BrokerEngine &operator=(const BrokerEngine &) = delete;

  /// Starts the acceptor and returns the port the OS actually bound, read
  /// back from the acceptor rather than assumed from the configuration.
  [[nodiscard]] std::uint16_t start();
  /// Takes no application message at all, a NewOrderSingle included: each
  /// is counted as unsupported and answered by QuickFIX with a
  /// BusinessMessageReject (380=3). For a session-only run; call before
  /// start().
  void take_no_application_messages() { orders_supported_ = false; }
  /// Enforces the serve run's session policy; call before start().
  ///  - Logon: the strict sequence policy (sequence_policy.hpp). A Logon that
  ///    fails it is refused before QuickFIX answers it, and once the run's
  ///    first Logon decision is a refusal, every later Logon is refused too.
  ///  - Orders: acknowledge() refuses an order whose origin in the run is not
  ///    confirmed (order_origin), whatever the caller decided.
  /// The demo experiments do not call it: their reconnects are the subject
  /// under test.
  void enforce_run_session_policy() { run_session_policy_ = true; }
  /// The scenario profile (M1.1): OrderCancelRequest and
  /// OrderCancelReplaceRequest are recorded for the runner, which answers
  /// them itself with an OrderCancelReject, instead of being refused by the
  /// FIX engine with a BusinessMessageReject. Call before start().
  void record_cancel_requests() { cancel_requests_recorded_ = true; }
  /// Called after each inbound event is recorded, outside the engine's lock,
  /// from QuickFIX's thread. Set before start().
  void set_event_sink(std::function<void(Inbound)> sink) { sink_ = std::move(sink); }
  void stop();

  /// Accepts the order received so far and sends its acknowledgement. Under
  /// the run session policy, only the first order of the run's first
  /// session, carrying neither PossDupFlag nor PossResend, can be accepted.
  /// The receipt is what toApp saw of the acknowledgement (SendReceipt).
  [[nodiscard]] std::expected<SendReceipt, std::string> acknowledge();
  /// Records one execution and sends its report, with its receipt.
  [[nodiscard]] std::expected<SendReceipt, std::string>
  fill(std::string exec_id, model::Quantity last_qty, model::Price last_px);

  /// Sends an already-issued report again as a new application message.
  ///
  /// This is the business duplicate of scenarios C and D: a fresh MsgSeqNum,
  /// no PossDupFlag, the same execution identity. Nothing in the session layer
  /// has grounds to filter it, so whether the execution is counted once or
  /// twice is decided entirely by the client application -- which is the only
  /// place worth measuring it. It is not a session retransmission and must
  /// never be confused with one.
  ///
  /// The broker's own ledger is untouched: one execution, described twice.
  [[nodiscard]] std::expected<void, std::string> repeat(const std::string &exec_id);

  /// Sends the answer to an order the broker refuses. The ledger is not
  /// touched. Success means the FIX engine took the message for the
  /// session, as for every other send here; it says nothing of delivery.
  [[nodiscard]] std::expected<SendReceipt, std::string> refuse(const OrderRefusal &refusal);

  /// Sends a report built elsewhere (the scenario runner's ReportFactory).
  /// The engine's own ledger is not involved.
  [[nodiscard]] std::expected<SendReceipt, std::string> send_report(const model::ExecutionReport &report) {
    return send(report);
  }
  /// Sends an OrderCancelReject. The ledger is not touched.
  [[nodiscard]] std::expected<void, std::string> send_cancel_reject(const CancelReject &reject);
  /// M1.3: as send_report and send_cancel_reject, and says which MsgSeqNum
  /// the message went out under, as toApp saw it on this thread. With
  /// `retain`, keeps a copy of the message for replay(). Neither the receipt
  /// nor the copy depends on the bounded record of outbound messages.
  [[nodiscard]] std::expected<SendReceipt, std::string> send_report_observed(const model::ExecutionReport &report,
                                                                             bool retain);
  [[nodiscard]] std::expected<SendReceipt, std::string> send_cancel_reject_observed(const CancelReject &reject,
                                                                                    bool retain);
  /// M1.3: whether the retained message is, field for field and with the
  /// same fields present, the message `report` maps to -- TransactTime(60)'s
  /// value aside, which is taken when the report is first sent. An empty
  /// string when it is; otherwise what differs.
  [[nodiscard]] std::string retained_mismatch(std::size_t retained, const model::ExecutionReport &report) const;
  /// The same for an OrderCancelReject: every field, its value included.
  [[nodiscard]] std::string retained_mismatch(std::size_t retained, const CancelReject &reject) const;
  /// M1.3: sends a retained message again as a new application message
  /// (ReplayOptions). Before it leaves, toApp checks that its body is the
  /// retained body and its header carries no 43 or 122 and 97 only as asked;
  /// otherwise the FIX engine is told not to send it, and this fails.
  [[nodiscard]] std::expected<SendReceipt, std::string> replay(std::size_t retained, ReplayOptions options);
  /// How many messages are retained for replay.
  [[nodiscard]] std::size_t retained_messages() const;
  /// Every OrderCancelRequest and OrderCancelReplaceRequest recorded.
  [[nodiscard]] std::vector<InboundRequest> inbound_requests() const;
  /// The session-level messages seen so far, and how many did not fit.
  [[nodiscard]] SessionMessageLog session_messages() const;

  [[nodiscard]] bool wait_logon(std::chrono::milliseconds timeout) const;
  [[nodiscard]] bool wait_order(std::chrono::milliseconds timeout) const;

  [[nodiscard]] model::BrokerSnapshot snapshot() const { return ledger_.snapshot(); }
  /// A report this broker issued, exactly as issued. Reads the ledger;
  /// sends nothing.
  [[nodiscard]] std::expected<model::ExecutionReport, model::LedgerError>
  issued_report(const std::string &exec_id) const {
    return ledger_.reissue(exec_id);
  }
  [[nodiscard]] EngineCounters counters() const;
  [[nodiscard]] std::vector<std::string> errors() const;
  [[nodiscard]] std::optional<model::NewOrder> received_order() const;
  /// Messages QuickFIX retransmitted from its own store. Nothing in this
  /// fixture can produce one.
  [[nodiscard]] std::vector<ResentMessage> resent() const;
  [[nodiscard]] bool wait_resent(std::size_t count, std::chrono::milliseconds timeout) const;
  /// Blocks until this engine has logged on `count` times. A reconnect is a
  /// second logon, so this is how a test waits for one.
  [[nodiscard]] bool wait_logons(std::size_t count, std::chrono::milliseconds timeout) const;

  /// Every NewOrderSingle the application received, in order, the first
  /// included. `received_order()` is still the first one only.
  [[nodiscard]] std::vector<InboundOrder> inbound_orders() const;
  /// The most recent Logon the counterparty sent, if any.
  [[nodiscard]] std::optional<LogonDetails> logon_details() const;
  /// The session's sequence state and every Logon decision so far.
  [[nodiscard]] SequenceObservation sequence() const;
  /// What arrived, as the FIX engine logged it. Recorded only under the run
  /// session policy.
  [[nodiscard]] ArrivalObservation arrivals() const;
  /// The run's first Logon decision, if one has been taken.
  [[nodiscard]] std::optional<LogonDecision> first_logon_decision() const;
  /// Whether the session is logged on right now: a Logon happened and no
  /// Logout or disconnect has followed it.
  [[nodiscard]] bool logged_on() const;

  /// Asks QuickFIX to end the session with a Logout. Returns once the request
  /// is made; the counterparty's answer arrives as a callback.
  [[nodiscard]] std::expected<void, std::string> logout(const std::string &reason);

  /// Every callback bumps this. A waiter reads it, inspects whatever state
  /// it cares about, and then waits for it to move -- no polling, and no
  /// event lost between the inspection and the wait.
  [[nodiscard]] std::uint64_t generation() const;
  /// Blocks until the generation differs from `seen` or the timeout passes.
  /// True if it moved.
  [[nodiscard]] bool wait_change(std::uint64_t seen, std::chrono::milliseconds timeout) const;

  // FIX::Application
  void onCreate(const FIX::SessionID &) override;
  void onLogon(const FIX::SessionID &) override;
  void onLogout(const FIX::SessionID &) override;
  void toAdmin(FIX::Message &, const FIX::SessionID &) override;
  void toApp(FIX::Message &, const FIX::SessionID &) EXCEPT(FIX::DoNotSend) override;
  void fromAdmin(const FIX::Message &, const FIX::SessionID &)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon)
          override;
  void fromApp(const FIX::Message &, const FIX::SessionID &)
      EXCEPT(
          FIX::FieldNotFound,
          FIX::IncorrectDataFormat,
          FIX::IncorrectTagValue,
          FIX::UnsupportedMessageType) override;

private:
  struct Impl;
  [[nodiscard]] std::expected<SendReceipt, std::string> send(const model::ExecutionReport &report);
  /// M1.3: hands `message` to the session and returns what toApp saw of it
  /// on this thread; `replay` names the retained message it must match.
  [[nodiscard]] std::expected<SendReceipt, std::string> send_watched(FIX::Message &message, bool retain,
                                                                     std::optional<std::size_t> replay,
                                                                     bool poss_resend, const std::string &what);
  /// Under the lock: records that something happened, and wakes waiters.
  void bump();
  /// Under the lock: keeps one session-level record (bounded).
  void keep(SessionMessageRecord record);
  /// Outside the lock.
  void emit(InboundKind kind, std::size_t index) const;

  model::BrokerLedger ledger_;
  std::unique_ptr<Impl> impl_;
  EngineCounters counters_;
  std::vector<std::string> errors_;
  std::vector<ResentMessage> resent_;
  std::optional<FIX::SessionID> session_;
  std::optional<model::NewOrder> order_;
  std::vector<InboundOrder> inbound_;
  std::optional<LogonDetails> logon_;
  SequenceObservation sequence_;
  bool logged_on_{};
  /// Set while the application itself asked for a Logout, so that the Logout
  /// is not mistaken for the FIX engine refusing a Logon.
  bool logout_requested_{};
  /// Set by a policy refusal until its Logout passes through toAdmin.
  bool policy_logout_pending_{};
  std::uint64_t generation_{};
  /// Set before start() and only read by callbacks after it.
  bool orders_supported_{true};
  bool run_session_policy_{false};
  bool cancel_requests_recorded_{false};
  std::function<void(Inbound)> sink_;
  std::vector<InboundRequest> requests_;
  SessionMessageLog session_log_;
  std::chrono::steady_clock::time_point created_{std::chrono::steady_clock::now()};
  /// TestReqIDs awaiting a Heartbeat, by the side that sent the TestRequest.
  /// Compared in memory, never written anywhere; at most a few each.
  std::deque<std::string> test_requests_from_peer_;
  std::deque<std::string> test_requests_from_us_;
  /// ClOrdIDs of application messages the FIX engine is about to refuse with
  /// a BusinessMessageReject, by MsgSeqNum, so toApp can add 379.
  std::deque<std::pair<std::uint64_t, std::string>> refused_ref_ids_;
  /// What was handed to the session, for matching inbound BusinessMessageRejects.
  std::deque<OutboundAppMessage> outbound_app_;
  std::size_t outbound_app_dropped_{};
  ArrivalObservation arrivals_;
  void note_arrival(bool for_session, const std::string &message);
  void match_reference(SessionMessageRecord &record, const std::optional<std::string> &ref_id) const;
};

/// A started broker and the port it is listening on.
struct StartedBroker {
  std::unique_ptr<BrokerEngine> engine;
  std::uint16_t port{};
};

/// Starts a broker on an OS-selected loopback port, retrying a bounded number
/// of times if the port is taken between the probe and the bind. Bounded:
/// looping until it works would turn a misconfigured machine into a hang.
[[nodiscard]] std::expected<StartedBroker, std::string> start_broker(
    const std::filesystem::path &store,
    const std::filesystem::path &log,
    const std::filesystem::path &dictionary,
    model::FixtureOrder fixture = {},
    int attempts = 8);

/// Client side: a QuickFIX initiator over the ClientLedger.
///
/// Reaching this fixture's ledger means the application recorded something.
/// The engine having delivered a message does not; the oracle reads the
/// ledger for exactly that reason.
class ClientEngine : public FIX::Application, public Waitable {
public:
  ClientEngine(std::string settings, model::ClientMode mode);
  ~ClientEngine() override;

  ClientEngine(const ClientEngine &) = delete;
  ClientEngine &operator=(const ClientEngine &) = delete;

  void start();
  void stop();

  [[nodiscard]] std::expected<void, std::string> send_order(const model::NewOrder &order);

  [[nodiscard]] bool wait_logon(std::chrono::milliseconds timeout) const;
  /// Waits until the ledger has applied `count` executions. Application state,
  /// not a wire event -- the difference is the point.
  [[nodiscard]] bool wait_applied(std::size_t count, std::chrono::milliseconds timeout) const;
  /// Waits until `count` trade reports have been delivered, applied or not.
  [[nodiscard]] bool wait_reports(std::size_t count, std::chrono::milliseconds timeout) const;

  [[nodiscard]] model::ClientSnapshot snapshot() const { return ledger_.snapshot(); }
  [[nodiscard]] EngineCounters counters() const;
  [[nodiscard]] std::vector<std::string> errors() const;
  [[nodiscard]] std::vector<model::ApplyOutcome> outcomes() const;
  [[nodiscard]] bool wait_logons(std::size_t count, std::chrono::milliseconds timeout) const;

  // FIX::Application
  void onCreate(const FIX::SessionID &) override;
  void onLogon(const FIX::SessionID &) override;
  void onLogout(const FIX::SessionID &) override;
  void toAdmin(FIX::Message &, const FIX::SessionID &) override;
  void toApp(FIX::Message &, const FIX::SessionID &) EXCEPT(FIX::DoNotSend) override;
  void fromAdmin(const FIX::Message &, const FIX::SessionID &)
      EXCEPT(FIX::FieldNotFound, FIX::IncorrectDataFormat, FIX::IncorrectTagValue, FIX::RejectLogon)
          override;
  void fromApp(const FIX::Message &, const FIX::SessionID &)
      EXCEPT(
          FIX::FieldNotFound,
          FIX::IncorrectDataFormat,
          FIX::IncorrectTagValue,
          FIX::UnsupportedMessageType) override;

private:
  struct Impl;

  model::ClientLedger ledger_;
  std::unique_ptr<Impl> impl_;
  EngineCounters counters_;
  std::vector<std::string> errors_;
  std::vector<model::ApplyOutcome> outcomes_;
  std::optional<FIX::SessionID> session_;
};

} // namespace faulthex::fixtures
