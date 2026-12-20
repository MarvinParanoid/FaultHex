#include "faulthex/wire/framer.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <limits>

namespace faulthex::wire {
namespace {

constexpr std::string_view kBeginStringField = "8=";
constexpr std::string_view kSupportedBeginString = "FIX.4.4";
constexpr std::string_view kBodyLengthField = "9=";
constexpr std::string_view kCheckSumField = "10=";

/// Longest BodyLength we are willing to even parse before range-checking, so a
/// hostile run of digits cannot overflow the accumulator.
constexpr std::size_t kMaxBodyLengthDigits = 9;

namespace tag {
constexpr int BeginSeqNo = 7;
constexpr int ClOrdID = 11;
constexpr int CumQty = 14;
constexpr int EndSeqNo = 16;
constexpr int ExecID = 17;
constexpr int MsgSeqNum = 34;
constexpr int MsgType = 35;
constexpr int PossDupFlag = 43;
constexpr int SendingTime = 52;
constexpr int OrigSendingTime = 122;
constexpr int ExecType = 150;
} // namespace tag

constexpr std::array kCriticalTags{
    tag::BeginSeqNo,
    tag::ClOrdID,
    tag::CumQty,
    tag::EndSeqNo,
    tag::ExecID,
    tag::MsgSeqNum,
    tag::MsgType,
    tag::PossDupFlag,
    tag::SendingTime,
    tag::OrigSendingTime,
    tag::ExecType,
};

/// The FIX 4.4 DATA fields and their LENGTH partners. Values may contain SOH,
/// so a plain tag=value scan cannot read past them safely. Tag 9 (BodyLength)
/// and tag 383 (MaxMessageSize) are typed LENGTH in the dictionary but are not
/// data-length partners and are deliberately absent here.
/// tests/unit/test_framer.cpp re-derives this list from the pinned FIX44.xml.
constexpr std::array kDataFieldTags{
    89,  90,  91,  93,  95,  96,  212, 213, 348, 349, 350, 351, 352, 353, 354, 355,
    356, 357, 358, 359, 360, 361, 362, 363, 364, 365, 445, 446, 618, 619, 621, 622,
};

[[nodiscard]] constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

/// Strict unsigned decimal: digits only, no sign, no padding, no redundant
/// leading zero. FIX permits none of those in the fields we read.
[[nodiscard]] bool parse_strict_uint(std::string_view text, std::size_t max_digits, std::uint64_t &out) noexcept {
  if (text.empty() || text.size() > max_digits) {
    return false;
  }
  if (!std::ranges::all_of(text, is_digit)) {
    return false;
  }
  if (text.size() > 1 && text.front() == '0') {
    return false;
  }
  const char *first = text.data();
  const char *last = first + text.size();
  std::uint64_t value = 0;
  const auto [ptr, ec] = std::from_chars(first, last, value);
  if (ec != std::errc{} || ptr != last) {
    return false;
  }
  out = value;
  return true;
}

/// Signed integral quantity, tolerating an all-zero fractional part because
/// QuickFIX may render a Qty either way depending on how it was constructed.
/// A genuinely fractional value simply leaves the field unset -- it is not a
/// decode error, it only means the predicate cannot match on it.
[[nodiscard]] bool parse_integral_qty(std::string_view text, std::int64_t &out) noexcept {
  if (const auto dot = text.find('.'); dot != std::string_view::npos) {
    const std::string_view fraction = text.substr(dot + 1);
    if (fraction.empty() || !std::ranges::all_of(fraction, [](char c) { return c == '0'; })) {
      return false;
    }
    text = text.substr(0, dot);
  }
  bool negative = false;
  if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
    negative = text.front() == '-';
    text.remove_prefix(1);
  }
  std::uint64_t magnitude = 0;
  if (!parse_strict_uint(text, 18, magnitude)) {
    return false;
  }
  out = negative ? -static_cast<std::int64_t>(magnitude) : static_cast<std::int64_t>(magnitude);
  return true;
}

[[nodiscard]] std::uint32_t checksum_of(std::string_view bytes) noexcept {
  std::uint32_t sum = 0;
  for (const char c : bytes) {
    sum += static_cast<unsigned char>(c);
  }
  return sum % 256U;
}

} // namespace

std::string_view to_string(FrameErrorKind kind) noexcept {
  switch (kind) {
  case FrameErrorKind::malformed_begin_string:    return "malformed_begin_string";
  case FrameErrorKind::unsupported_begin_string:  return "unsupported_begin_string";
  case FrameErrorKind::malformed_body_length:     return "malformed_body_length";
  case FrameErrorKind::body_length_too_large:     return "body_length_too_large";
  case FrameErrorKind::header_too_large:          return "header_too_large";
  case FrameErrorKind::malformed_trailer:         return "malformed_trailer";
  case FrameErrorKind::checksum_mismatch:         return "checksum_mismatch";
  case FrameErrorKind::malformed_field:           return "malformed_field";
  case FrameErrorKind::duplicate_critical_tag:    return "duplicate_critical_tag";
  case FrameErrorKind::unsupported_data_field:    return "unsupported_data_field";
  case FrameErrorKind::missing_required_metadata: return "missing_required_metadata";
  case FrameErrorKind::buffer_overflow:           return "buffer_overflow";
  case FrameErrorKind::incomplete_at_eof:         return "incomplete_at_eof";
  }
  return "unknown";
}

std::span<const int> critical_tags() noexcept { return kCriticalTags; }
std::span<const int> data_field_tags() noexcept { return kDataFieldTags; }

StreamFramer::StreamFramer(Limits limits) noexcept
    : limits_(limits) {}

std::string_view StreamFramer::pending() const noexcept {
  return std::string_view{buffer_}.substr(consumed_);
}

std::unexpected<FrameError> StreamFramer::fail(FrameErrorKind kind, std::string detail, std::size_t offset) {
  if (!error_) {
    error_ = FrameError{.kind = kind, .detail = std::move(detail), .offset = offset};
  }
  return std::unexpected(*error_);
}

std::expected<void, FrameError> StreamFramer::append(std::string_view chunk) {
  if (error_) {
    return std::unexpected(*error_);
  }
  if (chunk.empty()) {
    return {};
  }
  if (buffered() + chunk.size() > limits_.max_buffered_bytes) {
    return fail(
        FrameErrorKind::buffer_overflow,
        std::format(
            "buffered {} + chunk {} exceeds limit {}",
            buffered(),
            chunk.size(),
            limits_.max_buffered_bytes));
  }
  // Reclaim the consumed prefix before growing, so a long-lived connection
  // does not accumulate dead bytes ahead of the read cursor.
  if (consumed_ > 0) {
    buffer_.erase(0, consumed_);
    consumed_ = 0;
  }
  buffer_.append(chunk);
  return {};
}

std::expected<std::optional<Frame>, FrameError> StreamFramer::next() {
  if (error_) {
    return std::unexpected(*error_);
  }

  const std::string_view in = pending();
  if (in.empty()) {
    return std::nullopt;
  }

  // --- BeginString(8) -------------------------------------------------------
  const std::size_t prefix = std::min(in.size(), kBeginStringField.size());
  if (in.substr(0, prefix) != kBeginStringField.substr(0, prefix)) {
    return fail(FrameErrorKind::malformed_begin_string, "stream does not start with \"8=\"");
  }
  if (in.size() < kBeginStringField.size()) {
    return std::nullopt;
  }
  const std::size_t begin_value_at = kBeginStringField.size();
  const std::size_t begin_soh = in.find(kSoh, begin_value_at);
  if (begin_soh == std::string_view::npos) {
    if (in.size() > limits_.max_header_bytes) {
      return fail(
          FrameErrorKind::header_too_large,
          std::format("no SOH terminating tag 8 within {} bytes", limits_.max_header_bytes));
    }
    return std::nullopt;
  }
  const std::string_view begin_string = in.substr(begin_value_at, begin_soh - begin_value_at);
  if (begin_string != kSupportedBeginString) {
    return fail(
        FrameErrorKind::unsupported_begin_string,
        std::format("BeginString \"{}\" is not {}", begin_string, kSupportedBeginString),
        begin_value_at);
  }

  // --- BodyLength(9) --------------------------------------------------------
  const std::size_t length_at = begin_soh + 1;
  const std::size_t available_for_field = in.size() - std::min(in.size(), length_at);
  const std::size_t length_prefix = std::min(available_for_field, kBodyLengthField.size());
  if (in.substr(length_at, length_prefix) != kBodyLengthField.substr(0, length_prefix)) {
    return fail(FrameErrorKind::malformed_body_length, "tag 9 does not directly follow tag 8", length_at);
  }
  if (available_for_field < kBodyLengthField.size()) {
    return std::nullopt;
  }
  const std::size_t length_value_at = length_at + kBodyLengthField.size();
  const std::size_t length_soh = in.find(kSoh, length_value_at);
  if (length_soh == std::string_view::npos) {
    if (in.size() > limits_.max_header_bytes) {
      return fail(
          FrameErrorKind::header_too_large,
          std::format("no SOH terminating tag 9 within {} bytes", limits_.max_header_bytes));
    }
    return std::nullopt;
  }

  const std::string_view length_text = in.substr(length_value_at, length_soh - length_value_at);
  std::uint64_t body_length = 0;
  if (!parse_strict_uint(length_text, kMaxBodyLengthDigits, body_length)) {
    return fail(
        FrameErrorKind::malformed_body_length,
        std::format("BodyLength \"{}\" is not a bare unsigned decimal", length_text),
        length_value_at);
  }
  if (body_length == 0 || body_length > limits_.max_body_length) {
    return fail(
        FrameErrorKind::body_length_too_large,
        std::format("BodyLength {} outside (0, {}]", body_length, limits_.max_body_length),
        length_value_at);
  }

  const std::size_t header_bytes = length_soh + 1;
  if (header_bytes > limits_.max_header_bytes) {
    return fail(
        FrameErrorKind::header_too_large,
        std::format("header of {} bytes exceeds limit {}", header_bytes, limits_.max_header_bytes));
  }

  // Checked addition: header and body are both already bounded well below the
  // limit, but the arithmetic is written so it cannot silently wrap.
  static_assert(std::numeric_limits<std::size_t>::max() > 2 * 64 * 1024);
  const std::size_t body_bytes = static_cast<std::size_t>(body_length);
  if (body_bytes > std::numeric_limits<std::size_t>::max() - header_bytes - kTrailerBytes) {
    return fail(FrameErrorKind::body_length_too_large, "frame length overflows size_t");
  }
  const std::size_t frame_bytes = header_bytes + body_bytes + kTrailerBytes;

  if (in.size() < frame_bytes) {
    return std::nullopt;
  }

  // --- Trailer: exactly "10=ddd<SOH>" where BodyLength says it must be -------
  const std::size_t trailer_at = header_bytes + body_bytes;
  const std::string_view trailer = in.substr(trailer_at, kTrailerBytes);
  if (trailer.substr(0, kCheckSumField.size()) != kCheckSumField) {
    return fail(
        FrameErrorKind::malformed_trailer,
        std::format("BodyLength {} does not end on a \"10=\" trailer", body_length),
        trailer_at);
  }
  const std::string_view checksum_text = trailer.substr(kCheckSumField.size(), 3);
  if (!std::ranges::all_of(checksum_text, is_digit) || trailer.back() != kSoh) {
    return fail(FrameErrorKind::malformed_trailer, "CheckSum is not three digits followed by SOH", trailer_at);
  }

  const std::uint32_t expected = checksum_of(in.substr(0, trailer_at));
  std::uint64_t declared = 0;
  // Three fixed-width digits: "007" is correct here, so the strict parser's
  // no-leading-zero rule must not apply.
  (void)std::from_chars(checksum_text.data(), checksum_text.data() + checksum_text.size(), declared);
  if (declared != expected) {
    return fail(
        FrameErrorKind::checksum_mismatch,
        std::format("CheckSum {} but computed {:03}", checksum_text, expected),
        trailer_at);
  }

  // --- Metadata scan over the body -----------------------------------------
  FrameMeta meta;
  bool have_msg_type = false;
  bool have_seq_num = false;
  bool first_field = true;
  std::array<bool, kCriticalTags.size()> seen{};

  std::size_t cursor = header_bytes;
  const std::size_t body_end = header_bytes + body_bytes;
  while (cursor < body_end) {
    const std::size_t equals = in.find('=', cursor);
    if (equals == std::string_view::npos || equals >= body_end) {
      return fail(FrameErrorKind::malformed_field, "body field has no '='", cursor);
    }
    const std::string_view tag_text = in.substr(cursor, equals - cursor);
    std::uint64_t tag_number = 0;
    if (!parse_strict_uint(tag_text, 9, tag_number) || tag_number == 0) {
      return fail(FrameErrorKind::malformed_field, std::format("bad tag \"{}\"", tag_text), cursor);
    }

    const std::size_t value_at = equals + 1;
    const std::size_t soh = in.find(kSoh, value_at);
    if (soh == std::string_view::npos || soh >= body_end) {
      return fail(
          FrameErrorKind::malformed_field,
          std::format("tag {} value is not SOH-terminated inside the body", tag_number),
          value_at);
    }
    const std::string_view value = in.substr(value_at, soh - value_at);
    if (value.empty()) {
      return fail(FrameErrorKind::malformed_field, std::format("tag {} has an empty value", tag_number), value_at);
    }

    const int tag_id = static_cast<int>(tag_number);
    if (std::ranges::find(kDataFieldTags, tag_id) != kDataFieldTags.end()) {
      return fail(
          FrameErrorKind::unsupported_data_field,
          std::format("tag {} is a FIX 4.4 length/data field; M0 supports plain tag-value only", tag_id),
          cursor);
    }
    if (const auto it = std::ranges::find(kCriticalTags, tag_id); it != kCriticalTags.end()) {
      const auto index = static_cast<std::size_t>(it - kCriticalTags.begin());
      if (seen[index]) {
        return fail(
            FrameErrorKind::duplicate_critical_tag,
            std::format("tag {} appears more than once", tag_id),
            cursor);
      }
      seen[index] = true;
    }

    // MsgType(35) is required to be the first body field in FIX 4.4, and
    // QuickFIX always emits it there. Enforcing it keeps a frame whose type we
    // misread from ever reaching the predicate.
    if (first_field && tag_id != tag::MsgType) {
      return fail(
          FrameErrorKind::malformed_field,
          std::format("first body field is tag {}, expected MsgType(35)", tag_id),
          cursor);
    }
    first_field = false;

    switch (tag_id) {
    case tag::MsgType:
      meta.msg_type = std::string{value};
      have_msg_type = true;
      break;
    case tag::MsgSeqNum: {
      std::uint64_t seq = 0;
      if (!parse_strict_uint(value, 19, seq)) {
        return fail(FrameErrorKind::malformed_field, std::format("MsgSeqNum \"{}\" is not numeric", value), value_at);
      }
      meta.seq_num = seq;
      have_seq_num = true;
      break;
    }
    case tag::ClOrdID:        meta.cl_ord_id = std::string{value}; break;
    case tag::ExecID:         meta.exec_id = std::string{value}; break;
    case tag::ExecType:       meta.exec_type = std::string{value}; break;
    case tag::SendingTime:    meta.sending_time = std::string{value}; break;
    case tag::OrigSendingTime: meta.orig_sending_time = std::string{value}; break;
    case tag::PossDupFlag:    meta.poss_dup = value == "Y"; break;
    case tag::CumQty: {
      std::int64_t qty = 0;
      if (parse_integral_qty(value, qty)) {
        meta.cum_qty = qty;
      }
      break;
    }
    case tag::BeginSeqNo: {
      std::uint64_t n = 0;
      if (parse_strict_uint(value, 19, n)) {
        meta.begin_seq_no = n;
      }
      break;
    }
    case tag::EndSeqNo: {
      std::uint64_t n = 0;
      if (parse_strict_uint(value, 19, n)) {
        meta.end_seq_no = n;
      }
      break;
    }
    default:
      break;
    }

    cursor = soh + 1;
  }

  if (!have_msg_type || !have_seq_num) {
    return fail(
        FrameErrorKind::missing_required_metadata,
        std::format("MsgType(35) present={}, MsgSeqNum(34) present={}", have_msg_type, have_seq_num));
  }

  Frame frame{.bytes = std::string{in.substr(0, frame_bytes)}, .meta = std::move(meta)};
  consumed_ += frame_bytes;
  return frame;
}

std::expected<void, FrameError> StreamFramer::finish() const {
  if (error_) {
    return std::unexpected(*error_);
  }
  if (buffered() != 0) {
    return std::unexpected(FrameError{
        .kind = FrameErrorKind::incomplete_at_eof,
        .detail = std::format("{} buffered bytes do not form a complete frame", buffered()),
        .offset = 0});
  }
  return {};
}

} // namespace faulthex::wire
