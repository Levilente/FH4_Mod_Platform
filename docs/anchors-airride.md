# FH4 Airride anchors — FH3 1:1 map, FH4 equivalents, missing platform APIs

Status: offline research only (2026-12-31). No platform code was changed, no build
was made, nothing was placed in the game folder. The platform chat owns 5.1.5
testing/push; this document only specifies what Airride needs from it.

Evidence labels used everywhere: **proven** (in-game log/test or shipped source),
**inferred** (static dump/database reading, not run), **unknown** (no anchor yet).
No address below is invented: FH3 addresses come from the shipped FH3 source,
FH4 addresses from RTTI/string xrefs in `~/workspace/fh4-dump/fh4_image.bin`
(memory image, file offset = RVA, dump base `0x7FF6D9950000` derived from the
known HUD page vtable slots 164/182), database facts from the decrypted
`~/workspace/fh4-camera/gamedb_decrypted.slt` (read-only queries, all cars).

## 1. FH3 Airride, exactly as shipped (1.0.1, proven)

Source: `github.com/Levilente/AirRide_FH3` is public; cloned to
`~/workspace/fh4-airride/fh3-source` (HEAD `02a914b`). Single file
`src/airride.cpp` (1266 lines) + icon headers. Nothing is missing; no access
is needed from Levente.

### 1.1 The purchasable upgrade

- Garage > Upgrades > Platform and Handling > **Airride**: two stages,
  Stock / Airride, via the platform upgrade bridge `register_upgrade`
  (`airride.cpp:1192`, area `2` = Platform and Handling, id `airride.kit`).
- Price **3000 CR** default (`Price` in `Airride.ini`), stage 0 free.
- Stored **per owned car** by the platform (fitted stage + owned stages per
  garage id, `platform-upgrades.ini`); switching back to an owned stage is
  free; uninstalling the DLL keeps the record (README, FH3 `docs/api.md:549`).
- Bridge parts use part enums **47+**, deliberately outside the game's own
  0–42 part set, so they never overwrite tuning values (FH3 `docs/api.md:629`).
- **Mass/PI: none.** The stage definition carries only name/description/
  price/icons — no mass field, no PI field. The kit is PI- and mass-neutral
  by construction (inferred from the struct, `docs/api.md:563`).
- Own icon handed to the game via platform `set_file` (swatchbin in
  `Upgrade_Parts\Custom\`), large picture is the vanilla Springs&Dampers one
  (`airride.cpp:1168`). `offline_only = 1` (`airride.cpp:1227`); FH3 has no
  online play, `playing_online` is always 0 (FH3 `docs/api.md:430`).

### 1.2 Tuning row (Drop)

- Tuning > Springs gets an **Airride | Drop (cm)** slider via platform
  `add_tuning_row` (`airride.cpp:1240`): **1–10 cm, 0.1 cm steps, 1 decimal**,
  help text naming the camber gain.
- Visible **only on cars that have the Airride fitted** (`row_visible`,
  `airride.cpp:175`).
- The mod owns the value: stored **per garage id** in `Airride.ini [Drop]`
  (`garage id = cm`), default **5 cm** for a car whose row was never touched
  (`DefaultDropCm`). It is not in the game's tune file.

### 1.3 Lowering / raising while driving

- Input: **hold L3** (left-stick click, XInput `0x0040`, any of 4 pads) for
  **1000 ms** (`HoldMs`), polled every 16 ms on its own thread, only while
  the game window is foreground (`airride.cpp:1130`). **No keyboard key.**
- Gate: speed **below 5.56 m/s (20 km/h)** (`StandstillMps`) and the HUD must
  be up (HUD controller ran within 600 ms — menu/photo mode rejects the
  request with a log line). Hold L3 again to raise; **above 5.56 m/s
  (`AutoRaiseMps`) it raises by itself**. Losing the kit (car switch to a
  loaner/AI/showcase car, stage 0) also auto-raises.
- Animation: progress 0→1 over **1.4 s** (`DurationSeconds`), smoothstep
  easing (ease in/out), `dt` clamped to 0.1 s per frame.
- Extra negative camber: **0.65° per cm** of drop (`CamberPerCm`, can be
  switched off), applied proportionally to the eased progress.
- Only the player's own car: platform `upgrade_stage(handle, 0)` is 0 in
  loaners/showcase/AI cars; a model-id cross-check (`upgrade_car_model`)
  guards the same thing in the mod (`airride.cpp:751`).

### 1.4 Default mode is visual-only (`Visual=1`, proven)

- Physics is untouched; only the picture moves. Hooks (all FH3 RVAs,
  `airride.cpp:1084`): body-matrix setter `game+0x21FF980`, tire/wheel/
  brake-part matrix call sites `game+0x1E717BA / 0x1E717D7 / 0x1E71B98 /
  0x1E71D04 / 0x1E71F25`.
- The body matrix Y is lowered by `drop × eased progress`; wheel/part
  matrices (built from the lowered body) are lifted back by the same amount
  and rotated for camber about the car's forward axis; the scratch matrix is
  restored after each call (`airride.cpp:918`, `part_detour`).
- Player-car identification inside the body setter is by proximity to the
  dynamics world position copied in the car's own update (horizontal
  distance² < 0.25 m², |dy| < 1.5 m) — reading the old Car after a car
  switch crashed 1.0.0, fixed in 1.0.1 (CHANGELOG).
- A 1 ms writer thread re-applies the offset to cached body matrices while
  lowered, because the game rewrites them every frame after `Car::Update`.

### 1.5 Physical mode (`Visual=0`, proven in FH3, not the default)

- Hooks `Car::Update` (`game+0x18B8D20`, once per frame per car, game
  thread) and the HUD controller (`game+0xB26690`, player Car at `+0x120`)
  to find the player's car (`airride.cpp:55`, `detour_car_update`).
- Car layout: physics spec at `Car+0x140`, dynamics interface at
  `Car+0x71E8` (= `CCarDynamics+0x4B0`), velocity at dynamics `+0x10`,
  model record at `Car+0x110` (`+0x30` = Data_Car id).
- Spec: front suspension def `spec+0x378`, rear `spec+0x420`
  (`MinRideHeight +0x10`, `MaxRideHeight +0x14`, metres); normalised tuning
  floats from `spec+0x6E80` (front ride `+0x6EC8`, rear `+0x6EF4`, camber
  `+0x6EB4/+0x6EE0`); camber range globals `game+0x4FA1BBC/0x4FA1BC0`
  (TuneCamberMin/Max, degrees).
- Lowering writes, at most every 33 ms (`StepMs`), either mode 0: shift
  Min+MaxRideHeight of both axles down by the eased drop, or mode 1: lower
  the normalised ride-height tuning value; camber tuning value is shifted
  by `CamberPerCm × drop / camber range`. After each write it calls
  **interface vtable slot 80** (offset `0x280`) to re-apply the spec to the
  live physics, the way the game's body loader does (`reapply`).
- Safety: effective drop is capped at the room above the game's own lowest
  ride height (tuning slider at 0) **+ 1.5 cm** (`BelowMinCm`), smaller
  axle wins; the physical drop is rounded to whole cm. If the game rebuilds
  the spec (values no longer match what was written) or the Car pointer
  changes, state is dropped and the car is back at normal height.
- Restore in motion: auto-raise above 20 km/h animates the same writes back
  to the captured base values, then forgets them. Nothing is persisted.

### 1.6 Garage preview (proven)

- While the upgrade list cursor is on the Airride stage
  (`upgrade_preview_stage` > 0, API 15), the showroom car is lowered by a
  **fixed 3.0 cm** (`g_preview_cm`, `airride.cpp:874` — hardcoded, not the
  car's Drop value, not in the ini), easing over 0.6 s, with matching
  camber; wheels lifted back like the driving visual mode. Back button
  (B/Esc) ends it until the list moves again (`upgrade_shop_serial`).
- Scope guard: only bodies above the world floor (y > −500) are lowered
  (`PreviewScope=1` default), because in the garage every drawn body is a
  candidate and only the shop car is on screen.

### 1.7 Garage / photo mode / online (FH3)

- Garage: preview only (above); L3 does nothing (HUD gate).
- Photo mode: a lowering request is rejected (HUD gate); if already lowered
  and photo mode opens, the visual offset stays applied because the body/
  wheel setters keep running (inferred from `visual_step` continuing).
- Online: none in FH3; the mod declares `offline_only` anyway.

## 2. FH4 equivalents — what exists today

### 2.1 Database (decrypted gamedb, all 783 cars, proven offline)

- `List_UpgradeSpringDamper`: 3064 rows, **all 783 Data_Car ordinals
  covered, exactly one `IsStock=1` row per car**, levels 0–5, 1–6 rows per
  car (96 cars have only the stock row; 537 reach level 5; 27 cars have a
  level gap). Stock level varies (195 cars stock at level 0, 14 at level 5).
  Prices: L1 700, L2 1350, L3/L4/L5 2050 CR; `MassDiff` −4.69…+0.40 kg.
  Columns: `Id, Ordinal, Level, ManufacturerID, MassDiff, DragScale,
  WindInstabilityScale, Price, IsStock, SuspensionDamageModDefID,
  TiresDamageModDefID, Front/RearSpringDamperPhysicsID, Steer*` (25 cols).
- `List_SpringDamperPhysics`: 6282 rows (6128 referenced by upgrade rows,
  154 unreferenced), every referenced front/rear id exists and its
  `Ordinal` matches the upgrade row. Columns include `DefRideHeight,
  MinRideHeight, MaxRideHeight, MaxCompressHeight, Def/Min/MaxSpringRate,
  dampers, BumpstopStiffness/Damping, BumpStopHeight, StaticCamber, Caster`
  (39 cols). Ride-height ranges: Def 0.032–1.07 m, Min 0.025–0.914,
  Max 0.04–1.07; **2236 rows are non-adjustable (Min ≥ Max)**, 18 have
  negative `BumpStopHeight`, 16 have `DefRideHeight ≤ 0.05`.
- Adjustability by level (both axles Min < Max): L0 3/195, L1 0/408,
  L2 2/516, **L3 678/678, L4 729/730, L5 537/537**. Only 234/783 stock
  setups are ride-height adjustable. Consequence: a tuning-value-based
  physical drop only works on cars with a level-3+ suspension fitted,
  unless Fitment+-style range widening is applied first (Fitment+ widens
  only already-adjustable rows: guard passes 4025 physics rows,
  `fitmentplus.cpp:68`, proven in game 4.3.9/4.5.0).
- Display/type wiring: Springs&Dampers is `UpgradeTypes.id=13`,
  `PartEnum=5`, area 2 (Platform and Handling, `UpgradeAreaForUpgradeType`
  row 22; also area 13), display rows `Upgrades` TypeId `'13'` levels 0–5
  with `springs_dampers_*` icons. `UpgradeTypes` has 48 rows, PartEnum
  0–46 (some enums duplicated), max type id 60. Garage fitted slot is the
  `Career_Garage.SpringDamper` column; purchases land in
  `Career_PurchasedParts (GarageId, PartEnum, PartId, ManufacturerId,
  PricePaid)`; tuning values are `Career_Garage.Tuning_front/rearRideHeight`
  and `Tuning_front/rearCamber` columns.
- Room check (why visual-first matters): on referenced physics rows,
  `DefRideHeight − MinRideHeight` is < 1 cm on 4196/6128 rows — most cars
  sit at/near their minimum already, so a physical 5 cm drop needs the
  FH3-style below-minimum allowance plus bump-stop handling, exactly the
  failure Fitment+ already hit and guarded against.

### 2.2 Platform API today (5.1.5, header `src/fh4_platform_api.h`)

Present and usable by an Airride mod DLL:

- `FH4PlatformAddSql` — live CDatabase exec (proven: autoshow, spacers,
  ride height). `FH4PlatformAddUpgrade` / `AddUpgradeDisplay` /
  `UpgradeOwnerCol` — row-insert helpers for the 45 `List_Upgrade*` tables
  (owner column for SpringDamper = `Ordinal`, verified offline against all
  45 tables, `docs/api.md` 5.0.9). **Spacer purchase/fit/persist is still
  unconfirmed in game** (`docs/api.md:274`, `:289`; memory topic agrees) —
  so the upgrade bridge is *display-proven, purchase-unproven*. This is the
  single most important open proof for Airride's shop row.
- `FH4PlatformHookVtable` / `HookVtableSlot` / `HookDescriptor` /
  `SwapDescriptor` — data-level hooking, no code patching (proven:
  CDatabase slot 9, Mods page descriptors, popup closure, HUD page slots
  176/182). Code-byte patching crashes (Arxan, proven) — every FH3 inline
  hook (`hook_function`, `hook_call`) needs a vtable/descriptor/data
  equivalent in FH4; there is no drop-in replacement.
- `FH4PlatformHotkey/Ex` — keyboard only, edge-triggered, foreground-gated.
  The platform poll thread already reads XInput slots 0–3 for Mods-page
  selection (`platform.cpp` poll_thread, 5.1.5), but **no controller-button
  API is exported** (no L3 hold, no button state).
- Setting rows (OnOff/Slider/Choice/Link/Hotkey) on the Mods page,
  settings.ini + arbitrary ini int access, `SetFile` mediapc ownership
  (icon route), `IsOnline` (AssumeOnline ini, no game flag anchor yet),
  credits get/add, popup confirm, own-page recipe, logging/stage standard.

Missing (no export in the header, confirmed by reading all 228 lines):

- **No `register_upgrade` equivalent**: no platform-owned upgrade type with
  per-car stage storage. `AddUpgrade` only inserts a row into an existing
  vanilla table/type.
- **No tuning-row API** (`add_tuning_row`): nothing adds a slider to
  Tuning > Springs. Setting rows live on the Mods page, not per car, and
  slider/choice rows still render as the OnOff spinner (`docs/api.md` 5.0.6).
- **No preview-stage API** (`upgrade_preview_stage`/`upgrade_shop_serial`).
- **No per-car state API**: no active garage id, no fitted-stage query, no
  driven-car model, no loaner/AI distinction (`upgrade_stage`,
  `upgrade_active_garage`, `upgrade_car_model` equivalents all absent).
- **No player-car / speed / HUD-state anchor** exported or documented;
  `docs/anchors-audio.md:54` and `anchors-livery-launch.md:45` list the
  player-car pointer chain as unknown. One candidate exists: part-level
  array at `car+0x7C58` indexed by part enum (backfire query caller
  `0x304872F`, inferred, index scaling unproven).
- **No float ini access** (int only) — Drop is a 0.1 cm float per car.

### 2.3 Dump anchors found for this document (inferred, static only)

RTTI type descriptors → complete-object-locators → vtables in the dump:

| Object | Vtable RVA | Note |
|---|---|---|
| `Car` | `0x54FED78` | ≥95 slots before non-text values; subobject vtables at +8/+16/+24/+96 |
| `CCarDynamics` | `0x5B666F8` | 20 slots |
| `CCarDynamics` interface subobject | `0x5B667A0` at dynamics **+0x560** (1376) | FH3 twin was dynamics+0x4B0; layout differs — **slot 80 here is a float getter (`0x3898070`, `movss [rcx+rdx*0x15E0+0x1B38]`), not a set-spec call**. Do not port FH3 slot numbers. |
| `CCarInGarage` | `0x52E2168` | garage car object candidate |
| `TuningViewModel` | `0x517DBF0` | tuning page viewmodel |
| `UpgradeCarParts` | `0x5188D28` | upgrade shop parts page (≥205 slots incl. bases) |

String xrefs (RIP-relative lea scan of `.text`):

- Tuning descriptor names `RideHeightFront` (`0x517DDF0`, lea `0x1FA2749`),
  `RideHeightRear` (`0x517DE00`, lea `0x1FA2859`), `CamberFront`
  (`0x517DD58`), `SpringsFront` (`0x517DDC0`) are registered as AVUI
  descriptors at `0x7F42E10` (RideHeightFront) and `0x7F42E90`
  (RideHeightRear, stride 0x80); their +0x20 function returns a sub-object
  at viewmodel `+0x108` / `+0x110` respectively (slider model objects, not
  raw floats — read from disassembly of `0x1F82990`).
- `TuneCamberMin/Max` name strings at `0x5544DC0/0x5544DD0` (same tuning
  constants table shape as FH3, values not located — the FH3 globals
  `0x4FA1BBC/C0` have no known FH4 twin yet).
- `List_UpgradeSpringDamper` name string `0x553CF20` in the upgrade-table
  name list (no direct lea xref — table names are reached through a data
  table, inferred).
- No `Airride`/`AirSuspension` strings; no `Car::Update` symbol (expected).

Not found / unknown: FH4 `Car::Update` equivalent function, HUD controller
equivalent, body-matrix setter, tire/wheel part setters, spec layout
(`Car+0x140` twin), suspension-def offsets inside the spec, set-spec
re-apply call, player-car global/chain, speed field, shop cursor/preview
state, tuning page row construction.

## 3. Equivalence table (FH3 mechanism → FH4 route)

| FH3 piece | FH4 equivalent today | State |
|---|---|---|
| `register_upgrade` kit (own type, per-car stage, 3000 CR, PI/mass-neutral) | Insert a row into vanilla `List_UpgradeSpringDamper` (type 13) as an extra level, **or** a new `UpgradeTypes` row (id 61, PartEnum 47) + area row + display rows + a `List_Upgrade*` table the game maps to that enum | Row insert: inferred (spacer display proven, purchase unproven). New type/enum: **unknown** whether the game enumerates PartEnum 47, which table it reads, and whether `Career_Garage`/`PurchasedParts` accept it (no garage column exists for it). Extra SpringDamper level is mutually exclusive with race/rally/drift suspension — **not 1:1** (kit would replace the suspension choice instead of coexisting). |
| Tuning > Springs Drop slider, per car, visible only with kit | Nothing. Mods-page setting row is global, not per car, renders as OnOff | **Missing platform API** (tuning row) |
| Per-car Drop storage (ini `[Drop]`) | Mod can write its own ini (float via Win32 directly) keyed by garage id — but garage id source is missing | Storage trivial; **key source missing** |
| L3 hold 1 s, XInput, foreground | Mod can poll XInput itself like FH3 did (no platform API needed); platform poll thread proves XInput slots 0–3 readable in-process | **Proven route**, mod-local |
| Speed gate 20 km/h + HUD-up gate | No speed field, no HUD-state anchor | **Unknown** |
| Visual lowering (body/wheel matrix setters) | No setter anchors; code patching crashes, so setters must be reached via vtable slots of the render objects or descriptor/data writes | **Unknown** — biggest single unknown |
| Physical lowering (spec write + slot-80 re-apply) | `Car`/`CCarDynamics` vtables located; spec layout and re-apply call unknown; slot numbers do not carry over | **Unknown** |
| Camber per cm | Visual: part of matrix rotation. Physical: `Tuning_front/rearCamber` columns + descriptor names exist; live write path unknown | Partial (data only) |
| Garage preview 3 cm on cursor hover | No preview-stage signal; `UpgradeCarParts` vtable located as a starting point | **Unknown** |
| Own-car only (loaner/AI/showcase excluded) | No active-garage/stage/model API | **Missing platform API** |
| Icon via `set_file` | `FH4PlatformSetFile` mediapc ownership | Proven mechanism; swatchbin format for FH4 unverified |
| `offline_only` | mods.ini `[offline]` + `IsOnline` (AssumeOnline) | Proven mechanism, game flag unknown |

## 4. Missing platform APIs to specify for the platform chat

In dependency order; Airride should consume these, not re-implement them:

1. **Upgrade bridge proof + registration.** First prove spacer (or any
   added row) purchase → fit → persist across restart → revert, with log
   lines naming price charged and garage slot written. Then decide the
   Airride shape: (a) new PartEnum 47 type if the game enumerates it
   (probe: insert type+area+display+rows, log whether the shop lists it and
   what `PurchasedParts`/`Career_Garage` do on buy), or (b) platform-owned
   stage storage like FH3 (platform intercepts the shop flow and keeps
   per-garage stage in its own ini). (b) is the 1:1 shape; (a) is cheaper
   if it works. Either way the API should look like FH3:
   `RegisterUpgrade(def) -> handle`, `UpgradeStage(handle, garage)`,
   `UpgradeActiveGarage()`, `UpgradeCarModel(garage)`.
2. **Tuning row API.** `AddTuningRow(key, label, help, min, max, step,
   decimals, get, set, visible)` on Tuning > Springs, after Ride Height,
   get/set on the UI thread, value owned by the mod per garage id.
   Starting anchors: `TuningViewModel` vt `0x517DBF0`, RideHeight
   descriptors `0x7F42E10/0x7F42E90` (slider sub-objects at VM +0x108/+0x110).
3. **Preview stage API.** `UpgradePreviewStage(handle)` (−1 when not
   hovered) + shop serial, or at minimum a hovered type/level signal from
   the upgrade shop. Starting anchor: `UpgradeCarParts` vt `0x5188D28`.
4. **Player-car service.** Driven Car pointer (or a per-frame callback on
   the game thread with the player's Car), speed in m/s, HUD-up/driving
   state, car-switch notification. This is shared with Nitro/Launch/
   AntiLag/DualSense — one anchor hunt, many consumers. Candidates:
   `Car` vt `0x54FED78` (find a per-frame virtual by slot census + logging
   probe), part-level array `car+0x7C58` (inferred).
5. **Controller button API.** Button state/hold events from the existing
   XInput poll (slots 0–3), foreground-gated, e.g.
   `FH4PlatformPadButton(mask, hold_ms, cb)`. (Airride can poll XInput
   itself as a fallback, exactly like FH3.)
6. **Float ini helpers** (`IniFloat/IniSetFloat`) for per-car values.

Explicitly not platform work: the lowering animation, camber math, ini
defaults, and the matrix/spec writes themselves belong to the Airride mod
once anchors 4 (and the setter/spec hunt below) exist.

## 5. Risks

- **Visual route may not exist without code patching.** FH3's default mode
  depends on intercepting body/wheel matrix setters. In FH4 those calls
  must be reachable through a vtable slot or descriptor/data write; if the
  setters are plain direct calls, visual mode is blocked and only the
  physical mode remains. This must be settled by dump analysis before any
  build is promised.
- **Physical mode on stock cars**: 549/783 stock setups are not
  ride-height adjustable and most physics rows sit <1 cm above minimum;
  pushing below minimum without bump-stop care already shook/vanished/
  crashed a car in Fitment+ testing (4.3.x). The FH3 cap (room + 1.5 cm)
  and Fitment+ guards are the starting point, not a guarantee.
- **New PartEnum risk**: enum 47 in the part set could overwrite tuning
  values (FH3's exact failure, `docs/api.md:629`) or corrupt the save if
  `PurchasedParts` persists a part the vanilla game cannot resolve on a
  platform-less launch. Save-repair behaviour must be part of the proof.
- **Online**: FH4 has online play; a visual/physical lowering that other
  players can see is a cheat-shaped feature. `offline_only` gating exists
  but the in-game online flag anchor does not (AssumeOnline ini only).
- **Interaction with Fitment+**: both widen/shift ride-height data;
  Airride's base capture must run after Fitment+ SQL and must not compound
  on hot reload (Fitment+ once-per-process guard is the pattern).
- **5.1.5 is unproven in game** (nothing from 5.0.4 on is proven yet);
  Airride work must not assume the Mods page/setting-row surface until the
  platform test lands.

## 6. Proof ladder (smallest testable step → full Airride)

Each step is one game launch at most, logging-first, read-only until the
step that writes. No step is a build promise; the platform chat sequences
them with its own work.

1. **Bridge purchase proof (platform).** Buy an existing added spacer row,
   fit it, restart, confirm it persisted, revert to stock.
   Log proof: price charged, `PurchasedParts`/`Career_Garage` slot value,
   stage after restart. *Decides: does `AddUpgrade` buy/fit/persist at all?*
2. **New-type probe (platform, logging + SQL only).** Insert
   `UpgradeTypes` id 61 / PartEnum 47 + area-2 mapping + display rows +
   per-ordinal rows cloned from stock SpringDamper; open
   Platform and Handling. Log proof: type listed or not, cursor behaviour,
   crash or clean. *Decides: route (a) vs platform-owned stage (b).*
3. **Player-car anchor probe (read-only).** Vtable-slot census on `Car`
   vt `0x54FED78` + logging hook on candidate per-frame slots; log `this`,
   dt-shaped argument, call rate, and whether `car+0x7C58` reads as part
   levels. *Decides: per-frame game-thread callback + driven-car identity.*
4. **Speed/HUD probe (read-only).** From the anchored Car, log candidate
   velocity fields while stationary/driving/in menus/photo mode.
   *Decides: 20 km/h gate + HUD gate equivalents.*
5. **Setter hunt (offline first).** In the dump, find who writes body/wheel
   render matrices (CarRenderModel RTTI cluster `0x7D92C85`+) and whether
   the write goes through a vtable slot. *Decides: visual mode possible
   without code patching, or physical-only.*
6. **Spec layout probe (read-only).** Dump candidate spec region from the
   anchored Car; match Min/MaxRideHeight floats against the fitted
   suspension's `List_SpringDamperPhysics` row for that ordinal.
   *Decides: spec offset + suspension-def offsets, or that the spec is
   elsewhere.*
7. **One-write physical test.** On one car with level-3+ suspension, shift
   Min/Max down 3 cm once, call the candidate re-apply, screenshot + log;
   restore on exit. *Decides: physical lowering route end to end.*
8. **Tuning row + preview (platform).** Drop slider on Tuning > Springs
   (visible only with kit), preview signal on hover; log get/set/hover.
9. **Full Airride mod.** L3 hold, easing, camber, auto-raise, per-car
   Drop, garage preview, offline gating — FH3 behaviour 1:1, on the APIs
   above. Log proof per FH3: request accepted/rejected with reason,
   lowering/raising/lowered lines, spec-intact checks.

## 7. Self-audit of this document

- Every FH4 RVA above was read from the dump in this session (RTTI COL →
  vtable, lea xref scan, one disassembled descriptor getter); none is
  copied from FH3 or guessed. Slot semantics are labelled unknown where
  only the vtable is known; the one slot checked (dynamics interface
  slot 80) is explicitly *not* the FH3 set-spec call.
- Database counts are from read-only queries over all 783 cars / 6282
  physics rows, not a test car. Fitment+ interaction numbers reuse its
  shipped guard SQL.
- Claims of "proven in game" are only those the platform docs/memory
  already record (autoshow SQL, spacers display + ride height, Sell Car,
  SkipIntro, Mods page opening); spacer purchase and everything 5.0.4+
  are stated unproven, matching `docs/api.md` 5.1.5.
- No build, package, or in-game result is promised. The two routes that
  could each kill the 1:1 shape (new PartEnum enumeration, visual setter
  reachability) are named as unknowns with the probe that decides them.
