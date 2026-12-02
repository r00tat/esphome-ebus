#pragma once

// Vaillant B51A register selectors (PB=0xB5 SB=0x1A).
//
// Request:  05 <IDX> <SUBGROUP> <REG>          (4-byte selector)
// Reply:    <IDX> 08 <CLASS> <value bytes>     (value present)
//           <IDX> 01                           (no value)
//           -- empty payload                   (selector answers nothing)
//
// The value is left-aligned after the class byte; its width comes from the
// register, so the caller supplies the codec. Observed widths: 1 byte
// (current yield/consumed power, scale /10 kW), 2 bytes (hours, energy
// integral, temperatures as int16 /16).
//
// Reference: https://github.com/Project-Helianthus/helianthus-docs-ebus
//            protocols/vaillant/ebus-vaillant-B51A.md

#include <cmath>
#include <cstdint>
#include <vector>

#include "vaillant_value.h"

namespace esphome {
namespace vaillant {

// The B51A value codecs are the shared heat-pump codecs (see vaillant_value.h).
using B51ACodec = ValueCodec;

struct B51AReply {
  bool answered{false};      // reply carried the IDX echo and the 0x08 marker
  bool has_value{false};     // false for the `<IDX> 01` "no value" form
  uint8_t value_class{0};    // class byte, correlation only
  std::vector<uint8_t> bytes;
};

std::vector<uint8_t> b51a_build_request(uint8_t idx, uint8_t subgroup, uint8_t reg);
B51AReply b51a_parse_reply(const std::vector<uint8_t> &data, uint8_t idx);

// Decode the value bytes with the register's codec and scale. Returns NAN when
// the payload is too short for the codec.
float b51a_decode_value(const std::vector<uint8_t> &bytes, B51ACodec codec, float scale);

}  // namespace vaillant
}  // namespace esphome
