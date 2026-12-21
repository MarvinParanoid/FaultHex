#include "evidence.hpp"

#include <format>

namespace faulthex::experiment {
namespace {

const nlohmann::json &empty_object() {
  static const nlohmann::json object = nlohmann::json::object();
  return object;
}

} // namespace

std::uint64_t Evidence::note(std::string_view type, nlohmann::json context) {
  const std::uint64_t id = journal_.record(type, context);
  store(id, type, context);
  return id;
}

void Evidence::on_journal_event(
    std::uint64_t id, std::string_view type, const nlohmann::json &context) {
  store(id, type, context);
}

void Evidence::store(std::uint64_t id, std::string_view type, const nlohmann::json &context) {
  {
    const std::lock_guard lock(mutex_);
    if (records_.size() >= kMaxRecords) {
      if (!truncated_) {
        truncated_ = true;
        journal_.fail(std::format(
            "the experiment stopped keeping evidence after {} events; its verdict would be "
            "drawn from a truncated record",
            kMaxRecords));
      }
      return;
    }
    records_.push_back(Record{.id = id, .type = std::string{type}, .context = context});
  }
  condition_.notify_all();
}

bool is_type(const Evidence::Record &record, std::string_view type) noexcept {
  return record.type == type;
}

std::string text(const nlohmann::json &object, std::string_view key) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_string()) {
    return {};
  }
  return found->get<std::string>();
}

std::uint64_t number(const nlohmann::json &object, std::string_view key) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_number_integer()) {
    return 0;
  }
  // A signed field that went negative is not a sequence number, a byte count
  // or a quantity this code can use. Converting it would wrap into a huge
  // positive value that compares plausibly against anything.
  if (found->is_number_integer() && !found->is_number_unsigned()
      && found->get<std::int64_t>() < 0) {
    return 0;
  }
  return found->get<std::uint64_t>();
}

std::optional<std::uint64_t> integer_at(const nlohmann::json &object, std::string_view key) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_number_integer()) {
    return std::nullopt;
  }
  if (!found->is_number_unsigned() && found->get<std::int64_t>() < 0) {
    return std::nullopt;
  }
  return found->get<std::uint64_t>();
}

bool flag(const nlohmann::json &object, std::string_view key) {
  const auto found = object.find(key);
  return found != object.end() && found->is_boolean() && found->get<bool>();
}

const nlohmann::json &frame_of(const Evidence::Record &record) {
  const auto found = record.context.find("frame");
  if (found == record.context.end() || !found->is_object()) {
    return empty_object();
  }
  return *found;
}

std::vector<Evidence::Record> before(
    const std::vector<Evidence::Record> &records, std::uint64_t marker) {
  std::vector<Evidence::Record> earlier;
  earlier.reserve(records.size());
  for (const auto &record : records) {
    if (record.id < marker) {
      earlier.push_back(record);
    }
  }
  return earlier;
}

std::vector<const Evidence::Record *> rejections(const std::vector<Evidence::Record> &records) {
  std::vector<const Evidence::Record *> found;
  for (const auto &record : records) {
    // Only an observed frame counts. A rejection named in some other event's
    // context -- a close reason, say -- is not a message that crossed the
    // wire, and treating it as one would invent evidence.
    if (!is_type(record, "frame_observed")) {
      continue;
    }
    const auto msg_type = text(frame_of(record), "msg_type");
    if (msg_type == "3" || msg_type == "j") {
      found.push_back(&record);
    }
  }
  return found;
}

} // namespace faulthex::experiment
