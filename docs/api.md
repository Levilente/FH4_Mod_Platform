# FH4 Mod Platform API (5.1.8, API version 2)

Mods are DLLs in `fh4-mods/` exporting `FH4ModInit(const char* mods_dir)`.
Enable/disable and load order live in `fh4-mods/mods.ini` (`name=1/0`, file order = load order).
Settings live in `fh4-mods/settings.ini`. Every platform action logs to `fh4-mods/platform.log`.

## Services
- `FH4PlatformRegister(name, version)` — registry shown on the Mods page.
- `FH4PlatformLog(mod, msg)` — append to platform.log.
- `FH4PlatformSettingInt / SettingSetInt(mod, key, ...)` — settings.ini.
- `FH4PlatformHotkey(mod, vk, cb)` — edge-triggered, only while game foreground.
- `FH4PlatformAddSql(sql)` — queued SQL executed on the game thread against the live
  CDatabase. This is the upgrade bridge: insert rows into `List_Upgrade*` tables and the
  game's own upgrade UI lists, prices, purchases, fits and persists them.
  `fh4-mods/*.sql` files also run automatically at startup.

## Hooking (no code patching)
FH4 code bytes are integrity-protected; patching them crashes. The platform hooks at
data level instead, which runs mod code with the same arguments and call-through:
- `FH4PlatformHookVtable(obj, slot, fn)` — heap-copies the object's vtable, replaces one
  slot, returns the original. Proven: CDatabase exec slot 9.
- `FH4PlatformHookDescriptor(rva, is_setter, fn)` — replaces an AVUI property descriptor
  getter (+0x40) or setter (+0x48), returns the original. Proven: Mods toggle rows.
- `FH4PlatformCall(rva)` / `FH4PlatformGameBase()` — resolve game functions to call
  directly (e.g. delegate-command maker, transition-command maker).

UI is native: MODS tab and Mods tile in the pause menu (mediapc XAML), Mods page rows
backed by mods.ini, stateflow transitions for navigation. Settings page stays original.

## 4.0.0
- Platform DLL generates mediapc XAML/stateflow if missing (single drop-in).
- F9 hot reload for mods exporting `FH4ModShutdown`.
- `FH4PlatformAddUpgrade(...)` upgrade-row helper; proof row: front track
  spacing level 9 (+0.10, 1000 CR) for every car body.
- `FH4PlatformCheckUpdates()` — real since 5.0.7: GitHub
  `releases/latest` for the platform repo and every mod repo
  registered via `RegisterEx`, on a worker thread, results in
  `fh4-mods/updates.txt` + log (see 5.0.7 section below).
- `FH4PlatformSaveSnapshot()` copies mod config to fh4-mods/snapshots/<ts>.
- LiveryMod: PNGs in fh4-mods/liverymod become Livery_Decals SQL rows;
  matching .modelbin in mediapc/Livery/Decals still required.
- probe.dll: read-only Launch/AntiLag/DualSense anchor logging.


## 5.0.0: everything proven is API
Rule (Levente, 2026-12-31): anything in the platform that can be API is
API, documented here and in `fh4_platform_api.h`, and platform/mods are
built on it, like FH3. When a new mechanism is proven in game, it moves
into the API in the same build. Mods link the platform import library
(`tools/build.py` generates it from the header) instead of
GetProcAddress or raw game RVAs.

New in 5.0.0, all proven mechanisms with new callable surface:
- Identity: `FH4PlatformVersion/ApiVersion/ModsDir`.
- Ini: `FH4PlatformIniInt/IniSetInt(file, section, key, ...)` for any
  fh4-mods ini (settings.ini helpers remain).
- Hooking: `FH4PlatformHookVtableSlot(vt_rva, slot, fn)` static-vtable
  slot write; `FH4PlatformSwapDescriptor/RestoreDescriptor`;
  `FH4PlatformBoxInt/BoxBool` (BoxBool = game bool singletons
  0x564280/0x563F90, for bool-typed descriptor getters);
  `FH4PlatformRaiseProperty(ds, desc_rva)` (passes
  the +0x20 subobject; descriptor base crashes).
- Commands/transitions: `FH4PlatformBindCommand(desc_rva, handler)`,
  `FH4PlatformFindTransition(owner_type_rva, name)`,
  `FH4PlatformFireTransition(page, struct)`.
  **Early binding rule (4.9.1 EXTRAS UNAVAILABLE):** the pause page
  caches command objects at creation. Bindings installed at mod-load
  time (~24s gated loader) can miss that cache, the vanilla Extras
  command stays, and the getter is never called (log-proven). The
  platform therefore installs its Mods bindings from a DllMain-spawned
  thread and owns the Mods page logic as a service; modscommand.dll is
  a thin stub. `modscommand=0` in mods.ini still disables the page.
  **Descriptor-init rule (5.0.0 EXTRAS again):** binding at DllMain is
  too early the other way — the descriptor is still uninitialized
  (`orig_getter=0` in the log) and game static init overwrites the
  hijack. `FH4PlatformBindCommand` therefore queues the binding; a
  watchdog polls (no game calls) until the vanilla getter appears at
  desc+0x40, hijacks at that moment, and re-asserts if overwritten.
  Log proof: `bind command desc=... installed after Nms orig_getter=...`
  with a nonzero orig_getter, then `cmd getter` on tile click.
- Strings: `FH4PlatformMakeLiteral/MakeLoc/StringAddRef/StringRelease`.
- Popup: `FH4PlatformMakePopupItem(id, text)`,
  `FH4PlatformShowConfirmPopup(page, title, msg, yes_id, no_id, record)`
  (two selectable Yes/No rows; selection via closure invoke slot
  0x5045C00 slot 2 with your item ids).
- Career: `FH4PlatformCreditsGet/CreditsAdd(amount, reason)` (reason
  struct built correctly; bare string crashes), `FH4PlatformRecordInt`.
- Mediapc: `FH4PlatformWriteMediapc(rel_path, data, len)` write-if-differs.
- Own pages: declare in `fh4-mods/pages.txt`
  (`name|scene_id|behavior|type|transition|back`, scene > 453, max 4
  pages incl. Mods). Registration must beat stateflow parse, so the
  manifest is read early; `FH4PlatformDeclareOwnPage` from FH4ModInit
  is too late and only logs that. The mod ships its own mediapc XAML +
  stateflow entries; the platform registers behavior/type/scene/
  transitions with the proven recipe below, generalized in 5.0.0.
- Refactored onto the API: autoshow (AddSql, own detour deleted),
  fitmentplus/liverymod (direct calls), sellcar (popup item/confirm/
  credits/record/hook-slot), probe (GameBase), Mods page service
  (bind/transition/box/raise/swap/ini), fh4_log stage (direct call).
- Build: `tools/build.py [version]` compiles platform + mods, generates
  the import library from the header, verifies every header export
  exists in dinput8.dll, XML-parses shipped XAML/stateflow, packages
  the zip. No more hand-rolled build commands.

## Own page creation (proven 4.9.0, Mods page)
A new native page needs all of: own AVUI type, own scene id + descriptor,
own behavior, own stateflow state, own transitions, own XAML in mediapc.
Stealing a vanilla page (HUD/Extras) is not acceptable. Recipe, in order:

1. **Behavior, early.** Poll memory only (no game calls) until the behavior
   registry static is initialized (guard `0x80D2E30` < 0, head `[0x80D2E20]`
   non-null; calling getter `0x3FC82E0` early races MSVC static init and the
   game never starts). Register `UIPage<Name>` with `0x3FC87C0` on the static
   object `0x80D2E20`. Entry+0 must be a base-node
   `{next=0, base=GameStateBehavior entry 0x7E806E8, type_obj}` — stateflow
   parse creates behavior instances and is-a checks this list first; null
   means the behavior is silently dropped (invisible page, no prompts).
   Attach A/B objects immediately in the early registration, not after a
   later gate (parse may fall in between). B vtable copy is 18 slots; the
   factory wrap vtable is `0x52B7A90` (anything else crashes at parse).
   B factory replicates HUD `0x261C460` with your scene id and wraps your
   own entry, not the HUD entry.
2. **AVUI type.** Copy the HUD type (`0x7F0BB30`), rename, register with
   `0x3B64EB0(type, name, basetype, 0,0,0)`, then **re-run finalize**
   `0x3B73FF0(basetype)`: register zeroes the inheritance bitset/depth and
   the game's finalize pass already ran, so without this `IsAssignableFrom`
   rejects your type, the XAML loader nulls the root and `GetType(null)`
   crashes. Log bitset before (0/0) and after (nonzero) to prove it.
   Page vtable: heap copy of HUD vt `0x508C950`, slot 3 returns your type;
   refresh slots 176/182 from the static HUD vt at page creation (mods may
   hook them after your copy was made).
3. **Scene descriptor.** The scene manager slot5 switch (`0x174D770`) only
   covers ids 1..453; a new id gets a zeroed descriptor and UI slot68 calls
   creator `+0x50` unconditionally (call to 0). Heap-copy the manager vtable
   (static `0x4EEB708`, 9 slots; manager = `[UI singleton 0x806E348 + 0x68]`,
   poll with no game calls, fail-safe timeout), wrap slot5: your id fills a
   descriptor (0x78: name std::string +0x08 assign `0x2C7EE0`, path
   std::wstring +0x28 assign `0x3A8890`, type +0x48, creator +0x50), every
   other id forwards to vanilla. Creator replicates HUD `0x16DCBF0`
   (alloc `0x3B2B1F0(0x400,type)`, ctor `0x1C57500`, descriptor copied to
   page+0x198, strings re-assigned, descriptor strings destroyed).
4. **Transitions.** Struct: vt+0, id+8, name std::string +0x10 (SSO inline,
   len +0x20, cap +0x28 — writing a `char*` there makes the name empty and
   lookup fail). Register like static-init `0x15D750`; insert `0x17706B0`
   takes **five** args, the 5th is the new tree node itself — omitting it
   corrupts the registry tree. Guard node_key before push, log mismatches.
   Fire the registered struct's interned id; never clone a vanilla struct
   (its +0x08 runtime id wins over a renamed string: EXTRAS UNAVAILABLE).
5. **Stateflow + XAML.** Own state with `<behavior id="UIPage<Name>">`, own
   pause exit and back exit; mediapc `UI/Scenes/Anthem/A_<Name>.xaml` with
   `x:Class="ForzaUI.A_<Name>"`. Platform generates/overwrites mediapc files
   on content difference and deletes stale overrides.
6. **Rows/labels (5.0.3 audit).** Use literal `Label="..."` on
   SpinnerControl and literal title `Content="..."` (shipped precedent:
   A_DebugThumbnailEditor). The literal-Heading path is dead: no vanilla
   non-empty literal Heading exists, and
   `Label="{Binding Heading, Source={StaticResource <dataitem>}}"` with a
   literal Heading rendered empty in 5.0.1 while the same dataitem's
   literal Description rendered in the panel. Visibility groups must
   NOT bind Object/int descriptors through
   `A_FZBooleanToVisibilityConverter` (rejected at bind time, getter
   never called, every row visible); use an inline Style with
   `Visibility=Collapsed` + `DataTrigger Binding="{Binding <desc>}"
   Value="1"` -> Visible, vis getter returns BoxInt 0/1. Style
   TargetType must use the vanilla form `{x:Type local:SpinnerControl}`
   / plain `ContentControl` (`local:ContentControl` never occurs
   shipped). Descriptor getters/setters receive descriptor **+0x20**
   subobject, not the base: match both in your index lookup or vis
   always returns 0 and every row stays Collapsed (5.0.2 log: g_ds
   captured, no first-call log). Raise
   `OnOffOptions` (0x7F0EAF0) before vis/row raises or ItemsSource
   never evaluates and On/Off stays empty.
7. **Back/B exit (5.0.3 audit).** Vanilla B: slot182 (`0x1C5F810`)
   checks action `0xF423F`, pressed==1, flag `page+0x334`, then calls
   slot164 (`0x1C5D820`) directly. Slot164: `page+0x280` ctx ->
   `0x3AD9570(page, &"back" string at 0x7F0AFA8)`, else back struct
   vt[2]. In your slot182 hook, guard own page by scene id
   `page+0x198`, restore descriptors, call vanilla slot164
   `0x1C5D820(page)` yourself. Do NOT `FH4PlatformFireTransition`
   the back struct: transition-command handler `0x1F7D170` reads
   `page+0x498/+0x420`, beyond the 0x400 own-page alloc, and crashes
   at `0x3AD06D0` (5.0.2 log). Never fire your own registered back
   struct manually (vt[2] id 0 = no-op).
   Row values bind hijacked viewmodel descriptors (getter +0x40 / setter
   +0x48, boxed int at +0x20, box via `0x697AD0`); visibility groups bind
   unused `*Options` descriptors through
   `A_FZBooleanToVisibilityConverter`, raise with descriptor **+0x20**
   subobject (`0x1AB39A0`), never the descriptor base. Only hijack
   descriptors unreferenced elsewhere in the template, restore originals on
   page close, and log every step (registration, factory ENTER, view
   switches, toggles) so the log names the failing step.

## 5.0.4: Accept action + UI-thread rule (A-crash fix, log-proven)
- Accept arrives at page slot182 as action `0xF4240` (1000000, right
  after Back `0xF423F` = 999999). Vanilla slot182 ignores every non-Back
  action, so handling Accept in your slot182 hook and not calling the
  original is safe on your own page (guard by scene id `page+0x198`).
- **UI-thread rule:** never call `FH4PlatformRaiseProperty` (or any AVUI
  property write / view switch / slot164 back) from a poll/worker
  thread. The AVUI Visibility setter reads a TLS UI context
  (`gs:[0x58]` chain); on a foreign thread it is null and the setter
  crashes at `0x3CF2B66` (5.0.3 log: A poll -> raise vis 0 -> crash).
  Poll threads may only write plain ints or queue a request that a
  UI-thread hook (slot182) consumes. Log `GetCurrentThreadId()` in
  slot182 and raise paths so the log proves which thread raised.
- View switches raise the new visibility group before collapsing the
  old one, so the focused row is never collapsed before its
  replacement exists.

## 5.0.5: Mods page views complete
MODS tab tiles open real views on the own page: Installed mods,
Updates (A on "Check for updates" runs the update check, per-mod
installed versions below), About, All settings (every mod's Enabled
+ setting rows flattened, 12 row-descriptor cap, overflow logged).
View codes 0 / 1..N / 101 / 102 / 103; visibility groups 0..N then
N+1/N+2/N+3 from the 14-descriptor pool (PartyPrivacy added: free in
the HUD template). B from a settings view returns to Installed; B
from Installed/All/Updates/About exits the page via vanilla slot164.

## 5.0.6: setting rows, commands, interfaces, manifest metadata
- `FH4PlatformRegisterEx(name, version, author, description, repo)`:
  registry metadata for the Mods page and update check (`repo` is a
  GitHub `owner/name`). Plain `Register` still works.
- `FH4PlatformAddSettingRow(mod, key, label, type, def, min, max, cb)`
  with types OnOff/Slider/Choice/Link/Hotkey. Page XAML generates
  before mods load, so rendering is declared in mods.ini:
  `[rows] mymod_mykey=My Label|0` (label|type). Values persist in
  mods.ini `[settings] mymod_mykey`; `SettingValue/SetSettingValue`
  clamp slider/choice to range and fire the callback; Mods-page
  writes notify the callback; A on a Link row fires it. Honest limit:
  slider/choice rows render as the proven OnOff spinner on the page
  today (no proven custom ItemsSource/slider binding yet), their
  full range is available through the API.
- `FH4PlatformRegisterCommand(name, cb)` / `RunCommand(name)`.
- `FH4PlatformPublishInterface(name, ptr)` / `GetInterface(name)` for
  inter-mod struct sharing. All registrations log.

## 5.0.7: updates, sessions, crash reports, hot-reload safety
- `FH4PlatformCheckUpdates()` is real: GitHub `releases/latest` for
  the platform repo and every mod repo registered via `RegisterEx`,
  on a worker thread, results in `fh4-mods/updates.txt` + log.
  Runs at startup and from the Updates view (A on Check for updates).
- Sessions: `fh4-mods/sessions/<ts>.txt` + `last-session.txt` with
  platform/mod versions and repos.
- Crash reports: `fh4-mods/crash-<ts>.txt` with code, RVA, registers,
  stage and registered mods (platform.log keeps the stack scan).
- F9 hot reload clears hotkey/command/interface/row-callback
  registries before unloading mod DLLs, so no callback points into
  freed code; mods re-register from `FH4ModInit`.

## 5.0.8: strings, power units, offline gating
- `FH4PlatformAddString/GetString`: platform string registry.
  Game string-table insertion remains unproven; `MakeLoc` (shipped
  keys) and `MakeLiteral` (literal text) are the proven routes.
- `FH4PlatformSpeedUnit/PowerUnit/TorqueUnit` (+Set/Convert):
  km/h-mph, hp/kW/PS, Nm/lb-ft preferences persisted as
  `modscommand_speedunits/powerunits/torqueunits`; native rows
  in HUD & Gameplay under Units since 5.1.9 (own descriptors
  cloned from Units, prepended to the HUD owner list, mediapc
  A_HUDOptions override), NOT on the Mods page. Conversion for
  platform/mod displays. Intercepting vanilla power readouts is not
  proven yet and is not faked.
- Offline-only mods: declare `[offline] mymod=1` in mods.ini; loader
  skips them when online. No proven game online-flag anchor exists
  yet, so the source is `platform.ini [platform] AssumeOnline`
  (default 0), logged every start; `FH4PlatformIsOnline()` reads it.

## 5.0.9: upgrade bridge general
- All 45 `List_Upgrade*` tables verified offline against the
  decrypted gamedb: the minimal `AddUpgrade` row (Id, owner, Level,
  IsStock, Price) inserts cleanly into every one.
- `FH4PlatformUpgradeOwnerCol(table)` returns the exact owner column
  (Ordinal/CarBodyID/EngineID/DrivetrainID/MotorID, case included);
  `AddUpgrade` defaults to it and rejects unknown tables by log.
- `FH4PlatformAddUpgradeDisplay(type_id, level, name, description,
  sort)` inserts the `Upgrades` display row without which the part
  is filtered out of the list. Purchase/fit/persist/revert remain
  the game's own upgrade flow; spacer purchase is still to be
  confirmed in game.

## 5.1.0: overnight parity state
Proven in game: dinput8 loader + gated mod load, mods.ini order/
enable, add_sql live CDatabase, autoshow SQL, wheel spacers +
ride height (Fitment+), Sell Car, SkipIntro, own Mods page opening
with Installed rows On/Off, B exit. Built overnight, awaiting the
noon test: A enters settings (UI-thread fix), All/Updates/About
views, setting-row/command/interface API, GitHub update check,
sessions/crash reports, hot-reload registry clearing, strings,
power units, offline gating, upgrade display/owner API, stick
selection sync. Known limits, not faked: slider/choice page
rendering, vanilla power-readout intercept, game string-table
insertion, in-game online flag anchor, mouse-click selection sync,
spacer purchase/persist confirmation.

## 5.1.1: sessions, interfaces+, file ownership
`SessionId/SessionLogPath`, `WaitForMods(timeout)`, `ModVersion(name)`,
`platform-session.json` written after mods load. `SetFile/ClearFile`
mediapc ownership: single owner, conflicts logged+refused, hand-placed
file preserved as `.bak` once. Declared non-parity (FH3 parity audit):
code/instruction hooks (FH4 integrity), shader hooks, set_string.

## 5.1.2: command pipe, hook registry, crash module attribution
`\\.\pipe\fh4mod-<pid>` accepts `list` or a registered command name,
replies one line (`ok` / `error: ...`); `fh4-mods/fh4mod.exe <pid>
list|<command>` is the CLI. Vtable-slot/descriptor hooks register in
a central registry: same-target conflicts log, crash reports list
every hook plus the faulting module and offset.

## 5.1.3: restart prompt, hotkey modifiers
Enabled toggles mark restart-dirty; leaving the Mods page then shows
the native two-row confirm (Restart now relaunches the exe and exits,
No = restart later and exit page). Platform hooks the popup closure
invoke slot early; SellCar chains onto it. `FH4PlatformHotkeyEx`
adds exact Ctrl/Shift/Alt modifier matching.

## 5.1.4: audit fixes (offline, awaiting noon test)
Small guarded fixes only, nothing redesigned; 5.0.3 remains the
kept-good rollback. Fitment+ queues its SQL once per process
(environment marker + static), so F9 hot reload cannot compound
MaxRideHeight*1.6 / BumpstopStiffness*0.25 in one session.
Accept/pending: pending Enter is consumed only by Accept
(0xF4240), pending Esc only by back (0xF423F), pending clears on
view switch and page exit, selection index is bounds-checked.
Restart prompt: while it is open the platform does not process
A/B behind it (vanilla still receives the action), a failed popup
clears the prompted flag and exits normally, and No exits the
page. `mods.ini [settings] updates_on_start` (default 1) now
gates the startup update check; WinHTTP waits are bounded
(5s/5s/5s/10s). The stale DataSource clears on page exit and
slot176 raises only on the own page (scene 1000). All-settings
toggles mark restart-dirty like Installed toggles. The Power
Unit [rows] declaration no longer ships: the proven spinner is
the 2-item On/Off collection and PS was unreachable; the Power
Unit API remains. Hot reload drops only callbacks that live in
DLLs which actually unload; interfaces still clear wholesale,
so F9 remains a known-avoid during testing. Extracting the zip
overwrites fh4-mods/mods.ini (toggles reset); the platform does
not recreate mods.ini defaults when the file is missing.

## 5.1.5: audit fixes (offline, awaiting noon test)
Small guarded fixes only, nothing redesigned; 5.0.3 remains the
kept-good rollback. Restart Yes now clears the Fitment+
once-per-process env marker before relaunching (the relaunched game
queues spacer/ride-height SQL again) and passes the original command
line through; on CreateProcess failure the marker is restored in the
still-running process. A restart prompt dismissed by any invoke other
than Yes/No clears the prompted flag (dirty kept, next B re-prompts),
and opening the page resets stale prompted/view/DataSource state from
a session that never exited cleanly. All three Enabled toggle paths
share one write helper that syncs `[<mod>] Enabled` when present
(sellcar). The Mods page gates on the modscommand enabled value
captured at startup, so toggling it off on the page cannot lock the
page out before the restart. The poll thread is foreground-gated
(pending Enter/Esc clear on focus loss), polls XInput slots 0-3, and
guards selection steps against concurrent view changes. Unhandled A
on the own page is consumed, never falls through to vanilla. Bool
rows clamp to 0/1 and unchanged row writes are skipped entirely (no
ini write, no restart-dirty, no notify). modscommand.log gets the
same lock as platform.log; both locks initialize in DllMain before
threads spawn. `FH4PlatformCheckUpdates()` has an in-flight guard.
The zip no longer ships `fh4-mods/mods.ini` (only `mods.ini.default`),
so extracting preserves toggles: the platform writes shipped defaults
only when mods.ini is missing, and otherwise merges in DllMain before
any reader (stale `[rows] modscommand_powerunits` deleted,
`[versions] modscommand` stamped, missing shipped `[mods]` keys added
with defaults, existing values/order untouched). DataSource capture
only happens for known descriptor indices and logs pointer changes.

## 5.1.6: restart prompt No crash fix (log-proven)

Selected popup item must be read with game fn `0x1E30330(popup)`, as
vanilla invoke `0x1BC3EB0` and Sell Car do; reading `popup+0x2C8`
directly gave id=-1 on Restart No in 5.1.5, vanilla invoke then
dispatched id 9102 with record=nullptr into handler `0x1BBB950`,
crash RVA `0x1BBB97F`. Yes/No ids are handled in the platform invoke
hook and never forwarded; an unknown invoke while the restart prompt
is up is also not forwarded (own page, null record), prompted clears,
dirty is kept, next B re-prompts.

## 5.1.7: B back fix (log + dump proven)

Two faults combined. First, slot182 repeats: vanilla `0x1C5F810` acts
only on `pressed==1`, but the platform hook treated held-button
repeats (`pressed!=1`, ~16ms) as fresh presses, so one B hold
cascaded settings -> installed -> exit. Own-page A/B repeats are now
consumed (rate-limited log with the actual `pressed` value), every
branch tests `pressed==1`, and the 600ms arm applies only to the
handler entry that opened the page, not internal view switches.

Second, the exit itself never took: registering an own `back`
transition under the page type shadowed the inherited vanilla
`back` (registered under ForzaSceneWithBack `0x7F0AFD0`, struct
`0x7F0AF98`). The behavior ctor `0x2673400` collects own-type
transitions first, so the instance held two `back` elements; stateflow
binding bound the vanilla one, slot14 poll `0x263E5F0` first-matched
the unbound own one, fire `0x4127940` no-oped and the queue cleared.
Own pages must not register a `back` transition; inherit it.
An exit watchdog also recovers the page (view/sel/rows/DataSource)
if input still arrives on scene 1000 more than 1500ms after slot164
queued back, instead of wedging at view=-1 with dead navigation.

## 5.1.8: spacer persistence, enter-only rows, focus, slider/choice

Spacer PartIds were `800M/850M + CarBodyId*40 + level` (up to
~989M); fitted and owned spacers were both lost on restart while
vanilla `List_Upgrade` Ids max at 16,620,016 (inference: save/load
rejects the huge PartId). New IDs are small arithmetic encodings
in the same proven INSERT form (no rank subquery/CTE: complex
statements no-op in game exec; correlated rank cost 3.2s/side
offline): front `6000000+((CarBodyId/1000)*10+CarBodyId%1000)*40
+level`, rear base `8000000`. Offline proof on the decrypted
gamedb: 1091 stock bodies (same set front/rear), `CarBodyId%1000`
in {0,1,2} so the encoding is injective, 32730 distinct IDs per
side (front 6,098,801..7,388,430, rear 8,098,801..9,388,430),
zero vanilla Ids in any `List_Upgrade*` table between 6.0M and
10.0M. Old fitted/owned IDs are remapped once, deferred until
the first game SQL touching `Career_Garage` (profile attached;
not attached at startup batch drain), before that statement
runs: `Profile0_Career_Garage.TrackSpacingFront/Rear` and
`Profile0_Career_PurchasedParts` PartEnum 42/43, simple UPDATEs,
each logged. Exec logging now prints full SQL for
PurchasedParts / TrackSpacing / Career_Garage SET /
INSERT INTO Profile / BEGIN / COMMIT. `FH4PlatformAddUpgrade`
warns in the log for `id > 20000000`.

Mods page rows: Installed / Updates / About / Link rows are
enter-only (inline template without SpinnerContainer/arrows, no
SelectedIndex/ItemsSource binding, left/right does nothing;
Enabled is the top row of each mod's settings submenu, also in
All settings; a stray view-0 write is log-ignored). Every row
is named `ModsRow_<group>_<prop>` (group 0 prop 0 keeps vanilla
`FirstItem`) for focus restore: A-enter saves the return
selection, B-from-settings returns to it, focus is set with the
exact vanilla slot148 recipe (FindName `0x3BEA230`, name ctor
`0x3C25520`/destroy `0x3C26DE0`, typecheck
`0x3B41120(elem, 0x3C15E80(0))`, `elem+0x80` vt[3], focus set
`0x3CD40D0`), UI thread only. 5.1.9: the focus set is rejected
while the target row is still Collapsed (DataTrigger Visibility
re-evaluation is queued after the raise; 5.1.8 log proof: every
submenu A-enter left focus on the collapsed Installed row), so
success is `out2.b == elem`, never assumed; a failed attempt
keeps the pending request and slot182 retries it on the next
input press (3 s deadline), exit watchdog recovery re-focuses,
every attempt logs `landed=`.

Slider rows (type 1) render as vanilla sliders:
`[rows] mymod_key=Label|1|min|max|step` (step optional, old
`Label|type` still works), int descriptor from the same pool,
`A_Converter_Identity`, `A_Style_Slider_Options_InItemsList`,
literal `BindingProxy.A` label, `BindingProxy.B`
`A_NumUnitConverter_NoUnit_0dp`, writes clamp to range, absent
key defaults to min, write log rate-limited. Shipped real
slider: Sell Car `Sell Price Percent` 10..100 step 5, default
100 (unchanged price; read fresh at sell confirm). Choice rows
(type 2): `[rows] mymod_key=Label|2|hp;kW;PS`, literal ArrayList
ItemsSource of System:String items, index clamps to item count,
absent key defaults to 0. All
settings view uses the same emitters. Failure mode if AVUI
rejects a literal collection/slider binding is an empty/dead
row; the log names the write/clamp either way. Awaiting in-game
proof like every build since 5.1.0; 5.1.7 zip is the rollback.

## 5.1.9 additions

- Submenu focus: slot177 per-frame retry (vanilla deferred-focus
  precedent) + slot182 fallback; success is `out2.b == elem`,
  IsVisible bit22 logged per attempt.
- HUD unit rows under Units: Speed/Power/Torque with Default
  option, own descriptors (ids 0x80004100+) cloned from Units,
  mediapc A_HUDOptions override, Power Unit removed from Mods
  page. Vanilla readouts follow via unit-system table patch
  (categories 14/16/17, systems 0/1/2, watchdog re-assert,
  Default restores originals).
- Upgrade bridge: `FH4PlatformRegisterUpgrade` new slots/types,
  any mod any number (docs/upgrade-bridge.md).
- Tuning rows: `FH4PlatformAddTuningRow` selectable page
  (tires/gearing/alignment/antirollbars/springs/damping/aero/
  brakes/differential), unknown page rejects loudly with no
  fallback, per-car platform-tuning.ini, visible callback.
  5.2.8: tab identified via hooked Categories getter (category
  index in the collection inner element array, Options coll
  pointer vs TuningVM tab collections cross-check, all logged);
  titles are localized converted strings (text +0x20), not
  literals. The Tuning property is never bound in
  A_TuningOptions.xaml. Rows added via collection vt[9]
  Insert(count), presence verified after add, re-inserted if
  the collection was rebuilt.
- FH3 parity plumbing: GameDir, WaitForGame/Code, IsReloading,
  interface versioning, command args/help/reply, pad chords,
  notices, session log path ex, OpenUrl, float ini, pad buttons
  (docs/fh3-parity.md for the full table and blockers).

## DualSense / pad platform support (experimental, unproven in game)

The platform owns the DualSense exclusively: one HID reader/writer
thread (`src/dualsense_platform.cpp`, started from the loader thread,
never DllMain), single writer, mods never open HID. Pure byte logic is
in `src/dualsense_core.h`, host-tested by `tools/dualsense_selftest.cpp`.
Nothing in this section is in-game proven yet; probe gates and exact
test steps are in `docs/anchors-dualsense-parity.md`. No DualSense
present = a 2 s rescan only, zero other change. Log prefix
`dualsense:` in platform.log (stage markers, once-only failure reasons,
counters; no per-report logging unless Verbose=1). Commands:
`dualsense.status` / `dualsense.test` (also `dualsense status` /
`dualsense test` on the command pipe; test = 1.5 s output pulse claim).

Config `fh4-mods/platform.ini [dualsense]` (missing keys are written
with defaults at startup; read once, restart to change):

| Key | Default | Meaning |
|---|---|---|
| Enabled | 1 | 0 = no HID scan, no shim, API reports absent |
| Bluetooth | 1 | accept a Bluetooth DualSense (full 0x31 + simple reports) |
| InjectXInput | 0 | install the XInput IAT shim (virtual pad + rumble capture) |
| VirtualSlot | 0 | XInput slot the DualSense merges into (0..3) |
| SwapCrossCircle | 0 | Cross/Circle exchange in the virtual pad |
| GyroSteering | 0 | mute button toggles accel-tilt steering (experimental axis) |
| TouchpadSwipe | 1 | touchpad swipe = D-pad pulse in the virtual pad |
| XInputPadIcons | 0 | PlayStation icon look even for an Xbox pad |
| Verbose | 0 | 1 s status + output-claim logging |

HID: SetupAPI enumeration, VID 0x054C, PID 0x0CE6 / 0x0DF2 (Edge),
usage page 1 usage 5, overlapped shared open; Bluetooth iff input
report length != 64; firmware feature report 0x20 (rumble-emulation v2
from update 0x0224). Input: USB 0x01 body+1, BT full 0x31 body+2, BT
simple remapped. Output: common 47-byte body as USB 0x02 or BT 0x31
(sequence nibble, tag 0x10, CRC32 seeded 0xA2); changed-fields-only
reports, full refresh every 1 s, 250 ms keepalive; reset report on
foreground loss, expiry to neutral, and disconnect (reconnect forces a
full first report).

API (`FH4PlatformDualSenseApiVersion()` = 1):

- `FH4PlatformDualSenseGetState` — raw state: present/bluetooth/edge/
  full_report, `FH4_DS_BTN_*` button mask, raw sticks/triggers,
  gyro deg/s, accel g, sensor timestamp, two touch points, battery
  (-1 unknown on BT simple), charging, report tick.
- `FH4PlatformPadGetState` — merged pad in XInput semantics (Xbox
  snapshot + DualSense mapped: Cross=A, Circle=B, Square=X, Triangle=Y,
  Create/touchpad-click=Back, Options=Start, Edge paddles=L3/R3,
  Fn=Back/Start, PS/Mute unmapped; buttons OR, triggers max, axes from
  the device in use). `FH4PlatformPadDeviceInUse` (0 Xbox, 1 DualSense,
  2 keyboard/mouse, -1 none) uses deliberate-input thresholds with FH3
  hold timers (current device holds while used within 1.5 s and at
  least 1 s after a switch). `FH4PlatformPadIconLook` follows it
  (0 Xbox, 1 PlayStation, 2 keyboard). `FH4PlatformPadOnEvent` reports
  device/look/connect/disconnect/gyro changes on the DualSense thread.
- `FH4PlatformPadGameRumble` — the game's own rumble as last captured
  by the shim (left heavy / right light, age in ms). Only with
  InjectXInput=1; never captured = returns 0, age -1.
- Output claims: `FH4PlatformDualSenseSetOutput` /
  `ClearOutput` / `SetTriggerRaw`. Per-field arbitration (rumble,
  trig L/R, trig strength, light bar, player lights, mic LED): highest
  priority wins, ties to the most recent Set, each claim expires after
  its lease (`lease_ms<=0` = until cleared; finite leases recommended).
  Unclaimed/expired fields return to neutral: rumble = captured game
  rumble (motor emulation) or 0, triggers off, trig strength full,
  light bar released to the controller, player 1, mic = gyro state.
  Trigger effects are mode + 10 zone forces 0..8 + frequency
  (0x21 resistance, 0x26 vibration, 0 off; raw 11-byte form also
  accepted). Claims/callbacks/icon sets of mods unloading on F9 are
  dropped before unload (callbacks by code module, claims by mod name
  vs DLL basename).
- Haptics: `FH4PlatformDualSenseSetHaptics` registers one render
  callback (left/right actuator samples -1..1); the platform mixes the
  captured game rumble underneath as 45/160 Hz tones.
  `FH4PlatformDualSenseHapticsMode` reports the actual route, never
  faked: 0 off (disabled/no device), 1 motor emulation (rumble bytes,
  the fallback), 2 HD USB WASAPI (endpoint channels 3/4), 3 HD
  Bluetooth report 0x32 (32 frames at 3 kHz). HD needs a callback and a
  running stream; stream failure logs once, latches, and falls back to
  motor emulation until reconnect or callback re-register. While HD
  runs, motor rumble bytes are suppressed (actuators carry the feel).
- Icons: `FH4PlatformRegisterIconSet(mod, name, look, files, count)`
  stores file blobs per look and applies the matching set via
  `FH4PlatformSetFile` on every look change (and at registration if the
  look already matches); returning to a look with no set clears the
  previously applied files. File route only — icon textures the game
  already loaded may not change until restart (probe gate; the FH3
  in-memory texture rewrite is not ported).

XInput shim (InjectXInput=1 only, default off): an IAT data write, no
code patching. Installed only if the game imports XINPUT1_3.dll by
ordinals 2/3/4 at the dump-proven slots 0x8821590/0x8821588/0x8821580
and each slot still holds the system xinput1_3 proc for that ordinal;
any mismatch logs expected vs actual and installs nothing.
GetState merges the virtual DualSense into VirtualSlot (packet number
advances only on change), SetState captures game rumble and forwards
to the real pad, GetCapabilities answers as a gamepad for the virtual
slot when no real pad is there. Whether integrity protection covers
the IAT is unproven — that is the first shim probe gate.
