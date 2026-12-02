#include "vaillant_b51a.h"

namespace esphome {
namespace vaillant {

static const uint8_t B51A_SELECTOR_PREFIX = 0x05;
static const uint8_t B51A_REPLY_VALUE_MARKER = 0x08;
static const uint8_t B51A_REPLY_NO_VALUE_MARKER = 0x01;

std::vector<uint8_t> b51a_build_request(uint8_t idx, uint8_t subgroup, uint8_t reg) {
  return {B51A_SELECTOR_PREFIX, idx, subgroup, reg};
}

B51AReply b51a_parse_reply(const std::vector<uint8_t> &data, uint8_t idx) {
  B51AReply reply;
  if (data.size() < 2) {
    return reply;  // empty payload: the selector answered nothing
  }
  if (data[0] != idx) {
    return reply;  // IDX echo mismatch, cannot attribute the value
  }
  if (data[1] == B51A_REPLY_NO_VALUE_MARKER) {
    reply.answered = true;
    reply.has_value = false;
    return reply;
  }
  if (data[1] != B51A_REPLY_VALUE_MARKER || data.size() < 3) {
    return reply;
  }
  reply.answered = true;
  reply.has_value = true;
  reply.value_class = data[2];
  reply.bytes.assign(data.begin() + 3, data.end());
  return reply;
}

float b51a_decode_value(const std::vector<uint8_t> &bytes, B51ACodec codec, float scale) {
  // The value is left-aligned after the class byte.
  return decode_value(bytes, 0, codec, scale);
}

}  // namespace vaillant
}  // namespace esphome
