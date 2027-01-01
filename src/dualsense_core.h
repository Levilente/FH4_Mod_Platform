// DualSense pure logic: CRC, input parsing, trigger encoding, report
// packing, XInput mapping. No Windows dependency, so
// tools/dualsense_selftest.cpp can host-compile and assert it offline.
// Byte map: FH3 DualSense 1.5.2 source (fh4-dualsense/fh3-source) for
// output/trigger/BT packing; input offsets from the platform audit
// (docs/anchors-dualsense-parity.md). The platform TU
// (dualsense_platform.cpp) owns all device/thread/API state.
#pragma once
#include <cstdint>
#include <cstring>

namespace fh4ds {

// Standard CRC-32 (IEEE, reflected). crc32(0, "123456789") = 0xCBF43926.
// DualSense BT reports seed it with the single byte 0xA2 first:
// crc32(crc32(0, &seed, 1), report, n).
inline uint32_t crc32(uint32_t crc, const uint8_t* p, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *p++;
    for (int k = 0; k < 8; ++k)
      crc = (crc & 1) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
  }
  return ~crc;
}

// Button mask bits; must match FH4_DS_BTN_* in fh4_platform_api.h.
enum Btn : uint32_t {
  BTN_SQUARE = 0x00000001, BTN_CROSS = 0x00000002,
  BTN_CIRCLE = 0x00000004, BTN_TRIANGLE = 0x00000008,
  BTN_L1 = 0x00000010, BTN_R1 = 0x00000020,
  BTN_L2 = 0x00000040, BTN_R2 = 0x00000080,
  BTN_CREATE = 0x00000100, BTN_OPTIONS = 0x00000200,
  BTN_L3 = 0x00000400, BTN_R3 = 0x00000800,
  BTN_PS = 0x00001000, BTN_TOUCHPAD = 0x00002000,
  BTN_MUTE = 0x00004000,
  BTN_DPAD_UP = 0x00008000, BTN_DPAD_DOWN = 0x00010000,
  BTN_DPAD_LEFT = 0x00020000, BTN_DPAD_RIGHT = 0x00040000,
  BTN_EDGE_PADDLE_L = 0x00080000, BTN_EDGE_PADDLE_R = 0x00100000,
  BTN_EDGE_FN_L = 0x00200000, BTN_EDGE_FN_R = 0x00400000
};

struct ParsedInput {
  uint32_t buttons = 0;
  uint8_t lx = 128, ly = 128, rx = 128, ry = 128, l2 = 0, r2 = 0;
  bool full = false;
  float gyro_dps[3] = {0, 0, 0};
  float accel_g[3] = {0, 0, 0};
  uint32_t sensor_timestamp = 0;
  struct Touch { bool active = false; int id = 0, x = 0, y = 0; } touch[2];
  int battery = -1;  // 0..100, -1 unknown
  bool charging = false;
};

inline int16_t rd_i16(const uint8_t* p) {
  return static_cast<int16_t>(static_cast<uint16_t>(p[0]) |
                              (static_cast<uint16_t>(p[1]) << 8));
}

// Parse the common input body (USB 0x01 report +1, BT full 0x31 +2,
// BT simple remapped into the same layout with full=false).
// Offsets: sticks 0-3, L2/R2 4/5, hat+face 7, shoulders/create/
// options/L3/R3 8, PS/touch/mute/Edge 9, gyro 15-20 (1024 LSB/dps),
// accel 21-26 (8192 LSB/g), timestamp 27-30, touch 32-39, battery 52.
inline void parse_body(const uint8_t* r, bool full, ParsedInput& o) {
  o = ParsedInput{};
  o.full = full;
  o.lx = r[0]; o.ly = r[1]; o.rx = r[2]; o.ry = r[3];
  o.l2 = r[4]; o.r2 = r[5];
  uint32_t b = 0;
  switch (r[7] & 0x0F) {  // hat: 0 up, clockwise in 45-degree steps, 8 none
    case 0: b |= BTN_DPAD_UP; break;
    case 1: b |= BTN_DPAD_UP | BTN_DPAD_RIGHT; break;
    case 2: b |= BTN_DPAD_RIGHT; break;
    case 3: b |= BTN_DPAD_DOWN | BTN_DPAD_RIGHT; break;
    case 4: b |= BTN_DPAD_DOWN; break;
    case 5: b |= BTN_DPAD_DOWN | BTN_DPAD_LEFT; break;
    case 6: b |= BTN_DPAD_LEFT; break;
    case 7: b |= BTN_DPAD_UP | BTN_DPAD_LEFT; break;
    default: break;
  }
  if (r[7] & 0x10) b |= BTN_SQUARE;
  if (r[7] & 0x20) b |= BTN_CROSS;
  if (r[7] & 0x40) b |= BTN_CIRCLE;
  if (r[7] & 0x80) b |= BTN_TRIANGLE;
  if (r[8] & 0x01) b |= BTN_L1;
  if (r[8] & 0x02) b |= BTN_R1;
  if (r[8] & 0x04) b |= BTN_L2;
  if (r[8] & 0x08) b |= BTN_R2;
  if (r[8] & 0x10) b |= BTN_CREATE;
  if (r[8] & 0x20) b |= BTN_OPTIONS;
  if (r[8] & 0x40) b |= BTN_L3;
  if (r[8] & 0x80) b |= BTN_R3;
  if (r[9] & 0x01) b |= BTN_PS;
  if (r[9] & 0x02) b |= BTN_TOUCHPAD;
  if (r[9] & 0x04) b |= BTN_MUTE;
  if (r[9] & 0x10) b |= BTN_EDGE_PADDLE_L;
  if (r[9] & 0x20) b |= BTN_EDGE_PADDLE_R;
  if (r[9] & 0x40) b |= BTN_EDGE_FN_L;
  if (r[9] & 0x80) b |= BTN_EDGE_FN_R;
  o.buttons = b;
  if (!full) return;
  for (int i = 0; i < 3; ++i) {
    o.gyro_dps[i] = rd_i16(r + 15 + 2 * i) / 1024.0f;
    o.accel_g[i] = rd_i16(r + 21 + 2 * i) / 8192.0f;
  }
  o.sensor_timestamp = static_cast<uint32_t>(r[27]) |
                       (static_cast<uint32_t>(r[28]) << 8) |
                       (static_cast<uint32_t>(r[29]) << 16) |
                       (static_cast<uint32_t>(r[30]) << 24);
  for (int i = 0; i < 2; ++i) {
    const uint8_t* t = r + 32 + 4 * i;
    o.touch[i].active = (t[0] & 0x80) == 0;
    o.touch[i].id = t[0] & 0x7F;
    o.touch[i].x = ((t[2] & 0x0F) << 8) | t[1];
    o.touch[i].y = (t[3] << 4) | ((t[2] & 0xF0) >> 4);
  }
  const int cap = r[52] & 0x0F, chg = r[52] >> 4;
  o.charging = chg == 1;
  o.battery = chg == 2 ? 100 : (cap * 10 + 5 > 100 ? 100 : cap * 10 + 5);
}

// Bluetooth simple report (0x01, 10 bytes) remapped into the common
// body layout. Returns false if the report is not a simple report.
inline bool remap_bt_simple(const uint8_t* rep, size_t len, uint8_t body[64]) {
  if (len < 10 || rep[0] != 0x01) return false;
  std::memset(body, 0, 64);
  body[0] = rep[1]; body[1] = rep[2]; body[2] = rep[3]; body[3] = rep[4];
  body[4] = rep[8]; body[5] = rep[9];
  body[7] = rep[5]; body[8] = rep[6]; body[9] = rep[7];
  return true;
}

// Deliberate input for device-in-use arbitration (FH3 thresholds):
// trigger past a quarter, stick past ~60%, or a real button. A drifting
// stick or a resting trigger is not a deliberate input.
inline bool deliberate(const ParsedInput& p) {
  auto off = [](int v) { return v < 128 ? 128 - v : v - 128; };
  return p.l2 > 64 || p.r2 > 64 || off(p.lx) > 77 || off(p.ly) > 77 ||
         off(p.rx) > 77 || off(p.ry) > 77 || p.buttons != 0;
}

// XInput wButtons bits.
enum XBtn : uint32_t {
  X_DPAD_UP = 0x0001, X_DPAD_DOWN = 0x0002, X_DPAD_LEFT = 0x0004,
  X_DPAD_RIGHT = 0x0008, X_START = 0x0010, X_BACK = 0x0020,
  X_LTHUMB = 0x0040, X_RTHUMB = 0x0080, X_LB = 0x0100, X_RB = 0x0200,
  X_A = 0x1000, X_B = 0x2000, X_X = 0x4000, X_Y = 0x8000
};

// DualSense mask -> XInput mask. Cross=A, Circle=B (SwapCrossCircle
// exchanges them), Square=X, Triangle=Y, Create=Back, Options=Start,
// touchpad click=Back, Edge paddles=L3/R3, Edge Fn=Back/Start.
// PS and Mute stay unmapped (PS shows battery in the mod, Mute toggles
// gyro steering when enabled). L2/R2 digital bits stay analog-only.
inline uint32_t to_xinput_buttons(uint32_t ds, bool swap_cross_circle) {
  uint32_t x = 0;
  if (ds & BTN_DPAD_UP) x |= X_DPAD_UP;
  if (ds & BTN_DPAD_DOWN) x |= X_DPAD_DOWN;
  if (ds & BTN_DPAD_LEFT) x |= X_DPAD_LEFT;
  if (ds & BTN_DPAD_RIGHT) x |= X_DPAD_RIGHT;
  if (ds & (swap_cross_circle ? BTN_CIRCLE : BTN_CROSS)) x |= X_A;
  if (ds & (swap_cross_circle ? BTN_CROSS : BTN_CIRCLE)) x |= X_B;
  if (ds & BTN_SQUARE) x |= X_X;
  if (ds & BTN_TRIANGLE) x |= X_Y;
  if (ds & BTN_L1) x |= X_LB;
  if (ds & BTN_R1) x |= X_RB;
  if (ds & BTN_L3) x |= X_LTHUMB;
  if (ds & BTN_R3) x |= X_RTHUMB;
  if (ds & (BTN_CREATE | BTN_TOUCHPAD | BTN_EDGE_FN_L)) x |= X_BACK;
  if (ds & (BTN_OPTIONS | BTN_EDGE_FN_R)) x |= X_START;
  if (ds & BTN_EDGE_PADDLE_L) x |= X_LTHUMB;
  if (ds & BTN_EDGE_PADDLE_R) x |= X_RTHUMB;
  return x;
}

// Raw stick byte -> XInput axis. Y axes are inverted by the caller for
// ly/ry (report Y grows downward, XInput Y grows upward).
inline int stick_axis(uint8_t v) {
  int s = (static_cast<int>(v) - 128) * 256;
  if (s > 32767) s = 32767;
  if (s < -32768) s = -32768;
  return s;
}

// 11-byte adaptive trigger effect (Nielk1 zone encoding, as FH3):
// mode byte, 10-bit active-zone mask, 3 bits per zone (force-1),
// frequency at byte 9. Mode 0 or no active zone = off (0x05).
inline void trigger_encode(int mode, const uint8_t force[10], int freq,
                           uint8_t e[11]) {
  std::memset(e, 0, 11);
  if (mode == 0) { e[0] = 0x05; return; }
  uint32_t zones = 0;
  uint16_t active = 0;
  for (int i = 0; i < 10; ++i) {
    int f = force[i] > 8 ? 8 : force[i];
    if (f) {
      zones |= static_cast<uint32_t>((f - 1) & 7) << (3 * i);
      active |= static_cast<uint16_t>(1 << i);
    }
  }
  if (!active) { e[0] = 0x05; return; }
  e[0] = static_cast<uint8_t>(mode);
  e[1] = static_cast<uint8_t>(active);
  e[2] = static_cast<uint8_t>(active >> 8);
  e[3] = static_cast<uint8_t>(zones);
  e[4] = static_cast<uint8_t>(zones >> 8);
  e[5] = static_cast<uint8_t>(zones >> 16);
  e[6] = static_cast<uint8_t>(zones >> 24);
  e[9] = static_cast<uint8_t>(freq < 0 ? 0 : freq > 255 ? 255 : freq);
}

inline void trigger_off(uint8_t e[11]) {
  std::memset(e, 0, 11);
  e[0] = 0x05;
}

// Common 47-byte output body -> USB report 0x02 (48 bytes).
inline void pack_usb(const uint8_t common[47], uint8_t out[48]) {
  out[0] = 0x02;
  std::memcpy(out + 1, common, 47);
}

// Common 47-byte output body -> Bluetooth report 0x31 (78 bytes):
// sequence nibble, tag 0x10, body, CRC32 seeded 0xA2 over the first 74.
inline void pack_bt(const uint8_t common[47], uint8_t seq, uint8_t out[78]) {
  std::memset(out, 0, 78);
  out[0] = 0x31;
  out[1] = static_cast<uint8_t>((seq & 0x0F) << 4);
  out[2] = 0x10;
  std::memcpy(out + 3, common, 47);
  const uint8_t seed = 0xA2;
  const uint32_t crc = crc32(crc32(0, &seed, 1), out, 74);
  out[74] = static_cast<uint8_t>(crc);
  out[75] = static_cast<uint8_t>(crc >> 8);
  out[76] = static_cast<uint8_t>(crc >> 16);
  out[77] = static_cast<uint8_t>(crc >> 24);
}

// Bluetooth HD haptics report 0x32 (142 bytes, SAxense layout as FH3):
// 0x11 packet (7 bytes) + 0x12 packet (64 bytes: 32 stereo frames,
// 8-bit signed interleaved L/R) + CRC32 seeded 0xA2 over the first 138.
inline void pack_bt_haptics(const int8_t left[32], const int8_t right[32],
                            uint8_t counter, uint8_t out[142]) {
  std::memset(out, 0, 142);
  out[0] = 0x32;
  out[1] = 0x00;
  uint8_t* p = out + 2;
  *p++ = 0x80 | 0x11;
  *p++ = 7;
  const uint8_t p11[7] = {0xFE, 0, 0, 0, 0, 0xFF, counter};
  std::memcpy(p, p11, 7);
  p += 7;
  *p++ = 0x80 | 0x12;
  *p++ = 64;
  for (int i = 0; i < 32; ++i) {
    *p++ = static_cast<uint8_t>(left[i]);
    *p++ = static_cast<uint8_t>(right[i]);
  }
  const uint8_t seed = 0xA2;
  const uint32_t crc = crc32(crc32(0, &seed, 1), out, 138);
  out[138] = static_cast<uint8_t>(crc);
  out[139] = static_cast<uint8_t>(crc >> 8);
  out[140] = static_cast<uint8_t>(crc >> 16);
  out[141] = static_cast<uint8_t>(crc >> 24);
}

}  // namespace fh4ds
