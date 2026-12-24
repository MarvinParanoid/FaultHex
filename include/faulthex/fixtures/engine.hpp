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
#include <expected>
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
  void stop();

  /// Accepts the order received so far and sends its acknowledgement. Under
  /// the run session policy, only the first order of the run's first
  /// session, carrying neither PossDupFlag nor PossResend, can be accepted.
  [[nodiscard]] std::expected<void, std::string> acknowledge();
  /// Records one execution and sends its report.
  [[nodiscard]] std::expected<void, std::string>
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
  [[nodiscard]] std::expected<void, std::string> refuse(const OrderRefusal &refusal);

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
  [[nodiscard]] std::expected<void, std::string> send(const model::ExecutionReport &report);
  /// Under the lock: records that something happened, and wakes waiters.
  void bump();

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
