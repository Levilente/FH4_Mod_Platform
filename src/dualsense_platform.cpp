// DualSense platform support: the platform owns the controller
// exclusively (single HID reader/writer thread, started from the loader
// path, never DllMain); mods use the FH4PlatformDualSense*/Pad* API in
// fh4_platform_api.h and never open HID themselves.
//
// Byte map and stream shapes are ported from FH3 DualSense 1.5.2
// (fh4-dualsense/fh3-source/dualsense.cpp): common 47-byte output body,
// trigger zone encoding, BT 0x31 CRC, BT HD haptics 0x32, USB WASAPI
// channels 3/4, device-in-use arbitration holds. Pure logic lives in
// dualsense_core.h and is host-tested by tools/dualsense_selftest.cpp.
//
// Hard rules: no game code-byte patching (the optional XInput shim is an
// IAT data write, installed only on an exact slot+ordinal match, default
// off); no DualSense present = 2 s rescan only; no per-report logging;
// every failure reason logged once with the exact step named.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <xinput.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propsys.h>
#include <mmreg.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "dualsense_core.h"
#include "dualsense_platform.h"
#include "fh4_platform_api.h"

// Platform services defined in platform.cpp. No __declspec(dllexport)
// in this TU: fh4_platform_api.h declares the API plainly and adding
// dllexport on the definition is an error; the platform build uses
// --export-all-symbols, which exports every FH4Platform* definition.
extern "C" int FH4PlatformSetFile(
    const char* owner, const char* rel_path, const void* data, unsigned len);
extern "C" int FH4PlatformClearFile(
    const char* owner, const char* rel_path);
extern "C" void FH4PlatformRegisterCommand(
    const char* name, void (*cb)());
typedef void (*FH4CommandFn)(void* user, const char* name, const char* args,
                             char* reply, unsigned reply_size);
extern "C" int FH4PlatformRegisterCommandEx(
    const char* mod, const char* name, const char* help, FH4CommandFn fn,
    void* user);

namespace {

using fh4ds::ParsedInput;

void ds_log(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  _vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  buf[sizeof buf - 1] = 0;
  fh4_ds_log("dualsense: %s\n", buf);
}
int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
float clampf(float v, float lo, float hi) {
  return v < lo ? lo : v > hi ? hi : v;
}
bool game_in_front() {
  HWND w = GetForegroundWindow();
  DWORD pid = 0;
  if (w) GetWindowThreadProcessId(w, &pid);
  return pid == GetCurrentProcessId();
}

// ---- config: platform.ini [dualsense] --------------------------------------
struct Config {
  int enabled = 1, bluetooth = 1, inject_xinput = 0, virtual_slot = 0;
  int swap_cross_circle = 0, gyro_steering = 0, touchpad_swipe = 1;
  int xinput_pad_icons = 0, verbose = 0;
} Cfg;
std::wstring g_mods_dir, g_game_dir;
std::atomic<bool> g_started{false};

int cfg_int(const wchar_t* key, int def) {
  std::wstring ini = g_mods_dir + L"\\platform.ini";
  wchar_t buf[64];
  if (GetPrivateProfileStringW(L"dualsense", key, L"\x01absent", buf, 64,
                               ini.c_str()) == 0 ||
      wcscmp(buf, L"\x01absent") == 0) {
    wchar_t v[16];
    _snwprintf(v, 16, L"%d", def);
    WritePrivateProfileStringW(L"dualsense", key, v, ini.c_str());
    return def;
  }
  return _wtoi(buf);
}
void load_config() {
  Cfg.enabled = cfg_int(L"Enabled", 1) ? 1 : 0;
  Cfg.bluetooth = cfg_int(L"Bluetooth", 1) ? 1 : 0;
  Cfg.inject_xinput = cfg_int(L"InjectXInput", 0) ? 1 : 0;
  Cfg.virtual_slot = cfg_int(L"VirtualSlot", 0);
  if (Cfg.virtual_slot < 0 || Cfg.virtual_slot > 3) {
    ds_log("config VirtualSlot=%d out of range 0..3, clamped", Cfg.virtual_slot);
    Cfg.virtual_slot = clampi(Cfg.virtual_slot, 0, 3);
  }
  Cfg.swap_cross_circle = cfg_int(L"SwapCrossCircle", 0) ? 1 : 0;
  Cfg.gyro_steering = cfg_int(L"GyroSteering", 0) ? 1 : 0;
  Cfg.touchpad_swipe = cfg_int(L"TouchpadSwipe", 1) ? 1 : 0;
  Cfg.xinput_pad_icons = cfg_int(L"XInputPadIcons", 0) ? 1 : 0;
  Cfg.verbose = cfg_int(L"Verbose", 0) ? 1 : 0;
  ds_log("config platform.ini [dualsense] Enabled=%d Bluetooth=%d "
         "InjectXInput=%d VirtualSlot=%d SwapCrossCircle=%d GyroSteering=%d "
         "TouchpadSwipe=%d XInputPadIcons=%d Verbose=%d",
         Cfg.enabled, Cfg.bluetooth, Cfg.inject_xinput, Cfg.virtual_slot,
         Cfg.swap_cross_circle, Cfg.gyro_steering, Cfg.touchpad_swipe,
         Cfg.xinput_pad_icons, Cfg.verbose);
}

// ---- shared state ------------------------------------------------------------
SRWLOCK g_state_lock = SRWLOCK_INIT;   // DS snapshot + xbox snapshot
SRWLOCK g_claim_lock = SRWLOCK_INIT;   // output field claims
SRWLOCK g_cb_lock = SRWLOCK_INIT;      // event + haptics callbacks (held
                                       // shared while invoking them)
SRWLOCK g_icon_lock = SRWLOCK_INIT;    // icon sets + applied list
struct LockEx {
  SRWLOCK* l;
  explicit LockEx(SRWLOCK* p) : l(p) { AcquireSRWLockExclusive(l); }
  ~LockEx() { ReleaseSRWLockExclusive(l); }
};
struct LockSh {
  SRWLOCK* l;
  explicit LockSh(SRWLOCK* p) : l(p) { AcquireSRWLockShared(l); }
  ~LockSh() { ReleaseSRWLockShared(l); }
};

FH4DualSenseState g_ds_state{};        // under g_state_lock
ParsedInput g_ds_parsed;               // under g_state_lock
std::atomic<bool> g_ds_present{false};
std::atomic<bool> g_ds_bluetooth{false};
std::atomic<bool> g_gyro_on{false};
std::atomic<int> g_device_in_use{-1};  // 0 Xbox, 1 DS, 2 kb/mouse, -1 none
std::atomic<int> g_icon_look{0};       // 0 Xbox, 1 PlayStation, 2 keyboard
std::atomic<ULONGLONG> g_ds_tick{0}, g_xbox_tick{0}, g_kb_tick{0};
std::atomic<unsigned> g_swipe_buttons{0};
std::atomic<ULONGLONG> g_swipe_until{0};
std::atomic<float> g_gyro_lx{0.0f};    // smoothed tilt steering -1..1
// Game rumble captured by the XInput shim.
std::atomic<float> g_game_rumble_l{0.0f}, g_game_rumble_r{0.0f};
std::atomic<ULONGLONG> g_game_rumble_tick{0};
// Xbox snapshot from the arbitration watch (under g_state_lock).
struct XboxSlot { bool present = false; DWORD packet = 0; XINPUT_GAMEPAD pad{}; };
XboxSlot g_xbox[4];
// Counters for dualsense.status.
std::atomic<unsigned long long> g_cnt_reports{0}, g_cnt_writes{0},
    g_cnt_write_fails{0}, g_cnt_reconnects{0}, g_cnt_claims{0},
    g_cnt_claims_expired{0}, g_cnt_shim_get{0}, g_cnt_shim_set{0},
    g_cnt_shim_caps{0};

bool game_rumble(float* l, float* r, int* age_ms) {
  ULONGLONG t = g_game_rumble_tick.load();
  if (age_ms) *age_ms = t ? (int)(GetTickCount64() - t) : -1;
  if (l) *l = g_game_rumble_l.load();
  if (r) *r = g_game_rumble_r.load();
  return t != 0;
}

// ---- output field claims -------------------------------------------------------
struct FieldClaim {
  std::string mod;
  int field = 0;              // one FH4_DS_FIELD_* bit
  int priority = 0;
  unsigned seq = 0;
  ULONGLONG expiry = 0;       // 0 = until cleared
  int rumble_l = 0, rumble_r = 0;
  uint8_t trig[11] = {};      // encoded effect (structured or raw)
  int trig_strength = 255;
  uint8_t rgb[3] = {};
  int player_mask = 0x04;
  int mic_led = 0;
};
std::vector<FieldClaim> g_claims;      // under g_claim_lock
std::atomic<unsigned> g_claim_seq{0};

void claim_put(FieldClaim c) {
  LockEx lk(&g_claim_lock);
  c.seq = ++g_claim_seq;
  for (auto& e : g_claims)
    if (e.mod == c.mod && e.field == c.field) { e = c; return; }
  g_claims.push_back(c);
}
// Best live claim for a field; expired claims are pruned (and counted).
bool claim_best(int field, ULONGLONG now, FieldClaim& out) {
  LockEx lk(&g_claim_lock);
  bool found = false;
  for (size_t i = 0; i < g_claims.size();) {
    FieldClaim& c = g_claims[i];
    if (c.expiry && now >= c.expiry) {
      g_cnt_claims_expired++;
      if (Cfg.verbose)
        ds_log("output claim expired mod=%s field=0x%02X priority=%d",
               c.mod.c_str(), c.field, c.priority);
      g_claims.erase(g_claims.begin() + i);
      continue;
    }
    if (c.field == field &&
        (!found || c.priority > out.priority ||
         (c.priority == out.priority && c.seq > out.seq))) {
      out = c;
      found = true;
    }
    ++i;
  }
  return found;
}

// ---- callbacks -----------------------------------------------------------------
struct EventCb { std::string mod; FH4PadEventFn cb; void* user; };
std::vector<EventCb> g_event_cbs;      // under g_cb_lock
FH4HapticsRenderFn g_hap_cb = nullptr; // under g_cb_lock
void* g_hap_user = nullptr;
std::string g_hap_mod;
std::atomic<int> g_hap_mode{0};        // 0 off, 1 motor, 2 HD USB, 3 HD BT
std::atomic<bool> g_hap_running{false};
std::atomic<bool> g_hap_failed{false}; // latch until reconnect/re-register
std::atomic<LONG> g_hap_gen{0};

void fire_event(int event, int device, unsigned buttons) {
  LockSh lk(&g_cb_lock);  // held while invoking: F9 clear waits for us
  for (auto& e : g_event_cbs)
    if (e.cb) e.cb(e.user, event, device, buttons);
}

// ---- icon sets -------------------------------------------------------------------
struct IconFileStored { std::string rel_path; std::vector<uint8_t> data; };
struct IconSet {
  std::string mod, name;
  int look = 0;
  std::vector<IconFileStored> files;
};
std::vector<IconSet> g_icon_sets;      // under g_icon_lock
struct AppliedIcon { std::string owner, rel_path; };
std::vector<AppliedIcon> g_icons_applied;  // under g_icon_lock

// Apply the icon sets matching `look` via FH4PlatformSetFile; clear
// previously applied files that the new look does not replace, so
// vanilla (or the Xbox set) shows again. File route only: textures the
// game already loaded may not change until restart (probe gate).
std::mutex g_icon_apply_mu;
void apply_icon_look(int look, const char* why) {
  std::scoped_lock apply_lk{g_icon_apply_mu};
  struct Job { std::string owner, rel; std::vector<uint8_t> data; bool clear; };
  std::vector<Job> jobs;
  {
    LockEx lk(&g_icon_lock);
    std::vector<AppliedIcon> next;
    for (auto& s : g_icon_sets) {
      if (s.look != look) continue;
      for (auto& f : s.files) {
        jobs.push_back({s.mod, f.rel_path, f.data, false});
        next.push_back({s.mod, f.rel_path});
      }
    }
    for (auto& a : g_icons_applied) {
      bool replaced = false;
      for (auto& n : next)
        if (n.rel_path == a.rel_path) replaced = true;
      if (!replaced) jobs.push_back({a.owner, a.rel_path, {}, true});
    }
    g_icons_applied = next;
  }
  int set_ok = 0, cleared = 0;
  for (auto& j : jobs) {
    if (j.clear) {
      if (FH4PlatformClearFile(j.owner.c_str(), j.rel.c_str())) cleared++;
    } else if (FH4PlatformSetFile(j.owner.c_str(), j.rel.c_str(),
                                  j.data.data(), (unsigned)j.data.size())) {
      set_ok++;
    }
  }
  if (!jobs.empty())
    ds_log("icons: look=%d (%s) applied %d file(s), cleared %d (%s)",
           look, look == 1 ? "PlayStation" : look == 2 ? "keyboard" : "Xbox",
           set_ok, cleared, why);
  else if (Cfg.verbose)
    ds_log("icons: look=%d, no registered set for this look (%s)", look, why);
}

// ---- HID device (platform thread only, except serialized writes) -------------
constexpr USHORT kVid = 0x054C, kPid = 0x0CE6, kPidEdge = 0x0DF2;
struct Ds {
  HANDLE h = nullptr;
  USHORT in_len = 0, out_len = 0, feat_len = 0;
  bool v2 = true, bt = false, edge = false;
  unsigned firmware = 0;
  BYTE seq = 0;
  OVERLAPPED wr{}, rd{};
  BYTE in[600];
};
Ds g_ds;
std::mutex g_write_mu;  // serializes common reports vs BT 0x32 reports

bool contains_ci(const wchar_t* s, const wchar_t* what) {
  const int n = lstrlenW(what);
  for (; *s; ++s)
    if (CompareStringOrdinal(s, n, what, n, TRUE) == CSTR_EQUAL) return true;
  return false;
}

// Open the first DualSense/Edge gamepad interface. Distinct failure
// reasons are logged once each; absent = silent 2 s rescan.
bool ds_open(Ds& d) {
  GUID hid;
  HidD_GetHidGuid(&hid);
  HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr,
                                      DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  if (set == INVALID_HANDLE_VALUE) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      ds_log("hid: SetupDiGetClassDevs failed error=%lu, no DualSense support",
             GetLastError());
    }
    return false;
  }
  SP_DEVICE_INTERFACE_DATA ifd{};
  ifd.cbSize = sizeof ifd;
  bool found = false;
  static char last_why[192] = "?";
  char why[192] = "no DualSense connected";
  for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &ifd); ++i) {
    DWORD need = 0;
    SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
    auto* det = static_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(
        HeapAlloc(GetProcessHeap(), 0, need + 16));
    if (!det) continue;
    det->cbSize = sizeof *det;
    if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr) &&
        contains_ci(det->DevicePath, L"054c")) {
      HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      if (h == INVALID_HANDLE_VALUE) {
        _snprintf(why, sizeof why,
                  "a Sony HID device does not open (error %lu): another program has it?",
                  GetLastError());
      } else {
        HIDD_ATTRIBUTES a{};
        a.Size = sizeof a;
        PHIDP_PREPARSED_DATA pp = nullptr;
        bool ok = false;
        if (HidD_GetAttributes(h, &a) && a.VendorID == kVid &&
            (a.ProductID == kPid || a.ProductID == kPidEdge) &&
            HidD_GetPreparsedData(h, &pp)) {
          HIDP_CAPS caps{};
          if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS &&
              caps.UsagePage == 1 && caps.Usage == 5) {
            const bool bt = caps.InputReportByteLength != 64;
            if (caps.OutputReportByteLength < (bt ? 78 : 48) ||
                caps.OutputReportByteLength > 600 ||
                caps.InputReportByteLength > 600 ||
                caps.InputReportByteLength < 10) {
              _snprintf(why, sizeof why,
                        "the DualSense reports are %u/%u bytes: not supported",
                        caps.InputReportByteLength, caps.OutputReportByteLength);
            } else if (bt && !Cfg.bluetooth) {
              _snprintf(why, sizeof why,
                        "the DualSense is on Bluetooth and platform.ini "
                        "[dualsense] Bluetooth=0");
            } else {
              d.h = h; d.bt = bt; d.edge = a.ProductID == kPidEdge;
              d.seq = 0;
              d.in_len = caps.InputReportByteLength;
              d.out_len = caps.OutputReportByteLength;
              d.feat_len = caps.FeatureReportByteLength;
              ok = found = true;
            }
          }
          HidD_FreePreparsedData(pp);
        }
        if (!ok) CloseHandle(h);
      }
    }
    HeapFree(GetProcessHeap(), 0, det);
  }
  SetupDiDestroyDeviceInfoList(set);
  if (!found) {
    if (std::strcmp(why, last_why)) {
      _snprintf(last_why, sizeof last_why, "%s", why);
      ds_log("hid: %s -- looking again every 2 seconds", why);
    }
    return false;
  }
  _snprintf(last_why, sizeof last_why, "?");
  d.wr.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  d.rd.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  d.v2 = true;
  d.firmware = 0;
  if (d.feat_len && d.feat_len <= 600) {
    BYTE feat[600] = {};
    feat[0] = 0x20;  // firmware info; rumble-emulation v2 from 0x0224
    if (HidD_GetFeature(d.h, feat, d.feat_len) && d.feat_len > 45) {
      d.firmware = (unsigned)feat[44] | ((unsigned)feat[45] << 8);
      d.v2 = d.firmware >= 0x0224;
    }
  }
  ds_log("hid: DualSense%s over %s, in=%u out=%u feat=%u firmware-update=%04X "
         "rumble-v2=%d",
         d.edge ? " Edge" : "", d.bt ? "Bluetooth" : "USB", d.in_len,
         d.out_len, d.feat_len, d.firmware, d.v2 ? 1 : 0);
  return true;
}

void ds_close(Ds& d) {
  if (!d.h) return;
  std::scoped_lock lk{g_write_mu};
  CancelIoEx(d.h, nullptr);
  CloseHandle(d.h);
  if (d.wr.hEvent) CloseHandle(d.wr.hEvent);
  if (d.rd.hEvent) CloseHandle(d.rd.hEvent);
  d.wr = OVERLAPPED{};
  d.rd = OVERLAPPED{};
  d.h = nullptr;
}

// One raw report, padded to the HID output length. Serialized: the
// platform is the single writer even with a BT haptics thread running.
bool ds_write_raw(const BYTE* rep, size_t n) {
  std::scoped_lock lk{g_write_mu};
  Ds& d = g_ds;
  if (!d.h) return false;
  BYTE buf[600] = {};
  if (d.out_len > sizeof buf || n > d.out_len) return false;
  std::memcpy(buf, rep, n);
  ResetEvent(d.wr.hEvent);
  DWORD got = 0;
  if (!WriteFile(d.h, buf, d.out_len, nullptr, &d.wr)) {
    if (GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(d.wr.hEvent, 200) != WAIT_OBJECT_0) {
      CancelIoEx(d.h, &d.wr);
      GetOverlappedResult(d.h, &d.wr, &got, TRUE);
      return false;
    }
  }
  return GetOverlappedResult(d.h, &d.wr, &got, FALSE) != 0;
}
bool ds_write_common(const BYTE common[47]) {
  BYTE buf[78];
  if (!g_ds.bt) {
    fh4ds::pack_usb(common, buf);
    return ds_write_raw(buf, 48);
  }
  fh4ds::pack_bt(common, g_ds.seq++, buf);
  return ds_write_raw(buf, 78);
}

// ---- output composition ---------------------------------------------------------
// Effective output after claim arbitration + platform defaults.
struct EffOut {
  int rumble_l = 0, rumble_r = 0;
  uint8_t trig_l[11], trig_r[11];
  int trig_strength = 255;
  bool lightbar_claimed = false;
  uint8_t rgb[3] = {};
  int player_mask = 0x04;
  int mic_led = 0;
  EffOut() { fh4ds::trigger_off(trig_l); fh4ds::trigger_off(trig_r); }
  bool operator==(const EffOut& o) const {
    return rumble_l == o.rumble_l && rumble_r == o.rumble_r &&
           !std::memcmp(trig_l, o.trig_l, 11) &&
           !std::memcmp(trig_r, o.trig_r, 11) &&
           trig_strength == o.trig_strength &&
           lightbar_claimed == o.lightbar_claimed &&
           !std::memcmp(rgb, o.rgb, 3) && player_mask == o.player_mask &&
           mic_led == o.mic_led;
  }
};
EffOut g_last_eff;
bool g_have_last_eff = false;
ULONGLONG g_last_write = 0, g_last_full = 0;
std::atomic<bool> g_force_full{true};
bool g_rumble_suppress_logged = false;

EffOut compose_output(ULONGLONG now) {
  EffOut e;
  FieldClaim c;
  const bool hd = g_hap_mode.load() >= 2;
  if (claim_best(FH4_DS_FIELD_RUMBLE, now, c)) {
    e.rumble_l = c.rumble_l;
    e.rumble_r = c.rumble_r;
  } else if (!hd) {
    // Motor-emulation fallback: the game's own rumble, when captured.
    float l = 0, r = 0;
    int age = -1;
    if (game_rumble(&l, &r, &age) && age >= 0 && age < 500) {
      e.rumble_l = (int)(clampf(l, 0, 1) * 255.0f);
      e.rumble_r = (int)(clampf(r, 0, 1) * 255.0f);
    }
  }
  if (hd && (e.rumble_l || e.rumble_r)) {
    // HD actuators carry the feel; motor bytes would double it (FH3 rule).
    e.rumble_l = e.rumble_r = 0;
    if (!g_rumble_suppress_logged) {
      g_rumble_suppress_logged = true;
      ds_log("output: HD haptics active, motor rumble bytes suppressed");
    }
  }
  if (claim_best(FH4_DS_FIELD_TRIG_L, now, c))
    std::memcpy(e.trig_l, c.trig, 11);
  if (claim_best(FH4_DS_FIELD_TRIG_R, now, c))
    std::memcpy(e.trig_r, c.trig, 11);
  if (claim_best(FH4_DS_FIELD_TRIG_STRENGTH, now, c))
    e.trig_strength = c.trig_strength;
  if (claim_best(FH4_DS_FIELD_LIGHTBAR, now, c)) {
    e.lightbar_claimed = true;
    std::memcpy(e.rgb, c.rgb, 3);
  }
  if (claim_best(FH4_DS_FIELD_PLAYER, now, c)) e.player_mask = c.player_mask;
  if (claim_best(FH4_DS_FIELD_MIC_LED, now, c))
    e.mic_led = c.mic_led;
  else
    e.mic_led = g_gyro_on.load() ? 1 : 0;
  return e;
}

// Send the effective output if it changed, a full refresh is due (1 s),
// or the 250 ms keepalive elapsed. Returns false on write failure.
bool send_output(bool force) {
  const ULONGLONG now = GetTickCount64();
  EffOut e = compose_output(now);
  const bool full = force || g_force_full.load() || !g_have_last_eff ||
                    now - g_last_full > 1000;
  if (!full && e == g_last_eff && now - g_last_write < 250) return true;
  BYTE c[47] = {};
  const bool ch_rumble = full || e.rumble_l != g_last_eff.rumble_l ||
                         e.rumble_r != g_last_eff.rumble_r;
  const bool ch_trig_r = full || std::memcmp(e.trig_r, g_last_eff.trig_r, 11);
  const bool ch_trig_l = full || std::memcmp(e.trig_l, g_last_eff.trig_l, 11);
  const bool ch_strength =
      full || e.trig_strength != g_last_eff.trig_strength;
  const bool ch_light = e.lightbar_claimed &&
                        (full || !g_last_eff.lightbar_claimed ||
                         std::memcmp(e.rgb, g_last_eff.rgb, 3));
  const bool release_light =
      !e.lightbar_claimed && g_have_last_eff && g_last_eff.lightbar_claimed;
  const bool ch_player = full || e.player_mask != g_last_eff.player_mask;
  const bool ch_mic = full || e.mic_led != g_last_eff.mic_led;
  if (ch_rumble) {
    c[0] |= 0x02;                       // rumble emulation enable
    if (g_ds.v2) c[38] |= 0x04;         // v2 flag (firmware >= 0x0224)
    else c[0] |= 0x01;                  // v1 compat flag
    c[2] = (BYTE)e.rumble_r;            // right = light/high motor
    c[3] = (BYTE)e.rumble_l;            // left = heavy/low motor
  }
  if (ch_trig_r) { c[0] |= 0x04; std::memcpy(c + 10, e.trig_r, 11); }
  if (ch_trig_l) { c[0] |= 0x08; std::memcpy(c + 21, e.trig_l, 11); }
  if (ch_strength) {
    c[1] |= 0x40;
    c[36] = (BYTE)clampi((255 - e.trig_strength) * 8 / 256, 0, 7);
  }
  if (!g_have_last_eff) { c[38] |= 0x02; c[41] = 0x02; }  // end start-up anim
  if (ch_light) {
    c[1] |= 0x04;
    c[44] = e.rgb[0]; c[45] = e.rgb[1]; c[46] = e.rgb[2];
  }
  if (release_light) c[1] |= 0x08;      // light bar back to the controller
  if (ch_player) { c[1] |= 0x10; c[43] = (BYTE)(e.player_mask & 0x1F); }
  if (ch_mic) { c[1] |= 0x01; c[8] = (BYTE)clampi(e.mic_led, 0, 2); }
  if (!ds_write_common(c)) {
    g_cnt_write_fails++;
    ds_log("output: write failed error=%lu report=%u bytes, controller gone",
           GetLastError(), g_ds.out_len);
    return false;
  }
  g_cnt_writes++;
  g_last_eff = e;
  g_have_last_eff = true;
  g_last_write = now;
  if (full) { g_last_full = now; g_force_full = false; }
  if (Cfg.verbose)
    ds_log("output: rumble=%d/%d trigL=%02X trigR=%02X strength=%d "
           "light=%d player=0x%02X mic=%d full=%d",
           e.rumble_l, e.rumble_r, e.trig_l[0], e.trig_r[0],
           e.trig_strength, e.lightbar_claimed ? 1 : 0, e.player_mask,
           e.mic_led, full ? 1 : 0);
  return true;
}

// Controller back to itself: no rumble, triggers off, its own lights.
void send_reset(const char* why) {
  if (!g_ds.h) return;
  BYTE c[47] = {};
  c[0] = 0x02 | 0x01 | 0x04 | 0x08;
  fh4ds::trigger_off(c + 10);
  fh4ds::trigger_off(c + 21);
  c[1] = 0x08 | 0x01;
  if (ds_write_common(c)) {
    g_cnt_writes++;
    ds_log("output: reset report sent (%s)", why);
  } else {
    g_cnt_write_fails++;
    ds_log("output: reset report failed error=%lu (%s)", GetLastError(), why);
  }
  g_have_last_eff = false;
  g_force_full = true;
  g_rumble_suppress_logged = false;
}

// ---- input handling ---------------------------------------------------------------
uint32_t g_prev_buttons = 0;
struct Swipe { bool active = false; int ox = 0, oy = 0; } g_swipe;

void handle_input(const ParsedInput& p, bool edge, bool bt) {
  const ULONGLONG now = GetTickCount64();
  {
    LockEx lk(&g_state_lock);
    g_ds_parsed = p;
    FH4DualSenseState& s = g_ds_state;
    s.size = sizeof s;
    s.seq++;
    s.present = 1;
    s.bluetooth = bt ? 1 : 0;
    s.edge = edge ? 1 : 0;
    s.full_report = p.full ? 1 : 0;
    s.buttons = p.buttons;
    s.lx = p.lx; s.ly = p.ly; s.rx = p.rx; s.ry = p.ry;
    s.l2 = p.l2; s.r2 = p.r2;
    for (int i = 0; i < 3; ++i) {
      s.gyro_dps[i] = p.gyro_dps[i];
      s.accel_g[i] = p.accel_g[i];
    }
    s.sensor_timestamp = p.sensor_timestamp;
    for (int i = 0; i < 2; ++i) {
      s.touch[i].active = p.touch[i].active ? 1 : 0;
      s.touch[i].id = p.touch[i].id;
      s.touch[i].x = p.touch[i].x;
      s.touch[i].y = p.touch[i].y;
    }
    s.battery = p.battery;
    s.charging = p.charging ? 1 : 0;
    s.tick_ms = now;
  }
  g_cnt_reports++;
  if (fh4ds::deliberate(p) && game_in_front()) g_ds_tick = now | 1;
  // Mute button toggles gyro steering (only when the config enables it).
  const bool mute = (p.buttons & fh4ds::BTN_MUTE) != 0;
  const bool mute_was = (g_prev_buttons & fh4ds::BTN_MUTE) != 0;
  if (mute && !mute_was && Cfg.gyro_steering) {
    g_gyro_on = !g_gyro_on.load();
    ds_log("gyro steering %s (mute button)", g_gyro_on.load() ? "on" : "off");
    fire_event(FH4_PAD_EVENT_GYRO_TOGGLED, 1, p.buttons);
  }
  // Gyro steering value: smoothed accel tilt. EXPERIMENTAL axis/sign,
  // a probe gate (docs/anchors-dualsense-parity.md); default off.
  if (g_gyro_on.load() && p.full) {
    float tilt = std::atan2(p.accel_g[0], p.accel_g[1]) / 0.7f;
    tilt = clampf(tilt, -1.0f, 1.0f);
    g_gyro_lx = g_gyro_lx.load() * 0.8f + tilt * 0.2f;
  } else if (!g_gyro_on.load()) {
    g_gyro_lx = 0.0f;
  }
  // Touchpad swipe -> D-pad pulse (120 ms), repeatable per swipe leg.
  if (Cfg.touchpad_swipe && p.full) {
    const auto& t = p.touch[0];
    if (t.active && !g_swipe.active) {
      g_swipe = {true, t.x, t.y};
    } else if (t.active && g_swipe.active) {
      const int dx = t.x - g_swipe.ox, dy = t.y - g_swipe.oy;
      unsigned btn = 0;
      if (dx > 250) btn = fh4ds::X_DPAD_RIGHT;
      else if (dx < -250) btn = fh4ds::X_DPAD_LEFT;
      else if (dy > 180) btn = fh4ds::X_DPAD_DOWN;
      else if (dy < -180) btn = fh4ds::X_DPAD_UP;
      if (btn) {
        g_swipe_buttons = btn;
        g_swipe_until = now + 120;
        g_swipe.ox = t.x;
        g_swipe.oy = t.y;
        if (game_in_front()) g_ds_tick = now | 1;
        if (Cfg.verbose) ds_log("touchpad swipe -> dpad 0x%04X", btn);
      }
    } else {
      g_swipe.active = false;
    }
  }
  g_prev_buttons = p.buttons;
}

void clear_ds_state() {
  LockEx lk(&g_state_lock);
  unsigned seq = g_ds_state.seq;
  g_ds_state = FH4DualSenseState{};
  g_ds_state.size = sizeof(FH4DualSenseState);
  g_ds_state.seq = seq;
  g_ds_state.battery = -1;
  g_ds_parsed = ParsedInput{};
  g_prev_buttons = 0;
  g_swipe.active = false;
  g_gyro_lx = 0.0f;
}

// ---- device-in-use arbitration ------------------------------------------------------
// Real Xbox pads via XInputGetStateEx (xinput1_4 ordinal 100: not the
// shimmed 1_3 path, so the virtual DualSense never counts as Xbox).
typedef DWORD(WINAPI* GetStateExFn)(DWORD, void*);
GetStateExFn g_get_state_ex = nullptr;
bool g_xbox_watch_tried = false;

void xbox_watch() {
  if (!g_xbox_watch_tried) {
    g_xbox_watch_tried = true;
    if (HMODULE x = LoadLibraryExW(L"xinput1_4.dll", nullptr,
                                   LOAD_LIBRARY_SEARCH_SYSTEM32))
      g_get_state_ex = reinterpret_cast<GetStateExFn>(
          reinterpret_cast<void*>(GetProcAddress(x, MAKEINTRESOURCEA(100))));
    ds_log("arbitration: XInputGetStateEx %s",
           g_get_state_ex ? "available (xinput1_4 ordinal 100)"
                          : "unavailable, Xbox watch disabled");
  }
  if (!g_get_state_ex) return;
  static ULONGLONG rescan = 0;
  const ULONGLONG now = GetTickCount64();
  const bool scan = now - rescan > 2000;
  if (scan) rescan = now;
  for (DWORD i = 0; i < 4; ++i) {
    bool was_present;
    DWORD was_packet;
    {
      LockSh lk(&g_state_lock);
      was_present = g_xbox[i].present;
      was_packet = g_xbox[i].packet;
    }
    if (!was_present && !scan) continue;
    struct { DWORD packet; XINPUT_GAMEPAD pad; } st{};
    const bool present = g_get_state_ex(i, &st) == ERROR_SUCCESS;
    {
      LockEx lk(&g_state_lock);
      g_xbox[i].present = present;
      if (present) {
        g_xbox[i].packet = st.packet;
        g_xbox[i].pad = st.pad;
      }
    }
    if (!present || st.packet == was_packet || !game_in_front()) continue;
    const XINPUT_GAMEPAD& gp = st.pad;
    if ((gp.wButtons & 0xF3FF) || gp.bLeftTrigger > 64 ||
        gp.bRightTrigger > 64 || std::abs((int)gp.sThumbLX) > 20000 ||
        std::abs((int)gp.sThumbLY) > 20000 ||
        std::abs((int)gp.sThumbRX) > 20000 ||
        std::abs((int)gp.sThumbRY) > 20000)
      g_xbox_tick = now | 1;
  }
}

void kb_watch() {
  if (!game_in_front()) return;
  static POINT last{};
  static bool have = false;
  static const BYTE keys[] = {VK_SPACE, VK_RETURN, VK_ESCAPE, VK_TAB,
                              VK_BACK, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT,
                              VK_LSHIFT, VK_LCONTROL, VK_LBUTTON, VK_RBUTTON,
                              VK_MBUTTON};
  bool act = false;
  for (BYTE k : keys) act = act || (GetAsyncKeyState(k) & 0x8000);
  for (int k = 'A'; k <= 'Z' && !act; ++k)
    act = (GetAsyncKeyState(k) & 0x8000) != 0;
  POINT p;
  if (GetCursorPos(&p)) {
    if (have && (std::abs(p.x - last.x) > 6 || std::abs(p.y - last.y) > 6))
      act = true;
    last = p;
    have = true;
  }
  if (act) g_kb_tick = GetTickCount64() | 1;
}

// FH3 holds: the current device stays while used within 1.5 s and for at
// least 1 s after a switch; only then does the freshest other device
// take over. Nothing fresh = keep the last device (never flicker).
void arbitration_update() {
  static ULONGLONG switched = 0;
  const ULONGLONG now = GetTickCount64();
  const ULONGLONG t[3] = {g_xbox_tick.load(), g_ds_tick.load(),
                          g_kb_tick.load()};
  auto age = [&](ULONGLONG v) -> ULONGLONG {
    return !v ? ~0ull : (now >= v ? now - v : 0);
  };
  int cur = g_device_in_use.load();
  int want = cur;
  if (!(cur >= 0 && (age(t[cur]) < 1500 || now - switched < 1000))) {
    ULONGLONG best = ~0ull;
    for (int k = 0; k < 3; ++k)
      if (age(t[k]) < best && age(t[k]) < 1500) { best = age(t[k]); want = k; }
  }
  if (want != cur && want >= 0) {
    g_device_in_use = want;
    switched = now;
    ds_log("device in use: %s",
           want == 1 ? "DualSense" : want == 2 ? "keyboard and mouse"
                                               : "Xbox pad");
    fire_event(FH4_PAD_EVENT_DEVICE_IN_USE, want, 0);
    cur = want;
  }
  int look;
  if (cur == 1) look = 1;
  else if (cur == 2) look = 2;
  else if (cur == 0) look = Cfg.xinput_pad_icons ? 1 : 0;
  else look = g_ds_present.load() ? 1 : 0;  // nothing used yet
  if (look != g_icon_look.load()) {
    g_icon_look = look;
    ds_log("icon look: %s", look == 1 ? "PlayStation"
                            : look == 2 ? "keyboard" : "Xbox");
    apply_icon_look(look, "device change");
    fire_event(FH4_PAD_EVENT_LOOK_CHANGED, cur, 0);
  }
}

// ---- HD haptics ---------------------------------------------------------------------
// One render path for both streams: the mod callback fills the samples,
// the captured game rumble is mixed underneath as tones (heavy 45 Hz,
// light 160 Hz, cross-mixed 0.35, FH3 values), soft-limited.
struct ToneState {
  double ph[2] = {0, 0};
  double amp[2] = {0, 0};
};
float soft_limit(float x) {
  if (x > 3) return 1;
  if (x < -3) return -1;
  return x * (27 + x * x) / (27 + 9 * x * x);
}
void haptics_render(ToneState& ts, float* left, float* right, int frames,
                    int sample_rate) {
  std::fill(left, left + frames, 0.0f);
  std::fill(right, right + frames, 0.0f);
  if (!game_in_front()) { ts.amp[0] = ts.amp[1] = 0; return; }
  {
    LockSh lk(&g_cb_lock);  // held during the callback: F9 clear waits
    if (g_hap_cb) g_hap_cb(g_hap_user, left, right, frames, sample_rate);
  }
  float glo = 0, ghi = 0;
  int age = -1;
  if (game_rumble(&glo, &ghi, &age) && (age < 0 || age >= 500)) glo = ghi = 0;
  const double tau = 6.283185307179586;
  const double k = 1.0 - std::exp(-1.0 / (0.006 * sample_rate));
  const double step0 = tau * 45.0 / sample_rate;
  const double step1 = tau * 160.0 / sample_rate;
  for (int f = 0; f < frames; ++f) {
    ts.amp[0] += (clampf(glo, 0, 1) - ts.amp[0]) * k;
    ts.amp[1] += (clampf(ghi, 0, 1) - ts.amp[1]) * k;
    const double lo = std::sin(ts.ph[0]) * ts.amp[0];
    const double hi = std::sin(ts.ph[1]) * ts.amp[1];
    ts.ph[0] += step0;
    ts.ph[1] += step1;
    if (ts.ph[0] > tau) ts.ph[0] -= tau;
    if (ts.ph[1] > tau) ts.ph[1] -= tau;
    left[f] = soft_limit(left[f] + (float)(lo + 0.35 * hi));
    right[f] = soft_limit(right[f] + (float)(hi + 0.35 * lo));
  }
}

// Bluetooth: report 0x32 every 32 stereo frames at 3 kHz (10.67 ms).
DWORD WINAPI bt_haptics_thread(LPVOID arg) {
  const LONG gen = static_cast<LONG>(reinterpret_cast<intptr_t>(arg));
  timeBeginPeriod(1);
  {  // setup: no motor power reduction, haptics power-save/filter bits
    BYTE c[47] = {};
    c[1] = 0x02 | 0x20 | 0x40;
    c[9] = 0;
    c[36] = 0;
    ds_write_common(c);
    g_force_full = true;  // reassert claim trig-strength after setup
  }
  g_hap_running = true;
  g_hap_mode = 3;
  ds_log("haptics: HD over Bluetooth on (report 0x32, 3 kHz)");
  ToneState ts;
  BYTE rep[142];
  BYTE counter = 0;
  float l[32], r[32];
  int8_t li[32], ri[32];
  const double period_ms = 32.0 * 1000.0 / 3000.0;
  ULONGLONG next = GetTickCount64();
  int fails = 0;
  while (g_hap_gen.load() == gen && g_ds_present.load()) {
    const ULONGLONG now = GetTickCount64();
    if (now < next) {
      Sleep((DWORD)std::min<ULONGLONG>(next - now, 5));
      continue;
    }
    if (now - next > 100) next = now;  // fell behind: no catching up
    next += (ULONGLONG)period_ms;
    if (next <= now) next = now + 1;
    haptics_render(ts, l, r, 32, 3000);
    for (int i = 0; i < 32; ++i) {
      li[i] = (int8_t)clampi((int)std::lround(l[i] * 127.0f), -127, 127);
      ri[i] = (int8_t)clampi((int)std::lround(r[i] * 127.0f), -127, 127);
    }
    fh4ds::pack_bt_haptics(li, ri, counter++, rep);
    if (!ds_write_raw(rep, sizeof rep)) {
      if (++fails == 20) {
        ds_log("haptics: Bluetooth 0x32 reports not accepted (error %lu) -- "
               "motor emulation instead", GetLastError());
        g_hap_failed = true;
        break;
      }
    } else {
      fails = 0;
    }
  }
  g_hap_running = false;
  if (g_hap_gen.load() == gen)
    g_hap_mode = g_ds_present.load() ? 1 : 0;
  timeEndPeriod(1);
  ds_log("haptics: Bluetooth HD stopped, mode=%d", g_hap_mode.load());
  return 0;
}

// USB: the controller's WASAPI render endpoint, channels 3/4 (index
// 2/3) drive the left/right actuators, other channels zeroed.
const PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd,
     {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010,
                            {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

IMMDevice* find_endpoint(IMMDeviceEnumerator* en) {
  IMMDeviceCollection* col = nullptr;
  IMMDevice* dev = nullptr;
  UINT count = 0;
  if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
    return nullptr;
  col->GetCount(&count);
  for (UINT i = 0; i < count && !dev; ++i) {
    IMMDevice* d = nullptr;
    IPropertyStore* ps = nullptr;
    PROPVARIANT pv;
    if (FAILED(col->Item(i, &d))) continue;
    PropVariantInit(&pv);
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) &&
        SUCCEEDED(ps->GetValue(kFriendlyName, &pv)) && pv.vt == VT_LPWSTR &&
        (contains_ci(pv.pwszVal, L"DualSense") ||
         contains_ci(pv.pwszVal, L"Wireless Controller"))) {
      dev = d;
      d = nullptr;
    }
    PropVariantClear(&pv);
    if (ps) ps->Release();
    if (d) d->Release();
  }
  col->Release();
  return dev;
}

DWORD WINAPI usb_haptics_thread(LPVOID arg) {
  const LONG gen = static_cast<LONG>(reinterpret_cast<intptr_t>(arg));
  IMMDeviceEnumerator* en = nullptr;
  IMMDevice* dev = nullptr;
  IAudioClient* ac = nullptr;
  IAudioRenderClient* rc = nullptr;
  WAVEFORMATEX* wf = nullptr;
  HANDLE ev = nullptr;
  UINT frames = 0;
  float* side = nullptr;
  bool started = false;
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                              __uuidof(IMMDeviceEnumerator),
                              reinterpret_cast<void**>(&en)))) {
    ds_log("haptics: MMDeviceEnumerator failed -- motor emulation instead");
    g_hap_failed = true;
    goto done;
  }
  for (int tries = 0; tries < 16 && g_hap_gen.load() == gen &&
                      !(dev = find_endpoint(en)); ++tries)
    Sleep(500);
  if (!dev) {
    if (g_hap_gen.load() == gen) {
      ds_log("haptics: no DualSense audio endpoint -- motor emulation instead");
      g_hap_failed = true;
    }
    goto done;
  }
  if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void**>(&ac))) ||
      FAILED(ac->GetMixFormat(&wf))) {
    ds_log("haptics: audio client/mix format failed -- motor emulation instead");
    g_hap_failed = true;
    goto done;
  }
  if (wf->nChannels < 4) {
    ds_log("haptics: endpoint has %u channels, not 4 -- motor emulation instead",
           wf->nChannels);
    g_hap_failed = true;
    goto done;
  }
  {
    const bool is_float =
        wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
        (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(wf)->SubFormat,
                     kSubtypeFloat));
    const int bits = wf->wBitsPerSample;
    ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                              AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 100000, 0, wf,
                              nullptr)) ||
        FAILED(ac->SetEventHandle(ev)) ||
        FAILED(ac->GetBufferSize(&frames)) ||
        FAILED(ac->GetService(__uuidof(IAudioRenderClient),
                              reinterpret_cast<void**>(&rc))) ||
        FAILED(ac->Start())) {
      ds_log("haptics: audio stream did not start -- motor emulation instead");
      g_hap_failed = true;
      goto done;
    }
    started = true;
    g_hap_running = true;
    g_hap_mode = 2;
    ds_log("haptics: HD over USB on (%u channels, %lu Hz, %d-bit %s)",
           wf->nChannels, wf->nSamplesPerSec, bits,
           is_float ? "float" : "PCM");
    ToneState ts;
    side = static_cast<float*>(
        HeapAlloc(GetProcessHeap(), 0, sizeof(float) * 2 * (frames + 16)));
    while (side && g_hap_gen.load() == gen && g_ds_present.load()) {
      UINT pad = 0;
      BYTE* buf;
      if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
      if (FAILED(ac->GetCurrentPadding(&pad))) break;
      const UINT n = frames - pad;
      if (!n || FAILED(rc->GetBuffer(n, &buf))) continue;
      float* left = side;
      float* right = side + frames;
      haptics_render(ts, left, right, (int)n, (int)wf->nSamplesPerSec);
      for (UINT f = 0; f < n; ++f)
        for (int c = 0; c < wf->nChannels; ++c) {
          const float v = c == 2 ? left[f] : c == 3 ? right[f] : 0.0f;
          BYTE* p = buf + (size_t)f * wf->nBlockAlign +
                    (size_t)c * (bits / 8);
          if (is_float) *reinterpret_cast<float*>(p) = v;
          else if (bits == 16)
            *reinterpret_cast<SHORT*>(p) = (SHORT)(v * 32767);
          else if (bits == 24) {
            const int s = (int)(v * 8388607);
            p[0] = (BYTE)s; p[1] = (BYTE)(s >> 8); p[2] = (BYTE)(s >> 16);
          } else if (bits == 32)
            *reinterpret_cast<INT32*>(p) = (INT32)(v * 2147483647.0);
        }
      if (FAILED(rc->ReleaseBuffer(n, 0))) break;
    }
    ac->Stop();
  }
done:
  g_hap_running = false;
  if (g_hap_gen.load() == gen)
    g_hap_mode = g_ds_present.load() ? 1 : 0;
  if (started) ds_log("haptics: USB HD stopped, mode=%d", g_hap_mode.load());
  if (side) HeapFree(GetProcessHeap(), 0, side);
  if (rc) rc->Release();
  if (ac) ac->Release();
  if (wf) CoTaskMemFree(wf);
  if (dev) dev->Release();
  if (en) en->Release();
  if (ev) CloseHandle(ev);
  CoUninitialize();
  return 0;
}

// Stream lifecycle, driven from the DualSense thread each iteration:
// HD runs only with a device, a render callback and no failure latch.
void haptics_update() {
  bool want = false, have_cb = false;
  {
    LockSh lk(&g_cb_lock);
    have_cb = g_hap_cb != nullptr;
    want = g_ds_present.load() && have_cb && !g_hap_failed.load();
  }
  if (want && !g_hap_running.load()) {
    const LONG gen = ++g_hap_gen;
    // Mark running before spawn so the next iteration does not double-start;
    // the stream thread clears it on exit/failure.
    g_hap_running = true;
    HANDLE h = CreateThread(nullptr, 0,
                            g_ds_bluetooth.load() ? bt_haptics_thread
                                                  : usb_haptics_thread,
                            reinterpret_cast<void*>(static_cast<intptr_t>(gen)),
                            0, nullptr);
    if (h) CloseHandle(h);
    else {
      g_hap_running = false;
      g_hap_failed = true;
      ds_log("haptics: stream thread create failed error=%lu -- motor "
             "emulation instead", GetLastError());
    }
  } else if (!want && g_hap_running.load() &&
             (!g_ds_present.load() || g_hap_failed.load() || !have_cb)) {
    ++g_hap_gen;  // device gone / failed / callback cleared: stream exits
  }
  if (!g_ds_present.load()) g_hap_mode = 0;
  else if (!g_hap_running.load() && g_hap_mode.load() >= 2) g_hap_mode = 1;
  else if (g_ds_present.load() && g_hap_mode.load() == 0) g_hap_mode = 1;
}

// ---- XInput shim (InjectXInput=1 only) --------------------------------------------
// IAT data write, no code patching. Installed only if the game imports
// XINPUT1_3.dll by ordinals 2/3/4 at the dump-proven slots
// (0x8821590/0x8821588/0x8821580) and each slot still holds the system
// xinput1_3 proc for that ordinal; any mismatch logs expected vs actual
// and installs nothing.
typedef DWORD(WINAPI* XGetStateFn)(DWORD, XINPUT_STATE*);
typedef DWORD(WINAPI* XSetStateFn)(DWORD, XINPUT_VIBRATION*);
typedef DWORD(WINAPI* XGetCapsFn)(DWORD, DWORD, XINPUT_CAPABILITIES*);
XGetStateFn g_real_get_state = nullptr;
XSetStateFn g_real_set_state = nullptr;
XGetCapsFn g_real_get_caps = nullptr;
std::atomic<bool> g_shim_installed{false};

// Merged virtual pad for the shim / PadGetState. Buttons OR, triggers
// max, each axis the larger magnitude (DualSense mapped vs real pad).
void virtual_pad(XINPUT_GAMEPAD& gp, bool& ds_contributed) {
  gp = XINPUT_GAMEPAD{};
  ds_contributed = false;
  if (!g_ds_present.load()) return;
  ParsedInput p;
  {
    LockSh lk(&g_state_lock);
    p = g_ds_parsed;
  }
  ds_contributed = true;
  gp.wButtons = (WORD)fh4ds::to_xinput_buttons(p.buttons,
                                               Cfg.swap_cross_circle != 0);
  if (GetTickCount64() < g_swipe_until.load())
    gp.wButtons |= (WORD)g_swipe_buttons.load();
  gp.bLeftTrigger = p.l2;
  gp.bRightTrigger = p.r2;
  gp.sThumbLX = (SHORT)fh4ds::stick_axis(p.lx);
  gp.sThumbLY = (SHORT)clampi(-fh4ds::stick_axis(p.ly), -32768, 32767);
  gp.sThumbRX = (SHORT)fh4ds::stick_axis(p.rx);
  gp.sThumbRY = (SHORT)clampi(-fh4ds::stick_axis(p.ry), -32768, 32767);
  if (g_gyro_on.load()) {
    int gx = (int)(g_gyro_lx.load() * 32767.0f);
    if (std::abs(gx) > std::abs((int)gp.sThumbLX))
      gp.sThumbLX = (SHORT)clampi(gx, -32768, 32767);
  }
}
void merge_pad(XINPUT_GAMEPAD& dst, const XINPUT_GAMEPAD& src) {
  dst.wButtons |= src.wButtons;
  dst.bLeftTrigger = std::max(dst.bLeftTrigger, src.bLeftTrigger);
  dst.bRightTrigger = std::max(dst.bRightTrigger, src.bRightTrigger);
  auto axis = [](SHORT& d, SHORT s) {
    if (std::abs((int)s) > std::abs((int)d)) d = s;
  };
  axis(dst.sThumbLX, src.sThumbLX);
  axis(dst.sThumbLY, src.sThumbLY);
  axis(dst.sThumbRX, src.sThumbRX);
  axis(dst.sThumbRY, src.sThumbRY);
}

DWORD WINAPI shim_get_state(DWORD idx, XINPUT_STATE* state) {
  g_cnt_shim_get++;
  if (!state || !g_real_get_state) return ERROR_BAD_ARGUMENTS;
  DWORD r = g_real_get_state(idx, state);
  if ((int)idx != Cfg.virtual_slot || !g_ds_present.load()) return r;
  XINPUT_GAMEPAD virt;
  bool contributed = false;
  virtual_pad(virt, contributed);
  if (!contributed) return r;
  static SRWLOCK merge_lock = SRWLOCK_INIT;
  static XINPUT_GAMEPAD last{};
  static DWORD packet = 0;
  LockEx lk(&merge_lock);
  XINPUT_GAMEPAD merged = virt;
  if (r == ERROR_SUCCESS) merge_pad(merged, state->Gamepad);
  if (std::memcmp(&merged, &last, sizeof merged)) {
    last = merged;
    packet++;
  }
  state->Gamepad = merged;
  state->dwPacketNumber = packet;
  return ERROR_SUCCESS;
}
static std::atomic<unsigned long long> g_shim_nz[4]{}, g_shim_max[4]{};
static std::atomic<ULONGLONG> g_shim_nz_tick[4]{};
DWORD WINAPI shim_set_state(DWORD idx, XINPUT_VIBRATION* vib) {
  g_cnt_shim_set++;
  if (vib && idx < 4 && (vib->wLeftMotorSpeed || vib->wRightMotorSpeed)) {
    g_shim_nz[idx]++; g_shim_nz_tick[idx] = GetTickCount64();
    unsigned m = vib->wLeftMotorSpeed > vib->wRightMotorSpeed ? vib->wLeftMotorSpeed : vib->wRightMotorSpeed;
    unsigned long long cur = g_shim_max[idx].load();
    while (m > cur && !g_shim_max[idx].compare_exchange_weak(cur, m)) {}
  }
  if (vib) {
    g_game_rumble_l = vib->wLeftMotorSpeed / 65535.0f;
    g_game_rumble_r = vib->wRightMotorSpeed / 65535.0f;
    g_game_rumble_tick = GetTickCount64() | 1;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      ds_log("xinput shim: first game rumble captured slot=%lu left=%u "
             "right=%u", idx, vib->wLeftMotorSpeed, vib->wRightMotorSpeed);
  }
  DWORD r = g_real_set_state ? g_real_set_state(idx, vib)
                             : ERROR_DEVICE_NOT_CONNECTED;
  if (r != ERROR_SUCCESS && (int)idx == Cfg.virtual_slot &&
      g_ds_present.load())
    return ERROR_SUCCESS;  // virtual pad accepted it; game keeps sending
  return r;
}
DWORD WINAPI shim_get_caps(DWORD idx, DWORD flags, XINPUT_CAPABILITIES* caps) {
  g_cnt_shim_caps++;
  DWORD r = g_real_get_caps ? g_real_get_caps(idx, flags, caps)
                            : ERROR_DEVICE_NOT_CONNECTED;
  if (r == ERROR_SUCCESS || !caps || (int)idx != Cfg.virtual_slot ||
      !g_ds_present.load())
    return r;
  std::memset(caps, 0, sizeof *caps);
  caps->Type = XINPUT_DEVTYPE_GAMEPAD;
  caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
  caps->Flags = g_ds_bluetooth.load() ? XINPUT_CAPS_WIRELESS : 0;
  caps->Gamepad.wButtons = 0xF3FF;
  caps->Gamepad.bLeftTrigger = caps->Gamepad.bRightTrigger = 255;
  caps->Gamepad.sThumbLX = caps->Gamepad.sThumbLY = 32767;
  caps->Gamepad.sThumbRX = caps->Gamepad.sThumbRY = 32767;
  caps->Vibration.wLeftMotorSpeed = caps->Vibration.wRightMotorSpeed = 65535;
  return ERROR_SUCCESS;
}

void install_xinput_shim() {
  if (!Cfg.inject_xinput) {
    ds_log("xinput shim: InjectXInput=0, not installed (input delivery off, "
           "game rumble not captured)");
    return;
  }
  HMODULE sys = LoadLibraryExW(L"xinput1_3.dll", nullptr,
                               LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!sys) {
    ds_log("xinput shim: system xinput1_3.dll load failed error=%lu, "
           "nothing installed", GetLastError());
    return;
  }
  g_real_get_state = reinterpret_cast<XGetStateFn>(
      reinterpret_cast<void*>(GetProcAddress(sys, MAKEINTRESOURCEA(2))));
  g_real_set_state = reinterpret_cast<XSetStateFn>(
      reinterpret_cast<void*>(GetProcAddress(sys, MAKEINTRESOURCEA(3))));
  g_real_get_caps = reinterpret_cast<XGetCapsFn>(
      reinterpret_cast<void*>(GetProcAddress(sys, MAKEINTRESOURCEA(4))));
  if (!g_real_get_state || !g_real_set_state || !g_real_get_caps) {
    ds_log("xinput shim: system ordinals 2/3/4 resolve to %p/%p/%p, "
           "nothing installed", (void*)g_real_get_state,
           (void*)g_real_set_state, (void*)g_real_get_caps);
    return;
  }
  unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
  DWORD pe = *(DWORD*)(base + 0x3C);
  DWORD imp_rva = *(DWORD*)(base + pe + 24 + 112 + 8);
  if (!imp_rva) {
    ds_log("xinput shim: no import directory, nothing installed");
    return;
  }
  // Expected slots from the dump audit (docs/anchors-dualsense-parity.md).
  struct Expect { int ordinal; DWORD slot_rva; void* proc; void* shim;
                  const char* name; };
  Expect expect[3] = {
      {2, 0x8821590, (void*)g_real_get_state, (void*)shim_get_state,
       "XInputGetState"},
      {3, 0x8821588, (void*)g_real_set_state, (void*)shim_set_state,
       "XInputSetState"},
      {4, 0x8821580, (void*)g_real_get_caps, (void*)shim_get_caps,
       "XInputGetCapabilities"}};
  bool found_dll = false;
  for (unsigned char* desc = base + imp_rva; *(DWORD*)(desc + 12);
       desc += 20) {
    const char* name = (const char*)(base + *(DWORD*)(desc + 12));
    if (_stricmp(name, "XINPUT1_3.dll")) continue;
    found_dll = true;
    DWORD oft = *(DWORD*)desc;
    DWORD ft = *(DWORD*)(desc + 16);
    if (!oft || !ft) {
      ds_log("xinput shim: XINPUT1_3.dll thunk table missing OFT=0x%lX "
             "IAT=0x%lX, nothing installed", oft, ft);
      return;
    }
    ds_log("xinput shim: XINPUT1_3.dll import OFT=0x%lX IAT=0x%lX", oft, ft);
    // Verify every expected ordinal: present in the thunk table at the
    // expected slot, slot value == system proc. All or nothing.
    bool ok = true;
    for (auto& e : expect) {
      DWORD found_slot = 0;
      for (int i = 0;; ++i) {
        ULONGLONG thunk = *(ULONGLONG*)(base + oft + i * 8);
        if (!thunk) break;
        if ((thunk & 0x8000000000000000ull) &&
            (int)(thunk & 0xFFFF) == e.ordinal)
          found_slot = ft + i * 8;
      }
      void* actual = found_slot ? *(void**)(base + found_slot) : nullptr;
      ds_log("xinput shim: ordinal %d %s expected slot RVA 0x%lX proc %p, "
             "actual slot RVA 0x%lX value %p",
             e.ordinal, e.name, e.slot_rva, e.proc, found_slot, actual);
      if (found_slot != e.slot_rva || actual != e.proc) ok = false;
    }
    if (!ok) {
      ds_log("xinput shim: IAT does not match expected slots/ordinals, "
             "nothing installed");
      return;
    }
    for (auto& e : expect) {
      void** slot = (void**)(base + e.slot_rva);
      DWORD old = 0;
      if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        ds_log("xinput shim: VirtualProtect slot 0x%lX failed error=%lu, "
               "stopping (earlier slots may already be shimmed)",
               e.slot_rva, GetLastError());
        return;
      }
      InterlockedExchangePointer((void* volatile*)slot, e.shim);
      VirtualProtect(slot, 8, old, &old);
    }
    g_shim_installed = true;
    ds_log("xinput shim: installed on slots 0x8821590/0x8821588/0x8821580, "
           "virtual DualSense on XInput slot %d", Cfg.virtual_slot);
    return;
  }
  if (!found_dll)
    ds_log("xinput shim: XINPUT1_3.dll not in import directory, "
           "nothing installed");
}

// ---- commands ----------------------------------------------------------------------
std::string status_string() {
  char buf[1024];
  FH4DualSenseState s{};
  s.size = sizeof s;
  {
    LockSh lk(&g_state_lock);
    s = g_ds_state;
  }
  float gl = 0, gr = 0;
  int age = -1;
  game_rumble(&gl, &gr, &age);
  int claims;
  {
    LockEx lk(&g_claim_lock);
    claims = (int)g_claims.size();
  }
  _snprintf(buf, sizeof buf,
            "dualsense: enabled=%d present=%d bluetooth=%d edge=%d "
            "full=%d seq=%u battery=%d charging=%d buttons=0x%X "
            "l2=%d r2=%d device=%d look=%d gyro=%d haptics_mode=%d "
            "shim=%d virtual_slot=%d game_rumble=%.2f/%.2f age_ms=%d "
            "claims=%d reports=%llu writes=%llu write_fails=%llu "
            "reconnects=%llu claims_set=%llu claims_expired=%llu "
            "shim_calls=get:%llu set:%llu caps:%llu shim_nz=%llu/%llu/%llu/%llu shim_max=%llu shim_nz_age_ms=%lld",
            Cfg.enabled, s.present, s.bluetooth, s.edge, s.full_report, s.seq,
            s.battery, s.charging, s.buttons, s.l2, s.r2,
            g_device_in_use.load(), g_icon_look.load(),
            g_gyro_on.load() ? 1 : 0, g_hap_mode.load(),
            g_shim_installed.load() ? 1 : 0, Cfg.virtual_slot, gl, gr, age,
            claims, g_cnt_reports.load(), g_cnt_writes.load(),
            g_cnt_write_fails.load(), g_cnt_reconnects.load(),
            g_cnt_claims.load(), g_cnt_claims_expired.load(),
            g_cnt_shim_get.load(), g_cnt_shim_set.load(),
            g_cnt_shim_caps.load(), g_shim_nz[0].load(), g_shim_nz[1].load(),
            g_shim_nz[2].load(), g_shim_nz[3].load(),
            g_shim_max[Cfg.virtual_slot>=0&&Cfg.virtual_slot<4?Cfg.virtual_slot:0].load(),
            (long long)(g_shim_nz_tick[Cfg.virtual_slot>=0&&Cfg.virtual_slot<4?Cfg.virtual_slot:0].load()
              ? (long long)(GetTickCount64()-g_shim_nz_tick[Cfg.virtual_slot>=0&&Cfg.virtual_slot<4?Cfg.virtual_slot:0].load()) : -1));
  return buf;
}
void cmd_status_ex(void*, const char*, const char*, char* reply,
                   unsigned reply_size) {
  std::string s = status_string();
  ds_log("status: %s", s.c_str());
  if (reply && reply_size) _snprintf(reply, reply_size, "%s", s.c_str());
}
void cmd_status_plain() { cmd_status_ex(nullptr, nullptr, nullptr, nullptr, 0); }
void cmd_test_ex(void*, const char*, const char*, char* reply,
                 unsigned reply_size) {
  if (!g_ds_present.load()) {
    ds_log("test: no DualSense present, nothing to pulse");
    if (reply && reply_size)
      _snprintf(reply, reply_size, "dualsense.test: no DualSense present");
    return;
  }
  FH4DualSenseOutput out{};
  out.size = sizeof out;
  out.fields = FH4_DS_FIELD_RUMBLE | FH4_DS_FIELD_TRIG_L |
               FH4_DS_FIELD_TRIG_R | FH4_DS_FIELD_LIGHTBAR |
               FH4_DS_FIELD_PLAYER | FH4_DS_FIELD_MIC_LED;
  out.priority = 100000;
  out.lease_ms = 1500;
  out.rumble_l = 160;
  out.rumble_r = 160;
  out.trig_l.mode = FH4_TRIG_VIBRATION;
  out.trig_r.mode = FH4_TRIG_VIBRATION;
  for (int i = 0; i < 10; ++i) out.trig_l.force[i] = out.trig_r.force[i] = 4;
  out.trig_l.freq = out.trig_r.freq = 30;
  out.rgb[0] = 0; out.rgb[1] = 90; out.rgb[2] = 255;
  out.player_mask = 0x1F;
  out.mic_led = 1;
  FH4PlatformDualSenseSetOutput("dualsense.test", &out);
  ds_log("test: 1.5 s pulse claim set (rumble/triggers/light/player/mic)");
  if (reply && reply_size)
    _snprintf(reply, reply_size, "dualsense.test: pulse sent, 1.5 s lease");
}
void cmd_test_plain() { cmd_test_ex(nullptr, nullptr, nullptr, nullptr, 0); }

// ---- DualSense thread ------------------------------------------------------------------
DWORD WINAPI dualsense_thread(LPVOID) {
  fh4_ds_stage("dualsense-thread-start");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  install_xinput_shim();
  ULONGLONG next_scan = 0, next_watch = 0, next_verbose = 0;
  bool reading = false, was_neutral = false, first_open = true;
  fh4_ds_stage("dualsense-hid-wait idle");
  for (;;) {
    Ds& d = g_ds;
    const ULONGLONG now = GetTickCount64();
    if (now >= next_watch) {
      next_watch = now + 50;
      xbox_watch();
      kb_watch();
      arbitration_update();
    }
    haptics_update();
    if (!d.h) {
      reading = false;
      if (now < next_scan) { Sleep(50); continue; }
      next_scan = now + 2000;
      if (!ds_open(d)) continue;
      g_ds_present = true;
      g_ds_bluetooth = d.bt;
      g_hap_failed = false;
      g_have_last_eff = false;
      g_force_full = true;
      was_neutral = false;
      if (!first_open) g_cnt_reconnects++;
      first_open = false;
      fh4_ds_stage("dualsense-controller-open idle");
      fire_event(FH4_PAD_EVENT_DS_CONNECTED, 1, 0);
      arbitration_update();
    }
    if (!reading) {
      ResetEvent(d.rd.hEvent);
      if (!ReadFile(d.h, d.in, d.in_len, nullptr, &d.rd) &&
          GetLastError() != ERROR_IO_PENDING) {
        ds_log("hid: gone (read error %lu)", GetLastError());
        goto disconnect;
      }
      reading = true;
    }
    if (WaitForSingleObject(d.rd.hEvent, 5) == WAIT_OBJECT_0) {
      DWORD got = 0;
      reading = false;
      if (!GetOverlappedResult(d.h, &d.rd, &got, FALSE)) {
        ds_log("hid: gone (read error %lu)", GetLastError());
        goto disconnect;
      }
      ParsedInput p;
      bool parsed = false;
      if (!d.bt && got >= 64 && d.in[0] == 0x01) {
        fh4ds::parse_body(d.in + 1, true, p);
        parsed = true;
      } else if (d.bt && got >= 78 && d.in[0] == 0x31) {
        fh4ds::parse_body(d.in + 2, true, p);
        parsed = true;
      } else if (d.bt && got >= 10 && d.in[0] == 0x01) {
        BYTE body[64];
        if (fh4ds::remap_bt_simple(d.in, got, body)) {
          fh4ds::parse_body(body, false, p);
          parsed = true;
        }
      }
      if (parsed) handle_input(p, d.edge, d.bt);
      else if (Cfg.verbose)
        ds_log("hid: unparsed report id=0x%02X len=%lu bt=%d", d.in[0], got,
               d.bt ? 1 : 0);
    }
    if (!game_in_front()) {
      if (!was_neutral) {
        send_reset("foreground lost");
        fh4_ds_stage("dualsense-neutral idle");
      }
      was_neutral = true;
      continue;
    }
    if (was_neutral) {
      was_neutral = false;
      g_force_full = true;
      fh4_ds_stage("dualsense-controller-open idle");
    }
    if (!send_output(false)) goto disconnect;
    if (Cfg.verbose && now >= next_verbose) {
      next_verbose = now + 1000;
      ds_log("verbose: %s", status_string().c_str());
    }
    continue;
  disconnect:
    ++g_hap_gen;
    g_hap_running = false;
    g_hap_mode = 0;
    g_ds_present = false;
    g_ds_bluetooth = false;
    clear_ds_state();
    ds_close(d);
    fh4_ds_stage("dualsense-hid-wait idle");
    fire_event(FH4_PAD_EVENT_DS_DISCONNECTED, 1, 0);
    arbitration_update();
    next_scan = GetTickCount64() + 2000;
  }
}

}  // namespace

// ---- platform entry points ---------------------------------------------------------------
FH4_DS_INTERNAL void fh4_ds_start(const wchar_t* mods_dir,
                                  const wchar_t* game_dir) {
  if (g_started.exchange(true)) return;
  g_mods_dir = mods_dir;
  g_game_dir = game_dir;
  // Known-build gate, same stamp/size the loader checks: on an unknown
  // build the platform disables mods, and DualSense support with them.
  unsigned char* base = (unsigned char*)GetModuleHandleW(nullptr);
  DWORD pe = *(DWORD*)(base + 0x3C);
  DWORD stamp = *(DWORD*)(base + pe + 8);
  DWORD size_image = *(DWORD*)(base + pe + 24 + 56);
  if (stamp != 0x655E0821 || size_image != 0x09B10E00) {
    ds_log("unknown game build stamp=0x%08lX size_image=0x%08lX, DualSense "
           "platform support disabled", stamp, size_image);
    return;
  }
  load_config();
  clear_ds_state();
  FH4PlatformRegisterCommandEx("dualsense", "status",
                               "DualSense platform status", cmd_status_ex,
                               nullptr);
  FH4PlatformRegisterCommandEx("dualsense", "test",
                               "1.5 s DualSense output pulse", cmd_test_ex,
                               nullptr);
  FH4PlatformRegisterCommand("dualsense.status", cmd_status_plain);
  FH4PlatformRegisterCommand("dualsense.test", cmd_test_plain);
  if (!Cfg.enabled) {
    ds_log("Enabled=0 in platform.ini [dualsense]: no HID scan, no shim, "
           "API reports absent (restart to change)");
    return;
  }
  HANDLE t = CreateThread(nullptr, 0, dualsense_thread, nullptr, 0, nullptr);
  if (t) {
    CloseHandle(t);
    ds_log("thread started from loader path; no DualSense = 2 s rescan only");
  } else {
    ds_log("thread create FAILED error=%lu, DualSense support off",
           GetLastError());
  }
}

FH4_DS_INTERNAL void fh4_ds_hot_reload(HMODULE* unloading,
                                       const wchar_t** dll_names, int count) {
  if (!count) return;
  auto in_unloading = [&](const void* p) {
    if (!p) return true;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return true;
    for (int i = 0; i < count; ++i)
      if ((HMODULE)mbi.AllocationBase == unloading[i]) return true;
    return false;
  };
  auto mod_matches = [&](const std::string& mod) {
    for (int i = 0; i < count; ++i) {
      std::wstring name = dll_names[i] ? dll_names[i] : L"";
      size_t dot = name.find_last_of(L'.');
      if (dot != std::wstring::npos) name.resize(dot);
      std::string narrow(name.begin(), name.end());
      if (_stricmp(mod.c_str(), narrow.c_str()) == 0) return true;
    }
    return false;
  };
  int claims = 0, events = 0, icons = 0;
  bool hap = false;
  {
    LockEx lk(&g_claim_lock);
    for (size_t i = 0; i < g_claims.size();)
      if (mod_matches(g_claims[i].mod)) {
        g_claims.erase(g_claims.begin() + i);
        claims++;
      } else ++i;
  }
  {
    LockEx lk(&g_cb_lock);  // waits for any in-flight callback to finish
    for (size_t i = 0; i < g_event_cbs.size();)
      if (in_unloading((const void*)g_event_cbs[i].cb) ||
          mod_matches(g_event_cbs[i].mod)) {
        g_event_cbs.erase(g_event_cbs.begin() + i);
        events++;
      } else ++i;
    if (g_hap_cb && (in_unloading((const void*)g_hap_cb) ||
                     mod_matches(g_hap_mod))) {
      g_hap_cb = nullptr;
      g_hap_user = nullptr;
      g_hap_mod.clear();
      hap = true;
      ++g_hap_gen;
    }
  }
  {
    LockEx lk(&g_icon_lock);
    for (size_t i = 0; i < g_icon_sets.size();)
      if (mod_matches(g_icon_sets[i].mod)) {
        g_icon_sets.erase(g_icon_sets.begin() + i);
        icons++;
      } else ++i;
  }
  if (icons) apply_icon_look(g_icon_look.load(), "hot reload");
  if (claims || events || icons || hap) {
    g_force_full = true;
    ds_log("hot reload: cleared claims=%d event-callbacks=%d icon-sets=%d "
           "haptics=%d from unloading mods", claims, events, icons, hap ? 1 : 0);
  }
}

// ---- mod API ------------------------------------------------------------------------------
extern "C" int FH4PlatformDualSenseApiVersion() {
  return 1;
}
extern "C" int FH4PlatformDualSenseGetState(
    FH4DualSenseState* out) {
  if (!out) return 0;
  if (out->size && out->size < sizeof(FH4DualSenseState)) return 0;
  LockSh lk(&g_state_lock);
  *out = g_ds_state;
  out->size = sizeof *out;
  return out->present;
}
extern "C" int FH4PlatformPadGetState(FH4PadState* out) {
  if (!out) return 0;
  if (out->size && out->size < sizeof(FH4PadState)) return 0;
  *out = FH4PadState{};
  out->size = sizeof *out;
  out->source = -1;
  out->tick_ms = GetTickCount64();
  XINPUT_GAMEPAD merged{};
  bool any = false;
  int device = g_device_in_use.load();
  // Xbox snapshot (all slots merged for buttons/triggers; axes from the
  // first present slot unless the DualSense is the device in use).
  {
    LockSh lk(&g_state_lock);
    for (int i = 0; i < 4; ++i) {
      if (!g_xbox[i].present) continue;
      any = true;
      if (out->source < 0) out->source = 0;
      XINPUT_GAMEPAD gp = g_xbox[i].pad;
      if (device == 1) {  // DS axes win below; keep Xbox buttons/triggers
        gp.sThumbLX = gp.sThumbLY = gp.sThumbRX = gp.sThumbRY = 0;
      }
      merge_pad(merged, gp);
    }
  }
  if (g_ds_present.load()) {
    XINPUT_GAMEPAD virt;
    bool contributed = false;
    virtual_pad(virt, contributed);
    if (contributed) {
      any = true;
      if (device == 1 || out->source < 0) out->source = 1;
      if (device == 0) {  // Xbox axes win; keep DS buttons/triggers
        virt.sThumbLX = virt.sThumbLY = virt.sThumbRX = virt.sThumbRY = 0;
      }
      merge_pad(merged, virt);
    }
  }
  out->present = any ? 1 : 0;
  out->seq = (unsigned)g_cnt_reports.load();
  out->buttons = merged.wButtons;
  out->lx = merged.sThumbLX;
  out->ly = merged.sThumbLY;
  out->rx = merged.sThumbRX;
  out->ry = merged.sThumbRY;
  out->l2 = merged.bLeftTrigger;
  out->r2 = merged.bRightTrigger;
  return out->present;
}
extern "C" int FH4PlatformPadDeviceInUse() {
  return g_device_in_use.load();
}
extern "C" int FH4PlatformPadIconLook() {
  return g_icon_look.load();
}
extern "C" int FH4PlatformPadOnEvent(
    const char* mod, FH4PadEventFn cb, void* user) {
  if (!mod || !*mod) return 0;
  LockEx lk(&g_cb_lock);
  for (auto& e : g_event_cbs)
    if (e.mod == mod) {
      if (!cb) {
        g_event_cbs.erase(std::remove_if(g_event_cbs.begin(),
                                         g_event_cbs.end(),
                                         [&](const EventCb& x) {
                                           return x.mod == mod;
                                         }),
                          g_event_cbs.end());
        ds_log("event callback unregistered mod=%s", mod);
      } else {
        e.cb = cb;
        e.user = user;
        ds_log("event callback re-registered mod=%s", mod);
      }
      return 1;
    }
  if (!cb) return 1;
  if (g_event_cbs.size() >= 32) {
    ds_log("event callback REFUSED mod=%s: 32 registrants already", mod);
    return 0;
  }
  g_event_cbs.push_back({mod, cb, user});
  ds_log("event callback registered mod=%s total=%d", mod,
         (int)g_event_cbs.size());
  return 1;
}
extern "C" int FH4PlatformPadGameRumble(float* left,
                                                              float* right,
                                                              int* age_ms) {
  return game_rumble(left, right, age_ms) ? 1 : 0;
}
extern "C" int FH4PlatformDualSenseSetOutput(
    const char* mod, const FH4DualSenseOutput* out) {
  if (!mod || !*mod || !out) return 0;
  if (out->size && out->size < sizeof(FH4DualSenseOutput)) {
    ds_log("output claim REFUSED mod=%s: size=%u < %u", mod, out->size,
           (unsigned)sizeof(FH4DualSenseOutput));
    return 0;
  }
  const unsigned known = FH4_DS_FIELD_RUMBLE | FH4_DS_FIELD_TRIG_L |
                         FH4_DS_FIELD_TRIG_R | FH4_DS_FIELD_TRIG_STRENGTH |
                         FH4_DS_FIELD_LIGHTBAR | FH4_DS_FIELD_PLAYER |
                         FH4_DS_FIELD_MIC_LED;
  if (!out->fields || (out->fields & ~known)) {
    ds_log("output claim REFUSED mod=%s: fields=0x%X", mod, out->fields);
    return 0;
  }
  const ULONGLONG expiry =
      out->lease_ms > 0 ? GetTickCount64() + (ULONGLONG)out->lease_ms : 0;
  auto base = [&]() {
    FieldClaim c;
    c.mod = mod;
    c.priority = out->priority;
    c.expiry = expiry;
    return c;
  };
  if (out->fields & FH4_DS_FIELD_RUMBLE) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_RUMBLE;
    c.rumble_l = clampi(out->rumble_l, 0, 255);
    c.rumble_r = clampi(out->rumble_r, 0, 255);
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_TRIG_L) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_TRIG_L;
    fh4ds::trigger_encode(out->trig_l.mode, out->trig_l.force,
                          out->trig_l.freq, c.trig);
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_TRIG_R) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_TRIG_R;
    fh4ds::trigger_encode(out->trig_r.mode, out->trig_r.force,
                          out->trig_r.freq, c.trig);
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_TRIG_STRENGTH) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_TRIG_STRENGTH;
    c.trig_strength = clampi(out->trig_strength, 0, 255);
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_LIGHTBAR) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_LIGHTBAR;
    std::memcpy(c.rgb, out->rgb, 3);
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_PLAYER) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_PLAYER;
    c.player_mask = out->player_mask & 0x1F;
    claim_put(c);
  }
  if (out->fields & FH4_DS_FIELD_MIC_LED) {
    FieldClaim c = base();
    c.field = FH4_DS_FIELD_MIC_LED;
    c.mic_led = clampi(out->mic_led, 0, 2);
    claim_put(c);
  }
  g_cnt_claims++;
  if (Cfg.verbose)
    ds_log("output claim mod=%s fields=0x%02X priority=%d lease_ms=%d", mod,
           out->fields, out->priority, out->lease_ms);
  return 1;
}
extern "C" int FH4PlatformDualSenseClearOutput(
    const char* mod, unsigned fields) {
  if (!mod || !*mod) return 0;
  int removed = 0;
  {
    LockEx lk(&g_claim_lock);
    for (size_t i = 0; i < g_claims.size();)
      if (g_claims[i].mod == mod &&
          (!fields || (g_claims[i].field & fields))) {
        g_claims.erase(g_claims.begin() + i);
        removed++;
      } else ++i;
  }
  if (Cfg.verbose)
    ds_log("output claims cleared mod=%s fields=0x%02X removed=%d", mod,
           fields, removed);
  return 1;
}
extern "C" int FH4PlatformDualSenseSetTriggerRaw(
    const char* mod, int is_right, const unsigned char raw[11], int priority,
    int lease_ms) {
  if (!mod || !*mod || !raw) return 0;
  FieldClaim c;
  c.mod = mod;
  c.field = is_right ? FH4_DS_FIELD_TRIG_R : FH4_DS_FIELD_TRIG_L;
  c.priority = priority;
  c.expiry = lease_ms > 0 ? GetTickCount64() + (ULONGLONG)lease_ms : 0;
  std::memcpy(c.trig, raw, 11);
  claim_put(c);
  g_cnt_claims++;
  if (Cfg.verbose)
    ds_log("trigger raw claim mod=%s side=%s mode=0x%02X priority=%d "
           "lease_ms=%d", mod, is_right ? "R2" : "L2", raw[0], priority,
           lease_ms);
  return 1;
}
extern "C" int FH4PlatformDualSenseSetHaptics(
    const char* mod, FH4HapticsRenderFn cb, void* user) {
  if (!mod || !*mod) return 0;
  {
    LockEx lk(&g_cb_lock);
    if (!cb) {
      if (g_hap_mod == mod) {
        g_hap_cb = nullptr;
        g_hap_user = nullptr;
        g_hap_mod.clear();
        ++g_hap_gen;  // stop the stream; motor emulation resumes
        ds_log("haptics callback cleared mod=%s", mod);
      }
      return 1;
    }
    if (g_hap_cb && g_hap_mod != mod)
      ds_log("haptics callback taken over by %s from %s (single renderer)",
             mod, g_hap_mod.c_str());
    g_hap_cb = cb;
    g_hap_user = user;
    g_hap_mod = mod;
    g_hap_failed = false;  // re-register retries a failed stream
    ds_log("haptics callback registered mod=%s present=%d bluetooth=%d", mod,
           g_ds_present.load() ? 1 : 0, g_ds_bluetooth.load() ? 1 : 0);
  }
  return 1;
}
extern "C" int FH4PlatformDualSenseHapticsMode() {
  return g_hap_mode.load();
}
extern "C" int FH4PlatformRegisterIconSet(
    const char* mod, const char* name, int look, const FH4IconFile* files,
    int count) {
  if (!mod || !*mod || !name || !files || count < 1 || count > 256 ||
      look < 0 || look > 2) {
    ds_log("icon set REFUSED mod=%s name=%s look=%d count=%d",
           mod ? mod : "(null)", name ? name : "(null)", look, count);
    return 0;
  }
  IconSet set;
  set.mod = mod;
  set.name = name;
  set.look = look;
  size_t total = 0;
  for (int i = 0; i < count; ++i) {
    const FH4IconFile& f = files[i];
    if (!f.rel_path || !*f.rel_path || !f.data || !f.len ||
        std::strstr(f.rel_path, "..") || f.rel_path[0] == '\\' ||
        f.rel_path[0] == '/' || std::strchr(f.rel_path, ':')) {
      ds_log("icon set REFUSED mod=%s name=%s: bad file %d path=%s", mod,
             name, i, f.rel_path ? f.rel_path : "(null)");
      return 0;
    }
    total += f.len;
    if (total > 64u * 1024 * 1024) {
      ds_log("icon set REFUSED mod=%s name=%s: over 64 MB total", mod, name);
      return 0;
    }
    IconFileStored stored;
    stored.rel_path = f.rel_path;
    stored.data.assign((const uint8_t*)f.data,
                       (const uint8_t*)f.data + f.len);
    set.files.push_back(std::move(stored));
  }
  {
    LockEx lk(&g_icon_lock);
    for (auto& s : g_icon_sets)
      if (s.mod == mod && s.name == name && s.look == look) {
        s = set;
        ds_log("icon set re-registered mod=%s name=%s look=%d files=%d bytes=%zu",
               mod, name, look, count, total);
        goto apply;
      }
    g_icon_sets.push_back(set);
    ds_log("icon set registered mod=%s name=%s look=%d files=%d bytes=%zu",
           mod, name, look, count, total);
  }
apply:
  if (look == g_icon_look.load()) apply_icon_look(look, "registration");
  return 1;
}
