#pragma once

#include "faulthex/wire/frame.hpp"

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace faulthex::wire {

/// Tags that must not repeat within one frame: every field the fault predicate
/// or the journal reads. A repeat is rejected rather than resolved by a
/// first-wins or last-wins rule, because either rule would let a crafted frame
/// disagree with what QuickFIX sees.
[[nodiscard]] std::span<const int> critical_tags() noexcept;

/// The FIX 4.4 length/data field pairs. M0 supports plain tag-value only, so a
/// frame carrying any of these is reported as unsupported rather than guessed
/// at. Note this does NOT affect framing -- see StreamFramer's class comment.
[[nodiscard]] std::span<const int> data_field_tags() noexcept;

/// Reassembles FIX 4.4 frames from a TCP byte stream.
///
/// Framing is driven entirely by BodyLength(9):
///
///     8=FIX.4.4<SOH> 9=<n><SOH>  +  exactly n body bytes  +  10=ddd<SOH>
///
/// It never scans for `10=`, so a payload containing that sequence cannot
/// desynchronise it, and embedded SOH bytes are irrelevant to where a frame
/// ends. The three bytes following the body are required to be `10=`, which is
/// the real check that BodyLength was honest.
///
/// The restriction to plain tag-value belongs to metadata scanning, not to
/// framing: a frame carrying a length-prefixed DATA field is delimited
/// correctly and then reported as unsupported_data_field. Mis-framing is
/// therefore impossible rather than merely detectable.
///
/// One instance per direction per connection. Instances are not thread-safe and
/// are owned by the single proxy io_context thread.
///
/// After any error the framer is poisoned: every subsequent call returns the
/// same error. M0 deliberately has no resynchronisation heuristic -- the
/// connection is closed instead.
class StreamFramer {
public:
  StreamFramer() = default;
  explicit StreamFramer(Limits limits) noexcept;

  /// Adds freshly read bytes. Fails if the buffered total would exceed the
  /// configured high-water mark, which is reported as a resource limit rather
  /// than silently growing.
  [[nodiscard]] std::expected<void, FrameError> append(std::string_view chunk);

  /// Extracts the next complete frame.
  /// - a Frame            -- one frame was decoded and removed from the buffer
  /// - std::nullopt       -- well-formed so far, more bytes needed
  /// - FrameError         -- the stream is unusable; close the connection
  ///
  /// Call repeatedly after append() until it yields nullopt, so coalesced
  /// frames are all drained. Returns nullopt immediately on an empty buffer,
  /// so an empty feed cannot spin.
  [[nodiscard]] std::expected<std::optional<Frame>, FrameError> next();

  /// Asserts the stream ended on a frame boundary. Call on EOF.
  [[nodiscard]] std::expected<void, FrameError> finish() const;

  [[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size() - consumed_; }
  [[nodiscard]] bool failed() const noexcept { return error_.has_value(); }
  [[nodiscard]] const Limits &limits() const noexcept { return limits_; }

private:
  [[nodiscard]] std::string_view pending() const noexcept;
  [[nodiscard]] std::unexpected<FrameError> fail(FrameErrorKind kind, std::string detail, std::size_t offset = 0);

  Limits limits_{};
  std::string buffer_;
  std::size_t consumed_{0};
  std::optional<FrameError> error_;
};

} // namespace faulthex::wire
