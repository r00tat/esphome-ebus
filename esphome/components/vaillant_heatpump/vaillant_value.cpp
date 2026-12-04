#include "vaillant_value.h"

#include <cstdio>
#include <cstring>

namespace esphome {
namespace vaillant {

static const uint16_t ERROR_SLOT_EMPTY = 0xFFFF;

size_t value_codec_width(ValueCodec codec) {
  switch (codec) {
    case ValueCodec::U8:
    case ValueCodec::INT8:
    case ValueCodec::BCD:
    case ValueCodec::D1C:
      return 1;
    case ValueCodec::U16:
    case ValueCodec::INT16:
    case ValueCodec::D2B:
    case ValueCodec::D2C:
      return 2;
    case ValueCodec::F32:
    case ValueCodec::U32:
      return 4;
  }
  return 4;
}

static uint16_t read_u16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

static uint32_t read_u32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

float decode_value(const std::vector<uint8_t> &data, size_t offset, ValueCodec codec, float scale) {
  const size_t width = value_codec_width(codec);
  if (offset > data.size() || data.size() - offset < width) {
    return NAN;
  }
  const uint8_t *p = data.data() + offset;
  switch (codec) {
    case ValueCodec::F32: {
      const uint32_t raw = read_u32(p);
      float value;
      memcpy(&value, &raw, sizeof(value));
      return value * scale;
    }
    case ValueCodec::U8:
      return static_cast<float>(p[0]) * scale;
    case ValueCodec::INT8:
      return static_cast<float>(static_cast<int8_t>(p[0])) * scale;
    case ValueCodec::U16:
      return static_cast<float>(read_u16(p)) * scale;
    case ValueCodec::INT16:
      return static_cast<float>(static_cast<int16_t>(read_u16(p))) * scale;
    case ValueCodec::U32: {
      const uint32_t raw = read_u32(p);
      if (raw == 0xFFFFFFFFu) {
        return NAN;
      }
      return static_cast<float>(raw) * scale;
    }
    case ValueCodec::BCD: {
      const uint8_t hi = p[0] >> 4;
      const uint8_t lo = p[0] & 0x0F;
      if (hi > 9 || lo > 9) {
        return NAN;  // 0xFF replacement or a corrupt digit
      }
      return static_cast<float>(hi * 10 + lo) * scale;
    }
    case ValueCodec::D1C:
      if (p[0] == 0xFF) {
        return NAN;
      }
      return static_cast<float>(p[0]) / 2.0f * scale;
    case ValueCodec::D2B: {
      const uint16_t raw = read_u16(p);
      if (raw == 0x8000) {
        return NAN;
      }
      return static_cast<float>(static_cast<int16_t>(raw)) / 256.0f * scale;
    }
    case ValueCodec::D2C: {
      const uint16_t raw = read_u16(p);
      if (raw == 0x8000) {
        return NAN;
      }
      return static_cast<float>(static_cast<int16_t>(raw)) / 16.0f * scale;
    }
  }
  return NAN;
}

std::string format_error_codes(const std::vector<uint8_t> &data, size_t offset) {
  std::string out;
  for (size_t pos = offset; pos + 1 < data.size(); pos += 2) {
    const uint16_t code = read_u16(data.data() + pos);
    if (code == ERROR_SLOT_EMPTY) {
      continue;
    }
    char buffer[8];
    snprintf(buffer, sizeof(buffer), "%u", static_cast<unsigned>(code));
    if (!out.empty()) {
      out += ", ";
    }
    out += buffer;
  }
  return out;
}

}  // namespace vaillant
}  // namespace esphome
