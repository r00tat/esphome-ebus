#pragma once

// Value codecs shared by the heat-pump services.
//
// B51A replies and the fixed-layout records (B511 status, B503 errors) carry
// their values in the standard eBUS data types. The codec names follow the
// eBUS specification / ebusd type names where one exists:
//
//   F32    4 bytes, IEEE 754 little-endian          (no replacement value)
//   U8     UCH, 1 byte unsigned                     (no replacement value)
//   INT8   SCH, 1 byte signed                       (no replacement value)
//   U16    UIN, 2 bytes unsigned little-endian      (no replacement value)
//   INT16  SIN, 2 bytes signed little-endian        (no replacement value)
//   U32    ULG, 4 bytes unsigned little-endian      (0xFFFFFFFF = no value)
//   BCD    1 byte packed BCD, 0..99                 (0xFF = no value)
//   D1C    1 byte unsigned, /2                      (0xFF = no value)
//   D2B    2 bytes signed little-endian, /256       (0x8000 = no value)
//   D2C    2 bytes signed little-endian, /16        (0x8000 = no value)
//
// The plain integer codecs deliberately keep every bit pattern a value: the
// existing B51A counters were validated against the device without a
// replacement rule, and the "no value" form of B51A is the `<IDX> 01` reply,
// not a sentinel inside the value.
//
// `scale` multiplies the decoded value on top of the codec's own divisor
// (ebusd's "divider" column), e.g. D2C with scale 0.25 for the /64 pressures.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace esphome {
namespace vaillant {

enum class ValueCodec : uint8_t {
  F32,
  U8,
  INT8,
  U16,
  INT16,
  U32,
  BCD,
  D1C,
  D2B,
  D2C,
};

// Width of one value in bytes.
size_t value_codec_width(ValueCodec codec);

// Decode one value at `offset`. Returns NAN when the data is too short for the
// codec or carries the codec's replacement ("no value") pattern.
float decode_value(const std::vector<uint8_t> &data, size_t offset, ValueCodec codec, float scale);

// B503 error lists: little-endian 16-bit error codes starting at `offset`.
// 0xFFFF slots are empty. Returns the codes as a comma-separated decimal list
// ("" when every slot is empty).
std::string format_error_codes(const std::vector<uint8_t> &data, size_t offset);

}  // namespace vaillant
}  // namespace esphome
