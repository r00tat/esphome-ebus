#pragma once

// Vaillant heat-pump register component.
//
// Read-only services on the heat pump interface unit (HMU, 0x08) and the
// hydraulic tower (VWZ, 0x76):
//   B509 (PB=0xB5 SB=0x09): `54 02 00 <REG> <TYPE>` -> `02 01 <REG> <TYPE> <value>`
//   B51A (PB=0xB5 SB=0x1A): `05 <IDX> <SUBGROUP> <REG>` -> `<IDX> 08 <CLASS> <value>`
//   records (B511 status, B503 errors): `<request bytes>` -> fixed-layout reply,
//   one entity per field (offset + codec)
//   bus records: telegrams other masters exchange (B510 SetMode from the
//   regulator, B521 from the HMU to its outdoor unit), decoded from the
//   request or the response; never transmitted by this component
//
// Entities that read the same telegram share one query: a B511 status record
// with six fields costs one bus transaction per poll cycle, not six.
//
// Passive monitoring: when another master (the regulator, the myVaillant
// gateway) reads a selector that an entity subscribes to, the exchange passes
// through the hub's passive decoder and the reply is delivered to the entity as
// if it had been polled. In listen-only mode this is the only source of values;
// otherwise a query answered passively within `passive_freshness` is skipped by
// the next poll cycle.
//
// References: https://github.com/Project-Helianthus/helianthus-docs-ebus
//   protocols/vaillant/ebus-vaillant-B509-heatpump-register-map.md
//   protocols/vaillant/ebus-vaillant-B51A.md
// and the ebusd message definitions for the HMU
//   https://github.com/john30/ebusd-configuration (src/vaillant/08.hmu.tsp)

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "esphome/core/component.h"
#include "esphome/components/ebus/ebus.h"
#include "esphome/components/ebus/ebus_frame.h"
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif

#include "vaillant_b509.h"
#include "vaillant_b51a.h"
#include "vaillant_value.h"

namespace esphome {
namespace vaillant {

// Outcome of one query, delivered to the entity subscription.
enum class HPState : uint8_t {
  OK,                // value follows
  UNAVAILABLE,       // the device answered, but carries no value (NaN/empty)
  TRANSPORT_FAILED,  // no usable reply (timeout, arbitration, CRC, echo)
};

// One decoded reading. `bytes` keeps the raw value for opaque selectors (the
// value bytes for B509/B51A, the whole reply for records).
struct HPReading {
  HPState state{HPState::TRANSPORT_FAILED};
  float value{NAN};
  std::vector<uint8_t> bytes;
};

enum class HPService : uint8_t {
  B509,    // register selector, value width from the reply
  B51A,    // statistics selector, value codec from the register table
  RECORD,  // fixed-layout record (B511, B503), one field at an offset
  BUS,     // passive-only record of a foreign exchange, never transmitted
};

// What one entity reads: the telegram and how to decode its own value.
struct HPSelector {
  HPService service{HPService::B509};
  // B509 + B51A
  uint8_t reg{0};
  // B509
  uint8_t type{0};
  B509Decode decode{B509Decode::AUTO};
  // B51A
  uint8_t idx{0};
  uint8_t subgroup{0};
  // RECORD + BUS (for BUS, `request` is the payload prefix that identifies the
  // telegram and `offset` counts from the start of the decoded payload)
  uint8_t sb{0};
  std::vector<uint8_t> request;
  uint8_t offset{0};
  // BUS: initiator to match (0 = any) and whether the value sits in the
  // request payload (B510 SetMode) instead of the slave response (B521).
  uint8_t source{0};
  bool from_request{false};
  // B51A + RECORD
  ValueCodec codec{ValueCodec::F32};
  float scale{1.0f};

  // eBUS secondary command byte and payload of the telegram.
  uint8_t service_sb() const;
  std::vector<uint8_t> payload() const;
};

using HPCallback = std::function<void(const HPReading &)>;

class VaillantHeatPump final : public PollingComponent {
 public:
  void setup() override;
  void update() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void set_ebus_hub(ebus::EBUSHub *hub) { this->hub_ = hub; }
  void set_address(uint8_t address) { this->address_ = address; }
  // A query whose reply was observed passively within this window is skipped
  // by the poll cycle (0 disables the reuse).
  void set_passive_freshness(uint32_t passive_freshness_ms) { this->passive_freshness_ms_ = passive_freshness_ms; }

  // Passive monitoring entry points (wired to the hub in setup(); public so the
  // host tests and other components can feed frames directly).
  void handle_passive_frame(const ebus::EBUSDecodedFrame &frame);
  void handle_passive_response(const ebus::EBUSDecodedFrame &response);

  // `target` 0 means the component's own address.
  void add_subscription(const HPSelector &selector, uint8_t target, HPCallback &&callback);

 protected:
  struct Subscriber {
    HPSelector selector;
    HPCallback callback;
  };
  struct Query {
    uint8_t target{0};
    uint8_t sb{0};
    std::vector<uint8_t> payload;
    std::vector<Subscriber> subscribers;
    // When a passively observed reply last delivered this query (millis()).
    uint32_t last_passive_ms{0};
  };
  // A passive-only entity (HPService::BUS) and the slave address it watches.
  struct BusSubscriber {
    HPSelector selector;
    uint8_t target{0};
    HPCallback callback;
  };
  // The last foreign request seen on the bus, kept until its response arrives.
  struct PendingRequest {
    bool active{false};
    uint8_t src{0};
    uint8_t dst{0};
    uint8_t sb{0};
    std::vector<uint8_t> data;
  };

  void poll_one_(size_t index);
  uint8_t resolve_target_(uint8_t target) const { return target != 0 ? target : this->address_; }
  bool bus_matches_(const BusSubscriber &bus, uint8_t src, uint8_t dst, uint8_t sb,
                    const std::vector<uint8_t> &request) const;
  // Decode one subscriber's value out of a successful reply.
  static HPReading decode_(const HPSelector &selector, const std::vector<uint8_t> &data);

  ebus::EBUSHub *hub_{nullptr};
  uint8_t address_{0x08};
  std::vector<Query> queries_;
  std::vector<BusSubscriber> bus_subscribers_;
  PendingRequest pending_;
  uint32_t passive_freshness_ms_{25000};
  uint32_t stat_passive_{0};
  // Queries are spread evenly across the update interval instead of being
  // queued in one burst: a burst of 30 requests fills the hub queue and makes
  // it drop polls of the other components. A cycle that does not finish inside
  // one interval is resumed by the next update() rather than restarted.
  size_t next_index_{0};
  uint32_t gap_ms_{2000};
  uint32_t last_sent_ms_{0};
  bool cycle_started_{false};
};

// Selector setters shared by every entity type (called from codegen).
class HeatPumpEntity {
 public:
  void set_parent(VaillantHeatPump *parent) { this->parent_ = parent; }
  void set_target_address(uint8_t address) { this->target_ = address; }
  void set_b509_register(uint8_t reg, uint8_t type, B509Decode decode) {
    this->selector_.service = HPService::B509;
    this->selector_.reg = reg;
    this->selector_.type = type;
    this->selector_.decode = decode;
  }
  void set_b51a_register(uint8_t idx, uint8_t subgroup, uint8_t reg, ValueCodec codec, float scale) {
    this->selector_.service = HPService::B51A;
    this->selector_.idx = idx;
    this->selector_.subgroup = subgroup;
    this->selector_.reg = reg;
    this->selector_.codec = codec;
    this->selector_.scale = scale;
  }
  void set_record_field(uint8_t sb, const std::vector<uint8_t> &request, uint8_t offset, ValueCodec codec,
                        float scale) {
    this->selector_.service = HPService::RECORD;
    this->selector_.sb = sb;
    this->selector_.request = request;
    this->selector_.offset = offset;
    this->selector_.codec = codec;
    this->selector_.scale = scale;
  }
  // Passive-only field of a foreign telegram to `target` (see HPService::BUS).
  void set_bus_field(uint8_t source, uint8_t sb, const std::vector<uint8_t> &prefix, bool from_request,
                     uint8_t offset, ValueCodec codec, float scale) {
    this->selector_.service = HPService::BUS;
    this->selector_.source = source;
    this->selector_.sb = sb;
    this->selector_.request = prefix;
    this->selector_.from_request = from_request;
    this->selector_.offset = offset;
    this->selector_.codec = codec;
    this->selector_.scale = scale;
  }

 protected:
  void subscribe_(HPCallback &&callback) {
    this->parent_->add_subscription(this->selector_, this->target_, std::move(callback));
  }

  VaillantHeatPump *parent_{nullptr};
  HPSelector selector_;
  uint8_t target_{0};
};

#ifdef USE_SENSOR
// A sensor backed by one selector. A reply without a value publishes NAN so
// the entity reads "unknown" instead of a stale value.
class HeatPumpSensor final : public sensor::Sensor, public Component, public HeatPumpEntity {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void on_value_(const HPReading &reading);
};

#endif  // USE_SENSOR

#ifdef USE_BINARY_SENSOR
// A binary sensor backed by a 0/1 selector (non-zero means active).
class HeatPumpBinarySensor final : public binary_sensor::BinarySensor, public Component, public HeatPumpEntity {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void on_value_(const HPReading &reading);
};

#endif  // USE_BINARY_SENSOR

#ifdef USE_TEXT_SENSOR
// A text sensor backed by one selector. Three shapes share this class:
//   * opaque array registers, published as upper-case hex ("" for the
//     FF-filled "no entries" form);
//   * enum registers with a code -> label table, published as the label, or as
//     the bare code for members we have never observed;
//   * error lists (B503), published as comma-separated codes ("" = no error).
class HeatPumpTextSensor final : public text_sensor::TextSensor, public Component, public HeatPumpEntity {
 public:
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void add_enum_label(uint16_t code, const char *label) { this->enum_labels_.emplace_back(code, label); }
  // Enum mode is a property of the selector, not of the label map: an enum can
  // legitimately have no identified members and must still publish its code
  // instead of falling back to the raw-byte rendering.
  void set_enum(bool is_enum) { this->enum_ = is_enum; }
  void set_error_list(bool error_list) { this->error_list_ = error_list; }

 protected:
  void on_value_(const HPReading &reading);

  bool enum_{false};
  bool error_list_{false};
  // One entry per known enum member; empty when no member is identified.
  std::vector<std::pair<uint16_t, const char *>> enum_labels_;
};
#endif  // USE_TEXT_SENSOR

}  // namespace vaillant
}  // namespace esphome
