#include "checks.hpp"

#include <algorithm>
#include <format>
#include <optional>

namespace faulthex::experiment {
namespace {

std::string list(const std::vector<std::string> &values) {
  std::string out;
  for (const auto &value : values) {
    if (!out.empty()) {
      out += ",";
    }
    out += value;
  }
  return out.empty() ? "none" : out;
}

std::vector<std::string> sorted(std::vector<std::string> values) {
  std::ranges::sort(values);
  return values;
}

} // namespace

// ---------------------------------------------------------------------------
// Ledgers
// ---------------------------------------------------------------------------

LedgerAgreement compare_ledgers(
    const model::BrokerSnapshot &broker, const model::ClientSnapshot &client) {
  LedgerAgreement out;

  out.quantities.held =
      broker.executed_qty == client.executed_qty && broker.leaves_qty == client.leaves_qty;
  out.quantities.observed = std::format(
      "broker executed={} leaves={} | client executed={} leaves={}", broker.executed_qty,
      broker.leaves_qty, client.executed_qty, client.leaves_qty);

  out.order_identity.held = broker.cl_ord_id == client.cl_ord_id
      && broker.order_id == client.order_id && broker.symbol == client.symbol
      && broker.original_qty == client.original_qty;
  out.order_identity.observed = std::format(
      "broker {}/{} {} qty {} | client {}/{} {} qty {}", broker.cl_ord_id, broker.order_id,
      broker.symbol, broker.original_qty, client.cl_ord_id, client.order_id, client.symbol,
      client.original_qty);

  out.order_status.held = broker.order_status == client.order_status;
  out.order_status.observed = std::format(
      "broker {} | client {}", model::to_string(broker.order_status),
      model::to_string(client.order_status));

  out.execution_ids.held = sorted(broker.unique_exec_ids) == sorted(client.unique_exec_ids);
  out.execution_ids.observed =
      std::format("broker [{}] | client [{}]", list(sorted(broker.unique_exec_ids)),
                  list(sorted(client.unique_exec_ids)));

  out.client_claim.held = client.last_reported_cum_qty == client.executed_qty;
  out.client_claim.observed = std::format(
      "the broker's last claimed CumQty was {}; the client accumulated {} from LastQty",
      client.last_reported_cum_qty, client.executed_qty);

  out.client_accounting.held = client.applied_execution_count == client.unique_exec_ids.size();
  out.client_accounting.observed = std::format(
      "applied={} distinct execution ids={}", client.applied_execution_count,
      client.unique_exec_ids.size());

  return out;
}

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

Finding evaluate_transport_intact(const std::vector<Evidence::Record> &records) {
  const auto observed = count_type(records, "frame_observed");
  const auto forwarded = count_type(records, "frame_forwarded");
  const auto abandoned = count_type(records, "frame_abandoned");
  const auto failed_writes = count_type(records, "frame_write_failed");
  const auto injected = count_type(records, "fault_injected");
  const auto closes = count_type(records, "connection_close");
  const auto errors = count_type(records, "proxy_error");
  return {
      .held = observed == forwarded && abandoned == 0 && failed_writes == 0 && injected == 0
          && closes == 0 && errors == 0,
      .observed = std::format(
          "observed={} forwarded={} abandoned={} write_failed={} injected={} closed={} errors={}",
          observed, forwarded, abandoned, failed_writes, injected, closes, errors),
      .evidence = ids_of_type(records, "connection_open")};
}

} // namespace faulthex::experiment
