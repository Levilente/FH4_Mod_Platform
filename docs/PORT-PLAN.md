# FH4 Mod Platform port — plan (2026-12-30)

Source: Levilente/FH3_ModPlatform v1.5.0 / API 18 (audited from GitHub).
Target: native PC Forza Horizon 4, frozen final build (Steam 1.478.564.0
lineage; Levente installs a non-UWP copy and points Muse at the folder).
FH3 platform targets the Xbox One build under Azimuth, which does not
support FH4, so this is a new game layer on the same platform brain.

## Carries over (game-independent)
- Mod loader, fh4-mods folder, enable/disable, load order
- API shape (register, log, settings rows, hotkeys, commands, interfaces)
- Hot reload, update checks, crash reports, sessions, save snapshots
- DualSense / non-XInput pad reading for mods

## Must be found again in FH4 (game layer)
1. Entry: proxy DLL the exe imports from its own folder
   (xinput1_3 proven by existing Steam FH4 mods; verify import list first)
2. Exe identification: PE timestamp / SizeOfImage / hash, fail safe on mismatch
3. File overrides: native mediapc (no mount mechanism needed, unlike FH3)
4. Database: in-memory CDatabase exec detour (FH6 EssentialMod route),
   NOT decrypted-gamedbRC file swap + external patcher
5. String tables: hashed-key add_string_key equivalent
6. MODS page: menu page class, tile wiring, stateflow/AVUI binding,
   FindProperty equivalent
7. Upgrade bridge: shop queries, part enum range, basket, commit/abandon,
   credits, per-car stage storage, shop preview, tuning rows
8. Sell Car, units rows, intro skip
9. Each existing mod's own hooks (Nitro, Airride, spacers, launch, tires)

## FIRST GOAL (Levente, 2026-12-30): capability parity 1:1 with FH3 platform
FH4 platform capabilities must match the current FH3 Mod Platform
(v1.5.0/API 18) one for one before individual mods (Airride etc.).
Capability checklist and FH4 status:
- [x] Entry in process (xinput1_3 proxy, ordinal exports, preload fix)
- [x] Mod loader: fh4-mods/*.dll, FH4ModInit, hello proven
- [ ] Exe identification + fail-safe on mismatch
- [ ] Enable/disable, load order, mod manifest/metadata
- [ ] API: register, log, settings rows, hotkeys, commands, inter-mod
      interfaces (same shape as FH3 API 18)
- [ ] Hot reload
- [ ] Update checks (GitHub), crash reports, sessions, save snapshots
- [ ] DualSense / non-XInput pad reading
- [ ] add_sql into live CDatabase (CDatabase IDENTIFIED 2026-12-30
      by hooktest 0.2.5: global RVA 0x7F7C7C0, vtable RVA 0x5560640,
      exec slot 9 RVA 0x3387480, sig (self,out,sql,r9); game SQL
      logged incl. Data_Car queries. First SQL per Levente: every
      car in autoshow = UPDATE Data_Car SET NotAvailableInAutoshow=0
      (783 cars, 288 hidden; gamedb decrypted offline, 262 tables,
      workspace/fh4-camera/gamedb_decrypted.slt). autoshow mod
      0.1.0 placed, awaiting test.)
- [ ] String-table key service (add_string_key equivalent)
- [ ] MODS page in game menu (tile, page, toggle/slider rows)
- [ ] Upgrade bridge (shop rows, basket, commit/abandon, credits,
      per-car stage storage, preview, tuning rows, removal repair)
- [ ] Sell Car
- [ ] Separate speed/power unit rows
- [ ] Intro skip
- [ ] offline_only flag + online gating
Then: port mods one by one (Airride first per Levente), add-on cars.

## Proof ladder (one variable at a time, log line proves each)
1. Proxy DLL loads, writes platform.log, loads a hello mod from fh4-mods
2. One harmless add_sql row lands in the live database and shows in game
3. MODS tile opens a page with one working toggle row
4. Upgrade bridge: one test upgrade buys, fits, persists per car, reverts
5. Sell Car + units, then port mods one by one

## Install inspected 2026-12-30 (D:\Games\Forza Horizon 4, launches)
- ForzaHorizon4.exe 159,507,456 bytes, files dated 2023-11-30 (Steam
  final-build lineage, 1.478.564.0 era); steam_api64.dll present.
- No version.dll / dinput8.dll / xinput1_3.dll in the root: proxy slot free.
- media layout as expected: UI.zip, stateflow.zip, Camera.zip, cars\
  (784 car zips), stripped\gamedbRC.slt (21.1 MB) + RC*.zip string
  tables, stripped\mediaoverride folder present, zipmanifest.xml.
- Exe is too big for the 50 MB device upload, so PE facts come from the
  probe itself: probe 0.1.0 (xinput1_3 proxy, forwards all calls incl.
  ordinals 100-103, read-only) logs exe timestamp/SizeOfImage/sections/
  import DLL names to fh4-mods\platform.log. Zip placed in the game
  folder 2026-12-30; Levente extracts the DLL, launches to the menu,
  exits, Muse reads the log. Source: workspace/fh4-modplatform/.

## Probe results 2026-12-30
- 0.1.0 failed: FH4 imports XInput by ordinal (2=GetState, 3=SetState,
  4=GetCapabilities, 5=Enable); named exports sat at 104+. Fixed 0.1.1.
- 0.1.1 hung at the legal screen; 0.1.2 (preload real System32
  xinput1_3 in the probe thread + first-call logging) did NOT hang.
  Log: exe timestamp 0x655E0821, SizeOfImage 0x09B10E00, entry RVA
  0x02C7717C, imports include XINPUT1_3/DINPUT8/dxgi/d3d12/libcef.
  No XInput calls arrived before the 0.1.1 hang point.
- Levente's order: finish the intro first, then platform 0.2.x, and the
  FIRST goal is proving the engine hook (if FH4 crashes on hooking like
  FH6, the rest is wasted effort).
- 0.2.0 platform (mod loader + hello mod) zip placed, superseded for
  testing by 0.2.1 = 0.2.0 + hooktest mod: FH6 CDatabase pattern scan,
  heap-vtable slot-9 detour count/forward/restore, .text page
  writable + identical-byte rewrite. No SQL, no data change.
- 0.2.1 mask bug caught pre-test (31-char mask, 29-byte pattern);
  0.2.2 fixed. Result 2026-12-30: platform loader + hello PASS
  (both mods loaded/init, XInputGetState/GetCapabilities forwarded),
  but CDatabase pattern matches=0 in FH4. The FH6 call-site shape
  does not exist verbatim in FH4.
- 0.2.3 hooktest placed: waits 15 s, .text writable/identical-rewrite
  at entry point, loose candidate scan (mov rcx,[global]; mov
  rax,[rcx]; call [rax+0x48] within 40 bytes) logging site/global/
  object/vtable/slot9 RVAs, plus gamedb/CDatabase/.slt string scan.
- 0.2.3 result 2026-12-30: STAGE-TEXT PASS (.text writable, identical
  rewrite at entry RVA 0x2C7717C, no crash). 53 loose candidates, 3
  distinct objects: global 0x7FE4E60 vt 0x554F890 slot9 0x330F9E0;
  global 0x80D8B10 vt 0x5CE7150 slot9 0x41E79E0; globals
  0x7F7C7C0/0x7F7CB80 same obj vt 0x5560640 slot9 0x3387480 (many
  sites clustered 0x272xxxx-0x278xxxx). SQL strings (Data_Car,
  List_UpgradeEngine) in .rdata, RTTI CDatabase@Database@@ in .data.
  Next: detour all 3 slot9s, count + log SQL arg, identify CDatabase.
- Camera port (2026-12-30): his FH6 CameraPhysics.xml (472 KB, 7
  cameras, speed-shake Speed layers) + CameraSettings.ini packaged
  as mediapc\Camera override (fh4-camera-fh6port.zip in game folder).
  FH4 media\Camera.zip entries are method-22 TFIT-encrypted, so the
  FH4 originals could not be diffed offline without keys; wholesale
  FH6 file test first, transplant-only fallback if it breaks.
  FH4 mediapc sits at game root, mirroring media zip paths.
- Encryption broken 2026-12-30 at Levente's suggestion (needed for
  all game files later anyway): workspace/tools/fh4decrypt.py ports
  the decrypt path of DVS-code/Forza-Crypto-Tool (Doliman100 TFIT
  tables in LegacyTfit.bin). FH4 Camera.zip entries decrypt with
  0 bad MACs, exact sizes. Works for method-22 zips generally;
  re-encrypt not ported yet (mediapc overrides avoid needing it).
- Camera v2: FH4 original CameraPhysics.xml (93/85 chase layers vs
  FH6 145/121) with the same 4+4 speed-shake layers retuned
  (lines 6/7/12/13, 101/102/107/108) + FH4 CameraSettings.ini with
  61 FH6 values ported on common keys, FH4-only keys kept.
  fh4-camera-fh6port-v2.zip in game folder, awaiting his feel test.
  Wholesale FH6 files worked but moved differently; dumpcam route
  abandoned as unnecessary.

## First inspection when the install folder is known
- ForzaHorizon4.exe: size, hash, PE timestamp, SizeOfImage, sections
- Import table: proxy DLL candidates, in load order
- RTTI strings present? (class names -> vtables, like FH3 notes)
- media layout: mediapc, stripped/gamedbRC.slt, UI/stateflow zips,
  string tables, CameraSettings.ini / CameraPhysics.xml
- CDatabase: signature-scan candidate from FH6 pattern, strings near SQL
- Anti-debug / integrity: community says basically none (unverified);
  first hook is a read-only log probe, never a blind patch

## Add-on car support (Levente's idea, 2026-12-30)
Goal: after the platform, add-on support in the loader plus a converter
pipeline that brings every car missing from FH4 in from the other
Horizons as a true add-on (own ordinal, own rows, autoshow/garage).

Why it is plausible:
- One engine family FH2-FH6; carbin is version-gated (FH4 v5, FH5 v6,
  FH6 v7; model records 16/18/21), and existing tools already batch-convert
  carbin/modelbin/lights/swatchbin across FH2/3/4/5/6.
- Precedent in reverse: Zephyr's packs put FH3/FH4 cars into FH2 as
  add-ons through Extra Options' load order.
- The platform already owns the two hard services: in-memory SQL and
  string-table keys, plus mediapc for the car zip.

Loader side (fh4-mods/cars/<pack>/):
- Manifest: media name, source game, display name keys, price, class
- Stable ordinal/ID registry in the platform (no collisions between packs,
  IDs kept when a pack is removed so saves can be repaired, like the FH3
  upgrade-removal repair)
- Generated SQL: full row graph for the car (Data_Car, body, engine,
  drivetrain, upgrades + menu rows, paints, wheels, audio mapping)
- Thumbnail, string keys, autoshow availability

Converter side (offline pipeline, source game folder in, pack out):
- Extract car zip, downgrade carbin/modelbin/swatchbin/materialbin to FH4
- Translate database rows across schema versions (drop/default new columns)
- Map engine audio to an FH4 event/donor, physicsdefinition + locators
- Difficulty by direction: FH1/2/3 -> FH4 easiest, FH5 -> FH4 medium
  (materialbin differences), FH6 -> FH4 hardest (newest formats)

Proof ladder:
1. Clone an existing FH4 car as a new ordinal add-on (same assets, new
   name/price): proves registration, garage, autoshow, save persistence
2. Replace FH4's S15 with FH6's properly remodelled S15 (Levente:
   every earlier Horizon had the wrong-geometry S15, FH6 finally has a
   real one). A replace keeps the ordinal/rows, so it isolates the
   FH6 -> FH4 asset downgrade (carbin/modelbin/swatchbin/material,
   physicsdefinition, locators, lights, upgrade part mapping) from
   registration. This is the first visible win and the pipeline's
   hardest-direction test in one.
3. One FH3-only car imported end to end
4. One FH5 car downgraded
5. Batch pipeline + manifest, then roster diff (which cars are missing)

Hard parts are not geometry: complete DB row graph, upgrade menu rows,
PI, thumbnails, engine audio, seat/driver position, damage, AI/traffic
eligibility, and save repair when a pack disappears.

Source inventory on Levente's PC (2026-12-30): FH2, FH3 and FH6 installed,
and all of Zephyr's car packs on the FH2 install. That gives:
- Zephyr packs as a structure reference: manifest/loadorder layout and a
  worked example of a complete add-on row graph (study the structure;
  the pipeline converts from Levente's own game installs, Zephyr's pack
  assets are not redistributed)
- FH3 as the easiest first source, FH2 cars, and FH6 as the hardest
  downgrade; FH1/FH5/FM sources are not installed yet
First inventory step once FH4 is on: list the Zephyr packs and each
install's car roster, diff against FH4's roster by media name.

## External models (BeamNG etc., Levente's idea 2026-12-30)
After the Horizon pipeline: cars that were never in Forza, sourced from
a BeamNG mod whose parts all open (separate door/hood/trunk meshes).
- BeamNG side is open formats: .dae mesh with named separate parts,
  materials JSON + DDS/PNG textures, jbeam for structure/powertrain.
- Forza side: Modelbin Creator imports OBJ/FBX and compiles modelbin
  targeting FH4, with material slot mapping and LOD configuration;
  Carbin Editor assembles parts/upgrade slots. So the route is
  DAE -> Blender cleanup -> FBX parts -> modelbin per part -> carbin
  on a donor skeleton -> add-on registration from the pipeline above.
- What must be authored, not converted: skeleton bone placement for
  doors/hood/trunk/steering (hinge pivots from the BeamNG part origins),
  LODs, collision/physicsdefinition, lights, AO, interior details,
  upgrade parts (stock-only first), engine audio donor, DB row graph
  from a donor car with the model's real specs.
- Opening parts in Forzavista/garage depends on bone names/animation
  pins matching what FH4 expects; unproven until the first car.
- Distribution needs the BeamNG author's permission; personal use first.

## Theoretical: FH6 map/traffic/races into FH4 (asked 2026-12-30)
Same ForzaTech family and versioned world formats (PVS shared
FH3-FH6, FH6 writes 0xa4; procedural pgeo FH4 v7 vs FH6 v13;
megatexture terrain is FH5/FH6-era; AI open-world containers shared
with version bumps). Whole-map port is a converter project far bigger
than cars: terrain, PVS downgrade, procedural placement, collision,
materials/shaders, streaming, seasons, minimap/GPS nav, traffic nav
and densities, race routes + event DB rows, spawns/houses/festival.
Realistic slices: FH6 props/buildings/vegetation as FH4 world
replacements, traffic car roster via the car pipeline, FH6-style race
formats recreated on the FH4 map. Not a planned goal, theory only.

## Boundaries
- Offline/single-player modding platform, same as FH3; offline_only flag
  and online gating carry over.
- No build handed over until the mechanism it claims is proven offline
  as far as possible; runtime claims wait for Levente's log.

## Status update 2026-12-31 — platform 5.1.5 (API version 2)

This section supersedes the checklist states above where they differ.
GitHub was last updated at 0.4.2 (ac081e5, 2026-12-30); this push
brings main to the full 5.1.5 source/docs.

### Hard rules learned
- **Never patch FH4 code bytes.** Changing them crashes the process
  before the patched code runs (code-integrity protection);
  identical-byte rewrites pass. All hooks are data-level: vtable,
  descriptor, registry, stateflow, mediapc XAML, in-memory SQL.
- Entry is the **dinput8** proxy with a foreground/CDatabase-gated
  loader. xinput1_3 mere presence froze startup; fixed-delay loading
  was a race. An intermittent legal-screen freeze still recurs
  rarely (Ctrl+Alt+Del workaround, cause unproven).
- Audit factory data for **all** cars/rows before building SQL;
  re-add functions one at a time after a breakage; the log must
  name the exact fault (heartbeat/watchdog/stage markers,
  exec/exec-gap logging — docs/logging.md).
- Everything that can be API is API, documented in docs/api.md and
  src/fh4_platform_api.h, once proven; platform and mods build on it.

### Proven in game
- Loader, exe identification + fail-safe, mods.ini
  enable/disable/load order, add_sql into live CDatabase
  (every car in autoshow).
- Wheel spacers 0.5 cm steps to 15 cm front+rear, visible/priced;
  extended ride height with FH6-style bump-stop fix (guarded
  adjustable rows only; Scirocco/Ferrari verified at max lowering).
  Both now the separate **FH4 Fitment+** DLL (4.6.0).
- **Sell Car** end to end (4.5.0): SELL CAR above REMOVE CAR FROM
  GARAGE (REMOVE stays), two selectable Yes/No rows with price,
  credits via the game setter, vanilla remove.
- **SkipIntro** (4.6.0, platform.ini, default off). SkipMainMenu
  failed and was removed at Levente's word (4.6.2).
- Own Mods page (5.0.3): registered AVUI type/scene 1000/behavior,
  own XAML + stateflow, INSTALLED MODS with one row per mod,
  name + version, On/Off; B exits via vanilla slot164. Not a
  stolen HUD/Settings/Extras page; Settings stays original.
  Entering a mod (A) crashed in 5.0.3 — that build is the kept-good
  rollback; its full source was placed in the game folder.

### Built offline, NOT yet proven in game (5.0.4–5.1.5)
- A-button submenu entry on the UI thread (5.0.4 root cause:
  view switch + Visibility raise from the poll thread read a null
  TLS UI context).
- All settings / Updates / About as real own views (5.0.5).
- API to 62 exports: RegisterEx, setting rows
  (OnOff/Slider/Choice/Link/Hotkey), commands, inter-mod
  interfaces, string registry, power-units conversion API, offline
  gating, upgrade-bridge display rows, sessions, WaitForMods,
  mediapc ownership, command pipe + fh4mod CLI, hook registry,
  needs-restart flow with native Restart now/later popup, hotkey
  modifiers.
- Real GitHub update checks, crash report files, hot reload
  registry cleanup.
- Two offline audit rounds on 5.1.3/5.1.4 found code-proven bugs
  (hot-reload SQL accumulation, selection index underflow, restart
  env marker killing Fitment+ after Restart Yes, mods.ini reset on
  unzip, Sell Car toggle desync, and more); fixed in 5.1.4/5.1.5.
  All builds BUILD_OK, exports verified against the header, XML
  parsed, version strings checked. In-game proof still owed.

### Known gaps
- Slider/choice rows render as the proven OnOff spinner on the
  Mods page; full range is API-side.
- No vanilla power-readout intercept (NumUnitConverter anchor),
  no game string-table insertion, no in-game online-flag anchor,
  no mouse-click selection sync.
- Spacer purchase/fit/persist/revert unconfirmed.
- ForceSolo/network-popup removal: stateflow override hung
  loading, removed; no safe route proven.
- Individual mods (Airride, NitroSystem, LetEmRoar, LiveryMod
  modelbin generation, LaunchControl, DualSense, AntiLag) have
  anchor research in docs/anchors-*.md and their own side chats;
  implementations are unstarted/unproven in FH4.
- Add-on car support + converter pipeline, FH6 S15 replace and
  BeamNG-sourced cars remain the follow-on after platform parity.
