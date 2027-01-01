# FH4 anchors: DualSense + remaining parity (static, 2026-12-30)

Dump: `fh4_image.bin`, RVA = offset. Data/vtable routes only; no code-byte patching.

## DualSense / input

- Imports: `XINPUT1_3.dll` (name RVA 0x881DFD2, imported by ordinal — proven earlier)
  and `DINPUT8.dll` (0x88184EA, `DirectInput8Create` name at 0x88184F8).
  The platform already enters via a dinput8 proxy, so input interception at the
  proxy/IAT level is available without touching game code.
- `controllerrumble.xml` string at 0x5362E94 — rumble is data-driven; a mediapc
  override of that file is a candidate route for feedback tuning (unproven merge).
- `VibrationType` at 0x554B1D4 (+ siblings 0x554B1EC..0x554B24D) — descriptor-style
  names, likely AVUI/settings properties; descriptor hook route applies.
- `ForceFeedback*` tuning keys cluster at 0x4FE47FF+ (e.g.
  `ForceFeedbackUndersteerMinimum`) — wheel FFB is config/data, readable/writable.
- RTTI: `GamepadWheelInputState@@` 0x7D6C1C4 — input state objects exist with
  vtables; per-frame input read via vtable hook or polling the state object.
- `Rumble` strings: 324 hits, mostly event/config names — feedback events are
  named, suggesting an event-driven rumble system a mod can observe at data level.
- Button icons: UI XAML in `fh4-ui/ui/Scenes/Anthem/` references prompt textures;
  mediapc texture override is the proven route family (camera/UI/stateflow merged).
  Exact prompt texture paths still to enumerate.

Unknowns: XInput call sites (ordinal imports, IAT slot RVAs to extract), the
rumble event dispatch object/vtable, Car update function (no `Car::Update`
string; `UpdateCar` hits are RTTI/data at 0x528ABA8, 0x7C1FC4C+), whether
controllerrumble.xml merges via mediapc, DualSense HID is platform-side (own
thread, no game anchor needed).

Route: platform reads DualSense itself (HID), feeds game via XInput/DirectInput
proxy layer, reads feedback from rumble events/state objects, drives adaptive
triggers/haptics from physics data reads. No inline hooks required.

## Remaining parity (platform-side, no game anchors needed)

- Hot reload: feasible in platform DLL — watch fh4-mods mtimes, unload/reload mod
  DLLs that export a shutdown entry (FH3 pattern). Risk: mods holding vtable/
  descriptor hooks must restore originals on unload; platform hook API already
  returns originals, so bookkeeping can enforce restore.
- Update checks: platform-side HTTP (WinHTTP available in process; platform can
  use its own). GitHub release check per registered mod; no game involvement.
- Sessions / save snapshots: platform-side file copies of profile/save folders
  with timestamps; `SaveGameSize` string 0x51E0EB0 hints save layout names, but
  snapshot logic needs only filesystem paths (to confirm on his PC).
- offline_only gating: `IsOnline*` strings (0x4E22528 IsOnlineLocation, 10 hits)
  and Online stateflow transitions exist; gate mods by reading online state via
  descriptor/data or stateflow presence. Exact online flag object still unknown;
  conservative default: offline_only mods disabled until flag proven.

## Platform DualSense support: implemented, experimental (offline only)

Implemented in `src/dualsense_platform.cpp` + `src/dualsense_core.h`
(API in `docs/api.md` DualSense section): platform-owned HID thread
(USB/BT/Edge), state/pad/device-in-use/icon-look API, per-field output
claims with priority+lease, HD haptics render callback (USB WASAPI
channels 3/4, Bluetooth 0x32) with honest motor-emulation fallback,
icon-set registration applied via `FH4PlatformSetFile`, XInput IAT shim
behind `InjectXInput=0` (default off), `dualsense.status` /
`dualsense.test` commands, F9 claim/callback clearing.

Proven offline only:

- Platform compiles and links (llvm-mingw, `-lsetupapi -lhid -lole32
  -lwinmm`); all 106 header API exports present in the DLL, internal
  `fh4_ds_*` symbols not exported; a probe mod TU compiles and links
  against the generated import library using every new API call.
- `tools/dualsense_selftest.cpp` host-compiles and passes: CRC32 check
  value + 0xA2 seed chaining, BT 0x31/0x32 packing layout + CRC, full
  and simple input parsing (buttons/hat/Edge bits/gyro/accel/timestamp/
  touch/battery), trigger zone encoding, XInput mapping + swap.
- Byte map reused from FH3 DualSense 1.5.2 source (output body, trigger
  zones, BT packing, WASAPI/BT haptics shapes, arbitration holds) and
  the dump-proven XInput IAT slots (ordinal 4/3/2 at
  0x8821580/0x8821588/0x8821590).

NOT proven — probe gates, in test order (one variable at a time,
rollback = previous platform zip; keep InjectXInput=0 until gate 4):

1. No-device regression: launch with no DualSense. Expect platform.log
   `dualsense: config ...`, `dualsense: hid: no DualSense connected --
   looking again every 2 seconds` once, Mods page/Sell Car/spacers
   unchanged, no new freeze. `dualsense.status` via command pipe shows
   present=0, haptics_mode=0.
2. USB DualSense present, InjectXInput=0: log `dualsense: hid:
   DualSense over USB ... firmware-update=....`; `dualsense.test`
   pulses rumble/triggers/light/player/mic for 1.5 s then returns to
   neutral; alt-tab sends one reset report and returning reasserts;
   unplug/replug logs disconnect/connect and the pad works again.
   Verify state via a probe mod or Verbose=1 status (buttons, L2/R2,
   battery, touch). Edge: verify paddle/Fn bit order on hardware.
3. Bluetooth: same as 2 over BT (full 0x31 reports; if the pad only
   sends simple reports, full=0 and battery=-1 in status — that itself
   is the finding). Verify gyro scale (audit value 1024 LSB/deg/s) and
   accel axes with a known rotation/tilt; verify gyro-steering axis
   and sign before anyone relies on GyroSteering=1.
4. XInput shim: set InjectXInput=1, restart. Log must show the three
   ordinal lines with actual slot/value matching expected, then
   `xinput shim: installed ...`. If any line mismatches, nothing was
   installed — send the log, do not force it. Then: DualSense drives
   menus/driving on VirtualSlot, real Xbox pad still works merged,
   game rumble appears in `dualsense.status` (game_rumble age small
   while driving) and on the DualSense motors. Any crash/freeze here
   = integrity covers the IAT; set InjectXInput=0 and report.
5. HD haptics: a mod registering a render callback (the DualSense mod)
   should flip haptics_mode to 2 (USB) or 3 (BT) in status; failure
   logs the exact stream step and mode stays 1 (motor emulation).
   Check for crackle/dropouts, BT 0x32 acceptance, USB endpoint choice
   when other audio devices exist.
6. Icons: register a PlayStation set, switch device in use; files land
   via set_file (log `dualsense: icons: look=1 ... applied N file(s)`).
   Whether already-loaded prompt textures change without restart is
   unknown; if not, the FH3 in-memory texture rewrite is the follow-up.
7. F9 hot reload with a DualSense mod loaded: claims/callbacks cleared
   (log line), pad returns to neutral, reloaded mod re-registers.

Known limits, stated plainly: keyboard-gamepad/mouse-look (FH3
platform features) are not in this implementation; game rumble capture
needs the shim; HD haptics needs a mod callback (no callback = motor
emulation of captured game rumble only); icon application is file-only;
gyro steering is an experimental accel tilt, default off.

## 5.2.4 telemetry + rumble route
Player dyn iface vt 0x5B64190 slot437 heartbeat captures obj (iface-0x560,
vptr 0x5B640E8 validated). GetGameState fills rpm (obj+0x6AC rad/s),
speed (obj+0x1880 m/s), gear (obj+0x100C 0=R/11=N), pedals/steering
(obj+0x1D70..), surface per wheel (wheel+0x1A1, stride 0x15E0),
collision from damage channels; valid_mask bits 1 context 2 rpm 4 speed
8 pedals 16 gear 32 surface 64 collision. Slip field unidentified,
stays -1. Fresh dyn (<500ms) => context=1 driving.
Rumble: no WGI in build; XInput SetState is only gamepad route,
DirectInput = wheel FFB/RawGameController. Shim status now reports
per-slot nonzero count/max/last-nonzero age to decide zero-keepalive
vs HD-suppression. HD mode zeroes motors: test Vibration=1 to isolate.
