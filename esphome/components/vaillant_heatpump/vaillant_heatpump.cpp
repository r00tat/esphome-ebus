#include "vaillant_heatpump.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace esphome {
namespace vaillant {

static const char *const TAG = "vaillant_heatpump";
static const uint8_t B509_PB = 0xB5;
static const uint8_t B509_SB = 0x09;
static const uint8_t B51A_SB = 0x1A;

void VaillantHeatPump::setup() {
  if (this->hub_ == nullptr) {
    return;
  }
  // Passive monitoring: requests and responses of other masters pass through
  // the hub's passive decoder (our own transactions do not). Matching replies
  // update the subscribed entities, in listen-only mode and while polling.
  this->hub_->add_on_frame_callback(
      [this](const ebus::EBUSDecodedFrame &frame) { this->handle_passive_frame(frame); });
  this->hub_->add_on_response_callback(
      [this](const ebus::EBUSDecodedFrame &response) { this->handle_passive_response(response); });
  if (this->hub_->is_listen_only()) {
    ESP_LOGW(TAG, "eBUS hub is in listen-only mode: heat-pump entities update from passively observed "
                  "traffic only");
  }
}

void VaillantHeatPump::update() {
  if (this->hub_ == nullptr || this->hub_->is_listen_only()) {
    // A passive hub never transmits: queued polls would only fill its request
    // queue (same guard as vaillant_vrc720 / vaillant_energy).
    return;
  }
  // Resume an unfinished cycle instead of restarting it. A cycle that overruns
  // the interval (a longer subscription list, or a hub that is being starved by
  // the other components) would otherwise be reset to index 0 every interval,
  // and the tail of the list would never be polled at all.
  if (this->cycle_started_ && this->next_index_ < this->queries_.size()) {
    ESP_LOGD(TAG, "Poll cycle still at %u/%u queries, continuing", static_cast<unsigned>(this->next_index_),
             static_cast<unsigned>(this->queries_.size()));
    return;
  }
  // Start a new cycle; loop() paces the individual queries across the interval.
  const uint32_t interval = this->get_update_interval();
  const uint32_t count = static_cast<uint32_t>(this->queries_.empty() ? 1 : this->queries_.size());
  this->gap_ms_ = std::max<uint32_t>(200, interval / count);
  this->next_index_ = 0;
  this->cycle_started_ = true;
}

void VaillantHeatPump::loop() {
  if (!this->cycle_started_ || this->next_index_ >= this->queries_.size()) {
    return;
  }
  const uint32_t now = millis();
  if (this->last_sent_ms_ != 0 && now - this->last_sent_ms_ < this->gap_ms_) {
    return;
  }
  this->poll_one_(this->next_index_++);
  this->last_sent_ms_ = now;
}

uint8_t HPSelector::service_sb() const {
  switch (this->service) {
    case HPService::B509:
      return B509_SB;
    case HPService::B51A:
      return B51A_SB;
    case HPService::RECORD:
    case HPService::BUS:
      return this->sb;
  }
  return B509_SB;
}

std::vector<uint8_t> HPSelector::payload() const {
  switch (this->service) {
    case HPService::B509:
      return b509_build_request(this->reg, this->type);
    case HPService::B51A:
      return b51a_build_request(this->idx, this->subgroup, this->reg);
    case HPService::RECORD:
    case HPService::BUS:
      return this->request;
  }
  return {};
}

void VaillantHeatPump::add_subscription(const HPSelector &selector, uint8_t target, HPCallback &&callback) {
  if (selector.service == HPService::BUS) {
    // Passive-only: watched on the bus, never polled.
    this->bus_subscribers_.push_back(BusSubscriber{selector, target, std::move(callback)});
    return;
  }
  const uint8_t sb = selector.service_sb();
  std::vector<uint8_t> payload = selector.payload();
  // Entities reading the same telegram share one query; each decodes its own
  // field from the common reply.
  for (auto &query : this->queries_) {
    if (query.target == target && query.sb == sb && query.payload == payload) {
      query.subscribers.push_back(Subscriber{selector, std::move(callback)});
      return;
    }
  }
  Query query;
  query.target = target;
  query.sb = sb;
  query.payload = std::move(payload);
  query.subscribers.push_back(Subscriber{selector, std::move(callback)});
  this->queries_.push_back(std::move(query));
}

HPReading VaillantHeatPump::decode_(const HPSelector &selector, const std::vector<uint8_t> &data) {
  HPReading reading;
  switch (selector.service) {
    case HPService::B51A: {
      B51AReply reply = b51a_parse_reply(data, selector.idx);
      if (!reply.answered) {
        ESP_LOGW(TAG, "B51A reply for IDX %02X subgroup %02X register %02X is unusable (%u bytes)", selector.idx,
                 selector.subgroup, selector.reg, static_cast<unsigned>(data.size()));
        reading.state = HPState::TRANSPORT_FAILED;
        return reading;
      }
      reading.bytes = reply.bytes;
      if (!reply.has_value) {
        reading.state = HPState::UNAVAILABLE;
        return reading;
      }
      reading.value = b51a_decode_value(reply.bytes, selector.codec, selector.scale);
      reading.state = std::isnan(reading.value) ? HPState::UNAVAILABLE : HPState::OK;
      return reading;
    }
    case HPService::RECORD:
    case HPService::BUS: {
      reading.bytes = data;
      if (data.empty()) {
        // The device acknowledged the request but has no record to offer.
        reading.state = HPState::UNAVAILABLE;
        return reading;
      }
      reading.value = decode_value(data, selector.offset, selector.codec, selector.scale);
      // A record too short for this field, or a replacement value, is "no
      // value". Error lists decode `bytes` themselves; their U16 codec has no
      // replacement value, so a complete record always reaches them as OK.
      reading.state = std::isnan(reading.value) ? HPState::UNAVAILABLE : HPState::OK;
      return reading;
    }
    case HPService::B509:
      break;
  }
  B509Reply reply = b509_parse_reply(data, selector.reg, selector.type, selector.decode);
  if (!reply.answered) {
    ESP_LOGW(TAG, "B509 reply for register %02X %02X has %u bytes or a foreign echo", selector.reg, selector.type,
             static_cast<unsigned>(data.size()));
    reading.state = HPState::TRANSPORT_FAILED;
    return reading;
  }
  reading.bytes = reply.bytes;
  if (reply.kind == B509ValueKind::NONE || (reply.kind == B509ValueKind::F32 && std::isnan(reply.value))) {
    reading.state = HPState::UNAVAILABLE;
    return reading;
  }
  reading.value = reply.value;
  reading.state = HPState::OK;
  return reading;
}

bool VaillantHeatPump::bus_matches_(const BusSubscriber &bus, uint8_t src, uint8_t dst, uint8_t sb,
                                    const std::vector<uint8_t> &request) const {
  const HPSelector &sel = bus.selector;
  if (sb != sel.sb || dst != this->resolve_target_(bus.target)) {
    return false;
  }
  if (sel.source != 0 && src != sel.source) {
    return false;
  }
  return request.size() >= sel.request.size() && std::equal(sel.request.begin(), sel.request.end(), request.begin());
}

void VaillantHeatPump::handle_passive_frame(const ebus::EBUSDecodedFrame &frame) {
  // Every new request supersedes the previous one: a response always answers
  // the request immediately before it.
  this->pending_.active = false;
  if (frame.pb != B509_PB) {
    return;
  }
  std::vector<uint8_t> data(frame.data, frame.data + frame.data_len);
  // Bus records carried in the request itself (B510 SetMode) are complete now.
  for (const auto &bus : this->bus_subscribers_) {
    if (bus.selector.from_request && this->bus_matches_(bus, frame.src, frame.dst, frame.sb, data)) {
      bus.callback(decode_(bus.selector, data));
    }
  }
  this->pending_.active = true;
  this->pending_.src = frame.src;
  this->pending_.dst = frame.dst;
  this->pending_.sb = frame.sb;
  this->pending_.data = std::move(data);
}

void VaillantHeatPump::handle_passive_response(const ebus::EBUSDecodedFrame &response) {
  if (!this->pending_.active) {
    return;
  }
  PendingRequest request = std::move(this->pending_);
  this->pending_.active = false;
  if (response.pb != B509_PB || response.sb != request.sb || response.src != request.dst ||
      response.dst != request.src) {
    return;
  }
  std::vector<uint8_t> data(response.data, response.data + response.data_len);
  const uint32_t now = millis();
  for (auto &query : this->queries_) {
    if (query.sb != request.sb || this->resolve_target_(query.target) != request.dst ||
        query.payload != request.data) {
      continue;
    }
    query.last_passive_ms = now != 0 ? now : 1;
    this->stat_passive_++;
    ESP_LOGD(TAG, "passive reply from 0x%02X (sb=%02X, %u bytes) for %u entities", request.dst, request.sb,
             static_cast<unsigned>(data.size()), static_cast<unsigned>(query.subscribers.size()));
    for (const auto &subscriber : query.subscribers) {
      subscriber.callback(decode_(subscriber.selector, data));
    }
  }
  for (const auto &bus : this->bus_subscribers_) {
    if (!bus.selector.from_request && this->bus_matches_(bus, request.src, request.dst, request.sb, request.data)) {
      this->stat_passive_++;
      bus.callback(decode_(bus.selector, data));
    }
  }
}

void VaillantHeatPump::poll_one_(size_t index) {
  const Query &query = this->queries_[index];
  const uint8_t target = this->resolve_target_(query.target);
  // Another master read this selector a moment ago: reuse its reply instead of
  // putting the same telegram on the bus again.
  if (this->passive_freshness_ms_ != 0 && query.last_passive_ms != 0 &&
      millis() - query.last_passive_ms < this->passive_freshness_ms_) {
    ESP_LOGV(TAG, "skipping query sb=%02X to 0x%02X, answered passively", query.sb, target);
    return;
  }

  bool queued = this->hub_->send_request(
      target, B509_PB, query.sb, query.payload,
      [this, index](bool success, const ebus::EBUSResponse &response) {
        for (const auto &subscriber : this->queries_[index].subscribers) {
          if (!success) {
            HPReading failed;
            failed.state = HPState::TRANSPORT_FAILED;
            subscriber.callback(failed);
            continue;
          }
          subscriber.callback(decode_(subscriber.selector, response.data));
        }
      });
  if (!queued) {
    ESP_LOGW(TAG, "eBUS hub queue full, dropping query (sb=%02X, %u payload bytes)", query.sb,
             static_cast<unsigned>(query.payload.size()));
  }
}

void VaillantHeatPump::dump_config() {
  ESP_LOGCONFIG(TAG, "Vaillant Heat Pump registers:");
  ESP_LOGCONFIG(TAG, "  Address: 0x%02X", this->address_);
  size_t subscribers = 0;
  for (const auto &query : this->queries_) {
    subscribers += query.subscribers.size();
  }
  ESP_LOGCONFIG(TAG, "  Queries: %u (%u entities)", static_cast<unsigned>(this->queries_.size()),
                static_cast<unsigned>(subscribers));
  ESP_LOGCONFIG(TAG, "  Bus records (passive only): %u", static_cast<unsigned>(this->bus_subscribers_.size()));
  ESP_LOGCONFIG(TAG, "  Passive freshness: %ums", static_cast<unsigned>(this->passive_freshness_ms_));
  ESP_LOGCONFIG(TAG, "  Passive updates: %u", static_cast<unsigned>(this->stat_passive_));
}

#ifdef USE_SENSOR
// ---- sensor entity -----------------------------------------------------------

void HeatPumpSensor::setup() {
  this->subscribe_([this](const HPReading &reading) { this->on_value_(reading); });
}

void HeatPumpSensor::on_value_(const HPReading &reading) {
  switch (reading.state) {
    case HPState::OK:
      this->publish_state(reading.value);
      break;
    case HPState::UNAVAILABLE:
      // The device has no value for this selector: unknown, not zero.
      this->publish_state(NAN);
      break;
    case HPState::TRANSPORT_FAILED:
      // Keep the last state; the next poll cycle retries.
      break;
  }
}

#endif  // USE_SENSOR

#ifdef USE_BINARY_SENSOR
// ---- binary sensor entity ----------------------------------------------------

void HeatPumpBinarySensor::setup() {
  this->subscribe_([this](const HPReading &reading) { this->on_value_(reading); });
}

void HeatPumpBinarySensor::on_value_(const HPReading &reading) {
  switch (reading.state) {
    case HPState::OK:
      this->publish_state(reading.value > 0.5f);
      break;
    case HPState::UNAVAILABLE:
      this->publish_state(false);
      break;
    case HPState::TRANSPORT_FAILED:
      // Keep the last state; the next poll cycle retries.
      break;
  }
}

#endif  // USE_BINARY_SENSOR

#ifdef USE_TEXT_SENSOR
// ---- text sensor entity ------------------------------------------------------

void HeatPumpTextSensor::setup() {
  this->subscribe_([this](const HPReading &reading) { this->on_value_(reading); });
}

void HeatPumpTextSensor::on_value_(const HPReading &reading) {
  // Error lists: every non-empty slot of the record, "" when there is none.
  if (this->error_list_) {
    switch (reading.state) {
      case HPState::OK:
        this->publish_state(format_error_codes(reading.bytes, this->selector_.offset));
        return;
      case HPState::UNAVAILABLE:
        this->publish_state("");
        return;
      case HPState::TRANSPORT_FAILED:
        return;
    }
  }

  // Enum registers: publish the member name, or the bare code for a member we
  // have never observed (every enum set here is still open, so a new code must
  // stay visible rather than collapse into a guess).
  if (this->enum_) {
    switch (reading.state) {
      case HPState::OK: {
        const uint16_t code = static_cast<uint16_t>(lroundf(reading.value));
        for (const auto &entry : this->enum_labels_) {
          if (entry.first == code) {
            this->publish_state(entry.second);
            return;
          }
        }
        char buffer[8];
        snprintf(buffer, sizeof(buffer), "%u", static_cast<unsigned>(code));
        this->publish_state(buffer);
        return;
      }
      case HPState::UNAVAILABLE:
        this->publish_state("");
        return;
      case HPState::TRANSPORT_FAILED:
        // Keep the last state; the next poll cycle retries.
        return;
    }
  }

  switch (reading.state) {
    case HPState::OK: {
      // The observed array registers answer with a FF-filled body when they
      // carry no entries; publish an empty string for that form.
      bool all_ff = !reading.bytes.empty();
      for (uint8_t b : reading.bytes) {
        if (b != 0xFF) {
          all_ff = false;
          break;
        }
      }
      if (all_ff) {
        this->publish_state("");
        break;
      }
      char buffer[3 * 12 + 1];
      size_t pos = 0;
      for (size_t i = 0; i < reading.bytes.size() && pos + 3 < sizeof(buffer); i++) {
        pos += snprintf(buffer + pos, sizeof(buffer) - pos, i == 0 ? "%02X" : " %02X", reading.bytes[i]);
      }
      this->publish_state(buffer);
      break;
    }
    case HPState::UNAVAILABLE:
      this->publish_state("");
      break;
    case HPState::TRANSPORT_FAILED:
      break;
  }
}
#endif  // USE_TEXT_SENSOR

}  // namespace vaillant
}  // namespace esphome
