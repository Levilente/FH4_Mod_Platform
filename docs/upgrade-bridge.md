# Upgrade bridge — NEW upgrade slots/types (5.1.9)

FH3-style `register_upgrade` for FH4: any mod can register any
number of brand-new upgrade types (cap 512 slots, 2–64 stages
each, stage 0 = stock). They appear in Garage > Upgrades under
the chosen area with the game's own list, prices and basket.
No vanilla PartEnum is reused.

## API

See `fh4_platform_api.h` (`FH4UpgradeDef`, `FH4UpgradeStage`):

```c
int  FH4PlatformRegisterUpgrade(const char* mod, const FH4UpgradeDef* def);
int  FH4PlatformUpgradeStage(int handle, int garage_id); // <=0 = active car
int  FH4PlatformUpgradeActiveGarage(void);
int  FH4PlatformUpgradePreviewStage(int handle);         // -1 for now
void FH4PlatformUpgradeImport(int handle, int garage_id, int ordinal,
                              int stage, unsigned owned_lo);
```

- `id` is the stable allocation identity (`"nitrosystem2.kit"`).
  Duplicate id from another mod is rejected and logged; the same
  mod re-registering (hot reload) replaces the def, keeps the
  slot, swaps callbacks.
- Area ids: 1 Engine, 2 Platform/Handling, 3 Drivetrain,
  4 Tires/Rims, 5 Aero/Appearance, 8 Conversion, 9 Motor.
- Icons are `GAME:\...swatchbin` paths or NULL for a vanilla
  default. Names/descriptions are literal text.
- `on_stage(user, garage_id, stage)` fires on the game thread
  when the fitted stage becomes known/changes — not for preview.
  `FH4PlatformUpgradePreviewStage` returns -1 until the shop
  cursor anchor is located (phase 2); do not fake preview.

## Id allocation (platform-owned, persisted)

`fh4-mods\platform-upgrades.ini` `[slots] id=slot`; allocation
is first-come and kept forever, so a removed mod's slot stays
reserved and re-enabling restores it.

- PartEnum = 47 + slot, UpgradeTypes id = 61 + slot,
  area-mapping id = 1000 + slot, display row id =
  1000 + slot*64 + stage.
- PartId = 11,000,000 + slot*1000 + stage. Small on purpose:
  vanilla List Ids max at 16,620,016, 6.0–10.0M is spacer
  territory, 10,000,001–16,620,015 is empty except one row, and
  huge PartIds are lost on save/load (5.1.8 spacer audit).

## Persistence

Fitted stage + owned stages live in the same ini, keyed by
garage id: `[car.<garage_id>] <id>=<fitted>,<owned_lo>,<owned_hi>`
(stage 0 always owned). The game save is never given a custom
garage column (no ALTER: unknown-column save/load behaviour is
unproven and no vanilla code would read it anyway).
`Profile0_Career_PurchasedParts` rows with enum ≥ 47 are
enum-agnostic and safe; they carry price paid into PartsValue
and sell price. Disabled ≠ gone: owned rows are never deleted
for a merely disabled mod.

## How it works underneath (audit, 2027-01-01)

- Descriptor array `0x7432570`: 45 entries, enum 0–44, stride
  0x20 (table name, garage column, secondary column, flags).
  Every accessor clamps enum to 44, so a custom enum resolved
  through vanilla helpers silently aliases to MotorParts.
- `View_UpgradeParts` is built per car by compiled UNION loops
  (Ordinal 0–11, WheelStyle 45, Engine 12–29, Drivetrain 30–33,
  CarBody 34–43, MotorParts 44). A new PartEnum with only DB
  rows produces zero view rows — pure-DB route is dead,
  proven offline. The bridge therefore appends one
  `UNION SELECT 47+slot, Id, Ordinal, IsStock, Level, NULL,
  Price, 0 FROM List_UpgradeMod WHERE Slot=<slot>` per slot in
  the CDatabase exec detour (the FH4 equivalent of FH3's
  sqlite prepare hook; no code bytes are patched).
- Shop list queries are enum-agnostic once view rows exist:
  type list joins `View_UpgradeTypes` (UpgradeTypes +
  UpgradeAreaForUpgradeType, HAVING stock+≥1 level), part list
  joins `Upgrades` display rows + PurchasedParts status.
- Part-set mapping `0x32AA790` sends enum 47+ to index -1,
  which aliases the WheelStyle slot if any unguarded setter
  call feeds it a custom enum. Purchase-all loop iterates
  enum 0–44 only. PI/stat record creation is per owner kind
  over vanilla enums only, so custom slots are exactly
  PI/mass/rating neutral — declared, not faked.
- Purchase/fit interception (v1): a PurchasedParts INSERT or a
  Career_Garage fitted UPDATE naming a custom PartId updates
  the ini and fires `on_stage`; both statements are forwarded
  unchanged and logged in full, so the first in-game test names
  the exact shop path (basket aliasing vs clean flow decides
  whether a setter-drop hook is needed, FH3-style).

## Known limits

- Basket behaviour with enum 47 is unproven in game (test
  ladder below). Credits: if vanilla does not charge, the
  platform must; the purchase INSERT log line shows
  `price_paid` to decide. No double-charge is assumed either way.
- Active-car/loaner distinction has no FH4 anchor yet;
  `UpgradeStage(handle, 0)` uses the last garage id seen in
  purchase/fit SQL and may report a fitted stage in a loaner.
- Online gating uses `AssumeOnline` (no proven in-game online
  flag anchor); custom stages must not apply online.
- Camera preset for a custom type falls back to the area
  default (name-built presets, unproven, low risk).

## Test ladder (one dummy slot, STOP conditions)

Dummy mod registers `platform.dummy`, area 2, stages
Stock / Dummy (100 CR), no effect, logs every callback.
Snapshot save + platform-upgrades.ini before each launch.

1. Offline: simulate view SQL + type/part list queries in
   sqlite against the decrypted DB. STOP if shapes differ.
2. Display: dummy type visible in Platform & Handling, Stock/
   Dummy rows with price 100, vanilla types unchanged, no crash
   entering/leaving garage twice and switching cars. Log shows
   every intercepted CREATE VIEW append.
3. Select/hover, back out, Abandon: no wheel-style change, no
   MotorParts change, tuning unchanged. STOP on any aliasing.
4. Purchase: exactly 100 CR charged once, PurchasedParts row
   (GarageId, 47, 11000001, 0, 100), PartsValue +100, ini
   fitted=1, `on_stage` once, list shows owned/fitted.
5. Persist: restart, stage still fitted, Stock/Dummy switching
   free, second car unaffected, sell price includes 30 CR.
6. Removal: disable dummy, launch — type absent, no crash;
   re-enable restores stage from ini.
7. Scale: 3 slots from 2 mods + one duplicate-id attempt —
   distinct enums, duplicate rejected in log. Only then real
   mods (Airride/NitroSystem shapes).

## 5.2.1 crash fix (2027-01-01, Airride+Nitro first test)

Engine list empty + B crash (rva 0x1FD4C44, null selection):
the exec-detour substring match `CREATE VIEW`+`View_UpgradeParts`
also matched `CREATE VIEW ...View_UpgradeTypes`, whose JOIN
mentions View_UpgradeParts, so part UNIONs were appended to the
types view and corrupted it. Log proof: two appends per rebuild.
Fix: match only `View_UpgradeParts AS` and reject any statement
mentioning View_UpgradeTypes. EverymanUpgradeDisplayOrder now
-1 (vanilla Engine pattern). CREATE VIEW statements now logged
EXEC-FULL. Unit-label, DualSense prep and header extern "C"
fixes from 5.2.0 are included in 5.2.1.
