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

## 5.2.2 purchase/fit/null-car fix (2027-01-01 test)

Log proof: no PurchasedParts INSERT, no charge; fitted UPDATE
`WheelStyle=11000003` (partset alias slot), ini fitted only via
that update. Vanilla PurchaseSinglePart clamps enum>44 to
MotorParts and price-looks-up List_UpgradeMotorParts by PartId
(0 rows = silent false); basket fit writes WheelStyle partset
slot + MotorParts column. FH3 solved the same class by
setter-drop, self-purchase, fitted-SQL no-op and repair_save;
FH4 cannot patch code (Arxan), so 5.2.2 does the exec-detour
equivalent: seed List_UpgradeMotorParts rows (price lookup
passes, vanilla charges + inserts PurchasedParts enum 47+ +
PartsValue), neutralize any `Col=<custom PartId>` assignment
in Career_Garage UPDATEs to `Col=Col` while recording fit in
ini/on_stage, ensure-owned PurchasedParts rows before shop
queries, rewrite shop fitted comparison to the ini fitted id
(no cross-slot talk), and repair already-poisoned saves on
first Career_Garage SQL (fitted columns custom -> CarId*1000
stock, MotorParts=-1, alias PurchasedParts enum<47 deleted,
legit enum>=47 kept). PI stays neutral (MotorParts seed
MassDiff 0, TorqueScale 1). Honest limit: in-memory partset
WheelStyle slot is still written by preview/basket code with
no vtable route found yet; DB is clean so exit/reload rebuilds
stock wheels, and shop display no longer reads that slot.
DualSense game state: FH4PlatformGetGameState /
dualsense.gamestate.v1, context+garage proven, telemetry -1
with valid_mask clear until player-car anchor proven.

## 5.2.4 owned/fitted display fix (2027-01-01 test)

Ini proved purchase recorded (car.1 nitro fitted=3 owned=9,
airride fitted=1 owned=3) and no null car after restart, but
shop showed neither owned nor fitted. Root cause: shop-query
trigger parsed the FIRST "PartEnum" occurrence; the query
mentions PartEnum (KeyPartEnum AS PartEnum, joins) before the
real "PartTable.PartEnum = 47", so parsing returned 0 and
ensure-owned + fitted-rewrite never ran. Fix: scan all
PartEnum/GarageId occurrences for a >=47 enum value, rewrite
only the "PartTable.PartId = <literal>" fitted CASE (never
basket IN-list literals), log every shop query with
enum/garage/fitted/owned, and fire on_stage once per
slot+garage+stage on shop confirm so mods apply the fitted
stage after restart.

Stock-stage addendum: the fitted literal in the shop query is
the vanilla WheelStyle partset id, not a custom PartId, so a
custom-only rewrite check never fired and even the stock stage
showed owned-but-not-installed, unlike untouched vanilla.
The rewrite now replaces any numeric fitted literal with the
ini fitted PartId (stage 0 = stock id) for custom enums.

## 5.2.5 fitted -1 / owned INSERT / active garage / tuning tab (2027-01-01)

Evidence (5.2.3 log, garage 11): enum47 fitted marker was -1
with rewrite=0 (the digit check missed the minus sign), enum48
marker 11000003 rewrote; no PurchasedParts INSERT ever landed
although ini car.11 had nitro fitted=3 owned=9, airride
fitted=1 owned=3; tuning Options getter fired once with
tab=-1 vm=0 because the Tuning property is never bound in
A_TuningOptions.xaml (Categories -> SelectedItem.Options,
obj = category object).

Fixes:
- Shop fitted rewrite accepts any signed literal (-1 included)
  and replaces it with the ini fitted PartId.
- Owned ensure: schema audit (gamedb_decrypted.slt,
  NewProfile_Career_PurchasedParts) shows five INT columns, no
  PK, no unique index, so plain INSERT duplicates if repeated
  and the old INSERT..SELECT..WHERE NOT EXISTS silently never
  landed. Now once per (garage, slot) per session: per owned
  stage DELETE the exact row, then plain INSERT VALUES, every
  exec return logged. Also queued on fit (DELETE+INSERT via
  AddSql, session guard invalidated) and run on shop query.
- Active garage is set from any Career_Garage WHERE Id=N /
  GarageId=N SQL in the exec detour (logged on change); when
  it first becomes known or changes, on_stage fires for every
  registered slot with its ini fitted stage.
- Tuning tab identity without the Tuning getter. Dump audit
  (fh4_image.bin): category type 0x7F40160 has exactly Title
  (desc 0x7F43670, obj+0x48) and Options (desc 0x7F436F0,
  obj+0x50); page type 0x7F40200 has Categories (desc
  0x7F438F0, page+0x3D8) and Tuning (page+0xDF8, unbound).
  The Categories getter is now hooked to capture the category
  collection; tab = index of the category object in it,
  cross-checked by Title literal text (literal +8 wchar_t*)
  and by slider/header titles inside the Options collection.
  Every distinct coll/obj/tab/garage is logged with all three
  signals, category titles are dumped in collection order,
  row presence is verified in the collection after add and
  re-inserted if absent (no blind latch). Unproven in game:
  collection inner array offset, kTunePages order vs the
  dumped category order, coll-add actually landing.

## 5.2.8 tuning rows: collection layout + localized titles (2027-01-01)

Evidence (5.2.7 log): Categories collection +0x10 vt-like,
+0x28/+0x30 static, no array found; Options getter title='',
idx=-1, content=-1 on every tab, so no row was ever inserted.

Dump audit (fh4_image.bin) root causes:
- Collection object is 0x50 bytes: vt +0, refcount +8, type
  descriptor +0x10 (the "vt-like" field), interface vtables
  +0x28/+0x30/+0x38/+0x40 (the "static" fields), inner list
  +0x48. Inner: array object +0x20, count +0x28, version
  +0x2C; array object: elements +0x20, capacity +0x28. There
  is no element array in the collection object itself, which
  is why the old offset scan found nothing. Add is main vt[9]
  Insert(count,item) (page ctor 0x1F8ACB0; Options iface Add
  at coll+0x28 vt[0] wraps the same Insert), remove is vt[13]
  RemoveAt(index); both raise CollectionChanged.
- Category/slider/header titles are localized converted
  strings, not literals: MakeLoc("Tuning",hash) -> convert
  0x3AACCF0 gives a 0x38 object (vt 0x5B9BBF8, text +0x20,
  length +0x28, source +0x30). Reading +8 (refcount) as a
  wchar_t* gave title=''. Literal objects (vt 0x5B58A18,
  buffer +8) passed to the slider/header ctor also got their
  buffer pointer incremented by the ctor refcount inc.
- Categories are constructed in page ctor 0x1F8ACB0 in
  TuningVM collection order VM+0x50..+0x90; TuningVM type
  0x7F403E0 properties name them Tires, Gearing, Alignment,
  AntiRollBars, Springs, Damping, Aero, Brakes, Differential
  (= kTunePages). Title hashes: a501f8fd, 0d42ea59,
  83ddad6b, 9630c994, bd88f4c0, 2d44fa39, aaca0683,
  1762734c, 2b26ae75.

Fix: enumerate collections via inner layout; tab = category
index in Categories, cross-checked by Options coll pointer
vs VM+0x50..+0x90 and captured category array (title/content
keywords locale-dependent, last resort); own slider/header
titles manufactured as converted strings (literal -> convert
0x3AACCF0); add via vt[9] Insert(count), remove via vt[13]
RemoveAt, presence verified by element scan, reentrancy
guard for CollectionChanged re-entering the Options getter.
Unproven in game until tested: row renders/selects, value
setter round-trip.

## 5.2.12 preview cursor + icon API (2027-01-01)
PreviewStage anchor (dump audit): UpgradeCarParts vt 0x5188D28
slot197 0x1FCBDC0 receives cursor row index on selection change
(SelectedItem handler 0x1FCBB90); dataset id column = PartId,
page+0x5B8 = PartEnum, collection page+0x3F0 dataset +0xB8,
dataset vt[21] GetInt / vt[42] RowCount. Platform hooks
197/176/177/178 with orig-RVA build guard (refuse on mismatch),
stores enum/partid/level, PreviewStage(handle) returns cursor
stage for enum 47+handle else -1, PreviewSerial increments per
cursor move, slot178 clears. Slot176/177/178 semantics logged
first build. Unproven in game until tested.
Icons: NULL = area default/stock/inherit (was engine icon for
every area), bare vanilla shorthand catalogue ("turbo_single",
"springs_dampers_3"), GAME:\ verbatim, file:<fh4-mods rel
.swatchbin> custom artwork copied via SetFile to mediapc
UI\Textures\Data_Bound\Upgrade_Parts\Custom\<id>_<stage>_Icon
.swatchbin with size/FNV log; PNG rejected loudly; duplicate
icon warning. Stock stage part-list icon is hard-forced vanilla
stock_Icon by shop SQL CASE. FH4 swatchbin format acceptance
(FH3 BC7/Durango tiling) unproven until Airride icon test.
