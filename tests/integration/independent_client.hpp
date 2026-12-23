#pragma once

// The client half of the serve end-to-end tests: ExecutionReports read off
// the wire by this file's own parsing, then applied to a ClientLedger.
//
// Independent on purpose. Nothing here calls fixtures::fix44_mapping or
// model::Price::parse: if the broker's mapping and this reader shared code, a
// field that was wrong in both directions would still agree. The readers are
// deliberately small -- whole-number quantities, prices with at most two
// decimals, the three status pairs P1.1 sends -- and refuse anything else
// with a message, so a test fails on the first field that is not as expected.
//
// Test-only; used by the Catch2 E2E tests and by the separate-process driver.

#include "faulthex/model/ledger.hpp"
#include "faulthex/model/order.hpp"

#include <quickfix/Message.h>

#include <charconv>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

namespace faulthex::test {

/// The raw text of a body tag, or an error naming the tag.
[[nodiscard]] inline std::expected<std::string, std::string> raw_tag(const FIX::Message &message, int tag) {
  if (!message.isSetField(tag)) {
    return std::unexpected(std::format("tag {} is absent", tag));
  }
  return message.getField(tag);
}

/// A whole number, exactly as it appears; no sign, no fraction.
[[nodiscard]] inline std::expected<std::int64_t, std::string> read_whole(const FIX::Message &message, int tag) {
  const auto text = raw_tag(message, tag);
  if (!text) {
    return std::unexpected(text.error());
  }
  std::int64_t value{};
  const auto *first = text->data();
  const auto *last = first + text->size();
  const auto [end, ec] = std::from_chars(first, last, value);
  if (ec != std::errc{} || end != last || text->empty() || text->front() == '-') {
    return std::unexpected(std::format("tag {} '{}' is not a whole number", tag, *text));
  }
  return value;
}

/// A price as an integer number of hundredths: "100", "100.5", "100.50".
[[nodiscard]] inline std::expected<std::int64_t, std::string> read_cents(const FIX::Message &message, int tag) {
  const auto text = raw_tag(message, tag);
  if (!text) {
    return std::unexpected(text.error());
  }
  const std::string_view view{*text};
  const auto dot = view.find('.');
  const auto integral = view.substr(0, dot);
  std::string fraction{dot == std::string_view::npos ? std::string_view{} : view.substr(dot + 1)};
  const auto all_digits = [](std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
  };
  if (!all_digits(integral) || (dot != std::string_view::npos && !all_digits(fraction)) || fraction.size() > 2) {
    return std::unexpected(std::format("tag {} '{}' is not a price with at most two decimals", tag, *text));
  }
  fraction.resize(2, '0');
  std::int64_t units{};
  std::int64_t hundredths{};
  std::from_chars(integral.data(), integral.data() + integral.size(), units);
  std::from_chars(fraction.data(), fraction.data() + fraction.size(), hundredths);
  return units * 100 + hundredths;
}

/// One ExecutionReport as this client understands it.
[[nodiscard]] inline std::expected<model::ExecutionReport, std::string>
read_report(const FIX::Message &message) {
  model::ExecutionReport r;
  const auto text = [&](int tag, std::string &into) -> std::expected<void, std::string> {
    auto value = raw_tag(message, tag);
    if (!value) {
      return std::unexpected(value.error());
    }
    into = std::move(*value);
    return {};
  };
  for (const auto &[tag, field] : {std::pair{37, &r.order_id}, std::pair{11, &r.cl_ord_id},
                                   std::pair{17, &r.exec_id}, std::pair{55, &r.symbol}}) {
    if (auto ok = text(tag, *field); !ok) {
      return std::unexpected(ok.error());
    }
  }
  std::string exec_type;
  std::string ord_status;
  std::string side;
  for (const auto &[tag, field] : {std::pair{150, &exec_type}, std::pair{39, &ord_status},
                                   std::pair{54, &side}}) {
    if (auto ok = text(tag, *field); !ok) {
      return std::unexpected(ok.error());
    }
  }
  if (side != "1") {
    return std::unexpected(std::format("Side '{}' is not Buy", side));
  }
  if (exec_type == "0" && ord_status == "0") {
    r.exec_type = model::ExecType::New;
    r.ord_status = model::OrdStatus::New;
  } else if (exec_type == "F" && ord_status == "1") {
    r.exec_type = model::ExecType::Trade;
    r.ord_status = model::OrdStatus::PartiallyFilled;
  } else if (exec_type == "F" && ord_status == "2") {
    r.exec_type = model::ExecType::Trade;
    r.ord_status = model::OrdStatus::Filled;
  } else {
    return std::unexpected(std::format("ExecType '{}' with OrdStatus '{}' is not expected", exec_type, ord_status));
  }
  for (const auto &[tag, field] : {std::pair{38, &r.order_qty}, std::pair{14, &r.cum_qty},
                                   std::pair{151, &r.leaves_qty}}) {
    const auto value = read_whole(message, tag);
    if (!value) {
      return std::unexpected(value.error());
    }
    *field = *value;
  }
  const auto avg = read_cents(message, 6);
  if (!avg) {
    return std::unexpected(avg.error());
  }
  r.avg_px = model::Price::from_scaled(*avg);
  if (r.exec_type == model::ExecType::Trade) {
    const auto last_qty = read_whole(message, 32);
    const auto last_px = read_cents(message, 31);
    if (!last_qty) {
      return std::unexpected(last_qty.error());
    }
    if (!last_px) {
      return std::unexpected(last_px.error());
    }
    r.last_qty = *last_qty;
    r.last_px = model::Price::from_scaled(*last_px);
  }
  return r;
}

/// A ClientLedger fed by read_report: what the external application would
/// hold if it applied the reports correctly.
class IndependentClient {
public:
  explicit IndependentClient(const model::NewOrder &sent) { ledger_.record_sent_order(sent); }

  /// Reads and applies one report; the error says which step refused it.
  std::expected<model::ApplyOutcome, std::string> apply(const FIX::Message &message) {
    const auto report = read_report(message);
    if (!report) {
      return std::unexpected(report.error());
    }
    const auto applied = ledger_.apply(*report);
    if (!applied) {
      return std::unexpected(std::format("the client ledger refused {}: {}", report->exec_id,
                                         applied.error().detail));
    }
    return *applied;
  }

  [[nodiscard]] model::ClientSnapshot snapshot() const { return ledger_.snapshot(); }

private:
  model::ClientLedger ledger_;
};

} // namespace faulthex::test
