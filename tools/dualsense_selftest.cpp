// Offline self-test for the DualSense pure logic (src/dualsense_core.h):
// CRC, input parsing, BT simple remap, trigger encoding, report packing,
// XInput mapping. Host compile, no Windows:
//   g++ -std=c++17 -Wall -Wextra -o /tmp/dualsense_selftest
//       tools/dualsense_selftest.cpp && /tmp/dualsense_selftest
// Exit 0 = all checks passed. This proves the byte logic only; device,
// shim, stream and in-game behaviour are probe gates
// (docs/anchors-dualsense-parity.md).
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../src/dualsense_core.h"

static int failures = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      failures++;                                                       \
    }                                                                   \
  } while (0)
#define CHECK_NEAR(a, b) CHECK(std::fabs((a) - (b)) < 0.001f)

int main() {
  using namespace fh4ds;

  // CRC-32 standard check value + DualSense 0xA2 seed chaining.
  const char* tv = "123456789";
  CHECK(crc32(0, (const uint8_t*)tv, 9) == 0xCBF43926u);
  const uint8_t seed = 0xA2;
  uint8_t buf[78];
  uint8_t common[47] = {};
  common[0] = 0x02; common[2] = 200; common[3] = 100; common[43] = 0x04;
  pack_bt(common, 5, buf);
  CHECK(buf[0] == 0x31 && buf[1] == 0x50 && buf[2] == 0x10);
  CHECK(!std::memcmp(buf + 3, common, 47));
  uint32_t stored = (uint32_t)buf[74] | ((uint32_t)buf[75] << 8) |
                    ((uint32_t)buf[76] << 16) | ((uint32_t)buf[77] << 24);
  CHECK(stored == crc32(crc32(0, &seed, 1), buf, 74));
  uint8_t usb[48];
  pack_usb(common, usb);
  CHECK(usb[0] == 0x02 && !std::memcmp(usb + 1, common, 47));

  // BT haptics 0x32 layout + CRC.
  int8_t l[32], r[32];
  for (int i = 0; i < 32; ++i) { l[i] = (int8_t)i; r[i] = (int8_t)-i; }
  uint8_t hap[142];
  pack_bt_haptics(l, r, 7, hap);
  CHECK(hap[0] == 0x32 && hap[1] == 0x00);
  CHECK(hap[2] == 0x91 && hap[3] == 7 && hap[4] == 0xFE && hap[9] == 0xFF &&
        hap[10] == 7);
  CHECK(hap[11] == 0x92 && hap[12] == 64);
  CHECK(hap[13] == 0 && hap[14] == 0 && hap[15] == 1 &&
        hap[16] == (uint8_t)-1 && hap[75] == 31 && hap[76] == (uint8_t)-31);
  uint32_t hstored = (uint32_t)hap[138] | ((uint32_t)hap[139] << 8) |
                     ((uint32_t)hap[140] << 16) | ((uint32_t)hap[141] << 24);
  CHECK(hstored == crc32(crc32(0, &seed, 1), hap, 138));

  // Full input body parse.
  uint8_t body[64] = {};
  body[0] = 10; body[1] = 250; body[2] = 128; body[3] = 0;
  body[4] = 200; body[5] = 30;
  body[7] = 0x01 | 0x20 | 0x80;        // hat up-right, Cross, Triangle
  body[8] = 0x01 | 0x08 | 0x20 | 0x40; // L1, R2 digital, Options, L3
  body[9] = 0x01 | 0x04 | 0x10 | 0x80; // PS, Mute, Edge paddle L, Edge Fn R
  auto put16 = [&](int off, int v) {
    body[off] = (uint8_t)v;
    body[off + 1] = (uint8_t)(v >> 8);
  };
  put16(15, 1024); put16(17, -2048); put16(19, 512);      // gyro dps 1,-2,0.5
  put16(21, 8192); put16(23, -4096); put16(25, 0);        // accel g 1,-0.5,0
  body[27] = 0x78; body[28] = 0x56; body[29] = 0x34; body[30] = 0x12;
  // Touch 0 active id 5 at x=1000 y=500; touch 1 inactive.
  body[32] = 5;
  body[33] = (uint8_t)(1000 & 0xFF);
  body[34] = (uint8_t)(((1000 >> 8) & 0x0F) | ((500 & 0x0F) << 4));
  body[35] = (uint8_t)(500 >> 4);
  body[36] = 0x80 | 9;
  body[52] = (1 << 4) | 7;  // charging, capacity 7 -> 75%
  ParsedInput p;
  parse_body(body, true, p);
  CHECK(p.lx == 10 && p.ly == 250 && p.rx == 128 && p.ry == 0);
  CHECK(p.l2 == 200 && p.r2 == 30);
  CHECK(p.buttons & BTN_DPAD_UP && p.buttons & BTN_DPAD_RIGHT);
  CHECK(p.buttons & BTN_CROSS && p.buttons & BTN_TRIANGLE);
  CHECK(!(p.buttons & BTN_CIRCLE) && !(p.buttons & BTN_SQUARE));
  CHECK(p.buttons & BTN_L1 && p.buttons & BTN_R2 && p.buttons & BTN_OPTIONS);
  CHECK(p.buttons & BTN_L3 && p.buttons & BTN_PS && p.buttons & BTN_MUTE);
  CHECK(p.buttons & BTN_EDGE_PADDLE_L && p.buttons & BTN_EDGE_FN_R);
  CHECK_NEAR(p.gyro_dps[0], 1.0f);
  CHECK_NEAR(p.gyro_dps[1], -2.0f);
  CHECK_NEAR(p.gyro_dps[2], 0.5f);
  CHECK_NEAR(p.accel_g[0], 1.0f);
  CHECK_NEAR(p.accel_g[1], -0.5f);
  CHECK(p.sensor_timestamp == 0x12345678u);
  CHECK(p.touch[0].active && p.touch[0].id == 5 && p.touch[0].x == 1000 &&
        p.touch[0].y == 500);
  CHECK(!p.touch[1].active && p.touch[1].id == 9);
  CHECK(p.battery == 75 && p.charging);
  CHECK(deliberate(p));
  // Battery full / empty edges.
  body[52] = (2 << 4) | 0;
  parse_body(body, true, p);
  CHECK(p.battery == 100 && !p.charging);
  body[52] = 10;
  parse_body(body, true, p);
  CHECK(p.battery == 100);
  // Neutral body is not deliberate.
  uint8_t neutral[64] = {};
  neutral[0] = neutral[1] = neutral[2] = neutral[3] = 128;
  neutral[7] = 0x08;  // hat none
  parse_body(neutral, true, p);
  CHECK(p.buttons == 0 && !deliberate(p));

  // BT simple remap.
  uint8_t simple[10] = {0x01, 1, 2, 3, 4, 0x28, 0x11, 0x02, 90, 91};
  uint8_t remapped[64];
  CHECK(remap_bt_simple(simple, sizeof simple, remapped));
  parse_body(remapped, false, p);
  CHECK(p.lx == 1 && p.ly == 2 && p.rx == 3 && p.ry == 4);
  CHECK(p.l2 == 90 && p.r2 == 91);
  CHECK(p.buttons & BTN_CROSS && !(p.buttons & BTN_DPAD_UP));
  CHECK(p.buttons & BTN_L1 && p.buttons & BTN_CREATE && p.buttons & BTN_TOUCHPAD);
  CHECK(p.battery == -1 && !p.full);
  CHECK(!remap_bt_simple(simple, 9, remapped));

  // Trigger encoding: resistance, zones 0..9 forces 1..8 repeating.
  uint8_t force[10] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 8};
  uint8_t e[11];
  trigger_encode(0x21, force, 0, e);
  CHECK(e[0] == 0x21);
  CHECK(e[1] == 0xFF && e[2] == 0x02);  // active zones 0-7 and 9
  // Zone values (force-1): 0,1,2,3,4,5,6,7, inactive, 7 at 3 bits each.
  uint32_t zones = (uint32_t)e[3] | ((uint32_t)e[4] << 8) |
                   ((uint32_t)e[5] << 16) | ((uint32_t)e[6] << 24);
  uint32_t expect = 0;
  const int fv[10] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 8};
  for (int i = 0; i < 10; ++i)
    if (fv[i]) expect |= (uint32_t)(fv[i] - 1) << (3 * i);
  CHECK(zones == expect);
  CHECK(e[9] == 0);
  trigger_encode(0x26, force, 300, e);  // freq clamps to 255
  CHECK(e[0] == 0x26 && e[9] == 255);
  uint8_t zero[10] = {};
  trigger_encode(0x21, zero, 0, e);
  CHECK(e[0] == 0x05);  // no active zone = off
  trigger_encode(0, force, 0, e);
  CHECK(e[0] == 0x05);
  trigger_off(e);
  CHECK(e[0] == 0x05 && e[1] == 0 && e[10] == 0);
  uint8_t over[10] = {9, 0, 0, 0, 0, 0, 0, 0, 0, 0};  // force clamps to 8
  trigger_encode(0x21, over, 0, e);
  CHECK(e[1] == 0x01 && (e[3] & 7) == 7);

  // XInput mapping + swap.
  uint32_t x = to_xinput_buttons(BTN_CROSS | BTN_CIRCLE | BTN_SQUARE |
                                     BTN_TRIANGLE | BTN_L1 | BTN_R1 |
                                     BTN_CREATE | BTN_OPTIONS | BTN_L3 |
                                     BTN_R3 | BTN_DPAD_UP | BTN_PS |
                                     BTN_MUTE | BTN_TOUCHPAD |
                                     BTN_EDGE_PADDLE_L | BTN_EDGE_FN_R,
                                 false);
  CHECK(x & X_A && x & X_B && x & X_X && x & X_Y);
  CHECK(x & X_LB && x & X_RB && x & X_BACK && x & X_START);
  CHECK(x & X_LTHUMB && x & X_RTHUMB && x & X_DPAD_UP);
  uint32_t xs = to_xinput_buttons(BTN_CROSS, true);
  CHECK(xs == X_B);
  xs = to_xinput_buttons(BTN_CIRCLE, true);
  CHECK(xs == X_A);
  CHECK(to_xinput_buttons(BTN_PS | BTN_MUTE, false) == 0);
  CHECK(stick_axis(128) == 0 && stick_axis(255) == 32512 &&
        stick_axis(0) == -32768);

  if (failures) {
    std::printf("dualsense_selftest: %d FAILURE(S)\n", failures);
    return 1;
  }
  std::printf("dualsense_selftest: all checks passed\n");
  return 0;
}
