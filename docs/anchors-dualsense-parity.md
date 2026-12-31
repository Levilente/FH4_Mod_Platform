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
