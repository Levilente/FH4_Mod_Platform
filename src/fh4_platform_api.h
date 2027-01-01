// FH4 Mod Platform API (5.2.12, API version 2).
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
const char* FH4PlatformVersion();          // e.g. "5.2.12"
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
// Float ini helpers (5.1.9, FH3 parity): invariant '.' decimal,
// %.6g on write; missing/invalid returns the default.
double FH4PlatformIniFloat(const char* file, const char* section, const char* key, double def);
void FH4PlatformIniSetFloat(const char* file, const char* section, const char* key, double v);
// Controller buttons (5.1.9, FH3 parity): XInput wButtons mask
// OR-ed across slots 0-3, foreground-gated (0 when alt-tabbed).
// Button ids: A 0x1000, B 0x2000, X 0x4000, Y 0x8000, LB 0x0100,
// RB 0x0200, Back 0x0020, Start 0x0010, DPad U/D/L/R
// 0x0001/0x0002/0x0004/0x0008, LThumb 0x0040, RThumb 0x0080.
// Pressed is a per-button edge since the last Pressed query.
unsigned FH4PlatformPadButtons();
int FH4PlatformPadButtonDown(unsigned button);
int FH4PlatformPadButtonPressed(unsigned button);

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

// ---- upgrade bridge: NEW slots/types (5.1.9, docs/upgrade-bridge.md) -------
// FH3-style register_upgrade: any mod, any number of upgrades (cap
// 512 slots, 2..64 stages each, stage 0 = stock). The platform
// allocates PartEnum 47+slot / UpgradeTypes 61+slot / PartId
// 11000000+slot*1000+stage, persisted by stable id in
// fh4-mods\platform-upgrades.ini with fitted/owned per garage id.
// Display: DB rows + exec-detour UNION append to View_UpgradeParts
// (the compiled view builder never emits enum 47+; pure-DB new
// enum displays nothing, audit-proven). PI-neutral. Area ids:
// 1 Engine, 2 Platform/Handling, 3 Drivetrain, 4 Tires/Rims,
// 5 Aero/Appearance, 8 Conversion, 9 Motor. on_stage fires on the
// game thread when the fitted stage becomes known/changes (not
// preview; PreviewStage returns the cursor stage while the shop
// parts page cursor is on this upgrade, else -1; PreviewSerial
// increments on every cursor move). Duplicate id from another mod is rejected; same
// mod re-registering replaces the def and keeps the slot.
typedef struct FH4UpgradeStage {
    const char* name; const char* description;
    int price;                    // credits, ignored for stage 0
    const char* icon; const char* icon_large;  // see icon forms below
} FH4UpgradeStage;
typedef void (*FH4UpgradeStageFn)(void* user, int garage_id, int stage);
typedef struct FH4UpgradeDef {
    unsigned size;                // sizeof(FH4UpgradeDef)
    const char* id;               // stable key "nitrosystem2.kit"
    const char* name; const char* description;
    int area;
    const char* icon; const char* icon_large;
    int stage_count;              // 2..64
    const FH4UpgradeStage* stages;
    FH4UpgradeStageFn on_stage; void* user;
    int camera_part;              // phase 2, 0 = area default
    int preferred_slot;           // -1 = any
} FH4UpgradeDef;
// Icon forms (def + per-stage): NULL = area default / stock
// (stage 0) / inherit type icon; bare vanilla name shorthand
// ("turbo_single", "springs_dampers_3") resolves via catalogue;
// "GAME:\\...swatchbin" verbatim; "file:<fh4-mods rel .swatchbin>"
// custom artwork copied to mediapc Custom via SetFile (FH4
// swatchbin acceptance proven only in game). PNG rejected loudly.
int  FH4PlatformRegisterUpgrade(const char* mod, const FH4UpgradeDef* def);
int  FH4PlatformUpgradeStage(int handle, int garage_id);  // <=0 = active car
int  FH4PlatformUpgradeActiveGarage(void);
int  FH4PlatformUpgradePreviewStage(int handle);          // cursor stage or -1
long long FH4PlatformUpgradePreviewSerial(void);          // cursor move counter
void FH4PlatformUpgradeImport(int handle, int garage_id, int ordinal,
                              int stage, unsigned owned_lo);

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
void* FH4PlatformBoxFloat(void* out, float v);  // boxed float, value at +0x20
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
// Unit preferences (5.1.9): native rows in HUD & Gameplay under
// Units, NOT on the Mods page. Speed 0 Default 1 km/h 2 mph,
// power 0 Default 1 hp 2 kW 3 PS, torque 0 Default 1 Nm
// 2 lb-ft. Default follows vanilla Units. Persisted in mods.ini
// [settings] modscommand_speedunits/powerunits/torqueunits.
// Convert* convert km/h / hp / Nm into the selected unit
// (Default = metric base). Vanilla readouts follow via the
// unit-system table patch (speedo value+dial, garage power/
// torque); in-game proof pending the 5.1.9 test.
int    FH4PlatformSpeedUnit();
void   FH4PlatformSetSpeedUnit(int unit);
double FH4PlatformConvertSpeed(double kmh);
int    FH4PlatformPowerUnit();
void   FH4PlatformSetPowerUnit(int unit);
double FH4PlatformConvertPower(double hp);
int    FH4PlatformTorqueUnit();
void   FH4PlatformSetTorqueUnit(int unit);
double FH4PlatformConvertTorque(double nm);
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

// ---- tuning rows (5.1.9) ----------------------------------------------------
// Native slider rows in the vanilla tuning menu. Page is REQUIRED:
// "tires" "gearing" "alignment" "antirollbars" "springs"
// "damping" "aero" "brakes" "differential" (FH4 has no ENGINE
// tab). Unknown page rejects with a loud log, NO silent fallback.
// Label "Band|Row (unit)" renders header band + row + unit like
// vanilla. Per-car value in fh4-mods\platform-tuning.ini
// [car.<garage>] mod.key unless get/set callbacks are given.
// visible(garage)==0 removes row and band; NULL visible = always
// when garage known. Callbacks on the UI thread, keep short.
// Cap 64 rows; re-registering mod+key swaps callbacks.
typedef float (*FH4TuningGetFn)(void* user, int garage_id);
typedef void  (*FH4TuningSetFn)(void* user, int garage_id, float v);
typedef int   (*FH4TuningVisibleFn)(void* user, int garage_id);
typedef struct FH4TuningRow {
    unsigned size;               // sizeof(FH4TuningRow)
    const char* key;             // unique within mod
    const char* page;            // REQUIRED, see list above
    const char* label;           // "Airride|Drop (cm)"
    const char* help;            // may be NULL
    float min, max, step;
    int decimals;                // 0..3
    float default_value;
    FH4TuningGetFn get;          // NULL = platform ini
    FH4TuningSetFn set;          // NULL = platform ini; clamped, on-step
    FH4TuningVisibleFn visible;  // NULL = always (garage known)
    void* user;
} FH4TuningRow;
int FH4PlatformAddTuningRow(const char* mod, const FH4TuningRow* row);
int FH4PlatformTuningGarage(void);  // 0 = unknown/loaner (unproven)

// ---- FH3 parity plumbing (5.1.9, docs/fh3-parity.md) ------------------------
const char* FH4PlatformGameDir(void);
void* FH4PlatformWaitForGame(int timeout_ms);   // game base or NULL
void* FH4PlatformWaitForCode(int timeout_ms);   // descriptors ready or NULL
int   FH4PlatformIsReloading(void);             // inside F9 hot reload
int   FH4PlatformPublishInterfaceEx(const char* mod, const char* name,
                                    unsigned version, void* iface); // NULL withdraws
void* FH4PlatformGetInterfaceEx(const char* name, unsigned min_version);
typedef void (*FH4CommandFn)(void* user, const char* name, const char* args,
                             char* reply, unsigned reply_size);
int   FH4PlatformRegisterCommandEx(const char* mod, const char* name,
                                   const char* help, FH4CommandFn fn, void* user);
int   FH4PlatformRunCommandEx(const char* line, char* reply, unsigned reply_size);
int   FH4PlatformPadChord(const char* mod, const char* key, const char* label,
                          unsigned chord, void (*cb)(void*), void* user);
int   FH4PlatformSetNotice(const char* mod, const char* utf8_lines);
const char* FH4PlatformSessionLogPathEx(const char* mod, const char* folder, int keep);
int   FH4PlatformOpenUrl(const char* url);      // http/https only

// ---- DualSense / pad platform support (docs/api.md DualSense) ------------
// The platform owns the DualSense exclusively: one HID reader/writer
// thread, started from the loader path. Mods never open HID themselves;
// they read state, claim output fields and optionally render haptics
// through this API. Config: fh4-mods/platform.ini [dualsense]
// Enabled=1 Bluetooth=1 InjectXInput=0 VirtualSlot=0 SwapCrossCircle=0
// GyroSteering=0 TouchpadSwipe=1 XInputPadIcons=0 Verbose=0.
// No DualSense present = a 2 s rescan only, everything else unchanged.
// EXPERIMENTAL: nothing here is in-game proven yet; the probe gates are
// listed in docs/anchors-dualsense-parity.md. Logging prefix "dualsense:"
// in platform.log; commands dualsense.status / dualsense.test.
int FH4PlatformDualSenseApiVersion();   // 1
// DualSense button mask (FH4DualSenseState.buttons).
enum {
  FH4_DS_BTN_SQUARE=0x00000001, FH4_DS_BTN_CROSS=0x00000002,
  FH4_DS_BTN_CIRCLE=0x00000004, FH4_DS_BTN_TRIANGLE=0x00000008,
  FH4_DS_BTN_L1=0x00000010, FH4_DS_BTN_R1=0x00000020,
  FH4_DS_BTN_L2=0x00000040, FH4_DS_BTN_R2=0x00000080,  // digital bits
  FH4_DS_BTN_CREATE=0x00000100, FH4_DS_BTN_OPTIONS=0x00000200,
  FH4_DS_BTN_L3=0x00000400, FH4_DS_BTN_R3=0x00000800,
  FH4_DS_BTN_PS=0x00001000, FH4_DS_BTN_TOUCHPAD=0x00002000,
  FH4_DS_BTN_MUTE=0x00004000,
  FH4_DS_BTN_DPAD_UP=0x00008000, FH4_DS_BTN_DPAD_DOWN=0x00010000,
  FH4_DS_BTN_DPAD_LEFT=0x00020000, FH4_DS_BTN_DPAD_RIGHT=0x00040000,
  // Edge only (byte 9 high nibble; exact paddle/Fn order is a probe gate):
  FH4_DS_BTN_EDGE_PADDLE_L=0x00080000, FH4_DS_BTN_EDGE_PADDLE_R=0x00100000,
  FH4_DS_BTN_EDGE_FN_L=0x00200000, FH4_DS_BTN_EDGE_FN_R=0x00400000
};
typedef struct FH4DualSenseTouch {
  int active; int id; int x; int y;     // x 0..1919, y 0..1079
} FH4DualSenseTouch;
typedef struct FH4DualSenseState {
  unsigned size;                        // sizeof(FH4DualSenseState)
  unsigned seq;                         // increments per parsed report
  int present; int bluetooth; int edge; int full_report;
  unsigned buttons;                     // FH4_DS_BTN_* mask
  int lx, ly, rx, ry;                   // raw stick bytes 0..255, 128 centre
  int l2, r2;                           // analog triggers 0..255
  float gyro_dps[3];                    // deg/s (audit scale 1024 LSB/dps)
  float accel_g[3];                     // g (8192 LSB/g)
  unsigned sensor_timestamp;            // raw report timestamp, full only
  FH4DualSenseTouch touch[2];
  int battery;                          // 0..100, -1 unknown (BT simple)
  int charging;
  unsigned long long tick_ms;           // GetTickCount64 of last report, 0 never
} FH4DualSenseState;
// 1 if a DualSense is present (state filled either way; zeroed when absent).
int FH4PlatformDualSenseGetState(FH4DualSenseState* out);
// Merged pad view (Xbox pads + DualSense mapped to XInput semantics).
typedef struct FH4PadState {
  unsigned size; unsigned seq; int present;
  int source;                           // 0 Xbox, 1 DualSense, -1 none
  unsigned buttons;                     // XInput wButtons mask, merged
  int lx, ly, rx, ry;                   // -32768..32767, Y up positive
  int l2, r2;                           // 0..255
  unsigned long long tick_ms;
} FH4PadState;
int FH4PlatformPadGetState(FH4PadState* out);
// Device in use (deliberate input + hold timers): 0 Xbox, 1 DualSense,
// 2 keyboard/mouse, -1 nothing used yet.
int FH4PlatformPadDeviceInUse();
// Icon look that follows the device: 0 Xbox, 1 PlayStation, 2 keyboard.
// XInputPadIcons=1 forces the PlayStation look for an Xbox pad.
int FH4PlatformPadIconLook();
enum { FH4_PAD_EVENT_DEVICE_IN_USE=1, FH4_PAD_EVENT_DS_CONNECTED=2,
       FH4_PAD_EVENT_DS_DISCONNECTED=3, FH4_PAD_EVENT_LOOK_CHANGED=4,
       FH4_PAD_EVENT_GYRO_TOGGLED=5 };
// Event callback; fires on the platform DualSense thread, keep it short
// and do not call game functions, FH4PlatformPadOnEvent or
// FH4PlatformDualSenseSetHaptics from it (callback lock is held).
// Same mod re-registering
// replaces; cb=NULL unregisters. Cleared on F9 reload for unloading mods.
typedef void (*FH4PadEventFn)(void* user, int event, int device,
                              unsigned buttons);
int FH4PlatformPadOnEvent(const char* mod, FH4PadEventFn cb, void* user);
// The game's own rumble as last captured by the XInput shim (only with
// InjectXInput=1): left = heavy/low motor, right = light/high, 0..1.
// age_ms (may be NULL) = ms since the game last set it, -1 if never.
// Returns 1 if ever captured.
int FH4PlatformPadGameRumble(float* left, float* right, int* age_ms);
// Output claims. Per-field arbitration: highest priority wins, ties go to
// the most recent Set; a claim expires after lease_ms (<=0 = until
// cleared/reload/disconnect/foreground loss; finite leases recommended,
// refresh at your effect rate). Expired/unclaimed fields return to
// neutral (rumble 0, triggers off, lights released, player 1, mic =
// gyro state). The platform is the single writer; claims from mods that
// unload on F9 are dropped before unload.
enum { FH4_DS_FIELD_RUMBLE=0x01, FH4_DS_FIELD_TRIG_L=0x02,
       FH4_DS_FIELD_TRIG_R=0x04, FH4_DS_FIELD_TRIG_STRENGTH=0x08,
       FH4_DS_FIELD_LIGHTBAR=0x10, FH4_DS_FIELD_PLAYER=0x20,
       FH4_DS_FIELD_MIC_LED=0x40 };
// Trigger effect: mode 0 = off, 0x21 = resistance, 0x26 = vibration
// (other raw mode bytes pass through); force[10] = per-zone force 0..8
// (zone 0 = start of travel); freq = vibration Hz 1..255.
enum { FH4_TRIG_OFF=0x00, FH4_TRIG_RESISTANCE=0x21, FH4_TRIG_VIBRATION=0x26 };
typedef struct FH4TriggerEffect {
  int mode; unsigned char force[10]; int freq;
} FH4TriggerEffect;
typedef struct FH4DualSenseOutput {
  unsigned size;                        // sizeof(FH4DualSenseOutput)
  unsigned fields;                      // FH4_DS_FIELD_* claimed by this call
  int priority;                         // higher wins per field
  int lease_ms;
  int rumble_l, rumble_r;               // 0..255, left heavy / right light
  FH4TriggerEffect trig_l, trig_r;
  int trig_strength;                    // 0..255, 255 = full motor strength
  unsigned char rgb[3];                 // light bar
  int player_mask;                      // player lights, bits 0..4
  int mic_led;                          // 0 off, 1 on, 2 pulse
} FH4DualSenseOutput;
int FH4PlatformDualSenseSetOutput(const char* mod,
                                  const FH4DualSenseOutput* out);
// fields=0 clears every field the mod claims.
int FH4PlatformDualSenseClearOutput(const char* mod, unsigned fields);
// Raw 11-byte trigger effect claim (is_right: 0 = L2, 1 = R2), same
// priority/lease arbitration as the structured form.
int FH4PlatformDualSenseSetTriggerRaw(const char* mod, int is_right,
                                      const unsigned char raw[11],
                                      int priority, int lease_ms);
// HD haptics render callback: fill left/right actuator samples -1..1.
// Called on a platform haptics thread (USB WASAPI) or the Bluetooth
// 0x32 thread (32 frames at 3 kHz); keep it real-time short and do not
// call FH4PlatformDualSenseSetHaptics/PadOnEvent from it.
// The platform mixes the captured game rumble in as tones underneath.
// cb=NULL clears. Cleared on F9 reload for unloading mods.
typedef void (*FH4HapticsRenderFn)(void* user, float* left, float* right,
                                   int frames, int sample_rate);
int FH4PlatformDualSenseSetHaptics(const char* mod, FH4HapticsRenderFn cb,
                                   void* user);
// Actual haptics route right now, never faked: 0 off (disabled/no
// device), 1 motor emulation (rumble bytes), 2 HD USB audio,
// 3 HD Bluetooth report 0x32. HD needs a render callback and a running
// stream; any stream failure falls back to 1 and logs why once.
int FH4PlatformDualSenseHapticsMode();
// Icon sets: register file blobs for one look (0 Xbox, 1 PlayStation,
// 2 keyboard); the platform stores copies and applies the set matching
// the current look via FH4PlatformSetFile on every look change (and at
// registration if the look already matches). rel_path is mediapc-relative
// (e.g. "UI\\Textures\\...swatchbin"), no "..". When the look returns to
// a look with no registered set, previously applied files are cleared so
// vanilla shows. File application only: already-loaded icon textures may
// need a restart to change (probe gate, docs/anchors-dualsense-parity.md).
typedef struct FH4IconFile {
  const char* rel_path; const void* data; unsigned len;
} FH4IconFile;
int FH4PlatformRegisterIconSet(const char* mod, const char* name, int look,
                               const FH4IconFile* files, int count);


// Game state for DualSense/effects mods, also published as interface
// "dualsense.gamestate.v1" (struct FH4GameState, version 1).
// valid_mask bit0 = context+garage_id. speed_kmh is
// position-delta ground speed (magnitude), telemetry bits only
// while context==1 driving; garage preview (frozen velocity,
// frozen position) reports context 3, fresh dynamics alone never
// means driving. Stationary-from-unknown stays context 0.
// 5.2.8: once driving, stationary stays context 1 (speed ~0)
// until an explicit garage/shop/menu signal or the preview
// object; frozen velocity alone never means garage.
// context: 0 unknown, 1 driving, 2 menu, 3 garage/shop.
typedef struct FH4GameState {
  unsigned size, seq, valid_mask; int context; int garage_id;
  float rpm, speed_kmh, throttle, brake, clutch, steering;
  int gear; float wheel_slip[4]; int surface[4]; int collision;
  unsigned ui_event_seq; unsigned long long tick_ms;
} FH4GameState;
int FH4PlatformGetGameState(FH4GameState* out);
} // extern "C"
