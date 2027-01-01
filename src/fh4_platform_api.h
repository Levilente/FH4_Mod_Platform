// FH4 Mod Platform API (5.1.8, API version 2).
// Mods are DLLs in fh4-mods/ exporting FH4ModInit(const char* mods_dir)
// and optionally FH4ModShutdown() (F9 hot reload). Link against the
// platform import library (dinput8.dll exports below); the platform is
// already loaded as the dinput8 proxy when any mod initializes.
//
// Hard rules, all proven in game (docs/api.md has the full recipe):
//  - Never patch game code bytes: integrity protection crashes the game.
//    Hooks are vtable / descriptor / data writes only.
//  - Every risky step logs before and after (fh4_log.h standard), so the
//    log names the exact failing step. No guessing.
//  - Only proven mechanisms are in this header. When a new mechanism is
//    proven in game, it moves here and into docs/api.md in the same build.
#pragma once
extern "C" {

// ---- identity / registry / logging / stage -------------------------------
const char* FH4PlatformVersion();          // e.g. "5.1.8"
int         FH4PlatformApiVersion();       // 2
const char* FH4PlatformModsDir();          // absolute fh4-mods path
void FH4PlatformRegister(const char* name, const char* version);
void FH4PlatformLog(const char* mod, const char* msg);
// Heartbeat/watchdog stage: platform.log names mod+stage on any stall.
void FH4PlatformStage(const char* mod, const char* stage);

// ---- settings / ini -------------------------------------------------------
// settings.ini, section = mod name.
int  FH4PlatformSettingInt(const char* mod, const char* key, int def);
void FH4PlatformSettingSetInt(const char* mod, const char* key, int v);
// Any ini file in fh4-mods (e.g. "mods.ini"), section/key, int value.
int  FH4PlatformIniInt(const char* file, const char* section, const char* key, int def);
void FH4PlatformIniSetInt(const char* file, const char* section, const char* key, int v);

// ---- input ----------------------------------------------------------------
// Edge-triggered, only while the game window is foreground.
void FH4PlatformHotkey(const char* mod, int vk, void (*cb)());


// Hotkey with exact modifiers (bitmask 1=Ctrl 2=Shift 4=Alt).
void FH4PlatformHotkeyEx(const char* mod, int vk, int modifiers, void (*cb)());

// ---- live database ----------------------------------------------------------
// Queued SQL runs on the game thread via the CDatabase exec detour.
// Individual statements only: transaction wrappers and recursive CTEs are
// silently no-ops in the game exec (proven 4.3.0). fh4-mods/*.sql files
// also run automatically at startup.
void FH4PlatformAddSql(const char* sql);
// Upgrade bridge row: insert into a List_Upgrade* table; the game's own
// upgrade UI lists/prices/purchases/fits/persists it. A matching Upgrades
// display row is required or the part is filtered out of the list.
// extra_cols/extra_vals may be empty strings. id must be caller-stable
// and small: vanilla Ids max at 16,620,016 and huge PartIds are lost
// on save/load; id > 20000000 logs a WARNING (5.1.8 spacer audit).
void FH4PlatformAddUpgrade(const char* table, const char* owner_col,
                           long long id, long long owner, int level, int price,
                           const char* extra_cols, const char* extra_vals);


// Upgrade display row (Upgrades table): without a matching TypeId+Level
// display row the part is filtered out of the upgrade list. Name and
// description are literal text here; shipped parts use string keys.
void FH4PlatformAddUpgradeDisplay(int type_id, int level, const char* name,
                                  const char* description, int sort_order);
// Owner column for a List_Upgrade* table (Ordinal / CarBodyID /
// EngineID / DrivetrainID / MotorID, exact case), or "" if unknown.
// All 45 tables verified offline against the decrypted gamedb.
const char* FH4PlatformUpgradeOwnerCol(const char* table);

// ---- hooking (data level, no code patching) ---------------------------------
void* FH4PlatformGameBase();
void* FH4PlatformCall(unsigned rva);       // game function RVA -> callable ptr
// Heap-copy obj's vtable, replace one slot, return the original.
void* FH4PlatformHookVtable(void* obj, int slot, void* fn);
// Replace one slot in a static vtable (RVA) in place, return the original.
// Proven: popup append/invoke slots, HUD page slots 176/182.
void* FH4PlatformHookVtableSlot(unsigned vtable_rva, int slot, void* fn);
// Replace an AVUI property descriptor getter (+0x40) / setter (+0x48).
void* FH4PlatformHookDescriptor(unsigned descriptor_rva, int is_setter, void* fn);
// Swap getter+setter of one descriptor, saving originals for restore.
// Either fn may be nullptr to leave that side untouched.
void FH4PlatformSwapDescriptor(unsigned descriptor_rva, void* getter, void* setter,
                               void** orig_getter, void** orig_setter);
void FH4PlatformRestoreDescriptor(unsigned descriptor_rva, void* orig_getter, void* orig_setter);
// Box an int the way descriptor getters must return it (boxed dword +0x20).
void* FH4PlatformBoxInt(void* out, int v);
// Box a bool (game singleton true/false objects, for bool-typed
// descriptor getters).
void* FH4PlatformBoxBool(void* out, int v);
// Property-changed raise for a descriptor on a DataSource object.
// (Passes the descriptor +0x20 subobject the game expects; passing the
// descriptor base crashes, proven 4.7.1.)
void FH4PlatformRaiseProperty(void* datasource, unsigned descriptor_rva);

// ---- commands / transitions ---------------------------------------------------
// Bind a pause-menu command descriptor to your handler (page, param).
// Install bindings as early as possible: the pause page caches command
// objects at creation, so a late binding silently keeps the vanilla
// command (EXTRAS UNAVAILABLE, proven 4.9.1). The platform installs its
// own Mods bindings from DllMain for exactly this reason. A mod binding
// from FH4ModInit may already be too late for a cached pause page; the
// log line says early=yes/no so the failure is named, not guessed.
void FH4PlatformBindCommand(unsigned descriptor_rva, void (*handler)(void* page, void* param));
// Find a registered transition struct by owner type RVA + name, or nullptr.
// Names are SSO std::strings; lookup is length+memcmp, fully guarded.
void* FH4PlatformFindTransition(unsigned owner_type_rva, const char* name);
// Fire a transition struct from a page (make + Execute). Returns 1 on fire.
int FH4PlatformFireTransition(void* page, void* transition_struct);

// ---- string objects -----------------------------------------------------------
// Literal string object (the INPUT type popup items expect; the 0x38-byte
// output label object freezes the item ctor, proven 4.4.3).
void* FH4PlatformMakeLiteral(const wchar_t* text);
// Localized string object from a string table + key hash.
void* FH4PlatformMakeLoc(const char* table, unsigned hash);
void FH4PlatformStringAddRef(void* str);
void FH4PlatformStringRelease(void* str);

// ---- popup options list ---------------------------------------------------------
// One selectable row (id + literal label), builder-identical manufacture.
void* FH4PlatformMakePopupItem(int id, const wchar_t* text);
// Two-row Yes/No confirm popup with title + message, same options-list
// popup as the car popup. Selection arrives through the closure invoke
// slot (hook vtable 0x5045C00 slot 2) with your yes/no item ids.
// Returns the popup object or nullptr. record is carried in the closure.
void* FH4PlatformShowConfirmPopup(void* page, const wchar_t* title, const wchar_t* msg,
                                  int yes_id, int no_id, void* record);

// ---- career / credits / records -------------------------------------------------
int FH4PlatformCreditsGet();
// Add (or subtract) credits with a reason tag; verifies by re-reading.
// Returns the new balance, or -1 if the credits object chain is bad.
int FH4PlatformCreditsAdd(int amount, const char* reason);
// Named int field of a garage/record object (e.g. "Id", "BaseCost").
int FH4PlatformRecordInt(void* record, const char* name);

// ---- mediapc ---------------------------------------------------------------------
// Write a mediapc file (relative path, e.g. "UI\\Scenes\\Anthem\\A_X.xaml")
// when missing or content differs. Platform-owned files only.
void FH4PlatformWriteMediapc(const char* rel_path, const void* data, unsigned len);

// ---- own pages ---------------------------------------------------------------------
// A new native page (own AVUI type + scene + behavior + stateflow state +
// transitions + XAML) must be registered before stateflow parse, which is
// long before mods load. Declare pages in fh4-mods/pages.txt, one per line:
//   name|scene_id|behavior|type|transition|back_transition
// e.g. ModsOptions|1000|UIPageModsOptions|ModsOptions|mods_page|back
// The mod ships its own mediapc XAML (A_<name>.xaml, x:Class
// ForzaUI.A_<name>) and stateflow entries; the platform registers the
// runtime objects early. Scene ids must be > 453 (vanilla switch range).
// This call is the same registration the manifest drives; calling it from
// FH4ModInit is too late for stateflow parse and only logs a warning.
int FH4PlatformDeclareOwnPage(const char* name, int scene_id, const char* behavior,
                              const char* type_name, const char* transition,
                              const char* back_transition);


// ---- registry metadata / setting rows / commands / interfaces (5.1.3) ------
// Extended registration: author/description/repo ("owner/name" GitHub)
// feed the Mods page and the update check. Plain Register still works.
void FH4PlatformRegisterEx(const char* name, const char* version,
                           const char* author, const char* description,
                           const char* repo);
// Setting row types for the Mods page settings view.
enum { FH4_ROW_ONOFF=0, FH4_ROW_SLIDER=1, FH4_ROW_CHOICE=2,
       FH4_ROW_LINK=3, FH4_ROW_HOTKEY=4 };
// Declare a setting row. The page XAML is generated before mods load,
// so also declare the row in mods.ini [rows] for it to render:
//   [rows]
//   mymod_mykey=My Label|0                 on/off
//   mymod_slider=My Slider|1|0|100|5       slider min|max|step
//   mymod_choice=My Choice|2|hp;kW;PS      choice items
//   mymod_link=My Link|3                   enter-only, A fires cb
// (key = <mod>_<setting>). This call registers the runtime
// value/callback; values persist in mods.ini [settings]
// mymod_mykey. Slider/choice values clamp to range here, via
// SetSettingValue and on page writes (5.1.8: slider/choice rows
// render natively on the page; absent key defaults slider=min,
// choice=0). cb may be nullptr.
void FH4PlatformAddSettingRow(const char* mod, const char* key,
                              const char* label, int type, int def,
                              int min_v, int max_v,
                              void (*cb)(const char* key, int value));
int  FH4PlatformSettingValue(const char* mod, const char* key);
void FH4PlatformSetSettingValue(const char* mod, const char* key, int v);
// Named commands other mods / the platform can run.
void FH4PlatformRegisterCommand(const char* name, void (*cb)());
int  FH4PlatformRunCommand(const char* name);   // 1 if found+ran
// Inter-mod interfaces: publish a struct pointer under a name.
void  FH4PlatformPublishInterface(const char* name, void* iface);
void* FH4PlatformGetInterface(const char* name);


// ---- strings / power units / offline gating (5.1.3) -------------------------
// Platform string registry: mods register key->text, page/popup code
// resolves it. (Game string-table insertion is not proven; MakeLoc
// covers shipped keys, MakeLiteral covers literal text.)
void FH4PlatformAddString(const char* key, const char* text);
const char* FH4PlatformGetString(const char* key);  // "" if unknown
// Power unit preference: 0 hp, 1 kW, 2 PS. Persisted in mods.ini
// [settings] modscommand_powerunits; page choice row under Mods
// Page (5.1.8, re-added after its 5.1.4 removal).
// ConvertPower converts a hp value into the selected unit. Honest
// limit: intercepting the game's own power displays is not proven
// yet, so this drives platform/mod displays, not vanilla readouts.
int    FH4PlatformPowerUnit();
void   FH4PlatformSetPowerUnit(int unit);
double FH4PlatformConvertPower(double hp);
// Offline-only gating: declare in mods.ini [offline] mymod=1; the
// loader skips those mods when the platform believes it is online.
// No proven in-game online flag anchor yet, so the source is
// platform.ini [platform] AssumeOnline (default 0 = offline, the
// single-player modding case); the log names the source every start.
int FH4PlatformIsOnline();


// ---- sessions / interfaces+ / file ownership / hook registry (5.1.3) -------
const char* FH4PlatformSessionId();       // yyyymmdd-hhmmss-pid
const char* FH4PlatformSessionLogPath();  // fh4-mods/platform.log
int FH4PlatformWaitForMods(int timeout_ms); // 1 when loader finished
const char* FH4PlatformModVersion(const char* name); // "" if absent
// Mediapc file ownership: single owner per relative path, conflicts
// logged and refused, hand-placed file preserved as .bak once.
int FH4PlatformSetFile(const char* owner, const char* rel_path,
                       const void* data, unsigned len);
int FH4PlatformClearFile(const char* owner, const char* rel_path);

// ---- platform services ---------------------------------------------------------------
void FH4PlatformCheckUpdates();   // real: GitHub releases/latest per
// registered repo + platform repo, worker thread, fh4-mods/updates.txt
// + log; second call while one is in flight logs and returns (5.1.5)
void FH4PlatformSaveSnapshot();   // copies mod config to snapshots/<ts>

} // extern "C"
