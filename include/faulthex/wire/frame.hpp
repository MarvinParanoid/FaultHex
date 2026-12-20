#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace faulthex::wire {

/// Which way a frame is travelling through the proxy. The proxy is not a FIX
/// endpoint, so direction is the only role information it carries.
enum class Direction : std::uint8_t {
  ClientToBroker,
  BrokerToClient,
};

[[nodiscard]] constexpr std::string_view to_string(Direction d) noexcept {
  return d == Direction::ClientToBroker ? "c2b" : "b2c";
}

/// Monotonically increasing identifier for one accepted proxy connection pair.
enum class ConnectionId : std::uint64_t {};

/// The FIX field separator. `|` is only ever a human-readable rendering.
inline constexpr char kSoh = '\x01';

/// Fixed size of a FIX trailer: "10=" + three digits + SOH.
inline constexpr std::size_t kTrailerBytes = 7;

/// Bounded read size for the proxy's socket reads (spec section 5.1).
inline constexpr std::size_t kDefaultReadChunkBytes = 8 * 1024;

struct Limits {
  /// Bytes from the start of the frame through the SOH terminating tag 9.
  std::size_t max_header_bytes = 256;
  /// Largest accepted BodyLength(9) value.
  std::size_t max_body_length = 64 * 1024;
  /// Total bytes a single direction may hold without yielding a frame.
  std::size_t max_buffered_bytes = 256 * 1024;
};

enum class FrameErrorKind : std::uint8_t {
  malformed_begin_string,    ///< Stream does not start with a well-formed 8=.
  unsupported_begin_string,  ///< Well-formed but not FIX.4.4.
  malformed_body_length,     ///< Tag 9 missing, non-numeric, signed, or padded.
  body_length_too_large,     ///< Tag 9 exceeds Limits::max_body_length.
  header_too_large,          ///< No complete 8=/9= header within the limit.
  malformed_trailer,         ///< No well-formed 10=ddd<SOH> where BodyLength says.
  checksum_mismatch,         ///< Trailer present but CheckSum(10) is wrong.
  malformed_field,           ///< A body field is not a well-formed tag=value pair.
  duplicate_critical_tag,    ///< A tag the predicate depends on appeared twice.
  unsupported_data_field,    ///< A length-prefixed DATA field; see note below.
  missing_required_metadata, ///< MsgType(35) or MsgSeqNum(34) absent.
  buffer_overflow,           ///< Limits::max_buffered_bytes would be exceeded.
  incomplete_at_eof,         ///< Stream ended mid-frame.
};

[[nodiscard]] std::string_view to_string(FrameErrorKind kind) noexcept;

/// A diagnosable decode failure. The framer never attempts to resynchronise
/// after one: the connection is closed and the error is reported verbatim.
struct FrameError {
  FrameErrorKind kind{};
  std::string detail;
  std::size_t offset{}; ///< Byte offset within the current frame, where known.
};

/// Fields the one-shot fault predicate and the journal need. Everything is
/// owned: no view into the framer's buffer escapes, so a later reallocation
/// cannot dangle.
///
/// This is deliberately NOT a FIX parser. Full dictionary validation stays with
/// QuickFIX at the session endpoints; this type exists so the proxy can decide
/// forward-or-drop and label journal entries.
struct FrameMeta {
  std::string msg_type;                           ///< 35, required
  std::uint64_t seq_num{};                        ///< 34, required
  std::optional<std::string> cl_ord_id;           ///< 11
  std::optional<std::string> exec_id;             ///< 17
  std::optional<std::string> exec_type;           ///< 150
  std::optional<std::int64_t> cum_qty;            ///< 14, integral values only
  bool poss_dup{};                                ///< 43 == Y
  std::optional<std::string> sending_time;        ///< 52
  std::optional<std::string> orig_sending_time;   ///< 122
  std::optional<std::uint64_t> begin_seq_no;      ///< 7
  std::optional<std::uint64_t> end_seq_no;        ///< 16
};

/// One complete, checksum-verified FIX frame together with its metadata.
/// `bytes` is exactly what arrived on the wire, byte for byte, including the
/// original tag 9 and tag 10; forwarding it must not re-serialise anything.
struct Frame {
  std::string bytes;
  FrameMeta meta;
};

} // namespace faulthex::wire
