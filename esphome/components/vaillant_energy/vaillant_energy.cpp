#include "vaillant_energy.h"

#include "esphome/core/log.h"

namespace esphome {
namespace vaillant {

static const char *const TAG = "vaillant_energy";

void VaillantEnergy::add_subscription(uint8_t sub, uint8_t period, uint8_t source, uint8_t usage,
                                    uint16_t packed_date, bool date_fixed, uint8_t target,
                                    std::function<void(EnergyValueState state, float value)> &&callback) {
  this->subscriptions_.push_back({sub, period, source, usage, packed_date, date_fixed, target,
                                  std::move(callback)});
}

void VaillantEnergy::setup() {
  if (this->hub_ == nullptr) {
    return;
  }
  // Passive monitoring: other masters' requests and responses pass through
  // the hub's passive decoder (our own transactions do not).
  this->hub_->add_on_frame_callback(
      [this](const ebus::EBUSDecodedFrame &frame) { this->handle_passive_frame(frame); });
  this->hub_->add_on_response_callback(
      [this](const ebus::EBUSDecodedFrame &response) { this->handle_passive_response(response); });
}

bool VaillantEnergy::today_packed_(uint16_t *packed) {
#ifdef USE_TIME
  if (this->time_ != nullptr) {
    const ESPTime now = this->time_->now();
    if (now.is_valid()) {
      *packed = b516_pack_date(now.year, now.month, now.day_of_month);
      return true;
    }
  }
#endif
  return false;
}

void VaillantEnergy::update() {
  if (this->hub_ == nullptr || this->hub_->is_listen_only()) {
    return;
  }
  LOG_UPDATE_INTERVAL(this);
  for (size_t i = 0; i < this->subscriptions_.size(); i++) {
    this->poll_one_(i);
  }
}

void VaillantEnergy::poll_one_(size_t index) {
  const Subscription &sub = this->subscriptions_[index];

  std::vector<uint8_t> payload;
  if (sub.sub == B516_SUB_STATISTICS) {
    uint16_t date = sub.packed_date;
    if (!sub.date_fixed) {
      if (sub.period == B516_PERIOD_TOTAL) {
        date = 0;  // ignored by the regulator for totals
      } else if (!this->today_packed_(&date)) {
        // Daily windows need today's date; without a valid time source the
        // request would query an arbitrary day. Warn once and skip.
        if (!this->time_warned_) {
          this->time_warned_ = true;
          ESP_LOGW(TAG, "Skipping daily energy statistics: no valid time source configured");
        }
        return;
      }
    }
    payload = b516_build_statistics_request(sub.period, sub.source, sub.usage, date);
  } else {
    payload = {sub.sub};
  }

  const uint8_t target = sub.target != 0 ? sub.target : this->address_;
  bool queued = this->hub_->send_request(
      target, B516_PB, B516_SB, payload,
      [this, index](bool success, const ebus::EBUSResponse &response) {
        const Subscription &s = this->subscriptions_[index];
        if (!success) {
          s.callback(EnergyValueState::TRANSPORT_FAILED, 0.0f);
          return;
        }
        this->deliver_(s, response.data);
      });
  if (!queued) {
    ESP_LOGW(TAG, "eBUS hub queue full, dropping B516 query (sub=0x%02X)", sub.sub);
  }
}

void VaillantEnergy::deliver_(const Subscription &sub, const std::vector<uint8_t> &data) {
  if (sub.sub == B516_SUB_STATISTICS) {
    auto reply = b516_parse_statistics_reply(data);
    if (!reply.valid) {
      ESP_LOGW(TAG, "Statistics reply has unexpected length %u", static_cast<unsigned>(data.size()));
      sub.callback(EnergyValueState::TRANSPORT_FAILED, 0.0f);
    } else if (!reply.ok) {
      sub.callback(EnergyValueState::UNAVAILABLE, 0.0f);
    } else {
      sub.callback(EnergyValueState::OK, reply.wh);
    }
    return;
  }
  float watts;
  if (b516_parse_power_reply(data, &watts)) {
    sub.callback(EnergyValueState::OK, watts);
  } else {
    ESP_LOGW(TAG, "Power reply has unexpected length %u", static_cast<unsigned>(data.size()));
    sub.callback(EnergyValueState::TRANSPORT_FAILED, 0.0f);
  }
}

bool VaillantEnergy::passive_matches_(const Subscription &sub, uint8_t target,
                                      const std::vector<uint8_t> &request) {
  if ((sub.target != 0 ? sub.target : this->address_) != target) {
    return false;
  }
  if (sub.sub != B516_SUB_STATISTICS) {
    return request.size() == 1 && request[0] == sub.sub;
  }
  const B516StatisticsRequest req = b516_parse_statistics_request(request);
  if (!req.valid || req.period != (sub.period & 0x0F) || req.source != sub.source ||
      req.usage != (sub.usage & 0x0F)) {
    return false;
  }
  if (sub.date_fixed) {
    return req.packed_date == sub.packed_date;
  }
  if (sub.period == B516_PERIOD_TOTAL) {
    return true;  // totals ignore the date field
  }
  // A daily window without a fixed date means "today".
  uint16_t today;
  return this->today_packed_(&today) && req.packed_date == today;
}

void VaillantEnergy::handle_passive_frame(const ebus::EBUSDecodedFrame &frame) {
  // A response always answers the request immediately before it.
  this->pending_.active = false;
  if (frame.pb != B516_PB || frame.sb != B516_SB) {
    return;
  }
  this->pending_.active = true;
  this->pending_.src = frame.src;
  this->pending_.dst = frame.dst;
  this->pending_.data.assign(frame.data, frame.data + frame.data_len);
}

void VaillantEnergy::handle_passive_response(const ebus::EBUSDecodedFrame &response) {
  if (!this->pending_.active) {
    return;
  }
  this->pending_.active = false;
  if (response.pb != B516_PB || response.sb != B516_SB || response.src != this->pending_.dst ||
      response.dst != this->pending_.src) {
    return;
  }
  const std::vector<uint8_t> data(response.data, response.data + response.data_len);
  for (const auto &sub : this->subscriptions_) {
    if (this->passive_matches_(sub, this->pending_.dst, this->pending_.data)) {
      this->stat_passive_++;
      ESP_LOGD(TAG, "passive B516 reply from 0x%02X (sub=0x%02X)", this->pending_.dst, sub.sub);
      this->deliver_(sub, data);
    }
  }
}

void VaillantEnergy::dump_config() {
  ESP_LOGCONFIG(TAG, "Vaillant Energy:");
  ESP_LOGCONFIG(TAG, "  Address: 0x%02X", this->address_);
#ifdef USE_TIME
  ESP_LOGCONFIG(TAG, "  Time source: %s", this->time_ == nullptr ? "none" : "configured");
#else
  ESP_LOGCONFIG(TAG, "  Time source: none (component built without time support)");
#endif
  ESP_LOGCONFIG(TAG, "  Subscriptions: %u", static_cast<unsigned>(this->subscriptions_.size()));
  ESP_LOGCONFIG(TAG, "  Passive updates: %u", static_cast<unsigned>(this->stat_passive_));
}

// ---- sensor entity -----------------------------------------------------------

void EnergySensor::set_statistics(uint8_t period, uint8_t source, uint8_t usage, uint16_t year,
                                uint8_t month, uint8_t day, bool date_fixed) {
  this->sub_ = B516_SUB_STATISTICS;
  this->period_ = period;
  this->source_ = source;
  this->usage_ = usage;
  this->packed_date_ = b516_pack_date(year, month, day);
  this->date_fixed_ = date_fixed;
}

void EnergySensor::set_power() { this->sub_ = B516_SUB_POWER; }

void EnergySensor::setup() {
  this->parent_->add_subscription(
      this->sub_, this->period_, this->source_, this->usage_, this->packed_date_, this->date_fixed_,
      this->target_, [this](EnergyValueState state, float value) { this->on_value_(state, value); });
}

void EnergySensor::on_value_(EnergyValueState state, float value) {
  switch (state) {
    case EnergyValueState::OK:
      // Statistics values are watt-hours on the wire; publish kWh.
      this->publish_state(this->sub_ == B516_SUB_STATISTICS ? value / 1000.0f : value);
      break;
    case EnergyValueState::UNAVAILABLE:
      // The device has no value for this selector: unknown, not zero.
      this->publish_state(NAN);
      break;
    case EnergyValueState::TRANSPORT_FAILED:
      // Keep the last state; the next poll cycle retries.
      break;
  }
}

}  // namespace vaillant
}  // namespace esphome
