// Standalone unit tests for the shared heat-pump value codecs and the B51A
// selector codec (no ESPHome dependencies). Build & run: tests/unit/run_tests.sh

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../../esphome/components/vaillant_heatpump/vaillant_b51a.h"
#include "../../esphome/components/vaillant_heatpump/vaillant_value.h"

using namespace esphome::vaillant;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) \
  do { \
    g_checks++; \
    if (!(cond)) { \
      g_failures++; \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
  } while (0)

static bool near(float a, float b) { return std::fabs(a - b) < 0.001f; }

static void test_integer_codecs() {
  const std::vector<uint8_t> data = {0x34, 0x12, 0xFE, 0xFF};
  CHECK(near(decode_value(data, 0, ValueCodec::U8, 1.0f), 0x34));
  CHECK(near(decode_value(data, 2, ValueCodec::INT8, 1.0f), -2));
  CHECK(near(decode_value(data, 0, ValueCodec::U16, 1.0f), 0x1234));
  CHECK(near(decode_value(data, 2, ValueCodec::INT16, 1.0f), -2));
  CHECK(near(decode_value(data, 0, ValueCodec::U16, 0.1f), 466.0f));
  // The plain integer codecs have no replacement value: 0xFFFF stays a value.
  CHECK(near(decode_value({0xFF, 0xFF}, 0, ValueCodec::U16, 1.0f), 65535.0f));
}

static void test_u32() {
  // ebusd ULG: `minutes4` runtime / `cntstarts` cycles of B511 18 01.
  CHECK(near(decode_value({0x00, 0x40, 0xE2, 0x01, 0x00}, 1, ValueCodec::U32, 1.0f), 123456.0f));
  CHECK(std::isnan(decode_value({0xFF, 0xFF, 0xFF, 0xFF}, 0, ValueCodec::U32, 1.0f)));
}

static void test_d2c() {
  // ebusd example for CurrentCompressorUtil: `0aff083867010000000000` ->
  // value bytes `67 01` = 359 / 16 = 22.4 %.
  CHECK(near(decode_value({0x67, 0x01}, 0, ValueCodec::D2C, 1.0f), 22.4375f));
  // Negative brine temperature: -3.5 C = -56 = 0xFFC8.
  CHECK(near(decode_value({0xC8, 0xFF}, 0, ValueCodec::D2C, 1.0f), -3.5f));
  // Pressure: D2C with ebusd divider 4 -> raw / 64; 1.5 bar = 96.
  CHECK(near(decode_value({0x60, 0x00}, 0, ValueCodec::D2C, 0.25f), 1.5f));
  CHECK(std::isnan(decode_value({0x00, 0x80}, 0, ValueCodec::D2C, 1.0f)));
}

static void test_d2b_d1c_bcd() {
  // D2B: outdoor temperature in B511 01, /256. 5.5 C = 0x0580.
  CHECK(near(decode_value({0x80, 0x05}, 0, ValueCodec::D2B, 1.0f), 5.5f));
  CHECK(near(decode_value({0x80, 0xFA}, 0, ValueCodec::D2B, 1.0f), -5.5f));
  CHECK(std::isnan(decode_value({0x00, 0x80}, 0, ValueCodec::D2B, 1.0f)));
  // D1C: /2, 0xFF = no value.
  CHECK(near(decode_value({0x51}, 0, ValueCodec::D1C, 1.0f), 40.5f));
  CHECK(std::isnan(decode_value({0xFF}, 0, ValueCodec::D1C, 1.0f)));
  // BCD heat curve 0x12 -> 12 -> 1.2 with scale 0.1.
  CHECK(near(decode_value({0x12}, 0, ValueCodec::BCD, 0.1f), 1.2f));
  CHECK(std::isnan(decode_value({0xFF}, 0, ValueCodec::BCD, 1.0f)));
  CHECK(std::isnan(decode_value({0x1A}, 0, ValueCodec::BCD, 1.0f)));
}

static void test_short_data_is_nan() {
  CHECK(std::isnan(decode_value({}, 0, ValueCodec::U8, 1.0f)));
  CHECK(std::isnan(decode_value({0x01}, 0, ValueCodec::U16, 1.0f)));
  CHECK(std::isnan(decode_value({0x01, 0x02}, 1, ValueCodec::D2C, 1.0f)));
  CHECK(std::isnan(decode_value({0x01, 0x02, 0x03}, 0, ValueCodec::F32, 1.0f)));
  CHECK(std::isnan(decode_value({0x01}, 5, ValueCodec::U8, 1.0f)));
}

static void test_b511_status01_record() {
  // B511 01: D1C flow, D1C return, D2B outdoor, D1C DHW, D1C storage, pump.
  const std::vector<uint8_t> record = {0x50, 0x46, 0x80, 0x05, 0x64, 0xFF, 0x01};
  CHECK(near(decode_value(record, 0, ValueCodec::D1C, 1.0f), 40.0f));
  CHECK(near(decode_value(record, 1, ValueCodec::D1C, 1.0f), 35.0f));
  CHECK(near(decode_value(record, 2, ValueCodec::D2B, 1.0f), 5.5f));
  CHECK(near(decode_value(record, 4, ValueCodec::D1C, 1.0f), 50.0f));
  CHECK(std::isnan(decode_value(record, 5, ValueCodec::D1C, 1.0f)));
  CHECK(near(decode_value(record, 6, ValueCodec::U8, 1.0f), 1.0f));
}

static void test_error_list() {
  // B503 00 01: five UIN slots, 0xFFFF = empty.
  CHECK(format_error_codes({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 0) == "");
  CHECK(format_error_codes({0x46, 0x00, 0xFF, 0xFF, 0x16, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}, 0) == "70, 22");
  // A trailing odd byte is ignored.
  CHECK(format_error_codes({0x46, 0x00, 0x16}, 0) == "70");
  CHECK(format_error_codes({}, 0) == "");
}

static void test_b51a_roundtrip() {
  CHECK(b51a_build_request(0xFF, 0x32, 0x22) == std::vector<uint8_t>({0x05, 0xFF, 0x32, 0x22}));
  // `FF 08 38 67 01 00 ...` -> D2C 22.4 %.
  const B51AReply reply = b51a_parse_reply({0xFF, 0x08, 0x38, 0x67, 0x01, 0x00, 0x00}, 0xFF);
  CHECK(reply.answered);
  CHECK(reply.has_value);
  CHECK(near(b51a_decode_value(reply.bytes, B51ACodec::D2C, 1.0f), 22.4375f));
  // Existing codecs keep their behaviour: u8 /10 kW and signed minutes.
  CHECK(near(b51a_decode_value({0x35, 0x00}, B51ACodec::U8, 0.1f), 5.3f));
  CHECK(near(b51a_decode_value({0xF6, 0xFF}, B51ACodec::INT16, 1.0f), -10.0f));
  // `<IDX> 01` is "no value".
  const B51AReply none = b51a_parse_reply({0x8F, 0x01}, 0x8F);
  CHECK(none.answered);
  CHECK(!none.has_value);
}

int main() {
  test_integer_codecs();
  test_u32();
  test_d2c();
  test_d2b_d1c_bcd();
  test_short_data_is_nan();
  test_b511_status01_record();
  test_error_list();
  test_b51a_roundtrip();

  if (g_failures == 0) {
    printf("test_vaillant_value: %d checks passed\n", g_checks);
    return 0;
  }
  printf("test_vaillant_value: %d of %d checks FAILED\n", g_failures, g_checks);
  return 1;
}
